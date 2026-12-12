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

    // The game that was added, or null when the executable can't be used
    Q_INVOKABLE Game *addGame(const QString &name,
                              const QString &executable,
                              const QString &wine,
                              const QString &winePrefix);
    Q_INVOKABLE void deleteGame(Game *game);

private:
    explicit CustomGames();
    ~CustomGames() = default;

    void prepareScan() final;
    bool readLibrary(QList<Game *> &games) final;

    QString m_defaultWine;
    QString m_defaultPrefix;
    QMutex m_configMutex;
};
