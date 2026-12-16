#include "CyberpunkVR.h"

#include <algorithm>
#include <utility>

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

    // A file the archive overwrote that no earlier install had put there waits beside it under this name.
    QString backupPath(const QString &file)
    {
        return file + ".kaon-bak"_L1;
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
    const auto priorBackedUp = snapshot.value("backedUpFiles"_L1).toStringList();

    const QPointer<Game> guard{game};
    setBusyForGame(game, true);

    (void)QtConcurrent::run(
        [this, guard, archive, installDir, priorFiles, priorBackedUp, store, settingsId, gameName, releaseId, releaseName] {
            const auto done =
                [this, guard, store, settingsId, gameName, releaseId, releaseName](
                    bool ok, const QString &error, const QStringList &installedFiles, const QStringList &backedUpFiles) {
                    QMetaObject::invokeMethod(
                        this,
                        [this,
                         guard,
                         store,
                         settingsId,
                         gameName,
                         releaseId,
                         releaseName,
                         ok,
                         error,
                         installedFiles,
                         backedUpFiles] {
                            finishInstall(guard,
                                          store,
                                          settingsId,
                                          gameName,
                                          releaseId,
                                          releaseName,
                                          ok,
                                          error,
                                          installedFiles,
                                          backedUpFiles);
                        },
                        Qt::QueuedConnection);
                };

            QString error;
            QStringList names;
            if (!Archive::list(archive, &names, &error))
            {
                done(false, error, {}, {});
                return;
            }

            // Uninstall deletes what is recorded. A file an earlier install recorded is the mod's and is simply
            // replaced; any other file the archive would overwrite is moved aside first, so a failed install and
            // uninstall can put it back. A name listed twice would be moved aside twice.
            names.removeDuplicates();
            const QSet<QString> owned{priorFiles.cbegin(), priorFiles.cend()};
            QStringList members;
            QStringList created;
            QStringList backedUp;
            QList<std::pair<QString, QString>> setAside;
            for (const auto &rawName : std::as_const(names))
            {
                const auto name = QString{rawName}.replace('\\'_L1, '/'_L1);
                if (name.isEmpty() || name.startsWith('/'_L1) || name.split('/'_L1).contains(".."_L1))
                {
                    qCWarning(CyberpunkVRLog) << "Ignoring" << rawName << "in" << archive;
                    continue;
                }
                const auto full = installDir + '/'_L1 + name;
                const QFileInfo target{full};
                if (name.endsWith('/'_L1))
                {
                    // Only folders the archive adds are the mod's to remove
                    if (!target.exists())
                        created << full;
                    continue;
                }
                members << full;
                if (owned.contains(full))
                    continue;
                const auto backup = backupPath(full);
                if (QFileInfo::exists(backup))
                {
                    // Left by an install that never finished, so it holds the game's file. Whatever is here now
                    // only waits until this install is done.
                    backedUp << full;
                    if (target.isFile())
                        setAside.append({full, full + ".kaon-rollback"_L1});
                    else
                        created << full;
                }
                else if (target.isFile())
                {
                    backedUp << full;
                    setAside.append({full, backup});
                }
                else if (!target.exists())
                    created << full;
            }

            QList<std::pair<QString, QString>> moved;
            const auto rollBack = [&created, &moved, &installDir] {
                for (const auto &file : std::as_const(created))
                    if (!file.endsWith('/'_L1) && QFileInfo::exists(file))
                        QFile::remove(file);
                QStringList touched = created;
                for (const auto &[file, aside] : std::as_const(moved))
                {
                    QFile::remove(file);
                    QFile::rename(aside, file);
                    touched << file;
                }
                removeEmptyParents(touched, installDir);
            };

            for (const auto &[file, aside] : std::as_const(setAside))
            {
                QFile::remove(file + ".kaon-rollback"_L1);
                if (!QFile::rename(file, aside))
                {
                    rollBack();
                    done(false,
                         "Couldn't make a backup of %1. Quit the game and try again."_L1.arg(QFileInfo{file}.fileName()),
                         {},
                         {});
                    return;
                }
                moved.append({file, aside});
            }

            if (!Archive::extract(archive, installDir, &error))
            {
                rollBack();
                done(false, error, {}, {});
                return;
            }

            const auto plugin = Game::resolveWindowsPath(installDir, "cyberpunkvrport/cyberpunkvrport.dll"_L1);
            const auto loader = Game::resolveWindowsPath(installDir, "bin/x64/powrprof.dll"_L1);
            if (!QFileInfo::exists(plugin) || !QFileInfo::exists(loader))
            {
                rollBack();
                done(false,
                     "This download did not unpack cyberpunkvrport/cyberpunkvrport.dll and bin/x64/powrprof.dll."_L1,
                     {},
                     {});
                return;
            }

            for (const auto &[file, aside] : std::as_const(moved))
                if (aside != backupPath(file))
                    QFile::remove(aside);

            // Every file the archive wrote is the mod's now. Any file it replaced is safe in a .kaon-bak.
            QSet<QString> installed{priorFiles.cbegin(), priorFiles.cend()};
            for (const auto &full : std::as_const(members))
                installed.insert(full);
            for (const auto &full : std::as_const(created))
                installed.insert(full);
            installed.remove(QString{});
            QSet<QString> backups{priorBackedUp.cbegin(), priorBackedUp.cend()};
            for (const auto &full : std::as_const(backedUp))
                backups.insert(full);
            backups.remove(QString{});
            done(true, {}, QStringList{installed.cbegin(), installed.cend()}, QStringList{backups.cbegin(), backups.cend()});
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
                                const QStringList &installedFiles,
                                const QStringList &backedUpFiles)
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
    if (backedUpFiles.isEmpty())
        settings.remove("backedUpFiles"_L1);
    else
        settings.setValue("backedUpFiles"_L1, backedUpFiles);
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
    const auto backedUpList = settings.value("backedUpFiles"_L1).toStringList();
    const QSet<QString> backedUp{backedUpList.cbegin(), backedUpList.cend()};
    const bool recorded = !toRemove.isEmpty();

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
        if (!recorded)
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
    QStringList still;
    QStringList stillBackedUp;
    for (const auto &file : std::as_const(toRemove))
    {
        if (file.isEmpty() || file.endsWith('/'_L1))
            continue;
        // A file the archive replaced has the game's copy beside it as .kaon-bak. That comes back instead.
        const bool hadOriginal = backedUp.contains(file);
        if (hadOriginal ? restoreOrRemove(file) : (!QFileInfo::exists(file) || QFile::remove(file)))
            continue;
        still << file;
        if (hadOriginal)
            stillBackedUp << file;
        if (failed.isEmpty())
            failed = file;
    }

    // Leave user-created runtime configs (e.g. cyberpunkvrport/config/vrport.ini) intact so updating to a newer
    // version keeps the player's VR settings, while removing every folder that is now empty.
    removeEmptyParents(toRemove, root.isEmpty() ? game->installDir() : root);

    if (!failed.isEmpty())
    {
        // A restored original exists again, so only what failed stays on the list
        for (const auto &file : std::as_const(toRemove))
            if (file.endsWith('/'_L1) && QDir{file}.exists())
                still << file;
        settings.setValue("installedFiles"_L1, still);
        if (stillBackedUp.isEmpty())
            settings.remove("backedUpFiles"_L1);
        else
            settings.setValue("backedUpFiles"_L1, stillBackedUp);
        failUninstall("Couldn't remove %1. Quit the game and try again."_L1.arg(QFileInfo{failed}.fileName()));
        return;
    }

    settings.remove("installedFiles"_L1);
    settings.remove("backedUpFiles"_L1);
    Mod::uninstallMod(game);
}

CyberpunkVR::CyberpunkVR(QObject *parent)
    : GitHubMod{parent}
{}
