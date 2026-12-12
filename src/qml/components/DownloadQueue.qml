import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// The downloads people started, with a way to stop each one or all of them. Opened from the status strip.
Popup {
    id: pop

    function focusFirst() {
        // A row hands focus to its Cancel button
        const first = rows.itemAt(0);
        if (first)
            first.forceActiveFocus();
    }

    margins: 8
    padding: 14
    width: 380

    background: Rectangle {
        border.color: Theme.glassLine
        border.width: 1.5
        color: Theme.glassPanel
        radius: 18
    }
    contentItem: Column {
        spacing: 10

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

                model: DownloadManager.queue

                FocusScope {
                    id: row

                    required property var modelData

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
                            text: row.modelData.name
                            width: parent.width
                        }

                        VText {
                            color: Theme.glassMuted
                            font.pixelSize: 12
                            text: {
                                if (row.modelData.state === "unpacking")
                                    return "Unpacking. This can't be stopped.";
                                if (row.modelData.state === "downloading")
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

                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        enabled: row.modelData.state !== "unpacking"
                        focus: true
                        icon: "x"
                        quiet: true
                        small: true
                        text: "Cancel"

                        onClicked: DownloadManager.cancel(row.modelData.id)
                    }
                }
            }
        }

        VButton {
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

    Component.onDestruction: if (visible)
                                 Nav.popupShown(false)
    onOpened: Qt.callLater(pop.focusFirst)
    onVisibleChanged: Nav.popupShown(visible)

    // Nothing left to show
    Connections {
        function onQueueChanged() {
            if (DownloadManager.queue.length === 0)
                pop.close();
        }

        target: DownloadManager
    }
}
