#pragma once

#include <QAbstractListModel>
#include <QObject>
#include <QQmlEngine>
#include <QSortFilterProxyModel>

#include <functional>

#include "Game.h"
#include "Mod.h"

// What UEVR and its forks share about their lists of releases. GitHub's list only reaches back so far: nightlies drop off
// its end, and forks delete old releases. A build that is downloaded stays on the version menu after that, so it can
// still be picked and deleted, from a note Kaon keeps in its folder.
namespace UevrReleases
{
    // Notes what the list says about release in its download folder, dir, unless that note is there already
    void remember(const ModRelease *release, const QString &dir);
    // Builds downloaded into numbered folders under base that listed lacks, read back from those notes. complete says
    // whether the folder for an id holds a whole download.
    QList<ModRelease *> unlisted(const QString &base,
                                 const QList<ModRelease *> &listed,
                                 const std::function<bool(qint64 id)> &complete,
                                 QObject *parent);
    // Those of releases that can still be used: downloaded, or with something to download. A build deleted after GitHub
    // stopped listing it is neither, and nothing brings it back.
    QList<ModRelease *> usable(const QList<ModRelease *> &releases);
    // After mod's list was rebuilt, the release the player picked is current again. A list without it (one that hasn't
    // arrived yet, or one cut short) keeps previous, the id that was current before the rebuild, as the stand-in if it
    // is still listed, and makes fallback current otherwise. The pick stays saved for when it is back.
    void restorePicked(Mod *mod, qint64 previous, qint64 fallback);
    // After an unlisted build was deleted: it can't be downloaded again, so rebuild leaves it off the list. When it was
    // current, what takes its place is saved.
    void dropDeleted(Mod *mod, const ModRelease *release, const std::function<void()> &rebuild);
} // namespace UevrReleases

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
    void importProfile(Game *game, const QUrl &source, bool trustDlls) override;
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
