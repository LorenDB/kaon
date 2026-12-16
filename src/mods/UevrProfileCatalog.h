#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QQmlEngine>
#include <QSet>
#include <QUrl>
#include <QVariantList>

class Game;
class QTemporaryFile;

// The community UEVR profile catalog (myuevr). One saved copy, read off the UI thread at startup and
// replaced at most once a day. A game with no profile installed can be offered the zips that catalog
// lists for it.
class UevrProfileCatalog : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged FINAL)
    // Bumped when a profile download starts or finishes, so a binding can re-read isDownloading().
    Q_PROPERTY(int activity READ activity NOTIFY activityChanged FINAL)

public:
    static UevrProfileCatalog *instance();
    static UevrProfileCatalog *create(QQmlEngine *, QJSEngine *);

    bool ready() const { return m_ready; }
    int activity() const { return m_activity; }

    // Profiles the catalog has for this game, as maps: author, date, description, archive, tags.
    // Empty when the game isn't in the catalog, or the catalog lists nothing Kaon can download.
    // Shown whether or not a profile is already installed; importing one replaces it.
    Q_INVOKABLE QVariantList suggestions(Game *game) const;
    Q_INVOKABLE bool isDownloading(const QString &archive) const;

    // Downloads one suggested zip. profileReady hands back a local file to import; the file stays
    // until discardProfile() is given it. Each download gets a file of its own, so one import never loses its file to
    // another download of the same zip. Any other file is left alone.
    Q_INVOKABLE void downloadProfile(Game *game, const QString &archive);
    Q_INVOKABLE void discardProfile(const QUrl &file);

signals:
    void readyChanged();
    void activityChanged();
    void profileReady(Game *game, const QString &archive, const QUrl &file);
    void profileDownloadFailed(const QString &message);

private:
    struct CatalogProfile
    {
        QString author;
        QString date;
        QString description;
        QString archive;
    };

    struct Entry
    {
        QString appId;
        QString nameKey;
        QString tags;
        QList<CatalogProfile> profiles;
    };

    struct Index
    {
        QList<Entry> entries;
        QHash<QString, int> byAppId;
        QHash<QString, int> byName;
    };

    explicit UevrProfileCatalog(QObject *parent = nullptr);
    ~UevrProfileCatalog() = default;

    struct Parsed
    {
        bool ok = false;
        bool corrupt = false;
        Index index;
    };

    void parseFileAsync();
    void startRefresh(bool force);
    void adopt(Parsed parsed);
    void setBusy(const QString &archive, bool busy);
    void saveProfile(Game *game, const QString &archive, const QByteArray &data);
    const Entry *findEntry(const Game *game) const;
    static Parsed readCatalog(const QString &path);

    bool m_ready{false};
    bool m_refreshing{false};
    bool m_retriedCorrupt{false};
    int m_activity{0};
    int m_parseGeneration{0};
    Index m_index;
    QSet<QString> m_busy;
    // Downloaded zips waiting to be imported, by their local path
    QHash<QString, QTemporaryFile *> m_files;
};
