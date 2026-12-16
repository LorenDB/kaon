#include "UEVR.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include <memory>

#include "Aptabase.h"
#include "Dotnet.h"
#include "DownloadManager.h"
#include "GitHub.h"
#include "UevrPlugins.h"
#include "UevrProfiles.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(UEVRLog, "uevr")

namespace
{
    // Beside the injector, so deleting the build deletes its note too
    const auto releaseNote = "kaon-release.json"_L1;
} // namespace

void UevrReleases::remember(const ModRelease *release, const QString &dir)
{
    const auto path = dir + '/' + releaseNote;
    if (!release || QFileInfo::exists(path))
        return;
    const QJsonObject note{
        {"name"_L1, release->name()},
        {"published"_L1, release->timestamp().toString(Qt::ISODateWithMs)},
        {"nightly"_L1, release->nightly()},
        {"prerelease"_L1, release->prerelease()},
    };
    const auto bytes = QJsonDocument{note}.toJson(QJsonDocument::Compact);
    QSaveFile file{path};
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        qCWarning(UEVRLog) << "Could not write" << path;
}

QList<ModRelease *> UevrReleases::unlisted(const QString &base,
                                           const QList<ModRelease *> &listed,
                                           const std::function<bool(qint64 id)> &complete,
                                           QObject *parent)
{
    QSet<qint64> known;
    for (const auto *release : listed)
        known.insert(release->id());

    QList<ModRelease *> kept;
    for (const auto &folder : QDir{base}.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
        bool numbered = false;
        const qint64 id = folder.toLongLong(&numbered);
        if (!numbered || id <= 0 || known.contains(id) || !complete(id))
            continue;

        const auto dir = base + '/' + folder;
        QFile noteFile{dir + '/' + releaseNote};
        const auto note =
            noteFile.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(noteFile.readAll()).object() : QJsonObject{};
        auto name = note["name"_L1].toString();
        auto timestamp = QDateTime::fromString(note["published"_L1].toString(), Qt::ISODateWithMs);
        if (!timestamp.isValid())
            timestamp = QFileInfo{dir + "/UEVRInjector.exe"_L1}.lastModified();
        if (name.isEmpty())
        {
            // Downloaded before Kaon kept notes. UEVR's own builds say which commit they are.
            static const QRegularExpression hash{"^[0-9a-f]{7,40}$"_L1};
            QFile revisionFile{dir + "/revision.txt"_L1};
            const auto revision = revisionFile.open(QIODevice::ReadOnly) ?
                                      QString::fromLatin1(revisionFile.readLine(64)).trimmed() :
                                      QString{};
            name = "Downloaded build (%1)"_L1.arg(hash.match(revision).hasMatch() ? revision.left(7) :
                                                                                    timestamp.toString("yyyy-MM-dd"_L1));
        }

        qCInfo(UEVRLog) << "Keeping downloaded build" << name << "in" << dir << "that the release list lacks";
        kept.push_back(new ModRelease{
            id, name, timestamp, note["nightly"_L1].toBool(), note["prerelease"_L1].toBool(), true, {}, parent});
    }
    return kept;
}

QList<ModRelease *> UevrReleases::usable(const QList<ModRelease *> &releases)
{
    QList<ModRelease *> kept;
    for (auto *release : releases)
        if (release->downloaded() || !release->assets().isEmpty())
            kept << release;
    return kept;
}

void UevrReleases::restorePicked(Mod *mod, qint64 previous, qint64 fallback)
{
    // Every pick is saved. The rebuilt list may not have caught up with it yet.
    const qint64 saved = QSettings{}.value(mod->settingsGroup() + "/currentRelease"_L1, 0).toLongLong();
    const qint64 picked = saved != 0 ? saved : previous;
    if (picked != 0 && mod->releaseFromId(picked))
    {
        mod->setCurrentRelease(picked);
        return;
    }

    // The release standing in before keeps standing in, so a new one at the top of the list doesn't quietly take over
    const qint64 standIn = saved != 0 && previous != 0 && mod->releaseFromId(previous) ? previous : fallback;
    if (picked != 0)
        qCWarning(mod->logger()) << "Saved" << mod->displayName() << "release" << picked << "isn't listed; using" << standIn
                                 << "for now";
    // Only a stand-in, so the saved pick stays
    mod->setCurrentRelease(standIn, picked == 0);
}

void UevrReleases::dropDeleted(Mod *mod, const ModRelease *release, const std::function<void()> &rebuild)
{
    const auto id = release->id();
    const bool wasCurrent = mod->currentRelease() == release;
    rebuild();
    // The pick is gone for good, so the stand-in restorePicked() chose is saved
    if (const auto current = mod->currentRelease(); wasCurrent && current && current->id() != id)
        mod->setCurrentRelease(current->id());
}

UEVR::UEVR(QObject *parent)
    : Mod{parent}
{
    // Execute downloads on the first event tick to give time for the download
    // manager to initialize
    QTimer::singleShot(0, this, [this] {
        // What was saved last time is there at once. GitHub is asked when that copy is old enough to be worth a request.
        parseReleaseInfoJson();
        fetchReleases(GitHub::releaseListMaxAgeSeconds);
    });
}

UEVR *UEVR::instance()
{
    static auto u = new UEVR;
    return u;
}

UEVR *UEVR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

const QLoggingCategory &UEVR::logger() const
{
    return UEVRLog();
}

QList<Mod *> UEVR::dependencies() const
{
    return {Dotnet::instance()};
}

bool UEVR::isInstalledForGame(const Game *game) const
{
    return currentRelease() && currentRelease()->downloaded();
}

QString UEVR::configFileForGame(const Game *game) const
{
    return UevrProfiles::configFile(game);
}

void UEVR::downloadRelease(ModRelease *release)
{
    if (!release || release->assets().isEmpty())
        return;

    Aptabase::instance()->track("download-uevr"_L1, {{"version"_L1, release->name()}});

    const auto releaseId = release->id();
    const auto asset = release->assets().constFirst();
    const auto dir = path(Paths::UEVRBasePath) + '/' + QString::number(releaseId);
    downloadAndUnpack(release, asset, dir, "UEVRInjector.exe"_L1, [this, releaseId, dir] {
        // A release refresh may have replaced the ModRelease this download started with.
        if (auto *downloaded = releaseFromId(releaseId))
        {
            downloaded->setDownloaded(true);
            UevrReleases::remember(downloaded, dir);
        }
    });
}

void UEVR::deleteRelease(ModRelease *release)
{
    if (!release || !release->downloaded())
        return;

    QDir installDir{path(Paths::UEVRBasePath) + '/' + QString::number(release->id())};
    if (!installDir.removeRecursively())
        return;
    release->setDownloaded(false);
    if (release->assets().isEmpty())
        UevrReleases::dropDeleted(this, release, [this] { parseReleaseInfoJson(); });
}

QStringList UEVR::installedPlugins(Game *game)
{
    return UevrPlugins::installedPluginNames(game);
}

QString UEVR::installPlugin(Game *game, const QUrl &source)
{
    const auto error = UevrPlugins::installPlugin(game, source);
    if (!error.isEmpty())
        return error;
    Aptabase::instance()->track("install-uevr-plugin"_L1, {{"game"_L1, game ? game->name() : QString{}}});
    emit installedInGameChanged(game);
    return {};
}

QString UEVR::removePlugin(Game *game, const QString &fileName)
{
    const auto error = UevrPlugins::removePlugin(game, fileName);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString UEVR::pluginHoldReason(Game *game)
{
    return UevrPlugins::manageHoldReason(game);
}

QString UEVR::profileName(Game *game)
{
    return UevrProfiles::installedProfileName(game);
}

void UEVR::importProfile(Game *game, const QUrl &source, bool trustDlls)
{
    importProfileInBackground(game, source, trustDlls, [](Game *game) {
        Aptabase::instance()->track("import-uevr-profile"_L1, {{"game"_L1, game->name()}});
    });
}

QString UEVR::removeProfile(Game *game)
{
    const auto error = UevrProfiles::removeProfile(game);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString UEVR::profileHoldReason(Game *game)
{
    return UevrProfiles::manageHoldReason(game);
}

void UEVR::launchModImpl(Game *game)
{
    Wine::instance()->runInWine(currentRelease()->name(), game, path(Paths::CurrentUEVRInjector), true);
}

void UEVR::autoLaunchImpl(Game *game)
{
    // The frontend auto-injects on --attach=<process>, waiting for it when it isn't up yet
    const auto stems = UevrPlugins::exeStems(game);
    const QStringList args = stems.isEmpty() ? QStringList{} : QStringList{"--attach="_L1 + stems.constFirst()};
    Wine::instance()->runInWine(currentRelease()->name(), game, path(Paths::CurrentUEVRInjector), args, {}, {}, true);
}

QString UEVR::path(const Paths path) const
{
    switch (path)
    {
    case Paths::CurrentUEVR:
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/uevr/"_L1 +
               QString::number(currentRelease()->id());
    case Paths::CurrentUEVRInjector:
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/uevr/"_L1 +
               QString::number(currentRelease()->id()) + "/UEVRInjector.exe"_L1;
    case Paths::UEVRBasePath:
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/uevr"_L1;
    case Paths::CachedReleasesJSON:
        return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/uevr_releases.json"_L1;
    case Paths::CachedNightliesJSON:
        return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/uevr_nightlies.json"_L1;
    default:
        return {};
    }
}

void UEVR::refreshReleases()
{
    fetchReleases(0);
}

void UEVR::fetchReleases(int maxAgeSeconds)
{
    // Releases and nightlies are two repositories. The list is rebuilt once, after both have answered.
    auto settled = std::make_shared<int>(0);
    auto anyChanged = std::make_shared<bool>(false);

    const auto impl = [this, settled, anyChanged, maxAgeSeconds](QUrl url, const QString cachePath) {
        QNetworkRequest req{url};
        req.setRawHeader("X-GitHub-Api-Version"_ba, "2022-11-28"_ba);

        const auto done = [this, settled, anyChanged] {
            if (++(*settled) == 2 && (*anyChanged || m_releases.isEmpty()))
                parseReleaseInfoJson();
        };

        DownloadManager::instance()->refreshCached(
            req,
            "UEVR release information"_L1,
            cachePath,
            [anyChanged, done](bool changed) {
                *anyChanged = *anyChanged || changed;
                done();
            },
            [done](const QString &errorMessage) {
                qCInfo(UEVRLog) << "Error while fetching releases:" << errorMessage;
                done();
            },
            maxAgeSeconds);
    };

    // GitHub sends 30 releases unless asked for more, and a new nightly comes out every few days
    impl({"https://api.github.com/repos/praydog/UEVR/releases?per_page=100"_L1}, path(Paths::CachedReleasesJSON));
    impl({"https://api.github.com/repos/praydog/UEVR-nightly/releases?per_page=100"_L1}, path(Paths::CachedNightliesJSON));
}

void UEVR::parseReleaseInfoJson()
{
    const auto releases = GitHub::readCachedList(path(Paths::CachedReleasesJSON)).array();
    const auto nightlies = GitHub::readCachedList(path(Paths::CachedNightliesJSON)).array();

    const qint64 currentId = currentRelease() ? currentRelease()->id() : m_lastCurrentReleaseId;

    QList<ModRelease *> parsed;
    const auto parseRelease = [this, &parsed](const QJsonValue &json, bool nightly) {
        if (json["draft"_L1].toBool())
            return;
        auto name = json["name"_L1].toString();
        if (name.isEmpty())
            name = json["tag_name"_L1].toString();
        const bool prerelease = json["prerelease"_L1].toBool();

        // Shorten the git hash in nightly release names for display purposes
        static const QRegularExpression rx(R"(^UEVR Nightly \d+ \([0-9a-f]{40}\)$)"_L1,
                                           QRegularExpression::CaseInsensitiveOption);

        // We want to end up with a 7-character git hash. Therefore, after finding the " (", we increment 2 to get to the
        // git hash and then 7 more to get to the end of the short hash.
        if (rx.match(name).hasMatch())
            name = name.left(name.lastIndexOf(" ("_L1) + 9) + ')';

        const qint64 id = json["id"_L1].toInteger();
        const auto timestamp = QDateTime::fromString(json["published_at"_L1].toString(), Qt::ISODate);
        const auto dir = path(Paths::UEVRBasePath) + '/' + QString::number(id);
        const auto downloaded = QFileInfo::exists(dir + "/UEVRInjector.exe"_L1);

        QList<ModRelease::Asset> assets;
        for (const auto &asset : json["assets"_L1].toArray())
        {
            if (asset["name"_L1].toString().toLower() == "uevr.zip"_L1)
            {
                assets.push_back({
                    .id = asset["id"_L1].toInteger(),
                    .name = asset["name"_L1].toString(),
                    .url = {asset["browser_download_url"_L1].toString()},
                    .timestamp = QDateTime::fromString(asset["updated_at"_L1].toString(), Qt::ISODate),
                    .size = asset["size"_L1].toInteger(),
                    .digest = asset["digest"_L1].toString(),
                });
            }
        }

        // A release without UEVR.zip has nothing to run, and must never end up as the current one
        if (assets.isEmpty())
            return;
        parsed.push_back(new ModRelease{id, name, timestamp, nightly, prerelease, downloaded, assets, this});
        if (downloaded)
            UevrReleases::remember(parsed.constLast(), dir);
    };

    for (const auto &release : releases)
        parseRelease(release, false);
    for (const auto &nightly : nightlies)
        parseRelease(nightly, true);

    // Downloaded builds GitHub no longer lists, or that are on a list that hasn't arrived yet
    parsed += UevrReleases::unlisted(
        path(Paths::UEVRBasePath),
        parsed,
        [this](qint64 id) {
            return QFileInfo::exists(path(Paths::UEVRBasePath) + '/' + QString::number(id) + "/UEVRInjector.exe"_L1);
        },
        this);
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
