#pragma once

#include <QPointer>
#include <QQmlEngine>

#include "GitHubMod.h"

// Full 6DoF VR port for Cyberpunk 2077 (dariulone/cyberpunk-vr-port).
// Releases from 0.2.5 onward are self-contained: bin/x64/powrprof.dll proxies the system DLL and loads
// cyberpunkvrport/cyberpunkvrport.dll without RED4ext, CET, or other external frameworks.
class CyberpunkVR : public GitHubMod
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static CyberpunkVR *instance();
    static CyberpunkVR *create(QQmlEngine *, QJSEngine *);

    Mod::Type type() const final { return Mod::Type::Installable; }
    QString displayName() const final { return "Cyberpunk VR Port"_L1; }
    QString settingsGroup() const final { return "cyberpunkvr"_L1; }
    QString description() const final { return "Full 6DoF VR conversion for Cyberpunk 2077."_L1; }
    QString homepage() const final { return "https://github.com/dariulone/cyberpunk-vr-port"_L1; }
    QString info() const final;
    QString launchOptions() const final;
    const QLoggingCategory &logger() const final;

    bool hasRepairOption() const final { return false; }
    bool gameSpecific() const final { return true; }

    Game::Engines compatibleEngines() const final { return Game::Engine::UnknownEngine; }
    bool targetsGame(const Game *game) const final;
    bool isInstalledForGame(const Game *game) const final;
    // The port's own loader, bin/x64/powrprof.dll
    QStringList proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const final;
    QStringList proxyDllsInGame(const Game *game) const final { return existingProxyDlls(game); }
    QString installHoldReason(const Game *game) const final;
    QMap<int, Game::LaunchOption> acceptableInstallCandidates(const Game *game) const final;
    QVariantList softHints(const Game *game) const final;
    // cyberpunkvrport/config/vrport.ini, which the port writes the first time it runs
    QString configFileForGame(const Game *game) const final;

public slots:
    void uninstallMod(Game *game) override;

protected:
    void installModImpl(Game *game, const Game::LaunchOption &exe) override;
    QList<Game::LaunchOption> preferredInstallCandidates(const Game *game, const QList<Game::LaunchOption> &all) const final;

    QUrl githubUrl() const final
    {
        return {"https://api.github.com/repos/dariulone/cyberpunk-vr-port/releases?per_page=100"_L1};
    }
    bool isThisFileTheActualModDownload(const QString &file) const final;

private:
    explicit CyberpunkVR(QObject *parent = nullptr);
    ~CyberpunkVR() = default;

    void finishInstall(const QPointer<Game> &guard,
                       int store,
                       const QString &settingsId,
                       const QString &gameName,
                       qint64 releaseId,
                       const QString &releaseName,
                       bool ok,
                       const QString &error,
                       const QStringList &installedFiles,
                       const QStringList &backedUpFiles);
};
