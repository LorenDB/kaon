#pragma once

#include <QCryptographicHash>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQueue>
#include <QVariantList>

#include <atomic>
#include <memory>

class QFile;
class QNetworkAccessManager;

class DownloadManager : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool downloading READ downloading NOTIFY downloadingChanged FINAL)
    Q_PROPERTY(QString currentDownloadName READ currentDownloadName NOTIFY currentDownloadNameChanged FINAL)
    // How much of the current download has arrived, from 0 to 1. Negative while the server hasn't said how big it is.
    Q_PROPERTY(qreal progress READ progress NOTIFY progressChanged FINAL)
    // True for fetches nobody asked for, like cover art and release lists. They aren't worth a line in the status strip.
    Q_PROPERTY(bool background READ background NOTIFY currentDownloadNameChanged FINAL)
    // True while the current download has arrived and is being checked or unpacked. It can't be cancelled then.
    Q_PROPERTY(bool unpacking READ unpacking NOTIFY currentDownloadNameChanged FINAL)
    // The downloads people started, the current one first: one map each with id, name, and state ("downloading",
    // "unpacking" or "waiting"). Fetches nobody asked for are left out.
    Q_PROPERTY(QVariantList queue READ queue NOTIFY queueChanged FINAL)

public:
    static DownloadManager *instance();
    static DownloadManager *create(QQmlEngine *, QJSEngine *)
    {
        // The engine would delete a singleton it owns when main() returns, while queued work may still use it
        QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
        return instance();
    }

    // Keeps the whole answer in memory, for small things like cover art and lists. Returns the download's id for cancel().
    // A cancelled download calls failureCallback with QNetworkReply::OperationCanceledError.
    int download(
        const QNetworkRequest &request,
        const QString &prettyName,
        bool notifyOnFailure,
        std::function<void(QByteArray)> successCallback,
        std::function<void(QNetworkReply::NetworkError, QString)> failureCallback,
        std::function<void()> finallyCallback = [] {});

    // For mod releases and other big files, which are written to disk as they arrive instead of held in memory.
    struct FileDownload
    {
        QNetworkRequest request;
        QString prettyName;
        // Where the file goes. It is written beside it under a .part name first, so a file that exists there is a whole
        // download.
        QString file;
        // False to delete the file once process has run, for an archive that is only unpacked
        bool keepFile = true;
        QCryptographicHash::Algorithm algorithm = QCryptographicHash::Sha256;
        // Runs on a worker thread once everything has arrived, with the partial file's path, its size, and its hash in hex.
        // Returns why the download can't be used, in words meant for the user, or empty when it can. Unpacking goes here,
        // so a big archive never freezes the window.
        std::function<QString(const QString &path, qint64 size, const QByteArray &hexHash)> process;
        // On the UI thread, once process said yes and the file has its name
        std::function<void()> success;
        // process said no. The file is gone.
        std::function<void(QString)> rejected;
        // The transfer failed or was cancelled. Kaon already told the user about a failure when it was worth telling.
        std::function<void(QNetworkReply::NetworkError, QString)> failure;
        std::function<void()> finally;
    };
    int downloadFile(FileDownload download);

    // Keeps a copy of what a URL returns in cacheFile, for lists that are read again on every start. The saved ETag is
    // sent along, and a server that answers "not modified" leaves the file as it is. GitHub doesn't count those answers
    // against its hourly limit, but it does count the request. maxAgeSeconds skips the request when this file was
    // confirmed that recently; 0 always asks. changed says whether the file was rewritten. A failure, including
    // GitHub's hourly limit, leaves the file as it is and does not stop Kaon.
    void refreshCached(
        const QNetworkRequest &request,
        const QString &prettyName,
        const QString &cacheFile,
        std::function<void(bool changed)> successCallback,
        std::function<void(QString)> failureCallback = [](const QString &) {},
        int maxAgeSeconds = 0);

    // Stops a download that is waiting or arriving. One being unpacked finishes.
    Q_INVOKABLE void cancel(int id);
    // The same for every download in queue
    Q_INVOKABLE void cancelAll();

    bool downloading() const { return m_downloading; }
    QString currentDownloadName() const { return m_currentDownloadName; }
    qreal progress() const { return m_progress; }
    bool background() const { return m_background; }
    bool unpacking() const { return m_phase == Phase::Processing; }
    QVariantList queue() const;

signals:
    void downloadingChanged();
    void currentDownloadNameChanged();
    void progressChanged();
    void queueChanged();
    // reason is what the server or the network said, for the user
    void downloadFailed(const QString &whatWasBeingDownloaded, const QString &reason);
    // Someone stopped it. Nothing more comes of it.
    void downloadCanceled(const QString &whatWasBeingDownloaded);
    void newDownloadEnqueued();

private:
    explicit DownloadManager(QObject *parent = nullptr);
    ~DownloadManager() = default;

    enum class Phase
    {
        Idle,
        Transfer,
        Processing,
    };

    void downloadNextInQueue();
    void finishCurrent();
    void setProgress(qreal progress);

    struct Download
    {
        int id = 0;
        QNetworkRequest request;
        // Last changes to the request, made when its turn comes. Whatever was queued ahead of it has finished by then.
        std::function<void(QNetworkRequest &)> prepare;
        QString prettyName;
        bool notifyOnFailure;
        std::function<void(QNetworkReply *, QByteArray)> successCallback;
        std::function<void(QNetworkReply::NetworkError, QString)> failureCallback;
        std::function<void()> finallyCallback;
        // Runs when this download's turn comes, before anything is sent. True means the answer was already on disk.
        std::function<bool()> satisfyLocally;
        // Set for downloads that go to a file instead of memory
        std::shared_ptr<FileDownload> file;
    };

    // m_queue is only touched on this object's thread. Cover art asks from Qt's image thread.
    int enqueueDownload(Download download);
    // The current download's file arrived whole. Checks and unpacks it off the UI thread, then finishes.
    void processFile(const Download &download, const QString &partPath, qint64 size, const QByteArray &hash);
    static QString partPathFor(const QString &file);

    QQueue<Download> m_queue;
    QNetworkAccessManager *m_manager{nullptr};
    bool m_downloading{false};
    bool m_draining{false};
    QString m_currentDownloadName;
    bool m_background{false};
    qreal m_progress{-1};
    std::atomic<int> m_nextId{1};

    // The download in progress, for cancel() and the queue
    int m_currentId{0};
    Phase m_phase{Phase::Idle};
    QPointer<QNetworkReply> m_reply;
    bool m_cancelRequested{false};
};
