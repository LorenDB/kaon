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

    // Tight, soft radial falloff. Positioned with floating-point math rather than anchors.centerIn,
    // which snaps to whole pixels and leaves the glow half a pixel off the dot at odd sizes.
    Shape {
        id: halo

        height: led.size * 2.1
        opacity: led.lit ? dot.opacity : 0
        preferredRendererType: Shape.CurveRenderer
        visible: led.lit
        width: led.size * 2.1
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
                    color: Qt.rgba(led.color.r, led.color.g, led.color.b, 0.30)
                    position: 0.35
                }

                GradientStop {
                    color: Qt.rgba(led.color.r, led.color.g, led.color.b, 0.08)
                    position: 0.72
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

    Shape {
        id: dot

        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer

        SequentialAnimation on opacity {
            loops: Animation.Infinite
            // Nothing to see on a page that is hidden, so no reason to keep the scene graph busy
            running: led.blinking && led.visible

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

        ShapePath {
            strokeColor: "transparent"

            fillGradient: RadialGradient {
                centerRadius: dot.width * 0.6
                centerX: dot.width * 0.45
                centerY: dot.height * 0.42
                focalX: dot.width * 0.45
                focalY: dot.height * 0.42

                GradientStop {
                    color: led.lit ? Qt.lighter(led.color, 1.18) : led.color
                    position: 0
                }

                GradientStop {
                    color: led.color
                    position: 1
                }
            }

            PathAngleArc {
                centerX: dot.width / 2
                centerY: dot.height / 2
                radiusX: dot.width / 2
                radiusY: dot.height / 2
                sweepAngle: 360
            }
        }
    }
}
