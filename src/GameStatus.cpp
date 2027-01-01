#include "GameStatus.h"

#include <algorithm>
#include <iterator>

#include <QDataStream>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGuiApplication>
#include <QHash>
#include <QLocale>
#include <QLoggingCategory>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include "CustomGames.h"
#include "CustomUEVR.h"
#include "DownloadManager.h"
#include "Epic.h"
#include "GameExecutablePickerModel.h"
#include "GamesFilterModel.h"
#include "Heroic.h"
#include "Itch.h"
#include "LaunchOptions.h"
#include "Launcher.h"
#include "LibraryCache.h"
#include "ModsFilterModel.h"
#include "Steam.h"
#include "UEVRAFW.h"
#include "UevrPlugins.h"
#include "UnrealVrPlugins.h"
#include "VrEnvironment.h"
#include "WinePrefix.h"

Q_LOGGING_CATEGORY(GameStatusLog, "gamestatus")

namespace
{
    QVariantMap makeStep(const QString &key,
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

    bool stillChecking(const Game *game)
    {
        return game && game->awaitingLibraryCheck();
    }

    QString launcherName(const Game *game)
    {
        switch (game->store())
        {
        case Game::Store::Steam:
            return game->flatpakAppId().isEmpty() ? "Steam"_L1 : "Flatpak Steam"_L1;
        case Game::Store::Heroic:
            return game->flatpakAppId().isEmpty() ? "Heroic"_L1 : "Flatpak Heroic"_L1;
        case Game::Store::Epic:
            return "Epic"_L1;
        case Game::Store::Itch:
            return "Itch"_L1;
        default:
            return "its launcher"_L1;
        }
    }

    // The release an update for this step's mod would bring: a newer one for the game's install, or for a mod that runs
    // from Kaon's copy (UEVR), a newer one than the copy in use
    ModRelease *updateTarget(const Mod *mod, const Game *game)
    {
        return mod->type() == Mod::Type::Installable ? mod->updateForGame(game) : mod->newerRelease();
    }

    // Puts an Update button on a step whose mod has a newer release. Its state stays "ok": an update is never what keeps a
    // game from VR, and Set up doesn't run it.
    void offerUpdate(QVariantMap &step, const Mod *mod, const Game *game)
    {
        const auto target = updateTarget(mod, game);
        if (!target)
            return;
        step["detail"_L1] = "%1. %2 is out."_L1.arg(step.value("detail"_L1).toString(), mod->releaseTitle(target));
        step["action"_L1] = "update"_L1;
        step["actionLabel"_L1] = "Update"_L1;
        step["update"_L1] = target->name();
    }

    QString engineName(Game::Engine engine)
    {
        switch (engine)
        {
        case Game::Engine::Unreal:
            return "Unreal Engine"_L1;
        case Game::Engine::Unity:
            return "Unity"_L1;
        case Game::Engine::Godot:
            return "Godot"_L1;
        case Game::Engine::Source:
            return "Source"_L1;
        default:
            return {};
        }
    }

    QString formatSize(qint64 bytes)
    {
        return QLocale{}.formattedDataSize(bytes, 0, QLocale::DataSizeSIFormat);
    }

    // The Proton or Wine build a game runs with, named the way a person would. Proton keeps its Wine binary at
    // <tool>/files/bin/wine, <tool>/files/bin-arm64/wine or <tool>/dist/bin/wine; anything else is shown as a path.
    QString compatToolName(const Game *game)
    {
        QDir dir = QFileInfo{game->wineBinary()}.dir();
        if ((dir.dirName() == "bin"_L1 || dir.dirName() == "bin-arm64"_L1) && dir.cdUp() &&
            (dir.dirName() == "files"_L1 || dir.dirName() == "dist"_L1) && dir.cdUp())
            return dir.dirName();
        return game->wineBinary();
    }

    QString gameKey(const Game *game)
    {
        return QString::fromLatin1(QMetaEnum::fromType<Game::Store>().valueToKey(static_cast<quint64>(game->store()))) +
               '/' + game->settingsId();
    }

    // Kaon starts games added by hand and itch games itself, with plain Wine and the launch options its mods need. The
    // itch app has no way to start a game, and nothing else is there to.
    bool startedByKaon(const Game *game)
    {
        return game->store() == Game::Store::Custom || game->store() == Game::Store::Itch;
    }

    // The step actions Set up runs one after another without asking
    bool setsUpByItself(const QString &action)
    {
        return action == "download"_L1 || action == "install"_L1 || action == "setDllOverrides"_L1;
    }

    // log.txt is the file UEVR's injected DLL writes in each UnrealVRMod/<exe stem> folder.
    bool isUevrLogFile(const QString &name)
    {
        return name.compare("log.txt"_L1, Qt::CaseInsensitive) == 0;
    }

    QString shareableName(QString name)
    {
        name.replace('/'_L1, '-'_L1);
        name.replace('\\'_L1, '-'_L1);
        name = name.trimmed();
        if (name.isEmpty() || name == "."_L1 || name == ".."_L1)
            return "game"_L1;
        return name;
    }

    bool copyReplacing(const QString &from, const QString &to)
    {
        if (QFileInfo::exists(to) && !QFile::remove(to))
            return false;
        return QFile::copy(from, to);
    }
} // namespace

GameStatus *GameStatus::instance()
{
    static auto s = new GameStatus;
    return s;
}

GameStatus::GameStatus(QObject *parent)
    : QObject{parent}
{
    loadStatuses();

    auto dm = DownloadManager::instance();
    connect(dm, &DownloadManager::downloadingChanged, this, [this, dm] {
        // Anything still pending once the queue is empty failed without reporting it
        if (!dm->downloading())
        {
            m_pendingDownloads.clear();
            m_installAfterDownload.clear();
        }
        invalidate();
    });
    connect(dm, &DownloadManager::currentDownloadNameChanged, this, [this, dm] {
        // Cover art and release lists come in by the dozen, and no status depends on them
        if (!dm->background())
            invalidate();
    });
    // Whatever was waiting to be installed from a download that failed or was cancelled has nothing to install
    const auto forget = [this](const QString &name) {
        for (auto it = m_pendingDownloads.begin(); it != m_pendingDownloads.end();)
        {
            if (it.value() != name)
            {
                ++it;
                continue;
            }
            if (const auto mod = modForKey(it.key().section('/'_L1, 0, 0)))
                m_installAfterDownload.remove(mod);
            it = m_pendingDownloads.erase(it);
        }
        invalidate();
    };
    connect(dm, &DownloadManager::downloadFailed, this, forget);
    connect(dm, &DownloadManager::downloadCanceled, this, forget);

    // Searching, filtering and sorting change which games are on show, not what any of them needs. Games coming and
    // going does, and a rescan brings a new object for every game.
    connect(GamesFilterModel::instance(), &GamesFilterModel::libraryRevisionChanged, this, &GameStatus::invalidate);
    connect(Steam::instance(), &Steam::launchOptionsChanged, this, &GameStatus::invalidate);
    connect(Steam::instance(), &Steam::hasSteamVRChanged, this, &GameStatus::invalidate);
    // Flipping auto-attach shows or hides the delay stepper on the game's page
    connect(Launcher::instance(), &Launcher::autoAttachChanged, this, &GameStatus::invalidate);
    watchVrEnvironment();

    // Whether a game is running decides what may be changed in its prefix, and nothing announces a game starting or
    // quitting. Looking is cheap, and only happens while Kaon is the window in use.
    auto games = new QTimer{this};
    games->setInterval(2000);
    connect(games, &QTimer::timeout, this, [this] {
        if (const auto running = WinePrefix::prefixesInUse(); running != m_prefixesInUse)
        {
            m_prefixesInUse = running;
            invalidate();
        }
    });

    // Prefixes and installs can change while Kaon is in the background, e.g. when a game is launched from Steam
    if (qGuiApp)
    {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this, games](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive)
            {
                games->stop();
                return;
            }
            m_prefixesInUse = WinePrefix::prefixesInUse();
            games->start();
            invalidate();
        });
        if (qGuiApp->applicationState() == Qt::ApplicationActive)
            games->start();
    }
}

void GameStatus::watch(Mod *mod)
{
    connect(mod, &Mod::installedInGameChanged, this, [this](Game *game) { invalidateGame(game); });
    connect(mod, &Mod::currentReleaseChanged, this, &GameStatus::invalidate);
    connect(mod, &QAbstractItemModel::modelReset, this, &GameStatus::invalidate);
    connect(mod, &Mod::busyChanged, this, [this, mod] {
        // The signal doesn't say which game, so compare with what the mod was busy with before
        const auto library = GamesFilterModel::instance()->library();
        QSet<QString> busy;
        for (const auto game : library)
            if (mod->isBusyForGame(game))
                busy.insert(gameKey(game));
        auto &before = m_busyGames[mod];
        const auto differ = (busy - before) + (before - busy);
        before = busy;

        bool any = false;
        for (const auto game : library)
            if (differ.contains(gameKey(game)))
            {
                invalidateGame(game);
                any = true;
            }
        // A game that has left the library since. Nothing narrower to go on.
        if (!any)
            invalidate();
    });
    connect(mod, &Mod::updatesChanged, this, &GameStatus::invalidate);
    connect(mod, &Mod::requestChooseLaunchOption, this, [this](GameExecutablePickerModel *model) {
        if (m_setUpGame && model)
        {
            m_setUpPicker = model;
            connect(model, &QObject::destroyed, this, [this] {
                if (m_setUpGame)
                    invalidate();
            });
        }
        emit chooseExecutable(model);
    });
    connect(mod, &Mod::installFailed, this, [this, mod](const QString &message) {
        emit actionFailed("%1 didn't install"_L1.arg(mod->displayName()), message);
    });
    connect(mod, &Mod::uninstallFailed, this, [this, mod](const QString &message) {
        emit actionFailed("%1 is still in the game"_L1.arg(mod->displayName()), message);
    });
    connect(mod, &Mod::downloadFailed, this, [this, mod](const QString &message) {
        // Nothing more will come of this download, and nothing may be installed from it
        const auto prefix = mod->settingsGroup() + '/';
        m_pendingDownloads.removeIf([&prefix](const auto &entry) { return entry.key().startsWith(prefix); });
        m_installAfterDownload.remove(mod);
        emit actionFailed("%1 didn't download"_L1.arg(mod->displayName()), message);
        invalidate();
    });
    connect(mod, &Mod::releaseDownloadedChanged, this, [this, mod](ModRelease *release) {
        m_pendingDownloads.remove(downloadKey(mod, release));
        if (release->downloaded() && release == mod->currentRelease() && m_installAfterDownload.contains(mod))
        {
            const auto games = m_installAfterDownload.take(mod);
            for (const auto &game : games)
                if (game)
                    mod->installMod(game);
        }
        invalidate();
    });
    invalidate();
}

void GameStatus::invalidate()
{
    m_cache.clear();
    // Read again too, in case a rescan brought games under keys of their own
    m_preferredMods.clear();
    m_nativeVrOverrides.clear();
    scheduleChanged();
}

void GameStatus::invalidateGame(const Game *game)
{
    if (!game)
    {
        invalidate();
        return;
    }

    // Games can share a prefix (Heroic's and hand-added ones often do) or a folder, and what is installed there is
    // installed for each of them
    const auto prefix = game->winePrefix();
    const auto folder = game->installDir();
    m_cache.remove(game);
    m_lastSession.remove(gameKey(game));
    for (const auto other : GamesFilterModel::instance()->library())
        if ((!prefix.isEmpty() && other->winePrefix() == prefix) || (!folder.isEmpty() && other->installDir() == folder))
        {
            m_cache.remove(other);
            m_lastSession.remove(gameKey(other));
        }
    scheduleChanged();
}

void GameStatus::refreshGame(const Game *game)
{
    m_cache.remove(game);
    scheduleChanged();
}

const GameStatus::LastStatus *GameStatus::lastStatus(const Game *game) const
{
    if (!game->fromLastSession())
        return nullptr;
    const auto known = m_lastSession.constFind(gameKey(game));
    return known == m_lastSession.cend() ? nullptr : &*known;
}

void GameStatus::loadStatuses()
{
    if (const auto saved = LibraryCache::read("statuses"_L1))
    {
        QDataStream in{saved->content};
        in.setVersion(QDataStream::Qt_6_10);
        qint32 count = 0;
        in >> count;
        for (qint32 i = 0; i < count && in.status() == QDataStream::Ok; ++i)
        {
            QString key;
            LastStatus status;
            in >> key >> status.group >> status.summary;
            m_lastSession.insert(key, status);
        }
        if (in.status() != QDataStream::Ok)
            m_lastSession.clear();
    }

    m_saveStatuses = new QTimer{this};
    m_saveStatuses->setSingleShot(true);
    // Long enough for a burst of changes to pass, e.g. the release lists that come in at startup
    m_saveStatuses->setInterval(5000);
    connect(m_saveStatuses, &QTimer::timeout, this, &GameStatus::saveStatuses);
    connect(this, &GameStatus::changed, m_saveStatuses, qOverload<>(&QTimer::start));
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        if (m_saveStatuses->isActive())
            saveStatuses();
    });
}

void GameStatus::saveStatuses()
{
    const auto library = GamesFilterModel::instance()->library();
    // Games still on show from the last session have nothing newer to say
    if (GamesFilterModel::instance()->scanning() ||
        std::any_of(library.cbegin(), library.cend(), [](const Game *game) { return game->fromLastSession(); }))
    {
        m_saveStatuses->start();
        return;
    }

    QElapsedTimer elapsed;
    elapsed.start();
    // Sorted, so the same statuses are saved as the same bytes
    QMap<QString, LastStatus> statuses;
    for (auto *game : library)
        statuses.insert(gameKey(game), {group(game), summary(game)});

    QByteArray content;
    QDataStream out{&content, QIODevice::WriteOnly};
    out.setVersion(QDataStream::Qt_6_10);
    out << qint32(statuses.size());
    for (auto it = statuses.cbegin(); it != statuses.cend(); ++it)
        out << it.key() << it->group << it->summary;
    LibraryCache::write("statuses"_L1, content);
    if (elapsed.elapsed() > 100)
        qCDebug(GameStatusLog) << "Saving every status took" << elapsed.elapsed() << "ms";
}

GameStatus::GameCache &GameStatus::cacheFor(Game *game) const
{
    auto &entry = m_cache[game];
    if (entry.game != game)
    {
        entry = {};
        entry.game = game;
    }
    return entry;
}

void GameStatus::scheduleChanged()
{
    if (m_changePending)
        return;

    // Coalesce bursts of signals (a rescan touches every game) into one change notification
    m_changePending = true;
    QTimer::singleShot(0, this, [this] {
        m_changePending = false;
        ++m_revision;
        // Every binding that shows a status runs again here, for every game on screen and for the library's groups
        QElapsedTimer timer;
        timer.start();
        emit changed();
        if (timer.elapsed() > 100)
            qCDebug(GameStatusLog) << "Refreshing every status took" << timer.elapsed() << "ms";
        advanceSetUp();
    });
}

void GameStatus::readAhead(const Game *game)
{
    // Not the checks themselves: mods keep track of releases and installs on the UI thread. Listing a folder answers for
    // every file a mod may look for in it, and most of those aren't there. The results are thrown away.
    const auto list = [](const QString &dir, const QStringList &below = {}) {
        const auto names = QDir{dir}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const auto &name : names)
            if (below.contains(name, Qt::CaseInsensitive))
                QDir{dir + '/' + name}.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot);
    };

    game->installedPlatforms();
    for (const auto &root : game->layoutRoots())
    {
        list(root, {"bin"_L1, "BepInEx"_L1});
        list(root + "/bin/x64"_L1);
        list(root + "/BepInEx/core"_L1);
        list(root + "/BepInEx/plugins"_L1);
        QFileInfo::exists(root + "/GameAssembly.dll"_L1);
    }
    for (const auto &dir : game->unrealBinaryDirs())
        list(dir);
    if (game->engine() == Game::Engine::Unreal)
    {
        UnrealVrPlugins::present(game);
        UnrealVrPlugins::disabled(game);
    }

    if (game->noWindowsSupport() || game->winePrefix().isEmpty())
        return;
    const auto prefix = game->winePrefix();
    game->hasValidWine();
    for (const auto name : {"/system.reg"_L1, "/user.reg"_L1, "/dosdevices/c:"_L1, "/drive_c/Kaon/OpenXR-CAS"_L1})
        QFileInfo::exists(prefix + name);
    const auto dotnet = prefix + "/drive_c/Program Files/dotnet"_L1;
    list(dotnet, {"host"_L1, "shared"_L1});
    for (const auto name : {"/host/fxr"_L1, "/shared/Microsoft.NETCore.App"_L1, "/shared/Microsoft.WindowsDesktop.App"_L1})
        list(dotnet + name);
}

QString GameStatus::group(Game *game, int) const
{
    if (!game)
        return "none"_L1;
    if (const auto *last = lastStatus(game))
        return last->group;
    if (stillChecking(game))
        return "setup"_L1;
    if (const auto &cached = cacheFor(game).group)
        return *cached;

    const auto out = [&]() -> QString {
        if (usesNativeVr(game))
            return "native"_L1;
        // A mod that fits once the launcher runs another build still has the switch as its first step
        if (!preferredMod(game) && otherBuildMods(game).isEmpty())
            return "none"_L1;

        bool pending = false;
        for (const auto &value : steps(game))
        {
            const auto state = value.toMap().value("state"_L1).toString();
            if (state == "block"_L1)
                return "none"_L1;
            if (state == "todo"_L1 || state == "busy"_L1 || state == "wait"_L1)
                pending = true;
        }
        return pending ? "setup"_L1 : "ready"_L1;
    }();
    cacheFor(game).group = out;
    return out;
}

QVariantList GameStatus::steps(Game *game, int) const
{
    if (!game)
        return {};
    if (stillChecking(game))
        return {makeStep("libraryCheck"_L1,
                         "Checking the library"_L1,
                         "Kaon is reading this game's files again. Play and setup wait until that finishes."_L1,
                         "wait"_L1)};
    if (const auto &cached = cacheFor(game).steps)
        return *cached;

    QVariantList out;

    if (usesNativeVr(game))
    {
        if (const auto disabled = UnrealVrPlugins::disabled(game); !disabled.isEmpty())
            out << makeStep("vrPlugins"_L1,
                            "Built-in VR plugins disabled"_L1,
                            "%1 %2 disabled for a mod and may stop this game's built-in VR mode from working."_L1.arg(
                                QLocale{}.createSeparatedList(disabled), disabled.size() == 1 ? "was"_L1 : "were"_L1),
                            "warn"_L1,
                            "restoreVrPlugins"_L1,
                            "Restore"_L1);

        for (const auto mod : vrMods(game))
        {
            if (mod->type() != Mod::Type::Installable)
                continue;
            if (mod->isBusyForGame(game))
                out << makeStep(mod->settingsGroup(), mod->displayName(), "Working"_L1, "busy"_L1);
            else if (mod->isInstalledForGame(game))
            {
                const auto installed = mod->releaseInstalledForGame(game);
                auto step = makeStep(mod->settingsGroup(),
                                     installed ? mod->releaseTitle(installed) : mod->displayName(),
                                     "Still installed in the game folder and may get in the way of built-in VR."_L1,
                                     "warn"_L1);
                step["secondaryAction"_L1] = "uninstall"_L1;
                step["secondaryLabel"_L1] = "Uninstall"_L1;
                out << step;
            }
        }

        if (const auto step = launchOptionsStep(game); !step.isEmpty())
            out << step;

        cacheFor(game).steps = out;
        return out;
    }

    if (game->supportsVr() && nativeVrOverridden(game))
    {
        auto step = makeStep("nativeVr"_L1,
                             "Built-in VR ignored"_L1,
                             hasVrModOption(game) ? "Using a VR mod instead"_L1 : "Ignoring built-in VR"_L1,
                             "ok"_L1);
        step["secondaryAction"_L1] = "useNativeVr"_L1;
        step["secondaryLabel"_L1] = "Use built-in VR"_L1;
        out << step;
    }

    const auto build = modBuild(game);
    if (build)
        if (const auto step = platformStep(game, *build); !step.isEmpty())
            out << step;

    // The prefix only matters when the mod runs in it. Without a mod there is no build to go by but the game's own.
    if (build ? build->platform == Game::Platform::Windows : !game->noWindowsSupport())
    {
        if (game->hasValidWine())
            out << makeStep("proton"_L1,
                            game->store() == Game::Store::Custom ? "Wine prefix"_L1 : "Proton prefix"_L1,
                            compatToolName(game),
                            "ok"_L1);
        else if (game->store() == Game::Store::Custom)
            out << makeStep("proton"_L1,
                            "Wine prefix not found"_L1,
                            "The Wine binary or prefix set for this game doesn't exist."_L1,
                            "todo"_L1,
                            "editGame"_L1,
                            "Edit"_L1);
        else
        {
            // A prefix that Wine has set up can be there without the Proton build that made it, e.g. once Steam has
            // removed that version
            const bool prefixOnly = QFileInfo::exists(game->winePrefix() + "/system.reg"_L1);
            const auto detail = prefixOnly ? "This game has a prefix, but Kaon can't find the Proton build it belongs to. "
                                             "Launch the game once from %1, then rescan."_L1 :
                                             "Launch the game once from %1 so it creates one, then rescan."_L1;
            auto step = makeStep("proton"_L1,
                                 prefixOnly ? "Proton build not found"_L1 : "No Proton prefix yet"_L1,
                                 detail.arg(launcherName(game)),
                                 "todo"_L1);
            if (game->canLaunch())
            {
                step["action"_L1] = "launchOnce"_L1;
                step["actionLabel"_L1] = "Launch once"_L1;
            }
            step["secondaryAction"_L1] = "rescan"_L1;
            step["secondaryLabel"_L1] = "Rescan"_L1;
            out << step;
        }
    }

    if (const auto step = vrEnvironmentStep(game); !step.isEmpty())
        out << step;

    if (game->hasAnticheat())
        out << makeStep("anticheat"_L1,
                        "Anticheat detected"_L1,
                        "Online modes may ban modded games. Stay offline to be safe."_L1,
                        "warn"_L1);
    else
        out << makeStep("anticheat"_L1, "No anticheat"_L1, "Nothing found in the game folder"_L1, "ok"_L1);

    if (const auto mod = preferredMod(game))
    {
        if (mod->conflictsWithBundledVrPlugins())
        {
            if (const auto present = UnrealVrPlugins::present(game); !present.isEmpty())
                out << makeStep("vrPlugins"_L1,
                                "Built-in VR plugins"_L1,
                                "This game ships %1, which %2 warns will cause issues. Disabling renames the folders, and "
                                "they can be put back."_L1.arg(QLocale{}.createSeparatedList(present), mod->displayName()),
                                "warn"_L1,
                                "disableVrPlugins"_L1,
                                "Disable"_L1);
            else if (const auto disabled = UnrealVrPlugins::disabled(game); !disabled.isEmpty())
            {
                auto step = makeStep("vrPlugins"_L1,
                                     "Built-in VR plugins disabled"_L1,
                                     "%1 renamed in the game folder"_L1.arg(QLocale{}.createSeparatedList(disabled)),
                                     "ok"_L1);
                step["secondaryAction"_L1] = "restoreVrPlugins"_L1;
                step["secondaryLabel"_L1] = "Restore"_L1;
                out << step;
            }
        }

        for (const auto dep : mod->dependencies())
        {
            const auto key = dep->settingsGroup();
            const auto release = dep->currentRelease();
            if (dep->isBusyForGame(game))
                out << makeStep(key, dep->displayName(), "Installing"_L1, "busy"_L1);
            else if (dep->isInstalledForGame(game))
            {
                auto step = makeStep(key,
                                     dep->displayName(),
                                     dep->installsIntoPrefix() ? "Installed in this game's prefix"_L1 : "Installed"_L1,
                                     "ok"_L1);
                step["secondaryAction"_L1] = dep->hasRepairOption() ? "repair"_L1 : "uninstall"_L1;
                step["secondaryLabel"_L1] = dep->hasRepairOption() ? "Repair or remove"_L1 : "Uninstall"_L1;
                offerUpdate(step, dep, game);
                out << step;
            }
            else if (release && isDownloading(dep, release))
                out << makeStep(key, dep->displayName(), "Downloading"_L1, "busy"_L1);
            else if (const auto hold = dep->installHoldReason(game); !hold.isEmpty())
                out << makeStep(key, dep->displayName(), hold, "wait"_L1);
            else if (!release)
                out << makeStep(key,
                                dep->displayName(),
                                "Looking for releases. Check your connection if this doesn't change."_L1,
                                "wait"_L1,
                                "refresh"_L1,
                                "Check again"_L1);
            else
            {
                QString detail = dep->installsIntoPrefix() ? "Not installed in this game's prefix"_L1 : "Not installed"_L1;
                if (release && !release->downloaded() && release->size() > 0)
                    detail += ". Downloads %1 first."_L1.arg(formatSize(release->size()));
                out << makeStep(key, dep->displayName(), detail, "todo"_L1, "install"_L1, "Install"_L1);
            }
        }

        const auto key = mod->settingsGroup();
        const auto release = mod->currentRelease();
        const bool installable = mod->type() == Mod::Type::Installable;
        if (!release)
        {
            if (mod->userManaged())
            {
                auto step = makeStep(key,
                                     mod->displayName(),
                                     "No custom UEVR build is installed yet. Pick a UEVR executable from disk, or drop an "
                                     "extracted UEVR folder into Kaon's custom UEVR folder."_L1,
                                     "todo"_L1,
                                     "installCustomUevr"_L1,
                                     "Install custom UEVR..."_L1);
                step["secondaryAction"_L1] = "openCustomUevrFolder"_L1;
                step["secondaryLabel"_L1] = "Open folder"_L1;
                out << step;
            }
            else
                out << makeStep(key,
                                mod->displayName(),
                                "Looking for releases. Check your connection if this doesn't change."_L1,
                                "wait"_L1,
                                "refresh"_L1,
                                "Check again"_L1);
        }
        else if (installable && mod->isInstalledForGame(game))
        {
            const auto installed = mod->releaseInstalledForGame(game);
            auto step = makeStep(key,
                                 installed ? mod->releaseTitle(installed) : mod->displayName(),
                                 "Installed in the game folder"_L1,
                                 "ok"_L1);
            step["secondaryAction"_L1] = "uninstall"_L1;
            step["secondaryLabel"_L1] = "Uninstall"_L1;
            offerUpdate(step, mod, game);
            out << step;
        }
        else if (mod->isBusyForGame(game))
            out << makeStep(key, mod->releaseTitle(release), "Installing"_L1, "busy"_L1);
        else if (isDownloading(mod, release))
            out << makeStep(key, mod->releaseTitle(release), "Downloading"_L1, "busy"_L1);
        else if (const auto hold = mod->installHoldReason(game); installable && !hold.isEmpty())
        {
            if (release->downloaded())
                out << makeStep(key, mod->releaseTitle(release), hold, "wait"_L1);
            else
                out << makeStep(key, mod->releaseTitle(release), hold, "todo"_L1, "download"_L1, "Download"_L1);
        }
        else if (!release->downloaded())
        {
            QString detail = installable ? "Not installed in this game"_L1 : "Not downloaded yet"_L1;
            if (release->size() > 0)
                detail += installable ? ". Downloads %1 first."_L1.arg(formatSize(release->size())) :
                                        " (%1)"_L1.arg(formatSize(release->size()));
            out << makeStep(key,
                            mod->releaseTitle(release),
                            detail,
                            "todo"_L1,
                            installable ? "install"_L1 : "download"_L1,
                            installable ? "Install"_L1 : "Download"_L1);
        }
        else if (installable)
            out << makeStep(key,
                            mod->releaseTitle(release),
                            "Downloaded, not installed in this game"_L1,
                            "todo"_L1,
                            "install"_L1,
                            "Install"_L1);
        else
        {
            auto step =
                makeStep(key, mod->releaseTitle(release), mod->userManaged() ? "Installed"_L1 : "Downloaded"_L1, "ok"_L1);
            offerUpdate(step, mod, game);
            out << step;
        }
    }

    if (const auto step = launchOptionsStep(game); !step.isEmpty())
        out << step;

    // Soft guidance from the preferred mod (e.g. AFW in-game toggles Kaon can't verify itself).
    if (const auto mod = preferredMod(game))
        for (const auto &hint : mod->softHints(game))
            out << hint;

    cacheFor(game).steps = out;
    return out;
}

QList<Mod *> GameStatus::modsWithLaunchOptions(Game *game) const
{
    QList<Mod *> mods;
    // A game using its own VR mode isn't played with a mod, even where one would fit its engine. And until a mod is in
    // the game, there is nothing for launch options to load.
    if (const auto mod = usesNativeVr(game) ? nullptr : preferredMod(game);
        mod && (mod->type() == Mod::Type::Launchable || mod->isInstalledForGame(game)))
        mods << mod;
    for (const auto mod : extraMods(game))
        if (mod->isInstalledForGame(game))
            mods << mod;
    mods.removeIf([game](Mod *mod) { return mod->launchOptionsForGame(game).isEmpty(); });
    return mods;
}

QVariantMap GameStatus::launchOptionsStep(Game *game) const
{
    // Kaon passes these along itself to the games it starts
    if (startedByKaon(game))
        return {};

    const auto mods = modsWithLaunchOptions(game);
    if (mods.isEmpty())
        return {};

    QStringList parts, conflicts, names;
    for (const auto mod : mods)
    {
        parts << mod->launchOptionsForGame(game);
        conflicts << mod->conflictingLaunchOptions();
        names << mod->displayName();
    }
    const auto required = LaunchOptions::merge(parts);
    if (game->store() != Game::Store::Steam)
        return launcherOptionsStep(game, required, names);

    // Steam keeps what the player typed in a file Kaon can read
    const auto current = Steam::instance()->launchOptions(game);
    if (current && LaunchOptions::covers(*current, required, conflicts))
        return makeStep("launchOptions"_L1, "Launch options"_L1, "Set in the game's Steam properties"_L1, "ok"_L1);

    const auto orElse = "%1 won't load without them."_L1.arg(QLocale{}.createSeparatedList(names));
    QString detail;
    QString text = required;
    if (!current)
        detail = "Add these to the game's launch options in %1. %2"_L1.arg(launcherName(game), orElse);
    else if (current->trimmed().isEmpty())
        detail = "Paste these into the launch options in the game's Steam properties. %1"_L1.arg(orElse);
    else if (!LaunchOptions::isSimple(*current))
        detail = "This game's launch options in Steam run a script, which Kaon won't rewrite. Add these to them by "
                 "hand. %1"_L1.arg(orElse);
    else
    {
        text = LaunchOptions::combined(*current, required, conflicts);
        const auto dropped = LaunchOptions::conflictsIn(*current, conflicts);
        detail = dropped.isEmpty() ?
                     "Replace the launch options in the game's Steam properties with these. They keep what is there now. "
                     "%1"_L1.arg(orElse) :
                     "Replace the launch options in the game's Steam properties with these. They keep what is there now, "
                     "except %1, which gets in the mod's way. %2"_L1.arg(QLocale{}.createSeparatedList(dropped), orElse);
    }

    // A warning, not a step in the way: Steam writes its settings down a while after they change, and Kaon can't see
    // other launchers' at all
    auto step = makeStep("launchOptions"_L1, "Launch options"_L1, detail, "warn"_L1);
    step["copyText"_L1] = text;
    if (game->canOpenSettings())
    {
        step["secondaryAction"_L1] = "steamSettings"_L1;
        step["secondaryLabel"_L1] = "Steam properties"_L1;
    }
    return step;
}

QVariantMap GameStatus::launcherOptionsStep(Game *game, const QString &required, const QStringList &names) const
{
    const auto wanted = LaunchOptions::parse(required);
    const auto launcher = launcherName(game);
    const bool heroic = game->store() == Game::Store::Heroic;

    // Heroic keeps a game's variables in a table of their own and the Epic launcher takes arguments only, so a line in
    // Steam's form pastes into neither. The DLL override most of these mods need goes into the prefix's registry
    // instead, which is what winecfg's Libraries tab does, and works whatever starts the game.
    QStringList missing;
    QStringList otherOverrides;
    for (const auto &[dll, mode] : LaunchOptions::overriddenDlls(wanted.env.value("WINEDLLOVERRIDES"_L1)))
    {
        if (!mode.startsWith(u'n', Qt::CaseInsensitive))
            otherOverrides << dll + u'=' + mode;
        else if (!WinePrefix::hasNativeDllOverride(game, dll))
            missing << dll;
    }
    QStringList variables;
    for (const auto &name : wanted.envNames)
        if (name != "WINEDLLOVERRIDES"_L1)
            variables << name + u'=' + wanted.env.value(name);
    if (!otherOverrides.isEmpty())
        variables << "WINEDLLOVERRIDES="_L1 + otherOverrides.join(u';');
    const auto arguments = wanted.arguments.join(u' ');
    const auto mods = QLocale{}.createSeparatedList(names);

    if (!missing.isEmpty())
    {
        QStringList files;
        for (const auto &dll : std::as_const(missing))
            files << dll + ".dll"_L1;
        const auto why = "%1 needs Wine to load the game's own %2. %3 can't be told that, so Kaon sets it in this game's "
                         "prefix."_L1.arg(mods, QLocale{}.createSeparatedList(files), launcher);
        // While the game runs this can't be done, and it mustn't keep a VR mod from being opened for it then
        const auto hold = WinePrefix::editHoldReason(game);
        auto step = hold.isEmpty() ?
                        makeStep("launchOptions"_L1, "DLL override"_L1, why, "todo"_L1, "setDllOverrides"_L1, "Set"_L1) :
                        makeStep("launchOptions"_L1, "DLL override"_L1, why + u' ' + hold, "warn"_L1);
        step["dlls"_L1] = missing;
        return step;
    }

    if (arguments.isEmpty() && variables.isEmpty())
    {
        if (wanted.env.contains("WINEDLLOVERRIDES"_L1))
            return makeStep("launchOptions"_L1, "DLL override"_L1, "Set in this game's prefix"_L1, "ok"_L1);
        return {};
    }

    // A warning, not a step in the way: Kaon can't see these launchers' settings
    const auto orElse = "%1 won't load without them."_L1.arg(mods);
    QString detail;
    if (heroic && !arguments.isEmpty() && !variables.isEmpty())
        detail = "In the game's settings in %1, add %2 as environment variables and these to the game arguments. %3"_L1.arg(
            launcher, QLocale{}.createSeparatedList(variables), orElse);
    else if (heroic && !variables.isEmpty())
        detail = "In the game's settings in %1, add these as environment variables, each name with its value. %2"_L1.arg(
            launcher, orElse);
    else if (!arguments.isEmpty())
        detail = "Add these to the game's arguments in its settings in %1. %2"_L1.arg(launcher, orElse);
    if (!heroic && !variables.isEmpty())
    {
        if (!detail.isEmpty())
            detail += u' ';
        detail += "%1 can't set %2 for a game, which %3 also needs."_L1.arg(
            launcher, QLocale{}.createSeparatedList(variables), mods);
    }

    auto step = makeStep("launchOptions"_L1, "Launch options"_L1, detail, "warn"_L1);
    if (!arguments.isEmpty())
        step["copyText"_L1] = arguments;
    else if (heroic)
        step["copyText"_L1] = variables.join(u' ');
    return step;
}

QVariantMap GameStatus::vrEnvironmentStep(Game *game) const
{
    // Kaon starts hand-added and itch games itself with plain `wine exe`, never with Steam's
    // `proton run` wrapper, so Proton's VR bridge is missing even when a runtime is
    // installed. Steam/Heroic/Epic games are started by their own launcher, which owns
    // that setup, so there is nothing Kaon-specific to warn about there.
    if (!game || !startedByKaon(game))
        return {};
    if (usesNativeVr(game) || game->noWindowsSupport())
        return {};
    // Only when the mod runs in the game's Windows build. One that runs natively has no Wine in the way.
    if (const auto build = modBuild(game); !build || build->platform != Game::Platform::Windows || !preferredMod(game))
        return {};

    const auto env = VrEnvironment::detect();
    if (!env.hasAny())
    {
        // A warning, not a todo: installing a runtime is outside what Kaon does itself.
        return makeStep("vrEnv"_L1,
                        "No VR runtime found"_L1,
                        "Kaon can't find SteamVR or any other OpenXR runtime on this computer. UEVR's OpenVR mode needs "
                        "SteamVR installed and running; its OpenXR mode needs SteamVR set as the active runtime or another "
                        "runtime (Monado, WiVRn, ALVR) via XR_RUNTIME_JSON. Without one the game can't see a headset and "
                        "may "
                        "crash when the mod injects."_L1,
                        "warn"_L1);
    }

    const bool protonWine = VrEnvironment::isProtonWineBinary(game->wineBinary());
    const bool protonPrefix = VrEnvironment::looksLikeProtonPrefix(game->winePrefix());
    const auto games = game->store() == Game::Store::Itch ? "itch games"_L1 : "hand-added games"_L1;
    const auto detail =
        "Kaon starts %3 with plain Wine (%1 in a %2 prefix), not Proton from Steam, so the Proton VR "
        "bridge is missing and the game may not see SteamVR or OpenXR, then crash when the mod injects. Start "
        "SteamVR first; if it still fails, add the executable to Steam as a non-Steam game with Proton forced and "
        "launch it from Steam, then inject from Kaon."_L1.arg(
            protonWine ? "Proton's Wine"_L1 : "system Wine"_L1, protonPrefix ? "Proton"_L1 : "Wine"_L1, games);
    auto step = makeStep("vrEnv"_L1, "May not see VR"_L1, detail, "warn"_L1);
    if (Steam::instance()->hasSteamVR())
    {
        step["action"_L1] = "launchSteamVR"_L1;
        step["actionLabel"_L1] = "Start SteamVR"_L1;
    }
    return step;
}

void GameStatus::watchVrEnvironment()
{
    if (m_vrWatcher != nullptr)
        return;
    m_vrWatcher = new QFileSystemWatcher{this};
    m_vrRefresh = new QTimer{this};
    m_vrRefresh->setSingleShot(true);
    m_vrRefresh->setInterval(500);
    connect(m_vrRefresh, &QTimer::timeout, this, [this] {
        VrEnvironment::invalidate();
        invalidate();
    });
    const auto changed = [this] {
        // Runtimes create their registration on first run; keep watching the
        // parent directories so that shows up without a rescan.
        for (const auto &path : VrEnvironment::watchedFiles())
        {
            if (QFileInfo::exists(path) && !m_vrWatcher->files().contains(path) &&
                !m_vrWatcher->directories().contains(path))
                m_vrWatcher->addPath(path);
        }
        if (!m_vrRefresh->isActive())
            m_vrRefresh->start();
    };
    connect(m_vrWatcher, &QFileSystemWatcher::fileChanged, this, changed);
    connect(m_vrWatcher, &QFileSystemWatcher::directoryChanged, this, changed);
    changed();
    // Prime the watcher without waiting for the debounce
    if (m_vrRefresh->isActive())
    {
        m_vrRefresh->stop();
    }
}

QString GameStatus::summary(Game *game, int) const
{
    if (!game)
        return {};
    if (const auto *last = lastStatus(game))
        return last->summary;
    if (stillChecking(game))
        return "Checking the library"_L1;
    if (const auto &cached = cacheFor(game).summary)
        return *cached;
    const auto out = summaryOf(game);
    cacheFor(game).summary = out;
    return out;
}

bool GameStatus::busy(Game *game, int) const
{
    // Starting something for a game forgets what the last session said about it
    if (!game || lastStatus(game))
        return false;
    const auto checks = steps(game);
    return std::any_of(checks.cbegin(), checks.cend(), [](const QVariant &step) {
        return step.toMap().value("state"_L1).toString() == "busy"_L1;
    });
}

QString GameStatus::summaryOf(Game *game) const
{
    const auto g = group(game);
    if (g == "native"_L1)
        return game->vrOnly() ? "VR only"_L1 : "Built-in VR mode"_L1;
    if (g == "none"_L1)
    {
        if (const auto missing = missingBuilds(game); missing.toInt() != 0)
            return "No %1 build"_L1.arg(Game::platformNames(missing).join(" or "_L1));
        const auto engine = engineName(game->engine());
        return engine.isEmpty() ? "Engine not recognized"_L1 : "No %1 mod yet"_L1.arg(engine);
    }

    const auto mod = preferredMod(game);
    if (g == "ready"_L1)
    {
        // A tool that needs them and doesn't have them is not what keeps the game from VR
        if (const auto options = findStep(game, "launchOptions"_L1);
            !mod->launchOptionsForGame(game).isEmpty() && options.value("state"_L1).toString() == "warn"_L1)
            return options.contains("dlls"_L1) ? "Needs a DLL override"_L1 : "Set launch options"_L1;
        for (const auto &value : steps(game))
        {
            const auto step = value.toMap();
            if (step.value("action"_L1).toString() != "update"_L1)
                continue;
            const auto stepMod = modForKey(step.value("key"_L1).toString());
            return "%1 update available"_L1.arg(stepMod ? stepMod->displayName() : step.value("title"_L1).toString());
        }
        return mod->type() == Mod::Type::Launchable ? "Ready with %1"_L1.arg(mod->displayName()) :
                                                      "%1 installed"_L1.arg(mod->displayName());
    }

    for (const auto &value : steps(game))
    {
        const auto step = value.toMap();
        const auto state = step.value("state"_L1).toString();
        const auto key = step.value("key"_L1).toString();
        if (state == "ok"_L1 || state == "warn"_L1)
            continue;
        if (key == "platform"_L1)
        {
            const auto build = modBuild(game);
            const bool windows = !build || build->platform == Game::Platform::Windows;
            if (game->store() == Game::Store::Steam)
                return windows ? "Needs Proton forced in Steam"_L1 : "Needs Proton turned off in Steam"_L1;
            return windows ? "Needs the Windows build"_L1 : "Needs the Linux build"_L1;
        }
        if (key == "proton"_L1)
            return game->store() == Game::Store::Custom ? "Wine prefix not found"_L1 :
                                                          "Launch once in %1"_L1.arg(launcherName(game));
        if (key == "launchOptions"_L1)
            return "Needs a DLL override"_L1;
        const auto stepMod = modForKey(key);
        const auto name = stepMod ? stepMod->displayName() : step.value("title"_L1).toString();
        if (state == "busy"_L1)
            return step.value("detail"_L1).toString() == "Downloading"_L1 ? "Downloading %1"_L1.arg(name) :
                                                                            "Installing %1"_L1.arg(name);
        if (step.value("action"_L1).toString() == "download"_L1)
            return "Needs %1 download"_L1.arg(name);
        return "Needs %1"_L1.arg(name);
    }
    return {};
}

QString GameStatus::unsupportedReason(Game *game, int) const
{
    if (!game || stillChecking(game))
        return {};
    if (const auto missing = missingBuilds(game); missing.toInt() != 0)
        return "Kaon's VR mods work with a game's %1 build, and %2 only ships for %3."_L1.arg(
            Game::platformNames(missing).join(" or "_L1),
            game->name(),
            QLocale{}.createSeparatedList(Game::platformNames(game->platforms())));
    // A mod that covers the engine may know exactly why this game is out of its reach
    for (const auto mod : ModsFilterModel::allMods())
    {
        if (!mod->providesVr() || !mod->supportsEngine(game->engine()))
            continue;
        if (const auto reason = mod->unsupportedReason(game); !reason.isEmpty())
            return reason;
    }
    const auto engine = engineName(game->engine());
    return "No Kaon mod supports %1 yet. You can still play it normally."_L1.arg(
        engine.isEmpty() ? "this game's engine"_L1 : "%1 games like this one"_L1.arg(engine));
}

Game::Platforms GameStatus::missingBuilds(const Game *game) const
{
    Game::Platforms wanted;
    for (const auto mod : ModsFilterModel::allMods())
        if (mod->providesVr())
            wanted |= mod->platforms();
    return game->platforms().testAnyFlags(wanted) ? Game::Platforms{} : wanted;
}

QList<Mod *> GameStatus::otherBuildMods(Game *game) const
{
    QList<Mod *> list;
    if (!game || stillChecking(game))
        return list;
    if (const auto &cached = cacheFor(game).otherBuildMods)
        return *cached;
    if (vrMods(game).isEmpty())
    {
        for (const auto mod : ModsFilterModel::allMods())
            if (mod->providesVr() && mod->fitsAnotherBuild(game))
                list << mod;
        std::sort(list.begin(), list.end(), [](Mod *a, Mod *b) { return a->displayName() < b->displayName(); });
    }
    cacheFor(game).otherBuildMods = list;
    return list;
}

std::optional<GameStatus::ModBuild> GameStatus::modBuild(Game *game) const
{
    // The build the launcher starts. A game with nothing but a Windows build runs that through Wine or Proton.
    const auto launched = game->runsWindowsBuild() ? Game::Platform::Windows : Game::Platform::Linux;
    // Where a mod works with more than one build the game doesn't run, Windows is the one Steam can be told to use
    const auto pick = [](Game::Platforms platforms) {
        return platforms.testFlag(Game::Platform::Windows) ? Game::Platform::Windows : Game::Platform::Linux;
    };

    if (const auto mod = preferredMod(game))
    {
        Game::Platforms usable;
        for (const auto &exe : mod->acceptableInstallCandidates(game))
            usable |= exe.platform;
        if (usable.testFlag(launched))
            return ModBuild{launched, false, {mod}};
        return ModBuild{pick(usable), true, {mod}};
    }

    auto mods = otherBuildMods(game);
    if (mods.isEmpty())
        return std::nullopt;
    const auto platform = pick(game->platforms() & mods.constFirst()->platforms());
    mods.removeIf([platform](Mod *mod) { return !mod->supportsPlatform(platform); });
    return ModBuild{platform, true, mods};
}

QVariantMap GameStatus::platformStep(Game *game, const ModBuild &build) const
{
    const bool windows = build.platform == Game::Platform::Windows;
    QStringList names;
    for (const auto mod : build.mods)
        names << mod->displayName();
    const auto mods = QLocale{}.createSeparatedList(names);

    if (!build.switchNeeded)
    {
        // Only worth a line when the game has another build that the launcher could have run instead
        if (!game->hasLinuxBuild() || game->noWindowsSupport())
            return {};
        if (windows)
            return makeStep("platform"_L1, "Runs through Proton"_L1, game->windowsBuildReason(), "ok"_L1);
        return makeStep("platform"_L1,
                        "Native Linux build"_L1,
                        "%1 works with it, so this game doesn't need Proton or Wine"_L1.arg(mods),
                        "ok"_L1);
    }

    const auto title = windows ? "Needs the Windows build"_L1 : "Needs the Linux build"_L1;
    const auto only = (build.mods.size() == 1 ? "%1 only works with"_L1 : "%1 only work with"_L1).arg(mods);
    const bool onDisk = game->installedPlatforms().testFlag(build.platform);
    const auto buildName = Game::platformNames(build.platform).constFirst();

    // Steam's settings say which build it starts, so there this is known and nothing after it can work until it is
    // dealt with
    if (game->store() == Game::Store::Steam)
    {
        const auto download = onDisk ? QString{} : " and let Steam download the %1 build"_L1.arg(buildName);
        auto step =
            makeStep("platform"_L1,
                     title,
                     windows ? "Steam starts this game's Linux build, and %1 the Windows one. Pick a Proton version "
                               "under Compatibility in the game's Steam properties%2, then rescan."_L1.arg(only, download) :
                               "Steam runs this game's Windows build through Proton, and %1 the Linux one. Under "
                               "Compatibility in the game's Steam properties, stop forcing a Proton version%2, then "
                               "rescan."_L1.arg(only, download),
                     "todo"_L1);
        if (game->canOpenSettings())
        {
            step["action"_L1] = "steamSettings"_L1;
            step["actionLabel"_L1] = "Steam properties"_L1;
        }
        step["secondaryAction"_L1] = "rescan"_L1;
        step["secondaryLabel"_L1] = "Rescan"_L1;
        return step;
    }

    // Other launchers don't say which build they start. With both on disk this is a guess, and stays a warning.
    if (onDisk)
        return makeStep("platform"_L1,
                        title,
                        windows ? "%1 this game's Windows build. Start that one through Wine or Proton, not the Linux "
                                  "one."_L1.arg(only) :
                                  "%1 this game's Linux build. Start that one, not the Windows one."_L1.arg(only),
                        "warn"_L1);
    return makeStep("platform"_L1,
                    title,
                    "%1 this game's %2 build, which isn't installed. Install it in %3, then rescan."_L1.arg(
                        only, buildName, launcherName(game)),
                    "todo"_L1,
                    "rescan"_L1,
                    "Rescan"_L1);
}

QList<Mod *> GameStatus::compatibleMods(Game *game) const
{
    if (stillChecking(game))
        return {};
    if (const auto &cached = cacheFor(game).compatibleMods)
        return *cached;
    QList<Mod *> list;
    for (const auto mod : ModsFilterModel::allMods())
        if (mod->isCompatibleWith(game))
            list << mod;
    cacheFor(game).compatibleMods = list;
    return list;
}

QList<Mod *> GameStatus::vrMods(Game *game, int) const
{
    QList<Mod *> list;
    if (!game || stillChecking(game))
        return list;
    if (const auto &cached = cacheFor(game).vrMods)
        return *cached;
    for (const auto mod : compatibleMods(game))
        if (mod->providesVr())
            list << mod;
    std::sort(list.begin(), list.end(), [](Mod *a, Mod *b) {
        if (a->userManaged() != b->userManaged())
            return !a->userManaged();
        return a->displayName() < b->displayName();
    });
    cacheFor(game).vrMods = list;
    return list;
}

QString GameStatus::preferredModSetting(const Game *game) const
{
    const auto key = gameKey(game);
    if (const auto it = m_preferredMods.constFind(key); it != m_preferredMods.cend())
        return *it;
    QSettings settings;
    settings.beginGroup("preferredMod"_L1);
    const auto value = settings.value(key).toString();
    m_preferredMods.insert(key, value);
    return value;
}

Mod *GameStatus::preferredMod(Game *game, int) const
{
    if (!game || stillChecking(game))
        return nullptr;
    if (const auto &cached = cacheFor(game).preferredMod)
        return *cached;

    const auto pick = [&]() -> Mod * {
        const auto mods = vrMods(game);
        if (mods.isEmpty())
            return nullptr;

        const auto wanted = preferredModSetting(game);
        for (const auto mod : mods)
            if (mod->settingsGroup() == wanted)
                return mod;
        // A mod written for this game beats an engine-wide one, so Avowed starts on its own UEVR build.
        for (const auto mod : mods)
            if (mod->gameSpecific())
                return mod;
        for (const auto mod : mods)
            if (!mod->userManaged())
                return mod;
        return mods.first();
    };
    const auto mod = pick();
    cacheFor(game).preferredMod = mod;
    return mod;
}

void GameStatus::setPreferredMod(Game *game, Mod *mod)
{
    if (!game || !mod)
        return;
    QSettings settings;
    settings.beginGroup("preferredMod"_L1);
    settings.setValue(gameKey(game), mod->settingsGroup());
    m_preferredMods.insert(gameKey(game), mod->settingsGroup());
    invalidateGame(game);
}

bool GameStatus::nativeVrOverridden(Game *game, int) const
{
    if (!game || !game->supportsVr())
        return false;
    const auto key = gameKey(game);
    if (const auto it = m_nativeVrOverrides.constFind(key); it != m_nativeVrOverrides.cend())
        return *it;
    QSettings settings;
    settings.beginGroup("overrideNativeVr"_L1);
    const bool value = settings.value(key, false).toBool();
    m_nativeVrOverrides.insert(key, value);
    return value;
}

bool GameStatus::usesNativeVr(const Game *game) const
{
    return game && game->supportsVr() && !nativeVrOverridden(const_cast<Game *>(game));
}

void GameStatus::setNativeVrOverridden(Game *game, bool overridden)
{
    if (!game || !game->supportsVr())
        return;
    if (nativeVrOverridden(game) == overridden)
        return;

    const auto key = gameKey(game);
    QSettings settings;
    settings.beginGroup("overrideNativeVr"_L1);
    if (overridden)
        settings.setValue(key, true);
    else
        settings.remove(key);
    m_nativeVrOverrides.insert(key, overridden);

    if (!overridden)
    {
        if (m_setUpGame == game)
        {
            m_setUpGame.clear();
            m_setUpPicker.clear();
            m_setUpLastKey.clear();
        }
        // Switching back to the game's own VR mode needs any Unreal VR plugins Kaon disabled for a mod back in place.
        if (const auto disabled = UnrealVrPlugins::disabled(game); !disabled.isEmpty())
        {
            if (UnrealVrPlugins::restore(game))
                emit noticed("Restored built-in VR plugins (%1) for %2"_L1.arg(QLocale{}.createSeparatedList(disabled),
                                                                               game->name()));
            else
                emit actionFailed("Couldn't restore the VR plugins"_L1,
                                  "Kaon couldn't rename a folder in %1's Engine/Binaries/ThirdParty. Its log has the "
                                  "details: %2"_L1.arg(game->name(), kaonLogPathForDisplay()));
        }
    }

    invalidateGame(game);
}

bool GameStatus::hasVrModOption(Game *game, int) const
{
    if (!game)
        return false;
    return !vrMods(game).isEmpty() || !otherBuildMods(game).isEmpty();
}

QString GameStatus::revertNativeVrWarning(Game *game, int) const
{
    if (!game)
        return {};

    QStringList installed;
    for (const auto mod : vrMods(game))
        if (mod->type() == Mod::Type::Installable && mod->isInstalledForGame(game))
            installed << mod->displayName();
    if (installed.isEmpty())
        return {};

    return "%1 %2 still installed in this game and may get in the way of its built-in VR mode. Uninstall %3 if built-in "
           "VR doesn't work."_L1.arg(QLocale{}.createSeparatedList(installed),
                                     installed.size() == 1 ? "is"_L1 : "are"_L1,
                                     installed.size() == 1 ? "it"_L1 : "them"_L1);
}

QList<Mod *> GameStatus::extraMods(Game *game) const
{
    QList<Mod *> list;
    if (!game || stillChecking(game))
        return list;
    if (const auto &cached = cacheFor(game).extraMods)
        return *cached;
    const auto preferred = preferredMod(game);
    const auto needed = preferred ? preferred->dependencies() : QList<Mod *>{};
    for (const auto mod : compatibleMods(game))
        if (!mod->providesVr() && !needed.contains(mod))
            list << mod;
    cacheFor(game).extraMods = list;
    return list;
}

QVariantList GameStatus::tools(Game *game, int) const
{
    auto mods = extraMods(game);
    std::sort(mods.begin(), mods.end(), [](Mod *a, Mod *b) { return a->displayName() < b->displayName(); });

    QVariantList rows;
    for (const auto mod : std::as_const(mods))
    {
        const auto release = mod->currentRelease();
        const bool on = mod->isInstalledForGame(game);
        const bool working = mod->isBusyForGame(game) || (release && isDownloading(mod, release));
        const auto hold = mod->installHoldReason(game);
        // Another mod is the DLL this one would load through. Said up front, not after the switch is flipped.
        const auto taken = on || working ? QString{} : mod->proxyDllConflictInGame(game);

        QString detail;
        if (!hold.isEmpty())
            detail = hold;
        else if (working)
            detail = mod->isBusyForGame(game) ? "Installing"_L1 : "Downloading"_L1;
        else if (on)
            detail = mod->installedNote();
        else if (!taken.isEmpty())
            detail = taken;
        else if (!release)
            detail = "Looking for a download"_L1;

        // "Quit the game" goes stale while the page stays open, so that one stays clickable and is checked again
        // when the switch is used
        const bool held = !hold.isEmpty() && !WinePrefix::inUse(game);
        rows << QVariantMap{{"mod"_L1, QVariant::fromValue(mod)},
                            {"on"_L1, on},
                            {"working"_L1, working},
                            {"enabled"_L1, !held && !working && taken.isEmpty() && (on || release)},
                            {"detail"_L1, detail},
                            {"update"_L1, QVariant::fromValue(on && !working ? mod->updateForGame(game) : nullptr)},
                            // Names the tool's DLL can take, and the one it has or will take. Only picked while it's off.
                            {"dllChoices"_L1, mod->proxyDllChoices()},
                            {"dllChoice"_L1, mod->proxyDllChoice(game)}};
    }
    return rows;
}

void GameStatus::toggleTool(Game *game, Mod *mod)
{
    if (!game || !mod || mod->isBusyForGame(game) || stillChecking(game))
        return;

    if (const auto hold = mod->installHoldReason(game); !hold.isEmpty())
        emit noticed(hold);
    else if (mod->isInstalledForGame(game))
        mod->uninstallMod(game);
    else if (!mod->currentRelease())
        emit noticed("Still looking for a %1 download"_L1.arg(mod->displayName()));
    else
        installForGame(game, mod);
    invalidate();
}

bool GameStatus::isInstalled(Mod *mod, Game *game, int) const
{
    return mod && game && !stillChecking(game) && mod->isInstalledForGame(game);
}

ModRelease *GameStatus::installedRelease(Mod *mod, Game *game, int) const
{
    return mod && game && !stillChecking(game) ? mod->releaseInstalledForGame(game) : nullptr;
}

bool GameStatus::usesLaunchDelay(Game *game, int) const
{
    if (!game || !game->canLaunch() || stillChecking(game))
        return false;
    const auto mod = preferredMod(game);
    // With auto-attach there is no countdown, so the delay has nothing to set
    return mod && mod->type() == Mod::Type::Launchable && !Launcher::instance()->autoAttach();
}

QString GameStatus::launchOptions(const Game *game) const
{
    if (!game || stillChecking(game))
        return {};

    QStringList parts;
    // Nothing here changes the game. QML hands games over without const, and so the functions it calls take them that way.
    for (const auto mod : modsWithLaunchOptions(const_cast<Game *>(game)))
        parts << mod->launchOptionsForGame(game);
    return LaunchOptions::merge(parts);
}

void GameStatus::openSteamProperties(Game *game)
{
    if (!game || !game->canOpenSettings())
        return;
    const auto url = "steam://gameproperties/"_L1 + game->id();
    if (game->flatpakAppId().isEmpty())
        QDesktopServices::openUrl(QUrl{url});
    else if (!QProcess::startDetached("flatpak"_L1, {"run"_L1, game->flatpakAppId(), url}))
        qCWarning(GameStatusLog) << "Could not open Flatpak Steam properties for" << game->id();
}

void GameStatus::openFolder(Game *game)
{
    // Built here and not in QML: a folder name may hold characters that mean something else in a URL
    if (game && !game->installDir().isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(game->installDir()));
}

QString GameStatus::kaonLogPath()
{
    // Its own folder, so the file manager isn't full of release caches and appinfo when someone goes to share it
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/logs/kaon.log"_L1;
}

QString GameStatus::kaonLogPathForDisplay()
{
    const auto path = kaonLogPath();
    const auto home = QDir::homePath();
    return path.startsWith(home + '/') ? '~' + path.mid(home.size()) : path;
}

void GameStatus::showKaonLog()
{
    const auto dir = QFileInfo{kaonLogPath()}.absolutePath();
    if (!QDir{}.mkpath(dir) || !QDesktopServices::openUrl(QUrl::fromLocalFile(dir)))
    {
        emit actionFailed("Couldn't open the log folder"_L1, "Kaon's log is %1."_L1.arg(kaonLogPath()));
        return;
    }
    emit noticed("Opened the folder with kaon.log"_L1);
}

bool GameStatus::canPullUevrLogs(Game *game, int) const
{
    if (!game || stillChecking(game))
        return false;
    const auto applies = [](Mod *mod) { return mod->supportsPlugins(); };
    for (const auto mod : vrMods(game))
        if (applies(mod))
            return true;
    // The Windows build isn't the one running yet, but UEVR is still the mod this game would use.
    for (const auto mod : otherBuildMods(game))
        if (applies(mod))
            return true;
    return false;
}

void GameStatus::pullUevrLogs(Game *game)
{
    if (!game)
        return;
    const auto missing = [this, game] {
        emit noticed("UEVR hasn't written a log for %1 yet. Play it in VR once, then try again."_L1.arg(game->name()),
                     "warn"_L1);
    };
    if (game->winePrefix().isEmpty())
    {
        emit noticed("%1 has no Wine prefix, so UEVR has nowhere to write a log."_L1.arg(game->name()), "warn"_L1);
        return;
    }

    // UEVR's SHGetSpecialFolderPath(CSIDL_APPDATA) lands here, then UnrealVRMod/<exe stem>/log.txt.
    const auto roaming = UevrPlugins::roamingDir(game, false);
    const QDir unrealDir{roaming.isEmpty() ? QString{} : QDir{roaming}.filePath("UnrealVRMod"_L1)};
    if (roaming.isEmpty() || !unrealDir.exists())
    {
        missing();
        return;
    }

    struct Found
    {
        QString stem;
        QString path;
        QString fileName;
    };
    QList<Found> found;
    for (const auto &stem : unrealDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
        const QDir dir{unrealDir.filePath(stem)};
        for (const auto &name : dir.entryList(QDir::Files))
        {
            if (isUevrLogFile(name))
                found.append({stem, dir.filePath(name), name});
        }
    }
    if (found.isEmpty())
    {
        missing();
        return;
    }

    const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    const auto root = QDir::cleanPath(QDir{cache}.filePath("uevr-logs"_L1));
    const auto destRoot = QDir::cleanPath(root + '/'_L1 + shareableName(game->name()));
    if (cache.isEmpty() || !destRoot.startsWith(root + '/'_L1))
    {
        emit actionFailed("Couldn't copy UEVR logs"_L1,
                          "Kaon couldn't choose a folder to copy %1's logs into."_L1.arg(game->name()));
        return;
    }

    QDir{destRoot}.removeRecursively();
    QString failedFile;
    // Open the folder that contains log.txt. One stem is the usual case: the launcher folder has no
    // log, and the shipping folder does. Several stems means the game folder above them.
    QString opened;
    int copied = 0;
    for (const auto &file : found)
    {
        const auto destDir = QDir::cleanPath(destRoot + '/'_L1 + shareableName(file.stem));
        if (!destDir.startsWith(destRoot + '/'_L1) || !QDir{}.mkpath(destDir) ||
            !copyReplacing(file.path, QDir{destDir}.filePath(file.fileName)))
        {
            qCWarning(GameStatusLog) << "Could not copy" << file.path;
            failedFile = file.fileName;
            break;
        }
        if (opened.isEmpty())
            opened = destDir;
        else if (opened != destDir)
            opened = destRoot;
        ++copied;
    }
    if (!failedFile.isEmpty())
    {
        emit actionFailed("Couldn't copy UEVR logs"_L1,
                          "Kaon couldn't copy %1 out of %2's Proton prefix."_L1.arg(failedFile, game->name()));
        return;
    }
    if (copied == 0 || opened.isEmpty())
    {
        missing();
        return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(opened)))
    {
        emit actionFailed("Couldn't open the log folder"_L1,
                          "UEVR's logs for %1 were copied to %2."_L1.arg(game->name(), opened));
        return;
    }
    emit noticed("Copied UEVR logs for %1"_L1.arg(game->name()));
}

QList<Mod *> GameStatus::allMods() const
{
    auto list = ModsFilterModel::allMods();
    // VR mods first, then what they depend on
    std::stable_sort(list.begin(), list.end(), [](Mod *a, Mod *b) {
        if (a->providesVr() != b->providesVr())
            return a->providesVr();
        if (a->userManaged() != b->userManaged())
            return !a->userManaged();
        return a->displayName() < b->displayName();
    });
    return list;
}

QString GameStatus::uninstallWarning(Game *game, const QString &key) const
{
    const auto mod = modForKey(key);
    if (!game || !mod || stillChecking(game))
        return {};

    const auto preferred = preferredMod(game);
    QStringList needing;
    for (const auto other : ModsFilterModel::allMods())
    {
        if (other == mod || !other->dependencies().contains(mod))
            continue;
        // A mod that goes into the game needs it while it's there. One that is started alongside the game, like UEVR,
        // needs it while it is how this game is played.
        const bool uses = other->type() == Mod::Type::Installable ? other->isInstalledForGame(game) : other == preferred;
        if (uses)
            needing << other->displayName();
    }
    if (needing.isEmpty())
        return {};
    return "%1 %2 %3, and won't work until it's back."_L1.arg(
        QLocale{}.createSeparatedList(needing), needing.size() == 1 ? "needs"_L1 : "need"_L1, mod->displayName());
}

void GameStatus::runStep(Game *game, const QString &key, bool secondary)
{
    if (!game)
        return;
    if (stillChecking(game))
    {
        emit noticed("Kaon is still checking %1. Setup waits until that finishes."_L1.arg(game->name()), "warn"_L1);
        return;
    }
    m_lastSession.remove(gameKey(game));

    const auto step = findStep(game, key);
    const auto action = step.value(secondary ? "secondaryAction"_L1 : "action"_L1).toString();

    if (action == "launchOnce"_L1)
        game->launch();
    else if (action == "launchSteamVR"_L1)
        Steam::instance()->launchSteamVR();
    else if (action == "steamSettings"_L1)
        openSteamProperties(game);
    else if (action == "rescan"_L1)
        rescanLibraries();
    else if (action == "useNativeVr"_L1)
        setNativeVrOverridden(game, false);
    else if (action == "disableVrPlugins"_L1 || action == "restoreVrPlugins"_L1)
    {
        const bool disabling = action == "disableVrPlugins"_L1;
        if (!(disabling ? UnrealVrPlugins::disable(game) : UnrealVrPlugins::restore(game)))
            emit actionFailed(disabling ? "Couldn't disable the VR plugins"_L1 : "Couldn't restore the VR plugins"_L1,
                              "Kaon couldn't rename a folder in %1's Engine/Binaries/ThirdParty. Its log has the details: "
                              "%2"_L1.arg(game->name(), kaonLogPathForDisplay()));
    }
    else if (action == "setDllOverrides"_L1)
    {
        for (const auto &dll : step.value("dlls"_L1).toStringList())
            if (QString error; !WinePrefix::setNativeDllOverride(game, dll, &error))
            {
                emit actionFailed("Couldn't set the DLL override"_L1, error);
                break;
            }
    }
    else if (action == "installCustomUevr"_L1)
        emit installCustomUevrRequested();
    else if (action == "editGame"_L1)
        emit editGameRequested(game);
    else if (action == "openCustomUevrFolder"_L1)
        CustomUEVR::instance()->openCustomFolder();
    else if (action == "applyAfwConfig"_L1)
    {
        QString error;
        if (!UEVRAFW::instance()->applyRecommendedConfig(game, &error))
            emit actionFailed("Couldn't write AFW config"_L1, error);
        else
            emit noticed("Wrote AFW rendering method, Ghosting Fix"_L1 +
                         (UEVRAFW::instance()->isJoeyhodgeRelease(UEVRAFW::instance()->currentRelease()) ?
                              ", and Bootstrap"_L1 :
                              QString{}) +
                         " into UEVR's config for this game."_L1);
    }
    // Soft-hint buttons (e.g. dismissing a warning). Hint keys never match a mod, so this
    // takes nothing from the branch below; unhandled actions simply return false.
    else if (const auto mod = preferredMod(game); mod && mod->runHintAction(game, action))
    {
    }
    else if (const auto mod = modForKey(key))
    {
        if (action == "refresh"_L1)
            mod->refreshReleases();
        else if (action == "download"_L1)
            download(mod, mod->currentRelease());
        else if (action == "install"_L1)
        {
            if (const auto release = mod->currentRelease(); release && !release->downloaded())
            {
                queueInstallAfterDownload(mod, game);
                download(mod, release);
            }
            else
                mod->installMod(game);
        }
        else if (action == "uninstall"_L1 || action == "repair"_L1)
            mod->uninstallMod(game);
        else if (action == "update"_L1)
            updateMod(mod, game);
    }

    invalidate();
}

bool GameStatus::canSetUp(Game *game, int) const
{
    if (stillChecking(game))
        return false;
    for (const auto &value : steps(game))
    {
        const auto step = value.toMap();
        const auto state = step.value("state"_L1).toString();
        if (state == "ok"_L1 || state == "warn"_L1)
            continue;
        return state == "todo"_L1 && setsUpByItself(step.value("action"_L1).toString());
    }
    return false;
}

void GameStatus::setUp(Game *game)
{
    if (stillChecking(game))
        return;
    m_setUpGame = game;
    m_setUpPicker.clear();
    m_setUpLastKey.clear();
    advanceSetUp();
}

void GameStatus::advanceSetUp()
{
    if (!m_setUpGame || m_setUpPicker)
        return;

    for (const auto &value : steps(m_setUpGame))
    {
        const auto step = value.toMap();
        const auto state = step.value("state"_L1).toString();
        const auto key = step.value("key"_L1).toString();
        if (state == "ok"_L1 || state == "warn"_L1)
            continue;
        if (state == "busy"_L1)
            return; // check again once it finishes

        // A step that's still open after we ran it failed or needs the user; stop there instead of looping
        if (state == "todo"_L1 && setsUpByItself(step.value("action"_L1).toString()) && key != m_setUpLastKey)
        {
            m_setUpLastKey = key;
            runStep(m_setUpGame, key);
            return;
        }
        break;
    }

    m_setUpGame.clear();
    m_setUpPicker.clear();
    m_setUpLastKey.clear();
}

void GameStatus::queueInstallAfterDownload(Mod *mod, Game *game)
{
    if (!mod || !game)
        return;
    auto &games = m_installAfterDownload[mod];
    if (!games.contains(game))
        games.append(game);
}

void GameStatus::installForGame(Game *game, Mod *mod)
{
    if (!game || !mod)
        return;
    if (stillChecking(game))
    {
        emit noticed("Kaon is still checking %1. Setup waits until that finishes."_L1.arg(game->name()), "warn"_L1);
        return;
    }
    m_lastSession.remove(gameKey(game));

    const auto release = mod->currentRelease();
    if (!release)
        return;
    if (release->downloaded())
        mod->installMod(game);
    else if (!release->assets().isEmpty())
    {
        queueInstallAfterDownload(mod, game);
        download(mod, release);
    }
}

void GameStatus::updateMod(Mod *mod, Game *game)
{
    if (!mod)
        return;

    QList<Game *> games;
    if (game)
        games << game;
    else
        games = outdatedGames(mod);

    // A game's install can be behind while the current release is already the newest
    auto target = game ? updateTarget(mod, game) : mod->newerRelease();
    if (!target && !games.isEmpty())
        target = mod->updateForGame(games.constFirst());
    if (!target)
        return;

    mod->setCurrentRelease(target->id());
    if (mod->type() != Mod::Type::Installable)
    {
        download(mod, target);
        return;
    }
    for (const auto g : std::as_const(games))
        if (!mod->isBusyForGame(g))
            installForGame(g, mod);
    // Nothing to reinstall still leaves the new version on disk for the next game
    if (games.isEmpty())
        download(mod, target);
    invalidate();
}

QList<Game *> GameStatus::outdatedGames(Mod *mod, int) const
{
    QList<Game *> games;
    if (!mod || mod->type() != Mod::Type::Installable)
        return games;
    // The mods page asks this for every mod, and each answer reads the settings once per game. A game the mod doesn't
    // fit has nothing to update: installing there would find no executable to go in for.
    for (const auto game : GamesFilterModel::instance()->library())
    {
        // Told apart by the game's files, so this waits until the scan has been past them. The revision changes then.
        if (lastStatus(game) || !compatibleMods(game).contains(mod))
            continue;
        const auto known = cacheFor(game).outdated.value(mod);
        const auto older = known ? *known : mod->updateForGame(game) != nullptr;
        if (!known)
            cacheFor(game).outdated.insert(mod, older);
        if (older)
            games << game;
    }
    return games;
}

void GameStatus::download(Mod *mod, ModRelease *release)
{
    if (!mod || !release || release->downloaded() || release->assets().isEmpty() || isDownloading(mod, release))
        return;
    m_pendingDownloads.insert(downloadKey(mod, release), mod->releaseTitle(release));
    mod->downloadRelease(release);
    invalidate();
}

bool GameStatus::isDownloading(Mod *mod, ModRelease *release, int) const
{
    return mod && release && !release->downloaded() && m_pendingDownloads.contains(downloadKey(mod, release));
}

void GameStatus::retargetGames(const QList<Game *> &previous, const QList<Game *> &current)
{
    const auto mapGame = [&](Game *old) -> Game * {
        if (!old || !previous.contains(old))
            return old;
        for (auto *game : current)
            if (game->store() == old->store() && game->settingsId() == old->settingsId())
                return game;
        return nullptr;
    };

    if (m_setUpGame)
    {
        m_setUpGame = mapGame(m_setUpGame);
        if (!m_setUpGame)
            m_setUpLastKey.clear();
    }

    QHash<Mod *, QList<QPointer<Game>>> pending;
    for (auto it = m_installAfterDownload.cbegin(); it != m_installAfterDownload.cend(); ++it)
    {
        QList<QPointer<Game>> mapped;
        for (const auto &game : it.value())
            if (auto *next = mapGame(game); next && !mapped.contains(next))
                mapped.append(next);
        if (!mapped.isEmpty())
            pending.insert(it.key(), mapped);
    }
    m_installAfterDownload = pending;
}

void GameStatus::rescanLibraries()
{
    CustomUEVR::instance()->refreshReleases();
    Steam::instance()->readEverythingNextScan();
    for (Store *store : std::initializer_list<Store *>{
             Steam::instance(), Heroic::instance(), Epic::instance(), Itch::instance(), CustomGames::instance()})
        store->scanStore();
}

Mod *GameStatus::modForKey(const QString &key) const
{
    for (const auto mod : ModsFilterModel::allMods())
        if (mod->settingsGroup() == key)
            return mod;
    return nullptr;
}

QVariantMap GameStatus::findStep(Game *game, const QString &key) const
{
    for (const auto &value : steps(game))
        if (const auto step = value.toMap(); step.value("key"_L1).toString() == key)
            return step;
    return {};
}

QString GameStatus::downloadKey(Mod *mod, ModRelease *release)
{
    return mod->settingsGroup() + '/' + QString::number(release->id());
}
