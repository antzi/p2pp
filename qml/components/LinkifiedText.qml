import QtQuick

/* Plain text with clickable http(s) links rendered through the shared
   escaping/linkify helper. When hideLinks is enabled, bare URLs represented by
   link preview cards are removed from the displayed text. */
Text {
    id: root
    property string plainText: ""
    property bool hideLinks: false
    /* When clickable, clicking non-link text emits activated() while link and
       hashtag clicks still open their target. */
    property bool clickable: false
    property string activationDescription: ""
    readonly property string displayText: {
        if (!hideLinks)
            return plainText;
        return (typeof app !== "undefined") ? app.stripLinkPreviews(plainText) : plainText;
    }
    signal activated()
    textFormat: Text.RichText
    text: (typeof app !== "undefined") ? app.linkifyText(displayText) : displayText
    wrapMode: Text.Wrap
    Accessible.role: clickable ? Accessible.Button : Accessible.StaticText
    Accessible.name: displayText
    Accessible.description: activationDescription

    function handleLink(link) {
        if (typeof app !== "undefined")
            app.openExternalUrl(link);
    }

    onLinkActivated: function(link) {
        root.handleLink(link);
    }

    MouseArea {
        id: clickArea
        anchors.fill: parent
        enabled: root.clickable
        hoverEnabled: true
        cursorShape: {
            var link = root.linkAt(mouseX, mouseY);
            if (link && link.length > 0)
                return Qt.PointingHandCursor;
            return root.clickable ? Qt.PointingHandCursor : Qt.IBeamCursor;
        }
        onClicked: function(mouse) {
            var link = root.linkAt(mouse.x, mouse.y);
            if (link && link.length > 0) {
                root.handleLink(link);
                return;
            }
            if (root.clickable)
                root.activated();
        }
    }
}
