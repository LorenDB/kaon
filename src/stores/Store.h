#pragma once

#include <QAbstractListModel>
#include <QFuture>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QSet>

#include <functional>

#include "Game.h"

class QDataStream;

class Store : public QAbstractListModel
{
    Q_OBJECT

    Q_PROPERTY(QString storeRoot READ storeRoot CONSTANT FINAL)
    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)
    // True from the moment a scan is requested until its games have been published on the UI thread.
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanningChanged FINAL)

public:
    enum Roles
    {
        GameObject = Qt::UserRole + 1,
    };

    int rowCount(const QModelIndex &parent = QModelIndex()) const final;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const final;
    QHash<int, QByteArray> roleNames() const final;

    QList<Game *> games() const { return m_games; }

    virtual QString storeRoot() const = 0;
    // Starts a scan and returns immediately. A scan that is already running is followed by one more.
    Q_INVOKABLE void scanStore();
    // Reads one of the last session's games again right away, when the scan hasn't got to it yet. For the game the player
    // opened: it can be played as soon as its own files were checked, rather than everyone's.
    void checkFirst(Game *game);
    int count() const;
    bool scanning() const { return m_scanning; }
    // True once a scan has put its games in the model, even when it found none
    bool hasPublishedScan() const { return m_published; }
    // True while the games are the ones the last session found, even if that was none, and the first scan hasn't checked
    // them yet
    bool showsLastSession() const { return m_showsLastSession; }
    // False only until the first scan has ended, when there is nothing from the last session to go by
    bool knowsGames() const { return m_showsLastSession || m_scannedOnce; }
    // True once Kaon is closing, from any thread. The process can't end before its scans do, so they stop at the next game.
    static bool quitting();

signals:
    void countChanged();
    void scanningChanged();
    // The store now knows what it held, from the last session or from a scan. An empty cache still counts.
    void knowsGamesChanged();

protected:
    enum class Start
    {
        // Scan on the next turn of the event loop.
        Now,
        // Wait until Steam, Heroic, and Epic have each finished a scan, so Proton binaries exist to fall back on.
        AfterLaunchers,
    };

    explicit Store(QObject *parent = nullptr, Start start = Start::Now);
    ~Store() override;

    // Steam, Heroic, and Epic call this so AfterLaunchers stores know when every library has been published.
    void countAsLauncher();

    // UI thread, before the worker starts. Snapshot anything the worker needs from other UI-thread objects.
    virtual void prepareScan() {}
    // Worker thread. Append parentless Game objects. Games this store published before, or loaded from the last session, may
    // be handed back as they are when nothing about them changed; they stay in place rather than being replaced, so only
    // read from them here. Do not touch the model, m_games, or other objects that live on the UI thread.
    // Return false to leave the current games in place, for example when that store is not installed. Games from the last
    // session don't stay then: nothing has vouched for them.
    virtual bool readLibrary(QList<Game *> &games) = 0;
    // UI thread, after the new games are in the model and before scanning goes back to false.
    virtual void finishScan() {}

    // What became of reading one game again. With neither set that game waits for the scan, e.g. because it is gone.
    struct GameCheck
    {
        // Nothing it was read from has changed since the last session
        bool unchanged = false;
        // The game as it is now, parentless. It takes the old one's place if it differs.
        Game *game = nullptr;
    };
    // UI thread. Returns what reads that game again on a worker thread, where a scan may be running beside it: take along
    // everything it needs from here. Without one, games of this store wait for its scan.
    virtual std::function<GameCheck()> gameCheck(const Game *) { return {}; }
    // UI thread, while no scan of this store runs. previous is about to be deleted, and now is on show in its place (or
    // null if it has also left the model). sameState is true when previous and now describe the same game state.
    virtual void gameReplaced(const Game *, Game *, bool) {}

    // A game with nothing in it, for load() to fill. From any thread.
    virtual Game *emptyGame() const = 0;
    // What the next start shows before its first scan is done. saveLibrary() runs on the worker thread after a scan that is
    // about to be published; loadLibrary() on the UI thread, before the first one. sameBuild is false when another version
    // of Kaon saved it. Return false when the stream doesn't make sense.
    virtual void saveLibrary(QDataStream &out, const QList<Game *> &games) const;
    virtual bool loadLibrary(QDataStream &in, QList<Game *> &games, bool sameBuild);

    // The in-flight scan read the library before this change. Run another scan when it publishes.
    void scanAgainIfBusy();

    QList<Game *> m_games;

private:
    void showLastSession();
    QString cacheName() const;
    void startScan();
    void replaceGames(const QList<Game *> &games);
    void finishCheck(const QPointer<Game> &was, Game *now, bool unchanged);
    void keepCheckedGames(QList<Game *> &games);
    void dropReplaced();
    void publishScan(QList<Game *> games);
    void endScan();
    void noteLauncherFinished();

    QFuture<void> m_scanFuture;
    // settingsId() of the games checkFirst() is reading
    QSet<QString> m_checking;
    // Games on show that checkFirst() is done with, until a scan publishes. The player can remove one before that.
    QList<QPointer<Game>> m_checked;
    struct Replaced
    {
        QPointer<Game> game;
        // True when the scan's object and the checked one say the same thing, so inputs from the old one still match
        bool sameState = false;
    };
    // Games that left the model while a scan may still use them, and what is on show instead
    QHash<Game *, Replaced> m_replaced;
    bool m_autoscan = true;
    bool m_scanning = false;
    bool m_published = false;
    bool m_showsLastSession = false;
    bool m_scannedOnce = false;
    bool m_activeScan = false;
    bool m_scanAgain = false;
    bool m_launcher = false;
    bool m_launcherNoted = false;
};
