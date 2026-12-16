#include "UevrProfileCatalog.h"

#include <algorithm>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <QUrlQuery>
#include <QtConcurrent>

#include "DownloadManager.h"
#include "Game.h"

Q_LOGGING_CATEGORY(UevrCatalogLog, "uevr.catalog")

namespace
{
    constexpr auto CatalogUrl = "https://myuevr-api.utopland.net/api/games";
    constexpr auto ProfileUrl = "https://myuevr-api.utopland.net/api/profile-file";
    constexpr int MaxAgeSeconds = 24 * 60 * 60;
    constexpr int MaxDescription = 500;

    const QStringList ShownTags{"Works Perfectly"_L1,
                                "Works Well"_L1,
                                "Works OK"_L1,
                                "Works Poorly"_L1,
                                "Not Working"_L1,
                                "6DOF Motion Controls"_L1,
                                "Anti-Cheat"_L1};

    QString cacheFilePath()
    {
        return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/uevr_profile_catalog.json"_L1;
    }

    // The download cache records when a copy was confirmed. Reading that stamp avoids parsing the
    // catalog just to decide whether it is due for another request.
    bool cacheStampIsFresh(const QString &path)
    {
        if (!QFileInfo::exists(path) || QFileInfo{path}.size() < 2)
            return false;

        QFile stamp{path + ".checked"_L1};
        if (!stamp.open(QIODevice::ReadOnly))
            return false;
        bool ok = false;
        const auto when = stamp.readAll().trimmed().toLongLong(&ok);
        if (!ok || when <= 0)
            return false;
        const auto age = QDateTime::currentSecsSinceEpoch() - when;
        return age >= 0 && age < MaxAgeSeconds;
    }

    QString nameKey(const QString &raw, const QRegularExpression &marks, const QRegularExpression &junk)
    {
        auto name = raw.trimmed();
        if (name.size() >= 2 && name.front() == u'"' && name.back() == u'"')
            name = name.mid(1, name.size() - 2).trimmed();
        name = name.normalized(QString::NormalizationForm_KD);
        name.remove(marks);
        name = name.toLower();
        name.replace(junk, " "_L1);
        return name.simplified();
    }

    bool isLocalZip(const QString &archive)
    {
        if (archive.size() < 5 || archive.size() > 180)
            return false;
        if (!archive.endsWith(".zip"_L1, Qt::CaseInsensitive))
            return false;
        if (archive.contains(u'/') || archive.contains(u'\\') || archive.contains(".."_L1))
            return false;
        const auto lower = archive.toLower();
        return !lower.startsWith("http:"_L1) && !lower.startsWith("https:"_L1);
    }

    QString dateText(const QJsonValue &value)
    {
        if (value.isString())
        {
            const auto text = value.toString();
            if (text.size() >= 10 && text.at(4) == u'-')
                return text.left(10);
            return {};
        }
        if (!value.isObject())
            return {};
        const auto seconds = value.toObject().value("seconds"_L1).toVariant().toLongLong();
        if (seconds <= 0)
            return {};
        return QDateTime::fromSecsSinceEpoch(seconds, QTimeZone::UTC).date().toString(Qt::ISODate);
    }

    QString clip(QString text)
    {
        text.replace("\r\n"_L1, "\n"_L1);
        text.replace(u'\r', u'\n');
        text = text.trimmed();
        if (text.size() <= MaxDescription)
            return text;
        text.truncate(MaxDescription);
        return text.trimmed() + "…"_L1;
    }

    QString tagLine(const QJsonArray &tags)
    {
        QStringList kept;
        for (const auto &wanted : ShownTags)
        {
            for (const auto &tag : tags)
            {
                auto text = tag.toString();
                if (text == "Works Okay"_L1)
                    text = "Works OK"_L1;
                if (text == wanted && !kept.contains(text))
                    kept << text;
            }
        }
        return kept.join(", "_L1);
    }

    QString appIdText(const QJsonValue &value)
    {
        if (value.isDouble())
        {
            const auto id = static_cast<qint64>(value.toDouble());
            return id > 0 ? QString::number(id) : QString{};
        }
        const auto text = value.toString().trimmed();
        bool ok = false;
        if (const auto id = text.toLongLong(&ok); ok && id <= 0)
            return {};
        return text;
    }

    QUrl profileFileUrl(const QString &archive)
    {
        QUrl url{QString::fromLatin1(ProfileUrl)};
        QUrlQuery query;
        query.addQueryItem("archive"_L1, archive);
        url.setQuery(query);
        return url;
    }
} // namespace

UevrProfileCatalog::UevrProfileCatalog(QObject *parent)
    : QObject{parent}
{
    // The window can come up before this. The saved copy is parsed off the UI thread; a copy older
    // than a day is fetched in the background and parsed again when it arrives.
    QTimer::singleShot(0, this, [this] {
        parseFileAsync();
        startRefresh(false);
    });
}

UevrProfileCatalog *UevrProfileCatalog::instance()
{
    static auto catalog = new UevrProfileCatalog;
    return catalog;
}

UevrProfileCatalog *UevrProfileCatalog::create(QQmlEngine *, QJSEngine *)
{
    // The engine would delete a singleton it owns when main() returns, while queued work may still use it
    QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
    return instance();
}

UevrProfileCatalog::Parsed UevrProfileCatalog::readCatalog(const QString &path)
{
    Parsed parsed;
    QFile file{path};
    if (!file.open(QIODevice::ReadOnly))
        return parsed;

    const auto bytes = file.readAll();
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !doc.isArray())
    {
        parsed.corrupt = !bytes.isEmpty();
        return parsed;
    }

    const QRegularExpression marks{"\\p{M}+"_L1};
    const QRegularExpression junk{"[^\\p{L}\\p{N}]+"_L1};
    parsed.ok = true;

    for (const auto &value : doc.array())
    {
        const auto game = value.toObject();
        const auto name = nameKey(game.value("gameName"_L1).toString(), marks, junk);
        const auto appId = appIdText(game.value("appID"_L1));
        if (name.isEmpty() && appId.isEmpty())
            continue;

        Entry entry;
        entry.appId = appId;
        entry.nameKey = name;
        entry.tags = tagLine(game.value("tags"_L1).toArray());

        QSet<QString> seen;
        for (const auto &profileValue : game.value("profiles"_L1).toArray())
        {
            const auto profile = profileValue.toObject();
            const auto author = profile.value("author"_L1).toString().trimmed();
            const auto date = dateText(profile.value("creationDate"_L1));
            const auto description = clip(profile.value("description"_L1).toString());
            for (const auto &linkValue : profile.value("links"_L1).toArray())
            {
                const auto archive = linkValue.toObject().value("archive"_L1).toString().trimmed();
                if (!isLocalZip(archive))
                    continue;
                const auto key = archive.toLower();
                if (seen.contains(key))
                    continue;
                seen.insert(key);
                entry.profiles.append(
                    CatalogProfile{author.isEmpty() ? "Anonymous"_L1 : author, date, description, archive});
            }
        }
        if (entry.profiles.isEmpty())
            continue;

        std::ranges::sort(entry.profiles, [](const CatalogProfile &left, const CatalogProfile &right) {
            if (left.date != right.date)
                return left.date > right.date;
            return left.archive.compare(right.archive, Qt::CaseInsensitive) < 0;
        });

        const auto mergeInto = [&](int existing) {
            auto &dest = parsed.index.entries[existing];
            if (dest.tags.isEmpty())
                dest.tags = entry.tags;
            QSet<QString> have;
            for (const auto &profile : dest.profiles)
                have.insert(profile.archive.toLower());
            for (const auto &profile : entry.profiles)
            {
                if (have.contains(profile.archive.toLower()))
                    continue;
                dest.profiles.append(profile);
            }
            std::ranges::sort(dest.profiles, [](const CatalogProfile &left, const CatalogProfile &right) {
                if (left.date != right.date)
                    return left.date > right.date;
                return left.archive.compare(right.archive, Qt::CaseInsensitive) < 0;
            });
        };

        if (!appId.isEmpty())
        {
            if (const auto it = parsed.index.byAppId.constFind(appId); it != parsed.index.byAppId.cend())
            {
                mergeInto(*it);
                continue;
            }
        }
        if (!name.isEmpty())
        {
            if (const auto it = parsed.index.byName.constFind(name); it != parsed.index.byName.cend())
            {
                mergeInto(*it);
                if (!appId.isEmpty() && !parsed.index.byAppId.contains(appId))
                    parsed.index.byAppId.insert(appId, *it);
                continue;
            }
        }

        const auto at = parsed.index.entries.size();
        parsed.index.entries.append(entry);
        if (!appId.isEmpty())
            parsed.index.byAppId.insert(appId, at);
        if (!name.isEmpty())
            parsed.index.byName.insert(name, at);
    }
    return parsed;
}

void UevrProfileCatalog::parseFileAsync()
{
    const auto path = cacheFilePath();
    const auto generation = ++m_parseGeneration;
    (void)QtConcurrent::run([this, generation, path] {
        const auto parsed = readCatalog(path);
        QMetaObject::invokeMethod(
            this,
            [this, generation, parsed] {
                if (generation != m_parseGeneration)
                    return;
                adopt(parsed);
            },
            Qt::QueuedConnection);
    });
}

void UevrProfileCatalog::startRefresh(bool force)
{
    if (m_refreshing)
        return;
    const auto path = cacheFilePath();
    if (!force && cacheStampIsFresh(path))
        return;

    m_refreshing = true;
    DownloadManager::instance()->refreshCached(
        QNetworkRequest{QUrl{QString::fromLatin1(CatalogUrl)}},
        "UEVR profile catalog"_L1,
        path,
        [this](bool) {
            m_refreshing = false;
            parseFileAsync();
        },
        [this](const QString &message) {
            m_refreshing = false;
            qCWarning(UevrCatalogLog) << "Could not refresh the UEVR profile catalog:" << message;
        },
        0);
}

void UevrProfileCatalog::adopt(Parsed parsed)
{
    if (!parsed.ok)
    {
        if (parsed.corrupt && !m_retriedCorrupt)
        {
            m_retriedCorrupt = true;
            qCWarning(UevrCatalogLog) << "The saved UEVR profile catalog is not a list; asking for it again";
            startRefresh(true);
        }
        return;
    }

    m_index = std::move(parsed.index);
    m_ready = true;
    emit readyChanged();
    qCInfo(UevrCatalogLog) << "UEVR profile catalog has" << m_index.entries.size() << "games with a downloadable profile";
}

const UevrProfileCatalog::Entry *UevrProfileCatalog::findEntry(const Game *game) const
{
    if (!game)
        return nullptr;
    // Steam's app id is the catalog's appID. Other stores use different ids, so a numeric GOG id
    // must not be looked up as a Steam app.
    if (game->store() == Game::Store::Steam)
    {
        if (const auto it = m_index.byAppId.constFind(game->id()); it != m_index.byAppId.cend())
            return &m_index.entries.at(*it);
    }

    const QRegularExpression marks{"\\p{M}+"_L1};
    const QRegularExpression junk{"[^\\p{L}\\p{N}]+"_L1};
    const auto key = nameKey(game->name(), marks, junk);
    if (key.isEmpty())
        return nullptr;
    if (const auto it = m_index.byName.constFind(key); it != m_index.byName.cend())
        return &m_index.entries.at(*it);
    return nullptr;
}

QVariantList UevrProfileCatalog::suggestions(Game *game) const
{
    if (!m_ready || !game || game->engine() != Game::Unreal)
        return {};

    const auto *entry = findEntry(game);
    if (!entry)
        return {};

    QVariantList rows;
    for (const auto &profile : entry->profiles)
    {
        rows << QVariantMap{{"author"_L1, profile.author},
                            {"date"_L1, profile.date},
                            {"description"_L1, profile.description},
                            {"archive"_L1, profile.archive},
                            {"tags"_L1, entry->tags}};
    }
    return rows;
}

bool UevrProfileCatalog::isDownloading(const QString &archive) const
{
    return m_busy.contains(archive);
}

void UevrProfileCatalog::setBusy(const QString &archive, bool busy)
{
    const auto changed = busy ? !m_busy.contains(archive) : m_busy.contains(archive);
    if (!changed)
        return;
    if (busy)
        m_busy.insert(archive);
    else
        m_busy.remove(archive);
    ++m_activity;
    emit activityChanged();
}

void UevrProfileCatalog::downloadProfile(Game *game, const QString &archive)
{
    if (!game || m_busy.contains(archive))
        return;

    const auto *entry = findEntry(game);
    const auto listed =
        entry && std::any_of(entry->profiles.cbegin(), entry->profiles.cend(), [&](const CatalogProfile &profile) {
            return profile.archive.compare(archive, Qt::CaseInsensitive) == 0;
        });
    if (!listed || !isLocalZip(archive))
    {
        emit profileDownloadFailed("That profile isn't in the catalog for this game."_L1);
        return;
    }

    setBusy(archive, true);
    QPointer<UevrProfileCatalog> self{this};
    QPointer<Game> target{game};
    DownloadManager::instance()->download(
        QNetworkRequest{profileFileUrl(archive)},
        "UEVR profile "_L1 + archive,
        true,
        [self, target, archive](const QByteArray &data) {
            if (self)
                self->saveProfile(target.data(), archive, data);
        },
        [self, archive](QNetworkReply::NetworkError, const QString &) {
            if (self)
                self->setBusy(archive, false);
        });
}

void UevrProfileCatalog::saveProfile(Game *game, const QString &archive, const QByteArray &data)
{
    setBusy(archive, false);
    if (!game)
    {
        emit profileDownloadFailed("That game is no longer in the library."_L1);
        return;
    }
    if (data.size() < 4 || !data.startsWith("PK"))
    {
        emit profileDownloadFailed("The catalog didn't return a profile zip for %1."_L1.arg(archive));
        return;
    }

    // A new file even when the same zip was downloaded before: an import may still be reading that one
    auto *file = new QTemporaryFile{QDir::tempPath() + "/kaon-uevr-XXXXXX.zip"_L1, this};
    file->setAutoRemove(true);
    if (!file->open() || file->write(data) != data.size() || !file->flush())
    {
        delete file;
        emit profileDownloadFailed("Kaon couldn't save that profile."_L1);
        return;
    }

    m_files.insert(file->fileName(), file);
    // Whether it holds DLLs, which the player is asked about, is the import's to find out: that takes unpacking a zip
    // wrapped in this one, which is slow work for this thread
    emit profileReady(game, archive, QUrl::fromLocalFile(file->fileName()));
}

void UevrProfileCatalog::discardProfile(const QUrl &file)
{
    if (auto *saved = m_files.take(file.toLocalFile()))
        delete saved;
}
