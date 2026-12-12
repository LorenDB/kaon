#include "Flatpak.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>

Q_LOGGING_CATEGORY(FlatpakLog, "flatpak")

namespace
{
    bool copyUpdated(const QString &source, const QString &dest)
    {
        const QFileInfo src{source};
        if (src.isSymLink() || !src.isDir())
        {
            const QFileInfo existing{dest};
            if (existing.exists() && existing.size() == src.size() && existing.lastModified() >= src.lastModified())
                return true;
            if (existing.exists() && !QFile::remove(dest))
            {
                qCWarning(FlatpakLog) << "Could not replace" << dest;
                return false;
            }
            if (!QFile::copy(source, dest))
            {
                qCWarning(FlatpakLog) << "Could not stage" << source;
                return false;
            }
            return true;
        }

        if (!QDir{}.mkpath(dest))
        {
            qCWarning(FlatpakLog) << "Could not create" << dest;
            return false;
        }
        const auto entries = QDir{source}.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden);
        for (const auto &entry : entries)
            if (!copyUpdated(entry.absoluteFilePath(), dest + '/' + entry.fileName()))
                return false;
        return true;
    }

    bool isPathBoundary(char c)
    {
        return c == '\0' || c == '/' || c == ':' || c == '\'' || c == '"' || c == ' ' || c == '\t';
    }

    bool isPathStartBoundary(char c)
    {
        return c == '\0' || c == '=' || c == ':' || c == '\'' || c == '"' || c == ' ' || c == '\t';
    }

    bool blobContainsPath(const QByteArray &blob, QByteArray needle)
    {
        while (needle.size() > 1 && needle.endsWith('/'))
            needle.chop(1);
        if (needle.isEmpty())
            return false;

        for (qsizetype from = 0;;)
        {
            const auto at = blob.indexOf(needle, from);
            if (at < 0)
                break;
            const auto after = at + needle.size();
            const bool startOk = at == 0 || isPathStartBoundary(blob.at(at - 1));
            const bool endOk = after == blob.size() || isPathBoundary(blob.at(after));
            if (startOk && endOk)
                return true;
            from = at + 1;
        }
        return false;
    }
} // namespace

QString Flatpak::hostPath(const QString &appId, const QString &sandboxPath)
{
    if (appId.isEmpty() || sandboxPath.isEmpty() || QFileInfo::exists(sandboxPath))
        return sandboxPath;

    const auto home = QDir::homePath();
    if (!sandboxPath.startsWith(home + '/'))
        return sandboxPath;

    const auto rewritten = home + "/.var/app/"_L1 + appId + sandboxPath.sliced(home.size());
    if (QFileInfo::exists(rewritten))
        return rewritten;
    return sandboxPath;
}

QStringList Flatpak::prefixNeedles(const QString &appId, const QString &sandboxPrefix, const QString &hostPrefix)
{
    QStringList needles;
    const auto add = [&needles](const QString &path) {
        if (!path.isEmpty() && !needles.contains(path))
            needles << path;
    };
    add(sandboxPrefix);
    add(hostPrefix);

    const auto home = QDir::homePath();
    const auto marker = "/.var/app/"_L1 + appId;
    for (const auto &path : {sandboxPrefix, hostPrefix})
    {
        if (const auto at = path.indexOf(marker); at >= 0)
            add(home + path.sliced(at + marker.size()));
        else if (path.startsWith(home + '/'))
            add(home + marker + path.sliced(home.size()));
    }
    return needles;
}

QString Flatpak::stageTree(const QString &appId, const QString &sourceDir)
{
    const QFileInfo source{QDir::cleanPath(sourceDir)};
    if (appId.isEmpty() || !source.isDir() || source.fileName().isEmpty())
        return {};

    const auto relative = source.dir().dirName() + '/' + source.fileName();
    const auto hostDest = QDir::homePath() + "/.var/app/"_L1 + appId + "/.local/share/kaon/staged/"_L1 + relative;
    if (!QDir{}.mkpath(hostDest))
    {
        qCWarning(FlatpakLog) << "Could not create" << hostDest;
        return {};
    }

    if (!copyUpdated(source.absoluteFilePath(), hostDest))
        return {};
    // --persist=. mounts ~/.var/app/<id> as $HOME, so this host directory is
    // $HOME/.local/share/kaon/staged/... inside the sandbox.
    return QDir::homePath() + "/.local/share/kaon/staged/"_L1 + relative;
}

qint64 Flatpak::findGamePid(const QStringList &needles)
{
    QStringList useful;
    for (const auto &needle : needles)
        if (!needle.isEmpty())
            useful << needle;
    if (useful.isEmpty())
        return 0;

    qint64 best = 0;
    int bestScore = 0;
    const auto entries = QDir{"/proc"_L1}.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const auto &name : entries)
    {
        bool ok = false;
        const auto pid = name.toLongLong(&ok);
        if (!ok || pid <= 1)
            continue;

        QFile cgroup{"/proc/"_L1 + name + "/cgroup"_L1};
        if (!cgroup.open(QIODevice::ReadOnly))
            continue;
        const auto cgroupText = cgroup.readAll();
        if (!cgroupText.contains("flatpak"))
            continue;

        QFile environFile{"/proc/"_L1 + name + "/environ"_L1};
        if (!environFile.open(QIODevice::ReadOnly))
            continue;
        const auto environ = environFile.read(256 * 1024);
        QByteArray cmdline;
        QFile cmdlineFile{"/proc/"_L1 + name + "/cmdline"_L1};
        if (cmdlineFile.open(QIODevice::ReadOnly))
            cmdline = cmdlineFile.readAll();

        // The launcher UI can mention a prefix in its own files, and pressure-vessel starts
        // before wineserver is ready. Wait for a wine process or a process with WINEPREFIX set.
        const bool isWineBinary =
            cmdline.contains("wineserver") || cmdline.contains("wine64") || cmdline.contains("wine-preloader");
        const bool wineProcess = isWineBinary || environ.contains("WINEPREFIX=");
        if (!wineProcess)
            continue;

        int score = 0;
        const auto blob = environ + '\0' + cmdline;
        for (const auto &needle : useful)
            if (blobContainsPath(blob, needle.toUtf8()))
                score += 2;
        if (score == 0)
            continue;
        if (isWineBinary)
            score += 10;
        if (score > bestScore || (score == bestScore && pid > best))
        {
            bestScore = score;
            best = pid;
        }
    }
    return best;
}
