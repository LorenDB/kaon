import QtQuick
import QtQuick.Shapes

import dev.lorendb.kaon

// A status light. Blinks while something is in progress, like the light on a headset that's booting.
Item {
    id: led

    property bool blinking: false
    property color color: Theme.ledOff
    readonly property bool lit: color !== Theme.ledOff
    property real size: 10

    implicitHeight: size
    implicitWidth: size

    // Optical radial bloom. Positioned with floating-point math rather than anchors.centerIn, which snaps to whole
    // pixels and leaves the glow half a pixel off the dot at odd sizes.
    Shape {
        id: halo

        height: led.size * 3.0
        opacity: led.lit ? dot.opacity : 0
        preferredRendererType: Shape.CurveRenderer
        visible: led.lit
        width: led.size * 3.0
        x: (led.width - width) / 2
        y: (led.height - height) / 2

        ShapePath {
            strokeColor: "transparent"

            fillGradient: RadialGradient {
                centerRadius: halo.width / 2
                centerX: halo.width / 2
                centerY: halo.height / 2
                focalX: halo.width / 2
                focalY: halo.height / 2

                GradientStop {
                    color: Qt.rgba(led.color.r, led.color.g, led.color.b, 0.52)
                    position: 0
                }

                GradientStop {
                    color: Qt.rgba(led.color.r, led.color.g, led.color.b, 0.18)
                    position: 0.42
                }

                GradientStop {
                    color: Qt.rgba(led.color.r, led.color.g, led.color.b, 0)
                    position: 1
                }
            }

            PathAngleArc {
                centerX: halo.width / 2
                centerY: halo.height / 2
                radiusX: halo.width / 2
                radiusY: halo.height / 2
                sweepAngle: 360
            }
        }
    }

    Rectangle {
        id: dot

        anchors.fill: parent
        border.color: led.lit ? "transparent" : "#22ffffff"
        border.width: led.lit ? 0 : 0.75
        color: led.color
        radius: width / 2

        SequentialAnimation on opacity {
            loops: Animation.Infinite
            running: led.blinking

            onStopped: dot.opacity = 1

            NumberAnimation {
                duration: 460
                easing.type: Easing.InOutSine
                to: 0.25
            }

            NumberAnimation {
                duration: 460
                easing.type: Easing.InOutSine
                to: 1
            }
        }

        // Tiny lens hotspot so lit LEDs read as curved optics instead of flat circles.
        Rectangle {
            color: "#78ffffff"
            height: parent.height * 0.42
            radius: width / 2
            visible: led.lit
            width: parent.width * 0.42
            x: parent.width * 0.16
            y: parent.height * 0.12
        }
    }
}
