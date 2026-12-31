import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

/* Picker for attaching media already published/shared on this device to a
   comment draft. The selected collection is commenter-owned; nothing is
   auto-fetched or auto-pinned by selecting it. */
Dialog {
    id: root
    objectName: "commentSharedMediaDialog"
    property var items: []
    signal mediaPicked(var media)

    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 18
    closePolicy: Popup.CloseOnEscape
    width: Math.min(560, Overlay.overlay ? Overlay.overlay.width - 28 : 560)
    height: Math.min(620, Overlay.overlay ? Overlay.overlay.height - 32 : 620)
    Overlay.modal: Rectangle { color: "#99000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    contentItem: ColumnLayout {
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: "Attach shared media"
                color: theme.text
                font.pixelSize: 16
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            AppButton {
                iconName: "close"
                variant: "ghost"
                small: true
                accessibleName: "Close shared media picker"
                onClicked: root.close()
            }
        }
        Text {
            Layout.fillWidth: true
            text: "Media already shared on this device. Attached media stays commenter-owned and is not encrypted."
            color: theme.textMuted
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }
        Text {
            visible: !root.items || root.items.length === 0
            Layout.fillWidth: true
            Layout.topMargin: 16
            horizontalAlignment: Text.AlignHCenter
            text: "No shared media yet."
            color: theme.textMuted
            font.pixelSize: 12
        }
        Flickable {
            visible: root.items && root.items.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: width
            contentHeight: mediaFlow.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            Flow {
                id: mediaFlow
                width: parent.width
                spacing: 8
                Repeater {
                    model: root.items || []
                    delegate: MediaGalleryThumb {
                        size: 96
                        media: modelData
                        onActivated: {
                            root.mediaPicked(modelData);
                            root.close();
                        }
                    }
                }
            }
        }
    }
}
