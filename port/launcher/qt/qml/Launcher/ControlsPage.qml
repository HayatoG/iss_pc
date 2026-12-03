import QtQuick
import QtQuick.Controls.Basic
import Launcher

Item {
    id: page
    property string lastBindingControl: ""
    function editBinding(control) { lastBindingControl = control; PadControls.beginRebind(control) }
    Connections {
        target: PadControls
        function onRebindChanged() {
            if (!PadControls.rebindOpen && page.visible) Qt.callLater(function() {
                for (var i = 0; i < keyMappingRows.count; ++i) {
                    var row = keyMappingRows.itemAt(i)
                    if (row && row.bindingControl === page.lastBindingControl) { row.forceActiveFocus(Qt.TabFocusReason); return }
                }
            })
        }
    }
    readonly property color accent: Theme.neon
    readonly property int side: 36
    property bool guidesShown: false     // set by Main when the Controller guides screen exists
    signal openGuides()

    component Card: PolishCard {
        default property alias content: inner.data
        width: parent.width; height: inner.implicitHeight + 36
        radius: 14; color: Theme.card; border.width: 1; border.color: Theme.cardLine
        Column { id: inner; x: 18; y: 18; width: parent.width - 36; spacing: 10 }
    }

    Flickable {
        id: flick
        anchors.fill: parent
        contentWidth: width; contentHeight: body.implicitHeight + 60
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Connections { target: PadControls; function onScrollRequested(y) { flick.contentY = Math.max(0, Math.min(y, flick.contentHeight - flick.height)) } }
        ScrollBar.vertical: ScrollBar {
            id: bar
            contentItem: Rectangle { implicitWidth: 6; radius: 3; color: bar.pressed ? Theme.ghostLineHover : Theme.ghostLine }
            background: Item { }
        }

        Column {
            id: body
            x: page.side; y: 26; width: flick.width - 2 * page.side; spacing: 14

            Text { text: Theme.tr("ctl_title"); color: "#fff"; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 800 }); font.pixelSize: 42
                   font.weight: Font.ExtraBold; font.capitalization: Font.AllUppercase; font.letterSpacing: 2.1 }
            Text { width: parent.width; text: Theme.tr("ctl_intro"); wrapMode: Text.WordWrap; color: Theme.textDim
                   font.family: Theme.fontText; font.pixelSize: 14; lineHeight: 1.35; lineHeightMode: Text.ProportionalHeight }

            SectionTitle { text: Backend.lang === "pt_BR" ? "Ícones de interação no jogo" : "In-game prompt icons"; accent: page.accent }
            Column {
                width: parent.width; spacing: 2
                Repeater {
                    model: PadControls.touchRows
                    OptionRow { objectName: "inGamePromptStyleRow"; visible: d && d.id === "p:touchpad_prompt_style"; d: model.d; accent: page.accent; onValueSet: (id, value) => PadControls.setValue(id, value) }
                }
            }

            // ---- controller --------------------------------------------------------------------
            SectionTitle { text: Theme.tr("ctl_sec_pad"); accent: page.accent }
            Card {
                Row {
                    spacing: 12
                    Text { text: PadControls.padName; color: "#fff"; font.family: Theme.fontText; font.pixelSize: 20; font.weight: Font.Bold
                           anchors.verticalCenter: parent.verticalCenter }
                    Tag { text: PadControls.padKindText; tone: PadControls.padFound ? "good" : "info"; visible: PadControls.padFound; anchors.verticalCenter: parent.verticalCenter }
                }
                Text { visible: !PadControls.padFound; width: parent.width; text: PadControls.padKindText; wrapMode: Text.WordWrap; color: Theme.textDim
                       font.family: Theme.fontText; font.pixelSize: 14 }
                Text { visible: text !== ""; width: parent.width; text: PadControls.padHint; wrapMode: Text.WordWrap; color: Theme.textDim
                       font.family: Theme.fontText; font.pixelSize: 14; lineHeight: 1.3; lineHeightMode: Text.ProportionalHeight }
            }
            Column {
                width: parent.width; spacing: 2
                Repeater {
                    model: PadControls.padRows
                    OptionRow { d: model.d; accent: page.accent; onValueSet: (id, value) => PadControls.setValue(id, value) }
                }
            }

            // ---- sensor / touchpad ---------------------------------------------------------------
            SectionTitle { text: Theme.tr("ctl_sec_sensor"); accent: page.accent }
            Card {
                Text { width: parent.width; text: Theme.tr("ctl_sensor_body"); wrapMode: Text.WordWrap; color: Theme.textSoft
                       font.family: Theme.fontText; font.pixelSize: 15; lineHeight: 1.4; lineHeightMode: Text.ProportionalHeight }
                GhostButton { visible: page.guidesShown; compact: true; text: Theme.tr("ctl_open_guides"); onClicked: page.openGuides() }
            }

            // ---- mouse -----------------------------------------------------------------------------
            SectionTitle { text: Theme.tr("ctl_sec_mouse"); accent: page.accent }
            Card {
                Text { width: parent.width; text: Theme.tr("ctl_mouse_intro"); wrapMode: Text.WordWrap; color: Theme.textSoft
                       font.family: Theme.fontText; font.pixelSize: 15; lineHeight: 1.4; lineHeightMode: Text.ProportionalHeight }
                Row {
                    spacing: 12
                    Tag { text: Theme.tr(PadControls.mouseEnabled ? "ctl_mouse_state_on" : "ctl_mouse_state_off")
                          tone: PadControls.mouseEnabled ? "good" : "bad"; anchors.verticalCenter: parent.verticalCenter }
                    GhostButton { compact: true; text: PadControls.mouseButtonText; tone: PadControls.mouseEnabled ? "danger" : "primary"
                                  accent: page.accent; onClicked: PadControls.toggleMouse() }
                }
                NoteBar { text: Theme.tr("ctl_mouse_build"); bar: Theme.warn }
            }
            Column {
                width: parent.width; spacing: 2
                Repeater {
                    model: PadControls.mouseRows
                    OptionRow { d: model.d; accent: page.accent; onValueSet: (id, value) => PadControls.setValue(id, value) }
                }
            }

            // ---- mouse as touchpad ---------------------------------------------------------------------
            SectionTitle { text: Theme.tr("ctl_sec_touch"); accent: page.accent }
            Text { width: parent.width; text: Theme.tr("ctl_touch_intro"); wrapMode: Text.WordWrap; color: Theme.textDim
                   font.family: Theme.fontText; font.pixelSize: 14; lineHeight: 1.35; lineHeightMode: Text.ProportionalHeight }
            Column {
                width: parent.width; spacing: 2
                Repeater {
                    model: PadControls.touchRows
                    OptionRow { visible: d && d.id !== "p:touchpad_prompt_style"; d: model.d; accent: page.accent; onValueSet: (id, value) => PadControls.setValue(id, value) }
                }
            }

            // ---- keyboard ----------------------------------------------------------------------------------
            SectionTitle { text: Theme.tr("ctl_sec_keys"); accent: page.accent }
            Text { width: parent.width; text: Backend.lang === "pt_BR"
                       ? "Selecione um comando para trocar a tecla. Usa os mesmos vínculos do overlay F1, separados por jogo. As alterações do launcher valem na próxima partida."
                       : "Select a control to change its key. Shared with the F1 overlay, separately for each game. Launcher changes apply on the next game start."
                   wrapMode: Text.WordWrap; color: Theme.textDim
                   font.family: Theme.fontText; font.pixelSize: 14; lineHeight: 1.35; lineHeightMode: Text.ProportionalHeight }
            Flow {
                id: keys
                width: parent.width; spacing: 8
                Repeater {
                    id: keyMappingRows
                    model: PadControls.keyRows
                    PolishCard {
                        id: keyRow
                        readonly property string bindingControl: modelData.control
                        objectName: "keyboardMapping_" + modelData.glyph
                        activeFocusOnTab: !modelData.fixed
                        Keys.onReturnPressed: if (!modelData.fixed) page.editBinding(modelData.control)
                        Keys.onSpacePressed: if (!modelData.fixed) page.editBinding(modelData.control)
                        FocusHalo { active: keyRow.activeFocus }
                        width: (keys.width - keys.spacing) / 2; height: 44; radius: 10
                        color: Theme.card; border.width: 1
                        border.color: modelData.changed ? Qt.rgba(page.accent.r, page.accent.g, page.accent.b, 0.7) : Theme.cardLine
                        PadGlyph { id: glyphIcon; x: 10; anchors.verticalCenter: parent.verticalCenter; glyph: modelData.glyph || "" }
                        Text { x: glyphIcon.x + glyphIcon.width + 10; width: parent.width - keyChip.width - x - 30; anchors.verticalCenter: parent.verticalCenter
                               text: modelData.name; color: Theme.text; elide: Text.ElideRight
                               font.family: Theme.fontText; font.pixelSize: 15; font.weight: Font.DemiBold }
                        Row {
                            anchors.right: parent.right; anchors.rightMargin: 12; anchors.verticalCenter: parent.verticalCenter; spacing: 8
                            Tag { visible: modelData.changed; text: Theme.tr("ctl_remapped"); tone: "warn"; anchors.verticalCenter: parent.verticalCenter }
                            Rectangle {
                                id: keyChip
                                width: keyText.implicitWidth + 20; height: 28; radius: 6
                                color: "#1d2027"; border.width: 1; border.color: "#3a404b"
                                Text { id: keyText; anchors.centerIn: parent; text: modelData.keys; color: "#fff"
                                       font.family: Theme.fontText; font.pixelSize: 14; font.weight: Font.Bold }
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            enabled: !modelData.fixed
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { keyRow.forceActiveFocus(Qt.MouseFocusReason); page.editBinding(modelData.control) }
                        }
                        Accessible.role: modelData.fixed ? Accessible.StaticText : Accessible.Button
                        Accessible.name: modelData.name + ": " + modelData.keys
                        Accessible.onPressAction: if (!modelData.fixed) page.editBinding(modelData.control)
                    }
                }
            }

            // ---- advanced: TLG_KEY_MAP ------------------------------------------------------------------------
            Card {
                Text { text: Theme.tr("keymap_title"); color: Theme.textMuted; font.family: Theme.fontDisplay; font.variableAxes: ({ "wght": 700 })
                       font.pixelSize: 18; font.weight: Font.Bold; font.capitalization: Font.AllUppercase; font.letterSpacing: 0.9 }
                Text { width: parent.width; text: Theme.tr("keymap_intro"); wrapMode: Text.WordWrap; color: Theme.textDim
                       font.family: Theme.fontText; font.pixelSize: 13; lineHeight: 1.35; lineHeightMode: Text.ProportionalHeight }
                TextField {
                    id: field
                    width: parent.width; height: 40
                    placeholderText: Theme.tr("keymap_placeholder")
                    placeholderTextColor: Theme.textFaint
                    color: "#fff"; selectByMouse: true
                    font.family: Theme.fontText; font.pixelSize: 15
                    leftPadding: 12; rightPadding: 12
                    background: Rectangle { radius: 8; color: Theme.ghost; border.width: 1
                                            border.color: !PadControls.draftValid ? Theme.bad : field.activeFocus ? page.accent : Theme.ghostLine }
                    Component.onCompleted: text = PadControls.draftText
                    onTextChanged: PadControls.setDraft(text)
                    Connections { target: PadControls
                                  function onDraftChanged() { if (field.text !== PadControls.draftText) field.text = PadControls.draftText } }
                }
                Repeater {
                    model: PadControls.draftMessages
                    NoteBar { width: parent.width; text: modelData.text
                              bar: modelData.tone === "good" ? Theme.ok : modelData.tone === "bad" ? Theme.bad : Theme.warn }
                }
                Row {
                    spacing: 10
                    GhostButton { compact: true; tone: "primary"; accent: page.accent; text: Theme.tr("keymap_apply")
                                  enabled: PadControls.draftValid && PadControls.draftDirty; onClicked: PadControls.applyKeyMap() }
                    GhostButton { compact: true; text: Theme.tr("keymap_clear"); enabled: PadControls.savedKeyMap !== "" || field.text !== ""
                                  onClicked: PadControls.clearKeyMap() }
                }
            }
        }
    }

    Popup {
        id: rebindDialog
        objectName: "keyboardRebindDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(660, parent.width - 48)
        height: rebindBody.implicitHeight + 48
        padding: 24
        modal: true; dim: true; focus: true
        visible: PadControls.rebindOpen
        closePolicy: Popup.CloseOnEscape
        onClosed: if (PadControls.rebindOpen) PadControls.cancelRebind()
        background: Rectangle { color: "#101d30"; radius: 16; border.width: 1; border.color: "#789bc4" }
        contentItem: Column {
            id: rebindBody
            spacing: 16
            Text { width: parent.width; text: (Backend.lang === "pt_BR" ? "Trocar tecla · " : "Change key · ") + PadControls.bindingTitle
                   color: "white"; font.family: Theme.fontText; font.pixelSize: 23; font.weight: Font.DemiBold; wrapMode: Text.WordWrap }
            Flow {
                width: parent.width; spacing: 8
                Repeater {
                    model: PadControls.bindingDirections
                    GhostButton { compact: true; text: modelData.label; tone: modelData.active ? "primary" : "ghost"; accent: page.accent
                                  onClicked: PadControls.beginRebind(modelData.control) }
                }
            }
            Text { width: parent.width; wrapMode: Text.WordWrap; color: "#e4edfa"; font.family: Theme.fontText; font.pixelSize: 18
                   text: PadControls.captureArmed ? (Backend.lang === "pt_BR" ? "Pressione a nova tecla…" : "Press the new key…") : PadControls.bindingCandidate }
            Text { width: parent.width; wrapMode: Text.WordWrap; color: Theme.textDim; font.family: Theme.fontText; font.pixelSize: 14
                   text: Backend.lang === "pt_BR" ? "F1, Esc, F9–F11 e T/G/Y são reservadas. Esc cancela. Nada muda antes de Salvar."
                                                : "F1, Esc, F9–F11 and T/G/Y are reserved. Esc cancels. Nothing changes until Save." }
            Text { visible: text !== ""; width: parent.width; wrapMode: Text.WordWrap; color: Theme.warn; text: PadControls.bindingProblem
                   font.family: Theme.fontText; font.pixelSize: 14 }
            Flow {
                width: parent.width; spacing: 10
                GhostButton { objectName: "saveKeyboardBinding"; text: Backend.lang === "pt_BR" ? "Salvar" : "Save"; tone: "primary"; accent: page.accent
                              enabled: PadControls.bindingReady; onClicked: PadControls.saveBinding() }
                GhostButton { text: Backend.lang === "pt_BR" ? "Outra tecla" : "Try another key"; onClicked: PadControls.captureAgain() }
                GhostButton { text: Backend.lang === "pt_BR" ? "Restaurar padrão" : "Restore default"; onClicked: PadControls.defaultBinding() }
                GhostButton { text: Backend.lang === "pt_BR" ? "Sem tecla" : "Unbind"; onClicked: PadControls.clearBinding() }
                GhostButton { text: Backend.lang === "pt_BR" ? "Cancelar" : "Cancel"; onClicked: PadControls.cancelRebind() }
            }
        }
    }
}
