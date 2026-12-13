#include "Portal2VR.h"

#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

Q_LOGGING_CATEGORY(P2VRLog, "portal2vr")

namespace
{
    // The player's VR settings with any setting a newer release added. Unpacking a release over an install would
    // otherwise put every setting back to its default.
    QByteArray keepSettings(const QByteArray &previous, const QByteArray &shipped)
    {
        static const QRegularExpression setting{R"(^([A-Za-z0-9_]+)=)"_L1};
        const auto text = QString::fromUtf8(previous);

        QByteArray missing;
        const QByteArray newline = previous.contains("\r\n") ? "\r\n"_ba : "\n"_ba;
        for (auto line : QString::fromUtf8(shipped).split('\n'_L1))
        {
            if (line.endsWith('\r'_L1))
                line.chop(1);
            const auto match = setting.match(line);
            if (!match.hasMatch())
                continue;
            // The mod reads names with their exact capitalization
            const QRegularExpression present{"(?m)^"_L1 + QRegularExpression::escape(match.captured(1)) + '='_L1};
            if (!present.match(text).hasMatch())
                missing += line.toUtf8() + newline;
        }

        auto merged = previous;
        if (!missing.isEmpty() && !merged.endsWith('\n'))
            merged += newline;
        return merged + missing;
    }

    // Applying fixes shown here: https://steamcommunity.com/sharedfiles/filedetails/?id=3037963726
    QByteArray applyMelGunOffsets(const QByteArray &raw)
    {
        static const QMap<QString, QString> replacements{
            {"ViewmodelPosCustomOffsetX=0.0"_L1, "ViewmodelPosCustomOffsetX=12"_L1},
            {"ViewmodelPosCustomOffsetY=0.0"_L1, "ViewmodelPosCustomOffsetY=10"_L1},
            {"ViewmodelPosCustomOffsetZ=0.0"_L1, "ViewmodelPosCustomOffsetZ=-10"_L1},
            {"ViewmodelAngCustomOffsetX=0.0"_L1, "ViewmodelAngCustomOffsetX=-10"_L1},
            {"ViewmodelAngCustomOffsetY=0.0"_L1, "ViewmodelAngCustomOffsetY=-18"_L1},
            {"ViewmodelAngCustomOffsetZ=0.0"_L1, "ViewmodelAngCustomOffsetZ=0.0"_L1},
        };
        const QString newline = raw.contains("\r\n") ? "\r\n"_L1 : "\n"_L1;
        auto lines = QString::fromUtf8(raw).split('\n'_L1);
        for (auto &line : lines)
        {
            const auto trimmed = line.trimmed();
            if (const auto it = replacements.constFind(trimmed); it != replacements.cend())
                line = it.value();
            else if (line.endsWith('\r'_L1))
                line.chop(1);
        }
        return lines.join(newline).toUtf8();
    }
} // namespace

Portal2VR *Portal2VR::instance()
{
    static auto p = new Portal2VR;
    return p;
}

Portal2VR *Portal2VR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QString Portal2VR::info() const
{
    return "Start SteamVR before the game."_L1;
}

QString Portal2VR::launchOptions() const
{
    // The shipped d3d9.dll is a patched DXVK build, so Proton has to load that file instead of its own. Remaining
    // flags are the mod's required settings from
    // https://github.com/Gistix/portal2vr?tab=readme-ov-file#how-to-use
    return "WINEDLLOVERRIDES=\"d3d9=n,b\" %command% -insecure -window -novid +mat_motion_blur_percent_of_screen_max 0 "
           "+mat_queue_mode 0 +mat_vsync 0 +mat_antialias 0 +mat_grain_scale_override 0 -width 1280 -height 720"_L1;
}

QStringList Portal2VR::conflictingLaunchOptions() const
{
    // -vulkan makes the game load the DXVK it ships with (dxvk_d3d9.dll) and never open the mod's d3d9.dll. The mod
    // also wants a window, not fullscreen.
    return {"-vulkan"_L1, "-fullscreen"_L1, "-full"_L1};
}

const QLoggingCategory &Portal2VR::logger() const
{
    return P2VRLog();
}

QString Portal2VR::configFileForGame(const Game *game) const
{
    if (!game)
        return {};
    for (const auto &exe : acceptableInstallCandidates(game))
    {
        const auto path = modInstallDirForGame(game, exe) + "/VR/config.txt"_L1;
        if (QFileInfo::exists(path))
            return QFileInfo{path}.absoluteFilePath();
    }
    return {};
}

QByteArray Portal2VR::readShippedConfig(const Game *game, QString *error)
{
    auto bytes = GitHubZipExtractorMod::readShippedConfig(game, error);
    if (!bytes.isEmpty() && game && game->id() == "317400"_L1)
        bytes = applyMelGunOffsets(bytes);
    return bytes;
}

QStringList Portal2VR::proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const
{
    if (!game)
        return {};
    return {QFileInfo{modInstallDirForGame(game, exe) + "/bin/d3d9.dll"_L1}.absoluteFilePath()};
}

bool Portal2VR::isInstalledForGame(const Game *game) const
{
    if (!game)
        return false;
    const auto exes = acceptableInstallCandidates(game);
    return std::any_of(exes.cbegin(), exes.cend(), [this, game](const auto &exe) {
        return QFileInfo::exists(modInstallDirForGame(game, exe) + "/bin/openvr_api.dll"_L1);
    });
}

void Portal2VR::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    const auto configPath = modInstallDirForGame(game, exe) + "/VR/config.txt"_L1;
    QByteArray settingsBefore;
    if (QFile config{configPath}; config.open(QIODevice::ReadOnly))
        settingsBefore = config.readAll();

    unpackInto(game, exe, [this, exe, configPath, settingsBefore](Game *game) {
        if (!settingsBefore.isEmpty())
        {
            QFile config{configPath};
            const auto shipped = config.open(QIODevice::ReadOnly) ? config.readAll() : QByteArray{};
            config.close();
            if (QSaveFile out{configPath};
                !out.open(QIODevice::WriteOnly) || out.write(keepSettings(settingsBefore, shipped)) < 0 || !out.commit())
                qCWarning(P2VRLog) << "Could not put the VR settings back in" << configPath;
        }

        // Portal Stories: Mel needs special configuration to work
        if (game->id() == "317400"_L1)
        {
            QFile config{configPath};
            if (config.open(QIODevice::ReadOnly))
            {
                const auto updated = applyMelGunOffsets(config.readAll());
                config.close();
                if (QSaveFile out{configPath};
                    !out.open(QIODevice::WriteOnly) || out.write(updated) != updated.size() || !out.commit())
                    qCWarning(P2VRLog) << "Could not write Portal Stories: Mel settings to" << configPath;
            }
        }

        Mod::installModImpl(game, exe);
    });
}

QMap<int, Game::LaunchOption> Portal2VR::acceptableInstallCandidates(const Game *game) const
{
    if (!game || game->store() != Game::Store::Steam || (game->id() != "620"_L1 && game->id() != "317400"_L1))
        return {};

    return GitHubZipExtractorMod::acceptableInstallCandidates(game);
}

bool Portal2VR::isThisFileTheActualModDownload(const QString &file) const
{
    return file.startsWith("Portal2VR"_L1) && file.endsWith(".zip"_L1) && !file.contains("debug"_L1, Qt::CaseInsensitive);
}

Portal2VR::Portal2VR(QObject *parent)
    : GitHubZipExtractorMod{parent}
{}
