#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>

#include <optional>

#include "Game.h"
#include "Mod.h"

class GameExecutablePickerModel;
class QFileSystemWatcher;
class QTimer;

// Works out what stands between a game and playing it in VR. The UI groups the library by this and shows the steps as a
// checklist, each with the action that fixes it.
class GameStatus : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // Bumped whenever anything that feeds into the status of any game changes. Bindings read it to re-evaluate.
    Q_PROPERTY(int revision READ revision NOTIFY changed FINAL)

public:
    static GameStatus *instance();
    static GameStatus *create(QQmlEngine *, QJSEngine *)
    {
        // The engine would delete a singleton it owns when main() returns, while queued work may still use it
        QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
        return instance();
    }

    void watch(Mod *mod);

    int revision() const { return m_revision; }

    // The answers below are worked out from files on disk, so QML can't tell when they change. A binding that calls one
    // of these passes GameStatus.revision as the last argument. The functions ignore it; naming it is what makes the
    // binding run again whenever any status changes. Reading the property without using it is not enough: the QML
    // compiler drops a read whose value goes nowhere, and the binding then never updates.

    // "ready", "setup", "native" (the game has its own VR mode) or "none" (no mod can make it VR)
    Q_INVOKABLE QString group(Game *game, int revision = 0) const;

    // One map per check: key, title, detail, state ("ok", "warn", "todo", "busy", "wait" or "block"), and optionally
    // action/actionLabel and secondaryAction/secondaryLabel for runStep(), and copyText for something to paste elsewhere.
    Q_INVOKABLE QVariantList steps(Game *game, int revision = 0) const;

    // A short line describing the most important thing about the game's status
    Q_INVOKABLE QString summary(Game *game, int revision = 0) const;
    // Whether something is being downloaded for the game or put into it. The same as a step with the state "busy".
    Q_INVOKABLE bool busy(Game *game, int revision = 0) const;
    // For a game no mod can make VR: why, in a sentence or two
    Q_INVOKABLE QString unsupportedReason(Game *game, int revision = 0) const;

    // Mods that can make this game play in VR, and the one Play in VR uses
    Q_INVOKABLE QList<Mod *> vrMods(Game *game, int revision = 0) const;
    Q_INVOKABLE Mod *preferredMod(Game *game, int revision = 0) const;
    Q_INVOKABLE void setPreferredMod(Game *game, Mod *mod);

    // Per-game override for games whose store metadata reports a built-in VR mode (either broken, unimplemented, or
    // unwanted). When set, Kaon treats the game as moddable instead of putting it in the "native" group.
    Q_INVOKABLE bool nativeVrOverridden(Game *game, int revision = 0) const;
    Q_INVOKABLE void setNativeVrOverridden(Game *game, bool overridden);
    // Whether Kaon has at least one VR mod for this game (on its current build or another build it ships)
    Q_INVOKABLE bool hasVrModOption(Game *game, int revision = 0) const;
    // Before switching an overridden game back to its built-in VR mode: names any installable VR mods still in the
    // game folder. Empty when nothing installed will get in the way.
    Q_INVOKABLE QString revertNativeVrWarning(Game *game, int revision = 0) const;

    // Compatible mods that don't provide VR and aren't needed by the preferred mod, like add-ons
    QList<Mod *> extraMods(Game *game) const;
    // The same mods as rows for the game page, one map each: mod, on, working, enabled and detail
    Q_INVOKABLE QVariantList tools(Game *game, int revision = 0) const;
    // Turns one of them on or off for the game, downloading it first when that is needed
    Q_INVOKABLE void toggleTool(Game *game, Mod *mod);
    Q_INVOKABLE QList<Mod *> allMods() const;

    // Whether an installable mod is in the game, and which version Kaon put there
    Q_INVOKABLE bool isInstalled(Mod *mod, Game *game, int revision = 0) const;
    Q_INVOKABLE ModRelease *installedRelease(Mod *mod, Game *game, int revision = 0) const;
    // Whether Play in VR for this game counts down to a manual injector open: a launchable mod with auto-attach off
    Q_INVOKABLE bool usesLaunchDelay(Game *game, int revision = 0) const;

    // What the mods in use for this game need it to be started with, as one line of launch options
    QString launchOptions(const Game *game) const;
    // Opens the game's properties window in the Steam it was installed with
    Q_INVOKABLE void openSteamProperties(Game *game);
    Q_INVOKABLE void openFolder(Game *game);

    // Opens the folder that holds kaon.log, so it can be attached to a report.
    Q_INVOKABLE void showKaonLog();
    // Where Kaon writes its log. It follows XDG_CACHE_HOME.
    static QString kaonLogPath();
    // The same, with the home folder written as ~, for messages
    Q_INVOKABLE static QString kaonLogPathForDisplay();
    // True when a UEVR-family mod can run this game. Those write log.txt under %APPDATA%/UnrealVRMod in its prefix.
    Q_INVOKABLE bool canPullUevrLogs(Game *game, int revision = 0) const;
    // Copies that game's UEVR log.txt files out of the prefix into Kaon's cache, then opens the folder
    // that holds them. A game often has an empty launcher folder beside the one with the log.
    Q_INVOKABLE void pullUevrLogs(Game *game);

    // Downloads the current release when it isn't on disk, then installs it for this game.
    Q_INVOKABLE void installForGame(Game *game, Mod *mod);
    // Moves a mod to its newest release: makes that the current one, downloads it, and installs it over the older
    // version in the game. Without a game, in every game in the library that has an older version.
    Q_INVOKABLE void updateMod(Mod *mod, Game *game = nullptr);
    // Games in the library where an installable mod is there in an older version than its newest release
    Q_INVOKABLE QList<Game *> outdatedGames(Mod *mod, int revision = 0) const;

    Q_INVOKABLE void runStep(Game *game, const QString &key, bool secondary = false);
    // Before the mod behind a step comes out of a game: the mods there that stop working without it, in a sentence.
    // Empty when nothing there needs it.
    Q_INVOKABLE QString uninstallWarning(Game *game, const QString &key) const;
    // Works through every step Kaon can do by itself, one after another
    Q_INVOKABLE void setUp(Game *game);
    Q_INVOKABLE bool canSetUp(Game *game, int revision = 0) const;

    Q_INVOKABLE void download(Mod *mod, ModRelease *release);
    Q_INVOKABLE bool isDownloading(Mod *mod, ModRelease *release, int revision = 0) const;

    Q_INVOKABLE void rescanLibraries();

    // Looks at the files a game's status is worked out from, so the kernel has them at hand. The answers above come from
    // the UI thread, for the whole library at once, and with those files still on a hard drive the window would freeze for
    // minutes. A scan that reads the game's folder does as much. From any thread.
    static void readAhead(const Game *game);

    // Whether there are groups and summaries from the last session, for the games Store::showsLastSession() brings back
    bool knowsLastSession() const { return !m_lastSession.isEmpty(); }

    // Setup and installs that were waiting on a game follow the object that replaced it.
    void retargetGames(const QList<Game *> &previous, const QList<Game *> &current);

    // That game was checked and is as it was last time, so its status can be worked out now
    void refreshGame(const Game *game);

signals:
    void changed();
    void chooseExecutable(GameExecutablePickerModel *model);
    void installCustomUevrRequested();
    // A step wants the form that changes a game added by hand
    void editGameRequested(Game *game);
    // A step's action didn't work, and the checklist can't say why
    void actionFailed(const QString &title, const QString &message);
    // Something worth a line in the status strip, not a dialog. kind is "ok", "warn", or "fail".
    void noticed(const QString &text, const QString &kind = {});

private:
    explicit GameStatus(QObject *parent = nullptr);

    // Which of a game's builds its VR mod works with
    struct ModBuild
    {
        Game::Platform platform = Game::Platform::Windows;
        // True while the launcher runs or installed one of the game's other builds instead
        bool switchNeeded = false;
        // The mod Play in VR uses, or when none fits yet, the ones that would after the switch
        QList<Mod *> mods;
    };

    // Everything may have changed: forgets what was worked out for every game
    void invalidate();
    // Only this game changed, e.g. a mod went into it. Games that share its prefix or folder are forgotten with it.
    void invalidateGame(const Game *game);
    // Tells QML once per burst of changes, from the event loop
    void scheduleChanged();
    void advanceSetUp();
    void queueInstallAfterDownload(Mod *mod, Game *game);
    // VR mods that would fit this game if its launcher ran another of the game's builds. Only for when none fits now.
    QList<Mod *> otherBuildMods(Game *game) const;
    // Unset when no VR mod would fit the game, whichever of its builds ran
    std::optional<ModBuild> modBuild(Game *game) const;
    // Empty when there is nothing to say: no switch is needed, and the game has no other build it could have run
    QVariantMap platformStep(Game *game, const ModBuild &build) const;
    QString summaryOf(Game *game) const;
    // The builds Kaon's VR mods work with, when the game ships none of them. Empty when it ships one.
    Game::Platforms missingBuilds(const Game *game) const;
    Mod *modForKey(const QString &key) const;
    QVariantMap findStep(Game *game, const QString &key) const;
    // The mods whose launch options this game needs: the one it is played with, and the extras that are on
    QList<Mod *> modsWithLaunchOptions(Game *game) const;
    // Empty when the game needs no launch options. Carries "copyText" when there is something to paste.
    QVariantMap launchOptionsStep(Game *game) const;
    // The same for a game Heroic or the Epic launcher starts, neither of which takes a line in Steam's form
    QVariantMap launcherOptionsStep(Game *game, const QString &required, const QStringList &names) const;
    // Empty unless a hand-added game may not reach any VR runtime. Always a warning: Kaon can only
    // tell there is a chance, not that VR is unreachable.
    QVariantMap vrEnvironmentStep(Game *game) const;
    void watchVrEnvironment();
    static QString downloadKey(Mod *mod, ModRelease *release);

    int m_revision{0};
    bool m_changePending{false};

    // What has been worked out for one game. The library asks for every game's group, steps and summary whenever
    // anything changes, and each of those needs the game's mods, which takes a look at every mod and the disk.
    struct GameCache
    {
        // The object this is for. A rescan replaces every game, and a new one can take an old one's address.
        QPointer<Game> game;
        std::optional<QList<Mod *>> compatibleMods;
        std::optional<QList<Mod *>> vrMods;
        std::optional<Mod *> preferredMod;
        std::optional<QList<Mod *>> otherBuildMods;
        std::optional<QList<Mod *>> extraMods;
        std::optional<QVariantList> steps;
        std::optional<QString> group;
        std::optional<QString> summary;
        // By installable mod: whether this game has an older version of it than its newest release
        QHash<const Mod *, std::optional<bool>> outdated;
    };
    // The entry for a game, empty when nothing is known about it. Don't hold on to it across another call that can
    // look up a game: adding an entry can move the others.
    GameCache &cacheFor(Game *game) const;
    QList<Mod *> compatibleMods(Game *game) const;
    // The game's saved choice of mod, read from the settings once
    QString preferredModSetting(const Game *game) const;
    // True when this game should be treated as using its own built-in VR mode
    bool usesNativeVr(const Game *game) const;

    // What the library shows of a game's status
    struct LastStatus
    {
        QString group;
        QString summary;
    };
    // The last session's answer for a game that is itself from the last session. Working it out means looking at the
    // game's files, and until the scan has read those that takes the whole library minutes on a hard drive. Null once the
    // scan has published the game, or when something was done to it since.
    const LastStatus *lastStatus(const Game *game) const;
    void loadStatuses();
    void saveStatuses();

    // By gameKey()
    QHash<QString, LastStatus> m_lastSession;
    QTimer *m_saveStatuses = nullptr;

    mutable QHash<const Game *, GameCache> m_cache;
    mutable QHash<QString, QString> m_preferredMods;
    mutable QHash<QString, bool> m_nativeVrOverrides;
    // By mod: the games it was busy with at its last busyChanged, so only those whose state changed are forgotten
    QHash<const Mod *, QSet<QString>> m_busyGames;

    // "<mod>/<release id>" -> release name, for downloads Kaon started and hasn't seen finish
    QHash<QString, QString> m_pendingDownloads;
    QHash<Mod *, QList<QPointer<Game>>> m_installAfterDownload;

    QPointer<Game> m_setUpGame;
    QPointer<GameExecutablePickerModel> m_setUpPicker;
    QString m_setUpLastKey;

    // As of the last look, to tell when a game has started or quit
    QStringList m_prefixesInUse;
    // Watches the host VR runtime registration, so installing SteamVR (or another
    // runtime) clears the warning without a rescan
    QFileSystemWatcher *m_vrWatcher = nullptr;
    QTimer *m_vrRefresh = nullptr;
};
