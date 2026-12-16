#include "Bepinex.h"

#include <algorithm>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QUrl>
#include <QVersionNumber>

#include "DownloadManager.h"
#include "GitHub.h"
#include "LaunchOptions.h"
#include "Steam.h"
#include "WinePrefix.h"

Q_LOGGING_CATEGORY(BepinexLog, "bepinex")

namespace
{
    // BepInEx starts from Doorstop, which Windows builds ship as winhttp.dll next to the game. Wine has a winhttp of its
    // own and loads that one unless it is told to prefer the game's copy. BepInEx's guide sets this in winecfg:
    // https://docs.bepinex.dev/articles/advanced/proton_wine.html
    const auto doorstopDll = "winhttp"_L1;

    const auto bleedingBuildsDomain = "https://builds.bepinex.dev"_L1;
    const auto bleedingBuildsUrl = "https://builds.bepinex.dev/projects/bepinex_be"_L1;

    // Either way of telling Wine will do. Someone who set BepInEx up by hand, or with an older Kaon, did it in the game's
    // launch options in Steam.
    bool doorstopLoads(const Game *game)
    {
        if (WinePrefix::hasNativeDllOverride(game, doorstopDll))
            return true;
        const auto options = Steam::instance()->launchOptions(game);
        return options && LaunchOptions::covers(*options, "WINEDLLOVERRIDES=\"winhttp=n,b\" %command%"_L1);
    }

    // Doorstop 4 spells its keys dll_search_path_override, Doorstop 3 dllSearchPathOverride. Either finds the other.
    QString doorstopKey(const QString &key)
    {
        return QString{key}.remove('_'_L1).toLower();
    }

    QHash<QString, QString> doorstopValues(const QByteArray &ini)
    {
        static const QRegularExpression setting{R"(^\s*([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$)"_L1};
        QHash<QString, QString> values;
        for (const auto &line : QString::fromLatin1(ini).split('\n'_L1))
        {
            const auto match = setting.match(line);
            if (match.hasMatch() && !values.contains(doorstopKey(match.captured(1))))
                values.insert(doorstopKey(match.captured(1)), match.captured(2));
        }
        return values;
    }

    // The doorstop_config.ini a new release shipped, with the player's settings from the one it replaced, such as
    // enabled = false or dll_search_path_override = unstripped_corlib. A value the old release shipped as it was gives way
    // to the new release's, so a changed default still arrives. Without the old release's copy to tell, the paths to
    // Doorstop's own files stay as shipped: a release may move those. Everything else keeps the new file's bytes.
    QByteArray keepDoorstopSettings(const QByteArray &previous, const QByteArray &previousShipped, const QByteArray &shipped)
    {
        static const QRegularExpression setting{R"(^(\s*([A-Za-z0-9_]+)\s*=[ \t]*)(.*?)(\s*)$)"_L1};
        static const QStringList loaderPaths{"targetassembly"_L1, "coreclrpath"_L1, "corlibdir"_L1};
        const auto old = doorstopValues(previous);
        const auto oldDefaults = doorstopValues(previousShipped);
        auto lines = QString::fromLatin1(shipped).split('\n'_L1);
        for (auto &line : lines)
        {
            const auto match = setting.match(line);
            if (!match.hasMatch())
                continue;
            const auto key = doorstopKey(match.captured(2));
            const auto value = old.constFind(key);
            if (value == old.cend() || *value == match.captured(3))
                continue;
            if (previousShipped.isEmpty() ? loaderPaths.contains(key) : oldDefaults.value(key) == *value)
                continue;
            // An empty "key =" gets the space its neighbours have before a value
            auto prefix = match.captured(1);
            if (prefix.endsWith(" ="_L1))
                prefix += ' '_L1;
            line = prefix + *value + match.captured(4);
        }
        return lines.join('\n'_L1).toLatin1();
    }

    int il2cppAssetId(const QString &os, const QString &arch)
    {
        const bool isLinux = os.compare("linux"_L1, Qt::CaseInsensitive) == 0;
        const bool isX64 = arch.compare("x64"_L1, Qt::CaseInsensitive) == 0;
        if (!isLinux && isX64)
            return 1;
        if (!isLinux && !isX64)
            return 2;
        if (isLinux && isX64)
            return 3;
        return 4;
    }

    // Scrapes https://builds.bepinex.dev/projects/bepinex_be into the same JSON array shape
    // GitHubMod::parseReleaseInfoJson() already reads. Matches Rai Pal's bepinex-il2cpp.ts scraper.
    QJsonArray parseBleedingBuildsHtml(const QByteArray &data)
    {
        const auto html = QString::fromUtf8(data);
        const auto items = html.split("<div class=\"artifact-item\">"_L1);
        if (items.size() <= 1)
            return {};

        static const QRegularExpression idRe{R"(<span\s+class="artifact-id">#(\d+)</span>)"_L1};
        static const QRegularExpression dateRe{R"(<span\s+class="build-date">([^<]+)</span>)"_L1};
        static const QRegularExpression fracRe{R"(\.\d+)"_L1};
        static const QRegularExpression linkRe{
            R"re(href="([^"]*/(BepInEx-Unity\.IL2CPP-(win|linux)-(x86|x64)-(\d+\.\d+\.\d+-be\.\d+)[^"]*\.zip))")re"_L1};

        struct Build
        {
            int id = 0;
            QDateTime timestamp;
            QJsonObject json;
        };
        QList<Build> builds;

        for (qsizetype i = 1; i < items.size(); ++i)
        {
            const auto &item = items.at(i);
            const auto idMatch = idRe.match(item);
            const auto dateMatch = dateRe.match(item);
            if (!idMatch.hasMatch() || !dateMatch.hasMatch())
                continue;

            const int buildId = idMatch.captured(1).toInt();
            // builds.bepinex.dev prints 7 fractional digits (e.g. .2821176+00:00); strip them so Qt::ISODate always parses.
            auto dateText = dateMatch.captured(1).trimmed();
            dateText.remove(fracRe);
            const auto timestamp = QDateTime::fromString(dateText, Qt::ISODate);
            if (!timestamp.isValid())
                continue;
            const auto publishedAt = timestamp.toUTC().toString(Qt::ISODate);

            QJsonArray assets;
            QSet<int> seenAssets;
            QString version;
            for (const auto &match : linkRe.globalMatch(item))
            {
                const auto href = match.captured(1);
                const auto rawName = match.captured(2);
                const auto os = match.captured(3);
                const auto arch = match.captured(4);
                version = match.captured(5);

                const int assetId = il2cppAssetId(os, arch);
                if (seenAssets.contains(assetId))
                    continue;
                seenAssets.insert(assetId);

                const auto url = href.startsWith("http"_L1, Qt::CaseInsensitive) ? href : bleedingBuildsDomain + href;
                assets.append(QJsonObject{
                    {"id"_L1, assetId},
                    {"name"_L1, QUrl::fromPercentEncoding(rawName.toUtf8())},
                    {"browser_download_url"_L1, url},
                    {"updated_at"_L1, publishedAt},
                    {"size"_L1, 0},
                    {"digest"_L1, QString{}},
                });
            }

            if (assets.isEmpty() || version.isEmpty())
                continue;

            builds.push_back({buildId,
                              timestamp,
                              QJsonObject{
                                  {"id"_L1, buildId},
                                  {"name"_L1, version},
                                  {"tag_name"_L1, version},
                                  {"published_at"_L1, publishedAt},
                                  {"draft"_L1, false},
                                  {"prerelease"_L1, false},
                                  {"assets"_L1, assets},
                              }});
        }

        std::sort(builds.begin(), builds.end(), [](const Build &a, const Build &b) {
            if (a.timestamp != b.timestamp)
                return a.timestamp > b.timestamp;
            return a.id > b.id;
        });

        QJsonArray out;
        for (const auto &build : builds)
            out.append(build.json);
        return out;
    }
} // namespace

// ------------------------------------------------------------ shared base

BepinexBuild::BepinexBuild(QObject *parent)
    : GitHubZipExtractorMod{parent}
{}

QString BepinexBuild::info() const
{
    return "For Windows games, Kaon also tells the game's Proton prefix to load BepInEx. A native Linux game still needs "
           "its startup script set up by hand."_L1;
}

const QLoggingCategory &BepinexBuild::logger() const
{
    return BepinexLog();
}

bool BepinexBuild::isIl2Cpp(const Game *game, const Game::LaunchOption &exe)
{
    const auto dir = QFileInfo::exists(exe.executable) ? QFileInfo{exe.executable}.absolutePath() :
                     game                              ? game->installDir() :
                                                         QString{};
    if (dir.isEmpty())
        return false;
    return QFileInfo::exists(dir + "/GameAssembly.dll"_L1) || QFileInfo::exists(dir + "/GameAssembly.so"_L1);
}

QString BepinexBuild::configFileForGame(const Game *game) const
{
    if (!game)
        return {};
    // Linux builds ship a startup script instead of doorstop_config.ini.
    for (const auto &exe : acceptableInstallCandidates(game))
    {
        if (!hasFilesFor(game, exe))
            continue;
        const auto path = modInstallDirForGame(game, exe) + "/doorstop_config.ini"_L1;
        if (QFileInfo::exists(path))
            return QFileInfo{path}.absoluteFilePath();
    }
    return {};
}

bool BepinexBuild::isInstalledForGame(const Game *game) const
{
    if (!game)
        return false;
    const auto exes = acceptableInstallCandidates(game);
    return std::any_of(exes.cbegin(), exes.cend(), [this, game](const auto &exe) {
        if (!hasFilesFor(game, exe))
            return false;
        // Unless Wine is told to, it never loads it, and the game starts as if nothing were installed
        return exe.platform != Game::Platform::Windows || doorstopLoads(game);
    });
}

QString BepinexBuild::installHoldReason(const Game *game) const
{
    if (!game)
        return {};
    const auto exes = acceptableInstallCandidates(game);
    if (exes.isEmpty())
        return {};
    // Only hold for a Wine prefix when the game runs its Windows build or has no Linux build.
    const bool hasLinux =
        std::any_of(exes.cbegin(), exes.cend(), [](const auto &exe) { return exe.platform == Game::Platform::Linux; });
    if (hasLinux && !game->runsWindowsBuild())
        return {};
    const bool windows =
        std::any_of(exes.cbegin(), exes.cend(), [](const auto &exe) { return exe.platform == Game::Platform::Windows; });
    return windows ? WinePrefix::editHoldReason(game) : QString{};
}

void BepinexBuild::installModImpl(Game *game, const Game::LaunchOption &exe)
{
    const bool windows = exe.platform == Game::Platform::Windows;
    if (windows)
    {
        // Checked before anything is unpacked, so a game is never left with BepInEx that can't load
        if (const auto hold = WinePrefix::editHoldReason(game); !hold.isEmpty())
        {
            fail(hold);
            return;
        }
    }

    // Unpacking an update puts down a fresh doorstop_config.ini. The player's settings in the old one carry over.
    const auto doorstopConfig = modInstallDirForGame(game, exe) + "/doorstop_config.ini"_L1;
    QByteArray settingsBefore;
    QByteArray shippedBefore;
    if (windows)
    {
        if (QFile config{doorstopConfig}; config.open(QIODevice::ReadOnly))
            settingsBefore = config.readAll();
        if (!settingsBefore.isEmpty())
            shippedBefore = readShippedConfig(game, nullptr);
    }

    unpackInto(game, exe, [this, exe, windows, doorstopConfig, settingsBefore, shippedBefore](Game *game) {
        const auto installDir = modInstallDirForGame(game, exe);
        if (windows && !settingsBefore.isEmpty())
        {
            QFile config{doorstopConfig};
            const auto shipped = config.open(QIODevice::ReadOnly) ? config.readAll() : QByteArray{};
            config.close();
            if (const auto merged = keepDoorstopSettings(settingsBefore, shippedBefore, shipped);
                !shipped.isEmpty() && merged != shipped)
            {
                QSaveFile out{doorstopConfig};
                if (!out.open(QIODevice::WriteOnly) || out.write(merged) != merged.size() || !out.commit())
                    qCWarning(BepinexLog) << "Could not put the Doorstop settings back in" << doorstopConfig;
            }
        }
        if (exe.platform == Game::Platform::Linux)
        {
            const auto scriptPath = installDir + "/run_bepinex.sh"_L1;
            QFile file{scriptPath};
            const auto perms = file.permissions() | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;
            file.setPermissions(perms);
            if (file.open(QIODevice::ReadOnly))
            {
                auto content = file.readAll();
                file.close();
                QString escapedExe;
                for (const auto c : QFileInfo{exe.executable}.fileName())
                {
                    if (c == u'\\' || c == u'"' || c == u'$' || c == u'`')
                        escapedExe += u'\\';
                    escapedExe += c;
                }
                content.replace("executable_name=\"\""_ba, "executable_name=\""_ba + escapedExe.toUtf8() + '"');
                QSaveFile out{scriptPath};
                if (out.open(QIODevice::WriteOnly) && out.write(content) == content.size() && out.commit())
                    QFile::setPermissions(scriptPath, perms);
            }
        }
        else if (windows)
        {
            applyWindowsFixups(game, exe);

            QSettings settings;
            settings.beginGroup(settingsGroup());
            settings.beginGroup(game->settingsId());
            if (!WinePrefix::hasNativeDllOverride(game, doorstopDll))
            {
                if (QString error; !WinePrefix::setNativeDllOverride(game, doorstopDll, &error))
                {
                    // unpackInto already recorded the files. Without the override the switch stays off,
                    // so uninstall would never be offered.
                    GitHubZipExtractorMod::uninstallMod(game);
                    fail(error);
                    return;
                }
                // Only an override Kaon made is Kaon's to take away again
                settings.setValue("addedDllOverride"_L1, true);
            }
        }

        Mod::installModImpl(game, exe);
    });
}

void BepinexBuild::uninstallMod(Game *game)
{
    if (!game)
        return;

    // Remove mod files before clearing the winhttp override so a locked-file failure keeps
    // isInstalledForGame() true and lets the user retry.
    GitHubZipExtractorMod::uninstallMod(game);

    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.beginGroup(game->settingsId());
    if (!settings.value("installedFiles"_L1).toStringList().isEmpty())
        return;

    if (settings.value("addedDllOverride"_L1, false).toBool())
    {
        // A Lana mod comes in through the same Doorstop and still needs the override. Removing that mod takes it away.
        if (const auto other = otherModOnSameLoader(game))
        {
            QSettings theirs;
            theirs.beginGroup(other->settingsGroup());
            theirs.beginGroup(game->settingsId());
            theirs.setValue("addedDllOverride"_L1, true);
        }
        else if (QString error; !WinePrefix::removeDllOverride(game, doorstopDll, &error))
        {
            failUninstall(error);
            return;
        }
        settings.remove("addedDllOverride"_L1);
    }
}

QStringList BepinexBuild::proxyDllsFor(const Game *game, const Game::LaunchOption &exe) const
{
    if (!game || exe.platform != Game::Platform::Windows)
        return {};
    return {QFileInfo{modInstallDirForGame(game, exe) + '/'_L1 + doorstopDll + ".dll"_L1}.absoluteFilePath()};
}

QStringList BepinexBuild::proxyDllsInGame(const Game *game) const
{
    // Whether or not Wine was told to load it: the file is there, and nothing else can be it
    QStringList found;
    for (const auto &exe : acceptableInstallCandidates(game))
    {
        if (!hasFilesFor(game, exe))
            continue;
        for (const auto &dll : proxyDllsFor(game, exe))
            if (QFileInfo::exists(dll) && !found.contains(dll))
                found << dll;
    }
    return found;
}

QMap<int, Game::LaunchOption> BepinexBuild::acceptableInstallCandidates(const Game *game) const
{
    auto options = GitHubZipExtractorMod::acceptableInstallCandidates(game);
    options.removeIf([this, game](const std::pair<int, Game::LaunchOption> &exe) {
        if (isIl2Cpp(game, exe.second) != forIl2Cpp())
            return true;
        // BepInEx 6 IL2CPP bleeding-edge builds only ship Linux x64 (Windows has both x64 and x86).
        if (forIl2Cpp() && exe.second.platform == Game::Platform::Linux && exe.second.arch == Game::Architecture::x86)
            return true;
        return false;
    });
    return options;
}

ModRelease::Asset BepinexBuild::chooseAssetToInstall(const Game *game, const Game::LaunchOption &exe) const
{
    Q_UNUSED(game)
    auto assets = currentRelease()->assets();
    assets.removeIf([&exe](const ModRelease::Asset &asset) {
        if (exe.platform == Game::Platform::Linux)
            return !asset.name.contains("linux"_L1, Qt::CaseInsensitive) &&
                   !asset.name.contains("unix"_L1, Qt::CaseInsensitive);
        if (exe.platform == Game::Platform::Windows)
            return !asset.name.contains("win"_L1, Qt::CaseInsensitive) &&
                   !asset.name.startsWith("BepInEx_x"_L1, Qt::CaseInsensitive);
        return true;
    });

    const auto archNeedle = exe.arch == Game::Architecture::x64 ? "x64"_L1 :
                            exe.arch == Game::Architecture::x86 ? "x86"_L1 :
                                                                  QLatin1StringView{};
    if (archNeedle.isEmpty())
        return {};

    for (const auto &asset : std::as_const(assets))
        if (asset.name.contains(archNeedle, Qt::CaseInsensitive))
            return asset;

    // Legacy BepInEx 5 Linux packages (BepInEx_unix_*.zip) bundle both x64 and x86 without an arch tag.
    if (exe.platform == Game::Platform::Linux)
    {
        for (const auto &asset : std::as_const(assets))
            if (!asset.name.contains("x64"_L1, Qt::CaseInsensitive) && !asset.name.contains("x86"_L1, Qt::CaseInsensitive))
                return asset;
    }
    return {};
}

// ------------------------------------------------------------ Mono (BepInEx 5)

Bepinex::Bepinex(QObject *parent)
    : BepinexBuild{parent}
{}

Bepinex *Bepinex::instance()
{
    static auto b = new Bepinex;
    return b;
}

Bepinex *Bepinex::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

bool Bepinex::hasFilesFor(const Game *game, const Game::LaunchOption &exe) const
{
    return QFileInfo::exists(modInstallDirForGame(game, exe) + "/BepInEx/core/BepInEx.dll"_L1);
}

void Bepinex::applyWindowsFixups(Game *game, const Game::LaunchOption &exe) const
{
    ensureDoorstopSearchPath(game, exe);
    ensureLegacyEntrypoint(game, exe);
}

void Bepinex::ensureDoorstopSearchPath(const Game *game, const Game::LaunchOption &exe) const
{
    const auto installDir = modInstallDirForGame(game, exe);

    // Only needed when the game bundles its own MonoMod (e.g. Haste_Data/Managed/MonoMod.Utils.dll). Otherwise the
    // stock doorstop config is correct and we leave it alone.
    const QFileInfo exeInfo{exe.executable};
    const QString managedDir = exeInfo.absolutePath() + '/' + exeInfo.completeBaseName() + "_Data/Managed"_L1;
    if (!QFileInfo::exists(managedDir + "/MonoMod.Utils.dll"_L1) &&
        !QFileInfo::exists(managedDir + "/MonoMod.RuntimeDetour.dll"_L1))
        return;

    // Without BepInEx there is no config to fix, and opening one for writing would leave a stray file behind
    QFile config{installDir + "/doorstop_config.ini"_L1};
    if (!config.exists())
        return;
    if (!config.open(QIODevice::ReadWrite))
    {
        qCWarning(BepinexLog) << "Could not open doorstop_config.ini to set DLL search path override";
        return;
    }

    // Doorstop 4 (BepInEx 5.4.23 and later) spells the key dll_search_path_override, Doorstop 3 dllSearchPathOverride.
    // Lines are edited in place, without a text mode, so everything else keeps its bytes and line endings.
    static const QRegularExpression key{R"(^\s*(dll_search_path_override|dllSearchPathOverride)\s*=\s*(.*?)\s*$)"_L1};
    const QString searchPath = "BepInEx\\core"_L1;
    auto lines = QString::fromLatin1(config.readAll()).split('\n');
    for (auto &line : lines)
    {
        const bool cr = line.endsWith('\r');
        const auto match = key.match(cr ? line.chopped(1) : line);
        if (!match.hasMatch())
            continue;

        // Someone who set this to something else (unstripped_corlib, say) needed that more than this fix
        if (!match.captured(2).isEmpty())
        {
            if (match.captured(2) != searchPath)
                qCInfo(BepinexLog) << "Leaving the doorstop DLL search path override at" << match.captured(2);
            return;
        }

        line = match.captured(1) + '=' + searchPath;
        if (cr)
            line += '\r';
        config.seek(0);
        config.resize(0);
        config.write(lines.join('\n').toLatin1());
        qCInfo(BepinexLog) << "Set doorstop DLL search path override for game with bundled MonoMod";
        return;
    }

    qCWarning(BepinexLog) << "doorstop_config.ini has no DLL search path override to set";
}

void Bepinex::ensureLegacyEntrypoint(const Game *game, const Game::LaunchOption &exe) const
{
    if (!game || exe.platform != Game::Platform::Windows)
        return;

    // Same cutoff Rai Pal uses when it copies BepInEx-legacy.cfg instead of the normal one. Yooka-Laylee is Unity
    // 5.4, and it crashed until this was set: https://github.com/Raicuparta/uuvr/issues/46#issuecomment-3414505945
    const auto version = game->engineVersion();
    if (version.isNull() || version >= QVersionNumber{5, 5})
        return;
    if (!hasFilesFor(game, exe))
        return;

    const auto path = modInstallDirForGame(game, exe) + "/BepInEx/config/BepInEx.cfg"_L1;
    if (!QDir{}.mkpath(QFileInfo{path}.absolutePath()))
    {
        qCWarning(BepinexLog) << "Could not create the BepInEx config folder to set the legacy entry point";
        return;
    }

    QFile config{path};
    if (!config.open(QIODevice::ReadWrite))
    {
        qCWarning(BepinexLog) << "Could not open BepInEx.cfg to set the legacy entry point";
        return;
    }

    const auto original = config.readAll();
    const bool crlf = original.contains("\r\n");
    auto text = QString::fromUtf8(original);
    if (text.endsWith("\r\n"_L1))
        text.chop(2);
    else if (text.endsWith('\n'))
        text.chop(1);
    auto lines = text.isEmpty() ? QStringList{} : text.split('\n');
    for (auto &line : lines)
    {
        if (line.endsWith('\r'))
            line.chop(1);
    }

    static const QRegularExpression sectionRe{R"(^\s*\[([^\]]*)\]\s*$)"_L1};
    static const QRegularExpression keyRe{R"(^\s*([A-Za-z0-9_.]+)\s*=\s*(.*?)\s*$)"_L1};
    const auto valueOf = [](const QString &line) {
        const auto match = keyRe.match(line.trimmed());
        return match.hasMatch() ? match.captured(2) : QString{};
    };
    const auto setValue = [](QString &line, const QString &value) {
        const auto eq = line.indexOf('=');
        line = line.left(eq + 1) + ' '_L1 + value;
    };

    int sectionAt = -1;
    int sectionEnd = lines.size();
    int typeLine = -1;
    int assemblyLine = -1;
    int methodLine = -1;
    bool inSection = false;
    for (int i = 0; i < lines.size(); ++i)
    {
        const auto trimmed = lines.at(i).trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith('#') || trimmed.startsWith(';'))
            continue;
        if (const auto section = sectionRe.match(trimmed); section.hasMatch())
        {
            if (inSection)
            {
                sectionEnd = i;
                break;
            }
            if (section.captured(1).compare("Preloader.Entrypoint"_L1, Qt::CaseInsensitive) == 0)
            {
                inSection = true;
                sectionAt = i;
            }
            continue;
        }
        if (!inSection)
            continue;
        const auto key = keyRe.match(trimmed);
        if (!key.hasMatch())
            continue;
        const auto name = key.captured(1);
        if (name.compare("Type"_L1, Qt::CaseInsensitive) == 0)
            typeLine = i;
        else if (name.compare("Assembly"_L1, Qt::CaseInsensitive) == 0)
            assemblyLine = i;
        else if (name.compare("Method"_L1, Qt::CaseInsensitive) == 0)
            methodLine = i;
    }

    bool changed = false;
    if (sectionAt < 0)
    {
        if (!lines.isEmpty() && !lines.constLast().isEmpty())
            lines << QString{};
        lines << "[Preloader.Entrypoint]"_L1 << "Assembly = UnityEngine.dll"_L1 << "Type = MonoBehaviour"_L1
              << "Method = .cctor"_L1;
        changed = true;
    }
    else
    {
        QStringList missing;
        if (assemblyLine < 0)
            missing << "Assembly = UnityEngine.dll"_L1;
        else if (valueOf(lines.at(assemblyLine)).compare("UnityEngine.CoreModule.dll"_L1, Qt::CaseInsensitive) == 0)
        {
            // That assembly does not exist before Unity 2017, so a cfg copied from a newer game cannot load
            setValue(lines[assemblyLine], "UnityEngine.dll"_L1);
            changed = true;
        }
        if (typeLine < 0)
            missing << "Type = MonoBehaviour"_L1;
        else
        {
            const auto type = valueOf(lines.at(typeLine));
            // Application is BepInEx's default, and it is the value that crashes these games. Anything else
            // (MonoBehaviour already, or Camera) was chosen on purpose.
            if (type.isEmpty() || type.compare("Application"_L1, Qt::CaseInsensitive) == 0)
            {
                setValue(lines[typeLine], "MonoBehaviour"_L1);
                changed = true;
            }
        }
        if (methodLine < 0)
            missing << "Method = .cctor"_L1;
        if (!missing.isEmpty())
        {
            for (int i = missing.size() - 1; i >= 0; --i)
                lines.insert(sectionEnd, missing.at(i));
            changed = true;
        }
    }

    if (!changed)
        return;

    const auto nl = crlf ? "\r\n"_L1 : "\n"_L1;
    config.seek(0);
    config.resize(0);
    config.write((lines.join(nl) + nl).toUtf8());
    qCInfo(BepinexLog) << "Set BepInEx entry point to MonoBehaviour for Unity" << version;
}

bool Bepinex::isThisFileTheActualModDownload(const QString &file) const
{
    return file.startsWith("BepInEx"_L1, Qt::CaseInsensitive) &&
           ((file.contains("linux"_L1, Qt::CaseInsensitive) || file.contains("unix", Qt::CaseInsensitive)) ||
            (file.contains("win"_L1, Qt::CaseInsensitive) || file.startsWith("BepInEx_x"_L1, Qt::CaseInsensitive))) &&
           !file.contains("IL2CPP"_L1, Qt::CaseInsensitive) && !file.contains("NET."_L1, Qt::CaseInsensitive);
}

// ------------------------------------------------------------ IL2CPP (BepInEx 6 BE)

BepinexIl2Cpp::BepinexIl2Cpp(QObject *parent)
    : BepinexBuild{parent}
{}

BepinexIl2Cpp *BepinexIl2Cpp::instance()
{
    static auto b = new BepinexIl2Cpp;
    return b;
}

BepinexIl2Cpp *BepinexIl2Cpp::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

bool BepinexIl2Cpp::hasFilesFor(const Game *game, const Game::LaunchOption &exe) const
{
    return QFileInfo::exists(modInstallDirForGame(game, exe) + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll"_L1);
}

bool BepinexIl2Cpp::isThisFileTheActualModDownload(const QString &file) const
{
    return file.startsWith("BepInEx-Unity.IL2CPP-"_L1, Qt::CaseInsensitive) &&
           (file.contains("-win-"_L1, Qt::CaseInsensitive) || file.contains("-linux-"_L1, Qt::CaseInsensitive)) &&
           file.endsWith(".zip"_L1, Qt::CaseInsensitive);
}

void BepinexIl2Cpp::fetchReleases(int maxAgeSeconds)
{
    const auto cacheFile = path(Paths::CachedReleasesJSON);
    if (GitHub::cacheIsFresh(cacheFile, maxAgeSeconds))
    {
        qCDebug(BepinexLog) << "BepInEx (IL2CPP) release list was checked recently; using the saved copy";
        return;
    }

    DownloadManager::instance()->download(
        QNetworkRequest{QUrl{bleedingBuildsUrl}},
        "%1 release information"_L1.arg(displayName()),
        false,
        [this, cacheFile](const QByteArray &data) {
            const auto releases = parseBleedingBuildsHtml(data);
            if (releases.isEmpty())
            {
                qCWarning(BepinexLog) << "Could not parse any IL2CPP builds from" << bleedingBuildsUrl;
                return;
            }

            QSaveFile cache{cacheFile};
            const auto bytes = QJsonDocument{releases}.toJson(QJsonDocument::Compact);
            if (!cache.open(QIODevice::WriteOnly) || cache.write(bytes) != bytes.size() || !cache.commit())
            {
                qCWarning(BepinexLog) << "Could not write" << cacheFile << ":" << cache.errorString();
                return;
            }
            GitHub::noteCacheChecked(cacheFile);
            parseReleaseInfoJson();
        },
        [](const QNetworkReply::NetworkError, const QString &errorMessage) {
            qCInfo(BepinexLog) << "Error while fetching BepInEx (IL2CPP) releases:" << errorMessage;
        });
}
