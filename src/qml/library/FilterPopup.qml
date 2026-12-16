import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// Engine, app type, feature, and store filters. Most people never open this.
Popup {
    id: pop

    readonly property bool manyStores: [Steam.count, Heroic.count, Epic.count, Itch.count, CustomGames.count].filter(c => c
                                                                                                                          > 0).length
    > 1

    function focusFirst() {
        const stack = [contentItem];
        while (stack.length) {
            const item = stack.shift();
            if (!item || item.visible === false)
                continue;
            if (item.activeFocusOnTab && item.enabled !== false && item.width > 1) {
                item.forceActiveFocus();
                return;
            }
            const kids = item.children;
            for (let i = 0; kids && i < kids.length; ++i)
                stack.push(kids[i]);
        }
    }

    margins: 8
    padding: 16
    width: 330

    background: GlassSurface {
        elevated: true
        radius: 18
    }
    contentItem: Flickable {
        id: sheet

        // The chip list can run past a short window. Scrolling the sheet keeps Clear filters reachable.
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        contentHeight: body.implicitHeight
        contentWidth: width
        flickableDirection: Flickable.VerticalFlick
        implicitHeight: Math.min(body.implicitHeight, Math.max(160, (Overlay.overlay ? Overlay.overlay.height : 480) - 80))
        interactive: contentHeight > height

        ScrollBar.vertical: GlassScrollBar {
            bottomPadding: 4
            topPadding: 4
        }

        // Window shortcuts don't reach an open popup, so the arrow keys move the focus ring from here
        Keys.onPressed: event => {
            const dx = event.key === Qt.Key_Left ? -1 : event.key === Qt.Key_Right ? 1 : 0;
            const dy = event.key === Qt.Key_Up ? -1 : event.key === Qt.Key_Down ? 1 : 0;
            if (dx !== 0 || dy !== 0) {
                Nav.moveFocus(dx, dy);
                event.accepted = true;
            }
        }

        Column {
            id: body

            spacing: 10
            width: sheet.width - (sheet.interactive ? 16 : 0)

            VText {
                color: Theme.glassMuted
                font.pixelSize: 12
                font.weight: Font.Bold
                text: "Engine (a best guess)"
            }

            Flow {
                spacing: 6
                width: parent.width

                Repeater {
                    model: [
                        {
                            "value": Game.Unreal,
                            "label": "Unreal"
                        },
                        {
                            "value": Game.Unity,
                            "label": "Unity"
                        },
                        {
                            "value": Game.Source,
                            "label": "Source"
                        },
                        {
                            "value": Game.Godot,
                            "label": "Godot"
                        },
                        {
                            "value": Game.UnknownEngine,
                            "label": "Other"
                        }
                    ]

                    Chip {
                        required property var modelData

                        checked: GamesFilterModel.isEngineFilterSet(modelData.value, GamesFilterModel.filterRevision)
                        showLed: false
                        text: modelData.label

                        onToggled: GamesFilterModel.setEngineFilter(modelData.value, !checked)
                    }
                }
            }

            VText {
                color: Theme.glassMuted
                font.pixelSize: 12
                font.weight: Font.Bold
                text: "Kind of app"
                topPadding: 4
            }

            Flow {
                spacing: 6
                width: parent.width

                Repeater {
                    model: [
                        {
                            "value": Game.Game,
                            "label": "Game"
                        },
                        {
                            "value": Game.Demo,
                            "label": "Demo"
                        },
                        {
                            "value": Game.App,
                            "label": "Application"
                        },
                        {
                            "value": Game.Tool,
                            "label": "Tool"
                        },
                        {
                            "value": Game.Music,
                            "label": "Music"
                        },
                        {
                            "value": Game.Other,
                            "label": "Other"
                        }
                    ]

                    Chip {
                        required property var modelData

                        checked: GamesFilterModel.isTypeFilterSet(modelData.value, GamesFilterModel.filterRevision)
                        showLed: false
                        text: modelData.label

                        onToggled: GamesFilterModel.setTypeFilter(modelData.value, !checked)
                    }
                }
            }

            VText {
                color: Theme.glassMuted
                font.pixelSize: 12
                font.weight: Font.Bold
                text: "Features"
                topPadding: 4
            }

            Flow {
                spacing: 6
                width: parent.width

                Repeater {
                    model: [
                        {
                            "value": Game.Flatscreen,
                            "label": "Flatscreen"
                        },
                        {
                            "value": Game.VR,
                            "label": "VR"
                        },
                        {
                            "value": Game.Anticheat,
                            "label": "Anticheat"
                        }
                    ]

                    Chip {
                        required property var modelData

                        checked: GamesFilterModel.isFeatureFilterSet(modelData.value, GamesFilterModel.filterRevision)
                        showLed: false
                        text: modelData.label

                        onToggled: GamesFilterModel.setFeatureFilter(modelData.value, !checked)
                    }
                }
            }

            Segmented {
                current: GamesFilterModel.featureFilterType
                options: [
                    {
                        "id": GamesFilterModel.HasAnyFilter,
                        "label": "Match any"
                    },
                    {
                        "id": GamesFilterModel.HasAllFilters,
                        "label": "Match all"
                    }
                ]

                onPicked: key => GamesFilterModel.featureFilterType = key
            }

            VText {
                color: Theme.glassMuted
                font.pixelSize: 12
                font.weight: Font.Bold
                text: "Store"
                topPadding: 4
                visible: pop.manyStores
            }

            Flow {
                spacing: 6
                visible: pop.manyStores
                width: parent.width

                Repeater {
                    model: [
                        {
                            "value": Game.Steam,
                            "label": "Steam",
                            "count": Steam.count
                        },
                        {
                            "value": Game.Heroic,
                            "label": "Heroic",
                            "count": Heroic.count
                        },
                        {
                            "value": Game.Epic,
                            "label": "Epic",
                            "count": Epic.count
                        },
                        {
                            "value": Game.Itch,
                            "label": "itch",
                            "count": Itch.count
                        },
                        {
                            "value": Game.Custom,
                            "label": "Added by hand",
                            "count": CustomGames.count
                        }
                    ].filter(s => s.count > 0)

                    Chip {
                        required property var modelData

                        checked: GamesFilterModel.isStoreFilterSet(modelData.value, GamesFilterModel.filterRevision)
                        count: modelData.count
                        showLed: false
                        text: modelData.label

                        onToggled: GamesFilterModel.setStoreFilter(modelData.value, !checked)
                    }
                }
            }

            Item {
                height: clearFilters.visible ? clearFilters.height + 8 : 0
                width: parent.width

                VButton {
                    id: clearFilters

                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.topMargin: 8
                    quiet: true
                    small: true
                    text: "Clear filters"
                    visible: GamesFilterModel.filtersActive

                    onClicked: GamesFilterModel.clearFilters()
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

    Component.onDestruction: Nav.popupShown(pop, false)
    onOpened: Qt.callLater(pop.focusFirst)
    onVisibleChanged: Nav.popupShown(pop, visible)
}
