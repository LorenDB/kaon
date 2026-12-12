#include "ModsFilterModel.h"

#include "GameStatus.h"

class ModsModel : public QAbstractListModel
{
    Q_OBJECT

public:
    static ModsModel *instance()
    {
        static auto m = new ModsModel;
        return m;
    }

    void registerMod(Mod *mod)
    {
        if (mod)
        {
            beginInsertRows({}, m_mods.size(), m_mods.size());
            m_mods.push_back(mod);
            endInsertRows();
        }
    }

    QList<Mod *> mods() const { return m_mods; }

    enum Roles
    {
        ModObject = Qt::UserRole + 1,
    };

    int rowCount(const QModelIndex &parent = QModelIndex()) const final { return m_mods.size(); }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const final
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= m_mods.size())
            return {};
        const auto &item = m_mods.at(index.row());
        switch (role)
        {
        case Qt::DisplayRole:
            return item->displayName();
        case Roles::ModObject:
            return QVariant::fromValue(item);
        }

        return {};
    }

    QHash<int, QByteArray> roleNames() const final { return {{Roles::ModObject, "mod"_ba}}; }

private:
    explicit ModsModel()
        : QAbstractListModel{}
    {}
    ~ModsModel() = default;

    QList<Mod *> m_mods;
};

ModsFilterModel::ModsFilterModel(QObject *parent)
    : QSortFilterProxyModel{parent}
{
    setSourceModel(ModsModel::instance());

    setDynamicSortFilter(true);
    sort(0);
}

void ModsFilterModel::registerMod(Mod *mod)
{
    ModsModel::instance()->registerMod(mod);
    GameStatus::instance()->watch(mod);
}

QList<Mod *> ModsFilterModel::allMods()
{
    return ModsModel::instance()->mods();
}

void ModsFilterModel::setGame(Game *game)
{
    if (m_game == game)
        return;
    if (m_game)
        disconnect(m_game, &QObject::destroyed, this, nullptr);
    beginFilterChange();
    m_game = game;
    endFilterChange();
    if (m_game)
    {
        connect(m_game, &QObject::destroyed, this, [this] {
            beginFilterChange();
            m_game = nullptr;
            endFilterChange();
            emit gameChanged(nullptr);
        });
    }
    emit gameChanged(m_game);
}

void ModsFilterModel::setSearch(const QString &search)
{
    if (m_search == search)
        return;
    beginFilterChange();
    m_search = search;
    endFilterChange();
    emit searchChanged();
}

void ModsFilterModel::setShowIncompatible(const bool state)
{
    if (m_showIncompatible == state)
        return;
    beginFilterChange();
    m_showIncompatible = state;
    endFilterChange();
    emit showIncompatibleChanged();
}

bool ModsFilterModel::filterAcceptsRow(int row, const QModelIndex &parent) const
{
    const auto mod = sourceModel()->data(sourceModel()->index(row, 0, parent), ModsModel::Roles::ModObject).value<Mod *>();
    if (!mod)
        return false;
    if (!m_search.isEmpty() && !mod->displayName().contains(m_search, Qt::CaseInsensitive))
        return false;
    if (m_game && m_game->isValid())
    {
        if (!m_showIncompatible && mod->acceptableInstallCandidates(m_game).isEmpty())
            return false;
    }
    return QSortFilterProxyModel::filterAcceptsRow(row, parent);
}

bool ModsFilterModel::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    const auto leftMod = sourceModel()->data(left, ModsModel::Roles::ModObject).value<Mod *>();
    const auto rightMod = sourceModel()->data(right, ModsModel::Roles::ModObject).value<Mod *>();
    if (!leftMod || !rightMod)
        return leftMod != nullptr;

    if (m_game && m_game->isValid())
    {
        const bool leftCompat = !leftMod->acceptableInstallCandidates(m_game).isEmpty();
        const bool rightCompat = !rightMod->acceptableInstallCandidates(m_game).isEmpty();
        if (leftCompat != rightCompat)
            return leftCompat > rightCompat;
    }

    return leftMod->displayName() < rightMod->displayName();
}

#include "ModsFilterModel.moc"
