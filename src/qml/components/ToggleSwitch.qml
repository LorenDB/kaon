import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// Stereo's switch: the whole track fills when it's on. Here the fill is the ready light, so "on" reads as a status.
Item {
    id: sw

    // What a screen reader calls the switch. It has no text of its own, so this falls back to a tooltip.
    property string accessibleName: ToolTip.text
    property bool checked
    property bool shellStyle: false

    signal toggled

    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.name: accessibleName
    // A check box to assistive tech, which every screen reader and supported Qt version knows
    Accessible.role: Accessible.CheckBox
    activeFocusOnTab: enabled
    implicitHeight: 24
    implicitWidth: 42
    opacity: enabled ? 1 : 0.45

    Accessible.onPressAction: if (sw.enabled)
                                  sw.toggled()
    Accessible.onToggleAction: if (sw.enabled)
                                   sw.toggled()
    Keys.onEnterPressed: if (sw.enabled)
                             sw.toggled()
    Keys.onReturnPressed: if (sw.enabled)
                              sw.toggled()
    Keys.onSpacePressed: if (sw.enabled)
                             sw.toggled()

    Rectangle {
        anchors.fill: parent
        border.color: sw.checked ? "#38ffffff" : (sw.shellStyle ? Theme.shellLine : Theme.glassHairline)
        border.width: 1
        color: sw.checked ? Theme.ledGreen : sw.shellStyle ? Theme.shellLine : Theme.glassLine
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

        Rectangle {
            border.color: sw.checked ? "#40000000" : "#22ffffff"
            border.width: 1
            color: sw.checked ? Theme.glass : sw.shellStyle ? Theme.inkMuted : Theme.glassMuted
            height: parent.height - 6
            radius: height / 2
            width: height
            x: sw.checked ? parent.width - width - 3 : 3
            y: 3

            Behavior on color {
                ColorAnimation {
                    duration: Theme.durationFast
                }
            }
            Behavior on x {
                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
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
        visible: sw.activeFocus
    }

    MouseArea {
        anchors.fill: parent
        anchors.margins: -4
        cursorShape: sw.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor

        onClicked: if (sw.enabled)
                       sw.toggled()
    }
}
