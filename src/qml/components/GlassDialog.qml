import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// A modal panel of black glass. Put the body text in `text` or any items as children; buttons go in `buttons`.
Popup {
    id: dialog

    property alias buttons: buttonRow.data
    default property alias content: extra.data
    property string text
    property string title

    function focusDefaultButton() {
        let fallback = null;
        let safeSolid = null;
        const buttons = buttonRow.children;
        for (let i = 0; i < buttons.length; ++i) {
            const button = buttons[i];
            if (!button.visible || button.enabled === false || button.width < 2)
                continue;
            if (fallback === null)
                fallback = button;
            // Destructive confirms keep focus on Cancel (or another non-danger action).
            if (button.danger)
                continue;
            if (safeSolid === null && button.solid)
                safeSolid = button;
            if (fallback.danger)
                fallback = button;
        }
        (safeSolid || fallback)?.forceActiveFocus();
    }

    anchors.centerIn: Overlay.overlay
    closePolicy: Popup.CloseOnEscape
    focus: true
    modal: true
    padding: 24
    // Popup.parent stays the declaring item, which may have no size of its own. Size from the overlay.
    width: Math.min(460, Math.max(280, (Overlay.overlay ? Overlay.overlay.width : 460) - 40))

    Overlay.modal: Rectangle {
        color: "#99050608"
    }
    background: GlassSurface {
        elevated: true
        radius: 20
    }
    contentItem: Column {
        spacing: 14

        VText {
            font.pixelSize: 18
            font.weight: Font.ExtraBold
            text: dialog.title
            width: parent.width
            wrapMode: Text.Wrap
        }

        VText {
            color: Theme.glassMuted
            font.pixelSize: 14
            font.weight: Font.Normal
            lineHeight: 1.35
            linkColor: Theme.ledBlue
            text: Theme.linkify(dialog.text)
            textFormat: Text.StyledText
            visible: dialog.text !== ""
            width: parent.width
            wrapMode: Text.Wrap

            onLinkActivated: link => Qt.openUrlExternally(link)
        }

        Column {
            id: extra

            spacing: 8
            width: parent.width
        }

        Row {
            id: buttonRow

            anchors.right: parent.right
            spacing: 8
            topPadding: 6
        }
    }
    enter: Transition {
        ParallelAnimation {
            NumberAnimation {
                duration: Theme.durationFast
                easing.type: Theme.easeOut
                from: 0
                property: "opacity"
                to: 1
            }

            NumberAnimation {
                duration: Theme.durationMed
                easing.type: Theme.easeOut
                from: 0.96
                property: "scale"
                to: 1
            }
        }
    }
    exit: Transition {
        ParallelAnimation {
            NumberAnimation {
                duration: Theme.durationFast
                easing.type: Theme.easeIn
                from: 1
                property: "opacity"
                to: 0
            }

            NumberAnimation {
                duration: Theme.durationFast
                easing.type: Theme.easeIn
                from: 1
                property: "scale"
                to: 0.98
            }
        }
    }

    Component.onDestruction: if (visible)
                                 Nav.popupShown(false)
    // A gamepad (and the keyboard) lands on the constructive solid button. Danger stays one deliberate step away.
    onOpened: Qt.callLater(dialog.focusDefaultButton)
    onVisibleChanged: Nav.popupShown(visible)
}
