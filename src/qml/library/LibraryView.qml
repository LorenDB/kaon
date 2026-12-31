import QtCore
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Shapes

import dev.lorendb.kaon

// The library, grouped by what Kaon can do for each game. Each group is a toggle chip, so hiding the games Kaon can't
// mod is one click and nothing is filtered away without saying so. Rows of covers are built here so the list stays
// virtualized for big libraries.
Item {
    id: view

    // A ListModel of covers for each row of them, by row key. Rows off screen are kept up to date too, so one scrolled
    // into view starts out right. Each row of rowModel holds its own as "cards".
    property var cardModels: ({})
    readonly property real cardW: (inner - 14 * (cols - 1)) / cols
    readonly property int cols: Math.max(2, Math.floor((inner + 14) / (118 + 14)))
    property var groups: ({
                              "ready": [],
                              "setup": [],
                              "native": [],
                              "none": []
                          })
    readonly property real inner: width - 2 * Theme.pad
    // The chips wrap onto three lines in a small window unless they say less
    readonly property bool narrow: width < 1030
    readonly property var order: ["ready", "setup", "native", "none"]
    property bool ready: false
    // The games in each row of covers, by row key, for the rows to pick up
    property var rowGames: ({})
    // The row keys in the order rowModel holds them
    property var rowKeys: []
    property bool settled: false
    readonly property var shortTitles: ({
                                            "ready": "Ready",
                                            "setup": "Setup",
                                            "native": "Built-in VR",
                                            "none": "No mod"
                                        })
    // The loader hides this page without destroying it. parent.visible is that loader.
    readonly property bool shown: parent !== null && parent.visible
    // Groups that are switched on
    readonly property var shownGroups: {
        if (librarySettings.shownJson !== "") {
            try {
                const parsed = JSON.parse(librarySettings.shownJson);
                if (Array.isArray(parsed))
                    return parsed;
            } catch (e) {}
        }
        // Saved before the JSON key existed, or the default
        return librarySettings.shownGroups;
    }
    // A status changed while the page was hidden. The groups are worked out again when it shows.
    property bool stale: false
    readonly property var titles: ({
                                       "ready": "Ready for VR",
                                       "setup": "Needs setup",
                                       "native": "Has its own VR mode",
                                       "none": "No VR mod yet"
                                   })
    property int total: 0

    function closePopups() {
        filters.close();
    }

    // Puts a row's games in order in its ListModel, and points covers that stay at the current Game objects. Covers
    // whose game left wait behind the others until rebuild() drops them, so a game arriving from another row is drawn
    // from the image its old cover still holds.
    function placeCards(cards, games) {
        for (let i = 0; i < games.length; ++i) {
            const g = games[i];
            const ident = String(g.store) + "/" + g.settingsId;
            let at = -1;
            for (let j = i; j < cards.count; ++j) {
                if (cards.get(j).ident === ident) {
                    at = j;
                    break;
                }
            }
            if (at < 0) {
                cards.insert(i, {
                                 "ident": ident,
                                 "game": g
                             });
                continue;
            }
            if (at > i)
                cards.move(at, i, 1);
            if (cards.get(i).game !== g)
                cards.set(i, {
                              "game": g
                          });
        }
    }

    // Rows are keyed by place, "c/ready/2" being the third row of Ready, and the covers in a row by game. A rebuild
    // only touches what changed: a cover that stays keeps its delegate and its decoded art. A new list as the model
    // made every cover again, and most of the art came back from disk.
    function rebuild() {
        let keys = [];
        let rows = {};
        let games = {};
        // A search looks in every group. Someone who types a game's name wants that game, whichever group it is in.
        const searching = GamesFilterModel.search !== "";
        for (const key of order) {
            const members = groups[key];
            const hidden = shownGroups.indexOf(key) < 0;
            if (members.length === 0 || (hidden && !searching))
                continue;
            const head = "h/" + key;
            keys.push(head);
            rows[head] = {
                "rowKey": head,
                "kind": "header",
                "group": key,
                "count": members.length,
                "found": hidden
            };
            for (let i = 0; i < members.length; i += cols) {
                const rowKey = "c/" + key + "/" + i / cols;
                keys.push(rowKey);
                rows[rowKey] = {
                    "rowKey": rowKey,
                    "kind": "cards",
                    "group": key,
                    "count": 0,
                    "found": false
                };
                games[rowKey] = members.slice(i, i + cols);
            }
        }

        // Covers first go where they belong, both in rows that stay and in new ones, while every old cover is still
        // there. Nothing is taken away until the end.
        let changed = [];
        for (const key in games) {
            const now = games[key];
            const before = rowGames[key];
            if (before && before.length === now.length && before.every((g, i) => g === now[i]))
                continue;
            if (!cardModels[key])
                cardModels[key] = cardList.createObject(view);
            placeCards(cardModels[key], now);
            changed.push(key);
        }

        let have = rowKeys.slice();
        for (let i = 0; i < keys.length; ++i) {
            const row = rows[keys[i]];
            if (have[i] !== keys[i]) {
                const from = have.indexOf(keys[i], i + 1);
                if (from < 0) {
                    row.cards = cardModels[keys[i]] ?? noCards;
                    rowModel.insert(i, row);
                    have.splice(i, 0, keys[i]);
                    continue;
                }
                rowModel.move(from, i, 1);
                have.splice(i, 0, have.splice(from, 1)[0]);
            }
            if (row.kind === "header") {
                const old = rowModel.get(i);
                if (old.count !== row.count || old.found !== row.found)
                    rowModel.set(i, {
                                     "count": row.count,
                                     "found": row.found
                                 });
            }
        }
        // The view lays out changes once a frame. Make the new rows' covers now, while the old ones still hold the art.
        list.forceLayout();

        // Rows that stayed behind the others are the ones going away
        if (have.length > keys.length)
            rowModel.remove(keys.length, have.length - keys.length);
        rowKeys = keys;
        for (const key of changed) {
            const cards = cardModels[key];
            if (cards.count > games[key].length)
                cards.remove(games[key].length, cards.count - games[key].length);
        }
        for (const key in cardModels) {
            if (!games[key]) {
                cardModels[key].destroy();
                delete cardModels[key];
            }
        }
        rowGames = games;
    }

    function regroup() {
        // The first scan waits until every store has published, so games don't trickle in one library at a time. When the
        // stores know what they held last time, that is shown until then. A later rescan, or the scan that checks last
        // time's games, keeps this grid and only swaps in the new objects, or the cards would point at deleted games.
        if (GamesFilterModel.scanning && !settled && !GamesFilterModel.libraryKnown())
            return;

        stale = false;
        let g = {
            "ready": [],
            "setup": [],
            "native": [],
            "none": []
        };
        const games = GamesFilterModel.games();
        for (const game of games)
            g[GameStatus.group(game)].push(game);
        groups = g;
        total = games.length;
        settled = true;
        rebuild();
    }

    function toggleGroup(key) {
        let next = shownGroups.slice();
        const i = next.indexOf(key);
        if (i >= 0)
            next.splice(i, 1);
        else
            next.push(key);
        librarySettings.shownJson = JSON.stringify(next);
        rebuild();
    }

    Component.onCompleted: {
        ready = true;
        regroup();
    }
    onColsChanged: rebuild()
    onShownChanged: {
        if (!ready)
            return;
        if (!shown)
            closePopups();
        else if (stale)
            regroup();
    }

    ListModel {
        id: rowModel
    }

    // What header rows hold for covers
    ListModel {
        id: noCards
    }

    Component {
        id: cardList

        ListModel {
        }
    }

    Settings {
        id: librarySettings

        // The older list. Still read while shownJson is unset, so a choice saved here carries over.
        property var shownGroups: ["ready", "setup", "native"]
        // view.shownGroups as JSON. A list property writes an empty list as @Invalid(), which reads back as the
        // default, so turning every group off brought the defaults back at the next start.
        property string shownJson: ""

        category: "library"
    }

    Connections {
        // Rescans replace the game objects even when the ids stay the same. The rows put the new ones in their covers.
        function onGamesChanged() {
            view.regroup();
        }

        function onScanningChanged() {
            // Starting a scan must not throw away the grid. Rebuild once the last store has published.
            if (!GamesFilterModel.scanning)
                view.regroup();
        }

        function onSortTypeChanged() {
            // Proxy invalidate should already emit gamesChanged; rebuild here so sort never looks stuck.
            view.regroup();
        }

        target: GamesFilterModel
    }

    Connections {
        // Grouping asks for every game's status, so it waits while another page covers this one
        function onChanged() {
            if (view.shown)
                view.regroup();
            else
                view.stale = true;
        }

        target: GameStatus
    }

    Item {
        id: topBar

        height: bar.height + 30
        width: view.width
        z: 1

        Item {
            id: bar

            height: Math.max(chips.height, sortRow.height)
            width: parent.width - 2 * Theme.pad
            x: Theme.pad
            y: 16

            Flow {
                id: chips

                spacing: 8
                width: parent.width - sortRow.width - 16

                Repeater {
                    model: view.order

                    Chip {
                        required property string modelData

                        checked: view.shownGroups.indexOf(modelData) >= 0
                        count: view.groups[modelData].length
                        led: Theme.led(modelData)
                        text: view.narrow ? view.shortTitles[modelData] : view.titles[modelData]

                        onToggled: view.toggleGroup(modelData)
                    }
                }
            }

            Row {
                id: sortRow

                anchors.right: parent.right
                spacing: 8

                Segmented {
                    current: GamesFilterModel.sortType
                    options: [
                        {
                            "id": GamesFilterModel.LastPlayed,
                            "label": "Recent"
                        },
                        {
                            "id": GamesFilterModel.Alphabetical,
                            "label": "A to Z"
                        }
                    ]

                    onPicked: key => GamesFilterModel.sortType = key
                }

                Chip {
                    id: filtersChip

                    attention: GamesFilterModel.filtersActive
                    checked: filters.opened
                    showLed: false
                    text: "Filters"

                    onToggled: filters.opened ? filters.close() : filters.open()

                    FilterPopup {
                        id: filters

                        x: filtersChip.width - width
                        y: filtersChip.height + 8
                    }
                }
            }
        }
    }

    ListView {
        id: list

        // A mouse scrolls with its wheel; dragging the covers around is for touch screens
        acceptedButtons: Qt.NoButton
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: topBar.bottom
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        model: rowModel
        reuseItems: true

        ScrollBar.vertical: GlassScrollBar {
        }
        delegate: Item {
            id: row

            required property ListModel cards
            required property int count
            required property bool found
            required property string group
            required property string kind
            required property string rowKey

            height: kind === "header" ? 52 : view.cardW * 1.5 + 64
            width: view.width

            Row {
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 12
                spacing: 10
                visible: row.kind === "header"
                x: Theme.pad

                Led {
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.led(row.group)
                    size: 9
                }

                VText {
                    anchors.verticalCenter: parent.verticalCenter
                    font.pixelSize: 17
                    font.weight: Font.ExtraBold
                    text: view.titles[row.group] ?? ""
                }

                VText {
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.glassFaint
                    font.pixelSize: 15
                    font.weight: Font.Bold
                    text: row.count
                }

                VText {
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.glassFaint
                    elide: Text.ElideRight
                    font.pixelSize: 13
                    leftPadding: 6
                    text: row.found ? "Hidden group, shown because it has what you searched for" :
                                      "Kaon didn't find a VR mod for these. Open a game if the engine looks wrong."
                    visible: row.group === "none" || row.found
                    width: Math.min(implicitWidth, view.width - 2 * Theme.pad - 280)
                }
            }

            Row {
                spacing: 14
                visible: row.kind === "cards"
                x: Theme.pad

                Repeater {
                    model: row.cards

                    GameCard {
                        cardWidth: view.cardW
                    }
                }
            }
        }
        // room to scroll the last row clear of the notch
        footer: Item {
            height: Theme.notchClearance + 30
            width: 1
        }
    }

    // Subtle hairline and soft fade under the filter bar once the grid has scrolled.
    Item {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: topBar.bottom
        enabled: false
        height: 20
        opacity: Math.min(1, Math.max(0, (list.contentY - list.originY) / 18))
        visible: opacity > 0.01
        z: 1

        Rectangle {
            anchors.fill: parent

            gradient: Gradient {
                GradientStop {
                    color: Theme.glass
                    position: 0
                }

                GradientStop {
                    color: "#00050608"
                    position: 1
                }
            }
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            color: Theme.glassHairline
            height: 1
        }
    }

    Column {
        id: emptyState

        // Groups that have games but are switched off
        readonly property var hiddenGroups: view.order.filter(k => view.groups[k].length > 0 && view.shownGroups.indexOf(k)
                                                                   < 0)

        function bodyText() {
            if (GamesFilterModel.scanning)
                return "Steam, Heroic, Epic, and itch are being read. Everything appears together when the last one finishes.";
            if (view.total === 0) {
                if (GamesFilterModel.search !== "")
                    return "Check the spelling, or clear the search to see your whole library.";
                if (GamesFilterModel.filtersActive)
                    return "The filters hide every game. Clear them to see your whole library.";
                return "Kaon looks for Steam, Heroic, Epic, and itch libraries. Add a game by hand with the button below, or check the filters.";
            }
            return "Turn on a group to see its games.";
        }

        function titleText() {
            if (GamesFilterModel.scanning)
                return "Looking through your libraries";
            if (view.total === 0)
                return GamesFilterModel.search !== "" ? "No games match “" + GamesFilterModel.search + "”" :
                                                        "No games found";
            return "Every group with games is switched off";
        }

        opacity: list.count === 0 ? 1 : 0
        spacing: 8
        visible: opacity > 0.01
        width: view.inner
        x: Theme.pad
        y: topBar.height + 6

        Behavior on opacity {
            NumberAnimation {
                duration: Theme.durationMed
                easing.type: Theme.easeOut
            }
        }

        Row {
            id: titleRow

            spacing: scanMark.visible ? 10 : 0
            width: parent.width

            Item {
                id: scanMark

                // Same arc the notch draws while a game is launching. The slot matches one line of the title.
                height: 22
                visible: GamesFilterModel.scanning
                width: visible ? 16 : 0

                Shape {
                    anchors.fill: parent
                    preferredRendererType: Shape.CurveRenderer
                    visible: scanMark.visible

                    RotationAnimation on rotation {
                        duration: 1000
                        from: 0
                        loops: Animation.Infinite
                        running: scanMark.visible && emptyState.visible
                        to: 360
                    }

                    ShapePath {
                        fillColor: "transparent"
                        strokeColor: Theme.glassLine
                        strokeWidth: 2.5

                        PathAngleArc {
                            centerX: scanMark.width / 2
                            centerY: scanMark.height / 2
                            radiusX: 6.5
                            radiusY: 6.5
                            sweepAngle: 360
                        }
                    }

                    ShapePath {
                        capStyle: ShapePath.RoundCap
                        fillColor: "transparent"
                        strokeColor: Theme.ledGreen
                        strokeWidth: 2.5

                        PathAngleArc {
                            centerX: scanMark.width / 2
                            centerY: scanMark.height / 2
                            radiusX: 6.5
                            radiusY: 6.5
                            startAngle: -90
                            sweepAngle: 100
                        }
                    }
                }
            }

            VText {
                font.pixelSize: 18
                font.weight: Font.ExtraBold
                text: emptyState.titleText()
                width: titleRow.width - scanMark.width - titleRow.spacing
                wrapMode: Text.Wrap
            }
        }

        VText {
            color: Theme.glassMuted
            font.pixelSize: 13
            text: emptyState.bodyText()
            width: parent.width
            wrapMode: Text.Wrap
        }

        Flow {
            spacing: 8
            topPadding: 4
            width: parent.width

            VButton {
                icon: "x"
                small: true
                text: "Clear search"
                visible: view.total === 0 && !GamesFilterModel.scanning && GamesFilterModel.search !== ""

                onClicked: GamesFilterModel.search = ""
            }

            VButton {
                icon: "sliders"
                small: true
                text: "Clear filters"
                visible: view.total === 0 && !GamesFilterModel.scanning && GamesFilterModel.filtersActive

                onClicked: GamesFilterModel.clearFilters()
            }

            Repeater {
                model: view.total > 0 ? emptyState.hiddenGroups : []

                VButton {
                    required property string modelData

                    small: true
                    text: "Show " + view.titles[modelData] + " (" + view.groups[modelData].length + ")"

                    onClicked: view.toggleGroup(modelData)
                }
            }
        }
    }
}
