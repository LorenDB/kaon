#include "Dotnet.h"

#include <memory>

#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>

#include "Aptabase.h"
#include "Archive.h"
#include "Background.h"
#include "DownloadManager.h"
#include "GamesFilterModel.h"

Q_LOGGING_CATEGORY(DotNetLog, "dotnet")

namespace
{
    const QUrl runtimeUrl{"https://builds.dotnet.microsoft.com/dotnet/Runtime/6.0.36/dotnet-runtime-6.0.36-win-x64.zip"_L1};
    const QUrl desktopUrl{
        "https://builds.dotnet.microsoft.com/dotnet/WindowsDesktop/6.0.36/windowsdesktop-runtime-6.0.36-win-x64.zip"_L1};
    // From Microsoft's release metadata for 6.0.36, the last release of .NET 6:
    // https://builds.dotnet.microsoft.com/dotnet/release-metadata/6.0/releases.json
    const auto runtimeDigest = "sha512:935db5c6cee19f2c016e67168bfae7b491044735de76c673abb3b125dd325fd5e779d7efe12ba80178d4"
                               "6689ae70a25e558a3fa846417d44c5f4ca256e7f4bf2"_L1;
    const auto desktopDigest = "sha512:cee88fef07643dceb3d34ea71b64eeae85b8e39e7042bc4d35bc3a1f1df29373681dc48e31c01c9f593e"
                               "c412699f6762b6fc5817433283c89df35a27ce8885bf"_L1;

    QString dotnetDir(const Game *game)
    {
        const auto dir = game->winePrefix() + "/drive_c/Program Files/dotnet"_L1;
        // An x64 program like UEVR's injector runs emulated under an arm64 Wine, and the .NET host then looks for its
        // runtime in an x64 subfolder, the same as on Windows on Arm. See pal::get_default_installation_dir in the host.
        return game->hasArm64Wine() ? dir + "/x64"_L1 : dir;
    }

    void removeIfEmpty(const QString &path)
    {
        if (QDir d{path}; d.exists() && d.isEmpty())
            d.removeRecursively();
    }

    // The folders 6.0.36 adds below dotnetDir(), next to any other versions there, and the host files they share
    const QStringList runtimeFolders{
        "host/fxr/6.0.36"_L1, "shared/Microsoft.NETCore.App/6.0.36"_L1, "shared/Microsoft.WindowsDesktop.App/6.0.36"_L1};
    const QStringList hostFiles{"dotnet.exe"_L1, "LICENSE.txt"_L1, "ThirdPartyNotices.txt"_L1};

    struct KaonRuntime
    {
        bool installed = false;
        // Absolute paths of the runtimeFolders Kaon put there. One that was already there isn't Kaon's to remove.
        QStringList folders;
        // Kaon put dotnet.exe there too
        bool host = false;
    };

    // What Kaon put in the game's prefix, from its record in the dotnet group
    KaonRuntime kaonRuntime(const QSettings &settings, const QString &base)
    {
        if (settings.contains("installedRuntime"_L1))
            return {true, settings.value("installedFolders"_L1).toStringList(), settings.value("installedHost"_L1).toBool()};
        // Kaon used to record only installedVersion, and back then put all of 6.0.36 there
        if (settings.value("installedVersion"_L1).toLongLong() == 0)
            return {};
        KaonRuntime legacy{true, {}, true};
        for (const auto &folder : runtimeFolders)
            legacy.folders << base + '/'_L1 + folder;
        return legacy;
    }

    // Folders below base, deepest first, then base itself, once they are empty
    void removeEmptyFolders(const QString &base)
    {
        removeIfEmpty(base + "/shared/Microsoft.WindowsDesktop.App"_L1);
        removeIfEmpty(base + "/shared/Microsoft.NETCore.App"_L1);
        removeIfEmpty(base + "/shared"_L1);
        removeIfEmpty(base + "/host/fxr"_L1);
        removeIfEmpty(base + "/host"_L1);
    }
} // namespace

Dotnet::Dotnet(QObject *parent)
    : Mod{parent},
      m_runtimeZip{QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                   "/dotnet-runtime-6.0.36-win-x64.zip"_L1},
      m_desktopZip{QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                   "/windowsdesktop-runtime-6.0.36-win-x64.zip"_L1}
{
    // The old .exe installer cannot run under Proton (WiX Burn always initializes
    // its theme manager, even for /quiet, and that fails with 0x80070583). Delete
    // stale caches; the zips below replace them.
    // TODO: migration, remove me once 0.4.0 has shipped with it
    QFile{QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
          "/windowsdesktop-runtime-6.0.36-win-x64.exe"_L1}
        .remove();
    QFile{QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/windowsdesktop-runtime-6.0.36-win-x64.exe"_L1}
        .remove();

    setCurrentRelease(42);
}

Dotnet *Dotnet::instance()
{
    static auto d = new Dotnet;
    return d;
}

Dotnet *Dotnet::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

const QLoggingCategory &Dotnet::logger() const
{
    return DotNetLog();
}

bool Dotnet::isInstalledForGame(const Game *game) const
{
    if (!game || !game->hasValidWine())
        return false;
    const auto basepath = dotnetDir(game);
    const auto has60 = [](const QString &dir) {
        return !QDir{dir}.entryList({"6.0.*"_L1}, QDir::Dirs | QDir::NoDotAndDotDot).isEmpty();
    };
    return QFileInfo::exists(basepath + "/dotnet.exe"_L1) && has60(basepath + "/host/fxr"_L1) &&
           has60(basepath + "/shared/Microsoft.NETCore.App"_L1) &&
           has60(basepath + "/shared/Microsoft.WindowsDesktop.App"_L1);
}

bool Dotnet::hasDotnetCached() const
{
    return QFileInfo::exists(m_runtimeZip) && QFileInfo::exists(m_desktopZip);
}

void Dotnet::downloadRelease(ModRelease *)
{
    Aptabase::instance()->track("download-"_L1 + settingsGroup(), {{"version"_L1, currentRelease()->name()}});

    const auto failed = std::make_shared<bool>(false);
    const auto reportFail = [this, failed](const QString &errorMessage) {
        if (*failed)
            return;
        *failed = true;
        failDownload(errorMessage.isEmpty() ? "Download failed."_L1 : errorMessage);
    };

    const auto refresh = [this] { releases().constFirst()->setDownloaded(hasDotnetCached()); };

    // The queue runs these one at a time; the second refresh flips downloaded to true.
    const auto assets = releases().constFirst()->assets();
    const auto fetch = [&](const QUrl &url, const QString &name, const QString &path, const ModRelease::Asset &asset) {
        DownloadManager::FileDownload download;
        download.request = QNetworkRequest{url};
        download.prettyName = name;
        download.file = path;
        download.algorithm = asset.hashAlgorithm();
        download.process = [asset](const QString &, qint64 size, const QByteArray &hash) {
            return asset.checkDownload(size, hash);
        };
        download.rejected = reportFail;
        download.failure = [reportFail](const QNetworkReply::NetworkError error, const QString &errorMessage) {
            // Whoever cancelled it knows
            if (error == QNetworkReply::OperationCanceledError)
                return;
            qCWarning(DotNetLog) << ".NET desktop runtime download failed:" << errorMessage;
            reportFail(errorMessage);
        };
        download.finally = refresh;
        DownloadManager::instance()->downloadFile(std::move(download));
    };
    fetch(runtimeUrl, ".NET Runtime 6.0.36"_L1, m_runtimeZip, assets.at(0));
    fetch(desktopUrl, ".NET Desktop Runtime 6.0.36"_L1, m_desktopZip, assets.at(1));
}

void Dotnet::deleteRelease(ModRelease *release)
{
    // A confirmation dialog can outlive the release it asked about
    if (!release || !release->downloaded())
        return;
    // Remove both archives unconditionally so a missing or locked first file does not leave the second behind.
    QFile::remove(m_runtimeZip);
    QFile::remove(m_desktopZip);
    release->setDownloaded(hasDotnetCached());
}

void Dotnet::uninstallMod(Game *game)
{
    if (!game)
        return;

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    const auto forget = [&settings] {
        settings.remove("installedRuntime"_L1);
        settings.remove("installedFolders"_L1);
        settings.remove("installedHost"_L1);
    };
    if (!game->hasValidWine())
    {
        forget();
        Mod::uninstallMod(game);
        return;
    }

    const auto base = dotnetDir(game);
    const auto kaon = kaonRuntime(settings, base);
    // Something else put this runtime there, protontricks for one, and something else may still need it
    if (kaon.folders.isEmpty())
    {
        forget();
        if (kaon.installed)
            Mod::uninstallMod(game);
        failUninstall("Kaon didn't put the .NET runtime in %1's prefix, so it left it there. Remove it the same way it "
                      "was installed."_L1.arg(game->name()));
        return;
    }

    QStringList left;
    for (const auto &folder : kaon.folders)
        if (!QDir{folder}.removeRecursively() && QFileInfo::exists(folder))
            left << folder;
    if (!left.isEmpty())
    {
        // Still Kaon's, so it stays on the list for the next try. A record from before installedRuntime retries all of
        // 6.0.36 anyway.
        if (settings.contains("installedRuntime"_L1))
            settings.setValue("installedFolders"_L1, left);
        failUninstall(
            "Couldn't remove all of the .NET runtime from %1's prefix. Quit the game and try again."_L1.arg(game->name()));
        return;
    }
    removeEmptyFolders(base);
    if (kaon.host && !QDir{base + "/shared"_L1}.exists() && !QDir{base + "/host"_L1}.exists())
    {
        // We laid down the only version; take the muxer with us. If something
        // else lives here, leave it alone.
        for (const auto &file : hostFiles)
            QFile::remove(base + '/'_L1 + file);
        removeIfEmpty(base);
    }
    forget();
    Mod::uninstallMod(game);
}

QString Dotnet::installHoldReason(const Game *game) const
{
    if (game && !game->hasValidWine())
        return "Can be installed once the prefix exists"_L1;
    return {};
}

void Dotnet::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    if (!game)
        return;
    if (!hasDotnetCached())
    {
        fail("Download the .NET runtime before installing it."_L1);
        return;
    }
    if (!game->hasValidWine())
    {
        fail("%1 has no Proton prefix yet. Launch it once, rescan, and try again."_L1.arg(game->name()));
        return;
    }

    if (isBusyForGame(game))
        return;

    // Only what isn't there yet is Kaon's to take away again
    const auto base = dotnetDir(game);
    QStringList added;
    for (const auto &folder : runtimeFolders)
        if (!QFileInfo::exists(base + '/'_L1 + folder))
            added << base + '/'_L1 + folder;
    const bool addedHost = !QFileInfo::exists(base + "/dotnet.exe"_L1);

    // Two big archives. Unpacking them on the UI thread froze the window for seconds.
    const auto store = static_cast<int>(game->store());
    const auto settingsId = game->settingsId();
    const QPointer<Game> guard{game};
    setBusyForGame(game, true);
    runInBackground(
        this,
        [runtime = m_runtimeZip, desktop = m_desktopZip, base, added, addedHost] {
            QString error;
            if (Archive::extract(runtime, base, &error) && Archive::extract(desktop, base, &error))
                return QString{};
            // Half a runtime that nothing records would read as installed later
            for (const auto &folder : added)
                QDir{folder}.removeRecursively();
            removeEmptyFolders(base);
            if (addedHost && !QDir{base + "/shared"_L1}.exists() && !QDir{base + "/host"_L1}.exists())
            {
                for (const auto &file : hostFiles)
                    QFile::remove(base + '/'_L1 + file);
                removeIfEmpty(base);
            }
            return error;
        },
        [this, guard, store, settingsId, exe, base, added, addedHost](const QString &error) {
            setBusyForGame(store, settingsId, false);
            if (!error.isEmpty())
            {
                fail(error);
                return;
            }
            // What Kaon put there, with what an earlier install did
            QSettings settings;
            settings.beginGroup(settingsGroup());
            settings.beginGroup(settingsId);
            auto kaon = kaonRuntime(settings, base);
            for (const auto &folder : added)
                if (!kaon.folders.contains(folder))
                    kaon.folders << folder;
            settings.setValue("installedRuntime"_L1, "6.0.36"_L1);
            settings.setValue("installedFolders"_L1, kaon.folders);
            settings.setValue("installedHost"_L1, kaon.host || addedHost);

            // A rescan while it unpacked replaces the Game
            auto *game = guard ? guard.data() : GamesFilterModel::instance()->gameByIdentity(store, settingsId);
            if (!game)
                return;
            if (!isInstalledForGame(game))
            {
                fail("The .NET runtime was extracted, but it is still missing from %1's prefix."_L1.arg(game->name()));
                return;
            }
            Mod::installModImpl(game, exe);
        });
}

QList<ModRelease *> Dotnet::releases() const
{
    static QList<ModRelease *> l = {new ModRelease{42,
                                                   ".NET Desktop Runtime 6.0.36"_L1,
                                                   QDateTime{{2024, 11, 12}, {0, 0, 0}},
                                                   false,
                                                   false,
                                                   hasDotnetCached(),
                                                   {ModRelease::Asset{
                                                        .id = 420,
                                                        .name = ".NET Runtime 6.0.36"_L1,
                                                        .url = {runtimeUrl},
                                                        .timestamp = QDateTime{{2024, 11, 12}, {0, 0, 0}},
                                                        .size = 33057872,
                                                        .digest = runtimeDigest,
                                                    },
                                                    ModRelease::Asset{
                                                        .id = 421,
                                                        .name = ".NET Desktop Runtime 6.0.36"_L1,
                                                        .url = {desktopUrl},
                                                        .timestamp = QDateTime{{2024, 11, 12}, {0, 0, 0}},
                                                        .size = 36315065,
                                                        .digest = desktopDigest,
                                                    }},
                                                   // parented to the mod so downloads of it are reported like any other
                                                   // release
                                                   const_cast<Dotnet *>(this)}};
    return l;
}
