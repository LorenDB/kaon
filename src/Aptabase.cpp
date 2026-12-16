#include "Aptabase.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator64>
#include <QSettings>
#include <QThread>
#include <QTimer>

Aptabase::Aptabase()
    : QObject{nullptr},
      m_net{new QNetworkAccessManager{this}}
{
    m_net->setAutoDeleteReplies(true);
    m_sessionId = QString::number(QDateTime::currentDateTime().currentSecsSinceEpoch()) +
                  QString::number(QRandomGenerator64::global()->generate64());

    QSettings settings;
    settings.beginGroup("Aptabase"_L1);
    m_enabled = settings.value("enabled"_L1, true).toBool();
}

void Aptabase::init(const QString &host, const QString &key)
{
    instance()->m_host = host;
    instance()->m_key = key;
}

Aptabase *Aptabase::instance()
{
    static auto a = new Aptabase;
    return a;
}

Aptabase *Aptabase::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    // The engine would delete a singleton it owns when main() returns, while queued work may still use it
    QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
    return instance();
}

void Aptabase::setEnabled(bool state)
{
    m_enabled = state;
    emit enabledChanged(state);

    QSettings settings;
    settings.beginGroup("Aptabase"_L1);
    settings.setValue("enabled"_L1, m_enabled);
}

void Aptabase::track(const QString &event, const QJsonObject &properties, bool blocking) const
{
    // Library scans call this from a worker. QNetworkAccessManager lives on the UI thread.
    if (QThread::currentThread() != thread())
    {
        QMetaObject::invokeMethod(
            const_cast<Aptabase *>(this),
            [this, event, properties, blocking] { track(event, properties, blocking); },
            blocking ? Qt::BlockingQueuedConnection : Qt::QueuedConnection);
        return;
    }

    if (!m_enabled || m_host.isEmpty() || m_key.isEmpty())
        return;

    QNetworkRequest req{"https://%1/api/v0/events"_L1.arg(m_host)};
    req.setTransferTimeout(blocking ? 2000 : 10000);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json"_L1);
    req.setRawHeader("App-Key"_ba, m_key.toLatin1());

    QJsonObject body;
    body["timestamp"_L1] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    body["sessionId"_L1] = m_sessionId;
    body["eventName"_L1] = event;

    QJsonObject systemProperties;
    systemProperties["locale"_L1] = QLocale::system().name(QLocale::TagSeparator::Dash);
#if defined(Q_OS_LINUX)
    systemProperties["osName"_L1] = "Linux"_L1;
#elif defined(Q_OS_WIN)
    systemProperties["osName"_L1] = "Windows"_L1;
#elif defined(Q_OS_DARWIN)
    systemProperties["osName"_L1] = "macOS"_L1;
#endif
#if defined(_DEBUG) || !defined(NDEBUG)
    systemProperties["isDebug"_L1] = true;
#else
    systemProperties["isDebug"_L1] = false;
#endif
    const auto appVersion = qApp ? qApp->applicationVersion() : QString{};
    systemProperties["appVersion"_L1] = appVersion;
    systemProperties["sdkVersion"_L1] = "aptabase-kaon@%1"_L1.arg(appVersion);

    body["systemProps"_L1] = systemProperties;
    body["props"_L1] = properties;

    auto rep = m_net->post(req, QJsonDocument{QJsonArray{body}}.toJson(QJsonDocument::Compact));

    if (blocking && !rep->isFinished())
    {
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(rep, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        connect(&timeout, &QTimer::timeout, rep, &QNetworkReply::abort);
        timeout.start(2000);
        loop.exec();
    }
}
