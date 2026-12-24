import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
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

    property string mode: "add" // add | edit
    property string targetPk: ""
    property bool autoDownload: false
    property string errorText: ""

    function openForAdd(prefillPk, prefillName) {
        mode = "add";
        targetPk = "";
        autoDownload = false;
        pkField.text = prefillPk || "";
        nameField.text = prefillName || "";
        errorText = "";
        open();
    }

    function openForEdit(pkHex, name, auto) {
        mode = "edit";
        targetPk = pkHex;
        autoDownload = auto;
        pkField.text = pkHex;
        nameField.text = name;
        errorText = "";
        open();
    }

    contentItem: ColumnLayout {
        spacing: 14

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                Layout.fillWidth: true
                text: root.mode === "add" ? "Add person" : "Edit person"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            InfoTip {
                text: root.mode === "add"
                      ? "Contacts are identified by their 64-character public key (hex). Ask the person for their key or scan their Profile contact QR code. If you leave Name empty, Peeria fills it from their signed profile once fetched."
                      : "Update how this person appears in your contacts and how their shared files are handled."
            }
        }

        AppButton {
            visible: root.mode === "add" &&
                     (Qt.platform.os === "android" || Qt.platform.os === "ios")
            Layout.fillWidth: true
            text: "Scan contact QR code"
            iconName: "scan"
            keepText: true
            small: true
            accessibleName: "Scan contact QR code"
            onClicked: {
                root.close();
                app.scanQrCode("contact");
            }
        }

        Text { text: "Public key"; color: theme.textMuted; font.pixelSize: 12 }
        AppTextField {
            id: pkField
            Layout.fillWidth: true
            mono: true
            readOnly: root.mode === "edit"
            placeholderText: "64 hex characters"
            accessibleName: "Public key"
            maximumLength: 64
            onTextChanged: root.errorText = ""
        }

        Text { text: "Name"; color: theme.textMuted; font.pixelSize: 12 }
        AppTextField {
            id: nameField
            Layout.fillWidth: true
            placeholderText: "Display name (optional)"
            accessibleName: "Display name"
            maximumLength: 255
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Toggle {
                checked: root.autoDownload
                accessibleName: "Auto-download files shared by this contact"
                onToggled: function(value) { root.autoDownload = value; }
            }
            Text {
                Layout.fillWidth: true
                text: "Auto-download files shared by this contact"
                color: theme.text
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
        }

        Text {
            visible: root.errorText.length > 0
            Layout.fillWidth: true
            text: root.errorText
            color: theme.red
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }

        RowLayout {
            Layout.topMargin: 2
            Item { Layout.fillWidth: true }
            AppButton {
                text: "Cancel"
                variant: "ghost"
                onClicked: root.close()
            }
            AppButton {
                text: root.mode === "add" ? "Add person" : "Save changes"
                iconName: root.mode === "add" ? "plus" : "check"
                keepText: true
                variant: "primary"
                onClicked: {
                    var pk = pkField.text.trim();
                    if (root.mode === "add" && !/^[0-9a-fA-F]{64}$/.test(pk)) {
                        root.errorText = "Public key must be 64 hexadecimal characters.";
                        return;
                    }
                    var nm = nameField.text.trim();
                    if (root.mode === "add")
                        app.addContact(pk, nm, root.autoDownload);
                    else
                        app.editContact(root.targetPk, nm, root.autoDownload);
                    root.close();
                }
            }
        }
    }
}
