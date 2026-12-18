import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: root
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 0
    closePolicy: Popup.CloseOnEscape
    width: Math.min(1100, Overlay.overlay ? Overlay.overlay.width * 0.94 : 1000)
    height: Math.min(820, Overlay.overlay ? Overlay.overlay.height * 0.9 : 760)

    property string imageSource: ""
    property string imageName: ""
    property real zoom: 1.0

    function show(src, name) {
        imageSource = src;
        imageName = name || "";
        zoom = 1.0;
        open();
    }

    Overlay.modal: Rectangle { color: "#CC000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    contentItem: ColumnLayout {
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: root.imageName
                color: theme.text
                font.pixelSize: 13
                font.weight: Font.DemiBold
                elide: Text.ElideMiddle
            }
            AppButton {
                text: "−"
                small: true
                onClicked: root.zoom = Math.max(0.25, root.zoom / 1.25)
            }
            AppButton {
                text: Math.round(root.zoom * 100) + "%"
                small: true
                onClicked: root.zoom = 1.0
            }
            AppButton {
                text: "+"
                small: true
                onClicked: root.zoom = Math.min(6.0, root.zoom * 1.25)
            }
            AppButton {
                text: "Close"
                small: true
                variant: "ghost"
                onClicked: root.close()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#000000"
            clip: true

            Flickable {
                id: flick
                anchors.fill: parent
                contentWidth: Math.max(width, width * root.zoom)
                contentHeight: Math.max(height, height * root.zoom)
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                Image {
                    id: img
                    width: flick.width * root.zoom
                    height: flick.height * root.zoom
                    x: (flick.contentWidth - width) / 2
                    y: (flick.contentHeight - height) / 2
                    source: root.imageSource
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                    cache: false

                    TapHandler {
                        onTapped: root.zoom = root.zoom === 1.0 ? 2.0 : 1.0
                    }
                }
            }
        }
    }
}
