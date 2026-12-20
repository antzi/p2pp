import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property string iconName: ""
    property string label: ""
    property bool active: false
    property int badge: 0
    property bool compact: false
    property string accessibleDescription: ""
    signal clicked()

    activeFocusOnTab: true

    Accessible.role: Accessible.PageTab
    Accessible.name: label + (badge > 0 ? (", " + (badge > 99 ? "99+" : badge) + " unread") : "")
    Accessible.description: accessibleDescription
    Accessible.focusable: true
    Accessible.focused: activeFocus

    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
            event.key === Qt.Key_Space) {
            root.clicked();
            event.accepted = true;
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: 9
        color: root.active ? theme.accentSoft
                           : (mouse.containsMouse ? theme.surfaceAlt : "transparent")
        Behavior on color { ColorAnimation { duration: 100 } }
    }

    Rectangle {
        visible: !root.compact && root.active
        width: 3
        height: 20
        radius: 2
        color: theme.accent
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
    }

    RowLayout {
        visible: !root.compact
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 10
        spacing: 12

        Icon {
            name: root.iconName
            size: 19
            color: root.active ? theme.accent : theme.textMuted
        }
        Text {
            Layout.fillWidth: true
            text: root.label
            color: root.active ? theme.text : theme.textMuted
            font.pixelSize: 14
            font.weight: root.active ? Font.DemiBold : Font.Normal
            elide: Text.ElideRight
        }
        Rectangle {
            visible: root.badge > 0
            width: Math.max(20, badgeText.implicitWidth + 10)
            height: 20
            radius: 10
            color: theme.accent
            Text {
                id: badgeText
                anchors.centerIn: parent
                text: root.badge > 99 ? "99+" : root.badge
                color: theme.onAccent
                font.pixelSize: 11
                font.weight: Font.Bold
            }
        }
    }

    ColumnLayout {
        visible: root.compact
        anchors.centerIn: parent
        spacing: 3

        Icon {
            Layout.alignment: Qt.AlignHCenter
            name: root.iconName
            size: 21
            color: root.active ? theme.accent : theme.textMuted
        }
        Text {
            Layout.alignment: Qt.AlignHCenter
            text: root.label
            color: root.active ? theme.text : theme.textMuted
            font.pixelSize: 10
            font.weight: root.active ? Font.DemiBold : Font.Normal
        }
    }

    Rectangle {
        visible: root.compact && root.badge > 0
        width: 16
        height: 16
        radius: 8
        color: theme.accent
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.horizontalCenterOffset: 12
        y: 5
        Text {
            anchors.centerIn: parent
            text: root.badge > 9 ? "9+" : root.badge
            color: theme.onAccent
            font.pixelSize: 9
            font.weight: Font.Bold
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
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            root.forceActiveFocus();
            root.clicked();
        }
    }
}
