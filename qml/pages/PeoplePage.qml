import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    signal messageRequested(string pkHex)

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "People"
        subtitle: "Your contacts and their sharing settings"

        AppButton {
            text: "Add person"
            iconName: "plus"
            variant: "primary"
            onClicked: contactDialog.openForAdd()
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
            visible: contacts.count > 0
            clip: true
            spacing: 10
            model: contacts

            delegate: Rectangle {
                width: list.width
                height: 76
                radius: 12
                color: theme.surface
                border.width: 1
                border.color: theme.border

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 12

                    Avatar {
                        name: model.displayName
                        pk: model.pkHex
                        size: 42
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        RowLayout {
                            spacing: 8
                            Text {
                                text: model.displayName
                                color: theme.text
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Rectangle {
                                visible: model.autoDownload
                                width: autoLabel.implicitWidth + 16
                                height: 18
                                radius: 9
                                color: theme.accentSoft
                                Text {
                                    id: autoLabel
                                    anchors.centerIn: parent
                                    text: "Auto-download"
                                    color: theme.accent
                                    font.pixelSize: 10
                                    font.weight: Font.DemiBold
                                }
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: model.pkHex
                            color: theme.textMuted
                            font.pixelSize: 11
                            font.family: "monospace"
                            elide: Text.ElideMiddle
                            maximumLineCount: 1
                        }
                    }

                    AppButton {
                        text: "Message"
                        iconName: "messages"
                        small: true
                        onClicked: root.messageRequested(model.pkHex)
                    }
                    AppButton {
                        text: "Edit"
                        iconName: "edit"
                        small: true
                        onClicked: contactDialog.openForEdit(model.pkHex, model.name, model.autoDownload)
                    }
                    AppButton {
                        text: "Remove"
                        iconName: "trash"
                        small: true
                        variant: "danger"
                        onClicked: {
                            removeDialog.targetPk = model.pkHex;
                            removeDialog.targetName = model.displayName;
                            removeDialog.open();
                        }
                    }
                }
            }
        }

        EmptyState {
            visible: contacts.count === 0
            anchors.centerIn: parent
            width: parent.width
            iconName: "people"
            title: "No people yet"
            subtitle: "Add a contact by their public key to exchange media and messages with them."
        }
    }

    ContactDialog {
        id: contactDialog
        objectName: "contactDialog"
    }

    Dialog {
        id: removeDialog
        objectName: "removeDialog"
        width: 420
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

        property string targetPk: ""
        property string targetName: ""

        contentItem: ColumnLayout {
            spacing: 14

            Text {
                text: "Remove person?"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
            }
            Text {
                Layout.fillWidth: true
                text: "Remove " + removeDialog.targetName + " from your contacts? Your shared files and messages stay on this device."
                color: theme.textMuted
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.topMargin: 2
                Item { Layout.fillWidth: true }
                AppButton {
                    text: "Cancel"
                    variant: "ghost"
                    onClicked: removeDialog.close()
                }
                AppButton {
                    text: "Remove"
                    iconName: "trash"
                    variant: "danger"
                    onClicked: {
                        app.removeContact(removeDialog.targetPk);
                        removeDialog.close();
                    }
                }
            }
        }
    }
}
