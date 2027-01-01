#pragma once

#include <QConcatenateTablesProxyModel>
#include <QQmlEngine>
#include <QSortFilterProxyModel>

#include "Game.h"
#include "Store.h"

class GamesFilterModel : public QSortFilterProxyModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(Game::Engines engineFilter READ engineFilter NOTIFY engineFilterChanged FINAL)
    Q_PROPERTY(Game::AppTypes typeFilter READ typeFilter NOTIFY typeFilterChanged FINAL)
    Q_PROPERTY(Game::Features featureFilter READ featureFilter NOTIFY featureFilterChanged FINAL)
    Q_PROPERTY(Game::Stores storeFilter READ storeFilter NOTIFY storeFilterChanged FINAL)
    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY searchChanged FINAL)
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanningChanged FINAL)
    // Goes up when the unfiltered library changes: games found, added or removed, or a rescan's new objects. Bindings
    // that call library() read this so they run again, and what is worked out about each game is redone on it. Search,
    // filters and sorting leave it alone.
    Q_PROPERTY(int libraryRevision READ libraryRevision NOTIFY libraryRevisionChanged FINAL)
    // Goes up whenever one of the filters above is switched. QML can't read the flags themselves, so a binding that
    // asks isEngineFilterSet() and friends passes this as the last argument to be run again when the answer changes.
    Q_PROPERTY(int filterRevision READ filterRevision NOTIFY filterRevisionChanged FINAL)
    // True when engine/type/feature/store filters differ from the shipped defaults (search and sort are separate).
    Q_PROPERTY(bool filtersActive READ filtersActive NOTIFY filterRevisionChanged FINAL)

    Q_PROPERTY(SortType sortType READ sortType WRITE setSortType NOTIFY sortTypeChanged FINAL)
    Q_PROPERTY(
        FilterType featureFilterType READ featureFilterType WRITE setFeatureFilterType NOTIFY featureFilterTypeChanged FINAL)

public:
    static GamesFilterModel *instance();
    static GamesFilterModel *create(QQmlEngine *, QJSEngine *);

    void registerStore(Store *store);

    enum SortType
    {
        LastPlayed,
        Alphabetical,
    };
    Q_ENUM(SortType)

    enum class FilterType
    {
        HasAnyFilter,
        HasAllFilters,
    };
    Q_ENUM(FilterType)

    Game::Engines engineFilter() const { return m_engineFilter; }
    Game::AppTypes typeFilter() const { return m_typeFilter; }
    Game::Features featureFilter() const { return m_featureFilter; }
    Game::Stores storeFilter() const { return m_storeFilter; }
    QString search() const { return m_search; }
    bool scanning() const { return m_scanning; }
    // Whether the library can be shown while a scan runs: every store has either finished one, or shows the games it found
    // last time Kaon ran. False the first time, when stores would fill in one after another.
    Q_INVOKABLE bool libraryKnown() const;
    // Whether some games are still the ones the last session found. Nothing has been past their files yet, so a question
    // about every game's files can take minutes. libraryRevision changes when that is over.
    Q_INVOKABLE bool showsLastSession() const;
    int libraryRevision() const { return m_libraryRevision; }
    int filterRevision() const { return m_filterRevision; }
    bool filtersActive() const;

    SortType sortType() const { return m_sortType; }
    FilterType featureFilterType() const { return m_featureFilterType; }

    void setSearch(const QString &search);
    void setSortType(SortType sortType);
    void setFeatureFilterType(FilterType type);

    Q_INVOKABLE bool isEngineFilterSet(Game::Engine engine, int revision = 0);
    Q_INVOKABLE bool isTypeFilterSet(Game::AppType type, int revision = 0);
    Q_INVOKABLE bool isFeatureFilterSet(Game::Feature feature, int revision = 0);
    Q_INVOKABLE bool isStoreFilterSet(Game::Store store, int revision = 0);

    Q_INVOKABLE void setEngineFilter(Game::Engine engine, bool state);
    Q_INVOKABLE void setTypeFilter(Game::AppType type, bool state);
    Q_INVOKABLE void setFeatureFilter(Game::Feature feature, bool state);
    Q_INVOKABLE void setStoreFilter(Game::Store store, bool state);
    Q_INVOKABLE void clearFilters();

    // The games that pass the filters, in display order
    Q_INVOKABLE QList<Game *> games() const;
    // Every game Kaon found, ignoring search and the library filters
    Q_INVOKABLE QList<Game *> library() const;
    // Ignores search and filters, so an open game can be found again after a rescan replaces its object
    Q_INVOKABLE Game *gameByIdentity(int store, const QString &id) const;
    // For the game the player opened. See Store::checkFirst().
    Q_INVOKABLE void checkFirst(Game *game);

    // A store is about to drop its previous Game objects. Point launches and setup at the replacements first,
    // then tell QML once the model itself has swapped, so both sides change together.
    bool retargetBeforeReset(const QList<Game *> &previous, const QList<Game *> &current);
    void retargetAfterReset(bool announce);

signals:
    void engineFilterChanged();
    void typeFilterChanged();
    void featureFilterChanged();
    void storeFilterChanged();
    void searchChanged();
    void scanningChanged();
    void libraryRevisionChanged();
    void filterRevisionChanged();
    // Emitted whenever games() would return something different. Once per burst, from the event loop: one filter
    // change arrives as many separate row insertions and removals. A search keystroke or a new sort order is enough;
    // libraryRevisionChanged is the one for the games themselves changing.
    void gamesChanged();

    void sortTypeChanged(GamesFilterModel::SortType sortType);
    void featureFilterTypeChanged(GamesFilterModel::FilterType type);

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    explicit GamesFilterModel(QObject *parent = nullptr);
    ~GamesFilterModel() = default;

    void updateScanning();
    void scheduleGamesChanged();
    void flushGamesChanged();
    void saveFilters() const;
    void applyDefaultFilters();

    QConcatenateTablesProxyModel *m_models;
    QList<Store *> m_stores;
    bool m_scanning = false;
    bool m_gamesChangedPending = false;
    bool m_announceLauncher = false;
    int m_filterRevision = 0;
    int m_libraryRevision = 0;

    Game::Engines m_engineFilter;
    Game::AppTypes m_typeFilter;
    Game::Features m_featureFilter;
    Game::Stores m_storeFilter;
    QString m_search;
    SortType m_sortType = SortType::LastPlayed;

    FilterType m_featureFilterType = FilterType::HasAnyFilter;
};
