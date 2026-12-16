#pragma once

#include <QPointer>
#include <QStringList>

#include "GitHubMod.h"

// Shared installer for FlukeRogi's giant-screen Planet of Lana mods. A release zip is the Windows installer plus a
// payload folder. The payload is a BepInEx 6 IL2CPP install with the plugin inside it, and that is what gets copied
// next to the game executable. The two games differ in executable name, plugin folder, and config file.
class LanaScreenMod : public GitHubZipExtractorMod
{
public:
    Mod::Type type() const final { return Mod::Type::Installable; }

    bool gameSpecific() const final { return true; }
    Game::Engines compatibleEngines() const final { return Game::Engine::Unity; }
    bool targetsGame(const Game *game) const final;
    bool isInstalledForGame(const Game *game) const final;
    // Doorstop's winhttp.dll, from the BepInEx these releases ship
    QStringList proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const final;
    QStringList proxyDllsInGame(const Game *game) const final { return existingProxyDlls(game); }
    QString proxyLoader() const final { return "Doorstop"_L1; }
    QString installHoldReason(const Game *game) const final;
    QMap<int, Game::LaunchOption> acceptableInstallCandidates(const Game *game) const final;
    QVariantList softHints(const Game *game) const final;
    // The plugin's BepInEx config, which it writes the first time it runs
    QString configFileForGame(const Game *game) const final;

public slots:
    void uninstallMod(Game *game) override;

protected:
    explicit LanaScreenMod(QObject *parent = nullptr);
    ~LanaScreenMod() = default;

    // Steam app id. Empty when this mod is not tied to one.
    virtual QString steamAppId() const = 0;
    // GOG Galaxy product id. Empty when this release does not support GOG.
    virtual QString gogProductId() const { return {}; }
    // File name of the Windows executable, such as "Planet of Lana.exe".
    virtual QString executableName() const = 0;
    // BepInEx plugin folder, which is also the plugin DLL's name without ".dll".
    virtual QString pluginFolderName() const = 0;
    // File name of the plugin's config under BepInEx/config.
    virtual QString configFileName() const = 0;
    // Short name used in sentences, such as "Planet of Lana".
    virtual QString gameTitle() const = 0;
    // The first game's installer also writes two BepInEx.cfg settings. The sequel's installer does not.
    virtual bool tunesBepInExConfig() const { return false; }
    // Release asset prefix, including the hyphen: "LanaVR-" or "LanaVR2-".
    virtual QString assetPrefix() const = 0;
    virtual QString hintKey() const = 0;

    void installModImpl(Game *game, const Game::LaunchOption &exe) override;
    bool isThisFileTheActualModDownload(const QString &file) const final;

private:
    QString pluginDllRelative() const;
    QString pluginDirRelative() const;
    QString configRelative() const;
    QString gameDirFor(const Game *game) const;

    // What an install that copies in the background needs to finish
    struct PendingInstall
    {
        QPointer<Game> guard;
        int store = 0;
        QString settingsId;
        QString gameName;
        qint64 releaseId = 0;
        QString releaseName;
        QString installDir;
        // Kaon set the winhttp override for this install, so a failed copy takes it away again
        bool addedOverride = false;
    };

    // originals: the game's own files the copy replaced, which ReplacedFiles kept
    void finishInstall(const PendingInstall &install,
                       bool ok,
                       const QString &error,
                       const QStringList &installedFiles,
                       const QStringList &originals);
};
