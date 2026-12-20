import QtQuick

Item {
    id: root
    property bool checked: false
    property string accessibleName: ""
    property string accessibleDescription: ""
    signal toggled(bool checked)

    implicitWidth: 42
    implicitHeight: 24
    opacity: enabled ? 1.0 : 0.5
    activeFocusOnTab: true

    Accessible.role: Accessible.CheckBox
    Accessible.name: accessibleName.length > 0
                    ? accessibleName + (checked ? ", on" : ", off")
                    : (checked ? "On" : "Off")
    Accessible.description: accessibleDescription
    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.focusable: true
    Accessible.focused: activeFocus

    Keys.onPressed: function(event) {
        if (!root.enabled)
            return;
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
            event.key === Qt.Key_Space) {
            root.toggled(!root.checked);
            event.accepted = true;
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: 12
        color: root.checked ? theme.accent : theme.surfaceAlt
        border.width: 1
        border.color: root.checked ? theme.accent : theme.border
        Behavior on color { ColorAnimation { duration: 120 } }
    }

    Rectangle {
        width: 18
        height: 18
        radius: 9
        anchors.verticalCenter: parent.verticalCenter
        x: root.checked ? parent.width - width - 3 : 3
        color: root.checked ? theme.onAccent : theme.textMuted
        Behavior on x { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -2
        radius: 14
        color: "transparent"
        border.width: 2
        border.color: theme.accent
        visible: root.activeFocus
    }

    MouseArea {
        anchors.fill: parent
        enabled: root.enabled
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            root.forceActiveFocus();
            root.toggled(!root.checked);
        }
    }
}
