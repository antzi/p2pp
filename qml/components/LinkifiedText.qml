import QtQuick

/* Plain text with clickable http(s) links rendered through the shared
   escaping/linkify helper. */
Text {
    id: root
    property string plainText: ""
    textFormat: Text.RichText
    text: (typeof app !== "undefined") ? app.linkifyText(plainText) : plainText
    wrapMode: Text.Wrap
    Accessible.role: Accessible.StaticText
    Accessible.name: plainText
    onLinkActivated: function(link) {
        if (typeof app !== "undefined")
            app.openExternalUrl(link);
    }
}
