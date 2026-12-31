import QtCore
import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// Every mod Kaon knows, one line each: whether it is on disk, what it is for, and which version games get. A line opens
// for the rest. Each section folds on its own, and that choice is remembered. Prerequisites starts folded. Universal
// mods cover every game on an engine, and say which engine. Game-specific ones are written for particular games.
// Optional tools are switched per game. "Hide mods for games I don't own" drops a game-specific mod when that game
// isn't in the library. Engine-wide mods stay, since they aren't written for one game.
Flickable {
    id: view

    // Ids of folded sections. A section missing from the list stays open, so a new one starts open.
    readonly property var folded: {
        if (saved.foldedJson !== "") {
            try {
                const parsed = JSON.parse(saved.foldedJson);
                if (Array.isArray(parsed))
                    return parsed;
            } catch (e) {}
        }
        // Saved before the JSON key existed, or the default
        return saved.foldedSections;
    }
    // settingsGroup of the mod whose line is open, or empty
    property string openMod: ""
    property int popupEpoch: 0
    readonly property var sections: {
        const all = GameStatus.allMods();
        const universal = all.filter(mod => mod.providesVr && !mod.gameSpecific && !mod.optional);
        const forEngine = engine => universal.filter(mod => mod.supportsEngine(engine));
        const named = [Game.Unreal, Game.Unity, Game.Source, Game.Godot];
        return [
                    {
                        "id": "universal",
                        "title": "Universal mods",
                        "note": "One mod covers every game on that engine.",
                        // Engine groups inside the card. The other sections are one flat list each.
                        "groups": [
                            {
                                "title": "Unreal Engine",
                                "mods": forEngine(Game.Unreal)
                            },
                            {
                                "title": "Unity",
                                "mods": forEngine(Game.Unity)
                            },
                            {
                                "title": "Source",
                                "mods": forEngine(Game.Source)
                            },
                            {
                                "title": "Godot",
                                "mods": forEngine(Game.Godot)
                            },
                            {
                                "title": "Other engines",
                                "mods": universal.filter(mod => !named.some(engine => mod.supportsEngine(engine)))
                            }
                        ].filter(group => group.mods.length > 0)
                    },
                    {
                        "id": "games",
                        "title": "Game-specific mods",
                        "note": "Made for particular games.",
                        "groups": [
                            {
                                "mods": all.filter(mod => mod.providesVr && mod.gameSpecific && !mod.optional && view.listed(
                                                              mod))
                            }
                        ]
                    },
                    {
                        "id": "tools",
                        "title": "Optional tools",
                        "note": "Each game has its own switch for these, on that game's page.",
                        "groups": [
                            {
                                "mods": all.filter(mod => mod.optional)
                            }
                        ]
                    },
                    {
                        "id": "prerequisites",
                        "title": "Prerequisites",
                        "note": "Kaon puts these into a game when one of the mods above needs them.",
                        "groups": [
                            {
                                "mods": all.filter(mod => !mod.providesVr && !mod.optional)
                            }
                        ]
                    }
                ].filter(section => view.modCount(section) > 0);
    }
    readonly property bool shown: parent !== null && parent.visible
    readonly property bool wide: width > 720

    // Game-specific mods can be limited to games in the library. Anything else is always listed.
    function listed(mod) {
        if (!saved.hideUnowned || !mod.gameSpecific)
            return true;
        // Read these so the list is built again when a scan publishes. A scan that hasn't published yet has nothing
        // to match against, and hiding now would clear the list and fill it back in a moment later. Games from the last
        // session are no better: a mod may look for its game's files, and those can still be on a disk that is asleep.
        const revision = GamesFilterModel.libraryRevision;
        if (GamesFilterModel.scanning && (revision === 0 || GamesFilterModel.showsLastSession()))
            return true;
        for (const game of GamesFilterModel.library())
            if (mod.targetsGame(game))
                return true;
        return false;
    }

    // How many mods a section holds, across its engine groups
    function modCount(section) {
        let n = 0;
        for (const group of section.groups)
            n += group.mods.length;
        return n;
    }

    function setFolded(id, fold) {
        let list = folded.slice();
        const i = list.indexOf(id);
        if (fold && i < 0)
            list.push(id);
        else if (!fold && i >= 0)
            list.splice(i, 1);
        else
            return;
        saved.foldedJson = JSON.stringify(list);
    }

    // sections is built again when the library or the switch above changes. The sections follow it by id, moving and
    // adding, so one that stays is never rebuilt.
    function syncSections() {
        const keys = sections.map(section => section.id);
        for (let i = sectionRows.count - 1; i >= 0; --i)
            if (keys.indexOf(sectionRows.get(i).key) < 0)
                sectionRows.remove(i);
        for (let i = 0; i < keys.length; ++i) {
            if (i < sectionRows.count && sectionRows.get(i).key === keys[i])
                continue;
            let from = -1;
            for (let j = i + 1; j < sectionRows.count; ++j) {
                if (sectionRows.get(j).key === keys[i]) {
                    from = j;
                    break;
                }
            }
            if (from >= 0)
                sectionRows.move(from, i, 1);
            else
                sectionRows.insert(i, {
                                       "key": keys[i]
                                   });
        }
    }

    function toggleSection(id) {
        setFolded(id, folded.indexOf(id) < 0);
    }

    // A mouse scrolls with its wheel. Dragging is left for selecting text.
    acceptedButtons: Qt.NoButton
    boundsBehavior: Flickable.StopAtBounds
    clip: true
    contentHeight: col.height + Theme.notchClearance + 60

    ScrollBar.vertical: GlassScrollBar {
    }

    Component.onCompleted: {
        syncSections();
        if (saved.foldMigrated)
            return;
        saved.foldMigrated = true;
        if (saved.supportOpen)
            view.setFolded("prerequisites", false);
    }
    onSectionsChanged: syncSections()
    onShownChanged: if (!shown)
                        popupEpoch += 1

    ListModel {
        id: sectionRows
    }

    Settings {
        id: saved

        property bool foldMigrated: false
        // view.folded as JSON. A list property writes an empty list as @Invalid(), which reads back as the default, so
        // opening every section came undone at the next start.
        property string foldedJson: ""
        // The list before foldedJson. Still read while that is unset, so folds saved here carry over.
        property var foldedSections: ["prerequisites"]
        property bool hideUnowned: false
        // The old Prerequisites fold. Read once so a section someone had opened stays open.
        property bool supportOpen: false

        category: "mods"
    }

    Column {
        id: col

        spacing: 22
        width: Math.min(view.width - 2 * Theme.pad, 980)
        x: Math.max(Theme.pad, (view.width - width) / 2)
        y: 20

        Column {
            spacing: 14
            width: parent.width

            VText {
                color: Theme.glassMuted
                font.pixelSize: 13
                text: "Use this page to manage installations and set the default version for new games."
                width: parent.width
                wrapMode: Text.Wrap
            }

            Item {
                height: 32
                width: parent.width

                VText {
                    anchors.left: parent.left
                    anchors.right: hideSwitch.left
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    elide: Text.ElideRight
                    font.pixelSize: 14
                    text: "Hide mods for games I don't own"
                }

                MouseArea {
                    anchors.bottom: parent.bottom
                    anchors.left: parent.left
                    anchors.right: hideSwitch.left
                    anchors.top: parent.top
                    cursorShape: Qt.PointingHandCursor

                    onClicked: saved.hideUnowned = !saved.hideUnowned
                }

                ToggleSwitch {
                    id: hideSwitch

                    accessibleName: "Hide mods for games I don't own"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    checked: saved.hideUnowned

                    onToggled: saved.hideUnowned = !saved.hideUnowned
                }
            }
        }

        Repeater {
            model: sectionRows

            Column {
                id: section

                // The groups on screen. They are only replaced when their mods change, so a rescan that finds the same
                // mods keeps every line, the focus on it, and its open version menu.
                property var groups: []
                readonly property string groupsKey: modelData.groups.map(group => (group.title ?? "") + ":" + group.mods.map(
                                                        mod => mod.settingsGroup).join(",")).join("|")
                required property string key
                // How many mods the section holds, across its engine groups
                readonly property int modCount: modelData.groups.reduce((n, group) => n + group.mods.length, 0)
                // This section from view.sections. One on its way out gets an empty stand-in.
                readonly property var modelData: view.sections.find(s => s.id === key) ?? ({
                                                                                               "id": key,
                                                                                               "title": "",
                                                                                               "groups": []
                                                                                           })
                readonly property bool open: view.folded.indexOf(key) < 0

                spacing: 8
                width: col.width

                Component.onCompleted: groups = modelData.groups
                onGroupsKeyChanged: groups = modelData.groups

                Item {
                    id: heading

                    activeFocusOnTab: true
                    height: 24
                    width: parent.width

                    Keys.onEnterPressed: view.toggleSection(section.modelData.id)
                    Keys.onReturnPressed: view.toggleSection(section.modelData.id)
                    Keys.onSpacePressed: view.toggleSection(section.modelData.id)

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: -4
                        border.color: Theme.ledBlue
                        border.width: 2
                        color: "transparent"
                        radius: 10
                        visible: heading.activeFocus
                    }

                    Icon {
                        id: fold

                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.glassFaint
                        name: section.open ? "down" : "forward"
                        size: 14
                        stroke: 2.2
                    }

                    VText {
                        id: sectionTitle

                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.glassFaint
                        font.pixelSize: 12
                        font.weight: Font.Bold
                        text: section.modelData.title + (section.open ? "" : "  " + section.modCount)
                        x: 22
                    }

                    VText {
                        anchors.left: sectionTitle.right
                        anchors.leftMargin: 12
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.glassFaint
                        elide: Text.ElideRight
                        font.pixelSize: 12
                        text: section.modelData.note ?? ""
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor

                        onClicked: view.toggleSection(section.modelData.id)
                    }
                }

                GlassSurface {
                    height: groupsCol.height
                    radius: 16
                    visible: section.open
                    width: parent.width

                    Column {
                        id: groupsCol

                        width: parent.width

                        Repeater {
                            model: section.open ? section.groups : []

                            Column {
                                id: group

                                required property int index
                                required property var modelData

                                width: groupsCol.width

                                // A line between engine groups. A flat section has one group, so it stays a plain list.
                                Item {
                                    height: 13
                                    visible: group.index > 0
                                    width: parent.width

                                    Rectangle {
                                        anchors.verticalCenter: parent.verticalCenter
                                        color: Theme.glassLine
                                        height: 1
                                        width: parent.width - 28
                                        x: 14
                                    }
                                }

                                Item {
                                    height: group.modelData.title ? 30 : 0
                                    visible: !!group.modelData.title
                                    width: parent.width

                                    VText {
                                        anchors.bottom: parent.bottom
                                        anchors.bottomMargin: 4
                                        color: Theme.glassFaint
                                        font.pixelSize: 11
                                        font.weight: Font.Bold
                                        text: group.modelData.title ?? ""
                                        x: 18
                                    }
                                }

                                Repeater {
                                    model: group.modelData.mods

                                    Item {
                                        id: row

                                        required property int index
                                        required property var modelData
                                        // A newer version than the one in use, and the games that have an older one
                                        readonly property ModRelease newer: modelData.newerRelease
                                        readonly property bool open: view.openMod === modelData.settingsGroup
                                        readonly property var outdated: view.shown ? GameStatus.outdatedGames(modelData,
                                                                                                              GameStatus.revision) :
                                                                                     []
                                        readonly property int stored: modelData.downloadedCount
                                        readonly property ModRelease updateTo: newer ?? (outdated.length > 0
                                                                                         ? modelData.newestRelease : null)

                                        function toggle() {
                                            view.openMod = open ? "" : modelData.settingsGroup;
                                        }

                                        // What Update does, e.g. "UUVR 0.4.1 is out. Update installs it over the older
                                        // version in Stray and Tanuki Sunset."
                                        function updateText() {
                                            if (!updateTo)
                                                return "";
                                            const title = modelData.releaseTitle(updateTo);
                                            const names = outdated.map(game => game.name);
                                            const games = names.length <= 1 ? names.join("") : names.slice(0, -1).join(", ")
                                                                              + " and " + names[names.length - 1];
                                            if (!newer)
                                                return games + (names.length === 1 ? " has" : " have")
                                                        + " an older version. " + "Update installs " + title + " there.";
                                            if (names.length > 0)
                                                return title + " is out. Update installs it over the older version in "
                                                        + games + ", and new installs use it.";
                                            return title + " is out. Update downloads it and switches to it.";
                                        }

                                        height: 54 + (open ? details.height + 16 : 0)
                                        width: parent.width

                                        Rectangle {
                                            color: Theme.glassLine
                                            height: 1
                                            visible: row.index > 0
                                            width: parent.width - 28
                                            x: 14
                                        }

                                        // The line itself opens and closes. The version menu on it is its own control.
                                        Item {
                                            id: line

                                            // Where the controls on the right begin
                                            readonly property real rightEdge: updateTag.visible ? updateTag.x : versions.x

                                            activeFocusOnTab: true
                                            height: 54
                                            width: parent.width

                                            Keys.onEnterPressed: row.toggle()
                                            Keys.onReturnPressed: row.toggle()
                                            Keys.onSpacePressed: row.toggle()

                                            Rectangle {
                                                anchors.fill: parent
                                                anchors.margins: 4
                                                border.color: line.activeFocus ? Theme.ledBlue : "transparent"
                                                border.width: 2
                                                color: lineMouse.containsMouse ? Theme.glassHover : "transparent"
                                                radius: 12
                                            }

                                            MouseArea {
                                                id: lineMouse

                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                hoverEnabled: true

                                                onClicked: row.toggle()
                                            }

                                            Led {
                                                anchors.verticalCenter: parent.verticalCenter
                                                color: row.stored > 0 ? Theme.ledGreen : Theme.ledOff
                                                size: 9
                                                x: 18
                                            }

                                            VText {
                                                id: modName

                                                ToolTip.delay: 500
                                                ToolTip.text: row.modelData.name
                                                ToolTip.visible: truncated && lineMouse.containsMouse
                                                anchors.verticalCenter: parent.verticalCenter
                                                elide: Text.ElideRight
                                                font.pixelSize: 15
                                                font.weight: Font.ExtraBold
                                                text: row.modelData.name
                                                width: Math.max(0, Math.min(implicitWidth, line.rightEdge - x - 12 - (
                                                                                platformTag.fits ? platformTag.implicitWidth
                                                                                                   + 10 : 0)))
                                                x: 40
                                            }

                                            // The builds of a game the mod works with. The open line says more. It is
                                            // left out where the name would have to be cut short for it.
                                            VText {
                                                id: platformTag

                                                readonly property bool fits: modName.x + modName.implicitWidth + 10 + implicitWidth
                                                                             + 12 <= line.rightEdge

                                                anchors.left: modName.right
                                                anchors.leftMargin: fits ? 10 : 0
                                                anchors.verticalCenter: parent.verticalCenter
                                                color: Theme.glassFaint
                                                font.pixelSize: 12
                                                font.weight: Font.Bold
                                                text: row.modelData.platformNames.join(" · ")
                                                visible: fits
                                                width: fits ? implicitWidth : 0
                                            }

                                            VText {
                                                ToolTip.delay: 500
                                                ToolTip.text: row.modelData.description
                                                ToolTip.visible: truncated && lineMouse.containsMouse
                                                anchors.left: platformTag.right
                                                anchors.leftMargin: 14
                                                anchors.right: updateTag.visible ? updateTag.left : versions.left
                                                anchors.rightMargin: 14
                                                anchors.verticalCenter: parent.verticalCenter
                                                color: Theme.glassMuted
                                                elide: Text.ElideRight
                                                font.pixelSize: 13
                                                font.weight: Font.Normal
                                                text: row.modelData.description
                                                visible: view.wide && !row.open
                                            }

                                            // One click to the newest version, in every game that has an older one
                                            VButton {
                                                id: updateTag

                                                ToolTip.delay: 300
                                                ToolTip.text: row.updateText()
                                                ToolTip.visible: hovered
                                                anchors.right: versions.left
                                                anchors.rightMargin: 10
                                                anchors.verticalCenter: parent.verticalCenter
                                                icon: "download"
                                                small: true
                                                solid: true
                                                text: "Update"
                                                visible: row.updateTo !== null

                                                onClicked: GameStatus.updateMod(row.modelData)
                                            }

                                            VersionMenu {
                                                id: versions

                                                anchors.right: chevron.left
                                                anchors.rightMargin: 10
                                                anchors.verticalCenter: parent.verticalCenter
                                                mod: row.modelData
                                                popupEpoch: view.popupEpoch
                                            }

                                            Icon {
                                                id: chevron

                                                anchors.right: parent.right
                                                anchors.rightMargin: 16
                                                anchors.verticalCenter: parent.verticalCenter
                                                color: Theme.glassFaint
                                                name: row.open ? "up" : "down"
                                                size: 14
                                                stroke: 2.2
                                            }
                                        }

                                        Column {
                                            id: details

                                            spacing: 10
                                            visible: row.open
                                            width: parent.width - x - 18
                                            x: 40
                                            y: 50

                                            VText {
                                                color: Theme.glassMuted
                                                font.pixelSize: 13
                                                font.weight: Font.Normal
                                                lineHeight: 1.3
                                                linkColor: Theme.ledBlue
                                                text: Theme.linkify(row.modelData.description + (row.modelData.info !== ""
                                                                                                 ? " " + row.modelData.info :
                                                                                                   ""))
                                                textFormat: Text.StyledText
                                                width: parent.width
                                                wrapMode: Text.Wrap

                                                onLinkActivated: link => Qt.openUrlExternally(link)

                                                HoverHandler {
                                                    cursorShape: parent.hoveredLink !== "" ? Qt.PointingHandCursor :
                                                                                             Qt.ArrowCursor
                                                }
                                            }

                                            Flow {
                                                spacing: 8
                                                visible: row.modelData.userManaged
                                                width: parent.width

                                                VButton {
                                                    icon: "plus"
                                                    small: true
                                                    text: "Install custom UEVR..."

                                                    onClicked: Nav.installCustomUevr()
                                                }

                                                VButton {
                                                    icon: "folder"
                                                    small: true
                                                    text: "Open custom UEVR folder"

                                                    onClicked: CustomUEVR.openCustomFolder()
                                                }
                                            }

                                            VText {
                                                color: Theme.ledBlue
                                                font.pixelSize: 13
                                                text: row.updateText()
                                                visible: row.updateTo !== null
                                                width: parent.width
                                                wrapMode: Text.Wrap
                                            }

                                            LaunchOptions {
                                                options: row.open ? row.modelData.launchOptions : ""
                                            }

                                            VText {
                                                color: Theme.glassFaint
                                                font.pixelSize: 12
                                                text: row.modelData.platformNote
                                                width: parent.width
                                                wrapMode: Text.Wrap
                                            }

                                            VText {
                                                color: Theme.glassFaint
                                                font.pixelSize: 12
                                                linkColor: Theme.ledBlue
                                                text: row.modelData.homepage !== "" ? '<a href="' + row.modelData.homepage
                                                                                      + '">Project page</a>' : ""
                                                textFormat: Text.StyledText
                                                visible: row.modelData.homepage !== ""
                                                width: parent.width
                                                wrapMode: Text.Wrap

                                                onLinkActivated: link => Qt.openUrlExternally(link)

                                                HoverHandler {
                                                    cursorShape: parent.hoveredLink !== "" ? Qt.PointingHandCursor :
                                                                                             Qt.ArrowCursor
                                                }
                                            }

                                            VText {
                                                color: Theme.glassFaint
                                                font.pixelSize: 12
                                                text: (row.stored === 0 ? "Nothing on disk" : row.stored === 1
                                                                          ? "1 version on disk" : row.stored
                                                                            + " versions on disk") + (
                                                          row.modelData.launchOptions !== ""
                                                          ? ". A game's page shows these launch options together with the ones the game already has." :
                                                            "")
                                                width: parent.width
                                                wrapMode: Text.Wrap
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
