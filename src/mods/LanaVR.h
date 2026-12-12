#pragma once

#include <QQmlEngine>

#include "LanaScreenMod.h"

// Giant-screen VR for Planet of Lana (FlukeRogi/LanaVR). Steam app 1608230 and GOG product 1812138501.
// https://github.com/FlukeRogi/LanaVR
class LanaVR : public LanaScreenMod
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static LanaVR *instance();
    static LanaVR *create(QQmlEngine *, QJSEngine *);

    QString displayName() const final { return "Planet of Lana VR"_L1; }
    QString settingsGroup() const final { return "lanavr"_L1; }
    QString description() const final { return "Plays Planet of Lana on a giant 3D screen in VR."_L1; }
    QString homepage() const final { return "https://github.com/FlukeRogi/LanaVR"_L1; }
    QString info() const final;
    const QLoggingCategory &logger() const final;

protected:
    QUrl githubUrl() const final { return {"https://api.github.com/repos/FlukeRogi/LanaVR/releases?per_page=100"_L1}; }
    QString steamAppId() const final { return "1608230"_L1; }
    QString gogProductId() const final { return "1812138501"_L1; }
    QString executableName() const final { return "Planet of Lana.exe"_L1; }
    QString pluginFolderName() const final { return "LanaVR"_L1; }
    QString configFileName() const final { return "com.lanavr.planetoflana.cfg"_L1; }
    QString gameTitle() const final { return "Planet of Lana"_L1; }
    bool tunesBepInExConfig() const final { return true; }
    QString assetPrefix() const final { return "LanaVR-"_L1; }
    QString hintKey() const final { return "lanavrFirstLaunch"_L1; }

private:
    explicit LanaVR(QObject *parent = nullptr);
    ~LanaVR() = default;
};
