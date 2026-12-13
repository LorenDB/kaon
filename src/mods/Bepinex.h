#pragma once

#include <QQmlEngine>

#include "GitHubMod.h"

// BepInEx comes in two independent builds for Unity's two scripting backends: BepInEx 5 (GitHub releases) for Mono,
// and BepInEx 6 bleeding-edge builds (builds.bepinex.dev) for IL2CPP. Both install into the game folder and load
// through Doorstop (winhttp.dll on Windows, run_bepinex.sh on Linux).
class BepinexBuild : public GitHubZipExtractorMod
{
    Q_OBJECT

public:
    Mod::Type type() const override { return Mod::Type::Installable; }
    bool providesVr() const override { return false; }
    QString homepage() const final { return "https://github.com/BepInEx/BepInEx"_L1; }
    QString info() const final;
    const QLoggingCategory &logger() const final;

    virtual Game::Engines compatibleEngines() const override { return Game::Engine::Unity; }
    // Releases ship a Linux build next to the Windows one
    Game::Platforms platforms() const override { return {Game::Platform::Windows, Game::Platform::Linux}; }
    virtual bool isInstalledForGame(const Game *game) const override;
    QString installHoldReason(const Game *game) const override;

    virtual QMap<int, Game::LaunchOption> acceptableInstallCandidates(const Game *game) const override;

    // Whether BepInEx itself is next to this executable, whatever else it still needs
    virtual bool hasFilesFor(const Game *game, const Game::LaunchOption &exe) const = 0;

    // Whether this executable's directory holds an IL2CPP build rather than Mono
    static bool isIl2Cpp(const Game *game, const Game::LaunchOption &exe);

    QString configFileForGame(const Game *game) const final;
    QString shippedConfigMember() const final { return "doorstop_config.ini"_L1; }

    // Doorstop's winhttp.dll, on Windows
    QStringList proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const final;
    QStringList proxyDllsInGame(const Game *game) const final;
    QString proxyLoader() const final { return "Doorstop"_L1; }

public slots:
    void uninstallMod(Game *game) override;

protected:
    explicit BepinexBuild(QObject *parent = nullptr);
    ~BepinexBuild() = default;

    virtual bool forIl2Cpp() const = 0;
    virtual void applyWindowsFixups(Game *game, const Game::LaunchOption &exe) const
    {
        Q_UNUSED(game)
        Q_UNUSED(exe)
    }

    void installModImpl(Game *game, const Game::LaunchOption &exe) override;
    ModRelease::Asset chooseAssetToInstall(const Game *game, const Game::LaunchOption &exe) const final;
};

class Bepinex : public BepinexBuild
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static Bepinex *instance();
    static Bepinex *create(QQmlEngine *, QJSEngine *);

    QString displayName() const final { return "BepInEx"_L1; }
    QString settingsGroup() const final { return "bepinex"_L1; }
    QString description() const final { return "Plugin loader for Unity games that UUVR runs on."_L1; }

    bool hasFilesFor(const Game *game, const Game::LaunchOption &exe) const final;

    // Works around games that ship their own MonoMod (e.g. Haste's MonoMod 25 for its workshop modding): the game's
    // copy shadows BepInEx's MonoMod 22 during preloader probing and misses types BepInEx needs, crashing the
    // preloader. Pointing Mono at BepInEx\core first fixes loading without touching game files.
    void ensureDoorstopSearchPath(const Game *game, const Game::LaunchOption &exe) const;

    // Unity older than 5.5 crashes if BepInEx hooks its default entry point. Rai Pal ships a different BepInEx.cfg
    // for those games; this writes the same entry point.
    void ensureLegacyEntrypoint(const Game *game, const Game::LaunchOption &exe) const;

protected:
    bool forIl2Cpp() const final { return false; }
    void applyWindowsFixups(Game *game, const Game::LaunchOption &exe) const final;

    QUrl githubUrl() const final { return {"https://api.github.com/repos/BepInEx/BepInEx/releases"_L1}; }
    // BepInEx 6 only exists as prereleases, and Mono UUVR needs BepInEx 5
    bool offersPrereleases() const final { return false; }
    bool isThisFileTheActualModDownload(const QString &file) const final;

private:
    explicit Bepinex(QObject *parent = nullptr);
    ~Bepinex() = default;
};

// BepInEx 6 bleeding-edge builds for Unity IL2CPP games, fetched from builds.bepinex.dev the same way Rai Pal does.
// UUVR IL2CPP targets Il2CppInterop, which is only in 6.0.0-be.* and not in GitHub's older 6.0.0-pre.2 prerelease.
class BepinexIl2Cpp : public BepinexBuild
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static BepinexIl2Cpp *instance();
    static BepinexIl2Cpp *create(QQmlEngine *, QJSEngine *);

    QString displayName() const final { return "BepInEx (IL2CPP)"_L1; }
    QString settingsGroup() const final { return "bepinex-il2cpp"_L1; }
    QString description() const final { return "Plugin loader for Unity IL2CPP games that UUVR IL2CPP runs on."_L1; }

    bool hasFilesFor(const Game *game, const Game::LaunchOption &exe) const final;

protected:
    bool forIl2Cpp() const final { return true; }

    QUrl githubUrl() const final { return {}; }
    bool offersPrereleases() const final { return false; }
    bool isThisFileTheActualModDownload(const QString &file) const final;
    void fetchReleases(int maxAgeSeconds) final;

private:
    explicit BepinexIl2Cpp(QObject *parent = nullptr);
    ~BepinexIl2Cpp() = default;
};
