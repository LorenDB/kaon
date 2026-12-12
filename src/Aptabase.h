#pragma once

#include <QJsonObject>
#include <QObject>
#include <QQmlEngine>

class QNetworkAccessManager;

class Aptabase : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged FINAL)

public:
    static void init(const QString &host, const QString &key);
    static Aptabase *instance();
    static Aptabase *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    bool enabled() const { return m_enabled; }

    void setEnabled(bool state);

    void track(const QString &event, const QJsonObject &properties = {}, bool blocking = false) const;

signals:
    void enabledChanged(bool state);

private:
    explicit Aptabase();
    ~Aptabase() = default;

    QString m_host;
    QString m_key;
    QString m_sessionId;
    bool m_enabled{true};
    QNetworkAccessManager *m_net{nullptr};
};
