#include "Steam.h"

#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QLoggingCategory>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalBlocker>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QtConcurrentRun>

#include <algorithm>
#include <optional>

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

    CompatTools readValveCompatTools(AppInfoVDF *library)
    {
        CompatTools compat;
        if (!library)
            return compat;
        const auto sections = library->parseApp(SteamPlayManifests);
        if (!sections)
        {
            qCWarning(SteamLog) << "No Steam Play manifests in appinfo cache. Only compatibility tools chosen in a game's"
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

        qCInfo(SteamLog) << "Steam Play manifests list" << compat.tools.size() << "compatibility tool names and"
                         << compat.valveDefaults.size() << "per-game defaults";
        return compat;
    }

    void readChosenCompatTools(const QString &steamRoot, CompatTools &compat)
    {
        const auto path = steamRoot + "/config/config.vdf"_L1;
        std::ifstream file{path.toStdString()};
        bool parsed = false;
        const auto config = file.is_open() ? tyti::vdf::read(file, &parsed) : tyti::vdf::object{};
        if (!parsed)
        {
            qCWarning(SteamLog) << "Could not read" << path << "- compatibility tools chosen in Steam will not be detected";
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
        qCInfo(SteamLog) << path << "sets a compatibility tool for" << compat.chosen.size() - compat.chosen.contains("0"_L1)
                         << "games, default" << compat.chosen.value("0"_L1, "unset"_L1);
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

    // Paths come from every library index Steam has used. Which games are installed comes from
    // appmanifest_*.acf, which Steam rewrites as a download starts, finishes, or is removed.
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

        QHash<QString, LibraryRoot> libraries;
        addLibrary(libraries, steamRoot, {}, flatpakAppId, steamRoot);
        for (const auto &index : {indexes.at(0), indexes.at(1)})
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

        auto acfCount = 0;
        QHash<QString, Manifest> best;
        const auto consider = [&](Manifest manifest) {
            const auto existing = best.constFind(manifest.appId);
            if (existing == best.cend() || manifestRank(manifest) > manifestRank(*existing) ||
                (manifestRank(manifest) == manifestRank(*existing) && manifest.lastUpdated > existing->lastUpdated))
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

    // False when the file isn't the text VDF it should be
    bool readLaunchOptions(const QString &localConfig, QHash<QString, QString> &options)
    {
        const auto root = readTextVdf(localConfig);
        if (!root)
            return false;

        // UserLocalConfigStore > Software > Valve > Steam > apps > <app id>. The capitalization has changed over time.
        const tyti::vdf::object *node = &*root;
        for (const auto name : {"Software"_L1, "Valve"_L1, "Steam"_L1, "apps"_L1})
        {
            const auto child = std::find_if(node->childs.cbegin(), node->childs.cend(), [name](const auto &entry) {
                return entry.second && QString::fromStdString(entry.first).compare(name, Qt::CaseInsensitive) == 0;
            });
            if (child == node->childs.cend())
                return true;
            node = child->second.get();
        }

        for (const auto &[appId, app] : node->childs)
            if (app)
                options.insert(QString::fromStdString(appId), vdfAttrib(*app, "LaunchOptions"_L1));
        return true;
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
            if (!QFileInfo{entry.filePath() + "/pfx"_L1}.isDir())
                continue;
            apps.insert(entry.fileName(), {entry.filePath(), QFileInfo{entry.filePath() + "/version"_L1}.lastModified()});
        }
    }

    // installDrive wins a tie, matching the old search that started there and kept the first equal mtime.
    QString newest(const QString &appId, const QString &installDrive, const QStringList &libraries) const
    {
        QStringList drives{installDrive};
        for (const auto &library : libraries)
            if (!drives.contains(library))
                drives << library;

        QString found;
        QDateTime last;
        for (const auto &drive : std::as_const(drives))
        {
            const auto library = m_byLibrary.constFind(drive);
            if (library == m_byLibrary.cend())
                continue;
            const auto hit = library->constFind(appId);
            if (hit == library->cend())
                continue;
            if (found.isEmpty() || hit->used > last)
            {
                found = hit->compatdata;
                last = hit->used;
            }
        }
        return found;
    }

private:
    QHash<QString, QHash<QString, PrefixHit>> m_byLibrary;
};

class SteamGame : public Game
{
    Q_OBJECT

public:
    SteamGame(const QString &steamId,
              const QString &steamDrive,
              const QStringList &libraries,
              const QString &steamRoot,
              const QString &flatpakAppId,
              AppInfoVDF *appInfo,
              const CompatTools &compat,
              const Manifest &manifest,
              const PrefixIndex &prefixes,
              bool *missingAppInfo,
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
        if (safeInstallDir(manifest.installDirName))
            m_installDir = steamDrive + "/steamapps/common/"_L1 + manifest.installDirName;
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

        bool idOk = false;
        const auto numericId = m_id.toUInt(&idOk);
        {
            const auto sections = idOk && appInfo ? appInfo->parseApp(numericId) : std::nullopt;
            if (!sections)
            {
                qCWarning(SteamLog) << "No appinfo entry for" << m_id << "under" << steamRoot;
                if (missingAppInfo != nullptr)
                    *missingAppInfo = true;
                return;
            }

            // Binary VDF sections are appended in post-order (appinfo.config.launch.* before appinfo.config),
            // so resolve installdir from appinfo.config (falling back to appinfo.common) before launch entries.
            if (m_installDir.isEmpty())
            {
                QString fallbackDir;
                for (const auto &section : *sections)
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
                        {
                            m_installDir = steamDrive + "/steamapps/common/"_L1 + candidate;
                            break;
                        }
                        if (fallbackDir.isEmpty())
                            fallbackDir = steamDrive + "/steamapps/common/"_L1 + candidate;
                    }
                    if (!m_installDir.isEmpty())
                        break;
                }
                if (m_installDir.isEmpty() && !fallbackDir.isEmpty())
                    m_installDir = fallbackDir;
            }

            for (const auto &section : *sections)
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
                    LaunchOption lo = m_executables.value(id);
                    bool hasExecutable = !lo.executable.isEmpty();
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
                    if (hasExecutable)
                        m_executables[id] = lo;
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

        detectWindowsBuild(compat);
        detectGameEngine();
        detectArchitectures();
        detectAnticheat();

        m_valid = m_executables.size() > 0;
    }

    Store store() const override { return Store::Steam; }

    void launch() const override
    {
        qCInfo(SteamLog) << "Launching" << m_id;
        const auto url = "steam://launch/"_L1 + m_id;
        if (m_flatpakAppId.isEmpty())
            QDesktopServices::openUrl(url);
        else if (!QProcess::startDetached("flatpak"_L1, {"run"_L1, m_flatpakAppId, url}))
            qCWarning(SteamLog) << "Could not launch" << m_id << "through Flatpak Steam";
    }

    QString steamRoot() const { return m_steamRoot; }

private:
    QString m_steamRoot;

    void findPrefix(const QString &steamRoot,
                    const QString &steamDrive,
                    const QStringList &libraries,
                    const PrefixIndex &prefixes)
    {
        // The prefix is normally in the library the game is installed to, but that isn't guaranteed.
        // prefixes lists the one Proton ran in most recently; it rewrites the version file on each launch.
        const auto compatdata = prefixes.newest(m_id, steamDrive, libraries);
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

    const auto file = newestLocalConfig(install->path);
    if (file.isEmpty())
        return std::nullopt;

    // Steam rewrites the file every few minutes while it runs. It is read again only when it has changed.
    auto &config = m_localConfigs[install->path];
    const QFileInfo info{file};
    if (config.file != file || config.modified != info.lastModified() || config.size != info.size())
    {
        config = {file, info.lastModified(), info.size(), false, {}};
        config.readable = readLaunchOptions(file, config.launchOptions);
        if (!config.readable)
            qCWarning(SteamLog) << "Could not read launch options from" << file;
        watchLocalConfig(file);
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
                LocalConfig now{target, info.lastModified(), info.size(), false, {}};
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

bool Steam::readLibrary(QList<Game *> &games)
{
    qCDebug(SteamLog) << "Scanning Steam library";

    auto installs = m_installs;
    auto hasSteamVR = false;
    auto waitForAppInfo = false;
    QDateTime appInfoMtime;
    QStringList watchPaths;
    QList<Manifest> installed;

    for (auto &install : installs)
    {
        install.count = 0;
        install.hasSteamVR = false;
        // Each client has its own appinfo. The native cache lists owned apps the Flatpak install may not run.
        auto *appInfo = AppInfoVDF::loadForSteamRoot(install.path);
        auto compat = readValveCompatTools(appInfo);
        readChosenCompatTools(install.path, compat);

        QElapsedTimer elapsed;
        elapsed.start();
        const auto scanned = scanSteamClient(install.path, install.flatpakAppId, install.name, true);
        watchPaths += scanned.watchPaths;
        if (scanned.appInfoMtime > appInfoMtime)
            appInfoMtime = scanned.appInfoMtime;
        installed += scanned.manifests;

        PrefixIndex prefixes;
        for (const auto &library : scanned.libraryPaths)
            prefixes.addLibrary(library);

        for (const auto &manifest : scanned.manifests)
        {
            try
            {
                auto missingAppInfo = false;
                auto *game = new SteamGame{manifest.appId,
                                           manifest.libraryPath,
                                           scanned.libraryPaths,
                                           install.path,
                                           install.flatpakAppId,
                                           appInfo,
                                           compat,
                                           manifest,
                                           prefixes,
                                           &missingAppInfo,
                                           nullptr};
                if (missingAppInfo)
                    waitForAppInfo = true;
                if (game->isValid())
                {
                    games.push_back(game);
                    ++install.count;
                    if (game->id() == "250820"_L1)
                    {
                        install.hasSteamVR = true;
                        hasSteamVR = true;
                    }
                }
                else
                    delete game;
            }
            catch (const std::exception &e)
            {
                qCWarning(SteamLog) << "Failure while reading Steam app" << manifest.appId << e.what();
            }
        }
        qCInfo(SteamLog) << install.name << "scanned" << scanned.libraryPaths.size() << "libraries and"
                         << scanned.manifests.size() << "installed apps in" << elapsed.elapsed() << "ms";
    }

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
    return true;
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
