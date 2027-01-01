#include "Itch.h"

#include <memory>

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QtConcurrent>

#include "Aptabase.h"
#include "DownloadManager.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(ItchLog, "itch")

namespace
{
    // The butler database is opened on the scan thread and closed when that scan returns.
    thread_local QSqlDatabase *ITCH_DB = nullptr;

    class ItchDbSession
    {
    public:
        explicit ItchDbSession(const QString &path)
        {
            // Opening a missing file would create an empty database beside the real itch config.
            if (!QFileInfo::exists(path))
                return;

            m_name = "itch-"_L1 + QString::number(quintptr(QThread::currentThreadId()));
            if (QSqlDatabase::contains(m_name))
                QSqlDatabase::removeDatabase(m_name);
            m_db = QSqlDatabase::addDatabase("QSQLITE"_L1, m_name);
            m_db.setDatabaseName(path);
            m_db.setConnectOptions("QSQLITE_OPEN_READONLY"_L1);
            if (!m_db.open())
                qCWarning(ItchLog) << "Could not open" << path << m_db.lastError().text();
            ITCH_DB = &m_db;
        }

        ~ItchDbSession()
        {
            ITCH_DB = nullptr;
            if (m_name.isEmpty())
                return;
            const auto name = m_name;
            m_db.close();
            m_db = QSqlDatabase{};
            QSqlDatabase::removeDatabase(name);
        }

        QSqlDatabase &db() { return m_db; }
        bool isOpen() const { return m_db.isOpen(); }

    private:
        QString m_name;
        QSqlDatabase m_db;
    };
} // namespace

class ItchGame : public Game
{
    Q_OBJECT

public:
    ItchGame() = default;

    ItchGame(const QString &installPath, const QString &wineBinary, const QString &winePrefix, QObject *parent)
        : Game{parent}
    {
        qCDebug(ItchLog) << "Creating game:" << installPath;

        QTemporaryDir tempDir;
        if (!tempDir.isValid())
        {
            qCWarning(ItchLog) << "Failed to create temporary directory";
            Aptabase::instance()->track("itch-failed-tempdir-bug"_L1);
            return;
        }

        const QString zipPath = installPath + "/.itch/receipt.json.gz"_L1;
        QProcess unzipJsonProc;
        unzipJsonProc.setWorkingDirectory(tempDir.path());
        QStringList args;
        args << "-c"_L1 << zipPath;
        unzipJsonProc.start("gunzip"_L1, args);
        if (!unzipJsonProc.waitForFinished(10000) || unzipJsonProc.exitStatus() != QProcess::NormalExit ||
            unzipJsonProc.exitCode() != 0)
        {
            qCWarning(ItchLog) << "Unzip Itch info failed:" << unzipJsonProc.errorString();
            qCWarning(ItchLog) << unzipJsonProc.readAllStandardError();
            Aptabase::instance()->track("itch-failed-unzip-bug"_L1);
            return;
        }

        const auto json = QJsonDocument::fromJson(unzipJsonProc.readAllStandardOutput());
        const auto game = json["game"_L1].toObject();

        m_id = QString::number(game["id"_L1].toInteger());
        m_name = game["title"_L1].toString();
        m_installDir = installPath;
        if (const auto coverUrl = game["coverUrl"_L1].toString(); !coverUrl.isEmpty())
        {
            m_cardImage = "image://itch-image/"_L1 + coverUrl;
            m_heroImage = m_cardImage;
            m_icon = m_cardImage;
        }

        m_wineBinary = wineBinary;
        m_winePrefix = winePrefix;

        if (const auto type = game["classification"_L1]; type == "game"_L1)
            m_type = Game::AppType::Game;
        // Itch refers to generic apps as tools, but we normally use Tools for things like Proton
        else if (type == "tool"_L1)
            m_type = Game::AppType::App;
        else if (type == "soundtrack"_L1)
            m_type = Game::AppType::Music;

        if (ITCH_DB != nullptr && ITCH_DB->isOpen())
        {
            QSqlQuery q{*ITCH_DB};
            q.prepare("SELECT last_touched_at, verdict, install_folder_name FROM caves WHERE game_id = ?"_L1);
            q.addBindValue(m_id);
            if (q.exec())
            {
                const auto folderName = QFileInfo{installPath}.fileName();
                QString matchedTouched;
                QByteArray matchedVerdict;
                bool matched = false;
                while (q.next())
                {
                    const bool folderMatch = q.value(2).toString() == folderName;
                    if (!matched || folderMatch)
                    {
                        matchedTouched = q.value(0).toString();
                        matchedVerdict = q.value(1).toByteArray();
                        matched = true;
                        if (folderMatch)
                            break;
                    }
                }
                if (matched)
                {
                    m_lastPlayed = QDateTime::fromString(matchedTouched, Qt::ISODateWithMs);

                    // Flavors are butler's names for what a candidate is:
                    // https://github.com/itchio/dash/blob/master/types.go
                    // Kaon starts native builds itself and Windows scripts and installers through Wine. Anything made
                    // for another runtime (love, html, jar, ROMs, DOS...) is left out, so it never passes for a Linux
                    // build. Programs come before scripts, and installers last, so they are what the game starts with.
                    QList<LaunchOption> programs;
                    QList<LaunchOption> scripts;
                    QList<LaunchOption> installers;
                    const auto candidates = QJsonDocument::fromJson(matchedVerdict)["candidates"_L1].toArray();
                    for (const auto &candidate : candidates)
                    {
                        const auto relPath = candidate["path"_L1].toString();
                        if (relPath.isEmpty())
                            continue;
                        LaunchOption lo;
                        lo.executable = resolveWindowsPath(m_installDir, relPath);
                        if (!QFileInfo{lo.executable}.isFile())
                            continue;
                        // A verdict without one can only be trusted for a Windows file name
                        auto flavor = candidate["flavor"_L1].toString();
                        if (flavor.isEmpty())
                        {
                            const auto suffix = QFileInfo{lo.executable}.suffix().toLower();
                            if (suffix == "exe"_L1)
                                flavor = "windows"_L1;
                            else if (suffix == "bat"_L1 || suffix == "cmd"_L1)
                                flavor = "windows-script"_L1;
                            else if (suffix == "msi"_L1)
                                flavor = "msi"_L1;
                        }

                        const auto add = [&lo](Platform platform, QList<LaunchOption> &to) {
                            lo.platform = platform;
                            to << lo;
                        };
                        if (flavor == "windows"_L1)
                            add(Platform::Windows, programs);
                        else if (flavor == "linux"_L1)
                            add(Platform::Linux, programs);
                        else if (flavor == "macos"_L1 || flavor == "app-macos"_L1)
                            add(Platform::MacOS, programs);
                        else if (flavor == "windows-script"_L1)
                            add(Platform::Windows, scripts);
                        else if (flavor == "script"_L1)
                            add(Platform::Linux, scripts);
                        else if (flavor == "msi"_L1)
                            add(Platform::Windows, installers);
                        else
                            qCDebug(ItchLog) << "Leaving out" << lo.executable << "of flavor" << flavor;
                    }
                    for (const auto &lo : programs + scripts + installers)
                        m_executables[m_executables.size()] = lo;
                }
            }
        }

        // Fall back to scanning for binaries
        if (m_executables.isEmpty())
        {
            auto entries = QDir{installPath}.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
            entries.removeIf([](const QFileInfo &fi) { return fi.fileName() == ".itch"_L1; });
            if (entries.size() == 1 && entries.first().isDir())
                entries =
                    QDir{entries.first().absoluteFilePath()}.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);

            for (const auto &entry : std::as_const(entries))
            {
                if (entry.suffix().compare("exe"_L1, Qt::CaseInsensitive) == 0)
                {
                    LaunchOption lo;
                    lo.executable = entry.absoluteFilePath();
                    lo.platform = Platform::Windows;
                    if (m_executables.size() == 0)
                        m_executables[0] = lo;
                    else
                        m_executables[m_executables.keys().last() + 1] = lo;
                }
                else if (entry.suffix() == "x86"_L1 || entry.suffix() == "x86_64"_L1)
                {
                    LaunchOption lo;
                    lo.executable = entry.absoluteFilePath();
                    lo.platform = Platform::Linux;
                    if (m_executables.size() == 0)
                        m_executables[0] = lo;
                    else
                        m_executables[m_executables.keys().last() + 1] = lo;
                }
            }
        }

        detectGameEngine();
        detectArchitectures();
        detectAnticheat();

        m_valid = m_executables.size() > 0;
        // The itch app has no link that starts a game (itch:// only installs or opens pages), so Kaon starts the
        // executable itself: a Linux build directly, a Windows build through Kaon's default Wine
        if (const auto exe = defaultExecutable())
            m_canLaunch = exe->platform == Platform::Linux || !m_wineBinary.isEmpty();
    }

    Store store() const override { return Store::Itch; }

    void launch() const override
    {
        if (awaitingLibraryCheck())
            return;
        if (const auto exe = defaultExecutable())
            launchExecutable(*exe);
    }
};

Itch *Itch::instance()
{
    static auto i = new Itch;
    return i;
}

void Itch::discover(bool report)
{
    const QStringList itchPaths = {
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/itch"_L1,
        // Flatpak itch is still unsupported: those games are assumed to use the system Wine prefix,
        // which does not match the sandbox. Snap stores stay unsupported as well.
        // QDir::homePath() + "/.var/app/io.itch.itch/config/itch"_L1,
    };

    QString found;
    for (const auto &path : itchPaths)
    {
        if (QFileInfo fi{path}; fi.exists() && fi.isDir())
        {
            found = path;
            break;
        }
    }

    const bool changed = found != m_itchRoot;
    m_itchRoot = found;
    if (!report && !changed)
        return;
    if (m_itchRoot.isEmpty())
        qCInfo(ItchLog) << "Itch not found";
    else
        qCInfo(ItchLog) << "Found Itch:" << m_itchRoot;
}

Itch::Itch(QObject *parent)
    : Store{parent, Start::AfterLaunchers}
{
    discover(true);
}

Game *Itch::emptyGame() const
{
    return new ItchGame;
}

void Itch::prepareScan()
{
    discover(false);
    m_defaultWine = Wine::instance()->whichWine();
    m_defaultPrefix = Wine::instance()->defaultWinePrefix();
    m_steamIds = Game::steamIdsForMigration();
    m_settingsIdsWaiting = false;
}

// This library is read after Steam's, which can take minutes, so a game the player opened gains the most here
std::function<Store::GameCheck()> Itch::gameCheck(const Game *game)
{
    const auto wine = Wine::instance()->whichWine();
    // Wine may still turn up in one of the launchers' libraries
    if (m_itchRoot.isEmpty() || wine.isEmpty())
        return {};

    return [id = game->id(),
            installDir = game->installDir(),
            dbPath = m_itchRoot + "/db/butler.db"_L1,
            wine,
            prefix = Wine::instance()->defaultWinePrefix()]() -> GameCheck {
        if (!QFileInfo{installDir + "/.itch/receipt.json.gz"_L1}.isFile())
            return {};
        const ItchDbSession session{dbPath};
        auto now = std::make_unique<ItchGame>(installDir, wine, prefix, nullptr);
        if (!now->isValid() || now->id() != id)
            return {};
        return {.game = now.release()};
    };
}

bool Itch::readLibrary(QList<Game *> &games)
{
    if (m_itchRoot.isEmpty())
        return false;

    qCDebug(ItchLog) << "Scanning Itch library";

    QStringList installLocations;
    const auto dbPath = m_itchRoot + "/db/butler.db"_L1;
    ItchDbSession session{dbPath};
    if (session.isOpen())
        if (QSqlQuery q{session.db()}; q.exec("SELECT path FROM install_locations"_L1))
            while (q.next())
                installLocations.push_back(q.value(0).toString());

    // Only butler.db lists every install location. Without it, or with one of them missing (a drive that isn't mounted),
    // the scan can miss games, and their mod records wait for a scan that sees them.
    bool complete = !installLocations.isEmpty();
    if (installLocations.isEmpty())
    {
        qCDebug(ItchLog) << "Could not open butler.db, falling back to scanning %1/apps"_L1.arg(m_itchRoot);
        installLocations.append(m_itchRoot + "/apps"_L1);
    }

    // Kept until their mod records have moved
    QList<Game *> unusable;
    for (const auto &location : installLocations)
    {
        if (!QFileInfo{location}.isDir())
            complete = false;
        QDirIterator apps{location};
        while (apps.hasNext())
        {
            apps.next();
            if (apps.fileName() == "downloads"_L1 || apps.fileName() == "."_L1 || apps.fileName() == ".."_L1)
                continue;
            if (!apps.fileInfo().isDir() || !QFileInfo{apps.filePath() + "/.itch/receipt.json.gz"_L1}.isFile())
                continue;

            if (auto g = new ItchGame{apps.filePath(), m_defaultWine, m_defaultPrefix, nullptr}; g->isValid())
                games.push_back(g);
            else
                unusable.push_back(g);
        }
    }
    // A game whose receipt couldn't be read has no id to move records to yet
    for (const auto *game : games + unusable)
        if (game->id().isEmpty())
            complete = false;
    m_settingsIdsWaiting = !Game::migrateSettingsIds(Game::Store::Itch, games + unusable, m_steamIds, complete);
    qDeleteAll(unusable);

    return true;
}

void Itch::finishScan()
{
    // itch ids are numbers, as Steam's are, so records without files to go by wait until Steam's games are known
    if (m_settingsIdsWaiting)
        Game::whenSteamIdsKnown(this, [this] { scanStore(); });
}

namespace
{
    // Store art is far bigger than where it is shown, e.g. a card 300 wide. Decodes no larger than the size QML asked
    // for, which may give only a width or only a height. Never scales up.
    QImage decodeArtwork(QByteArray data, const QSize &requested)
    {
        QBuffer buffer{&data};
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader{&buffer};
        if (const auto full = reader.size(); !full.isEmpty() && (requested.width() > 0 || requested.height() > 0))
        {
            QSize target;
            // Big enough to fill both sides, so a cropped image stays sharp
            if (requested.width() > 0 && requested.height() > 0)
                target = full.scaled(requested, Qt::KeepAspectRatioByExpanding);
            else if (requested.width() > 0)
                target = {requested.width(), qMax(1, int(qint64(full.height()) * requested.width() / full.width()))};
            else
                target = {qMax(1, int(qint64(full.width()) * requested.height() / full.height())), requested.height()};
            if (target.width() < full.width())
                reader.setScaledSize(target);
        }
        return reader.read();
    }

    // Threads of its own. Library scans can hold the global pool's for a long time.
    QThreadPool *artworkPool()
    {
        static const auto pool = [] {
            auto p = new QThreadPool;
            p->setMaxThreadCount(qBound(1, QThread::idealThreadCount() / 2, 4));
            return p;
        }();
        return pool;
    }
} // namespace

class ItchImageFetcher : public QQuickImageResponse
{
    Q_OBJECT

public:
    ItchImageFetcher(const QString &url, const QSize &requestedSize)
        : m_requestedSize{requestedSize}
    {
        if (url.isEmpty())
        {
            m_error = "Empty image URL"_L1;
            emit finished();
            return;
        }

        QDir cache{QStandardPaths::writableLocation(QStandardPaths::CacheLocation)};
        cache.mkpath("itch_cache"_L1);
        cache.cd("itch_cache"_L1);

        const auto hash = QString::fromLatin1(QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Sha256).toHex());
        const auto cachePath = cache.filePath(hash);
        const QFileInfo cachedInfo{cachePath};
        if (cachedInfo.exists() && cachedInfo.lastModified().daysTo(QDateTime::currentDateTime()) < 30)
        {
            decodeLater(cachePath, {}, "Could not read cached image"_L1);
            return;
        }

        // The callbacks run on the UI thread. Decoding starts back on the thread this response lives on.
        QPointer<ItchImageFetcher> self{this};
        DownloadManager::instance()->download(
            QNetworkRequest{url},
            "Itch image"_L1,
            false,
            [self, cachePath](const QByteArray &data) {
                QSaveFile out{cachePath};
                if (out.open(QIODevice::WriteOnly) && out.write(data) == data.size())
                {
                    if (!out.commit())
                        qCDebug(ItchLog) << "Could not commit cached image:" << cachePath;
                }
                else
                    qCDebug(ItchLog) << "Could not cache image:" << cachePath;
                if (self)
                    QMetaObject::invokeMethod(
                        self,
                        [self, data] { self->decodeLater({}, data, "Could not decode image"_L1); },
                        Qt::QueuedConnection);
            },
            [self, cachePath](const QNetworkReply::NetworkError, const QString &) {
                if (self)
                    QMetaObject::invokeMethod(
                        self,
                        [self, cachePath] { self->decodeLater(cachePath, {}, "Could not download or find in cache"_L1); },
                        Qt::QueuedConnection);
            });
    }

    QQuickTextureFactory *textureFactory() const override { return QQuickTextureFactory::textureFactoryForImage(m_image); }
    QString errorString() const override { return m_error; }

private:
    // Reads path, or takes data, and decodes it on artworkPool(). finished() follows on this object's thread.
    void decodeLater(const QString &path, const QByteArray &data, const QString &failure)
    {
        auto watcher = new QFutureWatcher<QImage>{this};
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, failure] {
            m_image = watcher->result();
            if (m_image.isNull())
                m_error = failure;
            emit finished();
        });
        watcher->setFuture(QtConcurrent::run(artworkPool(), [path, data, size = m_requestedSize] {
            if (path.isEmpty())
                return decodeArtwork(data, size);
            QFile file{path};
            return file.open(QIODevice::ReadOnly) ? decodeArtwork(file.readAll(), size) : QImage{};
        }));
    }

    QSize m_requestedSize;
    QImage m_image;
    QString m_error;
};

QQuickImageResponse *ItchImageCache::requestImageResponse(const QString &id, const QSize &requestedSize)
{
    QQuickImageResponse *response = new ItchImageFetcher(id, requestedSize);
    return response;
}

#include "Itch.moc"
