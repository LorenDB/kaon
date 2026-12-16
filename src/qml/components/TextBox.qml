import QtQuick

import dev.lorendb.kaon

// A text field set into the glass.
Rectangle {
    id: box

    // What a screen reader calls the field, for when the label above it isn't part of it
    property string accessibleName: placeholder
    // A token or other secret. Characters stay visible while the field is being edited.
    property bool conceal: false
    property alias input: textInput
    property string placeholder
    property alias text: textInput.text

    border.color: textInput.activeFocus ? Theme.glassMuted : Theme.glassLine
    border.width: 1.5
    color: Theme.glassPanel
    implicitHeight: 38
    implicitWidth: 320
    radius: 12

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.IBeamCursor

        onClicked: mouse => {
            textInput.forceActiveFocus();
            textInput.cursorPosition = mouse.x < textInput.x ? 0 : textInput.text.length;
        }
    }

    TextInput {
        id: textInput

        Accessible.name: box.accessibleName
        Accessible.passwordEdit: box.conceal
        activeFocusOnTab: true
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.leftMargin: 14
        anchors.right: parent.right
        anchors.rightMargin: 14
        anchors.top: parent.top
        clip: true
        color: Theme.glassText
        echoMode: box.conceal ? TextInput.PasswordEchoOnEdit : TextInput.Normal
        font.family: Theme.font
        font.pixelSize: 14
        inputMethodHints: box.conceal ? Qt.ImhSensitiveData | Qt.ImhNoPredictiveText : Qt.ImhNone
        selectByMouse: true
        selectedTextColor: Theme.glass
        selectionColor: Theme.glassMuted
        verticalAlignment: TextInput.AlignVCenter

        VText {
            Accessible.ignored: true
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.glassFaint
            font.pixelSize: 14
            text: box.placeholder
            visible: textInput.text === "" && !textInput.activeFocus
        }
    }
}
