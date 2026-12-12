#include "BepInExConfigManager.h"

#include <algorithm>

#include <QFileInfo>
#include <QLoggingCategory>

#include "Bepinex.h"

Q_LOGGING_CATEGORY(BepinexConfigMgrLog, "bepinex-config-manager")

// ------------------------------------------------------------ shared base

BepInExConfigManagerBuild::BepInExConfigManagerBuild(QObject *parent)
    : GitHubZipExtractorMod{parent}
{}

const QLoggingCategory &BepInExConfigManagerBuild::logger() const
{
    return BepinexConfigMgrLog();
}

QList<Mod *> BepInExConfigManagerBuild::dependencies() const
{
    return {bepinex()};
}

bool BepInExConfigManagerBuild::isInstalledForGame(const Game *game) const
{
    if (!game)
        return false;
    const auto exes = acceptableInstallCandidates(game);
    return std::any_of(exes.cbegin(), exes.cend(), [this, game](const auto &exe) {
        return QFileInfo::exists(modInstallDirForGame(game, exe) + "/plugins/"_L1 + pluginDllName());
    });
}

QMap<int, Game::LaunchOption> BepInExConfigManagerBuild::acceptableInstallCandidates(const Game *game) const
{
    return bepinex()->acceptableInstallCandidates(game);
}

QString BepInExConfigManagerBuild::modInstallDirForGame(const Game *game, const Game::LaunchOption &executable) const
{
    return GitHubZipExtractorMod::modInstallDirForGame(game, executable) + "/BepInEx"_L1;
}

QList<Game::LaunchOption> BepInExConfigManagerBuild::preferredInstallCandidates(const Game *game,
                                                                                const QList<Game::LaunchOption> &all) const
{
    // A BepInEx plugin belongs next to the executable BepInEx was installed for
    QList<Game::LaunchOption> withBepinex;
    for (const auto &exe : all)
        if (bepinex()->hasFilesFor(game, exe))
            withBepinex << exe;
    return withBepinex.isEmpty() ? all : withBepinex;
}

// ------------------------------------------------------------ Mono

BepInExConfigManager::BepInExConfigManager(QObject *parent)
    : BepInExConfigManagerBuild{parent}
{}

BepInExConfigManager *BepInExConfigManager::instance()
{
    static auto b = new BepInExConfigManager;
    return b;
}

BepInExConfigManager *BepInExConfigManager::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

BepinexBuild *BepInExConfigManager::bepinex() const
{
    return Bepinex::instance();
}

bool BepInExConfigManager::isThisFileTheActualModDownload(const QString &file) const
{
    return file.contains("mono"_L1, Qt::CaseInsensitive);
}

ModRelease::Asset BepInExConfigManager::chooseAssetToInstall(const Game *game, const Game::LaunchOption &exe) const
{
    Q_UNUSED(game)
    Q_UNUSED(exe)
    // Releases ship one zip per scripting backend (e.g. BepInExConfigManager.Mono.zip). Pick the Mono asset explicitly
    // instead of relying on asset order.
    const auto assets = currentRelease()->assets();
    const auto it = std::find_if(assets.cbegin(), assets.cend(), [](const ModRelease::Asset &asset) {
        return asset.name.contains("mono"_L1, Qt::CaseInsensitive) && !asset.name.contains("il2cpp"_L1, Qt::CaseInsensitive);
    });
    if (it != assets.cend())
        return *it;
    return {};
}

// ------------------------------------------------------------ IL2CPP

BepInExConfigManagerIl2Cpp::BepInExConfigManagerIl2Cpp(QObject *parent)
    : BepInExConfigManagerBuild{parent}
{}

BepInExConfigManagerIl2Cpp *BepInExConfigManagerIl2Cpp::instance()
{
    static auto b = new BepInExConfigManagerIl2Cpp;
    return b;
}

BepInExConfigManagerIl2Cpp *BepInExConfigManagerIl2Cpp::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

BepinexBuild *BepInExConfigManagerIl2Cpp::bepinex() const
{
    return BepinexIl2Cpp::instance();
}

bool BepInExConfigManagerIl2Cpp::isThisFileTheActualModDownload(const QString &file) const
{
    return file.endsWith(".zip"_L1, Qt::CaseInsensitive);
}
