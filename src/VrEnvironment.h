#pragma once

#include <QString>
#include <QStringList>

// What VR runtime a Windows game started by Kaon could talk to, read from the
// host's OpenVR/OpenXR configuration rather than from inside any Wine prefix.
//
// OpenVR games (UEVR's OpenVR mode, UUVR, Portal VR) find their runtime through
// ~/.config/openvr/openvrpaths.vrpath, or through VR_OVERRIDE (xrizer,
// OpenComposite). OpenXR games (UEVR's OpenXR mode) use XR_RUNTIME_JSON when it
// is set, otherwise ~/.config/openxr/1/active_runtime.json, which SteamVR keeps
// pointed at its own vrclient when it is the active runtime (Monado, WiVRn and
// ALVR register there the same way).
//
// A hand-added game is started by Kaon with plain `wine exe`
// (CustomGames::launch via Wine::runInWine), never with Steam's `proton run`
// wrapper, so Proton's VR bridge (vrclient/wineopenxr plus the volatile
// HKCU\Software\Wine\VR key) is missing even when a runtime is installed.
// That is what GameStatus warns about; these helpers only answer the two
// questions the warning needs: is any runtime registered, and does this game
// launch the way that can reach one.
namespace VrEnvironment
{
    struct Status
    {
        bool hasOpenVr = false;
        bool hasOpenXr = false;
        // "SteamVR", "Monado", ... when the active OpenXR manifest names one
        QString activeRuntimeName;
        // OpenVR runtime directory that won: VR_OVERRIDE when it points at a
        // real directory, otherwise the first existing entry in
        // openvrpaths.vrpath. Empty when hasOpenVr is false.
        QString openVrRuntimePath;
        bool openVrFromOverride = false;
        // True when XR_RUNTIME_JSON selected the OpenXR runtime.
        bool openXrFromOverride = false;
        bool hasAny() const { return hasOpenVr || hasOpenXr; }
        // "OpenVR SteamVR (/path), OpenXR Monado" for the startup log.
        QString summary() const;
    };

    // Reads the host configuration. Cheap (two small JSON files) and cached for
    // a couple of seconds, since GameStatus asks once per game on every refresh.
    Status detect();
    // Drops the cached result so the next detect() re-reads host configuration immediately.
    void invalidate();

    // Proton keeps its Wine at <tool>/files/bin/wine, <tool>/files/bin-arm64/wine
    // or <tool>/dist/bin/wine (same spelling as GameStatus' compatToolName).
    // Anything else is system Wine or an unknown build.
    bool isProtonWineBinary(const QString &wineBinary);

    // True for a Proton compatdata prefix (<compatdata>/<id>/pfx with the
    // config_info/version siblings Proton maintains), false for a plain Wine
    // prefix such as ~/.wine.
    bool looksLikeProtonPrefix(const QString &prefix);

    // watchedFiles() lists what detect() reads (plus parent directories that may
    // not exist yet), so GameStatus can re-evaluate when a runtime is installed.
    QStringList watchedFiles();

    namespace Test
    {
        // The same checks against explicit contents/paths, for unit tests.
        bool hasOpenVrRuntime(const QString &vrpathJson, const QString &vrOverride);
        // The directory hasOpenVrRuntime accepted, or empty when it would return false.
        QString openVrRuntimeDirectory(const QString &vrpathJson, const QString &vrOverride);
        // activeRuntimePath is the manifest file the JSON was read from. A relative
        // library_path is resolved against that file, following symlinks.
        bool hasOpenXrRuntime(const QString &activeRuntimeJson,
                              const QString &xrRuntimeJson,
                              const QString &activeRuntimePath = {});
        QString openXrRuntimeName(const QString &activeRuntimeJson);
    } // namespace Test
} // namespace VrEnvironment
