#include "Steam.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QtConcurrentRun>

#include <algorithm>
#include <memory>
#include <optional>

#ifdef __GLIBC__
    #include <malloc.h>
#endif

#include "Aptabase.h"
#include "Flatpak.h"
#include "VDF.h"
#include "vdf_parser.hpp"

Q_LOGGING_CATEGORY(SteamLog, "steam")

namespace
{
    // What Steam runs a game with when that isn't simply the game's own Linux build. The player's choices are in
    // config.vdf; the list of tools and Valve's per-game defaults are in the appinfo of the Steam Play manifests app.
    struct CompatTools
    {
        struct Tool
        {
            QString displayName;
            // False for the Steam Linux Runtime containers, which run a game's Linux build
            bool runsWindows = true;
        };

        // Keyed by lowercased internal name, aliases included
        QHash<QString, Tool> tools;
        // App id to internal tool name or alias
        QHash<QString, QString> chosen;
        QHash<QString, QString> valveDefaults;

        Tool tool(const QString &name) const
        {
            if (const auto it = tools.constFind(name.toLower()); it != tools.cend())
                return *it;
            // Not one of Valve's, so a custom build such as GE-Proton
            return {name, !name.startsWith("steamlinuxruntime"_L1, Qt::CaseInsensitive)};
        }
    };

    constexpr AppId_t SteamPlayManifests = 891390;

    CompatTools readValveCompatTools(AppInfoVDF *library, bool log = true)
    {
        CompatTools compat;
        if (!library)
            return compat;
        const auto sections = library->parseApp(SteamPlayManifests);
        if (!sections)
        {
            if (log)
                qCWarning(SteamLog) << "No Steam Play manifests in appinfo cache. Only compatibility tools chosen in a "
                                       "game's"
                                    << "Steam properties will be detected";
            return compat;
        }

        const auto toolsPrefix = "appinfo.extended.compat_tools."_L1;
        const auto mappingsPrefix = "appinfo.extended.app_mappings."_L1;
        for (const auto &finished : *sections)
        {
            if (finished.name.startsWith(toolsPrefix))
            {
                QStringList names{finished.name.sliced(toolsPrefix.size())};
                CompatTools::Tool tool{names.constFirst()};
                for (const auto &kv : finished.keys)
                {
                    if (kv.type != AppInfoVDF::ValueType::String)
                        continue;
                    if (kv.key == "display_name"_L1)
                        tool.displayName = kv.stringValue;
                    else if (kv.key == "from_oslist"_L1)
                        tool.runsWindows = kv.stringValue.contains("windows"_L1);
                    else if (kv.key == "aliases"_L1)
                        names += kv.stringValue.split(','_L1, Qt::SkipEmptyParts);
                }
                for (const auto &name : std::as_const(names))
                    compat.tools.insert(name.toLower(), tool);
            }
            else if (finished.name.startsWith(mappingsPrefix))
            {
                for (const auto &kv : finished.keys)
                {
                    if (kv.key != "tool"_L1 || kv.type != AppInfoVDF::ValueType::String)
                        continue;
                    // Valve leaves entries with an empty tool behind when it withdraws a mapping
                    if (!kv.stringValue.isEmpty())
                        compat.valveDefaults.insert(finished.name.sliced(mappingsPrefix.size()), kv.stringValue);
                }
            }
        }

        if (log)
            qCInfo(SteamLog) << "Steam Play manifests list" << compat.tools.size() << "compatibility tool names and"
                             << compat.valveDefaults.size() << "per-game defaults";
        return compat;
    }

    void readChosenCompatTools(const QString &steamRoot, CompatTools &compat, bool log = true)
    {
        const auto path = steamRoot + "/config/config.vdf"_L1;
        std::ifstream file{path.toStdString()};
        bool parsed = false;
        const auto config = file.is_open() ? tyti::vdf::read(file, &parsed) : tyti::vdf::object{};
        if (!parsed)
        {
            if (log)
                qCWarning(SteamLog) << "Could not read" << path
                                    << "- compatibility tools chosen in Steam will not be detected";
            return;
        }

        // The capitalization of these keys differs between Steam installs
        const auto *node = &config;
        for (const auto name : {"Software"_L1, "Valve"_L1, "Steam"_L1, "CompatToolMapping"_L1})
        {
            const auto child = std::find_if(node->childs.cbegin(), node->childs.cend(), [name](const auto &entry) {
                return QString::fromStdString(entry.first).compare(name, Qt::CaseInsensitive) == 0;
            });
            if (child == node->childs.cend())
            {
                if (log)
                    qCWarning(SteamLog) << "No" << name << "section in" << path
                                        << "- compatibility tools chosen in Steam will not be detected";
                return;
            }
            node = child->second.get();
        }

        for (const auto &[appId, mapping] : node->childs)
        {
            // Turning the override off again can leave an entry with an empty name
            if (const auto name = mapping->attribs.find("name"); name != mapping->attribs.cend() && !name->second.empty())
                compat.chosen.insert(QString::fromStdString(appId), QString::fromStdString(name->second));
        }

        // App 0 is the tool for every game that has no entry of its own and no Linux build
        if (log)
            qCInfo(SteamLog) << path << "sets a compatibility tool for"
                             << compat.chosen.size() - compat.chosen.contains("0"_L1) << "games, default"
                             << compat.chosen.value("0"_L1, "unset"_L1);
    }
} // namespace

namespace
{
    // SteamKit's EAppState. FullyInstalled is the bit Steam sets once a download has been committed.
    // libraryfolders.vdf's app list is rewritten on a clean exit, so it stays stale while the client runs.
    constexpr quint64 FullyInstalled = 4;
    constexpr quint64 Uninstalling = 2048;

    struct Manifest
    {
        QString appId;
        QString libraryPath;
        QString name;
        QString installDirName;
        QString buildId;
        qint64 lastPlayed = 0;
        bool haveLastPlayed = false;
        qint64 lastUpdated = 0;
        quint64 stateFlags = 0;
        bool haveState = false;
        bool fromAcf = false;
    };

    struct LibraryRoot
    {
        QString path;
        QStringList vdfAppIds;
    };

    struct ClientLibrary
    {
        QList<Manifest> manifests;
        QStringList libraryPaths;
        QStringList watchPaths;
        QDateTime appInfoMtime;
    };

    bool isDigits(const QString &text)
    {
        if (text.isEmpty())
            return false;
        for (const auto c : text)
            if (!c.isDigit())
                return false;
        return true;
    }

    bool safeInstallDir(const QString &name)
    {
        if (name.isEmpty() || name.startsWith('/'_L1))
            return false;
        const auto parts = name.split('/'_L1);
        return !parts.contains(".."_L1) && !parts.contains("."_L1);
    }

    QString vdfAttrib(const tyti::vdf::object &obj, const QLatin1String key)
    {
        for (const auto &[name, value] : obj.attribs)
            if (QString::fromStdString(name).compare(key, Qt::CaseInsensitive) == 0)
                return QString::fromStdString(value);
        return {};
    }

    std::optional<tyti::vdf::object> readTextVdf(const QString &path)
    {
        QFile file{path};
        if (!file.open(QIODevice::ReadOnly))
            return std::nullopt;
        auto bytes = file.readAll();
        if (bytes.startsWith("\xEF\xBB\xBF"))
            bytes.remove(0, 3);
        // Binary VDF (shortcuts.vdf) is not this format.
        if (bytes.isEmpty() || bytes.at(0) == '\0')
            return std::nullopt;

        const std::string text{bytes.constData(), static_cast<size_t>(bytes.size())};
        bool ok = false;
        auto obj = tyti::vdf::read(text.begin(), text.end(), &ok);
        if (!ok)
            return std::nullopt;
        return obj;
    }

    // libraryfolders.vdf written inside the Flatpak sandbox uses sandbox paths. The host file
    // lives under ~/.var/app, and ~/.local/share inside the sandbox is the host data directory.
    QString normalizeSteamPath(QString path, const QString &flatpakAppId, const QString &steamRoot)
    {
        path = path.trimmed();
        path.replace('\\'_L1, '/'_L1);
        while (path.contains("//"_L1))
            path.replace("//"_L1, "/"_L1);
        if (path.startsWith("~/"))
            path = QDir::homePath() + path.sliced(1);
        if (path.isEmpty() || QFileInfo::exists(path))
            return path;

        const auto rewritten = Flatpak::hostPath(flatpakAppId, path);
        if (QFileInfo::exists(rewritten))
            return rewritten;
        if (flatpakAppId.isEmpty())
            return path;

        const auto home = QDir::homePath();
        const auto remap = [&](const QString &sandboxPrefix) {
            if (path == sandboxPrefix)
                return steamRoot;
            if (path.startsWith(sandboxPrefix + '/'_L1))
                return steamRoot + path.sliced(sandboxPrefix.size());
            return QString{};
        };
        for (const auto &prefix : {home + "/.local/share/Steam"_L1, home + "/.steam/steam"_L1, home + "/.steam/root"_L1})
        {
            const auto candidate = remap(prefix);
            if (!candidate.isEmpty() && QFileInfo::exists(candidate))
                return candidate;
        }
        const auto sandboxShare = home + "/.local/share/"_L1;
        if (path.startsWith(sandboxShare))
        {
            const auto candidate = home + "/.var/app/"_L1 + flatpakAppId + "/data/"_L1 + path.sliced(sandboxShare.size());
            if (QFileInfo::exists(candidate))
                return candidate;
        }
        return path;
    }

    QString canonicalDir(const QString &path)
    {
        const QFileInfo info{path};
        if (!info.exists() || !info.isDir())
            return {};
        return info.canonicalFilePath();
    }

    void addLibrary(QHash<QString, LibraryRoot> &libraries,
                    const QString &rawPath,
                    const QStringList &apps,
                    const QString &flatpakAppId,
                    const QString &steamRoot)
    {
        if (rawPath.isEmpty())
            return;
        const auto canonical = canonicalDir(normalizeSteamPath(rawPath, flatpakAppId, steamRoot));
        if (canonical.isEmpty())
        {
            qCDebug(SteamLog) << "Steam library path does not exist:" << rawPath;
            return;
        }
        auto &library = libraries[canonical];
        library.path = canonical;
        for (const auto &app : apps)
            if (isDigits(app) && app != "0"_L1 && !library.vdfAppIds.contains(app))
                library.vdfAppIds << app;
    }

    bool parseLibraryFolders(const QString &path,
                             const QString &flatpakAppId,
                             const QString &steamRoot,
                             QHash<QString, LibraryRoot> &libraries)
    {
        const auto root = readTextVdf(path);
        if (!root)
            return false;

        const tyti::vdf::object *folders = &*root;
        if (QString::fromStdString(folders->name).compare("libraryfolders"_L1, Qt::CaseInsensitive) != 0)
        {
            for (const auto &[key, child] : folders->childs)
            {
                if (child && QString::fromStdString(key).compare("libraryfolders"_L1, Qt::CaseInsensitive) == 0)
                {
                    folders = child.get();
                    break;
                }
            }
        }

        for (const auto &[_, folder] : folders->childs)
        {
            if (!folder)
                continue;
            QStringList apps;
            if (const auto appsNode = folder->childs.find("apps"); appsNode != folder->childs.end() && appsNode->second)
                for (const auto &[appId, _] : appsNode->second->attribs)
                    apps << QString::fromStdString(appId);
            const auto folderPath = vdfAttrib(*folder, "path"_L1);
            if (!folderPath.isEmpty())
                addLibrary(libraries, folderPath, apps, flatpakAppId, steamRoot);
        }

        // Pre-2021 libraryfolders.vdf stored extra libraries as "1" "/path" attributes.
        for (const auto &[key, value] : folders->attribs)
        {
            const auto name = QString::fromStdString(key);
            if (!isDigits(name))
                continue;
            const auto folderPath = QString::fromStdString(value);
            if (folderPath.contains('/'_L1) || (folderPath.size() >= 3 && folderPath.at(1) == ':'_L1))
                addLibrary(libraries, folderPath, {}, flatpakAppId, steamRoot);
        }
        return true;
    }

    void collectBaseInstallFolders(const tyti::vdf::object &node,
                                   const QString &flatpakAppId,
                                   const QString &steamRoot,
                                   QHash<QString, LibraryRoot> &libraries)
    {
        for (const auto &[key, value] : node.attribs)
        {
            if (QString::fromStdString(key).startsWith("BaseInstallFolder"_L1, Qt::CaseInsensitive))
                addLibrary(libraries, QString::fromStdString(value), {}, flatpakAppId, steamRoot);
        }
        for (const auto &[_, child] : node.childs)
            if (child)
                collectBaseInstallFolders(*child, flatpakAppId, steamRoot, libraries);
    }

    std::optional<Manifest> readManifest(const QString &acfPath, const QString &libraryPath)
    {
        const auto root = readTextVdf(acfPath);
        if (!root)
            return std::nullopt;

        const tyti::vdf::object *state = &*root;
        if (vdfAttrib(*state, "appid"_L1).isEmpty())
        {
            for (const auto &[key, child] : root->childs)
            {
                if (!child)
                    continue;
                if (QString::fromStdString(key).compare("AppState"_L1, Qt::CaseInsensitive) == 0)
                {
                    state = child.get();
                    break;
                }
            }
        }

        Manifest manifest;
        manifest.libraryPath = libraryPath;
        manifest.fromAcf = true;
        manifest.appId = vdfAttrib(*state, "appid"_L1);
        if (!isDigits(manifest.appId))
        {
            static const QRegularExpression idInName{R"(appmanifest_(\d+)\.acf$)"_L1,
                                                     QRegularExpression::CaseInsensitiveOption};
            if (const auto match = idInName.match(acfPath); match.hasMatch())
                manifest.appId = match.captured(1);
        }
        if (!isDigits(manifest.appId) || manifest.appId == "0"_L1)
            return std::nullopt;

        manifest.name = vdfAttrib(*state, "name"_L1);
        manifest.installDirName = vdfAttrib(*state, "installdir"_L1);
        manifest.installDirName.replace('\\'_L1, '/'_L1);
        manifest.buildId = vdfAttrib(*state, "buildid"_L1);
        if (const auto flags = vdfAttrib(*state, "StateFlags"_L1); !flags.isEmpty())
        {
            bool ok = false;
            manifest.stateFlags = flags.toULongLong(&ok);
            manifest.haveState = ok;
        }
        if (const auto played = vdfAttrib(*state, "LastPlayed"_L1); !played.isEmpty())
        {
            bool ok = false;
            manifest.lastPlayed = played.toLongLong(&ok);
            manifest.haveLastPlayed = ok;
        }
        if (const auto updated = vdfAttrib(*state, "LastUpdated"_L1); !updated.isEmpty())
        {
            bool ok = false;
            manifest.lastUpdated = updated.toLongLong(&ok);
            if (!ok)
                manifest.lastUpdated = 0;
        }
        return manifest;
    }

    bool isInstalled(const Manifest &manifest)
    {
        if (!manifest.haveState)
            return true;
        if ((manifest.stateFlags & Uninstalling) != 0)
            return false;
        return (manifest.stateFlags & FullyInstalled) != 0;
    }

    int manifestRank(const Manifest &manifest)
    {
        auto score = manifest.fromAcf ? 8 : 0;
        if (safeInstallDir(manifest.installDirName) &&
            QFileInfo{manifest.libraryPath + "/steamapps/common/"_L1 + manifest.installDirName}.isDir())
            score += 4;
        if (!manifest.haveState || (manifest.stateFlags & FullyInstalled) != 0)
            score += 2;
        return score;
    }

    QString manifestSignature(const Manifest &manifest)
    {
        return manifest.libraryPath + '\n'_L1 + manifest.appId + '\n'_L1 + manifest.name + '\n'_L1 +
               manifest.installDirName + '\n'_L1 + QString::number(manifest.stateFlags) + '\n'_L1 +
               QString::number(manifest.haveLastPlayed ? manifest.lastPlayed : -1);
    }

    void trackLibraryFoldersFailure(const QString &path)
    {
        const auto parts = path.split('/'_L1);
        Aptabase::instance()->track("failure-parsing-libraryfolders-bug"_L1,
                                    {{"which"_L1, parts.size() >= 2 ? parts[parts.size() - 2] : QString{}}});
    }

    // From every library index Steam has used
    QHash<QString, LibraryRoot> findLibraries(const QString &steamRoot, const QString &flatpakAppId, bool log)
    {
        QHash<QString, LibraryRoot> libraries;
        addLibrary(libraries, steamRoot, {}, flatpakAppId, steamRoot);
        for (const auto &index :
             {steamRoot + "/steamapps/libraryfolders.vdf"_L1, steamRoot + "/config/libraryfolders.vdf"_L1})
        {
            if (!QFileInfo::exists(index))
                continue;
            if (!parseLibraryFolders(index, flatpakAppId, steamRoot, libraries) && log)
            {
                qCWarning(SteamLog) << "Failure while parsing" << index;
                trackLibraryFoldersFailure(index);
            }
        }
        if (const auto configPath = steamRoot + "/config/config.vdf"_L1; QFileInfo::exists(configPath))
        {
            if (const auto config = readTextVdf(configPath))
                collectBaseInstallFolders(*config, flatpakAppId, steamRoot, libraries);
            else if (log)
                qCWarning(SteamLog) << "Could not read" << configPath << "while looking for Steam library folders";
        }
        return libraries;
    }

    // Whether a manifest says more about its app than one for the same app in another library
    bool isBetterManifest(const Manifest &manifest, const Manifest &other)
    {
        const auto rank = manifestRank(manifest);
        const auto otherRank = manifestRank(other);
        return rank > otherRank || (rank == otherRank && manifest.lastUpdated > other.lastUpdated);
    }

    // Which games are installed comes from appmanifest_*.acf, which Steam rewrites as a download starts, finishes, or is
    // removed.
    ClientLibrary scanSteamClient(const QString &steamRoot, const QString &flatpakAppId, const QString &name, bool log)
    {
        ClientLibrary result;
        result.appInfoMtime = AppInfoVDF::latestModified(steamRoot);

        const QStringList indexes = {
            steamRoot + "/steamapps/libraryfolders.vdf"_L1,
            steamRoot + "/config/libraryfolders.vdf"_L1,
            steamRoot + "/appcache"_L1,
            steamRoot + "/appcache/appinfo.vdf"_L1,
            steamRoot + "/appcache/appinfo"_L1,
        };
        result.watchPaths << steamRoot + "/steamapps"_L1;
        for (const auto &index : indexes)
            result.watchPaths << index;

        const auto libraries = findLibraries(steamRoot, flatpakAppId, log);

        auto acfCount = 0;
        QHash<QString, Manifest> best;
        const auto consider = [&](Manifest manifest) {
            const auto existing = best.constFind(manifest.appId);
            if (existing == best.cend() || isBetterManifest(manifest, *existing))
                best.insert(manifest.appId, manifest);
        };

        for (const auto &library : libraries)
        {
            result.libraryPaths << library.path;
            result.watchPaths << library.path + "/steamapps"_L1;
            const QDir steamapps{library.path + "/steamapps"_L1};
            if (!steamapps.exists())
                continue;
            // Only the manifests in this directory. Game files live under common/ and are not listed;
            // walking those trees is what made a library on a second, slower drive take minutes.
            // Match the manifest prefix in the loop so an odd casing still counts.
            const auto files = steamapps.entryList(QDir::Files);
            for (const auto &file : files)
            {
                if (Store::quitting())
                    break;
                if (!file.startsWith("appmanifest_"_L1, Qt::CaseInsensitive) ||
                    !file.endsWith(".acf"_L1, Qt::CaseInsensitive))
                    continue;
                ++acfCount;
                const auto acfPath = steamapps.absoluteFilePath(file);
                auto manifest = readManifest(acfPath, library.path);
                if (!manifest)
                {
                    if (log)
                        qCWarning(SteamLog) << "Could not parse" << acfPath;
                    continue;
                }
                if (!isInstalled(*manifest))
                    continue;
                consider(*manifest);
            }
        }

        if (acfCount == 0)
        {
            auto fallback = 0;
            for (const auto &library : libraries)
            {
                for (const auto &appId : library.vdfAppIds)
                {
                    Manifest manifest;
                    manifest.appId = appId;
                    manifest.libraryPath = library.path;
                    consider(manifest);
                    ++fallback;
                }
            }
            if (log && fallback > 0)
                qCInfo(SteamLog) << "No app manifests under" << steamRoot << "- using the app list in libraryfolders.vdf ("
                                 << fallback << "apps)";
        }
        else if (log)
        {
            QStringList stale;
            for (const auto &library : libraries)
                for (const auto &appId : library.vdfAppIds)
                    if (!best.contains(appId))
                        stale << appId;
            qCInfo(SteamLog) << name << "has" << best.size() << "installed app manifests across" << libraries.size()
                             << "libraries";
            if (!stale.isEmpty())
                qCInfo(SteamLog) << "libraryfolders.vdf lists" << stale.size()
                                 << "apps that are not installed. Steam rewrites that list when it exits; ignoring"
                                 << stale.join(", "_L1);
        }

        result.manifests = best.values();
        std::ranges::sort(result.manifests, [](const Manifest &a, const Manifest &b) { return a.appId < b.appId; });
        result.libraryPaths.removeDuplicates();
        result.watchPaths.removeDuplicates();
        return result;
    }
} // namespace

namespace
{
    // localconfig.vdf holds one account's settings. More than one person may have signed in here; the file written
    // last belongs to whoever is using Steam now.
    QString newestLocalConfig(const QString &steamRoot)
    {
        QString newest;
        QDateTime modified;
        const auto users = QDir{steamRoot + "/userdata"_L1}.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const auto &user : users)
        {
            const QFileInfo config{user.absoluteFilePath() + "/config/localconfig.vdf"_L1};
            if (config.isFile() && (newest.isEmpty() || config.lastModified() > modified))
            {
                newest = config.absoluteFilePath();
                modified = config.lastModified();
            }
        }
        return newest;
    }

    // UserLocalConfigStore > Software > Valve > Steam > apps, which holds a section per app id. Null when there is none.
    const tyti::vdf::object *localConfigApps(const tyti::vdf::object &root)
    {
        // The capitalization has changed over time
        const tyti::vdf::object *node = &root;
        for (const auto name : {"Software"_L1, "Valve"_L1, "Steam"_L1, "apps"_L1})
        {
            const auto child = std::find_if(node->childs.cbegin(), node->childs.cend(), [name](const auto &entry) {
                return entry.second && QString::fromStdString(entry.first).compare(name, Qt::CaseInsensitive) == 0;
            });
            if (child == node->childs.cend())
                return nullptr;
            node = child->second.get();
        }
        return node;
    }

    // False when the file isn't the text VDF it should be
    bool readLaunchOptions(const QString &localConfig, QHash<QString, QString> &options)
    {
        const auto root = readTextVdf(localConfig);
        if (!root)
            return false;
        if (const auto *apps = localConfigApps(*root))
            for (const auto &[appId, app] : apps->childs)
                if (app)
                    options.insert(QString::fromStdString(appId), vdfAttrib(*app, "LaunchOptions"_L1));
        return true;
    }

    // When this client last started each app. Unlike the app manifest, which is shared when two clients use one
    // library, this is per client.
    QHash<QString, qint64> readLastPlayed(const QString &localConfig)
    {
        QHash<QString, qint64> lastPlayed;
        const auto root = readTextVdf(localConfig);
        if (!root)
            return lastPlayed;
        if (const auto *apps = localConfigApps(*root))
            for (const auto &[appId, app] : apps->childs)
                if (app)
                    if (const auto played = vdfAttrib(*app, "LastPlayed"_L1).toLongLong(); played > 0)
                        lastPlayed.insert(QString::fromStdString(appId), played);
        return lastPlayed;
    }
} // namespace

// One pass over each library's compatdata. The prefix Proton last used is not always on the drive the
// game is installed to, so every library is checked, but not once per game: stating every drive for
// every app is what a large library spread across a hard disk feels as a long stall.
struct PrefixHit
{
    QString compatdata;
    QDateTime used;
};

class PrefixIndex
{
public:
    void addLibrary(const QString &library)
    {
        if (m_byLibrary.contains(library))
            return;
        auto &apps = m_byLibrary[library];
        const QDir compatdata{library + "/steamapps/compatdata"_L1};
        if (!compatdata.exists())
            return;
        const auto entries = compatdata.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const auto &entry : entries)
        {
            if (Store::quitting())
                break;
            addPrefix(apps, entry.fileName(), entry.filePath());
        }
    }

    // Only that app's prefix, for when it is the only one newest() is asked about
    void addApp(const QString &library, const QString &appId)
    {
        addPrefix(m_byLibrary[library], appId, library + "/steamapps/compatdata/"_L1 + appId);
    }

    // installDrive wins a tie, matching the old search that started there and kept the first equal mtime.
    PrefixHit newest(const QString &appId, const QString &installDrive, const QStringList &libraries) const
    {
        QStringList drives{installDrive};
        for (const auto &library : libraries)
            if (!drives.contains(library))
                drives << library;

        PrefixHit found;
        for (const auto &drive : std::as_const(drives))
        {
            const auto library = m_byLibrary.constFind(drive);
            if (library == m_byLibrary.cend())
                continue;
            const auto hit = library->constFind(appId);
            if (hit == library->cend())
                continue;
            if (found.compatdata.isEmpty() || hit->used > found.used)
                found = *hit;
        }
        return found;
    }

private:
    static void addPrefix(QHash<QString, PrefixHit> &apps, const QString &appId, const QString &compatdata)
    {
        if (QFileInfo{compatdata + "/pfx"_L1}.isDir())
            apps.insert(appId, {compatdata, QFileInfo{compatdata + "/version"_L1}.lastModified()});
    }

    QHash<QString, QHash<QString, PrefixHit>> m_byLibrary;
};

namespace
{
    // The manifest names the install folder. Without one, appinfo.config does, then appinfo.common.
    QString steamInstallDir(const Manifest &manifest, const QList<AppInfoVDF::SectionData> &sections)
    {
        const auto common = manifest.libraryPath + "/steamapps/common/"_L1;
        if (safeInstallDir(manifest.installDirName))
            return common + manifest.installDirName;

        QString fallbackDir;
        for (const auto &section : sections)
        {
            if (section.name != "appinfo.config"_L1 && section.name != "appinfo.common"_L1)
                continue;
            for (const auto &kv : section.keys)
            {
                if (kv.key != "installdir"_L1 || kv.type != AppInfoVDF::ValueType::String)
                    continue;
                auto candidate = kv.stringValue;
                candidate.replace('\\'_L1, '/'_L1);
                if (!safeInstallDir(candidate))
                    continue;
                if (section.name == "appinfo.config"_L1)
                    return common + candidate;
                if (fallbackDir.isEmpty())
                    fallbackDir = common + candidate;
            }
        }
        return fallbackDir;
    }

    qint64 msecs(const QDateTime &time)
    {
        return time.isValid() ? time.toMSecsSinceEpoch() : -1;
    }

    // A fingerprint of everything a SteamGame is built from, short of what is inside its install folder. Steam
    // rewrites the manifest (build id, update time, state) whenever it changes the files there, so a game whose
    // fingerprint is unchanged needs none of the walks that detect its engine, architecture, and anticheat.
    QByteArray gameInputs(const Manifest &manifest,
                          const QString &steamRoot,
                          const QStringList &libraries,
                          const QString &installDir,
                          const QList<AppInfoVDF::SectionData> &sections,
                          const CompatTools &compat,
                          const PrefixIndex &prefixes)
    {
        QByteArray data;
        data.reserve(64 * 1024);
        const auto addNumber = [&data](qint64 number) {
            data.append(reinterpret_cast<const char *>(&number), sizeof number);
        };
        const auto add = [&data, &addNumber](QStringView text) {
            addNumber(text.size());
            data.append(reinterpret_cast<const char *>(text.utf16()), text.size() * qsizetype{sizeof(char16_t)});
        };

        add(manifest.appId);
        add(manifest.libraryPath);
        add(manifest.name);
        add(manifest.installDirName);
        add(manifest.buildId);
        addNumber(static_cast<qint64>(manifest.stateFlags));
        addNumber(manifest.haveLastPlayed ? manifest.lastPlayed : -1);
        addNumber(manifest.lastUpdated);

        // Library order comes from a hash, and only the set matters
        auto sortedLibraries = libraries;
        sortedLibraries.sort();
        add(sortedLibraries.join('\n'_L1));
        add(installDir);
        addNumber(msecs(QFileInfo{installDir}.lastModified()));
        // Steam fetches the artwork after the game is installed
        addNumber(msecs(QFileInfo{steamRoot + "/appcache/librarycache/"_L1 + manifest.appId}.lastModified()));

        // Proton rewrites the version file each time it starts the game
        const auto prefix = prefixes.newest(manifest.appId, manifest.libraryPath, libraries);
        add(prefix.compatdata);
        addNumber(msecs(prefix.used));

        for (const auto &name : {compat.chosen.value(manifest.appId), compat.valveDefaults.value(manifest.appId)})
        {
            add(name);
            if (name.isEmpty())
                continue;
            const auto tool = compat.tool(name);
            add(tool.displayName);
            addNumber(tool.runsWindows);
        }

        for (const auto &section : sections)
        {
            add(section.name);
            for (const auto &kv : section.keys)
            {
                add(kv.key);
                addNumber(static_cast<qint64>(kv.type));
                if (kv.type == AppInfoVDF::ValueType::String)
                    add(kv.stringValue);
                else
                    addNumber(kv.intValue);
            }
        }
        return QCryptographicHash::hash(data, QCryptographicHash::Blake2b_160);
    }

    // One Steam install's appinfo, kept in memory for as long as someone has this
    std::shared_ptr<AppInfoVDF> holdAppInfo(const QString &steamRoot)
    {
        auto *appInfo = AppInfoVDF::loadForSteamRoot(steamRoot, true);
        if (appInfo == nullptr)
            return {};
        return {appInfo, [](AppInfoVDF *held) { held->release(); }};
    }
} // namespace

class SteamGame : public Game
{
    Q_OBJECT

public:
    SteamGame() = default;

    SteamGame(const QString &steamId,
              const QString &steamDrive,
              const QStringList &libraries,
              const QString &steamRoot,
              const QString &flatpakAppId,
              const QList<AppInfoVDF::SectionData> &sections,
              const QString &installDir,
              const CompatTools &compat,
              const Manifest &manifest,
              const PrefixIndex &prefixes,
              QObject *parent)
        : Game{parent}
    {
        qCDebug(SteamLog) << "Creating game:" << steamId;

        m_id = steamId;
        m_steamRoot = steamRoot;
        m_flatpakAppId = flatpakAppId;
        m_canLaunch = true;
        m_canOpenSettings = true;

        m_name = manifest.name;
        m_installDir = installDir;
        if (manifest.haveLastPlayed)
            m_lastPlayed = QDateTime::fromSecsSinceEpoch(manifest.lastPlayed);

        // Steam usually keeps these at the top of the app's librarycache folder. Check for them directly,
        // and only walk the folder for whatever is still missing: some games keep theirs in a subdirectory.
        const auto imageDir = steamRoot + "/appcache/librarycache/"_L1 + m_id;
        if (QFileInfo::exists(imageDir + "/library_600x900.jpg"_L1))
            m_cardImage = QUrl::fromLocalFile(imageDir + "/library_600x900.jpg"_L1).toString();
        else if (QFileInfo::exists(imageDir + "/library_capsule.jpg"_L1))
            m_cardImage = QUrl::fromLocalFile(imageDir + "/library_capsule.jpg"_L1).toString();
        if (QFileInfo::exists(imageDir + "/library_hero.jpg"_L1))
            m_heroImage = QUrl::fromLocalFile(imageDir + "/library_hero.jpg"_L1).toString();
        if (QFileInfo::exists(imageDir + "/logo.png"_L1))
            m_logoImage = QUrl::fromLocalFile(imageDir + "/logo.png"_L1).toString();

        // Some apps nest these one directory down. One level is enough; a recursive walk of every
        // app's cache runs once per installed game before the library can appear.
        if (m_cardImage.isEmpty() || m_heroImage.isEmpty() || m_logoImage.isEmpty())
        {
            const auto takeImage = [this](const QString &fileName, const QString &filePath) {
                if ((fileName == "library_600x900.jpg"_L1 || fileName == "library_capsule.jpg"_L1) && m_cardImage.isEmpty())
                    m_cardImage = QUrl::fromLocalFile(filePath).toString();
                else if (fileName == "library_hero.jpg"_L1 && m_heroImage.isEmpty())
                    m_heroImage = QUrl::fromLocalFile(filePath).toString();
                else if (fileName == "logo.png"_L1 && m_logoImage.isEmpty())
                    m_logoImage = QUrl::fromLocalFile(filePath).toString();
            };
            const auto entries = QDir{imageDir}.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
            for (const auto &fi : entries)
            {
                if (fi.isDir())
                {
                    const auto nested = QDir{fi.filePath()}.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
                    for (const auto &child : nested)
                        takeImage(child.fileName(), child.filePath());
                }
                else
                    takeImage(fi.fileName(), fi.filePath());
                if (!m_cardImage.isEmpty() && !m_heroImage.isEmpty() && !m_logoImage.isEmpty())
                    break;
            }
        }

        findPrefix(steamRoot, steamDrive, libraries, prefixes);

        if (!m_flatpakAppId.isEmpty())
        {
            // Flatpak Steam records the host spelling for compatdata paths; findPrefix() preserves
            // the sandbox spelling of m_sandboxWineBinary when remapping Flatpak Proton paths.
            if (m_sandboxWinePrefix.isEmpty())
                m_sandboxWinePrefix = m_winePrefix;
            if (m_sandboxWineBinary.isEmpty())
                m_sandboxWineBinary = m_wineBinary;
        }

        {
            // Sections come in post-order, so appinfo.config.launch.N.config, which holds oslist and osarch, comes
            // before appinfo.config.launch.N with the executable. Keep its platform until the executable turns up.
            QHash<int, LaunchOption> launchConfigs;
            for (const auto &section : sections)
            {
                if (section.name.startsWith("appinfo.config.launch."_L1))
                {
                    const auto parts = section.name.split('.'_L1);
                    if (parts.size() < 4)
                        continue;
                    bool launchIdOk = false;
                    const int id = parts.at(3).toInt(&launchIdOk);
                    if (!launchIdOk)
                        continue;
                    bool hasExecutable = m_executables.contains(id);
                    LaunchOption lo = hasExecutable ? m_executables.value(id) : launchConfigs.value(id);
                    for (const auto &kv : section.keys)
                    {
                        if (kv.key == "executable"_L1 && kv.type == AppInfoVDF::ValueType::String &&
                            !kv.stringValue.isEmpty() && !m_installDir.isEmpty())
                        {
                            lo.executable = resolveWindowsPath(m_installDir, kv.stringValue);
                            hasExecutable = true;
                        }
                        else if (kv.key == "type"_L1 && kv.type == AppInfoVDF::ValueType::String)
                        {
                            if (kv.stringValue == "vr"_L1 || kv.stringValue == "openxr"_L1 ||
                                kv.stringValue == "othervr"_L1 || kv.stringValue == "openvr"_L1)
                                m_features.setFlag(Feature::VR);
                        }
                        else if (kv.key == "oslist"_L1 && kv.type == AppInfoVDF::ValueType::String)
                        {
                            if (kv.stringValue.contains("windows"_L1))
                                lo.platform = Platform::Windows;
                            else if (kv.stringValue.contains("linux"_L1))
                                lo.platform = Platform::Linux;
                            else if (kv.stringValue.contains("macos"_L1))
                                lo.platform = Platform::MacOS;
                        }
                        else if (kv.key == "osarch"_L1)
                        {
                            // Only a fallback. detectArchitectures() replaces it with what the executable itself says.
                            const QString arch =
                                kv.type == AppInfoVDF::ValueType::String ? kv.stringValue : QString::number(kv.intValue);
                            if (arch == "32"_L1)
                                lo.arch = Architecture::x86;
                            else if (arch == "64"_L1)
                                lo.arch = Architecture::x64;
                            else if (arch == "arm64"_L1 || arch == "aarch64"_L1)
                                lo.arch = Architecture::Arm64;
                        }
                    }
                    // Entries with only a description are not something to launch
                    if (hasExecutable)
                        m_executables[id] = lo;
                    else
                        launchConfigs[id] = lo;
                }
                else if (section.name == "appinfo.common.library_assets.logo_position"_L1)
                {
                    for (const auto &kv : section.keys)
                    {
                        if (kv.key == "width_pct"_L1)
                            m_logoWidth = kv.asDouble();
                        else if (kv.key == "height_pct"_L1)
                            m_logoHeight = kv.asDouble();
                        else if (kv.key == "pinned_position"_L1 && kv.type == AppInfoVDF::ValueType::String)
                        {
                            const auto &posStr = kv.stringValue;
                            if (posStr.startsWith("Center"_L1))
                                m_logoVPosition = LogoPosition::Center;
                            else if (posStr.startsWith("Top"_L1) || posStr.startsWith("Upper"_L1))
                                m_logoVPosition = LogoPosition::Top;
                            else if (posStr.startsWith("Bottom"_L1))
                                m_logoVPosition = LogoPosition::Bottom;

                            if (posStr.endsWith("Center"_L1))
                                m_logoHPosition = LogoPosition::Center;
                            else if (posStr.endsWith("Left"_L1))
                                m_logoHPosition = LogoPosition::Left;
                            else if (posStr.endsWith("Right"_L1))
                                m_logoHPosition = LogoPosition::Right;
                        }
                    }
                }
                else if (section.name == "appinfo.common"_L1)
                {
                    for (const auto &kv : section.keys)
                    {
                        if (kv.key == "name"_L1 && kv.type == AppInfoVDF::ValueType::String && m_name.isEmpty())
                            m_name = kv.stringValue;
                        else if (kv.key == "type"_L1 && kv.type == AppInfoVDF::ValueType::String)
                        {
                            const QString type = kv.stringValue.toLower();
                            if (type == "game"_L1 || type == "beta"_L1)
                                m_type = AppType::Game;
                            else if (type == "application"_L1)
                                m_type = AppType::App;
                            else if (type == "tool"_L1)
                                m_type = AppType::Tool;
                            else if (type == "demo"_L1)
                                m_type = AppType::Demo;
                            else if (type == "music"_L1)
                                m_type = AppType::Music;
                        }
                        else if ((kv.key == "icon"_L1 || kv.key == "clienticon"_L1) &&
                                 kv.type == AppInfoVDF::ValueType::String)
                        {
                            const auto &logoId = kv.stringValue;

                            // We prefer to use the .jpg but will fall back to the .ico if the .jpg is unavailable
                            if (QFileInfo fi{u"%1/appcache/librarycache/%2/%3.jpg"_s.arg(steamRoot, m_id, logoId)};
                                fi.exists())
                                m_icon = QUrl::fromLocalFile(fi.absoluteFilePath()).toString();
                            else if (QFileInfo fi{u"%1/steam/games/%2.ico"_s.arg(steamRoot, logoId)};
                                     fi.exists() && m_icon.isEmpty())
                                m_icon = QUrl::fromLocalFile(fi.absoluteFilePath()).toString();
                        }
                        else if ((kv.key == "openvrsupport"_L1 || kv.key == "openxrsupport"_L1) &&
                                 !m_features.testFlag(Feature::VR))
                            m_features.setFlag(Feature::VR, kv.asInt() != 0);
                        else if (kv.key == "onlyvrsupport"_L1)
                        {
                            // openvrsupport earlier in this section may already have set VR. Still
                            // clear flatscreen, or a VR-only game is labeled as if it also runs flat.
                            if (kv.asInt() != 0)
                            {
                                m_features.setFlag(Feature::VR);
                                m_features.setFlag(Feature::Flatscreen, false);
                            }
                        }
                    }
                }
                else if (section.name == "appinfo.extended"_L1)
                {
                    for (const auto &kv : section.keys)
                    {
                        if (kv.key == "vacmacmodulecache"_L1 || kv.key == "vacmodulecache"_L1 ||
                            kv.key == "vacmodulefilename"_L1)
                            m_features.setFlag(Feature::Anticheat);
                    }
                }
            }
        }

        // A launch option can be marked for Linux and still name a Windows executable, which then runs through Proton.
        // That doesn't make a Linux build.
        for (auto &exe : m_executables)
            if (exe.executable.endsWith(".exe"_L1, Qt::CaseInsensitive))
                exe.platform = Platform::Windows;

        // Nothing to launch means the scan drops this app, so there is no point walking its folder
        if (m_executables.isEmpty())
            return;

        detectWindowsBuild(compat);
        detectGameEngine();
        detectArchitectures();
        detectAnticheat();

        m_valid = m_executables.size() > 0;
    }

    Store store() const override { return Store::Steam; }

    void launch() const override
    {
        if (awaitingLibraryCheck())
            return;
        qCInfo(SteamLog) << "Launching" << m_id;
        const auto url = "steam://launch/"_L1 + m_id;
        if (m_flatpakAppId.isEmpty())
            QDesktopServices::openUrl(url);
        else if (!QProcess::startDetached("flatpak"_L1, {"run"_L1, m_flatpakAppId, url}))
            qCWarning(SteamLog) << "Could not launch" << m_id << "through Flatpak Steam";
    }

    QString steamRoot() const { return m_steamRoot; }

    void save(QDataStream &out) const override
    {
        Game::save(out);
        out << m_steamRoot;
    }

    void load(QDataStream &in) override
    {
        Game::load(in);
        in >> m_steamRoot;
    }

private:
    QString m_steamRoot;

    void findPrefix(const QString &steamRoot,
                    const QString &steamDrive,
                    const QStringList &libraries,
                    const PrefixIndex &prefixes)
    {
        // The prefix is normally in the library the game is installed to, but that isn't guaranteed.
        // prefixes lists the one Proton ran in most recently; it rewrites the version file on each launch.
        const auto compatdata = prefixes.newest(m_id, steamDrive, libraries).compatdata;
        if (compatdata.isEmpty())
        {
            m_winePrefix = steamDrive + "/steamapps/compatdata/"_L1 + m_id + "/pfx"_L1;
            qCDebug(SteamLog) << "No Proton prefix for" << m_name;
            return;
        }
        m_winePrefix = compatdata + "/pfx"_L1;

        // Proton records what it set the prefix up with in config_info. The second line is the fonts directory of that
        // Proton build, and a later one is the default prefix it started from.
        QFile file{compatdata + "/config_info"_L1};
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        {
            // Steam's install scripts can start a prefix before Proton has ever run in it
            if (!QFileInfo::exists(m_winePrefix + "/system.reg"_L1))
                qCDebug(SteamLog) << "Proton has not set up the prefix for" << m_name << "at" << m_winePrefix << "yet";
            else
                qCWarning(SteamLog) << "Proton prefix for" << m_name << "at" << m_winePrefix
                                    << "has no Wine to go with it: could not read config_info:" << file.errorString();
            return;
        }
        const auto lines = QString::fromUtf8(file.readAll()).split('\n'_L1);
        static const QRegularExpression re("/(files|dist)/share/fonts/$");
        auto sandboxProton = lines.value(1);
        if (!sandboxProton.contains(re))
        {
            qCWarning(SteamLog) << "Proton prefix for" << m_name << "at" << m_winePrefix
                                << "has no Wine to go with it: config_info does not name a Proton build, it starts with"
                                << lines.first(qMin(3, lines.size()));
            return;
        }
        sandboxProton.remove(re);

        // Inside Flatpak Steam, config_info records sandbox paths (e.g. ~/.local/share/Steam/...).
        // Prefer the Flatpak's own tree before falling back to a host path so dual native+Flatpak
        // installs resolve against Flatpak Steam's Proton build.
        auto proton = sandboxProton;
        if (!m_flatpakAppId.isEmpty())
        {
            const auto home = QDir::homePath();
            QString remapped;
            for (const auto &prefix : {home + "/.local/share/Steam"_L1, home + "/.steam/steam"_L1, home + "/.steam/root"_L1})
            {
                if (sandboxProton.startsWith(prefix + '/'_L1))
                {
                    const auto candidate = steamRoot + sandboxProton.sliced(prefix.size());
                    if (QFileInfo::exists(candidate))
                    {
                        remapped = candidate;
                        break;
                    }
                }
            }
            if (remapped.isEmpty())
            {
                const auto sandboxShare = home + "/.local/share/"_L1;
                if (sandboxProton.startsWith(sandboxShare))
                {
                    const auto candidate =
                        home + "/.var/app/"_L1 + m_flatpakAppId + "/data/"_L1 + sandboxProton.sliced(sandboxShare.size());
                    if (QFileInfo::exists(candidate))
                        remapped = candidate;
                }
            }
            proton = !remapped.isEmpty() ? remapped : normalizeSteamPath(sandboxProton, m_flatpakAppId, steamRoot);
        }

        // On arm64 (the Steam Frame), Proton runs files/bin-arm64/wine when it ships one and then starts the prefix from
        // default_pfx_arm64. See Proton.__init__ in its proton script. Use the Wine the prefix was made for.
        const auto defaultPrefix = std::find_if(
            lines.cbegin(), lines.cend(), [](const QString &line) { return line.contains("/share/default_pfx"_L1); });
        const bool arm64 = defaultPrefix != lines.cend() ? defaultPrefix->endsWith("/default_pfx_arm64/"_L1) :
                                                           QSysInfo::currentCpuArchitecture() == "arm64"_L1;

        QStringList suffixes{"/files/bin/wine"_L1, "/dist/bin/wine"_L1};
        if (arm64)
            suffixes.prepend("/files/bin-arm64/wine"_L1);
        for (const auto &suffix : std::as_const(suffixes))
        {
            const auto candidate = proton + suffix;
            if (QFileInfo{candidate}.isFile())
            {
                m_wineBinary = candidate;
                if (!m_flatpakAppId.isEmpty())
                    m_sandboxWineBinary = sandboxProton + suffix;
                break;
            }
        }

        if (m_wineBinary.isEmpty())
            qCWarning(SteamLog) << "Proton prefix for" << m_name << "at" << m_winePrefix
                                << "has no Wine to go with it: config_info names" << proton << "but none of" << suffixes
                                << "exist under it";
        else
            qCDebug(SteamLog) << "Found Proton prefix for" << m_name << "at" << m_winePrefix << "with Wine" << m_wineBinary;
    }

    // Steam starts a game's Linux build unless a compatibility tool is set for that game, by the player in its properties
    // or by Valve. Steam then swaps the installed files where the two builds don't share them.
    void detectWindowsBuild(const CompatTools &compat)
    {
        if (!hasLinuxBuild() || noWindowsSupport())
            return;

        const auto installed = installedPlatforms();
        const bool windowsBuild = installed.testFlag(Platform::Windows);
        const bool linuxBuild = installed.testFlag(Platform::Linux);

        // The player's choice wins. Valve's default only settles it when the installed files don't.
        auto name = compat.chosen.value(m_id);
        const bool byPlayer = !name.isEmpty();
        if (!byPlayer && windowsBuild == linuxBuild)
            name = compat.valveDefaults.value(m_id);

        if (!name.isEmpty())
        {
            if (const auto tool = compat.tool(name); tool.runsWindows)
                m_windowsBuildReason = "Steam is set to use %1 instead of the Linux build."_L1.arg(tool.displayName);
        }
        else if (windowsBuild && !linuxBuild)
            m_windowsBuildReason = "Steam installed the Windows build instead of the Linux one."_L1;

        if (!name.isEmpty())
            name += byPlayer ? " (Steam properties)"_L1 : " (Valve default)"_L1;
        qCDebug(SteamLog) << m_name << "has a Linux build. Compatibility tool:" << (name.isEmpty() ? "none"_L1 : name)
                          << "Windows build installed:" << windowsBuild << "Linux build installed:" << linuxBuild
                          << (m_windowsBuildReason.isEmpty() ? "-> runs the Linux build" : "-> runs the Windows build");
    }
};

QVariantList Steam::libraries() const
{
    if (m_installs.isEmpty())
        return {QVariantMap{{"store"_L1, "Steam"_L1}, {"path"_L1, QString{}}, {"count"_L1, 0}}};

    QVariantList rows;
    for (const auto &install : std::as_const(m_installs))
        rows << QVariantMap{{"store"_L1, install.name}, {"path"_L1, install.path}, {"count"_L1, install.count}};
    return rows;
}

void Steam::discover(bool report)
{
    struct Candidate
    {
        QString path;
        QString flatpakAppId;
        QString name;
    };
    const QList<Candidate> candidates = {
        // ~/.steam comes first since it *should* point to the active native install
        {QDir::homePath() + "/.steam/steam"_L1, {}, "Steam"_L1},
        {QDir::homePath() + "/.local/share/Steam"_L1, {}, "Steam"_L1},
        // Debian ships a Steam installer script that uses this path for some weird reason
        {QDir::homePath() + "/.steam/debian-installation"_L1, {}, "Steam"_L1},
        {QDir::homePath() + "/.var/app/"_L1 + Flatpak::SteamAppId + "/data/Steam"_L1,
         Flatpak::SteamAppId,
         "Steam (Flatpak)"_L1},
        // Snap Steam stays unsupported: there is no unprivileged way to enter its sandbox.
    };

    QList<Install> found;
    QStringList seen;
    for (const auto &candidate : candidates)
    {
        const QFileInfo info{candidate.path};
        if (!info.exists() || !info.isDir())
            continue;
        const auto canonical = info.canonicalFilePath();
        if (canonical.isEmpty() || seen.contains(canonical))
            continue;
        seen << canonical;

        Install install;
        install.path = canonical;
        install.flatpakAppId = candidate.flatpakAppId;
        install.name = candidate.name;
        found << install;
    }

    m_steamRoot.clear();
    for (const auto &install : found)
    {
        if (install.flatpakAppId.isEmpty())
        {
            m_steamRoot = install.path;
            break;
        }
    }
    if (m_steamRoot.isEmpty() && !found.isEmpty())
        m_steamRoot = found.constFirst().path;

    auto changed = found.size() != m_installs.size();
    for (int i = 0; !changed && i < found.size(); ++i)
        changed = found.at(i).path != m_installs.at(i).path || found.at(i).flatpakAppId != m_installs.at(i).flatpakAppId;
    if (changed)
        m_installs = found;

    if (!report && !changed)
        return;
    if (m_installs.isEmpty())
        qCInfo(SteamLog) << "Steam not found";
    else
        for (const auto &install : std::as_const(m_installs))
            qCInfo(SteamLog) << "Found" << install.name << "at" << install.path;
}

Steam::Steam(QObject *parent)
    : Store{parent}
{
    discover(true);
    ensureLibraryWatch();
    QStringList paths;
    for (const auto &install : std::as_const(m_installs))
    {
        paths << install.path + "/steamapps"_L1;
        paths << install.path + "/steamapps/libraryfolders.vdf"_L1;
        paths << install.path + "/config/libraryfolders.vdf"_L1;
        paths << install.path + "/appcache"_L1;
        paths << install.path + "/appcache/appinfo.vdf"_L1;
        paths << install.path + "/appcache/appinfo"_L1;
    }
    applyLibraryWatch(paths);
    countAsLauncher();
}

Steam *Steam::instance()
{
    static auto s = new Steam;
    return s;
}

Steam *Steam::create(QQmlEngine *qml, QJSEngine *js)
{
    return instance();
}

void Steam::launchSteamVR()
{
    const Install *flatpakOnly = nullptr;
    for (const auto &install : std::as_const(m_installs))
    {
        if (!install.hasSteamVR)
            continue;
        if (install.flatpakAppId.isEmpty())
        {
            QDesktopServices::openUrl({"steam://run/250820"_L1});
            return;
        }
        flatpakOnly = &install;
    }
    if (flatpakOnly != nullptr)
    {
        if (!QProcess::startDetached("flatpak"_L1, {"run"_L1, flatpakOnly->flatpakAppId, "steam://run/250820"_L1}))
            qCWarning(SteamLog) << "Could not launch SteamVR through Flatpak Steam";
        return;
    }
    QDesktopServices::openUrl({"steam://run/250820"_L1});
}

std::optional<QString> Steam::launchOptions(const Game *game)
{
    if (!game || game->store() != Game::Store::Steam)
        return std::nullopt;
    const auto *steamGame = dynamic_cast<const SteamGame *>(game);
    const auto install = std::find_if(m_installs.cbegin(), m_installs.cend(), [game, steamGame](const Install &candidate) {
        if (steamGame && !steamGame->steamRoot().isEmpty())
            return candidate.path == steamGame->steamRoot();
        return candidate.flatpakAppId == game->flatpakAppId();
    });
    if (install == m_installs.cend())
        return std::nullopt;

    // The library asks once per game it shows. The watch picks up Steam's writes, so the folders are only looked at
    // again after a pause, in case it missed one.
    auto &config = m_localConfigs[install->path];
    if (!config.checked.isValid() || config.checked.hasExpired(2000))
    {
        // Steam rewrites the file every few minutes while it runs. It is read again only when it has changed.
        const auto file = newestLocalConfig(install->path);
        const QFileInfo info{file};
        if (file.isEmpty())
            config = {};
        else if (config.file != file || config.modified != info.lastModified() || config.size != info.size())
        {
            config = {file, info.lastModified(), info.size(), false, {}};
            config.readable = readLaunchOptions(file, config.launchOptions);
            if (!config.readable)
                qCWarning(SteamLog) << "Could not read launch options from" << file;
            watchLocalConfig(file);
        }
        config.checked.start();
    }
    if (!config.readable)
        return std::nullopt;
    return config.launchOptions.value(game->id());
}

void Steam::watchLocalConfig(const QString &file)
{
    if (m_configWatcher == nullptr)
    {
        m_configWatcher = new QFileSystemWatcher{this};
        m_configChanged = new QTimer{this};
        m_configChanged->setSingleShot(true);
        m_configChanged->setInterval(500);
        connect(m_configChanged, &QTimer::timeout, this, [this] {
            // Steam rewrites the file for every setting it keeps there. Only the launch options are news here.
            bool changed = false;
            for (auto it = m_localConfigs.begin(); it != m_localConfigs.end(); ++it)
            {
                const auto latest = newestLocalConfig(it.key());
                const auto target = latest.isEmpty() ? it.value().file : latest;
                if (target != it.value().file)
                    watchLocalConfig(target);
                const QFileInfo info{target};
                // The watch also fires for the other files Steam keeps in these folders
                if (target == it.value().file && info.lastModified() == it.value().modified &&
                    info.size() == it.value().size)
                {
                    it.value().checked.start();
                    continue;
                }
                LocalConfig now{target, info.lastModified(), info.size(), false, {}};
                now.checked.start();
                now.readable = readLaunchOptions(now.file, now.launchOptions);
                changed = changed || now.file != it.value().file || now.readable != it.value().readable ||
                          now.launchOptions != it.value().launchOptions;
                it.value() = now;
            }
            if (changed)
                emit launchOptionsChanged();
        });

        const auto changed = [this] {
            // Steam replaces the file by renaming a new one over it, which ends the watch on the old one
            for (const auto &watched : std::as_const(m_watchedConfigs))
                if (QFileInfo::exists(watched) && !m_configWatcher->files().contains(watched))
                    m_configWatcher->addPath(watched);
            m_configChanged->start();
        };
        connect(m_configWatcher, &QFileSystemWatcher::fileChanged, this, changed);
        connect(m_configWatcher, &QFileSystemWatcher::directoryChanged, this, changed);
    }

    if (m_watchedConfigs.contains(file))
        return;
    m_watchedConfigs << file;
    m_configWatcher->addPath(file);
    const auto configDir = QFileInfo{file}.absolutePath();
    m_configWatcher->addPath(configDir);
    if (const auto userdataDir = QDir::cleanPath(configDir + "/../.."_L1);
        QFileInfo{userdataDir}.isDir() && !m_configWatcher->directories().contains(userdataDir))
        m_configWatcher->addPath(userdataDir);
}

void Steam::prepareScan()
{
    discover(false);
}

Game *Steam::emptyGame() const
{
    return new SteamGame;
}

void Steam::saveLibrary(QDataStream &out, const QList<Game *> &) const
{
    // Apps with nothing to launch are in here too, so the next start doesn't read those again either. Sorted, so an
    // unchanged library is saved as the same bytes.
    auto identities = m_scannedGames.keys();
    identities.sort();
    out << qint32(identities.size());
    for (const auto &identity : std::as_const(identities))
    {
        const auto scanned = m_scannedGames.value(identity);
        out << identity << scanned.inputs << (scanned.game != nullptr);
        if (scanned.game != nullptr)
            scanned.game->save(out);
    }
}

bool Steam::loadLibrary(QDataStream &in, QList<Game *> &games, bool sameBuild)
{
    // Steam has gone since
    if (m_installs.isEmpty())
        return true;

    QHash<QString, ScannedGame> scannedGames;
    qint32 count = 0;
    in >> count;
    for (qint32 i = 0; i < count && in.status() == QDataStream::Ok; ++i)
    {
        QString identity;
        ScannedGame scanned;
        bool hasGame = false;
        in >> identity >> scanned.inputs >> hasGame;
        if (hasGame)
        {
            games << emptyGame();
            scanned.game = games.constLast();
            scanned.game->load(in);
        }
        // Without its inputs a game is shown, and read again by the scan
        if (!sameBuild)
            scanned.inputs.clear();
        scannedGames.insert(identity, scanned);
    }
    if (in.status() != QDataStream::Ok)
        return false;
    m_scannedGames = std::move(scannedGames);

    for (const auto *game : std::as_const(games))
    {
        const auto root = static_cast<const SteamGame *>(game)->steamRoot();
        const auto install = std::find_if(
            m_installs.begin(), m_installs.end(), [&root](const Install &candidate) { return candidate.path == root; });
        if (install == m_installs.end())
            continue;
        ++install->count;
        if (game->id() == "250820"_L1)
            install->hasSteamVR = m_hasSteamVR = true;
    }
    if (m_hasSteamVR)
        emit hasSteamVRChanged(true);
    emit librariesChanged();
    return true;
}

bool Steam::readLibrary(QList<Game *> &games)
{
    qCDebug(SteamLog) << "Scanning Steam library";
    const bool readEverything = m_readEverything.exchange(false);

    // What one client's scan holds on to until its games are built
    struct Client
    {
        std::shared_ptr<AppInfoVDF> appInfo;
        CompatTools compat;
        ClientLibrary library;
        PrefixIndex prefixes;
        qint64 elapsedMs = 0;
        // Read only when a game is in a library another client also uses
        std::optional<QHash<QString, qint64>> lastPlayed;
    };

    auto installs = m_installs;
    QList<Client> clients(installs.size());
    auto hasSteamVR = false;
    auto waitForAppInfo = false;
    QDateTime appInfoMtime;
    QStringList watchPaths;
    QList<Manifest> installed;

    for (qsizetype i = 0; i < installs.size(); ++i)
    {
        auto &install = installs[i];
        auto &client = clients[i];
        install.count = 0;
        install.hasSteamVR = false;
        // Each client has its own appinfo. The native cache lists owned apps the Flatpak install may not run.
        client.appInfo = holdAppInfo(install.path);
        client.compat = readValveCompatTools(client.appInfo.get());
        readChosenCompatTools(install.path, client.compat);

        QElapsedTimer elapsed;
        elapsed.start();
        client.library = scanSteamClient(install.path, install.flatpakAppId, install.name, true);
        watchPaths += client.library.watchPaths;
        if (client.library.appInfoMtime > appInfoMtime)
            appInfoMtime = client.library.appInfoMtime;
        installed += client.library.manifests;
        for (const auto &library : std::as_const(client.library.libraryPaths))
            client.prefixes.addLibrary(library);
        client.elapsedMs = elapsed.elapsed();
    }

    // A library that both the native and the Flatpak client use has one manifest per game, and each client lists it.
    // Show such a game once. Mods keep their records under the copy's settingsId, so the copy Kaon already has records
    // for stays the one shown. Otherwise the client that played it last wins, and native when neither did. When Kaon
    // has records for both copies, both stay listed: hiding either would leave its mods with no page to manage them.
    const auto copyKey = [](qsizetype client, const QString &appId) { return QString::number(client) + '\n'_L1 + appId; };
    QHash<QString, QList<qsizetype>> byInstallDir;
    for (qsizetype i = 0; i < clients.size(); ++i)
    {
        for (const auto &manifest : std::as_const(clients.at(i).library.manifests))
        {
            auto dir = safeInstallDir(manifest.installDirName) ?
                           canonicalDir(manifest.libraryPath + "/steamapps/common/"_L1 + manifest.installDirName) :
                           QString{};
            if (dir.isEmpty())
                dir = manifest.libraryPath;
            byInstallDir[manifest.appId + '\n'_L1 + dir] << i;
        }
    }
    const auto lastPlayed = [&](qsizetype i, const QString &appId) {
        auto &client = clients[i];
        if (!client.lastPlayed)
        {
            const auto file = newestLocalConfig(installs.at(i).path);
            client.lastPlayed = file.isEmpty() ? QHash<QString, qint64>{} : readLastPlayed(file);
        }
        return client.lastPlayed->value(appId);
    };
    // Same shape as Game::settingsId() for a Steam game
    const auto copySettingsId = [&](qsizetype i, const QString &appId) {
        const auto &flatpak = installs.at(i).flatpakAppId;
        return flatpak.isEmpty() ? appId : flatpak + '/'_L1 + appId;
    };
    QSettings records;
    const auto recordGroups = records.childGroups();
    const auto hasRecords = [&](qsizetype i, const QString &appId) {
        const auto id = copySettingsId(i, appId);
        // The preferred mod and native-VR override are keyed by store as well, as GameStatus spells them, and
        // uevrConfigOwner holds one value per game rather than a group
        if (records.contains("preferredMod/Steam/"_L1 + id) || records.contains("overrideNativeVr/Steam/"_L1 + id) ||
            records.contains("uevrConfigOwner/"_L1 + id))
            return true;
        for (const auto &group : recordGroups)
        {
            records.beginGroup(group + '/'_L1 + id);
            const bool found = !records.childKeys().isEmpty() || !records.childGroups().isEmpty();
            records.endGroup();
            if (found)
                return true;
        }
        return false;
    };
    QSet<QString> sharedCopies;
    // The clients each shown copy stands in for
    QHash<QString, QList<qsizetype>> standsInFor;
    for (auto it = byInstallDir.cbegin(); it != byInstallDir.cend(); ++it)
    {
        const auto &candidates = it.value();
        if (candidates.size() < 2)
            continue;
        const auto appId = it.key().section('\n'_L1, 0, 0);
        if (std::count_if(candidates.cbegin(), candidates.cend(), [&](qsizetype i) { return hasRecords(i, appId); }) > 1)
            continue;
        auto shown = candidates.constFirst();
        for (const auto i : candidates)
        {
            const bool nativeOverFlatpak =
                !installs.at(shown).flatpakAppId.isEmpty() && installs.at(i).flatpakAppId.isEmpty();
            if (const auto records = hasRecords(i, appId), shownRecords = hasRecords(shown, appId); records != shownRecords)
            {
                if (records)
                    shown = i;
                continue;
            }
            const auto played = lastPlayed(i, appId);
            const auto shownPlayed = lastPlayed(shown, appId);
            if (played > shownPlayed || (played == shownPlayed && nativeOverFlatpak))
                shown = i;
        }
        for (const auto i : candidates)
        {
            if (i == shown)
                continue;
            sharedCopies.insert(copyKey(i, appId));
            standsInFor[copyKey(shown, appId)] << i;
        }
    }
    if (!sharedCopies.isEmpty())
        qCInfo(SteamLog) << sharedCopies.size()
                         << "installed apps are in a library more than one Steam client uses. Each is listed once";

    // A Proton build can be removed or come back between two sessions, and nothing in the inputs shows it. Few prefixes are
    // without one, so those games are simply read again.
    QHash<QString, bool> wineExists;
    const auto lostItsWine = [&wineExists](const Game *game) {
        if (game == nullptr || !game->fromLastSession())
            return false;
        const auto wine = game->wineBinary();
        auto known = wineExists.constFind(wine);
        if (known == wineExists.cend())
            known = wineExists.insert(wine, !wine.isEmpty() && QFileInfo{wine}.isFile());
        return !*known && QFileInfo::exists(game->winePrefix());
    };

    QHash<QString, ScannedGame> scannedGames;
    auto kept = 0;
    auto built = 0;
    for (qsizetype i = 0; i < installs.size(); ++i)
    {
        auto &install = installs[i];
        const auto &client = clients.at(i);
        QElapsedTimer elapsed;
        elapsed.start();
        for (const auto &manifest : client.library.manifests)
        {
            // Before what this scan found replaces what the last one did
            if (quitting())
                return false;
            if (sharedCopies.contains(copyKey(i, manifest.appId)))
                continue;

            const auto identity = install.path + '\n'_L1 + manifest.appId;
            const auto previous = m_scannedGames.value(identity);
            bool idOk = false;
            const auto numericId = manifest.appId.toUInt(&idOk);
            const auto sections = idOk && client.appInfo ? client.appInfo->parseApp(numericId) : std::nullopt;
            Game *game = nullptr;
            if (!sections)
            {
                qCWarning(SteamLog) << "No appinfo entry for" << manifest.appId << "under" << install.path;
                waitForAppInfo = true;
                // Steam may be partway through rewriting its cache. Keep what the last scan found until it's back.
                if (previous.game != nullptr)
                {
                    game = previous.game;
                    scannedGames.insert(identity, previous);
                }
            }
            else
            {
                const auto installDir = steamInstallDir(manifest, *sections);
                auto inputs = gameInputs(manifest,
                                         install.path,
                                         client.library.libraryPaths,
                                         installDir,
                                         *sections,
                                         client.compat,
                                         client.prefixes);
                if (!readEverything && !previous.inputs.isEmpty() && previous.inputs == inputs &&
                    !lostItsWine(previous.game))
                {
                    game = previous.game;
                    ++kept;
                }
                else
                {
                    ++built;
                    try
                    {
                        auto *steamGame = new SteamGame{manifest.appId,
                                                        manifest.libraryPath,
                                                        client.library.libraryPaths,
                                                        install.path,
                                                        install.flatpakAppId,
                                                        *sections,
                                                        installDir,
                                                        client.compat,
                                                        manifest,
                                                        client.prefixes,
                                                        nullptr};
                        if (steamGame->isValid())
                            game = steamGame;
                        else
                            delete steamGame;
                    }
                    catch (const std::exception &e)
                    {
                        qCWarning(SteamLog) << "Failure while reading Steam app" << manifest.appId << e.what();
                        continue;
                    }
                }
                // Apps without a launch option are remembered too, so they aren't read again either
                scannedGames.insert(identity, {std::move(inputs), game});
            }
            if (game == nullptr)
                continue;

            games.push_back(game);
            ++install.count;
            if (manifest.appId == "250820"_L1)
            {
                install.hasSteamVR = true;
                hasSteamVR = true;
                for (const auto other : standsInFor.value(copyKey(i, manifest.appId)))
                    installs[other].hasSteamVR = true;
            }
        }
        qCInfo(SteamLog) << install.name << "scanned" << client.library.libraryPaths.size() << "libraries and"
                         << client.library.manifests.size() << "installed apps in" << client.elapsedMs + elapsed.elapsed()
                         << "ms";
    }
    if (!m_scannedGames.isEmpty())
        qCInfo(SteamLog) << "Rescan kept" << kept << "unchanged Steam apps and read" << built << "again";

    // The cache is only needed while scanning, and it grows with the account's history
    for (auto &client : clients)
        client.appInfo.reset();
#ifdef __GLIBC__
    // glibc keeps freed memory in this worker thread's arena, where nothing else is likely to reuse it
    malloc_trim(0);
#endif

    QStringList signatures;
    for (const auto &manifest : installed)
        signatures << manifestSignature(manifest);
    signatures.sort();

    m_scannedInstalls = installs;
    m_scannedSteamVR = hasSteamVR;
    m_scannedWaitForAppInfo = waitForAppInfo;
    m_scannedSignature = signatures.join(QChar{0x1e});
    m_scannedAppInfoMtime = appInfoMtime;
    m_scannedWatchPaths = watchPaths;
    m_scannedWatchPaths.removeDuplicates();
    // Last, so nothing can throw after it: Store deletes the new games of a scan that fails
    QMutexLocker lock{&m_scannedGamesMutex};
    m_scannedGames = std::move(scannedGames);
    return true;
}

std::function<Store::GameCheck()> Steam::gameCheck(const Game *game)
{
    const auto appId = game->id();
    const auto steamRoot = static_cast<const SteamGame *>(game)->steamRoot();
    QByteArray inputs;
    if (!m_readEverything)
    {
        QMutexLocker lock{&m_scannedGamesMutex};
        // A scan that is about to publish may already have another object here, with inputs to match
        if (const auto scanned = m_scannedGames.value(steamRoot + '\n'_L1 + appId); scanned.game == game)
            inputs = scanned.inputs;
    }

    // The same steps as in readLibrary(), for one app
    return [appId,
            steamRoot,
            inputs,
            flatpakAppId = game->flatpakAppId(),
            wine = game->wineBinary(),
            prefix = game->winePrefix()]() -> GameCheck {
        const auto appInfo = holdAppInfo(steamRoot);
        bool idOk = false;
        const auto numericId = appId.toUInt(&idOk);
        const auto sections = idOk && appInfo ? appInfo->parseApp(numericId) : std::nullopt;
        if (!sections)
            return {};

        QStringList libraryPaths;
        PrefixIndex prefixes;
        std::optional<Manifest> manifest;
        for (const auto &library : findLibraries(steamRoot, flatpakAppId, false))
        {
            libraryPaths << library.path;
            prefixes.addApp(library.path, appId);
            auto found = readManifest(library.path + "/steamapps/appmanifest_"_L1 + appId + ".acf"_L1, library.path);
            if (found && found->appId == appId && isInstalled(*found) && (!manifest || isBetterManifest(*found, *manifest)))
                manifest = std::move(found);
        }
        // Uninstalled, or listed in a way only a scan of everything makes sense of
        if (!manifest)
            return {};

        auto compat = readValveCompatTools(appInfo.get(), false);
        readChosenCompatTools(steamRoot, compat, false);
        const auto installDir = steamInstallDir(*manifest, *sections);
        // See lostItsWine in readLibrary()
        const bool lostItsWine = (wine.isEmpty() || !QFileInfo{wine}.isFile()) && QFileInfo::exists(prefix);
        if (!inputs.isEmpty() && !lostItsWine &&
            inputs == gameInputs(*manifest, steamRoot, libraryPaths, installDir, *sections, compat, prefixes))
            return {.unchanged = true};

        auto now = std::make_unique<SteamGame>(appId,
                                               manifest->libraryPath,
                                               libraryPaths,
                                               steamRoot,
                                               flatpakAppId,
                                               *sections,
                                               installDir,
                                               compat,
                                               *manifest,
                                               prefixes,
                                               nullptr);
        if (!now->isValid())
            return {};
        return {.game = now.release()};
    };
}

void Steam::gameReplaced(const Game *previous, Game *now, bool sameState)
{
    QMutexLocker lock{&m_scannedGamesMutex};
    for (auto &scanned : m_scannedGames)
    {
        if (scanned.game != previous)
            continue;
        scanned.game = now;
        if (!sameState)
            scanned.inputs.clear();
    }
}

void Steam::finishScan()
{
    m_installs = m_scannedInstalls;
    m_hasSteamVR = m_scannedSteamVR;
    m_waitForAppInfo = m_scannedWaitForAppInfo;
    m_librarySignature = m_scannedSignature;
    m_appInfoMtime = m_scannedAppInfoMtime;
    m_watchPaths = m_scannedWatchPaths;
    applyLibraryWatch(m_watchPaths);
    emit hasSteamVRChanged(m_hasSteamVR);
    emit librariesChanged();
}

void Steam::ensureLibraryWatch()
{
    if (m_libraryWatcher != nullptr)
        return;
    m_libraryWatcher = new QFileSystemWatcher{this};
    connect(m_libraryWatcher, &QFileSystemWatcher::directoryChanged, this, &Steam::onLibraryChanged);
    connect(m_libraryWatcher, &QFileSystemWatcher::fileChanged, this, &Steam::onLibraryChanged);
    m_libraryRefresh = new QTimer{this};
    m_libraryRefresh->setSingleShot(true);
    m_libraryRefresh->setInterval(2000);
    connect(m_libraryRefresh, &QTimer::timeout, this, &Steam::refreshLibrary);
}

void Steam::applyLibraryWatch(const QStringList &paths)
{
    ensureLibraryWatch();
    const QSignalBlocker blocker{m_libraryWatcher};
    const auto current = m_libraryWatcher->files() + m_libraryWatcher->directories();
    if (!current.isEmpty())
        m_libraryWatcher->removePaths(current);

    QStringList add;
    for (const auto &path : paths)
        if (QFileInfo::exists(path) && !add.contains(path))
            add << path;
    if (!add.isEmpty())
        m_libraryWatcher->addPaths(add);
}

void Steam::onLibraryChanged(const QString &path)
{
    // Steam replaces these files by renaming over them, which drops the watch.
    if (!path.isEmpty() && QFileInfo::exists(path))
    {
        const auto watched = m_libraryWatcher->files() + m_libraryWatcher->directories();
        if (!watched.contains(path))
            m_libraryWatcher->addPath(path);
    }
    m_libraryDirty = true;
    if (!m_libraryRefresh->isActive())
        m_libraryRefresh->start();
}

void Steam::refreshLibrary()
{
    if (scanning() || m_libraryChecking)
    {
        m_libraryRefresh->start();
        return;
    }

    for (const auto &path : std::as_const(m_watchPaths))
    {
        if (!QFileInfo::exists(path))
            continue;
        const auto watched = m_libraryWatcher->files() + m_libraryWatcher->directories();
        if (!watched.contains(path))
            m_libraryWatcher->addPath(path);
    }

    if (!m_libraryDirty)
        return;
    m_libraryDirty = false;
    m_libraryChecking = true;

    const auto installs = m_installs;
    const auto expectedSignature = m_librarySignature;
    const auto waitForAppInfo = m_waitForAppInfo;
    const auto previousAppInfoMtime = m_appInfoMtime;
    // Probe manifests off the UI thread so large Steam libraries never stall the interface.
    (void)QtConcurrent::run([this, installs, expectedSignature, waitForAppInfo, previousAppInfoMtime] {
        QList<Manifest> installed;
        QDateTime appInfoMtime;
        for (const auto &install : installs)
        {
            const auto scanned = scanSteamClient(install.path, install.flatpakAppId, install.name, false);
            installed += scanned.manifests;
            if (scanned.appInfoMtime > appInfoMtime)
                appInfoMtime = scanned.appInfoMtime;
        }
        QStringList signatures;
        for (const auto &manifest : installed)
            signatures << manifestSignature(manifest);
        signatures.sort();
        const auto signature = signatures.join(QChar{0x1e});
        // A game can be on disk before its launch config lands in appinfo.vdf. Reload once that file moves.
        const bool appInfoArrived = waitForAppInfo && appInfoMtime.isValid() && appInfoMtime != previousAppInfoMtime;
        const bool needsRescan = signature != expectedSignature || appInfoArrived;
        QMetaObject::invokeMethod(
            this,
            [this, needsRescan] {
                m_libraryChecking = false;
                if (needsRescan)
                    scanStore();
                else if (m_libraryDirty)
                    m_libraryRefresh->start();
            },
            Qt::QueuedConnection);
    });
}

#include "Steam.moc"
