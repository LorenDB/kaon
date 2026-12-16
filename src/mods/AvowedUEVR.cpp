#include "AvowedUEVR.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include "Aptabase.h"
#include "Dotnet.h"
#include "DownloadManager.h"
#include "GamesFilterModel.h"
#include "GitHub.h"
#include "UEVR.h"
#include "UevrPlugins.h"
#include "UevrProfiles.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(AvowedUEVRLog, "avowed.uevr")

namespace
{
    // Avowed's Steam app id. A copy from another store is recognized by its executable instead.
    const auto SteamAppId = "2457220"_L1;

    // Written into the profile folder so a later release can tell its profile is the one installed.
    const auto ProfileMarker = UevrProfiles::markerFile;

    bool avowedExecutable(const QString &path)
    {
        return QFileInfo{path}.completeBaseName().startsWith("Avowed"_L1, Qt::CaseInsensitive);
    }

    QVariantMap hint(const QString &key,
                     const QString &title,
                     const QString &detail,
                     const QString &state,
                     const QString &action = {},
                     const QString &actionLabel = {})
    {
        QVariantMap step{{"key"_L1, key}, {"title"_L1, title}, {"detail"_L1, detail}, {"state"_L1, state}};
        if (!action.isEmpty())
        {
            step["action"_L1] = action;
            step["actionLabel"_L1] = actionLabel;
        }
        return step;
    }
} // namespace

AvowedUEVR::AvowedUEVR(QObject *parent)
    : Mod{parent}
{
    QTimer::singleShot(0, this, [this] {
        parseReleaseInfoJson();
        fetchReleases(GitHub::releaseListMaxAgeSeconds);
    });
}

AvowedUEVR *AvowedUEVR::instance()
{
    static auto u = new AvowedUEVR;
    return u;
}

AvowedUEVR *AvowedUEVR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QString AvowedUEVR::info() const
{
    return "Each release ships a custom UEVR build, which Avowed requires, and the profile that adds motion controls. "
           "Stock UEVR does not include those fixes, so it stays a separate choice. Tune the profile from the Avowed "
           "Config panel in the UEVR menu (Insert)."_L1;
}

const QLoggingCategory &AvowedUEVR::logger() const
{
    return AvowedUEVRLog();
}

QList<Mod *> AvowedUEVR::dependencies() const
{
    return {Dotnet::instance()};
}

bool AvowedUEVR::isInstalledForGame(const Game *) const
{
    return currentRelease() && currentRelease()->downloaded();
}

QString AvowedUEVR::configFileForGame(const Game *game) const
{
    return UevrProfiles::configFile(game);
}

bool AvowedUEVR::targetsGame(const Game *game) const
{
    if (!game)
        return false;
    if (game->store() == Game::Store::Steam && game->id() == SteamAppId)
        return true;

    for (const auto &exe : game->executables())
        if (avowedExecutable(exe.executable))
            return true;

    // The launcher can be a stub, with Avowed-Win64-Shipping.exe under Binaries/Win64.
    if (game->engine() != Game::Engine::Unreal || !game->name().contains("Avowed"_L1, Qt::CaseInsensitive))
        return false;
    for (const auto &dir : game->unrealBinaryDirs())
        for (const auto &file : QDir{dir}.entryList({"*.exe"_L1}, QDir::Files))
            if (avowedExecutable(file))
                return true;
    return false;
}

QMap<int, Game::LaunchOption> AvowedUEVR::acceptableInstallCandidates(const Game *game) const
{
    if (!targetsGame(game))
        return {};
    if (game->engine() == Game::Engine::Unreal)
        return Mod::acceptableInstallCandidates(game);

    // Steam's app id is enough when engine detection missed. The injector still attaches to a Windows executable.
    QMap<int, Game::LaunchOption> options;
    const auto executables = game->executables();
    for (auto it = executables.cbegin(); it != executables.cend(); ++it)
    {
        if (it->platform != Game::Platform::Windows || !QFileInfo::exists(it->executable))
            continue;
        options.insert(it.key(), it.value());
    }
    return options;
}

bool AvowedUEVR::hasBundledProfile() const
{
    const auto release = currentRelease();
    return release && release->downloaded() && QFileInfo::exists(profileZipPath(release->id()));
}

void AvowedUEVR::installBundledProfile(Game *game)
{
    installBundled(game, true);
}

void AvowedUEVR::installBundled(Game *game, bool announce)
{
    const auto release = currentRelease();
    const auto zip = release ? QUrl::fromLocalFile(profileZipPath(release->id())) : QUrl{};
    const auto refuse = [this, game, announce, &zip](const QString &error) {
        qCWarning(AvowedUEVRLog) << "Could not install the Avowed profile for" << (game ? game->name() : QString{}) << error;
        if (announce)
            emit profileImported(game, zip, error, false);
    };
    if (!release)
    {
        refuse("Kaon doesn't have a list of Avowed VR versions yet. Check your connection and try again."_L1);
        return;
    }
    if (!QFileInfo::exists(zip.toLocalFile()))
    {
        refuse("Download Avowed VR before installing its profile."_L1);
        return;
    }

    // The player may pick another version while this unpacks. The marker names the one unpacked.
    const auto releaseId = release->id();
    const auto releaseName = release->name();
    // The profile ships plugins, luakey.dll among them. They come with the build the player chose, so nobody is asked
    // about them.
    importProfileInBackground(
        game,
        zip,
        true,
        [releaseId, releaseName](Game *game) {
            const auto body = QByteArray::number(releaseId) + '\n';
            for (const auto &dir : UevrProfiles::profileDirsForGame(game, false))
            {
                QSaveFile marker{dir + '/'_L1 + ProfileMarker};
                if (!marker.open(QIODevice::WriteOnly) || marker.write(body) != body.size() || !marker.commit())
                    qCWarning(AvowedUEVRLog) << "Could not record the Avowed profile version in" << dir;
            }
            Aptabase::instance()->track("install-avowed-uevr-profile"_L1,
                                        {{"game"_L1, game->name()}, {"version"_L1, releaseName}});
            qCInfo(AvowedUEVRLog) << "Installed Avowed profile" << releaseName << "for" << game->name();
        },
        announce);
}

void AvowedUEVR::installProfileWhereMissing()
{
    for (auto *game : GamesFilterModel::instance()->library())
    {
        if (!targetsGame(game) || !UevrProfiles::installedProfileName(game).isEmpty())
            continue;
        if (!UevrProfiles::manageHoldReason(game).isEmpty())
            continue;
        installBundled(game, false);
    }
}

int AvowedUEVR::bundledProfileRelease(const Game *game) const
{
    for (const auto &dir : UevrProfiles::profileDirsForGame(game, false))
    {
        QFile marker{dir + '/'_L1 + ProfileMarker};
        if (!marker.open(QIODevice::ReadOnly))
            continue;
        bool ok = false;
        const auto id = QString::fromUtf8(marker.readLine()).trimmed().toInt(&ok);
        if (ok && id > 0)
            return id;
    }
    return 0;
}

bool AvowedUEVR::hasAvowedScripts(const Game *game) const
{
    for (const auto &dir : UevrProfiles::profileDirsForGame(game, false))
        if (QFileInfo{dir + "/scripts/avowed"_L1}.isDir())
            return true;
    return false;
}

QVariantList AvowedUEVR::softHints(const Game *game) const
{
    if (!game || !hasBundledProfile() || !UevrProfiles::manageHoldReason(game).isEmpty())
        return {};

    const auto release = currentRelease();
    const bool scripts = hasAvowedScripts(game);
    const auto installedId = bundledProfileRelease(game);
    if (scripts && installedId == release->id())
        return {hint("avowedProfile"_L1,
                     "Avowed profile"_L1,
                     "The profile from this Avowed VR version is in the game's prefix."_L1,
                     "ok"_L1)};
    if (scripts && installedId == 0)
        return {hint("avowedProfile"_L1,
                     "Avowed profile"_L1,
                     "An Avowed profile is in the game's prefix. Reinstalling the included one replaces it with this "
                     "version."_L1,
                     "ok"_L1)};
    if (scripts)
        return {hint("avowedProfile"_L1,
                     "Avowed profile"_L1,
                     "This Avowed VR version ships a different profile than the one installed. Installing it replaces "
                     "the profile in this game's prefix."_L1,
                     "warn"_L1,
                     "installAvowedProfile"_L1,
                     "Update profile"_L1)};

    const auto different = !UevrProfiles::installedProfileName(game).isEmpty();
    return {hint("avowedProfile"_L1,
                 "Avowed profile"_L1,
                 different ? "A different UEVR profile is installed. The Avowed one that ships with this custom UEVR "
                             "build replaces it, including its plugins."_L1 :
                             "This conversion needs the profile that ships with the custom UEVR build. It adds the "
                             "scripts and plugins, including luakey.dll."_L1,
                 "todo"_L1,
                 "installAvowedProfile"_L1,
                 "Install profile"_L1)};
}

bool AvowedUEVR::runHintAction(Game *game, const QString &action)
{
    if (action != "installAvowedProfile"_L1)
        return false;
    // profileImported reports how it went
    installBundledProfile(game);
    return true;
}

void AvowedUEVR::downloadRelease(ModRelease *release)
{
    if (!release || release->assets().size() < 2)
        return;

    Aptabase::instance()->track("download-"_L1 + settingsGroup(), {{"version"_L1, release->name()}});

    const auto releaseId = release->id();
    // The two files download separately. The release isn't usable until both have landed.
    const auto landed = [this, releaseId] {
        if (!isComplete(releaseId))
            return;
        auto *downloaded = releaseFromId(releaseId);
        if (!downloaded)
            return;
        downloaded->setDownloaded(true);
        UevrReleases::remember(downloaded, releaseDir(releaseId));
        if (currentRelease() && currentRelease()->id() == releaseId)
            installProfileWhereMissing();
    };

    for (const auto &asset : release->assets())
    {
        if (asset.name.compare("UEVR.zip"_L1, Qt::CaseInsensitive) == 0)
        {
            downloadAndUnpack(release, asset, releaseDir(releaseId), "UEVRInjector.exe"_L1, landed);
            continue;
        }

        DownloadManager::FileDownload download;
        download.request = QNetworkRequest{asset.url};
        download.prettyName = releaseTitle(release);
        download.file = profileZipPath(releaseId);
        download.algorithm = asset.hashAlgorithm();
        download.process = [asset](const QString &, qint64 size, const QByteArray &hash) {
            return asset.checkDownload(size, hash);
        };
        download.success = landed;
        download.rejected = [this](const QString &why) { failDownload(why); };
        download.failure = [](QNetworkReply::NetworkError error, const QString &errorMessage) {
            if (error != QNetworkReply::OperationCanceledError)
                qCWarning(AvowedUEVRLog) << "Download Avowed VR failed:" << errorMessage;
        };
        DownloadManager::instance()->downloadFile(std::move(download));
    }
}

void AvowedUEVR::deleteRelease(ModRelease *release)
{
    if (!release || !release->downloaded())
        return;

    const auto dir = releaseDir(release->id());
    const auto zip = profileZipPath(release->id());
    if (QFileInfo::exists(dir))
        QDir{dir}.removeRecursively();
    if (QFileInfo::exists(zip))
        QFile::remove(zip);
    if (isComplete(release->id()))
        return;
    release->setDownloaded(false);
    if (release->assets().isEmpty())
        UevrReleases::dropDeleted(this, release, [this] { parseReleaseInfoJson(); });
}

QStringList AvowedUEVR::installedPlugins(Game *game)
{
    return UevrPlugins::installedPluginNames(game);
}

QString AvowedUEVR::installPlugin(Game *game, const QUrl &source)
{
    const auto error = UevrPlugins::installPlugin(game, source);
    if (!error.isEmpty())
        return error;
    Aptabase::instance()->track("install-avowed-uevr-plugin"_L1, {{"game"_L1, game ? game->name() : QString{}}});
    emit installedInGameChanged(game);
    return {};
}

QString AvowedUEVR::removePlugin(Game *game, const QString &fileName)
{
    const auto error = UevrPlugins::removePlugin(game, fileName);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString AvowedUEVR::pluginHoldReason(Game *game)
{
    return UevrPlugins::manageHoldReason(game);
}

QString AvowedUEVR::profileName(Game *game)
{
    return UevrProfiles::installedProfileName(game);
}

void AvowedUEVR::importProfile(Game *game, const QUrl &source, bool trustDlls)
{
    importProfileInBackground(game, source, trustDlls, [](Game *game) {
        Aptabase::instance()->track("import-avowed-uevr-profile"_L1, {{"game"_L1, game->name()}});
    });
}

QString AvowedUEVR::removeProfile(Game *game)
{
    const auto error = UevrProfiles::removeProfile(game);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString AvowedUEVR::profileHoldReason(Game *game)
{
    return UevrProfiles::manageHoldReason(game);
}

void AvowedUEVR::launchModImpl(Game *game)
{
    Wine::instance()->runInWine(currentRelease()->name(), game, injectorPath(currentRelease()->id()), true);
}

void AvowedUEVR::autoLaunchImpl(Game *game)
{
    // The custom build keeps UEVR's --attach=<process>, and waits for it when it isn't up yet.
    const auto stems = UevrPlugins::exeStems(game);
    const QStringList args = stems.isEmpty() ? QStringList{} : QStringList{"--attach="_L1 + stems.constFirst()};
    Wine::instance()->runInWine(currentRelease()->name(), game, injectorPath(currentRelease()->id()), args, {}, {}, true);
}

QString AvowedUEVR::basePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + '/' + settingsGroup();
}

QString AvowedUEVR::releaseDir(qint64 releaseId) const
{
    return basePath() + '/' + QString::number(releaseId);
}

QString AvowedUEVR::injectorPath(qint64 releaseId) const
{
    return releaseDir(releaseId) + "/UEVRInjector.exe"_L1;
}

QString AvowedUEVR::profileZipPath(qint64 releaseId) const
{
    // Beside the unpacked injector, not inside it. Unpacking UEVR.zip replaces that directory.
    return basePath() + '/' + QString::number(releaseId) + "-profile.zip"_L1;
}

bool AvowedUEVR::isComplete(qint64 releaseId) const
{
    return QFileInfo::exists(injectorPath(releaseId)) && QFileInfo::exists(profileZipPath(releaseId));
}

QString AvowedUEVR::cachedReleasesPath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/%1_releases.json"_L1.arg(settingsGroup());
}

void AvowedUEVR::refreshReleases()
{
    fetchReleases(0);
}

void AvowedUEVR::fetchReleases(int maxAgeSeconds)
{
    QNetworkRequest req{{"https://api.github.com/repos/letmein-vr/AVOWED_UEVR/releases?per_page=100"_L1}};
    req.setRawHeader("X-GitHub-Api-Version"_ba, "2022-11-28"_ba);

    DownloadManager::instance()->refreshCached(
        req,
        "Avowed VR release information"_L1,
        cachedReleasesPath(),
        [this](bool changed) {
            if (changed || m_releases.isEmpty())
                parseReleaseInfoJson();
        },
        [](const QString &errorMessage) { qCInfo(AvowedUEVRLog) << "Error while fetching releases:" << errorMessage; },
        maxAgeSeconds);
}

void AvowedUEVR::parseReleaseInfoJson()
{
    // A list that isn't there yet is empty: downloaded builds are still listed
    const auto releases = GitHub::readCachedList(cachedReleasesPath());

    const qint64 currentId = currentRelease() ? currentRelease()->id() : m_lastCurrentReleaseId;

    QList<ModRelease *> parsed;
    for (const auto &release : releases.array())
    {
        if (release["draft"_L1].toBool())
            continue;

        ModRelease::Asset injector;
        ModRelease::Asset profile;
        for (const auto &asset : release["assets"_L1].toArray())
        {
            const auto name = asset["name"_L1].toString();
            const auto lower = name.toLower();
            if (!lower.endsWith(".zip"_L1))
                continue;

            ModRelease::Asset parsedAsset{
                .id = asset["id"_L1].toInteger(),
                .name = name,
                .url = {asset["browser_download_url"_L1].toString()},
                .timestamp = QDateTime::fromString(asset["updated_at"_L1].toString(), Qt::ISODate),
                .size = asset["size"_L1].toInteger(),
                .digest = asset["digest"_L1].toString(),
            };
            if (lower == "uevr.zip"_L1)
                injector = parsedAsset;
            else if (lower.contains("avowed"_L1))
                profile = parsedAsset;
        }
        // A release missing either file can't be used: the notes require this UEVR build and its profile together.
        if (injector.url.isEmpty() || profile.url.isEmpty())
            continue;

        auto name = release["name"_L1].toString().trimmed();
        if (name.isEmpty())
            name = release["tag_name"_L1].toString();
        const qint64 id = release["id"_L1].toInteger();
        if (id <= 0)
            continue;

        const auto downloaded = isComplete(id);
        parsed.push_back(new ModRelease{id,
                                        name,
                                        QDateTime::fromString(release["published_at"_L1].toString(), Qt::ISODate),
                                        false,
                                        release["prerelease"_L1].toBool(),
                                        downloaded,
                                        {injector, profile},
                                        this});
        if (downloaded)
            UevrReleases::remember(parsed.constLast(), releaseDir(id));
    }

    if (parsed.isEmpty() && releases.isArray())
        qCWarning(AvowedUEVRLog) << "No Avowed VR releases with UEVR.zip and a profile zip found";
    // Downloaded builds GitHub no longer lists
    parsed += UevrReleases::unlisted(basePath(), parsed, [this](qint64 id) { return isComplete(id); }, this);
    // Keep the old list when there is nothing to replace it with, so the current release never points at a deleted one.
    // Less what can't be used any more: a build deleted after GitHub stopped listing it can't be downloaded again.
    const bool keepOld = parsed.isEmpty();
    if (keepOld)
        parsed = UevrReleases::usable(m_releases);
    if (keepOld && parsed.size() == m_releases.size())
        return;

    beginResetModel();
    for (const auto release : std::as_const(m_releases))
        if (!parsed.contains(release))
            release->deleteLater();
    m_releases = parsed;
    endResetModel();

    if (m_releases.isEmpty())
    {
        clearCurrentRelease();
        return;
    }

    UevrReleases::restorePicked(this, currentId, m_releases.constFirst()->id());
}
