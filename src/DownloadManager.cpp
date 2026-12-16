#include "DownloadManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QThread>

#include "Background.h"
#include "GitHub.h"

Q_LOGGING_CATEGORY(DownloadLog, "download")

DownloadManager::DownloadManager(QObject *parent)
    : QObject{parent},
      m_manager{new QNetworkAccessManager{this}}
{
    m_manager->setAutoDeleteReplies(true);
    // Downloads run one after another. One that stalls must not hold up everything queued behind it.
    m_manager->setTransferTimeout(30000);

    connect(this, &DownloadManager::newDownloadEnqueued, this, [this] {
        if (!m_downloading && !m_draining)
            downloadNextInQueue();
    });
}

DownloadManager *DownloadManager::instance()
{
    static auto dm = new DownloadManager;
    return dm;
}

int DownloadManager::download(const QNetworkRequest &request,
                              const QString &prettyName,
                              bool notifyOnFailure,
                              std::function<void(QByteArray)> successCallback,
                              std::function<void(QNetworkReply::NetworkError, QString)> failureCallback,
                              std::function<void()> finallyCallback)
{
    return enqueueDownload({0,
                            request,
                            {},
                            prettyName,
                            notifyOnFailure,
                            [successCallback](QNetworkReply *, const QByteArray &data) { successCallback(data); },
                            failureCallback,
                            finallyCallback,
                            {},
                            {}});
}

int DownloadManager::downloadFile(FileDownload download)
{
    Download queued;
    queued.request = download.request;
    queued.prettyName = download.prettyName;
    queued.notifyOnFailure = true;
    queued.failureCallback = download.failure;
    queued.finallyCallback = download.finally;
    queued.file = std::make_shared<FileDownload>(std::move(download));
    return enqueueDownload(std::move(queued));
}

void DownloadManager::refreshCached(const QNetworkRequest &request,
                                    const QString &prettyName,
                                    const QString &cacheFile,
                                    std::function<void(bool)> successCallback,
                                    std::function<void(QString)> failureCallback,
                                    int maxAgeSeconds)
{
    const auto etagFile = cacheFile + ".etag"_L1;

    enqueueDownload({0,
                     request,
                     // Two mods that share a list share its file. The second to ask then gets "not modified".
                     [=](QNetworkRequest &conditional) {
                         // An ETag says nothing once the file it describes is gone
                         if (QFile saved{etagFile}; QFileInfo::exists(cacheFile) && saved.open(QIODevice::ReadOnly))
                         {
                             if (const auto etag = saved.readAll().trimmed(); !etag.isEmpty())
                                 conditional.setRawHeader("If-None-Match"_ba, etag);
                         }
                     },
                     prettyName,
                     false,
                     [=](QNetworkReply *reply, const QByteArray &data) {
                         if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 304)
                         {
                             GitHub::noteCacheChecked(cacheFile);
                             qCDebug(DownloadLog).noquote() << prettyName << "has not changed";
                             successCallback(false);
                             return;
                         }
                         // A login page from a hotel network is not a list, and must not replace one. GitHub's
                         // rate-limit answer is JSON too, and object-shaped, so only an array may overwrite the file.
                         QJsonParseError parsed;
                         const auto doc = QJsonDocument::fromJson(data, &parsed);
                         if (parsed.error != QJsonParseError::NoError || !doc.isArray())
                         {
                             const auto message = doc.object().value("message"_L1).toString();
                             if (!message.isEmpty())
                                 failureCallback(message);
                             else if (parsed.error != QJsonParseError::NoError)
                                 failureCallback("The answer was not JSON: %1"_L1.arg(parsed.errorString()));
                             else
                                 failureCallback("The answer was not a list"_L1);
                             return;
                         }

                         QSaveFile cache{cacheFile};
                         if (!cache.open(QIODevice::WriteOnly) || cache.write(data) != data.size() || !cache.commit())
                         {
                             failureCallback("Could not write %1: %2"_L1.arg(cacheFile, cache.errorString()));
                             return;
                         }
                         const auto etag = reply->rawHeader("ETag"_ba);
                         if (QFile saved{etagFile}; !etag.isEmpty() && saved.open(QIODevice::WriteOnly))
                             saved.write(etag);
                         else
                             QFile::remove(etagFile);
                         GitHub::noteCacheChecked(cacheFile);
                         successCallback(true);
                     },
                     [failureCallback](QNetworkReply::NetworkError, const QString &message) { failureCallback(message); },
                     [] {},
                     // The check happens when this download's turn comes, so a list another mod just confirmed is reused
                     // instead of asked for again.
                     [=] {
                         if (!GitHub::cacheIsFresh(cacheFile, maxAgeSeconds))
                             return false;
                         qCDebug(DownloadLog).noquote() << prettyName << "was checked recently; using the saved copy";
                         successCallback(false);
                         return true;
                     },
                     {}});
}

int DownloadManager::enqueueDownload(Download download)
{
    download.id = m_nextId++;
    const auto id = download.id;
    const auto run = [this, download]() {
        m_queue.enqueue(download);
        if (download.notifyOnFailure)
            emit queueChanged();
        emit newDownloadEnqueued();
    };
    if (QThread::currentThread() == thread())
        run();
    else
        QMetaObject::invokeMethod(this, run, Qt::QueuedConnection);
    return id;
}

QVariantList DownloadManager::queue() const
{
    QVariantList list;
    if (m_phase != Phase::Idle && !m_background)
        list << QVariantMap{{"id"_L1, m_currentId},
                            {"name"_L1, m_currentDownloadName},
                            {"state"_L1, m_phase == Phase::Processing ? "unpacking"_L1 : "downloading"_L1}};
    for (const auto &download : m_queue)
        if (download.notifyOnFailure)
            list << QVariantMap{{"id"_L1, download.id}, {"name"_L1, download.prettyName}, {"state"_L1, "waiting"_L1}};
    return list;
}

void DownloadManager::cancel(int id)
{
    for (auto it = m_queue.begin(); it != m_queue.end(); ++it)
    {
        if (it->id != id)
            continue;
        const auto download = *it;
        m_queue.erase(it);
        qCInfo(DownloadLog).noquote() << "Cancelled" << download.prettyName << "before it started";
        emit queueChanged();
        emit downloadCanceled(download.prettyName);
        if (download.failureCallback)
            download.failureCallback(QNetworkReply::OperationCanceledError, "Cancelled"_L1);
        if (download.finallyCallback)
            download.finallyCallback();
        return;
    }

    // What has arrived is thrown away. Unpacking can't be stopped halfway without leaving a mess, so it finishes.
    if (id == m_currentId && m_phase == Phase::Transfer && m_reply)
    {
        m_cancelRequested = true;
        m_reply->abort();
    }
}

void DownloadManager::cancelAll()
{
    // The waiting ones first, so stopping the current one doesn't start the next
    QList<int> waiting;
    for (const auto &download : std::as_const(m_queue))
        if (download.notifyOnFailure)
            waiting << download.id;
    for (const auto id : std::as_const(waiting))
        cancel(id);
    if (!m_background)
        cancel(m_currentId);
}

QString DownloadManager::partPathFor(const QString &file)
{
    // The extension stays last, so whatever unpacks the file still knows what it is
    const QFileInfo info{file};
    const auto suffix = info.suffix();
    return suffix.isEmpty() ? file + ".part"_L1 : info.absolutePath() + '/' + info.completeBaseName() + ".part."_L1 + suffix;
}

void DownloadManager::processFile(const Download &download, const QString &partPath, qint64 size, const QByteArray &hash)
{
    m_phase = Phase::Processing;
    setProgress(-1);
    emit currentDownloadNameChanged();
    emit queueChanged();

    const auto file = download.file;
    runInBackground(
        this,
        [file, partPath, size, hash]() -> QString {
            auto error = file->process ? file->process(partPath, size, hash) : QString{};
            if (!error.isEmpty() || !file->keepFile)
            {
                QFile::remove(partPath);
                return error;
            }
            QFile::remove(file->file);
            if (!QFile::rename(partPath, file->file))
            {
                QFile::remove(partPath);
                return "Kaon couldn't save the download to %1."_L1.arg(file->file);
            }
            return {};
        },
        [this, download](const QString &error) {
            if (error.isEmpty())
            {
                if (download.file->success)
                    download.file->success();
            }
            else
            {
                qCWarning(DownloadLog).noquote() << download.prettyName << "can't be used:" << error;
                if (download.file->rejected)
                    download.file->rejected(error);
            }
            if (download.finallyCallback)
                download.finallyCallback();
            finishCurrent();
        });
}

void DownloadManager::setProgress(qreal progress)
{
    if (qFuzzyCompare(progress + 2, m_progress + 2))
        return;
    m_progress = progress;
    emit progressChanged();
}

void DownloadManager::finishCurrent()
{
    m_phase = Phase::Idle;
    m_reply.clear();
    m_cancelRequested = false;
    const bool wasForeground = !m_background;
    if (!m_queue.empty())
    {
        downloadNextInQueue();
        if (wasForeground)
            emit queueChanged();
        return;
    }

    m_currentId = 0;
    m_downloading = false;
    emit downloadingChanged();
    m_currentDownloadName = {};
    m_background = false;
    emit currentDownloadNameChanged();
    setProgress(-1);
    if (wasForeground)
        emit queueChanged();
}

void DownloadManager::downloadNextInQueue()
{
    if (m_draining)
        return;
    m_draining = true;

    while (!m_queue.empty())
    {
        const auto download = m_queue.dequeue();
        if (download.satisfyLocally && download.satisfyLocally())
        {
            if (download.finallyCallback)
                download.finallyCallback();
            continue;
        }

        if (!m_downloading)
        {
            m_downloading = true;
            emit downloadingChanged();
        }

        m_currentDownloadName = download.prettyName;
        // The downloads people start are the ones that report a failure to them
        m_background = !download.notifyOnFailure;
        emit currentDownloadNameChanged();
        setProgress(-1);

        auto request = download.request;
        if (download.prepare)
            download.prepare(request);
        GitHub::instance()->prepare(request);

        // A known limit or a rejected token. Asking again would get the same answer and can extend the block.
        if (const auto reason = GitHub::instance()->deferReason(request.url()); !reason.isEmpty())
        {
            qCInfo(DownloadLog).noquote() << "Skipping" << download.prettyName << ":" << reason;
            if (download.notifyOnFailure)
                emit downloadFailed(download.prettyName, reason);
            if (download.failureCallback)
                download.failureCallback(QNetworkReply::ContentAccessDenied, reason);
            if (download.finallyCallback)
                download.finallyCallback();
            continue;
        }

        // A file download needs somewhere to go before anything is asked for
        std::shared_ptr<QFile> part;
        if (download.file)
        {
            const auto partPath = partPathFor(download.file->file);
            QDir{}.mkpath(QFileInfo{partPath}.absolutePath());
            part = std::make_shared<QFile>(partPath);
            if (!part->open(QIODevice::WriteOnly | QIODevice::Truncate))
            {
                const auto why =
                    "Kaon couldn't save %1 to %2: %3"_L1.arg(download.prettyName, partPath, part->errorString());
                qCWarning(DownloadLog).noquote() << why;
                if (download.file->rejected)
                    download.file->rejected(why);
                if (download.finallyCallback)
                    download.finallyCallback();
                continue;
            }
        }

        m_draining = false;
        m_currentId = download.id;
        m_phase = Phase::Transfer;
        m_cancelRequested = false;
        if (download.notifyOnFailure)
            emit queueChanged();

        auto reply = m_manager->get(request);
        m_reply = reply;
        connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
            // Whole percents are all the status line shows
            setProgress(total > 0 ? qRound(100.0 * received / total) / 100.0 : -1);
        });

        // Streamed to disk as it arrives, and hashed on the way, so a big release never sits in memory
        auto hash = download.file ? std::make_shared<QCryptographicHash>(download.file->algorithm) : nullptr;
        auto size = std::make_shared<qint64>(0);
        auto writeError = std::make_shared<QString>();
        // An error page is kept for GitHub to read, never written to the file
        auto errorBody = std::make_shared<QByteArray>();
        const auto take = [reply, part, hash, size, writeError, errorBody] {
            const auto chunk = reply->readAll();
            if (chunk.isEmpty() || !writeError->isEmpty())
                return;
            if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() >= 400)
            {
                if (errorBody->size() < 65536)
                    errorBody->append(chunk);
                return;
            }
            if (part->write(chunk) != chunk.size())
            {
                *writeError = part->errorString();
                reply->abort();
                return;
            }
            hash->addData(chunk);
            *size += chunk.size();
        };
        if (part)
            connect(reply, &QNetworkReply::readyRead, this, take);

        connect(reply, &QNetworkReply::finished, this, [=, this] {
            const bool cancelled = std::exchange(m_cancelRequested, false);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (part)
            {
                if (!cancelled)
                    take();
                part->close();
            }

            if (cancelled)
            {
                qCInfo(DownloadLog).noquote() << "Cancelled" << download.prettyName;
                if (part)
                    QFile::remove(part->fileName());
                emit downloadCanceled(download.prettyName);
                if (download.failureCallback)
                    download.failureCallback(QNetworkReply::OperationCanceledError, "Cancelled"_L1);
                if (download.finallyCallback)
                    download.finallyCallback();
                finishCurrent();
                return;
            }
            if (!writeError->isEmpty())
            {
                QFile::remove(part->fileName());
                if (download.file->rejected)
                    download.file->rejected(
                        "Kaon couldn't save %1 to %2: %3"_L1.arg(download.prettyName, part->fileName(), *writeError));
                if (download.finallyCallback)
                    download.finallyCallback();
                finishCurrent();
                return;
            }

            // 304 has no body. Qt sometimes reports that as a transport error, which would discard a list that is still
            // current and ask for it again on the next launch.
            const bool notModified = status == 304;
            // Some answers carry an error document with a transport error left unset. That document must not be saved
            // over a release list, and it must not end the process.
            if (!notModified && (reply->error() != QNetworkReply::NoError || status >= 400))
            {
                if (part)
                    QFile::remove(part->fileName());
                const auto body = part ? *errorBody : reply->readAll();
                auto error = reply->error() != QNetworkReply::NoError ? reply->error() : QNetworkReply::ContentAccessDenied;
                auto message = GitHub::instance()->observe(reply, body);
                // Every cancel the user asks for goes through cancel(). An abort without one is the transfer timeout,
                // and callers stay quiet about OperationCanceledError, so it must not look like a cancel.
                if (error == QNetworkReply::OperationCanceledError)
                {
                    error = QNetworkReply::TimeoutError;
                    if (message.isEmpty())
                        message = "Nothing arrived for %1 seconds, so Kaon stopped the download"_L1.arg(
                            QString::number(m_manager->transferTimeout() / 1000));
                }
                if (message.isEmpty())
                {
                    message = reply->error() != QNetworkReply::NoError ?
                                  reply->errorString() :
                                  "The server answered HTTP %1"_L1.arg(QString::number(status));
                }
                qCDebug(DownloadLog) << "Download error:" << message;
                if (download.notifyOnFailure)
                    emit downloadFailed(download.prettyName, message);
                if (download.failureCallback)
                    download.failureCallback(error, message);
            }
            else if (part)
            {
                GitHub::instance()->observe(reply, {});
                processFile(download, part->fileName(), *size, hash->result().toHex());
                return;
            }
            else
            {
                GitHub::instance()->observe(reply, {});
                const auto data = notModified ? QByteArray{} : reply->readAll();
                if (download.successCallback)
                    download.successCallback(reply, data);
            }
            if (download.finallyCallback)
                download.finallyCallback();
            finishCurrent();
        });
        return;
    }

    m_draining = false;
    if (m_downloading)
        finishCurrent();
}
