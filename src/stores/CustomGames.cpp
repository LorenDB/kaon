#include "CustomGames.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

#include "Aptabase.h"
#include "GameStatus.h"
#include "LaunchOptions.h"
#include "Launcher.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(CustomGameLog, "custom")

namespace
{
    QString inferInstallDir(const QString &executable)
    {
        const QFileInfo fi{executable};
        QDir dir = fi.absoluteDir();
        // Unreal games place their real binary under <root>/<Project>/Binaries/Win64/ (or Win32/Linux).
        const auto archDir = dir.dirName();
        if (archDir.compare("Win64"_L1, Qt::CaseInsensitive) == 0 ||
            archDir.compare("Win32"_L1, Qt::CaseInsensitive) == 0 ||
            archDir.compare("Linux"_L1, Qt::CaseInsensitive) == 0)
        {
            QDir probe = dir;
            if (probe.cdUp() && probe.dirName().compare("Binaries"_L1, Qt::CaseInsensitive) == 0 && probe.cdUp())
            {
                const QDir projectDir = probe;
                if (probe.cdUp() && QDir{probe.filePath("Engine"_L1)}.exists())
                    return probe.absolutePath();
                return projectDir.absolutePath();
            }
        }
        return dir.absolutePath();
    }
} // namespace

class CustomGame : public Game
{
    Q_OBJECT

public:
    CustomGame(const QJsonObject &json, const QString &defaultWine, const QString &defaultPrefix, QObject *parent)
        : Game{parent}
    {
        m_id = json["id"_L1].toString();
        qCDebug(CustomGameLog) << "Creating game:" << m_id;

        m_name = json["name"_L1].toString();
        m_installDir = json["installDir"_L1].toString();
        m_winePrefix = json["winePrefix"_L1].toString();
        if (m_winePrefix.isEmpty())
            m_winePrefix = defaultPrefix;
        m_wineBinary = json["wineBinary"_L1].toString();
        if (m_wineBinary.isEmpty())
            m_wineBinary = defaultWine;
        m_cardImage = json["cardImage"_L1].toString();
        m_heroImage = json["heroImage"_L1].toString();
        m_logoImage = json["logoImage"_L1].toString();
        m_icon = json["icon"_L1].toString();
        m_logoWidth = json["logoWidth"_L1].toDouble();
        m_logoHeight = json["logoHeight"_L1].toDouble();
        m_logoHPosition = json["logoHPosition"_L1].toVariant().value<LogoPosition>();
        m_logoVPosition = json["logoVPosition"_L1].toVariant().value<LogoPosition>();

        m_type = AppType::Game;
        m_canLaunch = true;

        LaunchOption lo;
        lo.executable = QFileInfo{json["executable"_L1].toString()}.absoluteFilePath();
        if (m_installDir.isEmpty() && !lo.executable.isEmpty())
            m_installDir = inferInstallDir(lo.executable);
        if (lo.executable.endsWith(".exe"_L1, Qt::CaseInsensitive))
            lo.platform = Platform::Windows;
        else
            lo.platform = Platform::Linux;
        m_executables[0] = lo;

        detectGameEngine();
        detectArchitectures();
        detectAnticheat();

        m_valid = !m_installDir.isEmpty() && QFileInfo::exists(m_executables[0].executable);
    }

    CustomGame(const QString &name, const QString &executable, QObject *parent)
        : CustomGame{name, executable, Wine::instance()->whichWine(), Wine::instance()->defaultWinePrefix(), parent}
    {}

    CustomGame(
        const QString &name, const QString &executable, const QString &wine, const QString &winePrefix, QObject *parent)
        : Game{parent}
    {
        m_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        qCDebug(CustomGameLog) << "Creating game:" << m_id;

        m_name = name;
        const auto absExe = QFileInfo{executable}.absoluteFilePath();
        m_installDir = inferInstallDir(absExe);
        m_type = AppType::Game;
        m_canLaunch = true;
        m_wineBinary = wine.isEmpty() ? Wine::instance()->whichWine() : wine;
        m_winePrefix = winePrefix.isEmpty() ? Wine::instance()->defaultWinePrefix() : winePrefix;

        LaunchOption lo;
        lo.executable = absExe;
        if (lo.executable.endsWith(".exe"_L1, Qt::CaseInsensitive))
            lo.platform = Platform::Windows;
        else
            lo.platform = Platform::Linux;
        m_executables[0] = lo;

        detectGameEngine();
        detectArchitectures();
        detectAnticheat();

        m_valid = !m_installDir.isEmpty() && QFileInfo::exists(m_executables[0].executable);
    }

    Store store() const override { return Store::Custom; }

    void launch() const override
    {
        if (m_executables.isEmpty())
            return;
        const auto lo = m_executables.first();
        qCInfo(CustomGameLog) << "Launching" << lo.executable;

        // Nobody can type launch options for a game that Kaon starts itself, so Kaon passes on what its mods need
        const auto options = LaunchOptions::parse(GameStatus::instance()->launchOptions(this));
        if (lo.platform == Platform::Windows)
        {
            Wine::instance()->runInWine(
                m_name, this, lo.executable, options.arguments, [] {}, [] {}, false, {}, options.env);
        }
        else if (lo.platform == Platform::Linux)
        {
            auto process = new QProcess;
            const auto workDir = !m_installDir.isEmpty() ? m_installDir : QFileInfo{lo.executable}.absolutePath();
            process->setWorkingDirectory(workDir);
            if (!options.env.isEmpty())
            {
                auto env = QProcessEnvironment::systemEnvironment();
                for (auto it = options.env.cbegin(); it != options.env.cend(); ++it)
                    env.insert(it.key(), it.value());
                process->setProcessEnvironment(env);
            }
            connect(process, &QProcess::finished, process, &QObject::deleteLater);
            connect(process, &QProcess::finished, this, [process, exe = lo.executable] {
                if (process->exitCode() != 0)
                    qCWarning(CustomGameLog) << "Running" << exe << "failed with exit code" << process->exitCode()
                                             << "and error" << process->error();
            });
            connect(process, &QProcess::errorOccurred, process, [process, exe = lo.executable](QProcess::ProcessError err) {
                qCWarning(CustomGameLog) << "Running" << exe << "encountered error" << err << process->errorString();
                if (err == QProcess::FailedToStart)
                    process->deleteLater();
            });
            process->start(lo.executable, options.arguments);
        }
    }

    QString executable() const
    {
        if (m_executables.isEmpty())
            return {};
        return m_executables.first().executable;
    }
};

namespace
{
    QString configFilePath()
    {
        return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/custom_games.json"_L1;
    }

    QJsonObject serializeGame(Game *game)
    {
        QJsonObject json;
        json["id"_L1] = game->id();
        json["name"_L1] = game->name();
        json["installDir"_L1] = game->installDir();
        json["winePrefix"_L1] = game->winePrefix();
        json["wineBinary"_L1] = game->wineBinary();
        json["cardImage"_L1] = game->cardImage();
        json["heroImage"_L1] = game->heroImage();
        json["logoImage"_L1] = game->logoImage();
        json["icon"_L1] = game->icon();
        json["logoWidth"_L1] = game->logoWidth();
        json["logoHeight"_L1] = game->logoHeight();
        json["logoHPosition"_L1] = game->logoHPosition();
        json["logoVPosition"_L1] = game->logoVPosition();
        if (const auto cg = dynamic_cast<CustomGame *>(game); cg)
            json["executable"_L1] = cg->executable();
        return json;
    }

    bool readConfigArray(const QString &path, QJsonArray *out)
    {
        QFile file{path};
        if (!file.exists())
        {
            *out = {};
            return true;
        }
        if (!file.open(QIODevice::ReadOnly))
        {
            qCWarning(CustomGameLog) << "Failed to read custom games config:" << file.errorString();
            return false;
        }
        QJsonParseError parseError{};
        const auto doc = QJsonDocument::fromJson(file.readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isArray())
        {
            qCWarning(CustomGameLog) << "Failed to parse custom games config:" << parseError.errorString();
            return false;
        }
        *out = doc.array();
        return true;
    }

    bool writeConfigArray(const QString &path, const QJsonArray &arr)
    {
        if (!QDir{}.mkpath(QFileInfo{path}.absolutePath()))
        {
            qCWarning(CustomGameLog) << "Failed to create config directory for" << path;
            return false;
        }
        QSaveFile file{path};
        if (!file.open(QIODevice::WriteOnly))
        {
            qCWarning(CustomGameLog) << "Failed to write custom games config:" << file.errorString();
            return false;
        }
        const auto bytes = QJsonDocument{arr}.toJson();
        if (file.write(bytes) != bytes.size() || !file.commit())
        {
            qCWarning(CustomGameLog) << "Failed to commit custom games config:" << file.errorString();
            return false;
        }
        return true;
    }
} // namespace

CustomGames *CustomGames::instance()
{
    static auto c = new CustomGames;
    return c;
}

CustomGames *CustomGames::create(QQmlEngine *qml, QJSEngine *js)
{
    return instance();
}

Game *CustomGames::addGame(const QString &name, const QString &executable, const QString &wine, const QString &winePrefix)
{
    if (QFileInfo fi{executable}; fi.exists() && fi.isFile())
    {
        if (auto g = new CustomGame{name, executable, wine, winePrefix, this}; g->isValid())
        {
            beginInsertRows({}, m_games.size(), m_games.size());
            m_games.push_back(g);
            endInsertRows();
            {
                // Merge into the on-disk file so adding a game before initial scan finishes (or while
                // another custom game lives on an unmounted drive) never erases existing entries.
                QMutexLocker lock{&m_configMutex};
                const auto path = configFilePath();
                QJsonArray arr;
                if (readConfigArray(path, &arr))
                {
                    const auto serialized = serializeGame(g);
                    const auto id = g->id();
                    bool replaced = false;
                    for (int i = 0; i < arr.size(); ++i)
                    {
                        if (!id.isEmpty() && arr.at(i).toObject()["id"_L1].toString() == id)
                        {
                            arr[i] = serialized;
                            replaced = true;
                            break;
                        }
                    }
                    if (!replaced)
                        arr.push_back(serialized);
                    writeConfigArray(path, arr);
                }
            }
            scanAgainIfBusy();
            return g;
        }
        else
            g->deleteLater();
    }

    return nullptr;
}

void CustomGames::deleteGame(Game *game)
{
    if (!m_games.contains(game))
        return;

    const auto id = game->id();
    const auto cg = dynamic_cast<CustomGame *>(game);
    const auto exe = cg ? cg->executable() : QString{};

    if (Launcher::instance()->game() == game)
        Launcher::instance()->stop();

    const auto idx = m_games.indexOf(game);
    beginRemoveRows({}, idx, idx);
    m_games.removeAt(idx);
    endRemoveRows();
    game->deleteLater();
    {
        QMutexLocker lock{&m_configMutex};
        const auto path = configFilePath();
        QJsonArray arr;
        if (readConfigArray(path, &arr))
        {
            QJsonArray kept;
            for (const auto &entry : std::as_const(arr))
            {
                const auto obj = entry.toObject();
                const auto entryId = obj["id"_L1].toString();
                const bool match = !id.isEmpty() ? (entryId == id) : (obj["executable"_L1].toString() == exe);
                if (!match)
                    kept.push_back(entry);
            }
            writeConfigArray(path, kept);
        }
    }
    scanAgainIfBusy();
}

CustomGames::CustomGames()
    : Store{nullptr, Start::AfterLaunchers}
{}

void CustomGames::prepareScan()
{
    m_defaultWine = Wine::instance()->whichWine();
    m_defaultPrefix = Wine::instance()->defaultWinePrefix();
}

bool CustomGames::readLibrary(QList<Game *> &games)
{
    QByteArray raw;
    {
        QMutexLocker lock{&m_configMutex};
        QFile config{configFilePath()};
        if (!config.exists())
            return false;

        if (!config.open(QIODevice::ReadOnly))
        {
            qCWarning(CustomGameLog) << "Failed to read custom games config";
            Aptabase::instance()->track("failed-loading-custom-games-bug");
            return false;
        }
        raw = config.readAll();
    }

    qCDebug(CustomGameLog) << "Scanning custom library";
    const auto arr = QJsonDocument::fromJson(raw).array();
    for (const auto &game : arr)
    {
        if (auto g = new CustomGame{game.toObject(), m_defaultWine, m_defaultPrefix, nullptr}; g->isValid())
            games.push_back(g);
        else
            delete g;
    }

    return true;
}

#include "CustomGames.moc"
