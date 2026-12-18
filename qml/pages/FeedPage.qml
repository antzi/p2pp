import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"

Item {
    id: root
    property string attachedPath: ""
    property string attachedName: ""

    function urlToPath(u) {
        var s = u.toString();
        if (s.indexOf("file://") === 0)
            return decodeURIComponent(s.substring(7));
        return s;
    }

    function fileNameFromPath(p) {
        var s = p.replace(/\\/g, "/");
        var idx = s.lastIndexOf("/");
        return idx >= 0 ? s.substring(idx + 1) : s;
    }

    function formatTimestamp(ts) {
        if (!ts) return "Just now";
        return Qt.formatDateTime(new Date(Number(ts) * 1000), "MMM d, hh:mm");
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "Feed"
        subtitle: "Posts and media shared by your people"
    }

    Rectangle {
        id: composerCard
        anchors.top: header.bottom
        anchors.topMargin: 14
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        implicitHeight: compCol.implicitHeight + 32
        radius: 14
        color: theme.surface
        border.width: 1
        border.color: theme.border

        ColumnLayout {
            id: compCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 16
            spacing: 10

            Text {
                text: "Share a post"
                color: theme.text
                font.pixelSize: 15
                font.weight: Font.DemiBold
            }

            TextArea {
                id: postText
                Layout.fillWidth: true
                implicitHeight: 66
                placeholderText: "Share something with your contacts…"
                placeholderTextColor: theme.textMuted
                color: theme.text
                selectionColor: theme.accent
                selectedTextColor: theme.onAccent
                font.pixelSize: 13
                wrapMode: TextEdit.Wrap
                leftPadding: 12
                rightPadding: 12
                topPadding: 10
                bottomPadding: 10
                background: Rectangle {
                    radius: 10
                    color: theme.surfaceAlt
                    border.width: 1
                    border.color: postText.activeFocus ? theme.accent : theme.border
                    Behavior on border.color { ColorAnimation { duration: 100 } }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    text: "Attach media"
                    iconName: "plus"
                    onClicked: attachDialog.open()
                }

                Rectangle {
                    visible: root.attachedPath.length > 0
                    height: 30
                    radius: 15
                    color: theme.accentSoft
                    border.width: 1
                    border.color: "#1E5E59"
                    implicitWidth: attachRow.implicitWidth + 20

                    RowLayout {
                        id: attachRow
                        anchors.centerIn: parent
                        spacing: 6
                        Text {
                            text: root.attachedName.length > 0 ? root.attachedName : "media"
                            color: theme.accent
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: "✕"
                            color: theme.textMuted
                            font.pixelSize: 12
                            MouseArea {
                                anchors.fill: parent
                                anchors.margins: -4
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    root.attachedPath = "";
                                    root.attachedName = "";
                                }
                            }
                        }
                    }
                }

                Item { Layout.fillWidth: true }

                AppButton {
                    text: "Post"
                    iconName: "send"
                    variant: "primary"
                    enabled: postText.text.trim().length > 0 || root.attachedPath.length > 0
                    onClicked: app.createPost(postText.text, root.attachedPath, root.attachedName)
                }
            }

            Text {
                Layout.fillWidth: true
                text: "Text, images, videos and audio become one post. Media files are seeded independently so contacts can preview, zoom and play them right in their feed."
                color: theme.textMuted
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
        }
    }

    Item {
        anchors.top: composerCard.bottom
        anchors.topMargin: 14
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.bottomMargin: 24

        ListView {
            id: feedList
            anchors.fill: parent
            visible: feed.count > 0
            clip: true
            spacing: 14
            model: feed

            delegate: Rectangle {
                id: postCard
                readonly property string authorPk: model.authorPk
                readonly property var postMedia: model.media || []
                width: feedList.width
                height: postCol.implicitHeight + 32
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: postCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 16
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Avatar {
                            name: model.authorName
                            pk: model.authorPk
                            size: 38
                        }
                        ColumnLayout {
                            spacing: 1
                            RowLayout {
                                spacing: 6
                                Text {
                                    text: model.authorName
                                    color: theme.text
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                }
                                Rectangle {
                                    visible: model.selfPost
                                    width: selfTxt.implicitWidth + 14
                                    height: 18
                                    radius: 9
                                    color: theme.accentSoft
                                    Text {
                                        id: selfTxt
                                        anchors.centerIn: parent
                                        text: "Your post"
                                        color: theme.accent
                                        font.pixelSize: 10
                                        font.weight: Font.DemiBold
                                    }
                                }
                            }
                            Text {
                                text: root.formatTimestamp(model.timestamp) +
                                      ((model.title && model.text) ? " · " + model.title : "")
                                color: theme.textMuted
                                font.pixelSize: 11
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }

                    Text {
                        visible: (model.text || "").length > 0
                        Layout.fillWidth: true
                        text: model.text || ""
                        color: theme.text
                        font.pixelSize: 14
                        wrapMode: Text.Wrap
                        lineHeight: 1.25
                        textFormat: Text.PlainText
                    }

                    GridLayout {
                        visible: postCard.postMedia.length > 0
                        Layout.fillWidth: true
                        columns: postCard.postMedia.length > 1 ? 2 : 1
                        columnSpacing: 8
                        rowSpacing: 8

                        Repeater {
                            model: postCard.postMedia
                            delegate: MediaView {
                                Layout.fillWidth: true
                                media: modelData
                                senderPk: postCard.authorPk
                                onOpenImage: function(src, name) {
                                    imageViewer.show(src, name);
                                }
                            }
                        }
                    }
                }
            }
        }

        EmptyState {
            visible: feed.count === 0
            anchors.centerIn: parent
            width: parent.width
            iconName: "feed"
            title: "Your feed is quiet"
            subtitle: "Share a post above with text, images, video or audio. Media your contacts share will appear here as posts with previews."
        }
    }

    FileDialog {
        id: attachDialog
        title: "Attach media to post"
        onAccepted: {
            root.attachedPath = root.urlToPath(selectedFile);
            root.attachedName = root.fileNameFromPath(root.attachedPath);
        }
    }

    ImageViewer {
        id: imageViewer
    }

    Connections {
        target: app
        function onPostShared() {
            postText.text = "";
            root.attachedPath = "";
            root.attachedName = "";
        }
    }
}
