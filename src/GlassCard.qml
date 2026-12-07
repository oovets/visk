import QtQuick
import QtQuick.Effects

// A translucent card that reads as glass without a backdrop blur, which Qt Quick
// has no way to do over the items behind it: a see-through fill that firms up
// when it is in use, a slight top-to-bottom sheen, a light edge along the top
// and a soft shadow underneath. A compositor that blurs the window adds to it.
Item {
    id: card

    // The fill's color, before its opacity.
    property color tint: theme.background
    // What the edges and the sheen are mixed from.
    property color ink: theme.foreground
    property color borderColor: Qt.rgba(ink.r, ink.g, ink.b, 0.14)
    property real radius: 22
    // More opaque while focused or holding text, so it stays easy to read.
    property bool solid: false
    // Without a real blur behind it (macOS for now) the card stays more opaque.
    readonly property real restingOpacity: Qt.platform.os === "osx" ? 0.86 : 0.62
    readonly property real solidOpacity: Qt.platform.os === "osx" ? 0.94 : 0.84
    property real fillOpacity: solid ? solidOpacity : restingOpacity
    // The fill's objectName, for tests that look at its frame.
    property string fillName: "glassFill"

    Behavior on fillOpacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

    RectangularShadow {
        anchors.fill: parent
        anchors.topMargin: 2
        offset.y: 6
        radius: card.radius
        blur: 22
        spread: -2
        color: Qt.rgba(0, 0, 0, theme.light ? 0.16 : 0.42)
    }

    Rectangle {
        id: fill
        objectName: card.fillName
        anchors.fill: parent
        radius: card.radius
        color: Qt.rgba(card.tint.r, card.tint.g, card.tint.b, card.fillOpacity)
        border.width: 1
        border.color: card.borderColor

        // Lighter at the top, as light falls on a curved pane.
        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: Math.max(0, card.radius - 1)
            gradient: Gradient {
                GradientStop { position: 0; color: Qt.rgba(card.ink.r, card.ink.g, card.ink.b, theme.light ? 0.05 : 0.07) }
                GradientStop { position: 0.55; color: Qt.rgba(card.ink.r, card.ink.g, card.ink.b, 0.0) }
            }
        }

        // The glass edge catching the light.
        Rectangle {
            anchors.top: parent.top
            anchors.topMargin: 1
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.max(0, parent.width - 2 * card.radius)
            height: 1
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: Qt.rgba(1, 1, 1, 0) }
                GradientStop { position: 0.5; color: Qt.rgba(1, 1, 1, theme.light ? 0.55 : 0.16) }
                GradientStop { position: 1; color: Qt.rgba(1, 1, 1, 0) }
            }
        }
    }
}
