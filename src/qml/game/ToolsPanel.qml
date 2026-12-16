import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// Optional tools for one game, one switch each. The list stays folded until someone wants it, so a growing number
// of tools doesn't push everything else down the page. Their downloads are on the Mods page.
Column {
    id: panel

    property Game game: null

    // Open/closed is remembered per game so leaving one open doesn't open the next.
    readonly property string gameKey: game ? (String(game.store) + "/" + game.settingsId) : ""
    readonly property int onCount: tools.filter(tool => tool.on).length
    // Rows from GameStatus.tools()
    property var tools: []
    property bool toolsOpen: false
    property var toolsOpenByGame: ({})

    function setToolsOpen(open) {
        toolsOpen = open;
        if (gameKey === "")
            return;
        const next = Object.assign({}, toolsOpenByGame);
        next[gameKey] = open;
        toolsOpenByGame = next;
    }

    // tools is a new list on every status change. The rows follow it by mod, moving and adding, so a row whose tool
    // stays is never rebuilt: its switch keeps keyboard focus, and its DLL menu stays open.
    function syncRows() {
        const mods = tools.map(tool => tool.mod);
        for (let i = toolRows.count - 1; i >= 0; --i)
            if (mods.indexOf(toolRows.get(i).mod) < 0)
                toolRows.remove(i);
        for (let i = 0; i < mods.length; ++i) {
            if (i < toolRows.count && toolRows.get(i).mod === mods[i])
                continue;
            let from = -1;
            for (let j = i + 1; j < toolRows.count; ++j) {
                if (toolRows.get(j).mod === mods[i]) {
                    from = j;
                    break;
                }
            }
            if (from >= 0)
                toolRows.move(from, i, 1);
            else
                toolRows.insert(i, {
                                    "mod": mods[i]
                                });
        }
    }

    // The switch stays as it is until the removal is confirmed. Turning a tool on does not ask.
    function toggle(tool) {
        const mod = tool.mod;
        if (!tool.on) {
            GameStatus.toggleTool(game, mod);
            return;
        }
        // game is read when the answer comes: a rescan may have replaced the object by then
        Nav.confirm("Turn off " + mod.name + "?", "Turning it off removes " + mod.name + " from this game.", "Turn off",
                    () => GameStatus.toggleTool(panel.game, mod), true);
    }

    spacing: 4
    visible: tools.length > 0
    width: parent ? parent.width : 0

    Component.onCompleted: syncRows()
    onGameKeyChanged: toolsOpen = gameKey !== "" && toolsOpenByGame[gameKey] === true
    onToolsChanged: syncRows()

    ListModel {
        id: toolRows
    }

    Item {
        id: heading

        activeFocusOnTab: true
        height: 32
        width: parent.width

        Keys.onEnterPressed: panel.setToolsOpen(!panel.toolsOpen)
        Keys.onReturnPressed: panel.setToolsOpen(!panel.toolsOpen)
        Keys.onSpacePressed: panel.setToolsOpen(!panel.toolsOpen)

        Rectangle {
            anchors.fill: parent
            anchors.leftMargin: -8
            anchors.rightMargin: -8
            border.color: heading.activeFocus ? Theme.ledBlue : "transparent"
            border.width: 2
            color: headingMouse.containsMouse ? Theme.glassHover : "transparent"
            radius: height / 2
        }

        Icon {
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.glassFaint
            name: "forward"
            rotation: panel.toolsOpen ? 90 : 0
            size: 14
            stroke: 2.2

            Behavior on rotation {
                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }
        }

        VText {
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.glassFaint
            font.pixelSize: 12
            font.weight: Font.Bold
            text: "Optional tools"
            x: 22
        }

        // Folded, the heading still says whether anything in it is switched on
        Row {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 7
            visible: !panel.toolsOpen

            Led {
                anchors.verticalCenter: parent.verticalCenter
                color: Theme.ledGreen
                size: 7
                visible: panel.onCount > 0
            }

            VText {
                anchors.verticalCenter: parent.verticalCenter
                color: panel.onCount > 0 ? Theme.glassMuted : Theme.glassFaint
                font.pixelSize: 12
                text: panel.onCount === 0 ? panel.tools.length + " available" : panel.onCount === 1 ? panel.tools.find(tool
                                                                                                                       => tool.on).mod.name
                                                                                                      + " is on" :
                                                                                                      panel.onCount + " on"
            }
        }

        MouseArea {
            id: headingMouse

            anchors.fill: parent
            anchors.leftMargin: -8
            anchors.rightMargin: -8
            cursorShape: Qt.PointingHandCursor
            hoverEnabled: true

            onClicked: panel.setToolsOpen(!panel.toolsOpen)
        }
    }

    Item {
        id: body

        clip: true
        enabled: panel.toolsOpen
        height: panel.toolsOpen ? toolsCol.height : 0
        opacity: panel.toolsOpen ? 1 : 0
        width: parent.width

        Behavior on height {
            NumberAnimation {
                duration: Theme.durationMed
                easing.type: Theme.easeInOut
            }
        }
        Behavior on opacity {
            NumberAnimation {
                duration: Theme.durationFast
                easing.type: Theme.easeOut
            }
        }

        Column {
            id: toolsCol

            spacing: 4
            width: parent.width

            Repeater {
                model: toolRows

                Item {
                    id: row

                    // Plain strings, so the DLL menu is only rebuilt when the names or the choice change
                    readonly property string dllChoice: modelData.dllChoice
                    readonly property string dllChoices: modelData.dllChoices.join("\n")
                    required property Mod mod
                    // This tool's row from GameStatus.tools(). A row on its way out gets a quiet stand-in.
                    readonly property var modelData: panel.tools.find(tool => tool.mod === mod) ?? ({
                                                                                                        "mod": mod,
                                                                                                        "on": false,
                                                                                                        "working": false,
                                                                                                        "enabled": false,
                                                                                                        "detail": "",
                                                                                                        "update": null,
                                                                                                        "dllChoices": [],
                                                                                                        "dllChoice": ""
                                                                                                    })
                    // What the tool is doing here when there is something to say, and otherwise what it is for
                    readonly property string note: modelData.detail !== "" ? modelData.detail : mod.description

                    height: Math.max(labels.height, toggle.height) + 8
                    width: toolsCol.width

                    Column {
                        id: labels

                        anchors.left: parent.left
                        anchors.right: dllButton.visible ? dllButton.left : updateButton.visible ? updateButton.left : toggle.left
                        anchors.rightMargin: 14
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 1

                        Row {
                            width: parent.width

                            VText {
                                ToolTip.delay: 500
                                ToolTip.text: row.modelData.mod.name
                                ToolTip.visible: truncated && toolNameHover.hovered
                                elide: Text.ElideRight
                                font.pixelSize: 14
                                font.weight: Font.Bold
                                text: row.modelData.mod.name
                                width: Math.max(0, Math.min(implicitWidth, parent.width - runtime.implicitWidth))

                                HoverHandler {
                                    id: toolNameHover
                                }
                            }

                            VText {
                                id: runtime

                                color: Theme.glassMuted
                                font.pixelSize: 14
                                font.weight: Font.Normal
                                text: row.modelData.mod.vrRuntime !== "" ? " · " + row.modelData.mod.vrRuntime : ""
                                visible: text !== ""
                            }
                        }

                        VText {
                            color: row.modelData.detail !== "" ? Theme.glassMuted : Theme.glassFaint
                            font.pixelSize: 12
                            lineHeight: 1.2
                            text: row.note
                            visible: text !== ""
                            width: parent.width
                            wrapMode: Text.Wrap
                        }
                    }

                    // The name the tool's DLL goes in under, for a tool that can take more than one. It only changes
                    // while the tool is off.
                    VButton {
                        id: dllButton

                        ToolTip.delay: 500
                        ToolTip.text: row.modelData.on ? "Turn " + row.modelData.mod.name + " off to load it as another DLL"
                                                       : "Load " + row.modelData.mod.name + " as another DLL"
                        ToolTip.visible: hovered
                        anchors.right: updateButton.visible ? updateButton.left : toggle.left
                        anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        enabled: !row.modelData.on && !row.modelData.working
                        icon: "down"
                        quiet: true
                        small: true
                        text: row.modelData.dllChoice
                        visible: row.modelData.dllChoices.length > 1

                        onClicked: dllMenu.opened ? dllMenu.close() : dllMenu.open()

                        GlassMenu {
                            id: dllMenu

                            // Built from the strings above, not from modelData, so a status change elsewhere leaves an
                            // open menu and its focused entry alone
                            actions: row.dllChoices.split("\n").map(name => ({
                                                                              "icon": name === row.dllChoice ? "check" : "",
                                                                              "text": name,
                                                                              "run": () => row.mod.setProxyDllChoice(panel.game, name)
                                                                          }))
                            width: 180
                            x: dllButton.width - width
                            y: dllButton.height + 4
                        }
                    }

                    // An older version is in this game. Installing the newest over it keeps the tool's settings.
                    VButton {
                        id: updateButton

                        ToolTip.delay: 500
                        ToolTip.text: row.modelData.update ? row.modelData.mod.releaseTitle(row.modelData.update) + " is out"
                                                           : ""
                        ToolTip.visible: hovered && row.modelData.update !== null
                        anchors.right: toggle.left
                        anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        icon: "download"
                        small: true
                        text: "Update"
                        visible: row.modelData.update !== null && row.modelData.update !== undefined

                        onClicked: GameStatus.updateMod(row.modelData.mod, panel.game)
                    }

                    ToggleSwitch {
                        id: toggle

                        accessibleName: row.modelData.mod.name
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        checked: row.modelData.on
                        enabled: row.modelData.enabled

                        onToggled: panel.toggle(row.modelData)
                    }
                }
            }
        }
    }
}
