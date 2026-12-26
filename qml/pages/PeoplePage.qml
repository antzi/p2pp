import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    signal messageRequested(string pkHex)
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: width < 760 || root.mobilePlatform

    function openContactFromQr(pkHex) {
        contactDialog.openForAdd(pkHex, "");
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: root.narrow ? 16 : 28
        anchors.rightMargin: root.narrow ? 16 : 28
        anchors.topMargin: root.narrow ? 14 : 22
        title: "People"
        subtitle: root.narrow ? "Contacts and sharing"
                            : "Your contacts and their sharing settings"

        AppButton {
            visible: root.mobilePlatform
            text: root.narrow ? "Scan" : "Scan QR"
            iconName: "scan"
            accessibleName: "Scan contact QR code"
            onClicked: app.scanQrCode("contact")
        }
        AppButton {
            text: root.narrow ? "Add" : "Add person"
            iconName: "plus"
            variant: "primary"
            accessibleName: "Add person"
            onClicked: contactDialog.openForAdd()
        }
    }

    ColumnLayout {
        anchors.top: header.bottom
        anchors.topMargin: root.narrow ? 12 : 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.narrow ? 14 : 28
        anchors.rightMargin: root.narrow ? 14 : 28
        anchors.bottomMargin: root.narrow ? 14 : 24
        spacing: 12

        Rectangle {
            id: sharesCard
            visible: contactShares.count > 0
            Layout.fillWidth: true
            Layout.preferredHeight: sharesCol.implicitHeight + 28
            radius: 14
            color: theme.surface
            border.width: 1
            border.color: theme.border

            ColumnLayout {
                id: sharesCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 14
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: "Shared contacts"
                        color: theme.text
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: contactShares.count
                        color: theme.textMuted
                        font.pixelSize: 12
                    }
                    Item { Layout.fillWidth: true }
                    InfoTip {
                        text: "Profiles your contacts shared with you. Names come from the subject's signed profile entry; adding is always manual."
                    }
                }

                ListView {
                    id: shareList
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(contentHeight, root.narrow ? 380 : 250)
                    interactive: contentHeight > height
                    clip: true
                    spacing: 8
                    model: contactShares
                    Accessible.role: Accessible.List
                    Accessible.name: "Shared contacts"

                    delegate: Rectangle {
                        width: shareList.width
                        height: shareDelegateCol.implicitHeight + 20
                        radius: 10
                        color: theme.bg
                        border.width: 1
                        border.color: theme.border

                        ColumnLayout {
                            id: shareDelegateCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 8

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10

                                Avatar {
                                    name: model.subjectName
                                    pk: model.subjectPk
                                    size: 36
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    spacing: 2

                                    Flow {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: 6

                                        Text {
                                            width: Math.min(implicitWidth,
                                                            parent ? parent.width : implicitWidth)
                                            text: model.subjectName
                                            color: theme.text
                                            font.pixelSize: 13
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                        }
                                        Rectangle {
                                            visible: model.trusted
                                            width: trustedShareLabel.implicitWidth + 12
                                            height: 17
                                            radius: 8
                                            color: theme.accentSoft
                                            Text {
                                                id: trustedShareLabel
                                                anchors.centerIn: parent
                                                text: "Trusted contact"
                                                color: theme.accent
                                                font.pixelSize: 9
                                                font.weight: Font.DemiBold
                                            }
                                        }
                                        Rectangle {
                                            visible: !model.isSelf && !model.trusted
                                            width: otherShareLabel.implicitWidth + 12
                                            height: 17
                                            radius: 8
                                            color: theme.surfaceAlt
                                            border.width: 1
                                            border.color: theme.amber
                                            Text {
                                                id: otherShareLabel
                                                anchors.centerIn: parent
                                                text: model.fromContact ? "Contact (fork warning)" : "Other key"
                                                color: theme.amber
                                                font.pixelSize: 9
                                                font.weight: Font.DemiBold
                                            }
                                        }
                                        Rectangle {
                                            visible: model.subjectForkWarning
                                            width: forkShareLabel.implicitWidth + 12
                                            height: 17
                                            radius: 8
                                            color: theme.surfaceAlt
                                            border.width: 1
                                            border.color: theme.red
                                            Text {
                                                id: forkShareLabel
                                                anchors.centerIn: parent
                                                text: "Fork warning"
                                                color: theme.red
                                                font.pixelSize: 9
                                                font.weight: Font.DemiBold
                                            }
                                        }
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: model.isSelf
                                              ? "Shared by you"
                                              : "Shared by " + model.sharerName
                                        color: theme.textMuted
                                        font.pixelSize: 11
                                        elide: Text.ElideMiddle
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: model.subjectPk
                                        color: theme.textMuted
                                        font.pixelSize: 10
                                        font.family: "monospace"
                                        elide: Text.ElideMiddle
                                        maximumLineCount: 1
                                    }
                                    Text {
                                        visible: model.note.length > 0
                                        Layout.fillWidth: true
                                        text: model.note
                                        color: theme.text
                                        font.pixelSize: 12
                                        wrapMode: Text.Wrap
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: (model.profileEntryKnown
                                               ? "Signed profile verified"
                                               : "Profile entry pending")
                                              + (model.deviceDirectoryKnown
                                                 ? " · " + model.deviceCount +
                                                   " device(s) directory"
                                                 : "")
                                              + (model.via.length > 0
                                                 ? " · re-shared" : "")
                                        color: model.profileEntryKnown
                                               ? theme.green : theme.amber
                                        font.pixelSize: 10
                                        wrapMode: Text.Wrap
                                    }
                                }
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: 8

                                AppButton {
                                    visible: !model.isSelf && !model.subjectIsContact
                                    text: "Add person"
                                    iconName: "plus"
                                    variant: "primary"
                                    small: true
                                    accessibleName: "Add shared contact"
                                    onClicked: contactDialog.openForAdd(
                                        model.subjectPk, model.subjectName)
                                }
                                AppButton {
                                    visible: model.subjectIsContact
                                    text: "Message"
                                    iconName: "messages"
                                    small: true
                                    onClicked: root.messageRequested(model.subjectPk)
                                }
                                AppButton {
                                    visible: !model.isSelf
                                    text: "Share"
                                    iconName: "share"
                                    small: true
                                    accessibleName: "Re-share contact"
                                    onClicked: shareDialog.openFor(
                                        model.subjectPk, model.subjectName,
                                        model.profileEntryId, model.shareId,
                                        true)
                                }
                                AppButton {
                                    visible: model.isSelf
                                    text: "Remove"
                                    variant: "danger"
                                    small: true
                                    accessibleName: "Remove contact share"
                                    onClicked: app.dismissContactShare(model.shareId)
                                }
                                AppButton {
                                    visible: !model.isSelf
                                    text: "Hide"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Hide shared contact"
                                    onClicked: app.dismissContactShare(model.shareId)
                                }
                            }
                        }
                    }
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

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
                    height: contactCol.implicitHeight + 24
                    radius: 12
                    color: theme.surface
                    border.width: 1
                    border.color: theme.border

                    ColumnLayout {
                        id: contactCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 12
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            Avatar {
                                name: model.displayName
                                pk: model.pkHex
                                size: 42
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 4

                                Flow {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    spacing: 8

                                    Text {
                                        width: Math.min(implicitWidth,
                                                        parent ? parent.width : implicitWidth)
                                        text: model.displayName
                                        color: theme.text
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                        maximumLineCount: 1
                                    }
                                    Rectangle {
                                        readonly property string relationLabel: app.policyRevision >= 0
                                            ? app.peerRelationLabel(model.pkHex) : ""
                                        visible: relationLabel.length > 0 &&
                                                 relationLabel !== "No relation" &&
                                                 relationLabel !== "Following"
                                        width: relationPill.implicitWidth + 16
                                        height: 18
                                        radius: 9
                                        color: theme.surfaceAlt
                                        border.width: 1
                                        border.color: theme.border
                                        Text {
                                            id: relationPill
                                            anchors.centerIn: parent
                                            text: parent.relationLabel
                                            color: theme.textMuted
                                            font.pixelSize: 10
                                            font.weight: Font.DemiBold
                                        }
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
                                Text {
                                    visible: model.endorsementCount > 0 &&
                                             model.endorserNames.length > 0
                                    Layout.fillWidth: true
                                    text: "Endorsed by " + model.endorserNames
                                    color: theme.textMuted
                                    font.pixelSize: 11
                                    wrapMode: Text.Wrap
                                    Accessible.role: Accessible.StaticText
                                    Accessible.name: "Endorsed by contacts: " + model.endorserNames
                                }
                            }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            AppButton {
                                text: "Endorse"
                                iconName: "check"
                                small: true
                                accessibleName: "Endorse " + model.displayName
                                onClicked: endorseDialog.openFor(model.pkHex, model.displayName,
                                                                 model.ownEndorsementId)
                            }
                            AppButton {
                                text: "Message"
                                iconName: "messages"
                                small: true
                                accessibleName: "Message " + model.displayName
                                onClicked: root.messageRequested(model.pkHex)
                            }
                            AppButton {
                                text: "Share"
                                iconName: "share"
                                small: true
                                accessibleName: "Share " + model.displayName + " with contacts"
                                onClicked: shareDialog.openFor(
                                    model.pkHex, model.displayName, "", "", false)
                            }
                            AppButton {
                                text: "Edit"
                                iconName: "edit"
                                small: true
                                accessibleName: "Edit " + model.displayName
                                onClicked: contactDialog.openForEdit(model.pkHex, model.name, model.autoDownload)
                            }
                            AppButton {
                                text: "Remove"
                                iconName: "trash"
                                small: true
                                variant: "danger"
                                accessibleName: "Remove " + model.displayName
                                onClicked: {
                                    removeDialog.targetPk = model.pkHex;
                                    removeDialog.targetName = model.displayName;
                                    removeDialog.open();
                                }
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
    }

    Dialog {
        id: shareDialog
        objectName: "shareContactDialog"
        width: root.narrow ? Math.min(root.width - 28, 460) : 460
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
        property string profileEntryId: ""
        property string viaId: ""
        property bool reshare: false
        property var selectedRecipients: ({})

        function openFor(pk, name, profileEntry, via, isReshare) {
            targetPk = pk;
            targetName = name;
            profileEntryId = profileEntry || "";
            viaId = via || "";
            reshare = isReshare === true;
            shareNoteField.text = "";
            selectedRecipients = ({});
            open();
        }

        function setRecipient(pk, enabled) {
            var next = {};
            for (var k in selectedRecipients) {
                if (selectedRecipients[k] && k !== pk)
                    next[k] = true;
            }
            if (enabled)
                next[pk] = true;
            selectedRecipients = next;
        }

        contentItem: ColumnLayout {
            spacing: 12

            Text {
                Layout.fillWidth: true
                text: (shareDialog.reshare ? "Re-share " : "Share ") +
                      shareDialog.targetName
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                wrapMode: Text.Wrap
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            InfoTip {
                text: "Share " + shareDialog.targetName +
                      "'s signed profile entry with all of your contacts via your signed feed, or select specific contacts below to send a private signed contact card. The subject's profile signature is always verified; re-sharing preserves their identity."
            }
            AppTextField {
                id: shareNoteField
                Layout.fillWidth: true
                placeholderText: "Note for recipients (optional)"
                accessibleName: "Contact share note"
                maximumLength: 511
            }
            RowLayout {
                spacing: 6
                Text {
                    text: "Private recipients"
                    color: theme.textMuted
                    font.pixelSize: 11
                }
                InfoTip {
                    text: "None selected shares the contact in your signed feed to all contacts. Selecting recipients sends a private signed contact card only to them."
                }
            }
            Rectangle {
                visible: contacts.count > 0
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(recipientsList.contentHeight + 12,
                                                 root.narrow ? 150 : 176)
                radius: 10
                color: theme.bg
                border.width: 1
                border.color: theme.border

                ListView {
                    id: recipientsList
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    spacing: 2
                    model: contacts
                    Accessible.role: Accessible.List
                    Accessible.name: "Private contact share recipients"

                    delegate: RowLayout {
                        width: recipientsList.width
                        spacing: 8

                        Toggle {
                            checked: !!shareDialog.selectedRecipients[model.pkHex]
                            accessibleName: "Send private contact share to " + model.displayName
                            onToggled: function(value) {
                                shareDialog.setRecipient(model.pkHex, value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: model.displayName
                            color: theme.text
                            font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                    }
                }
            }
            RowLayout {
                Layout.topMargin: 4
                Item { Layout.fillWidth: true }
                AppButton {
                    text: "Cancel"
                    variant: "ghost"
                    onClicked: shareDialog.close()
                }
                AppButton {
                    text: shareDialog.reshare ? "Re-share" : "Share"
                    iconName: "share"
                    variant: "primary"
                    accessibleName: "Share contact with your contacts"
                    onClicked: {
                        var recips = [];
                        for (var k in shareDialog.selectedRecipients) {
                            if (shareDialog.selectedRecipients[k])
                                recips.push(k);
                        }
                        app.shareContact(shareDialog.targetPk,
                                         shareDialog.profileEntryId,
                                         shareDialog.viaId,
                                         shareNoteField.text,
                                         recips);
                        shareDialog.close();
                    }
                }
            }
        }
    }

    Dialog {
        id: endorseDialog
        objectName: "endorseDialog"
        width: root.narrow ? Math.min(root.width - 28, 460) : 460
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
                Layout.fillWidth: true
                text: "Endorse " + endorseDialog.targetName
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                wrapMode: Text.Wrap
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            InfoTip {
                text: "Signs an identity_verified claim for this stable identity. Claims are shown relative to your contacts' trust graph; only you can withdraw it. Signing again replaces your previous active endorsement."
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
                    text: endorseDialog.ownEndorsementId.length > 0
                          ? (root.narrow ? "Update" : "Update endorsement")
                          : (root.narrow ? "Sign" : "Sign endorsement")
                    iconName: "check"
                    variant: "primary"
                    accessibleName: endorseDialog.ownEndorsementId.length > 0
                                    ? "Update endorsement" : "Sign endorsement"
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
        width: root.narrow ? Math.min(root.width - 28, 420) : 420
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
