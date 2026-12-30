#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QSet>
#include <QTemporaryDir>

#include <memory>

#include "Mod.h"

// Keeps what an install replaces in a game folder, so a failed install can put the folder back the way it was and an
// uninstall can bring back the game's own files. Before a file is written, the game's copy goes to Kaon's backup folder
// for good, and a copy a mod put there goes to a scratch folder until the install is over. Safe on a worker thread.
class ReplacedFiles
{
public:
    // root is backupRoot(). modFiles holds the Mod::recordKey()s of files a mod put in the game, this one or another:
    // those are never the game's own.
    ReplacedFiles(QString root, QSet<QString> modFiles);

    // Call before writing path, or before a folder (ending in '/') is made. False, with error set in words meant for the
    // user, when what is there couldn't be saved: then nothing may be written, and rollback() undoes what came before.
    bool save(const QString &path, QString *error);
    // Removes every file and folder written since save() was first called, and puts back what was there
    void rollback();
    // The game's files saved for good, which uninstalling puts back. Record them under originalsKey.
    QStringList originals() const;

    // Kaon's folder for the game files mods replaced. Each copy keeps its full path below it.
    static QString backupRoot();
    // Where the game's copy of path is kept
    static QString backupPath(const QString &root, const QString &path);
    // Puts the game's copy of path back in its place. False when it couldn't; the copy stays where it is then. True when
    // there was no copy to put back.
    static bool restore(const QString &root, const QString &path);

private:
    struct Saved
    {
        QString path;
        QString copy;
        // The copy is the game's file, saved this time
        bool freshOriginal = false;
        // Uninstalling puts back the game's copy, which may be from an earlier install
        bool original = false;
    };

    QString m_root;
    QSet<QString> m_modFiles;
    QSet<QString> m_seen;
    QStringList m_created;
    QStringList m_createdDirs;
    QList<Saved> m_saved;
    std::unique_ptr<QTemporaryDir> m_scratch;
};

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
    virtual QString pathForRelease(ModRelease *release, const ModRelease::Asset &asset) const;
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
    // Whether the saved list is another copy than parseReleaseInfoJson() last read. Mods that share a list see a copy
    // another one saved this way, even when their own request comes back unchanged.
    bool listChangedSinceParse() const;

    QList<ModRelease *> m_releases;
    QDateTime m_parsedListTime;
    qint64 m_parsedListSize = -1;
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
    // Unpacks the current release into the game and remembers which files that put there, for uninstalling. Game files
    // it replaces are saved first, and a failure puts the folder back as it was. The unpacking happens off the UI
    // thread, with the mod busy for the game meanwhile. then runs once the files are in place, with the game (a rescan
    // while it unpacked replaces the one passed in); a failure is reported instead. A mod with more to do afterwards
    // does it in then, and ends by calling Mod::installModImpl(), which records the release unpacked.
    void unpackInto(Game *game, const Game::LaunchOption &exe, std::function<void(Game *)> then);

    // Per-game record of the game's own files this mod replaced, whose copies ReplacedFiles keeps
    static constexpr auto originalsKey = "backedUpOriginals"_L1;
    // Mod::recordKey()s of what mods put in this game, which an install must not take for the game's own files: this
    // mod's files and saved originals, and the files other installed mods record
    QSet<QString> modFilesInGame(const Game *game) const;
    // Uninstalling: puts back the game's own copies of originals. Where another mod still needs the file (needed, from
    // filesOtherModsRecorded()), the file stays and that mod takes over the copy. Returns what couldn't be put back.
    QStringList restoreOriginals(const Game *game, const QStringList &originals, const QHash<QString, Mod *> &needed) const;

public slots:
    void uninstallMod(Game *game) override;

protected:
    void installModImpl(Game *game, const Game::LaunchOption &exe) override;
};
