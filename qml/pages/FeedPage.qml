import QtQuick
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "Feed"
        subtitle: "Media shared by your contacts"

        AppButton {
            text: "Share a file"
            iconName: "plus"
            variant: "primary"
            onClicked: shareDialog.open()
        }
    }

    Item {
        anchors.top: header.bottom
        anchors.topMargin: 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.bottomMargin: 24

        ListView {
            id: list
            anchors.fill: parent
            visible: feed.count > 0
            clip: true
            spacing: 12
            model: feed

            delegate: Rectangle {
                id: delegateRoot
                width: list.width
                height: 88
                radius: 12
                color: theme.surface
                border.width: 1
                border.color: theme.border

                readonly property bool inTransfers: {
                    var c = torrents.count;
                    return torrents.contains(model.infohash);
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 14

                    Rectangle {
                        width: 56
                        height: 56
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border
                        Text {
                            anchors.centerIn: parent
                            text: model.extension.length > 0 ? model.extension : "FILE"
                            color: theme.accent
                            font.pixelSize: model.extension.length > 3 ? 10 : 12
                            font.weight: Font.Bold
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 5

                        Text {
                            Layout.fillWidth: true
                            text: model.name
                            color: theme.text
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                        RowLayout {
                            spacing: 8
                            Avatar {
                                name: model.senderName
                                pk: model.senderPkHex
                                size: 20
                            }
                            Text {
                                text: model.senderName
                                color: theme.textMuted
                                font.pixelSize: 12
                            }
                            Text {
                                text: "·"
                                color: theme.border
                                font.pixelSize: 12
                            }
                            Text {
                                text: model.sizeText
                                color: theme.textMuted
                                font.pixelSize: 12
                            }
                        }
                    }

                    AppButton {
                        text: delegateRoot.inTransfers ? "In Transfers" : "Download"
                        iconName: delegateRoot.inTransfers ? "check" : "download"
                        variant: delegateRoot.inTransfers ? "secondary" : "primary"
                        enabled: !delegateRoot.inTransfers
                        onClicked: app.downloadFromFeed(model.infohash)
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
            subtitle: "When your contacts share files, they will appear here. Add people to get started, or share something of your own."
        }
    }

    ShareDialog {
        id: shareDialog
        objectName: "shareDialog"
    }
}
