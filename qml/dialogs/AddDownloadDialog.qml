import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    width: 500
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

    property string errorText: ""

    function resetForm() {
        magnetField.text = "";
        errorText = "";
    }

    onOpened: resetForm()

    contentItem: ColumnLayout {
        spacing: 14

        Text {
            text: "Add download"
            color: theme.text
            font.pixelSize: 18
            font.weight: Font.Bold
        }
        Text {
            Layout.fillWidth: true
            text: "Paste a magnet link or a 40-character infohash to download from the network."
            color: theme.textMuted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }

        AppTextField {
            id: magnetField
            Layout.fillWidth: true
            mono: true
            placeholderText: "magnet:?xt=urn:btih:… or infohash"
            onAccepted: {
                if (magnetField.text.trim().length > 0) {
                    app.addDownloadMagnet(magnetField.text);
                    root.close();
                }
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
                text: "Download"
                iconName: "download"
                variant: "primary"
                enabled: magnetField.text.trim().length > 0
                onClicked: {
                    app.addDownloadMagnet(magnetField.text);
                    root.close();
                }
            }
        }
    }
}
