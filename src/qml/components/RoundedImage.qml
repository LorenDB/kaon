import QtQuick
import QtQuick.Shapes

// Image clipped to a rounded rectangle. The picture is the fill of a Shape, so a cover needs no offscreen layers of its
// own. A library full of cards used to allocate two render targets per card.
Item {
    id: root

    // Lets callers shift the picture inside the clip, which is how the parallax hero works.
    property real contentOffsetX: 0
    property real contentOffsetY: 0
    property real contentScale: 1
    property alias fillMode: img.fillMode
    property alias horizontalAlignment: img.horizontalAlignment
    property real radius: 10
    readonly property bool ready: img.status === Image.Ready
    // The software renderer can't fill a shape with a texture. It gets the plain picture, square corners and all.
    readonly property bool software: GraphicsInfo.api === GraphicsInfo.Software
    property alias source: img.source
    property alias sourceSize: img.sourceSize
    property alias verticalAlignment: img.verticalAlignment

    // How far into the Image's box its picture starts, for one axis
    function aligned(alignment, start, end, slack) {
        return alignment === start ? 0 : alignment === end ? slack : slack / 2;
    }

    // A fill texture is laid down one texel per device pixel, so filling straight from the Image needs the window's
    // device pixel ratio. Windows only say what it is from Qt 6.11. Before that the picture goes through a layer, whose
    // texture already matches its size.
    Item {
        id: holder

        // Zero until the item is in a window, and on Qt 6.10
        readonly property real pixelRatio: Window.window?.devicePixelRatio ?? 0

        anchors.fill: parent
        layer.enabled: !root.software && Window.window !== null && pixelRatio <= 0
        visible: root.software

        // Only a texture for the Shape. It still works out the painted size for every fill mode.
        Image {
            id: img

            asynchronous: true
            fillMode: Image.PreserveAspectCrop
            height: parent.height * root.contentScale
            mipmap: true
            width: parent.width * root.contentScale
            x: (parent.width - width) / 2 + root.contentOffsetX
            y: (parent.height - height) / 2 + root.contentOffsetY
        }
    }

    Shape {
        id: clip

        // The rounded box, less whatever the picture leaves empty (PreserveAspectFit, Pad)
        readonly property real boxBottom: Math.min(root.height, paintedY + img.paintedHeight)
        readonly property real boxLeft: Math.max(0, paintedX)
        readonly property real boxRight: Math.min(root.width, paintedX + img.paintedWidth)
        readonly property real boxTop: Math.max(0, paintedY)

        // Stretches the Image's texture over its painted area
        readonly property matrix4x4 imageTransform: PlanarTransform.fromAffineMatrix(img.paintedWidth * holder.pixelRatio
                                                                                     / img.implicitWidth, 0, 0,
                                                                                     img.paintedHeight * holder.pixelRatio
                                                                                     / img.implicitHeight, paintedX,
                                                                                     paintedY)

        // The painted picture, in this item's coordinates
        readonly property real paintedX: img.x + root.aligned(img.horizontalAlignment, Image.AlignLeft, Image.AlignRight,
                                                              img.width - img.paintedWidth)
        readonly property real paintedY: img.y + root.aligned(img.verticalAlignment, Image.AlignTop, Image.AlignBottom, img.height
                                                              - img.paintedHeight)

        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        visible: root.ready && !root.software && img.implicitWidth > 0 && img.implicitHeight > 0

        ShapePath {
            // Transparent rather than the default white wherever the texture fill isn't drawn
            fillColor: "transparent"
            fillItem: holder.layer.enabled ? holder : img
            // The layer already covers this item one to one
            fillTransform: holder.layer.enabled ? Qt.matrix4x4() : clip.imageTransform
            strokeColor: "transparent"

            PathRectangle {
                height: Math.max(0, clip.boxBottom - clip.boxTop)
                radius: root.radius
                width: Math.max(0, clip.boxRight - clip.boxLeft)
                x: clip.boxLeft
                y: clip.boxTop
            }
        }
    }
}
