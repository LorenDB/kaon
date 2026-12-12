#pragma once

#include <QQmlEngine>

#include "GitHubMod.h"

class BepinexBuild;

class BepInExConfigManagerBuild : public GitHubZipExtractorMod
{
    Q_OBJECT

public:
    Mod::Type type() const override { return Mod::Type::Installable; }
    bool providesVr() const override { return false; }
    const QLoggingCategory &logger() const final;

    Game::Engines compatibleEngines() const override { return Game::Engine::Unity; }
    // A plugin BepInEx loads, so it goes wherever BepInEx does
    Game::Platforms platforms() const override { return {Game::Platform::Windows, Game::Platform::Linux}; }
    QList<Mod *> dependencies() const override;
    virtual bool isInstalledForGame(const Game *game) const override;

    virtual QMap<int, Game::LaunchOption> acceptableInstallCandidates(const Game *game) const override;

protected:
    explicit BepInExConfigManagerBuild(QObject *parent = nullptr);
    ~BepInExConfigManagerBuild() = default;

    virtual BepinexBuild *bepinex() const = 0;
    virtual QString pluginDllName() const = 0;

    QString modInstallDirForGame(const Game *game, const Game::LaunchOption &executable) const final;
    QList<Game::LaunchOption> preferredInstallCandidates(const Game *game, const QList<Game::LaunchOption> &all) const final;
};

class BepInExConfigManager : public BepInExConfigManagerBuild
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static BepInExConfigManager *instance();
    static BepInExConfigManager *create(QQmlEngine *, QJSEngine *);

    QString displayName() const final { return "BepInEx Config Manager"_L1; }
    QString settingsGroup() const final { return "bepinex-config-manager"_L1; }
    QString description() const final { return "In-game settings window for BepInEx plugins."_L1; }
    QString homepage() const final { return "https://github.com/sinai-dev/BepInExConfigManager"_L1; }

protected:
    BepinexBuild *bepinex() const final;
    QString pluginDllName() const final { return "BepInExConfigManager.Mono.dll"_L1; }

    QUrl githubUrl() const final { return {"https://api.github.com/repos/sinai-dev/BepInExConfigManager/releases"_L1}; }
    bool isThisFileTheActualModDownload(const QString &file) const final;
    ModRelease::Asset chooseAssetToInstall(const Game *game, const Game::LaunchOption &exe) const final;

private:
    explicit BepInExConfigManager(QObject *parent = nullptr);
    ~BepInExConfigManager() = default;
};

// Vapok's Il2CppInterop build of BepInExConfigManager for BepInEx 6 bleeding-edge, the same build Rai Pal uses:
// https://github.com/Raicuparta/rai-pal-db/blob/main/scripts/mod-db/bepinex/mods/config-manager.ts
class BepInExConfigManagerIl2Cpp : public BepInExConfigManagerBuild
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static BepInExConfigManagerIl2Cpp *instance();
    static BepInExConfigManagerIl2Cpp *create(QQmlEngine *, QJSEngine *);

    QString displayName() const final { return "BepInEx Config Manager (IL2CPP)"_L1; }
    QString settingsGroup() const final { return "bepinex-config-manager-il2cpp"_L1; }
    QString description() const final { return "In-game settings window for BepInEx IL2CPP plugins."_L1; }
    QString homepage() const final { return "https://github.com/Vapok/BepInExConfigManager"_L1; }

protected:
    BepinexBuild *bepinex() const final;
    QString pluginDllName() const final { return "BepInExConfigManager.Il2Cpp.CoreCLR.dll"_L1; }

    QUrl githubUrl() const final { return {"https://api.github.com/repos/Vapok/BepInExConfigManager/releases"_L1}; }
    bool isThisFileTheActualModDownload(const QString &file) const final;

private:
    explicit BepInExConfigManagerIl2Cpp(QObject *parent = nullptr);
    ~BepInExConfigManagerIl2Cpp() = default;
};
