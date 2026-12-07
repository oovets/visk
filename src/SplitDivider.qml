import QtQuick

// The handle between split view's panes: a thin line with a wider grip around
// it. Hovering or dragging thickens the line; dragging moves it, and a double
// click puts it back in the middle.
Item {
    id: divider

    // Qt.Vertical stacks the panes, so the line runs across and moves up and down.
    property int orientation: Qt.Vertical
    property color color: theme.foreground
    property color activeColor: theme.foreground
    property int grip: 10
    readonly property bool stacked: orientation === Qt.Vertical
    readonly property bool engaged: handle.containsMouse || handle.pressed

    // Where the pointer has dragged the line to, in the parent's coordinates.
    signal moved(real position)
    // The end of a drag that moved the line.
    signal released()
    signal reset()

    objectName: "splitDivider"
    width: stacked ? (parent ? parent.width : 0) : grip
    height: stacked ? grip : (parent ? parent.height : 0)
    z: 2

    Accessible.role: Accessible.Separator
    Accessible.name: qsTr("Resize split view")

    Rectangle {
        anchors.centerIn: parent
        width: divider.stacked ? parent.width : thickness
        height: divider.stacked ? thickness : parent.height
        property real thickness: divider.engaged ? 3 : 1
        radius: thickness / 2
        color: divider.engaged ? divider.activeColor : divider.color
        opacity: divider.engaged ? 0.55 : 1

        Behavior on thickness { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }
        Behavior on color { ColorAnimation { duration: 140 } }
        Behavior on opacity { NumberAnimation { duration: 140 } }
    }

    MouseArea {
        id: handle
        anchors.fill: parent
        hoverEnabled: true
        preventStealing: true
        cursorShape: divider.stacked ? Qt.SizeVerCursor : Qt.SizeHorCursor
        // Whether this press moved the line. A click, or either half of a
        // double click, saves nothing, so a reset isn't overwritten by the
        // second release while the line is still easing to the middle.
        property bool dragged: false
        onPressed: dragged = false
        onPositionChanged: function(mouse) {
            if (!pressed)
                return
            dragged = true
            const point = mapToItem(divider.parent, mouse.x, mouse.y)
            divider.moved(divider.stacked ? point.y : point.x)
        }
        onReleased: {
            if (dragged)
                divider.released()
        }
        onDoubleClicked: divider.reset()
    }
}
