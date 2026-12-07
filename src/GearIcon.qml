import QtQuick
import QtQuick.Shapes

// A cog outline, drawn rather than taken from a font, so it looks the same
// whatever fonts the system has.
Shape {
    id: gear

    property real size: 16
    property color color: theme.foreground
    property real lineWidth: 1.25
    readonly property real center: size / 2

    implicitWidth: size
    implicitHeight: size
    preferredRendererType: Shape.CurveRenderer

    function point(radius, degrees) {
        const angle = degrees * Math.PI / 180
        return Qt.point(center + radius * Math.cos(angle), center + radius * Math.sin(angle))
    }

    // Eight teeth: each climbs from the rim to its tip and back down.
    readonly property var outline: {
        const tip = size * 0.47
        const rim = size * 0.35
        const points = []
        for (let tooth = 0; tooth < 8; ++tooth) {
            const middle = tooth * 45
            points.push(point(rim, middle - 14), point(tip, middle - 8),
                        point(tip, middle + 8), point(rim, middle + 14))
        }
        points.push(points[0])
        return points
    }

    ShapePath {
        strokeColor: gear.color
        strokeWidth: gear.lineWidth
        fillColor: "transparent"
        joinStyle: ShapePath.RoundJoin
        PathPolyline { path: gear.outline }
    }

    ShapePath {
        strokeColor: gear.color
        strokeWidth: gear.lineWidth
        fillColor: "transparent"
        PathAngleArc {
            centerX: gear.center
            centerY: gear.center
            radiusX: gear.size * 0.15
            radiusY: gear.size * 0.15
            startAngle: 0
            sweepAngle: 360
        }
    }
}
