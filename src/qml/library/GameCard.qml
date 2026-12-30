import QtQuick

import dev.lorendb.kaon

Item {
    id: card

    readonly property bool busy: game ? GameStatus.steps(game, GameStatus.revision).some(s => s.state === "busy") : false
    property real cardWidth: 132
    // From the row's ListModel. A rescan swaps in the new object without making the card again.
    required property Game game
    readonly property string group: game ? GameStatus.group(game, GameStatus.revision) : "none"
    readonly property bool hot: mouse.containsMouse || activeFocus

    Accessible.name: game ? game.name + ", " + summary.text : ""
    Accessible.role: Accessible.Button
    activeFocusOnTab: true
    height: cardWidth * 1.5 + 50
    width: cardWidth

    Accessible.onPressAction: if (game)
                                  Nav.openGame(game)
    Keys.onEnterPressed: Nav.openGame(game)
    Keys.onReturnPressed: Nav.openGame(game)
    Keys.onSpacePressed: Nav.openGame(game)

    Item {
        id: cover

        readonly property color groupLed: Theme.led(card.group)

        height: card.cardWidth * 1.5
        scale: card.hot ? 1.03 : 1
        width: card.cardWidth
        y: card.hot ? -2 : 0

        Behavior on scale {
            NumberAnimation {
                duration: Theme.durationFast
                easing.type: Theme.easeOut
            }
        }
        Behavior on y {
            NumberAnimation {
                duration: Theme.durationFast
                easing.type: Theme.easeOut
            }
        }

        // Soft status-tinted hover/focus aura behind the cover.
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            border.color: card.activeFocus ? Qt.rgba(Theme.ledBlue.r, Theme.ledBlue.g, Theme.ledBlue.b, 0.32) : Qt.rgba(
                                                 cover.groupLed.r, cover.groupLed.g, cover.groupLed.b, card.group === "none"
                                                 ? 0.16 : 0.24)
            border.width: 5
            color: "transparent"
            opacity: card.hot ? 1 : 0
            radius: 17

            Behavior on opacity {
                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }
        }

        Rectangle {
            anchors.fill: parent
            color: Theme.glassRaised
            radius: 14

            VText {
                anchors.fill: parent
                anchors.margins: 12
                color: Theme.glassMuted
                font.pixelSize: 15
                font.weight: Font.ExtraBold
                text: card.game ? card.game.name : ""
                verticalAlignment: Text.AlignBottom
                visible: !art.ready
                wrapMode: Text.Wrap
            }
        }

        RoundedImage {
            id: art

            anchors.fill: parent
            radius: 14
            source: card.game ? card.game.cardImage : ""
            sourceSize.width: 300
        }

        // Faint translucent glass rim so dark cover art stays cleanly defined against the black visor.
        Rectangle {
            anchors.fill: parent
            border.color: card.hot ? "#30ffffff" : Theme.glassHairline
            border.width: 1
            color: "transparent"
            radius: 14

            Behavior on border.color {
                ColorAnimation {
                    duration: Theme.durationFast
                }
            }
        }

        Row {
            anchors.left: parent.left
            anchors.margins: 8
            anchors.top: parent.top
            spacing: 4

            Repeater {
                model: card.game ? [card.game.type === Game.Demo ? "Demo" : "", card.game.vrOnly && !GameStatus.nativeVrOverridden(card.game,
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

        Rectangle {
            anchors.fill: parent
            anchors.margins: -4
            border.color: card.activeFocus ? Theme.ledBlue : Theme.glassText
            border.width: 2
            color: "transparent"
            opacity: card.hot ? 1 : 0
            radius: 18

            Behavior on opacity {
                NumberAnimation {
                    duration: Theme.durationFast
                    easing.type: Theme.easeOut
                }
            }
        }
    }

    VText {
        color: card.hot ? "#ffffff" : Theme.glassText
        elide: Text.ElideRight
        font.pixelSize: 13
        font.weight: Font.Bold
        text: card.game ? card.game.name : ""
        width: parent.width
        y: cover.height + 10

        Behavior on color {
            ColorAnimation {
                duration: Theme.durationFast
            }
        }
    }

    Row {
        spacing: 7
        width: parent.width
        y: cover.height + 30

        Led {
            anchors.verticalCenter: parent.verticalCenter
            blinking: card.busy
            color: Theme.led(card.group)
            size: 7
        }

        VText {
            id: summary

            anchors.verticalCenter: parent.verticalCenter
            color: Theme.glassMuted
            elide: Text.ElideRight
            font.pixelSize: 12
            text: card.game ? GameStatus.summary(card.game, GameStatus.revision) : ""
            width: parent.width - 14
        }
    }

    MouseArea {
        id: mouse

        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        hoverEnabled: true

        onClicked: Nav.openGame(card.game)
    }
}
