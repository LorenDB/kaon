#include "LanaVR.h"

#include <QLoggingCategory>

Q_LOGGING_CATEGORY(LanaVRLog, "lanavr")

LanaVR *LanaVR::instance()
{
    static auto mod = new LanaVR;
    return mod;
}

LanaVR *LanaVR::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QString LanaVR::info() const
{
    return "OpenXR through SteamVR or Virtual Desktop, so start one of those before the game. Kaon tells Proton to "
           "load the bundled BepInEx. Recenter with both thumbsticks or F8, and open VR settings from the game's "
           "Settings menu. With no headset connected, the game still plays on the monitor. If a controller does "
           "nothing, click the game window once."_L1;
}

const QLoggingCategory &LanaVR::logger() const
{
    return LanaVRLog();
}

LanaVR::LanaVR(QObject *parent)
    : LanaScreenMod{parent}
{}
