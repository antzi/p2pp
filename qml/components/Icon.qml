import QtQuick

/*
 * Vector icons rendered from inline SVG so they can be tinted to any theme
 * colour without shader effects (works with software and offscreen renderers).
 */
Item {
    id: root
    property string name: ""
    property color color: theme.textMuted
    property real size: 20
    implicitWidth: size
    implicitHeight: size
    Accessible.role: Accessible.Graphic
    Accessible.name: name

    readonly property var iconPaths: ({
        "peeria": '<circle cx="12" cy="12" r="8.5"/><circle cx="12" cy="12" r="2.2" fill="#FFFFFF" stroke="none"/><path d="M12 3.5v4M12 16.5v4M3.5 12h4M16.5 12h4"/>',
        "feed": '<rect x="3" y="4" width="18" height="16" rx="3"/><path d="M7 9h10M7 13h10M7 17h6"/>',
        "messages": '<path d="M4 6a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v9a2 2 0 0 1-2 2H9l-5 4V6z"/><path d="M8 9h8M8 12.5h5"/>',
        "ai": '<path d="M12 3l1.8 5.2L19 10l-5.2 1.8L12 17l-1.8-5.2L5 10l5.2-1.8L12 3z"/><path d="M18.5 15l.8 2.2 2.2.8-2.2.8-.8 2.2-.8-2.2-2.2-.8 2.2-.8.8-2.2z"/>',
        "people": '<circle cx="9" cy="8" r="3.2"/><path d="M3 20c0-3.2 2.7-5.5 6-5.5s6 2.3 6 5.5"/><circle cx="17" cy="9" r="2.4"/><path d="M16 14.6c2.8.4 5 2.4 5 5.4"/>',
        "transfers": '<path d="M8 5v14M4.5 15.5L8 19l3.5-3.5"/><path d="M16 19V5M12.5 8.5L16 5l3.5 3.5"/>',
        "profile": '<circle cx="12" cy="12" r="9"/><circle cx="12" cy="10" r="3"/><path d="M6.5 18.5c1.2-2.3 3.2-3.5 5.5-3.5s4.3 1.2 5.5 3.5"/>',
        "settings": '<path d="M4 7h16M4 12h16M4 17h16"/><circle cx="9" cy="7" r="2" fill="#FFFFFF"/><circle cx="15" cy="12" r="2" fill="#FFFFFF"/><circle cx="8" cy="17" r="2" fill="#FFFFFF"/>',
        "plus": '<path d="M12 5v14M5 12h14"/>',
        "send": '<path d="M21 3L3 10.5l7.5 3L14 21l7-18z"/><path d="M21 3l-10.5 10.5"/>',
        "download": '<path d="M12 4v11M8 11.5L12 15.5l4-4"/><path d="M5 19h14"/>',
        "upload": '<path d="M12 16V5M8 9l4-4 4 4"/><path d="M5 19h14"/>',
        "trash": '<path d="M4 7h16M9 7V4.5h6V7M6.5 7l1 12.5h9l1-12.5M10 11v5M14 11v5"/>',
        "edit": '<path d="M4 20l1-4L16.5 4.5a2 2 0 0 1 3 3L8 19l-4 1z"/><path d="M14.5 6.5l3 3"/>',
        "copy": '<rect x="8" y="8" width="11" height="12" rx="2"/><path d="M16 8V6a2 2 0 0 0-2-2H6a2 2 0 0 0-2 2v9a2 2 0 0 0 2 2h2"/>',
        "check": '<path d="M5 12.5l4.5 4.5L19 7"/>',
        "folder": '<path d="M3 7a2 2 0 0 1 2-2h4l2 2.5h8a2 2 0 0 1 2 2V18a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V7z"/>',
        "camera": '<path d="M4 8a2 2 0 0 1 2-2h2l1.5-2h5L16 6h2a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V8z"/><circle cx="12" cy="13" r="3.5"/>',
        "qr": '<rect x="3" y="3" width="7" height="7" rx="1"/><rect x="14" y="3" width="7" height="7" rx="1"/><rect x="3" y="14" width="7" height="7" rx="1"/><path d="M14 14h3v3h-3zM18 18h3v3h-3zM14 20h2M20 14h1"/>',
        "scan": '<path d="M4 8V5a1 1 0 0 1 1-1h3M16 4h3a1 1 0 0 1 1 1v3M20 16v3a1 1 0 0 1-1 1h-3M8 20H5a1 1 0 0 1-1-1v-3"/><path d="M4 12h16"/>',
        "heart": '<path d="M12 20s-7-4.4-7-10a4 4 0 0 1 7-2.6A4 4 0 0 1 19 10c0 5.6-7 10-7 10z"/>',
        "trust": '<path d="M12 3l7 3v5c0 4.5-3 8-7 10-4-2-7-5.5-7-10V6l7-3z"/><path d="M8.7 12l2.2 2.2 4.4-4.4"/>',
        "doubt": '<circle cx="12" cy="12" r="9"/><path d="M9.5 9a2.6 2.6 0 1 1 4.3 1.9c-.8.7-1.8 1.2-1.8 2.5"/><circle cx="12" cy="17" r="1" fill="#FFFFFF"/>',
        "spam": '<circle cx="12" cy="12" r="9"/><path d="M6.5 6.5l11 11"/>',
        "retention": '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.2 2"/>',
        "cleanup": '<path d="M4 7h16M9 7V4.5h6V7M6.5 7l1 12.5h9l1-12.5M10 11v5M14 11v5"/>',
        "moon": '<path d="M20 15.5A8.5 8.5 0 0 1 8.5 4a8.5 8.5 0 1 0 11.5 11.5z"/>',
        "back": '<path d="M15 5l-7 7 7 7"/>',
        "close": '<path d="M6 6l12 12M18 6L6 18"/>',
        "hash": '<path d="M9 4L7 20M17 4l-2 16M4 9h16M3 15h16"/>',
        "search": '<circle cx="10.5" cy="10.5" r="6"/><path d="M15 15l5 5"/>',
        "share": '<circle cx="6" cy="12" r="2.5"/><circle cx="17" cy="6" r="2.5"/><circle cx="17" cy="18" r="2.5"/><path d="M8.2 10.8l6.6-3.6M8.2 13.2l6.6 3.6"/>',
        "network": '<circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3c3 3 3 15 0 18M12 3c-3 3-3 15 0 18"/>',
        "play": '<path d="M7 4.5l12 7.5-12 7.5z" fill="#FFFFFF"/>',
        "link": '<path d="M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1.5 1.5"/><path d="M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.7 5.7l1.5-1.5"/>',
        "refresh": '<path d="M20 11a8 8 0 1 0-2.3 6.3"/><path d="M20 5v6h-6"/>'
    })

    function colorHex(c) {
        function h(v) {
            var s = Math.round(Math.max(0, Math.min(1, v)) * 255).toString(16);
            return s.length < 2 ? "0" + s : s;
        }
        return "#" + h(c.r) + h(c.g) + h(c.b);
    }

    readonly property string svgSource: {
        var body = iconPaths[name];
        if (!body)
            return "";
        var c = colorHex(color);
        var svg = '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" '
                + 'fill="none" stroke="' + c + '" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">'
                + body.replace(/#FFFFFF/g, c) + '</svg>';
        return "data:image/svg+xml;charset=utf-8," + encodeURIComponent(svg);
    }

    Image {
        anchors.fill: parent
        source: root.svgSource
        sourceSize: Qt.size(Math.ceil(root.size * 2), Math.ceil(root.size * 2))
        fillMode: Image.PreserveAspectFit
        smooth: true
        cache: false
    }
}
