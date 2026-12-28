import QtQuick

/* Plain text with clickable http(s) links rendered through the shared
   escaping/linkify helper. When hideLinks is enabled, bare URLs represented by
   link preview cards are removed from the displayed text. */
Text {
    id: root
    property string plainText: ""
    property bool hideLinks: false
    readonly property string displayText: {
        if (!hideLinks)
            return plainText;
        return (typeof app !== "undefined") ? app.stripLinkPreviews(plainText) : plainText;
    }
    textFormat: Text.RichText
    text: (typeof app !== "undefined") ? app.linkifyText(displayText) : displayText
    wrapMode: Text.Wrap
    Accessible.role: Accessible.StaticText
    Accessible.name: displayText
    onLinkActivated: function(link) {
        if (typeof app !== "undefined")
            app.openExternalUrl(link);
    }
}
