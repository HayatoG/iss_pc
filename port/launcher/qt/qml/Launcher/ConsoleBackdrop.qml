import QtQuick
import QtQuick.Window
import Launcher

Item {
    id: scene
    objectName: "consoleAmbientBackdrop"
    clip: true
    property bool artwork: true
    property bool motionPaused: false
    property bool browsingShortcut: false
    readonly property bool sharedMode: !artwork || browsingShortcut
    property url sharedArt: ""
    readonly property bool motionActive: !motionPaused && artwork && visible && !Backend.reducedMotion && Backend.playState === "idle"
        && (!scene.Window.window || (scene.Window.window.active && scene.Window.window.visibility !== Window.Minimized))
    property real phase: 0
    property int displayedIndex: Backend.gameIndex
    Rectangle { anchors.fill: parent; color: "#141518" }
    property url secondSonArt: ""
    property url firstLightArt: ""
    property url firstLightFallback: ""
    property bool secondSonAnimated: false
    property bool firstLightAnimated: false
    function rememberArtwork() {
        var source = Backend.artSource, animated = Backend.artAnimated
        var games = Backend.gameOptions
        if (games.length && games[0].iconSource) sharedArt = String(games[0].iconSource).replace(/icon0\.png(?:\?.*)?$/i, "pic1.png")
        if (Backend.gameIndex === 1) {
            firstLightFallback = source
            var folder = Backend.gameDir.replace(/\\/g, "/")
            firstLightArt = folder ? "file:///" + encodeURI(folder).replace(/#/g, "%23").replace(/\?/g, "%3F") + "/sce_sys/pic0.png" : source
            firstLightAnimated = false
        }
        else { secondSonArt = source; secondSonAnimated = animated }
    }
    Component.onCompleted: rememberArtwork()
    Connections { target: Backend; function onGameDirChanged() { scene.rememberArtwork() } }
    Repeater {
        model: 2
        Item {
            anchors.fill: parent
            readonly property bool chosen: !scene.sharedMode && Backend.gameIndex === index
            readonly property url art: index === 0 ? scene.secondSonArt : scene.firstLightArt
            readonly property bool animated: index === 0 ? scene.secondSonAnimated : scene.firstLightAnimated
            readonly property bool ready: animated ? moving.status === Image.Ready : still.status === Image.Ready
            onChosenChanged: if (chosen && ready) scene.displayedIndex = index
            opacity: !scene.sharedMode && scene.displayedIndex === index ? 1 : 0
            Behavior on opacity { enabled: !Backend.reducedMotion; OpacityAnimator { duration: 190; easing.type: Easing.OutCubic } }
            Image {
                id: still
                objectName: "homeArtwork_" + index
                onStatusChanged: {
                    if (status === Image.Ready && parent.chosen) scene.displayedIndex = index
                    if (status === Image.Error && index === 1 && String(scene.firstLightArt) !== String(scene.firstLightFallback)) scene.firstLightArt = scene.firstLightFallback
                }
                anchors.fill: parent; source: parent.animated ? "" : parent.art
                // Decode the original at its native resolution; never use a tile-sized preview.
                cache: true; asynchronous: true; smooth: true; mipmap: true
                fillMode: Image.PreserveAspectCrop
                horizontalAlignment: index === 1 ? Image.AlignHCenter : Image.AlignRight
            }
            AnimatedImage {
                id: moving
                onStatusChanged: if (status === Image.Ready && parent.chosen) scene.displayedIndex = index
                anchors.fill: parent; source: parent.animated ? parent.art : ""
                visible: parent.animated; playing: scene.motionActive && parent.chosen
                fillMode: Image.PreserveAspectCrop; smooth: true
            }
        }
    }
    Image {
        objectName: "sharedBirdArtwork"
        anchors.fill: parent; source: scene.sharedArt
        opacity: scene.sharedMode ? 1 : 0
        cache: true; asynchronous: true; smooth: true; mipmap: true
        fillMode: Image.PreserveAspectCrop
        Behavior on opacity { enabled: !Backend.reducedMotion; NumberAnimation { duration: 190; easing.type: Easing.OutCubic } }
    }
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0; color: "#7006090e" }
            GradientStop { position: 0.48; color: "#2806090e" }
            GradientStop { position: 1; color: "#0006090e" }
        }
    }
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0; color: "#6006090e" }
            GradientStop { position: 0.50; color: "#0006090e" }
            GradientStop { position: 1; color: "#b806090e" }
        }
    }
    // These soft light textures are painted once. Only their transforms and opacity animate.
    Repeater {
        model: 2
        Canvas {
            id: light
            objectName: "ambientLight_" + index
            visible: scene.artwork && !Backend.reducedMotion
            width: 512; height: 512
            transformOrigin: Item.TopLeft
            scale: Math.min(1200, scene.width * 0.85) / width
            readonly property bool neon: !scene.sharedMode && Backend.gameIndex === 1
            onNeonChanged: requestPaint()
            onWidthChanged: requestPaint()
            onPaint: {
                var ctx = getContext("2d"); ctx.reset()
                var c = index === 0 ? (neon ? Qt.rgba(1, 0.16, 0.55, 0.08) : Qt.rgba(1, 0.48, 0.15, 0.07))
                                    : Qt.rgba(0.80, 0.84, 0.90, 0.055)
                var glow = ctx.createRadialGradient(width / 2, height / 2, 0, width / 2, height / 2, width / 2)
                glow.addColorStop(0, c); glow.addColorStop(0.55, Qt.rgba(c.r, c.g, c.b, c.a * 0.35)); glow.addColorStop(1, "transparent")
                ctx.fillStyle = glow; ctx.fillRect(0, 0, width, height)
            }
            SequentialAnimation {
                running: scene.motionActive; loops: Animation.Infinite
                NumberAnimation { property: "x"; target: light; from: scene.width * (index === 0 ? 0.28 : -0.22); to: scene.width * (index === 0 ? 0.42 : -0.08); duration: 24000 + index * 5000; easing.type: Easing.InOutSine }
                NumberAnimation { property: "x"; target: light; from: scene.width * (index === 0 ? 0.42 : -0.08); to: scene.width * (index === 0 ? 0.28 : -0.22); duration: 24000 + index * 5000; easing.type: Easing.InOutSine }
            }
            SequentialAnimation {
                running: scene.motionActive; loops: Animation.Infinite
                NumberAnimation { property: "y"; target: light; from: scene.height * (index === 0 ? -0.15 : 0.25); to: scene.height * (index === 0 ? -0.03 : 0.12); duration: 29000 + index * 4000; easing.type: Easing.InOutSine }
                NumberAnimation { property: "y"; target: light; from: scene.height * (index === 0 ? -0.03 : 0.12); to: scene.height * (index === 0 ? -0.15 : 0.25); duration: 29000 + index * 4000; easing.type: Easing.InOutSine }
            }
        }
    }
    // Sparse, slow embers/light specks. No timers, per-frame painting or particle engine.
    Repeater {
        model: 18
        Item {
            id: speck
            objectName: "ambientSpeck_" + index
            visible: scene.artwork && !Backend.reducedMotion
            x: scene.width * (((index * 73 + 17) % 101) / 101)
            width: index % 3 === 0 ? 3 : 2; height: width
            opacity: 0
            Rectangle { anchors.centerIn: parent; width: parent.width * 3; height: width; radius: width / 2; color: !scene.sharedMode && Backend.gameIndex === 1 ? "#19ff79cb" : "#19ffce88" }
            Rectangle { anchors.fill: parent; radius: width / 2; color: index % 3 === 0 ? "#d6eeff" : Backend.gameIndex === 1 ? "#efa6d9" : "#f3c48d" }
            SequentialAnimation {
                running: scene.motionActive; loops: Animation.Infinite
                PauseAnimation { duration: index * 450 }
                NumberAnimation { property: "y"; target: speck; from: scene.height * (0.90 + (index % 5) * 0.08); to: -24; duration: 28000 + (index % 7) * 3100 }
            }
            SequentialAnimation {
                running: scene.motionActive; loops: Animation.Infinite
                NumberAnimation { property: "opacity"; target: speck; from: 0; to: 0.32; duration: 5000 + index * 160 }
                NumberAnimation { property: "opacity"; target: speck; from: 0.32; to: 0.10; duration: 9000 + index * 200 }
                NumberAnimation { property: "opacity"; target: speck; from: 0.10; to: 0; duration: 6000 + index * 180 }
            }
        }
    }
    Canvas {
        id: wave; x: -36; width: parent.width + 72; height: parent.height; opacity: scene.artwork ? 0.45 : 0.8
        onWidthChanged: requestPaint(); onHeightChanged: requestPaint()
        SequentialAnimation {
            running: scene.motionActive; loops: Animation.Infinite
            NumberAnimation { property: "x"; target: wave; from: -36; to: 0; duration: 14000; easing.type: Easing.InOutSine }
            NumberAnimation { property: "x"; target: wave; from: 0; to: -36; duration: 14000; easing.type: Easing.InOutSine }
        }
        onPaint: {
            var ctx = getContext("2d"); ctx.reset()
            for (var i = 0; i < 4; ++i) {
                ctx.beginPath()
                for (var x = -8; x <= width + 8; x += 8) {
                    var y = height * (0.72 + i * 0.035) + Math.sin(x / width * 5.2 + scene.phase + i * 0.24) * height * 0.09
                    if (x === -8) ctx.moveTo(x, y); else ctx.lineTo(x, y)
                }
                ctx.strokeStyle = scene.artwork ? Qt.rgba(0.85, 0.88, 0.92, 0.07 - i * 0.012) : Qt.rgba(0.38, 0.74, 1, 0.13 - i * 0.02); ctx.lineWidth = i === 0 ? 2 : 1; ctx.stroke()
            }
        }
    }
}

