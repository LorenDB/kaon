#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QSet>
#include <QStringList>
#include <QVersionNumber>

#include <atomic>
#include <functional>
#include <optional>

class QDataStream;

class Game : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Model only object")

    Q_PROPERTY(QString id READ id CONSTANT)
    // Ids from different stores, and native and Flatpak copies of one app, can be equal. This keeps them apart.
    Q_PROPERTY(QString settingsId READ settingsId CONSTANT)
    Q_PROPERTY(QString name READ name CONSTANT)
    Q_PROPERTY(QString installDir READ installDir CONSTANT)
    Q_PROPERTY(QDateTime lastPlayed READ lastPlayed CONSTANT)
    Q_PROPERTY(QString winePrefix READ winePrefix CONSTANT)
    Q_PROPERTY(QString wineBinary READ wineBinary NOTIFY wineBinaryChanged FINAL)
    Q_PROPERTY(QString flatpakAppId READ flatpakAppId CONSTANT)
    Q_PROPERTY(AppType type READ type CONSTANT)
    Q_PROPERTY(Engine engine READ engine CONSTANT FINAL)
    Q_PROPERTY(Store store READ store CONSTANT FINAL)
    Q_PROPERTY(bool supportsVr READ supportsVr CONSTANT FINAL)
    Q_PROPERTY(bool vrOnly READ vrOnly CONSTANT FINAL)
    Q_PROPERTY(bool hasMultiplePlatforms READ hasMultiplePlatforms CONSTANT FINAL)
    Q_PROPERTY(bool noWindowsSupport READ noWindowsSupport CONSTANT FINAL)
    Q_PROPERTY(bool hasLinuxBuild READ hasLinuxBuild CONSTANT FINAL)
    Q_PROPERTY(bool hasAnticheat READ hasAnticheat CONSTANT FINAL)

    Q_PROPERTY(QString cardImage READ cardImage CONSTANT)
    Q_PROPERTY(QString heroImage READ heroImage CONSTANT)
    Q_PROPERTY(QString logoImage READ logoImage CONSTANT)
    Q_PROPERTY(QString icon READ icon CONSTANT)
    Q_PROPERTY(double logoWidth READ logoWidth CONSTANT)
    Q_PROPERTY(double logoHeight READ logoHeight CONSTANT)
    Q_PROPERTY(LogoPosition logoHPosition READ logoHPosition CONSTANT)
    Q_PROPERTY(LogoPosition logoVPosition READ logoVPosition CONSTANT)

    // We can't always perform actions depending on what store the games are from.
    Q_PROPERTY(bool canLaunch READ canLaunch CONSTANT FINAL)
    Q_PROPERTY(bool canOpenSettings READ canOpenSettings CONSTANT FINAL)
    // True while this object is last session's copy and the scan that checks it is still running
    Q_PROPERTY(bool fromLastSession READ fromLastSession NOTIFY fromLastSessionChanged FINAL)

public:
    enum Engine
    {
        UnknownEngine = 1,
        Unreal = 1 << 1,
        Unity = 1 << 2,
        Godot = 1 << 3,
        Source = 1 << 4,
    };
    Q_ENUM(Engine)
    Q_DECLARE_FLAGS(Engines, Engine)

    enum class Platform
    {
        Windows = 1,
        Linux = 1 << 1,
        MacOS = 1 << 2,
    };
    Q_ENUM(Platform)
    Q_DECLARE_FLAGS(Platforms, Platform)

    enum class Architecture
    {
        x86,
        x64,
        UnknownArch,
        // 64-bit Arm: aarch64 ELF builds, and Windows Arm64 PE builds that an arm64 Wine runs natively. The Steam Frame
        // runs these without emulation. Kaon's mods hook x86 and x64 code, so none of them installs for one.
        Arm64,
    };
    Q_ENUM(Architecture)

    enum class AppType
    {
        Game = 1,
        App = 1 << 1,
        Tool = 1 << 2,
        Demo = 1 << 3,
        Music = 1 << 4,
        Other = 1 << 5,
    };
    Q_ENUM(AppType)
    Q_DECLARE_FLAGS(AppTypes, AppType)

    enum class Store
    {
        Steam = 1,
        Itch = 1 << 1,
        Heroic = 1 << 2,
        Custom = 1 << 3,
        Epic = 1 << 4,
    };
    Q_ENUM(Store)
    Q_DECLARE_FLAGS(Stores, Store)

    enum class Feature
    {
        Flatscreen = 1,
        VR = 1 << 1,
        // Anticheat is more of an antifeature for VR modding but it fits here, I guess
        Anticheat = 1 << 2,
    };
    Q_ENUM(Feature)
    Q_DECLARE_FLAGS(Features, Feature)

    QString id() const { return m_id; }
    QString name() const { return m_name; }
    QString installDir() const { return m_installDir; }
    QDateTime lastPlayed() const { return m_lastPlayed; }
    QString winePrefix() const { return m_winePrefix; }
    QString wineBinary() const { return m_wineBinary; }
    // Empty for a native install. Flatpak Steam and Heroic set this to the app id.
    QString flatpakAppId() const { return m_flatpakAppId; }
    // Settings key. A Steam game keeps its bare app id, and a Flatpak copy flatpakAppId/id, as they always have. Other
    // stores' games are named with the store, e.g. itch/123: itch and GOG ids are numbers too, and one game's mod
    // records list the files uninstalling deletes. Not to be parsed; compare it whole.
    QString settingsId() const;
    // Prefix and wine binary as the running game sees them. Host paths stay in winePrefix()
    // and wineBinary() so prefix checks and the .NET installer can run outside the sandbox.
    QString sandboxWinePrefix() const { return m_sandboxWinePrefix.isEmpty() ? m_winePrefix : m_sandboxWinePrefix; }
    QString sandboxWineBinary() const { return m_sandboxWineBinary.isEmpty() ? m_wineBinary : m_sandboxWineBinary; }
    Engine engine() const { return m_engine; }
    // Only known for Unity games, e.g. 2019.4.30. Null when the game's files don't say.
    QVersionNumber engineVersion() const { return m_engineVersion; }
    AppType type() const { return m_type; }
    Features features() const { return m_features; }
    bool supportsVr() const { return m_features.testFlag(Feature::VR); }
    bool vrOnly() const { return supportsVr() && !m_features.testFlag(Feature::Flatscreen); }
    bool hasMultiplePlatforms() const;
    bool noWindowsSupport() const;
    // Unlike hasMultiplePlatforms(), this ignores macOS builds, which Steam on Linux never runs.
    bool hasLinuxBuild() const;
    // Platforms the game has a launch option for, whether or not the launcher installed that build
    Platforms platforms() const;
    // The ones of those whose executables are on disk
    Platforms installedPlatforms() const;
    // "Windows", "Linux" and "macOS", in that order
    static QStringList platformNames(Platforms platforms);
    // Whether the launcher starts the Windows build. Without a Linux build there is nothing else to start; with one, only
    // when the store knows the launcher was told to use Proton anyway.
    bool runsWindowsBuild() const;
    // How the store knows that, as a sentence for the checklist. Empty unless a Linux build was passed over.
    QString windowsBuildReason() const { return m_windowsBuildReason; }
    bool hasAnticheat() const { return m_features.testFlag(Feature::Anticheat); }
    // Upscaler entry points found in the game folder ("DLSS", "FSR", "XeSS"), from installScan().
    // Used by UEVR AFW, which needs a DLSS/DLAA (or recent FSR3) option to hook. Empty means no
    // upscaler files were found, not proof the game ships none: statically linked FSR/TSR leaves no DLL.
    QStringList upscalerInputs() const;
    bool canLaunch() const { return m_canLaunch; }
    bool canOpenSettings() const { return m_canOpenSettings; }

    virtual Store store() const = 0;

    enum LogoPosition
    {
        Center,
        Top,
        Bottom,
        Left,
        Right,
    };
    Q_ENUM(LogoPosition)

    QString cardImage() const { return m_cardImage; }
    QString heroImage() const { return m_heroImage; }
    QString logoImage() const { return m_logoImage; }
    QString icon() const { return m_icon; }
    double logoWidth() const { return m_logoWidth; }
    double logoHeight() const { return m_logoHeight; }
    LogoPosition logoHPosition() const { return m_logoHPosition; }
    LogoPosition logoVPosition() const { return m_logoVPosition; }

    struct LaunchOption
    {
        Platform platform = Platform::Windows;
        Architecture arch = Architecture::UnknownArch;
        QString executable;
    };

    const QMap<int, LaunchOption> executables() const { return m_executables; }

    // Folders the game's own files may be laid out from: the install directory, and every folder between it and an
    // executable. itch unpacks many games into a single subfolder, and a launch option can point several folders down.
    QStringList layoutRoots() const;

    // Launchers made for Windows record paths with backslashes and without minding case. Returns the file that relative
    // names below root, or the two joined with forward slashes when there is no such file.
    static QString resolveWindowsPath(const QString &root, const QString &relative);

    // Folder Windows loads a dxgi.dll from for this launch option. Unreal games start through a small launcher in their
    // top folder; the game itself is the executable under <Project>/Binaries/Win64 (or Win32), or Engine/Binaries/Win64
    // for modular and Blueprint-only builds.
    QString windowsBinaryDir(const LaunchOption &exe) const;
    // Every project Binaries/Win64 (then Win32) under this install, falling back to Engine/Binaries when it holds the
    // Shipping binary. Empty for a non-Unreal game.
    QStringList unrealBinaryDirs() const;
    // Crash reporters, CEF helpers, prerequisites, and engine tools that sit alongside real Unreal game binaries.
    static bool isUnrealHelperExecutable(const QString &fileName);

    // This is used to detect if a game has fully loaded or if there were errors parsing it.
    bool isValid() const { return m_valid; }

    // Everything the scan found out about this game, for LibraryCache. load() fills in a game made with nothing; check the
    // stream afterwards. A store whose games hold more than this adds it in both.
    virtual void save(QDataStream &out) const;
    virtual void load(QDataStream &in);

    // True for a game shown from LibraryCache until this session's scan has published. What it says was right when Kaon
    // last ran. Set on the UI thread, also while a scan runs: Store::checkFirst() may be done with a game before the scan.
    bool fromLastSession() const { return m_fromLastSession; }
    void setFromLastSession(bool state);
    // True while last session's copy is on show and a library scan is still checking it. Status, launch and installs wait.
    bool awaitingLibraryCheck() const;

    Q_INVOKABLE bool hasValidWine() const;
    // Whether the Wine binary is an arm64 build. x64 Windows programs are emulated under one, and some then look for
    // their files somewhere else.
    bool hasArm64Wine() const;

    Q_INVOKABLE virtual void launch() const = 0;

    // Before settingsId() named the store, a game from another store kept its mod records under its bare id, where a
    // Steam game with that id read them too. Moves them to settingsId() when they can only be this game's: the id isn't
    // a number, every file they list is inside its folders or prefix, or no Steam game has that id. Runs until a complete
    // scan that found games had nothing left to wait for, then never again for that store. games are every game the scan
    // made, usable or not; complete is false when the scan may have missed some of the store's games (a library folder
    // that isn't there right now). steamIds comes from steamIdsForMigration(). Returns false when records wait for Steam's
    // library to be read.
    static bool migrateSettingsIds(Store store,
                                   const QList<Game *> &games,
                                   const std::optional<QSet<QString>> &steamIds,
                                   bool complete = true);
    // The ids of Steam's games, or nothing while Steam's library hasn't been read yet. UI thread only.
    static std::optional<QSet<QString>> steamIdsForMigration();
    // Calls then on the UI thread once steamIdsForMigration() has an answer, right away if it has one now
    static void whenSteamIdsKnown(QObject *context, const std::function<void()> &then);

signals:
    void winePrefixExistsChanged(bool state);
    void wineBinaryChanged(QString path);
    void fromLastSessionChanged();

protected:
    explicit Game(QObject *parent = nullptr);

    void detectGameEngine();
    void detectArchitectures();
    void detectAnticheat();

    // Starts one of the game's executables directly: a Windows build through the game's Wine, a Linux build as a
    // process. For stores whose launcher Kaon can't ask to start a game. The launch options Kaon's mods need are passed
    // on, since nobody can type them anywhere else.
    void launchExecutable(const LaunchOption &lo) const;
    // The executable launchExecutable() should start: the build runsWindowsBuild() says the launcher would run
    const LaunchOption *defaultExecutable() const;

    QString m_id;
    QString m_name;
    QString m_installDir;
    QDateTime m_lastPlayed;
    QString m_winePrefix;
    QString m_wineBinary;
    QString m_flatpakAppId;
    QString m_sandboxWinePrefix;
    QString m_sandboxWineBinary;
    QString m_windowsBuildReason;
    AppType m_type = AppType::Other;
    Features m_features = Feature::Flatscreen;

    QString m_cardImage;
    QString m_heroImage;
    QString m_logoImage;
    QString m_icon;
    double m_logoWidth{0};
    double m_logoHeight{0};
    LogoPosition m_logoHPosition{LogoPosition::Left};
    LogoPosition m_logoVPosition{LogoPosition::Bottom};

    QMap<int, LaunchOption> m_executables;

    bool m_canLaunch{false};
    bool m_canOpenSettings{false};

    // Set this to true at the very end of your Game constructor, assuming all has gone well. Examples of not going well
    // would include finding that the game has disappeared from disk, not being sent any valid launch options, or having some
    // other critical piece of game infrastructure not exist.
    bool m_valid = false;

private:
    std::atomic_bool m_fromLastSession = false;

    // Where settingsId() pointed before it named the store
    QString legacySettingsId() const { return m_flatpakAppId.isEmpty() ? m_id : m_flatpakAppId + QLatin1Char('/') + m_id; }

    Engine m_engine = Engine::UnknownEngine;
    QVersionNumber m_engineVersion;

    // Signals gathered without walking the whole install. A full recursive walk reads every file of every
    // installed game, and on a second drive (a spinning disk in particular) that is minutes of startup
    // with the window still empty. Probe the install root, the executable's directories, and a short list
    // of known subfolders instead. The result is cached because engine, anticheat, and upscaler checks share it.
    struct InstallScan
    {
        bool source = false;
        bool unity = false;
        bool godot = false;
        // .pck files in layoutRoots(), for the Godot data.pck-only fallback
        bool hasDataPck = false;
        bool hasOtherPck = false;
        bool anticheat = false;
        // Upscaler files for the AFW check: DLSS always ships a DLL (nvngx_dlss*, sl.dlss*,
        // sl.dll Streamline loader), XeSS ships libxess/XeSS, FSR ships fidelityfx/ffx_/amd_fsr
        // DLLs when it isn't statically linked. Plugin folders (DLSS/NGX/Streamline, FSR/FidelityFX,
        // XeSS) count too, for DLLs packed where the walk can't see them.
        bool hasDlssFile = false;
        bool hasFsrFile = false;
        bool hasXessFile = false;
    };
    const InstallScan &installScan() const;
    mutable std::optional<InstallScan> m_installScan;
};
Q_DECLARE_METATYPE(Game)

Q_DECLARE_OPERATORS_FOR_FLAGS(Game::Engines)
Q_DECLARE_OPERATORS_FOR_FLAGS(Game::Platforms)
Q_DECLARE_OPERATORS_FOR_FLAGS(Game::AppTypes)
