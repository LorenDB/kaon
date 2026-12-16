import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// The downloads people started, with a way to stop each one or all of them. Opened from the status strip.
Popup {
    id: pop

    function focusFirst() {
        focusTarget(0);
    }

    function focusTarget(index) {
        const targets = focusTargets();
        if (targets.length > 0)
            targets[Math.max(0, Math.min(index, targets.length - 1))].forceActiveFocus();
    }

    // The Cancel buttons that can take focus, top to bottom, then Cancel all
    function focusTargets() {
        const out = [];
        for (let i = 0; i < rows.count; ++i) {
            const row = rows.itemAt(i);
            // A row hands focus to its Cancel button, which can't be pressed while unpacking
            if (row && row.enabled && downloads.get(i).phase !== "unpacking")
                out.push(row);
        }
        if (cancelAll.visible)
            out.push(cancelAll);
        return out;
    }

    function focusedTarget() {
        const targets = focusTargets();
        for (let i = 0; i < targets.length; ++i) {
            if (targets[i].activeFocus)
                return i;
        }
        return -1;
    }

    // Window shortcuts don't reach an open popup, so it moves its own focus
    function navigate(event) {
        const current = focusedTarget();
        if (event.key === Qt.Key_Up)
            focusTarget(current - 1);
        else if (event.key === Qt.Key_Down)
            focusTarget(current < 0 ? 0 : current + 1);
        else if (event.key === Qt.Key_Home)
            focusTarget(0);
        else if (event.key === Qt.Key_End)
            focusTarget(focusTargets().length - 1);
        else
            return;
        event.accepted = true;
    }

    // Brings the rows in line with the queue in place, matched by id, so rows that stay keep their focus. A cancelled
    // row hands the focus to the one that takes its place.
    function sync() {
        const queue = DownloadManager.queue;
        const focused = focusedTarget();
        const ids = queue.map(download => download.id);
        for (let i = downloads.count - 1; i >= 0; --i) {
            if (ids.indexOf(downloads.get(i).downloadId) < 0)
                downloads.remove(i);
        }
        for (let i = 0; i < queue.length; ++i) {
            const download = queue[i];
            let at = -1;
            for (let j = i; j < downloads.count; ++j) {
                if (downloads.get(j).downloadId === download.id) {
                    at = j;
                    break;
                }
            }
            if (at < 0) {
                downloads.insert(i, {
                                     "downloadId": download.id,
                                     "name": download.name,
                                     "phase": download.state
                                 });
                continue;
            }
            if (at !== i)
                downloads.move(at, i, 1);
            if (downloads.get(i).name !== download.name)
                downloads.setProperty(i, "name", download.name);
            if (downloads.get(i).phase !== download.state)
                downloads.setProperty(i, "phase", download.state);
        }
        if (pop.opened && focused >= 0 && focusedTarget() < 0)
            focusTarget(focused);
    }

    // The button that opens this toggles it. Closing on a press there too would reopen it on the click that follows.
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
    margins: 8
    padding: 14
    width: 380

    background: GlassSurface {
        elevated: true
        radius: 18
    }
    contentItem: Column {
        spacing: 10

        Keys.onPressed: event => pop.navigate(event)

        VText {
            color: Theme.glassMuted
            font.pixelSize: 12
            font.weight: Font.Bold
            text: "Downloads"
        }

        Column {
            spacing: 2
            width: parent.width

            Repeater {
                id: rows

                model: ListModel {
                    id: downloads
                }

                FocusScope {
                    id: row

                    required property int downloadId
                    required property string name
                    required property string phase

                    height: 44
                    width: parent.width

                    Column {
                        anchors.left: parent.left
                        anchors.right: cancel.left
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 2

                        VText {
                            elide: Text.ElideRight
                            font.pixelSize: 13
                            font.weight: Font.Bold
                            text: row.name
                            width: parent.width
                        }

                        VText {
                            color: Theme.glassMuted
                            font.pixelSize: 12
                            text: {
                                if (row.phase === "unpacking")
                                    return "Unpacking. This can't be stopped.";
                                if (row.phase === "downloading")
                                    return DownloadManager.progress >= 0 ? "Downloading · " + Math.round(
                                                                               DownloadManager.progress * 100) + "%" :
                                                                           "Downloading";
                                return "Waiting";
                            }
                            width: parent.width
                        }
                    }

                    VButton {
                        id: cancel

                        accessibleName: "Cancel " + row.name
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        enabled: row.phase !== "unpacking"
                        focus: true
                        icon: "x"
                        quiet: true
                        small: true
                        text: "Cancel"

                        onClicked: DownloadManager.cancel(row.downloadId)
                    }
                }
            }
        }

        VButton {
            id: cancelAll

            anchors.right: parent.right
            danger: true
            small: true
            text: "Cancel all"
            visible: DownloadManager.queue.length > 1

            onClicked: {
                DownloadManager.cancelAll();
                pop.close();
            }
        }
    }

    Component.onCompleted: sync()
    Component.onDestruction: Nav.popupShown(pop, false)
    onOpened: Qt.callLater(pop.focusFirst)
    onVisibleChanged: Nav.popupShown(pop, visible)

    Connections {
        function onQueueChanged() {
            pop.sync();
            // Nothing left to show
            if (DownloadManager.queue.length === 0)
                pop.close();
        }

        target: DownloadManager
    }
}
