import QtQuick
import QtQuick.Shapes

// Two overlapping sheets, or a check mark once something has been copied.
// Drawn rather than taken from a font, so it looks the same whatever fonts
// the system has.
Shape {
    id: icon

    property real size: 14
    property color color: theme.foreground
    property real lineWidth: 1.25
    property bool done: false

    implicitWidth: size
    implicitHeight: size
    preferredRendererType: Shape.CurveRenderer

    // The sheet behind shows only where the front one does not cover it.
    ShapePath {
        strokeColor: icon.done ? "transparent" : icon.color
        strokeWidth: icon.lineWidth
        fillColor: "transparent"
        joinStyle: ShapePath.RoundJoin
        capStyle: ShapePath.RoundCap
        PathPolyline {
            path: [Qt.point(icon.size * 0.62, icon.size * 0.28),
                   Qt.point(icon.size * 0.62, icon.size * 0.06),
                   Qt.point(icon.size * 0.06, icon.size * 0.06),
                   Qt.point(icon.size * 0.06, icon.size * 0.62),
                   Qt.point(icon.size * 0.28, icon.size * 0.62)]
        }
    }

    ShapePath {
        strokeColor: icon.done ? "transparent" : icon.color
        strokeWidth: icon.lineWidth
        fillColor: "transparent"
        joinStyle: ShapePath.RoundJoin
        PathPolyline {
            path: [Qt.point(icon.size * 0.34, icon.size * 0.34),
                   Qt.point(icon.size * 0.94, icon.size * 0.34),
                   Qt.point(icon.size * 0.94, icon.size * 0.94),
                   Qt.point(icon.size * 0.34, icon.size * 0.94),
                   Qt.point(icon.size * 0.34, icon.size * 0.34)]
        }
    }

    ShapePath {
        strokeColor: icon.done ? icon.color : "transparent"
        strokeWidth: icon.lineWidth * 1.2
        fillColor: "transparent"
        joinStyle: ShapePath.RoundJoin
        capStyle: ShapePath.RoundCap
        PathPolyline {
            path: [Qt.point(icon.size * 0.12, icon.size * 0.54),
                   Qt.point(icon.size * 0.4, icon.size * 0.8),
                   Qt.point(icon.size * 0.9, icon.size * 0.2)]
        }
    }
}
