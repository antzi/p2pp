import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: root
    objectName: "mediaAttachDialog"
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 20
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: "#99000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    signal chooseFile()
    signal takePhoto()

    implicitWidth: Math.min(340, Overlay.overlay ? Overlay.overlay.width - 48 : 340)

    contentItem: ColumnLayout {
        spacing: 10

        Text {
            Layout.fillWidth: true
            text: "Add media"
            color: theme.text
            font.pixelSize: 17
            font.weight: Font.DemiBold
            Accessible.role: Accessible.Heading
            Accessible.name: text
        }
        AppButton {
            Layout.fillWidth: true
            text: "Choose file or photo"
            iconName: "folder"
            variant: "primary"
            accessibleName: "Choose a file or photo from this device"
            onClicked: {
                root.chooseFile();
                root.close();
            }
        }
        AppButton {
            Layout.fillWidth: true
            text: "Take photo"
            iconName: "camera"
            accessibleName: "Take a photo with the camera"
            onClicked: {
                root.takePhoto();
                root.close();
            }
        }
        AppButton {
            Layout.fillWidth: true
            text: "Cancel"
            variant: "ghost"
            onClicked: root.close()
        }
    }
}
