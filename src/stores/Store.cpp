#include "Store.h"

#include <atomic>
#include <exception>
#include <functional>
#include <memory>

#include <QCoreApplication>
#include <QDataStream>
#include <QElapsedTimer>
#include <QJSEngine>
#include <QLoggingCategory>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrent>

#include "GameStatus.h"
#include "GamesFilterModel.h"
#include "LibraryCache.h"

Q_LOGGING_CATEGORY(StoreLog, "store")

namespace
{
    std::atomic_bool g_quitting = false;
    int g_launchersLeft = 0;
    bool g_launchersReady = false;
    QList<std::function<void()>> g_launcherWaiters;

    void runAfterLaunchers(const std::function<void()> &fn)
    {
        if (g_launchersReady)
            fn();
        else
            g_launcherWaiters.push_back(fn);
    }

    // Everything the UI thread is about to work out a status for and hasn't before: games this scan read, and the last
    // session's, whose folders nothing has looked at yet
    void readAheadForStatuses(const QList<Game *> &games, const QThread *uiThread)
    {
        QList<const Game *> fresh;
        for (const auto *game : games)
            if (game->thread() != uiThread || game->fromLastSession())
                fresh << game;
        if (fresh.isEmpty())
            return;

        QElapsedTimer elapsed;
        elapsed.start();
        // This is all waiting for disks, and those are quicker when they can pick the order out of several requests
        QThreadPool pool;
        pool.setMaxThreadCount(8);
        QtConcurrent::blockingMap(&pool, fresh, [](const Game *game) {
            if (!Store::quitting())
                GameStatus::readAhead(game);
        });
        if (elapsed.elapsed() > 1000)
            qCDebug(StoreLog) << "Reading ahead for the statuses of" << fresh.size() << "games took" << elapsed.elapsed()
                              << "ms";
    }

    // Threads of its own. Library scans can hold all of the global pool's, and this is for not waiting for them.
    QPointer<QThreadPool> g_checkPool;

    QThreadPool *checkPool()
    {
        // A child of the application, which waits for what still runs when it goes away
        if (!g_checkPool)
        {
            auto p = new QThreadPool{qApp};
            p->setMaxThreadCount(4);
            g_checkPool = p;
        }
        return g_checkPool;
    }

    QByteArray savedGame(const Game *game)
    {
        QByteArray content;
        QDataStream out{&content, QIODevice::WriteOnly};
        out.setVersion(QDataStream::Qt_6_10);
        game->save(out);
        return content;
    }
} // namespace

Store::Store(QObject *parent, Start start)
    : QAbstractListModel{parent}
{
    // Each store is a QML singleton. The engine deletes one it owns when main() returns, while a scan may still be
    // running on the thread pool.
    QJSEngine::setObjectOwnership(this, QJSEngine::CppOwnership);
    connect(this, &Store::rowsInserted, this, &Store::countChanged);
    connect(this, &Store::rowsRemoved, this, &Store::countChanged);
    connect(this, &Store::modelReset, this, &Store::countChanged);
    connect(qApp, &QCoreApplication::aboutToQuit, this, [] { g_quitting = true; });

    QSettings settings;
    m_autoscan = settings.value("autoscan"_L1, true).toBool();
    // Set before the window is built so the library does not flash "No games found" on the first frame.
    if (m_autoscan && start == Start::Now)
        m_scanning = true;

    GamesFilterModel::instance()->registerStore(this);

    // Don't you just love how constructors can't call virtual functions?
    QTimer::singleShot(0, this, [this, start] {
        showLastSession();
        if (!m_autoscan)
        {
            noteLauncherFinished();
            return;
        }
        if (start == Start::AfterLaunchers)
            runAfterLaunchers([this] { scanStore(); });
        else
            scanStore();
    });
}

Store::~Store()
{
    if (m_scanFuture.isRunning())
        m_scanFuture.waitForFinished();
    if (g_checkPool)
        g_checkPool->waitForDone();
}

int Store::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_games.count();
}

QVariant Store::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_games.size())
        return {};
    const auto &item = m_games.at(index.row());
    switch (role)
    {
    case Qt::DisplayRole:
        return item->name();
    case Roles::GameObject:
        return QVariant::fromValue(item);
    }

    return {};
}

QHash<int, QByteArray> Store::roleNames() const
{
    return {{Roles::GameObject, "game"_ba}};
}

int Store::count() const
{
    return m_games.count();
}

void Store::countAsLauncher()
{
    if (m_launcher)
        return;
    m_launcher = true;
    ++g_launchersLeft;
}

void Store::noteLauncherFinished()
{
    if (!m_launcher || m_launcherNoted)
        return;
    m_launcherNoted = true;
    if (--g_launchersLeft > 0)
        return;

    g_launchersReady = true;
    const auto waiting = g_launcherWaiters;
    g_launcherWaiters.clear();
    for (const auto &fn : waiting)
        fn();
}

bool Store::quitting()
{
    return g_quitting;
}

QString Store::cacheName() const
{
    return QString::fromLatin1(metaObject()->className()).toLower();
}

void Store::saveLibrary(QDataStream &out, const QList<Game *> &games) const
{
    out << qint32(games.size());
    for (const auto *game : games)
        game->save(out);
}

bool Store::loadLibrary(QDataStream &in, QList<Game *> &games, bool)
{
    qint32 count = 0;
    in >> count;
    for (qint32 i = 0; i < count && in.status() == QDataStream::Ok; ++i)
    {
        games << emptyGame();
        games.constLast()->load(in);
    }
    return in.status() == QDataStream::Ok;
}

// Reading a big library takes minutes when its folders are on a hard drive, and hardly any of it changes between two
// starts. So the games found last time are shown at once, and the first scan swaps in whatever did change.
void Store::showLastSession()
{
    QElapsedTimer elapsed;
    elapsed.start();
    const auto saved = LibraryCache::read(cacheName());
    if (!saved)
        return;

    QDataStream in{saved->content};
    in.setVersion(QDataStream::Qt_6_10);
    QList<Game *> games;
    if (!loadLibrary(in, games, saved->sameBuild))
    {
        qCWarning(StoreLog) << "Could not make sense of the" << metaObject()->className() << "games from the last session";
        qDeleteAll(games);
        return;
    }
    for (auto *game : std::as_const(games))
        game->setFromLastSession(true);
    m_showsLastSession = true;
    if (!games.isEmpty())
    {
        replaceGames(games);
        qCInfo(StoreLog) << "Showing" << games.size() << metaObject()->className()
                         << "games from the last session, loaded in" << elapsed.elapsed()
                         << "ms, while the library is read";
    }
    // An empty cache still makes this store known. Without a signal the library can wait for the scan to finish.
    emit knowsGamesChanged();
}

void Store::scanAgainIfBusy()
{
    if (m_activeScan)
        m_scanAgain = true;
}

void Store::scanStore()
{
    if (m_activeScan)
    {
        m_scanAgain = true;
        return;
    }
    startScan();
}

void Store::checkFirst(Game *game)
{
    if (!game || !game->awaitingLibraryCheck() || !m_games.contains(game))
        return;
    const auto id = game->settingsId();
    if (m_checking.contains(id))
        return;
    const auto check = gameCheck(game);
    if (!check)
        return;
    m_checking.insert(id);

    (void)QtConcurrent::run(
        checkPool(),
        [this, check, id, name = game->name(), was = QPointer<Game>{game}, before = savedGame(game), uiThread = thread()] {
            if (quitting())
                return;

            QElapsedTimer elapsed;
            elapsed.start();
            std::unique_ptr<Game> now;
            auto unchanged = false;
            try
            {
                const auto found = check();
                now.reset(found.game);
                unchanged = now ? savedGame(now.get()) == before : found.unchanged;
                if (unchanged && !now)
                {
                    // The one on show belongs to the UI thread, which may delete it
                    now.reset(emptyGame());
                    QDataStream in{before};
                    in.setVersion(QDataStream::Qt_6_10);
                    now->load(in);
                }
                if (now)
                    GameStatus::readAhead(now.get());
            }
            catch (const std::exception &e)
            {
                qCWarning(StoreLog) << "Could not check" << name << "ahead of the library scan:" << e.what();
                now.reset();
                unchanged = false;
            }
            catch (...)
            {
                qCWarning(StoreLog) << "Could not check" << name << "ahead of the library scan";
                now.reset();
                unchanged = false;
            }
            if (quitting())
                return;

            qCInfo(StoreLog) << "Checked" << name << "ahead of the library scan in" << elapsed.elapsed() << "ms:"
                             << (unchanged ? "unchanged" :
                                 now       ? "changed" :
                                             "left to the scan");
            if (unchanged)
                now.reset();
            else if (now)
                now->moveToThread(uiThread);
            auto handoff = std::make_shared<std::unique_ptr<Game>>(std::move(now));
            QMetaObject::invokeMethod(
                this,
                [this, id, was, handoff, unchanged] {
                    m_checking.remove(id);
                    finishCheck(was, handoff->release(), unchanged);
                },
                Qt::QueuedConnection);
        });
}

void Store::finishCheck(const QPointer<Game> &was, Game *now, bool unchanged)
{
    const auto row = was ? m_games.indexOf(was) : -1;
    // The scan may have been faster
    if (row < 0 || !was->fromLastSession())
    {
        delete now;
        return;
    }
    if (unchanged)
    {
        m_checked << was;
        was->setFromLastSession(false);
        GameStatus::instance()->refreshGame(was);
        return;
    }
    if (!now)
        return;

    // As in replaceGames(), for this one game
    now->setParent(this);
    const auto announce = GamesFilterModel::instance()->retargetBeforeReset({was}, {now});
    m_games[row] = now;
    emit dataChanged(index(row), index(row));
    GamesFilterModel::instance()->retargetAfterReset(announce);

    m_checked << now;
    // The scan reads the old one to see what changed, and may hand it back
    m_replaced.insert(was, {now, false});
    if (!m_activeScan)
        dropReplaced();
}

// The scan made its own object for a game it read again. When that says the same as the one that was checked meanwhile,
// the one on show stays: the player may be setting it up.
void Store::keepCheckedGames(QList<Game *> &games)
{
    for (const auto &checked : std::as_const(m_checked))
        for (auto *game : std::as_const(games))
            if (checked && game != checked && game->settingsId() == checked->settingsId() &&
                savedGame(game) == savedGame(checked))
                m_replaced.insert(game, {checked, true});
    QList<Game *> kept;
    kept.reserve(games.size());
    for (auto *game : std::as_const(games))
    {
        if (const auto it = m_replaced.constFind(game); it != m_replaced.cend())
        {
            if (it->game)
                kept << it->game;
        }
        else
            kept << game;
    }
    games = std::move(kept);
}

void Store::dropReplaced()
{
    for (auto it = m_replaced.cbegin(); it != m_replaced.cend(); ++it)
    {
        Game *replacement = it->game && m_games.contains(it->game) ? it->game.data() : nullptr;
        gameReplaced(it.key(), replacement, replacement != nullptr && it->sameState);
        it.key()->deleteLater();
    }
    m_replaced.clear();
}

void Store::startScan()
{
    m_activeScan = true;
    if (!m_scanning)
    {
        m_scanning = true;
        emit scanningChanged();
    }

    prepareScan();

    m_scanFuture = QtConcurrent::run([this] {
        Q_ASSERT(QThread::currentThread() != thread());

        QList<Game *> games;
        auto publish = true;
        auto failed = false;
        try
        {
            publish = readLibrary(games);
        }
        catch (const std::exception &e)
        {
            qCWarning(StoreLog) << "Library scan failed:" << e.what();
            publish = false;
            failed = true;
        }
        catch (...)
        {
            qCWarning(StoreLog) << "Library scan failed";
            publish = false;
            failed = true;
        }

        // Cut short, and there is no one left to publish to
        if (quitting())
            return;

        // Apart from the scan: the store already counts on these games, so nothing here may keep them from being published.
        // A store that isn't installed is saved as having none.
        if (!failed)
        {
            try
            {
                QByteArray content;
                QDataStream out{&content, QIODevice::WriteOnly};
                out.setVersion(QDataStream::Qt_6_10);
                saveLibrary(out, games);
                LibraryCache::write(cacheName(), content);
            }
            catch (...)
            {
                qCWarning(StoreLog) << "Could not save the library for the next start";
            }
        }

        // Games the store kept from its last scan already live on the UI thread
        const auto uiThread = thread();
        if (publish)
            readAheadForStatuses(games, uiThread);
        for (auto *game : games)
            if (game->thread() != uiThread)
                game->moveToThread(uiThread);

        if (!publish)
        {
            QMetaObject::invokeMethod(
                this,
                [this, games, failed] {
                    for (auto *game : std::as_const(games))
                        if (!m_replaced.contains(game) && !m_games.contains(game))
                            delete game;
                    // A failed scan says nothing about last session's games. Keep them, and keep using the saved
                    // statuses: working those out from disk would freeze the window.
                    if (!failed || !m_showsLastSession)
                    {
                        if (m_showsLastSession && !m_games.isEmpty())
                            replaceGames({});
                        m_showsLastSession = false;
                        for (auto *game : std::as_const(m_games))
                            game->setFromLastSession(false);
                    }
                    dropReplaced();
                    endScan();
                },
                Qt::QueuedConnection);
            return;
        }

        QMetaObject::invokeMethod(this, [this, games] { publishScan(games); }, Qt::QueuedConnection);
    });
}

void Store::replaceGames(const QList<Game *> &games)
{
    Q_ASSERT(QThread::currentThread() == thread());

    for (auto *game : games)
        game->setParent(this);

    // Launches and the open game keep the new objects. That has to happen before the model resets, or QML
    // sees the old pointer disappear and drops back to the library.
    const auto previous = m_games;
    const auto announce = GamesFilterModel::instance()->retargetBeforeReset(previous, games);

    beginResetModel();
    m_games = games;
    endResetModel();
    GamesFilterModel::instance()->retargetAfterReset(announce);

    m_checked.clear();
    const QSet<Game *> kept{games.cbegin(), games.cend()};
    for (auto *game : previous)
        if (!kept.contains(game))
            game->deleteLater();
}

void Store::publishScan(QList<Game *> games)
{
    keepCheckedGames(games);
    // Before the model resets: what listens to that works out the statuses again, and these can be now
    for (auto *game : std::as_const(games))
        game->setFromLastSession(false);
    m_showsLastSession = false;
    replaceGames(games);
    dropReplaced();

    m_published = true;
    finishScan();
    emit knowsGamesChanged();
    endScan();
}

void Store::endScan()
{
    // Open the gate before clearing our own flag, so a store that was waiting starts in this same turn.
    noteLauncherFinished();
    m_activeScan = false;
    m_scannedOnce = true;
    if (m_scanAgain)
    {
        m_scanAgain = false;
        startScan();
        return;
    }
    if (m_scanning)
    {
        m_scanning = false;
        emit scanningChanged();
    }
}
