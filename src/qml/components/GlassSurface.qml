pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Effects

import dev.lorendb.kaon

// A dark-glass card or floating sheet with subtle top-down lighting and a catch-light along its upper rim.
Item {
    id: surface

    property color borderColor: Theme.glassLine
    property bool elevated: false
    property real radius: 16

    Loader {
        active: surface.elevated
        anchors.fill: parent

        sourceComponent: Item {
            Rectangle {
                id: shadowShape

                anchors.fill: parent
                color: Theme.glassPanel
                layer.enabled: true
                radius: surface.radius
                visible: false
            }

            MultiEffect {
                anchors.fill: shadowShape
                autoPaddingEnabled: true
                shadowBlur: 0.72
                shadowColor: Theme.glassEdgeShadow
                shadowEnabled: true
                shadowHorizontalOffset: 0
                shadowVerticalOffset: 10
                source: shadowShape
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        border.color: surface.borderColor
        border.width: 1
        radius: surface.radius

        gradient: Gradient {
            GradientStop {
                color: surface.elevated ? "#191c24" : "#15181f"
                position: 0
            }

            GradientStop {
                color: "#101217"
                position: 1
            }
        }
    }

    // Specular catch-light along the top edge, echoing the top-lit glass bezel.
    Rectangle {
        anchors.left: parent.left
        anchors.leftMargin: Math.min(surface.width * 0.25, surface.radius * 0.75)
        anchors.right: parent.right
        anchors.rightMargin: Math.min(surface.width * 0.25, surface.radius * 0.75)
        anchors.top: parent.top
        anchors.topMargin: 1
        height: 1

        gradient: Gradient {
            orientation: Gradient.Horizontal

            GradientStop {
                color: "#00ffffff"
                position: 0
            }

            GradientStop {
                color: surface.elevated ? Theme.glassRimTop : Theme.glassHairline
                position: 0.5
            }

            GradientStop {
                color: "#00ffffff"
                position: 1
            }
        }
    }
}
