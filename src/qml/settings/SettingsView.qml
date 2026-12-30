import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// Two columns on a wide window, so the settings don't sit in a narrow strip of a big black panel.
Flickable {
    id: view

    readonly property real colW: wide ? (width - 2 * Theme.pad - 40) / 2 : width - 2 * Theme.pad

    // A binding, not a function call, so this updates while the page stays loaded.
    readonly property var libraryRows: {
        const steamLibs = Steam.libraries;
        const heroicLibs = Heroic.libraries;
        const epicLibs = Epic.libraries;
        const itchRoot = Itch.storeRoot;
        const itchCount = Itch.count;
        const rows = [];
        for (const lib of steamLibs)
            rows.push(lib);
        for (const lib of heroicLibs)
            rows.push(lib);
        for (const lib of epicLibs)
            rows.push(lib);
        rows.push({
                      "store": "itch",
                      "path": itchRoot,
                      "count": itchCount
                  });
        return rows;
    }
    readonly property bool wide: width > 900

    acceptedButtons: Qt.NoButton
    boundsBehavior: Flickable.StopAtBounds
    clip: true
    contentHeight: Math.max(leftCol.height, rightCol.y + rightCol.height) + Theme.notchClearance + 50

    ScrollBar.vertical: GlassScrollBar {
    }

    Column {
        id: leftCol

        width: view.colW
        x: Theme.pad
        y: 18

        Heading {
            text: "Libraries"
        }

        Repeater {
            model: view.libraryRows

            Item {
                required property var modelData

                height: 40
                width: view.colW

                Led {
                    anchors.verticalCenter: parent.verticalCenter
                    color: parent.modelData.path !== "" ? Theme.ledGreen : Theme.ledOff
                    x: 3
                }

                VText {
                    id: storeName

                    anchors.verticalCenter: parent.verticalCenter
                    font.pixelSize: 14
                    font.weight: Font.Bold
                    text: parent.modelData.store
                    x: 26
                }

                VText {
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.glassMuted
                    elide: Text.ElideMiddle
                    font.pixelSize: 13
                    text: parent.modelData.path !== "" ? parent.modelData.path + (parent.modelData.count > 0 ? ", "
                                                                                                               + parent.modelData.count
                                                                                                               + " apps" :
                                                                                                               "") : "Not found"
                    width: parent.width - x
                    x: storeName.x + storeName.implicitWidth + 16
                }
            }
        }

        VText {
            color: Theme.glassMuted
            font.pixelSize: 13
            text: CustomGames.count === 1 ? "1 game added by hand" : CustomGames.count + " games added by hand"
            topPadding: 4
            visible: CustomGames.count > 0
            x: 26
        }

        Flow {
            spacing: 8
            topPadding: 12
            width: parent.width

            VButton {
                icon: "refresh"
                small: true
                text: GamesFilterModel.scanning ? "Scanning" : "Rescan"

                onClicked: {
                    GameStatus.rescanLibraries();
                    Nav.notify("Scanning your libraries");
                }
            }

            VButton {
                icon: "plus"
                small: true
                text: "Add a game by hand"

                onClicked: Nav.addGame()
            }
        }

        VText {
            color: Theme.glassFaint
            font.pixelSize: 12
            text: "Flatpak Steam and Heroic have to be running for Kaon to reach their games. Snap installs and the Flatpak itch app aren't supported yet."
            topPadding: 14
            width: parent.width
            wrapMode: Text.Wrap
        }

        Heading {
            text: "Logs"
            topPadding: 28
        }

        VText {
            bottomPadding: 12
            color: Theme.glassMuted
            font.pixelSize: 13
            text: "Kaon writes what it did to kaon.log. Attach that file when you report a problem."
            width: parent.width
            wrapMode: Text.Wrap
        }

        VButton {
            icon: "folder"
            small: true
            text: "Open the log folder"

            onClicked: GameStatus.showKaonLog()
        }
    }

    Column {
        id: rightCol

        width: view.colW
        x: view.wide ? Theme.pad + view.colW + 40 : Theme.pad
        y: view.wide ? 18 : leftCol.y + leftCol.height + 28

        Heading {
            text: "Appearance"
        }

        Item {
            height: 48
            width: view.colW

            VText {
                anchors.verticalCenter: parent.verticalCenter
                font.pixelSize: 14
                font.weight: Font.Bold
                text: "Frame color"
            }

            Segmented {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                current: Theme.appearance
                options: [
                    {
                        "id": "system",
                        "label": "Match system"
                    },
                    {
                        "id": "light",
                        "label": "Light"
                    },
                    {
                        "id": "dark",
                        "label": "Dark"
                    }
                ]

                onPicked: key => Theme.appearance = key
            }
        }

        VText {
            bottomPadding: 18
            color: Theme.glassMuted
            font.pixelSize: 13
            text: "The panel in the middle stays black either way; game art reads best on it."
            width: view.colW
            wrapMode: Text.Wrap
        }

        Heading {
            text: "General"
        }

        SwitchRow {
            checked: UpdateChecker.enabled
            detail: "Kaon checks GitHub when it starts, and reuses that answer for an hour."
            text: "Tell me about new Kaon versions"

            onToggled: UpdateChecker.enabled = !UpdateChecker.enabled
        }

        SwitchRow {
            checked: Aptabase.enabled
            detail: "Anonymous events such as “installed UEVR 1.05 for Stray”. They help decide what to build next."
            text: "Send anonymous usage statistics"

            onToggled: Aptabase.enabled = !Aptabase.enabled
        }

        Flow {
            spacing: 12
            topPadding: 14
            width: parent.width

            VButton {
                small: true
                text: "Check for updates now"

                onClicked: {
                    ghToken.commitToken();
                    UpdateChecker.checkUpdates(true);
                    Nav.notify("Checking for a new Kaon version");
                }
            }

            VText {
                color: Theme.glassFaint
                font.pixelSize: 12
                height: 32
                text: "Kaon " + Qt.application.version
                verticalAlignment: Text.AlignVCenter
            }
        }

        Heading {
            text: "GitHub"
            topPadding: 22
        }

        VText {
            bottomPadding: 10
            color: Theme.glassMuted
            font.pixelSize: 13
            text: "GitHub only answers a few questions an hour unless Kaon has a token. One that can read public repositories is enough, and it stays in Kaon's settings on this computer."
            width: view.colW
            wrapMode: Text.Wrap
        }

        TextBox {
            id: ghToken

            function commitToken() {
                ghTokenSaveTimer.stop();
                const trimmed = ghToken.text.trim();
                if (GitHub.token !== trimmed)
                    GitHub.token = trimmed;
                if (ghToken.text !== GitHub.token)
                    ghToken.text = GitHub.token;
            }

            conceal: true
            placeholder: "ghp_… or github_pat_…"
            width: view.colW

            Component.onCompleted: text = GitHub.token
            Component.onDestruction: commitToken()
            onVisibleChanged: {
                if (!visible)
                    commitToken();
            }

            Timer {
                id: ghTokenSaveTimer

                interval: 500

                onTriggered: ghToken.commitToken()
            }

            Connections {
                function onEditingFinished() {
                    ghToken.commitToken();
                }

                function onTextEdited() {
                    ghTokenSaveTimer.restart();
                }

                target: ghToken.input
            }
        }

        VText {
            color: Theme.ledRed
            font.pixelSize: 13
            text: "That doesn't look like a token. It should be one word, with no spaces."
            topPadding: 8
            visible: GitHub.token !== "" && !GitHub.tokenUsable
            width: view.colW
            wrapMode: Text.Wrap
        }

        VText {
            color: Theme.ledAmber
            font.pixelSize: 13
            text: GitHub.tokenRejected ? "GitHub rejected this token. Check it, or clear it to keep asking as a guest." :
                                         GitHub.rateLimitDetail
            topPadding: 8
            visible: GitHub.tokenRejected || GitHub.rateLimited
            width: view.colW
            wrapMode: Text.Wrap
        }

        Flow {
            spacing: 8
            topPadding: 12
            width: parent.width

            VButton {
                small: true
                text: "Create a token"

                onClicked: Qt.openUrlExternally("https://github.com/settings/tokens")
            }

            VButton {
                enabled: ghToken.text !== ""
                small: true
                text: "Clear"

                onClicked: {
                    ghToken.text = "";
                    GitHub.token = "";
                }
            }
        }

        Item {
            height: 18
            width: 1
        }

        Heading {
            text: "Play in VR"
        }

        SwitchRow {
            checked: Launcher.autoAttach
            detail: "Once the game is running, UEVR and Uni2VR open right away to inject by themselves. When off, Kaon waits for the game's delay before opening the injector."
            text: "Auto-inject VR mods"

            onToggled: Launcher.autoAttach = !Launcher.autoAttach
        }

        Heading {
            text: "Headset view"
        }

        SwitchRow {
            checked: VrOverlay.enabled
            detail: "Mirrors this window into the headset, so installs and mod settings can be changed without taking it off. SteamVR gets a dashboard tab. WiVRn and Monado float the window in front of you, on top of another app when the runtime allows an overlay session. Start the runtime yourself first; Kaon attaches on its own once it is running. The laser pointer clicks and scrolls. A larger desktop window looks sharper in VR. SteamVR opens its virtual keyboard for text fields; OpenXR runtimes still need the desktop keyboard for now."
            text: "Show Kaon inside VR"

            onToggled: VrOverlay.enabled = !VrOverlay.enabled
        }

        VText {
            color: Theme.glassMuted
            font.pixelSize: 13
            text: VrOverlay.status
            visible: VrOverlay.enabled
            width: view.colW
            wrapMode: Text.Wrap
        }

        Flow {
            spacing: 12
            topPadding: 14
            visible: VrOverlay.enabled
            width: parent.width

            VButton {
                small: true
                text: "Open the dashboard tab"
                visible: VrOverlay.steamDashboard

                onClicked: VrOverlay.showDashboard()
            }

            VButton {
                small: true
                text: "Retry the connection"
                visible: !VrOverlay.active

                onClicked: VrOverlay.refresh()
            }
        }

        SwitchRow {
            checked: VrOverlay.autoLaunch
            detail: "SteamVR starts Kaon by itself, so the tab is there when the dashboard opens."
            text: "Start Kaon with SteamVR"
            visible: VrOverlay.openVrInstalled

            onToggled: VrOverlay.autoLaunch = !VrOverlay.autoLaunch
        }
    }

    component Heading: VText {
        bottomPadding: 6
        color: Theme.glassFaint
        font.pixelSize: 12
        font.weight: Font.Bold
    }
    component SwitchRow: Item {
        id: sr

        property bool checked
        property string detail
        property string text

        signal toggled

        height: srCol.height + 24
        width: view.colW

        Column {
            id: srCol

            spacing: 2
            width: parent.width - 70
            y: 12

            VText {
                font.pixelSize: 14
                font.weight: Font.Bold
                text: sr.text
                width: parent.width
                wrapMode: Text.Wrap
            }

            VText {
                color: Theme.glassMuted
                font.pixelSize: 13
                font.weight: Font.Normal
                text: sr.detail
                width: parent.width
                wrapMode: Text.Wrap
            }
        }

        ToggleSwitch {
            accessibleName: sr.text
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            checked: sr.checked

            onToggled: sr.toggled()
        }
    }
}
