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
            Accessible.role: Accessible.List
            Accessible.name: "Contacts"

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
                                visible: model.endorsedByMe
                                width: endorsedLabel.implicitWidth + 16
                                height: 18
                                radius: 9
                                color: theme.accentSoft
                                Text {
                                    id: endorsedLabel
                                    anchors.centerIn: parent
                                    text: "You endorsed"
                                    color: theme.accent
                                    font.pixelSize: 10
                                    font.weight: Font.DemiBold
                                }
                            }
                            Rectangle {
                                visible: !model.endorsedByMe && model.endorsementCount > 0
                                width: trustedEndorsementLabel.implicitWidth + 16
                                height: 18
                                radius: 9
                                color: theme.accentSoft
                                Text {
                                    id: trustedEndorsementLabel
                                    anchors.centerIn: parent
                                    text: "Endorsed by " + model.endorsementCount + " contact(s)"
                                    color: theme.accent
                                    font.pixelSize: 10
                                    font.weight: Font.DemiBold
                                }
                            }
                            Rectangle {
                                visible: !model.endorsedByMe && model.endorsementCount === 0
                                width: unendorsedLabel.implicitWidth + 16
                                height: 18
                                radius: 9
                                color: theme.surfaceAlt
                                border.width: 1
                                border.color: theme.amber
                                Text {
                                    id: unendorsedLabel
                                    anchors.centerIn: parent
                                    text: "Unendorsed"
                                    color: theme.amber
                                    font.pixelSize: 10
                                    font.weight: Font.DemiBold
                                }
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
                        text: "Endorse"
                        iconName: "check"
                        small: true
                        onClicked: endorseDialog.openFor(model.pkHex, model.displayName,
                                                         model.ownEndorsementId)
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

    Dialog {
        id: endorseDialog
        objectName: "endorseDialog"
        width: 460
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
        property string ownEndorsementId: ""

        function openFor(pk, name, ownId) {
            targetPk = pk;
            targetName = name;
            ownEndorsementId = ownId || "";
            nameField.text = "";
            roleField.text = "";
            noteField.text = "";
            open();
        }

        contentItem: ColumnLayout {
            spacing: 12

            Text {
                text: "Endorse " + endorseDialog.targetName
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            Text {
                Layout.fillWidth: true
                text: "Signs an identity_verified claim for this stable identity. Claims are shown relative to your contacts' trust graph; only you can withdraw it."
                color: theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            AppTextField {
                id: nameField
                Layout.fillWidth: true
                placeholderText: "Name claim (optional)"
                accessibleName: "Name claim"
                maximumLength: 255
            }
            AppTextField {
                id: roleField
                Layout.fillWidth: true
                placeholderText: "Role claim (optional)"
                accessibleName: "Role claim"
                maximumLength: 255
            }
            AppTextField {
                id: noteField
                Layout.fillWidth: true
                placeholderText: "Note (optional)"
                accessibleName: "Endorsement note"
                maximumLength: 511
            }
            RowLayout {
                Layout.topMargin: 4
                AppButton {
                    visible: endorseDialog.ownEndorsementId.length > 0
                    text: "Withdraw"
                    variant: "danger"
                    onClicked: {
                        app.withdrawEndorsement(endorseDialog.ownEndorsementId);
                        endorseDialog.close();
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    text: "Cancel"
                    variant: "ghost"
                    onClicked: endorseDialog.close()
                }
                AppButton {
                    text: "Sign endorsement"
                    iconName: "check"
                    variant: "primary"
                    onClicked: {
                        app.createEndorsement(endorseDialog.targetPk,
                                              nameField.text,
                                              roleField.text,
                                              noteField.text);
                        endorseDialog.close();
                    }
                }
            }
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
                Accessible.role: Accessible.Heading
                Accessible.name: text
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
