#pragma once

#include <QQmlEngine>

#include "LanaScreenMod.h"

// Giant-screen VR for Planet of Lana II (FlukeRogi/Lana-II-VR). Same payload install as the first game, aimed at
// Planet of Lana 2.exe. The upstream installer is Steam only. https://github.com/FlukeRogi/Lana-II-VR
class Lana2VR : public LanaScreenMod
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static Lana2VR *instance();
    static Lana2VR *create(QQmlEngine *, QJSEngine *);

    QString displayName() const final { return "Planet of Lana II VR"_L1; }
    QString settingsGroup() const final { return "lanavr2"_L1; }
    QString description() const final { return "Plays Planet of Lana II on a giant 3D screen in VR."_L1; }
    QString homepage() const final { return "https://github.com/FlukeRogi/Lana-II-VR"_L1; }
    QString info() const final;
    const QLoggingCategory &logger() const final;

protected:
    QUrl githubUrl() const final { return {"https://api.github.com/repos/FlukeRogi/Lana-II-VR/releases?per_page=100"_L1}; }
    QString steamAppId() const final { return "2997230"_L1; }
    QString executableName() const final { return "Planet of Lana 2.exe"_L1; }
    QString pluginFolderName() const final { return "LanaVR2"_L1; }
    QString configFileName() const final { return "com.lanavr.planetoflana2.cfg"_L1; }
    QString gameTitle() const final { return "Planet of Lana II"_L1; }
    QString assetPrefix() const final { return "LanaVR2-"_L1; }
    QString hintKey() const final { return "lanavr2FirstLaunch"_L1; }

private:
    explicit Lana2VR(QObject *parent = nullptr);
    ~Lana2VR() = default;
};
