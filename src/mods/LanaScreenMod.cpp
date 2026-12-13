#include "LanaScreenMod.h"

#include <algorithm>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QtConcurrentRun>

#include "Aptabase.h"
#include "Archive.h"
#include "GamesFilterModel.h"
#include "LaunchOptions.h"
#include "Steam.h"
#include "WinePrefix.h"

namespace
{
    // Doorstop, which these releases ship as winhttp.dll. Wine loads its own winhttp unless the prefix prefers the
    // game's copy. Same override Kaon writes for the standalone BepInEx mod.
    const auto doorstopDll = "winhttp"_L1;

    // Remove BepInEx last so the plugin DLL sentinel stays until dotnet/ and root files are gone.
    const QStringList loaderRelPaths = {
        "dotnet"_L1, "winhttp.dll"_L1, "doorstop_config.ini"_L1, ".doorstop_version"_L1, "changelog.txt"_L1, "BepInEx"_L1};

    bool isGameExecutable(const QString &path, const QString &exeName)
    {
        return QFileInfo{path}.fileName().compare(exeName, Qt::CaseInsensitive) == 0;
    }

    QString gameDir(const Game *game, const QString &exeName)
    {
        if (!game)
            return {};
        for (const auto &exe : game->executables())
        {
            if (!isGameExecutable(exe.executable, exeName) || !QFileInfo::exists(exe.executable))
                continue;
            return QFileInfo{exe.executable}.absolutePath();
        }
        const auto direct = QDir::cleanPath(game->installDir() + '/'_L1 + exeName);
        if (QFileInfo::exists(direct))
            return QFileInfo{direct}.absolutePath();
        return {};
    }

    bool doorstopLoads(const Game *game)
    {
        if (WinePrefix::hasNativeDllOverride(game, doorstopDll))
            return true;
        const auto options = Steam::instance()->launchOptions(game);
        return options && LaunchOptions::covers(*options, "WINEDLLOVERRIDES=\"winhttp=n,b\" %command%"_L1);
    }

    QVariantMap hint(const QString &key, const QString &title, const QString &detail, const QString &state)
    {
        return {{"key"_L1, key}, {"title"_L1, title}, {"detail"_L1, detail}, {"state"_L1, state}};
    }

    bool writeFile(const QString &path, const QByteArray &bytes)
    {
        QSaveFile out{path};
        return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit();
    }

    // The release zip is built by Compress-Archive, so every entry name uses backslashes. unzip stores each of those
    // as one file. Turn them into the directories the names describe. bsdtar already does that, and then this finds
    // nothing to do.
    bool expandWindowsPaths(const QString &root, QString *error)
    {
        QStringList markers;
        QStringList encoded;
        QDirIterator it{
            root, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories};
        while (it.hasNext())
        {
            const auto path = it.next();
            if (!it.fileName().contains('\\'_L1))
                continue;
            if (it.fileName().endsWith('\\'_L1))
                markers << path;
            else
                encoded << path;
        }

        for (const auto &path : markers)
            QFile::remove(path);

        const auto base = QDir{root}.absolutePath();
        for (const auto &path : encoded)
        {
            const auto normal = QDir{base}.relativeFilePath(path).replace('\\'_L1, '/'_L1);
            if (normal.isEmpty() || normal.startsWith('/'_L1) || normal.split('/'_L1).contains(".."_L1))
            {
                *error = "This download has an unsafe path in it, so Kaon didn't install it."_L1;
                return false;
            }
            const auto dest = QDir::cleanPath(base + '/'_L1 + normal);
            if (!dest.startsWith(base + '/'_L1))
            {
                *error = "This download has an unsafe path in it, so Kaon didn't install it."_L1;
                return false;
            }
            if (QFileInfo::exists(dest) && !QFile::remove(dest))
            {
                *error = "Couldn't unpack %1."_L1.arg(normal);
                return false;
            }
            if (!QDir{}.mkpath(QFileInfo{dest}.absolutePath()) || !QFile::rename(path, dest))
            {
                *error = "Couldn't unpack %1."_L1.arg(normal);
                return false;
            }
        }
        return true;
    }

    // payload/BepInEx/plugins/<plugin>/<plugin>.dll, wherever the wrapper folder put it.
    QString findPayload(const QString &extracted, const QString &pluginFolder)
    {
        QDirIterator it{extracted, {pluginFolder + ".dll"_L1}, QDir::Files, QDirIterator::Subdirectories};
        while (it.hasNext())
        {
            it.next();
            QDir dir = it.fileInfo().absoluteDir();
            if (dir.dirName().compare(pluginFolder, Qt::CaseInsensitive) != 0)
                continue;
            if (!dir.cdUp() || dir.dirName().compare("plugins"_L1, Qt::CaseInsensitive) != 0)
                continue;
            if (!dir.cdUp() || dir.dirName().compare("BepInEx"_L1, Qt::CaseInsensitive) != 0)
                continue;
            if (!dir.cdUp())
                continue;
            return QDir::cleanPath(dir.absolutePath());
        }
        return {};
    }

    bool copyPayload(
        const QString &payload, const QString &dest, const QString &pluginDll, QStringList *written, QString *error)
    {
        const auto root = QDir::cleanPath(dest);
        const QDir payloadDir{payload};
        QDirIterator it{
            payload, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories};
        const auto rollback = [written] {
            for (const auto &path : std::as_const(*written))
                QFile::remove(path);
            written->clear();
        };

        while (it.hasNext())
        {
            const auto src = it.next();
            auto rel = payloadDir.relativeFilePath(src);
            rel.replace('\\'_L1, '/'_L1);
            if (rel.isEmpty() || rel.startsWith('/'_L1) || rel.split('/'_L1).contains(".."_L1))
                continue;

            // The plugin writes the player's VR settings under BepInEx/config. A later version must not put them back
            // to the defaults. The payload doesn't ship that folder today; this keeps a future one from doing it.
            const auto folded = rel.toLower();
            const auto target = Game::resolveWindowsPath(root, rel);
            if ((folded == "bepinex/config"_L1 || folded.startsWith("bepinex/config/"_L1)) && QFileInfo::exists(target))
                continue;

            if (!QDir{}.mkpath(QFileInfo{target}.absolutePath()))
            {
                rollback();
                *error = "Couldn't create a folder for %1."_L1.arg(rel);
                return false;
            }
            if (QFileInfo::exists(target))
            {
                QFile existing{target};
                existing.setPermissions(existing.permissions() | QFileDevice::WriteOwner);
                if (!existing.remove())
                {
                    rollback();
                    *error = "Couldn't replace %1. Quit the game and try again."_L1.arg(rel);
                    return false;
                }
            }
            // rename is a move when the download and the game are on one drive. A Steam library on another drive needs
            // a copy, and a failed rename leaves the source in place for that copy.
            if (!QFile::rename(src, target) && !QFile::copy(src, target))
            {
                rollback();
                *error = "Couldn't copy %1 into the game folder."_L1.arg(rel);
                return false;
            }
            written->append(target);
        }

        const auto plugin = Game::resolveWindowsPath(root, pluginDll);
        if (!QFileInfo::exists(plugin))
        {
            rollback();
            *error = "This download has no %1 in it."_L1.arg(pluginDll);
            return false;
        }
        return true;
    }

    // install.ps1 turns the developer test mode off. That mode blocks saves and Steam achievements.
    void disableLabCommands(const QString &gameDir, const QString &configRel, const QLoggingCategory &log)
    {
        const auto path = Game::resolveWindowsPath(gameDir, configRel);
        if (!QFileInfo::exists(path))
            return;
        QFile file{path};
        if (!file.open(QIODevice::ReadOnly))
            return;
        auto text = QString::fromUtf8(file.readAll());
        file.close();
        const auto original = text;
        text.replace(QRegularExpression{R"((?m)^LabCommands = true)"_L1}, "LabCommands = false"_L1);
        if (text == original)
            return;
        if (!writeFile(path, text.toUtf8()))
            qCWarning(log) << "Could not turn off LabCommands in" << path;
    }

    // The first game's install.ps1 hides the BepInEx console and stops it loading every interop assembly up front.
    // The log file is still written. A missing file is filled with just these two settings; BepInEx supplies the rest
    // on first start. The sequel's installer does not do this.
    void tuneBepInExConfig(const QString &gameDir, const QLoggingCategory &log)
    {
        const auto path = Game::resolveWindowsPath(gameDir, "BepInEx/config/BepInEx.cfg"_L1);
        if (!QFileInfo::exists(path))
        {
            if (!QDir{}.mkpath(QFileInfo{path}.absolutePath()))
            {
                qCWarning(log) << "Could not create" << QFileInfo{path}.absolutePath();
                return;
            }
            const auto text = "[IL2CPP]\r\n\r\nPreloadIL2CPPInteropAssemblies = false\r\n\r\n[Logging.Console]\r\n\r\n"
                              "Enabled = false\r\n"_ba;
            if (!writeFile(path, text))
                qCWarning(log) << "Could not write" << path;
            return;
        }

        QFile file{path};
        if (!file.open(QIODevice::ReadOnly))
            return;
        auto text = QString::fromUtf8(file.readAll());
        file.close();
        const auto original = text;
        text.replace(QRegularExpression{R"((?s)(\[Logging\.Console\][^\[]*?\r?\nEnabled\s*=\s*)\w+)"_L1}, "\\1false"_L1);
        text.replace(QRegularExpression{R"((?m)^PreloadIL2CPPInteropAssemblies = \w+)"_L1},
                     "PreloadIL2CPPInteropAssemblies = false"_L1);
        if (text == original)
            return;
        if (!writeFile(path, text.toUtf8()))
            qCWarning(log) << "Could not update" << path;
    }

    bool removeFile(const QString &path, QString *failed)
    {
        if (!QFileInfo::exists(path))
            return true;
        QFile file{path};
        file.setPermissions(file.permissions() | QFileDevice::WriteOwner);
        if (file.remove())
            return true;
        *failed = path;
        return false;
    }

    bool removeTree(const QString &path, QString *failed)
    {
        if (!QFileInfo::exists(path))
            return true;
        if (QFileInfo{path}.isDir())
        {
            if (QDir{path}.removeRecursively())
                return true;
            *failed = path;
            return false;
        }
        return removeFile(path, failed);
    }
} // namespace

LanaScreenMod::LanaScreenMod(QObject *parent)
    : GitHubZipExtractorMod{parent}
{}

QString LanaScreenMod::pluginDllRelative() const
{
    const auto folder = pluginFolderName();
    return "BepInEx/plugins/"_L1 + folder + '/'_L1 + folder + ".dll"_L1;
}

QString LanaScreenMod::pluginDirRelative() const
{
    return "BepInEx/plugins/"_L1 + pluginFolderName();
}

QString LanaScreenMod::configRelative() const
{
    return "BepInEx/config/"_L1 + configFileName();
}

QString LanaScreenMod::gameDirFor(const Game *game) const
{
    return gameDir(game, executableName());
}

bool LanaScreenMod::targetsGame(const Game *game) const
{
    if (!game)
        return false;
    const auto steam = steamAppId();
    if (!steam.isEmpty() && game->store() == Game::Store::Steam && game->id() == steam)
        return true;
    const auto gog = gogProductId();
    if (!gog.isEmpty())
    {
        if (game->store() == Game::Store::Heroic && game->id() == gog)
            return true;
        if (QFileInfo::exists(game->installDir() + "/goggame-"_L1 + gog + ".info"_L1))
            return true;
    }
    const auto exeName = executableName();
    for (const auto &exe : game->executables())
        if (isGameExecutable(exe.executable, exeName))
            return true;
    return QFileInfo::exists(QDir::cleanPath(game->installDir() + '/'_L1 + exeName));
}

QStringList LanaScreenMod::proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const
{
    Q_UNUSED(exe)
    const auto dir = gameDirFor(game);
    if (dir.isEmpty())
        return {};
    return {QFileInfo{Game::resolveWindowsPath(dir, "winhttp.dll"_L1)}.absoluteFilePath()};
}

bool LanaScreenMod::isInstalledForGame(const Game *game) const
{
    // A background copy writes the plugin DLL before the rest of the payload has landed.
    if (!game || isBusyForGame(game))
        return false;
    const auto dir = gameDirFor(game);
    if (dir.isEmpty())
        return false;
    const auto plugin = Game::resolveWindowsPath(dir, pluginDllRelative());
    if (!QFileInfo::exists(plugin))
        return false;
    // Without the override Wine never loads winhttp.dll, and the game starts flat with the files sitting there.
    return doorstopLoads(game);
}

QString LanaScreenMod::installHoldReason(const Game *game) const
{
    if (!game || !targetsGame(game))
        return {};
    if (acceptableInstallCandidates(game).isEmpty())
    {
        if (game->store() == Game::Store::Steam)
            return "Needs %1's Windows build. Wait for Steam to finish installing it, then rescan."_L1.arg(gameTitle());
        return "Kaon couldn't find %1 in this game folder."_L1.arg(executableName());
    }
    return WinePrefix::editHoldReason(game);
}

QMap<int, Game::LaunchOption> LanaScreenMod::acceptableInstallCandidates(const Game *game) const
{
    if (!targetsGame(game))
        return {};

    const auto exeName = executableName();
    QMap<int, Game::LaunchOption> options;
    const auto executables = game->executables();
    for (auto it = executables.cbegin(); it != executables.cend(); ++it)
    {
        const auto &exe = it.value();
        if (exe.platform != Game::Platform::Windows || !isGameExecutable(exe.executable, exeName) ||
            !QFileInfo::exists(exe.executable))
            continue;
        options.insert(it.key(), exe);
    }
    if (!options.isEmpty())
        return options;

    const auto direct = QDir::cleanPath(game->installDir() + '/'_L1 + exeName);
    if (!QFileInfo::exists(direct))
        return {};
    Game::LaunchOption exe;
    exe.executable = direct;
    exe.platform = Game::Platform::Windows;
    exe.arch = Game::Architecture::x64;
    options.insert(0, exe);
    return options;
}

QString LanaScreenMod::configFileForGame(const Game *game) const
{
    if (!isInstalledForGame(game))
        return {};
    const auto dir = gameDirFor(game);
    if (dir.isEmpty())
        return {};
    const auto cfg = Game::resolveWindowsPath(dir, configRelative());
    return QFileInfo::exists(cfg) ? cfg : QString{};
}

QVariantList LanaScreenMod::softHints(const Game *game) const
{
    if (!isInstalledForGame(game))
        return {};
    const auto dir = gameDirFor(game);
    if (dir.isEmpty())
        return {};
    // The plugin writes this the first time it actually runs.
    const auto cfg = Game::resolveWindowsPath(dir, configRelative());
    if (QFileInfo::exists(cfg))
        return {};
    return {hint(hintKey(),
                 "First launch"_L1,
                 "The first start takes a minute or two while BepInEx sets itself up. Later launches are quick."_L1,
                 "warn"_L1)};
}

bool LanaScreenMod::isThisFileTheActualModDownload(const QString &file) const
{
    // make_package.ps1 -Tester writes <prefix><version>-tester.zip for private test builds. The prefix includes the
    // hyphen, so LanaVR- does not match a LanaVR2 asset.
    const auto prefix = assetPrefix();
    return file.startsWith(prefix, Qt::CaseInsensitive) && file.endsWith(".zip"_L1, Qt::CaseInsensitive) &&
           !file.contains("tester"_L1, Qt::CaseInsensitive);
}

void LanaScreenMod::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    if (!game || isBusyForGame(game))
        return;
    if (const auto hold = WinePrefix::editHoldReason(game); !hold.isEmpty())
    {
        fail(hold);
        return;
    }
    if (!QFileInfo::exists(exe.executable))
    {
        const auto missing = installHoldReason(game);
        fail(missing.isEmpty() ? "%1 isn't installed yet."_L1.arg(executableName()) : missing);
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

    // The zip is large, mostly sky images. Unpack off the UI thread.
    const auto installDir = QFileInfo{exe.executable}.absolutePath();
    const auto settingsId = game->settingsId();
    const auto gameName = game->name();
    const auto store = static_cast<int>(game->store());
    const auto releaseId = release->id();
    const auto releaseName = release->name();
    const auto pluginDll = pluginDllRelative();
    const auto pluginFolder = pluginFolderName();

    const QPointer<Game> guard{game};
    setBusyForGame(game, true);

    (void)QtConcurrent::run([this,
                             guard,
                             archive,
                             installDir,
                             store,
                             settingsId,
                             gameName,
                             releaseId,
                             releaseName,
                             pluginDll,
                             pluginFolder] {
        const auto done = [this, guard, store, settingsId, gameName, releaseId, releaseName, installDir](
                              bool ok, const QString &error, const QStringList &installedFiles) {
            QMetaObject::invokeMethod(
                this,
                [this,
                 guard,
                 store,
                 settingsId,
                 gameName,
                 releaseId,
                 releaseName,
                 installDir,
                 ok,
                 error,
                 installedFiles] {
                    finishInstall(guard,
                                  store,
                                  settingsId,
                                  gameName,
                                  releaseId,
                                  releaseName,
                                  installDir,
                                  ok,
                                  error,
                                  installedFiles);
                },
                Qt::QueuedConnection);
        };

        QTemporaryDir extracted;
        if (!extracted.isValid())
        {
            done(false, "Kaon couldn't create a temporary folder to unpack %1."_L1.arg(displayName()), {});
            return;
        }

        QString error;
        if (!Archive::extract(archive, extracted.path(), &error) || !expandWindowsPaths(extracted.path(), &error))
        {
            done(false, error, {});
            return;
        }

        const auto payload = findPayload(extracted.path(), pluginFolder);
        if (payload.isEmpty())
        {
            done(false, "This download has no %1 in it."_L1.arg(pluginDll), {});
            return;
        }

        QStringList written;
        if (!copyPayload(payload, installDir, pluginDll, &written, &error))
        {
            done(false, error, {});
            return;
        }
        done(true, {}, written);
    });
}

void LanaScreenMod::finishInstall(const QPointer<Game> &guard,
                                  int store,
                                  const QString &settingsId,
                                  const QString &gameName,
                                  qint64 releaseId,
                                  const QString &releaseName,
                                  const QString &installDir,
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

    const auto pluginDll = pluginDllRelative();
    const auto plugin = Game::resolveWindowsPath(installDir, pluginDll);
    if (!QFileInfo::exists(plugin))
    {
        fail("This download did not install %1."_L1.arg(pluginDll));
        return;
    }

    disableLabCommands(installDir, configRelative(), logger());
    if (tunesBepInExConfig())
        tuneBepInExConfig(installDir, logger());

    Game *target = guard ? guard.data() : GamesFilterModel::instance()->gameByIdentity(store, settingsId);
    if (!target)
    {
        fail("%1 left the library while %2 was installing. Rescan and install it again."_L1.arg(gameTitle(), displayName()));
        return;
    }

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(settingsId);
    const auto previous = settings.value("installedFiles"_L1).toStringList();
    if (!WinePrefix::hasNativeDllOverride(target, doorstopDll))
    {
        if (QString overrideError; !WinePrefix::setNativeDllOverride(target, doorstopDll, &overrideError))
        {
            for (const auto &file : installedFiles)
                if (!previous.contains(file))
                    QFile::remove(file);
            fail(overrideError);
            return;
        }
        settings.setValue("addedDllOverride"_L1, true);
    }

    QSet<QString> all{previous.cbegin(), previous.cend()};
    for (const auto &file : installedFiles)
        all.insert(file);
    all.remove(QString{});
    settings.setValue("installedFiles"_L1, QStringList{all.cbegin(), all.cend()});
    settings.setValue("installedVersion"_L1, releaseId);

    Aptabase::instance()->track("install-"_L1 + settingsGroup(), {{"version"_L1, releaseName}, {"game"_L1, gameName}});
    qCInfo(logger()) << "Installed" << releaseName << "for" << gameName;
    emit installedInGameChanged(target);
}

void LanaScreenMod::uninstallMod(Game *game)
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

    const auto dir = gameDirFor(game);
    if (dir.isEmpty())
    {
        settings.remove("installedFiles"_L1);
        settings.remove("addedDllOverride"_L1);
        Mod::uninstallMod(game);
        return;
    }

    const auto folder = pluginFolderName();
    const auto plugins = Game::resolveWindowsPath(dir, "BepInEx/plugins"_L1);
    const auto patchers = Game::resolveWindowsPath(dir, "BepInEx/patchers"_L1);
    bool others = false;
    if (QDir{plugins}.exists())
    {
        // install.ps1 keeps the loader when anything else is still in the plugins folder.
        const auto names = QDir{plugins}.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
        others = std::any_of(names.cbegin(), names.cend(), [&folder](const QString &name) {
            return name.compare(folder, Qt::CaseInsensitive) != 0;
        });
    }
    if (!others && QDir{patchers}.exists())
        others = !QDir{patchers}.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty();

    const auto plugin = Game::resolveWindowsPath(dir, pluginDirRelative());
    const auto cfg = Game::resolveWindowsPath(dir, configRelative());
    const auto base = QDir::cleanPath(dir);

    if (others)
    {
        QString failed;
        if (!removeTree(plugin, &failed) || !removeFile(cfg, &failed))
        {
            failUninstall("Couldn't remove %1. Quit the game and try again."_L1.arg(QFileInfo{failed}.fileName()));
            return;
        }
        settings.remove("installedFiles"_L1);
        settings.remove("addedDllOverride"_L1);
        Mod::uninstallMod(game);
        qCInfo(logger()) << "Removed" << displayName() << "and left BepInEx, because other plugins or patchers remain";
        return;
    }

    // Root files first. Anything inside BepInEx or dotnet goes with those trees, and the plugin DLL stays until that
    // succeeds, so a file that is in use can be retried.
    const auto bepinex = QDir::cleanPath(Game::resolveWindowsPath(dir, "BepInEx"_L1));
    const auto dotnet = QDir::cleanPath(Game::resolveWindowsPath(dir, "dotnet"_L1));
    const auto inLoaderTree = [&](const QString &clean) {
        return clean == bepinex || clean.startsWith(bepinex + '/'_L1) || clean == dotnet ||
               clean.startsWith(dotnet + '/'_L1);
    };

    QStringList loose = settings.value("installedFiles"_L1).toStringList();
    for (const auto &rel : {"winhttp.dll"_L1, "doorstop_config.ini"_L1, ".doorstop_version"_L1, "changelog.txt"_L1})
        loose << Game::resolveWindowsPath(dir, rel);

    QStringList unique;
    for (const auto &file : loose)
    {
        const auto clean = QDir::cleanPath(file);
        if (clean.isEmpty() || clean == base || !clean.startsWith(base + '/'_L1) || inLoaderTree(clean) ||
            unique.contains(clean))
            continue;
        unique << clean;
    }
    std::sort(
        unique.begin(), unique.end(), [](const QString &a, const QString &b) { return a.count('/'_L1) > b.count('/'_L1); });

    for (const auto &file : unique)
    {
        if (!QFileInfo::exists(file) || QFileInfo{file}.isDir())
            continue;
        QString failed;
        if (!removeFile(file, &failed))
        {
            failUninstall("Couldn't remove %1. Quit the game and try again."_L1.arg(QFileInfo{failed}.fileName()));
            return;
        }
    }

    for (const auto &rel : loaderRelPaths)
    {
        const auto path = Game::resolveWindowsPath(dir, rel);
        const auto clean = QDir::cleanPath(path);
        if (clean == base || !clean.startsWith(base + '/'_L1))
            continue;
        QString failed;
        if (!removeTree(path, &failed))
        {
            failUninstall("Couldn't remove %1. Quit the game and try again."_L1.arg(QFileInfo{failed}.fileName()));
            return;
        }
    }

    if (settings.value("addedDllOverride"_L1, false).toBool())
    {
        if (QString error; !WinePrefix::removeDllOverride(game, doorstopDll, &error))
            qCWarning(logger()) << "Removed" << displayName() << "but could not clear the winhttp override:" << error;
        settings.remove("addedDllOverride"_L1);
    }
    settings.remove("installedFiles"_L1);
    Mod::uninstallMod(game);
}
