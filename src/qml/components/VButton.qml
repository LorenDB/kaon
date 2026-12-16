import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// Two families of button: on the shell (ink on plastic) and on the glass (white on black).
Item {
    id: b

    // What a screen reader calls the button: its text, or the tooltip of a button that only shows an icon
    property string accessibleName: text !== "" ? text : ToolTip.text
    // Destructive confirm: red fill, light text. Takes priority over solid's white pill.
    property bool danger: false
    readonly property bool hovered: mouse.containsMouse
    property string icon
    // No outline until the pointer is on it, for an action that should stay out of the way
    property bool quiet: false
    property bool shellStyle: false
    property bool small: false
    property bool solid: false
    property string text

    signal clicked

    Accessible.description: text !== "" && ToolTip.text !== text ? ToolTip.text : ""
    Accessible.name: accessibleName
    Accessible.role: Accessible.Button
    activeFocusOnTab: true
    implicitHeight: small ? 32 : 40
    implicitWidth: (text === "" ? 0 : label.implicitWidth) + (icon !== "" ? 22 : 0) + (text === "" ? 0 : (icon !== "" ? 8 :
                                                                                                                        0)) + (small
                                                                                                                               ? 26 : 32)
    opacity: enabled ? 1 : 0.4
    scale: mouse.pressed ? 0.97 : 1

    Behavior on opacity {
        NumberAnimation {
            duration: Theme.durationFast
        }
    }
    Behavior on scale {
        NumberAnimation {
            duration: Theme.durationPress
            easing.type: Theme.easeOut
        }
    }

    Accessible.onPressAction: if (b.enabled)
                                  b.clicked()
    Keys.onEnterPressed: b.clicked()
    Keys.onReturnPressed: b.clicked()
    Keys.onSpacePressed: b.clicked()

    Rectangle {
        anchors.fill: parent
        border.color: b.danger || b.solid || (b.quiet && !mouse.containsMouse && !b.activeFocus) ? "transparent" : (
                                                                                                       !b.shellStyle ? (
                                                                                                                           mouse.containsMouse
                                                                                                                           ? Theme.glassMuted :
                                                                                                                             Theme.glassLine) :
                                                                                                                       (mouse.containsMouse
                                                                                                                        ? Theme.inkMuted :
                                                                                                                          Theme.shellLine))
        border.width: 1
        color: b.danger ? (mouse.containsMouse ? "#ff6e66" : Theme.ledRed) : b.solid ? (!b.shellStyle ? (mouse.containsMouse
                                                                                                         ? "#ffffff" :
                                                                                                           Theme.glassText) :
                                                                                                        (mouse.containsMouse
                                                                                                         ? "#2a2d33" :
                                                                                                           Theme.ink)) : (
                                                                                           !b.shellStyle ? (
                                                                                                               mouse.containsMouse
                                                                                                               ? Theme.glassRaised :
                                                                                                                 (b.quiet
                                                                                                                  ? "transparent" :
                                                                                                                    Theme.glassPanel)) :
                                                                                                           (mouse.containsMouse
                                                                                                            ? Theme.shellDeep :
                                                                                                              (b.quiet
                                                                                                               ? "transparent" :
                                                                                                                 (Theme.dark
                                                                                                                  ? "#0affffff" :
                                                                                                                    "#38ffffff"))))
        radius: height / 2

        Behavior on border.color {
            ColorAnimation {
                duration: Theme.durationFast
            }
        }
        Behavior on color {
            ColorAnimation {
                duration: Theme.durationFast
            }
        }

        // Subtle top-edge catch-light on non-quiet pills for tactile depth.
        Rectangle {
            anchors.left: parent.left
            anchors.leftMargin: parent.radius * 0.6
            anchors.right: parent.right
            anchors.rightMargin: parent.radius * 0.6
            anchors.top: parent.top
            anchors.topMargin: 1
            height: 1
            visible: !b.quiet

            gradient: Gradient {
                orientation: Gradient.Horizontal

                GradientStop {
                    color: "#00ffffff"
                    position: 0
                }

                GradientStop {
                    color: b.danger || b.solid ? "#55ffffff" : (b.shellStyle ? Theme.shellHighlight : Theme.glassHairline)
                    position: 0.5
                }

                GradientStop {
                    color: "#00ffffff"
                    position: 1
                }
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -4
        border.color: Theme.ledBlue
        border.width: 2
        color: "transparent"
        radius: height / 2
        visible: b.activeFocus
    }

    Row {
        anchors.centerIn: parent
        spacing: 8

        Icon {
            anchors.verticalCenter: parent.verticalCenter
            color: label.color
            name: b.icon
            size: b.small ? 16 : 18
            stroke: 2
            visible: b.icon !== ""
        }

        VText {
            id: label

            Accessible.ignored: true
            anchors.verticalCenter: parent.verticalCenter
            color: b.danger ? Theme.glassText : b.solid ? (!b.shellStyle ? Theme.glass : Theme.shell) : b.quiet &&
                                                          !mouse.containsMouse ? (!b.shellStyle ? Theme.glassMuted :
                                                                                                  Theme.inkMuted) : (
                                                                                     !b.shellStyle ? Theme.glassText :
                                                                                                     Theme.ink)
            font.pixelSize: b.small ? 13 : 14
            font.weight: Font.Bold
            text: b.text
            visible: b.text !== ""
        }
    }

    MouseArea {
        id: mouse

        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        hoverEnabled: true

        onClicked: b.clicked()
    }
}
