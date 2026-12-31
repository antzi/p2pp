import QtQuick
import QtQuick.Layouts

/* Compact removable chips for local files attached to a comment draft. */
Item {
    id: root
    objectName: "commentAttachmentChips"
    property var attachments: []
    readonly property int count: (attachments && attachments.length) ? attachments.length : 0
    signal removeRequested(int index)
    visible: count > 0
    implicitWidth: 0
    implicitHeight: visible ? flow.implicitHeight : 0

    Flow {
        id: flow
        width: root.width
        spacing: 6

        Repeater {
            model: root.attachments
            delegate: Rectangle {
                id: chipRoot
                readonly property var preview:
                    modelData.preview
                        ? modelData.preview
                        : app.localMediaPreview(modelData.path, modelData.name)
                width: Math.min(220, root.width > 0 ? root.width : 220)
                height: 58
                radius: 9
                color: theme.surfaceAlt
                border.width: 1
                border.color: theme.border

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 6
                    spacing: 7
                    MediaThumb {
                        Layout.preferredWidth: 44
                        Layout.preferredHeight: 44
                        size: 44
                        media: chipRoot.preview
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        spacing: 1
                        Text {
                            Layout.fillWidth: true
                            text: modelData.name || "attachment"
                            color: theme.text
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                            elide: Text.ElideMiddle
                            maximumLineCount: 1
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.kindLabel(preview.kind || "file") +
                                  (Number(preview.size || 0) > 0
                                   ? " · " + root.fmtSize(preview.size) : "")
                            color: theme.textMuted
                            font.pixelSize: 9
                            elide: Text.ElideRight
                            maximumLineCount: 1
                        }
                    }
                    AppButton {
                        iconName: "close"
                        variant: "ghost"
                        small: true
                        accessibleName: "Remove comment attachment"
                        onClicked: root.removeRequested(index)
                    }
                }
            }
        }
    }

    function kindLabel(kind) {
        if (kind === "image") return "Image";
        if (kind === "video") return "Video";
        if (kind === "audio") return "Audio";
        if (kind === "text") return "Text";
        return "File";
    }

    function fmtSize(bytes) {
        var n = Number(bytes || 0);
        var units = ["B", "KiB", "MiB", "GiB"];
        var i = 0;
        while (n >= 1024 && i < units.length - 1) { n /= 1024; i++; }
        return (i === 0 ? Math.round(n) : n.toFixed(1)) + " " + units[i];
    }
}
