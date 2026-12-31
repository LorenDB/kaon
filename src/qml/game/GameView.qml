import QtCore
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs

import dev.lorendb.kaon

// One game: what stands between it and VR on the left, what it is played with on the right.
Item {
    id: view

    // Opening a mod by hand goes around Launcher. It waits while any game's launch is under way, and a second click
    // right after the first doesn't open a second injector.
    readonly property bool canOpenMod: Launcher.phase === Launcher.Idle && !openCooldown.running
    // The mod the card on the right shows. It holds on to the last one while there is none, so that the card's bindings
    // have something to read until its loader has taken the card away.
    property Mod cardMod: null
    // The checks the list shows. A game with no VR mod only shows tool launch options and any native-VR override.
    // A native-VR game's steps already only list what matters to it (tool launch options or leftovers from modding).
    readonly property var checklist: {
        if (group === "none")
            return steps.filter(s => s.key === "launchOptions" || s.key === "nativeVr");
        return steps;
    }
    // Installed mods that put a config file in the game. revision keeps this live across installs.
    readonly property var configMods: {
        const revision = GameStatus.revision;
        if (!game || game.fromLastSession && GamesFilterModel.scanning)
            return [];
        return GameStatus.allMods().filter(mod => ModConfigs.available(mod, game, revision));
    }
    readonly property Game game: Nav.game
    readonly property string group: game ? GameStatus.group(game, GameStatus.revision) : "none"
    property string heldId: ""
    property int heldStore: -1
    // Without art there is nothing to show up there, and the title moves up under the way back
    readonly property real heroH: game && game.heroImage !== "" ? Math.max(190, Math.min(height * 0.36, width * 0.25)) : 104
    readonly property bool launching: game !== null && Launcher.game === game && Launcher.phase !== Launcher.Idle
    // A game with its own VR mode is not offered a mod, even when one would fit its engine
    readonly property Mod mod: game && group !== "native" ? GameStatus.preferredMod(game, GameStatus.revision) : null
    // The first check that isn't settled, which is the one everything after it is waiting for
    readonly property string openKey: steps.find(s => s.state !== "ok" && s.state !== "warn")?.key ?? ""
    property int popupEpoch: 0
    readonly property int remaining: steps.filter(s => s.state === "todo" || s.state === "busy" || s.state === "wait").length
    property bool showOtherMods: false
    // The loader hides this page without destroying it, so scroll and open menus survive a trip back to the library.
    readonly property bool shown: parent !== null && parent.visible
    readonly property string statusLine: {
        if (!game)
            return "";
        if (game.fromLastSession && GamesFilterModel.scanning)
            return "Checking this game's files";
        if (group === "ready" && mod) {
            // Only the mod's own options are worth a warning up here; a tool's are in the list below
            if (mod.launchOptions !== "" && steps.some(s => s.key === "launchOptions" && s.state === "warn"))
                return mod.name + " is in place. Set the launch options below before you play.";
            return mod.type === Mod.Launchable ? "Ready for VR with " + mod.name : mod.name + " is installed";
        }
        if (group === "setup")
            return remaining === 1 ? "One step before VR" : remaining + " steps before VR";
        if (group === "native")
            return "Has its own VR mode, so it doesn't need a mod";
        return GameStatus.summary(game, GameStatus.revision);
    }
    readonly property var steps: game ? GameStatus.steps(game, GameStatus.revision) : []
    readonly property var tools: game ? GameStatus.tools(game, GameStatus.revision) : []
    readonly property var vrMods: game ? GameStatus.vrMods(game, GameStatus.revision) : []

    // A length on screen in device pixels, rounded up to whole steps, for an image's sourceSize. The steps keep a resize
    // from decoding the image again at every pixel.
    function decodeSize(length, step) {
        return Math.ceil(length * Screen.devicePixelRatio / step) * step;
    }

    // "Unreal Engine game on Steam", or "Game on Flatpak Steam" for a sandboxed install
    function describe(g) {
        if (!g)
            return "";
        const kind = g.type === Game.Demo ? "demo" : g.type === Game.App ? "application" : g.type === Game.Tool ? "tool" :
                                                                                                                  "game";


        const flatpak = g.flatpakAppId ? "Flatpak " : "";
        const where = g.store === Game.Steam ? "on " + flatpak + "Steam" : g.store === Game.Heroic ? "from " + flatpak
                                                                                                     + "Heroic" : g.store
                                                                                                     === Game.Epic
                                                                                                     ? "from Epic" : g.store
                                                                                                       === Game.Itch
                                                                                                       ? "from itch" :
                                                                                                         "added by hand";
        const engine = engineName(g);
        return (engine !== "" ? engine + " " + kind : kind.charAt(0).toUpperCase() + kind.slice(1)) + " " + where;
    }

    function engineName(g) {
        return !g ? "" : g.engine === Game.Unreal ? "Unreal Engine" : g.engine === Game.Unity ? "Unity" : g.engine === Game.Godot
                                                                                                ? "Godot" : g.engine
                                                                                                  === Game.Source ? "Source" :
                                                                                                                    "";
    }

    // Rescans replace Game objects, and a question or a file dialog can stay open across one. This gives a function that
    // finds the open game again when the answer comes, or null once it has left the library.
    function finder() {
        if (!game)
            return () => null;
        const store = Number(game.store);
        const id = game.settingsId;
        return () => GamesFilterModel.gameByIdentity(store, id);
    }

    function openMod(m) {
        if (!game || !m || !canOpenMod)
            return;
        if (game.fromLastSession && GamesFilterModel.scanning) {
            Nav.notify("Kaon is still checking " + game.name + ". Setup waits until that finishes.", "warn");
            return;
        }
        openCooldown.restart();
        m.launchMod(game);
    }

    // Asks before a plugin comes out of the game
    function removePlugin(pluginName) {
        if (!game || !cardMod)
            return;
        const later = finder();
        const name = game.name;
        const targetMod = cardMod;
        const answer = () => removePluginNow(later(), name, targetMod, pluginName);
        Nav.confirm("Remove " + pluginName + "?", "This deletes the plugin from this game.", "Remove", answer, true);
    }

    // The answer to removePlugin(). g is null when the game left the library while the question was open. Answers get
    // functions of their own because a declaration inside a function's nested function stops qmllint checking the file.
    function removePluginNow(g, gameName, targetMod, pluginName) {
        if (!stillThere(g, gameName))
            return;
        const err = targetMod.removePlugin(g, pluginName);
        if (err !== "")
            Nav.notify(err, "fail");
        else
            Nav.notify("Removed " + pluginName);
    }

    function removeProfile() {
        if (!game || !cardMod)
            return;
        const later = finder();
        const name = game.name;
        const targetMod = cardMod;
        const answer = () => removeProfileNow(later(), name, targetMod);
        Nav.confirm("Remove the profile for " + name + "?",
                    "This deletes the profile from the game. Kaon keeps a copy in Backups.", "Remove", answer, true);
    }

    // The answer to removeProfile()
    function removeProfileNow(g, gameName, targetMod) {
        if (!stillThere(g, gameName))
            return;
        const err = targetMod.removeProfile(g);
        if (err !== "")
            Nav.notify(err, "fail");
        else
            Nav.notify("Removed profile for " + g.name);
    }

    // The second button on a check. Taking a mod out of the game asks first, as does reverting to built-in VR while an
    // installable VR mod is still in the game.
    function runSecondary(step) {
        if (!game)
            return;
        const action = step.secondaryAction;
        const key = step.key;
        if (action === "useNativeVr") {
            const warning = GameStatus.revertNativeVrWarning(game, GameStatus.revision);
            if (warning === "") {
                GameStatus.runStep(game, key, true);
                return;
            }
            const gameName = game.name;
            const later = finder();
            Nav.confirm("Use built-in VR for " + gameName + "?", warning, "Use built-in VR", () => runStepNow(later(), gameName,
                                                                                                              key), false);
            return;
        }
        if (action !== "uninstall" && action !== "repair") {
            GameStatus.runStep(game, key, true);
            return;
        }
        const name = step.title;
        const gameName = game.name;
        const later = finder();
        // Other mods in the game that stop working without this one
        const needed = GameStatus.uninstallWarning(game, key);
        const verb = action === "repair" ? "Remove" : "Uninstall";
        const question = action === "repair" ? "Remove " + name + " from this game?" : "Uninstall " + name
                                               + " from this game?";
        const text = needed !== "" ? needed + " You can install it again." :
                                     "This takes it off this game. You can install it again.";
        Nav.confirm(question, text, needed !== "" ? verb + " anyway" : verb, () => runStepNow(later(), gameName, key), true);
    }

    // The answer to runSecondary()
    function runStepNow(g, gameName, key) {
        if (stillThere(g, gameName))
            GameStatus.runStep(g, key, true);
    }

    // Whether a game a question was about is still in the library, which a rescan may have changed while the question
    // was open. Says so when it isn't.
    function stillThere(g, gameName) {
        if (!g)
            Nav.notify(gameName + " is no longer in the library", "warn");
        return !!g;
    }

    // checklist is a new list on every status change. The rows follow it by key, moving and adding, so a check that
    // stays is never rebuilt and the button that was just pressed keeps keyboard focus.
    function syncChecklist() {
        const keys = checklist.map(step => step.key);
        for (let i = checklistRows.count - 1; i >= 0; --i)
            if (keys.indexOf(checklistRows.get(i).key) < 0)
                checklistRows.remove(i);
        for (let i = 0; i < keys.length; ++i) {
            if (i < checklistRows.count && checklistRows.get(i).key === keys[i])
                continue;
            let from = -1;
            for (let j = i + 1; j < checklistRows.count; ++j) {
                if (checklistRows.get(j).key === keys[i]) {
                    from = j;
                    break;
                }
            }
            if (from >= 0)
                checklistRows.move(from, i, 1);
            else
                checklistRows.insert(i, {
                                         "key": keys[i]
                                     });
        }
    }

    function syncGame() {
        // game.store is an enum. A mixed enum-or-number temporary crashes Qt's compiled QML when stored in heldStore.
        if (!game) {
            if (heldId !== "")
                heldId = "";
            if (heldStore !== -1)
                heldStore = -1;
            return;
        }
        const store = Number(game.store);
        const identity = game.settingsId;
        if (heldId === identity && heldStore === store)
            return;
        heldId = identity;
        heldStore = store;
        showOtherMods = false;
        if (pageFlick)
            pageFlick.contentY = 0;
    }

    Component.onCompleted: {
        syncGame();
        syncChecklist();
    }
    onChecklistChanged: syncChecklist()
    onGameChanged: Qt.callLater(syncGame)
    onShownChanged: if (!shown)
                        popupEpoch += 1

    Binding {
        property: "cardMod"
        restoreMode: Binding.RestoreNone
        target: view
        value: view.mod
        when: view.mod !== null
    }

    ListModel {
        id: checklistRows
    }

    Timer {
        id: openCooldown

        interval: 3000
    }

    Flickable {
        id: pageFlick

        // How much of the top the way back covers, for whatever scrolls a focused item into view
        readonly property real pinnedTop: 60

        // A mouse scrolls with its wheel. Dragging is left for selecting the text on the page.
        // While another page covers this one, leave the wheel to that page. This offset stays where it was.
        acceptedButtons: Qt.NoButton
        anchors.fill: parent
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        contentHeight: body.y + body.height + Theme.notchClearance + 36
        enabled: !view.launching
        interactive: view.shown && !view.launching
        opacity: 1 - lensView.shown
        visible: view.game !== null

        ScrollBar.vertical: GlassScrollBar {
        }

        Item {
            id: hero

            height: view.heroH
            width: view.width

            Rectangle {
                anchors.fill: parent
                color: Theme.glassPanel
                visible: !heroArt.showing
            }

            // Direct clipped hero image (no nested MultiEffect) so artwork stays razor-sharp with subtle parallax.
            Item {
                anchors.fill: parent
                clip: true

                Image {
                    id: heroArt

                    readonly property real parallax: Math.max(-hero.height * 0.04, Math.min(hero.height * 0.04,
                                                                                            pageFlick.contentY * 0.22))
                    // A reload at a new size keeps the old picture up. A new game's art waits until it is ready.
                    readonly property bool showing: status === Image.Ready || (status === Image.Loading && shownSource
                                                                               === String(source))
                    // The source the picture on screen was decoded from
                    property string shownSource: ""

                    asynchronous: true
                    fillMode: Image.PreserveAspectCrop
                    height: parent.height * 1.08
                    mipmap: true
                    retainWhileLoading: true
                    source: view.game ? view.game.heroImage : ""
                    // Decoded at the size it is drawn, not more than Steam's 1920x620: a bigger request enlarges the art
                    // in memory (2400 wide made a 1920x620 hero 2400x775)
                    sourceSize: Qt.size(Math.min(1920, view.decodeSize(width, 256)), Math.min(620, view.decodeSize(height,
                                                                                                                   128)))
                    visible: showing
                    width: parent.width * 1.08
                    x: (parent.width - width) / 2
                    y: (parent.height - height) / 2 + parallax

                    onStatusChanged: if (status === Image.Ready)
                                         shownSource = String(source)
                }
            }

            Image {
                readonly property real pad: hero.width * 0.05

                asynchronous: true
                fillMode: Image.PreserveAspectFit
                height: hero.height * Math.max(25, view.game ? view.game.logoHeight : 40) / 100 * 0.7
                horizontalAlignment: view.game && view.game.logoHPosition === Game.Left ? Image.AlignLeft : view.game
                                                                                          && view.game.logoHPosition
                                                                                          === Game.Right ? Image.AlignRight :
                                                                                                           Image.AlignHCenter
                mipmap: true
                source: view.game ? view.game.logoImage : ""
                verticalAlignment: Image.AlignVCenter
                visible: heroArt.showing
                width: hero.width * Math.max(20, view.game ? view.game.logoWidth : 40) / 100 * 0.7
                x: view.game && view.game.logoHPosition === Game.Left ? pad : view.game && view.game.logoHPosition
                                                                        === Game.Right ? hero.width - width - pad : (
                                                                                             hero.width - width) / 2
                y: (view.game && view.game.logoVPosition === Game.Top ? pad * 0.6 : (hero.height - height) / 2 - 14)
                   + Math.max(0, Math.min(20, pageFlick.contentY * 0.12))
            }

            // Smooth multi-stop fade into the black visor glass.
            Rectangle {
                anchors.bottom: parent.bottom
                height: parent.height * 0.75
                width: parent.width

                gradient: Gradient {
                    GradientStop {
                        color: "#00050608"
                        position: 0
                    }

                    GradientStop {
                        color: "#28050608"
                        position: 0.3
                    }

                    GradientStop {
                        color: "#88050608"
                        position: 0.58
                    }

                    GradientStop {
                        color: "#dc050608"
                        position: 0.82
                    }

                    GradientStop {
                        color: Theme.glass
                        position: 1
                    }
                }
            }

            Row {
                anchors.margins: 14
                anchors.right: parent.right
                anchors.top: parent.top
                spacing: 4

                Repeater {
                    model: view.game ? [view.game.type === Game.Demo ? "Demo" : "", view.game.vrOnly && !GameStatus.nativeVrOverridden(view.game,
                                                                                                                                       GameStatus.revision)
                                        ? "VR only" : ""].filter(t => t !== "") : []

                    Rectangle {
                        required property string modelData

                        border.color: "#28ffffff"
                        border.width: 1
                        color: "#cc090b0f"
                        height: 20
                        radius: 10
                        width: tagText.implicitWidth + 14

                        VText {
                            id: tagText

                            anchors.centerIn: parent
                            font.pixelSize: 11
                            font.weight: Font.Bold
                            text: parent.modelData
                        }
                    }
                }
            }
        }

        Column {
            id: titleBlock

            spacing: 6
            width: view.width - 2 * Theme.pad
            x: Theme.pad
            y: view.heroH - 40

            VText {
                elide: Text.ElideRight
                font.letterSpacing: -0.4
                font.pixelSize: 30
                font.weight: Font.ExtraBold
                maximumLineCount: 2
                text: view.game ? view.game.name : ""
                width: parent.width
                wrapMode: Text.Wrap
            }

            Flow {
                spacing: 9
                width: parent.width

                // a Flow ignores y, so the light sits in a box as tall as the text beside it
                Item {
                    height: statusText.height
                    width: 9

                    Led {
                        anchors.centerIn: parent
                        blinking: view.steps.some(s => s.state === "busy")
                        color: Theme.led(view.group)
                        size: 9
                    }
                }

                VText {
                    id: statusText

                    color: Theme.glassMuted
                    font.pixelSize: 14
                    rightPadding: 10
                    text: view.statusLine
                }

                VText {
                    color: Theme.glassFaint
                    font.pixelSize: 14
                    text: view.describe(view.game)
                }
            }
        }

        Item {
            id: body

            readonly property bool wide: view.width > 860

            height: Math.max(checks.height, side.visible ? side.y + side.height : 0)
            width: view.width - 2 * Theme.pad
            x: Theme.pad
            y: titleBlock.y + titleBlock.height + 18

            // ------------------------------------------------------------ what stands between the game and VR
            Column {
                id: checks

                spacing: 0
                width: body.wide && side.visible ? body.width * 0.56 : body.width

                VText {
                    bottomPadding: view.group === "native" ? 6 : 12
                    color: Theme.glassMuted
                    font.pixelSize: 14
                    lineHeight: 1.4
                    text: !view.game ? "" : view.group === "native" ? view.game.name
                                                                      + " ships with VR support. Its own VR mode will look and run better than a mod, so the button below just starts the game." :
                                                                      GameStatus.unsupportedReason(view.game,
                                                                                                   GameStatus.revision)
                    visible: view.group === "native" || view.group === "none"
                    width: parent.width
                    wrapMode: Text.Wrap
                }

                // For games whose built-in VR mode is broken, unimplemented, or unwanted: let the user ignore it and
                // use a mod instead.
                Column {
                    bottomPadding: checklistRepeater.count > 0 ? 12 : 0
                    visible: view.group === "native" && view.game !== null
                    width: parent.width

                    VButton {
                        quiet: true
                        small: true
                        text: view.game !== null && GameStatus.hasVrModOption(view.game, GameStatus.revision)
                              ? "Built-in VR not working? Use a mod instead" : "Built-in VR not working? Ignore it"

                        onClicked: GameStatus.setNativeVrOverridden(view.game, true)
                    }
                }

                // P2:CE (Steam 440000) has experimental VR that Steam doesn't advertise: it runs with -vr.
                Column {
                    bottomPadding: 12
                    visible: view.game !== null && view.game.id === "440000" && view.game.store === Game.Steam
                    width: parent.width

                    GlassSurface {
                        height: p2ceCol.height + 24
                        radius: 16
                        width: parent.width

                        Column {
                            id: p2ceCol

                            spacing: 10
                            width: parent.width - 28
                            x: 14
                            y: 12

                            Item {
                                height: 20
                                width: parent.width

                                Led {
                                    anchors.verticalCenter: parent.verticalCenter
                                    color: Theme.ledAmber
                                    size: 9
                                }

                                VText {
                                    anchors.verticalCenter: parent.verticalCenter
                                    font.pixelSize: 15
                                    font.weight: Font.ExtraBold
                                    text: "Experimental VR support"
                                    x: 22
                                }
                            }

                            VText {
                                color: Theme.glassMuted
                                font.pixelSize: 13
                                font.weight: Font.Normal
                                lineHeight: 1.3
                                text: "P2:CE has experimental VR support; try that before modding. Launch the game with the -vr command line option to use it."
                                width: parent.width
                                wrapMode: Text.Wrap
                            }

                            LaunchOptions {
                                options: "-vr"
                                showLabel: false
                            }
                        }
                    }
                }

                // Like the list on the Mods page: one panel, one line per check. A check that passed stays quiet.
                // One that needs something opens for its explanation and the button that deals with it.
                GlassSurface {
                    height: rows.height
                    radius: 16
                    visible: checklistRepeater.count > 0
                    width: checks.width

                    Column {
                        id: rows

                        width: parent.width

                        Repeater {
                            id: checklistRepeater

                            model: checklistRows

                            Item {
                                id: row

                                required property int index
                                required property string key
                                // This check from view.checklist. A row on its way out gets a quiet stand-in.
                                readonly property var modelData: view.checklist.find(step => step.key === key) ?? ({
                                                                                                                       "key": key,
                                                                                                                       "title": "",
                                                                                                                       "detail": "",
                                                                                                                       "state": "ok"
                                                                                                                   })
                                readonly property bool open: !passed
                                // Also one line: a check that can only wait for an earlier one, with nothing to press. The
                                // first one that waits is what the page is stuck on, and says so in full.
                                readonly property bool passed: modelData.state === "ok" || (modelData.state === "wait" &&
                                                                                            !modelData.action
                                                                                            && modelData.key
                                                                                            !== view.openKey)
                                // Launch options to copy into Steam, when that is what this step asks for
                                readonly property string paste: modelData.copyText ?? ""

                                height: 54 + (open ? details.height + 16 : 0)
                                width: rows.width

                                Rectangle {
                                    color: Theme.glassLine
                                    height: 1
                                    visible: row.index > 0
                                    width: parent.width - 28
                                    x: 14
                                }

                                Item {
                                    id: line

                                    height: 54
                                    width: parent.width

                                    Led {
                                        anchors.verticalCenter: parent.verticalCenter
                                        blinking: row.modelData.state === "busy"
                                        color: row.key === "nativeVr" ? Theme.ledBlue : Theme.stepLed(row.modelData.state)
                                        size: 9
                                        x: 18
                                    }

                                    VText {
                                        id: rowTitle

                                        ToolTip.delay: 500
                                        ToolTip.text: row.modelData.title
                                        ToolTip.visible: truncated && titleHover.hovered
                                        anchors.verticalCenter: parent.verticalCenter
                                        elide: Text.ElideRight
                                        font.pixelSize: 15
                                        font.weight: Font.ExtraBold
                                        text: row.modelData.title
                                        width: Math.max(0, Math.min(implicitWidth, actions.x - x - 12))
                                        x: 40

                                        HoverHandler {
                                            id: titleHover
                                        }
                                    }

                                    VText {
                                        ToolTip.delay: 500
                                        ToolTip.text: row.modelData.detail
                                        ToolTip.visible: truncated && detailHover.hovered
                                        anchors.left: rowTitle.right
                                        anchors.leftMargin: 14
                                        anchors.right: actions.left
                                        anchors.rightMargin: 14
                                        anchors.verticalCenter: parent.verticalCenter
                                        color: Theme.glassMuted
                                        elide: Text.ElideRight
                                        font.pixelSize: 13
                                        font.weight: Font.Normal
                                        text: row.modelData.detail
                                        visible: row.passed

                                        HoverHandler {
                                            id: detailHover
                                        }
                                    }

                                    Row {
                                        id: actions

                                        anchors.right: parent.right
                                        anchors.rightMargin: 12
                                        anchors.verticalCenter: parent.verticalCenter
                                        spacing: 6

                                        VButton {
                                            quiet: row.passed && row.key !== "nativeVr"
                                            small: true
                                            text: row.modelData.secondaryLabel ?? ""
                                            visible: !!row.modelData.secondaryAction

                                            onClicked: view.runSecondary(row.modelData)
                                        }

                                        VButton {
                                            small: true
                                            solid: row.modelData.state === "todo"
                                            text: row.modelData.actionLabel ?? ""
                                            visible: !!row.modelData.action

                                            onClicked: GameStatus.runStep(view.game, row.modelData.key, false)
                                        }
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
                                        text: row.modelData.detail
                                        width: parent.width
                                        wrapMode: Text.Wrap
                                    }

                                    LaunchOptions {
                                        options: row.paste
                                        showLabel: false
                                    }
                                }
                            }
                        }
                    }
                }

                // For games whose engine may have been misdetected: launchable mods can be opened anyway
                Column {
                    spacing: 8
                    topPadding: 16
                    visible: view.group === "none" && view.game !== null && !view.game.noWindowsSupport
                             && view.game.hasValidWine()
                    width: parent.width

                    VButton {
                        small: true
                        text: view.showOtherMods ? "Hide other mods" : "Engine looks wrong? Open a mod anyway"

                        onClicked: view.showOtherMods = !view.showOtherMods
                    }

                    Repeater {
                        model: view.showOtherMods ? GameStatus.allMods().filter(m => m.providesVr && m.type
                                                                                     === Mod.Launchable && (!m.gameSpecific
                                                                                                            || m.targetsGame(
                                                                                                                view.game))) :
                                                    []

                        Flow {
                            id: otherMod

                            required property var modelData

                            spacing: 10
                            width: parent.width

                            VButton {
                                // Kept enabled through the cooldown, so the focus ring stays on it. openMod() ignores the
                                // press until then.
                                opacity: view.canOpenMod ? 1 : 0.6
                                small: true
                                text: "Open " + otherMod.modelData.name

                                onClicked: {
                                    const r = otherMod.modelData.currentRelease;
                                    if (r && r.downloaded)
                                        view.openMod(otherMod.modelData);
                                    else if (otherMod.modelData.userManaged)
                                        Nav.installCustomUevr();
                                    else
                                        Nav.notify("Download " + otherMod.modelData.name + " on the Mods page first",
                                                   "warn");
                                }
                            }

                            VText {
                                color: Theme.glassFaint
                                font.pixelSize: 12
                                height: 32
                                text: "It may not work, and it needs its own requirements installed."
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }
                }
            }

            // ------------------------------------------------------------ what the game is played with
            Column {
                id: side

                spacing: 12
                visible: view.mod !== null || view.tools.length > 0 || view.configMods.length > 0
                width: body.wide ? body.width * 0.44 - 28 : body.width
                x: body.wide ? body.width - width : 0
                y: body.wide ? 4 : checks.height + 22

                // Only the mod in use is spelled out. The others are a click away, not a card each.
                Flow {
                    spacing: 10
                    visible: view.mod !== null && view.vrMods.length > 1
                    width: parent.width

                    VText {
                        color: Theme.glassFaint
                        font.pixelSize: 12
                        font.weight: Font.Bold
                        height: 32
                        text: "Play with"
                        verticalAlignment: Text.AlignVCenter
                    }

                    Segmented {
                        current: view.mod ? view.mod.settingsGroup : ""
                        options: view.vrMods.map(m => ({
                            "id": m.settingsGroup,
                            "label": m.name
                        }))

                        onPicked: key => GameStatus.setPreferredMod(view.game, view.vrMods.find(m => m.settingsGroup
                                                                                                     === key))

                    }
                }

                Loader {
                    active: view.mod !== null && view.cardMod !== null
                    sourceComponent: modCard
                    visible: active
                    width: parent.width
                }

                Column {
                    spacing: 8
                    visible: view.configMods.length > 0
                    width: parent.width

                    VText {
                        color: Theme.glassFaint
                        font.pixelSize: 12
                        font.weight: Font.Bold
                        text: "Configure"
                    }

                    Repeater {
                        model: view.configMods

                        VButton {
                            required property var modelData

                            // Off while a profile import rewrites the settings
                            enabled: ModConfigs.holdReason(modelData, Nav.game, GameStatus.revision) === ""
                            icon: "sliders"
                            small: true
                            text: modelData.name

                            onClicked: Nav.openModConfig(modelData)
                        }
                    }
                }

                ToolsPanel {
                    game: view.game
                    tools: view.tools
                    width: side.width
                }
            }
        }
    }

    Component {
        id: modCard

        GlassSurface {
            height: modCol.height + 26
            radius: 16

            Column {
                id: modCol

                spacing: 8
                width: parent.width - 28
                x: 14
                y: 12

                Item {
                    height: 32
                    width: parent.width

                    VText {
                        id: cardTitle

                        ToolTip.delay: 500
                        ToolTip.text: view.cardMod.name
                        ToolTip.visible: truncated && cardTitleHover.hovered
                        anchors.left: parent.left
                        anchors.right: versions.left
                        anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        elide: Text.ElideRight
                        font.pixelSize: 16
                        font.weight: Font.ExtraBold
                        text: view.cardMod.name

                        HoverHandler {
                            id: cardTitleHover
                        }
                    }

                    VersionMenu {
                        id: versions

                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        game: view.game
                        mod: view.cardMod
                        popupEpoch: view.popupEpoch
                        // A long release name gives way to the mod's own name, which is the one that says what this card is
                        width: Math.min(implicitWidth, Math.max(120, parent.width - cardTitle.implicitWidth - 10))
                    }
                }

                VText {
                    color: Theme.glassMuted
                    font.pixelSize: 13
                    font.weight: Font.Normal
                    lineHeight: 1.3
                    linkColor: Theme.ledBlue
                    text: Theme.linkify(view.cardMod.description + (view.cardMod.info !== "" ? " " + view.cardMod.info : ""))
                    textFormat: Text.StyledText
                    width: parent.width
                    wrapMode: Text.Wrap

                    onLinkActivated: link => Qt.openUrlExternally(link)

                    HoverHandler {
                        cursorShape: parent.hoveredLink !== "" ? Qt.PointingHandCursor : Qt.ArrowCursor
                    }
                }

                // How long Play in VR waits before it opens an injector for manual injection. Only shown
                // with auto-inject off; games differ in how long they take to load.
                Row {
                    spacing: 8
                    visible: GameStatus.usesLaunchDelay(view.game, GameStatus.revision)

                    VText {
                        ToolTip.delay: 500
                        ToolTip.text: "How long Play in VR gives the game to load before it opens " + view.cardMod.name
                        ToolTip.visible: delayHover.hovered
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.glassMuted
                        font.pixelSize: 13
                        rightPadding: 4
                        text: "Opens after"

                        HoverHandler {
                            id: delayHover
                        }
                    }

                    VButton {
                        Accessible.name: "Wait less"
                        ToolTip.delay: 500
                        ToolTip.text: "Wait less"
                        ToolTip.visible: hovered
                        enabled: view.cardMod.launchDelay > 5
                        icon: "minus"
                        small: true

                        onClicked: view.cardMod.launchDelay = Math.max(5, view.cardMod.launchDelay - 5)
                    }

                    VText {
                        anchors.verticalCenter: parent.verticalCenter
                        font.features: ({
                                            "tnum": 1
                                        })
                        font.pixelSize: 14
                        font.weight: Font.ExtraBold
                        horizontalAlignment: Text.AlignHCenter
                        text: view.cardMod.launchDelay + " s"
                        width: 40
                    }

                    VButton {
                        Accessible.name: "Wait longer"
                        ToolTip.delay: 500
                        ToolTip.text: "Wait longer"
                        ToolTip.visible: hovered
                        enabled: view.cardMod.launchDelay < 300
                        icon: "plus"
                        small: true

                        onClicked: view.cardMod.launchDelay = Math.min(300, view.cardMod.launchDelay + 5)
                    }
                }

                VButton {
                    // Kept enabled through the cooldown, so the focus ring stays on it. openMod() ignores the press until
                    // then.
                    opacity: view.canOpenMod ? 1 : 0.6
                    small: true
                    text: "Open " + view.cardMod.name + " now"
                    visible: view.group === "ready" && view.cardMod.type === Mod.Launchable && !view.launching

                    onClicked: view.openMod(view.cardMod)
                }

                Flow {
                    spacing: 8
                    visible: view.cardMod.userManaged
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
                        text: "Open folder"

                        onClicked: CustomUEVR.openCustomFolder()
                    }
                }

                // Settings profiles: per-game UEVR settings shared as a zip, imported into this game's prefix
                Column {
                    id: profileSection

                    // Where Kaon keeps profiles an import or removal replaced. Read again after each, through revision.
                    readonly property string backups: {
                        if (GameStatus.revision < 0 || !view.cardMod || !view.cardMod.supportsProfiles || !view.game)
                            return "";
                        return view.cardMod.profileBackupFolder(view.game);
                    }
                    readonly property bool bundled: GameStatus.revision >= 0 && view.cardMod !== null
                                                    && view.cardMod.hasBundledProfile()
                    readonly property string profileHold: {
                        if (GameStatus.revision < 0 || !view.cardMod || !view.cardMod.supportsProfiles || !view.game)
                            return "";
                        return view.cardMod.profileHoldReason(view.game);
                    }
                    readonly property string profileName: {
                        if (GameStatus.revision < 0 || !view.cardMod || !view.cardMod.supportsProfiles || !view.game)
                            return "";
                        if (view.cardMod.profileHoldReason(view.game) !== "")
                            return "";
                        return view.cardMod.profileName(view.game);
                    }
                    // Avowed's own profile stays the one offered. A profile already in place does not hide these.
                    readonly property var suggestions: {
                        const ready = UevrProfileCatalog.ready;
                        if (!ready || bundled || profileHold !== "")
                            return [];
                        if (!view.cardMod || !view.cardMod.supportsProfiles || !view.game)
                            return [];
                        return UevrProfileCatalog.suggestions(view.game);
                    }

                    function catalogBusy(archive) {
                        return UevrProfileCatalog.activity >= 0 && UevrProfileCatalog.isDownloading(archive);
                    }

                    spacing: 8
                    visible: view.cardMod && view.cardMod.supportsProfiles
                    width: parent.width

                    Rectangle {
                        color: Theme.glassLine
                        height: 1
                        width: parent.width
                    }

                    VText {
                        color: Theme.glassFaint
                        font.pixelSize: 12
                        font.weight: Font.Bold
                        text: "Profiles"
                    }

                    VText {
                        color: Theme.glassMuted
                        font.pixelSize: 13
                        lineHeight: 1.3
                        text: {
                            if (profileSection.profileHold !== "")
                                return profileSection.profileHold;
                            if (profileSection.profileName === "") {
                                if (profileSection.suggestions.length > 0) {
                                    const tags = profileSection.suggestions[0].tags;
                                    return tags !== "" ? "No profile installed. The community catalog lists this game ("
                                                         + tags + ")." :
                                                         "No profile installed. The community catalog has profiles for this game.";
                                }
                                return profileSection.bundled ? "No profile installed. This version includes a "
                                                                + view.cardMod.name + " profile." :
                                                                "No profile installed. Pick a profile ZIP to import it for this game.";
                            }
                            if (profileSection.bundled)
                                return "Profile installed (" + profileSection.profileName
                                        + "). Reinstalling the included one replaces it.";
                            if (profileSection.suggestions.length > 0)
                                return "Profile installed (" + profileSection.profileName
                                        + "). Installing one from the catalog replaces it.";
                            return "Profile installed (" + profileSection.profileName + "). Importing another replaces it.";
                        }
                        width: parent.width
                        wrapMode: Text.Wrap
                    }

                    Flow {
                        spacing: 8
                        width: parent.width

                        VButton {
                            enabled: profileSection.profileHold === ""
                            icon: "plus"
                            small: true
                            text: profileSection.profileName === "" ? "Install included profile" :
                                                                      "Reinstall included profile"
                            visible: profileSection.bundled

                            // Dialogs says how it went, even once this page has closed
                            onClicked: view.cardMod.installBundledProfile(view.game)
                        }

                        VButton {
                            enabled: profileSection.profileHold === ""
                            icon: "plus"
                            small: true
                            text: "Import profile"

                            onClicked: profilePicker.open()
                        }

                        VButton {
                            enabled: profileSection.profileHold === ""
                            icon: "download"
                            small: true
                            text: "Export"
                            visible: profileSection.profileName !== ""

                            onClicked: {
                                profileExporter.findGame = view.finder();
                                profileExporter.targetMod = view.cardMod;
                                profileExporter.selectedFile = profileExporter.currentFolder + "/"
                                        + profileSection.profileName + ".zip";
                                profileExporter.open();
                            }
                        }

                        VButton {
                            small: true
                            text: "Remove"
                            visible: profileSection.profileName !== ""

                            onClicked: view.removeProfile()
                        }

                        VButton {
                            icon: "folder"
                            small: true
                            text: "Backups"
                            visible: profileSection.backups !== ""

                            onClicked: {
                                if (!view.cardMod.openProfileBackups(view.game))
                                    Nav.notify("Kaon keeps replaced profiles in " + profileSection.backups, "fail");
                            }
                        }
                    }

                    Repeater {
                        model: profileSection.suggestions

                        Column {
                            id: suggestionRow

                            required property int index
                            required property var modelData

                            spacing: 4
                            width: profileSection.width

                            VText {
                                font.pixelSize: 13
                                font.weight: Font.Bold
                                text: suggestionRow.modelData.date !== "" ? suggestionRow.modelData.author + "  ·  "
                                                                            + suggestionRow.modelData.date :
                                                                            suggestionRow.modelData.author
                                width: parent.width
                                wrapMode: Text.Wrap
                            }

                            VText {
                                color: Theme.glassMuted
                                elide: Text.ElideRight
                                font.pixelSize: 13
                                maximumLineCount: 4
                                text: suggestionRow.modelData.description
                                visible: text !== ""
                                width: parent.width
                                wrapMode: Text.Wrap
                            }

                            Row {
                                spacing: 8

                                VButton {
                                    enabled: profileSection.profileHold === "" && !profileSection.catalogBusy(
                                                 suggestionRow.modelData.archive)
                                    icon: "plus"
                                    small: true
                                    text: profileSection.catalogBusy(suggestionRow.modelData.archive) ? "Downloading" :
                                                                                                        "Install"

                                    onClicked: UevrProfileCatalog.downloadProfile(view.game, suggestionRow.modelData.archive)
                                }

                                VText {
                                    anchors.verticalCenter: parent.verticalCenter
                                    color: Theme.glassFaint
                                    elide: Text.ElideMiddle
                                    font.pixelSize: 12
                                    text: suggestionRow.modelData.archive
                                    width: Math.max(0, profileSection.width - 140)
                                }
                            }
                        }
                    }

                    FileDialog {
                        id: profileExporter

                        // Found again when the dialog closes, since a rescan may have replaced the game meanwhile
                        property var findGame: () => null
                        property Mod targetMod: null

                        currentFolder: StandardPaths.standardLocations(StandardPaths.HomeLocation)[0]
                        defaultSuffix: "zip"
                        fileMode: FileDialog.SaveFile
                        nameFilters: ["UEVR profile (*.zip)"]
                        title: "Save the UEVR profile"

                        onAccepted: {
                            const g = profileExporter.findGame();
                            const m = profileExporter.targetMod;
                            if (!g || !m)
                                return;
                            const err = m.exportProfile(g, profileExporter.selectedFile);
                            if (err !== "")
                                Nav.notify(err, "fail");
                            else
                                Nav.notify("Saved the profile for " + g.name);
                        }
                    }

                    FileDialog {
                        id: profilePicker

                        currentFolder: StandardPaths.standardLocations(StandardPaths.HomeLocation)[0]
                        nameFilters: ["UEVR profile (*.zip)"]
                        title: "Pick a UEVR profile ZIP"

                        // The import runs in the background. Dialogs asks about DLLs in the zip and says how it went,
                        // even once this page has closed.
                        onAccepted: {
                            const targetGame = view.game;
                            const targetMod = view.cardMod;
                            if (targetGame && targetMod)
                                targetMod.importProfile(targetGame, selectedFile, false);
                        }
                    }
                }

                // Native plugins: DLLs UEVR loads from this game's prefix
                Column {
                    id: pluginSection

                    readonly property string pluginHold: {
                        if (GameStatus.revision < 0 || !view.cardMod || !view.cardMod.supportsPlugins || !view.game)
                            return "";
                        return view.cardMod.pluginHoldReason(view.game);
                    }
                    readonly property var pluginList: {
                        if (GameStatus.revision < 0 || !view.cardMod || !view.cardMod.supportsPlugins || !view.game)
                            return [];
                        if (view.cardMod.pluginHoldReason(view.game) !== "")
                            return [];
                        return view.cardMod.installedPlugins(view.game);
                    }

                    spacing: 8
                    visible: view.cardMod && view.cardMod.supportsPlugins
                    width: parent.width

                    Rectangle {
                        color: Theme.glassLine
                        height: 1
                        width: parent.width
                    }

                    VText {
                        color: Theme.glassFaint
                        font.pixelSize: 12
                        font.weight: Font.Bold
                        text: "Plugins"
                    }

                    VText {
                        color: Theme.glassMuted
                        font.pixelSize: 13
                        lineHeight: 1.3
                        text: {
                            if (pluginSection.pluginHold !== "")
                                return pluginSection.pluginHold;
                            if (pluginSection.pluginList.length === 0)
                                return "No plugins installed. Pick a plugin DLL to install it.";
                            return "DLLs UEVR loads for this game.";
                        }
                        width: parent.width
                        wrapMode: Text.Wrap
                    }

                    Repeater {
                        model: pluginSection.pluginList

                        Item {
                            id: pluginRow

                            required property string modelData

                            height: 32
                            width: pluginSection.width

                            VText {
                                anchors.left: parent.left
                                anchors.right: pluginRemove.left
                                anchors.rightMargin: 8
                                anchors.verticalCenter: parent.verticalCenter
                                elide: Text.ElideMiddle
                                font.pixelSize: 13
                                text: pluginRow.modelData
                            }

                            VButton {
                                id: pluginRemove

                                Accessible.name: "Remove " + pluginRow.modelData
                                ToolTip.delay: 500
                                ToolTip.text: "Remove " + pluginRow.modelData
                                ToolTip.visible: hovered
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                icon: "trash"
                                small: true

                                onClicked: view.removePlugin(pluginRow.modelData)
                            }
                        }
                    }

                    VButton {
                        enabled: pluginSection.pluginHold === ""
                        icon: "plus"
                        small: true
                        text: "Install plugin"

                        onClicked: pluginPicker.open()
                    }

                    FileDialog {
                        id: pluginPicker

                        currentFolder: StandardPaths.standardLocations(StandardPaths.HomeLocation)[0]
                        nameFilters: ["Plugin DLL (*.dll)"]
                        title: "Pick a UEVR plugin DLL"

                        onAccepted: {
                            const err = view.cardMod.installPlugin(view.game, selectedFile);
                            if (err !== "")
                                Nav.notify(err, "fail");
                            else
                                Nav.notify("Installed " + decodeURIComponent(String(selectedFile).split("/").pop()));
                        }
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------ the way back, which never scrolls away
    BackBar {
        enabled: !view.launching
        led: Theme.led(view.group)
        opacity: 1 - lensView.shown
        raised: pageFlick.contentY > titleBlock.y - 8
        title: view.game ? view.game.name : ""
        visible: view.game !== null
        width: view.width

        onBack: Nav.back()
    }

    LensView {
        id: lensView

        anchors.fill: parent
        game: view.game
        shown: view.launching ? 1 : 0
    }
}
