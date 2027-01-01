pragma Singleton

import QtQuick

import dev.lorendb.kaon

// Which page the visor shows, the open game, and short notices for the status strip.
QtObject {
    id: nav

    // Where "Add a game" was opened from, which is where leaving it goes back to: library, settings, or game when it
    // edits one
    property string addGameFrom: "library"
    // Pages that are a step into another page, and so have a way back
    readonly property bool canGoBack: view === "game" || view === "addGame" || view === "modConfig"
    // A hotkey field is recording a key combination, so shortcuts must leave the keys alone.
    readonly property bool capturingKeys: keyCapturer !== null
    property Item keyCapturer: null
    // Set while a navigation is allowed to drop unsaved mod settings, such as the game disappearing.
    property bool discardConfig: false
    // The game added by hand that the add form changes, or null when it adds a new one
    property Game editingGame: null
    // Remembered like the open game, so a rescan while the form is open finds the new object
    property string editingId: ""
    property int editingStore: 0
    property Game game: null

    // Rescans replace every Game object, so the open game is remembered by store and settingsId as well.
    // settingsId tells a Flatpak copy from the native one when both have the same app id.
    property string gameId: ""
    property int gameStore: 0
    property string notice: ""
    // ok | warn | fail — drives the bottom-strap status LED color
    property string noticeKind: "ok"
    readonly property Timer noticeTimer: Timer {
        interval: 4500

        onTriggered: {
            nav.notice = "";
            nav.noticeKind = "ok";
        }
    }
    readonly property Connections notices: Connections {
        function onEditGameRequested(game) {
            nav.editGame(game);
        }

        function onNoticed(text, kind) {
            nav.notify(text, kind);
        }

        target: GameStatus
    }
    // How many menus and dialogs are open. They take Escape and the scrolling keys for themselves.
    readonly property int openPopups: shownPopups.length
    // The page a dirty settings form was asked to leave for. Empty unless that question is open.
    property string pendingView: ""
    readonly property Connections rescans: Connections {
        function onGamesChanged() {
            // Null when the game is gone. The form keeps what was typed, and saving says the game isn't there.
            if (nav.editingId !== "") {
                const edited = GamesFilterModel.gameByIdentity(nav.editingStore, nav.editingId);
                if (nav.editingGame !== edited)
                    nav.editingGame = edited;
            }
            if (nav.gameId === "")
                return;
            // Search the whole library. The filtered list hides a game the user still has open, and a rescan
            // has already swapped in the new object by the time this runs.
            const match = GamesFilterModel.gameByIdentity(nav.gameStore, nav.gameId);
            if (match) {
                if (nav.game !== match)
                    nav.game = match;
                return;
            }
            nav.game = null;
            if (nav.view === "game" || nav.view === "modConfig") {
                nav.discardConfig = true;
                nav.view = "library";
                nav.discardConfig = false;
            }
        }

        target: GamesFilterModel
    }
    // The last page that was actually settled on. Assigning view away from dirty settings bounces back.
    property string settledView: "library"
    // The menus and dialogs on screen. A popup reopened while it fades out reports itself shown twice, so each one is
    // kept once rather than counted.
    property list<QtObject> shownPopups
    property string view: "library" // library | game | modConfig | mods | settings | addGame

    signal confirmRequested(string title, string text, string actionLabel, var onConfirm, bool danger, var onCancel)
    signal focusMoveRequested(int dx, int dy)
    signal installCustomUevrRequested

    function addGame() {
        editingGame = null;
        editingId = "";
        addGameFrom = view === "settings" ? "settings" : "library";
        view = "addGame";
    }

    function back() {
        if (view === "modConfig")
            view = "game";
        else if (view === "addGame")
            view = addGameFrom;
        else if (view === "game")
            view = "library";
    }

    function confirm(title, text, actionLabel, onConfirm, danger, onCancel) {
        confirmRequested(title, text, actionLabel, onConfirm, danger === true, onCancel ?? null);
    }

    // The same form as adding a game, filled in with what the game has now
    function editGame(g) {
        if (!g || g.store !== Game.Custom)
            return;
        editingGame = g;
        editingId = g.settingsId;
        editingStore = g.store;
        addGameFrom = "game";
        view = "addGame";
    }

    function goLibrary() {
        view = "library";
    }

    // Nothing is written until Save, so leaving a dirty form asks first. Cancel stays on the form.
    function guardConfigLeave() {
        if (pendingView !== "") {
            // The question is already open. Stay on the form until it is answered.
            if (view !== "modConfig") {
                discardConfig = true;
                view = "modConfig";
                discardConfig = false;
            }
            return;
        }
        if (discardConfig) {
            settledView = view;
            return;
        }
        if (settledView !== "modConfig" || view === "modConfig") {
            settledView = view;
            return;
        }
        const doc = ModConfigs.document;
        if (!doc || !doc.dirty) {
            settledView = view;
            return;
        }
        const dest = view;
        pendingView = dest;
        discardConfig = true;
        view = "modConfig";
        discardConfig = false;
        confirm("Leave these settings?", "Nothing is written until you save.", "Leave", () => {
            const next = pendingView;
            pendingView = "";
            if (settledView !== "modConfig" || next === "")
                return;
            discardConfig = true;
            view = next;
            discardConfig = false;
        }, false, () => {
            // Cancel, Escape, or B. Staying on the form.
            pendingView = "";
        });
    }

    function installCustomUevr() {
        installCustomUevrRequested();
    }

    // Arrow keys inside a menu or dialog, which window shortcuts don't reach. Moves the focus ring as the stick does.
    function moveFocus(dx, dy) {
        focusMoveRequested(dx, dy);
    }

    function notify(text, kind) {
        notice = text;
        noticeKind = kind === "warn" || kind === "fail" ? kind : "ok";
        noticeTimer.restart();
    }

    function openGame(g) {
        game = g;
        gameId = g.settingsId;
        gameStore = g.store;
        view = "game";
        GamesFilterModel.checkFirst(g);
    }

    function openModConfig(mod) {
        if (!game || !ModConfigs.open(mod, game)) {
            notify(ModConfigs.error !== "" ? ModConfigs.error : "Couldn't open those settings", "fail");
            return;
        }
        view = "modConfig";
    }

    // Every menu and dialog reports its visible property here as it changes, and that it is gone when destroyed.
    // Reporting the same thing twice is harmless.
    function popupShown(popup, shown) {
        // A destroyed popup is left in the list as null
        const next = [];
        for (let i = 0; i < shownPopups.length; ++i) {
            const p = shownPopups[i];
            if (p && p !== popup)
                next.push(p);
        }
        if (shown && popup)
            next.push(popup);
        if (next.length !== shownPopups.length || next.some((p, i) => p !== shownPopups[i]))
            shownPopups = next;
    }

    function setKeyCapture(item, active) {
        if (active)
            keyCapturer = item;
        else if (keyCapturer === item)
            keyCapturer = null;
    }

    onViewChanged: guardConfigLeave()
}
