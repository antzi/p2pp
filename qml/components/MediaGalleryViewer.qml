import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

/* Full-window media gallery: images, videos, audio, text previews and file
   placeholders with previous/next arrows. Opened from post-detail thumbnails
   or compact feed media previews. */
Dialog {
    id: root
    objectName: "mediaGalleryViewer"

    property var mediaItems: []
    property int currentIndex: 0
    property string senderPk: ""
    property real zoom: 1.0
    property string videoPoster: ""

    readonly property int count: mediaItems ? mediaItems.length : 0
    readonly property var currentMedia: (count > 0 && currentIndex >= 0 &&
                                        currentIndex < count)
                                       ? mediaItems[currentIndex] : ({})
    readonly property string currentKind: (currentMedia && currentMedia.kind)
                                          ? currentMedia.kind : "file"
    readonly property string currentName: (currentMedia && currentMedia.name)
                                          ? currentMedia.name : ""
    readonly property string currentFileUrl: (currentMedia && currentMedia.fileUrl)
                                             ? currentMedia.fileUrl : ""
    readonly property string currentFilePath: (currentMedia && currentMedia.filePath)
                                              ? currentMedia.filePath : ""
    readonly property string currentTextPreview: (currentMedia && currentMedia.textPreview)
                                                 ? currentMedia.textPreview : ""
    readonly property string currentCollection: (currentMedia && currentMedia.collection)
                                                ? currentMedia.collection : ""
    readonly property string currentPath: (currentMedia && currentMedia.path)
                                          ? currentMedia.path : ""
    readonly property bool currentAvailable: !!(currentMedia && currentMedia.available)
    readonly property string currentStreamUrl: (currentMedia && currentMedia.streamUrl)
                                               ? currentMedia.streamUrl : ""
    readonly property bool hasPlayableSource: currentAvailable ||
                                              currentStreamUrl.length > 0
    readonly property string mediaSource: currentAvailable
                                          ? currentFileUrl
                                          : currentStreamUrl
    readonly property bool showImage: currentKind === "image" && currentAvailable
    readonly property bool showVideo: currentKind === "video" && hasPlayableSource
    readonly property bool showAudio: currentKind === "audio" && hasPlayableSource
    readonly property bool showText: currentKind === "text" && currentAvailable
    readonly property bool showUnavailable: !showImage && !showVideo &&
                                             !showAudio && !showText
    readonly property string currentLocalPath: currentFilePath.length > 0
                                               ? currentFilePath : currentFileUrl
    readonly property bool canUseImageActions: showImage && currentAvailable &&
                                               currentLocalPath.length > 0
    readonly property real pixelRatio: (typeof Screen !== "undefined" &&
                                        Screen.devicePixelRatio > 0)
                                       ? Screen.devicePixelRatio : 1.0
    readonly property real naturalWidth: viewerImage.sourceSize.width
    readonly property real naturalHeight: viewerImage.sourceSize.height
    readonly property real fitScale: (naturalWidth > 0 && naturalHeight > 0 &&
                                      imageFlick.width > 0 && imageFlick.height > 0)
                                     ? Math.min(imageFlick.width / naturalWidth,
                                                imageFlick.height / naturalHeight)
                                     : 1.0
    readonly property real actualScale: fitScale * root.zoom * root.pixelRatio
    readonly property string zoomRatioText: Math.round(root.actualScale * 100) + "%"

    width: Overlay.overlay ? Overlay.overlay.width : 1024
    height: Overlay.overlay ? Overlay.overlay.height : 720
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 0
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: "#000000" }
    background: Rectangle { color: "#05070A" }

    function openGallery(items, index, pk) {
        mediaItems = items || [];
        var n = mediaItems.length;
        var start = Number(index);
        if (isNaN(start)) start = 0;
        currentIndex = n > 0 ? Math.max(0, Math.min(n - 1, Math.floor(start))) : 0;
        senderPk = pk || "";
        zoom = 1.0;
        if (n > 0)
            open();
        refreshVideoPoster();
    }

    function refreshVideoPoster() {
        if (root.showVideo && root.currentAvailable &&
            root.currentFileUrl.length > 0 && typeof app !== "undefined")
            root.videoPoster = app.videoPosterUrl(root.currentFileUrl) || "";
        else
            root.videoPoster = "";
    }

    function previous() {
        if (root.currentIndex > 0)
            root.currentIndex = root.currentIndex - 1;
    }

    function next() {
        if (root.currentIndex < root.count - 1)
            root.currentIndex = root.currentIndex + 1;
    }

    function copyImage() {
        if (root.canUseImageActions)
            app.copyMediaImage(root.currentLocalPath, root.currentName);
    }

    function shareImage() {
        if (root.canUseImageActions)
            app.shareMediaFile(root.currentLocalPath, root.currentName);
    }

    function saveImage() {
        if (root.canUseImageActions)
            app.saveMediaFile(root.currentLocalPath, root.currentName);
    }

    function kindLabelFor(kind) {
        if (kind === "image") return "Image";
        if (kind === "video") return "Video";
        if (kind === "audio") return "Audio";
        if (kind === "text") return "Text";
        return "File";
    }

    function kindLabel() {
        return root.kindLabelFor(root.currentKind);
    }

    onCurrentIndexChanged: {
        root.zoom = 1.0;
        root.refreshVideoPoster();
    }
    onVisibleChanged: {
        if (!visible)
            root.zoom = 1.0;
        root.refreshVideoPoster();
    }
    onShowVideoChanged: root.refreshVideoPoster()
    onCurrentFileUrlChanged: root.refreshVideoPoster()
    Component.onCompleted: refreshVideoPoster()

    Connections {
        target: typeof app !== "undefined" ? app : null
        function onVideoPosterReady(source, url) {
            if (root.showVideo && url.length > 0 &&
                (source === root.currentFileUrl || source === root.currentFilePath))
                root.videoPoster = url;
        }
    }

    Shortcut {
        sequence: "Left"
        enabled: root.visible && root.currentIndex > 0 && root.currentKind !== "video"
        onActivated: root.previous()
    }
    Shortcut {
        sequence: "Right"
        enabled: root.visible && root.currentIndex < root.count - 1 &&
                 root.currentKind !== "video"
        onActivated: root.next()
    }

    contentItem: Item {
        anchors.fill: parent

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 12
                spacing: 8

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: 1
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.currentName.length > 0
                              ? root.currentName : root.kindLabel()
                        color: "#FFFFFF"
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                        elide: Text.ElideMiddle
                        maximumLineCount: 1
                    }
                    Text {
                        text: root.kindLabel() + (root.count > 1
                              ? " · " + (root.currentIndex + 1) + " / " + root.count
                              : "")
                        color: "#9FB0C4"
                        font.pixelSize: 11
                    }
                }
                AppButton {
                    visible: root.showImage
                    text: "−"
                    small: true
                    accessibleName: "Zoom out"
                    onClicked: root.zoom = Math.max(0.25, root.zoom / 1.25)
                }
                AppButton {
                    visible: root.showImage
                    text: root.zoomRatioText
                    small: true
                    accessibleName: "Fit image to screen"
                    accessibleDescription: "Actual image scale " + root.zoomRatioText
                    onClicked: root.zoom = 1.0
                }
                AppButton {
                    visible: root.showImage
                    text: "+"
                    small: true
                    accessibleName: "Zoom in"
                    onClicked: root.zoom = Math.min(6.0, root.zoom * 1.25)
                }
                AppButton {
                    text: "Close"
                    iconName: "close"
                    variant: "ghost"
                    small: true
                    accessibleName: "Close media viewer"
                    onClicked: root.close()
                }
            }

            Flow {
                visible: root.showImage
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                Layout.bottomMargin: 10
                spacing: 8
                AppButton {
                    objectName: "mediaCopyButton"
                    text: "Copy"
                    iconName: "copy"
                    small: true
                    keepText: true
                    enabled: root.canUseImageActions
                    accessibleName: "Copy image"
                    onClicked: root.copyImage()
                }
                AppButton {
                    objectName: "mediaShareButton"
                    text: "Share"
                    iconName: "share"
                    small: true
                    keepText: true
                    enabled: root.canUseImageActions
                    accessibleName: "Share image as file to another app"
                    onClicked: root.shareImage()
                }
                AppButton {
                    objectName: "mediaSaveButton"
                    text: "Save"
                    iconName: "download"
                    small: true
                    keepText: true
                    enabled: root.canUseImageActions
                    accessibleName: "Save image to local device"
                    onClicked: root.saveImage()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: "#223040"
            }

            Item {
                id: stage
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true

                /* Images with zoom / pan (same interaction as ImageViewer) */
                Flickable {
                    id: imageFlick
                    visible: root.showImage
                    anchors.fill: parent
                    contentWidth: Math.max(width, width * root.zoom)
                    contentHeight: Math.max(height, height * root.zoom)
                    boundsBehavior: Flickable.StopAtBounds
                    clip: true

                    Image {
                        id: viewerImage
                        width: imageFlick.width * root.zoom
                        height: imageFlick.height * root.zoom
                        x: (imageFlick.contentWidth - width) / 2
                        y: (imageFlick.contentHeight - height) / 2
                        source: root.showImage ? root.currentFileUrl : ""
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        cache: false
                        Accessible.role: Accessible.Graphic
                        Accessible.name: root.currentName.length > 0
                                        ? root.currentName : "Image"
                        TapHandler {
                            onTapped: root.zoom = root.zoom === 1.0 ? 2.0 : 1.0
                        }
                    }
                }

                VideoPlayer {
                    visible: root.showVideo
                    anchors.fill: parent
                    anchors.margins: 10
                    source: root.showVideo ? root.mediaSource : ""
                    posterUrl: root.videoPoster
                    name: root.currentName
                    autoPlay: root.showVideo
                    allowFullscreen: false
                    accessibleName: "Video: " + root.currentName
                    onFullscreenRequested: {}
                }

                Item {
                    visible: root.showAudio
                    anchors.fill: parent
                    anchors.margins: 24

                    ColumnLayout {
                        anchors.centerIn: parent
                        width: Math.min(540, parent.width)
                        spacing: 14
                        Text {
                            Layout.fillWidth: true
                            text: root.currentName.length > 0
                                  ? root.currentName : "Audio"
                            color: "#FFFFFF"
                            font.pixelSize: 17
                            font.weight: Font.DemiBold
                            elide: Text.ElideMiddle
                            horizontalAlignment: Text.AlignHCenter
                        }
                        AudioPlayer {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 64
                            source: root.showAudio ? root.mediaSource : ""
                            name: root.currentName
                            autoPlay: root.showAudio
                            accessibleName: "Audio: " + root.currentName
                        }
                    }
                }

                Rectangle {
                    visible: root.showText
                    anchors.fill: parent
                    anchors.margins: 18
                    radius: 12
                    color: "#0D141D"
                    border.width: 1
                    border.color: "#223040"

                    Flickable {
                        anchors.fill: parent
                        anchors.margins: 14
                        contentWidth: width
                        contentHeight: galleryText.implicitHeight
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds

                        TextEdit {
                            id: galleryText
                            width: parent.width
                            readOnly: true
                            selectByMouse: true
                            text: root.currentTextPreview.length > 0
                                  ? root.currentTextPreview : "(empty file)"
                            color: "#E6EDF3"
                            font.family: "monospace"
                            font.pixelSize: 13
                            wrapMode: TextEdit.Wrap
                            textFormat: TextEdit.PlainText
                        }
                    }
                }

                Rectangle {
                    visible: root.showUnavailable
                    anchors.centerIn: parent
                    width: Math.min(460, parent.width - 80)
                    implicitHeight: unavailableCol.implicitHeight + 40
                    radius: 14
                    color: "#101821"
                    border.width: 1
                    border.color: "#263545"

                    ColumnLayout {
                        id: unavailableCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 20
                        spacing: 10

                        Text {
                            Layout.alignment: Qt.AlignHCenter
                            text: root.currentKind === "video" ? "▶"
                                  : (root.currentKind === "audio" ? "♪"
                                     : (root.currentKind === "image" ? "▣" : "FILE"))
                            color: "#2DD4BF"
                            font.pixelSize: 28
                            font.weight: Font.Bold
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.currentName.length > 0
                                  ? root.currentName : root.kindLabel()
                            color: "#FFFFFF"
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            elide: Text.ElideMiddle
                            horizontalAlignment: Text.AlignHCenter
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.currentAvailable
                                  ? root.kindLabel() + " ready"
                                  : "This media item is not cached locally yet."
                            color: "#9FB0C4"
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            horizontalAlignment: Text.AlignHCenter
                        }
                        Flow {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 8
                            AppButton {
                                visible: root.currentAvailable &&
                                         root.currentFilePath.length > 0
                                text: "Open file"
                                small: true
                                variant: "primary"
                                accessibleName: "Open local file"
                                onClicked: app.openLocalPath(root.currentFilePath)
                            }
                            AppButton {
                                visible: !root.currentAvailable &&
                                         root.currentCollection.length > 0 &&
                                         root.currentPath.length > 0
                                text: "Download"
                                small: true
                                variant: "primary"
                                accessibleName: "Download media"
                                onClicked: app.fetchCatalogMedia(
                                               root.currentCollection,
                                               root.currentPath)
                            }
                        }
                    }
                }

                AppButton {
                    visible: root.count > 1 && root.currentIndex > 0
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    width: 46
                    height: 54
                    z: 20
                    text: "‹"
                    accessibleName: "Previous media"
                    variant: "secondary"
                    onClicked: root.previous()
                }
                AppButton {
                    visible: root.count > 1 && root.currentIndex < root.count - 1
                    anchors.right: parent.right
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    width: 46
                    height: 54
                    z: 20
                    text: "›"
                    accessibleName: "Next media"
                    variant: "secondary"
                    onClicked: root.next()
                }
            }
        }
    }
}
