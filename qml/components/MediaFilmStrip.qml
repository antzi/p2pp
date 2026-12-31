import QtQuick
import QtQuick.Controls

/* Horizontal film-roll of media thumbnails. All tiles use the same height;
   left/right scrolling reveals the rest of the media without wrapping.
   Type overlays and filenames are kept out of the strip. */
Item {
    id: root
    property var items: []
    property string senderPk: ""
    property int thumbSize: 112
    property real spacing: 8
    signal itemActivated(int index)

    readonly property int itemCount: (items && items.length) ? items.length : 0
    implicitHeight: thumbSize
    height: thumbSize
    visible: itemCount > 0

    ListView {
        id: filmList
        anchors.fill: parent
        orientation: ListView.Horizontal
        spacing: root.spacing
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.HorizontalFlick
        interactive: contentWidth > width
        model: root.items
        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

        delegate: MediaGalleryThumb {
            width: root.thumbSize
            height: root.thumbSize
            size: root.thumbSize
            media: modelData
            onActivated: root.itemActivated(index)
        }
    }
}
