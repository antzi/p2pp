import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    property string text: ""
    property string iconName: ""
    property string variant: "secondary" // primary | secondary | ghost | danger
    property bool small: false
    property string accessibleName: ""
    property string accessibleDescription: ""
    property bool keepText: false
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool iconOnly: iconName.length > 0 && !keepText &&
                                     typeof app !== "undefined" &&
                                     app.iconOnlyButtons
    signal clicked()

    implicitHeight: mobilePlatform ? (small ? 40 : 46) : (small ? 32 : 38)
    implicitWidth: iconOnly ? implicitHeight
                            : contentRow.implicitWidth + (small ? 20 : 28)
    opacity: enabled ? 1.0 : 0.45
    activeFocusOnTab: true

    Accessible.role: Accessible.Button
    Accessible.name: accessibleName.length > 0 ? accessibleName : (text.length > 0 ? text : iconName)
    Accessible.description: accessibleDescription
    Accessible.focusable: true
    Accessible.focused: activeFocus

    Keys.onPressed: function(event) {
        if (!root.enabled)
            return;
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
            event.key === Qt.Key_Space) {
            root.clicked();
            event.accepted = true;
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: 9
        color: {
            if (root.variant === "primary")
                return mouse.containsMouse && root.enabled ? theme.accentHover : theme.accent;
            if (root.variant === "danger")
                return mouse.containsMouse && root.enabled ? "#3A1D1F" : "#2A1719";
            if (root.variant === "ghost")
                return mouse.containsMouse && root.enabled ? theme.surfaceAlt : "transparent";
            return mouse.containsMouse && root.enabled ? theme.surfaceHover : theme.surfaceAlt;
        }
        border.width: root.variant === "secondary" ? 1 : 0
        border.color: theme.border
        Behavior on color { ColorAnimation { duration: 100 } }
    }

    RowLayout {
        id: contentRow
        anchors.centerIn: parent
        spacing: root.iconOnly ? 0 : 7
        Icon {
            visible: root.iconName !== ""
            name: root.iconName
            size: root.small ? 15 : 17
            color: root.variant === "primary" ? theme.onAccent
                   : (root.variant === "danger" ? theme.red : theme.text)
        }
        Text {
            visible: root.text !== "" && !root.iconOnly
            text: root.text
            color: root.variant === "primary" ? theme.onAccent
                   : (root.variant === "danger" ? theme.red : theme.text)
            font.pixelSize: root.mobilePlatform ? (root.small ? 13 : 14)
                                                : (root.small ? 12 : 13)
            font.weight: Font.Medium
        }
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: 1
        radius: 8
        color: "transparent"
        border.width: 2
        border.color: theme.accent
        visible: root.activeFocus
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        enabled: root.enabled
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            root.forceActiveFocus();
            root.clicked();
        }
    }

    ToolTip {
        visible: root.iconOnly && mouse.containsMouse
        delay: 500
        text: root.accessibleName.length > 0
              ? root.accessibleName
              : (root.text.length > 0 ? root.text : root.iconName)
    }
}
