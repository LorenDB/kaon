pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// A short menu for actions that don't earn a button of their own.
Popup {
    id: menu

    // [{ icon, text, run }]. Entries that are null are left out, so a caller can write `condition ? {...} : null`.
    property var actions: []
    readonly property var entries: actions.filter(action => !!action)
    // The text of the row that had focus last, for finding it again after the rows are rebuilt
    property string focusedText: ""
    property int lastFocusedIndex: 0

    function focusFirst() {
        focusRow(0);
    }

    function focusRow(index) {
        const row = rows.itemAt(Math.max(0, Math.min(index, rows.count - 1)));
        if (row)
            row.forceActiveFocus();
    }

    function focusedIndex() {
        for (let i = 0; i < rows.count; ++i) {
            if (rows.itemAt(i)?.activeFocus)
                return i;
        }
        return -1;
    }

    // Window shortcuts don't reach an open menu, so it moves its own focus
    function navigate(event) {
        const current = focusedIndex();
        if (event.key === Qt.Key_Up)
            focusRow(current < 0 ? rows.count - 1 : current - 1);
        else if (event.key === Qt.Key_Down)
            focusRow(current + 1);
        else if (event.key === Qt.Key_Home)
            focusRow(0);
        else if (event.key === Qt.Key_End)
            focusRow(rows.count - 1);
        else
            return;
        event.accepted = true;
    }

    // A change in how many rows there are builds them all again, which drops the focus. Put it back on the same entry,
    // or the row in its place.
    function restoreFocus() {
        if (!menu.opened || focusedIndex() >= 0)
            return;
        for (let i = 0; i < rows.count; ++i) {
            if (menu.entries[i]?.text === menu.focusedText) {
                focusRow(i);
                return;
            }
        }
        focusRow(menu.lastFocusedIndex);
    }

    // The menu's own button toggles it. Closing on a press there too would reopen it on the click that follows.
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
    margins: 8
    padding: 6
    width: 240

    background: GlassSurface {
        elevated: true
        radius: 16
    }
    contentItem: Column {
        Accessible.role: Accessible.PopupMenu
        spacing: 2

        Keys.onPressed: event => menu.navigate(event)

        Repeater {
            id: rows

            // A count rather than the list. The actions are rebuilt whenever a game's status changes, and a new list
            // would replace every row, and the focus with it, while the menu is open.
            model: menu.entries.length

            onItemAdded: Qt.callLater(menu.restoreFocus)

            Item {
                id: row

                readonly property var action: menu.entries[index] ?? ({})
                required property int index

                function trigger() {
                    const run = action.run;
                    menu.close();
                    if (run)
                        run();
                }

                Accessible.name: action.text ?? ""
                Accessible.role: Accessible.MenuItem
                activeFocusOnTab: true
                height: 38
                width: parent.width

                Accessible.onPressAction: trigger()
                Keys.onEnterPressed: trigger()
                Keys.onReturnPressed: trigger()
                Keys.onSpacePressed: trigger()
                onActiveFocusChanged: {
                    if (!activeFocus)
                        return;
                    menu.focusedText = action.text ?? "";
                    menu.lastFocusedIndex = index;
                }

                Rectangle {
                    anchors.fill: parent
                    color: rowMouse.containsMouse || row.activeFocus ? Theme.glassRaised : "transparent"
                    radius: 11
                }

                Rectangle {
                    anchors.fill: parent
                    border.color: Theme.ledBlue
                    border.width: 2
                    color: "transparent"
                    radius: 11
                    visible: row.activeFocus
                }

                Icon {
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.glassMuted
                    name: row.action.icon ?? ""
                    size: 16
                    stroke: 2
                    x: 12
                }

                VText {
                    anchors.verticalCenter: parent.verticalCenter
                    elide: Text.ElideRight
                    font.pixelSize: 13
                    font.weight: Font.Bold
                    text: row.action.text ?? ""
                    width: parent.width - x - 12
                    x: 38
                }

                MouseArea {
                    id: rowMouse

                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    hoverEnabled: true

                    onClicked: row.trigger()
                }
            }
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

    Component.onDestruction: Nav.popupShown(menu, false)
    onOpened: Qt.callLater(menu.focusFirst)
    onVisibleChanged: Nav.popupShown(menu, visible)
}
