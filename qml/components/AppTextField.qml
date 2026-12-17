import QtQuick
import QtQuick.Controls

TextField {
    id: root
    property bool mono: false

    color: theme.text
    placeholderTextColor: theme.textMuted
    selectionColor: theme.accent
    selectedTextColor: theme.onAccent
    selectByMouse: true
    font.pixelSize: 13
    font.family: mono ? "monospace" : Qt.application.font.family
    leftPadding: 12
    rightPadding: 12
    topPadding: 9
    bottomPadding: 9

    background: Rectangle {
        radius: 9
        color: root.readOnly ? theme.bg : theme.surfaceAlt
        border.width: 1
        border.color: root.activeFocus ? theme.accent : theme.border
        Behavior on border.color { ColorAnimation { duration: 100 } }
    }
}
