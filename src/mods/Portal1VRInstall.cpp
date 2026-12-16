#include "Portal1VRInstall.h"

#include <algorithm>
#include <utility>

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

namespace
{
    QString packageRootOf(const QString &extracted)
    {
        QDir dir{extracted};
        if (QFileInfo::exists(dir.filePath("Release/d3d9.dll"_L1)))
            return dir.absolutePath();
        for (const auto &name : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        {
            if (QFileInfo::exists(dir.filePath(name + "/Release/d3d9.dll"_L1)))
                return dir.absoluteFilePath(name);
        }
        return {};
    }

    // A file the mod replaced that no earlier install had put there waits beside it under this name until uninstall.
    QString backupPath(const QString &file)
    {
        return file + ".kaon-bak"_L1;
    }

    // The mod's own copy from an earlier install, kept only until this install finishes
    QString rollbackPath(const QString &file)
    {
        return file + ".kaon-rollback"_L1;
    }

    bool moveFile(const QString &from, const QString &to)
    {
        if (QFile::rename(from, to))
            return true;
        // A copy only counts once the old file is gone. Otherwise there would be two.
        if (!QFile::copy(from, to))
            return false;
        if (QFile::remove(from))
            return true;
        QFile::remove(to);
        return false;
    }

    // What one install run changed, so a failure can undo all of it
    struct Placed
    {
        // What earlier installs recorded. Those files are the mod's and are replaced without a backup.
        QSet<QString> owned;
        // Files this run wrote, and the folders they are in (ending with '/')
        QSet<QString> files;
        // Files whose original is in a .kaon-bak, and the ones of those this run moved there
        QSet<QString> originals;
        QSet<QString> freshBackups;
        // Pairs of a file moved out of portal/custom and where it went
        QStringList retired;
    };

    void trackDirs(const QString &portalDir, const QString &file, QSet<QString> &tracked)
    {
        const QString root = QDir{portalDir}.absolutePath();
        auto dir = QFileInfo{file}.absolutePath();
        while (dir.startsWith(root + '/'_L1))
        {
            tracked.insert(dir + '/'_L1);
            const auto parent = QFileInfo{dir}.absolutePath();
            if (parent == dir)
                break;
            dir = parent;
        }
    }

    void trackFile(const QString &portalDir, const QString &filePath, QSet<QString> &tracked)
    {
        const QString file = QFileInfo{filePath}.absoluteFilePath();
        tracked.insert(file);
        trackDirs(portalDir, file, tracked);
    }

    // An existing file no earlier install recorded is the game's or the player's, so it moves to its .kaon-bak for
    // uninstall to put back. A .kaon-bak that is already there is that original, left by a run that never finished.
    bool copyReplacing(const QString &from, const QString &to, Placed &placed, QString &error)
    {
        if (!QFileInfo::exists(from))
        {
            error = "The Portal 1 VR package is missing %1."_L1.arg(from);
            return false;
        }
        if (!QDir{}.mkpath(QFileInfo{to}.absolutePath()))
        {
            error = "Couldn't create %1."_L1.arg(QFileInfo{to}.absolutePath());
            return false;
        }
        const auto staging = to + ".kaon-new"_L1;
        QFile::remove(staging);
        if (!QFile::copy(from, staging))
        {
            error = "Couldn't copy %1."_L1.arg(QFileInfo{from}.fileName());
            return false;
        }
        const bool ours = placed.owned.contains(to) || placed.files.contains(to);
        const bool hadBackup = QFile::exists(backupPath(to));
        const auto aside = !ours && !hadBackup ? backupPath(to) : rollbackPath(to);
        const bool existed = QFile::exists(to);
        // Rename aside first so a failed replace does not leave the old file missing.
        if (existed)
        {
            QFile::remove(rollbackPath(to));
            if (!QFile::rename(to, aside))
            {
                QFile::remove(staging);
                error = "Couldn't replace %1. Close Portal and try again."_L1.arg(to);
                return false;
            }
        }
        if (!QFile::rename(staging, to))
        {
            QFile::remove(staging);
            if (existed)
                QFile::rename(aside, to);
            error = "Couldn't copy %1."_L1.arg(QFileInfo{from}.fileName());
            return false;
        }
        if (existed && aside == backupPath(to))
            placed.freshBackups.insert(to);
        if (!ours && QFile::exists(backupPath(to)))
            placed.originals.insert(to);
        return true;
    }

    void removeEmptyDirs(QStringList dirs)
    {
        std::sort(dirs.begin(), dirs.end(), [](const auto &left, const auto &right) {
            return left.count('/'_L1) > right.count('/'_L1);
        });
        for (const auto &dir : std::as_const(dirs))
            if (QDir directory{dir}; directory.exists() && directory.isEmpty())
                directory.rmdir(dir);
    }

    // A later step can fail after d3d9.dll is already in place. Put back what this run replaced or moved, and delete
    // files it added.
    void rollBackPackage(const Placed &placed)
    {
        for (auto i = placed.retired.size() - 2; i >= 0; i -= 2)
        {
            const auto &original = placed.retired.at(i);
            const auto &backup = placed.retired.at(i + 1);
            if (QFile::exists(backup) && !QFile::exists(original) && QDir{}.mkpath(QFileInfo{original}.absolutePath()))
                moveFile(backup, original);
        }

        QStringList dirs;
        for (const auto &path : placed.files)
        {
            if (path.endsWith('/'_L1))
            {
                dirs << path;
                continue;
            }
            const auto aside = placed.freshBackups.contains(path) ? backupPath(path) : rollbackPath(path);
            QFile::remove(path + ".kaon-new"_L1);
            QFile::remove(path);
            if (QFile::exists(aside))
                QFile::rename(aside, path);
        }
        removeEmptyDirs(dirs);
    }

    bool copyInto(const QString &portalDir, const QString &from, const QString &to, Placed &placed, QString &error)
    {
        // Matches what earlier installs recorded
        const auto file = QFileInfo{to}.absoluteFilePath();
        if (!copyReplacing(from, file, placed, error))
            return false;
        trackFile(portalDir, file, placed.files);
        return true;
    }

    // The runtime rejects a missing key, including one whose capitalization differs.
    // Existing lines, comments, and the player's own values stay as they were.
    bool installConfig(const QString &portalDir, const QString &defaultsPath, Placed &placed, QString &error)
    {
        const auto destination = QDir{portalDir}.filePath("bin/VR/config.txt"_L1);
        if (!QFileInfo::exists(destination))
            return copyInto(portalDir, defaultsPath, destination, placed, error);

        QFile defaults{defaultsPath};
        if (!defaults.open(QIODevice::ReadOnly))
        {
            error = "The Portal 1 VR package is missing its config.txt."_L1;
            return false;
        }
        QFile current{destination};
        if (!current.open(QIODevice::ReadOnly))
        {
            error = "Couldn't read %1."_L1.arg(destination);
            return false;
        }
        const auto original = current.readAll();
        current.close();
        const auto text = QString::fromUtf8(original);

        static const QRegularExpression keyLine{R"(^[A-Za-z0-9_]+=)"};
        QStringList missing;
        for (auto line : QString::fromUtf8(defaults.readAll()).split('\n'_L1))
        {
            if (line.endsWith('\r'_L1))
                line.chop(1);
            if (!keyLine.match(line).hasMatch())
                continue;
            const auto key = line.left(line.indexOf('='_L1));
            const QRegularExpression present{"(?m)^"_L1 + QRegularExpression::escape(key) + "="_L1};
            if (!present.match(text).hasMatch())
                missing << line;
        }
        if (missing.isEmpty())
            return true;

        const QByteArray newline = original.contains("\r\n") ? QByteArray{"\r\n"} : QByteArray{"\n"};
        QByteArray updated = original;
        if (!original.endsWith('\n') && !original.endsWith('\r'))
            updated += newline;
        for (int i = 0; i < missing.size(); ++i)
        {
            if (i > 0)
                updated += newline;
            updated += missing.at(i).toUtf8();
        }
        updated += newline;

        QSaveFile out{destination};
        if (!out.open(QIODevice::WriteOnly) || out.write(updated) != updated.size() || !out.commit())
        {
            error = "Couldn't update %1."_L1.arg(destination);
            return false;
        }
        return true;
    }

    bool copyTopFiles(
        const QString &portalDir, const QString &sourceDir, const QString &destDir, Placed &placed, QString &error)
    {
        QDir source{sourceDir};
        for (const auto &file : source.entryInfoList(QDir::Files))
        {
            if (!copyInto(portalDir, file.absoluteFilePath(), QDir{destDir}.filePath(file.fileName()), placed, error))
                return false;
        }
        return true;
    }

    // copy-to-portal.ps1 copies each directory under materials/, and skips loose files there.
    bool copyMaterialDirs(
        const QString &portalDir, const QString &sourceDir, const QString &destDir, Placed &placed, QString &error)
    {
        QDir source{sourceDir};
        for (const auto &dir : source.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
        {
            QDirIterator files{dir.absoluteFilePath(), QDir::Files, QDirIterator::Subdirectories};
            while (files.hasNext())
            {
                const auto from = files.next();
                const auto relative = source.relativeFilePath(from);
                if (!copyInto(portalDir, from, QDir{destDir}.filePath(relative), placed, error))
                    return false;
            }
        }
        return true;
    }

    // The mod now uses Portal's stock hands, gun, body and radio song. Earlier
    // releases installed replacements; move them and their caches outside custom/
    // so Source falls back to the stock content. Mirrors copy-to-portal.ps1.
    // Each move is recorded so uninstall can undo it.
    bool retireLegacyReplacementContent(const QString &portalDir, Placed &placed, QString &error)
    {
        const auto customRoot = QDir{portalDir}.absoluteFilePath("portal/custom"_L1);
        const QStringList retired{
            "bowman_portal1.vpk"_L1,
            "bowman_portal1.vpk.sound.cache"_L1,
            "portal1vr/sound/ambient/music/looping_radio_mix.wav"_L1,
            "portal1vr/portal1vr_streamer_warning.txt"_L1,
            "portal1vr/sound/sound.cache"_L1,
        };
        QStringList moving;
        for (const auto &relative : retired)
        {
            const auto oldFile = QDir::cleanPath(customRoot + '/'_L1 + relative);
            if (!oldFile.startsWith(customRoot + '/'_L1))
            {
                error = "Retired content path escaped the custom directory."_L1;
                return false;
            }
            if (QFileInfo{oldFile}.isFile())
                moving << relative;
        }
        if (moving.isEmpty())
            return true;

        const auto now = QDateTime::currentDateTimeUtc();
        const auto fraction = QString{"%1"}.arg(now.time().msec() * 10000, 7, 10, QChar{u'0'});
        const auto stamp = now.toString("yyyyMMdd-HHmmss-"_L1) + fraction;
        const auto backupRoot = QDir{portalDir}.filePath("bin/VR/InstallBackups/replaced-content-"_L1 + stamp);
        for (const auto &relative : std::as_const(moving))
        {
            const auto oldFile = QDir::cleanPath(customRoot + '/'_L1 + relative);
            const auto backupFile = QFileInfo{QDir{backupRoot}.filePath(relative)}.absoluteFilePath();
            if (!QDir{}.mkpath(QFileInfo{backupFile}.absolutePath()))
            {
                error = "Couldn't create %1."_L1.arg(QFileInfo{backupFile}.absolutePath());
                return false;
            }
            // The backup folders go away again once uninstall or a rollback empties them
            trackDirs(portalDir, backupFile, placed.files);
            if (QFile::exists(backupFile))
                QFile::remove(backupFile);
            if (!moveFile(oldFile, backupFile))
            {
                error = "Couldn't move the old model/radio file out of portal/custom."_L1;
                return false;
            }
            placed.retired << oldFile << backupFile;
        }
        return true;
    }

    // Uninstall: the game's file comes back when one was saved. Otherwise the file is one the mod brought.
    bool restoreOrRemove(const QString &file)
    {
        const auto backup = backupPath(file);
        if (!QFileInfo::exists(backup))
            return !QFileInfo::exists(file) || QFile::remove(file);
        if (QFileInfo::exists(file) && !QFile::remove(file))
            return false;
        return QFile::rename(backup, file);
    }

    void addParentDirs(const QString &file, const QString &stopAt, QStringList &dirs)
    {
        if (stopAt.isEmpty())
            return;
        for (auto dir = QFileInfo{file}.absolutePath(); dir.startsWith(stopAt + '/'_L1) && !dirs.contains(dir);
             dir = QFileInfo{dir}.absolutePath())
            dirs << dir;
    }
} // namespace

bool installPortal1VRPackage(const QString &portalDir, const QString &extractedRoot, Portal1VRRecord &record, QString &error)
{
    const auto packageRoot = packageRootOf(extractedRoot);
    if (packageRoot.isEmpty())
    {
        error = "This download isn't a Portal 1 VR package. It has no Release/d3d9.dll."_L1;
        return false;
    }
    if (!QFileInfo::exists(QDir{portalDir}.filePath("hl2.exe"_L1)))
    {
        error =
            "Portal's Windows hl2.exe isn't in %1. Force Proton in Steam properties and wait for Steam to finish."_L1.arg(
                portalDir);
        return false;
    }

    const auto root = QDir{packageRoot};
    const QStringList requiredFiles{
        "Release/d3d9.dll"_L1,
        "Launch Portal VR.cmd"_L1,
        "thirdparty/openvr/bin/win32/openvr_api.dll"_L1,
        "L4D2VR/manifest.vrmanifest"_L1,
        "L4D2VR/portal1vr_capsule_main.png"_L1,
        "L4D2VR/portal1vr_portrait_main.png"_L1,
        "L4D2VR/config.txt"_L1,
    };
    for (const auto &relative : requiredFiles)
    {
        if (!QFileInfo::exists(root.filePath(relative)))
        {
            error = "The Portal 1 VR package is missing %1."_L1.arg(relative);
            return false;
        }
    }
    if (!QFileInfo{root.filePath("L4D2VR/SteamVRActionManifest"_L1)}.isDir())
    {
        error = "The Portal 1 VR package is missing L4D2VR/SteamVRActionManifest."_L1;
        return false;
    }

    const struct Copy
    {
        const char *from;
        const char *to;
    } runtime[] = {
        {"Release/d3d9.dll", "bin/d3d9.dll"},
        {"Launch Portal VR.cmd", "Launch Portal VR.cmd"},
        {"thirdparty/openvr/bin/win32/openvr_api.dll", "bin/openvr_api.dll"},
        {"L4D2VR/manifest.vrmanifest", "bin/VR/manifest.vrmanifest"},
        {"L4D2VR/portal1vr_capsule_main.png", "bin/VR/portal1vr_capsule_main.png"},
        {"L4D2VR/portal1vr_portrait_main.png", "bin/VR/portal1vr_portrait_main.png"},
    };

    Placed placed;
    for (const auto &file : std::as_const(record.installedFiles))
        if (!file.isEmpty() && !file.endsWith('/'_L1))
            placed.owned.insert(file);
    struct Rollback
    {
        const Placed &placed;
        bool commit = false;
        ~Rollback()
        {
            if (!commit)
                rollBackPackage(placed);
        }
    } rollback{placed};
    QDir portal{portalDir};
    for (const auto &file : runtime)
    {
        if (!copyInto(portalDir,
                      root.filePath(QString::fromUtf8(file.from)),
                      portal.filePath(QString::fromUtf8(file.to)),
                      placed,
                      error))
            return false;
    }

    if (!copyTopFiles(portalDir,
                      root.filePath("L4D2VR/SteamVRActionManifest"_L1),
                      portal.filePath("bin/VR/SteamVRActionManifest"_L1),
                      placed,
                      error))
        return false;

    if (!installConfig(portalDir, root.filePath("L4D2VR/config.txt"_L1), placed, error))
        return false;

    const auto resource = root.filePath("L4D2VR/resource"_L1);
    if (QFileInfo{resource}.isDir() &&
        !copyTopFiles(portalDir, resource, portal.filePath("portal/custom/portal1vr/resource"_L1), placed, error))
        return false;

    const auto materials = root.filePath("L4D2VR/materials"_L1);
    if (QFileInfo{materials}.isDir() &&
        !copyMaterialDirs(portalDir, materials, portal.filePath("portal/custom/portal1vr/materials"_L1), placed, error))
        return false;

    if (!retireLegacyReplacementContent(portalDir, placed, error))
        return false;

    // Originals stay in their .kaon-bak for uninstall. The mod's previous copies aren't needed any more.
    for (const auto &path : std::as_const(placed.files))
        if (!path.endsWith('/'_L1))
            QFile::remove(rollbackPath(path));

    // Files an earlier install put there are still the mod's to remove, even ones this version doesn't ship
    QSet<QString> installed{record.installedFiles.cbegin(), record.installedFiles.cend()};
    installed.unite(placed.files);
    installed.remove(QString{});
    record.installedFiles = QStringList{installed.cbegin(), installed.cend()};
    QSet<QString> backedUp{record.backedUpFiles.cbegin(), record.backedUpFiles.cend()};
    backedUp.unite(placed.originals);
    backedUp.remove(QString{});
    record.backedUpFiles = QStringList{backedUp.cbegin(), backedUp.cend()};
    record.retiredContent += placed.retired;
    rollback.commit = true;
    return true;
}

bool uninstallPortal1VRPackage(const QString &gameDir, Portal1VRRecord &record, QString &failed)
{
    const auto stopAt = QDir::cleanPath(gameDir);
    QSet<QString> owned;
    for (const auto &file : std::as_const(record.installedFiles))
        if (!file.isEmpty() && !file.endsWith('/'_L1))
            owned.insert(QDir::cleanPath(file));
    const QSet<QString> originals{record.backedUpFiles.cbegin(), record.backedUpFiles.cend()};
    QStringList dirs;

    // Content moved out of portal/custom goes back first: whether an earlier install had put it there decides it.
    QStringList keptRetired;
    for (qsizetype i = 0; i + 1 < record.retiredContent.size(); i += 2)
    {
        const auto &original = record.retiredContent.at(i);
        const auto &backup = record.retiredContent.at(i + 1);
        addParentDirs(backup, stopAt, dirs);
        if (!QFileInfo::exists(backup))
            continue;
        // A model pack an older Kaon installed is the mod's, so it goes like the rest, along with the sound cache
        // Source made for it. Anything else was there before Kaon and goes back, unless something new took its place.
        auto owner = QDir::cleanPath(original);
        if (owner.endsWith(".sound.cache"_L1))
            owner.chop(".sound.cache"_L1.size());
        bool ok = true;
        if (owned.contains(owner))
            ok = QFile::remove(backup);
        else if (!QFileInfo::exists(original))
            ok = QDir{}.mkpath(QFileInfo{original}.absolutePath()) && moveFile(backup, original);
        if (ok)
            continue;
        keptRetired << original << backup;
        if (failed.isEmpty())
            failed = original;
    }

    QStringList keptFiles;
    QStringList keptBackups;
    for (const auto &file : std::as_const(record.installedFiles))
    {
        if (file.isEmpty())
            continue;
        if (file.endsWith('/'_L1))
        {
            if (const auto dir = QDir::cleanPath(file); !dirs.contains(dir))
                dirs << dir;
            continue;
        }
        addParentDirs(file, stopAt, dirs);
        // A file the mod replaced has the original beside it as .kaon-bak. That comes back instead.
        const bool hadOriginal = originals.contains(file);
        if (hadOriginal ? restoreOrRemove(file) : (!QFileInfo::exists(file) || QFile::remove(file)))
            continue;
        keptFiles << file;
        if (hadOriginal)
            keptBackups << file;
        if (failed.isEmpty())
            failed = file;
    }

    removeEmptyDirs(dirs);

    if (failed.isEmpty())
    {
        record = {};
        return true;
    }
    // A restored original exists again, so only what failed stays listed for another try
    for (const auto &file : std::as_const(record.installedFiles))
        if (file.endsWith('/'_L1) && QDir{file}.exists())
            keptFiles << file;
    record.installedFiles = keptFiles;
    record.backedUpFiles = keptBackups;
    record.retiredContent = keptRetired;
    return false;
}
