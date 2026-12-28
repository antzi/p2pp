import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property var media: ({})
    property string senderPk: ""
    property bool compact: false
    property bool imageClickable: true
    property bool mediaActivated: false
    property string videoPoster: ""
    signal openImage(string src, string name)
    signal requestVideoFullscreen(string src, string name, string posterUrl)

    readonly property string kind: (media && media.kind) ? media.kind : "file"
    readonly property bool available: media ? !!media.available : false
    readonly property string mediaName: media && media.name ? media.name : ""
    readonly property string videoFileUrl: (media && media.fileUrl) ? media.fileUrl : ""
    readonly property string videoFilePath: (media && media.filePath) ? media.filePath : ""
    readonly property bool streamable: !!(media && media.streamUrl && media.streamUrl.length > 0 &&
                                          (kind === "video" || kind === "audio"))
    readonly property bool canPlayStream: streamable && !available

    Accessible.role: Accessible.Grouping
    Accessible.name: mediaName.length > 0 ? mediaName : kind

    implicitWidth: 320
    implicitHeight: {
        if (kind === "image") return compact ? 170 : 240;
        if (kind === "video") return compact ? 180 : 220;
        if (kind === "audio") return 58;
        if (kind === "text") return compact ? 110 : 140;
        return 58;
    }
    visible: !!(media && (media.infohash || media.collection || media.name))
    opacity: (media && (media.infohash || media.collection || media.name)) ? 1.0 : 0.0

    function extLabel() {
        var n = mediaName;
        var i = n.lastIndexOf(".");
        if (i < 0 || i === n.length - 1) return "FILE";
        var e = n.substring(i + 1).toUpperCase();
        return e.length > 4 ? e.substring(0, 4) : e;
    }

    function fmtSize(bytes) {
        var n = Number(bytes || 0);
        var units = ["B", "KiB", "MiB", "GiB", "TiB"];
        var i = 0;
        while (n >= 1024 && i < units.length - 1) { n /= 1024; i++; }
        return (i === 0 ? n : n.toFixed(1)) + " " + units[i];
    }

    function refreshVideoPoster() {
        if (root.kind === "video" && root.available &&
            root.videoFileUrl.length > 0 && typeof app !== "undefined")
            root.videoPoster = app.videoPosterUrl(root.videoFileUrl) || "";
        else
            root.videoPoster = "";
    }

    Component.onCompleted: refreshVideoPoster()
    onKindChanged: refreshVideoPoster()
    onAvailableChanged: refreshVideoPoster()
    onVideoFileUrlChanged: refreshVideoPoster()
    onMediaChanged: refreshVideoPoster()

    Connections {
        target: typeof app !== "undefined" ? app : null
        function onVideoPosterReady(source, url) {
            if (root.kind === "video" && url.length > 0 &&
                (source === root.videoFileUrl || source === root.videoFilePath))
                root.videoPoster = url;
        }
    }

    function placeholderText() {
        var pct = Math.round(Math.max(0, Math.min(1, Number(media && media.progress || 0))) * 100);
        var label = "Fetching media…";
        if (kind === "image") label = "Fetching image…";
        else if (kind === "video") label = "Fetching video…";
        else if (kind === "audio") label = "Fetching audio…";
        else if (kind === "text") label = "Fetching text…";
        return label + " " + pct + "%";
    }

    /* Image preview (click to zoom) */
    Rectangle {
        visible: root.kind === "image" && root.available
        anchors.fill: parent
        color: theme.bg
        radius: 10
        border.width: 1
        border.color: theme.border
        clip: true
        activeFocusOnTab: root.imageClickable
        Accessible.role: Accessible.Button
        Accessible.name: "Open image " + (root.mediaName.length > 0 ? root.mediaName : "")
        Accessible.description: "Open full-screen image viewer"
        Accessible.focusable: root.imageClickable
        Accessible.focused: activeFocus

        Keys.onPressed: function(event) {
            if (root.imageClickable &&
                (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
                 event.key === Qt.Key_Space)) {
                root.openImage(root.media.fileUrl, root.media.name);
                event.accepted = true;
            }
        }

        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: 9
            color: "transparent"
            border.width: 2
            border.color: theme.accent
            visible: parent.activeFocus
            z: 10
        }

        Image {
            anchors.fill: parent
            anchors.margins: 2
            source: root.available ? (root.media.fileUrl || "") : ""
            fillMode: Image.PreserveAspectFit
            asynchronous: true
            cache: false
        }
        MouseArea {
            anchors.fill: parent
            enabled: root.imageClickable
            cursorShape: Qt.PointingHandCursor
            onClicked: root.openImage(root.media.fileUrl, root.media.name)
        }
    }

    /* Video preview with playback controls; incomplete catalog videos use
       the progressive local stream URL when the user presses Play. */
    VideoPlayer {
        id: videoPlayer
        visible: root.kind === "video" && (root.available || (root.canPlayStream && root.mediaActivated))
        anchors.fill: parent
        source: root.kind !== "video" ? ""
                : ((root.mediaActivated && root.streamable)
                   ? (root.media.streamUrl || "")
                   : (root.available ? (root.media.fileUrl || "") : ""))
        name: root.mediaName
        autoPlay: root.kind === "video" && !root.available && root.mediaActivated
        accessibleName: "Video: " + root.mediaName
        posterUrl: root.videoPoster
        onFullscreenRequested: root.requestVideoFullscreen(source, root.mediaName,
                                                           root.videoPoster)
    }

    /* Click-to-play card while a catalog video still downloads from peers */
    Rectangle {
        visible: root.kind === "video" && root.canPlayStream && !root.mediaActivated
        anchors.fill: parent
        radius: 10
        color: theme.surfaceAlt
        border.width: 1
        border.color: theme.border
        ColumnLayout {
            anchors.centerIn: parent
            width: Math.min(280, parent.width - 24)
            spacing: 7
            Text {
                Layout.fillWidth: true
                text: root.mediaName.length > 0 ? root.mediaName : "Video"
                color: theme.text
                font.pixelSize: 13
                font.weight: Font.DemiBold
                elide: Text.ElideMiddle
                horizontalAlignment: Text.AlignHCenter
            }
            AppButton {
                Layout.alignment: Qt.AlignHCenter
                text: "Play video while fetching"
                iconName: "play"
                variant: "primary"
                small: true
                onClicked: root.mediaActivated = true
            }
            Rectangle {
                Layout.fillWidth: true
                height: 4
                radius: 2
                color: theme.surfaceHover
                Rectangle {
                    width: parent.width * Math.max(0, Math.min(1, Number(root.media && root.media.progress || 0)))
                    height: parent.height
                    radius: 2
                    color: theme.blue
                }
            }
        }
    }

    /* Audio preview: complete files play immediately; in-progress files get a
       click-to-stream prompt first so feed rendering does not prefetch media. */
    AudioPlayer {
        visible: root.kind === "audio" && (root.available || (root.canPlayStream && root.mediaActivated))
        anchors.fill: parent
        source: root.kind !== "audio" ? ""
                : ((root.mediaActivated && root.streamable)
                   ? (root.media.streamUrl || "")
                   : (root.available ? (root.media.fileUrl || "") : ""))
        name: root.mediaName
        autoPlay: root.kind === "audio" && !root.available && root.mediaActivated
        accessibleName: "Audio: " + root.mediaName
    }

    Rectangle {
        visible: root.kind === "audio" && root.canPlayStream && !root.mediaActivated
        anchors.fill: parent
        radius: 10
        color: theme.surfaceAlt
        border.width: 1
        border.color: theme.border
        RowLayout {
            anchors.fill: parent
            anchors.margins: 9
            spacing: 9
            AppButton {
                text: "Play audio"
                iconName: "play"
                variant: "primary"
                small: true
                onClicked: root.mediaActivated = true
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 1
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: root.mediaName.length > 0 ? root.mediaName : "Audio"
                    color: theme.text
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                Text {
                    text: "Stream while fetching · " +
                          Math.round(Math.max(0, Math.min(1, Number(root.media && root.media.progress || 0))) * 100) + "%"
                    color: theme.textMuted
                    font.pixelSize: 10
                }
            }
        }
    }

    /* Embedded text preview */
    Rectangle {
        visible: root.kind === "text" && root.available
        anchors.fill: parent
        color: theme.bg
        radius: 10
        border.width: 1
        border.color: theme.border
        clip: true

        Flickable {
            anchors.fill: parent
            anchors.margins: 10
            contentWidth: width
            contentHeight: textEdit.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            TextEdit {
                id: textEdit
                width: parent.width
                readOnly: true
                selectByMouse: true
                text: root.media && root.media.textPreview ? root.media.textPreview : "(empty file)"
                color: theme.text
                font.family: "monospace"
                font.pixelSize: 12
                wrapMode: TextEdit.Wrap
                textFormat: TextEdit.PlainText
            }
        }
    }

    /* Generic file attachment */
    Rectangle {
        visible: root.kind === "file"
        anchors.fill: parent
        radius: 10
        color: theme.surfaceAlt
        border.width: 1
        border.color: theme.border

        RowLayout {
            anchors.fill: parent
            anchors.margins: 10
            spacing: 10

            Rectangle {
                width: 36
                height: 36
                radius: 8
                color: theme.surface
                Text {
                    anchors.centerIn: parent
                    text: root.extLabel()
                    color: theme.accent
                    font.pixelSize: 10
                    font.weight: Font.Bold
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 1
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: root.mediaName.length > 0 ? root.mediaName : "File"
                    color: theme.text
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                    elide: Text.ElideMiddle
                }
                Text {
                    text: root.fmtSize(root.media ? root.media.size : 0) +
                          (root.available ? "" : " · fetching…")
                    color: theme.textMuted
                    font.pixelSize: 11
                }
            }
            AppButton {
                visible: root.available
                text: "Open"
                small: true
                onClicked: app.openLocalPath(root.media.filePath)
            }
            AppButton {
                visible: !root.available && !!(root.media && root.media.collection)
                text: "Download"
                small: true
                variant: "primary"
                onClicked: {
                    if (root.media && root.media.collection)
                        app.fetchCatalogMedia(root.media.collection,
                                              root.media.path || "")
                }
            }
        }
    }

    /* Pending placeholder for media that is being fetched (non-streamable) */
    Rectangle {
        visible: !root.available && root.kind !== "file" && !root.canPlayStream
        anchors.fill: parent
        radius: 10
        color: theme.surfaceAlt
        border.width: 1
        border.color: theme.border

        ColumnLayout {
            anchors.centerIn: parent
            width: Math.min(260, parent.width - 24)
            spacing: 6

            Text {
                Layout.fillWidth: true
                text: root.mediaName.length > 0 ? root.mediaName : "Media"
                color: theme.text
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideMiddle
                horizontalAlignment: Text.AlignHCenter
            }
            Text {
                Layout.alignment: Qt.AlignHCenter
                text: root.placeholderText()
                color: theme.textMuted
                font.pixelSize: 11
            }
            Rectangle {
                Layout.fillWidth: true
                height: 5
                radius: 3
                color: theme.surfaceHover
                Rectangle {
                    width: parent.width * Math.max(0, Math.min(1, Number(root.media && root.media.progress || 0)))
                    height: parent.height
                    radius: 3
                    color: theme.blue
                }
            }
        }
    }
}
