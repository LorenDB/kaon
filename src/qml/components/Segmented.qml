pragma ComponentBehavior: Bound

import QtQuick

import dev.lorendb.kaon

// Stereo's segmented control: a recessed pill housing with a sliding active thumb.
// With no width set it stays on one line; give it a width and long lists wrap.
Item {
    id: seg

    // What a screen reader calls the group of options. Each option is read by its own label.
    property string accessibleName
    readonly property Item activeItem: {
        const cur = seg.current;
        for (let i = 0; i < seg.options.length; ++i)
            if (seg.options[i].id === cur && i < rep.count)
                return rep.itemAt(i);
        return null;
    }
    property bool animateThumb: false
    property var current
    property real naturalWidth: 0
    property var options: [] // [{ id, label }]
    readonly property int pad: 3
    property bool shellStyle: false
    readonly property bool singleLine: flow.implicitHeight <= 30

    signal picked(var key)

    function recomputeWidth() {
        let total = 0;
        let visibleCount = 0;
        for (let i = 0; i < rep.count; ++i) {
            const item = rep.itemAt(i);
            if (!item)
                continue;
            total += item.implicitWidth;
            visibleCount += 1;
        }
        if (visibleCount > 1)
            total += (visibleCount - 1) * flow.spacing;
        naturalWidth = total;
    }

    Accessible.name: accessibleName
    Accessible.role: Accessible.Grouping
    implicitHeight: flow.implicitHeight + pad * 2
    implicitWidth: naturalWidth + pad * 2

    Component.onCompleted: {
        recomputeWidth();
        Qt.callLater(() => seg.animateThumb = true);
    }

    // Recessed housing track hugging the options cleanly even when wrapping is allowed.
    Rectangle {
        border.color: seg.shellStyle ? Theme.shellLine : Theme.glassLine
        border.width: 1
        color: seg.shellStyle ? Theme.shellDeep : Theme.glassPanel
        height: flow.height + seg.pad * 2
        radius: seg.singleLine ? height / 2 : 14
        width: flow.width + seg.pad * 2

        // Sliding active pill indicator.
        Rectangle {
            id: thumb

            border.color: seg.shellStyle ? Theme.shellHighlight : Theme.glassHairline
            border.width: 1
            color: seg.shellStyle ? Theme.shell : Theme.glassRaised
            height: seg.activeItem ? seg.activeItem.height : 0
            radius: height / 2
            visible: seg.activeItem !== null && width > 0
            width: seg.activeItem ? seg.activeItem.width : 0
            x: seg.activeItem ? seg.activeItem.x + seg.pad : seg.pad
            y: seg.activeItem ? seg.activeItem.y + seg.pad : seg.pad

            Behavior on width {
                enabled: seg.animateThumb

                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }
            Behavior on x {
                enabled: seg.animateThumb

                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }
            Behavior on y {
                enabled: seg.animateThumb

                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }
        }
    }

    Flow {
        id: flow

        spacing: 2
        width: seg.width > 0 ? Math.min(seg.naturalWidth, Math.max(0, seg.width - seg.pad * 2)) : seg.naturalWidth
        x: seg.pad
        y: seg.pad

        Repeater {
            id: rep

            model: seg.options

            onCountChanged: seg.recomputeWidth()

            Item {
                id: opt

                readonly property bool active: seg.current === modelData.id
                required property var modelData

                Accessible.checkable: true
                Accessible.checked: active
                Accessible.name: modelData.label
                Accessible.role: Accessible.RadioButton
                activeFocusOnTab: true
                height: 26
                implicitWidth: optText.implicitWidth + 24
                width: implicitWidth

                Accessible.onPressAction: seg.picked(modelData.id)
                Component.onCompleted: seg.recomputeWidth()
                Keys.onEnterPressed: seg.picked(modelData.id)
                Keys.onReturnPressed: seg.picked(modelData.id)
                Keys.onSpacePressed: seg.picked(modelData.id)
                onImplicitWidthChanged: seg.recomputeWidth()

                Rectangle {
                    anchors.fill: parent
                    color: !opt.active && optMouse.containsMouse ? (seg.shellStyle ? Theme.shellHighlight : "#14ffffff") :
                                                                   "transparent"

                    radius: height / 2

                    Behavior on color {
                        ColorAnimation {
                            duration: Theme.durationFast
                        }
                    }
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: -3
                    border.color: Theme.ledBlue
                    border.width: 2
                    color: "transparent"
                    radius: height / 2
                    visible: opt.activeFocus
                }

                VText {
                    id: optText

                    Accessible.ignored: true
                    anchors.centerIn: parent
                    color: opt.active ? (seg.shellStyle ? Theme.ink : Theme.glassText) : (seg.shellStyle ? Theme.inkMuted :
                                                                                                           Theme.glassMuted)
                    font.pixelSize: 13
                    font.weight: Font.Bold
                    text: opt.modelData.label

                    Behavior on color {
                        ColorAnimation {
                            duration: Theme.durationFast
                        }
                    }
                }

                MouseArea {
                    id: optMouse

                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    hoverEnabled: true

                    onClicked: seg.picked(opt.modelData.id)
                }
            }
        }
    }
}
