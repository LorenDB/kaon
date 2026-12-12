#include "Lana2VR.h"

#include <QLoggingCategory>

Q_LOGGING_CATEGORY(Lana2VRLog, "lanavr2")

Lana2VR *Lana2VR::instance()
{
    static auto mod = new Lana2VR;
    return mod;
}

Lana2VR *Lana2VR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QString Lana2VR::info() const
{
    return "An early build, made for the Steam version. OpenXR through SteamVR or Virtual Desktop, so start one of "
           "those before the game. Kaon tells Proton to load the bundled BepInEx. Recenter with both thumbsticks or "
           "F8, and open VR settings from the game's Settings menu. With no headset connected, the game still plays "
           "on the monitor. If a controller does nothing, click the game window once."_L1;
}

const QLoggingCategory &Lana2VR::logger() const
{
    return Lana2VRLog();
}

Lana2VR::Lana2VR(QObject *parent)
    : LanaScreenMod{parent}
{}
