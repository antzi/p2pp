import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

/* Contact card for a post/comment author. Matches the card opened from the
   feed post author row. */
Dialog {
    id: root
    objectName: "peerProfileDialog"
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

    property string peerPk: ""
    property string peerName: ""
    property bool peerIsContact: false
    property bool peerProfileKnown: false
    signal navigateRequested(int page)

    function openFor(pk, name, inContacts, profileKnown) {
        root.peerPk = pk || "";
        root.peerName = name || "";
        root.peerIsContact = inContacts === true;
        root.peerProfileKnown = profileKnown === true;
        root.open();
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Avatar {
                name: root.peerName
                pk: root.peerPk
                size: 56
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 5
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: root.peerName.length > 0
                          ? root.peerName
                          : root.peerPk.substring(0, 8)
                    color: theme.text
                    font.pixelSize: 18
                    font.weight: Font.Bold
                    elide: Text.ElideRight
                    maximumLineCount: 1
                }
                RowLayout {
                    spacing: 6
                    Rectangle {
                        width: contactStatusTxt.implicitWidth + 14
                        height: 18
                        radius: 9
                        color: root.peerIsContact ? theme.accentSoft
                                                 : theme.surfaceAlt
                        border.width: root.peerIsContact ? 0 : 1
                        border.color: theme.amber
                        Text {
                            id: contactStatusTxt
                            anchors.centerIn: parent
                            text: root.peerIsContact
                                  ? "In your contacts" : "Not in contacts"
                            color: root.peerIsContact ? theme.accent
                                                      : theme.amber
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }
                    Rectangle {
                        visible: root.peerProfileKnown
                        width: profileStatusTxt.implicitWidth + 14
                        height: 18
                        radius: 9
                        color: theme.accentSoft
                        Text {
                            id: profileStatusTxt
                            anchors.centerIn: parent
                            text: "Signed profile"
                            color: theme.accent
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }
                }
            }
            InfoTip {
                text: "Post authors can be added to your contacts from here. Adding a contact is a local decision and is not required for them to see your public posts; messages from people outside your contacts appear as message requests in Messages."
            }
        }

        Text {
            text: "Public key"
            color: theme.textMuted
            font.pixelSize: 12
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            implicitHeight: peerPkEdit.implicitHeight + 18
            radius: 9
            color: theme.bg
            border.width: 1
            border.color: theme.border
            TextEdit {
                id: peerPkEdit
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 9
                readOnly: true
                selectByMouse: true
                text: root.peerPk
                color: theme.text
                font.family: "monospace"
                font.pixelSize: 12
                wrapMode: TextEdit.WrapAnywhere
                activeFocusOnPress: false
                Accessible.role: Accessible.StaticText
                Accessible.name: "Public key " + root.peerPk
            }
        }
        Text {
            visible: !root.peerProfileKnown
            Layout.fillWidth: true
            text: "No signed profile entry has been received from this person yet."
            color: theme.textMuted
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }

        Flow {
            Layout.fillWidth: true
            spacing: 8

            AppButton {
                text: "Copy key"
                iconName: "copy"
                small: true
                accessibleName: "Copy public key"
                onClicked: app.copyText(root.peerPk)
            }
            AppButton {
                visible: !root.peerIsContact
                text: "Add person"
                iconName: "plus"
                variant: "primary"
                small: true
                keepText: true
                accessibleName: "Add " + root.peerName + " to contacts"
                onClicked: {
                    var prefill = root.peerProfileKnown ? root.peerName : "";
                    root.close();
                    contactDialog.openForAdd(root.peerPk, prefill);
                }
            }
            AppButton {
                visible: root.peerIsContact
                text: "Message"
                iconName: "messages"
                variant: "primary"
                small: true
                accessibleName: "Message " + root.peerName
                onClicked: {
                    app.selectConversation(root.peerPk);
                    root.close();
                    root.navigateRequested(1);
                }
            }
            AppButton {
                text: "Close"
                variant: "ghost"
                small: true
                onClicked: root.close()
            }
        }
    }

    ContactDialog {
        id: contactDialog
        objectName: "peerProfileContactDialog"
    }
}
