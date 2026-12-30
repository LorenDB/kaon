#pragma once

#include <QQmlEngine>

#include "GitHubMod.h"

// Universal OpenXR VR injector for flat Unity games (Mono 4.3+ and 64-bit IL2CPP, D3D11 and D3D9). Runs alongside the
// game without copying files into the game folder.
class Uni2VR : public GitHubMod
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static Uni2VR *instance();
    static Uni2VR *create(QQmlEngine *, QJSEngine *);

    Mod::Type type() const final { return Mod::Type::Launchable; }
    QString displayName() const final { return "Uni2VR"_L1; }
    QString settingsGroup() const final { return "uni2vr"_L1; }
    QString description() const final { return "Injects OpenXR VR into Unity games, including 64-bit IL2CPP."_L1; }
    QString info() const final;
    QString homepage() const final { return "https://github.com/eiseneuter/uni2vr"_L1; }
    QVariantList softHints(const Game *game) const final;
    const QLoggingCategory &logger() const final;

    bool hasRepairOption() const final { return false; }
    Game::Engines compatibleEngines() const final { return Game::Engine::Unity; }
    Game::Platforms platforms() const final { return Game::Platform::Windows; }
    bool isInstalledForGame(const Game *game) const final;

    QMap<int, Game::LaunchOption> acceptableInstallCandidates(const Game *game) const final;
    bool fitsAnotherBuild(const Game *game) const final;
    QString unsupportedReason(const Game *game) const final;

protected:
    void launchModImpl(Game *game) final;

    QUrl githubUrl() const final { return {"https://api.github.com/repos/eiseneuter/uni2vr/releases?per_page=100"_L1}; }
    bool isThisFileTheActualModDownload(const QString &file) const final;
    QString pathForRelease(ModRelease *release, const ModRelease::Asset &asset) const final;

private:
    explicit Uni2VR(QObject *parent = nullptr);
    ~Uni2VR() = default;
};
