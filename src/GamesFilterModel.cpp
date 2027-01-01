#include "GamesFilterModel.h"

#include <algorithm>
#include <utility>

#include <QJSEngine>
#include <QMetaObject>
#include <QSettings>

#include "Aptabase.h"
#include "GameStatus.h"
#include "Launcher.h"

namespace
{
    // Names folded together first ("inFAMOUS" with the small games, not after "Zork"), then case-sensitive
    // and by identity so the order is total and stable across rescans.
    bool gameNameLess(const Game *left, const Game *right)
    {
        const int folded = left->name().compare(right->name(), Qt::CaseInsensitive);
        if (folded != 0)
            return folded < 0;
        if (left->name() != right->name())
            return left->name() < right->name();
        if (left->store() != right->store())
            return left->store() < right->store();
        return left->id() < right->id();
    }
} // namespace

GamesFilterModel::GamesFilterModel(QObject *parent)
    : QSortFilterProxyModel{parent},
      m_models{new QConcatenateTablesProxyModel{this}}
{
    setSourceModel(m_models);

    applyDefaultFilters();

    QSettings settings;
    settings.beginGroup("GamesFilterModel"_L1);
    m_sortType = settings.value("sortType"_L1, SortType::LastPlayed).value<SortType>();
    // Search is session-only. Persisting it made the library look empty on reopen with no clue why.
    if (settings.contains("engineFilter"_L1))
        m_engineFilter = Game::Engines::fromInt(settings.value("engineFilter"_L1).toInt());
    if (settings.contains("typeFilter"_L1))
        m_typeFilter = Game::AppTypes::fromInt(settings.value("typeFilter"_L1).toInt());
    if (settings.contains("featureFilter"_L1))
        m_featureFilter = Game::Features::fromInt(settings.value("featureFilter"_L1).toInt());
    if (settings.contains("storeFilter"_L1))
        m_storeFilter = Game::Stores::fromInt(settings.value("storeFilter"_L1).toInt());
    if (settings.contains("featureFilterType"_L1))
        m_featureFilterType = static_cast<FilterType>(settings.value("featureFilterType"_L1).toInt());

    // Sort after loading the persisted sort type. Sorting before that would leave Alphabetical stuck on Recent.
    setDynamicSortFilter(true);
    sort(0);

    // A filter change reaches us as one rowsRemoved or rowsInserted per contiguous run of rows: hundreds for a
    // single search keystroke in a big library. Every gamesChanged regroups and rebuilds the whole library page.
    connect(this, &QAbstractItemModel::rowsInserted, this, &GamesFilterModel::scheduleGamesChanged);
    connect(this, &QAbstractItemModel::rowsRemoved, this, &GamesFilterModel::scheduleGamesChanged);
    connect(this, &QAbstractItemModel::rowsMoved, this, &GamesFilterModel::scheduleGamesChanged);
    connect(this, &QAbstractItemModel::modelReset, this, &GamesFilterModel::scheduleGamesChanged);
    connect(this, &QAbstractItemModel::layoutChanged, this, &GamesFilterModel::scheduleGamesChanged);
}

void GamesFilterModel::scheduleGamesChanged()
{
    if (m_gamesChangedPending)
        return;

    // Coalesce the burst into one notification. QueuedConnection posts a QMetaCallEvent ahead of any subsequent
    // deleteLater() from a rescan, so QML swaps to the replacement games before the old objects are destroyed.
    m_gamesChangedPending = true;
    QMetaObject::invokeMethod(this, &GamesFilterModel::flushGamesChanged, Qt::QueuedConnection);
}

void GamesFilterModel::flushGamesChanged()
{
    if (!m_gamesChangedPending)
        return;

    m_gamesChangedPending = false;
    const auto announce = std::exchange(m_announceLauncher, false);
    emit gamesChanged();
    if (announce)
        Launcher::instance()->announceGame();
}

GamesFilterModel *GamesFilterModel::instance()
{
    static auto g = new GamesFilterModel;
    return g;
}

GamesFilterModel *GamesFilterModel::create(QQmlEngine *, QJSEngine *)
{
    // The engine would delete a singleton it owns when main() returns, while queued work may still use it
    QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
    return instance();
}

void GamesFilterModel::registerStore(Store *store)
{
    m_models->addSourceModel(store);
    m_stores.push_back(store);
    connect(store, &Store::scanningChanged, this, &GamesFilterModel::updateScanning);
    const auto note = [this] {
        ++m_libraryRevision;
        emit libraryRevisionChanged();
    };
    connect(store, &QAbstractItemModel::modelReset, this, note);
    connect(store, &QAbstractItemModel::rowsInserted, this, [note](const QModelIndex &, int, int) { note(); });
    connect(store, &QAbstractItemModel::rowsRemoved, this, [note](const QModelIndex &, int, int) { note(); });
    const auto noteGames = [this, note] {
        note();
        scheduleGamesChanged();
    };
    connect(store, &Store::knowsGamesChanged, this, noteGames);
    // One game was replaced in its place, which doesn't have to move any row here
    connect(store, &QAbstractItemModel::dataChanged, this, noteGames);
    updateScanning();
}

void GamesFilterModel::updateScanning()
{
    const auto anyScanning = [this] {
        auto scanning = false;
        for (const auto *store : std::as_const(m_stores))
            scanning = scanning || store->scanning();
        return scanning;
    };

    auto scanning = anyScanning();
    if (scanning == m_scanning)
        return;
    // Flush a pending gamesChanged before clearing scanning so LibraryView doesn't build the grid on
    // scanningChanged and immediately clear rowsKey and rebuild again on the next tick.
    if (!scanning && m_gamesChangedPending)
    {
        flushGamesChanged();
        scanning = anyScanning();
        if (scanning == m_scanning)
            return;
    }
    m_scanning = scanning;
    emit scanningChanged();
}

void GamesFilterModel::setSearch(const QString &search)
{
    if (m_search == search)
        return;
    beginFilterChange();
    m_search = search;
    endFilterChange();
    emit searchChanged();
}

void GamesFilterModel::setSortType(SortType sortType)
{
    if (m_sortType == sortType)
        return;
    m_sortType = sortType;
    // begin/endFilterChange only refilters. Changing how lessThan orders rows needs a full invalidate.
    invalidate();
    emit sortTypeChanged(m_sortType);
    saveFilters();
}

void GamesFilterModel::setFeatureFilterType(FilterType type)
{
    if (m_featureFilterType == type)
        return;
    beginFilterChange();
    m_featureFilterType = type;
    endFilterChange();
    emit featureFilterTypeChanged(type);
    ++m_filterRevision;
    emit filterRevisionChanged();
    saveFilters();
}

bool GamesFilterModel::isEngineFilterSet(Game::Engine engine, int)
{
    return m_engineFilter.testFlag(engine);
}

bool GamesFilterModel::isTypeFilterSet(Game::AppType type, int)
{
    return m_typeFilter.testFlag(type);
}

bool GamesFilterModel::isFeatureFilterSet(Game::Feature feature, int)
{
    return m_featureFilter.testFlag(feature);
}

bool GamesFilterModel::isStoreFilterSet(Game::Store store, int)
{
    return m_storeFilter.testFlag(store);
}

void GamesFilterModel::setEngineFilter(Game::Engine engine, bool state)
{
    if (m_engineFilter.testFlag(engine) == state)
        return;
    beginFilterChange();
    m_engineFilter.setFlag(engine, state);
    endFilterChange();
    emit engineFilterChanged();
    ++m_filterRevision;
    emit filterRevisionChanged();
    saveFilters();
}

void GamesFilterModel::setTypeFilter(Game::AppType type, bool state)
{
    if (m_typeFilter.testFlag(type) == state)
        return;
    beginFilterChange();
    m_typeFilter.setFlag(type, state);
    endFilterChange();
    emit typeFilterChanged();
    ++m_filterRevision;
    emit filterRevisionChanged();
    saveFilters();
}

void GamesFilterModel::setFeatureFilter(Game::Feature feature, bool state)
{
    if (m_featureFilter.testFlag(feature) == state)
        return;
    beginFilterChange();
    m_featureFilter.setFlag(feature, state);
    endFilterChange();
    emit featureFilterChanged();
    ++m_filterRevision;
    emit filterRevisionChanged();
    saveFilters();
}

void GamesFilterModel::setStoreFilter(Game::Store store, bool state)
{
    if (m_storeFilter.testFlag(store) == state)
        return;
    beginFilterChange();
    m_storeFilter.setFlag(store, state);
    endFilterChange();
    emit storeFilterChanged();
    ++m_filterRevision;
    emit filterRevisionChanged();
    saveFilters();
}

QList<Game *> GamesFilterModel::games() const
{
    QList<Game *> list;
    list.reserve(rowCount());
    for (int i = 0; i < rowCount(); ++i)
        if (auto g = data(index(i, 0), Store::Roles::GameObject).value<Game *>())
            list.push_back(g);
    return list;
}

QList<Game *> GamesFilterModel::library() const
{
    QList<Game *> list;
    for (const auto *store : m_stores)
        list += store->games();
    return list;
}

bool GamesFilterModel::libraryKnown() const
{
    // Without its statuses, showing the last session's library means working all of them out from a cold disk
    if (showsLastSession() && !GameStatus::instance()->knowsLastSession())
        return false;
    return std::all_of(m_stores.cbegin(), m_stores.cend(), [](const Store *store) { return store->knowsGames(); });
}

bool GamesFilterModel::showsLastSession() const
{
    return std::any_of(m_stores.cbegin(), m_stores.cend(), [](const Store *store) {
        return store->showsLastSession() && store->count() > 0;
    });
}

Game *GamesFilterModel::gameByIdentity(int store, const QString &id) const
{
    if (id.isEmpty())
        return nullptr;
    const auto which = static_cast<Game::Store>(store);
    for (const auto *source : m_stores)
        for (auto *game : source->games())
            if (game && game->store() == which && game->settingsId() == id)
                return game;
    return nullptr;
}

void GamesFilterModel::checkFirst(Game *game)
{
    for (auto *store : std::as_const(m_stores))
        store->checkFirst(game);
}

bool GamesFilterModel::retargetBeforeReset(const QList<Game *> &previous, const QList<Game *> &current)
{
    GameStatus::instance()->retargetGames(previous, current);
    return Launcher::instance()->retargetGame(previous, current);
}

void GamesFilterModel::retargetAfterReset(bool announce)
{
    if (!announce)
        return;
    // Wait until the coalesced gamesChanged has let Nav swap to the replacement Game, so Launcher.game and
    // Nav.game don't briefly disagree while a launch is in progress.
    if (m_gamesChangedPending)
        m_announceLauncher = true;
    else
        Launcher::instance()->announceGame();
}

void GamesFilterModel::applyDefaultFilters()
{
    // Every engine is shown. The library groups games by what Kaon can do for them instead of hiding engines.
    m_engineFilter = Game::Engines{};
    m_engineFilter.setFlag(Game::Engine::UnknownEngine);
    m_engineFilter.setFlag(Game::Engine::Unreal);
    m_engineFilter.setFlag(Game::Engine::Unity);
    m_engineFilter.setFlag(Game::Engine::Godot);
    m_engineFilter.setFlag(Game::Engine::Source);

    m_typeFilter = Game::AppTypes{};
    m_typeFilter.setFlag(Game::AppType::Game);
    m_typeFilter.setFlag(Game::AppType::Demo);

    m_featureFilter = Game::Features{};
    m_featureFilter.setFlag(Game::Feature::Flatscreen);
    m_featureFilter.setFlag(Game::Feature::VR);
    m_featureFilter.setFlag(Game::Feature::Anticheat);

    m_storeFilter = Game::Stores{};
    m_storeFilter.setFlag(Game::Store::Steam);
    m_storeFilter.setFlag(Game::Store::Itch);
    m_storeFilter.setFlag(Game::Store::Heroic);
    m_storeFilter.setFlag(Game::Store::Epic);
    m_storeFilter.setFlag(Game::Store::Custom);

    m_featureFilterType = FilterType::HasAnyFilter;
}

bool GamesFilterModel::filtersActive() const
{
    Game::Engines engines;
    engines.setFlag(Game::Engine::UnknownEngine);
    engines.setFlag(Game::Engine::Unreal);
    engines.setFlag(Game::Engine::Unity);
    engines.setFlag(Game::Engine::Godot);
    engines.setFlag(Game::Engine::Source);

    Game::AppTypes types;
    types.setFlag(Game::AppType::Game);
    types.setFlag(Game::AppType::Demo);

    Game::Features features;
    features.setFlag(Game::Feature::Flatscreen);
    features.setFlag(Game::Feature::VR);
    features.setFlag(Game::Feature::Anticheat);

    Game::Stores stores;
    stores.setFlag(Game::Store::Steam);
    stores.setFlag(Game::Store::Itch);
    stores.setFlag(Game::Store::Heroic);
    stores.setFlag(Game::Store::Epic);
    stores.setFlag(Game::Store::Custom);

    return m_engineFilter != engines || m_typeFilter != types || m_featureFilter != features || m_storeFilter != stores ||
           m_featureFilterType != FilterType::HasAnyFilter;
}

void GamesFilterModel::clearFilters()
{
    if (!filtersActive())
        return;
    beginFilterChange();
    applyDefaultFilters();
    emit engineFilterChanged();
    emit typeFilterChanged();
    emit featureFilterChanged();
    emit storeFilterChanged();
    emit featureFilterTypeChanged(m_featureFilterType);
    ++m_filterRevision;
    emit filterRevisionChanged();
    endFilterChange();
    saveFilters();
}

void GamesFilterModel::saveFilters() const
{
    QSettings settings;
    settings.beginGroup("GamesFilterModel"_L1);
    settings.remove("search"_L1);
    settings.setValue("sortType"_L1, m_sortType);
    settings.setValue("engineFilter"_L1, static_cast<int>(m_engineFilter));
    settings.setValue("typeFilter"_L1, static_cast<int>(m_typeFilter));
    settings.setValue("featureFilter"_L1, static_cast<int>(m_featureFilter));
    settings.setValue("storeFilter"_L1, static_cast<int>(m_storeFilter));
    settings.setValue("featureFilterType"_L1, static_cast<int>(m_featureFilterType));
}

bool GamesFilterModel::filterAcceptsRow(int row, const QModelIndex &parent) const
{
    const auto g = sourceModel()->data(sourceModel()->index(row, 0, parent), Store::Roles::GameObject).value<Game *>();
    if (!g || !g->isValid())
        return false;
    if (!m_engineFilter.testFlag(g->engine()))
        return false;
    if (!m_typeFilter.testFlag(g->type()))
        return false;

    if (m_featureFilterType == FilterType::HasAllFilters)
    {
        if (!g->features().testFlags(m_featureFilter))
            return false;
    }
    else if (m_featureFilterType == FilterType::HasAnyFilter)
    {
        if (!g->features().testAnyFlags(m_featureFilter))
            return false;
    }

    if (!m_storeFilter.testFlag(g->store()))
        return false;
    if (!m_search.isEmpty() && !g->name().contains(m_search, Qt::CaseInsensitive))
        return false;

    return QSortFilterProxyModel::filterAcceptsRow(row, parent);
}

bool GamesFilterModel::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    const auto leftGame = sourceModel()->data(left, Store::Roles::GameObject).value<Game *>();
    const auto rightGame = sourceModel()->data(right, Store::Roles::GameObject).value<Game *>();
    if (!leftGame || !rightGame)
        return leftGame && !rightGame;

    switch (m_sortType)
    {
    case SortType::Alphabetical:
        return gameNameLess(leftGame, rightGame);
    case SortType::LastPlayed:
        if (leftGame->lastPlayed() != rightGame->lastPlayed())
            return leftGame->lastPlayed() > rightGame->lastPlayed();
        // Never-played games all compare equal on date; break the tie by name so rescans keep them put.
        return gameNameLess(leftGame, rightGame);
    default:
    {
        static QSet<int> reportedInvalidSorts;
        if (const auto raw = static_cast<int>(m_sortType); !reportedInvalidSorts.contains(raw))
        {
            reportedInvalidSorts.insert(raw);
            Aptabase::instance()->track("invalid-sort-type-bug", {{"sortType", m_sortType}});
        }
        return leftGame->id() < rightGame->id();
    }
    }
}
