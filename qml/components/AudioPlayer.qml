import QtQuick
import QtQuick.Layouts
import QtMultimedia

Rectangle {
    id: root
    property string source: ""
    property string name: ""
    implicitHeight: 58
    implicitWidth: 300
    radius: 10
    color: theme.surfaceAlt
    border.width: 1
    border.color: theme.border

    AudioOutput {
        id: audioOut
        volume: 0.9
    }

    MediaPlayer {
        id: player
        source: root.source
        audioOutput: audioOut
        autoPlay: false
    }

    RowLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: 10

        AppButton {
            text: player.playbackState === MediaPlayer.PlayingState ? "Pause" : "Play"
            small: true
            variant: "primary"
            onClicked: {
                if (player.playbackState === MediaPlayer.PlayingState)
                    player.pause();
                else
                    player.play();
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4

            Text {
                Layout.fillWidth: true
                text: root.name.length > 0 ? root.name : "Audio"
                color: theme.text
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            Rectangle {
                Layout.fillWidth: true
                height: 4
                radius: 2
                color: theme.surfaceHover
                Rectangle {
                    width: parent.width * (player.duration > 0 ? Math.min(1, player.position / player.duration) : 0)
                    height: parent.height
                    radius: 2
                    color: theme.accent
                }
            }
        }
    }
}
