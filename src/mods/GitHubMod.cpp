#include "GitHubMod.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLoggingCategory>
#include <QPointer>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>

#include "Aptabase.h"
#include "Archive.h"
#include "Background.h"
#include "DownloadManager.h"
#include "GamesFilterModel.h"
#include "GitHub.h"
#include "ModsFilterModel.h"

Q_LOGGING_CATEGORY(ReplacedFilesLog, "replaced-files")

namespace
{
    // Puts from in place of to. A game on another drive than Kaon's data needs a copy.
    bool moveOver(const QString &from, const QString &to)
    {
        if (const QFileInfo info{to}; (info.exists() || info.isSymLink()) && !QFile::remove(to))
            return false;
        if (!QDir{}.mkpath(QFileInfo{to}.absolutePath()))
            return false;
        return QFile::rename(from, to) || (QFile::copy(from, to) && QFile::remove(from));
    }

    // Where a member of a zip lands in dir, or nothing for a name that would point outside it. Folders end in '/'.
    QString memberPath(const QString &dir, const QString &rawName)
    {
        auto name = rawName;
        name.replace('\\'_L1, '/'_L1);
        if (name.isEmpty() || name.startsWith('/'_L1) || name.split('/'_L1).contains(".."_L1))
            return {};
        return dir + '/' + name;
    }
} // namespace

ReplacedFiles::ReplacedFiles(QString root, QSet<QString> modFiles)
    : m_root{std::move(root)},
      m_modFiles{std::move(modFiles)}
{}

QString ReplacedFiles::backupRoot()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/game-file-backups"_L1;
}

QString ReplacedFiles::backupPath(const QString &root, const QString &path)
{
    return root + QDir::cleanPath(QFileInfo{path}.absoluteFilePath());
}

bool ReplacedFiles::save(const QString &path, QString *error)
{
    const bool folder = path.endsWith('/'_L1);
    const auto clean = QDir::cleanPath(QFileInfo{path}.absoluteFilePath());
    if (m_seen.contains(clean))
        return true;
    m_seen.insert(clean);

    // Folders this install makes go again on a rollback
    for (auto dir = folder ? clean : QFileInfo{clean}.absolutePath();
         !QFileInfo::exists(dir) && !m_createdDirs.contains(dir);
         dir = QFileInfo{dir}.absolutePath())
        m_createdDirs << dir;
    if (folder)
        return true;

    const QFileInfo info{clean};
    if (!info.exists() && !info.isSymLink())
    {
        m_created << clean;
        return true;
    }
    // Unpacking a file over a folder fails by itself, and the folder stays
    if (info.isDir())
        return true;

    Saved saved{clean, {}, false, !m_modFiles.contains(Mod::recordKey(clean))};
    if (saved.original)
    {
        // A copy already there is from an install whose record is gone. It holds the game's file, which is older than
        // anything since.
        saved.copy = backupPath(m_root, clean);
        saved.freshOriginal = !QFileInfo::exists(saved.copy);
    }
    if (!saved.freshOriginal)
    {
        if (!m_scratch)
            m_scratch = std::make_unique<QTemporaryDir>(m_root + "-unpacking-XXXXXX"_L1);
        if (!m_scratch->isValid())
        {
            *error = "Kaon couldn't make a folder for the files it replaces while it installs."_L1;
            return false;
        }
        saved.copy = m_scratch->path() + clean;
    }
    if (!QDir{}.mkpath(QFileInfo{saved.copy}.absolutePath()) || !QFile::copy(clean, saved.copy))
    {
        qCWarning(ReplacedFilesLog) << "Could not save" << clean << "as" << saved.copy;
        *error = "Kaon couldn't save a copy of %1 before replacing it, so it left the game as it was."_L1.arg(
            QFileInfo{clean}.fileName());
        return false;
    }
    m_saved << saved;
    return true;
}

void ReplacedFiles::rollback()
{
    for (const auto &path : std::as_const(m_created))
        QFile::remove(path);
    for (const auto &saved : std::as_const(m_saved))
    {
        if (moveOver(saved.copy, saved.path))
            continue;
        qCWarning(ReplacedFilesLog) << "Could not put back" << saved.path << "- its copy is" << saved.copy;
        if (!saved.freshOriginal && m_scratch)
            m_scratch->setAutoRemove(false);
    }
    // Deepest first, and only once they're empty
    std::sort(m_createdDirs.begin(), m_createdDirs.end(), [](const auto &l, const auto &r) {
        return l.count('/'_L1) > r.count('/'_L1);
    });
    for (const auto &dir : std::as_const(m_createdDirs))
        QDir{}.rmdir(dir);

    m_created.clear();
    m_createdDirs.clear();
    m_saved.clear();
    m_seen.clear();
}

QStringList ReplacedFiles::originals() const
{
    QStringList paths;
    for (const auto &saved : m_saved)
        if (saved.original)
            paths << saved.path;
    return paths;
}

bool ReplacedFiles::restore(const QString &root, const QString &path)
{
    const auto backup = backupPath(root, path);
    if (!QFileInfo::exists(backup))
    {
        qCWarning(ReplacedFilesLog) << "No saved copy of" << path << "to put back";
        return true;
    }
    if (!moveOver(backup, QDir::cleanPath(QFileInfo{path}.absoluteFilePath())))
    {
        qCWarning(ReplacedFilesLog) << "Could not put back" << path << "from" << backup;
        return false;
    }
    // The folders the copy was in go once they're empty
    auto dir = QFileInfo{backup}.absolutePath();
    while (dir.startsWith(root + '/'_L1) && QDir{}.rmdir(dir))
        dir = QFileInfo{dir}.absolutePath();
    return true;
}

void GitHubMod::downloadRelease(ModRelease *release)
{
    // QML can still hold a release a refresh of the list deleted
    if (!release)
        return;
    Aptabase::instance()->track("download-"_L1 + settingsGroup(), {{"version"_L1, release->name()}});

    if (release->assets().isEmpty())
        return;

    const auto releaseId = release->id();
    for (const auto &asset : release->assets())
    {
        if (asset.url.isEmpty())
            continue;

        DownloadManager::FileDownload download;
        download.request = QNetworkRequest{asset.url};
        download.prettyName = releaseTitle(release);
        download.file = pathForRelease(release, asset);
        download.algorithm = asset.hashAlgorithm();
        download.process = [asset](const QString &, qint64 size, const QByteArray &hash) {
            return asset.checkDownload(size, hash);
        };
        download.success = [this, releaseId] {
            // A release refresh may have replaced the ModRelease this download started with.
            const auto release = releaseFromId(releaseId);
            if (!release)
                return;
            // A release can be several files (BepInEx has one per platform). It isn't downloaded until all of them
            // are, or an install waiting on it starts without the file it needs.
            const auto assets = release->assets();
            if (std::all_of(assets.cbegin(), assets.cend(), [this, release](const auto &a) {
                    return QFileInfo::exists(pathForRelease(release, a));
                }))
                release->setDownloaded(true);
        };
        download.rejected = [this](const QString &why) { failDownload(why); };
        download.failure = [this](QNetworkReply::NetworkError error, const QString &errorMessage) {
            if (error != QNetworkReply::OperationCanceledError)
                qCWarning(logger()).noquote() << "Download" << displayName() << "failed:" << errorMessage;
        };
        DownloadManager::instance()->downloadFile(std::move(download));
    }
}

void GitHubMod::deleteRelease(ModRelease *release)
{
    // A confirmation dialog can outlive the release it asked about, when a refresh of the list deleted it
    if (!release || !release->downloaded())
        return;

    const auto base = QDir::cleanPath(path(Paths::ReleaseBasePath));
    for (const auto &asset : release->assets())
    {
        const auto file = pathForRelease(release, asset);
        QFile{file}.remove();
        // Mods that keep each release in a subfolder of ReleaseBasePath (e.g. Uni2VR) leave an empty folder behind
        const auto dir = QDir::cleanPath(QFileInfo{file}.absolutePath());
        if (dir.startsWith(base + '/'))
            QDir{}.rmdir(dir);
    }
    release->setDownloaded(false);
}

QString GitHubMod::path(const Paths p) const
{
    switch (p)
    {
    case Paths::ReleaseBasePath:
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + '/' + settingsGroup();
    case Paths::CachedReleasesJSON:
        return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
               "/%1_releases.json"_L1.arg(releaseListName());
    default:
        return {};
    }
}

QString GitHubMod::pathForRelease(ModRelease *release, const ModRelease::Asset &asset) const
{
    // OptiScaler ships .7z; most other mods ship .zip. Keep the published extension so Archive picks the right tool.
    auto ext = QFileInfo{asset.name}.suffix().toLower();
    if (ext.isEmpty())
        ext = "zip"_L1;
    return path(Paths::ReleaseBasePath) +
           "/%1_%2_%3.%4"_L1.arg(settingsGroup(), QString::number(release->id()), QString::number(asset.id), ext);
}

QByteArray GitHubMod::readShippedConfig(const Game *game, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return QByteArray{};
    };
    const auto memberSuffix = shippedConfigMember();
    if (!game || memberSuffix.isEmpty())
        return fail("Kaon can't read the original settings for this mod."_L1);

    const auto release = releaseInstalledForGame(game);
    if (!release)
        return fail("Kaon doesn't know which version of %1 is installed."_L1.arg(displayName()));

    bool want64 = false;
    bool want32 = false;
    bool wantWindows = false;
    bool wantLinux = false;
    const auto candidates = acceptableInstallCandidates(game);
    for (auto it = candidates.cbegin(); it != candidates.cend(); ++it)
    {
        if (it->arch == Game::Architecture::x64)
            want64 = true;
        if (it->arch == Game::Architecture::x86)
            want32 = true;
        if (it->platform == Game::Platform::Windows)
            wantWindows = true;
        if (it->platform == Game::Platform::Linux)
            wantLinux = true;
    }

    struct Hit
    {
        ModRelease::Asset asset;
        QString member;
        int score = 0;
    };
    QList<Hit> hits;
    auto sawZip = false;
    for (const auto &asset : release->assets())
    {
        const auto archive = pathForRelease(release, asset);
        if (!QFileInfo::exists(archive))
            continue;
        sawZip = true;
        QString listError;
        QStringList names;
        if (!Archive::list(archive, &names, &listError))
            continue;
        QString member;
        for (const auto &name : names)
        {
            const auto normalized = QString{name}.replace('\\'_L1, '/'_L1);
            if (normalized == memberSuffix || normalized.endsWith('/'_L1 + memberSuffix))
            {
                member = name;
                break;
            }
        }
        if (member.isEmpty())
            continue;

        const auto win =
            asset.name.contains("win"_L1, Qt::CaseInsensitive) || asset.name.startsWith("BepInEx_x"_L1, Qt::CaseInsensitive);
        const auto linuxName =
            asset.name.contains("linux"_L1, Qt::CaseInsensitive) || asset.name.contains("unix"_L1, Qt::CaseInsensitive);
        auto score = 0;
        if (wantWindows && win)
            score += 4;
        if (wantLinux && linuxName)
            score += 4;
        if (want64 && asset.name.contains("x64"_L1, Qt::CaseInsensitive))
            score += 2;
        if (want32 && asset.name.contains("x86"_L1, Qt::CaseInsensitive) &&
            !asset.name.contains("x64"_L1, Qt::CaseInsensitive))
            score += 2;
        hits << Hit{asset, member, score};
    }
    if (hits.isEmpty())
    {
        return fail(sawZip ? "The downloaded %1 doesn't contain its settings file."_L1.arg(displayName()) :
                             "Download this version of %1 again before resetting its settings."_L1.arg(displayName()));
    }

    const auto best = std::max_element(
        hits.cbegin(), hits.cend(), [](const Hit &left, const Hit &right) { return left.score < right.score; });
    QTemporaryDir dir;
    if (!dir.isValid())
        return fail("Couldn't create a temporary folder for the original settings."_L1);
    QString extractError;
    if (!Archive::extract(pathForRelease(release, best->asset), dir.path(), {best->member}, &extractError))
        return fail(extractError);

    const auto normalized = QString{best->member}.replace('\\'_L1, '/'_L1);
    QFile file{dir.filePath(normalized)};
    if (!file.exists())
        file.setFileName(dir.filePath(best->member));
    if (!file.open(QIODevice::ReadOnly))
        return fail("Couldn't read the original settings in the download."_L1);
    return file.readAll();
}

ModRelease::Asset GitHubMod::chooseAssetToInstall(const Game *game, const Game::LaunchOption &exe) const
{
    return currentRelease()->assets().constFirst();
}

GitHubMod::GitHubMod(QObject *parent)
    : Mod{parent}
{
    // Execute downloads on the first event tick to give time for the download
    // manager to initialize
    QTimer::singleShot(0, this, [this] {
        // This gets executed here so we can actually call the virtual settingsGroup(). I love C++! /s
        QDir{QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)}.mkdir(settingsGroup());

        // What was saved last time is there at once. GitHub is asked when that copy is old enough to be worth a request.
        parseReleaseInfoJson();
        fetchReleases(GitHub::releaseListMaxAgeSeconds);
    });
}

void GitHubMod::refreshReleases()
{
    fetchReleases(0);
}

void GitHubMod::fetchReleases(int maxAgeSeconds)
{
    QNetworkRequest req{githubUrl()};
    req.setRawHeader("X-GitHub-Api-Version"_ba, "2022-11-28"_ba);

    DownloadManager::instance()->refreshCached(
        req,
        "%1 release information"_L1.arg(displayName()),
        path(Paths::CachedReleasesJSON),
        [this](bool changed) {
            // A mod that shares the list may have saved a newer copy, and then this request came back unchanged
            if (changed || m_releases.isEmpty() || listChangedSinceParse())
                parseReleaseInfoJson();
            if (!changed)
                return;
            // The UUVR builds share one list. A refresh of one is news to the others.
            for (const auto mod : ModsFilterModel::allMods())
            {
                const auto other = qobject_cast<GitHubMod *>(mod);
                if (other && other != this && other->path(Paths::CachedReleasesJSON) == path(Paths::CachedReleasesJSON) &&
                    other->listChangedSinceParse())
                    other->parseReleaseInfoJson();
            }
        },
        [this](const QString &errorMessage) { qCInfo(logger()) << "Error while fetching releases:" << errorMessage; },
        maxAgeSeconds);
}

bool GitHubMod::listChangedSinceParse() const
{
    const QFileInfo info{path(Paths::CachedReleasesJSON)};
    return info.exists() && (info.lastModified() != m_parsedListTime || info.size() != m_parsedListSize);
}

void GitHubMod::parseReleaseInfoJson()
{
    // Taken before reading, so a copy saved in between still counts as new
    const QFileInfo list{path(Paths::CachedReleasesJSON)};
    const auto listTime = list.lastModified();
    const auto listSize = list.exists() ? list.size() : -1;
    const auto releases = GitHub::readCachedList(path(Paths::CachedReleasesJSON));
    if (!releases.isArray())
        return;
    m_parsedListTime = listTime;
    m_parsedListSize = listSize;
    const qint64 currentId = currentRelease() ? currentRelease()->id() : m_lastCurrentReleaseId;

    QList<ModRelease *> parsed;
    for (const auto &release : releases.array())
    {
        if (release["draft"_L1].toBool())
            continue;
        const bool prerelease = release["prerelease"_L1].toBool();
        if (prerelease && !offersPrereleases())
            continue;

        auto name = release["name"_L1].toString();
        if (name.isEmpty())
            name = release["tag_name"_L1].toString();
        const qint64 id = release["id"_L1].toInteger();
        const auto timestamp = QDateTime::fromString(release["published_at"_L1].toString(), Qt::ISODate);

        QList<ModRelease::Asset> assets;
        for (const auto &asset : release["assets"_L1].toArray())
        {
            if (isThisFileTheActualModDownload(asset["name"_L1].toString()))
            {
                assets.push_back({
                    .id = asset["id"_L1].toInteger(),
                    .name = asset["name"_L1].toString(),
                    .url = {asset["browser_download_url"_L1].toString()},
                    .timestamp = QDateTime::fromString(asset["updated_at"_L1].toString(), Qt::ISODate),
                    .size = asset["size"_L1].toInteger(),
                    .digest = asset["digest"_L1].toString(),
                });
            }
        }

        // Skip releases with nothing Kaon can install (e.g. source-only tags). An empty release must never become
        // the current release: chooseAssetToInstall() would dereference an empty asset list.
        if (assets.isEmpty())
            continue;

        auto m = new ModRelease{id, name, timestamp, false, prerelease, false, assets, this};
        m->setDownloaded(std::all_of(m->assets().cbegin(), m->assets().cend(), [this, m](const auto &a) {
            return QFileInfo::exists(pathForRelease(m, a));
        }));
        parsed.push_back(m);
    }

    // Keep the old list when there is nothing to replace it with, so the current release never points at a deleted one
    if (parsed.isEmpty())
        return;

    beginResetModel();
    for (const auto release : std::as_const(m_releases))
        release->deleteLater();
    m_releases = parsed;
    endResetModel();

    // The saved pick stays current, unless it's gone or the version menu now hides it. Then the newest release the menu
    // shows stands in without being saved, so the pick comes back once it's listed (or shown) again. A mod with no saved
    // release starts out on the newest one and keeps it.
    const qint64 saved = QSettings{}.value(settingsGroup() + "/currentRelease"_L1, 0).toLongLong();
    const qint64 wanted = saved != 0 ? saved : currentId;
    const auto kept = releaseFromId(wanted);
    if (kept && (!kept->prerelease() || showsPrereleases()))
    {
        setCurrentRelease(wanted);
        return;
    }
    const auto newest = newestOfferedRelease();
    setCurrentRelease(newest ? newest->id() : m_releases.constFirst()->id(), wanted == 0);
}

bool GitHubMod::showsPrereleases() const
{
    // The version menu's switch, which ModReleaseFilter saves
    QSettings settings;
    settings.beginGroup(settingsGroup());
    return settings.value("showPrereleases"_L1, false).toBool();
}

GitHubZipExtractorMod::GitHubZipExtractorMod(QObject *parent)
    : GitHubMod{parent}
{}

QString GitHubZipExtractorMod::modInstallDirForGame(const Game *game, const Game::LaunchOption &executable) const
{
    const auto retval = executable.executable.sliced(0, executable.executable.lastIndexOf('/'));
    if (retval.isEmpty() || !QFileInfo::exists(executable.executable))
        return game->installDir();
    return retval;
}

QSet<QString> GitHubZipExtractorMod::modFilesInGame(const Game *game) const
{
    QSet<QString> files;
    if (!game)
        return files;
    const auto others = filesOtherModsRecorded(game);
    for (auto it = others.cbegin(); it != others.cend(); ++it)
        files.insert(it.key());

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    const auto mine = settings.value("installedFiles"_L1).toStringList() + settings.value(originalsKey).toStringList();
    for (const auto &path : mine)
        if (!path.isEmpty())
            files.insert(recordKey(path));
    return files;
}

QStringList GitHubZipExtractorMod::restoreOriginals(const Game *game,
                                                    const QStringList &originals,
                                                    const QHash<QString, Mod *> &needed) const
{
    const auto root = ReplacedFiles::backupRoot();
    QStringList left;
    for (const auto &path : originals)
    {
        if (path.isEmpty())
            continue;
        if (const auto other = needed.value(recordKey(path)))
        {
            // Putting the game's file back would take the file from under the other mod. It comes back when that mod goes.
            if (qobject_cast<GitHubZipExtractorMod *>(other))
            {
                QSettings settings;
                settings.beginGroup(other->settingsGroup());
                settings.beginGroup(game->settingsId());
                auto theirs = settings.value(originalsKey).toStringList();
                if (!theirs.contains(path))
                    theirs << path;
                settings.setValue(originalsKey, theirs);
            }
            else
            {
                qCWarning(logger()) << "Leaving the game's copy of" << path << "in" << ReplacedFiles::backupPath(root, path)
                                    << "while" << other->displayName() << "uses the file";
            }
            continue;
        }
        if (!ReplacedFiles::restore(root, path))
            left << path;
    }
    return left;
}

void GitHubZipExtractorMod::uninstallMod(Game *game)
{
    if (!game)
        return;

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    const auto toRemove = settings.value("installedFiles"_L1).toStringList();
    // Files another mod in the game still uses stay, e.g. the Doorstop and BepInEx core that the Lana mods ship too
    const auto needed = filesOtherModsRecorded(game);

    QStringList dirs;
    const auto gameDir = QDir::cleanPath(game->installDir());
    QString failed;
    Mod *keptFor = nullptr;

    for (const auto &file : toRemove)
    {
        if (file.isEmpty())
            continue;
        if (const auto other = needed.value(recordKey(file)))
        {
            keptFor = other;
            continue;
        }
        if (file.endsWith('/'))
        {
            const auto clean = QDir::cleanPath(file);
            if (!clean.isEmpty() && !dirs.contains(clean))
                dirs << clean;
            continue;
        }
        if (QFileInfo::exists(file) && !QFile{file}.remove())
        {
            if (failed.isEmpty())
                failed = file;
            continue;
        }
        if (gameDir.isEmpty())
            continue;
        // Most zips don't list their folders. The ones this mod's files were in go too, once they are empty and
        // as long as they are inside the game.
        for (auto dir = QFileInfo{file}.absolutePath(); dir.startsWith(gameDir + '/') && !dirs.contains(dir);
             dir = QFileInfo{dir}.absolutePath())
            dirs << dir;
    }

    // The game's own files that the mod replaced come back
    const auto originals = settings.value(originalsKey).toStringList();
    const auto notRestored = restoreOriginals(game, originals, needed);

    std::sort(dirs.begin(), dirs.end(), [](const auto &l, const auto &r) { return l.count('/') > r.count('/'); });
    for (const auto &dir : std::as_const(dirs))
        if (QDir d{dir}; d.exists() && d.isEmpty() && !needed.contains(recordKey(dir)))
            d.removeRecursively();

    // A file still in use has to stay on the list. Forgetting it leaves the mod installed with nothing to remove. A
    // game file that couldn't come back stays on its list too, for the next try.
    if (!failed.isEmpty() || !notRestored.isEmpty())
    {
        QSet<QString> pending;
        for (const auto &path : notRestored)
            pending.insert(recordKey(path));
        // A game file that did come back is the game's again. Left on the list, the next try would delete it, with its
        // backup already gone.
        QSet<QString> restored;
        for (const auto &path : originals)
            if (const auto key = recordKey(path); !path.isEmpty() && !pending.contains(key) && !needed.contains(key))
                restored.insert(key);
        QStringList still;
        for (const auto &file : toRemove)
        {
            if (file.isEmpty())
                continue;
            const auto key = recordKey(file);
            if (file.endsWith('/'))
            {
                if (QDir{file}.exists())
                    still << file;
            }
            else if (pending.contains(key) || (QFileInfo::exists(file) && !restored.contains(key)))
                still << file;
        }
        settings.setValue("installedFiles"_L1, still);
        if (notRestored.isEmpty())
            settings.remove(originalsKey);
        else
            settings.setValue(originalsKey, notRestored);
        if (!failed.isEmpty())
            failUninstall("Couldn't remove %1. Quit the game and try again."_L1.arg(QFileInfo{failed}.fileName()));
        else
            failUninstall("Couldn't put back the game's own %1. Kaon kept a copy of it in %2."_L1.arg(
                QFileInfo{notRestored.constFirst()}.fileName(),
                QFileInfo{ReplacedFiles::backupPath(ReplacedFiles::backupRoot(), notRestored.constFirst())}.absolutePath()));
        return;
    }

    settings.remove("installedFiles"_L1);
    settings.remove(originalsKey);
    Mod::uninstallMod(game);

    // What another mod shares with this one can keep it working. The Lana mods ship BepInEx, for one.
    if (keptFor && isInstalledForGame(game))
    {
        failUninstall("%1 still uses the files it shares with %2, so they stay until %1 is removed too."_L1.arg(
            keptFor->displayName(), displayName()));
    }
}

namespace
{
    struct Unpacked
    {
        bool ok = false;
        QString error;
        QStringList names;
        // The game's own files the unpack replaced, now kept by ReplacedFiles
        QStringList originals;
    };
} // namespace

void GitHubZipExtractorMod::unpackInto(Game *game, const Game::LaunchOption &exe, std::function<void(Game *)> then)
{
    const auto release = currentRelease();
    if (!release || release->assets().isEmpty())
    {
        fail("%1 has no version to install yet."_L1.arg(displayName()));
        return;
    }
    const auto asset = chooseAssetToInstall(game, exe);
    if (asset.id == -1)
    {
        fail("This version of %1 has no download that fits %2."_L1.arg(displayName(), game->name()));
        return;
    }
    const auto archive = pathForRelease(release, asset);
    if (!QFileInfo::exists(archive))
    {
        fail("Download %1 before installing it."_L1.arg(releaseTitle(release)));
        return;
    }
    if (isBusyForGame(game))
        return;

    const auto installDir = modInstallDirForGame(game, exe);
    const auto store = static_cast<int>(game->store());
    const auto settingsId = game->settingsId();
    // The player can pick another version while this unpacks. What gets recorded is the one unpacked.
    const auto releaseId = release->id();
    const auto modFiles = modFilesInGame(game);
    const auto backupRoot = ReplacedFiles::backupRoot();
    const QPointer<Game> guard{game};
    setBusyForGame(game, true);
    runInBackground(
        this,
        [archive, installDir, modFiles, backupRoot] {
            Unpacked result;
            if (!Archive::list(archive, &result.names, &result.error))
                return result;
            // Everything the unpack replaces is saved first. A failure halfway (a full disk, a damaged zip) then
            // leaves the folder as it was, without files nothing records.
            ReplacedFiles replaced{backupRoot, modFiles};
            for (const auto &name : std::as_const(result.names))
            {
                const auto path = memberPath(installDir, name);
                if (!path.isEmpty() && !replaced.save(path, &result.error))
                {
                    replaced.rollback();
                    return result;
                }
            }
            if (!Archive::extract(archive, installDir, &result.error))
            {
                replaced.rollback();
                return result;
            }
            result.ok = true;
            result.originals = replaced.originals();
            return result;
        },
        [this, guard, store, settingsId, archive, installDir, releaseId, then = std::move(then)](const Unpacked &result) {
            setBusyForGame(store, settingsId, false);
            if (!result.ok)
            {
                fail(result.error);
                return;
            }

            QSettings settings;
            settings.beginGroup(settingsGroup());
            settings.beginGroup(settingsId);
            // Files an older version put there are still this mod's to remove
            const auto before = settings.value("installedFiles"_L1).toStringList();
            QSet<QString> installed{before.cbegin(), before.cend()};
            for (const auto &rawName : std::as_const(result.names))
            {
                // Uninstalling deletes what is listed here. Nothing a zip says may point outside the folder it went into.
                const auto path = memberPath(installDir, rawName);
                if (path.isEmpty())
                {
                    qCWarning(logger()) << "Ignoring" << rawName << "in" << archive;
                    continue;
                }
                installed.insert(path);
            }
            installed.remove(QString{});
            settings.setValue("installedFiles"_L1, QStringList{installed.cbegin(), installed.cend()});
            if (!result.originals.isEmpty())
            {
                auto originals = settings.value(originalsKey).toStringList();
                for (const auto &path : result.originals)
                    if (!originals.contains(path))
                        originals << path;
                settings.setValue(originalsKey, originals);
            }

            if (auto *game = guard ? guard.data() : GamesFilterModel::instance()->gameByIdentity(store, settingsId))
            {
                m_finishingReleaseId = releaseId;
                then(game);
                m_finishingReleaseId = 0;
            }
        });
}

void GitHubZipExtractorMod::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    unpackInto(game, exe, [this, exe](Game *game) { Mod::installModImpl(game, exe); });
}
