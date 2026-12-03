import QtQuick

// Original generated brush lettering, without official game image assets.
Item {
    id: wordmark
    implicitWidth: 360; implicitHeight: 120
    Accessible.role: Accessible.StaticText
    Accessible.name: "inFAMOUS First Light"
    // Cached alpha-shaped shadow; the foreground Image keeps the lettering crisp.
    Canvas {
        id: shadow
        x: -24; y: -24
        width: wordmark.width + 48; height: wordmark.height + 48
        property url artwork: Qt.resolvedUrl("assets/first-light-brush-original.png")
        Component.onCompleted: loadImage(artwork)
        onImageLoaded: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            if (!isImageLoaded(artwork)) return
            var ctx = getContext("2d")
            ctx.reset()
            var w = Math.min(wordmark.width, wordmark.height * 3)
            var h = w / 3
            var left = 24 + (wordmark.width - w) / 2
            var top = 24 + (wordmark.height - h) / 2
            ctx.shadowColor = "#f5000000"
            ctx.shadowBlur = 14
            ctx.shadowOffsetX = 0
            ctx.shadowOffsetY = 3
            ctx.drawImage(artwork, left, top, w, h)
            ctx.shadowBlur = 5
            ctx.shadowOffsetY = 1
            ctx.drawImage(artwork, left, top, w, h)
        }
    }
    Image {
        anchors.fill: parent
        source: "assets/first-light-brush-original.png"
        fillMode: Image.PreserveAspectFit
        smooth: true
        mipmap: true
    }
}
