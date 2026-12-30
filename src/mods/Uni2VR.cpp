#include "Uni2VR.h"

#include <algorithm>

#include <QFileInfo>
#include <QLocale>
#include <QLoggingCategory>

#include "Bepinex.h"
#include "ModsFilterModel.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(Uni2VRLog, "uni2vr")

namespace
{
    // Uni2VR supports Mono games from Unity 4.3 on and 64-bit IL2CPP games
    const QVersionNumber firstSupportedUnity{4, 3};

    bool supportsUnityVersion(const QVersionNumber &version)
    {
        return version.isNull() || version >= firstSupportedUnity;
    }

    bool isUnsupported32BitIl2Cpp(const Game *game, const Game::LaunchOption &exe)
    {
        return BepinexBuild::isIl2Cpp(game, exe) && exe.arch == Game::Architecture::x86;
    }
} // namespace

Uni2VR::Uni2VR(QObject *parent)
    : GitHubMod{parent}
{}

Uni2VR *Uni2VR::instance()
{
    static auto u = new Uni2VR;
    return u;
}

Uni2VR *Uni2VR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

const QLoggingCategory &Uni2VR::logger() const
{
    return Uni2VRLog();
}

QString Uni2VR::info() const
{
    return "Uses OpenXR (SteamVR, WiVRn, Monado, etc.) and supports Direct3D 11 and Direct3D 9 without modifying game "
           "files. Works with Unity 4.3+ Mono and 64-bit IL2CPP games, including Unity 2020+ IL2CPP titles UUVR doesn't "
           "cover. Attaches automatically while Auto Switch to VR is on in its window. Hold both thumbsticks for 0.5 s "
           "in VR (or press Home) for the in-game menu. Stays out of games with anti-cheat."_L1;
}

bool Uni2VR::isInstalledForGame(const Game *) const
{
    return currentRelease() && currentRelease()->downloaded();
}

QMap<int, Game::LaunchOption> Uni2VR::acceptableInstallCandidates(const Game *game) const
{
    if (!game || !supportsUnityVersion(game->engineVersion()))
        return {};

    auto options = GitHubMod::acceptableInstallCandidates(game);
    options.removeIf(
        [game](const std::pair<int, Game::LaunchOption> &exe) { return isUnsupported32BitIl2Cpp(game, exe.second); });
    return options;
}

bool Uni2VR::fitsAnotherBuild(const Game *game) const
{
    if (!game || !supportsUnityVersion(game->engineVersion()))
        return false;
    return GitHubMod::fitsAnotherBuild(game);
}

QString Uni2VR::unsupportedReason(const Game *game) const
{
    if (!game || game->engine() != Game::Engine::Unity)
        return {};

    const auto &exes = game->executables();
    bool sawWindows = false;
    bool all32BitIl2Cpp = true;
    for (const auto &exe : exes)
    {
        if (exe.platform != Game::Platform::Windows || !QFileInfo::exists(exe.executable))
            continue;
        sawWindows = true;
        if (!isUnsupported32BitIl2Cpp(game, exe))
        {
            all32BitIl2Cpp = false;
            break;
        }
    }
    if (sawWindows && all32BitIl2Cpp)
    {
        const auto version = game->engineVersion();
        const auto versionText = version.isNull() ? QString{} : " made with Unity %1"_L1.arg(version.toString());
        return "%1 is a 32-bit IL2CPP game%2. Uni2VR only supports 64-bit IL2CPP games, and UUVR's IL2CPP build only "
               "works on Unity 2019 and older. You can still play it normally."_L1.arg(game->name(), versionText);
    }
    return {};
}

QVariantList Uni2VR::softHints(const Game *game) const
{
    if (!game)
        return {};

    QStringList installed;
    for (const auto mod : ModsFilterModel::allMods())
    {
        if (mod != this && mod->providesVr() && mod->type() == Mod::Type::Installable && mod->isInstalledForGame(game))
            installed << mod->displayName();
    }
    if (installed.isEmpty())
        return {};

    const auto names = QLocale{}.createSeparatedList(installed);
    const auto verb = installed.size() == 1 ? "is"_L1 : "are"_L1;
    const auto pronoun = installed.size() == 1 ? "it"_L1 : "them"_L1;
    return {QVariantMap{
        {"key"_L1, "uni2vrConflict"_L1},
        {"title"_L1, "%1 %2 still installed"_L1.arg(names, verb)},
        {"detail"_L1,
         "%1 %2 still installed in this game's folder and may conflict with Uni2VR. Switch back to %1 and uninstall %3 "
         "if VR doesn't start cleanly."_L1.arg(names, verb, pronoun)},
        {"state"_L1, "warn"_L1},
    }};
}

void Uni2VR::launchModImpl(Game *game)
{
    const auto release = currentRelease();
    if (!release || release->assets().isEmpty())
        return;
    Wine::instance()->runInWine(releaseTitle(release), game, pathForRelease(release, release->assets().constFirst()), true);
}

bool Uni2VR::isThisFileTheActualModDownload(const QString &file) const
{
    return file.compare("Uni2VR.exe"_L1, Qt::CaseInsensitive) == 0;
}

QString Uni2VR::pathForRelease(ModRelease *release, const ModRelease::Asset &asset) const
{
    Q_UNUSED(asset)
    // Keep each release in its own folder under its real filename so Wine sees "Uni2VR.exe" and Flatpak staging only
    // copies this release's directory.
    return path(Paths::ReleaseBasePath) + '/' + QString::number(release->id()) + "/Uni2VR.exe"_L1;
}
