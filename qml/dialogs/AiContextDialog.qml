import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    objectName: "aiContextDialog"

    property string peerPk: ""
    property string peerName: ""
    property var messages: []
    property var selectedMap: ({})

    readonly property int selectedCount: {
        var count = 0;
        for (var key in selectedMap)
            if (selectedMap[key]) count++;
        return count;
    }

    signal attachSelected(var indices)

    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"

    function openFor(pk, name) {
        root.peerPk = pk || "";
        root.peerName = name || String(pk || "").substring(0, 8);
        root.messages = app.aiConversationMessages(root.peerPk, 80);
        root.selectedMap = ({});
        root.open();
    }

    function setSelected(index, checked) {
        var next = {};
        for (var key in root.selectedMap) {
            if (root.selectedMap[key] && Number(key) !== Number(index))
                next[key] = true;
        }
        if (checked)
            next[String(index)] = true;
        root.selectedMap = next;
    }

    function selectedIndices() {
        var out = [];
        for (var key in root.selectedMap)
            if (root.selectedMap[key])
                out.push(Number(key));
        out.sort(function(a, b) { return a - b; });
        return out;
    }

    width: Math.min(640, Overlay.overlay ? Overlay.overlay.width - 28 : 640)
    height: Math.min(660, Overlay.overlay ? Overlay.overlay.height - 32 : 660)
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 22
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: "#99000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: "Select messages as AI context"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            AppButton {
                text: "Close"
                iconName: "close"
                variant: "ghost"
                small: true
                accessibleName: "Close AI message context picker"
                onClicked: root.close()
            }
        }

        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "Only the messages you select from your conversation with " +
                  root.peerName +
                  " are sent with AI chat requests. Nothing else from your local history is included."
            color: theme.textMuted
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 180

            ListView {
                id: messageList
                objectName: "aiContextMessageList"
                anchors.fill: parent
                clip: true
                spacing: 5
                model: root.messages
                Accessible.role: Accessible.List
                Accessible.name: "Conversation messages to attach as AI context"

                delegate: Rectangle {
                    width: messageList.width
                    height: Math.max(54, messageRow.implicitHeight + 16)
                    radius: 8
                    color: theme.surfaceAlt
                    border.width: 1
                    border.color: root.selectedMap[String(modelData.index)]
                                  ? theme.accent : theme.border

                    RowLayout {
                        id: messageRow
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 9
                        anchors.rightMargin: 9
                        spacing: 8

                        Toggle {
                            checked: !!(root.selectedMap[String(modelData.index)])
                            accessibleName: "Include message from " +
                                            (modelData.sender || root.peerName) +
                                            " in AI context"
                            onToggled: function(value) {
                                root.setSelected(modelData.index, value);
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            spacing: 2
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: (modelData.outgoing
                                       ? "You"
                                       : (modelData.sender || root.peerName)) +
                                      (modelData.timestamp
                                       ? " · " + modelData.timestamp : "")
                                color: theme.accent
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: modelData.text || "(empty)"
                                color: theme.text
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                                maximumLineCount: 4
                                elide: Text.ElideRight
                                textFormat: Text.PlainText
                            }
                        }
                    }
                }
            }

            EmptyState {
                visible: root.messages.length === 0
                anchors.centerIn: parent
                width: Math.min(parent.width - 40, 380)
                iconName: "messages"
                title: "No local messages"
                subtitle: "There are no local messages in this conversation to attach."
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: root.selectedCount +
                      (root.selectedCount === 1 ? " message selected"
                                                : " messages selected")
                color: theme.textMuted
                font.pixelSize: 11
            }
            AppButton {
                text: "Cancel"
                variant: "ghost"
                small: true
                accessibleName: "Cancel message selection"
                onClicked: root.close()
            }
            AppButton {
                objectName: "aiContextAttachButton"
                text: "Attach selected"
                variant: "primary"
                small: true
                enabled: root.selectedCount > 0
                accessibleName: "Attach selected messages as explicit AI context"
                onClicked: root.attachSelected(root.selectedIndices())
            }
        }
    }
}
