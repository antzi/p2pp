import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property string title: ""
    property string subtitle: ""
    default property alias actions: actionsRow.data
    implicitHeight: 62

    Column {
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
        spacing: 3

        Text {
            text: root.title
            color: theme.text
            font.pixelSize: 24
            font.weight: Font.Bold
        }
        Text {
            visible: root.subtitle.length > 0
            text: root.subtitle
            color: theme.textMuted
            font.pixelSize: 13
        }
    }

    RowLayout {
        id: actionsRow
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: 8
    }
}
