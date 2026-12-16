#include "Mod.h"

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJSEngine>
#include <QLoggingCategory>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include "Aptabase.h"
#include "Archive.h"
#include "DownloadManager.h"
#include "GameExecutablePickerModel.h"
#include "GamesFilterModel.h"
#include "GitHub.h"
#include "ModsFilterModel.h"
#include "UevrProfiles.h"

ModRelease::ModRelease(qint64 id,
                       QString name,
                       QDateTime timestamp,
                       bool nightly,
                       bool prerelease,
                       bool downloaded,
                       QList<Asset> assets,
                       QObject *parent)
    : QObject{parent},
      m_id{id},
      m_name{name},
      m_timestamp{timestamp},
      m_nightly{nightly},
      m_prerelease{prerelease},
      m_downloaded{downloaded},
      m_assets{assets}
{}

QCryptographicHash::Algorithm ModRelease::Asset::hashAlgorithm() const
{
    return digest.startsWith("sha512:"_L1, Qt::CaseInsensitive) ? QCryptographicHash::Sha512 : QCryptographicHash::Sha256;
}

QString ModRelease::Asset::checkDownload(qint64 downloadSize, const QByteArray &hexHash) const
{
    if (size > 0 && downloadSize != size)
        return "The download of %1 was cut short. Check your connection and try again."_L1.arg(name);

    const auto colon = digest.indexOf(':'_L1);
    const auto algorithm = digest.left(colon).toLower();
    if (colon > 0 && (algorithm == "sha256"_L1 || algorithm == "sha512"_L1) &&
        hexHash != digest.mid(colon + 1).toLower().toLatin1())
    {
        return "The download of %1 doesn't match the checksum published for it. Try again; if it keeps happening, the "
               "file may have been replaced."_L1.arg(name);
    }
    return {};
}

void ModRelease::setDownloaded(bool state)
{
    // A release made of several files reports after each one. Only a change is news.
    if (m_downloaded == state)
        return;
    m_downloaded = state;
    emit downloadedChanged(state);
    if (auto mod = qobject_cast<Mod *>(parent()))
        emit mod->releaseDownloadedChanged(this);
}

qint64 ModRelease::size() const
{
    qint64 total = 0;
    for (const auto &asset : m_assets)
        total += asset.size;
    return total;
}

Mod::Mod(QObject *parent)
    : QAbstractListModel{parent}
{
    // These singletons live for the whole process and have no parent. QML assumes it owns a QObject returned from an
    // invokable, and the garbage collector deletes a parentless one once the UI drops it. preferredMod() hands mods to
    // QML that way; the next group() then crashes in vrMods() on the freed object.
    QJSEngine::setObjectOwnership(this, QJSEngine::CppOwnership);

    connect(this, &QAbstractItemModel::modelReset, this, &Mod::releasesChanged);
    connect(this, &Mod::releaseDownloadedChanged, this, &Mod::releasesChanged);
    connect(this, &Mod::releasesChanged, this, &Mod::updatesChanged);
    connect(this, &Mod::currentReleaseChanged, this, &Mod::updatesChanged);

    // This HAS to be called later, or else the vtable won't have been built and therefore calling any virtual functions from
    // the mods model will crash
    QTimer::singleShot(0, this, [this] { ModsFilterModel::registerMod(this); });

    // Execute downloads on the first event tick to give time for the download
    // manager to initialize
    QTimer::singleShot(0, this, [this] {
        QSettings settings;
        settings.beginGroup(settingsGroup());
        if (qint64 id = settings.value("currentRelease"_L1, 0).toLongLong(); id != 0)
        {
            // Most mods build their release list later and pick this up from m_lastCurrentReleaseId then
            m_lastCurrentReleaseId = id;
            if (releaseFromId(id))
                setCurrentRelease(id);
        }
    });

    // A new token has its own budget, and the hourly limit eventually resets. Either is a reason to ask again.
    connect(GitHub::instance(), &GitHub::tokenChanged, this, &Mod::refreshReleases);
    connect(GitHub::instance(), &GitHub::rateLimitLifted, this, &Mod::refreshReleases);
}

int Mod::launchDelay() const
{
    QSettings settings;
    settings.beginGroup(settingsGroup());
    return settings.value("launchDelay"_L1, 15).toInt();
}

void Mod::setLaunchDelay(int seconds)
{
    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.setValue("launchDelay"_L1, seconds);
    emit launchDelayChanged();
}

int Mod::downloadedCount() const
{
    const auto list = releases();
    return std::count_if(list.cbegin(), list.cend(), [](const auto r) { return r->downloaded(); });
}

bool Mod::hasNightlies() const
{
    const auto list = releases();
    return std::any_of(list.cbegin(), list.cend(), [](const auto r) { return r->nightly(); });
}

bool Mod::hasPrereleases() const
{
    const auto list = releases();
    return std::any_of(list.cbegin(), list.cend(), [](const auto r) { return r->prerelease(); });
}

QString Mod::busyKey(const Game *game)
{
    return game ? busyKey(static_cast<int>(game->store()), game->settingsId()) : QString{};
}

QString Mod::busyKey(int store, const QString &settingsId)
{
    return QString::number(store) + '/'_L1 + settingsId;
}

bool Mod::isBusyForGame(const Game *game) const
{
    return game && m_busyGames.contains(busyKey(game));
}

void Mod::setBusyForGame(const Game *game, bool busy)
{
    if (!game)
        return;
    setBusyForGame(static_cast<int>(game->store()), game->settingsId(), busy);
}

void Mod::setBusyForGame(int store, const QString &settingsId, bool busy)
{
    const auto key = busyKey(store, settingsId);
    if (busy == m_busyGames.contains(key))
        return;
    if (busy)
        m_busyGames.insert(key);
    else
        m_busyGames.remove(key);
    emit busyChanged();
}

bool Mod::dependenciesSatisfied(const Game *game) const
{
    for (const auto d : dependencies())
    {
        if (!d->isInstalledForGame(game))
            return false;
    }
    return true;
}

QString Mod::missingDependencies(const Game *game) const
{
    QStringList deps;
    for (const auto d : dependencies())
        if (!d->isInstalledForGame(game))
            deps << "- "_L1 + d->displayName();
    return deps.join('\n');
}

ModRelease *Mod::currentRelease() const
{
    return m_currentRelease;
}

ModRelease *Mod::releaseFromId(const qint64 id) const
{
    for (const auto release : releases())
        if (release->id() == id)
            return release;
    return nullptr;
}

ModRelease *Mod::newestOfferedRelease() const
{
    QSettings settings;
    settings.beginGroup(settingsGroup());
    const bool nightlies = settings.value("showNightlies"_L1, false).toBool();
    const bool prereleases = settings.value("showPrereleases"_L1, false).toBool();

    ModRelease *newest = nullptr;
    for (const auto release : releases())
    {
        // The same releases ModReleaseFilter lists before any search
        if ((release->nightly() && !nightlies) || (release->prerelease() && !prereleases) ||
            (!release->downloaded() && release->assets().isEmpty()))
            continue;
        if (!newest || release->timestamp() > newest->timestamp())
            newest = release;
    }
    return newest;
}

ModRelease *Mod::newerRelease() const
{
    if (userManaged())
        return nullptr;
    const auto newest = newestOfferedRelease();
    const auto current = currentRelease();
    if (!newest || !current || newest == current || newest->timestamp() <= current->timestamp())
        return nullptr;
    return newest;
}

ModRelease *Mod::updateForGame(const Game *game) const
{
    if (!game || userManaged() || type() != Type::Installable)
        return nullptr;

    // The mods page asks this for every game in the library, so the saved version is checked before anything on disk
    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    // Nothing recorded means Kaon didn't put it there, e.g. a runtime found already in the prefix
    const auto installedId = settings.value("installedVersion"_L1).toLongLong();
    if (installedId == 0)
        return nullptr;
    const auto newest = newestOfferedRelease();
    if (!newest || installedId == newest->id())
        return nullptr;
    if (const auto installed = releaseFromId(installedId); installed && installed->timestamp() >= newest->timestamp())
        return nullptr;
    return isInstalledForGame(game) ? newest : nullptr;
}

ModRelease *Mod::releaseInstalledForGame(const Game *game)
{
    if (!game)
        return nullptr;

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    return releaseFromId(settings.value("installedVersion"_L1).toLongLong());
}

QString Mod::releaseTitle(const ModRelease *release) const
{
    if (!release)
        return {};
    const auto name = release->name();
    return name.contains(displayName(), Qt::CaseInsensitive) ? name : displayName() + ' ' + name;
}

QString Mod::releaseLabel(const ModRelease *release) const
{
    if (!release)
        return {};

    // Whoever names releases is free with spaces and capitals: "BepInExConfigManager 1.3.0"
    const auto name = release->name();
    const auto mine = displayName();
    qsizetype n = 0, m = 0;
    while (n < name.size() && m < mine.size())
    {
        if (name.at(n).isSpace())
            ++n;
        else if (mine.at(m).isSpace())
            ++m;
        else if (name.at(n).toLower() == mine.at(m).toLower())
        {
            ++n;
            ++m;
        }
        else
            break;
    }
    // Only a whole word counts as the mod's name
    if (m < mine.size() || (n < name.size() && name.at(n).isLetterOrNumber()))
        return name;
    const auto rest = name.mid(n).trimmed();
    return rest.isEmpty() ? name : rest;
}

int Mod::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return releases().count();
}

QVariant Mod::data(const QModelIndex &index, int role) const
{
    const auto list = releases();
    if (!index.isValid() || index.row() < 0 || index.row() >= list.size())
        return {};
    const auto *item = list.at(index.row());
    switch (role)
    {
    case Roles::Id:
        return item->id();
    case Qt::DisplayRole:
    case Roles::Name:
        return item->name();
    case Roles::Timestamp:
        return item->timestamp();
    case Roles::Downloaded:
        return item->downloaded();
    }

    return {};
}

QHash<int, QByteArray> Mod::roleNames() const
{
    return {{Roles::Id, "id"_ba},
            {Roles::Name, "name"_ba},
            {Roles::Timestamp, "timestamp"_ba},
            {Roles::Downloaded, "downloaded"_ba}};
}

void Mod::setCurrentRelease(const qint64 id, const bool remember)
{
    const auto newVersion = releaseFromId(id);
    if (!newVersion)
    {
        qCWarning(logger()) << "Attempted to activate nonexistent %1"_L1.arg(displayName());
        Aptabase::instance()->track("nonexistent-mod-activation-bug",
                                    {{"mod"_L1, displayName()}, {"id"_L1, QString::number(id)}});
        return;
    }

    m_currentRelease = newVersion;
    emit currentReleaseChanged(m_currentRelease);

    if (!remember)
        return;
    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.setValue("currentRelease"_L1, id);
}

void Mod::clearCurrentRelease()
{
    if (m_currentRelease)
    {
        m_currentRelease = nullptr;
        emit currentReleaseChanged(nullptr);
    }

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.remove("currentRelease"_L1);
}

void Mod::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    if (!QFileInfo::exists(exe.executable))
    {
        Aptabase::instance()->track("nonexistent-executable-mod-install-bug",
                                    {{"executable"_L1, QFileInfo{exe.executable}.fileName()}, {"game"_L1, game->name()}});
        fail("Kaon couldn't find %1. Rescan your libraries and try again."_L1.arg(exe.executable));
        return;
    }

    // An install that took a while records what it put there, not what the version menu says by now
    const auto releaseId = m_finishingReleaseId != 0 ? m_finishingReleaseId : m_currentRelease ? m_currentRelease->id() : 0;
    const auto release = releaseFromId(releaseId);
    Aptabase::instance()->track("install-"_L1 + settingsGroup(),
                                {{"version"_L1, release ? release->name() : QString{}}, {"game"_L1, game->name()}});

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    if (releaseId != 0)
        settings.setValue("installedVersion"_L1, releaseId);

    emit installedInGameChanged(game);
}

QString Mod::recordKey(const QString &path)
{
    return QDir::cleanPath(path).toCaseFolded();
}

QHash<QString, Mod *> Mod::filesOtherModsRecorded(const Game *game) const
{
    QHash<QString, Mod *> files;
    if (!game)
        return files;
    QSettings settings;
    for (const auto other : ModsFilterModel::allMods())
    {
        if (other == this)
            continue;
        settings.beginGroup(other->settingsGroup());
        settings.beginGroup(game->settingsId());
        const auto recorded = settings.value("installedFiles"_L1).toStringList();
        settings.endGroup();
        settings.endGroup();
        // A record outlives files someone deleted by hand. Only a mod that is still there needs its files.
        if (recorded.isEmpty() || !other->isInstalledForGame(game))
            continue;
        for (const auto &path : recorded)
            if (!path.isEmpty() && !files.contains(recordKey(path)))
                files.insert(recordKey(path), other);
    }
    return files;
}

Mod *Mod::otherModOnSameLoader(const Game *game) const
{
    if (!game || proxyLoader().isEmpty())
        return nullptr;
    for (const auto other : ModsFilterModel::allMods())
        if (other != this && other->proxyLoader() == proxyLoader() && !other->proxyDllsInGame(game).isEmpty())
            return other;
    return nullptr;
}

QMap<int, Game::LaunchOption> Mod::acceptableInstallCandidates(const Game *game) const
{
    if (!compatibleEngines().testFlag(game->engine()))
        return {};
    auto copy = game->executables();
    copy.removeIf([this](const std::pair<int, Game::LaunchOption> &exe) {
        // Every mod here hooks x86 or x64 code. A game that also ships an Arm64 build keeps its x64 one on offer.
        return !supportsPlatform(exe.second.platform) || exe.second.arch == Game::Architecture::Arm64 ||
               !QFileInfo::exists(exe.second.executable);
    });
    return copy;
}

QString Mod::platformNote() const
{
    const bool windowsBuild = supportsPlatform(Game::Platform::Windows);
    const bool linuxBuild = supportsPlatform(Game::Platform::Linux);
    if (windowsBuild && linuxBuild)
        return "Works with a game's Windows build, run through Proton or Wine, or with its native Linux build."_L1;
    if (linuxBuild)
        return "Works with a game's native Linux build. A game Steam runs through Proton has to be switched back."_L1;
    return "Works with a game's Windows build, run through Proton or Wine. A game Steam runs natively has to be switched "
           "to Proton."_L1;
}

bool Mod::fitsAnotherBuild(const Game *game) const
{
    if (!game || !supportsEngine(game->engine()) || (gameSpecific() && !targetsGame(game)))
        return false;
    // If a build the mod works with is on disk and the mod still doesn't fit, switching builds won't change that
    const auto installed = game->installedPlatforms();
    return game->platforms().testAnyFlags(platforms()) && installed.toInt() != 0 && !installed.testAnyFlags(platforms());
}

ModReleaseFilter::ModReleaseFilter(QObject *parent)
    : QSortFilterProxyModel{parent}
{
    setSortRole(Mod::Roles::Timestamp);
    setDynamicSortFilter(true);
    sort(0);
}

void ModReleaseFilter::setMod(Mod *mod)
{
    if (m_mod)
        disconnect(m_mod, &QAbstractItemModel::modelReset, this, &ModReleaseFilter::totalCountChanged);
    m_mod = mod;
    setSourceModel(mod);
    emit modChanged(mod);
    emit totalCountChanged();
    if (!m_mod)
        return;

    // Every release list is rebuilt with beginResetModel, so the unfiltered count keeps itself live for QML
    connect(m_mod, &QAbstractItemModel::modelReset, this, &ModReleaseFilter::totalCountChanged);

    QSettings settings;
    settings.beginGroup(m_mod->settingsGroup());
    setShowNightlies(settings.value("showNightlies"_L1, false).toBool());
    setShowPrereleases(settings.value("showPrereleases"_L1, false).toBool());
    // A search typed for one mod must not hide another mod's releases when the menu is reused
    setFilterText({});
}

int ModReleaseFilter::totalCount() const
{
    return m_mod ? m_mod->rowCount() : 0;
}

void ModReleaseFilter::setShowNightlies(bool state)
{
    beginFilterChange();
    m_showNightlies = state;
    endFilterChange();

    emit showNightliesChanged(state);

    if (m_mod)
    {
        QSettings settings;
        settings.beginGroup(m_mod->settingsGroup());
        // Against what is saved, not this filter's last mod: a menu reused for another mod changes nothing
        const bool changed = settings.value("showNightlies"_L1, false).toBool() != m_showNightlies;
        settings.setValue("showNightlies"_L1, m_showNightlies);
        if (changed)
            emit m_mod->updatesChanged();
    }
}

void ModReleaseFilter::setShowPrereleases(bool state)
{
    beginFilterChange();
    m_showPrereleases = state;
    endFilterChange();

    emit showPrereleasesChanged(state);

    if (m_mod)
    {
        QSettings settings;
        settings.beginGroup(m_mod->settingsGroup());
        // Against what is saved, not this filter's last mod: a menu reused for another mod changes nothing
        const bool changed = settings.value("showPrereleases"_L1, false).toBool() != m_showPrereleases;
        settings.setValue("showPrereleases"_L1, m_showPrereleases);
        if (changed)
            emit m_mod->updatesChanged();
    }
}

void ModReleaseFilter::setFilterText(const QString &text)
{
    const auto trimmed = text.trimmed();
    if (trimmed == m_filterText)
        return;
    beginFilterChange();
    m_filterText = trimmed;
    endFilterChange();

    emit filterTextChanged(m_filterText);
}

bool ModReleaseFilter::filterAcceptsRow(int row, const QModelIndex &parent) const
{
    if (!m_mod)
        return false;

    const auto release =
        m_mod->releaseFromId(sourceModel()->data(sourceModel()->index(row, 0, parent), Mod::Roles::Id).toLongLong());

    if (!release || (!release->downloaded() && release->assets().isEmpty()))
        return false;
    if (!m_showNightlies && release->nightly())
        return false;
    if (!m_showPrereleases && release->prerelease())
        return false;
    if (!m_filterText.isEmpty() && !release->name().contains(m_filterText, Qt::CaseInsensitive))
        return false;

    return QSortFilterProxyModel::filterAcceptsRow(row, parent);
}

bool ModReleaseFilter::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    return left.data(Mod::Roles::Timestamp).toDateTime() > right.data(Mod::Roles::Timestamp).toDateTime();
}

void Mod::fail(const QString &message)
{
    qCWarning(logger()).noquote() << message;
    emit installFailed(message);
}

void Mod::failDownload(const QString &message)
{
    qCWarning(logger()).noquote() << message;
    emit downloadFailed(message);
    // A file that was replaced after Kaon last read the list of releases looks just like a damaged one. With a fresh
    // list, trying again gets the file that is there now.
    refreshReleases();
}

void Mod::failUninstall(const QString &message)
{
    qCWarning(logger()).noquote() << message;
    emit uninstallFailed(message);
}

void Mod::downloadAndUnpack(const ModRelease *release,
                            const ModRelease::Asset &asset,
                            const QString &dir,
                            const QString &mustContain,
                            std::function<void()> done,
                            std::function<QString(const QString &dir)> check)
{
    DownloadManager::FileDownload download;
    download.request = QNetworkRequest{asset.url};
    download.prettyName = releaseTitle(release);
    // Only kept until it is unpacked
    download.file = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/downloads/"_L1 +
                    QString::number(release->id()) + '-' + QFileInfo{asset.name}.fileName();
    download.keepFile = false;
    download.algorithm = asset.hashAlgorithm();
    download.process = [asset, dir, mustContain, check](const QString &path, qint64 size, const QByteArray &hash) {
        if (auto error = asset.checkDownload(size, hash); !error.isEmpty())
            return error;
        if (QString error; !Archive::extractFresh(path, dir, mustContain, &error))
            return error;
        if (check)
        {
            if (auto error = check(dir); !error.isEmpty())
            {
                QDir{dir}.removeRecursively();
                return error;
            }
        }
        return QString{};
    };
    download.success = std::move(done);
    download.rejected = [this](const QString &why) { failDownload(why); };
    download.failure = [this](QNetworkReply::NetworkError error, const QString &message) {
        if (error != QNetworkReply::OperationCanceledError)
            qCWarning(logger()).noquote() << "Download" << displayName() << "failed:" << message;
    };
    DownloadManager::instance()->downloadFile(std::move(download));
}

void Mod::launchMod(Game *game)
{
    if (!game || !currentRelease())
        return;

    Aptabase::instance()->track("launch-%1"_L1.arg(settingsGroup()),
                                {{"version"_L1, currentRelease()->name()}, {"game"_L1, game->name()}});
    // UEVR and its forks read one profile folder, and a fork must not start on settings another one wrote
    if (supportsProfiles())
        UevrProfiles::switchConfigTo(game, settingsGroup());
    launchModImpl(game);
}

void Mod::autoLaunch(Game *game)
{
    if (!game || !currentRelease())
        return;

    Aptabase::instance()->track("launch-%1"_L1.arg(settingsGroup()),
                                {{"version"_L1, currentRelease()->name()}, {"game"_L1, game->name()}, {"auto"_L1, true}});
    if (supportsProfiles())
        UevrProfiles::switchConfigTo(game, settingsGroup());
    autoLaunchImpl(game);
}

QString Mod::exportProfile(Game *game, const QUrl &destination)
{
    if (!game || !supportsProfiles())
        return "%1 has no profiles to export."_L1.arg(displayName());
    // The folder may hold another build's settings. The export is of this one's, as it would launch.
    UevrProfiles::switchConfigTo(game, settingsGroup());
    return UevrProfiles::exportProfile(game, destination.isLocalFile() ? destination.toLocalFile() : destination.toString());
}

QString Mod::profileBackupFolder(Game *game) const
{
    return supportsProfiles() ? UevrProfiles::backupFolder(game) : QString{};
}

bool Mod::openProfileBackups(Game *game) const
{
    const auto folder = profileBackupFolder(game);
    return !folder.isEmpty() && QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

void Mod::importProfile(Game *game, const QUrl &source, bool trustDlls)
{
    Q_UNUSED(trustDlls)
    emit profileImported(game, source, "%1 has no profiles to import."_L1.arg(displayName()), false);
}

void Mod::importProfileInBackground(
    Game *game, const QUrl &source, bool trustDlls, std::function<void(Game *game)> then, bool announce)
{
    const auto report = [this, source, announce](Game *game, const QString &error, bool replaced) {
        if (!error.isEmpty())
            qCWarning(logger()).noquote() << "Profile" << source.fileName() << "not imported:" << error;
        if (announce)
            emit profileImported(game, source, error, replaced);
    };
    if (!game)
    {
        report(nullptr, "Kaon couldn't find that game."_L1, false);
        return;
    }
    if (!supportsProfiles())
    {
        report(game, "%1 has no profiles to import."_L1.arg(displayName()), false);
        return;
    }
    // Says so while an import writes to the game's profile folders: this mod's, another UEVR build's, or one for another
    // library entry in the same prefix
    if (const auto hold = profileHoldReason(game); !hold.isEmpty())
    {
        report(game, hold, false);
        return;
    }
    if (isBusyForGame(game))
    {
        report(game, "%1 is busy with %2. Try again once it's done."_L1.arg(displayName(), game->name()), false);
        return;
    }

    const auto store = static_cast<int>(game->store());
    const auto settingsId = game->settingsId();
    setBusyForGame(game, true);
    UevrProfiles::importProfile(
        this,
        game,
        source,
        settingsGroup(),
        trustDlls,
        [this, store, settingsId, source, announce, report, then = std::move(then)](
            Game *game, const UevrProfiles::ImportResult &result) {
            setBusyForGame(store, settingsId, false);
            if (result.needsTrust && game)
            {
                if (announce)
                    emit profileNeedsTrust(game, source);
                return;
            }
            if (result.needsTrust || !result.error.isEmpty())
            {
                report(game, result.needsTrust ? "That game is no longer in the library."_L1 : result.error, false);
                return;
            }
            if (game)
            {
                if (then)
                    then(game);
                emit installedInGameChanged(game);
            }
            report(game, {}, result.replaced);
        });
}

void Mod::installMod(Game *game)
{
    // A profile import, say, is still working on this game
    if (!game || isBusyForGame(game))
        return;
    if (!currentRelease())
    {
        fail("Kaon doesn't have a list of %1 versions yet. Check your connection and try again."_L1.arg(displayName()));
        return;
    }

    auto exes = acceptableInstallCandidates(game).values();
    QSet<QString> seen;
    exes.removeIf([&seen](const auto &exe) {
        if (seen.contains(exe.executable))
            return true;
        else
        {
            seen.insert(exe.executable);
            return false;
        }
    });
    // What goes into the prefix is installed the same way whichever executable it is installed for
    if (installsIntoPrefix() && exes.size() > 1)
        exes.resize(1);
    if (exes.size() > 1)
    {
        if (const auto preferred = preferredInstallCandidates(game, exes); !preferred.isEmpty())
            exes = preferred;
    }

    switch (exes.size())
    {
    case 0:
        Aptabase::instance()->track("no-executable-mod-install-bug", {{"mod"_L1, displayName()}, {"game"_L1, game->name()}});
        fail("%1 has no executable that %2 can be installed for."_L1.arg(game->name(), displayName()));
        break;
    case 1:
        installUnlessTaken(game, exes.first());
        break;
    default:
    {
        // The dialog can still be open when a rescan deletes this Game. Install into whichever object replaced it.
        const auto store = static_cast<int>(game->store());
        const auto id = game->settingsId();
        auto m =
            new GameExecutablePickerModel{this, game, exes, [this, store, id](const Game::LaunchOption &exe) {
                                              if (auto *current = GamesFilterModel::instance()->gameByIdentity(store, id))
                                                  installUnlessTaken(current, exe);
                                          }};
        emit requestChooseLaunchOption(m);
        break;
    }
    }
}

void Mod::installUnlessTaken(Game *game, const Game::LaunchOption &exe)
{
    if (const auto conflict = proxyDllConflict(game, exe); !conflict.isEmpty())
    {
        fail(conflict);
        return;
    }
    installModImpl(game, exe);
}

namespace
{
    // Wine finds DLLs without regard to case, so DXGI.dll and dxgi.dll are the same file to a game
    QString proxyDllKey(const QString &path)
    {
        return QDir::cleanPath(QFileInfo{path}.absoluteFilePath()).toCaseFolded();
    }
} // namespace

QStringList Mod::existingProxyDlls(const Game *game) const
{
    QStringList found;
    if (!game || !isInstalledForGame(game))
        return found;
    for (const auto &exe : acceptableInstallCandidates(game))
        for (const auto &path : proxyDllsFor(game, exe))
            if (!found.contains(path) && QFileInfo::exists(path))
                found << path;
    return found;
}

QString Mod::proxyDllConflict(const Game *game, const Game::LaunchOption &exe) const
{
    if (!game)
        return {};
    QHash<QString, QString> wanted;
    for (const auto &path : proxyDllsFor(game, exe))
        wanted.insert(proxyDllKey(path), path);
    if (wanted.isEmpty())
        return {};

    for (const auto other : ModsFilterModel::allMods())
    {
        if (other == this || (!proxyLoader().isEmpty() && other->proxyLoader() == proxyLoader()))
            continue;
        for (const auto &path : other->proxyDllsInGame(game))
        {
            const auto it = wanted.constFind(proxyDllKey(path));
            if (it == wanted.cend())
                continue;
            const auto file = QFileInfo{*it}.fileName();
            auto message = "%1 already loads through %2 in %3's folder, and only one mod can. Turn %1 off for this "
                           "game first"_L1.arg(other->displayName(), file, game->name());
            if (proxyDllChoices().size() > 1)
                message += ", or give %1 another DLL name"_L1.arg(displayName());
            return message + '.'_L1;
        }
    }
    return {};
}

QString Mod::proxyDllConflictInGame(const Game *game) const
{
    if (!game)
        return {};
    QString first;
    for (const auto &exe : acceptableInstallCandidates(game))
    {
        const auto conflict = proxyDllConflict(game, exe);
        if (conflict.isEmpty())
            return {};
        if (first.isEmpty())
            first = conflict;
    }
    return first;
}

void Mod::uninstallMod(Game *game)
{
    if (!game)
        return;
    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    settings.remove("installedVersion"_L1);

    emit installedInGameChanged(game);
}
