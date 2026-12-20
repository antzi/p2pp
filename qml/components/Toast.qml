import QtQuick

Rectangle {
    id: root
    property string message: ""
    opacity: 0
    visible: opacity > 0
    width: Math.min(460, toastText.implicitWidth + 44)
    height: 40
    radius: 10
    color: theme.surfaceAlt
    border.width: 1
    border.color: theme.border

    Accessible.role: Accessible.AlertMessage
    Accessible.name: message
    Accessible.focusable: false

    Text {
        id: toastText
        anchors.centerIn: parent
        text: root.message
        color: theme.text
        font.pixelSize: 13
        elide: Text.ElideRight
        width: Math.min(implicitWidth, 420)
    }

    function show(msg) {
        if (!msg || msg.length === 0)
            return;
        message = msg;
        opacity = 1;
        hideTimer.restart();
    }

    Timer {
        id: hideTimer
        interval: 3200
        onTriggered: root.opacity = 0
    }

    Behavior on opacity { NumberAnimation { duration: 180 } }
}
