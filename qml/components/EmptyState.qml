import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property string iconName: "feed"
    property string title: ""
    property string subtitle: ""
    implicitHeight: col.implicitHeight
    implicitWidth: col.implicitWidth

    Accessible.role: Accessible.Grouping
    Accessible.name: title + (subtitle.length > 0 ? ". " + subtitle : "")

    ColumnLayout {
        id: col
        anchors.centerIn: parent
        width: Math.min(400, root.width > 0 ? root.width - 48 : 400)
        spacing: 8

        Rectangle {
            Layout.alignment: Qt.AlignHCenter
            width: 56
            height: 56
            radius: 28
            color: theme.surfaceAlt
            border.width: 1
            border.color: theme.border
            Icon {
                anchors.centerIn: parent
                name: root.iconName
                size: 24
                color: theme.textMuted
            }
        }
        Text {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 4
            text: root.title
            color: theme.text
            font.pixelSize: 16
            font.weight: Font.DemiBold
        }
        Text {
            Layout.alignment: Qt.AlignHCenter
            Layout.fillWidth: true
            text: root.subtitle
            color: theme.textMuted
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            lineHeight: 1.25
        }
    }
}
