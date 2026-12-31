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
    /* Appends an inline link right after the post text (same paragraph/line
       flow) instead of a separate line below the text. */
    property bool showSeeMore: false
    property string seeMoreLabel: "see more..."
    readonly property string displayText: {
        if (!hideLinks)
            return plainText;
        return (typeof app !== "undefined") ? app.stripLinkPreviews(plainText) : plainText;
    }
    readonly property string htmlText: {
        var base = (typeof app !== "undefined") ? app.linkifyText(displayText)
                                                : displayText;
        if (!showSeeMore || seeMoreLabel.length === 0)
            return base;
        var accent = (typeof theme !== "undefined" && theme && theme.accent)
                     ? String(theme.accent) : "#2DD4BF";
        return base + " <a href=\"peeria-see-more\" style=\"color:" + accent +
               "; text-decoration:none; font-weight:600;\">" +
               seeMoreLabel + "</a>";
    }
    signal activated()
    signal seeMoreActivated()
    textFormat: Text.RichText
    text: htmlText
    wrapMode: Text.Wrap
    Accessible.role: clickable ? Accessible.Button : Accessible.StaticText
    Accessible.name: displayText + (showSeeMore ? " " + seeMoreLabel : "")
    Accessible.description: activationDescription

    function handleLink(link) {
        if (link === "peeria-see-more") {
            root.seeMoreActivated();
            return;
        }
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
