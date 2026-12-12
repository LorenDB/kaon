#include "Archive.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>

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

bool Archive::extractFresh(const QByteArray &archiveData, const QString &dir, const QString &mustContain, QString *error)
{
    // Callers that download AFW/UEVR still hand over zip bytes; OptiScaler is saved to disk first as .7z.
    QTemporaryFile file{QDir::tempPath() + "/kaon-XXXXXX.zip"_L1};
    if (!file.open() || file.write(archiveData) != archiveData.size() || !file.flush())
    {
        qCWarning(ArchiveLog) << "Could not write" << file.fileName() << file.errorString();
        setError(error, "Kaon couldn't save the download to %1 to unpack it."_L1.arg(QDir::tempPath()));
        return false;
    }
    return extractFresh(file.fileName(), dir, mustContain, error);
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
