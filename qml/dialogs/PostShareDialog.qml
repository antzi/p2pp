import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    objectName: "postShareDialog"

    property string postId: ""
    property var info: ({})

    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"

    width: Math.min(540, Overlay.overlay ? Overlay.overlay.width - 28 : 540)
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 22
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: "#99000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    function openFor(id) {
        postId = id || "";
        info = app.postShareInfo(postId);
        open();
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: "Share post"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            AppButton {
                iconName: "close"
                variant: "ghost"
                small: true
                accessibleName: "Close share post dialog"
                onClicked: root.close()
            }
        }

        Text {
            visible: !root.info.shareable
            Layout.fillWidth: true
            text: root.info.reason || "Restricted-audience posts cannot be shared outside Peeria."
            color: theme.amber
            font.pixelSize: 12
            wrapMode: Text.Wrap
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }

        ColumnLayout {
            visible: root.info.shareable === true
            Layout.fillWidth: true
            spacing: 10

            Text {
                Layout.fillWidth: true
                text: "Share this post outside Peeria using a preview card or portable text. Only already-cached thumbnails are used; original media files are not shared and nothing is fetched automatically."
                color: theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: sharePreview.implicitHeight + 20
                radius: 10
                color: theme.surfaceAlt
                border.width: 1
                border.color: theme.border

                Text {
                    id: sharePreview
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 10
                    text: root.info.shareText || ""
                    color: theme.text
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    maximumLineCount: 8
                    elide: Text.ElideRight
                    Accessible.role: Accessible.StaticText
                    Accessible.name: "Post share text preview"
                }
            }
            Text {
                Layout.fillWidth: true
                text: "The shared text and card automatically include a link to download Peeria (" +
                      String(root.info.downloadUrl || "https://peeria.social/download") + ")."
                color: theme.textMuted
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    text: "Copy text & link"
                    iconName: "copy"
                    variant: "primary"
                    small: true
                    keepText: true
                    accessibleName: "Copy post share text and link"
                    onClicked: app.copyPostShareText(root.postId)
                }
                AppButton {
                    text: root.mobilePlatform ? "Share post card" : "Save post card…"
                    iconName: "share"
                    small: true
                    keepText: true
                    accessibleName: root.mobilePlatform
                                    ? "Share post card through another app"
                                    : "Save post share card image"
                    onClicked: app.sharePostCard(root.postId)
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Item { Layout.fillWidth: true }
            AppButton {
                text: "Close"
                variant: "ghost"
                small: true
                onClicked: root.close()
            }
        }
    }
}
