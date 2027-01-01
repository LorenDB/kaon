#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QQmlEngine>
#include <QStringList>
#include <QVariant>

#include <atomic>
#include <optional>

#include "Store.h"

class QFileSystemWatcher;
class QTimer;

class Steam : public Store
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool hasSteamVR READ hasSteamVR NOTIFY hasSteamVRChanged FINAL)
    Q_PROPERTY(QVariantList libraries READ libraries NOTIFY librariesChanged FINAL)

public:
    static Steam *instance();
    static Steam *create(QQmlEngine *qml, QJSEngine *js);

    QString storeRoot() const final { return m_steamRoot; }
    QVariantList libraries() const;
    bool hasSteamVR() const { return m_hasSteamVR; }

    Q_INVOKABLE void launchSteamVR();

    // What the player typed into a game's launch options in Steam, read from the settings of whoever used that Steam
    // last. Empty when there are none. Null when the game isn't from Steam, or its settings can't be read.
    std::optional<QString> launchOptions(const Game *game);

    // The next scan builds every app again instead of keeping the ones whose inputs look unchanged. For the player's
    // own Rescan: changes deep inside an install folder (anticheat, upscaler files, artwork) don't show in those inputs.
    void readEverythingNextScan() { m_readEverything = true; }

signals:
    void hasSteamVRChanged(bool state);
    void librariesChanged();
    // Steam wrote its settings down again, so launchOptions() may answer differently
    void launchOptionsChanged();

private:
    struct Install
    {
        QString path;
        QString flatpakAppId;
        QString name;
        int count = 0;
        bool hasSteamVR = false;
    };

    explicit Steam(QObject *parent = nullptr);
    ~Steam() = default;

    void prepareScan() final;
    bool readLibrary(QList<Game *> &games) final;
    void finishScan() final;
    Game *emptyGame() const final;
    void saveLibrary(QDataStream &out, const QList<Game *> &games) const final;
    bool loadLibrary(QDataStream &in, QList<Game *> &games, bool sameBuild) final;
    std::function<GameCheck()> gameCheck(const Game *game) final;
    void gameReplaced(const Game *previous, Game *now, bool sameState) final;
    void discover(bool report);
    void ensureLibraryWatch();
    void applyLibraryWatch(const QStringList &paths);
    void onLibraryChanged(const QString &path);
    void refreshLibrary();
    void watchLocalConfig(const QString &file);

    struct LocalConfig
    {
        QString file;
        QDateTime modified;
        qint64 size = -1;
        bool readable = false;
        // By app id
        QHash<QString, QString> launchOptions;
        // When launchOptions() last looked for a newer file
        QElapsedTimer checked;
    };
    // By the path of the Steam install
    QHash<QString, LocalConfig> m_localConfigs;
    QFileSystemWatcher *m_configWatcher = nullptr;
    QTimer *m_configChanged = nullptr;
    QStringList m_watchedConfigs;

    QString m_steamRoot;
    QList<Install> m_installs;
    QList<Install> m_scannedInstalls;
    bool m_hasSteamVR = false;
    bool m_scannedSteamVR = false;

    // appmanifest files change while a download runs. The watch debounces that and rescans when the
    // installed set itself changes, so a new game does not wait for Steam to exit.
    QFileSystemWatcher *m_libraryWatcher = nullptr;
    QTimer *m_libraryRefresh = nullptr;
    bool m_libraryDirty = false;
    bool m_libraryChecking = false;
    bool m_waitForAppInfo = false;
    bool m_scannedWaitForAppInfo = false;
    QString m_librarySignature;
    QString m_scannedSignature;
    QDateTime m_appInfoMtime;
    QDateTime m_scannedAppInfoMtime;
    QStringList m_watchPaths;
    QStringList m_scannedWatchPaths;

    // What the last scan built each app from, by Steam install and app id. A rescan keeps the Game when that hasn't
    // changed, instead of walking its install folder again. The first scan has the last session's to go by. Scans never
    // overlap, and only readLibrary() changes this while one runs. gameCheck() reads it meanwhile, hence the mutex.
    struct ScannedGame
    {
        QByteArray inputs;
        // Published by that scan and still in m_games. Null for an app with nothing to launch.
        Game *game = nullptr;
    };
    QHash<QString, ScannedGame> m_scannedGames;
    QMutex m_scannedGamesMutex;
    // Set on the UI thread, taken by the scan thread
    std::atomic_bool m_readEverything = false;
};
