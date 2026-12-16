pragma ComponentBehavior: Bound

import QtCore
import QtQml.Models
import QtQuick
import QtQuick.Dialogs

import dev.lorendb.kaon

// Every popup Kaon shows: confirmations, failures, updates, and picking an executable.
// Fill the window. These popups are parented here, and a zero-size parent collapses them.
Item {
    id: root

    // Questions that came in while another was on screen, oldest first: { title, text, actionLabel, onConfirm, danger,
    // onCancel }. Replacing the open one would drop its answer, and could leave the focus on a button that now means
    // something else.
    property var queuedConfirms: []
    // Messages that came in while another was on screen, oldest first: { title, text, log }
    property var queuedMessages: []
    property bool toldRateLimit: false
    property bool toldTokenRejected: false

    // Asks before a profile zip with DLLs in it goes into the game, then has targetMod import it after all
    function askToTrustProfile(targetMod, game, source) {
        // Found again when the answer comes, since a rescan may replace the game while the question is open
        const store = Number(game.store);
        const id = game.settingsId;
        Nav.confirm("Trust the plugins in this profile?",
                    "This profile ships DLL files, which run as code inside the game. Only import profiles from sources you trust.",
                    "Import anyway", () => trustProfileNow(targetMod, GamesFilterModel.gameByIdentity(store, id), source), true,
                    () => profileImportDone(source));
    }

    // The import is done with the file at source. One a catalog download saved can go now; the catalog leaves any other
    // file alone.
    function profileImportDone(source) {
        UevrProfileCatalog.discardProfile(source);
    }

    // Shows a failure. One that arrives while another is open waits its turn instead of replacing it, and the same
    // message twice in a row is shown once. log offers a button that opens the folder with Kaon's log.
    function showConfirm(request) {
        if (confirmDialog.visible) {
            queuedConfirms = queuedConfirms.concat([request]);
            return;
        }
        confirmDialog.title = request.title;
        confirmDialog.text = request.text;
        confirmDialog.actionLabel = request.actionLabel;
        confirmDialog.onConfirm = request.onConfirm;
        confirmDialog.onCancel = request.onCancel;
        confirmDialog.danger = request.danger;
        confirmDialog.open();
    }

    function showMessage(title, text, log) {
        const message = {
            "title": title,
            "text": text,
            "log": log === true
        };
        const same = m => m.title === message.title && m.text === message.text;
        if (messageDialog.visible) {
            const last = queuedMessages.length > 0 ? queuedMessages[queuedMessages.length - 1] : messageDialog.message;
            if (!same(last))
                queuedMessages = queuedMessages.concat([message]);
            return;
        }
        messageDialog.message = message;
        messageDialog.open();
    }

    // Said once by itself. A check somebody asked for says it again, or the button would seem to do nothing.
    function showRateLimit(again) {
        if (toldRateLimit && again !== true)
            return;
        toldRateLimit = true;
        rateLimitDialog.text = GitHub.rateLimitDetail;
        rateLimitDialog.open();
    }

    function showTokenRejected(again) {
        if (toldTokenRejected && again !== true)
            return;
        toldTokenRejected = true;
        tokenDialog.open();
    }

    // The answer to askToTrustProfile(). game is null when it left the library while the question was open.
    function trustProfileNow(targetMod, game, source) {
        if (!game) {
            profileImportDone(source);
            Nav.notify("That game is no longer in the library.", "fail");
            return;
        }
        targetMod.importProfile(game, source, true);
    }

    anchors.fill: parent

    Component.onCompleted: {
        if (GitHub.rateLimited)
            showRateLimit();
        if (GitHub.tokenRejected)
            showTokenRejected();
    }

    Connections {
        function onRateLimitedChanged(limited: bool) {
            if (limited)
                root.showRateLimit();
            else
                root.toldRateLimit = false;
        }

        function onTokenRejectedChanged(rejected: bool) {
            if (rejected)
                root.showTokenRejected();
            else
                root.toldTokenRejected = false;
        }

        target: GitHub
    }

    GlassDialog {
        id: confirmDialog

        property string actionLabel
        property bool danger: false
        property var onCancel: null
        property var onConfirm: null

        buttons: [
            VButton {
                small: true
                solid: confirmDialog.danger
                text: "Cancel"

                onClicked: confirmDialog.close()
            },
            VButton {
                danger: confirmDialog.danger
                small: true
                solid: !confirmDialog.danger
                text: confirmDialog.actionLabel

                onClicked: {
                    const fn = confirmDialog.onConfirm;
                    confirmDialog.onConfirm = null;
                    confirmDialog.onCancel = null;
                    confirmDialog.close();
                    if (fn)
                        fn();
                }
            }
        ]

        // Closing any way but the action button is a cancel: the Cancel button, Escape, or B
        onClosed: {
            const cancel = confirmDialog.onCancel;
            confirmDialog.onConfirm = null;
            confirmDialog.onCancel = null;
            if (cancel)
                cancel();
            // The next waiting question, once this one has finished closing
            if (root.queuedConfirms.length === 0)
                return;
            const next = root.queuedConfirms[0];
            root.queuedConfirms = root.queuedConfirms.slice(1);
            Qt.callLater(() => root.showConfirm(next));
        }
    }

    GlassDialog {
        id: messageDialog

        property var message: ({
                                   "title": "",
                                   "text": "",
                                   "log": false
                               })

        text: message.text
        title: message.title

        buttons: [
            VButton {
                small: true
                text: "Open log folder"
                visible: messageDialog.message.log

                onClicked: GameStatus.showKaonLog()
            },
            VButton {
                small: true
                solid: true
                text: root.queuedMessages.length > 0 ? "Next (" + root.queuedMessages.length + " more)" : "OK"

                onClicked: messageDialog.close()
            }
        ]

        // The next waiting message, once this one has finished closing
        onClosed: {
            if (root.queuedMessages.length === 0)
                return;
            const next = root.queuedMessages[0];
            root.queuedMessages = root.queuedMessages.slice(1);
            Qt.callLater(() => root.showMessage(next.title, next.text, next.log));
        }
    }

    GlassDialog {
        id: rateLimitDialog

        title: "GitHub's request limit was reached"

        buttons: [
            VButton {
                small: true
                text: "Not now"

                onClicked: rateLimitDialog.close()
            },
            VButton {
                small: true
                solid: true
                text: "Open settings"

                onClicked: {
                    rateLimitDialog.close();
                    Nav.view = "settings";
                }
            }
        ]
    }

    GlassDialog {
        id: tokenDialog

        text: "GitHub rejected the token in Settings, so Kaon is asking as a guest. Check the token, or clear it."
        title: "GitHub rejected the token"

        buttons: [
            VButton {
                small: true
                text: "Not now"

                onClicked: tokenDialog.close()
            },
            VButton {
                small: true
                solid: true
                text: "Open settings"

                onClicked: {
                    tokenDialog.close();
                    Nav.view = "settings";
                }
            }
        ]
    }

    GlassDialog {
        id: updateDialog

        property string url
        property string version

        text: "Kaon " + version + " is out. The release page has the download and what changed."
        title: "A new version of Kaon is available"

        buttons: [
            VButton {
                small: true
                text: "Skip this version"

                onClicked: {
                    UpdateChecker.ignore = updateDialog.version;
                    updateDialog.close();
                }
            },
            VButton {
                small: true
                text: "Later"

                onClicked: updateDialog.close()
            },
            VButton {
                small: true
                solid: true
                text: "Open release page"

                onClicked: {
                    Qt.openUrlExternally(updateDialog.url);
                    updateDialog.close();
                }
            }
        ]
    }

    GlassDialog {
        id: exeDialog

        property int choice: 0
        property GameExecutablePickerModel model: null

        text: model ? model.gameName + " has more than one executable. Pick the one the mod should go into." : ""
        title: "Choose an executable"

        buttons: [
            VButton {
                small: true
                text: "Cancel"

                onClicked: exeDialog.close()
            },
            VButton {
                small: true
                solid: true
                text: "Use this one"

                onClicked: {
                    const m = exeDialog.model;
                    if (!m)
                        return;
                    exeDialog.model = null;
                    m.select(exeDialog.choice);
                    m.destroySelf();
                    exeDialog.close();
                }
            }
        ]

        onClosed: {
            if (model) {
                model.destroySelf();
                model = null;
            }
        }

        Repeater {
            model: exeDialog.model

            Rectangle {
                id: option

                required property int index
                required property string text

                Accessible.checkable: true
                Accessible.checked: exeDialog.choice === index
                Accessible.name: text
                Accessible.role: Accessible.RadioButton
                activeFocusOnTab: true
                border.color: exeDialog.choice === index ? Theme.glassMuted : Theme.glassLine
                border.width: 1.5
                color: exeDialog.choice === index || activeFocus ? Theme.glassRaised : "transparent"
                height: 40
                radius: 12
                width: parent.width

                Accessible.onPressAction: exeDialog.choice = index
                Keys.onEnterPressed: exeDialog.choice = index
                Keys.onReturnPressed: exeDialog.choice = index
                Keys.onSpacePressed: exeDialog.choice = index
                onActiveFocusChanged: if (activeFocus)
                                          exeDialog.choice = index

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: -3
                    border.color: Theme.ledBlue
                    border.width: 2
                    color: "transparent"
                    radius: 14
                    visible: option.activeFocus
                }

                Led {
                    anchors.verticalCenter: parent.verticalCenter
                    color: exeDialog.choice === option.index ? Theme.ledGreen : Theme.ledOff
                    size: 8
                    x: 14
                }

                VText {
                    anchors.verticalCenter: parent.verticalCenter
                    elide: Text.ElideMiddle
                    font.pixelSize: 13
                    text: option.text
                    width: parent.width - 50
                    x: 34
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor

                    onClicked: exeDialog.choice = option.index
                }
            }
        }
    }

    GlassDialog {
        id: customUevrDialog

        property string errorText: ""
        property string lastSuggestedName: ""
        readonly property bool valid: customUevrName.text.trim() !== "" && customUevrExe.text.trim() !== ""

        function resetAndOpen() {
            customUevrExe.text = "";
            customUevrName.text = "";
            lastSuggestedName = "";
            errorText = "";
            open();
        }

        function submit() {
            if (!valid)
                return;
            const chosenName = customUevrName.text.trim();
            const err = CustomUEVR.installCustomBuild(chosenName, customUevrExe.text.trim());
            if (err !== "") {
                errorText = err;
                return;
            }
            close();
            Nav.notify("Installed " + chosenName);
        }

        text: "Pick the injector executable from an extracted UEVR folder. Kaon copies that folder into its custom UEVR directory under the name you choose."
        title: "Install custom UEVR"

        buttons: [
            VButton {
                small: true
                text: "Cancel"

                onClicked: customUevrDialog.close()
            },
            VButton {
                enabled: customUevrDialog.valid
                small: true
                solid: true
                text: "Install"

                onClicked: customUevrDialog.submit()
            }
        ]

        Column {
            spacing: 6
            width: parent.width

            VText {
                font.pixelSize: 13
                font.weight: Font.Bold
                text: "Executable"
            }

            Row {
                spacing: 8
                width: parent.width

                TextBox {
                    id: customUevrExe

                    placeholder: "/path/to/UEVRInjector.exe"
                    width: parent.width - customUevrBrowse.width - 8

                    Connections {
                        function onAccepted() {
                            customUevrDialog.submit();
                        }

                        function onTextEdited() {
                            customUevrDialog.errorText = "";
                        }

                        target: customUevrExe.input
                    }
                }

                VButton {
                    id: customUevrBrowse

                    icon: "folder"
                    text: "Browse"

                    onClicked: customUevrPicker.open()
                }
            }
        }

        Column {
            spacing: 6
            width: parent.width

            VText {
                font.pixelSize: 13
                font.weight: Font.Bold
                text: "Name"
            }

            TextBox {
                id: customUevrName

                placeholder: "e.g. Borderlands 4 UEVR"
                width: parent.width

                Connections {
                    function onAccepted() {
                        customUevrDialog.submit();
                    }

                    function onTextEdited() {
                        customUevrDialog.errorText = "";
                    }

                    target: customUevrName.input
                }
            }
        }

        VText {
            color: Theme.ledRed
            font.pixelSize: 13
            text: customUevrDialog.errorText
            visible: customUevrDialog.errorText !== ""
            width: parent.width
            wrapMode: Text.Wrap
        }
    }

    FileDialog {
        id: customUevrPicker

        currentFolder: StandardPaths.standardLocations(StandardPaths.HomeLocation)[0]
        nameFilters:
            ["UEVR executables (UEVRInjector.exe UEVRInjectorCLI.exe UEVR.exe UEVR-nightly.exe UEVRFrontend.exe UnrealVRInjector.exe *UEVR*.exe *uevr*.exe)",
            "Windows executables (*.exe *.EXE)", "All files (*)"]
        title: "Pick a UEVR executable"

        onAccepted: {
            const path = CustomUEVR.urlToLocalPath(selectedFile);
            customUevrExe.text = path;
            customUevrDialog.errorText = "";
            const currentName = customUevrName.text.trim();
            if (currentName === "" || currentName === customUevrDialog.lastSuggestedName) {
                const suggested = CustomUEVR.suggestedName(path);
                customUevrName.text = suggested;
                customUevrDialog.lastSuggestedName = suggested;
            }
        }
    }

    Connections {
        function onConfirmRequested(title, text, actionLabel, onConfirm, danger, onCancel) {
            root.showConfirm({
                                 "title": title,
                                 "text": text,
                                 "actionLabel": actionLabel,
                                 "onConfirm": onConfirm,
                                 "danger": danger,
                                 "onCancel": onCancel ?? null
                             });
        }

        function onInstallCustomUevrRequested() {
            customUevrDialog.resetAndOpen();
        }

        target: Nav
    }

    // Hosted here rather than inside GameView's Loader so navigating away while a catalog download is
    // in flight still handles or discards the temp file cleanly.
    Connections {
        function onProfileDownloadFailed(message) {
            Nav.notify(message, "fail");
        }

        function onProfileReady(game, archive, file) {
            if (!game) {
                UevrProfileCatalog.discardProfile(file);
                return;
            }
            const preferred = GameStatus.preferredMod(game, GameStatus.revision);
            const targetMod = preferred && preferred.supportsProfiles ? preferred : UEVR;
            // profileImported discards the file once the import is done with it
            targetMod.importProfile(game, file, false);
        }

        target: UevrProfileCatalog
    }

    // Profile imports run in the background, and may finish after the game's page has closed, so they are answered
    // here. Every mod that supportsProfiles reports its own, and is named here: mods join GameStatus.allMods() only once
    // the event loop runs, after this file has loaded.
    Instantiator {
        model: [UEVR, UEVRAFW, UEVRJoeyhodge, CustomUEVR, AvowedUEVR]

        delegate: Connections {
            id: profileReports

            required property Mod modelData

            function onProfileImported(game, source, error, replaced) {
                root.profileImportDone(source);
                if (error !== "")
                    Nav.notify(error, "fail");
                else if (!game)
                    Nav.notify("Imported the profile");
                else if (replaced)
                    Nav.notify("Imported profile for " + game.name + ". The old one is in Backups.");
                else
                    Nav.notify("Imported profile for " + game.name);
            }

            function onProfileNeedsTrust(game, source) {
                root.askToTrustProfile(profileReports.modelData, game, source);
            }

            target: modelData
        }
    }

    Connections {
        function onDownloadFailed(whatWasBeingDownloaded: string, reason: string) {
            // What the server or the network said, which may or may not end in a full stop
            const why = reason === "" ? "" : " " + reason + (/[.!?]$/.test(reason) ? "" : ".");
            const what = "Kaon couldn't download " + whatWasBeingDownloaded + ".";
            root.showMessage("Download failed", what + why + " Check your network connection and try again.");
        }

        target: DownloadManager
    }

    Connections {
        // Only a check somebody asked for reports failing
        function onCheckFailed() {
            if (GitHub.rateLimited)
                root.showRateLimit(true);
            else if (GitHub.tokenRejected)
                root.showTokenRejected(true);
            else
                Nav.notify("Couldn't reach GitHub to check for a new version", "fail");
        }

        function onUpToDate() {
            Nav.notify("This is the newest version of Kaon");
        }

        function onUpdateAvailable(version: string, url: string) {
            updateDialog.version = version;
            updateDialog.url = url;
            updateDialog.open();
        }

        target: UpdateChecker
    }

    Connections {
        function onProcessFailed(prettyName: string) {
            root.showMessage((prettyName !== "" ? prettyName : "A program") + " stopped with an error",
                             "Kaon's log has the details: " + GameStatus.kaonLogPathForDisplay(), true);
        }

        target: Wine
    }

    Connections {
        function onActionFailed(title: string, message: string) {
            // A message that points at Kaon's log gets a button that opens its folder
            root.showMessage(title, message, message.indexOf(GameStatus.kaonLogPathForDisplay()) >= 0);
        }

        function onChooseExecutable(model: GameExecutablePickerModel) {
            if (exeDialog.model && exeDialog.model !== model)
                exeDialog.model.destroySelf();
            exeDialog.choice = 0;
            exeDialog.model = model;
            exeDialog.open();
        }

        function onInstallCustomUevrRequested() {
            customUevrDialog.resetAndOpen();
        }

        target: GameStatus
    }
}
