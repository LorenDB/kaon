#include "UUVR.h"

#include <algorithm>

#include <QFileInfo>
#include <QLoggingCategory>

#include "BepInExConfigManager.h"
#include "Bepinex.h"

Q_LOGGING_CATEGORY(UUVRLog, "uuvr")

namespace
{
    // The first Unity whose XR plugin system the modern build can use
    const QVersionNumber firstModernUnity{2018, 4};
    // Unity 2020 removed the built-in OpenVR backend that UUVR's legacy builds use
    const QVersionNumber firstPostLegacyUnity{2020, 0};
} // namespace

UuvrBuild::UuvrBuild(QObject *parent)
    : GitHubZipExtractorMod{parent}
{}

BepinexBuild *UuvrBuild::bepinex() const
{
    if (forIl2Cpp())
        return BepinexIl2Cpp::instance();
    return Bepinex::instance();
}

QList<Mod *> UuvrBuild::dependencies() const
{
    if (forIl2Cpp())
        return {BepinexIl2Cpp::instance(), BepInExConfigManagerIl2Cpp::instance()};
    return {Bepinex::instance(), BepInExConfigManager::instance()};
}

bool UuvrBuild::isInstalledForGame(const Game *game) const
{
    if (!game)
        return false;
    const auto exes = acceptableInstallCandidates(game);
    return std::any_of(exes.cbegin(), exes.cend(), [this, game](const auto &exe) {
        return QFileInfo::exists(modInstallDirForGame(game, exe) + "/plugins/Uuvr.dll"_L1);
    });
}

QMap<int, Game::LaunchOption> UuvrBuild::acceptableInstallCandidates(const Game *game) const
{
    if (!game || !supportsUnity(game->engineVersion()))
        return {};

    auto options = GitHubZipExtractorMod::acceptableInstallCandidates(game);
    options.removeIf([this, game](const std::pair<int, Game::LaunchOption> &exe) {
        return BepinexBuild::isIl2Cpp(game, exe.second) != forIl2Cpp();
    });
    return options;
}

bool UuvrBuild::fitsAnotherBuild(const Game *game) const
{
    if (!game || !supportsUnity(game->engineVersion()))
        return false;
    // A Unity game keeps its scripting backend (Mono or IL2CPP) across builds, so check whichever build is on disk.
    bool sawExisting = false;
    bool il2cpp = false;
    for (const auto &exe : game->executables())
    {
        if (!QFileInfo::exists(exe.executable))
            continue;
        sawExisting = true;
        if (BepinexBuild::isIl2Cpp(game, exe))
        {
            il2cpp = true;
            break;
        }
    }
    if (!sawExisting || il2cpp != forIl2Cpp())
        return false;
    return GitHubZipExtractorMod::fitsAnotherBuild(game);
}

QList<Game::LaunchOption> UuvrBuild::preferredInstallCandidates(const Game *game, const QList<Game::LaunchOption> &all) const
{
    // UUVR is a BepInEx plugin, so it belongs next to the executable BepInEx was installed for
    QList<Game::LaunchOption> withBepinex;
    for (const auto &exe : all)
        if (bepinex()->hasFilesFor(game, exe))
            withBepinex << exe;
    return withBepinex.isEmpty() ? all : withBepinex;
}

bool UuvrBuild::isThisFileTheActualModDownload(const QString &file) const
{
    return file.compare(assetName(), Qt::CaseInsensitive) == 0;
}

QString UuvrBuild::modInstallDirForGame(const Game *game, const Game::LaunchOption &executable) const
{
    return GitHubZipExtractorMod::modInstallDirForGame(game, executable) + "/BepInEx"_L1;
}

void UuvrBuild::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    unpackInto(game, exe, [this, exe](Game *game) {
        // UUVR is useless without a working BepInEx. If BepInEx was installed outside Kaon (so Bepinex::installModImpl
        // never ran its own fixups), make sure Mono's doorstop config still works for games with a bundled MonoMod, and
        // that Unity older than 5.5 gets the entry point those games need.
        if (!forIl2Cpp() && exe.platform == Game::Platform::Windows)
        {
            Bepinex::instance()->ensureDoorstopSearchPath(game, exe);
            Bepinex::instance()->ensureLegacyEntrypoint(game, exe);
        }

        Mod::installModImpl(game, exe);
    });
}

// ------------------------------------------------------------ modern (Mono)

UUVR::UUVR(QObject *parent)
    : UuvrBuild{parent}
{}

UUVR *UUVR::instance()
{
    static auto u = new UUVR;
    return u;
}

UUVR *UUVR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

const QLoggingCategory &UUVR::logger() const
{
    return UUVRLog();
}

QString UUVR::info() const
{
    return "For Unity 2018.4 and newer. Runs on BepInEx, which Kaon installs with it. After installing, start the game "
           "once without VR so UUVR can finish setting up. Press F3 in the game to switch VR on and off, and F5 for "
           "its settings."_L1;
}

bool UUVR::supportsUnity(const QVersionNumber &version) const
{
    // Most Unity games still sold are new enough, so that is the guess when a game doesn't say
    return version.isNull() || version >= firstModernUnity;
}

// ------------------------------------------------------------ legacy (Mono)

UUVRLegacy::UUVRLegacy(QObject *parent)
    : UuvrBuild{parent}
{}

UUVRLegacy *UUVRLegacy::instance()
{
    static auto u = new UUVRLegacy;
    return u;
}

UUVRLegacy *UUVRLegacy::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

const QLoggingCategory &UUVRLegacy::logger() const
{
    return UUVRLog();
}

QString UUVRLegacy::info() const
{
    return "Uses OpenVR only, so start SteamVR before the game. Runs on BepInEx, which Kaon installs with it. Press F5 "
           "in the game for its settings."_L1;
}

bool UUVRLegacy::supportsUnity(const QVersionNumber &version) const
{
    return !version.isNull() && version < firstModernUnity;
}

// ------------------------------------------------------------ legacy (IL2CPP)

UUVRIl2Cpp::UUVRIl2Cpp(QObject *parent)
    : UuvrBuild{parent}
{}

UUVRIl2Cpp *UUVRIl2Cpp::instance()
{
    static auto u = new UUVRIl2Cpp;
    return u;
}

UUVRIl2Cpp *UUVRIl2Cpp::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

const QLoggingCategory &UUVRIl2Cpp::logger() const
{
    return UUVRLog();
}

QString UUVRIl2Cpp::info() const
{
    return "Uses OpenVR only, so start SteamVR before the game. Runs on BepInEx (IL2CPP), which Kaon installs with it. "
           "Press F5 in the game for its settings."_L1;
}

QString UUVRIl2Cpp::unsupportedReason(const Game *game) const
{
    if (!game || game->engine() != Game::Engine::Unity)
        return {};
    const auto version = game->engineVersion();
    if (version.isNull() || supportsUnity(version))
        return {};
    const auto &exes = game->executables();
    if (std::none_of(exes.cbegin(), exes.cend(), [game](const auto &exe) {
            return QFileInfo::exists(exe.executable) && BepinexBuild::isIl2Cpp(game, exe);
        }))
        return {};
    // Rai Pal stops at the same place:
    // https://github.com/Raicuparta/rai-pal-db/blob/main/scripts/mod-db/bepinex/mods/uuvr.ts
    return "%1 is an IL2CPP game made with Unity %2. UUVR's only IL2CPP build uses the VR support Unity took out in "
           "2020, and there is no UUVR build for newer IL2CPP games yet. You can still play it normally."_L1.arg(
               game->name(), version.toString());
}

bool UUVRIl2Cpp::supportsUnity(const QVersionNumber &version) const
{
    // Only the legacy build exists for IL2CPP, matching Rai Pal's maximum major version of 2019. When the game's
    // files didn't say which Unity made them, offer it anyway since there is no other IL2CPP build to collide with.
    return version.isNull() || version < firstPostLegacyUnity;
}
