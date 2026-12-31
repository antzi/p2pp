import QtQuick

/* Clean media thumbnail used in film strips and the detailed post gallery.
   Only video tiles carry an overlay badge/play hint; filenames and image type
   labels stay out of the thumbnail and appear in the full-screen viewer. */
Rectangle {
    id: root
    property var media: ({})
    property int size: 150
    signal activated()

    readonly property string kind: (media && media.kind) ? media.kind : "file"
    readonly property string mediaName: (media && media.name) ? media.name : ""
    readonly property string textPreview: (media && media.textPreview) ? media.textPreview : ""
    readonly property bool hasMedia: !!(media && (media.infohash || media.collection ||
                                                  media.name || media.fileUrl))

    width: size
    height: size
    radius: 10
    color: theme.bg
    border.width: 1
    border.color: theme.border
    clip: true
    visible: hasMedia
    activeFocusOnTab: true

    Accessible.role: Accessible.Button
    Accessible.name: "Open " + kindLabel() + (mediaName.length > 0 ? " " + mediaName : "")
    Accessible.description: "Open full-screen media viewer"
    Accessible.focusable: true
    Accessible.focused: activeFocus

    function kindLabel() {
        if (kind === "image") return "image";
        if (kind === "video") return "video";
        if (kind === "audio") return "audio";
        if (kind === "text") return "text";
        return "file";
    }

    function activate() {
        if (hasMedia)
            activated();
    }

    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
            event.key === Qt.Key_Space) {
            root.activate();
            event.accepted = true;
        }
    }

    MediaThumb {
        width: root.size
        height: root.size
        size: root.size
        media: root.media
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: 1
        radius: 9
        color: "transparent"
        border.width: 2
        border.color: theme.accent
        visible: root.activeFocus
        z: 10
    }

    /* Overlay labels are only used on videos; images stay clean. */
    Rectangle {
        visible: root.kind === "video"
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.margins: 6
        width: kindText.implicitWidth + 12
        height: 18
        radius: 9
        color: "#B0000000"
        z: 5
        Text {
            id: kindText
            anchors.centerIn: parent
            text: root.kindLabel().toUpperCase()
            color: "#FFFFFF"
            font.pixelSize: 8
            font.weight: Font.DemiBold
        }
    }

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            root.forceActiveFocus();
            root.activate();
        }
    }
}
