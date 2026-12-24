import QtQuick
import QtQuick.Controls

/* Small circled question-mark control that reveals explanatory text on demand.
   Keeps gray helper copy out of the normal information flow. */
Item {
    id: root
    property string text: ""
    property bool open: false
    implicitWidth: 22
    implicitHeight: 22

    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: "Show information"
    Accessible.description: text
    Accessible.focusable: true
    Accessible.focused: activeFocus
    Accessible.onPressAction: root.open = !root.open

    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
            event.key === Qt.Key_Space) {
            root.open = !root.open;
            event.accepted = true;
        } else if (event.key === Qt.Key_Escape) {
            root.open = false;
            event.accepted = true;
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: root.open ? theme.accentSoft : "transparent"
        border.width: root.activeFocus ? 2 : 1
        border.color: root.open || root.activeFocus ? theme.accent : theme.border
    }
    Text {
        anchors.centerIn: parent
        text: "?"
        color: root.open ? theme.accent : theme.textMuted
        font.pixelSize: 12
        font.weight: Font.Bold
    }
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            root.forceActiveFocus();
            root.open = !root.open;
        }
    }
    ToolTip {
        id: tip
        visible: root.open
        delay: 0
        timeout: 30000
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        contentItem: Text {
            width: Math.min(300, Overlay.overlay ? Overlay.overlay.width - 56 : 300)
            text: root.text
            color: theme.text
            font.pixelSize: 12
            lineHeight: 1.2
            wrapMode: Text.Wrap
        }
        background: Rectangle {
            color: theme.surfaceAlt
            radius: 9
            border.width: 1
            border.color: theme.accent
        }
        onClosed: root.open = false
    }
}
