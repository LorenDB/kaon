import QtCore
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs

import dev.lorendb.kaon

// Adds a game Kaon didn't find in a store, or changes one that was added this way. The notch button submits it.
Item {
    id: view

    // The name of the game when the form was filled in, for while a rescan has it between objects
    property string editedName: ""
    // The game being changed. Null while adding one, and for a moment during a rescan.
    readonly property Game editing: Nav.editingGame
    // The form holds a game that was already added. Saving must never add it a second time, even if the game is gone.
    readonly property bool forEdit: Nav.editingId !== ""
    readonly property bool looksLikeLinux: exeBox.text.trim() !== "" && !/\.exe$/i.test(exeBox.text.trim())
    readonly property string systemWine: Wine.whichWine()
    readonly property string title: forEdit ? "Edit " + (editing ? editing.name : editedName) : "Add a game by hand"
    readonly property bool valid: nameBox.text.trim() !== "" && exeBox.text.trim() !== ""

    function artwork() {
        return {
            "card": cardRow.text.trim(),
            "hero": heroRow.text.trim(),
            "logo": logoRow.text.trim()
        };
    }

    function localPath(url) {
        return decodeURIComponent(url.toString().replace(/^file:\/\//, ""));
    }

    // A picture Kaon copied is shown as the path of the copy
    function pathOrUrl(text) {
        return text.startsWith("file://") ? localPath(text) : text;
    }

    function pickImage(row) {
        imagePicker.target = row;
        imagePicker.open();
    }

    function resetForm() {
        if (editing) {
            const d = CustomGames.details(editing);
            nameBox.text = d.name ?? "";
            exeBox.text = d.executable ?? "";
            wineBox.text = d.wine ?? "";
            prefixBox.text = d.winePrefix ?? "";
            cardRow.text = pathOrUrl(d.card ?? "");
            heroRow.text = pathOrUrl(d.hero ?? "");
            logoRow.text = pathOrUrl(d.logo ?? "");
            editedName = editing.name;
        } else {
            nameBox.text = "";
            exeBox.text = "";
            wineBox.text = systemWine;
            prefixBox.text = Wine.defaultWinePrefix();
            cardRow.text = "";
            heroRow.text = "";
            logoRow.text = "";
        }
        // Editing is often about the Wine settings, e.g. a prefix that moved
        advanced.visible = editing !== null;
        art.visible = editing !== null;
        flick.contentY = 0;
    }

    function submit() {
        if (!valid)
            return;
        if (forEdit && !editing) {
            Nav.notify("Kaon can't find " + editedName + " anymore. Nothing was saved.", "fail");
            return;
        }
        if (editing) {
            const name = nameBox.text.trim();
            const error = CustomGames.editGame(editing, Object.assign({
                                                                          "name": name,
                                                                          "executable": exeBox.text.trim(),
                                                                          "wine": wineBox.text.trim(),
                                                                          "winePrefix": prefixBox.text.trim()
                                                                      }, artwork()));
            if (error !== "") {
                Nav.notify(error, "fail");
                return;
            }
            Nav.notify("Saved " + name);
            Nav.back();
            return;
        }
        const added = nameBox.text.trim();
        const game = CustomGames.addGame(added, exeBox.text.trim(), wineBox.text.trim(), prefixBox.text.trim(), artwork());
        if (game) {
            resetForm();
            Nav.notify("Added " + added);
            // Its page says what Kaon can do for it. In the library, a search or a hidden group could be keeping it
            // out of sight.
            Nav.openGame(game);
        } else {
            Nav.notify(CustomGames.addGameError() || "Kaon couldn't add that game. Check that the executable exists.",
                       "fail");
        }
    }

    // The page is made the first time it is opened, after the view already changed
    Component.onCompleted: resetForm()

    Connections {
        function onViewChanged() {
            if (Nav.view === "addGame")
                view.resetForm();
        }

        target: Nav
    }

    Flickable {
        id: flick

        // How much of the top the way back covers, for whatever scrolls a focused item into view
        readonly property real pinnedTop: 60

        acceptedButtons: Qt.NoButton
        anchors.fill: parent
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        contentHeight: form.y + form.height + Theme.notchClearance + 60

        ScrollBar.vertical: GlassScrollBar {
        }

        Column {
            id: form

            spacing: 16
            width: Math.min(view.width - 2 * Theme.pad, 620)
            x: Theme.pad
            y: 68

            // Enter in any field submits, as the notch button does. Buttons keep Enter for themselves.
            Keys.onEnterPressed: view.submit()
            Keys.onReturnPressed: view.submit()

            VText {
                elide: Text.ElideRight
                font.pixelSize: 22
                font.weight: Font.ExtraBold
                text: view.title
                width: parent.width
            }

            VText {
                color: Theme.glassMuted
                font.pixelSize: 13
                lineHeight: 1.35
                text: view.forEdit
                      ? "Changes apply once you save. Mods already installed stay where they are, so after picking an executable in another folder, install them again from the game's page." :
                        "For games Kaon doesn't find in Steam, Heroic, Epic, or itch. Windows games run with the Wine and prefix below."
                width: parent.width
                wrapMode: Text.Wrap
            }

            Row {
                spacing: 10
                visible: view.systemWine === "" && wineBox.text.trim() === "" && !view.looksLikeLinux

                Led {
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.ledAmber
                }

                VText {
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.glassMuted
                    font.pixelSize: 13
                    text: "Kaon didn't find Wine on this system. Windows games won't start until you install it."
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
                    id: nameBox

                    accessibleName: "Name"
                    placeholder: "What the game is called"
                    width: parent.width
                }
            }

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
                        id: exeBox

                        accessibleName: "Executable"
                        placeholder: "/path/to/game.exe"
                        width: parent.width - exeBrowse.width - 8
                    }

                    VButton {
                        id: exeBrowse

                        icon: "folder"
                        text: "Browse"

                        onClicked: exePicker.open()
                    }
                }
            }

            VButton {
                icon: advanced.visible ? "up" : "down"
                small: true
                text: advanced.visible ? "Hide Wine settings" : "Wine settings"

                onClicked: advanced.visible = !advanced.visible
            }

            Column {
                id: advanced

                spacing: 16
                visible: false
                width: parent.width

                Column {
                    spacing: 6
                    width: parent.width

                    VText {
                        font.pixelSize: 13
                        font.weight: Font.Bold
                        text: "Wine binary"
                    }

                    Row {
                        spacing: 8
                        width: parent.width

                        TextBox {
                            id: wineBox

                            accessibleName: "Wine binary"
                            text: view.systemWine
                            width: parent.width - wineBrowse.width - 8
                        }

                        VButton {
                            id: wineBrowse

                            icon: "folder"
                            text: "Browse"

                            onClicked: winePicker.open()
                        }
                    }
                }

                Column {
                    spacing: 6
                    width: parent.width

                    VText {
                        font.pixelSize: 13
                        font.weight: Font.Bold
                        text: "Wine prefix"
                    }

                    Row {
                        spacing: 8
                        width: parent.width

                        TextBox {
                            id: prefixBox

                            accessibleName: "Wine prefix"
                            text: Wine.defaultWinePrefix()
                            width: parent.width - prefixBrowse.width - 8
                        }

                        VButton {
                            id: prefixBrowse

                            icon: "folder"
                            text: "Browse"

                            onClicked: prefixPicker.open()
                        }
                    }
                }
            }

            VButton {
                icon: art.visible ? "up" : "down"
                small: true
                text: art.visible ? "Hide artwork" : "Artwork"

                onClicked: art.visible = !art.visible
            }

            Column {
                id: art

                spacing: 16
                visible: false
                width: parent.width

                VText {
                    color: Theme.glassMuted
                    font.pixelSize: 13
                    lineHeight: 1.35
                    text: "Pictures for the library and the game's page. Kaon keeps a copy, so the files you pick can be moved or deleted afterwards."
                    width: parent.width
                    wrapMode: Text.Wrap
                }

                ArtRow {
                    id: cardRow

                    hint: "Tall, like a box (600 × 900)"
                    label: "Cover"

                    onBrowse: view.pickImage(cardRow)
                }

                ArtRow {
                    id: heroRow

                    hint: "Wide, across the top of the game's page (1920 × 620)"
                    label: "Banner"

                    onBrowse: view.pickImage(heroRow)
                }

                ArtRow {
                    id: logoRow

                    hint: "Drawn over the banner. A transparent PNG works best."
                    label: "Logo"

                    onBrowse: view.pickImage(logoRow)
                }
            }
        }
    }

    BackBar {
        label: Nav.addGameFrom === "settings" ? "Settings" : Nav.addGameFrom === "game" && Nav.game ? Nav.game.name :
                                                                                                      "Library"

        raised: flick.contentY > 44
        title: view.title
        width: view.width

        onBack: Nav.back()
    }

    FileDialog {
        id: exePicker

        currentFolder: StandardPaths.standardLocations(StandardPaths.HomeLocation)[0]

        onAccepted: exeBox.text = view.localPath(selectedFile)
    }

    FileDialog {
        id: winePicker

        currentFolder: "file:///usr/bin"

        onAccepted: wineBox.text = view.localPath(selectedFile)
    }

    FileDialog {
        id: imagePicker

        // The row the picked file goes into
        property ArtRow target: null

        currentFolder: StandardPaths.standardLocations(StandardPaths.PicturesLocation)[0]
        nameFilters: ["Images (*.png *.jpg *.jpeg *.webp *.bmp *.gif)", "All files (*)"]

        onAccepted: {
            if (target)
                target.text = view.localPath(selectedFile);
        }
    }

    FolderDialog {
        id: prefixPicker

        currentFolder: StandardPaths.standardLocations(StandardPaths.HomeLocation)[0]

        onAccepted: prefixBox.text = view.localPath(selectedFolder)
    }

    // One picture: a preview, where it comes from, and a way to pick or clear it
    component ArtRow: Column {
        id: artRow

        property string hint
        property string label

        // What the box holds, as something Image can show. It waits for typing to pause, so a half-typed path isn't
        // loaded at every key.
        property string preview
        property alias text: box.text

        signal browse

        spacing: 6
        width: parent.width

        Timer {
            id: previewDelay

            interval: 400

            onTriggered: {
                const t = box.text.trim();
                artRow.preview = t.startsWith("/") ? "file://" + t : t;
            }
        }

        VText {
            font.pixelSize: 13
            font.weight: Font.Bold
            text: artRow.label
        }

        VText {
            color: Theme.glassMuted
            font.pixelSize: 12
            text: artRow.hint
        }

        Row {
            spacing: 8
            width: parent.width

            Rectangle {
                border.color: Theme.glassLine
                color: Theme.glassRaised
                height: 40
                radius: 8
                width: 40

                Image {
                    anchors.fill: parent
                    anchors.margins: 2
                    asynchronous: true
                    fillMode: Image.PreserveAspectFit
                    source: artRow.preview
                    sourceSize.height: 80
                }
            }

            TextBox {
                id: box

                accessibleName: artRow.label
                placeholder: "Image file or web address"
                width: parent.width - 40 - browse.width - clear.width - 24

                onTextChanged: previewDelay.restart()
            }

            VButton {
                id: browse

                icon: "folder"
                text: "Browse"

                onClicked: artRow.browse()
            }

            VButton {
                id: clear

                ToolTip.delay: 500
                ToolTip.text: "No " + artRow.label.toLowerCase()
                ToolTip.visible: hovered
                accessibleName: "Clear the " + artRow.label.toLowerCase()
                enabled: box.text !== ""
                icon: "x"
                quiet: true

                onClicked: box.text = ""
            }
        }
    }
}
