#include "UevrProfiles.h"

#include <algorithm>
#include <cstdio>
#include <memory>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLoggingCategory>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include "Archive.h"
#include "Background.h"
#include "Game.h"
#include "GamesFilterModel.h"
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

    // What macOS and Windows leave in a folder they zip: __MACOSX/ and ._ files from the Finder, .DS_Store, Thumbs.db.
    // None of it is part of a profile.
    bool isJunkName(const QString &name)
    {
        return name.compare("__MACOSX"_L1, Qt::CaseInsensitive) == 0 ||
               name.compare(".DS_Store"_L1, Qt::CaseInsensitive) == 0 ||
               name.compare("Thumbs.db"_L1, Qt::CaseInsensitive) == 0 || name.startsWith("._"_L1);
    }

    bool isJunk(const QString &entry)
    {
        const auto parts = normalized(entry).split('/'_L1, Qt::SkipEmptyParts);
        return std::any_of(parts.cbegin(), parts.cend(), isJunkName);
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

    // Where the profile is in a zip, from the zip's own listing. The profile is the shallowest folder holding a
    // config.txt, however many folders wrap it: that file has to end up at the top of the game's profile folder.
    // Anything outside that folder is left out, and so is what zipping on a Mac or on Windows adds.
    struct Unpacked
    {
        // That folder, relative to the zip's root and ending in '/'. Empty when it is the root.
        QString profileRoot;
        // Set instead when the zip holds nothing but another zip, which UEVR's import follows one level in
        QString nestedZip;
        // Set instead when there is no profile to take from the zip, in words meant for the user
        QString error;
    };

    // stems are the game's executables, shipping first. With several profiles side by side (one for each build of the
    // game), the one named after an executable is the one to take.
    Unpacked unpackedLayout(const QStringList &entries, const QStringList &stems = {})
    {
        QStringList files;
        QStringList roots;
        for (const auto &raw : entries)
        {
            const auto entry = normalized(raw);
            if (entry.isEmpty() || entry.endsWith('/'_L1) || isJunk(entry))
                continue;
            files << entry;
            if (isConfigFile(entry))
                roots << entry.left(entry.lastIndexOf('/'_L1) + 1);
        }
        if (files.size() == 1 && files.constFirst().endsWith(".zip"_L1, Qt::CaseInsensitive))
            return {.nestedZip = files.constFirst()};
        if (roots.isEmpty())
            return {.error = "That ZIP has no config.txt in it, so Kaon can't use it as a UEVR profile."_L1};

        // A profile may keep old copies of its settings in a folder of its own
        const auto depth = [](const QString &root) { return root.count('/'_L1); };
        const auto shallowest = depth(*std::min_element(
            roots.cbegin(), roots.cend(), [&depth](const auto &l, const auto &r) { return depth(l) < depth(r); }));
        QStringList candidates;
        for (const auto &root : std::as_const(roots))
            if (depth(root) == shallowest && !candidates.contains(root))
                candidates << root;
        if (candidates.size() == 1)
            return {.profileRoot = candidates.constFirst()};

        QStringList names;
        for (const auto &candidate : std::as_const(candidates))
            names << candidate.chopped(1).section('/'_L1, -1);
        for (const auto &stem : stems)
            for (qsizetype i = 0; i < names.size(); ++i)
                if (names.at(i).compare(stem, Qt::CaseInsensitive) == 0)
                    return {.profileRoot = candidates.at(i)};
        return {.error = "That ZIP holds more than one profile (%1), and none is named after this game's executable, so "
                         "Kaon didn't import it."_L1.arg(names.join(", "_L1))};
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

    // Something is at path, even if it is a link to nothing
    bool entryExists(const QString &path)
    {
        const QFileInfo info{path};
        return info.exists() || info.isSymLink();
    }

    // Renames the entry itself, a link included. QFile::rename() looks through links, and copies what it can't rename.
    bool renameEntry(const QString &from, const QString &to)
    {
        return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
    }

    // Removes path and the folders inside it, as long as nothing else is in them
    void removeEmptyTree(const QString &path)
    {
        for (const auto &info : QDir{path}.entryInfoList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot))
            if (!info.isSymLink())
                removeEmptyTree(info.filePath());
        QDir{}.rmdir(path);
    }

    // Moves what is at path, a link as the link itself, to path.kaon-bak until the whole import commits
    bool moveAside(const QString &path, QStringList *backups, QString *error)
    {
        const auto backup = path + ".kaon-bak"_L1;
        QFile::remove(backup);
        if (!renameEntry(path, backup))
        {
            qCWarning(UevrProfilesLog) << "Could not replace" << path;
            *error = "Kaon couldn't replace the profile in this game's prefix. Quit the game and try again."_L1;
            return false;
        }
        *backups << path;
        return true;
    }

    // Copies a file over one that may already be there. QFile::copy won't overwrite, and the old file may be
    // the profile being replaced. The previous bytes stay in .kaon-bak until the whole import commits. A link there is
    // replaced the same way, never written through.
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
        const bool existed = entryExists(to);
        if (existed && !moveAside(to, backups, error))
        {
            QFile::remove(staging);
            return false;
        }
        // On failure, undoProfileImport() brings back what was moved aside
        if (!renameEntry(staging, to))
        {
            QFile::remove(staging);
            qCWarning(UevrProfilesLog) << "Could not copy" << from << "to" << to;
            *error = "Kaon couldn't write this game's Proton prefix."_L1;
            return false;
        }
        if (!existed)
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
            if (isJunkName(name))
                continue;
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
                // A link where the profile has a folder is replaced like a file. Copying through it would change the
                // folder it leads to, which may be anywhere.
                const QFileInfo targetInfo{target};
                if ((targetInfo.isSymLink() || (targetInfo.exists() && !targetInfo.isDir())) &&
                    !moveAside(target, backups, error))
                    return false;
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
        for (const auto &path : backups)
        {
            const auto backup = path + ".kaon-bak"_L1;
            if (!entryExists(backup))
                continue;
            // A folder made where a link was holds only files from created, which are gone now
            if (const QFileInfo now{path}; now.isDir() && !now.isSymLink())
                removeEmptyTree(path);
            else
                QFile::remove(path);
            renameEntry(backup, path);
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
    // stay out at any depth. So do the copies an import keeps while it runs, Kaon's note about the profile it
    // installed, and links.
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
                else if (!name.endsWith(".kaon-bak"_L1) && !name.endsWith(".kaon-new"_L1) &&
                         (!relative.isEmpty() || name != UevrProfiles::markerFile))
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

    // Tells folders holding the same profile apart from ones that don't
    QByteArray profileDigest(const QString &dir, const QStringList &files)
    {
        QCryptographicHash hash{QCryptographicHash::Sha256};
        for (const auto &relative : files)
        {
            QFile file{dir + '/'_L1 + relative};
            hash.addData(relative.toUtf8() + '\0' + QByteArray::number(file.size()) + '\0');
            if (file.open(QIODevice::ReadOnly))
                hash.addData(&file);
        }
        return hash.result();
    }

    // Keeps the newest few backups of the profile folder called name
    void pruneBackups(const QString &folder, const QString &name)
    {
        const QRegularExpression ours{'^'_L1 + QRegularExpression::escape(name) + R"(-\d{8}-\d{6}(-\d+)?\.zip$)"_L1};
        qsizetype seen = 0;
        for (const auto &zip : QDir{folder}.entryInfoList({"*.zip"_L1}, QDir::Files, QDir::Time))
            if (ours.match(zip.fileName()).hasMatch() && ++seen > keptBackups)
                QFile::remove(zip.absoluteFilePath());
    }

    // Saves the profile folders dirs as zips in folder (backupDirFor()) before something replaces what is in them. An
    // import or a removal changes every one of them, not only the one with the profile in use. True when they were saved
    // or there was nothing to save, with savedAny saying which; false, with error in words meant for the user, when a
    // copy couldn't be made. Only file work, so it may run on any thread.
    bool backUpProfile(const QString &folder, const QStringList &dirs, QString *error, bool *savedAny = nullptr)
    {
        const auto refused = "Kaon couldn't save a copy of the profile that's there now, so it left it alone."_L1;
        const auto stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"_L1);
        QSet<QByteArray> saved;
        if (savedAny)
            *savedAny = false;
        for (const auto &dir : dirs)
        {
            const auto files = profileFiles(dir);
            if (files.isEmpty())
                continue;
            // An import puts the same profile in each folder, and one copy of it is enough
            const auto digest = profileDigest(dir, files);
            if (saved.contains(digest))
                continue;

            if (!QDir{}.mkpath(folder))
            {
                qCWarning(UevrProfilesLog) << "Could not create" << folder;
                *error = refused;
                return false;
            }
            // Named like the profile folder, the way UEVR names an export, so it imports again as it is
            const auto name = QDir{dir}.dirName();
            const auto stem = folder + '/'_L1 + name + '-'_L1 + stamp;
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
            saved.insert(digest);
            if (savedAny)
                *savedAny = true;
            pruneBackups(folder, name);
        }
        return true;
    }

    // The profile folders imports are writing to, as folderKeys() spells them. Kept by folder rather than by game: two
    // library entries can share a prefix (Heroic and hand-added games often do), and so the same folders. Only touched
    // on the UI thread.
    QSet<QString> &importingFolders()
    {
        static QSet<QString> folders;
        return folders;
    }

    // When an import into each profile folder last finished, as folderKeys() spells them, counted up from 1. Only
    // touched on the UI thread.
    QHash<QString, quint64> &finishedImports()
    {
        static QHash<QString, quint64> finished;
        return finished;
    }

    // The profile folders a game's import writes to, one key each: the prefix with links resolved, and the executable's
    // stem folded the way Wine folds names. stems are UevrPlugins::exeStems(game).
    QStringList folderKeys(const Game *game, const QStringList &stems)
    {
        const auto prefix = game ? game->winePrefix() : QString{};
        if (prefix.isEmpty())
            return {};
        auto root = QFileInfo{prefix}.canonicalFilePath();
        if (root.isEmpty())
            root = QDir::cleanPath(prefix);
        QStringList keys;
        for (const auto &stem : stems)
            keys << root + '/'_L1 + stem.toCaseFolded();
        return keys;
    }

    // The first half of an import, on a worker thread: the zip unpacked into a scratch folder, and the profile found in
    // it. Nothing in the game's prefix changes yet.
    struct Staged
    {
        // The profile's folder in the scratch folder, with config.txt at its top. Empty unless a profile was found.
        QString root;
        // Why there is nothing to import, in words meant for the user
        QString error;
        // The zip holds a DLL and nobody has said to trust it yet, so nothing was unpacked
        bool needsTrust = false;
    };

    // stems are the game's executables, shipping first; scratch is an empty folder to unpack into
    Staged stageProfile(const QString &local, const QStringList &stems, bool trustDlls, const QString &scratch)
    {
        const QFileInfo picked{local};
        if (local.isEmpty() || !picked.isFile())
            return {.error = "Kaon couldn't read that file."_L1};
        if (picked.suffix().compare("zip"_L1, Qt::CaseInsensitive) != 0)
            return {.error = "Pick a UEVR profile ZIP. \"%1\" isn't one."_L1.arg(picked.fileName())};

        // A profile may wrap one zip in another, the way UEVR's own import handles it. Follow at most two. Each zip
        // unpacks into a folder of its own, so nothing from the one around it can end up in the profile.
        QString error;
        QString archive = picked.absoluteFilePath();
        bool hasDll = false;
        for (int level = 0; level < 3; ++level)
        {
            auto root = scratch + '/'_L1 + QString::number(level);
            QStringList entries;
            if (!Archive::list(archive, &entries, &error))
            {
                qCWarning(UevrProfilesLog) << "Could not list" << archive << error;
                return {.error = "Kaon couldn't read %1 as a zip file."_L1.arg(picked.fileName())};
            }
            if (!allEntriesSafe(entries))
            {
                qCWarning(UevrProfilesLog) << "Refusing profile archive with unsafe entry paths:" << archive;
                return {.error = "That profile ZIP has an unsafe path in it, so Kaon didn't unpack it."_L1};
            }
            // A DLL counts wherever it is, in the profile or beside it, and in a zip wrapped in this one
            hasDll = hasDll || std::any_of(entries.cbegin(), entries.cend(), isDll);
            const auto layout = unpackedLayout(entries, stems);
            if (!layout.error.isEmpty())
                return {.error = layout.error};
            // Asked once the zip has turned out to hold a profile, and before the profile itself is unpacked
            if (layout.nestedZip.isEmpty() && hasDll && !trustDlls)
                return {.needsTrust = true};

            if (!Archive::extract(archive, root, &error))
            {
                qCWarning(UevrProfilesLog) << "Could not unpack" << archive << error;
                return {.error = "Kaon couldn't unpack that profile."_L1};
            }
            if (!normalizeSeparators(root, root, &error))
                return {.error = error};

            if (layout.nestedZip.isEmpty())
            {
                if (!layout.profileRoot.isEmpty())
                {
                    const auto profileRoot = QDir::cleanPath(root + '/'_L1 + layout.profileRoot);
                    if (!isSafeRelativeEntry(layout.profileRoot) || !isInsideDir(root, profileRoot) ||
                        QFileInfo{profileRoot}.isSymLink() || !QFileInfo{profileRoot}.isDir())
                        return {.error = "That profile ZIP has an unsafe path in it, so Kaon didn't unpack it."_L1};
                    root = profileRoot;
                }
                // UEVR reads config.txt at the top of the profile folder. Anywhere else, the files would land beside the
                // profile that is there now, and taking out what the import didn't bring would then delete that profile.
                if (!QFileInfo{configIn(root)}.isFile())
                {
                    qCWarning(UevrProfilesLog) << "No config.txt at the top of" << root << "from" << archive;
                    return {.error = "Kaon couldn't find the config.txt UEVR needs at the top of that profile, so it "
                                     "didn't import it. The game's profile is as it was."_L1};
                }
                return {.root = root};
            }
            const auto nextArchive = QDir::cleanPath(root + '/'_L1 + layout.nestedZip);
            if (!isSafeRelativeEntry(layout.nestedZip) || !isInsideDir(root, nextArchive) ||
                QFileInfo{nextArchive}.isSymLink())
                return {.error = "That profile ZIP has an unsafe path in it, so Kaon didn't unpack it."_L1};
            archive = nextArchive;
            if (!QFileInfo{archive}.isFile())
                return {.error = "That ZIP has no config.txt in it, so Kaon can't use it as a UEVR profile."_L1};
        }
        return {.error = "That ZIP has no config.txt in it, so Kaon can't use it as a UEVR profile."_L1};
    }

    // The second half, on a worker thread: the profile staged at root copied into each of dirs, the game's profile
    // folders, which exist by now. What was there goes to backups (backupDirFor()) first.
    UevrProfiles::ImportResult installStaged(const QString &root, const QStringList &dirs, const QString &backups)
    {
        UevrProfiles::ImportResult result;
        // The profile this replaces may be one someone tuned by hand
        if (!backUpProfile(backups, dirs, &result.error, &result.replaced))
        {
            result.replaced = false;
            return result;
        }

        // Snapshot existing profile files (excluding plugins/ and sdkdump/) so stale files from an older
        // profile are removed after the new profile copies in cleanly. A link is one entry, never walked into: what it
        // leads to isn't the profile's to delete.
        QStringList previousFiles;
        QStringList previousDirs;
        for (const auto &dir : dirs)
        {
            const auto topEntries =
                QDir{dir}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
            for (const auto &name : topEntries)
            {
                if (name.compare("plugins"_L1, Qt::CaseInsensitive) == 0 ||
                    name.compare("sdkdump"_L1, Qt::CaseInsensitive) == 0 || name.endsWith(".kaon-bak"_L1))
                    continue;
                const auto path = QDir::cleanPath(dir + '/'_L1 + name);
                if (const QFileInfo info{path}; info.isDir() && !info.isSymLink())
                {
                    previousDirs << path;
                    // Without FollowSymlinks, a linked folder is listed and not entered
                    QDirIterator it{path,
                                    QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                                    QDirIterator::Subdirectories};
                    while (it.hasNext())
                    {
                        const auto child = QDir::cleanPath(it.next());
                        if (child.endsWith(".kaon-bak"_L1))
                            continue;
                        if (const auto childInfo = it.fileInfo(); childInfo.isDir() && !childInfo.isSymLink())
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
        QStringList backedUp;
        for (const auto &dir : dirs)
        {
            if (!copyTree(root, dir, &created, &backedUp, &result.error))
            {
                undoProfileImport(created, backedUp);
                // The backup zip stays, but nothing it holds was replaced
                result.replaced = false;
                return result;
            }
        }
        commitProfileImport(backedUp);

        QSet<QString> kept;
        for (const auto &file : std::as_const(created))
            kept.insert(QDir::cleanPath(file));
        for (const auto &file : std::as_const(backedUp))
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
        return result;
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
    // The folder may be half one profile and half the next
    if (isImporting(game))
        return manageHoldReason(game);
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

void UevrProfiles::importProfile(QObject *context,
                                 Game *game,
                                 const QUrl &source,
                                 const QString &variant,
                                 bool trustDlls,
                                 std::function<void(Game *game, const ImportResult &result)> done)
{
    if (!game)
    {
        done(nullptr, {.error = "Kaon couldn't find that game."_L1});
        return;
    }
    // Another import for this game included
    if (const auto hold = manageHoldReason(game); !hold.isEmpty())
    {
        done(game, {.error = hold});
        return;
    }
    auto scratch = std::make_shared<QTemporaryDir>();
    if (!scratch->isValid())
    {
        done(game, {.error = "Kaon couldn't unpack that profile."_L1});
        return;
    }

    // The worker gets plain values. A rescan can delete the Game meanwhile, so it is found again by its identity.
    const auto local = source.isLocalFile() ? source.toLocalFile() : source.toString();
    const auto stems = UevrPlugins::exeStems(game);
    const auto store = static_cast<int>(game->store());
    const auto settingsId = game->settingsId();
    const QPointer<Game> guard{game};
    const auto refind = [guard, store, settingsId] {
        return guard ? guard.data() : GamesFilterModel::instance()->gameByIdentity(store, settingsId);
    };
    // Held until the import is done, for every library entry that shares these folders
    const auto keys = folderKeys(game, stems);
    for (const auto &key : keys)
        importingFolders().insert(key);
    const auto releaseFolders = [keys] {
        for (const auto &key : keys)
            importingFolders().remove(key);
    };
    const auto stampFolders = [keys] {
        static quint64 imports = 0;
        ++imports;
        for (const auto &key : keys)
            finishedImports().insert(key, imports);
    };

    runInBackground(
        context,
        [local, stems, trustDlls, scratch] {
            auto staged = stageProfile(local, stems, trustDlls, scratch->path());
            // Left for the second half when there is a profile to copy. Otherwise emptied here, since deleting a big
            // unpacked zip takes a while too.
            if (staged.root.isEmpty())
                QDir{scratch->path()}.removeRecursively();
            return staged;
        },
        [context, refind, releaseFolders, stampFolders, variant, scratch, local, done](const Staged &staged) mutable {
            if (staged.root.isEmpty())
            {
                releaseFolders();
                done(refind(), {.error = staged.error, .needsTrust = staged.needsTrust});
                return;
            }

            // Only made once the zip has turned out to hold a profile: a refused import leaves the prefix as it was
            QString error;
            QStringList dirs;
            QString backups;
            if (auto *game = refind())
            {
                dirs = profileDirsForGame(game, true, &error);
                if (dirs.isEmpty() && error.isEmpty())
                    error = "Kaon couldn't find a UEVR profile folder in this game's prefix."_L1;
                backups = backupDirFor(game);
            }
            else
                error = "That game is no longer in the library."_L1;
            // Runs with an error too, to delete what was unpacked
            runInBackground(
                context,
                [root = staged.root, dirs, backups, error, scratch = std::move(scratch)] {
                    auto result = error.isEmpty() ? installStaged(root, dirs, backups) : ImportResult{.error = error};
                    QDir{scratch->path()}.removeRecursively();
                    return result;
                },
                [refind, releaseFolders, stampFolders, variant, local, done = std::move(done)](const ImportResult &result) {
                    releaseFolders();
                    auto *game = refind();
                    if (result.error.isEmpty())
                    {
                        stampFolders();
                        // Every UEVR build starts from the profile now, not from settings put aside before it came
                        forgetOtherConfigs(game, variant);
                        qCInfo(UevrProfilesLog) << "Imported UEVR profile" << QFileInfo{local}.fileName() << "for"
                                                << (game ? game->name() : QString{});
                    }
                    done(game, result);
                });
        });
}

quint64 UevrProfiles::importStamp(const Game *game)
{
    if (!game || finishedImports().isEmpty())
        return 0;
    quint64 stamp = 0;
    for (const auto &key : folderKeys(game, UevrPlugins::exeStems(game)))
        stamp = std::max(stamp, finishedImports().value(key));
    return stamp;
}

bool UevrProfiles::isImporting(const Game *game)
{
    // Most of the time nothing is importing, and finding the executables takes looking around the game's folder
    if (!game || importingFolders().isEmpty())
        return false;
    const auto keys = folderKeys(game, UevrPlugins::exeStems(game));
    return std::any_of(keys.cbegin(), keys.cend(), [](const QString &key) { return importingFolders().contains(key); });
}

QString UevrProfiles::removeProfile(Game *game)
{
    if (isImporting(game))
        return manageHoldReason(game);
    if (QString error; game && !backUpProfile(backupDirFor(game), profileDirsForGame(game, false), &error))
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
            // A link goes itself. removeRecursively() would empty the folder it leads to, which may be anywhere.
            const auto path = dir + '/'_L1 + name;
            const QFileInfo info{path};
            const bool gone = info.isDir() && !info.isSymLink() ? QDir{path}.removeRecursively() : QFile::remove(path);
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
    if (isImporting(game))
        return "Kaon is importing a profile for %1."_L1.arg(game->name());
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
    if (!game || variant.isEmpty() || isImporting(game))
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
