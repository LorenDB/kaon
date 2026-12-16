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

    Accessible.description: phase === "waiting" ? seconds + " s" : phase === "starting" ? "Working" : ""
    Accessible.name: label
    Accessible.role: Accessible.Button
    activeFocusOnTab: true
    height: Theme.button
    width: Theme.button

    Behavior on lit {
        NumberAnimation {
            duration: Theme.durationFast
        }
    }

    Accessible.onPressAction: if (nb.enabled)
                                  nb.clicked()
    Keys.onEnterPressed: nb.clicked()
    Keys.onReturnPressed: nb.clicked()
    Keys.onSpacePressed: nb.clicked()

    // Grounding shadow separating the physical button cap from visor content scrolling behind it.
    Shape {
        id: shadow

        height: nb.height + 12
        opacity: nb.lit
        preferredRendererType: Shape.CurveRenderer
        width: nb.width + 12
        x: (nb.width - width) / 2
        y: (nb.height - height) / 2 + 1.5

        ShapePath {
            strokeColor: "transparent"

            fillGradient: RadialGradient {
                centerRadius: shadow.width / 2
                centerX: shadow.width / 2
                centerY: shadow.height / 2
                focalX: shadow.width / 2
                focalY: shadow.height / 2

                GradientStop {
                    color: "#90000000"
                    position: 0.72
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

    // Restrained bezel spill when the ring is lit — just enough to hint at light inside the nose notch.
    Shape {
        id: rimSpill

        height: nb.height + 12
        opacity: nb.activeLed ? nb.lit * (mouse.containsMouse ? 0.22 : 0.12) : 0
        preferredRendererType: Shape.CurveRenderer
        visible: opacity > 0.01
        width: nb.width + 12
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
                centerRadius: rimSpill.width / 2
                centerX: rimSpill.width / 2
                centerY: rimSpill.height / 2
                focalX: rimSpill.width / 2
                focalY: rimSpill.height / 2

                GradientStop {
                    color: Qt.rgba(nb.led.r, nb.led.g, nb.led.b, 0.7)
                    position: 0.72
                }

                GradientStop {
                    color: Qt.rgba(nb.led.r, nb.led.g, nb.led.b, 0)
                    position: 1
                }
            }

            PathAngleArc {
                centerX: rimSpill.width / 2
                centerY: rimSpill.height / 2
                radiusX: rimSpill.width / 2
                radiusY: rimSpill.height / 2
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
        scale: mouse.pressed ? 0.95 : 1

        Behavior on scale {
            NumberAnimation {
                duration: Theme.durationPress
                easing.type: Theme.easeOut
            }
        }

        Rectangle {
            id: capFace

            property color bottomTone: mouse.pressed ? "#12151b" : mouse.containsMouse ? "#0d0f14" : "#06070a"
            property color topTone: mouse.pressed ? "#0c0e13" : mouse.containsMouse ? "#1b1f27" : "#13161c"

            anchors.fill: parent
            border.color: mouse.containsMouse ? "#383e4a" : "#262a33"
            border.width: 1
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
        }

        Shape {
            id: ring

            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer

            RotationAnimation on rotation {
                duration: 1000
                from: 0
                loops: Animation.Infinite
                running: nb.spinning
                to: 360

                // Stopping leaves the ring wherever it was. The countdown arc starts at the top.
                onStopped: ring.rotation = 0
            }

            // Recessed ring channel.
            ShapePath {
                fillColor: "transparent"
                strokeColor: Theme.glassLine
                strokeWidth: 3

                PathAngleArc {
                    centerX: nb.width / 2
                    centerY: nb.height / 2
                    radiusX: nb.width / 2 - 5
                    radiusY: nb.height / 2 - 5
                    sweepAngle: 360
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
                    radiusX: nb.width / 2 - 5
                    radiusY: nb.height / 2 - 5
                    startAngle: -90
                    sweepAngle: nb.spinning ? 90 : 360 * nb.progress
                }
            }
        }

        Icon {
            anchors.centerIn: parent
            color: Theme.glassText
            name: nb.phase === "running" ? "check" : nb.icon
            size: name === "play" ? 22 : 20
            stroke: 2.2
            visible: nb.phase !== "waiting"
        }

        VText {
            Accessible.ignored: true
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
        Accessible.ignored: true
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
