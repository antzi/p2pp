import QtQuick
import QtQuick.Controls

TextField {
    id: root
    property bool mono: false
    property string accessibleName: ""
    property string accessibleDescription: ""

    Accessible.role: Accessible.EditableText
    Accessible.name: accessibleName.length > 0 ? accessibleName : placeholderText
    Accessible.description: accessibleDescription
    Accessible.focusable: true
    Accessible.focused: activeFocus

    color: theme.text
    placeholderTextColor: theme.textMuted
    selectionColor: theme.accent
    selectedTextColor: theme.onAccent
    /* TextField's default implicitWidth grows with long content (e.g. 64-hex
       keys), which can force RowLayouts wider than narrow phone screens.
       Layouts set an explicit fill/preferred width instead. */
    implicitWidth: 0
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
