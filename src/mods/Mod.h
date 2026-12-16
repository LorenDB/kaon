#pragma once

#include <QAbstractListModel>
#include <QCryptographicHash>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QUrl>
#include <QVariant>

#include "Game.h"

class GameExecutablePickerModel;

class ModRelease : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Model only object")

    Q_PROPERTY(qint64 id READ id CONSTANT)
    Q_PROPERTY(QString name READ name CONSTANT)
    Q_PROPERTY(QDateTime timestamp READ timestamp CONSTANT)
    Q_PROPERTY(bool nightly READ nightly CONSTANT)
    Q_PROPERTY(bool prerelease READ prerelease CONSTANT)
    Q_PROPERTY(bool downloaded READ downloaded NOTIFY downloadedChanged)
    Q_PROPERTY(qint64 size READ size CONSTANT FINAL)

public:
    struct Asset
    {
        qint64 id = -1;
        QString name;
        QUrl url;
        QDateTime timestamp;
        qint64 size = 0;
        // "sha256:<hex>" when whoever published the file also published its checksum. Empty otherwise.
        QString digest;

        // The hash to take while the file arrives: the one its published checksum uses, or SHA-256
        QCryptographicHash::Algorithm hashAlgorithm() const;
        // Whether a download of this size and hash (in hex, from hashAlgorithm) is the file this asset describes: the
        // right size, and the right checksum where there is one. Returns what is wrong, in words meant for the user, or
        // nothing. Safe to call from any thread.
        QString checkDownload(qint64 downloadSize, const QByteArray &hexHash) const;
    };

    ModRelease(qint64 id,
               QString name,
               QDateTime timestamp,
               bool nightly,
               bool prerelease,
               bool downloaded,
               QList<Asset> assets,
               QObject *parent = nullptr);

    qint64 id() const { return m_id; }
    QString name() const { return m_name; }
    QDateTime timestamp() const { return m_timestamp; }
    bool nightly() const { return m_nightly; }
    // Marked as a prerelease by whoever published it, e.g. a preview build
    bool prerelease() const { return m_prerelease; }
    bool downloaded() const { return m_downloaded; }
    QList<Asset> assets() const { return m_assets; }
    // Total download size in bytes, or 0 if GitHub didn't say
    qint64 size() const;

    virtual void setDownloaded(bool state);

signals:
    void downloadedChanged(bool state);

private:
    qint64 m_id = 0;
    QString m_name;
    QDateTime m_timestamp;
    bool m_nightly = false;
    bool m_prerelease = false;
    bool m_downloaded = false;
    QList<Asset> m_assets;
};

class Mod : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Model only object")

    Q_PROPERTY(QString name READ displayName CONSTANT FINAL)
    Q_PROPERTY(QString settingsGroup READ settingsGroup CONSTANT FINAL)
    Q_PROPERTY(Type type READ type CONSTANT FINAL)
    Q_PROPERTY(ModRelease *currentRelease READ currentRelease NOTIFY currentReleaseChanged FINAL)
    Q_PROPERTY(QString info READ info CONSTANT FINAL)
    Q_PROPERTY(QString description READ description CONSTANT FINAL)
    // Project homepage, e.g. the mod's GitHub page. Empty when the mod has nowhere to link to.
    Q_PROPERTY(QString homepage READ homepage CONSTANT FINAL)
    // Steam (or another launcher) options to paste in. Empty when the mod doesn't need any.
    Q_PROPERTY(QString launchOptions READ launchOptions CONSTANT FINAL)

    Q_PROPERTY(bool hasRepairOption READ hasRepairOption CONSTANT FINAL)
    Q_PROPERTY(bool providesVr READ providesVr CONSTANT FINAL)
    // The mods page uses this to separate engine-wide mods from ones written for particular games.
    Q_PROPERTY(bool gameSpecific READ gameSpecific CONSTANT FINAL)
    // Optional tools download like other mods. Each game turns one on itself, and it is not a setup step.
    Q_PROPERTY(bool optional READ optional CONSTANT FINAL)
    // True for mods whose versions are added locally by the user rather than downloaded from GitHub.
    Q_PROPERTY(bool userManaged READ userManaged CONSTANT FINAL)
    // Which VR runtime this tool works with, e.g. "OpenVR" or "OpenXR". Empty when the mod isn't a
    // runtime-specific tool. Shown as "Name · Runtime" on the game's page so players know what each tool supports.
    Q_PROPERTY(QString vrRuntime READ vrRuntime CONSTANT FINAL)
    // Which of a game's builds the mod works with: "Windows", or "Windows" and "Linux". platformNote says it in a sentence.
    Q_PROPERTY(QStringList platformNames READ platformNames CONSTANT FINAL)
    Q_PROPERTY(QString platformNote READ platformNote CONSTANT FINAL)
    // True when the mod loads per-game DLL plugins from the prefix, like UEVR does. The game's page then
    // offers to install them.
    Q_PROPERTY(bool supportsPlugins READ supportsPlugins CONSTANT FINAL)
    // True when per-game settings profiles can be imported for the mod, like UEVR's profile zips. The game's
    // page then offers to import them.
    Q_PROPERTY(bool supportsProfiles READ supportsProfiles CONSTANT FINAL)
    Q_PROPERTY(int launchDelay READ launchDelay WRITE setLaunchDelay NOTIFY launchDelayChanged FINAL)
    // What the list of releases holds, for the version menu
    Q_PROPERTY(bool hasNightlies READ hasNightlies NOTIFY releasesChanged FINAL)
    Q_PROPERTY(bool hasPrereleases READ hasPrereleases NOTIFY releasesChanged FINAL)
    Q_PROPERTY(int downloadedCount READ downloadedCount NOTIFY releasesChanged FINAL)
    // The newest release the version menu offers with its switches as saved: nightlies and prereleases only when shown
    Q_PROPERTY(ModRelease *newestRelease READ newestOfferedRelease NOTIFY updatesChanged FINAL)
    // That release, when it is newer than the current one. Null when the current release is the newest on offer, and for
    // mods whose versions the player adds by hand.
    Q_PROPERTY(ModRelease *newerRelease READ newerRelease NOTIFY updatesChanged FINAL)

public:
    Mod(QObject *parent = nullptr);

    virtual QString displayName() const = 0;
    virtual QString settingsGroup() const = 0;
    virtual QString info() const { return {}; }
    // One plain sentence saying what the mod does
    virtual QString description() const { return {}; }
    virtual QString homepage() const { return {}; }
    virtual QString launchOptions() const { return {}; }
    // The launch options for one game. Most mods want the same everywhere; a mod whose DLL can take another name in
    // some games needs Wine told about that name.
    virtual QString launchOptionsForGame(const Game *game) const
    {
        Q_UNUSED(game)
        return launchOptions();
    }
    // Arguments that keep the mod from loading, and so have to come out of a game's launch options
    virtual QStringList conflictingLaunchOptions() const { return {}; }
    // Soft checklist rows Kaon can't verify (in-game toggles, VRAM). Empty for most mods.
    virtual QVariantList softHints(const Game *game) const
    {
        Q_UNUSED(game)
        return {};
    }
    // Handles an action from softHints(). True when this mod handled it.
    virtual bool runHintAction(Game *game, const QString &action)
    {
        Q_UNUSED(game)
        Q_UNUSED(action)
        return false;
    }
    virtual const QLoggingCategory &logger() const = 0;

    virtual bool hasRepairOption() const = 0;

    // False for mods that only exist to support other mods, like the .NET runtime. Those aren't offered as a way to play
    // in VR; they show up as a setup step of the mod that needs them.
    virtual bool providesVr() const { return true; }
    // True for a mod written for particular games, such as Portal 2 VR. False for one mod that covers every game on
    // an engine, such as UEVR.
    virtual bool gameSpecific() const { return false; }
    virtual bool optional() const { return false; }
    virtual bool userManaged() const { return false; }
    virtual QString vrRuntime() const { return {}; }
    virtual bool supportsPlugins() const { return false; }
    virtual bool supportsProfiles() const { return false; }
    // For an optional tool: what to tell the player while it is on for a game, e.g. where its settings are
    virtual QString installedNote() const { return {}; }
    // True if installing the mod runs something inside the game's Wine prefix, which therefore has to exist first.
    virtual bool installsIntoPrefix() const { return false; }
    // Non-empty when the mod fits this game but installation has to wait. Shown instead of the install button.
    Q_INVOKABLE virtual QString installHoldReason(const Game *game) const { return {}; }
    // Config file this install wrote, when the mod has one a player edits. Empty when it has none, or it isn't there.
    Q_INVOKABLE virtual QString configFileForGame(const Game *game) const
    {
        Q_UNUSED(game)
        return {};
    }
    // True for mods that bring VR into an Unreal game themselves, so that the VR plugins such a game ships with get in
    // their way. See UnrealVrPlugins.
    virtual bool conflictsWithBundledVrPlugins() const { return false; }

    // Proxy DLLs: files named after a Windows DLL (dxgi.dll, winhttp.dll, d3d9.dll...) that a game loads from its own
    // folder before the system's copy, which is how most of these mods get in. Only one mod can be each such file.
    // Absolute paths: the ones installing for exe would put down, and the ones this mod has in the game now.
    virtual QStringList proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const
    {
        Q_UNUSED(game)
        Q_UNUSED(exe)
        return {};
    }
    virtual QStringList proxyDllsInGame(const Game *game) const
    {
        Q_UNUSED(game)
        return {};
    }
    // Mods that start from the same loader share its DLL without getting in each other's way: BepInEx, and the Lana
    // mods that ship it, all come in through Doorstop's winhttp.dll. Empty when the DLL is the mod's own.
    virtual QString proxyLoader() const { return {}; }
    // Why installing for exe would take a proxy DLL another mod already has in the game, in words meant for the user.
    // Empty when it wouldn't.
    QString proxyDllConflict(const Game *game, const Game::LaunchOption &exe) const;
    // The same for the whole game: a reason when every executable the mod could go in for is taken, empty otherwise
    QString proxyDllConflictInGame(const Game *game) const;
    // For a tool whose DLL can go in under one of several names: those names, the one it has or will take in this
    // game, and picking another. A new name only takes effect on the next install. Empty for most mods.
    Q_INVOKABLE virtual QStringList proxyDllChoices() const { return {}; }
    Q_INVOKABLE virtual QString proxyDllChoice(const Game *game) const
    {
        Q_UNUSED(game)
        return {};
    }
    Q_INVOKABLE virtual void setProxyDllChoice(Game *game, const QString &name)
    {
        Q_UNUSED(game)
        Q_UNUSED(name)
    }
    // Native plugins this mod loads per game, e.g. UEVR's DLLs. Only meaningful when supportsPlugins() is true.
    // installPlugin and removePlugin return an error in words meant for the user, or empty on success.
    Q_INVOKABLE virtual QStringList installedPlugins(Game *game)
    {
        Q_UNUSED(game)
        return {};
    }
    Q_INVOKABLE virtual QString installPlugin(Game *game, const QUrl &source)
    {
        Q_UNUSED(game)
        Q_UNUSED(source)
        return {};
    }
    Q_INVOKABLE virtual QString removePlugin(Game *game, const QString &fileName)
    {
        Q_UNUSED(game)
        Q_UNUSED(fileName)
        return {};
    }
    Q_INVOKABLE virtual QString pluginHoldReason(Game *game)
    {
        Q_UNUSED(game)
        return {};
    }
    // Per-game settings profiles (e.g. UEVR's profile zips). Only meaningful when supportsProfiles() is true.
    // Name of the profile in use for a game (e.g. "Stray"), or empty when none is installed.
    Q_INVOKABLE virtual QString profileName(Game *game)
    {
        Q_UNUSED(game)
        return {};
    }
    // Imports the profile zip at source into the game in the background, since a big one takes a while to unpack.
    // profileImported says how it went. A zip with DLLs in it runs code in the game, so it is only imported with
    // trustDlls; without it, profileNeedsTrust asks first, and nothing changes until the import is asked for again.
    Q_INVOKABLE virtual void importProfile(Game *game, const QUrl &source, bool trustDlls);
    // Returns an error in words meant for the user, or empty on success
    Q_INVOKABLE virtual QString removeProfile(Game *game)
    {
        Q_UNUSED(game)
        return {};
    }
    // Saves the game's profile as a zip at destination, with this mod's settings in it. Returns an error in words
    // meant for the user, or empty on success.
    Q_INVOKABLE QString exportProfile(Game *game, const QUrl &destination);
    // Where Kaon keeps the profiles an import or a removal replaced. Empty when it has kept none for this game.
    Q_INVOKABLE QString profileBackupFolder(Game *game) const;
    // Opens that folder in the file manager. False when there is nothing there or it couldn't be opened.
    Q_INVOKABLE bool openProfileBackups(Game *game) const;
    Q_INVOKABLE virtual QString profileHoldReason(Game *game)
    {
        Q_UNUSED(game)
        return {};
    }
    // True when the current release includes a profile zip this mod can install itself.
    Q_INVOKABLE virtual bool hasBundledProfile() const { return false; }
    // Copies that profile into the game in the background, the way importProfile() does. profileImported says how it
    // went.
    Q_INVOKABLE virtual void installBundledProfile(Game *game) { Q_UNUSED(game) }

    // Seconds to wait after the game's binary is seen before this mod opens for manual injection.
    // Unused with auto-attach on: --attach waits for the game by itself.
    int launchDelay() const;
    void setLaunchDelay(int seconds);

    enum class Type
    {
        Launchable = 1,
        Installable = 1 << 1,
    };
    Q_ENUM(Type)

    virtual Type type() const = 0;
    virtual Game::Engines compatibleEngines() const = 0;
    Q_INVOKABLE bool supportsEngine(Game::Engine engine) const { return compatibleEngines().testFlag(engine); }
    // The builds of a game the mod works with. Most VR mods hook Windows DLLs, so they need the game's Windows build,
    // run through Wine or Proton. acceptableInstallCandidates() leaves out executables of any other build.
    virtual Game::Platforms platforms() const { return Game::Platform::Windows; }
    Q_INVOKABLE bool supportsPlatform(Game::Platform platform) const { return platforms().testFlag(platform); }
    QStringList platformNames() const { return Game::platformNames(platforms()); }
    QString platformNote() const;
    virtual QList<Mod *> dependencies() const { return {}; }

    Q_INVOKABLE virtual bool isInstalledForGame(const Game *game) const = 0;
    Q_INVOKABLE bool dependenciesSatisfied(const Game *game) const;
    // For a game on an engine this mod covers that it still can't go into: why, in a sentence for the player. Empty when
    // there is nothing more to say than that no mod fits.
    virtual QString unsupportedReason(const Game *game) const
    {
        Q_UNUSED(game)
        return {};
    }
    // True when this mod was written for this game, even if it can't be installed yet. Engine-wide mods return false.
    // The mods page uses it to hide a mod when that game isn't in the library.
    Q_INVOKABLE virtual bool targetsGame(const Game *game) const
    {
        Q_UNUSED(game)
        return false;
    }
    Q_INVOKABLE bool isCompatibleWith(const Game *game) const
    {
        return game && !acceptableInstallCandidates(game).isEmpty();
    }
    // True when the mod would fit this game if its launcher ran another of the game's builds: the game ships a build the
    // mod works with, but only builds it doesn't work with are on disk. E.g. UEVR for an Unreal game that Steam runs
    // natively, where Steam never downloaded the Windows build. Mods with conditions beyond engine and platform add them.
    virtual bool fitsAnotherBuild(const Game *game) const;
    bool hasNightlies() const;
    bool hasPrereleases() const;

    // Set while something asynchronous, like an installer running in Wine or a profile import, is working on this mod
    // for a game.
    Q_INVOKABLE bool isBusyForGame(const Game *game) const;
    void setBusyForGame(const Game *game, bool busy);
    void setBusyForGame(int store, const QString &settingsId, bool busy);

    Q_INVOKABLE QString missingDependencies(const Game *game) const;

    ModRelease *currentRelease() const;
    Q_INVOKABLE ModRelease *releaseFromId(const qint64 id) const;
    ModRelease *newestOfferedRelease() const;
    ModRelease *newerRelease() const;
    // For an installable mod in a game: the release an update would put there, which is newestRelease. Null when the game
    // has that release or a newer one, or the mod isn't there. A version Kaon installed that has since dropped off the list
    // of releases counts as older than anything on it.
    Q_INVOKABLE ModRelease *updateForGame(const Game *game) const;
    int downloadedCount() const;
    Q_INVOKABLE ModRelease *releaseInstalledForGame(const Game *game);
    // What to call a release where the mod isn't named next to it. "UEVR 1.05" stays as it is; a bare "0.4.0" becomes
    // "UUVR 0.4.0".
    Q_INVOKABLE virtual QString releaseTitle(const ModRelease *release) const;
    // The other way round, for right beside the mod's name: "UEVR 1.05" becomes "1.05"
    Q_INVOKABLE QString releaseLabel(const ModRelease *release) const;

    // Override this to apply filters to both the entire game and individual executables
    virtual QMap<int, Game::LaunchOption> acceptableInstallCandidates(const Game *game) const;
    // How paths in installedFiles records are compared: the same file however the path is spelled, folded the way Wine
    // folds names
    static QString recordKey(const QString &path);
    // Asks for the list of releases again. Mods fetch it by themselves on startup; this is for trying again later.
    Q_INVOKABLE virtual void refreshReleases() {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    enum Roles
    {
        Id = Qt::UserRole + 1,
        Name,
        Timestamp,
        Downloaded,
    };

public slots:
    virtual void downloadRelease(ModRelease *release) = 0;
    virtual void deleteRelease(ModRelease *release) = 0;

    void launchMod(Game *game);
    // Launches the mod once the game is ready: with auto-inject arguments (UEVR's --attach) when auto-attach
    // is on, a plain open otherwise. Manual launchMod() stays argument-free for opening the mod's window.
    void autoLaunch(Game *game);
    void installMod(Game *game);
    virtual void uninstallMod(Game *game);

    // remember=false shows a stand-in without replacing the release the user picked, which comes back once it's listed
    void setCurrentRelease(const qint64 id, bool remember = true);

signals:
    void currentReleaseChanged(ModRelease *);
    // The list of releases was rebuilt, or one of them was downloaded or deleted
    void releasesChanged();
    // newestRelease or newerRelease may have changed: the list, the current release, or the version menu's switches
    void updatesChanged();
    void installedInGameChanged(Game *game);
    void requestChooseLaunchOption(GameExecutablePickerModel *m);
    void releaseDownloadedChanged(ModRelease *release);
    void busyChanged();
    void launchDelayChanged();
    // An install gave up. The message says why, in words meant for the user.
    void installFailed(const QString &message);
    // A download arrived but could not be used, e.g. it was cut short or would not unpack
    void downloadFailed(const QString &message);
    // The mod is still in the game after an attempt to take it out
    void uninstallFailed(const QString &message);
    // An importProfile() or installBundledProfile() finished. error says why the profile isn't in, in words meant for
    // the user, or is empty when it is. replaced is true when it took the place of a profile, which is in Backups now.
    // game is null when it left the library meanwhile.
    void profileImported(Game *game, const QUrl &source, const QString &error, bool replaced);
    // The profile zip importProfile() was given holds DLLs. Asking again with trustDlls imports it.
    void profileNeedsTrust(Game *game, const QUrl &source);

protected:
    // Override this to implement the actual installation logic. Your implementation must call this base function at its end!
    virtual void installModImpl(Game *game, const Game::LaunchOption &exe);
    // Override this to implement the actual launch. Only called with a game and a current release.
    virtual void launchModImpl(Game *game) {}
    // Override this to implement the automatic launch. Defaults to the manual launch.
    virtual void autoLaunchImpl(Game *game) { launchModImpl(game); }

    // Call this when an install can't go on. Logs the message and shows it to the user.
    void fail(const QString &message);
    // The same for a download that arrived and turned out to be unusable
    void failDownload(const QString &message);
    // And for an uninstall that left the mod where it was
    void failUninstall(const QString &message);

    // Downloads asset and unpacks it into dir off the UI thread, replacing whatever dir held. The archive must contain
    // mustContain. check, if set, runs on the worker thread once the files are there and returns what is wrong with
    // them, in words meant for the user. A file that can't be used is reported; done runs on this thread once dir
    // holds the release.
    void downloadAndUnpack(const ModRelease *release,
                           const ModRelease::Asset &asset,
                           const QString &dir,
                           const QString &mustContain,
                           std::function<void()> done,
                           std::function<QString(const QString &dir)> check = {});

    // Does what importProfile() says, with this mod's settings group, and keeps the mod busy in the game meanwhile.
    // then runs on this thread once the profile is in, with the game found again, before profileImported. announce=false
    // leaves profileImported and profileNeedsTrust unsaid and only logs what went wrong, for an import nobody asked for.
    void importProfileInBackground(
        Game *game, const QUrl &source, bool trustDlls, std::function<void(Game *game)> then = {}, bool announce = true);

    // Override this to leave out executables the mod could be installed for, but shouldn't be when there is a better one.
    // Only asked when there is more than one. Must not return an empty list.
    virtual QList<Game::LaunchOption> preferredInstallCandidates(const Game *game,
                                                                 const QList<Game::LaunchOption> &all) const
    {
        return all;
    }

    // Clears the selected release when no versions remain (e.g. after deleting the last custom build).
    void clearCurrentRelease();

    // For proxyDllsInGame(): while the mod is in the game, the files proxyDllsFor() names that are there
    QStringList existingProxyDlls(const Game *game) const;

    // Files and folders that other mods Kaon installed in this game list in their installedFiles, by recordKey(), each
    // with one mod that lists it. Uninstalling leaves these where they are: BepInEx and the Lana mods ship the same
    // Doorstop and BepInEx core, and whichever stays still needs them.
    QHash<QString, Mod *> filesOtherModsRecorded(const Game *game) const;
    // Another mod in the game that comes in through the same proxyLoader() and still has its DLL there, so whatever the
    // loader needs in the prefix has to stay. Null when there is none.
    Mod *otherModOnSameLoader(const Game *game) const;

    // Use this if you need to have whatever the settings had at startup, e.g. if you need to download release information
    // before you can build the release list
    qint64 m_lastCurrentReleaseId = 0;
    // While an install that read its release when it started finishes: that release, which Mod::installModImpl records
    // instead of the current one. The player may have picked another version in the meantime. 0 the rest of the time.
    qint64 m_finishingReleaseId = 0;

private:
    static QString busyKey(const Game *game);
    static QString busyKey(int store, const QString &settingsId);

    // installModImpl, unless another mod already has a proxy DLL this install needs
    void installUnlessTaken(Game *game, const Game::LaunchOption &exe);

    virtual QList<ModRelease *> releases() const = 0;
    ModRelease *m_currentRelease{nullptr};
    QSet<QString> m_busyGames;
};

class ModReleaseFilter : public QSortFilterProxyModel
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(Mod *mod READ mod WRITE setMod NOTIFY modChanged FINAL)
    Q_PROPERTY(bool showNightlies READ showNightlies WRITE setShowNightlies NOTIFY showNightliesChanged FINAL)
    Q_PROPERTY(bool showPrereleases READ showPrereleases WRITE setShowPrereleases NOTIFY showPrereleasesChanged FINAL)
    // Substring the version menu's search field matches against release names. Empty shows everything.
    Q_PROPERTY(QString filterText READ filterText WRITE setFilterText NOTIFY filterTextChanged FINAL)
    // Releases the mod knows, before this filter hides nightlies, prereleases, or search misses. Bindings must use
    // this and not rowCount(): a function call in a binding never runs again, so the list would stay empty.
    Q_PROPERTY(int totalCount READ totalCount NOTIFY totalCountChanged FINAL)

public:
    explicit ModReleaseFilter(QObject *parent = nullptr);

    Mod *mod() const { return m_mod; }
    bool showNightlies() const { return m_showNightlies; }
    bool showPrereleases() const { return m_showPrereleases; }
    QString filterText() const { return m_filterText; }
    int totalCount() const;

    void setMod(Mod *mod);
    void setShowNightlies(bool state);
    void setShowPrereleases(bool state);
    void setFilterText(const QString &text);

signals:
    void modChanged(Mod *mod);
    void showNightliesChanged(bool state);
    void showPrereleasesChanged(bool state);
    void filterTextChanged(const QString &text);
    void totalCountChanged();

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    Mod *m_mod{nullptr};
    bool m_showNightlies{false};
    bool m_showPrereleases{false};
    QString m_filterText;
};
