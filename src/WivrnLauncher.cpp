#include "WivrnLauncher.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QStandardPaths>

Q_LOGGING_CATEGORY(WivrnLog, "wivrn")

namespace
{
    QString currentExecutable()
    {
        // Inside an AppImage, applicationFilePath() is the temporary mount,
        // which is gone the next time WiVRn tries to launch Kaon.
        const QString appImage = qEnvironmentVariable("APPIMAGE");
        if (!appImage.isEmpty())
            return appImage;
        return QCoreApplication::applicationFilePath();
    }

    // Freedesktop Desktop Entry Exec quoting: percent signs double-escape field codes, and reserved
    // characters require double quotes with \ " ` $ escaped (plus desktop-file string backslash doubling).
    QString desktopExec(const QString &path)
    {
        static const QString reserved = " \t\n\"'\\><~|&;$*?()#`"_L1;
        bool needsQuote = false;
        for (const auto c : path)
        {
            if (reserved.contains(c))
            {
                needsQuote = true;
                break;
            }
        }
        QString out;
        out.reserve(path.size() + 4);
        if (needsQuote)
            out += u'"';
        for (const auto c : path)
        {
            if (c == u'%')
                out += "%%"_L1;
            else if (needsQuote && c == u'\\')
                out += "\\\\\\\\"_L1;
            else if (needsQuote && (c == u'"' || c == u'`' || c == u'$'))
            {
                out += "\\\\"_L1;
                out += c;
            }
            else
                out += c;
        }
        if (needsQuote)
            out += u'"';
        return out;
    }

    bool advertisesKaon(const QString &path)
    {
        QFile file{path};
        if (!file.open(QIODevice::ReadOnly))
            return false;
        const auto text = QString::fromUtf8(file.readAll());
        if (!text.contains("X-WiVRn-VR"_L1))
            return false;
        return text.contains("Name=Kaon"_L1) || text.contains("dev.lorendb.kaon"_L1);
    }

    bool execMatches(const QString &path, const QString &executable)
    {
        QFile file{path};
        if (!file.open(QIODevice::ReadOnly))
            return false;
        const auto expected = "Exec="_L1 + desktopExec(executable);
        const auto lines = QString::fromUtf8(file.readAll()).split('\n'_L1);
        for (const auto &line : lines)
            if (line.trimmed() == expected)
                return true;
        return false;
    }

    void installIcon()
    {
        const QString iconDir =
            QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/icons/hicolor/scalable/apps"_L1;
        const QString iconPath = iconDir + "/kaon.svg"_L1;
        if (QFile::exists(iconPath))
            return;
        QFile source{":/qt/qml/dev/lorendb/kaon/qml/icons/kaon.svg"_L1};
        if (!source.open(QIODevice::ReadOnly))
            return;
        QDir{}.mkpath(iconDir);
        QFile destination{iconPath};
        if (!destination.open(QIODevice::WriteOnly))
            return;
        destination.write(source.readAll());
    }
} // namespace

void ensureWivrnLauncherEntry()
{
    const QString executable = currentExecutable();
    const QString userDir = QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
    const QString userFile = userDir + "/dev.lorendb.kaon.desktop"_L1;

    const auto dirs = QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
    for (const auto &dir : dirs)
    {
        QDir folder{dir};
        const auto names = folder.entryList(QStringList{"*kaon*.desktop"_L1}, QDir::Files);
        for (const auto &name : names)
        {
            const QString path = folder.filePath(name);
            if (QFileInfo{path} == QFileInfo{userFile})
                continue;
            // A system package (or another install) already registers Kaon
            // with WiVRn. A second user file would show up twice.
            if (advertisesKaon(path))
                return;
        }
    }

    if (advertisesKaon(userFile) && execMatches(userFile, executable))
        return;

    if (!QDir{}.mkpath(userDir))
    {
        qCWarning(WivrnLog) << "Could not create" << userDir;
        return;
    }

    QSaveFile file{userFile};
    if (!file.open(QIODevice::WriteOnly))
    {
        qCWarning(WivrnLog) << "Could not write the WiVRn launcher entry:" << file.errorString();
        return;
    }
    const auto text = QStringLiteral("[Desktop Entry]\n"
                                     "Name=Kaon\n"
                                     "Exec=%1\n"
                                     "Icon=kaon\n"
                                     "Comment=Use UEVR with Steam games via Proton\n"
                                     "GenericName=Kaon\n"
                                     "Terminal=false\n"
                                     "Type=Application\n"
                                     "Categories=Game;X-WiVRn-VR;\n")
                          .arg(desktopExec(executable));
    const auto bytes = text.toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit())
    {
        qCWarning(WivrnLog) << "Could not commit the WiVRn launcher entry:" << file.errorString();
        return;
    }
    installIcon();
    qCInfo(WivrnLog) << "Wrote" << userFile << "so Kaon shows up in the WiVRn launcher";
}
