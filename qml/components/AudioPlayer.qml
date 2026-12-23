import QtQuick
import QtQuick.Layouts
import QtMultimedia

Rectangle {
    id: root
    property string source: ""
    property string name: ""
    property string accessibleName: ""
    property bool autoPlay: false
    implicitHeight: 58
    implicitWidth: 300
    activeFocusOnTab: true
    Accessible.role: Accessible.Grouping
    Accessible.name: accessibleName.length > 0 ? accessibleName
                    : (name.length > 0 ? "Audio: " + name : "Audio player")
    Accessible.description: "Press Space to play or pause"
    Accessible.focusable: true
    Accessible.focused: activeFocus
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Space) {
            if (player.playbackState === MediaPlayer.PlayingState)
                player.pause();
            else
                player.play();
            event.accepted = true;
        }
    }

    radius: 10
    color: theme.surfaceAlt
    border.width: 1
    border.color: theme.border

    Rectangle {
        anchors.fill: parent
        anchors.margins: -1
        radius: 11
        color: "transparent"
        border.width: 2
        border.color: theme.accent
        visible: root.activeFocus
        z: 10
    }

    AudioOutput {
        id: audioOut
        volume: 0.9
    }

    MediaPlayer {
        id: player
        source: root.source
        audioOutput: audioOut
        // Qt 6.4's MediaPlayer has no autoPlay property; start playback once
        // the media finishes loading instead.
        onMediaStatusChanged: {
            if (mediaStatus === MediaPlayer.LoadedMedia && root.autoPlay &&
                playbackState !== MediaPlayer.PlayingState)
                play();
        }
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
            Layout.minimumWidth: 0
            spacing: 4

            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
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
