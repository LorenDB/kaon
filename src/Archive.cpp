#include "Archive.h"

#include <algorithm>
#include <array>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMutex>
#include <QProcess>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

Q_LOGGING_CATEGORY(ArchiveLog, "archive")

namespace
{
    enum class Kind
    {
        Zip,
        SevenZip,
    };

    enum class Tool
    {
        None,
        Unzip,
        Bsdtar,
        Python,
        SevenZip,
    };

    struct Unpacker
    {
        Tool tool = Tool::None;
        QString program;
    };

    Kind kindOf(const QString &path)
    {
        return path.endsWith(".7z"_L1, Qt::CaseInsensitive) ? Kind::SevenZip : Kind::Zip;
    }

    // Tools bundled with Kaon (AppImage ships unzip and 7z in usr/bin) win over the host's PATH, so the
    // AppImage works on systems that don't have them installed. Everywhere else this just finds the
    // system tool.
    QString findTool(QLatin1StringView name)
    {
        const QString bundled = QCoreApplication::applicationDirPath() + '/' + name;
        if (QFileInfo::exists(bundled) && QFileInfo{bundled}.isExecutable())
            return bundled;
        return QStandardPaths::findExecutable(name);
    }

    // Python's zipfile is the last resort for zip: it is on nearly every desktop, but it doesn't restore file
    // permissions. It cannot read 7z.
    const auto pythonScript = R"(
import sys, zipfile, fnmatch
mode, path = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(path) as z:
    names = z.namelist()
    if mode == "list":
        sys.stdout.write("\n".join(names))
    else:
        patterns = sys.argv[4:]
        if patterns:
            names = [n for n in names if any(fnmatch.fnmatchcase(n, p) for p in patterns)]
            if not names:
                sys.exit(11)
        z.extractall(sys.argv[3], names)
)"_L1;

    Unpacker zipUnpacker()
    {
        // Downloads are unpacked on worker threads, sometimes two at once
        static QMutex mutex;
        const QMutexLocker lock{&mutex};
        static Unpacker found;
        if (found.tool != Tool::None)
            return found;

        const std::pair<Tool, QLatin1StringView> candidates[] = {
            {Tool::Unzip, "unzip"_L1},
            {Tool::Bsdtar, "bsdtar"_L1},
            {Tool::Python, "python3"_L1},
        };
        for (const auto &[tool, name] : candidates)
        {
            if (const auto program = findTool(name); !program.isEmpty())
            {
                found = {tool, program};
                qCInfo(ArchiveLog) << "Unpacking zip files with" << program;
                break;
            }
        }
        return found;
    }

    Unpacker sevenZipUnpacker()
    {
        // Downloads are unpacked on worker threads, sometimes two at once
        static QMutex mutex;
        const QMutexLocker lock{&mutex};
        static Unpacker found;
        if (found.tool != Tool::None)
            return found;

        for (const auto name : {"7z"_L1, "7za"_L1, "7zz"_L1, "7zzs"_L1})
        {
            if (const auto program = findTool(name); !program.isEmpty())
            {
                found = {Tool::SevenZip, program};
                qCInfo(ArchiveLog) << "Unpacking 7z files with" << program;
                break;
            }
        }
        return found;
    }

    const auto noZipUnpacker = "Kaon needs unzip, bsdtar or python3 to unpack downloads, and none of them is installed. "
                               "Install unzip with your package manager and try again."_L1;
    const auto noSevenZipUnpacker =
        "Kaon needs 7z or 7za (from p7zip) to unpack OptiScaler and other .7z downloads, and neither is installed. "
        "Install p7zip with your package manager and try again."_L1;

    struct Run
    {
        bool ok = false;
        int exitCode = -1;
        QByteArray out;
        QByteArray err;
    };

    Run run(const QString &program, const QStringList &arguments)
    {
        Run result;
        QProcess process;
        process.start(program, arguments);
        // A process that never started reports exit code 0, so the exit code alone says nothing
        if (!process.waitForStarted(10000))
        {
            result.err = process.errorString().toLocal8Bit();
            return result;
        }
        if (!process.waitForFinished(600000))
        {
            process.kill();
            process.waitForFinished(5000);
            result.err = "timed out";
            return result;
        }
        result.ok = process.exitStatus() == QProcess::NormalExit;
        result.exitCode = process.exitCode();
        result.out = process.readAllStandardOutput();
        result.err = process.readAllStandardError();
        return result;
    }

    // unzip exits with 1 when it had something to warn about and still unpacked everything, e.g. a zip made on
    // Windows with backslashes in its paths
    bool succeeded(const Unpacker &with, const Run &result)
    {
        if (!result.ok)
            return false;
        return result.exitCode == 0 || (with.tool == Tool::Unzip && result.exitCode == 1);
    }

    void setError(QString *error, const QString &message)
    {
        if (error)
            *error = message;
    }

    quint32 crc32(const QByteArray &data)
    {
        static const auto table = [] {
            std::array<quint32, 256> entries{};
            for (quint32 i = 0; i < entries.size(); ++i)
            {
                auto c = i;
                for (int bit = 0; bit < 8; ++bit)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                entries[i] = c;
            }
            return entries;
        }();
        quint32 c = 0xFFFFFFFFu;
        for (const auto byte : data)
            c = table[(c ^ static_cast<quint8>(byte)) & 0xFFu] ^ (c >> 8);
        return c ^ 0xFFFFFFFFu;
    }

    void put16(QByteArray *out, quint32 value)
    {
        out->append(static_cast<char>(value & 0xFFu));
        out->append(static_cast<char>((value >> 8) & 0xFFu));
    }

    void put32(QByteArray *out, quint32 value)
    {
        put16(out, value & 0xFFFFu);
        put16(out, value >> 16);
    }

    // A raw deflate stream, cut out of qCompress's output: that is a 4-byte length, then a zlib stream, which is a
    // 2-byte header, the deflate data and a 4-byte Adler-32.
    QByteArray deflateRaw(const QByteArray &data)
    {
        const auto zlib = qCompress(data, 9);
        if (zlib.size() < 10)
            return {};
        return zlib.mid(6, zlib.size() - 10);
    }

    // MS-DOS time and date, which have nothing before 1980
    QPair<quint32, quint32> dosTime(const QDateTime &when)
    {
        const auto local = when.isValid() ? when.toLocalTime() : QDateTime::currentDateTime();
        const auto date = local.date();
        const auto time = local.time();
        if (date.year() < 1980)
            return {0, (0u << 9) | (1u << 5) | 1u};
        return {(static_cast<quint32>(time.hour()) << 11) | (static_cast<quint32>(time.minute()) << 5) |
                    static_cast<quint32>(time.second() / 2),
                (static_cast<quint32>(date.year() - 1980) << 9) | (static_cast<quint32>(date.month()) << 5) |
                    static_cast<quint32>(date.day())};
    }

    bool isSafeArchiveEntry(const QString &raw)
    {
        auto entry = raw;
        entry.replace('\\'_L1, '/'_L1);
        if (entry.isEmpty() || entry.startsWith('/'_L1))
            return false;
        if (entry.size() >= 2 && entry.at(1) == ':'_L1)
            return false;
        return !entry.split('/'_L1, Qt::SkipEmptyParts).contains(".."_L1);
    }

    // Windows zips built by PowerShell's Compress-Archive store FAT directory entries with zero external attributes and
    // backslashes. Info-ZIP's unzip creates the directories, unpacks their contents, and then chmods those directories
    // to 0644 (no execute bit), locking Kaon out of walking or removing what it just unpacked. Other archives can also
    // carry read-only directories. Restore owner rwx on every unpacked directory top-down, without following symlinks.
    void ensureOwnerDirPermissions(const QString &dest, const QStringList &entries)
    {
        QSet<QString> unique;
        for (const auto &raw : entries)
        {
            auto entry = raw;
            entry.replace('\\'_L1, '/'_L1);
            const bool isDirEntry = entry.endsWith('/'_L1);
            const auto parts = entry.split('/'_L1, Qt::SkipEmptyParts);
            const auto dirParts = isDirEntry ? parts.size() : parts.size() - 1;
            QString rel;
            for (qsizetype i = 0; i < dirParts; ++i)
            {
                const auto &part = parts.at(i);
                if (part == "."_L1)
                    continue;
                rel = rel.isEmpty() ? part : rel + '/'_L1 + part;
                unique.insert(rel);
            }
        }

        QStringList dirs{unique.cbegin(), unique.cend()};
        std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) {
            const auto depthA = a.count('/'_L1);
            const auto depthB = b.count('/'_L1);
            return depthA != depthB ? depthA < depthB : a < b;
        });

        constexpr auto needed = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
        const QDir base{dest};
        QSet<QString> symlinks;
        for (const auto &rel : std::as_const(dirs))
        {
            if (const auto slash = rel.lastIndexOf('/'_L1); slash > 0 && symlinks.contains(rel.left(slash)))
            {
                symlinks.insert(rel);
                continue;
            }
            const auto path = base.filePath(rel);
            const QFileInfo info{path};
            if (info.isSymLink())
            {
                symlinks.insert(rel);
                continue;
            }
            if (!info.isDir())
                continue;
            const auto perms = info.permissions();
            if ((perms & needed) != needed)
                QFile::setPermissions(path, perms | needed);
        }
    }
} // namespace

bool Archive::extract(const QString &archive, const QString &dest, const QStringList &members, QString *error)
{
    const auto kind = kindOf(archive);
    const auto with = kind == Kind::SevenZip ? sevenZipUnpacker() : zipUnpacker();
    if (with.tool == Tool::None)
    {
        qCWarning(ArchiveLog) << "No tool to unpack" << archive;
        setError(error, kind == Kind::SevenZip ? noSevenZipUnpacker : noZipUnpacker);
        return false;
    }

    QStringList listed;
    if (!list(archive, &listed, error))
        return false;
    for (const auto &entry : std::as_const(listed))
    {
        if (!isSafeArchiveEntry(entry))
        {
            qCWarning(ArchiveLog) << "Refusing archive with unsafe entry path:" << archive << entry;
            setError(error, "That archive has an unsafe path in it, so Kaon didn't unpack it."_L1);
            return false;
        }
    }

    if (with.tool == Tool::SevenZip)
    {
        for (const auto &member : members)
        {
            if (member.startsWith('@'_L1))
            {
                qCWarning(ArchiveLog) << "Refusing 7z listfile member argument:" << member;
                setError(error, "Kaon couldn't unpack %1."_L1.arg(QFileInfo{archive}.fileName()));
                return false;
            }
        }
    }

    if (!QDir{}.mkpath(dest))
    {
        setError(error, "Kaon couldn't create %1."_L1.arg(dest));
        return false;
    }

    QStringList arguments;
    switch (with.tool)
    {
    case Tool::Unzip:
        arguments = QStringList{"-o"_L1, "-qq"_L1, "-d"_L1, dest, "--"_L1, archive} + members;
        break;
    case Tool::Bsdtar:
        arguments = QStringList{"-x"_L1, "-f"_L1, archive, "-C"_L1, dest, "--"_L1} + members;
        break;
    case Tool::SevenZip:
        // -y answers yes; -o has no space before the path. Members after the archive limit what is extracted.
        arguments = QStringList{"x"_L1, "-y"_L1, "-o"_L1 + dest, "--"_L1, archive} + members;
        break;
    default:
        arguments = QStringList{"-I"_L1, "-c"_L1, pythonScript, "extract"_L1, archive, dest} + members;
        break;
    }

    const auto result = run(with.program, arguments);
    ensureOwnerDirPermissions(dest, listed);
    if (!succeeded(with, result))
    {
        qCWarning(ArchiveLog).noquote() << "Unpacking" << archive << "into" << dest << "failed with exit code"
                                        << result.exitCode << result.err.trimmed();
        setError(error,
                 "Kaon couldn't unpack %1. The file may be damaged: delete that version in its version menu and "
                 "download it again."_L1.arg(QFileInfo{archive}.fileName()));
        return false;
    }
    if (result.exitCode != 0)
        qCInfo(ArchiveLog).noquote() << "Unpacked" << archive << "with warnings:" << result.err.trimmed();
    return true;
}

bool Archive::extractFresh(const QString &archive, const QString &dir, const QString &mustContain, QString *error)
{
    const auto cleanDir = QDir::cleanPath(dir);
    if (cleanDir.isEmpty() || cleanDir == "/"_L1 || cleanDir == "."_L1)
    {
        setError(error, "Kaon couldn't unpack into an invalid directory."_L1);
        return false;
    }

    const auto staging = cleanDir + ".partial"_L1;
    const auto backup = cleanDir + ".previous"_L1;
    QDir{staging}.removeRecursively();

    if (!extract(archive, staging, error))
    {
        QDir{staging}.removeRecursively();
        return false;
    }
    if (!mustContain.isEmpty() && !QFileInfo::exists(staging + '/' + mustContain))
    {
        qCWarning(ArchiveLog) << archive << "has no" << mustContain;
        QDir{staging}.removeRecursively();
        setError(error, "That download has no %1 in it, so Kaon can't use it."_L1.arg(mustContain));
        return false;
    }

    const bool hadExisting = QFileInfo::exists(cleanDir);
    if (hadExisting)
    {
        QDir{backup}.removeRecursively();
        if (!QDir{}.rename(cleanDir, backup))
        {
            QDir{staging}.removeRecursively();
            setError(error, "Kaon couldn't replace %1."_L1.arg(cleanDir));
            return false;
        }
    }
    if (!QDir{}.rename(staging, cleanDir))
    {
        QDir{staging}.removeRecursively();
        if (hadExisting)
            QDir{}.rename(backup, cleanDir);
        setError(error, "Kaon couldn't move the unpacked files to %1."_L1.arg(cleanDir));
        return false;
    }
    if (hadExisting)
        QDir{backup}.removeRecursively();
    return true;
}

bool Archive::list(const QString &archive, QStringList *names, QString *error)
{
    if (!names)
        return false;
    const auto kind = kindOf(archive);
    const auto with = kind == Kind::SevenZip ? sevenZipUnpacker() : zipUnpacker();
    if (with.tool == Tool::None)
    {
        setError(error, kind == Kind::SevenZip ? noSevenZipUnpacker : noZipUnpacker);
        return false;
    }

    QStringList arguments;
    switch (with.tool)
    {
    case Tool::Unzip:
        arguments = {"-Z1"_L1, "--"_L1, archive};
        break;
    case Tool::Bsdtar:
        arguments = {"-t"_L1, "-f"_L1, archive};
        break;
    case Tool::SevenZip:
        arguments = {"l"_L1, "-slt"_L1, "--"_L1, archive};
        break;
    default:
        arguments = {"-I"_L1, "-c"_L1, pythonScript, "list"_L1, archive};
        break;
    }

    const auto result = run(with.program, arguments);
    if (!succeeded(with, result))
    {
        qCWarning(ArchiveLog).noquote() << "Listing" << archive << "failed with exit code" << result.exitCode
                                        << result.err.trimmed();
        setError(error,
                 "Kaon couldn't read %1. The file may be damaged: delete that version in its version menu and "
                 "download it again."_L1.arg(QFileInfo{archive}.fileName()));
        return false;
    }

    names->clear();
    if (with.tool == Tool::SevenZip)
    {
        // -slt prints archive metadata first, then a "----------" separator, then blank-line-separated member blocks.
        bool inEntries = false;
        QString currentPath;
        bool currentIsDir = false;
        const auto flushEntry = [&]() {
            if (currentPath.isEmpty())
                return;
            if (currentIsDir && !currentPath.endsWith('/'_L1))
                currentPath += '/'_L1;
            names->append(currentPath);
            currentPath.clear();
            currentIsDir = false;
        };

        for (const auto &rawLine : QString::fromUtf8(result.out).split('\n'_L1))
        {
            const auto line = rawLine.endsWith('\r'_L1) ? rawLine.chopped(1) : rawLine;
            if (!inEntries)
            {
                if (line == "----------"_L1)
                    inEntries = true;
                continue;
            }
            if (line.isEmpty())
            {
                flushEntry();
                continue;
            }
            if (line.startsWith("Path = "_L1))
            {
                flushEntry();
                currentPath = line.mid(7);
            }
            else if (line == "Folder = +"_L1 ||
                     (line.startsWith("Attributes = "_L1) && line.mid(13).startsWith('D'_L1)))
            {
                currentIsDir = true;
            }
        }
        flushEntry();
    }
    else
    {
        for (const auto &name : QString::fromUtf8(result.out).split('\n'_L1, Qt::SkipEmptyParts))
            names->append(name.endsWith('\r'_L1) ? name.chopped(1) : name);
    }
    return true;
}

bool Archive::writeZip(const QString &dest, const QString &root, const QStringList &files, QString *error)
{
    // Well past any settings folder, and under the 4 GiB a zip without zip64 can address
    constexpr qint64 limit = 512ll * 1024 * 1024;
    const auto destName = QFileInfo{dest}.fileName();
    if (files.size() >= 0xFFFF)
    {
        setError(error, "There are too many files to put in %1."_L1.arg(destName));
        return false;
    }

    QByteArray body;
    QByteArray directory;
    for (const auto &relative : files)
    {
        if (!isSafeArchiveEntry(relative))
        {
            qCWarning(ArchiveLog) << "Refusing to zip" << relative;
            setError(error, "Kaon couldn't write %1."_L1.arg(destName));
            return false;
        }
        const auto path = QDir{root}.filePath(relative);
        QFile file{path};
        if (!file.open(QIODevice::ReadOnly))
        {
            qCWarning(ArchiveLog) << "Could not read" << path << file.errorString();
            setError(error, "Kaon couldn't read %1."_L1.arg(relative));
            return false;
        }
        const auto data = file.readAll();
        file.close();

        auto packed = data.isEmpty() ? QByteArray{} : deflateRaw(data);
        const bool deflated = !packed.isEmpty() && packed.size() < data.size();
        if (!deflated)
            packed = data;
        if (body.size() + packed.size() + directory.size() > limit)
        {
            setError(error, "This is too big for Kaon to put in a zip."_L1);
            return false;
        }

        const auto name = relative.toUtf8();
        const auto crc = crc32(data);
        const auto [time, date] = dosTime(QFileInfo{path}.lastModified());
        const quint32 offset = body.size();
        // Bit 11: the name is UTF-8
        constexpr quint32 utf8Names = 0x0800;
        const quint32 method = deflated ? 8 : 0;

        put32(&body, 0x04034b50);
        put16(&body, 20);
        put16(&body, utf8Names);
        put16(&body, method);
        put16(&body, time);
        put16(&body, date);
        put32(&body, crc);
        put32(&body, packed.size());
        put32(&body, data.size());
        put16(&body, name.size());
        put16(&body, 0);
        body.append(name);
        body.append(packed);

        put32(&directory, 0x02014b50);
        put16(&directory, 20);
        put16(&directory, 20);
        put16(&directory, utf8Names);
        put16(&directory, method);
        put16(&directory, time);
        put16(&directory, date);
        put32(&directory, crc);
        put32(&directory, packed.size());
        put32(&directory, data.size());
        put16(&directory, name.size());
        put16(&directory, 0);
        put16(&directory, 0);
        put16(&directory, 0);
        put16(&directory, 0);
        put32(&directory, 0);
        put32(&directory, offset);
        directory.append(name);
    }

    QByteArray end;
    put32(&end, 0x06054b50);
    put16(&end, 0);
    put16(&end, 0);
    put16(&end, files.size());
    put16(&end, files.size());
    put32(&end, directory.size());
    put32(&end, body.size());
    put16(&end, 0);

    QSaveFile out{dest};
    if (!out.open(QIODevice::WriteOnly) || out.write(body) != body.size() || out.write(directory) != directory.size() ||
        out.write(end) != end.size() || !out.commit())
    {
        qCWarning(ArchiveLog) << "Could not write" << dest << out.errorString();
        setError(error, "Kaon couldn't write %1."_L1.arg(destName));
        return false;
    }
    return true;
}
