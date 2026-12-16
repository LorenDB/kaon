#include "Store.h"

#include <exception>
#include <functional>

#include <QJSEngine>
#include <QLoggingCategory>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <QtConcurrent>

#include "GamesFilterModel.h"

Q_LOGGING_CATEGORY(StoreLog, "store")

namespace
{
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

    QSettings settings;
    m_autoscan = settings.value("autoscan"_L1, true).toBool();
    // Set before the window is built so the library does not flash "No games found" on the first frame.
    if (m_autoscan && start == Start::Now)
        m_scanning = true;

    GamesFilterModel::instance()->registerStore(this);

    // Don't you just love how constructors can't call virtual functions?
    QTimer::singleShot(0, this, [this, start] {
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
        try
        {
            publish = readLibrary(games);
        }
        catch (const std::exception &e)
        {
            qCWarning(StoreLog) << "Library scan failed:" << e.what();
            publish = false;
        }
        catch (...)
        {
            qCWarning(StoreLog) << "Library scan failed";
            publish = false;
        }

        // Games the store kept from its last scan already live on the UI thread
        const auto uiThread = thread();
        for (auto *game : games)
            if (game->thread() != uiThread)
                game->moveToThread(uiThread);

        if (!publish)
        {
            QMetaObject::invokeMethod(
                this,
                [this, games] {
                    for (auto *game : games)
                        if (!m_games.contains(game))
                            delete game;
                    endScan();
                },
                Qt::QueuedConnection);
            return;
        }

        QMetaObject::invokeMethod(this, [this, games] { publishScan(games); }, Qt::QueuedConnection);
    });
}

void Store::publishScan(const QList<Game *> &games)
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

    const QSet<Game *> kept{games.cbegin(), games.cend()};
    for (auto *game : previous)
        if (!kept.contains(game))
            game->deleteLater();

    m_published = true;
    finishScan();
    endScan();
}

void Store::endScan()
{
    // Open the gate before clearing our own flag, so a store that was waiting starts in this same turn.
    noteLauncherFinished();
    m_activeScan = false;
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
