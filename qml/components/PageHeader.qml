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
        anchors.right: actionsRow.left
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        spacing: 3

        Text {
            width: parent.width
            text: root.title
            color: theme.text
            font.pixelSize: 24
            font.weight: Font.Bold
            elide: Text.ElideRight
            maximumLineCount: 1
            Accessible.role: Accessible.Heading
            Accessible.name: root.title
        }
        Text {
            visible: root.subtitle.length > 0
            width: parent.width
            text: root.subtitle
            color: theme.textMuted
            font.pixelSize: 13
            elide: Text.ElideRight
            maximumLineCount: 1
            Accessible.role: Accessible.StaticText
            Accessible.name: root.subtitle
        }
    }

    RowLayout {
        id: actionsRow
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: 8
    }
}
