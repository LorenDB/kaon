#include "UpdateChecker.h"

#include <QCoreApplication>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QVersionNumber>

#include "DownloadManager.h"
#include "GitHub.h"

UpdateChecker::UpdateChecker(QObject *parent)
    : QObject{parent}
{
    QSettings settings;
    settings.beginGroup("update"_L1);
    m_enabled = settings.value("enabled"_L1, true).toBool();
    m_ignore = settings.value("ignore"_L1).toString();

    // Defer until after QML loads so a fresh local cache doesn't emit updateAvailable before Dialogs connects.
    if (m_enabled)
        QTimer::singleShot(0, this, [this] { checkUpdates(); });

    connect(GitHub::instance(), &GitHub::tokenChanged, this, [this] { checkUpdates(false); });
    connect(GitHub::instance(), &GitHub::rateLimitLifted, this, [this] { checkUpdates(false); });
}

UpdateChecker *UpdateChecker::instance()
{
    static auto u = new UpdateChecker;
    return u;
}

UpdateChecker *UpdateChecker::create(QQmlEngine *, QJSEngine *)
{
    // The engine would delete a singleton it owns when main() returns, while queued work may still use it
    QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
    return instance();
}

void UpdateChecker::setEnabled(bool state)
{
    m_enabled = state;
    emit enabledChanged(state);

    QSettings settings;
    settings.beginGroup("update"_L1);
    settings.setValue("enabled"_L1, state);
}

void UpdateChecker::setIgnore(const QString &ignore)
{
    m_ignore = ignore;
    emit ignoreChanged(ignore);

    QSettings settings;
    settings.beginGroup("update"_L1);
    settings.setValue("ignore"_L1, ignore);
}

void UpdateChecker::checkUpdates(bool announce)
{
    if (!announce && !m_enabled)
        return;

    const QString cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/kaon_releases.json"_L1;
    QNetworkRequest request{{"https://api.github.com/repos/LorenDB/kaon/releases"_L1}};
    request.setRawHeader("X-GitHub-Api-Version"_ba, "2022-11-28"_ba);

    DownloadManager::instance()->refreshCached(
        request,
        "Kaon release info"_L1,
        cache,
        [this, cache, announce](bool) {
            const auto saved = GitHub::readCachedList(cache);
            if (!saved.isArray())
            {
                if (announce)
                    emit checkFailed();
                return;
            }
            const auto releases = saved.array();
            const auto currentVersion = QVersionNumber::fromString(qApp->applicationVersion());
            QVersionNumber bestVersion;
            QString bestUrl;
            for (const auto &releaseVal : releases)
            {
                const auto release = releaseVal.toObject();
                if (release["draft"_L1].toBool() || release["prerelease"_L1].toBool())
                    continue;
                auto versionStr = release["tag_name"_L1].toString().trimmed();
                if (versionStr.startsWith('v'_L1, Qt::CaseInsensitive))
                    versionStr = versionStr.mid(1);
                const auto version = QVersionNumber::fromString(versionStr);
                if (version.isNull() || version <= currentVersion)
                    continue;
                // Skipping a version only silences the check Kaon makes by itself
                if (!announce && !m_ignore.isEmpty() && version <= QVersionNumber::fromString(m_ignore))
                    continue;
                if (bestVersion.isNull() || version > bestVersion)
                {
                    bestVersion = version;
                    bestUrl = release["html_url"_L1].toString();
                }
            }
            if (!bestVersion.isNull())
            {
                emit updateAvailable(bestVersion.toString(), bestUrl);
                return;
            }
            if (announce)
                emit upToDate();
        },
        [this, announce](const QString &) {
            if (announce)
                emit checkFailed();
        },
        // A check somebody asked for always goes to GitHub. The one at startup reuses a recent answer.
        announce ? 0 : GitHub::releaseListMaxAgeSeconds);
}
