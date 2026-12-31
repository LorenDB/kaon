#include "Heroic.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <QThreadPool>
#include <QUrl>
#include <QVariant>
#include <QtConcurrent>

#include "DownloadManager.h"
#include "Flatpak.h"

Q_LOGGING_CATEGORY(HeroicLog, "heroic")

namespace
{
    QJsonArray amazonLibraryCache;
    QJsonObject gogApiInfoCache;
}

class HeroicGame : public Game
{
    Q_OBJECT

public:
    enum SubStore
    {
        Epic,
        GOG,
        Amazon,
        Sideload,
    };

    HeroicGame() = default;

    HeroicGame(SubStore store,
               const QJsonObject &json,
               const QString &heroicRoot,
               const QString &flatpakAppId,
               QObject *parent = nullptr)
        : Game{parent}
    {
        m_flatpakAppId = flatpakAppId;
        // Heroic's names for the tools that run each store's games, as heroic://launch/<runner>/<appName> takes them
        switch (store)
        {
        case SubStore::Epic:
            m_runner = "legendary"_L1;
            break;
        case SubStore::GOG:
            m_runner = "gog"_L1;
            break;
        case SubStore::Amazon:
            m_runner = "nile"_L1;
            break;
        case SubStore::Sideload:
            m_runner = "sideload"_L1;
            break;
        }
        const auto toHost = [flatpakAppId](const QString &path) { return Flatpak::hostPath(flatpakAppId, path); };
        const auto resolveExe = [this, &toHost](const QString &exe) {
            return QFileInfo{exe}.isAbsolute() ? toHost(exe) : resolveWindowsPath(m_installDir, exe);
        };
        Platform defaultPlatform = Platform::Windows;

        if (store == SubStore::Epic)
        {
            m_id = json["app_name"_L1].toString();
            m_name = json["title"_L1].toString();
            m_installDir = toHost(json["install_path"_L1].toString());
            m_type = AppType::Game;

            // Platform detection code at Heroic:
            // https://github.com/Heroic-Games-Launcher/HeroicGamesLauncher/blob/d2f0ed1c3929c78fc35b58e54bad1ccdfd5d8ed8/src/common/types/legendary.ts#L6
            // (check for updated version if Epic ever adds Linux support, I guess)
            // We are skipping Android and iOS for now, but can add those if it ever becomes a problem
            if (const auto platform = json["platform"].toString(); platform == "Windows"_L1 || platform == "Win32"_L1)
                defaultPlatform = Platform::Windows;
            else if (platform == "Mac"_L1)
                defaultPlatform = Platform::MacOS;

            if (const auto rawExe = json["executable"_L1].toString(); !rawExe.isEmpty())
            {
                LaunchOption lo;
                lo.executable = resolveWindowsPath(m_installDir, rawExe);
                lo.platform = defaultPlatform;
                if (QFileInfo{lo.executable}.isFile())
                    m_executables[m_executables.size()] = lo;
            }

            if (QFile metadataFile{heroicRoot + "/legendaryConfig/legendary/metadata/%1.json"_L1.arg(m_id)};
                metadataFile.open(QIODevice::ReadOnly))
            {
                const auto metadata = QJsonDocument::fromJson(metadataFile.readAll());

                for (const auto &image : metadata["metadata"_L1]["keyImages"_L1].toArray())
                {
                    const auto url = image["url"_L1].toString();
                    if (url.isEmpty())
                        continue;
                    if (image["type"_L1] == "DieselGameBox"_L1)
                        m_heroImage = "image://heroic-image/"_L1 + url;
                    else if (image["type"_L1] == "DieselGameBoxTall"_L1)
                        m_cardImage = "image://heroic-image/"_L1 + url;
                }
            }
        }
        else if (store == SubStore::GOG)
        {
            m_id = json["appName"_L1].toString();
            m_installDir = toHost(json["install_path"_L1].toString());
            // Installed GOG titles are games. Leaving this at Other hid them: the library's default
            // filter is Game and Demo, and the primary play task is often the launcher, not "game".
            m_type = AppType::Game;
            m_name = json["title"_L1].toString();

            Platform platform = Platform::Windows;
            if (const auto p = json["platform"].toString().toLower(); p == "osx"_L1)
                platform = Platform::MacOS;
            else if (p == "linux"_L1)
                platform = Platform::Linux;
            defaultPlatform = platform;

            const auto loadGogInfo = [&](const QString &infoPath) {
                QFile gogGameInfo{infoPath};
                if (!gogGameInfo.open(QIODevice::ReadOnly))
                    return false;

                const auto info = QJsonDocument::fromJson(gogGameInfo.readAll()).object();
                QList<LaunchOption> primaryTasks;
                QList<LaunchOption> otherTasks;
                for (const auto &entry : info["playTasks"_L1].toArray())
                {
                    const auto type = entry["type"_L1].toString();
                    if (!type.isEmpty() && type.compare("FileTask"_L1, Qt::CaseInsensitive) != 0)
                        continue;
                    if (entry["category"_L1].toString().compare("document"_L1, Qt::CaseInsensitive) == 0)
                        continue;
                    const auto path = entry["path"_L1].toString();
                    if (path.isEmpty())
                        continue;

                    auto exePath = resolveExe(path);
                    if (!QFileInfo{exePath}.isFile())
                    {
                        if (const auto workingDir = entry["workingDir"_L1].toString(); !workingDir.isEmpty())
                        {
                            const auto inWorkingDir = resolveWindowsPath(resolveWindowsPath(m_installDir, workingDir), path);
                            if (QFileInfo{inWorkingDir}.isFile())
                                exePath = inWorkingDir;
                        }
                    }
                    if (!QFileInfo{exePath}.isFile())
                        continue;

                    LaunchOption lo;
                    lo.executable = exePath;
                    lo.platform = platform;
                    if (entry["isPrimary"_L1].toBool())
                        primaryTasks << lo;
                    else
                        otherTasks << lo;
                }
                const bool added = !primaryTasks.isEmpty() || !otherTasks.isEmpty();
                for (const auto &lo : primaryTasks)
                    m_executables[m_executables.size()] = lo;
                for (const auto &lo : otherTasks)
                    m_executables[m_executables.size()] = lo;

                if (added || m_name.isEmpty())
                {
                    if (const auto name = info["name"_L1].toString(); !name.isEmpty())
                        m_name = name;
                }
                return added;
            };

            const auto primaryInfo = platform == Platform::MacOS ?
                                         "%1/Contents/Resources/goggame-%2.info"_L1.arg(m_installDir, m_id) :
                                         "%1/goggame-%2.info"_L1.arg(m_installDir, m_id);
            if (!loadGogInfo(primaryInfo))
            {
                // DLC .info files have no playTasks, so keep checking until one yields an executable.
                const auto matches = QDir{m_installDir}.entryList({"goggame-*.info"_L1}, QDir::Files);
                for (const auto &match : matches)
                {
                    const auto candidate = m_installDir + '/'_L1 + match;
                    if (candidate == primaryInfo)
                        continue;
                    if (loadGogInfo(candidate))
                        break;
                }
            }

            if (m_executables.isEmpty())
            {
                if (const auto exe = json["executable"_L1].toString(); !exe.isEmpty())
                {
                    LaunchOption lo;
                    lo.executable = resolveExe(exe);
                    lo.platform = platform;
                    m_executables[m_executables.size()] = lo;
                }
            }

            // Linux-native GOG installs have no goggame-*.info and Heroic leaves executable empty;
            // gogdl launches start.sh directly.
            if (m_executables.isEmpty() && platform == Platform::Linux)
            {
                if (const auto startSh = m_installDir + "/start.sh"_L1; QFileInfo::exists(startSh))
                {
                    LaunchOption lo;
                    lo.executable = startSh;
                    lo.platform = Platform::Linux;
                    m_executables[m_executables.size()] = lo;
                }
            }

            if (m_executables.isEmpty())
                qCDebug(HeroicLog) << "No GOG launch executable found in metadata for" << m_id << "under" << m_installDir;

            if (!gogApiInfoCache.isEmpty())
            {
                const auto storeCache = gogApiInfoCache.value("gog_%1"_L1.arg(m_id));
                const auto formatGogUrl = [](QString raw) -> QString {
                    if (raw.isEmpty())
                        return {};
                    return "image://heroic-image/"_L1 +
                           raw.replace("{formatter}"_L1, ""_L1).replace("{ext}"_L1, "jpg"_L1);
                };

                m_cardImage = formatGogUrl(storeCache["game"_L1]["vertical_cover"_L1]["url_format"_L1].toString());
                m_heroImage = formatGogUrl(storeCache["game"_L1]["logo"_L1]["url_format"_L1].toString());
                m_icon = formatGogUrl(storeCache["game"_L1]["square_icon"_L1]["url_format"_L1].toString());
                if (m_name.isEmpty())
                    m_name = storeCache["game"_L1]["title"_L1].toString();
            }

            if (m_name.isEmpty())
            {
                if (QFile gameinfo{m_installDir + "/gameinfo"_L1}; gameinfo.open(QIODevice::ReadOnly | QIODevice::Text))
                    m_name = QString::fromUtf8(gameinfo.readLine()).trimmed();
            }
            if (m_name.isEmpty() && !m_installDir.isEmpty())
                m_name = QFileInfo{m_installDir}.fileName();
        }
        else if (store == SubStore::Amazon)
        {
            m_id = json["id"_L1].toString();
            m_installDir = toHost(json["path"_L1].toString());
            m_type = AppType::Game;

            if (const auto it =
                    std::find_if(amazonLibraryCache.cbegin(),
                                 amazonLibraryCache.cend(),
                                 [this](const QJsonValueConstRef v) { return v["product"_L1]["id"_L1] == m_id; });
                it != amazonLibraryCache.cend())
            {
                const auto info = it->toObject();
                const auto &product = info["product"_L1];

                m_name = product["title"_L1].toString();

                if (const auto iconUrl = product["productDetail"_L1]["iconUrl"_L1].toString(); !iconUrl.isEmpty())
                    m_cardImage = "image://heroic-image/"_L1 + iconUrl;
                if (const auto bgUrl = product["productDetail"_L1]["details"_L1]["backgroundUrl2"_L1].toString();
                    !bgUrl.isEmpty())
                    m_heroImage = "image://heroic-image/"_L1 + bgUrl;
            }
            if (m_name.isEmpty() && !m_installDir.isEmpty())
                m_name = QFileInfo{m_installDir}.fileName();

            if (QFile fuelJson{m_installDir + "/fuel.json"_L1}; fuelJson.open(QIODevice::ReadOnly))
            {
                const auto fuel = QJsonDocument::fromJson(fuelJson.readAll());
                if (const auto cmd = fuel["Main"_L1]["Command"_L1].toString(); !cmd.isEmpty())
                {
                    LaunchOption lo;
                    lo.platform = Platform::Windows;
                    lo.executable = resolveWindowsPath(m_installDir, cmd);
                    if (QFileInfo{lo.executable}.isFile())
                        m_executables[0] = lo;
                }
            }
        }
        else if (store == SubStore::Sideload)
        {
            m_id = json["app_name"_L1].toString();
            m_name = json["title"_L1].toString();
            m_type = AppType::Game;

            const auto installObj = json["install"_L1].toObject();
            Platform platform = Platform::Windows;
            if (const auto p = installObj["platform"_L1].toString().toLower(); p == "linux"_L1)
                platform = Platform::Linux;
            else if (p == "mac"_L1 || p == "osx"_L1)
                platform = Platform::MacOS;
            defaultPlatform = platform;

            const auto rawExe = installObj["executable"_L1].toString();
            const auto exe = rawExe.isEmpty() ? QString{} : toHost(rawExe);
            if (!exe.isEmpty())
            {
                LaunchOption lo;
                lo.executable = exe;
                lo.platform = platform;
                m_executables[m_executables.size()] = lo;
            }

            const auto rawFolder = json["folder_name"_L1].toString();
            m_installDir =
                !rawFolder.isEmpty() ? toHost(rawFolder) : (!exe.isEmpty() ? QFileInfo{exe}.absolutePath() : QString{});

            // Heroic sets folder_name to dirname(executable) for sideloaded apps. If the user pointed it at an
            // Unreal Shipping binary under <Root>/<Project>/Binaries/Win{64,32}, walk up to <Root> so engine
            // and layout detection can see Engine/Binaries.
            if (QDir dir{m_installDir}; (dir.dirName().compare("Win64"_L1, Qt::CaseInsensitive) == 0 ||
                                         dir.dirName().compare("Win32"_L1, Qt::CaseInsensitive) == 0) &&
                                        dir.cdUp() && dir.dirName().compare("Binaries"_L1, Qt::CaseInsensitive) == 0 &&
                                        dir.cdUp() && dir.cdUp() && QFileInfo{dir.filePath("Engine/Binaries"_L1)}.isDir())
                m_installDir = dir.absolutePath();

            const auto toImageSource = [&toHost](const QString &art) -> QString {
                if (art.isEmpty())
                    return {};
                if (art.startsWith("http://"_L1) || art.startsWith("https://"_L1))
                    return "image://heroic-image/"_L1 + art;
                if (art.startsWith("file://"_L1))
                    return art;
                const auto host = toHost(art);
                if (QFileInfo::exists(host))
                    return QUrl::fromLocalFile(host).toString();
                return {};
            };

            const auto square = toImageSource(json["art_square"_L1].toString());
            const auto cover = toImageSource(json["art_cover"_L1].toString());
            m_cardImage = !square.isEmpty() ? square : cover;
            m_heroImage = !cover.isEmpty() ? cover : square;
        }

        // Kinda weird to have this here, but it doesn't work well anywhere else
        qCDebug(HeroicLog) << "Creating game:" << m_id;

        // Common to all substores: per-game GamesConfig/<id>.json overrides Heroic's global config.json defaults.
        QJsonObject installationInfo;
        if (QFile gamesConfig{heroicRoot + "/GamesConfig/%1.json"_L1.arg(m_id)}; gamesConfig.open(QIODevice::ReadOnly))
            installationInfo = QJsonDocument::fromJson(gamesConfig.readAll())[m_id].toObject();

        QJsonObject defaultSettings;
        if (QFile globalConfig{heroicRoot + "/config.json"_L1}; globalConfig.open(QIODevice::ReadOnly))
            defaultSettings = QJsonDocument::fromJson(globalConfig.readAll())["defaultSettings"_L1].toObject();

        if (const auto targetExe = installationInfo["targetExe"_L1].toString(); !targetExe.isEmpty())
        {
            LaunchOption lo;
            lo.executable = resolveExe(targetExe);
            lo.platform = defaultPlatform;
            if (QFileInfo{lo.executable}.isFile())
            {
                QMap<int, LaunchOption> reordered;
                reordered[0] = lo;
                for (const auto &existing : std::as_const(m_executables))
                {
                    if (existing.executable != lo.executable)
                        reordered[reordered.size()] = existing;
                }
                m_executables = reordered;
                if (m_installDir.isEmpty())
                    m_installDir = QFileInfo{lo.executable}.absolutePath();
            }
        }

        auto wineVersion = installationInfo["wineVersion"_L1].toObject();
        if (wineVersion["bin"_L1].toString().isEmpty())
            wineVersion = defaultSettings["wineVersion"_L1].toObject();

        auto sandboxPrefix = installationInfo["winePrefix"_L1].toString();
        if (sandboxPrefix.isEmpty())
        {
            // Heroic makes a game's own prefix in the folder for prefixes, named after its title without the characters
            // its removeSpecialcharacters() drops: "HOT WHEELS UNLEASHED™" gets .../HOT WHEELS UNLEASHED. Older configs
            // only have defaultWinePrefix, which Heroic reads as that folder. A game with no prefix of its own runs in
            // the shared one, defaultSettings' winePrefix.
            auto prefixesDir = defaultSettings["defaultWinePrefixDir"_L1].toString();
            if (prefixesDir.isEmpty())
                prefixesDir = defaultSettings["defaultWinePrefix"_L1].toString();
            static const auto dropped = u":|/*?<>\\&{}%$@`!™+'\"®"_s;
            auto folderName = m_name.isEmpty() ? m_id : m_name;
            folderName.removeIf([](QChar c) { return dropped.contains(c); });
            const auto perGame = QDir::cleanPath(prefixesDir + '/'_L1 + folderName);
            if (!prefixesDir.isEmpty() && !folderName.isEmpty() && QFileInfo::exists(toHost(perGame)))
                sandboxPrefix = perGame;
            else if (const auto shared = defaultSettings["winePrefix"_L1].toString(); !shared.isEmpty())
                sandboxPrefix = QDir::cleanPath(shared);
            else if (!prefixesDir.isEmpty())
                sandboxPrefix = QDir::cleanPath(prefixesDir);
        }
        else
        {
            sandboxPrefix = QDir::cleanPath(sandboxPrefix);
        }

        auto sandboxBinary = wineVersion["bin"_L1].toString();
        if (!sandboxPrefix.isEmpty() || !sandboxBinary.isEmpty())
        {
            const bool isProton = wineVersion["type"_L1].toString().compare("proton"_L1, Qt::CaseInsensitive) == 0 ||
                                  sandboxBinary.endsWith("/proton"_L1);

            m_winePrefix = Flatpak::hostPath(m_flatpakAppId, sandboxPrefix);
            // Heroic stores STEAM_COMPAT_DATA_PATH in winePrefix for Proton games; Proton creates
            // the actual Wine prefix (system.reg, drive_c/) inside <winePrefix>/pfx.
            if (isProton && !sandboxPrefix.isEmpty() && !sandboxPrefix.endsWith("/pfx"_L1))
            {
                sandboxPrefix += "/pfx"_L1;
                m_winePrefix += "/pfx"_L1;
            }
            m_wineBinary = Flatpak::hostPath(m_flatpakAppId, sandboxBinary);

            qCDebug(HeroicLog) << "Found Wine prefix for" << m_name << "at" << m_winePrefix;

            // Launching Proton's wrapper directly does not work, so use the Wine binary it ships.
            // The sandbox path keeps the launcher's original spelling; only the host copy is rewritten.
            static constexpr auto protonSuffix = "/proton"_L1;
            if (sandboxBinary.endsWith(protonSuffix))
            {
                // Strip only the trailing "/proton", not earlier segments like ".../tools/proton/...".
                const auto protonBase = sandboxBinary.chopped(protonSuffix.size());
                const auto hostBase = Flatpak::hostPath(m_flatpakAppId, protonBase);
                // Steam Frame / arm64 Proton runs files/bin-arm64/wine when the prefix was made from
                // default_pfx_arm64. files/bin/wine on that build is the wrong architecture.
                const bool arm64 = QSysInfo::currentCpuArchitecture() == "arm64"_L1 ||
                                   QFileInfo::exists(hostBase + "/files/share/default_pfx_arm64"_L1);
                QStringList suffixes{"/files/bin/wine"_L1, "/dist/bin/wine"_L1};
                if (arm64)
                    suffixes.prepend("/files/bin-arm64/wine"_L1);
                for (const auto &suffix : suffixes)
                {
                    if (!QFileInfo{hostBase + suffix}.isFile())
                        continue;
                    m_wineBinary = hostBase + suffix;
                    sandboxBinary = protonBase + suffix;
                    break;
                }
            }

            if (!m_flatpakAppId.isEmpty())
            {
                m_sandboxWinePrefix = sandboxPrefix;
                m_sandboxWineBinary = sandboxBinary;
            }
        }

        // Fall back to local icon cache if it exists to avoid loading from the network
        QDirIterator icons{heroicRoot + "/icons"_L1};
        while (icons.hasNext())
        {
            icons.next();
            if (icons.fileName().startsWith(m_id))
            {
                m_icon = QUrl::fromLocalFile(icons.filePath()).toString();
                break;
            }
        }

        detectGameEngine();
        detectArchitectures();
        detectAnticheat();

        m_valid = m_executables.size() > 0;
        m_canLaunch = m_valid && !m_id.isEmpty();
    }

    Store store() const override { return Store::Heroic; }

    void save(QDataStream &out) const override
    {
        Game::save(out);
        out << m_runner;
    }

    void load(QDataStream &in) override
    {
        Game::load(in);
        in >> m_runner;
    }

    // Heroic starts the game itself, with the Wine, prefix and launch options set in Heroic. The path form of the URL
    // is the one every Heroic 2.x release understands.
    void launch() const override
    {
        if (awaitingLibraryCheck())
            return;
        const QUrl url{"heroic://launch/%1/%2"_L1.arg(m_runner, QString::fromLatin1(QUrl::toPercentEncoding(m_id)))};
        qCInfo(HeroicLog) << "Launching" << url.toString();
        if (m_flatpakAppId.isEmpty())
        {
            if (!QDesktopServices::openUrl(url))
                qCWarning(HeroicLog) << "Could not hand" << url.toString() << "to Heroic";
        }
        else if (!QProcess::startDetached("flatpak"_L1, {"run"_L1, m_flatpakAppId, url.toString(QUrl::FullyEncoded)}))
            qCWarning(HeroicLog) << "Could not launch" << m_id << "through Flatpak Heroic";
    }

private:
    QString m_runner;
};

QVariantList Heroic::libraries() const
{
    QMutexLocker lock{&m_installsMutex};
    if (m_installs.isEmpty())
        return {QVariantMap{{"store"_L1, "Heroic"_L1}, {"path"_L1, QString{}}, {"count"_L1, 0}}};

    QVariantList rows;
    for (const auto &install : std::as_const(m_installs))
        rows << QVariantMap{{"store"_L1, install.name}, {"path"_L1, install.path}, {"count"_L1, install.count}};
    return rows;
}

QStringList Heroic::roots() const
{
    QMutexLocker lock{&m_installsMutex};
    QStringList paths;
    for (const auto &install : std::as_const(m_installs))
        paths << install.path;
    return paths;
}

void Heroic::discover(bool report)
{
    struct Candidate
    {
        QString path;
        QString flatpakAppId;
        QString name;
    };
    const QList<Candidate> candidates = {
        {QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/heroic"_L1, {}, "Heroic"_L1},
        {QDir::homePath() + "/.var/app/"_L1 + Flatpak::HeroicAppId + "/config/heroic"_L1,
         Flatpak::HeroicAppId,
         "Heroic (Flatpak)"_L1},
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

    m_heroicRoot.clear();
    for (const auto &install : found)
    {
        if (install.flatpakAppId.isEmpty())
        {
            m_heroicRoot = install.path;
            break;
        }
    }
    if (m_heroicRoot.isEmpty() && !found.isEmpty())
        m_heroicRoot = found.constFirst().path;

    QList<Install> snapshot;
    bool changed = false;
    {
        QMutexLocker lock{&m_installsMutex};
        changed = found.size() != m_installs.size();
        for (int i = 0; !changed && i < found.size(); ++i)
            changed =
                found.at(i).path != m_installs.at(i).path || found.at(i).flatpakAppId != m_installs.at(i).flatpakAppId;
        if (changed)
            m_installs = found;
        snapshot = m_installs;
    }

    if (!report && !changed)
        return;
    if (snapshot.isEmpty())
        qCInfo(HeroicLog) << "Heroic not found";
    else
        for (const auto &install : std::as_const(snapshot))
            qCInfo(HeroicLog) << "Found" << install.name << "at" << install.path;
}

Heroic::Heroic(QObject *parent)
    : Store{parent}
{
    discover(true);
    countAsLauncher();
}

Heroic *Heroic::instance()
{
    static auto h = new Heroic;
    return h;
}

Heroic *Heroic::create(QQmlEngine *qml, QJSEngine *js)
{
    return instance();
}

Game *Heroic::emptyGame() const
{
    return new HeroicGame;
}

void Heroic::prepareScan()
{
    discover(false);
    m_steamIds = Game::steamIdsForMigration();
    m_settingsIdsWaiting = false;
}

bool Heroic::readLibrary(QList<Game *> &games)
{
    qCDebug(HeroicLog) << "Scanning Heroic library";

    QList<Install> installs;
    {
        QMutexLocker lock{&m_installsMutex};
        installs = m_installs;
    }
    // Kept until their mod records have moved, so a game on a drive that isn't mounted keeps them too
    QList<Game *> unusable;
    for (auto &install : installs)
    {
        install.count = 0;
        const auto &root = install.path;
        const auto add = [&](HeroicGame *game) {
            if (game->isValid())
            {
                games.push_back(game);
                ++install.count;
            }
            else
            {
                qCWarning(HeroicLog) << "Skipping Heroic game with no launch executable:" << game->id() << game->name()
                                     << "installDir:" << game->installDir();
                unusable.push_back(game);
            }
        };

        // Epic, GOG, Amazon, then sideloaded apps. The Amazon library cache is per install and has
        // to be loaded before that install's games are constructed.
        if (QFile epicInstalled{root + "/legendaryConfig/legendary/installed.json"_L1};
            epicInstalled.open(QIODevice::ReadOnly))
        {
            qCDebug(HeroicLog) << "Found Epic:" << epicInstalled.fileName();
            const auto epicJson = QJsonDocument::fromJson(epicInstalled.readAll()).object();
            for (const auto &game : epicJson)
                add(new HeroicGame{HeroicGame::SubStore::Epic, game.toObject(), root, install.flatpakAppId, nullptr});
        }

        gogApiInfoCache = {};
        if (QFile storeCacheFile{root + "/store_cache/gog_api_info.json"_L1}; storeCacheFile.open(QIODevice::ReadOnly))
            gogApiInfoCache = QJsonDocument::fromJson(storeCacheFile.readAll()).object();
        if (QFile gogInstalled{root + "/gog_store/installed.json"_L1}; gogInstalled.open(QIODevice::ReadOnly))
        {
            qCDebug(HeroicLog) << "Found GOG:" << gogInstalled.fileName();
            const auto gogJson = QJsonDocument::fromJson(gogInstalled.readAll()).object();
            for (const auto &game : gogJson["installed"_L1].toArray())
                add(new HeroicGame{HeroicGame::SubStore::GOG, game.toObject(), root, install.flatpakAppId, nullptr});
        }

        amazonLibraryCache = {};
        if (QFile amazonLibrary{root + "/nile_config/nile/library.json"_L1}; amazonLibrary.open(QIODevice::ReadOnly))
            amazonLibraryCache = QJsonDocument::fromJson(amazonLibrary.readAll()).array();
        if (QFile amazonInstalled{root + "/nile_config/nile/installed.json"_L1};
            amazonInstalled.open(QIODevice::ReadOnly))
        {
            qCDebug(HeroicLog) << "Found Amazon:" << amazonInstalled.fileName();
            const auto amazonJson = QJsonDocument::fromJson(amazonInstalled.readAll()).array();
            for (const auto &game : amazonJson)
                add(new HeroicGame{HeroicGame::SubStore::Amazon, game.toObject(), root, install.flatpakAppId, nullptr});
        }

        if (QFile sideloadLibrary{root + "/sideload_apps/library.json"_L1}; sideloadLibrary.open(QIODevice::ReadOnly))
        {
            qCDebug(HeroicLog) << "Found sideloaded apps:" << sideloadLibrary.fileName();
            const auto sideloadJson = QJsonDocument::fromJson(sideloadLibrary.readAll()).object();
            for (const auto &entry : sideloadJson["games"_L1].toArray())
            {
                const auto obj = entry.toObject();
                if (!obj["is_installed"_L1].toBool(true))
                    continue;
                const auto installObj = obj["install"_L1].toObject();
                if (installObj["platform"_L1].toString().compare("Browser"_L1, Qt::CaseInsensitive) == 0)
                    continue;
                if (!obj["browserUrl"_L1].toString().isEmpty() && installObj["executable"_L1].toString().isEmpty())
                    continue;
                add(new HeroicGame{HeroicGame::SubStore::Sideload, obj, root, install.flatpakAppId, nullptr});
            }
        }
    }

    m_settingsIdsWaiting = !Game::migrateSettingsIds(Game::Store::Heroic, games + unusable, m_steamIds);
    qDeleteAll(unusable);

    m_scannedInstalls = installs;
    return true;
}

void Heroic::finishScan()
{
    {
        QMutexLocker lock{&m_installsMutex};
        m_installs = m_scannedInstalls;
    }
    emit librariesChanged();

    // GOG ids are numbers, so records without files to go by wait until Steam's games are known
    if (m_settingsIdsWaiting)
        Game::whenSteamIdsKnown(this, [this] { scanStore(); });
}

namespace
{
    // Covers are 1080x1440 and heroes 2560x1440, 6 and 15 MB once decoded, where a card shows one 300 wide. Decodes no
    // larger than the size QML asked for, which may give only a width or only a height. Never scales up.
    QImage decodeArtwork(QByteArray data, const QSize &requested)
    {
        QBuffer buffer{&data};
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader{&buffer};
        if (const auto full = reader.size(); !full.isEmpty() && (requested.width() > 0 || requested.height() > 0))
        {
            QSize target;
            // Big enough to fill both sides, so a cropped image stays sharp
            if (requested.width() > 0 && requested.height() > 0)
                target = full.scaled(requested, Qt::KeepAspectRatioByExpanding);
            else if (requested.width() > 0)
                target = {requested.width(), qMax(1, int(qint64(full.height()) * requested.width() / full.width()))};
            else
                target = {qMax(1, int(qint64(full.width()) * requested.height() / full.height())), requested.height()};
            if (target.width() < full.width())
                reader.setScaledSize(target);
        }
        return reader.read();
    }

    // Threads of its own. Library scans can hold the global pool's for a long time.
    QThreadPool *artworkPool()
    {
        static const auto pool = [] {
            auto p = new QThreadPool;
            p->setMaxThreadCount(qBound(1, QThread::idealThreadCount() / 2, 4));
            return p;
        }();
        return pool;
    }
} // namespace

class HeroicImageFetcher : public QQuickImageResponse
{
    Q_OBJECT

public:
    HeroicImageFetcher(const QString &url, const QSize &requestedSize)
        : m_requestedSize{requestedSize}
    {
        if (url.isEmpty())
        {
            m_error = "Empty image URL"_L1;
            emit finished();
            return;
        }

        const auto hash = QString::fromLatin1(QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Sha256).toHex());
        for (const auto &root : Heroic::instance()->roots())
        {
            if (const QFileInfo heroicCache{root + "/images-cache/"_L1 + hash}; heroicCache.isReadable())
            {
                decodeLater(heroicCache.filePath(), {}, "Could not read cached image"_L1);
                return;
            }
        }

        QDir cache{QStandardPaths::writableLocation(QStandardPaths::CacheLocation)};
        cache.mkpath("heroic_cache"_L1);
        cache.cd("heroic_cache"_L1);

        const auto cachePath = cache.filePath(hash);
        const QFileInfo cachedInfo{cachePath};
        if (cachedInfo.exists() && cachedInfo.lastModified().daysTo(QDateTime::currentDateTime()) < 30)
        {
            decodeLater(cachePath, {}, "Could not read cached image"_L1);
            return;
        }

        // The callbacks run on the UI thread. Decoding starts back on the thread this response lives on.
        QPointer<HeroicImageFetcher> self{this};
        DownloadManager::instance()->download(
            QNetworkRequest{url},
            "Heroic image"_L1,
            false,
            [self, cachePath](const QByteArray &data) {
                QSaveFile out{cachePath};
                if (out.open(QIODevice::WriteOnly) && out.write(data) == data.size())
                {
                    if (!out.commit())
                        qCDebug(HeroicLog) << "Could not commit cached image:" << cachePath;
                }
                else
                    qCDebug(HeroicLog) << "Could not cache image:" << cachePath;
                if (self)
                    QMetaObject::invokeMethod(
                        self,
                        [self, data] { self->decodeLater({}, data, "Could not decode image"_L1); },
                        Qt::QueuedConnection);
            },
            [self, cachePath](const QNetworkReply::NetworkError, const QString &) {
                if (self)
                    QMetaObject::invokeMethod(
                        self,
                        [self, cachePath] { self->decodeLater(cachePath, {}, "Could not download or find in cache"_L1); },
                        Qt::QueuedConnection);
            });
    }

    QQuickTextureFactory *textureFactory() const override { return QQuickTextureFactory::textureFactoryForImage(m_image); }
    QString errorString() const override { return m_error; }

private:
    // Reads path, or takes data, and decodes it on artworkPool(). finished() follows on this object's thread.
    void decodeLater(const QString &path, const QByteArray &data, const QString &failure)
    {
        auto watcher = new QFutureWatcher<QImage>{this};
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, failure] {
            m_image = watcher->result();
            if (m_image.isNull())
                m_error = failure;
            emit finished();
        });
        watcher->setFuture(QtConcurrent::run(artworkPool(), [path, data, size = m_requestedSize] {
            if (path.isEmpty())
                return decodeArtwork(data, size);
            QFile file{path};
            return file.open(QIODevice::ReadOnly) ? decodeArtwork(file.readAll(), size) : QImage{};
        }));
    }

    QSize m_requestedSize;
    QImage m_image;
    QString m_error;
};

QQuickImageResponse *HeroicImageCache::requestImageResponse(const QString &id, const QSize &requestedSize)
{
    QQuickImageResponse *response = new HeroicImageFetcher(id, requestedSize);
    return response;
}

#include "Heroic.moc"
