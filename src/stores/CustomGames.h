#pragma once

#include <QMutex>
#include <QQmlEngine>

#include "Store.h"

class CustomGames : public Store
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static CustomGames *instance();
    static CustomGames *create(QQmlEngine *qml, QJSEngine *js);

    QString storeRoot() const final { return {}; }

    // The game that was added, or null when the executable can't be used or the game couldn't be saved; addGameError()
    // says which. artwork may hold card, hero and logo: image paths or URLs, copied into Kaon's data so they stay when
    // the originals are moved.
    Q_INVOKABLE Game *addGame(const QString &name,
                              const QString &executable,
                              const QString &wine,
                              const QString &winePrefix,
                              const QVariantMap &artwork = {});
    // Why the last addGame() returned null, in words meant for the user
    Q_INVOKABLE QString addGameError() const { return m_addGameError; }
    // What a game added by hand was set up with, for the form that edits it: name, executable, wine, winePrefix, card,
    // hero and logo
    Q_INVOKABLE QVariantMap details(Game *game) const;
    // Changes a game added by hand. fields are those details() returns. Returns why it couldn't, in words meant for
    // the user, or nothing. The game is replaced by a new object with the same identity once the library reloads.
    Q_INVOKABLE QString editGame(Game *game, const QVariantMap &fields);
    Q_INVOKABLE void deleteGame(Game *game);

private:
    explicit CustomGames();
    ~CustomGames() = default;

    void prepareScan() final;
    bool readLibrary(QList<Game *> &games) final;
    Game *emptyGame() const final;
    std::function<GameCheck()> gameCheck(const Game *game) final;

    QString m_defaultWine;
    QString m_defaultPrefix;
    QMutex m_configMutex;
    QString m_addGameError;
    // For Game::migrateSettingsIds(), from the UI thread before the scan
    std::optional<QSet<QString>> m_steamIds;
};
