#include "UEVRAFW.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocale>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include "Aptabase.h"
#include "Dotnet.h"
#include "DownloadManager.h"
#include "GitHub.h"
#include "UEVR.h"
#include "UevrPlugins.h"
#include "UevrProfiles.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(UEVRAFWLog, "uevr.afw")

namespace
{
    // PureDark's AFW build adds Alternate Frame Warping as rendering method index 3
    // (Native Stereo=0, Synchronized Sequential=1, Alternating/AFR=2).
    const auto renderingMethodAfw = "3"_L1;
    const auto ghostingFixKey = "VR_GhostingFix"_L1;
    const auto renderingMethodKey = "VR_RenderingMethod"_L1;
    // Joeyhodge builds expose "Bootstrap Separate View States" as this toggle.
    const auto bootstrapKey = "VR_GhostingFixBootstrapViewStates"_L1;

    // UEVR writes %APPDATA%/UnrealVRMod/<exe>/config.txt, where <exe> is the stem of the process
    // it injects. Under Proton that is usually drive_c/users/steamuser/AppData/Roaming; custom
    // prefixes may use another Windows user. Stems are shipping-first, so the first existing file
    // is the one UEVR is most likely to read, and a new file is created under that same stem.
    QStringList candidateConfigPaths(const Game *game)
    {
        QStringList paths;
        if (!game || game->winePrefix().isEmpty())
            return paths;
        const auto stems = UevrPlugins::exeStems(game);
        if (stems.isEmpty())
            return paths;

        const auto isSystemUser = [](const QString &name) {
            return name.compare("Public"_L1, Qt::CaseInsensitive) == 0 ||
                   name.compare("Default"_L1, Qt::CaseInsensitive) == 0 ||
                   name.compare("Default User"_L1, Qt::CaseInsensitive) == 0 ||
                   name.compare("All Users"_L1, Qt::CaseInsensitive) == 0;
        };

        const QDir users{QDir{game->winePrefix()}.filePath("drive_c/users"_L1)};
        // Prefer steamuser, then the current Linux user, then other non-system user profiles.
        QStringList names;
        if (users.exists("steamuser"_L1))
            names << "steamuser"_L1;
        if (const auto hostUser = qEnvironmentVariable("USER");
            !hostUser.isEmpty() && !isSystemUser(hostUser) && users.exists(hostUser) && !names.contains(hostUser))
            names << hostUser;
        for (const auto &entry : users.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            if (!isSystemUser(entry) && !names.contains(entry))
                names << entry;
        if (names.isEmpty())
            names << "steamuser"_L1;

        for (const auto &exe : stems)
        {
            for (const auto &name : names)
                paths << users.filePath(name + "/AppData/Roaming/UnrealVRMod/"_L1 + exe + "/config.txt"_L1);
        }
        return paths;
    }

    // The stem UEVR attaches to, even when that config.txt does not exist yet. The first existing file
    // can be the launcher stub, and the Shipping process never reads it.
    QString configPathToWrite(const Game *game)
    {
        const auto candidates = candidateConfigPaths(game);
        if (candidates.isEmpty())
            return {};
        return QFileInfo{candidates.constFirst()}.absoluteFilePath();
    }

    QHash<QString, QString> readConfigValues(const QString &path)
    {
        QHash<QString, QString> values;
        QFile file{path};
        if (!file.open(QFile::ReadOnly))
            return values;
        const auto text = QString::fromUtf8(file.readAll());
        static const QRegularExpression line{R"(^\s*([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$)"_L1};
        for (auto raw : text.split('\n'_L1))
        {
            if (raw.endsWith('\r'_L1))
                raw.chop(1);
            const auto match = line.match(raw);
            if (match.hasMatch())
                values.insert(match.captured(1), match.captured(2));
        }
        return values;
    }

    bool truthy(const QString &value)
    {
        const auto lower = value.trimmed().toLower();
        return lower == "true"_L1 || lower == "1"_L1 || lower == "yes"_L1;
    }

    // Upsert Key=value lines without disturbing comments or unrelated settings.
    bool writeConfigValues(const QString &path, const QHash<QString, QString> &wanted, QString *error)
    {
        QDir{}.mkpath(QFileInfo{path}.absolutePath());

        QString newline = "\n"_L1;
        QStringList lines;
        QSet<QString> seen;
        if (QFileInfo::exists(path))
        {
            QFile in{path};
            if (!in.open(QFile::ReadOnly))
            {
                *error = "Couldn't read %1."_L1.arg(path);
                return false;
            }
            auto text = QString::fromUtf8(in.readAll());
            if (text.contains("\r\n"_L1))
                newline = "\r\n"_L1;
            text.replace("\r\n"_L1, "\n"_L1);
            text.replace('\r'_L1, '\n'_L1);
            const bool trailing = text.endsWith('\n'_L1);
            if (trailing)
                text.chop(1);
            lines = text.isEmpty() ? QStringList{} : text.split('\n'_L1);

            static const QRegularExpression keyed{R"(^(\s*)([A-Za-z0-9_]+)(\s*=\s*)(.*)$)"_L1};
            for (auto &line : lines)
            {
                const auto match = keyed.match(line);
                if (!match.hasMatch())
                    continue;
                const auto key = match.captured(2);
                if (!wanted.contains(key))
                    continue;
                line = match.captured(1) + key + match.captured(3) + wanted.value(key);
                seen.insert(key);
            }
        }

        for (auto it = wanted.cbegin(); it != wanted.cend(); ++it)
            if (!seen.contains(it.key()))
                lines << it.key() + '=' + it.value();

        QSaveFile out{path};
        if (!out.open(QFile::WriteOnly | QFile::Truncate))
        {
            *error = "Couldn't write %1."_L1.arg(path);
            return false;
        }
        const auto body = lines.join(newline) + newline;
        if (out.write(body.toUtf8()) != body.toUtf8().size() || !out.commit())
        {
            *error = "Couldn't save %1."_L1.arg(path);
            return false;
        }
        return true;
    }

    QVariantMap hint(const QString &key,
                     const QString &title,
                     const QString &detail,
                     const QString &state,
                     const QString &action = {},
                     const QString &actionLabel = {})
    {
        QVariantMap step{{"key"_L1, key}, {"title"_L1, title}, {"detail"_L1, detail}, {"state"_L1, state}};
        if (!action.isEmpty())
        {
            step["action"_L1] = action;
            step["actionLabel"_L1] = actionLabel;
        }
        return step;
    }
} // namespace

UEVRAFW::UEVRAFW(QObject *parent)
    : Mod{parent}
{
    // Execute downloads on the first event tick to give time for the download
    // manager to initialize
    QTimer::singleShot(0, this, [this] {
        // What was saved last time is there at once. GitHub is asked when that copy is old enough to be worth a request.
        parseReleaseInfoJson();
        fetchReleases(GitHub::releaseListMaxAgeSeconds);
    });
}

UEVRAFW *UEVRAFW::instance()
{
    static auto u = new UEVRAFW;
    return u;
}

UEVRAFW *UEVRAFW::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QString UEVRAFW::info() const
{
    return "DX12 only (Kaon adds -dx12). Turn on DLSS or DLAA in the game, inject as usual, then pick Alternate "
           "Frame Warping in the in-game menu and enable Ghosting Fix. Joeyhodge builds also need Bootstrap "
           "Separate View States. About 500 MB extra VRAM. Nightly covers older UE titles; joeyhodge targets UE "
           "5.5-5.8. AMD/Intel GPUs need OptiScaler (optional tools) for a DLSS path."_L1;
}

QString UEVRAFW::launchOptions() const
{
    // PureDark: AFW only supports DX12. Prefer the game's built-in DX12 path over DX11.
    return "%command% -dx12"_L1;
}

QStringList UEVRAFW::conflictingLaunchOptions() const
{
    return {"-dx11"_L1, "-d3d11"_L1};
}

const QLoggingCategory &UEVRAFW::logger() const
{
    return UEVRAFWLog();
}

QList<Mod *> UEVRAFW::dependencies() const
{
    return {Dotnet::instance()};
}

bool UEVRAFW::isInstalledForGame(const Game *) const
{
    return currentRelease() && currentRelease()->downloaded();
}

bool UEVRAFW::isJoeyhodgeRelease(const ModRelease *release) const
{
    return release && release->name().contains("joeyhodge"_L1, Qt::CaseInsensitive);
}

QString UEVRAFW::configFileForGame(const Game *game) const
{
    // Empty unless the file is already there. A path for a file we might create is what made the
    // settings button show up for a mod that has no settings schema.
    for (const auto &path : candidateConfigPaths(game))
        if (QFileInfo::exists(path))
            return QFileInfo{path}.absoluteFilePath();
    return {};
}

bool UEVRAFW::recommendedConfigApplied(const Game *game) const
{
    const auto path = configPathToWrite(game);
    if (path.isEmpty() || !QFileInfo::exists(path))
        return false;
    const auto values = readConfigValues(path);
    if (values.value(renderingMethodKey) != renderingMethodAfw || !truthy(values.value(ghostingFixKey)))
        return false;
    if (isJoeyhodgeRelease(currentRelease()) && !truthy(values.value(bootstrapKey)))
        return false;
    return true;
}

bool UEVRAFW::isVramWarningDismissed() const
{
    QSettings settings;
    settings.beginGroup(settingsGroup());
    return settings.value("hideVramWarning"_L1, false).toBool();
}

void UEVRAFW::setVramWarningDismissed(bool dismissed)
{
    QSettings settings;
    settings.beginGroup(settingsGroup());
    settings.setValue("hideVramWarning"_L1, dismissed);
    qCInfo(UEVRAFWLog) << "AFW VRAM warning dismissed:" << dismissed;
}

bool UEVRAFW::applyRecommendedConfig(Game *game, QString *error)
{
    QString localError;
    auto *err = error ? error : &localError;
    if (!game)
    {
        *err = "No game selected."_L1;
        return false;
    }
    if (game->winePrefix().isEmpty() || !QFileInfo::exists(game->winePrefix() + "/system.reg"_L1))
    {
        *err = "Launch the game once so it has a Proton prefix, then try again."_L1;
        return false;
    }
    if (UevrPlugins::exeStems(game).isEmpty())
    {
        *err = "Kaon couldn't find a Windows executable for %1."_L1.arg(game->name());
        return false;
    }
    // The import would copy its own config.txt over this one, or this over the import's
    if (UevrProfiles::isImporting(game))
    {
        *err = UevrProfiles::manageHoldReason(game);
        return false;
    }

    // These settings are AFW's alone. Whatever another UEVR build left in the file is put aside for it first, so this
    // never writes into that build's settings.
    UevrProfiles::switchConfigTo(game, settingsGroup());

    QHash<QString, QString> wanted{{renderingMethodKey, renderingMethodAfw}, {ghostingFixKey, "true"_L1}};
    if (isJoeyhodgeRelease(currentRelease()))
        wanted.insert(bootstrapKey, "true"_L1);

    const auto path = configPathToWrite(game);
    if (path.isEmpty())
    {
        *err = "Kaon couldn't find where UEVR stores settings for this game."_L1;
        return false;
    }
    if (!writeConfigValues(path, wanted, err))
        return false;

    qCInfo(UEVRAFWLog) << "Wrote AFW recommended config to" << path;
    return true;
}

bool UEVRAFW::runHintAction(Game *game, const QString &action)
{
    if (action == "dismissAfwVram"_L1)
    {
        setVramWarningDismissed(true);
        return true;
    }
    if (action != "applyAfwConfig"_L1)
        return false;
    // GameStatus::runStep handles this action itself and reports a failure. This path only logs one.
    QString error;
    if (!applyRecommendedConfig(game, &error))
        qCWarning(UEVRAFWLog) << "AFW config apply failed:" << error;
    return true;
}

QVariantList UEVRAFW::softHints(const Game *game) const
{
    QVariantList out;
    if (!game)
        return out;

    // AFW hooks the game's upscaler (DLSS/DLAA, or FSR3 on recent builds). OptiScaler is only a
    // bridge between upscalers the game already has, so a game shipping none has nothing for
    // either to hook. Warn-only: statically linked FSR/TSR leaves no files to find.
    if (QFileInfo{game->installDir()}.isDir())
    {
        const auto upscalers = game->upscalerInputs();
        if (upscalers.isEmpty())
            out << hint("afwUpscaler"_L1,
                        "No upscaler found"_L1,
                        "Kaon couldn't find DLSS, FSR, or XeSS files in this game. AFW hooks into the game's "
                        "upscaler (DLSS/DLAA, or FSR3 on recent builds), and OptiScaler can only replace an "
                        "upscaler the game already has. If the graphics settings have no such option, use "
                        "stock UEVR instead."_L1,
                        "warn"_L1);
        else if (!upscalers.contains("DLSS"_L1))
            out << hint("afwUpscaler"_L1,
                        "No DLSS entry point"_L1,
                        "Found %1 but no DLSS. AFW hooks the DLSS path (recent builds also take FSR3): pick the "
                        "upscaler in the game's settings and try OptiScaler with DLSS output (Insert overlay) "
                        "as the bridge. Stock UEVR remains the fallback."_L1.arg(QLocale{}.createSeparatedList(upscalers)),
                        "warn"_L1);
    }

    const bool applied = recommendedConfigApplied(game);
    const bool joey = isJoeyhodgeRelease(currentRelease());
    QString detail = "After inject, open the UEVR menu (Insert): set Rendering Method to Alternate Frame Warping and enable "
                     "Ghosting Fix"_L1;
    if (joey)
        detail += ", plus Bootstrap Separate View States"_L1;
    detail += ". Also turn on DLSS or DLAA in the game's graphics settings before injecting."_L1;
    if (applied)
        out << hint("afwSetup"_L1,
                    "AFW in-game setup"_L1,
                    "Recommended config is set (AFW + Ghosting Fix"_L1 + (joey ? " + Bootstrap"_L1 : QString{}) +
                        "). Still enable DLSS/DLAA in the game itself."_L1,
                    "ok"_L1);
    else
        out << hint(
            "afwSetup"_L1, "AFW in-game setup"_L1, detail, "warn"_L1, "applyAfwConfig"_L1, "Write recommended config"_L1);

    if (!isVramWarningDismissed())
        out << hint("afwVram"_L1,
                    "AFW VRAM"_L1,
                    "Alternate Frame Warping uses about 500 MB of extra VRAM. If the game hitches to single-digit FPS, "
                    "lower resolution or disable AFW."_L1,
                    "warn"_L1,
                    "dismissAfwVram"_L1,
                    "Don't show again"_L1);
    return out;
}

void UEVRAFW::downloadRelease(ModRelease *release)
{
    if (!release || release->assets().isEmpty())
        return;

    Aptabase::instance()->track("download-"_L1 + settingsGroup(), {{"version"_L1, release->name()}});

    const auto releaseId = release->id();
    const auto asset = release->assets().constFirst();
    const QString targetDir = path(Paths::BasePath) + '/' + QString::number(releaseId);
    downloadAndUnpack(
        release,
        asset,
        targetDir,
        "UEVRInjector.exe"_L1,
        [this, releaseId, targetDir] {
            // A release refresh may have replaced the ModRelease this download started with.
            if (auto *downloaded = releaseFromId(releaseId))
            {
                downloaded->setDownloaded(true);
                UevrReleases::remember(downloaded, targetDir);
            }
        },
        [](const QString &dir) {
            // AFW is inert without PureDark's plugin; refuse a zip that only has stock UEVR files.
            return QFileInfo::exists(dir + "/PDAFWPlugin.dll"_L1) ?
                       QString{} :
                       "That download has no PDAFWPlugin.dll in it, so Kaon can't use it as UEVR AFW."_L1;
        });
}

void UEVRAFW::deleteRelease(ModRelease *release)
{
    if (!release || !release->downloaded())
        return;

    QDir installDir{path(Paths::BasePath) + '/' + QString::number(release->id())};
    if (!installDir.removeRecursively())
        return;
    release->setDownloaded(false);
    if (release->assets().isEmpty())
        UevrReleases::dropDeleted(this, release, [this] { parseReleaseInfoJson(); });
}

QStringList UEVRAFW::installedPlugins(Game *game)
{
    return UevrPlugins::installedPluginNames(game);
}

QString UEVRAFW::installPlugin(Game *game, const QUrl &source)
{
    const auto error = UevrPlugins::installPlugin(game, source);
    if (!error.isEmpty())
        return error;
    Aptabase::instance()->track("install-uevr-afw-plugin"_L1, {{"game"_L1, game ? game->name() : QString{}}});
    emit installedInGameChanged(game);
    return {};
}

QString UEVRAFW::removePlugin(Game *game, const QString &fileName)
{
    const auto error = UevrPlugins::removePlugin(game, fileName);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString UEVRAFW::pluginHoldReason(Game *game)
{
    return UevrPlugins::manageHoldReason(game);
}

QString UEVRAFW::profileName(Game *game)
{
    return UevrProfiles::installedProfileName(game);
}

void UEVRAFW::importProfile(Game *game, const QUrl &source, bool trustDlls)
{
    importProfileInBackground(game, source, trustDlls, [](Game *game) {
        Aptabase::instance()->track("import-uevr-afw-profile"_L1, {{"game"_L1, game->name()}});
    });
}

QString UEVRAFW::removeProfile(Game *game)
{
    const auto error = UevrProfiles::removeProfile(game);
    if (!error.isEmpty())
        return error;
    emit installedInGameChanged(game);
    return {};
}

QString UEVRAFW::profileHoldReason(Game *game)
{
    return UevrProfiles::manageHoldReason(game);
}

void UEVRAFW::launchModImpl(Game *game)
{
    Wine::instance()->runInWine(currentRelease()->name(), game, path(Paths::CurrentInjector), true);
}

void UEVRAFW::autoLaunchImpl(Game *game)
{
    // The frontend auto-injects on --attach=<process>, waiting for it when it isn't up yet
    const auto stems = UevrPlugins::exeStems(game);
    const QStringList args = stems.isEmpty() ? QStringList{} : QStringList{"--attach="_L1 + stems.constFirst()};
    Wine::instance()->runInWine(currentRelease()->name(), game, path(Paths::CurrentInjector), args, {}, {}, true);
}

QString UEVRAFW::path(const Paths p) const
{
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + '/' + settingsGroup();
    switch (p)
    {
    case Paths::BasePath:
        return base;
    case Paths::CurrentInjector:
        return base + '/' + QString::number(currentRelease()->id()) + "/UEVRInjector.exe"_L1;
    case Paths::CachedReleasesJSON:
        return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/%1_releases.json"_L1.arg(settingsGroup());
    default:
        return {};
    }
}

bool UEVRAFW::isComplete(qint64 releaseId) const
{
    const auto dir = path(Paths::BasePath) + '/' + QString::number(releaseId);
    return QFileInfo::exists(dir + "/UEVRInjector.exe"_L1) && QFileInfo::exists(dir + "/PDAFWPlugin.dll"_L1);
}

void UEVRAFW::refreshReleases()
{
    fetchReleases(0);
}

void UEVRAFW::fetchReleases(int maxAgeSeconds)
{
    QNetworkRequest req{{"https://api.github.com/repos/PureDark/UEVR/releases?per_page=100"_L1}};
    req.setRawHeader("X-GitHub-Api-Version"_ba, "2022-11-28"_ba);

    DownloadManager::instance()->refreshCached(
        req,
        "UEVR AFW release information"_L1,
        path(Paths::CachedReleasesJSON),
        [this](bool changed) {
            if (changed || m_releases.isEmpty())
                parseReleaseInfoJson();
        },
        [](const QString &errorMessage) { qCInfo(UEVRAFWLog) << "Error while fetching releases:" << errorMessage; },
        maxAgeSeconds);
}

void UEVRAFW::parseReleaseInfoJson()
{
    // A list that isn't there yet is empty: downloaded builds are still listed
    const auto releases = GitHub::readCachedList(path(Paths::CachedReleasesJSON));

    const qint64 currentId = currentRelease() ? currentRelease()->id() : m_lastCurrentReleaseId;

    // Each GitHub release ships two injector builds. Neither is a Kaon nightly: "nightly" here means the
    // build is based on praydog's UEVR nightly, and "joeyhodge" is the UE 5.5-5.8 fork. They are listed as
    // separate versions so a profile can ask for one of them. Asset ids are unique, unlike the shared release id.
    QList<ModRelease *> parsed;
    auto appendVariant = [this, &parsed](const QJsonValue &release,
                                         const QString &prefix,
                                         const QString &variant,
                                         const QString &variantLabel) {
        auto releaseName = release["name"_L1].toString();
        if (releaseName.isEmpty())
            releaseName = release["tag_name"_L1].toString();
        const auto published = QDateTime::fromString(release["published_at"_L1].toString(), Qt::ISODate);
        // Identical timestamps sort unstably. Keep the nightly-based build above the joeyhodge build.
        const auto timestamp = variant == "nightly"_L1 ? published : published.addMSecs(-1);

        for (const auto &asset : release["assets"_L1].toArray())
        {
            const auto assetName = asset["name"_L1].toString();
            if (!assetName.startsWith(prefix, Qt::CaseInsensitive) || !assetName.endsWith(".zip"_L1, Qt::CaseInsensitive))
                continue;

            const qint64 id = asset["id"_L1].toInteger();
            if (id <= 0)
                continue;

            const auto dir = path(Paths::BasePath) + '/' + QString::number(id);
            const auto downloaded = isComplete(id);

            QList<ModRelease::Asset> assets;
            assets.push_back({
                .id = id,
                .name = assetName,
                .url = {asset["browser_download_url"_L1].toString()},
                .timestamp = QDateTime::fromString(asset["updated_at"_L1].toString(), Qt::ISODate),
                .size = asset["size"_L1].toInteger(),
                .digest = asset["digest"_L1].toString(),
            });

            const bool prerelease = release["prerelease"_L1].toBool();
            parsed.push_back(new ModRelease{
                id, releaseName + " - "_L1 + variantLabel, timestamp, false, prerelease, downloaded, assets, this});
            if (downloaded)
                UevrReleases::remember(parsed.constLast(), dir);
        }
    };

    for (const auto &release : releases.array())
    {
        if (release["draft"_L1].toBool())
            continue;
        appendVariant(release, "UEVR-nightly_AFW_"_L1, "nightly"_L1, "nightly (UE <=5.4)"_L1);
        appendVariant(release, "UEVR-joeyhodge_AFW_"_L1, "joeyhodge"_L1, "joeyhodge (UE 5.5-5.8)"_L1);
    }

    if (parsed.isEmpty() && releases.isArray())
        qCWarning(UEVRAFWLog) << "No UEVR AFW releases found";
    // Downloaded builds GitHub no longer lists
    parsed += UevrReleases::unlisted(path(Paths::BasePath), parsed, [this](qint64 id) { return isComplete(id); }, this);
    // Keep the old list when there is nothing to replace it with, so the current release never points at a deleted one.
    // Less what can't be used any more: a build deleted after GitHub stopped listing it can't be downloaded again.
    const bool keepOld = parsed.isEmpty();
    if (keepOld)
        parsed = UevrReleases::usable(m_releases);
    if (keepOld && parsed.size() == m_releases.size())
        return;

    beginResetModel();
    for (const auto release : std::as_const(m_releases))
        if (!parsed.contains(release))
            release->deleteLater();
    m_releases = parsed;
    endResetModel();

    if (m_releases.isEmpty())
    {
        clearCurrentRelease();
        return;
    }

    UevrReleases::restorePicked(this, currentId, m_releases.constFirst()->id());
}
