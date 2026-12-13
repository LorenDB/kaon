#pragma once

#include <QAbstractListModel>
#include <QObject>
#include <QQmlEngine>
#include <QSortFilterProxyModel>

#include "Game.h"
#include "Mod.h"

class UEVR : public Mod
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static UEVR *instance();
    static UEVR *create(QQmlEngine *, QJSEngine *);

    Mod::Type type() const override { return Mod::Type::Launchable; }
    QString displayName() const final { return "UEVR"_L1; }
    QString settingsGroup() const final { return "uevr"_L1; }
    QString description() const final { return "Injects into most Unreal Engine 4 and 5 games."_L1; }
    QString homepage() const final { return "https://github.com/praydog/UEVR"_L1; }
    const QLoggingCategory &logger() const final;

    bool hasRepairOption() const override { return false; }
    bool conflictsWithBundledVrPlugins() const override { return true; }
    bool supportsPlugins() const override { return true; }
    bool supportsProfiles() const override { return true; }

    Game::Engines compatibleEngines() const override { return Game::Engine::Unreal; }
    virtual QList<Mod *> dependencies() const override;
    virtual bool isInstalledForGame(const Game *game) const override;
    // config.txt in the game's profile folder, once UEVR or a profile has written one
    QString configFileForGame(const Game *game) const final;

    enum class Paths
    {
        CurrentUEVR,
        CurrentUEVRInjector,
        UEVRBasePath,
        CachedReleasesJSON,
        CachedNightliesJSON,
    };
    QString path(const Paths path) const;

    void refreshReleases() override;

public slots:
    void downloadRelease(ModRelease *release) override;
    void deleteRelease(ModRelease *release) override;

    // Native plugins for one game: DLL names in its UnrealVRMod/<exe>/plugins folders and the shared
    // UEVR/plugins folder, installing a picked DLL into the game's folders, and taking one back out.
    // The install and remove functions return an error in words meant for the user, or empty on success.
    QStringList installedPlugins(Game *game) override;
    QString installPlugin(Game *game, const QUrl &source) override;
    QString removePlugin(Game *game, const QString &fileName) override;
    QString pluginHoldReason(Game *game) override;

    // Per-game settings profiles: a picked profile zip is copied into this game's UEVR folders.
    // The import and remove functions return an error in words meant for the user, or empty on success.
    QString profileName(Game *game) override;
    bool profileHasDll(const QUrl &source) override;
    QString importProfile(Game *game, const QUrl &source) override;
    QString removeProfile(Game *game) override;
    QString profileHoldReason(Game *game) override;

protected:
    void launchModImpl(Game *game) override;
    void autoLaunchImpl(Game *game) override;

private:
    explicit UEVR(QObject *parent = nullptr);
    ~UEVR() = default;

    virtual QList<ModRelease *> releases() const override { return m_releases; }

    void fetchReleases(int maxAgeSeconds);
    void parseReleaseInfoJson();

    QList<ModRelease *> m_releases;
};
