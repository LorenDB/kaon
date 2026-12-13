import QtQuick

import dev.lorendb.kaon
import QtQuick.Shapes

// The plastic shell, drawn on top of everything with a visor-shaped hole in it. Whatever scrolls inside the visor
// is hidden behind the shell, so the rounded corners and the nose notch need no masking.
Shape {
    id: frame

    property color bottomColor: Theme.shellBottom
    property color color: Theme.shell
    readonly property real cx: visorX + visorW / 2
    readonly property real nh: Theme.notchClearance
    readonly property real nw: nh > 0 ? Theme.notchHalfWidth : 0
    readonly property real r: Theme.radius
    property color rimBottom: Theme.visorRimBottom
    property color rimMid: Theme.visorRimMid
    property color rimTop: Theme.visorRimTop
    property color topColor: Theme.shellTop
    property real visorH: height - Theme.topStrap - Theme.bottomStrap
    property real visorW: width - 2 * Theme.side
    property real visorX: Theme.side
    property real visorY: Theme.topStrap
    readonly property real x0: visorX
    readonly property real x1: visorX + visorW
    readonly property real y0: visorY
    readonly property real y1: visorY + visorH

    function visorPath(outset) {
        const x0 = frame.x0 - outset;
        const x1 = frame.x1 + outset;
        const y0 = frame.y0 - outset;
        const y1 = frame.y1 + outset;
        const r = frame.r + outset;
        const nh = frame.nh;
        const nw = frame.nw;
        // Pulling the notch shoulders slightly inward on the outset path keeps the bevel thickness even along the slope.
        const pinch = outset * 0.55 * Math.min(1, nh / 10);
        // Flat bottom when the notch button is hidden (no SteamVR on library/settings/mods).
        // Otherwise the notch follows the curve of the nose cut-out in kaon.svg.
        const bottom = nh > 0 ? `H ${frame.cx + nw} C ${frame.cx + nw * 0.42 - pinch} ${y1} ${frame.cx + nw * 0.62 - pinch} 
${y1 - nh} ${frame.cx} ${y1 - nh} ` + `C ${frame.cx - nw * 0.62 + pinch} ${y1 - nh} ${frame.cx - nw * 0.42 + pinch} ${y1} 
${frame.cx - nw} ${y1} H ${x0 + r}` : `H ${x0 + r}`;
        return `M ${x0 + r} ${y0} H ${x1 - r} A ${r} ${r} 0 0 1 ${x1} ${y0 + r} V ${y1 - r} ` + `A ${r} ${r} 0 0 1 ${x1 - r} 
${y1} ${bottom} ` + `A ${r} ${r} 0 0 1 ${x0} ${y1 - r} V ${y0 + r} A ${r} ${r} 0 0 1 ${x0 + r} ${y0} Z`;
    }

    preferredRendererType: Shape.CurveRenderer

    Behavior on bottomColor {
        ColorAnimation {
            duration: Theme.durationMed
        }
    }
    Behavior on color {
        ColorAnimation {
            duration: Theme.durationMed
        }
    }
    Behavior on rimBottom {
        ColorAnimation {
            duration: Theme.durationMed
        }
    }
    Behavior on rimMid {
        ColorAnimation {
            duration: Theme.durationMed
        }
    }
    Behavior on rimTop {
        ColorAnimation {
            duration: Theme.durationMed
        }
    }
    Behavior on topColor {
        ColorAnimation {
            duration: Theme.durationMed
        }
    }

    // Satin molded shell with subtle top-to-bottom lighting, matching the headset shell in kaon.svg.
    ShapePath {
        fillRule: ShapePath.OddEvenFill
        strokeColor: "transparent"

        fillGradient: LinearGradient {
            x1: 0
            x2: 0
            y1: 0
            y2: frame.height

            GradientStop {
                color: frame.topColor
                position: 0
            }

            GradientStop {
                color: frame.color
                position: 0.48
            }

            GradientStop {
                color: frame.bottomColor
                position: 1
            }
        }

        PathSvg {
            path: `M 0 0 H ${frame.width} V ${frame.height} H 0 Z ` + frame.visorPath(0)
        }
    }

    // Subtle specular sheen along the top brow of the shell.
    ShapePath {
        fillRule: ShapePath.OddEvenFill
        strokeColor: "transparent"

        fillGradient: RadialGradient {
            centerRadius: Math.max(frame.width * 0.45, 220)
            centerX: frame.width * 0.22
            centerY: 0
            focalX: frame.width * 0.22
            focalY: 0

            GradientStop {
                color: Theme.dark ? "#12ffffff" : "#55ffffff"
                position: 0
            }

            GradientStop {
                color: "#00ffffff"
                position: 1
            }
        }

        PathSvg {
            path: `M 0 0 H ${frame.width} V ${frame.height} H 0 Z ` + frame.visorPath(0)
        }
    }

    // Recessed visor bezel rim: shadowed upper lip, catch-light on the lower lip and nose notch curve.
    ShapePath {
        fillRule: ShapePath.OddEvenFill
        strokeColor: "transparent"

        fillGradient: LinearGradient {
            x1: 0
            x2: 0
            y1: frame.y0 - 1.5
            y2: frame.y1 + 1.5

            GradientStop {
                color: frame.rimTop
                position: 0
            }

            GradientStop {
                color: frame.rimMid
                position: 0.35
            }

            GradientStop {
                color: frame.rimMid
                position: 0.82
            }

            GradientStop {
                color: frame.rimBottom
                position: 1
            }
        }

        PathSvg {
            path: frame.visorPath(1.5) + " " + frame.visorPath(0)
        }
    }

    // Crisp 1px top brow bevel along the window edge.
    Rectangle {
        color: Theme.shellHighlight
        height: 1
        width: parent.width
    }
}
