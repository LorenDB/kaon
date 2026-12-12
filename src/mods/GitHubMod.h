#pragma once

#include <QByteArray>

#include "Mod.h"

class GitHubMod : public Mod
{
    Q_OBJECT

public:
    void refreshReleases() final;
    // The config file from the release installed for this game, read from the cached zip. Empty, with error set, when
    // that copy isn't on disk.
    virtual QByteArray readShippedConfig(const Game *game, QString *error);

public slots:
    void downloadRelease(ModRelease *release) final;
    void deleteRelease(ModRelease *release) final;

protected:
    explicit GitHubMod(QObject *parent = nullptr);
    ~GitHubMod() = default;

    enum class Paths
    {
        ReleaseBasePath,
        CachedReleasesJSON,
    };
    QString path(const Paths p) const;
    QString pathForRelease(ModRelease *release, const ModRelease::Asset &asset) const;
    // Path of the editable config inside a release zip, such as "vrperfkit.yml". Empty when this mod has none.
    virtual QString shippedConfigMember() const { return {}; }

    virtual QUrl githubUrl() const = 0;
    virtual bool isThisFileTheActualModDownload(const QString &file) const = 0;
    virtual ModRelease::Asset chooseAssetToInstall(const Game *game, const Game::LaunchOption &exe) const;
    // False for mods whose prereleases must never be offered, not even behind the version menu's switch
    virtual bool offersPrereleases() const { return true; }
    // Names the saved copy of the release list. Mods that read the same repository share one copy, and a second ask
    // reuses it instead of calling GitHub again.
    virtual QString releaseListName() const { return settingsGroup(); }

    virtual void fetchReleases(int maxAgeSeconds);
    void parseReleaseInfoJson();

private:
    virtual QList<ModRelease *> releases() const final { return m_releases; }

    bool showsPrereleases() const;

    QList<ModRelease *> m_releases;
};

class GitHubZipExtractorMod : public GitHubMod
{
    Q_OBJECT

public:
    bool hasRepairOption() const override { return false; }

protected:
    explicit GitHubZipExtractorMod(QObject *parent = nullptr);
    ~GitHubZipExtractorMod() = default;

    virtual QString modInstallDirForGame(const Game *game, const Game::LaunchOption &executable) const;
    // Unpacks the current release into the game and remembers which files that put there, for uninstalling. The
    // unpacking happens off the UI thread, with the mod busy for the game meanwhile. then runs once the files are in
    // place, with the game (a rescan while it unpacked replaces the one passed in); a failure is reported instead. A mod
    // with more to do afterwards does it in then, and ends by calling Mod::installModImpl().
    void unpackInto(Game *game, const Game::LaunchOption &exe, std::function<void(Game *)> then);

public slots:
    void uninstallMod(Game *game) override;

protected:
    void installModImpl(Game *game, const Game::LaunchOption &exe) override;
};
