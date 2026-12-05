import QtQuick
import Launcher

Rectangle {
    id: preparation
    objectName: "launchPreparationScreen"
    visible: Backend.playState === "launching"
    z: 1000
    color: "#071322"
    readonly property bool pt: Backend.lang.toLowerCase().indexOf("pt") === 0
    readonly property bool caching: Backend.preparationPhase === "prompts"
    readonly property real progress: caching ? Backend.preparationProgress : Backend.jobsProgressValue
    readonly property string heading: caching
        ? (pt ? "Preparando os controles" : "Preparing your controls")
        : (pt ? "Preparando seu jogo" : "Preparing your game")

    Image {
        anchors.fill: parent
        source: preparation.visible ? Backend.artSource : ""
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        opacity: 0.55
    }
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0; color: "#65071424" }
            GradientStop { position: 0.45; color: "#a0071424" }
            GradientStop { position: 1; color: "#ff071322" }
        }
    }
    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onWheel: (wheel) => wheel.accepted = true }
    Column {
        anchors.left: parent.left; anchors.top: parent.top; anchors.margins: 48
        spacing: 10
        Text { text: "inFAMOUS"; color: "white"; font.family: Theme.fontDisplay; font.pixelSize: 34 }
        Text {
            text: preparation.pt ? "INICIANDO O JOGO" : "GETTING READY TO PLAY"
            color: "#a8c4df"; font.family: Theme.fontText; font.pixelSize: 12; font.letterSpacing: 2
        }
    }
    Column {
        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
        anchors.leftMargin: 56; anchors.rightMargin: 56; anchors.bottomMargin: 44
        spacing: 16
        Text {
            text: preparation.heading; color: "white"; font.family: Theme.fontText
            font.pixelSize: 34; font.weight: Font.DemiBold
        }
        Text {
            width: parent.width; wrapMode: Text.WordWrap; color: "#bed0e3"
            font.family: Theme.fontText; font.pixelSize: 17; lineHeight: 1.25
            text: preparation.caching
                ? (preparation.pt ? "Preparando os ícones de interação do jogo. Isso pode levar um pouco mais de tempo na primeira vez; os arquivos ficam salvos para as próximas partidas."
                                  : "Setting up in-game button prompts. First-time setup may take a little longer; these files are saved for your next launch.")
                : (Backend.jobsProgressValue >= 0 ? Backend.jobsText
                   : (preparation.pt ? "Preparando os arquivos necessários. O jogo abrirá automaticamente."
                                     : "Getting the required files ready. The game will open automatically."))
        }
        Item {
            width: parent.width; height: 36
            Row {
                anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter; spacing: 10
                Rectangle {
                    width: 7; height: 7; radius: 4; color: "#5ec9ff"; anchors.verticalCenter: parent.verticalCenter
                    SequentialAnimation on opacity {
                        running: preparation.visible; loops: Animation.Infinite
                        NumberAnimation { to: 0.35; duration: 650 }
                        NumberAnimation { to: 1; duration: 650 }
                    }
                }
                Text {
                    text: preparation.pt ? "PREPARAÇÃO EM ANDAMENTO" : "PREPARATION IN PROGRESS"
                    color: "#90b3d1"; font.family: Theme.fontText; font.pixelSize: 12; font.letterSpacing: 1
                }
            }
            Text {
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                visible: preparation.progress >= 0
                text: Math.floor(Math.max(0, preparation.progress) * 100) + "%"
                color: "white"; font.family: Theme.fontText; font.pixelSize: 22
            }
        }
        Rectangle {
            width: parent.width; height: 5; radius: 3; color: "#24364c"; clip: true
            Rectangle {
                visible: preparation.progress >= 0
                width: parent.width * Math.max(0, preparation.progress); height: parent.height
                radius: parent.radius; color: "#65cfff"
            }
            Rectangle {
                visible: preparation.progress < 0; width: parent.width * 0.22; height: parent.height; radius: parent.radius; color: "#65cfff"
                NumberAnimation on x { from: -parent.width * 0.22; to: parent.width; duration: 1700; loops: Animation.Infinite; running: preparation.visible && preparation.progress < 0 }
            }
        }
        Text {
            width: parent.width; wrapMode: Text.WordWrap; color: "#829bb5"; font.family: Theme.fontText; font.pixelSize: 13
            text: preparation.pt ? "No jogo: pressione F1 ou R3 + L2/LT para abrir o overlay."
                                 : "In-game: press F1 or R3 + L2/LT to open the overlay."
        }
    }
}
