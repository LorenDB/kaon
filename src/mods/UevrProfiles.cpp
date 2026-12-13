#include "UevrProfiles.h"

#include <algorithm>
#include <memory>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include "Archive.h"
#include "Game.h"
#include "UevrPlugins.h"

Q_LOGGING_CATEGORY(UevrProfilesLog, "uevr.profiles")

namespace
{
    // A zip entry with forward slashes. UEVR profiles are zipped on Windows, so entries may use backslashes.
    QString normalized(QString entry)
    {
        return entry.replace('\\'_L1, '/'_L1);
    }

    bool isConfigFile(const QString &entry)
    {
        return normalized(entry).endsWith("/config.txt"_L1, Qt::CaseInsensitive) ||
               normalized(entry).compare("config.txt"_L1, Qt::CaseInsensitive) == 0;
    }

    bool isDll(const QString &entry)
    {
        return normalized(entry).endsWith(".dll"_L1, Qt::CaseInsensitive);
    }

    bool isSafeRelativeEntry(const QString &raw)
    {
        const auto entry = normalized(raw);
        if (entry.isEmpty() || entry.startsWith('/'_L1))
            return false;
        if (entry.size() >= 2 && entry.at(1) == ':'_L1)
            return false;
        return !entry.split('/'_L1, Qt::SkipEmptyParts).contains(".."_L1);
    }

    bool allEntriesSafe(const QStringList &entries)
    {
        return std::all_of(entries.cbegin(), entries.cend(), isSafeRelativeEntry);
    }

    bool isInsideDir(const QString &dir, const QString &candidate)
    {
        const auto base = QDir::cleanPath(QDir{dir}.absolutePath());
        const auto clean = QDir::cleanPath(candidate);
        return clean.startsWith(base + '/'_L1);
    }

    // The folder the profile's files sit under, extracted from the zip's own listing: a single top-level
    // folder is stripped (UEVR only strips it when it matches the zip's name; anything else can only be
    // wrapping), a single nested zip is followed the way UEVR's import does, and anything else is flat.
    // Returns the prefix to drop, or -1 for "follow nestedZipName instead".
    struct Unpacked
    {
        QString stripPrefix;
        QString nestedZip;
    };

    Unpacked unpackedLayout(const QStringList &entries)
    {
        QSet<QString> tops;
        QString singleFile;
        int files = 0;
        for (const auto &raw : entries)
        {
            const auto entry = normalized(raw);
            if (entry.isEmpty() || entry.endsWith('/'_L1))
                continue;
            ++files;
            singleFile = entry;
            const auto slash = entry.indexOf('/'_L1);
            tops.insert(slash < 0 ? QString{} : entry.left(slash));
        }
        // A zip holding only another zip. UEVR's import follows one level in.
        if (files == 1 && singleFile.endsWith(".zip"_L1, Qt::CaseInsensitive))
            return {.nestedZip = singleFile};
        if (tops.size() != 1)
            return {};
        const auto top = *tops.cbegin();
        if (top.isEmpty())
            return {};
        return {.stripPrefix = top + '/'_L1};
    }

    // Moves a tree that was spelled with backslashes (a zip made on Windows, unpacked by a tool that keeps
    // them literally) to forward-slash paths, so uobjecthook\1_props.json lands in uobjecthook/.
    bool normalizeSeparators(const QString &root, const QString &baseRoot, QString *error)
    {
        // Depth-first, so a renamed directory is never walked into under its old name
        const auto entries = QDir{root}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const auto &name : entries)
        {
            const auto path = root + '/'_L1 + name;
            const QFileInfo info{path};
            if (info.isSymLink())
            {
                qCWarning(UevrProfilesLog) << "Refusing symlink in profile archive:" << path;
                if (error)
                    *error = "That profile ZIP has an unsafe link in it, so Kaon didn't unpack it."_L1;
                return false;
            }
            if (info.isDir() && !normalizeSeparators(path, baseRoot, error))
                return false;
            if (!name.contains('\\'_L1))
                continue;
            const auto target = QDir::cleanPath(root + '/'_L1 + normalized(name));
            if (!isSafeRelativeEntry(name) || !isInsideDir(baseRoot, target))
            {
                qCWarning(UevrProfilesLog) << "Refusing unsafe path in profile archive:" << name;
                if (error)
                    *error = "That profile ZIP has an unsafe path in it, so Kaon didn't unpack it."_L1;
                return false;
            }
            if (!QDir{}.mkpath(QFileInfo{target}.absolutePath()) || !QFile::rename(path, target))
            {
                qCWarning(UevrProfilesLog) << "Could not normalize" << path;
                if (error)
                    *error = "Kaon couldn't unpack that profile."_L1;
                return false;
            }
        }
        return true;
    }

    // Copies a file over one that may already be there. QFile::copy won't overwrite, and the old file may be
    // the profile being replaced. The previous bytes stay in .kaon-bak until the whole import commits.
    bool copyOver(const QString &from, const QString &to, QStringList *created, QStringList *backups, QString *error)
    {
        const auto staging = to + ".kaon-new"_L1;
        QFile::remove(staging);
        if (!QFile::copy(from, staging))
        {
            qCWarning(UevrProfilesLog) << "Could not copy" << from << "to" << to;
            *error = "Kaon couldn't write this game's Proton prefix."_L1;
            QFile::remove(staging);
            return false;
        }
        const auto backup = to + ".kaon-bak"_L1;
        const bool existed = QFileInfo::exists(to);
        if (existed)
        {
            QFile::remove(backup);
            if (!QFile::rename(to, backup))
            {
                QFile::remove(staging);
                qCWarning(UevrProfilesLog) << "Could not replace" << to;
                *error = "Kaon couldn't replace the profile in this game's prefix. Quit the game and try again."_L1;
                return false;
            }
        }
        if (!QFile::rename(staging, to))
        {
            QFile::remove(staging);
            if (existed)
                QFile::rename(backup, to);
            qCWarning(UevrProfilesLog) << "Could not copy" << from << "to" << to;
            *error = "Kaon couldn't write this game's Proton prefix."_L1;
            return false;
        }
        if (existed)
            *backups << to;
        else
            *created << to;
        return true;
    }

    bool copyTree(const QString &from, const QString &to, QStringList *created, QStringList *backups, QString *error)
    {
        if (!QDir{}.mkpath(to))
        {
            *error = "Kaon couldn't write this game's Proton prefix."_L1;
            return false;
        }
        const auto entries = QDir{from}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const auto &name : entries)
        {
            const auto source = from + '/'_L1 + name;
            const auto target = to + '/'_L1 + name;
            const QFileInfo sourceInfo{source};
            if (sourceInfo.isSymLink())
            {
                qCWarning(UevrProfilesLog) << "Refusing symlink during profile copy:" << source;
                *error = "That profile ZIP has an unsafe link in it, so Kaon didn't install it."_L1;
                return false;
            }
            if (sourceInfo.isDir())
            {
                if (!copyTree(source, target, created, backups, error))
                    return false;
            }
            else if (!copyOver(source, target, created, backups, error))
                return false;
        }
        return true;
    }

    void undoProfileImport(const QStringList &created, const QStringList &backups)
    {
        for (const auto &file : created)
            QFile::remove(file);
        for (const auto &file : backups)
        {
            const auto backup = file + ".kaon-bak"_L1;
            if (!QFile::exists(backup))
                continue;
            QFile::remove(file);
            QFile::rename(backup, file);
        }
    }

    void commitProfileImport(const QStringList &backups)
    {
        for (const auto &file : backups)
            QFile::remove(file + ".kaon-bak"_L1);
    }

    // Which variant's settings a game's profile folders hold now. Kept by game rather than by folder, because UEVR
    // makes the folder on first launch, after Kaon has already looked.
    QString configOwnerKey(const Game *game)
    {
        return "uevrConfigOwner/"_L1 + game->settingsId();
    }

    // Where the settings of variants that aren't running are kept for one profile folder: outside the prefix, so they
    // never end up in a profile someone exports and shares
    QString asideDir(const QString &profileDir)
    {
        const auto key = QCryptographicHash::hash(QDir::cleanPath(profileDir).toUtf8(), QCryptographicHash::Sha1);
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/uevr-configs/"_L1 +
               QString::fromLatin1(key.toHex().left(16));
    }

    // config.txt in a profile folder, spelled however the folder spells it
    QString configIn(const QString &profileDir)
    {
        for (const auto &entry : QDir{profileDir}.entryList(QDir::Files))
            if (entry.compare("config.txt"_L1, Qt::CaseInsensitive) == 0)
                return profileDir + '/'_L1 + entry;
        return profileDir + "/config.txt"_L1;
    }

    bool replaceWithCopy(const QString &from, const QString &to)
    {
        QFile source{from};
        QSaveFile target{to};
        if (!source.open(QIODevice::ReadOnly) || !QDir{}.mkpath(QFileInfo{to}.absolutePath()) ||
            !target.open(QIODevice::WriteOnly))
            return false;
        const auto bytes = source.readAll();
        return target.write(bytes) == bytes.size() && target.commit();
    }

    // Settings one variant wrote that another can't read. Only AFW has rendering method 3 (Alternate Frame Warping).
    // A custom build may be any fork, so it is trusted with whatever is there.
    void dropUnreadableSettings(const QString &config, const QString &variant)
    {
        if (variant == "uevr-afw"_L1 || variant == "uevr-custom"_L1)
            return;
        QFile file{config};
        if (!file.open(QIODevice::ReadOnly))
            return;
        const auto text = QString::fromUtf8(file.readAll());
        file.close();

        static const QRegularExpression method{R"(^\s*VR_RenderingMethod\s*=\s*(\d+)\s*$)"_L1};
        QStringList kept;
        bool dropped = false;
        for (const auto &line : text.split('\n'_L1))
        {
            const auto match = method.match(line.endsWith('\r'_L1) ? line.chopped(1) : line);
            if (match.hasMatch() && match.captured(1).toInt() > 2)
            {
                dropped = true;
                continue;
            }
            kept << line;
        }
        if (!dropped)
            return;
        QSaveFile out{config};
        const auto bytes = kept.join('\n'_L1).toUtf8();
        if (out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit())
            qCInfo(UevrProfilesLog) << "Dropped AFW's rendering method from" << config << "for" << variant;
    }

    // The profile folder holding a config.txt, which is the profile in use. Empty when there is none.
    QString installedProfileDir(const Game *game)
    {
        for (const auto &dir : UevrProfiles::profileDirsForGame(game, false))
            for (const auto &entry : QDir{dir}.entryList(QDir::Files))
                if (entry.compare("config.txt"_L1, Qt::CaseInsensitive) == 0)
                    return dir;
        return {};
    }

    // A profile's files, relative to its folder, picked the way UEVR's own export picks them: plugins/ and sdkdump/
    // stay out at any depth. So do the copies an import keeps while it runs, and links.
    QStringList profileFiles(const QString &dir)
    {
        QStringList files;
        const auto walk = [&dir, &files](const auto &self, const QString &relative) -> void {
            const QDir here{relative.isEmpty() ? dir : dir + '/'_L1 + relative};
            for (const auto &info :
                 here.entryInfoList(QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name))
            {
                if (info.isSymLink())
                    continue;
                const auto name = info.fileName();
                const auto path = relative.isEmpty() ? name : relative + '/'_L1 + name;
                if (info.isDir())
                {
                    if (name.compare("plugins"_L1, Qt::CaseInsensitive) != 0 &&
                        name.compare("sdkdump"_L1, Qt::CaseInsensitive) != 0)
                        self(self, path);
                }
                else if (!name.endsWith(".kaon-bak"_L1) && !name.endsWith(".kaon-new"_L1))
                    files << path;
            }
        };
        walk(walk, QString{});
        return files;
    }

    // How many replaced profiles Kaon keeps for each game
    constexpr qsizetype keptBackups = 10;

    // Outside the prefix, so a backup outlives the prefix and never ends up in an exported profile. One folder per
    // game, named so a person can find it: "Stray (1332010)".
    QString backupDirFor(const Game *game)
    {
        static const QRegularExpression unsafe{R"([^A-Za-z0-9 ._()+-])"_L1};
        auto name = game->name() + " ("_L1 + game->settingsId() + ')'_L1;
        name.replace(unsafe, "_"_L1);
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/uevr-profile-backups/"_L1 + name;
    }

    // Saves the profile in use as a zip before something replaces it. True when it was saved or there was nothing to
    // save; false, with error in words meant for the user, when the copy couldn't be made.
    bool backUpProfile(const Game *game, QString *error)
    {
        const auto dir = installedProfileDir(game);
        if (dir.isEmpty())
            return true;
        const auto files = profileFiles(dir);
        if (files.isEmpty())
            return true;

        const auto folder = backupDirFor(game);
        const auto refused = "Kaon couldn't save a copy of the profile that's there now, so it left it alone."_L1;
        if (!QDir{}.mkpath(folder))
        {
            qCWarning(UevrProfilesLog) << "Could not create" << folder;
            *error = refused;
            return false;
        }
        // Named like the profile folder, the way UEVR names an export, so it imports again as it is
        const auto stem =
            folder + '/'_L1 + QDir{dir}.dirName() + '-'_L1 + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"_L1);
        auto target = stem + ".zip"_L1;
        for (int i = 2; QFileInfo::exists(target); ++i)
            target = stem + '-'_L1 + QString::number(i) + ".zip"_L1;
        QString zipError;
        if (!Archive::writeZip(target, dir, files, &zipError))
        {
            qCWarning(UevrProfilesLog) << "Could not back up" << dir << zipError;
            *error = refused;
            return false;
        }
        qCInfo(UevrProfilesLog) << "Saved the profile in" << dir << "to" << target;

        const auto saved = QDir{folder}.entryInfoList({"*.zip"_L1}, QDir::Files, QDir::Time);
        for (auto i = keptBackups; i < saved.size(); ++i)
            QFile::remove(saved.at(i).absoluteFilePath());
        return true;
    }
} // namespace

QStringList UevrProfiles::profileDirsForGame(const Game *game, bool create, QString *error)
{
    if (!game)
    {
        if (error)
            *error = "This game has no Wine prefix."_L1;
        return {};
    }
    const auto stems = UevrPlugins::exeStems(game);
    if (stems.isEmpty())
    {
        if (error)
            *error = "%1 has no Windows executable for a UEVR profile to attach to."_L1.arg(game->name());
        return {};
    }

    QString roaming = UevrPlugins::roamingDir(game, create, error);
    if (roaming.isEmpty())
        return {};

    QStringList dirs;
    for (const auto &stem : std::as_const(stems))
    {
        const auto dir = roaming + "/UnrealVRMod/"_L1 + stem;
        if (create)
        {
            if (!QDir{}.mkpath(dir))
            {
                qCWarning(UevrProfilesLog) << "Could not create" << dir;
                if (error)
                    *error = "Kaon couldn't write this game's Proton prefix."_L1;
                return {};
            }
        }
        else if (!QFileInfo{dir}.isDir())
            continue;
        dirs << QDir::cleanPath(dir);
    }
    return dirs;
}

QString UevrProfiles::installedProfileName(const Game *game)
{
    const auto dir = installedProfileDir(game);
    return dir.isEmpty() ? QString{} : QDir{dir}.dirName();
}

QString UevrProfiles::configFile(const Game *game)
{
    const auto dir = installedProfileDir(game);
    return dir.isEmpty() ? QString{} : configIn(dir);
}

QString UevrProfiles::exportProfile(const Game *game, const QString &destination)
{
    const auto dir = installedProfileDir(game);
    if (dir.isEmpty())
        return "This game has no UEVR profile to export yet."_L1;
    if (destination.isEmpty())
        return "Pick where to save the profile."_L1;
    auto target = QFileInfo{destination}.absoluteFilePath();
    if (!target.endsWith(".zip"_L1, Qt::CaseInsensitive))
        target += ".zip"_L1;
    // Saved inside the profile, it would end up in the next export
    if (isInsideDir(dir, target))
        return "Save the profile somewhere outside the game's own profile folder."_L1;

    const auto files = profileFiles(dir);
    QString error;
    if (!Archive::writeZip(target, dir, files, &error))
        return error;
    qCInfo(UevrProfilesLog) << "Exported" << files.size() << "profile files from" << dir << "to" << target;
    return {};
}

QString UevrProfiles::backupFolder(const Game *game)
{
    if (!game)
        return {};
    const auto folder = backupDirFor(game);
    return QDir{folder}.entryList({"*.zip"_L1}, QDir::Files).isEmpty() ? QString{} : folder;
}

bool UevrProfiles::zipContainsDll(const QString &localPath)
{
    if (localPath.isEmpty() || !QFileInfo{localPath}.isFile())
        return false;

    // Follow the same nested-zip depth as importProfile() so a DLL hidden inside a wrapped zip
    // cannot bypass the native-code confirmation prompt.
    std::unique_ptr<QTemporaryDir> scratch;
    QString archive = QFileInfo{localPath}.absoluteFilePath();
    QString root;
    QString error;
    for (int level = 0; level < 3; ++level)
    {
        QStringList entries;
        if (!Archive::list(archive, &entries, &error) || !allEntriesSafe(entries))
            return false;
        if (std::any_of(entries.cbegin(), entries.cend(), isDll))
            return true;

        const auto layout = unpackedLayout(entries);
        if (layout.nestedZip.isEmpty() || !isSafeRelativeEntry(layout.nestedZip))
            return false;

        if (!scratch)
        {
            scratch = std::make_unique<QTemporaryDir>();
            if (!scratch->isValid())
                return false;
            root = scratch->path();
        }
        if (!Archive::extract(archive, root, &error) || !normalizeSeparators(root, root, &error))
            return false;

        const auto nextArchive = QDir::cleanPath(root + '/'_L1 + layout.nestedZip);
        const QFileInfo nextInfo{nextArchive};
        if (!isInsideDir(root, nextArchive) || nextInfo.isSymLink() || !nextInfo.isFile())
            return false;
        archive = nextArchive;
        root = QDir::cleanPath(root + "/nested"_L1);
    }
    return false;
}

QString UevrProfiles::importProfile(Game *game, const QUrl &source, const QString &variant)
{
    const auto local = source.isLocalFile() ? source.toLocalFile() : source.toString();
    const QFileInfo picked{local};
    if (local.isEmpty() || !picked.isFile())
        return "Kaon couldn't read that file."_L1;
    if (picked.suffix().compare("zip"_L1, Qt::CaseInsensitive) != 0)
        return "Pick a UEVR profile ZIP. \"%1\" isn't one."_L1.arg(picked.fileName());

    QString error;
    const auto dirs = profileDirsForGame(game, true, &error);
    if (dirs.isEmpty())
        return error.isEmpty() ? "Kaon couldn't find a UEVR profile folder in this game's prefix."_L1 : error;

    QTemporaryDir scratch;
    if (!scratch.isValid())
        return "Kaon couldn't unpack that profile."_L1;

    // A profile may wrap one zip in another, the way UEVR's own import handles it. Follow at most two.
    QString archive = picked.absoluteFilePath();
    QString root = scratch.path();
    bool settled = false;
    for (int level = 0; level < 3; ++level)
    {
        QStringList entries;
        if (!Archive::list(archive, &entries, &error))
        {
            qCWarning(UevrProfilesLog) << "Could not list" << archive << error;
            return "Kaon couldn't read %1 as a zip file."_L1.arg(picked.fileName());
        }
        if (!allEntriesSafe(entries))
        {
            qCWarning(UevrProfilesLog) << "Refusing profile archive with unsafe entry paths:" << archive;
            return "That profile ZIP has an unsafe path in it, so Kaon didn't unpack it."_L1;
        }
        const auto layout = unpackedLayout(entries);
        if (!std::any_of(entries.cbegin(), entries.cend(), [](const QString &entry) { return isConfigFile(entry); }) &&
            layout.nestedZip.isEmpty())
            return "That ZIP has no config.txt in it, so Kaon can't use it as a UEVR profile."_L1;

        if (!Archive::extract(archive, root, &error))
        {
            qCWarning(UevrProfilesLog) << "Could not unpack" << archive << error;
            return "Kaon couldn't unpack that profile."_L1;
        }
        if (!normalizeSeparators(root, root, &error))
            return error;

        if (layout.nestedZip.isEmpty())
        {
            if (!layout.stripPrefix.isEmpty())
            {
                const auto stripped = QDir::cleanPath(root + '/'_L1 + layout.stripPrefix);
                if (!isSafeRelativeEntry(layout.stripPrefix) || !isInsideDir(root, stripped) ||
                    QFileInfo{stripped}.isSymLink() || !QFileInfo{stripped}.isDir())
                    return "That profile ZIP has an unsafe path in it, so Kaon didn't unpack it."_L1;
                root = stripped;
            }
            settled = true;
            break;
        }
        const auto nextArchive = QDir::cleanPath(root + '/'_L1 + layout.nestedZip);
        if (!isSafeRelativeEntry(layout.nestedZip) || !isInsideDir(root, nextArchive) || QFileInfo{nextArchive}.isSymLink())
            return "That profile ZIP has an unsafe path in it, so Kaon didn't unpack it."_L1;
        archive = nextArchive;
        root = QDir::cleanPath(root + "/nested"_L1);
        if (!QFileInfo{archive}.isFile())
            return "That ZIP has no config.txt in it, so Kaon can't use it as a UEVR profile."_L1;
    }
    if (!settled)
        return "That ZIP has no config.txt in it, so Kaon can't use it as a UEVR profile."_L1;

    // The profile this replaces may be one someone tuned by hand
    if (!backUpProfile(game, &error))
        return error;

    // Snapshot existing profile files (excluding plugins/ and sdkdump/) so stale files from an older
    // profile are removed after the new profile copies in cleanly.
    QStringList previousFiles;
    QStringList previousDirs;
    for (const auto &dir : dirs)
    {
        const auto topEntries = QDir{dir}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const auto &name : topEntries)
        {
            if (name.compare("plugins"_L1, Qt::CaseInsensitive) == 0 ||
                name.compare("sdkdump"_L1, Qt::CaseInsensitive) == 0 || name.endsWith(".kaon-bak"_L1))
                continue;
            const auto path = QDir::cleanPath(dir + '/'_L1 + name);
            if (QFileInfo{path}.isDir())
            {
                previousDirs << path;
                QDirIterator it{path,
                                QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                                QDirIterator::Subdirectories};
                while (it.hasNext())
                {
                    const auto child = QDir::cleanPath(it.next());
                    if (child.endsWith(".kaon-bak"_L1))
                        continue;
                    if (QFileInfo{child}.isDir())
                        previousDirs << child;
                    else
                        previousFiles << child;
                }
            }
            else
            {
                previousFiles << path;
            }
        }
    }

    QStringList created;
    QStringList backups;
    for (const auto &dir : dirs)
    {
        if (!copyTree(root, dir, &created, &backups, &error))
        {
            undoProfileImport(created, backups);
            return error;
        }
    }
    commitProfileImport(backups);

    QSet<QString> kept;
    for (const auto &file : std::as_const(created))
        kept.insert(QDir::cleanPath(file));
    for (const auto &file : std::as_const(backups))
        kept.insert(QDir::cleanPath(file));
    for (const auto &oldFile : std::as_const(previousFiles))
        if (!kept.contains(oldFile))
            QFile::remove(oldFile);
    std::sort(previousDirs.begin(), previousDirs.end(), [](const auto &l, const auto &r) {
        return l.count('/'_L1) > r.count('/'_L1);
    });
    for (const auto &oldDir : std::as_const(previousDirs))
        if (QDir d{oldDir}; d.exists() && d.isEmpty())
            d.rmdir(oldDir);

    // Every UEVR build starts from the profile now, not from settings put aside before it came
    forgetOtherConfigs(game, variant);
    qCInfo(UevrProfilesLog) << "Imported UEVR profile" << picked.fileName() << "for" << (game ? game->name() : QString{});
    return {};
}

QString UevrProfiles::removeProfile(Game *game)
{
    if (QString error; !backUpProfile(game, &error))
        return error;
    // Settings put aside for another build would otherwise come back the next time that one starts. Forgotten first,
    // while the folders they are filed under are still there to name them.
    forgetOtherConfigs(game);
    bool removedAny = false;
    for (const auto &dir : profileDirsForGame(game, false))
    {
        for (const auto &name : QDir{dir}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        {
            // The profile shares its folder with installed plugins and engine dumps; those stay
            if (name.compare("plugins"_L1, Qt::CaseInsensitive) == 0 || name.compare("sdkdump"_L1, Qt::CaseInsensitive) == 0)
                continue;
            const auto path = dir + '/'_L1 + name;
            const bool gone = QFileInfo{path}.isDir() ? QDir{path}.removeRecursively() : QFile::remove(path);
            if (!gone)
            {
                qCWarning(UevrProfilesLog) << "Could not remove" << path;
                return "Kaon couldn't remove that profile. Quit the game and try again."_L1;
            }
            removedAny = true;
        }
        if (QDir{dir}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty())
            QDir{}.rmdir(dir);
    }
    return removedAny ? QString{} : "Kaon couldn't find a profile to remove."_L1;
}

QString UevrProfiles::manageHoldReason(const Game *game)
{
    if (!game)
        return {};
    if (!game->hasValidWine())
        return game->store() == Game::Store::Custom ?
                   "Set this game's Wine prefix before importing a profile."_L1 :
                   "Launch the game once so it has a Proton prefix for Kaon to import a profile into."_L1;
    if (UevrPlugins::exeStems(game).isEmpty())
        return "UEVR profiles attach to a game's Windows build, and this game doesn't ship one Kaon can find."_L1;
    return {};
}

void UevrProfiles::switchConfigTo(const Game *game, const QString &variant)
{
    if (!game || variant.isEmpty())
        return;
    QSettings settings;
    const auto owner = settings.value(configOwnerKey(game)).toString();
    if (owner == variant)
        return;

    for (const auto &dir : profileDirsForGame(game, false))
    {
        const auto config = configIn(dir);
        const auto aside = asideDir(dir);
        // Settings Kaon never saw a variant write are nobody's to put aside
        if (!owner.isEmpty() && QFileInfo::exists(config) && !replaceWithCopy(config, aside + '/'_L1 + owner + ".txt"_L1))
        {
            qCWarning(UevrProfilesLog) << "Could not put" << config << "aside for" << owner << "; leaving it in place";
            continue;
        }

        const auto own = aside + '/'_L1 + variant + ".txt"_L1;
        if (QFileInfo::exists(own))
        {
            if (replaceWithCopy(own, config))
                qCInfo(UevrProfilesLog) << "Brought back" << variant << "settings in" << dir;
            else
                qCWarning(UevrProfilesLog) << "Could not bring back" << variant << "settings in" << dir;
        }
        else if (QFileInfo::exists(config))
            dropUnreadableSettings(config, variant);
    }
    settings.setValue(configOwnerKey(game), variant);
}

void UevrProfiles::forgetOtherConfigs(const Game *game, const QString &variant)
{
    if (!game)
        return;
    for (const auto &dir : profileDirsForGame(game, false))
        QDir{asideDir(dir)}.removeRecursively();
    QSettings settings;
    if (variant.isEmpty())
        settings.remove(configOwnerKey(game));
    else
        settings.setValue(configOwnerKey(game), variant);
}
