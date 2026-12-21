import QtQuick
import QtQuick.Layouts
import QtMultimedia

Item {
    id: root
    property string source: ""
    property string name: ""
    property string posterUrl: ""
    property string accessibleName: ""
    property bool autoPlay: false
    property bool allowFullscreen: true
    implicitHeight: 210
    implicitWidth: 320
    activeFocusOnTab: true
    signal fullscreenRequested()

    Accessible.role: Accessible.Grouping
    Accessible.name: accessibleName.length > 0 ? accessibleName
                    : (name.length > 0 ? "Video: " + name : "Video player")
    Accessible.description: "Press Space to play or pause, Left and Right to seek, Up and Down to change volume"
    Accessible.focusable: true
    Accessible.focused: activeFocus

    Keys.onPressed: function(event) {
        var step = 5000;
        if (event.key === Qt.Key_Space) {
            if (player.playbackState === MediaPlayer.PlayingState)
                player.pause();
            else
                player.play();
            event.accepted = true;
        } else if (event.key === Qt.Key_Left) {
            player.setPosition(Math.max(0, Math.floor(player.position) - step));
            event.accepted = true;
        } else if (event.key === Qt.Key_Right) {
            player.setPosition(Math.min(player.duration > 0 ? Math.floor(player.duration)
                                                            : Math.floor(player.position) + step,
                                        Math.floor(player.position) + step));
            event.accepted = true;
        } else if (event.key === Qt.Key_Up) {
            audioOut.volume = Math.min(1.0, audioOut.volume + 0.05);
            event.accepted = true;
        } else if (event.key === Qt.Key_Down) {
            audioOut.volume = Math.max(0.0, audioOut.volume - 0.05);
            event.accepted = true;
        } else if (event.key === Qt.Key_Home) {
            player.setPosition(0);
            event.accepted = true;
        } else if (event.key === Qt.Key_End && player.duration > 0) {
            player.setPosition(Math.floor(player.duration) - 1);
            event.accepted = true;
        } else if (event.key === Qt.Key_F) {
            root.fullscreenRequested();
            event.accepted = true;
        }
    }

    AudioOutput {
        id: audioOut
        volume: 0.9
    }

    MediaPlayer {
        id: player
        source: root.source
        audioOutput: audioOut
        videoOutput: videoOut
        // Qt 6.4's MediaPlayer has no autoPlay property; start playback once
        // the media finishes loading instead.
        onMediaStatusChanged: {
            if (mediaStatus === MediaPlayer.LoadedMedia && root.autoPlay &&
                playbackState !== MediaPlayer.PlayingState)
                play();
        }
    }

    Rectangle {
        anchors.fill: parent
        color: "#000000"
        radius: 10
        border.width: 1
        border.color: theme.border
        clip: true

        Image {
            visible: root.posterUrl.length > 0 &&
                     player.playbackState !== MediaPlayer.PlayingState
            anchors.fill: parent
            anchors.bottomMargin: 34
            source: visible ? root.posterUrl : ""
            fillMode: Image.PreserveAspectFit
            asynchronous: true
            cache: false
        }

        VideoOutput {
            id: videoOut
            anchors.fill: parent
            anchors.bottomMargin: 34
            fillMode: VideoOutput.PreserveAspectFit
        }

        Rectangle {
            visible: player.mediaStatus === MediaPlayer.LoadingMedia ||
                     player.mediaStatus === MediaPlayer.StalledMedia
            anchors.centerIn: parent
            width: loadingText.implicitWidth + 24
            height: 28
            radius: 14
            color: "#CC000000"
            Text {
                id: loadingText
                anchors.centerIn: parent
                text: player.mediaStatus === MediaPlayer.StalledMedia
                      ? "Buffering…" : "Loading…"
                color: "#FFFFFF"
                font.pixelSize: 11
            }
        }

        Rectangle {
            visible: player.playbackState !== MediaPlayer.PlayingState
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -16
            width: 54
            height: 54
            radius: 27
            color: "#B0000000"
            border.width: 1
            border.color: theme.border
            Text {
                anchors.centerIn: parent
                text: "▶"
                color: theme.text
                font.pixelSize: 22
            }
            Accessible.role: Accessible.Button
            Accessible.name: player.playbackState === MediaPlayer.PlayingState ? "Pause video" : "Play video"
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    root.forceActiveFocus();
                    if (player.playbackState === MediaPlayer.PlayingState)
                        player.pause();
                    else
                        player.play();
                }
            }
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 34
            color: "#AA000000"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 10
                spacing: 8

                Item {
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22
                    Text {
                        anchors.centerIn: parent
                        text: player.playbackState === MediaPlayer.PlayingState ? "❚❚" : "▶"
                        color: theme.text
                        font.pixelSize: 12
                    }
                    Accessible.role: Accessible.Button
                    Accessible.name: player.playbackState === MediaPlayer.PlayingState ? "Pause video" : "Play video"
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            root.forceActiveFocus();
                            if (player.playbackState === MediaPlayer.PlayingState)
                                player.pause();
                            else
                                player.play();
                        }
                    }
                }

                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 16
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        height: 4
                        radius: 2
                        color: "#55FFFFFF"
                        Rectangle {
                            width: parent.width * (player.duration > 0 ? Math.min(1, player.position / player.duration) : 0)
                            height: parent.height
                            radius: 2
                            color: theme.accent
                        }
                    }
                    Accessible.role: Accessible.Slider
                    Accessible.name: "Video position"
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            root.forceActiveFocus();
                            if (player.duration > 0)
                                player.position = (mouseX / width) * player.duration;
                        }
                    }
                }

                Item {
                    visible: root.allowFullscreen
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22
                    Accessible.role: Accessible.Button
                    Accessible.name: "Toggle fullscreen"
                    Text {
                        anchors.centerIn: parent
                        text: "⛶"
                        color: theme.text
                        font.pixelSize: 15
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            root.forceActiveFocus();
                            root.fullscreenRequested();
                        }
                    }
                }

                Text {
                    text: {
                        function fmt(ms) {
                            var s = Math.max(0, Math.floor((ms || 0) / 1000));
                            var m = Math.floor(s / 60);
                            var r = s % 60;
                            return m + ":" + (r < 10 ? "0" : "") + r;
                        }
                        return fmt(player.position) + " / " + fmt(player.duration);
                    }
                    color: theme.text
                    font.pixelSize: 10
                }
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: 10
        color: "transparent"
        border.width: 2
        border.color: theme.accent
        visible: root.activeFocus
        z: 10
    }
}
