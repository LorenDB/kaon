#pragma once

#include <QQmlEngine>

#include "Mod.h"

// Motion-controller VR for Avowed. letmein-vr's releases ship two files that belong together: a custom UEVR build
// (UEVR.zip; stock UEVR does not include the fixes Avowed's current patch needs) and the profile
// (Avowed-Win64-Shipping.zip). This mod is only offered for Avowed. Other Unreal games keep using stock UEVR.
//
// https://github.com/letmein-vr/AVOWED_UEVR
class AvowedUEVR : public Mod
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static AvowedUEVR *instance();
    static AvowedUEVR *create(QQmlEngine *, QJSEngine *);

    Mod::Type type() const override { return Mod::Type::Launchable; }
    QString displayName() const final { return "Avowed VR"_L1; }
    QString settingsGroup() const final { return "avowed-uevr"_L1; }
    QString description() const final { return "Motion-controller VR conversion for Avowed."_L1; }
    QString homepage() const final { return "https://github.com/letmein-vr/AVOWED_UEVR"_L1; }
    QString info() const final;
    const QLoggingCategory &logger() const final;

    bool hasRepairOption() const override { return false; }
    bool conflictsWithBundledVrPlugins() const override { return true; }
    bool supportsPlugins() const override { return true; }
    bool supportsProfiles() const override { return true; }
    bool gameSpecific() const override { return true; }

    Game::Engines compatibleEngines() const override { return Game::Engine::Unreal; }
    QList<Mod *> dependencies() const override;
    bool isInstalledForGame(const Game *game) const override;
    // config.txt in the game's profile folder, once UEVR or a profile has written one
    QString configFileForGame(const Game *game) const final;
    bool targetsGame(const Game *game) const override;
    QMap<int, Game::LaunchOption> acceptableInstallCandidates(const Game *game) const override;

    QVariantList softHints(const Game *game) const override;
    bool runHintAction(Game *game, const QString &action) override;

    void refreshReleases() override;

    // The profile zip from the current release is on disk.
    bool hasBundledProfile() const override;
    void installBundledProfile(Game *game) override;

public slots:
    void downloadRelease(ModRelease *release) override;
    void deleteRelease(ModRelease *release) override;

    QStringList installedPlugins(Game *game) override;
    QString installPlugin(Game *game, const QUrl &source) override;
    QString removePlugin(Game *game, const QString &fileName) override;
    QString pluginHoldReason(Game *game) override;

    QString profileName(Game *game) override;
    void importProfile(Game *game, const QUrl &source, bool trustDlls) override;
    QString removeProfile(Game *game) override;
    QString profileHoldReason(Game *game) override;

protected:
    void launchModImpl(Game *game) override;
    void autoLaunchImpl(Game *game) override;

private:
    explicit AvowedUEVR(QObject *parent = nullptr);
    ~AvowedUEVR() = default;

    QString basePath() const;
    QString releaseDir(qint64 releaseId) const;
    QString injectorPath(qint64 releaseId) const;
    QString profileZipPath(qint64 releaseId) const;
    // Both files of the release are there
    bool isComplete(qint64 releaseId) const;
    QString cachedReleasesPath() const;

    // Release id recorded when Kaon last installed the bundled profile, or 0 when it wasn't.
    int bundledProfileRelease(const Game *game) const;
    bool hasAvowedScripts(const Game *game) const;
    // installBundledProfile(). announce=false only logs how it went, for an install nobody asked for.
    void installBundled(Game *game, bool announce);
    // Copies the bundled profile into Avowed installs that have a prefix and no profile yet.
    void installProfileWhereMissing();

    QList<ModRelease *> releases() const override { return m_releases; }

    void fetchReleases(int maxAgeSeconds);
    void parseReleaseInfoJson();

    QList<ModRelease *> m_releases;
};
