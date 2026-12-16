import QtQuick

import dev.lorendb.kaon

// Stereo's toggle chip, set on the glass. A lit status light means the group is shown.
Item {
    id: chip

    // What a screen reader calls the chip. The count, if any, is read as its description.
    property string accessibleName: text
    // Amber LED while something non-default is applied, even when the chip itself is unchecked
    property bool attention: false
    property bool checked: false
    property int count: -1
    property color led: Theme.ledOff
    property bool showLed: true
    property string text
    readonly property bool tintedLed: checked && showLed && led !== Theme.ledOff

    signal toggled

    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.description: count >= 0 ? String(count) : ""
    Accessible.name: accessibleName
    Accessible.role: Accessible.CheckBox
    activeFocusOnTab: true
    implicitHeight: 32
    implicitWidth: row.implicitWidth + 26
    scale: mouse.pressed ? 0.97 : 1

    Behavior on scale {
        NumberAnimation {
            duration: Theme.durationPress
            easing.type: Theme.easeOut
        }
    }

    Accessible.onPressAction: toggled()
    Accessible.onToggleAction: toggled()
    Keys.onEnterPressed: toggled()
    Keys.onReturnPressed: toggled()
    Keys.onSpacePressed: toggled()

    Rectangle {
        anchors.fill: parent
        border.color: chip.tintedLed ? Qt.rgba(chip.led.r, chip.led.g, chip.led.b, mouse.containsMouse ? 0.48 : 0.32) : chip.checked
                                       ? (mouse.containsMouse ? Theme.glassRimTop : Theme.glassHairline) : (
                                             mouse.containsMouse ? Theme.glassMuted : Theme.glassLine)
        border.width: 1
        color: chip.tintedLed ? Qt.tint(Theme.glassRaised, Qt.rgba(chip.led.r, chip.led.g, chip.led.b, mouse.containsMouse ? 0.16 :
                                                                                                                             0.11)) : chip.checked
                                ? (mouse.containsMouse ? "#232730" : Theme.glassRaised) : (mouse.containsMouse
                                                                                           ? Theme.glassHover :
                                                                                             "transparent")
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
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -4
        border.color: Theme.ledBlue
        border.width: 2
        color: "transparent"
        radius: height / 2
        visible: chip.activeFocus
    }

    Row {
        id: row

        anchors.centerIn: parent
        spacing: 8

        Led {
            anchors.verticalCenter: parent.verticalCenter
            color: chip.attention ? Theme.ledAmber : (chip.checked ? chip.led : Theme.ledOff)
            size: 7
            visible: chip.showLed || chip.attention
        }

        VText {
            Accessible.ignored: true
            anchors.verticalCenter: parent.verticalCenter
            color: chip.checked ? Theme.glassText : Theme.glassMuted
            font.pixelSize: 13
            font.weight: Font.Bold
            text: chip.text
        }

        VText {
            Accessible.ignored: true
            anchors.verticalCenter: parent.verticalCenter
            color: chip.checked ? Theme.glassMuted : Theme.glassFaint
            font.features: ({
                                "tnum": 1
                            })
            font.pixelSize: 13
            font.weight: Font.Bold
            text: chip.count
            visible: chip.count >= 0
        }
    }

    MouseArea {
        id: mouse

        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        hoverEnabled: true

        onClicked: chip.toggled()
    }
}
