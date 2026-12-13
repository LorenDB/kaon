#include "CustomUEVR.h"

#include <algorithm>

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUuid>

#include "Aptabase.h"
#include "Dotnet.h"
#include "GameStatus.h"
#include "UevrPlugins.h"
#include "UevrProfiles.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(CustomUEVRLog, "uevr.custom")

namespace
{
    const auto MetadataFile = "kaon-custom-uevr.json"_L1;

    // Known injector executable names used by UEVR and community forks, in preference order.
    const QStringList KnownExecutables{
        "UEVRInjector.exe"_L1,
        "UEVRInjectorCLI.exe"_L1,
        "UEVR.exe"_L1,
        "UEVR-nightly.exe"_L1,
        "UEVRFrontend.exe"_L1,
        "UnrealVRInjector.exe"_L1,
    };

    QString canonicalDir(const QString &path)
    {
        const auto canon = QFileInfo{path}.canonicalFilePath();
        return canon.isEmpty() ? QDir::cleanPath(QFileInfo{path}.absoluteFilePath()) : canon;
    }

    // Standard shared directories that should never be copied wholesale into Kaon's data folder.
    QSet<QString> protectedDirectories()
    {
        QSet<QString> dirs;
        for (const auto loc : {QStandardPaths::HomeLocation,
                               QStandardPaths::DownloadLocation,
                               QStandardPaths::DesktopLocation,
                               QStandardPaths::DocumentsLocation,
                               QStandardPaths::TempLocation,
                               QStandardPaths::MusicLocation,
                               QStandardPaths::PicturesLocation,
                               QStandardPaths::MoviesLocation,
                               QStandardPaths::ApplicationsLocation})
        {
            for (const auto &p : QStandardPaths::standardLocations(loc))
                if (!p.isEmpty())
                    dirs.insert(canonicalDir(p));
        }
        for (const auto &sys : {"/"_L1, "/tmp"_L1, "/usr"_L1, "/usr/bin"_L1, "/bin"_L1, "/opt"_L1})
            dirs.insert(canonicalDir(sys));
        return dirs;
    }

    QString sanitizeFolderName(QString name)
    {
        name = name.trimmed();
        for (const QChar c : {'/', '\\', ':', '*', '?', '"', '<', '>', '|'})
            name.replace(c, '-'_L1);
        while (name.startsWith('.'_L1))
            name.remove(0, 1);
        name = name.trimmed();
        if (name.isEmpty())
            return "custom-uevr"_L1;
        return name;
    }

    QString uniqueFolderName(const QString &basePath, const QString &preferred)
    {
        const auto slug = sanitizeFolderName(preferred);
        if (!QFileInfo::exists(basePath + '/' + slug))
            return slug;
        for (int i = 2; i < 10000; ++i)
        {
            const auto candidate = "%1-%2"_L1.arg(slug).arg(i);
            if (!QFileInfo::exists(basePath + '/' + candidate))
                return candidate;
        }
        return slug + '-' + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    }

    int stableIdForFolder(const QString &dirName)
    {
        const auto hash = QCryptographicHash::hash(dirName.toUtf8(), QCryptographicHash::Sha256);
        const quint32 raw = (static_cast<quint32>(static_cast<unsigned char>(hash[0])) << 24) |
                            (static_cast<quint32>(static_cast<unsigned char>(hash[1])) << 16) |
                            (static_cast<quint32>(static_cast<unsigned char>(hash[2])) << 8) |
                            static_cast<quint32>(static_cast<unsigned char>(hash[3]));
        // Stay positive and away from small sequential ids (1, 2, 3...) written by Kaon.
        return static_cast<int>((raw & 0x3fffffffu) + 100000u);
    }

    bool isSafeRelativePath(const QString &relPath)
    {
        if (relPath.isEmpty() || QDir::isAbsolutePath(relPath))
            return false;
        const auto parts = relPath.split('/'_L1);
        for (const auto &part : parts)
            if (part.isEmpty() || part == "."_L1 || part == ".."_L1)
                return false;
        return !relPath.contains('\\'_L1);
    }

    // Searches one directory for a known UEVR executable name, then *uevr*.exe.
    QString findKnownExecutableInLevel(const QDir &dir)
    {
        const auto files = dir.entryList(QDir::Files | QDir::Readable, QDir::Name);
        for (const auto &known : KnownExecutables)
        {
            for (const auto &file : files)
                if (file.compare(known, Qt::CaseInsensitive) == 0)
                    return file;
        }
        for (const auto &file : files)
            if (file.endsWith(".exe"_L1, Qt::CaseInsensitive) && file.contains("uevr"_L1, Qt::CaseInsensitive))
                return file;
        return {};
    }

    // Detects a UEVR executable in a folder a user dropped into uevr-custom/ by hand.
    QString detectExecutableInDir(const QString &dirPath)
    {
        const QDir dir{dirPath};
        if (const auto top = findKnownExecutableInLevel(dir); !top.isEmpty())
            return top;

        // Many zips extract with a single wrapper directory inside the drop folder.
        const auto subdirs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        if (subdirs.size() == 1)
        {
            const auto nested = findKnownExecutableInLevel(QDir{dir.filePath(subdirs.constFirst())});
            if (!nested.isEmpty())
                return subdirs.constFirst() + '/' + nested;
        }

        // Fall back to a single .exe at the top level when a fork renamed its injector.
        QStringList exes;
        for (const auto &file : dir.entryList(QDir::Files | QDir::Readable, QDir::Name))
            if (file.endsWith(".exe"_L1, Qt::CaseInsensitive))
                exes << file;
        if (exes.size() == 1)
            return exes.constFirst();

        return {};
    }

    bool copyDirectoryContents(const QString &sourceRoot, const QString &destRoot, const QString &relPrefix, QString *error)
    {
        const QDir src{relPrefix.isEmpty() ? sourceRoot : sourceRoot + '/' + relPrefix};
        const QString destPath = relPrefix.isEmpty() ? destRoot : destRoot + '/' + relPrefix;
        if (!QDir{}.mkpath(destPath))
        {
            *error = "Kaon couldn't create the custom UEVR folder."_L1;
            return false;
        }

        const auto entries = src.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
        for (const auto &entry : entries)
        {
            const auto name = entry.fileName();
            const auto rel = relPrefix.isEmpty() ? name : relPrefix + '/' + name;

            // Skip any previous Kaon metadata so the newly installed copy gets fresh metadata.
            if (relPrefix.isEmpty() && name == MetadataFile)
                continue;

            // Never follow directory symlinks to avoid symlink loops or pulling in unrelated trees.
            if (entry.isSymLink() && entry.isDir())
                continue;

            if (entry.isDir())
            {
                if (!copyDirectoryContents(sourceRoot, destRoot, rel, error))
                    return false;
            }
            else if (entry.isFile())
            {
                const auto targetFile = destRoot + '/' + rel;
                if (!QFile::copy(entry.absoluteFilePath(), targetFile))
                {
                    *error = "Kaon couldn't copy %1 into its custom UEVR folder."_L1.arg(rel);
                    return false;
                }
            }
        }
        return true;
    }
} // namespace

CustomUEVR::CustomUEVR(QObject *parent)
    : Mod{parent}
{
    QTimer::singleShot(0, this, [this] {
        QDir{}.mkpath(basePath());
        scanInstalledBuilds();
        watchCustomFolder();
    });
}

CustomUEVR *CustomUEVR::instance()
{
    static auto u = new CustomUEVR;
    return u;
}

CustomUEVR *CustomUEVR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QString CustomUEVR::info() const
{
    return "Install your own UEVR build or community fork from disk, or drop extracted UEVR folders directly into "
           "Kaon's custom UEVR folder (%1). Kaon copies installed builds into that folder and launches them the same "
           "way as stock UEVR."_L1.arg(basePath());
}

const QLoggingCategory &CustomUEVR::logger() const
{
    return CustomUEVRLog();
}

QList<Mod *> CustomUEVR::dependencies() const
{
    return {Dotnet::instance()};
}

bool CustomUEVR::isInstalledForGame(const Game *) const
{
    return currentRelease() && currentRelease()->downloaded();
}

QString CustomUEVR::configFileForGame(const Game *game) const
{
    return UevrProfiles::configFile(game);
}

QString CustomUEVR::releaseTitle(const ModRelease *release) const
{
    return release ? release->name() : QString{};
}

QString CustomUEVR::basePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + '/' + settingsGroup();
}

void CustomUEVR::refreshReleases()
{
    scanInstalledBuilds();
}

QString CustomUEVR::urlToLocalPath(const QUrl &url) const
{
    return url.isLocalFile() ? url.toLocalFile() : url.toString();
}

QString CustomUEVR::suggestedName(const QString &executablePath) const
{
    const auto trimmed = executablePath.trimmed();
    if (trimmed.isEmpty())
        return {};
    const QFileInfo fi{trimmed};
    const auto parentDir = fi.absoluteDir();
    const auto parentName = parentDir.dirName();
    if (!parentName.isEmpty() && !protectedDirectories().contains(canonicalDir(parentDir.absolutePath())))
        return parentName;
    return fi.completeBaseName();
}

QString CustomUEVR::installCustomBuild(const QString &name, const QString &executablePath)
{
    const auto trimmedName = name.trimmed();
    if (trimmedName.isEmpty())
        return "Enter a name for this UEVR build."_L1;

    const auto localPath = executablePath.trimmed().startsWith("file://"_L1) ? QUrl{executablePath.trimmed()}.toLocalFile() :
                                                                               executablePath.trimmed();
    const QFileInfo exeInfo{localPath};
    if (localPath.isEmpty() || !exeInfo.exists() || !exeInfo.isFile())
        return "Kaon couldn't find that executable."_L1;

    scanInstalledBuilds();

    for (const auto &existing : std::as_const(m_entries))
    {
        if (existing.name.compare(trimmedName, Qt::CaseInsensitive) == 0)
            return "A custom UEVR named \"%1\" is already installed."_L1.arg(trimmedName);
    }

    const auto sourceDir = exeInfo.absoluteDir();
    const auto canonicalSource = canonicalDir(sourceDir.absolutePath());
    const auto base = basePath();
    if (!QDir{}.mkpath(base))
        return "Kaon couldn't create its custom UEVR folder."_L1;
    const auto canonicalBase = canonicalDir(base);

    if (sourceDir.isRoot() || canonicalBase.startsWith(canonicalSource + '/'))
        return "Put this UEVR build in its own subfolder before installing so Kaon doesn't copy unrelated files."_L1;
    if (canonicalSource == canonicalBase || canonicalSource.startsWith(canonicalBase + '/'))
        return "That executable is already inside Kaon's custom UEVR folder."_L1;
    if (protectedDirectories().contains(canonicalSource))
        return "Put this UEVR build in its own subfolder before installing so Kaon doesn't copy unrelated files from "
               "%1."_L1.arg(sourceDir.dirName());

    m_modifying = true;
    const auto cleanupGuard = qScopeGuard([this] {
        m_modifying = false;
        if (m_rescanTimer)
            m_rescanTimer->stop();
    });

    const auto stagingDir = base + "/.staging-"_L1 + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString error;
    if (!copyDirectoryContents(sourceDir.absolutePath(), stagingDir, {}, &error))
    {
        QDir{stagingDir}.removeRecursively();
        return error;
    }

    if (!QFileInfo{stagingDir + '/' + exeInfo.fileName()}.isFile())
    {
        QDir{stagingDir}.removeRecursively();
        return "Kaon couldn't copy %1 into its custom UEVR folder."_L1.arg(exeInfo.fileName());
    }

    int nextId = 1;
    while (m_entries.contains(nextId))
        ++nextId;

    const auto now = QDateTime::currentDateTimeUtc();
    QJsonObject meta;
    meta["id"_L1] = nextId;
    meta["name"_L1] = trimmedName;
    meta["executable"_L1] = exeInfo.fileName();
    meta["installedAt"_L1] = now.toString(Qt::ISODate);

    QSaveFile metaFile{stagingDir + '/' + MetadataFile};
    const auto payload = QJsonDocument{meta}.toJson(QJsonDocument::Indented);
    if (!metaFile.open(QIODevice::WriteOnly) || metaFile.write(payload) != payload.size() || !metaFile.commit())
    {
        QDir{stagingDir}.removeRecursively();
        return "Kaon couldn't save metadata for this custom UEVR build."_L1;
    }

    const auto folderName = uniqueFolderName(base, trimmedName);
    const auto targetDir = base + '/' + folderName;
    if (!QDir{}.rename(stagingDir, targetDir))
    {
        QDir{stagingDir}.removeRecursively();
        return "Kaon couldn't move the custom UEVR build into place."_L1;
    }

    qCInfo(CustomUEVRLog) << "Installed custom UEVR" << trimmedName << "from" << exeInfo.absoluteFilePath() << "to"
                          << targetDir;
    Aptabase::instance()->track("install-custom-uevr"_L1, {{"executable"_L1, exeInfo.fileName()}});

    scanInstalledBuilds(nextId);
    return {};
}

void CustomUEVR::openCustomFolder()
{
    const auto dir = basePath();
    if (dir.isEmpty() || !QDir{}.mkpath(dir) || !QDesktopServices::openUrl(QUrl::fromLocalFile(dir)))
    {
        qCWarning(CustomUEVRLog) << "Could not open custom UEVR folder:" << dir;
        emit GameStatus::instance()
            -> actionFailed("Couldn't open the custom UEVR folder"_L1, "Kaon stores custom UEVR builds in %1."_L1.arg(dir));
        return;
    }
    emit GameStatus::instance() -> noticed("Opened Kaon's custom UEVR folder"_L1);
}

void CustomUEVR::downloadRelease(ModRelease *) {}

void CustomUEVR::deleteRelease(ModRelease *release)
{
    if (!release)
        return;

    const auto it = m_entries.constFind(release->id());
    if (it == m_entries.cend())
        return;

    m_modifying = true;
    const auto cleanupGuard = qScopeGuard([this] {
        m_modifying = false;
        if (m_rescanTimer)
            m_rescanTimer->stop();
    });

    const auto targetDir = basePath() + '/' + it->dirName;
    qCInfo(CustomUEVRLog) << "Deleting custom UEVR" << it->name << "at" << targetDir;
    if (!QDir{targetDir}.removeRecursively())
    {
        qCWarning(CustomUEVRLog) << "Failed to remove custom UEVR directory:" << targetDir;
        emit GameStatus::instance()
            -> actionFailed("Couldn't delete %1"_L1.arg(it->name), "Kaon couldn't remove %1."_L1.arg(targetDir));
        return;
    }

    scanInstalledBuilds();
}

QStringList CustomUEVR::installedPlugins(Game *game)
{
    return UevrPlugins::installedPluginNames(game);
}

QString CustomUEVR::installPlugin(Game *game, const QUrl &source)
{
    const auto error = UevrPlugins::installPlugin(game, source);
    if (!error.isEmpty())
        return error;
    Aptabase::instance()->track("install-custom-uevr-plugin"_L1, {{"game"_L1, game ? game->name() : QString{}}});
    emit installedInGameChanged(game);
    return {};
}

QString CustomUEVR::removePlugin(Game *game, const QString &fileName)
{
    const auto error = UevrPlugins::removePlugin(game, fileName);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString CustomUEVR::pluginHoldReason(Game *game)
{
    return UevrPlugins::manageHoldReason(game);
}

QString CustomUEVR::profileName(Game *game)
{
    return UevrProfiles::installedProfileName(game);
}

bool CustomUEVR::profileHasDll(const QUrl &source)
{
    const auto local = source.isLocalFile() ? source.toLocalFile() : source.toString();
    return UevrProfiles::zipContainsDll(local);
}

QString CustomUEVR::importProfile(Game *game, const QUrl &source)
{
    const auto error = UevrProfiles::importProfile(game, source, settingsGroup());
    if (!error.isEmpty())
        return error;
    Aptabase::instance()->track("import-custom-uevr-profile"_L1, {{"game"_L1, game ? game->name() : QString{}}});
    emit installedInGameChanged(game);
    return {};
}

QString CustomUEVR::removeProfile(Game *game)
{
    const auto error = UevrProfiles::removeProfile(game);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString CustomUEVR::profileHoldReason(Game *game)
{
    return UevrProfiles::manageHoldReason(game);
}

void CustomUEVR::launchModImpl(Game *game)
{
    const auto exe = injectorPath(currentRelease());
    if (exe.isEmpty() || !QFileInfo::exists(exe))
    {
        qCWarning(CustomUEVRLog) << "Custom UEVR executable missing:" << exe;
        return;
    }
    Wine::instance()->runInWine(currentRelease()->name(), game, exe, true);
}

void CustomUEVR::autoLaunchImpl(Game *game)
{
    const auto exe = injectorPath(currentRelease());
    if (exe.isEmpty() || !QFileInfo::exists(exe))
    {
        qCWarning(CustomUEVRLog) << "Custom UEVR executable missing:" << exe;
        return;
    }
    const auto stems = UevrPlugins::exeStems(game);
    const QStringList args = stems.isEmpty() ? QStringList{} : QStringList{"--attach="_L1 + stems.constFirst()};
    Wine::instance()->runInWine(currentRelease()->name(), game, exe, args, {}, {}, true);
}

QString CustomUEVR::injectorPath(const ModRelease *release) const
{
    if (!release)
        return {};
    const auto it = m_entries.constFind(release->id());
    if (it == m_entries.cend())
        return {};
    return basePath() + '/' + it->dirName + '/' + it->executableRelPath;
}

void CustomUEVR::scanInstalledBuilds(int selectId)
{
    const QDir base{basePath()};
    QHash<int, BuildEntry> scanned;
    QSet<int> usedIds;

    if (base.exists())
    {
        const auto dirs = base.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const auto &dirName : dirs)
        {
            if (dirName.startsWith('.'_L1))
                continue;

            const auto dirPath = base.filePath(dirName);
            BuildEntry entry;
            entry.dirName = dirName;

            bool loadedMeta = false;
            if (QFile metaFile{dirPath + '/' + MetadataFile}; metaFile.open(QIODevice::ReadOnly))
            {
                const auto doc = QJsonDocument::fromJson(metaFile.readAll());
                if (doc.isObject())
                {
                    const auto obj = doc.object();
                    const auto relExe = obj["executable"_L1].toString();
                    const auto savedName = obj["name"_L1].toString().trimmed();
                    const auto savedId = obj["id"_L1].toInt();
                    if (isSafeRelativePath(relExe) && QFileInfo{dirPath + '/' + relExe}.isFile())
                    {
                        entry.id = savedId > 0 ? savedId : stableIdForFolder(dirName);
                        entry.name = savedName.isEmpty() ? dirName : savedName;
                        entry.executableRelPath = relExe;
                        entry.timestamp = QDateTime::fromString(obj["installedAt"_L1].toString(), Qt::ISODate);
                        if (!entry.timestamp.isValid())
                            entry.timestamp = QFileInfo{dirPath}.lastModified();
                        loadedMeta = true;
                    }
                }
            }

            if (!loadedMeta)
            {
                const auto relExe = detectExecutableInDir(dirPath);
                if (relExe.isEmpty())
                    continue;
                entry.id = stableIdForFolder(dirName);
                entry.name = dirName;
                entry.executableRelPath = relExe;
                entry.timestamp = QFileInfo{dirPath}.lastModified();
            }

            while (usedIds.contains(entry.id) || entry.id <= 0)
                ++entry.id;
            usedIds.insert(entry.id);
            scanned.insert(entry.id, entry);
        }
    }

    if (scanned == m_entries && (selectId == 0 || (currentRelease() && currentRelease()->id() == selectId)))
        return;

    const qint64 currentId =
        selectId != 0 ? selectId : (currentRelease() ? currentRelease()->id() : m_lastCurrentReleaseId);

    QList<ModRelease *> parsed;
    parsed.reserve(scanned.size());
    ModRelease *newest = nullptr;
    for (auto it = scanned.cbegin(); it != scanned.cend(); ++it)
    {
        auto *release = new ModRelease{it->id, it->name, it->timestamp, false, false, true, {}, this};
        parsed.push_back(release);
        if (!newest || release->timestamp() > newest->timestamp())
            newest = release;
    }

    beginResetModel();
    for (const auto release : std::as_const(m_releases))
        release->deleteLater();
    m_releases = parsed;
    m_entries = scanned;
    endResetModel();

    if (m_releases.isEmpty())
    {
        clearCurrentRelease();
        return;
    }

    setCurrentRelease(releaseFromId(currentId) ? currentId : newest->id());
}

void CustomUEVR::watchCustomFolder()
{
    if (m_watcher)
        return;

    m_watcher = new QFileSystemWatcher{this};
    m_rescanTimer = new QTimer{this};
    m_rescanTimer->setSingleShot(true);
    m_rescanTimer->setInterval(300);
    connect(m_rescanTimer, &QTimer::timeout, this, [this] {
        if (!m_modifying)
            scanInstalledBuilds();
    });

    const auto dir = basePath();
    if (QDir{}.mkpath(dir))
        m_watcher->addPath(dir);

    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        if (!m_modifying)
            m_rescanTimer->start();
    });

    // Dropping a folder in from a file manager may finish copying after directoryChanged fired; check when Kaon regains
    // focus.
    if (qGuiApp)
    {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state == Qt::ApplicationActive && !m_modifying)
                scanInstalledBuilds();
        });
    }
}
