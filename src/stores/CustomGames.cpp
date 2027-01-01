#include "CustomGames.h"

#include <memory>
#include <stdexcept>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>

#include "Aptabase.h"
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
    CustomGame() = default;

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
        if (awaitingLibraryCheck())
            return;
        if (!m_executables.isEmpty())
            launchExecutable(m_executables.first());
    }

    QString executable() const
    {
        if (m_executables.isEmpty())
            return {};
        return m_executables.first().executable;
    }

    // Only before anything has shown the game. Its pictures don't announce changes.
    void setArtwork(const QString &card, const QString &hero, const QString &logo)
    {
        m_cardImage = card;
        m_heroImage = hero;
        m_logoImage = logo;
        m_icon = card;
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

    // False when the file can't be read or doesn't hold a list, with why in error, in words meant for the user. Such a
    // file is copied aside first, so the games still in it can be got back whatever happens to it later.
    bool readConfigArray(const QString &path, QJsonArray *out, QString *error = nullptr)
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
            if (error)
                *error = "Kaon couldn't open its list of games added by hand, %1: %2"_L1.arg(path, file.errorString());
            return false;
        }
        const auto raw = file.readAll();
        // An empty file has no games to lose
        if (raw.trimmed().isEmpty())
        {
            *out = {};
            return true;
        }
        QJsonParseError parseError{};
        const auto doc = QJsonDocument::fromJson(raw, &parseError);
        if (parseError.error == QJsonParseError::NoError && doc.isArray())
        {
            *out = doc.array();
            return true;
        }

        qCWarning(CustomGameLog).noquote()
            << "Failed to parse custom games config" << path << "at offset" << parseError.offset << ":"
            << (parseError.error != QJsonParseError::NoError ? parseError.errorString() : "it isn't a list"_L1);
        // Named after when the file was last written. Reading the same file again finds its copy instead of making another.
        const auto stamped = "%1.corrupt-%2"_L1.arg(path, QFileInfo{path}.lastModified().toString("yyyyMMdd-HHmmss"_L1));
        auto copy = stamped;
        bool kept = false;
        for (int i = 2; !kept && QFileInfo::exists(copy); ++i)
        {
            if (QFile saved{copy}; saved.open(QIODevice::ReadOnly) && saved.readAll() == raw)
                kept = true;
            else
                copy = stamped + '-'_L1 + QString::number(i);
        }
        if (QFile written{copy}; !kept && written.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            kept = written.write(raw) == raw.size();
        if (kept)
            qCWarning(CustomGameLog) << "A copy of it is at" << copy;
        else
            qCWarning(CustomGameLog) << "Could not copy it to" << copy;
        if (error)
            *error = "Kaon couldn't read its list of games added by hand, %1. A copy is at %2. Fix or remove the "
                     "file, then try again."_L1.arg(path, copy);
        return false;
    }

    // Pictures picked for a game are copied here, named after the game, so they stay when the originals are moved
    QString artworkDir()
    {
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/artwork"_L1;
    }

    // Copies a picture the user picked into artworkDir() and returns the URL the game shows it from. A web address and
    // a picture that is already Kaon's are kept as they are. Empty clears the picture. error says why it couldn't.
    QString keepArtwork(const QString &gameId, const QString &kind, const QString &source, QString *error)
    {
        const auto trimmed = source.trimmed();
        if (trimmed.isEmpty())
            return {};
        const QUrl url = trimmed.contains("://"_L1) ? QUrl{trimmed} : QUrl::fromLocalFile(trimmed);
        if (!url.isLocalFile())
            return url.toString();

        const auto path = url.toLocalFile();
        if (QFileInfo{path}.absolutePath() == QDir{artworkDir()}.absolutePath())
            return url.toString();
        if (!QFileInfo{path}.isFile())
        {
            *error = "Kaon can't find the picture %1."_L1.arg(path);
            return {};
        }

        // A new name for every copy. An image that was already shown under the old name would stay cached.
        const auto target = "%1/%2-%3-%4.%5"_L1.arg(artworkDir(),
                                                    gameId,
                                                    kind,
                                                    QString::number(QDateTime::currentMSecsSinceEpoch()),
                                                    QFileInfo{path}.suffix().toLower());
        if (!QDir{}.mkpath(artworkDir()) || !QFile::copy(path, target))
        {
            *error = "Kaon couldn't copy %1 into %2."_L1.arg(path, artworkDir());
            return {};
        }
        return QUrl::fromLocalFile(target).toString();
    }

    // Removes the copies of a game's pictures that it no longer uses
    void pruneArtwork(const QString &gameId, const QStringList &inUse)
    {
        if (gameId.isEmpty())
            return;
        const QDir dir{artworkDir()};
        for (const auto &name : dir.entryList({gameId + "-*"_L1}, QDir::Files))
        {
            const auto url = QUrl::fromLocalFile(dir.filePath(name)).toString();
            if (!inUse.contains(url))
                QFile::remove(dir.filePath(name));
        }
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

Game *CustomGames::addGame(const QString &name,
                           const QString &executable,
                           const QString &wine,
                           const QString &winePrefix,
                           const QVariantMap &artwork)
{
    m_addGameError.clear();
    if (QFileInfo fi{executable}; !fi.exists() || !fi.isFile())
    {
        m_addGameError = "Kaon can't find %1."_L1.arg(executable);
        return nullptr;
    }
    auto g = new CustomGame{name, executable, wine, winePrefix, this};
    if (!g->isValid())
    {
        m_addGameError = "Kaon can't use %1 as the game's executable."_L1.arg(executable);
        g->deleteLater();
        return nullptr;
    }

    // A picture that can't be copied is left out. The game is still worth adding, and the picture can be set
    // again from its page.
    QString error;
    g->setArtwork(keepArtwork(g->id(), "card"_L1, artwork.value("card"_L1).toString(), &error),
                  keepArtwork(g->id(), "hero"_L1, artwork.value("hero"_L1).toString(), &error),
                  keepArtwork(g->id(), "logo"_L1, artwork.value("logo"_L1).toString(), &error));
    if (!error.isEmpty())
        qCWarning(CustomGameLog).noquote() << error;

    bool saved = false;
    {
        // Merge into the on-disk file so adding a game before initial scan finishes (or while
        // another custom game lives on an unmounted drive) never erases existing entries.
        QMutexLocker lock{&m_configMutex};
        const auto path = configFilePath();
        QJsonArray arr;
        if (readConfigArray(path, &arr, &m_addGameError))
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
            saved = writeConfigArray(path, arr);
            if (!saved)
                m_addGameError = "Kaon couldn't save the game to %1."_L1.arg(path);
        }
    }
    // A game that isn't in the file would be gone the next time the library loads
    if (!saved)
    {
        pruneArtwork(g->id(), {});
        g->deleteLater();
        return nullptr;
    }

    beginInsertRows({}, m_games.size(), m_games.size());
    m_games.push_back(g);
    endInsertRows();
    scanAgainIfBusy();
    return g;
}

QVariantMap CustomGames::details(Game *game) const
{
    const auto cg = dynamic_cast<CustomGame *>(game);
    if (!cg)
        return {};
    return {{"name"_L1, cg->name()},
            {"executable"_L1, cg->executable()},
            {"wine"_L1, cg->wineBinary()},
            {"winePrefix"_L1, cg->winePrefix()},
            {"card"_L1, cg->cardImage()},
            {"hero"_L1, cg->heroImage()},
            {"logo"_L1, cg->logoImage()}};
}

QString CustomGames::editGame(Game *game, const QVariantMap &fields)
{
    const auto cg = dynamic_cast<CustomGame *>(game);
    if (!cg || !m_games.contains(game))
        return "That game is no longer in the library."_L1;

    const auto name = fields.value("name"_L1).toString().trimmed();
    if (name.isEmpty())
        return "The game needs a name."_L1;
    const auto picked = fields.value("executable"_L1).toString().trimmed();
    if (picked.isEmpty())
        return "Pick the game's executable."_L1;
    const auto executable = QFileInfo{picked}.absoluteFilePath();
    if (!QFileInfo{executable}.isFile())
        return "Kaon can't find %1. Pick the game's executable again."_L1.arg(executable);

    const auto id = cg->id();
    QString error;
    const auto card = keepArtwork(id, "card"_L1, fields.value("card"_L1).toString(), &error);
    const auto hero = keepArtwork(id, "hero"_L1, fields.value("hero"_L1).toString(), &error);
    const auto logo = keepArtwork(id, "logo"_L1, fields.value("logo"_L1).toString(), &error);
    if (!error.isEmpty())
        return error;

    auto json = serializeGame(game);
    json["name"_L1] = name;
    // The folder mods go into follows the executable
    if (executable != cg->executable())
        json["installDir"_L1] = inferInstallDir(executable);
    json["executable"_L1] = executable;
    // Empty falls back to the system's Wine and the default prefix, as when the game was added
    json["wineBinary"_L1] = fields.value("wine"_L1).toString().trimmed();
    json["winePrefix"_L1] = fields.value("winePrefix"_L1).toString().trimmed();
    json["cardImage"_L1] = card;
    json["heroImage"_L1] = hero;
    json["logoImage"_L1] = logo;
    // A card the user picked is also the game's icon
    if (card != cg->cardImage())
        json["icon"_L1] = card;

    {
        QMutexLocker lock{&m_configMutex};
        const auto path = configFilePath();
        QJsonArray arr;
        if (QString readError; !readConfigArray(path, &arr, &readError))
            return readError;
        bool found = false;
        for (int i = 0; i < arr.size(); ++i)
        {
            if (arr.at(i).toObject()["id"_L1].toString() == id)
            {
                arr[i] = json;
                found = true;
                break;
            }
        }
        if (!found)
            arr.push_back(json);
        if (!writeConfigArray(path, arr))
            return "Kaon couldn't save the changes to %1."_L1.arg(path);
    }
    pruneArtwork(id, {card, hero, logo});

    // The game's details are fixed once it is made, so it is made again. Its page follows the new object.
    scanStore();
    return {};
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
    pruneArtwork(id, {});
    scanAgainIfBusy();
}

CustomGames::CustomGames()
    : Store{nullptr, Start::AfterLaunchers}
{}

void CustomGames::prepareScan()
{
    m_defaultWine = Wine::instance()->whichWine();
    m_defaultPrefix = Wine::instance()->defaultWinePrefix();
    m_steamIds = Game::steamIdsForMigration();
}

Game *CustomGames::emptyGame() const
{
    return new CustomGame;
}

// Like itch's library, this one is read after Steam's, which can take minutes
std::function<Store::GameCheck()> CustomGames::gameCheck(const Game *game)
{
    const auto wine = Wine::instance()->whichWine();
    // Wine may still turn up in one of the launchers' libraries
    if (wine.isEmpty())
        return {};

    const auto id = game->id();
    const auto cg = dynamic_cast<const CustomGame *>(game);
    const auto exe = cg ? cg->executable() : QString{};
    if (id.isEmpty() && exe.isEmpty())
        return {};

    return [this, id, exe, wine, prefix = Wine::instance()->defaultWinePrefix()]() -> GameCheck {
        QJsonArray arr;
        {
            QMutexLocker lock{&m_configMutex};
            if (!readConfigArray(configFilePath(), &arr))
                return {};
        }
        for (const auto &value : std::as_const(arr))
        {
            const auto json = value.toObject();
            const bool match = !id.isEmpty() ? (json["id"_L1].toString() == id) :
                                               (json["id"_L1].toString().isEmpty() &&
                                                QFileInfo{json["executable"_L1].toString()}.absoluteFilePath() == exe);
            if (match)
            {
                auto now = std::make_unique<CustomGame>(json, wine, prefix, nullptr);
                if (now->isValid())
                    return {.game = now.release()};
            }
        }
        return {};
    };
}

bool CustomGames::readLibrary(QList<Game *> &games)
{
    QJsonArray arr;
    {
        QMutexLocker lock{&m_configMutex};
        const auto path = configFilePath();
        if (!QFileInfo::exists(path))
            return false;

        // A list that can't be read leaves the games on show as they are, rather than an empty library
        if (!readConfigArray(path, &arr))
        {
            Aptabase::instance()->track("failed-loading-custom-games-bug");
            throw std::runtime_error("Could not read the custom games list");
        }
    }

    qCDebug(CustomGameLog) << "Scanning custom library";
    // Kept until their mod records have moved, so a game on a drive that isn't mounted keeps them too
    QList<Game *> unusable;
    for (const auto &game : std::as_const(arr))
    {
        if (auto g = new CustomGame{game.toObject(), m_defaultWine, m_defaultPrefix, nullptr}; g->isValid())
            games.push_back(g);
        else
            unusable.push_back(g);
    }
    // Ids made by QUuid are never a number, so nothing here waits for Steam's library
    Game::migrateSettingsIds(Game::Store::Custom, games + unusable, m_steamIds);
    qDeleteAll(unusable);

    return true;
}

#include "CustomGames.moc"
