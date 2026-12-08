import QtQuick
import QtQuick.Layouts

// The composer's glass card, floating over the bottom of the conversation it
// writes to. It holds whatever it is given, stacked from the bottom up, and
// grows and shrinks with it: a slim pill while empty and unused, a card with
// room for a reply preview and suggestions while writing. The card swallows
// pointer and hover events, so the messages scrolling beneath it don't react.
Item {
    id: card

    property bool expanded: false
    // Firmer glass while focused or holding text.
    property bool solid: false
    property real radius: 22
    property color tint: theme.background
    property color ink: theme.foreground
    property color borderColor: Qt.rgba(ink.r, ink.g, ink.b, 0.14)
    property string backgroundName: "glassFill"
    readonly property real padding: expanded ? 6 : 3
    default property alias content: column.data

    // A press on the card around its content, for focusing the text field.
    signal backgroundPressed()

    // The column's height, summed from its children by bindings rather than
    // from the layout's implicitHeight, which only updates on a polish pass.
    // Keeps the card at its final height the moment content appears or
    // disappears, so content is where it is clicked in the same frame.
    readonly property real contentImplicitHeight: {
        var total = 0
        var visibleCount = 0
        for (var i = 0; i < column.children.length; ++i) {
            var child = column.children[i]
            if (!child.visible)
                continue
            var margins = 0
            if (child.Layout)
                margins += child.Layout.topMargin + child.Layout.bottomMargin
            total += child.implicitHeight + margins
            ++visibleCount
        }
        if (visibleCount > 1)
            total += (visibleCount - 1) * column.spacing
        return total
    }

    implicitHeight: contentImplicitHeight + 2 * padding
    height: implicitHeight

    // The card takes its new size at once, so its content is where it is
    // clicked; the glass behind it catches up.
    GlassCard {
        id: glass
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: card.height
        radius: Math.min(card.radius, height / 2)
        Behavior on height { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
        tint: card.tint
        ink: card.ink
        borderColor: card.borderColor
        solid: card.solid
        fillName: card.backgroundName
    }

    HoverHandler { blocking: true }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onPressed: card.backgroundPressed()
    }

    // Pinned to the bottom, so the field stays put while the card opens upward.
    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: card.padding
        spacing: 6
        // Binding-driven height (same sum as the card's), so the column sits
        // at its final spot the moment content appears or disappears; its
        // own implicitHeight only updates on a polish pass.
        height: card.contentImplicitHeight
    }
}
