import QtQuick
import QtQuick.Controls.Basic
import Launcher

// The launcher benchmark's results (Backend.benchResults, newest first): the chosen result in big
// numbers, the hardware it ran on, and the earlier results (a click shows one). Opens by itself when
// a benchmark ends (Backend.benchResultReady) and from the Home's "Results" button.
Popup {
    id: popup
    objectName: "benchResults"
    parent: Overlay.overlay
    modal: true; dim: true; focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    anchors.centerIn: parent
    width: Math.min(940, (parent ? parent.width : 940) - 64)
    height: Math.min(660, (parent ? parent.height : 660) - 48)
    padding: 0
    property int selected: 0
    readonly property var results: Backend.benchResults
    readonly property var current: results.length > 0 ? results[Math.min(selected, results.length - 1)] : null
    readonly property color accent: Theme.accents.graphics
    signal runAgain(string mode, string fps)   // the selected result's own scenario and FPS configuration
    onOpened: { selected = 0; if (typeof ControllerNav !== "undefined") ControllerNav.focusContent(popup.contentItem) }

    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.62) }
    background: Rectangle {
        radius: 18
        gradient: Gradient {
            GradientStop { position: 0; color: "#1d2533" }
            GradientStop { position: 1; color: "#10141b" }
        }
        border.width: 1; border.color: Qt.rgba(popup.accent.r, popup.accent.g, popup.accent.b, 0.55)
        Rectangle {   // highlight on the top edge
            x: 18; y: 1; width: parent.width - 36; height: 1
            gradient: Gradient { orientation: Gradient.Horizontal
                GradientStop { position: 0; color: Qt.rgba(1, 1, 1, 0) }
                GradientStop { position: 0.5; color: Qt.rgba(1, 1, 1, 0.25) }
                GradientStop { position: 1; color: Qt.rgba(1, 1, 1, 0) } }
        }
    }

    component Stat: Rectangle {
        property string label: ""
        property string value: ""
        property string unit: ""
        property color tone: "white"
        radius: 10; color: "#16ffffff"; border.width: 1; border.color: "#22ffffff"
        implicitHeight: 86
        Column {
            x: 16; anchors.verticalCenter: parent.verticalCenter; spacing: 4
            Text { text: label; color: Theme.textFaint; font.family: Theme.fontText; font.pixelSize: 12; font.letterSpacing: 1.1; font.capitalization: Font.AllUppercase }
            Row {
                spacing: 6
                Text { text: value; color: tone; font.family: Theme.fontText; font.pixelSize: 30; font.weight: Font.Light }
                Text { text: unit; color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 13; anchors.baseline: parent.children[0].baseline }
            }
        }
    }

    contentItem: Item {
        Column {
            id: head
            x: 28; y: 22; width: parent.width - 56; spacing: 6
            Row {
                spacing: 10
                Rectangle { width: 10; height: 10; radius: 5; color: popup.accent; anchors.verticalCenter: parent.verticalCenter }
                Text { text: Theme.tr("bench_results_title"); color: "white"; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 })
                       font.pixelSize: 24; font.weight: Font.ExtraBold; font.capitalization: Font.AllUppercase; font.letterSpacing: 1.2 }
            }
            Text {
                visible: popup.current !== null
                width: parent.width; elide: Text.ElideRight
                text: popup.current ? popup.current.modeLabel + "  ·  " + popup.current.when + (popup.current.version ? "  ·  " + popup.current.version : "") : ""
                color: "#c6e0fc"; font.family: Theme.fontText; font.pixelSize: 14
            }
            Text {   // what this result measured: save type, FPS configuration, V-Sync, present mode, resolution
                visible: popup.current !== null
                width: parent.width; wrapMode: Text.WordWrap
                text: popup.current ? popup.current.configText : ""
                color: Theme.textSoft; font.family: Theme.fontText; font.pixelSize: 13
            }
            Text {   // diagnostics or an accelerated engine: not a clean measurement
                visible: popup.current !== null && !popup.current.clean
                width: parent.width; wrapMode: Text.WordWrap; text: Theme.tr("bench_not_clean")
                color: Theme.warn; font.family: Theme.fontText; font.pixelSize: 13
            }
        }

        Flickable {
            id: body
            x: 28; y: head.y + head.height + 16; width: parent.width - 56
            height: parent.height - y - footer.height - 20
            contentHeight: content.height; clip: true; boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: body.contentHeight > body.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }

            Column {
                id: content
                width: body.width - 14; spacing: 18

                Text {   // no result yet
                    visible: popup.current === null
                    width: parent.width; wrapMode: Text.WordWrap; topPadding: 30
                    text: Theme.tr("bench_results_none"); color: Theme.textSoft; font.family: Theme.fontText; font.pixelSize: 16
                }

                Row {   // the average, big, with a bar against the engine's 60 FPS
                    visible: popup.current !== null
                    spacing: 28; width: parent.width
                    Column {
                        spacing: 2
                        Text { text: Theme.tr("bench_avg"); color: Theme.textFaint; font.family: Theme.fontText; font.pixelSize: 12; font.letterSpacing: 1.1; font.capitalization: Font.AllUppercase }
                        Row {
                            spacing: 8
                            Text { id: bigAvg; text: popup.current ? popup.current.avg : ""; color: "white"; font.family: Theme.fontText; font.pixelSize: 64; font.weight: Font.Light }
                            Text { text: "FPS"; color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 18; anchors.baseline: bigAvg.baseline }
                        }
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - x; spacing: 8
                        Rectangle {
                            width: parent.width; height: 10; radius: 5; color: "#20ffffff"
                            Rectangle {
                                height: parent.height; radius: 5
                                width: parent.width * Math.min(1, (popup.current ? Number(popup.current.avg) : 0) / 60)
                                color: popup.accent
                                Behavior on width { NumberAnimation { duration: Theme.motionDuration } }
                            }
                        }
                        Text { width: parent.width; wrapMode: Text.WordWrap; text: Theme.tr("bench_results_scale"); color: Theme.textFaint; font.family: Theme.fontText; font.pixelSize: 12 }
                    }
                }

                Grid {
                    visible: popup.current !== null
                    width: parent.width; columns: width < 640 ? 2 : 4; spacing: 12
                    readonly property real cell: (width - (columns - 1) * spacing) / columns
                    Stat { width: parent.cell; label: "1% low"; value: popup.current ? popup.current.low1 : ""; unit: "FPS" }
                    Stat { width: parent.cell; label: "0.1% low"; value: popup.current ? popup.current.low01 : ""; unit: "FPS" }
                    Stat { width: parent.cell; label: Theme.tr("bench_p99"); value: popup.current ? popup.current.p99 : ""; unit: "ms" }
                    Stat { width: parent.cell; label: Theme.tr("bench_stutters"); value: popup.current ? popup.current.stutters : ""
                           tone: popup.current && Number(popup.current.stutters) > 150 ? Theme.warn : "white" }
                }

                Grid {   // more of the runner's measurements; a value the runner did not report is not shown, never 0
                    visible: popup.current !== null
                    width: parent.width; columns: width < 640 ? 2 : 4; spacing: 12
                    readonly property real cell: (width - (columns - 1) * spacing) / columns
                    Repeater {
                        model: popup.current ? [["bench_min_fps", popup.current.minFps, "FPS"], ["bench_max_fps", popup.current.maxFps, "FPS"],
                                                ["bench_pct60", popup.current.pct60, ""], ["bench_pct120", popup.current.pct120, ""],
                                                ["bench_over100", popup.current.stutters100, ""], ["bench_gpu_util", popup.current.gpuUtil, ""],
                                                ["bench_gpu_idle", popup.current.gpuIdle, ""], ["bench_cpu_ms", popup.current.cpuMs, ""],
                                                ["bench_peak_ram", popup.current.peakRam, ""], ["bench_peak_vram", popup.current.peakVram, ""],
                                                ["bench_compiles", popup.current.compiles, ""]] : []
                        Stat { visible: modelData[1] !== ""; width: visible ? parent.cell : 0; height: visible ? implicitHeight : 0
                               label: Theme.tr(modelData[0]); value: modelData[1]; unit: modelData[2] }
                    }
                }

                Column {   // the hardware it ran on
                    visible: popup.current !== null
                    width: parent.width; spacing: 8
                    Text { text: Theme.tr("bench_hardware"); color: "white"; font.family: Theme.fontText; font.pixelSize: 16; font.weight: Font.DemiBold }
                    Repeater {
                        model: popup.current ? [["CPU", popup.current.cpu], ["GPU", popup.current.gpu], ["RAM", popup.current.ram],
                                                [Theme.tr("bench_row_os"), popup.current.os]] : []
                        Row {
                            spacing: 14; visible: modelData[1] !== ""
                            Text { width: 90; text: modelData[0]; color: Theme.textFaint; font.family: Theme.fontText; font.pixelSize: 14 }
                            Text { width: content.width - 104; text: modelData[1]; color: Theme.textSoft; font.family: Theme.fontText; font.pixelSize: 14; wrapMode: Text.WordWrap }
                        }
                    }
                    Text { width: parent.width; wrapMode: Text.WordWrap; topPadding: 4; text: Theme.tr("bench_results_in_log")
                           color: Theme.textFaint; font.family: Theme.fontText; font.pixelSize: 12 }
                }

                Column {   // every result, newest first; a click shows that one above
                    visible: popup.results.length > 1
                    width: parent.width; spacing: 6
                    Text { text: Theme.tr("bench_results_history"); color: "white"; font.family: Theme.fontText; font.pixelSize: 16; font.weight: Font.DemiBold }
                    Repeater {
                        model: popup.results
                        Rectangle {
                            id: rowItem
                            width: content.width; height: 40; radius: 8
                            activeFocusOnTab: true
                            color: index === popup.selected ? Qt.rgba(popup.accent.r, popup.accent.g, popup.accent.b, 0.22)
                                 : rowMouse.containsMouse || activeFocus ? "#1effffff" : "#0cffffff"
                            border.width: activeFocus ? 2 : 0; border.color: "white"
                            Row {
                                x: 14; anchors.verticalCenter: parent.verticalCenter; spacing: 18
                                Text { width: 130; text: modelData.when; color: Theme.textSoft; font.family: Theme.fontText; font.pixelSize: 13 }
                                Text { width: 130; text: modelData.modeLabel + (modelData.fpsConfig ? " · " + modelData.fpsConfig : ""); color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 13; elide: Text.ElideRight }
                                Text { width: 90; text: modelData.avg + " FPS"; color: "white"; font.family: Theme.fontText; font.pixelSize: 14; font.weight: Font.DemiBold }
                                Text { width: 110; text: "1% low " + modelData.low1; color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 13 }
                                Text { width: Math.max(0, rowItem.width - 14 - 4 * 18 - 460 - 14); text: modelData.gpu; color: Theme.textFaint
                                       font.family: Theme.fontText; font.pixelSize: 12; elide: Text.ElideRight }
                            }
                            MouseArea { id: rowMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                        onClicked: { popup.selected = index; body.contentY = 0 } }
                            Keys.onReturnPressed: { popup.selected = index; body.contentY = 0 }
                            Keys.onSpacePressed: { popup.selected = index; body.contentY = 0 }
                            Accessible.role: Accessible.Button
                            Accessible.name: modelData.when + " " + modelData.avg + " FPS"
                            Accessible.onPressAction: popup.selected = index
                        }
                    }
                }
            }
        }

        Row {
            id: footer
            anchors.right: parent.right; anchors.rightMargin: 28; anchors.bottom: parent.bottom; anchors.bottomMargin: 20
            spacing: 12; height: 44
            ConsoleButton {
                objectName: "benchResultsRun"; height: 44
                visible: Backend.benchAvailable
                enabled: !Backend.benchRunning && Backend.canPlay && Backend.playState === "idle"
                text: Theme.tr("bench_results_run"); iconPath: Theme.icons.play
                onClicked: { var r = popup.current; popup.close(); popup.runAgain(r ? r.mode : "", r ? r.fpsConfig : "") }
            }
            ConsoleButton { objectName: "benchResultsClose"; height: 44; primary: true; text: Theme.tr("bench_results_close"); onClicked: popup.close() }
        }
    }
}
