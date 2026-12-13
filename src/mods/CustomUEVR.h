#pragma once

#include <QDateTime>
#include <QHash>
#include <QQmlEngine>

#include "Mod.h"

class QFileSystemWatcher;
class QTimer;

// User-installed UEVR builds and community forks. Each build lives in its own folder under
// <AppDataLocation>/uevr-custom/, either installed through Kaon's picker or dropped in directly.
class CustomUEVR : public Mod
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QString customFolder READ basePath CONSTANT FINAL)

public:
    static CustomUEVR *instance();
    static CustomUEVR *create(QQmlEngine *, QJSEngine *);

    Mod::Type type() const override { return Mod::Type::Launchable; }
    QString displayName() const final { return "Custom UEVR"_L1; }
    QString settingsGroup() const final { return "uevr-custom"_L1; }
    QString description() const final { return "User-installed UEVR builds and forks."_L1; }
    QString info() const final;
    const QLoggingCategory &logger() const final;

    bool hasRepairOption() const override { return false; }
    bool userManaged() const override { return true; }
    bool conflictsWithBundledVrPlugins() const override { return true; }
    bool supportsPlugins() const override { return true; }
    bool supportsProfiles() const override { return true; }

    Game::Engines compatibleEngines() const override { return Game::Engine::Unreal; }
    QList<Mod *> dependencies() const override;
    bool isInstalledForGame(const Game *game) const override;
    // config.txt in the game's profile folder, once UEVR or a profile has written one
    QString configFileForGame(const Game *game) const final;
    QString releaseTitle(const ModRelease *release) const override;

    QString basePath() const;
    void refreshReleases() override;

    // Converts a file:// URL from a QML FileDialog into a local filesystem path.
    Q_INVOKABLE QString urlToLocalPath(const QUrl &url) const;
    // Suggests a default display name for a picked executable (typically its containing folder name).
    Q_INVOKABLE QString suggestedName(const QString &executablePath) const;
    // Copies the executable's containing folder into Kaon's custom UEVR folder under the chosen name.
    // Returns an error in words meant for the user, or empty on success.
    Q_INVOKABLE QString installCustomBuild(const QString &name, const QString &executablePath);
    Q_INVOKABLE void openCustomFolder();

public slots:
    void downloadRelease(ModRelease *release) override;
    void deleteRelease(ModRelease *release) override;

    // Same native plugins as UEVR: custom forks load DLLs from the same per-game and shared folders.
    QStringList installedPlugins(Game *game) override;
    QString installPlugin(Game *game, const QUrl &source) override;
    QString removePlugin(Game *game, const QString &fileName) override;
    QString pluginHoldReason(Game *game) override;

    // Same settings profiles as UEVR: custom forks read the per-game folders importProfile() writes.
    QString profileName(Game *game) override;
    bool profileHasDll(const QUrl &source) override;
    QString importProfile(Game *game, const QUrl &source) override;
    QString removeProfile(Game *game) override;
    QString profileHoldReason(Game *game) override;

protected:
    void launchModImpl(Game *game) override;
    void autoLaunchImpl(Game *game) override;

private:
    struct BuildEntry
    {
        int id = 0;
        QString name;
        QString dirName;
        QString executableRelPath;
        QDateTime timestamp;

        bool operator==(const BuildEntry &other) const = default;
    };

    explicit CustomUEVR(QObject *parent = nullptr);
    ~CustomUEVR() = default;

    QList<ModRelease *> releases() const override { return m_releases; }

    QString injectorPath(const ModRelease *release) const;
    void scanInstalledBuilds(int selectId = 0);
    void watchCustomFolder();

    QList<ModRelease *> m_releases;
    QHash<int, BuildEntry> m_entries;
    QFileSystemWatcher *m_watcher = nullptr;
    QTimer *m_rescanTimer = nullptr;
    bool m_modifying = false;
};
