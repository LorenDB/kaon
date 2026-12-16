import QtQuick
import QtQuick.Controls.Basic

import dev.lorendb.kaon

// Version, nightly builds, prereleases, download and delete for one mod, folded into a single dropdown. The choice applies to every
// game, as it always has.
Item {
    id: picker

    // Whether the mod is being installed in any game. Kept up to date from busyChanged rather than by asking every game
    // on every status change.
    property bool busyAnywhere: false
    readonly property ModRelease current: mod.currentRelease
    // The current release is on its way down. An install may be waiting for it, and would be dropped by a switch.
    readonly property bool downloading: mod.type === Mod.Installable && GameStatus.isDownloading(mod, current,
                                                                                                 GameStatus.revision)
    property Game game: null
    // When the mod is installed in this game, its version can't change until it's uninstalled
    readonly property bool installed: game !== null && mod.type === Mod.Installable && GameStatus.isInstalled(mod, game,
                                                                                                              GameStatus.revision)
    // The menu stays shut only while the mod is installed in this game
    readonly property bool locked: installed
    required property Mod mod
    property int popupEpoch: 0
    // Long lists get a search field so a version can be found without scrolling through all of them.
    // totalCount notifies; a rowCount() call in a binding would run once and go stale.
    readonly property bool showSearch: releases.totalCount > 6
    readonly property ModRelease shown: installed ? GameStatus.installedRelease(mod, game, GameStatus.revision) ?? current :
                                                    current


    // The version applies to every game, and an install in flight or waiting for its download uses the current one. A
    // switch then would put in the wrong version, record the wrong one, or drop the install. Other versions can still be
    // fetched or deleted meanwhile.
    readonly property bool switchLocked: downloading || (mod.type === Mod.Installable && busyAnywhere)

    function choose(id) {
        if (current && current.id === id)
            return;
        if (switchLocked) {
            Nav.notify(downloading ? "The version can change once this download finishes" :
                                     "The version can change once the install finishes", "warn");
            return;
        }
        mod.setCurrentRelease(id);
    }

    function confirmDelete(release) {
        if (!release)
            return;
        const mod = picker.mod;
        // A fetch of the release list replaces these objects, maybe while the question is open, so only the id is kept
        const id = release.id;
        const title = mod.releaseTitle(release);
        pop.close();
        const text = mod.userManaged
              ? "This removes Kaon's copy of this build. You can install it again from disk any time." :
                "This removes the downloaded files. You can download it again any time.";
        Nav.confirm("Delete " + title + "?", text, "Delete", () => deleteNow(mod, id, title), true);
    }

    // The answer to confirmDelete(), with the release looked up again
    function deleteNow(mod, id, title) {
        const release = mod.releaseFromId(id);
        if (release)
            mod.deleteRelease(release);
        else
            Nav.notify(title + " is no longer in the list of versions, so nothing was deleted", "warn");
    }

    function hideNightlies() {
        releases.showNightlies = false;
        // The current release may have been a nightly that's now hidden
        if (current && current.nightly)
            selectFirstUnfiltered();
    }

    function hidePrereleases() {
        releases.showPrereleases = false;
        // The current release may have been a prerelease that's now hidden
        if (current && current.prerelease)
            selectFirstUnfiltered();
    }

    function refreshBusy() {
        let busy = false;
        if (mod.type === Mod.Installable) {
            for (const g of GamesFilterModel.library()) {
                if (mod.isBusyForGame(g)) {
                    busy = true;
                    break;
                }
            }
        }
        busyAnywhere = busy;
    }

    function selectFirstUnfiltered() {
        if (switchLocked)
            return;
        const prev = releases.filterText;
        if (prev !== "")
            releases.filterText = "";
        if (releases.rowCount() > 0)
            mod.setCurrentRelease(releases.data(releases.index(0, 0), Qt.UserRole + 1));
        if (prev !== "")
            releases.filterText = prev;
    }

    Accessible.name: picker.mod.name + " version, " + label.text
    Accessible.role: Accessible.ComboBox
    ToolTip.delay: 500
    ToolTip.text: picker.locked ? "Uninstall it from this game to change the version" : label.truncated && picker.shown
                                  ? picker.mod.releaseTitle(picker.shown) : ""
    ToolTip.visible: (picker.locked || (label.truncated && picker.shown !== null)) && mouse.containsMouse
    activeFocusOnTab: !locked
    implicitHeight: 32
    implicitWidth: Math.min(260, label.implicitWidth + 46)
    opacity: locked ? 0.6 : 1

    Accessible.onPressAction: if (!picker.locked)
                                  pop.open()
    Component.onCompleted: refreshBusy()
    Keys.onEnterPressed: if (!picker.locked)
                             pop.open()
    Keys.onReturnPressed: if (!picker.locked)
                              pop.open()
    Keys.onSpacePressed: if (!picker.locked)
                             pop.open()
    onLockedChanged: if (locked)
                         pop.close()
    onModChanged: refreshBusy()
    onPopupEpochChanged: pop.close()

    ModReleaseFilter {
        id: releases

        mod: picker.mod
    }

    Connections {
        function onBusyChanged() {
            picker.refreshBusy();
        }

        target: picker.mod
    }

    Rectangle {
        anchors.fill: parent
        border.color: !picker.locked && (mouse.containsMouse || pop.visible) ? Theme.glassMuted : Theme.glassLine
        border.width: 1.5
        color: "transparent"
        radius: height / 2
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -4
        border.color: Theme.ledBlue
        border.width: 2
        color: "transparent"
        radius: height / 2
        visible: picker.activeFocus
    }

    VText {
        id: label

        anchors.left: parent.left
        anchors.leftMargin: 14
        anchors.right: caret.left
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        elide: Text.ElideRight
        font.pixelSize: 12
        font.weight: Font.Bold
        text: picker.shown ? picker.mod.releaseLabel(picker.shown) : (picker.mod.userManaged ? "None installed" :
                                                                                               "Looking for releases")
    }

    Icon {
        id: caret

        anchors.right: parent.right
        anchors.rightMargin: 11
        anchors.verticalCenter: parent.verticalCenter
        color: Theme.glassMuted
        name: "down"
        size: 14
        stroke: 2.2
        visible: !picker.locked
    }

    MouseArea {
        id: mouse

        anchors.fill: parent
        cursorShape: picker.locked ? Qt.ArrowCursor : Qt.PointingHandCursor
        hoverEnabled: true

        onClicked: if (!picker.locked)
                       pop.open()
    }

    Popup {
        id: pop

        // keep the whole list inside the window; it moves up instead of running off the bottom
        margins: 8
        padding: 8
        width: 356
        x: picker.width - width
        y: picker.height + 6

        background: GlassSurface {
            elevated: true
            radius: 18
        }
        contentItem: Flickable {
            id: sheet

            // The release list used to take up to 320px inside a column that could not scroll, so the
            // nightly switch and Delete sat below a short window.
            readonly property real cap: Math.max(160, (Overlay.overlay ? Overlay.overlay.height : 480) - 32)
            readonly property real footRoom: (picker.showSearch ? 56 : 0) + (releaseList.count === 0 ? 48 : 0) + (
                                                 picker.mod.hasNightlies ? 42 : 0) + (picker.mod.hasPrereleases ? 42 : 0) + (
                                                 installCustomButton.visible ? 40 : 0) + (deleteButton.visible ? 40 : 0) + (
                                                 refreshButton.visible ? 40 : 0) + 16

            boundsBehavior: Flickable.StopAtBounds
            clip: true
            contentHeight: body.implicitHeight
            contentWidth: width
            flickableDirection: Flickable.VerticalFlick
            implicitHeight: Math.min(body.implicitHeight, cap)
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

                spacing: 2
                width: sheet.width - (sheet.interactive ? 16 : 0)

                Item {
                    id: searchRow

                    height: 34
                    visible: picker.showSearch
                    width: body.width

                    Rectangle {
                        anchors.fill: parent
                        border.color: searchInput.activeFocus ? Theme.glassMuted : Theme.glassLine
                        border.width: 1.5
                        color: "transparent"
                        radius: 12
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.IBeamCursor

                        onClicked: mouse => {
                            searchInput.forceActiveFocus();
                            searchInput.cursorPosition = mouse.x < searchInput.x ? 0 : searchInput.text.length;
                        }
                    }

                    Icon {
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.glassFaint
                        name: "search"
                        size: 15
                        stroke: 2
                    }

                    TextInput {
                        id: searchInput

                        activeFocusOnTab: true
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.leftMargin: 34
                        anchors.right: clearSearch.visible ? clearSearch.left : parent.right
                        anchors.rightMargin: 4
                        anchors.top: parent.top
                        clip: true
                        color: Theme.glassText
                        font.family: Theme.font
                        font.pixelSize: 13
                        selectByMouse: true
                        selectedTextColor: Theme.glass
                        selectionColor: Theme.glassMuted
                        verticalAlignment: TextInput.AlignVCenter

                        Keys.onEscapePressed: {
                            if (text !== "") {
                                text = "";
                                releases.filterText = "";
                            } else {
                                pop.close();
                            }
                        }
                        onTextEdited: releases.filterText = text

                        VText {
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.glassFaint
                            font.pixelSize: 13
                            text: "Search versions"
                            visible: parent.text === ""
                        }
                    }

                    Item {
                        id: clearSearch

                        Accessible.name: "Clear search"
                        Accessible.role: Accessible.Button
                        activeFocusOnTab: visible
                        anchors.right: parent.right
                        anchors.rightMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        height: 24
                        visible: searchInput.text !== ""
                        width: 24

                        Keys.onEnterPressed: {
                            searchInput.text = "";
                            releases.filterText = "";
                        }
                        Keys.onReturnPressed: {
                            searchInput.text = "";
                            releases.filterText = "";
                        }
                        Keys.onSpacePressed: {
                            searchInput.text = "";
                            releases.filterText = "";
                        }

                        Rectangle {
                            anchors.fill: parent
                            border.color: clearSearch.activeFocus ? Theme.ledBlue : "transparent"
                            border.width: 2
                            color: clearMouse.containsMouse ? Theme.glassHover : "transparent"
                            radius: 12
                        }

                        Icon {
                            anchors.centerIn: parent
                            color: Theme.glassFaint
                            name: "x"
                            size: 13
                            stroke: 2.2
                        }

                        MouseArea {
                            id: clearMouse

                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            hoverEnabled: true

                            onClicked: {
                                searchInput.text = "";
                                releases.filterText = "";
                            }
                        }
                    }
                }

                VText {
                    color: Theme.glassFaint
                    elide: Text.ElideRight
                    font.pixelSize: 11
                    text: releases.filterText !== "" ? releaseList.count + " of " + releases.totalCount + " versions" :
                                                       releaseList.count + (releaseList.count === 1 ? " version" :
                                                                                                      " versions")
                    visible: picker.showSearch && releases.totalCount > 0
                    width: body.width
                }

                ListView {
                    id: releaseList

                    // Keep a dedicated right gutter when scrolling so the scrollbar never draws over row controls.
                    readonly property real rowWidth: width - (interactive ? 16 : 0)

                    clip: true
                    height: Math.min(contentHeight, Math.max(92, sheet.cap - sheet.footRoom))
                    interactive: contentHeight > height
                    // The sheet's arrow keys move the focus ring. ListView's own would move an unused currentIndex
                    // and scroll away from the ring.
                    keyNavigationEnabled: false
                    model: releases
                    width: body.width

                    ScrollBar.vertical: GlassScrollBar {
                        bottomPadding: 4
                        topPadding: 4
                    }
                    delegate: Item {
                        id: row

                        readonly property bool downloading: GameStatus.isDownloading(picker.mod, release,
                                                                                     GameStatus.revision)
                        readonly property string kind: !release ? "" : release.nightly ? "Nightly, " : release.prerelease
                                                                                         ? "Prerelease, " : ""
                        required property var model
                        readonly property ModRelease release: picker.mod.releaseFromId(model.id)
                        readonly property bool selected: picker.current !== null && picker.current.id === model.id
                        // Whatever the name leaves over on the right: the Get button, else the status, else nothing
                        readonly property var trail: getButton.visible ? getButton : statusText.visible ? statusText : null

                        ToolTip.delay: 500
                        ToolTip.text: row.model.name
                        ToolTip.visible: rowMouse.containsMouse && nameText.truncated
                        activeFocusOnTab: true
                        height: 46
                        width: releaseList.rowWidth

                        Keys.onEnterPressed: picker.choose(row.model.id)
                        Keys.onReturnPressed: picker.choose(row.model.id)
                        Keys.onSpacePressed: picker.choose(row.model.id)

                        Rectangle {
                            anchors.fill: parent
                            color: row.selected || row.activeFocus ? Theme.glassRaised : rowMouse.containsMouse ? Theme.glassHover :
                                                                                                                  "transparent"
                            radius: 12
                        }

                        Rectangle {
                            anchors.fill: parent
                            border.color: Theme.ledBlue
                            border.width: 2
                            color: "transparent"
                            radius: 12
                            visible: row.activeFocus
                            z: 2
                        }

                        Led {
                            anchors.verticalCenter: parent.verticalCenter
                            blinking: row.downloading
                            color: row.release && (row.release.downloaded || row.downloading) ? Theme.ledGreen : Theme.ledOff
                            size: 7
                            x: 14
                        }

                        // Long names take whatever the status text and the Get button leave over, and the
                        // full name is one hover away
                        Column {
                            anchors.left: parent.left
                            anchors.leftMargin: 32
                            anchors.right: row.trail ? row.trail.left : parent.right
                            anchors.rightMargin: row.trail ? 8 : 14
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 1

                            VText {
                                id: nameText

                                elide: Text.ElideRight
                                font.pixelSize: 13
                                font.weight: row.selected ? Font.ExtraBold : Font.Medium
                                text: row.model.name
                                width: parent.width
                            }

                            VText {
                                color: Theme.glassFaint
                                elide: Text.ElideRight
                                font.pixelSize: 11
                                text: row.kind + row.model.timestamp.toLocaleDateString(Qt.locale(), Locale.ShortFormat)
                                width: parent.width
                            }
                        }

                        MouseArea {
                            id: rowMouse

                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            hoverEnabled: true

                            onClicked: picker.choose(row.model.id)
                        }

                        VText {
                            id: statusText

                            anchors.right: removeButton.visible ? removeButton.left : parent.right
                            anchors.rightMargin: removeButton.visible ? 2 : 14
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.glassFaint
                            font.pixelSize: 12
                            text: row.downloading ? "Downloading" : "On disk"
                            visible: row.downloading || (row.release !== null && row.release.downloaded)
                        }

                        // A version that isn't the chosen one can go without choosing it first
                        VButton {
                            id: removeButton

                            Accessible.name: "Delete " + row.model.name
                            ToolTip.delay: 500
                            ToolTip.text: "Delete this version"
                            ToolTip.visible: hovered
                            anchors.right: parent.right
                            anchors.rightMargin: 6
                            anchors.verticalCenter: parent.verticalCenter
                            icon: "trash"
                            quiet: true
                            small: true
                            visible: !row.selected && !row.downloading && row.release !== null && row.release.downloaded

                            onClicked: picker.confirmDelete(row.release)
                        }

                        VButton {
                            id: getButton

                            anchors.right: parent.right
                            anchors.rightMargin: 6
                            anchors.verticalCenter: parent.verticalCenter
                            icon: "download"
                            small: true
                            text: "Get"
                            visible: !row.downloading && row.release !== null && !row.release.downloaded

                            onClicked: GameStatus.download(picker.mod, row.release)
                        }
                    }
                }

                VText {
                    color: Theme.glassMuted
                    font.pixelSize: 13
                    text: {
                        if (releases.totalCount === 0)
                            return picker.mod.userManaged ? "No custom UEVR builds installed yet." :
                                                            "Looking for releases. Check your connection if this doesn't change.";
                        if (releases.filterText !== "")
                            return 'No versions match "' + releases.filterText + '".';
                        return "No versions to show with these options.";
                    }
                    visible: releaseList.count === 0
                    width: body.width
                    wrapMode: Text.Wrap
                }

                Rectangle {
                    color: Theme.glassLine
                    height: 1
                    visible: nightlyRow.visible || prereleaseRow.visible || installCustomButton.visible
                             || deleteButton.visible || refreshButton.visible
                    width: body.width
                }

                Item {
                    id: nightlyRow

                    height: 40
                    visible: picker.mod.hasNightlies
                    width: body.width

                    VText {
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.glassMuted
                        font.pixelSize: 13
                        text: "Include nightly builds"
                        x: 14
                    }

                    ToggleSwitch {
                        id: nightlySwitch

                        accessibleName: "Include nightly builds"
                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        checked: releases.showNightlies

                        onToggled: releases.showNightlies ? picker.hideNightlies() : releases.showNightlies = true
                    }
                }

                Item {
                    id: prereleaseRow

                    height: 40
                    visible: picker.mod.hasPrereleases
                    width: body.width

                    VText {
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.glassMuted
                        font.pixelSize: 13
                        text: "Include prereleases"
                        x: 14
                    }

                    ToggleSwitch {
                        id: prereleaseSwitch

                        accessibleName: "Include prereleases"
                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        checked: releases.showPrereleases

                        onToggled: releases.showPrereleases ? picker.hidePrereleases() : releases.showPrereleases = true
                    }
                }

                VButton {
                    id: installCustomButton

                    icon: "plus"
                    small: true
                    text: "Install custom UEVR..."
                    visible: picker.mod.userManaged
                    width: Math.min(implicitWidth, body.width)

                    onClicked: {
                        pop.close();
                        Nav.installCustomUevr();
                    }
                }

                Item {
                    height: 4
                    visible: installCustomButton.visible && deleteButton.visible
                    width: 1
                }

                VButton {
                    id: deleteButton

                    ToolTip.delay: 500
                    ToolTip.text: picker.current ? picker.mod.releaseTitle(picker.current) : ""
                    ToolTip.visible: hovered && picker.current !== null
                    icon: "trash"
                    small: true
                    text: "Delete this version"
                    // An install may be unpacking the current version
                    visible: picker.current !== null && picker.current.downloaded && !picker.switchLocked
                    width: Math.min(implicitWidth, body.width)

                    onClicked: picker.confirmDelete(picker.current)
                }

                Item {
                    height: 4
                    visible: refreshButton.visible && deleteButton.visible
                    width: 1
                }

                VButton {
                    id: refreshButton

                    enabled: !refreshing.running
                    icon: "refresh"
                    small: true
                    text: refreshing.running ? "Checking" : "Check for new versions"
                    visible: !picker.mod.userManaged
                    width: Math.min(implicitWidth, body.width)

                    onClicked: {
                        picker.mod.refreshReleases();
                        refreshing.restart();
                    }

                    // The list says nothing when it is done, so the button rests a moment instead of being pressed
                    // again and again
                    Timer {
                        id: refreshing

                        interval: 3000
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
        onClosed: {
            // A search typed here must not hide releases the next time the menu opens
            releases.filterText = "";
            searchInput.text = "";
        }
        onOpened: Qt.callLater(() => {
            const first = releaseList.itemAtIndex(0);
            if (first)
                first.forceActiveFocus();
            else if (nightlySwitch.visible)
                nightlySwitch.forceActiveFocus();
            else if (prereleaseSwitch.visible)
                prereleaseSwitch.forceActiveFocus();
            else if (installCustomButton.visible)
                installCustomButton.forceActiveFocus();
        })
        onVisibleChanged: Nav.popupShown(pop, visible)
    }
}
