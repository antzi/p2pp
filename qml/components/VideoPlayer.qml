import QtQuick
import QtQuick.Layouts
import QtMultimedia

Item {
    id: root
    property string source: ""
    property string name: ""
    implicitHeight: 210
    implicitWidth: 320

    Rectangle {
        anchors.fill: parent
        color: "#000000"
        radius: 10
        border.width: 1
        border.color: theme.border
        clip: true

        Video {
            id: video
            anchors.fill: parent
            anchors.bottomMargin: 34
            source: root.source
            fillMode: VideoOutput.PreserveAspectFit
            autoPlay: false
        }

        Rectangle {
            visible: video.playbackState !== MediaPlayer.PlayingState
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
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: video.play()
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
                        text: video.playbackState === MediaPlayer.PlayingState ? "❚❚" : "▶"
                        color: theme.text
                        font.pixelSize: 12
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (video.playbackState === MediaPlayer.PlayingState)
                                video.pause();
                            else
                                video.play();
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
                            width: parent.width * (video.duration > 0 ? Math.min(1, video.position / video.duration) : 0)
                            height: parent.height
                            radius: 2
                            color: theme.accent
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (video.duration > 0)
                                video.seek((mouseX / width) * video.duration);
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
                        return fmt(video.position) + " / " + fmt(video.duration);
                    }
                    color: theme.text
                    font.pixelSize: 10
                }
            }
        }
    }
}
