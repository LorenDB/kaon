#include "CyberpunkVR.h"

#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QVersionNumber>
#include <QtConcurrentRun>

#include "Aptabase.h"
#include "Archive.h"
#include "GamesFilterModel.h"
#include "WinePrefix.h"

Q_LOGGING_CATEGORY(CyberpunkVRLog, "cyberpunkvr")

namespace
{
    const auto SteamAppId = "1091500"_L1;

    // Cyberpunk 2077's game root (the folder holding bin/, archive/, and r6/). Works for Steam, Heroic (GOG/Epic),
    // Epic, and hand-added installs whether the launch executable is REDprelauncher.exe or bin/x64/Cyberpunk2077.exe.
    QString cyberpunkGameRoot(const Game *game)
    {
        if (!game)
            return {};

        if (const auto dir = QDir::cleanPath(game->installDir()); !dir.isEmpty())
        {
            if (QFileInfo::exists(Game::resolveWindowsPath(dir, "bin/x64/Cyberpunk2077.exe"_L1)))
                return dir;
        }

        for (const auto &exe : game->executables())
        {
            if (exe.executable.isEmpty())
                continue;
            const QFileInfo fi{exe.executable};
            if (fi.fileName().compare("Cyberpunk2077.exe"_L1, Qt::CaseInsensitive) != 0)
                continue;
            QDir dir = fi.dir();
            if (dir.dirName().compare("x64"_L1, Qt::CaseInsensitive) == 0 && dir.cdUp() &&
                dir.dirName().compare("bin"_L1, Qt::CaseInsensitive) == 0 && dir.cdUp())
                return QDir::cleanPath(dir.absolutePath());
        }

        return {};
    }

    QVariantMap hint(const QString &key, const QString &title, const QString &detail, const QString &state)
    {
        return {{"key"_L1, key}, {"title"_L1, title}, {"detail"_L1, detail}, {"state"_L1, state}};
    }

    void removeEmptyParents(const QStringList &files, const QString &stopAt)
    {
        QStringList dirs;
        const auto root = QDir::cleanPath(stopAt);
        for (const auto &file : files)
        {
            if (file.isEmpty())
                continue;
            if (file.endsWith('/'_L1))
            {
                const auto clean = QDir::cleanPath(file);
                if (!root.isEmpty() && clean.startsWith(root + '/'_L1) && !dirs.contains(clean))
                    dirs << clean;
                continue;
            }
            for (auto dir = QFileInfo{file}.absolutePath();
                 !root.isEmpty() && dir.startsWith(root + '/'_L1) && !dirs.contains(dir);
                 dir = QFileInfo{dir}.absolutePath())
                dirs << dir;
        }

        std::sort(dirs.begin(), dirs.end(), [](const auto &l, const auto &r) { return l.count('/'_L1) > r.count('/'_L1); });
        for (const auto &dir : std::as_const(dirs))
        {
            if (QDir d{dir}; d.exists() && d.isEmpty())
                d.rmdir(dir);
        }
    }
} // namespace

CyberpunkVR *CyberpunkVR::instance()
{
    static auto mod = new CyberpunkVR;
    return mod;
}

CyberpunkVR *CyberpunkVR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QString CyberpunkVR::info() const
{
    return "Requires Cyberpunk 2077 2.5 and an OpenXR runtime started before the game. Releases from 0.2.5 onward are "
           "self-contained and need no other mods (RED4ext, CET, etc.). Restart the game once after the first launch "
           "with the mod so its config files and VR preset finish setting up. Settings overlay: F10 or Insert; "
           "recenter: F7; VR menu: hold both thumbsticks."_L1;
}

QString CyberpunkVR::launchOptions() const
{
    // bin/x64/powrprof.dll is the port's own loader proxy, which hooks Cyberpunk2077.exe at WinMain to load
    // cyberpunkvrport/cyberpunkvrport.dll. Wine ships a builtin powrprof.dll, so Proton needs powrprof=n,b to load
    // the mod's copy first (and still fall back to builtin after uninstall).
    return "WINEDLLOVERRIDES=\"powrprof=n,b\" %command%"_L1;
}

const QLoggingCategory &CyberpunkVR::logger() const
{
    return CyberpunkVRLog();
}

bool CyberpunkVR::targetsGame(const Game *game) const
{
    if (!game)
        return false;
    if (game->store() == Game::Store::Steam && game->id() == SteamAppId)
        return true;
    return !cyberpunkGameRoot(game).isEmpty();
}

QStringList CyberpunkVR::proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const
{
    Q_UNUSED(exe)
    const auto root = cyberpunkGameRoot(game);
    if (root.isEmpty())
        return {};
    return {QFileInfo{Game::resolveWindowsPath(root, "bin/x64/powrprof.dll"_L1)}.absoluteFilePath()};
}

bool CyberpunkVR::isInstalledForGame(const Game *game) const
{
    // Background extraction writes powrprof.dll and cyberpunkvrport.dll before the rest of the archive finishes.
    if (!game || isBusyForGame(game))
        return false;

    const auto root = cyberpunkGameRoot(game);
    if (root.isEmpty())
        return false;
    const auto plugin = Game::resolveWindowsPath(root, "cyberpunkvrport/cyberpunkvrport.dll"_L1);
    const auto loader = Game::resolveWindowsPath(root, "bin/x64/powrprof.dll"_L1);
    return QFileInfo::exists(plugin) && QFileInfo::exists(loader);
}

QString CyberpunkVR::installHoldReason(const Game *game) const
{
    if (!game || !targetsGame(game))
        return {};
    if (cyberpunkGameRoot(game).isEmpty())
        return "Kaon couldn't find bin/x64/Cyberpunk2077.exe in this game folder."_L1;
    return {};
}

QMap<int, Game::LaunchOption> CyberpunkVR::acceptableInstallCandidates(const Game *game) const
{
    if (!targetsGame(game))
        return {};

    QMap<int, Game::LaunchOption> options;
    const auto executables = game->executables();
    for (auto it = executables.cbegin(); it != executables.cend(); ++it)
    {
        const auto &exe = it.value();
        if (!supportsPlatform(exe.platform) || !QFileInfo::exists(exe.executable))
            continue;
        options.insert(it.key(), exe);
    }
    return options;
}

QList<Game::LaunchOption> CyberpunkVR::preferredInstallCandidates(const Game *game,
                                                                  const QList<Game::LaunchOption> &all) const
{
    // Steam and GOG often list both REDprelauncher.exe and bin/x64/Cyberpunk2077.exe. Both install into the same
    // game root, so there is nothing for the player to pick between.
    Q_UNUSED(game)
    return all.isEmpty() ? all : QList<Game::LaunchOption>{all.constFirst()};
}

QString CyberpunkVR::configFileForGame(const Game *game) const
{
    if (!isInstalledForGame(game))
        return {};
    const auto root = cyberpunkGameRoot(game);
    if (root.isEmpty())
        return {};
    const auto path = Game::resolveWindowsPath(root, "cyberpunkvrport/config/vrport.ini"_L1);
    return QFileInfo::exists(path) ? path : QString{};
}

QVariantList CyberpunkVR::softHints(const Game *game) const
{
    QVariantList out;
    if (!game)
        return out;

    const auto root = cyberpunkGameRoot(game);
    if (root.isEmpty())
        return out;

    if (QFileInfo::exists(Game::resolveWindowsPath(root, "bin/x64/dxgi.dll"_L1)))
    {
        out << hint("cyberpunkDxgiConflict"_L1,
                    "Conflicting dxgi.dll"_L1,
                    "Found bin/x64/dxgi.dll in this game. Cyberpunk VR Port warns that another DXGI proxy (such as "
                    "OptiScaler, VR Performance Toolkit, or another VR mod) fights over the same engine hooks. "
                    "Disable or move it before launching."_L1,
                    "warn"_L1);
    }

    if (isInstalledForGame(game) &&
        !QFileInfo::exists(Game::resolveWindowsPath(root, "cyberpunkvrport/config/vrport.ini"_L1)))
    {
        out << hint("cyberpunkFirstLaunch"_L1,
                    "Restart after first launch"_L1,
                    "Start your OpenXR runtime, launch Cyberpunk 2077 once so the port creates its config files and "
                    "applies its VR preset, then restart the game. VR is active from the second launch."_L1,
                    "warn"_L1);
    }

    return out;
}

bool CyberpunkVR::isThisFileTheActualModDownload(const QString &file) const
{
    // Releases prior to 0.2.5 required external RED4ext (and older ones required CET, redscript, etc.).
    // Only offer self-contained 0.2.5+ builds that ship their own powrprof.dll loader.
    static const QRegularExpression pattern{R"(^CyberpunkVRPort-(\d+\.\d+\.\d+(?:\.\d+)?)(?:-[A-Za-z0-9.-]+)?\.zip$)"_L1,
                                            QRegularExpression::CaseInsensitiveOption};
    if (file.contains("symbol"_L1, Qt::CaseInsensitive))
        return false;
    const auto match = pattern.match(file);
    if (!match.hasMatch())
        return false;

    const auto versionText = match.captured(1);
    // 0.2.45 was published before 0.2.5 as a hotfix to 0.2.4 and still requires RED4ext, even though QVersionNumber
    // parses 45 > 5.
    if (versionText == "0.2.45"_L1)
        return false;

    const auto version = QVersionNumber::fromString(versionText);
    return !version.isNull() && version >= QVersionNumber{0, 2, 5};
}

void CyberpunkVR::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    if (!game)
        return;
    if (isBusyForGame(game))
        return;
    if (WinePrefix::inUse(game))
    {
        fail("Quit %1 before installing %2."_L1.arg(game->name(), displayName()));
        return;
    }

    const auto installDir = cyberpunkGameRoot(game);
    if (installDir.isEmpty())
    {
        fail("Kaon couldn't find bin/x64/Cyberpunk2077.exe in %1."_L1.arg(game->name()));
        return;
    }

    const auto release = currentRelease();
    if (!release || release->assets().isEmpty())
    {
        fail("%1 has no version to install yet."_L1.arg(displayName()));
        return;
    }
    const auto asset = chooseAssetToInstall(game, exe);
    if (asset.id < 0)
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

    // The archive is ~500 MB. Unpack off the UI thread so the window stays responsive while unzip runs.
    const auto settingsId = game->settingsId();
    const auto gameName = game->name();
    const auto store = static_cast<int>(game->store());
    const auto releaseId = release->id();
    const auto releaseName = release->name();

    QSettings snapshot;
    snapshot.beginGroup(settingsGroup());
    snapshot.beginGroup(settingsId);
    const auto priorFiles = snapshot.value("installedFiles"_L1).toStringList();

    const QPointer<Game> guard{game};
    setBusyForGame(game, true);

    (void)QtConcurrent::run(
        [this, guard, archive, installDir, priorFiles, store, settingsId, gameName, releaseId, releaseName] {
            const auto done = [this, guard, store, settingsId, gameName, releaseId, releaseName](
                                  bool ok, const QString &error, const QStringList &installedFiles) {
                QMetaObject::invokeMethod(
                    this,
                    [this, guard, store, settingsId, gameName, releaseId, releaseName, ok, error, installedFiles] {
                        finishInstall(guard, store, settingsId, gameName, releaseId, releaseName, ok, error, installedFiles);
                    },
                    Qt::QueuedConnection);
            };

            QString error;
            QStringList names;
            if (!Archive::list(archive, &names, &error))
            {
                done(false, error, {});
                return;
            }

            // Record which archive targets did not already exist so a failed/partial extraction can roll them back.
            QStringList candidatePaths;
            QStringList newlyCreated;
            for (const auto &rawName : std::as_const(names))
            {
                const auto name = QString{rawName}.replace('\\'_L1, '/'_L1);
                if (name.isEmpty() || name.startsWith('/'_L1) || name.split('/'_L1).contains(".."_L1))
                {
                    qCWarning(CyberpunkVRLog) << "Ignoring" << rawName << "in" << archive;
                    continue;
                }
                const auto full = installDir + '/'_L1 + name;
                candidatePaths << full;
                if (!name.endsWith('/'_L1) && !QFileInfo::exists(full))
                    newlyCreated << full;
            }

            const auto rollbackNew = [&newlyCreated, &installDir] {
                for (const auto &file : std::as_const(newlyCreated))
                    if (QFileInfo::exists(file))
                        QFile::remove(file);
                removeEmptyParents(newlyCreated, installDir);
            };

            if (!Archive::extract(archive, installDir, &error))
            {
                rollbackNew();
                done(false, error, {});
                return;
            }

            const auto plugin = Game::resolveWindowsPath(installDir, "cyberpunkvrport/cyberpunkvrport.dll"_L1);
            const auto loader = Game::resolveWindowsPath(installDir, "bin/x64/powrprof.dll"_L1);
            if (!QFileInfo::exists(plugin) || !QFileInfo::exists(loader))
            {
                rollbackNew();
                done(false,
                     "This download did not unpack cyberpunkvrport/cyberpunkvrport.dll and bin/x64/powrprof.dll."_L1,
                     {});
                return;
            }

            QSet<QString> installed{priorFiles.cbegin(), priorFiles.cend()};
            for (const auto &full : std::as_const(candidatePaths))
                installed.insert(full);
            installed.remove(QString{});
            done(true, {}, QStringList{installed.cbegin(), installed.cend()});
        });
}

void CyberpunkVR::finishInstall(const QPointer<Game> &guard,
                                int store,
                                const QString &settingsId,
                                const QString &gameName,
                                qint64 releaseId,
                                const QString &releaseName,
                                bool ok,
                                const QString &error,
                                const QStringList &installedFiles)
{
    setBusyForGame(store, settingsId, false);
    if (!ok)
    {
        fail(error);
        return;
    }

    Game *target = guard ? guard.data() : GamesFilterModel::instance()->gameByIdentity(store, settingsId);

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(settingsId);
    settings.setValue("installedFiles"_L1, installedFiles);
    settings.setValue("installedVersion"_L1, releaseId);

    Aptabase::instance()->track("install-"_L1 + settingsGroup(), {{"version"_L1, releaseName}, {"game"_L1, gameName}});
    qCInfo(CyberpunkVRLog) << "Installed" << releaseName << "for" << gameName;
    emit installedInGameChanged(target);
}

void CyberpunkVR::uninstallMod(Game *game)
{
    if (!game)
        return;
    if (isBusyForGame(game))
    {
        failUninstall("%1 is still installing for %2. Try again once it finishes."_L1.arg(displayName(), game->name()));
        return;
    }
    if (WinePrefix::inUse(game))
    {
        failUninstall("Quit %1 before uninstalling %2."_L1.arg(game->name(), displayName()));
        return;
    }

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    auto toRemove = settings.value("installedFiles"_L1).toStringList();

    const auto root = cyberpunkGameRoot(game);
    if (!root.isEmpty())
    {
        // Runtime files the plugin writes when Input Loader is present; not in the zip.
        for (const auto &runtimeFile :
             {"r6/input/CyberpunkVRPort_ScannerHud.xml"_L1, "r6/input/CyberpunkVRPort_PhotoMode.xml"_L1})
        {
            const auto path = Game::resolveWindowsPath(root, runtimeFile);
            if (QFileInfo::exists(path) && !toRemove.contains(path))
                toRemove << path;
        }

        // Handle an install placed by hand outside Kaon so Uninstall still takes the mod out cleanly.
        if (toRemove.isEmpty())
        {
            for (const auto &knownFile : {"cyberpunkvrport/cyberpunkvrport.dll"_L1,
                                          "bin/x64/powrprof.dll"_L1,
                                          "bin/x64/openvr_api.dll"_L1,
                                          "INSTALL.txt"_L1,
                                          "CHANGELOG.txt"_L1,
                                          "UNINSTALL.txt"_L1,
                                          "UNINSTALL.bat"_L1})
            {
                const auto path = Game::resolveWindowsPath(root, knownFile);
                if (QFileInfo::exists(path))
                    toRemove << path;
            }
        }
    }

    QString failed;
    for (const auto &file : std::as_const(toRemove))
    {
        if (file.isEmpty() || file.endsWith('/'_L1))
            continue;
        if (QFileInfo::exists(file) && !QFile{file}.remove())
        {
            if (failed.isEmpty())
                failed = file;
        }
    }

    // Leave user-created runtime configs (e.g. cyberpunkvrport/config/vrport.ini) intact so updating to a newer
    // version keeps the player's VR settings, while removing every folder that is now empty.
    removeEmptyParents(toRemove, root.isEmpty() ? game->installDir() : root);

    if (!failed.isEmpty())
    {
        QStringList still;
        for (const auto &file : std::as_const(toRemove))
        {
            if (file.isEmpty())
                continue;
            if (file.endsWith('/'_L1))
            {
                if (QDir{file}.exists())
                    still << file;
            }
            else if (QFileInfo::exists(file))
                still << file;
        }
        settings.setValue("installedFiles"_L1, still);
        failUninstall("Couldn't remove %1. Quit the game and try again."_L1.arg(QFileInfo{failed}.fileName()));
        return;
    }

    settings.remove("installedFiles"_L1);
    Mod::uninstallMod(game);
}

CyberpunkVR::CyberpunkVR(QObject *parent)
    : GitHubMod{parent}
{}
