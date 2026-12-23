import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import QtMultimedia

/* Fullscreen-capable media overlay used for resolved platform videos,
   direct media links and fullscreen playback of shared videos. */
Rectangle {
    id: root
    property var hostWindow: null
    property string source: ""
    property string title: "Video"
    property string mediaKind: "video"
    property string posterUrl: ""
    property bool isFullscreen: false

    visible: false
    anchors.fill: parent
    z: 1000
    color: "#E6000000"
    focus: true
    activeFocusOnTab: true

    Accessible.role: Accessible.Dialog
    Accessible.name: "Media player: " + title

    function openMedia(src, name, kind, poster) {
        source = src || "";
        title = (name && name.length > 0) ? name : "Media";
        mediaKind = (kind && kind.length > 0) ? kind : "video";
        posterUrl = poster || "";
        visible = true;
        root.forceActiveFocus();
    }

    function toggleFullscreen() {
        if (!hostWindow)
            return;
        isFullscreen = !isFullscreen;
        hostWindow.visibility = isFullscreen ? Window.FullScreen : Window.Windowed;
    }

    function close() {
        if (isFullscreen && hostWindow) {
            hostWindow.visibility = Window.Windowed;
            isFullscreen = false;
        }
        visible = false;
        source = "";
    }

    Shortcut {
        sequence: "Escape"
        enabled: root.visible
        onActivated: root.close()
    }
    Shortcut {
        sequence: "F"
        enabled: root.visible
        onActivated: root.toggleFullscreen()
    }

    Rectangle {
        anchors.fill: parent
        color: "#F20D1117"

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: root.title
                    color: "#FFFFFF"
                    font.pixelSize: 17
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    maximumLineCount: 1
                }
                AppButton {
                    text: root.isFullscreen ? "Exit fullscreen" : "Fullscreen"
                    accessibleName: "Toggle fullscreen"
                    small: true
                    variant: "ghost"
                    onClicked: root.toggleFullscreen()
                }
                AppButton {
                    text: "Close"
                    accessibleName: "Close media player"
                    iconName: "close"
                    small: true
                    variant: "ghost"
                    onClicked: root.close()
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                VideoPlayer {
                    visible: root.mediaKind !== "audio"
                    anchors.fill: parent
                    source: root.mediaKind === "audio" ? "" : root.source
                    posterUrl: root.posterUrl
                    name: root.title
                    autoPlay: root.mediaKind !== "audio"
                    allowFullscreen: true
                    accessibleName: root.title
                    onFullscreenRequested: root.toggleFullscreen()
                }

                AudioPlayer {
                    visible: root.mediaKind === "audio"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    source: root.mediaKind === "audio" ? root.source : ""
                    name: root.title
                    autoPlay: root.mediaKind === "audio"
                    accessibleName: root.title
                }
            }
        }
    }
}
