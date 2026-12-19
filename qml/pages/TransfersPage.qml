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
        title: "Transfers"
        subtitle: torrents.count === 0 ? "Downloads and files you share"
                  : torrents.count + (torrents.count === 1 ? " item" : " items")

        AppButton {
            text: "Add magnet"
            iconName: "plus"
            variant: "primary"
            onClicked: addDialog.open()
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
            id: transfersList
            anchors.fill: parent
            visible: torrents.count > 0
            clip: true
            spacing: 10
            model: torrents

            delegate: Rectangle {
                width: transfersList.width
                height: 104
                radius: 12
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Rectangle {
                            width: 34
                            height: 34
                            radius: 9
                            color: theme.surfaceAlt
                            border.width: 1
                            border.color: theme.border
                            Icon {
                                anchors.centerIn: parent
                                name: model.statusKind === "seeding" ? "upload" : "download"
                                size: 16
                                color: model.statusKind === "seeding" ? theme.green : theme.blue
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1
                            Text {
                                Layout.fillWidth: true
                                text: model.name
                                color: theme.text
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            Text {
                                text: model.infohash.length === 64
                                      ? "Catalog collection · " + model.infohash.substring(0, 12) + "…"
                                      : model.infohash.substring(0, 12) + "…"
                                color: theme.textMuted
                                font.pixelSize: 10
                                font.family: "monospace"
                            }
                        }

                        Rectangle {
                            visible: model.pinned
                            width: pinnedText.implicitWidth + 16
                            height: 22
                            radius: 11
                            color: theme.accentSoft
                            border.width: 1
                            border.color: "#1E5E59"
                            Text {
                                id: pinnedText
                                anchors.centerIn: parent
                                text: "Pinned"
                                color: theme.accent
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                            }
                        }

                        Rectangle {
                            width: statusText.implicitWidth + 16
                            height: 22
                            radius: 11
                            color: model.statusKind === "seeding" ? "#12351F"
                                   : (model.statusKind === "stalled" ? "#3A2E12"
                                   : (model.statusKind === "complete" ? theme.accentSoft : "#132B4A"))
                            Text {
                                id: statusText
                                anchors.centerIn: parent
                                text: model.statusText
                                color: model.statusKind === "seeding" ? theme.green
                                       : (model.statusKind === "stalled" ? theme.amber
                                       : (model.statusKind === "complete" ? theme.accent : theme.blue))
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                        }

                        AppButton {
                            iconName: "check"
                            variant: model.pinned ? "primary" : "secondary"
                            small: true
                            text: model.pinned ? "Unpin" : "Pin"
                            onClicked: app.setTorrentPinned(model.infohash, !model.pinned)
                        }
                        AppButton {
                            visible: model.infohash.length !== 64
                            iconName: "trash"
                            variant: "ghost"
                            small: true
                            text: ""
                            onClicked: {
                                if (model.pinned) {
                                    app.showToast("Unpin this transfer before removing it");
                                } else {
                                    app.removeTorrent(model.infohash);
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 6
                        radius: 3
                        color: theme.surfaceAlt

                        Rectangle {
                            width: parent.width * Math.max(0, Math.min(1, model.progress))
                            height: parent.height
                            radius: 3
                            color: model.statusKind === "seeding" ? theme.green
                                   : (model.statusKind === "stalled" ? theme.amber : theme.blue)
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Text {
                            text: model.progressPercent + "%"
                            color: theme.text
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: model.sizeText
                            color: theme.textMuted
                            font.pixelSize: 11
                        }
                        Item { Layout.fillWidth: true }
                        Text {
                            text: "Held by " + Math.max(0, model.availability) +
                                  (model.availability === 1 ? " node" : " nodes") +
                                  " · " + model.peers + (model.peers === 1 ? " peer" : " peers")
                            color: theme.textMuted
                            font.pixelSize: 11
                        }
                        Text {
                            visible: model.uploaded > 0
                            text: model.uploadedText + " uploaded"
                            color: theme.textMuted
                            font.pixelSize: 11
                        }
                    }
                }
            }
        }

        EmptyState {
            visible: torrents.count === 0
            anchors.centerIn: parent
            width: parent.width
            iconName: "transfers"
            title: "No transfers yet"
            subtitle: "Share a file from the Feed or add a magnet link to start downloading."
        }
    }

    AddDownloadDialog {
        id: addDialog
        objectName: "addDownloadDialog"
    }
}
