import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// A modal panel of black glass. Put the body text in `text` or any items as children; buttons go in `buttons`.
Popup {
    id: dialog

    property alias buttons: buttonRow.data
    default property alias content: extra.data
    // As tall as the window allows. A longer body scrolls, and the buttons stay in sight under it.
    readonly property real maxHeight: Math.max(200, (Overlay.overlay ? Overlay.overlay.height : 480) - 40)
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

    // Window shortcuts don't reach a modal dialog, so it hands the arrow keys to the focus ring itself. A text field
    // has already used what it needs. Home and End go to the ends of a list in the body, like the executable picker.
    function navigate(event) {
        const dx = event.key === Qt.Key_Left ? -1 : event.key === Qt.Key_Right ? 1 : 0;
        const dy = event.key === Qt.Key_Up ? -1 : event.key === Qt.Key_Down ? 1 : 0;
        if (dx !== 0 || dy !== 0) {
            Nav.moveFocus(dx, dy);
            event.accepted = true;
            return;
        }
        if (event.key !== Qt.Key_Home && event.key !== Qt.Key_End)
            return;
        const items = [];
        const stack = [extra];
        while (stack.length) {
            const item = stack.shift();
            if (!item.visible || !item.enabled)
                continue;
            if (item.activeFocusOnTab)
                items.push(item);
            for (let i = 0; i < item.children.length; ++i)
                stack.push(item.children[i]);
        }
        if (items.length === 0)
            return;
        items.sort((a, b) => a.mapToItem(extra, 0, 0).y - b.mapToItem(extra, 0, 0).y);
        items[event.key === Qt.Key_Home ? 0 : items.length - 1].forceActiveFocus();
        event.accepted = true;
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

        Keys.onPressed: event => dialog.navigate(event)

        Item {
            height: Math.min(bodyColumn.height, dialog.maxHeight - dialog.topPadding - dialog.bottomPadding - parent.spacing
                             - buttonRow.height)
            width: parent.width

            Flickable {
                id: body

                // Focus rings reach a few pixels past their item, so the clip stands off the body by as much. On the
                // right there is room for the scroll bar in the dialog's padding.
                readonly property int inset: 6

                anchors.bottomMargin: -inset
                anchors.fill: parent
                anchors.leftMargin: -inset
                anchors.rightMargin: -dialog.rightPadding + 4
                anchors.topMargin: -inset
                boundsBehavior: Flickable.StopAtBounds
                clip: interactive
                contentHeight: bodyColumn.height + 2 * inset
                interactive: contentHeight > height + 1

                ScrollBar.vertical: GlassScrollBar {
                }

                Column {
                    id: bodyColumn

                    spacing: 14
                    width: body.parent.width
                    x: body.inset
                    y: body.inset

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
                }
            }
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

    Component.onDestruction: Nav.popupShown(dialog, false)
    onAboutToShow: body.contentY = 0
    // A gamepad (and the keyboard) lands on the constructive solid button. Danger stays one deliberate step away.
    onOpened: Qt.callLater(dialog.focusDefaultButton)
    onVisibleChanged: Nav.popupShown(dialog, visible)
}
