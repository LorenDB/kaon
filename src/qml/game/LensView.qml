import QtQuick
import QtQuick.Effects
import QtQuick.Shapes

import dev.lorendb.kaon

// The launch view. One lens splits into two, the way one flat view becomes a stereo pair, and moving the pointer tilts
// both lenses and shifts the art inside them, like looking around in a headset.
Item {
    id: lens

    // Only while the view is up. It stays loaded behind the game page, and the images would be decoded there for nothing.
    readonly property string artSource: lens.visible && lens.game ? (lens.game.heroImage !== "" ? lens.game.heroImage : lens.game.cardImage) :
                                                                    ""
    readonly property real d: Math.min(height * 0.62, width * 0.36, Math.max(80, height - infoCol.height
                                                                             - Theme.notchClearance - 42))
    readonly property real eyeTop: Math.max(14, (height - infoCol.height - Theme.notchClearance - d - 20) / 2)
    property Game game
    readonly property real gap: d * 0.12
    property real px: 0
    property real py: 0
    property real shown: 0

    opacity: Math.min(1, shown * 1.6)
    visible: shown > 0.01

    Behavior on px {
        NumberAnimation {
            duration: Theme.durationParallax
            easing.type: Theme.easeOut
        }
    }
    Behavior on py {
        NumberAnimation {
            duration: Theme.durationParallax
            easing.type: Theme.easeOut
        }
    }
    Behavior on shown {
        NumberAnimation {
            duration: Theme.durationTheater
            easing.type: Theme.easeInOut
        }
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.glass
    }

    // Subtle ambient wash behind the stereo lenses so the headset optics feel illuminated from within.
    Item {
        anchors.fill: parent
        visible: lens.artSource !== ""

        Image {
            id: backdropSource

            anchors.fill: parent
            asynchronous: true
            fillMode: Image.PreserveAspectCrop
            layer.enabled: true
            source: lens.artSource
            sourceSize.width: 240
            visible: false
        }

        MultiEffect {
            anchors.fill: parent
            blur: 1.0
            blurEnabled: true
            blurMax: 64
            opacity: 0.18
            saturation: 0.2
            source: backdropSource
        }

        Shape {
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer

            ShapePath {
                strokeColor: "transparent"

                fillGradient: RadialGradient {
                    centerRadius: Math.max(lens.width, lens.height) * 0.62
                    centerX: lens.width / 2
                    centerY: lens.eyeTop + lens.d / 2
                    focalX: lens.width / 2
                    focalY: lens.eyeTop + lens.d / 2

                    GradientStop {
                        color: "#33050608"
                        position: 0
                    }

                    GradientStop {
                        color: "#ee050608"
                        position: 0.78
                    }

                    GradientStop {
                        color: Theme.glass
                        position: 1
                    }
                }

                PathSvg {
                    path: `M 0 0 H ${lens.width} V ${lens.height} H 0 Z`
                }
            }
        }
    }

    MouseArea {
        acceptedButtons: Qt.AllButtons
        anchors.fill: parent
        hoverEnabled: true

        onExited: {
            lens.px = 0;
            lens.py = 0;
        }
        onPositionChanged: mouse => {
            lens.px = Math.max(-1, Math.min(1, mouse.x / width * 2 - 1));
            lens.py = Math.max(-1, Math.min(1, mouse.y / height * 2 - 1));
        }
        onWheel: wheel => wheel.accepted = true
    }

    Repeater {
        model: 2

        Item {
            id: eye

            readonly property real bezel: 7
            required property int index
            readonly property real side: index === 0 ? -1 : 1
            // 0 while both lenses sit on top of each other in the middle, 1 once they've split apart
            readonly property real split: Math.max(0, Math.min(1, (lens.shown - 0.25) / 0.75))

            height: lens.d
            width: lens.d
            x: lens.width / 2 - lens.d / 2 + side * (lens.d / 2 + lens.gap / 2) * split + lens.px * 10
            y: lens.eyeTop + lens.py * 6

            transform: [
                Rotation {
                    angle: lens.px * 12
                    origin.x: lens.d / 2
                    origin.y: lens.d / 2

                    axis {
                        x: 0
                        y: 1
                        z: 0
                    }
                },
                Rotation {
                    angle: -lens.py * 9
                    origin.x: lens.d / 2
                    origin.y: lens.d / 2

                    axis {
                        x: 1
                        y: 0
                        z: 0
                    }
                }
            ]

            // Soft drop shadow grounding each lens barrel in the visor cavity.
            Shape {
                id: barrelShadow

                height: lens.d + 36
                preferredRendererType: Shape.CurveRenderer
                width: lens.d + 36
                x: (lens.d - width) / 2
                y: (lens.d - height) / 2 + 6

                ShapePath {
                    strokeColor: "transparent"

                    fillGradient: RadialGradient {
                        centerRadius: barrelShadow.width / 2
                        centerX: barrelShadow.width / 2
                        centerY: barrelShadow.height / 2
                        focalX: barrelShadow.width / 2
                        focalY: barrelShadow.height / 2

                        GradientStop {
                            color: "#c8000000"
                            position: 0.72
                        }

                        GradientStop {
                            color: "#00000000"
                            position: 1
                        }
                    }

                    PathAngleArc {
                        centerX: barrelShadow.width / 2
                        centerY: barrelShadow.height / 2
                        radiusX: barrelShadow.width / 2
                        radiusY: barrelShadow.height / 2
                        sweepAngle: 360
                    }
                }
            }

            // Machined metallic lens bezel matching kaon.svg's #bezel.
            Shape {
                id: bezelRing

                height: lens.d + eye.bezel * 2
                preferredRendererType: Shape.CurveRenderer
                width: lens.d + eye.bezel * 2
                x: -eye.bezel
                y: -eye.bezel

                ShapePath {
                    strokeColor: "#cc000000"
                    strokeWidth: 1.5

                    fillGradient: LinearGradient {
                        x1: 0
                        x2: 0
                        y1: 0
                        y2: bezelRing.height

                        GradientStop {
                            color: "#5a626f"
                            position: 0
                        }

                        GradientStop {
                            color: "#23272e"
                            position: 0.45
                        }

                        GradientStop {
                            color: "#0c0d10"
                            position: 1
                        }
                    }

                    PathAngleArc {
                        centerX: bezelRing.width / 2
                        centerY: bezelRing.height / 2
                        radiusX: bezelRing.width / 2 - 1
                        radiusY: bezelRing.height / 2 - 1
                        sweepAngle: 360
                    }
                }
            }

            RoundedImage {
                anchors.fill: parent
                // stereo disparity plus the parallax shift from the pointer
                contentOffsetX: -eye.side * lens.d * 0.03 * eye.split - lens.px * lens.d * 0.07
                contentOffsetY: -lens.py * lens.d * 0.05
                contentScale: 1.22
                radius: lens.d / 2
                source: lens.artSource
                // Decoded at the size it is drawn, in device pixels and steps of 128 so small layout changes don't decode
                // it again. A hero fills the circle by its height, and more than Steam's 620 would enlarge it in memory.
                sourceSize: {
                    const side = Math.min(620, Math.ceil(width * contentScale * Screen.devicePixelRatio / 128) * 128);
                    return Qt.size(side, side);
                }
            }

            // Convex optical shading, faint Fresnel rings, and moving glass specular reflection (echoing kaon.svg).
            Shape {
                id: optics

                anchors.fill: parent
                preferredRendererType: Shape.CurveRenderer

                // Curvature vignette around the edge of the glass.
                ShapePath {
                    strokeColor: "transparent"

                    fillGradient: RadialGradient {
                        centerRadius: optics.width / 2
                        centerX: optics.width * 0.46
                        centerY: optics.height * 0.44
                        focalX: optics.width * 0.46
                        focalY: optics.height * 0.44

                        GradientStop {
                            color: "#00050608"
                            position: 0
                        }

                        GradientStop {
                            color: "#28050608"
                            position: 0.7
                        }

                        GradientStop {
                            color: "#96050608"
                            position: 1
                        }
                    }

                    PathAngleArc {
                        centerX: optics.width / 2
                        centerY: optics.height / 2
                        radiusX: optics.width / 2
                        radiusY: optics.height / 2
                        sweepAngle: 360
                    }
                }

                // Concentric Fresnel ridges.
                ShapePath {
                    fillColor: "transparent"
                    strokeColor: "#14a8bed4"
                    strokeWidth: 1

                    PathAngleArc {
                        centerX: optics.width / 2
                        centerY: optics.height / 2
                        radiusX: optics.width * 0.16
                        radiusY: optics.height * 0.16
                        sweepAngle: 360
                    }
                }

                ShapePath {
                    fillColor: "transparent"
                    strokeColor: "#12a8bed4"
                    strokeWidth: 1

                    PathAngleArc {
                        centerX: optics.width / 2
                        centerY: optics.height / 2
                        radiusX: optics.width * 0.25
                        radiusY: optics.height * 0.25
                        sweepAngle: 360
                    }
                }

                ShapePath {
                    fillColor: "transparent"
                    strokeColor: "#10a8bed4"
                    strokeWidth: 1

                    PathAngleArc {
                        centerX: optics.width / 2
                        centerY: optics.height / 2
                        radiusX: optics.width * 0.34
                        radiusY: optics.height * 0.34
                        sweepAngle: 360
                    }
                }

                ShapePath {
                    fillColor: "transparent"
                    strokeColor: "#0ea8bed4"
                    strokeWidth: 1

                    PathAngleArc {
                        centerX: optics.width / 2
                        centerY: optics.height / 2
                        radiusX: optics.width * 0.43
                        radiusY: optics.height * 0.43
                        sweepAngle: 360
                    }
                }

                // Curved glass specular highlight arc that shifts gently opposite the pointer.
                ShapePath {
                    capStyle: ShapePath.RoundCap
                    fillColor: "transparent"
                    strokeColor: "#48ffffff"
                    strokeWidth: Math.max(2.5, optics.width * 0.022)

                    PathAngleArc {
                        centerX: optics.width / 2 - lens.px * 4
                        centerY: optics.height / 2 - lens.py * 3
                        radiusX: optics.width * 0.37
                        radiusY: optics.height * 0.37
                        startAngle: -162
                        sweepAngle: 42
                    }
                }

                // Subtle emerald rim reflection on the lower-right inner edge.
                ShapePath {
                    capStyle: ShapePath.RoundCap
                    fillColor: "transparent"
                    strokeColor: "#284ef08c"
                    strokeWidth: Math.max(1.5, optics.width * 0.012)

                    PathAngleArc {
                        centerX: optics.width / 2 + lens.px * 3
                        centerY: optics.height / 2 + lens.py * 2
                        radiusX: optics.width * 0.4
                        radiusY: optics.height * 0.4
                        startAngle: 22
                        sweepAngle: 34
                    }
                }
            }
        }
    }

    Column {
        id: infoCol

        anchors.horizontalCenter: parent.horizontalCenter
        spacing: 10
        width: Math.min(lens.width - 40, 560)
        y: Math.min(lens.height - Theme.notchClearance - height - 12, lens.eyeTop + lens.d + 18)

        VText {
            font.pixelSize: 16
            font.weight: Font.Bold
            horizontalAlignment: Text.AlignHCenter
            text: {
                const name = Launcher.mod ? Launcher.mod.name : "";
                const title = lens.game ? lens.game.name : "";
                const autoInject = Launcher.autoAttach;
                switch (Launcher.phase) {
                case Launcher.WaitingForGame:
                    return "Waiting for " + title + " to start";
                case Launcher.Countdown:
                    return autoInject ? name + " injects in " + Launcher.remaining + (Launcher.remaining === 1 ? " second" :
                                                                                                                 " seconds") :
                                        name + " opens in " + Launcher.remaining + (Launcher.remaining === 1 ? " second" :
                                                                                                               " seconds");
                case Launcher.ModOpen:
                    return name + " is open";
                case Launcher.GameStarting:
                    return title + " is starting";
                }
                return "";
            }
            width: parent.width
            wrapMode: Text.Wrap
        }

        VText {
            color: Theme.glassMuted
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            text: {
                const name = Launcher.mod ? Launcher.mod.name : "";
                const title = lens.game ? lens.game.name : "";
                const autoInject = Launcher.autoAttach;
                switch (Launcher.phase) {
                case Launcher.WaitingForGame:
                    if (autoInject) {
                        return lens.game && lens.game.canLaunch ? "Kaon started " + title
                                                                  + ". Get to the game's main menu while you wait." :
                                                                  "Start " + title
                                                                  + " outside Kaon. Kaon injects once it is running.";
                    }
                    return lens.game && lens.game.canLaunch ? "Kaon started " + title
                                                              + ". Kaon opens the injector once it is running." : "Start "
                                                              + title + " outside Kaon and come back to inject by hand.";
                case Launcher.Countdown:
                    return autoInject ? "Get to the game's main menu. " + name + " injects by itself." :
                                        "Get to the game's main menu while you wait.";
                case Launcher.ModOpen:
                    if (autoInject) {
                        if (Launcher.mod && Launcher.mod.settingsGroup === "uevr-afw") {
                            const lead = name + " is injecting into " + title + ".";
                            return lead
                                    + " In the UEVR menu, set Rendering Method to Alternate Frame Warping and enable Ghosting Fix"
                                    + (Launcher.mod.currentRelease && Launcher.mod.currentRelease.name.toLowerCase().indexOf(
                                           "joeyhodge") >= 0 ? " and Bootstrap Separate View States" : "")
                                    + ". Put your headset on.";
                        }
                        return name + " is injecting into " + title + ". Put your headset on.";
                    }
                    if (Launcher.mod && Launcher.mod.settingsGroup === "uevr-afw") {
                        const lead = lens.game && lens.game.canLaunch ? ("Pick " + title + " in " + name + "'s window and inject.") :
                                                                        ("Start " + title + ", then pick it in " + name
                                                                         + "'s window and inject.");
                        return lead
                                + " In the UEVR menu, set Rendering Method to Alternate Frame Warping and enable Ghosting Fix"
                                + (Launcher.mod.currentRelease && Launcher.mod.currentRelease.name.toLowerCase().indexOf(
                                       "joeyhodge") >= 0 ? " and Bootstrap Separate View States" : "")
                                + ". Put your headset on.";
                    }
                    return lens.game && lens.game.canLaunch ? "Pick " + title + " in " + name + "'s window and inject, then put your headset on." :
                                                              "Start " + title + ", then pick it in " + name
                                                              + "'s window and inject.";
                case Launcher.GameStarting:
                    return "Put your headset on.";
                }
                return "";
            }
            width: parent.width
            wrapMode: Text.Wrap
        }

        VButton {
            anchors.horizontalCenter: parent.horizontalCenter
            small: true
            text: Launcher.phase === Launcher.Countdown || Launcher.phase === Launcher.WaitingForGame ? "Cancel" : "Done"

            onClicked: Launcher.stop()
        }
    }
}
