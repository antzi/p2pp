import QtQuick

Rectangle {
    id: root
    property string name: ""
    property string pk: ""
    property real size: 40
    implicitWidth: size
    implicitHeight: size
    radius: size / 2
    Accessible.role: Accessible.Graphic
    Accessible.name: (name && name.trim().length > 0) ? name : (pk.length > 0 ? pk : "Avatar")
    color: {
        var palette = ["#1F4E4A", "#2A3F63", "#4A3560", "#5A3E2B", "#274A2F", "#4B2E3B"];
        var s = (root.name && root.name.trim().length > 0) ? root.name.trim() : (root.pk || "?");
        var h = 0;
        for (var i = 0; i < s.length; i++)
            h = (h * 31 + s.charCodeAt(i)) >>> 0;
        return palette[h % palette.length];
    }

    Text {
        anchors.centerIn: parent
        text: {
            var s = (root.name && root.name.trim().length > 0) ? root.name.trim()
                  : (root.pk && root.pk.length > 0 ? root.pk : "?");
            return s.charAt(0).toUpperCase();
        }
        color: theme.text
        font.pixelSize: Math.round(root.size * 0.42)
        font.weight: Font.DemiBold
    }
}
