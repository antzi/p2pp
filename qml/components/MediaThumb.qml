import QtQuick
import QtQuick.Layouts

/*
 * Compact media preview used in pickers and attachment chips.
 * Image files render directly, videos use a cached poster frame extracted by
 * the C++ VideoPosterCache (so large videos never spawn a decoder per tile),
 * text shows a snippet and other items get a recognisable kind badge.
 */
Rectangle {
    id: root
    property var media: ({})
    property int size: 56
    property string posterUrl: ""
    property bool posterImageReady: false

    readonly property string kind: (media && media.kind) ? media.kind : "file"
    readonly property string fileUrl: (media && media.fileUrl) ? media.fileUrl : ""
    readonly property string filePath: (media && media.filePath) ? media.filePath : ""
    readonly property string textPreview: (media && media.textPreview) ? media.textPreview : ""
    readonly property string mediaName: (media && media.name) ? media.name : ""
    readonly property bool available: {
        if (!media)
            return false;
        if (media.available !== undefined)
            return !!media.available;
        return fileUrl.length > 0;
    }
    readonly property bool hasMedia: !!(media && (media.infohash || media.name || fileUrl))
    readonly property bool imageShown: kind === "image" && available && fileUrl.length > 0
    readonly property bool videoPosterAvailable: kind === "video" && available &&
                                                 posterUrl.length > 0
    readonly property bool videoPosterShown: videoPosterAvailable && posterImageReady
    readonly property bool textShown: kind === "text" && available

    Accessible.role: Accessible.Graphic
    Accessible.name: mediaName.length > 0 ? mediaName : kind

    function extLabel() {
        var n = mediaName;
        var i = n.lastIndexOf(".");
        if (i < 0 || i === n.length - 1)
            return "FILE";
        var e = n.substring(i + 1).toUpperCase();
        return e.length > 4 ? e.substring(0, 4) : e;
    }

    function kindGlyph() {
        if (kind === "video") return "▶";
        if (kind === "audio") return "♪";
        if (kind === "image") return "▣";
        if (kind === "text") return "TXT";
        return extLabel();
    }

    function applyPosterUrl(url) {
        if (url === posterUrl)
            return;
        posterUrl = url;
        posterImageReady = false;
    }

    function refreshPoster() {
        if (kind === "video" && available && fileUrl.length > 0 && typeof app !== "undefined")
            applyPosterUrl(app.videoPosterUrl(fileUrl) || "");
        else
            applyPosterUrl("");
    }

    Component.onCompleted: refreshPoster()
    onKindChanged: refreshPoster()
    onFileUrlChanged: refreshPoster()
    onAvailableChanged: refreshPoster()
    onMediaChanged: refreshPoster()

    Connections {
        target: typeof app !== "undefined" ? app : null
        function onVideoPosterReady(source, url) {
            if (root.kind === "video" && url.length > 0 &&
                (source === root.fileUrl || source === root.filePath))
                root.applyPosterUrl(url);
        }
    }

    width: size
    height: size
    radius: 8
    color: theme.bg
    border.width: 1
    border.color: theme.border
    clip: true
    visible: hasMedia

    /* Image thumbnail */
    Image {
        visible: root.imageShown
        anchors.fill: parent
        source: visible ? root.fileUrl : ""
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        cache: false
        sourceSize: Qt.size(Math.ceil(root.size * 2), Math.ceil(root.size * 2))
    }

    /* Cached video poster frame (generated once, small JPEG). Keep the
       placeholder badge visible until the poster image is actually loaded so
       a pending/failed load never leaves a blank tile. */
    Image {
        visible: root.videoPosterAvailable
        opacity: root.posterImageReady ? 1 : 0
        anchors.fill: parent
        source: visible ? root.posterUrl : ""
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        cache: false
        sourceSize: Qt.size(Math.ceil(root.size * 2), Math.ceil(root.size * 2))
        onStatusChanged: {
            if (status === Image.Ready)
                root.posterImageReady = true;
            else if (status === Image.Error || status === Image.Null)
                root.posterImageReady = false;
        }
    }

    /* Text file preview */
    Rectangle {
        visible: root.textShown
        anchors.fill: parent
        color: theme.bg

        Text {
            anchors.fill: parent
            anchors.margins: 4
            text: root.textPreview.length > 0 ? root.textPreview : "(empty)"
            color: theme.text
            opacity: 0.9
            font.family: "monospace"
            font.pixelSize: 7
            lineHeight: 0.95
            wrapMode: Text.Wrap
            maximumLineCount: 7
            elide: Text.ElideRight
            textFormat: Text.PlainText
            clip: true
        }
    }

    /* Audio / generic file / video-while-poster-pending badges */
    Rectangle {
        visible: !root.imageShown && !root.videoPosterShown && !root.textShown
        anchors.fill: parent
        color: root.kind === "video" ? "#0B1220" : theme.surfaceAlt

        ColumnLayout {
            anchors.centerIn: parent
            spacing: 1

            Text {
                Layout.alignment: Qt.AlignHCenter
                text: root.available ? root.kindGlyph() : "…"
                color: root.kind === "video" || root.kind === "audio"
                       ? theme.accent : theme.textMuted
                font.pixelSize: root.kind === "text" ? 9 : (root.kind === "file" ? 10 : 17)
                font.weight: Font.Bold
            }
            Text {
                visible: root.kind === "audio" || root.kind === "video"
                Layout.alignment: Qt.AlignHCenter
                text: root.kind === "audio" ? "AUDIO"
                      : (root.available ? "VIDEO" : "···")
                color: theme.textMuted
                font.pixelSize: 6
                font.weight: Font.DemiBold
            }
        }
    }

    /* Play badge on video poster thumbnails */
    Rectangle {
        visible: root.videoPosterShown
        anchors.centerIn: parent
        width: Math.round(root.size * 0.42)
        height: width
        radius: width / 2
        color: "#99000000"
        border.width: 1
        border.color: "#55FFFFFF"
        Text {
            anchors.centerIn: parent
            anchors.leftMargin: 2
            text: "▶"
            color: "#FFFFFF"
            font.pixelSize: Math.max(8, Math.round(root.size * 0.2))
        }
    }

    /* Fetching progress bar for unavailable media */
    Rectangle {
        visible: !root.available && root.kind !== "file"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 3
        color: theme.surfaceHover
        Rectangle {
            width: parent.width * Math.max(0, Math.min(1, Number(root.media && root.media.progress || 0)))
            height: parent.height
            color: theme.blue
        }
    }
}
