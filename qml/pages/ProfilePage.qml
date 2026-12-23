import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"

Item {
    id: root
    objectName: "profilePage"
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: width < 760 || root.mobilePlatform

    function openShareCard() {
        var source = app.createContactCard();
        if (source.length === 0)
            return;
        shareCardDialog.previewSource = source;
        shareCardDialog.open();
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: root.narrow ? 16 : 28
        anchors.rightMargin: root.narrow ? 16 : 28
        anchors.topMargin: root.narrow ? 14 : 22
        title: "Profile"
        subtitle: "Your identity and public profile"
    }

    Flickable {
        id: flick
        anchors.top: header.bottom
        anchors.topMargin: 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.narrow ? 14 : 28
        anchors.rightMargin: root.narrow ? 14 : 28
        anchors.bottomMargin: root.narrow ? 14 : 24
        contentWidth: width
        contentHeight: contentCol.implicitHeight
        clip: true

        ColumnLayout {
            id: contentCol
            width: flick.width
            spacing: 16

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: idCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: idCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 14

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 16

                        Avatar {
                            name: app.profileName
                            pk: app.identityPkHex
                            size: 64
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            spacing: 3
                            Text {
                                Layout.fillWidth: true
                                text: app.profileName.length > 0 ? app.profileName : "Your profile"
                                color: theme.text
                                font.pixelSize: 20
                                font.weight: Font.Bold
                                wrapMode: Text.Wrap
                            }
                            Text {
                                Layout.fillWidth: true
                                text: app.delegatedDevice
                                      ? "Your identity is delegated by your primary device — posts, messages and reactions are signed by this device's key under your root identity."
                                      : "Your identity is an Ed25519 key pair — no phone number, no e-mail, no account provider."
                                color: theme.textMuted
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                        }
                        AppButton {
                            visible: !root.narrow
                            text: "Regenerate"
                            variant: "danger"
                            small: true
                            onClicked: regenDialog.open()
                        }
                    }

                    AppButton {
                        visible: root.narrow
                        Layout.fillWidth: true
                        text: "Regenerate identity"
                        variant: "danger"
                        small: true
                        accessibleName: "Regenerate identity"
                        onClicked: regenDialog.open()
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 16
                        rowSpacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.alignment: Qt.AlignTop
                            spacing: 8

                            Text {
                                text: "Public key"
                                color: theme.textMuted
                                font.pixelSize: 12
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10
                                AppTextField {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    readOnly: true
                                    mono: true
                                    text: app.identityPkHex
                                    accessibleName: "Public key"
                                }
                                AppButton {
                                    text: "Copy"
                                    iconName: "copy"
                                    onClicked: app.copyText(app.identityPkHex)
                                }
                            }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 8
                                AppButton {
                                    text: "Copy link"
                                    iconName: "link"
                                    small: true
                                    accessibleName: "Copy contact link"
                                    onClicked: app.copyText(app.contactQrUri)
                                }
                                AppButton {
                                    text: root.narrow ? "Share card" : "Create contact card"
                                    iconName: "qr"
                                    small: true
                                    variant: "primary"
                                    accessibleName: "Create and share contact card"
                                    onClicked: root.openShareCard()
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "Contact QR contains only your public identity ID. Anyone can scan it to add you as a contact."
                                color: theme.textMuted
                                font.pixelSize: 11
                                wrapMode: Text.Wrap
                            }
                        }

                        Rectangle {
                            Layout.alignment: root.narrow ? Qt.AlignHCenter : Qt.AlignTop
                            Layout.preferredWidth: 204
                            Layout.preferredHeight: 204
                            radius: 12
                            color: "#FFFFFF"
                            border.width: 1
                            border.color: theme.border

                            Image {
                                anchors.fill: parent
                                anchors.margins: 4
                                source: app.contactQrDataUrl
                                sourceSize: Qt.size(512, 512)
                                fillMode: Image.PreserveAspectFit
                                cache: false
                                smooth: true
                                Accessible.role: Accessible.Graphic
                                Accessible.name: "Contact QR code"
                            }
                        }
                    }

                    Text {
                        text: app.delegatedDevice ? "Device key (delegated)" : "Device key"
                        color: theme.textMuted
                        font.pixelSize: 12
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            readOnly: true
                            mono: true
                            text: app.devicePkHex
                            accessibleName: "Device key"
                        }
                        AppButton {
                            text: "Copy"
                            iconName: "copy"
                            onClicked: app.copyText(app.devicePkHex)
                        }
                    }
                    Text {
                        visible: app.deviceCertDaysLeft > 0 && app.deviceCertExpiringSoon
                        Layout.fillWidth: true
                        text: "Device certificate expires in " + app.deviceCertDaysLeft +
                              " day(s) — renew it from the primary device."
                        color: theme.red
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        text: app.ownEndorsementCount > 0
                              ? "Endorsed by " + app.ownEndorsementCount + " of your contacts"
                              : "Not yet endorsed by your contacts — ask a contact to endorse your identity."
                        color: app.ownEndorsementCount > 0 ? theme.green : theme.amber
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: pubCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: pubCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 14

                    Text {
                        text: "Public profile"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Publish your display name and identity so contacts can find you and discover the media you share."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    Text {
                        text: "Display name"
                        color: theme.textMuted
                        font.pixelSize: 12
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        AppTextField {
                            id: nameField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: "How contacts see you"
                            accessibleName: "Display name"
                            maximumLength: 255
                            text: app.profileName
                            onAccepted: app.updateProfileName(text)
                        }
                        AppButton {
                            text: "Save"
                            iconName: "check"
                            onClicked: app.updateProfileName(nameField.text)
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: theme.border
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 14

                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            spacing: 3
                            Text {
                                text: "Published profile"
                                color: theme.text
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "Publish your profile as a signed catalog entry. Contacts receive it through catalog sync, and your profile also advertises your current address on the network."
                                color: theme.textMuted
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                        }
                        AppButton {
                            text: root.narrow
                                  ? (app.profilePublished ? "Republish" : "Publish")
                                  : (app.profilePublished ? "Republish" : "Publish profile")
                            iconName: "share"
                            variant: "primary"
                            accessibleName: app.profilePublished ? "Republish profile" : "Publish profile"
                            onClicked: app.publishProfile()
                        }
                    }

                    Rectangle {
                        visible: app.profilePublished
                        Layout.fillWidth: true
                        implicitHeight: profileEntryCol.implicitHeight + 24
                        radius: 10
                        color: theme.bg
                        border.width: 1
                        border.color: theme.border

                        ColumnLayout {
                            id: profileEntryCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 12
                            spacing: 8

                            RowLayout {
                                spacing: 8
                                Icon { name: "check"; size: 14; color: theme.green }
                                Text {
                                    text: "Profile is shared"
                                    color: theme.green
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                }
                            }
                            TextEdit {
                                Layout.fillWidth: true
                                readOnly: true
                                selectByMouse: true
                                Accessible.role: Accessible.EditableText
                                Accessible.name: "Profile entry id"
                                text: app.profileEntryId
                                color: theme.text
                                font.family: "monospace"
                                font.pixelSize: 11
                                wrapMode: TextEdit.WrapAnywhere
                                Layout.preferredHeight: 40
                            }
                            AppButton {
                                text: "Copy profile entry id"
                                iconName: "copy"
                                small: true
                                onClicked: app.copyText(app.profileEntryId)
                            }
                        }
                    }

                    Text {
                        visible: !app.profilePublished
                        text: "Not published yet."
                        color: theme.textMuted
                        font.pixelSize: 12
                    }
                }
            }
        }
    }

    Connections {
        target: app
        function onProfileNameChanged() {
            if (!nameField.activeFocus)
                nameField.text = app.profileName;
        }
    }

    Dialog {
        id: shareCardDialog
        objectName: "shareCardDialog"
        property string previewSource: ""
        width: Math.min(460, Overlay.overlay ? Overlay.overlay.width - 28 : 460)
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

        contentItem: ColumnLayout {
            spacing: 12

            Text {
                text: "Contact card"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            Text {
                Layout.fillWidth: true
                text: "This image contains your display name, public identity ID and contact QR code. Share it as a post or file on any channel."
                color: theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Rectangle {
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: Math.min(320, shareCardDialog.width - 44)
                Layout.preferredHeight: Math.min(320, shareCardDialog.width - 44) * 1.25
                radius: 12
                color: theme.bg
                border.width: 1
                border.color: theme.border

                Image {
                    anchors.fill: parent
                    anchors.margins: 4
                    source: shareCardDialog.previewSource
                    fillMode: Image.PreserveAspectFit
                    cache: false
                    Accessible.role: Accessible.Graphic
                    Accessible.name: "Contact card preview"
                }
            }
            Text {
                visible: !app.profilePublished
                Layout.fillWidth: true
                text: "Your profile is not published yet. Publish it so recipients see this name as a verified profile."
                color: theme.amber
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                AppButton {
                    text: "Close"
                    variant: "ghost"
                    onClicked: shareCardDialog.close()
                }
                AppButton {
                    visible: !root.mobilePlatform
                    text: "Save image"
                    iconName: "download"
                    variant: "primary"
                    onClicked: cardSaveDialog.open()
                }
                AppButton {
                    visible: root.mobilePlatform
                    text: "Share image"
                    iconName: "share"
                    variant: "primary"
                    onClicked: app.shareContactCard()
                }
            }
        }
    }

    FileDialog {
        id: cardSaveDialog
        title: "Save contact card"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "png"
        nameFilters: ["PNG image (*.png)"]
        onAccepted: app.saveContactCardTo(selectedFile)
    }

    Dialog {
        id: regenDialog
        objectName: "regenerateDialog"
        width: Math.min(420, Overlay.overlay ? Overlay.overlay.width - 28 : 420)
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

        contentItem: ColumnLayout {
            spacing: 14

            Text {
                text: "Regenerate identity?"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
            }
            Text {
                Layout.fillWidth: true
                text: "This creates a new key pair and a new public key. Your old identity will be lost and contacts will need to add you again."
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
                    onClicked: regenDialog.close()
                }
                AppButton {
                    text: "Regenerate"
                    variant: "danger"
                    onClicked: {
                        regenDialog.close();
                        app.regenerateIdentity();
                    }
                }
            }
        }
    }
}
