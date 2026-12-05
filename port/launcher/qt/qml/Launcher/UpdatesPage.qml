import QtQuick
import QtQuick.Controls.Basic
import Launcher

Item {
    id: page
    objectName: "updatesPage"
    property var readingNotes: null
    function scrollNotes(delta) {
        if (!readingNotes) return false
        readingNotes.scrollNotes(delta)
        return true
    }
    function controllerAction(action) {
        if (!readingNotes) return false
        if (action === "back") readingNotes.finishReading()
        else if (action === "down") readingNotes.scrollNotes(70)
        else if (action === "up") readingNotes.scrollNotes(-70)
        return true
    }
    onVisibleChanged: if (!visible && readingNotes) readingNotes.finishReading()

    component NotesPanel: PolishCard {
        id: panel
        property string notes: ""
        property color noteAccent: page.accent
        readonly property bool reading: page.readingNotes === panel
        activeFocusOnTab: true
        width: parent.width
        height: Math.min(420, Math.max(150, notesText.implicitHeight + 76))
        radius: 12; color: Theme.card; border.width: reading ? 2 : 1
        border.color: reading ? noteAccent : Theme.cardLine
        function beginReading() { page.readingNotes = panel; forceActiveFocus(Qt.TabFocusReason); flick.cancelFlick() }
        function finishReading() { page.readingNotes = null; notesFlick.cancelFlick(); if (page.visible) forceActiveFocus(Qt.TabFocusReason) }
        function scrollNotes(delta) {
            notesFlick.cancelFlick()
            notesFlick.contentY = Math.max(0, Math.min(notesFlick.contentY + delta, Math.max(0, notesFlick.contentHeight - notesFlick.height)))
        }
        Keys.onReturnPressed: beginReading()
        Keys.onSpacePressed: beginReading()
        Keys.onEscapePressed: if (reading) finishReading()
        FocusHalo { active: panel.activeFocus }
        Text {
            x: 20; y: 12; width: parent.width - 40
            text: panel.reading
                  ? (Backend.lang === "pt_BR" ? "Lendo notas · Analógico direito: rolar · Círculo / B: voltar" : "Reading notes · Right stick: scroll · Circle / B: back")
                  : (Backend.lang === "pt_BR" ? "X / A: ler estas notas" : "X / A: read these notes")
            color: panel.reading ? panel.noteAccent : Theme.textDim
            font.family: Theme.fontText; font.pixelSize: 13
            elide: Text.ElideRight
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: panel.reading ? panel.finishReading() : panel.beginReading() }
        }
        Flickable {
            id: notesFlick
            objectName: panel.objectName + "Scroll"
            // The generic controller scroller must ignore this inner view until explicitly opened.
            property bool controllerActive: panel.reading
            x: 20; y: 42; width: parent.width - 40; height: parent.height - 60
            contentWidth: width; contentHeight: notesText.implicitHeight
            clip: true; boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { }
            TextEdit {
                id: notesText
                width: notesFlick.width - 12; text: panel.notes
                readOnly: true; selectByMouse: true; activeFocusOnPress: false
                wrapMode: TextEdit.Wrap; color: Theme.textSoft
                selectionColor: panel.noteAccent; selectedTextColor: "#001318"
                font.family: Theme.fontText; font.pixelSize: 15
            }
        }
        Accessible.role: Accessible.Button
        Accessible.name: Backend.lang === "pt_BR"
                         ? (panel.reading ? "Lendo notas da versão" : "Ler notas da versão")
                         : (panel.reading ? "Reading release notes" : "Read release notes")
        Accessible.onPressAction: beginReading()
    }
    readonly property color accent: Theme.warn
    readonly property int side: 36

    Flickable {
        id: flick
        objectName: "updatesPageScroll"
        anchors.fill: parent
        contentWidth: width; contentHeight: body.implicitHeight + 60
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {
            id: bar
            contentItem: Rectangle { implicitWidth: 6; radius: 3; color: bar.pressed ? Theme.ghostLineHover : Theme.ghostLine }
            background: Item { }
        }

        Column {
            id: body
            x: page.side; y: 26; width: flick.width - 2 * page.side; spacing: 14

            Text { text: Theme.tr("upd_title"); color: "#fff"; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 }); font.pixelSize: 42
                   font.weight: Font.ExtraBold; font.capitalization: Font.AllUppercase; font.letterSpacing: 2.1 }
            Text { width: parent.width; text: Updates.introText; wrapMode: Text.WordWrap; color: Theme.textDim
                   font.family: Theme.fontText; font.pixelSize: 14; lineHeight: 1.35; lineHeightMode: Text.ProportionalHeight }

            PolishCard {
                width: parent.width; height: versions.implicitHeight + 40
                radius: 14; color: Theme.card; border.width: 1
                border.color: Updates.available ? Qt.rgba(Theme.warn.r, Theme.warn.g, Theme.warn.b, 0.7) : Theme.cardLine
                Rectangle { visible: Updates.available; x: 10; y: 14; width: 3; height: parent.height - 28; radius: 1.5; color: Theme.warn }
                Column {
                    id: versions
                    x: 30; y: 20; width: parent.width - 52; spacing: 14
                    Row {
                        spacing: 48
                        Column {
                            spacing: 4
                            Text { text: Theme.tr("upd_current"); color: Theme.textMuted; font.family: Theme.fontText; font.pixelSize: 13
                                   font.weight: Font.Bold; font.capitalization: Font.AllUppercase; font.letterSpacing: 1 }
                            Text { text: Updates.current; color: "#fff"; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 }); font.pixelSize: 30
                                   font.weight: Font.ExtraBold; font.letterSpacing: 1 }
                        }
                        Column {
                            spacing: 4
                            Text { text: Theme.tr("upd_latest"); color: Theme.textMuted; font.family: Theme.fontText; font.pixelSize: 13
                                   font.weight: Font.Bold; font.capitalization: Font.AllUppercase; font.letterSpacing: 1 }
                            Text { text: Updates.latest + (Updates.published !== "" ? "  ·  " + Updates.published : ""); color: Updates.available ? Theme.warn : "#fff"
                                   font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 }); font.pixelSize: 30
                                   font.weight: Font.ExtraBold; font.letterSpacing: 1 }
                        }
                    }
                    Row {
                        spacing: 10
                        Rectangle { width: 4; height: statusText.implicitHeight; color: Updates.tone === "bad" ? Theme.bad : Updates.tone === "warn" ? Theme.warn
                                                                                  : Updates.tone === "good" ? Theme.ok : Theme.textMuted }
                        Text { id: statusText; width: versions.width - 14; text: Updates.statusText; wrapMode: Text.WordWrap; color: Theme.text
                               font.family: Theme.fontText; font.pixelSize: 16; font.weight: Font.DemiBold }
                    }
                    Column {
                        visible: Updates.busy
                        width: versions.width; spacing: 6
                        Rectangle {
                            width: parent.width; height: 6; radius: 3; color: Theme.ghostLine
                            Rectangle { width: parent.width * Math.max(0, Math.min(1, Updates.progress)); height: parent.height; radius: 3; color: Theme.warn }
                        }
                        Text { text: Updates.progressText; color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 13 }
                    }
                    Flow {
                        width: versions.width; spacing: 10
                        GhostButton { tone: "primary"; accent: Theme.warn; text: Theme.tr("upd_check"); enabled: !Updates.checking && !Updates.busy; onClicked: Updates.check() }
                        GhostButton { visible: Updates.packaged && !Updates.canRestart; accent: Theme.warn; text: Theme.tr("upd_install")
                                      enabled: Updates.canInstall; onClicked: Updates.install() }
                        GhostButton { visible: Updates.canCancel; text: Theme.tr("upd_cancel"); onClicked: Updates.cancelDownload() }
                        GhostButton { visible: Updates.canRollback; text: Theme.tr("upd_rollback"); onClicked: Updates.rollback() }
                        GhostButton { visible: Updates.canRestart; tone: "primary"; accent: Theme.warn; text: Theme.tr("upd_restart"); onClicked: Updates.restart() }
                        GhostButton { text: Theme.tr("upd_download"); enabled: Updates.canDownload; onClicked: Updates.download() }
                    }
                    Text { visible: Updates.installHint !== ""; width: versions.width; text: Updates.installHint; wrapMode: Text.WordWrap
                           color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 13 }
                }
            }

            // Latest beta: verified in-place update, preserving both games' personal data.
            PolishCard {
                width: parent.width; height: betaCol.implicitHeight + 40
                radius: 14; color: Theme.card; border.width: 1
                border.color: Updates.hasBeta ? Qt.rgba(Theme.cyan.r, Theme.cyan.g, Theme.cyan.b, 0.6) : Theme.cardLine
                Rectangle { visible: Updates.hasBeta; x: 10; y: 14; width: 3; height: parent.height - 28; radius: 1.5; color: Theme.cyan }
                Column {
                    id: betaCol
                    x: 30; y: 20; width: parent.width - 52; spacing: 12
                    Row {
                        spacing: 14
                        Text { text: Theme.tr("upd_beta_title"); color: Theme.textMuted; font.family: Theme.fontText; font.pixelSize: 13
                               font.weight: Font.Bold; font.capitalization: Font.AllUppercase; font.letterSpacing: 1
                               anchors.verticalCenter: parent.verticalCenter }
                        Tag { visible: Updates.hasBeta; text: "BETA"; tone: "warn"; anchors.verticalCenter: parent.verticalCenter }
                    }
                    Text { visible: Updates.hasBeta; width: parent.width; text: Updates.betaTag + (Updates.betaPublished !== "" ? "  ·  " + Updates.betaPublished : "")
                           color: Theme.cyan; wrapMode: Text.WordWrap; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 }); font.pixelSize: 26
                           font.weight: Font.ExtraBold; font.letterSpacing: 1 }
                    Text { width: parent.width; text: Updates.betaStatus; wrapMode: Text.WordWrap; color: Theme.text
                           font.family: Theme.fontText; font.pixelSize: 15; font.weight: Font.DemiBold }
                    Text { width: parent.width; text: Theme.tr("upd_beta_intro"); wrapMode: Text.WordWrap; color: Theme.textDim
                           font.family: Theme.fontText; font.pixelSize: 13; lineHeight: 1.3; lineHeightMode: Text.ProportionalHeight }
                    Column {
                        visible: Updates.busy
                        width: betaCol.width; spacing: 6
                        Rectangle {
                            width: parent.width; height: 6; radius: 3; color: Theme.ghostLine
                            Rectangle { width: parent.width * Math.max(0, Math.min(1, Updates.progress)); height: parent.height; radius: 3; color: Theme.cyan }
                        }
                        Text { text: Updates.progressText; color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 13 }
                    }
                    Flow {
                        width: betaCol.width; spacing: 10
                        GhostButton { visible: Updates.packaged && !Updates.canRestart; tone: "primary"; accent: Theme.cyan
                                      text: Theme.tr("upd_beta_install"); enabled: Updates.canInstallBeta; onClicked: Updates.installBeta() }
                        GhostButton { visible: Updates.canCancel; text: Theme.tr("upd_cancel"); onClicked: Updates.cancelDownload() }
                        GhostButton { visible: Updates.canRestart; tone: "primary"; accent: Theme.cyan; text: Theme.tr("upd_restart"); onClicked: Updates.restart() }
                        GhostButton { visible: Updates.hasBeta; text: Theme.tr("upd_beta_page"); onClicked: Updates.openBetaPage() }
                    }
                }
            }
            Row {
                visible: Updates.betaNotes !== ""
                spacing: 10
                Rectangle { width: 4; height: 20; color: Theme.cyan; anchors.verticalCenter: parent.verticalCenter }
                Text { text: Theme.tr("upd_beta_notes"); color: "#fff"; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 }); font.pixelSize: 22
                       font.weight: Font.ExtraBold; font.capitalization: Font.AllUppercase; font.letterSpacing: 1.3
                       anchors.verticalCenter: parent.verticalCenter }
            }
            NotesPanel {
                objectName: "betaNotesPanel"
                visible: Updates.betaNotes !== ""
                notes: Updates.betaNotes
                noteAccent: Theme.cyan
            }

            PolishCard {
                width: parent.width; height: optionRow.implicitHeight + 36
                radius: 12; color: Theme.card; border.width: 1; border.color: Theme.cardLine
                Row {
                    id: optionRow
                    x: 20; y: 18; width: parent.width - 40; spacing: 16
                    Toggle { id: sw; accent: page.accent; checked: Updates.checkOnOpen; onToggled: (v) => Updates.setCheckOnOpen(v)
                             anchors.verticalCenter: parent.verticalCenter }
                    Column {
                        width: parent.width - sw.width - 16; spacing: 3
                        anchors.verticalCenter: parent.verticalCenter
                        Text { text: Theme.tr("upd_check_on_open"); color: "#fff"; font.family: Theme.fontText; font.pixelSize: 16; font.weight: Font.DemiBold }
                        Text { width: parent.width; text: Theme.tr("upd_check_on_open_note"); wrapMode: Text.WordWrap; color: Theme.textDim
                               font.family: Theme.fontText; font.pixelSize: 13 }
                    }
                }
            }

            Row {
                visible: Updates.notes !== ""
                spacing: 10
                Rectangle { width: 4; height: 20; color: page.accent; anchors.verticalCenter: parent.verticalCenter }
                Text { text: Theme.tr("upd_notes"); color: "#fff"; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 }); font.pixelSize: 22
                       font.weight: Font.ExtraBold; font.capitalization: Font.AllUppercase; font.letterSpacing: 1.3
                       anchors.verticalCenter: parent.verticalCenter }
            }
            NotesPanel {
                objectName: "releaseNotesPanel"
                visible: Updates.notes !== ""
                notes: Updates.notes
            }
            Item { width: 1; height: 30 }
        }
    }

    ConfirmCard { anchors.fill: parent; target: Updates }
}
