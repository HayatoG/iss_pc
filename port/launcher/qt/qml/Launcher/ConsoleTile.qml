import QtQuick
import QtQuick.Window
import Launcher

FocusScope {
    id: tile
    property bool controllerOwnFocus: true
    property string title: ""
    property url artwork: ""
    property string iconPath: ""
    property string iconAccentPath: ""
    property bool selected: false
    property bool game: false
    property string actionLabel: ""
    property bool labelOnHover: false
    signal selectedByUser()
    signal activated()
    width: selected ? 242 : game ? 174 : 142
    height: width + (game ? 42 : 0)
    activeFocusOnTab: true
    Behavior on width { enabled: !Backend.reducedMotion; NumberAnimation { duration: 110; easing.type: Easing.OutCubic } }
    Rectangle {
        x: -5; y: -5; width: parent.width + 10; height: parent.width + (tile.game ? 52 : 10)
        color: "transparent"; border.width: tile.selected || tile.activeFocus ? 2 : 0; border.color: "white"
        opacity: tile.selected || tile.activeFocus ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Math.min(110, Theme.motionDuration) } }
    }
    Rectangle {
        width: parent.width; height: width; color: tile.game ? "#073b74" : "#8c185998"
        border.width: 1; border.color: tile.game ? "#50b7ddff" : "#80badcfa"
        Rectangle {
            visible: !tile.game; anchors.fill: parent; anchors.margins: 1
            gradient: Gradient {
                GradientStop { position: 0; color: "#42e5f3ff" }
                GradientStop { position: 0.10; color: "#1aaedcff" }
                GradientStop { position: 0.50; color: "#00185898" }
                GradientStop { position: 1; color: "#3b073568" }
            }
        }
        Rectangle { visible: !tile.game; x: 1; y: 1; width: parent.width - 2; height: 1; color: "#b3e8f6ff" }
        Image { id: cover; asynchronous: true; cache: true; sourceSize: Qt.size(Math.ceil(320 * Screen.devicePixelRatio), Math.ceil(320 * Screen.devicePixelRatio)); anchors.fill: parent; source: tile.artwork; visible: status === Image.Ready; fillMode: Image.PreserveAspectCrop; smooth: true; mipmap: true }
        Icon { anchors.centerIn: parent; visible: tile.iconPath !== "" || (tile.game && cover.status !== Image.Ready); path: tile.iconPath !== "" ? tile.iconPath : Theme.icons.play; size: tile.game ? 52 : Math.min(100, tile.width * 0.52); lineWidth: tile.game ? 2 : 1.55; color: "#f3f4f6" }
        Icon { anchors.centerIn: parent; visible: tile.iconAccentPath !== ""; path: tile.iconAccentPath; size: Math.min(100, tile.width * 0.52); lineWidth: 1.4; color: "#f3f4f6"; fill: "#f3f4f6" }
        Rectangle { anchors.fill: parent; color: "white"; opacity: mouse.containsMouse ? 0.09 : 0; Behavior on opacity { NumberAnimation { duration: Math.min(110, Theme.motionDuration) } } }
    }
    Rectangle {
        objectName: "homeTileFooter"
        visible: tile.game
        y: tile.width; width: parent.width; height: 42
        color: tile.selected ? "#9425272b" : "transparent"
        Text {
            objectName: "homeTileLabel"
            anchors.centerIn: parent; width: parent.width - 12; horizontalAlignment: Text.AlignHCenter
            visible: !(tile.game || tile.labelOnHover) || tile.selected || tile.activeFocus || mouse.containsMouse
            text: tile.game ? tile.actionLabel : tile.selected && tile.actionLabel !== "" ? tile.actionLabel : tile.title
            color: "white"; font.family: Theme.fontText; font.pixelSize: tile.selected ? 18 : 13
            elide: Text.ElideRight; font.weight: Font.Medium
        }
    }
    MouseArea {
        id: mouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
        onClicked: { tile.forceActiveFocus(); if (tile.selected) tile.activated(); else tile.selectedByUser() }
    }
    Keys.onReturnPressed: { if (!tile.selected) tile.selectedByUser(); else tile.activated() }
    Keys.onSpacePressed: tile.selectedByUser()
    Accessible.role: Accessible.Button
    Accessible.name: title
    Accessible.onPressAction: tile.selectedByUser()
}
