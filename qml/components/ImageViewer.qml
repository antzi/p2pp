import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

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
    readonly property bool canUseImageActions: imageSource.length > 0
    readonly property real pixelRatio: (typeof Screen !== "undefined" &&
                                        Screen.devicePixelRatio > 0)
                                       ? Screen.devicePixelRatio : 1.0
    readonly property real naturalWidth: img.sourceSize.width
    readonly property real naturalHeight: img.sourceSize.height
    readonly property real fitScale: (naturalWidth > 0 && naturalHeight > 0 &&
                                      imageFlick.width > 0 && imageFlick.height > 0)
                                     ? Math.min(imageFlick.width / naturalWidth,
                                                imageFlick.height / naturalHeight)
                                     : 1.0
    readonly property real actualScale: fitScale * root.zoom * root.pixelRatio
    readonly property string zoomRatioText: Math.round(root.actualScale * 100) + "%"
    title: "Image viewer"

    function copyImage() {
        if (root.canUseImageActions)
            app.copyMediaImage(root.imageSource, root.imageName);
    }

    function shareImage() {
        if (root.canUseImageActions)
            app.shareMediaFile(root.imageSource, root.imageName);
    }

    function saveImage() {
        if (root.canUseImageActions)
            app.saveMediaFile(root.imageSource, root.imageName);
    }

    Shortcut {
        sequence: "+"
        enabled: root.visible
        onActivated: root.zoom = Math.min(6.0, root.zoom * 1.25)
    }
    Shortcut {
        sequence: "-"
        enabled: root.visible
        onActivated: root.zoom = Math.max(0.25, root.zoom / 1.25)
    }
    Shortcut {
        sequence: "0"
        enabled: root.visible
        onActivated: root.zoom = 1.0
    }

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
        Accessible.role: Accessible.Dialog
        Accessible.name: "Image viewer" + (root.imageName.length > 0 ? ": " + root.imageName : "")

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            spacing: 8

            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: root.imageName
                color: theme.text
                font.pixelSize: 13
                font.weight: Font.DemiBold
                elide: Text.ElideMiddle
                maximumLineCount: 1
            }
            AppButton {
                text: "−"
                accessibleName: "Zoom out"
                small: true
                onClicked: root.zoom = Math.max(0.25, root.zoom / 1.25)
            }
            AppButton {
                text: root.zoomRatioText
                accessibleName: "Fit image to screen"
                accessibleDescription: "Actual image scale " + root.zoomRatioText
                small: true
                onClicked: root.zoom = 1.0
            }
            AppButton {
                text: "+"
                accessibleName: "Zoom in"
                small: true
                onClicked: root.zoom = Math.min(6.0, root.zoom * 1.25)
            }
            AppButton {
                text: "Close"
                accessibleName: "Close image viewer"
                small: true
                variant: "ghost"
                onClicked: root.close()
            }
        }

        Flow {
            visible: root.canUseImageActions
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 10
            spacing: 8
            AppButton {
                objectName: "imageViewerCopyButton"
                text: "Copy"
                iconName: "copy"
                small: true
                keepText: true
                accessibleName: "Copy image"
                onClicked: root.copyImage()
            }
            AppButton {
                objectName: "imageViewerShareButton"
                text: "Share"
                iconName: "share"
                small: true
                keepText: true
                accessibleName: "Share image as file to another app"
                onClicked: root.shareImage()
            }
            AppButton {
                objectName: "imageViewerSaveButton"
                text: "Save"
                iconName: "download"
                small: true
                keepText: true
                accessibleName: "Save image to local device"
                onClicked: root.saveImage()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#000000"
            clip: true

            Flickable {
                id: imageFlick
                anchors.fill: parent
                contentWidth: Math.max(width, width * root.zoom)
                contentHeight: Math.max(height, height * root.zoom)
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                Image {
                    id: img
                    width: imageFlick.width * root.zoom
                    height: imageFlick.height * root.zoom
                    x: (imageFlick.contentWidth - width) / 2
                    y: (imageFlick.contentHeight - height) / 2
                    source: root.imageSource
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                    cache: false
                    Accessible.role: Accessible.Graphic
                    Accessible.name: root.imageName.length > 0 ? root.imageName : "Image"

                    TapHandler {
                        onTapped: root.zoom = root.zoom === 1.0 ? 2.0 : 1.0
                    }
                }
            }
        }
    }
}
