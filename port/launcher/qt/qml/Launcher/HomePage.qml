import QtQuick
import QtQuick.Controls.Basic
import Launcher

Item {
    id: page
    objectName: "streamlinedOptions"
    signal openFixes()
    signal openSaves()
    signal openTrophies()
    property bool animate: false
    readonly property color accent: "#c3cad3"
    readonly property color controlAccent: "#a9afb9"
    readonly property color labelColor: "#f1f3f5"
    readonly property bool firstLight: Backend.gameIndex === 1
    readonly property bool backdropMode: false
    readonly property int labelWidth: 150
    component RowLabel: Text {
        width: page.labelWidth; wrapMode: Text.WordWrap
        color: page.labelColor; font.family: Theme.fontText; font.pixelSize: 15; font.weight: Font.Medium
    }
    component Hint: Text {
        width: parent ? parent.width : 300; wrapMode: Text.WordWrap; color: "#b8bec7"
        font.family: Theme.fontText; font.pixelSize: 13; lineHeight: 1.35
    }
    component OptionSelect: Select {
        enabled: Backend.playState === "idle"
        background: Rectangle {
            radius: 6; color: parent.hovered || parent.activeFocus ? "#363a41" : "#25282e"
            border.color: parent.activeFocus ? "#e7edf5" : "#59606b"; border.width: parent.activeFocus ? 2 : 1
        }
    }
    component GlassCard: Rectangle {
        default property alias content: inner.data
        property string heading: ""
        property int pad: 20
        width: parent ? parent.width : 300
        height: inner.implicitHeight + 2 * pad + 32
        radius: 10; color: "#f017191d"; border.color: "#484c54"
        Text { x: parent.pad; y: parent.pad - 2; text: parent.heading; color: "#e9edf2"; font.family: Theme.fontText; font.pixelSize: 14; font.weight: Font.DemiBold; font.capitalization: Font.AllUppercase; font.letterSpacing: 1.2 }
        Rectangle { x: parent.pad; y: parent.pad + 24; width: parent.width - 2 * parent.pad; height: 1; color: "#363a41" }
        Column { id: inner; x: parent.pad; y: parent.pad + 32; width: parent.width - 2 * parent.pad; spacing: 12 }
    }
    Rectangle { anchors.fill: parent; color: "#111214" }
    // Read a static image directly; no GIFs, particles, timers or ambient motion in Options.
    Image {
        objectName: "optionsStaticArtwork"
        anchors.fill: parent; source: Backend.gameDir ? "file:///" + encodeURI(Backend.gameDir.replace(/\\/g, "/")) + "/sce_sys/" + (page.firstLight ? "pic1.png" : "pic0.png") : ""
        fillMode: Image.PreserveAspectCrop; horizontalAlignment: Image.AlignRight
        cache: true; asynchronous: true; smooth: true; mipmap: true
    }
    Rectangle { anchors.fill: parent
        gradient: Gradient { orientation: Gradient.Horizontal
            GradientStop { position: 0; color: "#e6111214" }
            GradientStop { position: 0.58; color: "#b0111214" }
            GradientStop { position: 1; color: "#40111214" }
        }
    }
    Flickable {
        id: stateFlick
        objectName: "optionsScroll"
        anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.left: parent.left
        width: Math.min(680, page.width - 64)
        anchors.leftMargin: 32
        contentWidth: width; contentHeight: stateCol.implicitHeight + 52
        // Opens at the top (and again after switching games), whatever loaded below meanwhile.
        Connections { target: Backend; function onGameDirChanged() { stateFlick.contentY = 0 } }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {
            id: stateBar
            contentItem: Rectangle { implicitWidth: 6; radius: 3; color: stateBar.pressed ? Theme.ghostLineHover : Theme.ghostLine
                                     opacity: stateBar.active || stateBar.hovered ? 1 : 0
                                     Behavior on opacity { NumberAnimation { duration: 250 } } }
            background: Item { }
        }
        Column {
            id: stateCol
            y: 28; width: stateFlick.width - 18; spacing: 18

            Rectangle {   // the data folder has no saves but another place does (typically after an update)
                visible: Saves.homeHint !== ""
                width: parent.width; height: hintCol.implicitHeight + 24
                radius: 10; color: Qt.rgba(0.05, 0.06, 0.07, 0.86); border.width: 1; border.color: Qt.rgba(Theme.ok.r, Theme.ok.g, Theme.ok.b, 0.6)
                Column {
                    id: hintCol
                    x: 16; y: 12; width: parent.width - 32; spacing: 6
                    Text { width: parent.width; wrapMode: Text.WrapAnywhere; text: Saves.homeHint; color: Theme.text
                           font.family: Theme.fontText; font.pixelSize: 14; lineHeight: 1.3; lineHeightMode: Text.ProportionalHeight }
                    Text { text: Theme.tr("saves_home_open") + " →"; color: Theme.ok; font.family: Theme.fontText; font.pixelSize: 14; font.weight: Font.Bold
                           MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: page.openSaves() } }
                }
            }

            GlassCard {
                heading: Backend.lang === "pt_BR" ? "Estado do jogo" : "Game status"

                Flow {   // state title, the state pills and Verify on one line (wraps when narrow)
                    width: parent.width; spacing: 6
                    Rectangle {   // "All set" in green (or "Needs attention" in yellow) as a tinted pill
                        readonly property color tone: Backend.ready ? Theme.ok : Theme.warn
                        height: 26; radius: 13; width: statusText.implicitWidth + 20
                        color: Qt.rgba(tone.r, tone.g, tone.b, 0.16); border.width: 1; border.color: Qt.rgba(tone.r, tone.g, tone.b, 0.55)
                        Text { id: statusText; anchors.centerIn: parent; text: Backend.statusTitle; color: parent.tone
                               font.family: Theme.fontText; font.pixelSize: 13; font.weight: Font.ExtraBold
                               font.capitalization: Font.AllUppercase; font.letterSpacing: 1.2 }
                    }
                    Repeater { model: Backend.chips; Chip { compact: true; text: modelData.level === "ok" && /CUSA\d/.test(modelData.text) ? (Backend.lang === "pt_BR" ? "Pasta do jogo OK" : "Game folder OK") : modelData.text; level: modelData.level } }
                    Rectangle {   // verify game files: every art file's size and SHA-256 against the reference list
                        id: verifyButton
                        objectName: "gameOptionsVerify"
                        activeFocusOnTab: true
                        function activate() { Backend.verifyRunning ? Backend.stopVerify() : Backend.verifyGame() }
                        Keys.onReturnPressed: activate()
                        Keys.onSpacePressed: activate()
                        FocusHalo { active: verifyButton.activeFocus }
                        visible: Backend.gameDir !== ""
                        height: 26; radius: 13; width: verifyText.implicitWidth + 22
                        // yellow, like the other action buttons, so it reads as clickable (2026-11-23)
                        color: verifyMouse.containsMouse || activeFocus ? Qt.lighter(Theme.warn, 1.12) : Theme.warn
                        border.width: 1; border.color: Qt.lighter(Theme.warn, 1.25)
                        Rectangle {   // sheen
                            anchors.fill: parent; anchors.margins: 1; radius: parent.radius - 1
                            gradient: Gradient {
                                GradientStop { position: 0; color: Qt.rgba(1, 1, 1, 0.28) }
                                GradientStop { position: 0.6; color: Qt.rgba(1, 1, 1, 0) }
                            }
                        }
                        Text { id: verifyText; anchors.centerIn: parent; color: "#1a1400"; font.bold: true
                               text: Backend.verifyRunning ? Theme.tr("verify_stop") + "  " + Math.floor(Math.max(0, Backend.verifyProgress) * 100) + "%"
                                                           : Theme.tr("verify_button")
                               font.family: Theme.fontText; font.pixelSize: 13; font.weight: Font.DemiBold }
                        MouseArea { id: verifyMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onClicked: { verifyButton.forceActiveFocus(Qt.MouseFocusReason); verifyButton.activate() } }
                        Accessible.role: Accessible.Button
                        Accessible.name: verifyText.text
                        Accessible.onPressAction: activate()
                    }
                }
                Column {   // verify progress and result
                    width: parent.width; spacing: 6
                    visible: Backend.gameDir !== "" && (Backend.verifyRunning || Backend.verifyText !== "")
                    Rectangle {
                        visible: Backend.verifyRunning
                        width: parent.width; height: 4; radius: 2; color: Theme.cardLine
                        Rectangle { width: parent.width * Math.max(0, Backend.verifyProgress); height: parent.height; radius: 2; color: page.accent }
                    }
                    Hint { visible: Backend.verifyText !== ""; text: Backend.verifyText
                           color: Backend.verifyLevel === "ok" ? Theme.ok : Backend.verifyLevel === "bad" ? Theme.bad
                                : Backend.verifyLevel === "warn" ? Theme.warn : Theme.textDim }
                }
            }

            GlassCard {   // quick settings for the next start: slim glass card (2026-11-22), the rows close together
                objectName: "gameOptionsQuickSettings"
                heading: Backend.lang === "pt_BR" ? "Tela e desempenho" : "Display & performance"
                pad: 20
                Column {
                    id: quick
                    width: parent.width; spacing: 14
                    // Reuse the existing per-game resolution model and write path.
                    // Only these two delegates are loaded; browsing never commits a choice.
                    Repeater {
                        model: Graphics.rows
                        Loader {
                            id: resolutionLoader
                            property var d: model.d
                            active: d.id === "n:output" || d.id === "n:internal"
                            visible: active
                            width: quick.width
                            sourceComponent: Column {
                                width: resolutionLoader.width; spacing: 6
                                Row {
                                    width: parent.width; spacing: 12
                                    RowLabel {
                                        id: resolutionLabel
                                        text: resolutionLoader.d.label
                                        anchors.verticalCenter: parent.verticalCenter
                                    }
                                    OptionSelect {
                                        objectName: resolutionLoader.d.id === "n:output" ? "gameOptionsOutput" : "gameOptionsInternal"
                                        accent: page.controlAccent
                                        width: Math.max(100, quick.width - page.labelWidth - 12)
                                        height: Math.max(40, resolutionLabel.implicitHeight)
                                        enabled: Backend.playState === "idle" && !resolutionLoader.d.disabled
                                        model: resolutionLoader.d.options || []
                                        currentIndex: resolutionLoader.d.index || 0
                                        onActivated: (i) => Graphics.setValue(resolutionLoader.d.id, resolutionLoader.d.options[i].value)
                                        Accessible.name: resolutionLoader.d.label
                                        ToolTip.visible: hovered
                                        ToolTip.delay: 600
                                        ToolTip.text: resolutionLoader.d.what || ""
                                    }
                                }
                                Hint {
                                    visible: resolutionLoader.d.id === "n:internal" && text !== ""
                                    text: resolutionLoader.d.note || resolutionLoader.d.info || ""
                                    color: resolutionLoader.d.note ? Theme.warn : Theme.textSoft
                                }
                            }
                        }
                    }
                    Row {
                        spacing: 12
                        RowLabel { text: Theme.tr("home_fps_limit"); anchors.verticalCenter: parent.verticalCenter }
                        OptionSelect {
                            accent: page.controlAccent; width: Math.max(100, quick.width - page.labelWidth - 12); height: 40
                            enabled: Backend.playState === "idle"
                            model: Backend.fpsLimitOptions
                            objectName: "gameOptionsFpsCap"
                            currentIndex: Backend.fpsLimitIndex
                            onActivated: (i) => Backend.setFpsLimit(Backend.fpsLimitOptions[i].value)
                            Accessible.name: Theme.tr("home_fps_limit")
                            ToolTip.visible: hovered; ToolTip.delay: 600; ToolTip.text: Theme.tr("home_fps_limit_hint")
                        }
                    }
                Column {   // upscaler: Off / FSR 1 / FSR 3.1 / DLSS, and the quality of the temporal ones (next start)
                    width: parent.width; spacing: 14
                    Row {
                        spacing: 12
                        RowLabel { text: Theme.tr("upscaler_label"); anchors.verticalCenter: parent.verticalCenter }
                        OptionSelect {
                            accent: page.controlAccent; width: Math.max(100, quick.width - page.labelWidth - 12); height: 40
                            model: Backend.upscalerOptions
                            currentIndex: Backend.upscalerIndex
                            onActivated: (i) => {
                                var value = Backend.upscalerOptions[i].value
                                Backend.setUpscaler(value)
                                if (value === "3") Graphics.autoDlss()   // DLSS: fetch its files at once
                            }
                        }
                    }
                    Column {   // the automatic DLSS download: progress, then ready or what is missing
                        visible: Backend.upscalerIndex === 3 && (Graphics.dlssBusy || Graphics.dlssMessage !== "")
                        width: parent.width; spacing: 6
                        Rectangle {
                            visible: Graphics.dlssBusy
                            width: parent.width; height: 4; radius: 2; color: Theme.cardLine
                            Rectangle { width: parent.width * Math.max(0, Graphics.dlssProgress); height: parent.height; radius: 2; color: Theme.ok }
                        }
                        Text { visible: Graphics.dlssBusy && Graphics.dlssProgress > 0; text: Graphics.dlssProgressText; color: Theme.textDim
                               font.family: Theme.fontText; font.pixelSize: 13 }
                        Hint { text: Graphics.dlssMessage
                               color: Graphics.dlssMessageTone === "good" ? Theme.ok : Graphics.dlssMessageTone === "bad" ? Theme.warn : Theme.textSoft }
                    }
                    Row {
                        visible: Backend.upscalerHasQuality
                        spacing: 12
                        RowLabel { text: Theme.tr("upscaler_quality_label"); anchors.verticalCenter: parent.verticalCenter }
                        OptionSelect {
                            accent: page.controlAccent; width: Math.max(100, quick.width - page.labelWidth - 12); height: 40
                            model: Backend.upscalerQualityOptions
                            currentIndex: Backend.upscalerQualityIndex
                            onActivated: (i) => Backend.setUpscalerQuality(Backend.upscalerQualityOptions[i].value)
                        }
                    }
                    Hint { text: Theme.tr("upscaler_hint"); color: Theme.textSoft }
                }
                }
            }



            GlassCard {
                heading: Backend.lang === "pt_BR" ? "Idioma do jogo" : "Game language"
                pad: 20
                Column {
                    id: langCol
                    width: parent.width; spacing: 6
                    Row {
                        spacing: 12
                        RowLabel { text: Theme.tr("game_language_label"); anchors.verticalCenter: parent.verticalCenter }
                        OptionSelect {
                            accent: page.controlAccent; width: langCol.width - page.labelWidth - 12; height: 40
                            objectName: "gameOptionsLanguage"
                            model: Backend.gameLanguageOptions
                            currentIndex: Backend.gameLanguageIndex
                            onActivated: (i) => Backend.setGameLanguage(Backend.gameLanguageOptions[i].value)
                        }
                    }
                    Text { visible: Backend.gameLanguageNow !== ""; width: parent.width; text: Backend.gameLanguageNow; color: page.labelColor
                           font.family: Theme.fontText; font.pixelSize: 13; font.weight: Font.Bold }
                    Text { width: parent.width; text: Theme.tr("game_language_hint"); wrapMode: Text.WordWrap; color: Theme.textSoft
                           font.family: Theme.fontText; font.pixelSize: 13; lineHeight: 1.2; lineHeightMode: Text.ProportionalHeight }
                }
            }

            Item {
                visible: Backend.showFirstRun || Backend.notice !== ""
                width: parent.width; height: warnText.implicitHeight + 24
                Rectangle { anchors.fill: parent; radius: 10
                            color: page.backdropMode ? Qt.rgba(0.22, 0.09, 0.03, 0.74) : Qt.rgba(Theme.card.r, Theme.card.g, Theme.card.b, 0.86) }
                Rectangle { x: 10; y: 12; width: 3; height: parent.height - 24; radius: 1.5; color: Theme.warn }
                Text { id: warnText; x: 26; y: 12; width: parent.width - 40; wrapMode: Text.WordWrap
                       text: Backend.notice !== "" ? Backend.notice : Theme.tr("first_run_warning")
                       color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 14; lineHeight: 1.4
                       lineHeightMode: Text.ProportionalHeight }
            }
        }
    }

    // ---- game log, only while the game runs or after it failed --------------------------------
    Rectangle {
        visible: Backend.playState !== "idle" || (Backend.logText !== "" && Backend.logShown)
        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
        height: 140; color: "#0a0b0e"; border.width: 1; border.color: Theme.cardLine
        Flickable {
            id: flick
            anchors.fill: parent; anchors.margins: 10; clip: true
            contentHeight: logText.implicitHeight
            onContentHeightChanged: contentY = Math.max(0, contentHeight - height)
            Text { id: logText; width: flick.width; text: Backend.logText; color: Theme.textDim
                   font.family: "monospace"; font.pixelSize: 11; wrapMode: Text.WrapAnywhere }
        }
    }
}
