import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import Launcher

FocusScope {
    id: page
    objectName: "consoleHome"
    property bool animate: true
    property bool optionsOpen: false
    property bool benchmarkOpen: false
    readonly property bool controllerDrawerOpen: optionsOpen || benchmarkOpen
    readonly property var controllerOptionsRoot: benchmarkOpen ? benchmarkMenu.contentItem : options.contentItem
    signal openFixes()
    signal openSaves()
    signal openTrophies()
    signal openControls()
    signal navigationRequested()
    signal openTab(string key)
    property int selectedHomeIndex: Backend.gameIndex
    readonly property bool gameSelected: selectedHomeIndex < 2
    readonly property string folderIcon: "M3 7V5.5a2 2 0 0 1 2-2h4l2.5 2.8H19a2 2 0 0 1 2 2V19a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z M3 8.5h18"
    readonly property string folderArrow: "M10.9 12.2h2.2v2.9h2L12 18.1 8.9 15.1h2z"
    readonly property string controllerIcon: "M7 6.5h10c2.1 0 3.2 1.4 3.6 3.3l1.1 7a2.2 2.2 0 0 1-3.7 1.9l-2.5-2.2h-7L6 18.7a2.2 2.2 0 0 1-3.7-1.9l1.1-7C3.8 7.9 4.9 6.5 7 6.5z M7 10v4 M5 12h4 M10.5 9h3 M16 10.5h.01 M18 12.5h.01"
    readonly property string controllerSticks: "M9.2 11a2.2 2.2 0 1 0-4.4 0a2.2 2.2 0 1 0 4.4 0 M14.5 16a1.9 1.9 0 1 0-3.8 0a1.9 1.9 0 1 0 3.8 0"
    readonly property var shortcuts: {
        var language = Backend.lang
        var list = [
            {key:"saves", title:"nav_saves", icon:folderIcon, accent:folderArrow},
            {key:"controls", title:"nav_controls", icon:Theme.icons.controls},
            {key:"trophies", title:"nav_trophies", icon:Theme.icons.trophies},
            {key:"mods", title:"nav_mods", icon:Theme.icons.mods},
            {key:"graphics", title:"nav_graphics", icon:Theme.icons.graphics},
            {key:"updates", title:"nav_updates", icon:Theme.icons.updates},
            {key:"support", title:"nav_support", icon:Theme.icons.support}
        ]
        if (Backend.showAdvanced) list = list.concat([{key:"advanced",title:"nav_advanced",icon:Theme.icons.advanced},{key:"fixes",title:"nav_fixes",icon:Theme.icons.fixes}])
        return list
    }
    readonly property real utilityTitleSpace: gameSelected ? 0 : Math.min(440, page.width * 0.38)
    readonly property int homeTileCount: 2 + shortcuts.length
    readonly property string selectedTitle: gameSelected ? gameTitle : Theme.tr((shortcuts[selectedHomeIndex - 2] || {}).title || "nav_play")
    onHomeTileCountChanged: if (selectedHomeIndex >= homeTileCount) selectHome(homeTileCount - 1)
    function ensureHomeVisible() {
        var item = controllerItems()[selectedHomeIndex]
        if (!item) return
        var left = item.mapToItem(gameStrip.contentItem, 0, 0).x - 8
        var right = left + page.tileSize + 16 + page.utilityTitleSpace
        var position = gameStrip.contentX
        if (left < position) position = left
        else if (right > position + gameStrip.width) position = right - gameStrip.width
        gameStrip.contentX = Math.max(0, Math.min(position, gameStrip.contentWidth - gameStrip.width))
    }
    Timer { id: settleStrip; interval: 125; onTriggered: page.ensureHomeVisible() }
    function selectHome(index) {
        if (Backend.playState !== "idle" || index < 0 || index >= homeTileCount) return
        homeViewport.contentY = 0
        selectedHomeIndex = index
        if (index < 2 && Backend.gameIndex !== index) Backend.setGame(page.gameOptions[index].value)
        var item = controllerItems()[index]
        if (item) item.forceActiveFocus()
        Qt.callLater(ensureHomeVisible); settleStrip.restart()
    }
    function activateHome() { if (gameSelected) activateGame(); else openTab(shortcuts[selectedHomeIndex - 2].key) }
    readonly property real margin: width < 1150 ? 40 : 64
    readonly property var gameOptions: { var folder = Backend.gameDir; var language = Backend.lang; var earned = Backend.trophiesEarned; return Backend.gameOptions }
    readonly property string gameTitle: gameOptions[Backend.gameIndex].label
    readonly property string startLabel: Backend.lang === "pt_BR" ? "Iniciar" : "Start"
    readonly property string optionsLabel: Backend.lang === "pt_BR" ? "Opções" : "Options"
    readonly property real tileSize: height < 550 ? 120 : height < 650 ? 168 : 242
    readonly property color labelColor: "#ffffff"
    readonly property color controlAccent: "#a9afb9"
    function selectGame(index) {
        selectHome(index)
    }
    function controllerItems() {
        var list = [gameRepeater.itemAt(0), gameRepeater.itemAt(1)]
        for (var i = 0; i < shortcutRepeater.count; ++i) list.push(shortcutRepeater.itemAt(i))
        return list.concat([optionsButton, benchmarkButton, folderButton, coffeeButton, trophySummary])
    }
    function focusControllerItem(index) {
        var items = controllerItems()
        if (index < homeTileCount) selectHome(index)
        else if (items[index]) {
            items[index].forceActiveFocus()
            var top = items[index].mapToItem(homeViewport.contentItem, 0, 0).y
            homeViewport.contentY = Math.max(0, Math.min(top, Math.max(homeViewport.contentY, top + items[index].height - homeViewport.height)))
        }
    }
    // The benchmark buttons exist only for Second Son with the runner installed: the controller skips hidden items.
    function nextVisibleItem(items, from, step, lo, hi) {
        for (var i = from + step; i >= lo && i <= hi; i += step) if (items[i] && items[i].visible) return i
        return from
    }
    function controllerAction(action) {
        var items = controllerItems(), index = selectedHomeIndex
        for (var i = 0; i < items.length; ++i) if (items[i] && items[i].activeFocus) { index = i; break }
        if (action === "options") { if (gameSelected) optionsOpen = true; return }
        if (action === "back") { navigationRequested(); return }
        if (action === "up") { if (index < homeTileCount) navigationRequested(); else focusControllerItem(selectedHomeIndex); return }
        if (action === "down") { if (gameSelected && index < homeTileCount) focusControllerItem(homeTileCount); return }
        if (action === "left" || action === "right") {
            var lo = index < homeTileCount ? 0 : homeTileCount, hi = index < homeTileCount ? homeTileCount - 1 : homeTileCount + 4
            focusControllerItem(index < homeTileCount ? Math.max(lo, Math.min(hi, index + (action === "left" ? -1 : 1)))
                                                      : nextVisibleItem(items, index, action === "left" ? -1 : 1, lo, hi)); return
        }
        if (action === "confirm") {
            if (index < homeTileCount) activateHome()
            else if (index === homeTileCount) optionsOpen = true
            else if (index === homeTileCount + 1) openBenchmarkMenu()
            else if (index === homeTileCount + 2) folderDialog.open()
            else if (index === homeTileCount + 3) Backend.openUrl("coffee")
            else openTrophies()
        }
    }
    function activateGame() { if (Backend.canPlay) Backend.play(); else optionsOpen = true }
    function openBenchmarkMenu() {
        if (!Backend.benchAvailable && !Backend.benchRunning) return
        optionsOpen = false
        benchmarkOpen = true
    }
    function showBenchmarkResults() {
        benchmarkOpen = false
        benchResults.open()
    }
    // Benchmark (scripts/benchmark): the same readiness as Play; never while another launch owns the state.
    function toggleBenchMode() { if (!Backend.benchRunning) Backend.setBenchMode(Backend.benchMode === "walk" ? "flight" : "walk") }
    function toggleBenchFps() {
        if (Backend.benchRunning) return
        var order = ["uncapped", "60", "120"]
        Backend.setBenchFps(order[(order.indexOf(Backend.benchFps) + 1) % order.length])
    }
    function toggleBenchmark() { if (Backend.benchRunning) Backend.stopBenchmark(); else if (Backend.benchAvailable && Backend.canPlay) Backend.runBenchmark() }
    onVisibleChanged: if (visible) Qt.callLater(function() { page.focusControllerItem(page.selectedHomeIndex) })
    Component.onCompleted: forceActiveFocus()
    Connections {
        target: Backend
        function onGameDirChanged() {
            var tile = gameRepeater.itemAt(Backend.gameIndex)
            if (tile && page.visible && !page.controllerDrawerOpen && page.gameSelected) { page.selectedHomeIndex = Backend.gameIndex; tile.forceActiveFocus() }
        }
    }
    Keys.onLeftPressed: controllerAction("left")
    Keys.onRightPressed: controllerAction("right")
    Keys.onUpPressed: controllerAction("up")
    Keys.onDownPressed: controllerAction("down")
    Keys.onReturnPressed: activateHome()
    Keys.onMenuPressed: if (gameSelected) optionsOpen = true
    Keys.onEscapePressed: { if (benchmarkOpen) benchmarkOpen = false; else if (optionsOpen) optionsOpen = false; else navigationRequested() }

    Flickable {
        id: homeViewport
        anchors.fill: parent; clip: true
        contentWidth: width
        contentHeight: Math.max(height, homeActions.y + homeActions.height + 24)
        boundsBehavior: Flickable.StopAtBounds
    Flickable {
        id: gameStrip
        x: page.margin; y: 44; width: page.width - 2 * page.margin
        height: page.tileSize + 64
        contentWidth: tiles.width + 12 + page.utilityTitleSpace; contentHeight: height
        clip: true; boundsBehavior: Flickable.StopAtBounds
        Row {
            id: tiles; x: 6; y: 6; spacing: 20
            Repeater {
                id: gameRepeater; model: 2
                ConsoleTile {
                    objectName: "homeGameTile_" + index
                    readonly property var optionData: page.gameOptions[index] || ({})
                    game: true; selected: page.selectedHomeIndex === index
                    width: selected ? page.tileSize : page.tileSize * 0.72
                    title: optionData.label || ""
                    artwork: optionData.iconSource || ""
                    actionLabel: page.startLabel
                    onSelectedByUser: page.selectGame(index)
                    onActivated: page.activateGame()
                }
            }
            Repeater {
                id: shortcutRepeater
                model: page.shortcuts
                ConsoleTile {
                    objectName: "homeTabTile_" + modelData.key
                    selected: page.selectedHomeIndex === index + 2
                    width: selected ? page.tileSize : page.tileSize * 0.58
                    title: Theme.tr(modelData.title); iconPath: modelData.icon
                    iconAccentPath: modelData.accent || ""
                    labelOnHover: true
                    actionLabel: ""
                    onSelectedByUser: page.selectHome(index + 2)
                    onActivated: page.activateHome()
                }
            }
        }
    }

    Text {
        id: utilityTitle
        objectName: "homeUtilitySideTitle"
        readonly property var selectedTile: { var count = shortcutRepeater.count; return shortcutRepeater.itemAt(page.selectedHomeIndex - 2) }
        visible: !page.gameSelected
        x: selectedTile ? gameStrip.x + 6 + selectedTile.x + selectedTile.width + 32 - gameStrip.contentX : page.margin
        y: gameStrip.y + 6 + page.tileSize - height
        width: Math.max(100, page.width - page.margin - x)
        text: visible ? page.selectedTitle : ""
        color: "white"; font.family: Theme.fontText; font.pixelSize: page.height < 550 ? 30 : 42; font.weight: Font.Light
        wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
        style: Text.Outline; styleColor: "#99000000"
    }

    Item {
            id: gameTitleArea
            objectName: "gameTitleArea"
            readonly property bool side: page.width >= 1150
            readonly property var selectedTile: gameRepeater.itemAt(Backend.gameIndex)
            visible: page.gameSelected
            x: side ? gameStrip.x + 6 + (Backend.gameIndex === 1 && gameRepeater.itemAt(0) ? gameRepeater.itemAt(0).width + 20 : 0) + page.tileSize + 38 - gameStrip.contentX : page.margin + 6
            y: side ? gameStrip.y + 6 + page.tileSize + 42 - 100 : gameStrip.y + gameStrip.height + 8
            width: Math.min(360, page.width - x - page.margin); height: Backend.gameIndex === 1 ? width / 3 : 100
            readonly property bool neon: Backend.gameIndex === 1
            Text { visible: page.gameSelected && Backend.gameIndex !== 1; y: 23; text: "inFAMOUS"; color: "#f7f7f7"; font.family: Backend.fontDisplay; font.pixelSize: 20; font.weight: Font.Bold; style: Text.Outline; styleColor: "#80000000" }
            Text {
                visible: !page.gameSelected || Backend.gameIndex !== 1
                y: 40; text: page.gameSelected ? (parent.neon ? "FIRST LIGHT" : "SECOND SON") : page.selectedTitle
                font.family: page.gameSelected && !parent.neon ? Backend.fontDisplay : Theme.fontText
                font.pixelSize: page.gameSelected ? 48 : 43; font.weight: page.gameSelected ? Font.Bold : Font.Light
                font.italic: page.gameSelected && parent.neon; font.letterSpacing: page.gameSelected ? 1.2 : 0
                color: page.gameSelected ? (parent.neon ? "#fff1fb" : "#ffce35") : "white"
                style: Text.Outline; styleColor: parent.neon ? "#b9387e" : "#a5000000"
            }
            FirstLightWordmark { visible: page.gameSelected && Backend.gameIndex === 1; objectName: "firstLightTitleLogo"; width: parent.width; height: parent.height }
            Rectangle { visible: page.gameSelected && Backend.gameIndex !== 1; x: 0; y: 90; width: parent.neon ? 265 : 258; height: 2; color: parent.neon ? "#f857b1" : "#ffce35"; opacity: 0.85 }
        }

    Column {
        id: details
        readonly property real naturalY: page.height - 24 - 96 - 20 - homeActions.height - 24 - height
        readonly property real minimumY: gameTitleArea.side ? gameStrip.y + gameStrip.height + 16 : gameTitleArea.y + gameTitleArea.height + 12
        readonly property bool bottomFits: naturalY >= minimumY
        x: page.margin + 6; y: page.gameSelected ? (bottomFits ? naturalY : minimumY) : gameStrip.y + gameStrip.height + 22
        width: Math.min(860, page.width - 2 * page.margin); spacing: 12
        Text { visible: false; width: parent.width; text: page.selectedTitle; color: "white"; font.family: Theme.fontText; font.pixelSize: 43 }
        Rectangle {
            visible: page.gameSelected
            width: Math.min(650, parent.width); height: 60; radius: 5
            color: "transparent"; border.color: "transparent"
            
            Text { x: 0; y: 9; width: parent.width - 30; objectName: "requiredGameVersion"; text: Backend.heroKicker.replace(/^Seattle\s*·\s*/i, "") + (Backend.lang === "pt_BR" ? " · Obrigatório" : " · Required"); color: "#ffffff"; font.family: Theme.fontText; font.weight: Font.DemiBold; font.pixelSize: 19; style: Text.Outline; styleColor: "#e6000000"; elide: Text.ElideRight }
            Row {
                x: 0; y: 36; spacing: 9
                Rectangle { width: 8; height: 8; radius: 4; color: Backend.ready ? Theme.ok : Theme.warn; anchors.verticalCenter: parent.verticalCenter }
                Text { text: Backend.statusTitle + "  ·  " + Backend.playSubtitle; color: "#f0f2f5"; font.family: Theme.fontText; font.pixelSize: 18; style: Text.Outline; styleColor: "#e6000000"; width: Math.min(600, details.width - 65); elide: Text.ElideRight }
            }
        }
        Text { visible: false; text: Backend.lang === "pt_BR" ? "Pressione A / × ou Enter para abrir." : "Press A / × or Enter to open."; color: "#e1e3e7"; font.family: Theme.fontText; font.pixelSize: 16 }
        Text { visible: Backend.notice !== ""; text: Backend.notice; width: parent.width; wrapMode: Text.WordWrap; color: Theme.warn; font.family: Theme.fontText; font.pixelSize: 13 }
        Rectangle {
            visible: Backend.jobsProgressValue >= 0
            width: parent.width; height: 4; color: "#25ffffff"
            Rectangle { height: parent.height; width: parent.width * Math.max(0, Backend.jobsProgressValue); color: "white" }
        }
    }

    Flow {
        id: homeActions
        objectName: "homeActionButtons"
        x: lower.x
        width: Math.max(320, page.width - lower.x - page.margin - (trophySummary.visible && trophySummary.beside ? trophySummary.width + 24 : 0))
        y: lower.visible ? lower.y - height - 20 : details.y + details.height + 16
        visible: page.gameSelected
        spacing: 16
            ConsoleButton { id: optionsButton; objectName: "homeOptionsButton"; height: 48; surfaceColor: "#d9000000"; surfaceHoverColor: "#e51b1b1b"; text: page.optionsLabel; iconPath: Theme.icons.advanced; onClicked: page.optionsOpen = true }
            ConsoleButton {
                id: benchmarkButton; objectName: "homeBenchmarkPcButton"; height: 48
                surfaceColor: "#d9000000"; surfaceHoverColor: "#e51b1b1b"
                visible: Backend.benchAvailable || Backend.benchRunning
                text: Theme.tr("bench_pc"); iconPath: Theme.icons.graphics
                // Keep the menu (and Stop) accessible even when Play is unavailable.
                onClicked: page.openBenchmarkMenu()
                Rectangle { visible: Backend.benchRunning; width: 7; height: 7; radius: 3.5; color: Theme.warn; anchors.right: parent.right; anchors.rightMargin: 7; anchors.top: parent.top; anchors.topMargin: 7 }
            }
            ConsoleButton { id: folderButton; objectName: "homeFolderButton"; height: 48; surfaceColor: "#d9000000"; surfaceHoverColor: "#e51b1b1b"; text: Theme.tr("choose_folder"); iconPath: Theme.icons.saves; onClicked: folderDialog.open() }
            GhostButton {
                id: coffeeButton
                width: 210; height: 48; glossy: true; cornerRadius: 2
                tone: "primary"; accent: "#FFDD00"
                text: "☕  " + Theme.tr("coffee_label")
                onClicked: Backend.openUrl("coffee")
            }
        }

    TrophySummary {
        id: trophySummary
        visible: page.gameSelected
        readonly property bool beside: page.width >= 1250
        x: page.width - page.margin - width
        y: beside ? page.height - 24 - height : 44
        width: 330
        height: 154
        games: page.gameOptions; interactive: true
        panelColor: "#d9000000"; panelHoverColor: "#e51b1b1b"; panelBorderColor: "#638b8e94"
        onActivated: page.openTrophies()
    }

    Rectangle {
        id: lower
        x: page.margin; width: Math.min(page.width - 2 * page.margin, statsRow.implicitWidth + 44); height: 96
        y: page.height - height - 24
        visible: page.gameSelected && details.bottomFits
        color: "#d9000000"; border.width: 1; border.color: "#408b8e94"
        Row {
            id: statsRow
            x: 22; anchors.verticalCenter: parent.verticalCenter; spacing: 64
            Column {
                spacing: 5; width: Math.max(160, implicitWidth)
                Text { text: Theme.tr("nav_trophies"); color: "#d0d2d6"; font.family: Theme.fontText; font.pixelSize: 12; font.letterSpacing: 1.2 }
                Text { text: Backend.trophiesEarned + " / " + Backend.trophies.length; color: "white"; font.family: Theme.fontText; font.pixelSize: 22; font.weight: Font.Light }
            }
            Column {
                spacing: 5; width: Math.max(160, implicitWidth)
                Text { text: Theme.tr("home_fps_limit"); color: "#d0d2d6"; font.family: Theme.fontText; font.pixelSize: 12; font.letterSpacing: 1.2 }
                Text { text: Backend.fpsLimitOptions[Backend.fpsLimitIndex].label; color: "white"; font.family: Theme.fontText; font.pixelSize: 22; font.weight: Font.Light }
            }
            Column {
                spacing: 5; width: Math.max(160, implicitWidth)
                Text { text: Theme.tr("upscaler_label"); color: "#d0d2d6"; font.family: Theme.fontText; font.pixelSize: 12; font.letterSpacing: 1.2 }
                Text { text: Backend.upscalerOptions[Backend.upscalerIndex].label; color: "white"; font.family: Theme.fontText; font.pixelSize: 22; font.weight: Font.Light }
            }
        }
        MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: page.optionsOpen = true }
    }

    }

    BenchmarkResults {
        id: benchResults
        onRunAgain: function(mode, fps) {   // the selected result's own configuration, not whatever is selected now
            if (Backend.benchRunning || !Backend.canPlay) return
            if (mode !== "") Backend.setBenchMode(mode)
            if (fps !== "") Backend.setBenchFps(fps)
            page.openBenchmarkMenu()
            page.toggleBenchmark()
        }
        onClosed: Qt.callLater(function() { if (page.visible && !page.controllerDrawerOpen) benchmarkButton.forceActiveFocus() })
    }
    Connections {
        target: Backend
        function onBenchResultReady() { if (!page.optionsOpen) page.showBenchmarkResults() }
    }

    FolderDialog {
        id: folderDialog; title: Theme.tr("choose_folder_title")
        currentFolder: Backend.gameDir ? "file://" + Backend.gameDir : ""
        onAccepted: Backend.chooseFolder(selectedFolder.toString())
    }
    Drawer {
        id: benchmarkMenu
        objectName: "benchmarkPcDrawer"
        parent: Overlay.overlay
        edge: Qt.RightEdge; width: Math.min(1200, page.width * 0.96); height: parent ? parent.height : page.height
        visible: page.benchmarkOpen; modal: true; dim: true; focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onOpened: {
            if (benchmarkRunButton.enabled) benchmarkRunButton.forceActiveFocus()
            else if (typeof ControllerNav !== "undefined") ControllerNav.focusContent(benchmarkMenu.contentItem)
        }
        onClosed: Qt.callLater(function() {
            if (!benchmarkMenu.visible) {
                page.benchmarkOpen = false
                if (page.visible && !options.visible && !benchResults.visible) benchmarkButton.forceActiveFocus()
            }
        })
        background: Rectangle { color: "#000000"; border.width: 1; border.color: "#34373d" }
        contentItem: Item {
            // Same static backdrop as the Options drawer (HomePage): panel colour, the game's artwork cropped to the right, and the same left-to-right fade.
            Item {
                objectName: "benchmarkPcBackdrop"; x: 0; y: 64; width: parent.width; height: parent.height - 64; clip: true
                Rectangle { anchors.fill: parent; color: "#111214" }
                Image {
                    objectName: "benchmarkPcStaticArtwork"
                    anchors.fill: parent; source: Backend.gameDir ? "file:///" + encodeURI(Backend.gameDir.replace(/\\/g, "/")) + "/sce_sys/" + (Backend.gameIndex === 1 ? "pic1.png" : "pic0.png") : ""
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
            }
            Text { x: 28; y: 16; width: parent.width - 176; text: Theme.tr("bench_pc") + " · " + page.gameTitle; color: "white"; font.family: Theme.fontText; font.pixelSize: 24; elide: Text.ElideRight }
            ConsoleButton { objectName: "benchmarkPcClose"; property bool controllerHeader: true; anchors.right: parent.right; anchors.rightMargin: 24; y: 12; height: 36; text: Backend.lang === "pt_BR" ? "Fechar" : "Close"; onClicked: page.benchmarkOpen = false }
            ConsoleButton {
                id: benchmarkRunButton; objectName: "benchmarkPcRunStop"; property bool controllerHeader: true
                x: 28; y: 76; width: Math.max(0, Math.min(420, parent.width - 56)); height: 48
                surfaceColor: "#d9000000"; surfaceHoverColor: "#e51b1b1b"
                enabled: Backend.benchRunning || (Backend.benchAvailable && Backend.canPlay)
                text: Backend.benchRunning ? Theme.tr("bench_stop") : Theme.tr("bench_button")
                iconPath: Theme.icons.graphics; onClicked: page.toggleBenchmark()
            }
            Flickable {
                id: benchmarkBody
                x: 28; y: 144; width: Math.max(0, parent.width - 56); height: Math.max(0, parent.height - y - 24)
                clip: true; contentWidth: width; contentHeight: benchmarkFields.height
                boundsBehavior: Flickable.StopAtBounds
                Column {
                    id: benchmarkFields; width: parent.width; spacing: 16
                    ConsoleButton {
                        objectName: "benchmarkPcMode"; width: Math.min(420, parent.width); height: 48
                        surfaceColor: "#d9000000"; surfaceHoverColor: "#e51b1b1b"
                        enabled: Backend.benchAvailable && !Backend.benchRunning
                        text: Backend.benchMode === "flight" ? Theme.tr("bench_mode_flight") : Theme.tr("bench_mode_walk")
                        iconPath: Theme.icons.advanced; onClicked: page.toggleBenchMode()
                    }
                    ConsoleButton {
                        objectName: "benchmarkPcFps"; width: Math.min(420, parent.width); height: 48
                        surfaceColor: "#d9000000"; surfaceHoverColor: "#e51b1b1b"
                        enabled: Backend.benchAvailable && !Backend.benchRunning
                        text: Theme.tr(Backend.benchFps === "60" ? "bench_fps_60" : Backend.benchFps === "120" ? "bench_fps_120" : "bench_fps_uncapped")
                        iconPath: Theme.icons.graphics; onClicked: page.toggleBenchFps()
                    }
                    ConsoleButton {
                        objectName: "benchmarkPcResults"; width: Math.min(420, parent.width); height: 48
                        surfaceColor: "#d9000000"; surfaceHoverColor: "#e51b1b1b"
                        text: Theme.tr("bench_results_button"); iconPath: Theme.icons.trophies
                        onClicked: page.showBenchmarkResults()
                    }
                    Text { text: Backend.benchConfigText; width: parent.width; wrapMode: Text.WordWrap; color: "#c6e0fc"; font.family: Theme.fontText; font.pixelSize: 13 }
                    Text {
                        visible: Backend.benchText !== ""; text: Backend.benchText; width: parent.width; wrapMode: Text.WordWrap
                        color: Backend.benchLevel === "ok" ? Theme.ok : Backend.benchLevel === "bad" ? Theme.bad : Backend.benchLevel === "warn" ? Theme.warn : "#c6e0fc"
                        font.family: Theme.fontText; font.pixelSize: 14
                    }
                }
                ScrollBar.vertical: ScrollBar { }
            }
        }
    }
    Drawer {
        id: options
        objectName: "gameOptionsDrawer"
        focus: true
        onOpened: if (typeof ControllerNav !== "undefined") ControllerNav.focusContent(options.contentItem)
        parent: Overlay.overlay
        edge: Qt.RightEdge; width: Math.min(1200, page.width * 0.96); height: parent ? parent.height : page.height
        visible: page.optionsOpen; modal: true; dim: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onClosed: Qt.callLater(function() { if (!options.visible) { page.optionsOpen = false; page.focusControllerItem(Backend.gameIndex) } })
        background: Rectangle { objectName: "gameOptionsHeader"; color: "#000000"; border.width: 1; border.color: "#34373d" }
        contentItem: Item {
            Text { x: 28; y: 16; width: parent.width - 176; text: page.optionsLabel + " · " + page.gameTitle; color: "white"; font.family: Theme.fontText; font.pixelSize: 24; elide: Text.ElideRight }
            ConsoleButton { objectName: "gameOptionsClose"; property bool controllerHeader: true; anchors.right: parent.right; anchors.rightMargin: 24; y: 12; height: 36; text: Backend.lang === "pt_BR" ? "Fechar" : "Close"; onClicked: page.optionsOpen = false }
            Loader {
                x: 0; y: 64; width: parent.width; height: parent.height - 64
                active: options.visible
                sourceComponent: HomePage {
                    animate: false
                    onOpenFixes: { page.optionsOpen = false; page.openFixes() }
                    onOpenSaves: { page.optionsOpen = false; page.openSaves() }
                    onOpenTrophies: { page.optionsOpen = false; page.openTrophies() }
                }
            }
        }
    }
}
