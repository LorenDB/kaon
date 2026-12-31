import QtCore
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Shapes

import dev.lorendb.kaon

// The window is drawn as the headset: a shell around a black visor, with the main button in the icon's nose notch.
// Navigation and search sit on the top strip; status and secondary actions on the bottom one.
ApplicationWindow {
    id: root

    property bool allowClose: false
    // A game with a mod installed into it starts in VR however it is launched, so there is no flat launch to offer.
    // Without a mod there is only one way to start the game, and the notch button is it.
    readonly property bool canPlayFlat: inGame && game.canLaunch && (group === "ready" || group === "setup") &&
                                        !staticVrInstalled && !(game.fromLastSession && GamesFilterModel.scanning)

    readonly property bool downloading: DownloadManager.downloading && !DownloadManager.background
    // A read-only field, like the launch options, has no use for the arrow and paging keys
    readonly property bool editingText: {
        const item = activeFocusItem;
        if (item instanceof TextInput)
            return !(item as TextInput).readOnly;
        if (item instanceof TextEdit)
            return !(item as TextEdit).readOnly;
        return false;
    }
    // Shown over the download line, which would otherwise hide it until it timed out
    readonly property bool failing: Nav.notice !== "" && Nav.noticeKind === "fail"
    readonly property Game game: Nav.game
    property int gameCount: 0
    readonly property string group: inGame ? GameStatus.group(game, GameStatus.revision) : ""
    readonly property bool inGame: Nav.view === "game" && game !== null
    property bool keepAdd: false
    property bool keepGame: false
    property bool keepModConfig: false
    property bool keepMods: false
    property bool keepSettings: false
    readonly property bool launching: inGame && Launcher.game === game && Launcher.phase !== Launcher.Idle
    // Too little room on the bottom strip for the game's buttons; they move into its menu
    readonly property bool narrow: width < 820
    // Drives notch flatten + button fade. 1 = nose cut + button, 0 = flat visor.
    property real notchReveal: 1

    // Collapse the nose cut (and content padding that follows it) when the notch button is hidden.
    readonly property bool notchWanted: Nav.view === "addGame" || root.inGame || Steam.hasSteamVR
    readonly property var openStep: inGame ? GameStatus.steps(game, GameStatus.revision).find(s => s.state !== "ok"
                                                                                                   && s.state !== "warn") :
                                             undefined
    // Menus and dialogs take Escape and the scrolling keys for themselves while they are open
    readonly property bool popupOpen: Nav.openPopups > 0
    // An Installable VR mod is copied into the game, so launching the game still runs it. A Launchable mod injects
    // afterwards, and the game itself can still be started flat.
    readonly property bool staticVrInstalled: inGame && flatLaunchBlocked(game, GameStatus.revision)
    readonly property string statusText: {
        if (failing)
            return Nav.notice;
        if (downloading)
            return (DownloadManager.unpacking ? "Unpacking " : "Downloading ") + DownloadManager.currentDownloadName;
        if (Nav.notice !== "")
            return Nav.notice;
        if (Launcher.game && Launcher.game !== root.game) {
            if (Launcher.phase === Launcher.WaitingForGame)
                return "Waiting for " + Launcher.game.name + " to start";
            if (Launcher.phase === Launcher.Countdown && Launcher.mod) {
                return Launcher.autoAttach ? "Injecting " + Launcher.mod.name + " into " + Launcher.game.name + " in "
                                             + Launcher.remaining + " s" : "Opening " + Launcher.mod.name + " for "
                                             + Launcher.game.name + " in " + Launcher.remaining + " s";
            }
        }
        if (GamesFilterModel.scanning)
            return "Scanning libraries";
        if (Nav.view !== "library")
            return "";
        return root.gameCount === 1 ? "1 game" : root.gameCount + " games";
    }

    function flatLaunchBlocked(game, revision) {
        const mods = GameStatus.vrMods(game, revision);
        for (let i = 0; i < mods.length; ++i)
            if (mods[i].type === Mod.Installable && GameStatus.isInstalled(mods[i], game, revision))
                return true;
        return false;
    }

    function playFlat() {
        if (game.fromLastSession && GamesFilterModel.scanning) {
            Nav.notify("Kaon is still checking " + game.name + ". Play waits until that finishes.", "warn");
            return;
        }
        game.launch();
        Nav.notify("Starting " + game.name + " without VR");
    }

    function removeGame() {
        const g = game;
        Nav.confirm("Remove " + g.name + " from Kaon?", "The game's files stay where they are.", "Remove", () => {
            Nav.goLibrary();
            CustomGames.deleteGame(g);
        }, true);
    }

    function rescan() {
        GameStatus.rescanLibraries();
        Nav.notify("Scanning your libraries");
    }

    function retainPage() {
        if (Nav.view === "game")
            keepGame = true;
        else if (Nav.view === "mods")
            keepMods = true;
        else if (Nav.view === "settings")
            keepSettings = true;
        else if (Nav.view === "addGame")
            keepAdd = true;
        else if (Nav.view === "modConfig")
            keepModConfig = true;
    }

    function startSteamVr() {
        Steam.launchSteamVR();
        Nav.notify("Starting SteamVR");
    }

    color: Theme.shell
    height: 720
    minimumHeight: 480
    minimumWidth: 640
    title: "Kaon"
    visible: true
    width: 950

    Behavior on color {
        ColorAnimation {
            duration: Theme.durationMed
        }
    }
    Behavior on notchReveal {
        NumberAnimation {
            duration: Theme.durationMed
            easing.type: Theme.easeInOut
        }
    }

    Component.onCompleted: retainPage()
    // Tab can land on something that is scrolled out of sight
    onActiveFocusItemChanged: if (activeFocusItem && activeFocusItem.activeFocusOnTab)
                                  pads.ensureVisible(activeFocusItem)
    onClosing: close => {
        if (allowClose || Nav.view !== "modConfig")
            return;
        const doc = ModConfigs.document;
        if (!doc || !doc.dirty)
            return;
        close.accepted = false;
        Nav.confirm("Quit without saving?", "Your changes to " + doc.title + " settings haven't been saved yet.", "Quit", ()
                    => {
                        root.allowClose = true;
                        root.close();
                    }, true);
    }

    Settings {
        property alias windowHeight: root.height
        property alias windowWidth: root.width
    }

    Connections {
        function onGamesChanged() {
            root.gameCount = GamesFilterModel.rowCount();
        }

        target: GamesFilterModel
    }

    Connections {
        function onGameChanged() {
            gameMenu.close();
        }

        function onViewChanged() {
            root.retainPage();
            gameMenu.close();
        }

        target: Nav
    }

    // ------------------------------------------------------------ the visor and what it shows
    Rectangle {
        id: visor

        color: Theme.glass
        height: root.height - Theme.topStrap - Theme.bottomStrap
        width: root.width - 2 * Theme.side
        x: Theme.side
        y: Theme.topStrap

        // The back button on a mouse. It sits under the pages, so it only gets what nothing on a page takes.
        MouseArea {
            acceptedButtons: Qt.BackButton
            anchors.fill: parent

            onClicked: Nav.back()
        }

        // Pages stay loaded after the first visit. Destroying them threw away scroll position, open menus,
        // and anything the page was in the middle of showing.
        Item {
            id: pages

            anchors.fill: parent

            PageLayer {
                active: Nav.view === "library"

                Loader {
                    id: libraryPage

                    anchors.fill: parent
                    focus: parent.active
                    sourceComponent: libraryC
                }
            }

            PageLayer {
                active: root.inGame

                Loader {
                    id: gamePage

                    active: Nav.view === "game" || root.keepGame
                    anchors.fill: parent
                    focus: parent.active
                    sourceComponent: gameC
                }
            }

            PageLayer {
                active: Nav.view === "mods"

                Loader {
                    id: modsPage

                    active: Nav.view === "mods" || root.keepMods
                    anchors.fill: parent
                    focus: parent.active
                    sourceComponent: modsC
                }
            }

            PageLayer {
                active: Nav.view === "settings"

                Loader {
                    id: settingsPage

                    active: Nav.view === "settings" || root.keepSettings
                    anchors.fill: parent
                    focus: parent.active
                    sourceComponent: settingsC
                }
            }

            PageLayer {
                active: Nav.view === "addGame"

                Loader {
                    id: addPage

                    active: Nav.view === "addGame" || root.keepAdd
                    anchors.fill: parent
                    focus: parent.active
                    sourceComponent: addGameC
                }
            }

            PageLayer {
                // Kept after the first open so leaving can fade out. Disabled while hidden, so it cannot steal scroll.
                active: Nav.view === "modConfig"

                Loader {
                    id: modConfigPage

                    active: Nav.view === "modConfig" || root.keepModConfig
                    anchors.fill: parent
                    focus: parent.active
                    sourceComponent: modConfigC
                }
            }
        }

        // Faint diagonal optical coating sheen across the visor glass, echoing kaon.svg.
        Shape {
            anchors.fill: parent
            enabled: false
            preferredRendererType: Shape.CurveRenderer
            z: 2

            ShapePath {
                strokeColor: "transparent"

                fillGradient: LinearGradient {
                    x1: 0
                    x2: visor.width * 0.55
                    y1: 0
                    y2: visor.height * 0.55

                    GradientStop {
                        color: Theme.visorSheen
                        position: 0
                    }

                    GradientStop {
                        color: "#00b8ffd8"
                        position: 1
                    }
                }

                PathSvg {
                    path: `M 0 0 H ${visor.width} V ${visor.height} H 0 Z`
                }
            }
        }

        // The shell's upper lip casts a soft shadow into the recessed visor glass.
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            enabled: false
            height: 16
            z: 2

            gradient: Gradient {
                GradientStop {
                    color: "#8a000000"
                    position: 0
                }

                GradientStop {
                    color: "#00000000"
                    position: 1
                }
            }
        }

        // Soft bottom vignette so scrolled content tucks cleanly behind the lower bezel.
        Rectangle {
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            enabled: false
            height: 14
            z: 2

            gradient: Gradient {
                GradientStop {
                    color: "#00000000"
                    position: 0
                }

                GradientStop {
                    color: "#73000000"
                    position: 1
                }
            }
        }
    }

    Component {
        id: libraryC

        LibraryView {
        }
    }

    Component {
        id: gameC

        GameView {
        }
    }

    Component {
        id: modsC

        ModsView {
        }
    }

    Component {
        id: settingsC

        SettingsView {
        }
    }

    Component {
        id: addGameC

        AddGameView {
        }
    }

    Component {
        id: modConfigC

        ModConfigView {
        }
    }

    VisorFrame {
        anchors.fill: parent
    }

    Binding {
        property: "notchReveal"
        target: root
        value: root.notchWanted ? 1 : 0
    }

    Binding {
        property: "notchClearance"
        target: Theme
        value: Theme.notchHeight * root.notchReveal
    }

    // ------------------------------------------------------------ top strip
    Item {
        height: Theme.topStrap
        width: parent.width

        Row {
            anchors.left: parent.left
            anchors.leftMargin: Theme.side + 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 9

            // The app logo
            Image {
                anchors.verticalCenter: parent.verticalCenter
                fillMode: Image.PreserveAspectFit
                height: 32
                smooth: true
                source: "icons/kaon.svg"
                sourceSize.height: 64
                sourceSize.width: 64
                width: 32
            }

            VText {
                anchors.verticalCenter: parent.verticalCenter
                color: Theme.ink
                font.letterSpacing: -0.3
                font.pixelSize: 20
                font.weight: Font.ExtraBold
                text: "Kaon"
            }

            Item {
                height: 1
                width: 14
            }

            // Tab strip with a sliding active pill.
            Item {
                id: tabStrip

                readonly property int activeIndex: Nav.view === "mods" ? 1 : (Nav.view === "settings" || (Nav.view === "addGame"
                                                                                                          && Nav.addGameFrom
                                                                                                          === "settings"))
                                                                         ? 2 : 0
                readonly property Item activeTab: activeIndex < tabRep.count ? tabRep.itemAt(activeIndex) : null
                property bool animatePill: false

                anchors.verticalCenter: parent.verticalCenter
                height: 32
                width: tabRow.implicitWidth

                Component.onCompleted: Qt.callLater(() => tabStrip.animatePill = true)

                Rectangle {
                    color: Theme.ink
                    height: 32
                    radius: height / 2
                    visible: tabStrip.activeTab !== null
                    width: tabStrip.activeTab ? tabStrip.activeTab.width : 0
                    x: tabStrip.activeTab ? tabStrip.activeTab.x : 0

                    Behavior on color {
                        ColorAnimation {
                            duration: Theme.durationMed
                        }
                    }
                    Behavior on width {
                        enabled: tabStrip.animatePill

                        NumberAnimation {
                            duration: Theme.durationFast
                            easing.type: Theme.easeOut
                        }
                    }
                    Behavior on x {
                        enabled: tabStrip.animatePill

                        NumberAnimation {
                            duration: Theme.durationFast
                            easing.type: Theme.easeOut
                        }
                    }
                }

                Row {
                    id: tabRow

                    Accessible.name: "Pages"
                    Accessible.role: Accessible.PageTabList
                    height: parent.height
                    spacing: 4

                    Repeater {
                        id: tabRep

                        model: [
                            {
                                "id": "library",
                                "label": "Games"
                            },
                            {
                                "id": "mods",
                                "label": "Mods"
                            },
                            {
                                "id": "settings",
                                "label": "Settings"
                            }
                        ]

                        Item {
                            id: tab

                            // A page opened from a tab keeps that tab lit: a game is still Games
                            readonly property bool active: modelData.id === "library" ? (Nav.view === "library" || Nav.view
                                                                                         === "game" || Nav.view
                                                                                         === "modConfig" || (Nav.view
                                                                                                             === "addGame"
                                                                                                             && Nav.addGameFrom
                                                                                                             !== "settings")) :
                                                                                        Nav.view === modelData.id || (
                                                                                            modelData.id === "settings"
                                                                                            && Nav.view === "addGame"
                                                                                            && Nav.addGameFrom
                                                                                            === "settings")
                            required property var modelData

                            Accessible.checkable: true
                            Accessible.checked: active
                            Accessible.name: modelData.label
                            Accessible.role: Accessible.PageTab
                            activeFocusOnTab: true
                            anchors.verticalCenter: parent.verticalCenter
                            height: 32
                            width: tabText.implicitWidth + 28

                            Accessible.onPressAction: Nav.view = modelData.id
                            Keys.onEnterPressed: Nav.view = modelData.id
                            Keys.onReturnPressed: Nav.view = modelData.id
                            Keys.onSpacePressed: Nav.view = modelData.id

                            Rectangle {
                                anchors.fill: parent
                                color: !tab.active && tabMouse.containsMouse ? Theme.shellDeep : "transparent"
                                radius: height / 2

                                Behavior on color {
                                    ColorAnimation {
                                        duration: Theme.durationFast
                                    }
                                }
                            }

                            Rectangle {
                                anchors.fill: parent
                                anchors.margins: -4
                                border.color: Theme.ledBlue
                                border.width: 2
                                color: "transparent"
                                radius: height / 2
                                visible: tab.activeFocus
                            }

                            VText {
                                id: tabText

                                Accessible.ignored: true
                                anchors.centerIn: parent
                                color: tab.active ? Theme.shell : Theme.ink
                                font.pixelSize: 13
                                font.weight: Font.Bold
                                text: tab.modelData.label

                                Behavior on color {
                                    ColorAnimation {
                                        duration: Theme.durationFast
                                    }
                                }
                            }

                            MouseArea {
                                id: tabMouse

                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                hoverEnabled: true

                                onClicked: Nav.view = tab.modelData.id
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            anchors.right: parent.right
            anchors.rightMargin: Theme.side + 10
            anchors.verticalCenter: parent.verticalCenter
            border.color: search.activeFocus ? Theme.ink : Theme.shellLine
            border.width: search.activeFocus ? 1.5 : 1
            color: Theme.dark ? "#1b1d22" : Theme.shellDeep
            height: 34
            opacity: Nav.view === "library" ? 1 : 0
            radius: 17
            visible: opacity > 0.01
            width: Math.min(300, root.width * 0.28)

            Behavior on border.color {
                ColorAnimation {
                    duration: Theme.durationFast
                }
            }
            Behavior on color {
                ColorAnimation {
                    duration: Theme.durationMed
                }
            }
            Behavior on opacity {
                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }

            // Subtle lower catch-light so the search pill reads as recessed into the shell strap.
            Rectangle {
                anchors.bottom: parent.bottom
                anchors.bottomMargin: -1
                anchors.left: parent.left
                anchors.leftMargin: 16
                anchors.right: parent.right
                anchors.rightMargin: 16
                color: Theme.shellHighlight
                height: 1
                opacity: search.activeFocus ? 0 : 0.7

                Behavior on opacity {
                    NumberAnimation {
                        duration: Theme.durationFast
                    }
                }
            }

            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.IBeamCursor

                onClicked: mouse => {
                    search.forceActiveFocus();
                    search.cursorPosition = mouse.x < search.x ? 0 : search.text.length;
                }
            }

            Icon {
                anchors.left: parent.left
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                color: Theme.inkMuted
                name: "search"
                size: 17
                stroke: 2
            }

            TextInput {
                id: search

                function applySearch() {
                    if (text !== GamesFilterModel.search)
                        text = GamesFilterModel.search;
                }

                function clearSearch() {
                    searchDelay.stop();
                    GamesFilterModel.search = "";
                    applySearch();
                }

                function commitSearch() {
                    searchDelay.stop();
                    GamesFilterModel.search = text;
                }

                Accessible.name: "Search games"
                Accessible.searchEdit: true
                activeFocusOnTab: true
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.leftMargin: 40
                anchors.right: clearButton.visible ? clearButton.left : parent.right
                anchors.rightMargin: clearButton.visible ? 4 : 14
                anchors.top: parent.top
                clip: true
                color: Theme.ink
                font.family: Theme.font
                font.pixelSize: 13
                font.weight: Font.Medium
                selectByMouse: true
                selectedTextColor: Theme.shell
                selectionColor: Theme.ink
                verticalAlignment: TextInput.AlignVCenter

                Component.onCompleted: applySearch()
                Keys.onEscapePressed: {
                    clearSearch();
                    focus = false;
                }
                // Enter doesn't wait for the pause
                onAccepted: commitSearch()
                // textEdited is only user input. Hiding this field must not write an empty string back over the search.
                // Each search regroups the whole library, so it waits for a pause in the typing.
                onTextEdited: searchDelay.restart()

                Timer {
                    id: searchDelay

                    interval: 150

                    onTriggered: search.commitSearch()
                }

                Connections {
                    // Typing that hasn't been searched for yet wins over the old search
                    function onSearchChanged() {
                        if (!searchDelay.running)
                            search.applySearch();
                    }

                    target: GamesFilterModel
                }

                VText {
                    Accessible.ignored: true
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.inkMuted
                    font.pixelSize: 13
                    text: "Search games"
                    visible: search.text === ""
                }
            }

            // The search is kept between runs, so a way to drop it has to be in plain sight
            Item {
                id: clearButton

                Accessible.name: "Clear the search"
                Accessible.role: Accessible.Button
                activeFocusOnTab: visible
                anchors.right: parent.right
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                height: 24
                visible: search.text !== ""
                width: 24

                Accessible.onPressAction: search.clearSearch()
                Keys.onEnterPressed: search.clearSearch()
                Keys.onReturnPressed: search.clearSearch()
                Keys.onSpacePressed: search.clearSearch()

                Rectangle {
                    anchors.fill: parent
                    border.color: clearButton.activeFocus ? Theme.ledBlue : "transparent"
                    border.width: 2
                    color: clearMouse.containsMouse ? Theme.shellLine : "transparent"
                    radius: 12
                }

                Icon {
                    anchors.centerIn: parent
                    color: Theme.inkMuted
                    name: "x"
                    size: 14
                    stroke: 2.2
                }

                MouseArea {
                    id: clearMouse

                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    hoverEnabled: true

                    onClicked: search.clearSearch()
                }
            }
        }
    }

    Shortcut {
        enabled: !root.popupOpen && !Nav.capturingKeys
        sequences: [StandardKey.Find]

        onActivated: {
            Nav.view = "library";
            Qt.callLater(() => {
                if (Nav.view === "library")
                    search.forceActiveFocus();
            });
        }
    }

    Shortcut {
        enabled: Nav.canGoBack && !root.popupOpen && !Nav.capturingKeys
        sequences: ["Esc", StandardKey.Back]

        onActivated: Nav.back()
    }

    // Ctrl+1, 2 and 3 open the tabs in the order they are drawn
    Shortcut {
        enabled: !root.popupOpen && !Nav.capturingKeys
        sequence: "Ctrl+1"

        onActivated: Nav.view = "library"
    }

    Shortcut {
        enabled: !root.popupOpen && !Nav.capturingKeys
        sequence: "Ctrl+2"

        onActivated: Nav.view = "mods"
    }

    Shortcut {
        enabled: !root.popupOpen && !Nav.capturingKeys
        sequence: "Ctrl+3"

        onActivated: Nav.view = "settings"
    }

    Shortcut {
        enabled: !root.popupOpen && !Nav.capturingKeys
        sequences: ["F5", "Ctrl+R"]

        onActivated: root.rescan()
    }

    // The arrow keys move the focus ring the way a gamepad's stick does. A text field keeps them for its cursor.
    Shortcut {
        enabled: !root.editingText && !Nav.capturingKeys
        sequence: "Up"

        onActivated: pads.move(0, -1)
    }

    Shortcut {
        enabled: !root.editingText && !Nav.capturingKeys
        sequence: "Down"

        onActivated: pads.move(0, 1)
    }

    Shortcut {
        enabled: !root.editingText && !Nav.capturingKeys
        sequence: "Left"

        onActivated: pads.move(-1, 0)
    }

    Shortcut {
        enabled: !root.editingText && !Nav.capturingKeys
        sequence: "Right"

        onActivated: pads.move(1, 0)
    }

    // The keys that scroll a page everywhere else. A text field keeps them for moving its cursor.
    Shortcut {
        enabled: !root.editingText && !root.popupOpen && !Nav.capturingKeys
        sequence: "PgDown"

        onActivated: pads.scrollPage(1)
    }

    Shortcut {
        enabled: !root.editingText && !root.popupOpen && !Nav.capturingKeys
        sequence: "PgUp"

        onActivated: pads.scrollPage(-1)
    }

    Shortcut {
        enabled: !root.editingText && !root.popupOpen && !Nav.capturingKeys
        sequence: "Home"

        onActivated: pads.scrollToEnd(-1)
    }

    Shortcut {
        enabled: !root.editingText && !root.popupOpen && !Nav.capturingKeys
        sequence: "End"

        onActivated: pads.scrollToEnd(1)
    }

    // ------------------------------------------------------------ bottom strip
    Item {
        anchors.bottom: parent.bottom
        height: Theme.bottomStrap
        width: parent.width

        // Left: whatever Kaon is busy with, or the size of the library
        Row {
            anchors.left: parent.left
            anchors.leftMargin: Theme.side + 14
            anchors.verticalCenter: parent.verticalCenter
            opacity: root.statusText !== "" ? 1 : 0
            spacing: 10
            visible: opacity > 0.01

            Behavior on opacity {
                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }

            Led {
                anchors.verticalCenter: parent.verticalCenter
                blinking: !root.failing && (root.downloading || (Nav.notice === "" && (Launcher.phase === Launcher.Countdown
                                                                                       || Launcher.phase
                                                                                       === Launcher.WaitingForGame)
                                                                 && Launcher.game !== null && Launcher.game !== root.game))
                color: {
                    if (root.failing)
                        return Theme.ledRed;
                    if (root.downloading)
                        return Theme.ledGreen;
                    if (Nav.notice !== "") {
                        if (Nav.noticeKind === "fail")
                            return Theme.ledRed;
                        if (Nav.noticeKind === "warn")
                            return Theme.ledAmber;
                        return Theme.ledGreen;
                    }
                    if (Launcher.game && Launcher.game !== root.game && (Launcher.phase === Launcher.WaitingForGame || Launcher.phase
                                                                         === Launcher.Countdown))
                        return Theme.ledGreen;
                    return Theme.ledOff;
                }
                size: 8
            }

            VText {
                readonly property real extras: (progressText.visible ? progressText.width + 10 : 0) + (queueButton.visible
                                                                                                       ? queueButton.width
                                                                                                         + 10 : 0)

                anchors.verticalCenter: parent.verticalCenter
                color: Theme.inkMuted
                elide: Text.ElideRight
                font.pixelSize: 13
                text: root.statusText
                // The progress and the button beside it keep their room
                width: Math.min(implicitWidth, root.width / 2 - Theme.button - 40 - extras)
            }

            // Apart from the name, so a long one doesn't cut it off
            VText {
                id: progressText

                anchors.verticalCenter: parent.verticalCenter
                color: Theme.inkMuted
                font.pixelSize: 13
                font.weight: Font.Bold
                text: Math.round(DownloadManager.progress * 100) + "%"
                // Belongs to the download's name, which a failure notice is showing in place of
                visible: root.downloading && !root.failing && !DownloadManager.unpacking && DownloadManager.progress >= 0
            }

            // One download is stopped right here. Several get a list, so the right one is stopped.
            VButton {
                id: queueButton

                anchors.verticalCenter: parent.verticalCenter
                enabled: DownloadManager.queue.length > 1 || !DownloadManager.unpacking
                icon: DownloadManager.queue.length > 1 ? "list" : "x"
                quiet: true
                shellStyle: true
                small: true
                text: DownloadManager.queue.length > 1 ? DownloadManager.queue.length + " downloads" : "Cancel"
                visible: root.downloading && DownloadManager.queue.length > 0

                onClicked: {
                    if (downloadQueue.opened)
                        downloadQueue.close();
                    else if (DownloadManager.queue.length > 1)
                        downloadQueue.open();
                    else
                        DownloadManager.cancel(DownloadManager.queue[0].id);
                }

                DownloadQueue {
                    id: downloadQueue

                    y: -height - 12
                }
            }
        }

        // Right: secondary actions for the page
        Row {
            anchors.right: parent.right
            anchors.rightMargin: Theme.side + 6
            anchors.verticalCenter: parent.verticalCenter
            spacing: 4

            VButton {
                icon: "headset"
                shellStyle: true
                small: true
                text: "Start SteamVR"
                visible: root.inGame && Steam.hasSteamVR && !root.narrow

                onClicked: root.startSteamVr()
            }

            VButton {
                shellStyle: true
                small: true
                text: "Play without VR"
                visible: root.canPlayFlat && !root.narrow

                onClicked: root.playFlat()
            }

            VButton {
                id: more

                ToolTip.delay: 500
                ToolTip.text: "More for this game"
                ToolTip.visible: hovered && !gameMenu.opened
                icon: "more"
                shellStyle: true
                small: true
                visible: root.inGame

                onClicked: gameMenu.opened ? gameMenu.close() : gameMenu.open()

                GlassMenu {
                    id: gameMenu

                    actions: [root.narrow && Steam.hasSteamVR ? {
                                                                    "icon": "headset",
                                                                    "text": "Start SteamVR",
                                                                    "run": root.startSteamVr
                                                                } : null, root.narrow && root.canPlayFlat ? {
                                                                                                                "icon": "play",
                                                                                                                "text": "Play without VR",
                                                                                                                "run": root.playFlat
                                                                                                            } : null,
                        {
                            "icon": "folder",
                            "text": "Open the game's folder",
                            "run": () => GameStatus.openFolder(root.game)
                        },
                        GameStatus.canPullUevrLogs(root.game, GameStatus.revision) ? {
                                                                                         "icon": "copy",
                                                                                         "text": "Copy UEVR logs",
                                                                                         "run": () => GameStatus.pullUevrLogs(
                                                                                                          root.game)
                                                                                     } : null, root.game !== null
                        && root.game.canOpenSettings ? {
                                                           "icon": "external",
                                                           "text": "Steam properties",
                                                           "run": () => GameStatus.openSteamProperties(root.game)
                                                       } : null, root.game !== null && root.game.store === Game.Custom ? {
                                                                                                                             "icon": "sliders",
                                                                                                                             "text": "Edit game",
                                                                                                                             "run": ()
                                                                                                                                    => Nav.editGame(
                                                                                                                                           root.game)
                                                                                                                         } : null, root.game
                        !== null && root.game.store === Game.Custom ? {
                                                                          "icon": "trash",
                                                                          "text": "Remove from Kaon",
                                                                          "run": root.removeGame
                                                                      } : null]
                    x: more.width - width
                    y: -height - 10
                }
            }

            VButton {
                ToolTip.delay: 500
                ToolTip.text: "Look through every library again (F5)"
                ToolTip.visible: hovered
                icon: "refresh"
                shellStyle: true
                small: true
                text: GamesFilterModel.scanning ? "Scanning" : "Rescan"
                visible: Nav.view === "library"

                onClicked: root.rescan()
            }

            VButton {
                icon: "plus"
                shellStyle: true
                small: true
                text: "Add a game"
                visible: Nav.view === "library"

                onClicked: Nav.addGame()
            }

            VButton {
                icon: "plus"
                shellStyle: true
                small: true
                text: "Install custom UEVR..."
                visible: Nav.view === "mods"

                onClicked: Nav.installCustomUevr()
            }

            VButton {
                shellStyle: true
                small: true
                text: "Cancel"
                visible: Nav.view === "addGame"

                onClicked: Nav.back()
            }
        }
    }

    // ------------------------------------------------------------ the button in the notch
    NotchButton {
        id: notchButton

        readonly property bool busy: root.openStep !== undefined && root.openStep.state === "busy"
        readonly property bool canSetUp: root.inGame && GameStatus.canSetUp(root.game, GameStatus.revision)

        enabled: {
            if (!root.notchWanted)
                return false;
            if (Nav.view === "addGame")
                return (addPage.item as AddGameView)?.valid ?? false;
            if (!root.inGame || root.launching)
                return true;
            if (root.game.fromLastSession && GamesFilterModel.scanning)
                return false;
            if (root.group === "setup")
                return canSetUp || (root.openStep !== undefined && root.openStep.state !== "busy" && !!root.openStep.action);
            if (root.group === "none")
                return root.game.canLaunch;
            return true;
        }
        icon: {
            if (Nav.view === "addGame")
                return Nav.editingId !== "" ? "check" : "plus";
            if (!root.inGame)
                return "headset";
            if (root.group !== "setup")
                return "play";
            // The button does whatever the first open step needs, and shows which kind of thing that is
            const action = canSetUp || root.openStep === undefined ? "" : root.openStep.action;
            if (action === "editGame" || action === "setDllOverrides")
                return "sliders";
            return action === "launchOnce" ? "play" : action === "steamSettings" ? "external" : action
                                                                                   === "installCustomUevr" ? "plus" : action
                                                                                                             === "refresh"
                                                                                                             || action
                                                                                                             === "rescan"
                                                                                                             ? "refresh" :
                                                                                                               "download";
        }
        label: {
            if (Nav.view === "addGame")
                return Nav.editingId !== "" ? "Save" : "Add game";
            if (!root.inGame)
                return "Start SteamVR";
            if (root.launching) {
                if (Launcher.phase !== Launcher.Countdown && Launcher.phase !== Launcher.WaitingForGame)
                    return "Done";
                return Launcher.autoAttach ? "Inject now" : "Open now";
            }
            if (root.group === "setup")
                return busy ? "Working" : canSetUp || root.openStep === undefined || !root.openStep.action ? "Set up" :
                                                                                                             root.openStep.actionLabel;


            return root.group === "none" ? "Play" : "Play in VR";
        }
        led: !root.inGame ? Theme.ledOff : root.launching ? Theme.ledGreen : Theme.led(root.group)

        // Rescan lives on the bottom strip only. On the library the notch is Start SteamVR, or hidden.
        opacity: root.notchReveal
        phase: root.launching ? (Launcher.phase === Launcher.Countdown ? "waiting" : Launcher.phase
                                                                         === Launcher.WaitingForGame ? "starting" :
                                                                                                       "running") : busy
                                ? "starting" : ""
        progress: root.launching && Launcher.phase === Launcher.Countdown && Launcher.total > 0 ? Launcher.remaining
                                                                                                  / Launcher.total : 1
        scale: 0.82 + 0.18 * root.notchReveal
        seconds: Launcher.remaining
        visible: root.notchReveal > 0.01
        x: (root.width - width) / 2
        y: root.height - Theme.bottomStrap - height / 2

        onClicked: {
            if (Nav.view === "addGame")
                (addPage.item as AddGameView)?.submit();
            else if (!root.inGame)
                root.startSteamVr();
            else if (root.launching)
                Launcher.phase === Launcher.Countdown || Launcher.phase === Launcher.WaitingForGame ? Launcher.openModNow() :
                                                                                                      Launcher.stop();
            else if (root.group === "setup") {
                if (canSetUp)
                    GameStatus.setUp(root.game);
                else if (root.openStep !== undefined)
                    GameStatus.runStep(root.game, root.openStep.key, false);
            } else if (root.group === "none") {
                root.game.launch();
                Nav.notify("Starting " + root.game.name);
            } else
                Launcher.play(root.game);
        }
    }

    Dialogs {
    }

    GamepadNav {
        id: pads

        notch: notchButton
        searchField: search
    }
}
