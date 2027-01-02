import QtQuick
import QtQuick.Layouts

/* Comment attachment grid. Attachments are commenter-owned catalog
   collections: unavailable items are never auto-fetched; the user taps to
   request metadata/content explicitly. Active content is download-only. */
Item {
    id: root
    objectName: "commentMediaGrid"
    property string postId: ""
    property string commentId: ""
    property string commentAuthorPk: ""
    property var items: []
    readonly property int count: (items && items.length) ? items.length : 0
    readonly property int tileSize: width > 0 && width < 380 ? 78 : (count === 1 ? 132 : 92)
    readonly property var displayItems: {
        var out = [];
        for (var i = 0; i < count; i++) {
            var src = items[i] || ({});
            var copy = {};
            for (var k in src) copy[k] = src[k];
            if (root.isActiveMime(copy.mime)) copy.kind = "file";
            out.push(copy);
        }
        return out;
    }
    visible: count > 0
    implicitWidth: 0
    implicitHeight: visible ? flow.implicitHeight : 0

    function isActiveMime(mime) {
        var m = String(mime || "").toLowerCase().split(";")[0].trim();
        return m === "image/svg+xml" || m === "application/pdf" ||
               m.indexOf("html") >= 0 || m.indexOf("javascript") >= 0 ||
               m === "text/xml" || m === "application/xml";
    }

    function activateItem(index) {
        var media = root.displayItems[index] || ({});
        if (media.available) {
            viewer.openGallery(root.displayItems, index, root.commentAuthorPk);
            return;
        }
        if (!media.collection || !media.path) {
            app.showToast("Attachment is unavailable");
            return;
        }
        app.fetchCommentAttachment(root.postId, root.commentId,
                                   media.collection, media.path);
    }

    Flow {
        id: flow
        width: root.width
        spacing: 8

        Repeater {
            model: root.displayItems
            delegate: Item {
                id: tile
                width: root.tileSize
                height: root.tileSize + tileLabel.implicitHeight + 4 +
                        (altLabel.visible ? altLabel.implicitHeight + 2 : 0)

                MediaGalleryThumb {
                    id: thumb
                    width: root.tileSize
                    height: root.tileSize
                    size: root.tileSize
                    media: modelData
                    onActivated: root.activateItem(index)
                }

                Rectangle {
                    visible: !modelData.available
                    anchors.fill: thumb
                    radius: 10
                    color: "#A0000000"
                    Accessible.ignored: true
                    Text {
                        anchors.centerIn: parent
                        width: parent.width - 10
                        text: Number(modelData.progress || 0) > 0
                              ? Math.round(Number(modelData.progress || 0) * 100) + "%"
                              : "Load"
                        color: "#FFFFFF"
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                    }
                }

                Text {
                    id: tileLabel
                    anchors.top: thumb.bottom
                    anchors.topMargin: 3
                    width: parent.width
                    text: {
                        if (modelData.available)
                            return modelData.name || "Attachment";
                        return Number(modelData.progress || 0) > 0
                               ? "Loading attachment…" : "Load attachment";
                    }
                    color: modelData.available ? theme.textMuted : theme.accent
                    font.pixelSize: 9
                    elide: Text.ElideMiddle
                    maximumLineCount: 1
                    horizontalAlignment: Text.AlignHCenter
                }

                Text {
                    id: altLabel
                    visible: !!(modelData.altText && String(modelData.altText).length > 0)
                    anchors.top: tileLabel.bottom
                    anchors.topMargin: 2
                    width: parent.width
                    text: modelData.altText || ""
                    color: theme.textMuted
                    font.pixelSize: 8
                    elide: Text.ElideRight
                    maximumLineCount: 2
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                    Accessible.name: "Attachment description: " + text
                }
            }
        }
    }

    MediaGalleryViewer {
        id: viewer
    }
}
