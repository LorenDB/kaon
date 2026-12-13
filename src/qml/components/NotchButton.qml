import QtQuick
import QtQuick.Shapes

import dev.lorendb.kaon

// The button that sits in the visor's nose notch. Its ring is a status light, and during a launch it becomes the
// countdown. The label underneath is printed on the shell, like a legend on a hardware button.
Item {
    id: nb

    readonly property bool activeLed: led !== Theme.ledOff
    property string icon: "play"
    property string label
    property color led: Theme.ledGreen
    // Dim when the action is unavailable without fighting Main's reveal opacity.
    property real lit: enabled ? 1 : 0.5
    property string phase: ""
    property real progress: 1
    property int seconds: 0
    readonly property bool spinning: phase === "starting" || phase === "injecting"

    signal clicked

    activeFocusOnTab: true
    height: Theme.button
    width: Theme.button

    Behavior on lit {
        NumberAnimation {
            duration: Theme.durationFast
        }
    }

    Keys.onEnterPressed: nb.clicked()
    Keys.onReturnPressed: nb.clicked()
    Keys.onSpacePressed: nb.clicked()

    // Soft ambient aura cast into the nose notch when the status light is lit.
    Shape {
        id: ambientGlow

        height: nb.height + 34
        opacity: nb.activeLed ? nb.lit * (mouse.containsMouse ? 0.58 : 0.36) : 0
        preferredRendererType: Shape.CurveRenderer
        visible: opacity > 0.01
        width: nb.width + 34
        x: (nb.width - width) / 2
        y: (nb.height - height) / 2

        Behavior on opacity {
            NumberAnimation {
                duration: Theme.durationFast
                easing.type: Theme.easeOut
            }
        }

        ShapePath {
            strokeColor: "transparent"

            fillGradient: RadialGradient {
                centerRadius: ambientGlow.width / 2
                centerX: ambientGlow.width / 2
                centerY: ambientGlow.height / 2
                focalX: ambientGlow.width / 2
                focalY: ambientGlow.height / 2

                GradientStop {
                    color: Qt.rgba(nb.led.r, nb.led.g, nb.led.b, 0.55)
                    position: 0.45
                }

                GradientStop {
                    color: Qt.rgba(nb.led.r, nb.led.g, nb.led.b, 0.16)
                    position: 0.75
                }

                GradientStop {
                    color: Qt.rgba(nb.led.r, nb.led.g, nb.led.b, 0)
                    position: 1
                }
            }

            PathAngleArc {
                centerX: ambientGlow.width / 2
                centerY: ambientGlow.height / 2
                radiusX: ambientGlow.width / 2
                radiusY: ambientGlow.height / 2
                sweepAngle: 360
            }
        }
    }

    // Grounding drop shadow separating the physical button cap from scrolling visor content behind it.
    Shape {
        id: shadow

        height: nb.height + 16
        opacity: nb.lit
        preferredRendererType: Shape.CurveRenderer
        width: nb.width + 16
        x: (nb.width - width) / 2
        y: (nb.height - height) / 2 + 2

        ShapePath {
            strokeColor: "transparent"

            fillGradient: RadialGradient {
                centerRadius: shadow.width / 2
                centerX: shadow.width / 2
                centerY: shadow.height / 2
                focalX: shadow.width / 2
                focalY: shadow.height / 2

                GradientStop {
                    color: "#b8000000"
                    position: 0.62
                }

                GradientStop {
                    color: "#00000000"
                    position: 1
                }
            }

            PathAngleArc {
                centerX: shadow.width / 2
                centerY: shadow.height / 2
                radiusX: shadow.width / 2
                radiusY: shadow.height / 2
                sweepAngle: 360
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -5
        border.color: Theme.ledBlue
        border.width: 2
        color: "transparent"
        radius: width / 2
        visible: nb.activeFocus
    }

    // Tactile button cap, status ring, and icon press together as one physical key.
    Item {
        id: cap

        anchors.fill: parent
        opacity: nb.lit
        scale: mouse.pressed ? 0.94 : 1

        Behavior on scale {
            NumberAnimation {
                duration: Theme.durationPress
                easing.type: Theme.easeOut
            }
        }

        Rectangle {
            id: capFace

            property color bottomTone: mouse.pressed ? "#181b22" : mouse.containsMouse ? "#0b0d11" : "#050608"
            property color topTone: mouse.pressed ? "#0c0e13" : mouse.containsMouse ? "#252933" : "#1b1e25"

            anchors.fill: parent
            border.color: mouse.containsMouse ? "#383e4a" : "#262a33"
            border.width: 1.5
            radius: width / 2

            Behavior on border.color {
                ColorAnimation {
                    duration: Theme.durationPress
                }
            }
            Behavior on bottomTone {
                ColorAnimation {
                    duration: Theme.durationPress
                }
            }
            gradient: Gradient {
                GradientStop {
                    color: capFace.topTone
                    position: 0
                }

                GradientStop {
                    color: capFace.bottomTone
                    position: 1
                }
            }
            Behavior on topTone {
                ColorAnimation {
                    duration: Theme.durationPress
                }
            }

            // Subtle top specular highlight inside the machined rim.
            Rectangle {
                anchors.fill: parent
                anchors.margins: 1.5
                color: "transparent"
                opacity: mouse.pressed ? 0.25 : 1
                radius: width / 2

                Behavior on opacity {
                    NumberAnimation {
                        duration: Theme.durationPress
                    }
                }

                Shape {
                    id: capRim

                    anchors.fill: parent
                    preferredRendererType: Shape.CurveRenderer

                    ShapePath {
                        capStyle: ShapePath.RoundCap
                        fillColor: "transparent"
                        strokeColor: "#26ffffff"
                        strokeWidth: 1.2

                        PathAngleArc {
                            centerX: capRim.width / 2
                            centerY: capRim.height / 2
                            radiusX: capRim.width / 2 - 1
                            radiusY: capRim.height / 2 - 1
                            startAngle: -145
                            sweepAngle: 110
                        }
                    }
                }
            }
        }

        Shape {
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer

            RotationAnimation on rotation {
                duration: 1000
                from: 0
                loops: Animation.Infinite
                running: nb.spinning
                to: 360
            }

            // Recessed ring channel.
            ShapePath {
                fillColor: "transparent"
                strokeColor: Theme.glassLine
                strokeWidth: 3

                PathAngleArc {
                    centerX: nb.width / 2
                    centerY: nb.height / 2
                    radiusX: nb.width / 2 - 5.5
                    radiusY: nb.height / 2 - 5.5
                    sweepAngle: 360
                }
            }

            // Soft backlit bloom behind the lit status ring.
            ShapePath {
                capStyle: ShapePath.RoundCap
                fillColor: "transparent"
                strokeColor: nb.activeLed ? Qt.rgba(nb.led.r, nb.led.g, nb.led.b, 0.28) : "transparent"
                strokeWidth: 7

                PathAngleArc {
                    centerX: nb.width / 2
                    centerY: nb.height / 2
                    radiusX: nb.width / 2 - 5.5
                    radiusY: nb.height / 2 - 5.5
                    startAngle: -90
                    sweepAngle: nb.spinning ? 90 : 360 * nb.progress
                }
            }

            // Crisp LED status ring.
            ShapePath {
                capStyle: ShapePath.RoundCap
                fillColor: "transparent"
                strokeColor: nb.led
                strokeWidth: 3

                PathAngleArc {
                    centerX: nb.width / 2
                    centerY: nb.height / 2
                    radiusX: nb.width / 2 - 5.5
                    radiusY: nb.height / 2 - 5.5
                    startAngle: -90
                    sweepAngle: nb.spinning ? 90 : 360 * nb.progress
                }
            }
        }

        Icon {
            anchors.centerIn: parent
            anchors.horizontalCenterOffset: name === "play" ? 2 : 0
            color: Theme.glassText
            name: nb.phase === "running" ? "check" : nb.icon
            size: name === "play" ? 22 : 20
            stroke: 2.2
            visible: nb.phase !== "waiting"
        }

        VText {
            anchors.centerIn: parent
            font.features: ({
                                "tnum": 1
                            })
            font.pixelSize: 19
            font.weight: Font.ExtraBold
            text: nb.seconds
            visible: nb.phase === "waiting"
        }
    }

    VText {
        anchors.horizontalCenter: parent.horizontalCenter
        color: Theme.ink
        font.pixelSize: 11
        font.weight: Font.Bold
        opacity: nb.lit
        text: nb.label
        y: parent.height + 3
    }

    MouseArea {
        id: mouse

        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        hoverEnabled: true

        onClicked: nb.clicked()
    }
}
