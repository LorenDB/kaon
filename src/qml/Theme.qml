pragma Singleton

import QtCore
import QtQuick

// Kaon is drawn as the headset: a plastic shell around a black glass visor, cut with the nose notch from the app icon.
// The shell follows the desktop's color scheme unless Settings overrides it. The visor is black either way, because
// game art reads best on it. Color is reserved for status lights, and a switch that's on uses the ready light.
QtObject {
    id: theme

    // "system", "light" or "dark"
    property alias appearance: appearanceSettings.shell
    readonly property FontLoader bold: FontLoader {
        source: "fonts/Nunito-Bold.ttf"
    }
    readonly property int bottomStrap: 60
    readonly property int button: 58
    readonly property bool dark: appearance === "dark" || (appearance === "system" && systemDark)
    // Shared motion language. Short, InOut/OutCubic — clarifies state, doesn't bounce.
    readonly property int durationFast: 160
    readonly property int durationMed: 240
    readonly property int durationParallax: 400
    readonly property int durationPress: 90
    readonly property int durationSlow: 360
    readonly property int durationTheater: 880
    readonly property int easeIn: Easing.InCubic
    readonly property int easeInOut: Easing.InOutCubic
    readonly property int easeOut: Easing.OutCubic
    readonly property FontLoader extraBold: FontLoader {
        source: "fonts/Nunito-ExtraBold.ttf"
    }
    // Bundled Nunito. Its ellipsis (U+2026) is on the baseline, so Text.ElideRight sits on the line.
    readonly property string font: regular.name
    readonly property color glass: "#050608"
    readonly property color glassEdgeShadow: "#a6000000"
    readonly property color glassFaint: "#666d7a"
    readonly property color glassHairline: "#14ffffff"
    readonly property color glassHover: "#16191f"
    readonly property color glassLine: "#2c3039"
    readonly property color glassMuted: "#9aa1ae"
    readonly property color glassPanel: "#121419"
    readonly property color glassRaised: "#1d2027"
    readonly property color glassRimTop: "#22ffffff"
    readonly property color glassText: "#f3f5f8"
    readonly property color ink: dark ? "#e8eaee" : "#15171b"
    readonly property color inkMuted: dark ? "#9aa1ac" : "#555c67"
    readonly property color ledAmber: "#ffb224"
    readonly property color ledBlue: "#5aa9ff"
    readonly property color ledGreen: "#32d77f"
    readonly property color ledOff: "#525866"
    readonly property color ledRed: "#ff5a52"
    readonly property FontLoader medium: FontLoader {
        source: "fonts/Nunito-Medium.ttf"
    }
    // How much of the visor the nose cut eats. Main animates this toward 0 when the notch button is hidden.
    property real notchClearance: notchHeight
    readonly property int notchHalfWidth: 58
    readonly property int notchHeight: 36
    readonly property int pad: 20
    readonly property SystemPalette palette: SystemPalette {
    }
    readonly property int radius: 22
    readonly property FontLoader regular: FontLoader {
        source: "fonts/Nunito-Regular.ttf"
    }
    // Qt.ColorScheme: 0 unknown, 1 light, 2 dark. Fall back to the palette when the platform doesn't say.
    readonly property int scheme: Application.styleHints.colorScheme
    readonly property Settings settings: Settings {
        id: appearanceSettings

        property string shell: "system"

        category: "appearance"
    }
    readonly property color shell: dark ? "#25272c" : "#e1e4e8"
    readonly property color shellBottom: dark ? "#1e2025" : "#d5dae1"
    readonly property color shellDeep: dark ? "#30333a" : "#d2d6dc"
    readonly property color shellHighlight: dark ? "#1affffff" : "#99ffffff"
    readonly property color shellLine: dark ? "#40444c" : "#bcc2cb"
    readonly property color shellShadow: dark ? "#66000000" : "#22000000"
    readonly property color shellTop: dark ? "#2d3038" : "#ebedf1"
    readonly property int side: 8
    readonly property bool systemDark: scheme === 2 || (scheme === 0 && palette.window.hslLightness < 0.5)
    readonly property int topStrap: 54
    readonly property color visorRimBottom: dark ? "#2bffffff" : "#b8ffffff"
    readonly property color visorRimMid: dark ? "#0cffffff" : "#22000000"
    readonly property color visorRimTop: dark ? "#b0000000" : "#4d000000"
    readonly property color visorSheen: "#0ab8ffd8"

    function escapeHtml(text) {
        return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
    }

    function led(group) {
        return group === "ready" ? ledGreen : group === "setup" ? ledAmber : group === "native" ? ledBlue : ledOff;
    }

    // Mod info strings use Markdown links. Text only honours linkColor for StyledText, so convert them.
    function linkify(text) {
        return escapeHtml(text).replace(/\[([^\]]+)\]\(([^)]+)\)/g, '<a href="$2">$1</a>');
    }

    function stepLed(state) {
        return state === "ok" || state === "busy" ? ledGreen : state === "warn" || state === "todo" ? ledAmber : state
                                                                                                      === "block" ? ledRed :
                                                                                                                    ledOff;
    }
}
