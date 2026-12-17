import QtQuick
import QtQuick.Layouts
import "../components"

Item {
    id: root

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "Messages"
        subtitle: "Private conversations with your people"
    }

    RowLayout {
        anchors.top: header.bottom
        anchors.topMargin: 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.bottomMargin: 24
        spacing: 16

        Rectangle {
            Layout.preferredWidth: 290
            Layout.fillHeight: true
            radius: 14
            color: theme.surface
            border.width: 1
            border.color: theme.border

            ListView {
                id: contactList
                anchors.fill: parent
                anchors.margins: 8
                clip: true
                spacing: 4
                model: contacts

                delegate: Rectangle {
                    width: contactList.width
                    height: 62
                    radius: 9
                    color: app.currentPeerPk === model.pkHex ? theme.accentSoft
                           : (rowMouse.containsMouse ? theme.surfaceAlt : "transparent")
                    Behavior on color { ColorAnimation { duration: 100 } }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 10

                        Avatar {
                            name: model.displayName
                            pk: model.pkHex
                            size: 36
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Text {
                                Layout.fillWidth: true
                                text: model.displayName
                                color: theme.text
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                text: model.lastMessage.length > 0 ? model.lastMessage : model.shortId
                                color: theme.textMuted
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }
                        Rectangle {
                            visible: model.unread > 0
                            width: 20
                            height: 20
                            radius: 10
                            color: theme.accent
                            Text {
                                anchors.centerIn: parent
                                text: model.unread > 99 ? "99+" : model.unread
                                color: theme.onAccent
                                font.pixelSize: 10
                                font.weight: Font.Bold
                            }
                        }
                    }

                    MouseArea {
                        id: rowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: app.selectConversation(model.pkHex)
                    }
                }
            }

            EmptyState {
                visible: contacts.count === 0
                anchors.centerIn: parent
                width: parent.width - 16
                iconName: "people"
                title: "No contacts yet"
                subtitle: "Add people from the People page to start messaging."
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 14
            color: theme.surface
            border.width: 1
            border.color: theme.border
            clip: true

            EmptyState {
                visible: app.currentPeerPk.length === 0
                anchors.centerIn: parent
                width: parent.width - 48
                iconName: "messages"
                title: "Select a conversation"
                subtitle: "Choose a contact on the left to read and send messages."
            }

            ColumnLayout {
                visible: app.currentPeerPk.length > 0
                anchors.fill: parent
                spacing: 0

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 62
                    color: "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 18
                        anchors.rightMargin: 18
                        spacing: 12

                        Avatar {
                            name: app.currentPeerName
                            pk: app.currentPeerPk
                            size: 36
                        }
                        ColumnLayout {
                            spacing: 1
                            Text {
                                text: app.currentPeerName
                                color: theme.text
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Text {
                                text: app.currentPeerPk.substring(0, 16) + "…"
                                color: theme.textMuted
                                font.pixelSize: 11
                                font.family: "monospace"
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }
                    Rectangle {
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: 1
                        color: theme.border
                    }
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    EmptyState {
                        visible: conversation.count === 0
                        anchors.centerIn: parent
                        width: parent.width - 48
                        iconName: "messages"
                        title: "No messages yet"
                        subtitle: "Say hello — messages are delivered directly to your contact, and queued while they are offline."
                    }

                    ListView {
                        id: msgList
                        anchors.fill: parent
                        visible: conversation.count > 0
                        clip: true
                        spacing: 6
                        model: conversation
                        onCountChanged: if (count > 0) Qt.callLater(positionViewAtEnd)

                        delegate: Item {
                            id: msgDelegate
                            width: msgList.width
                            height: bubble.height + 22

                            readonly property real maxBubbleWidth: Math.max(160, msgList.width * 0.72)

                            TextMetrics {
                                id: metrics
                                font.pixelSize: 13
                                text: model.text
                            }

                            Rectangle {
                                id: bubble
                                anchors.right: model.outgoing ? parent.right : undefined
                                anchors.left: model.outgoing ? undefined : parent.left
                                anchors.leftMargin: 16
                                anchors.rightMargin: 16
                                width: Math.min(msgDelegate.maxBubbleWidth, metrics.advanceWidth + 30)
                                height: bubbleText.implicitHeight + 22
                                radius: 12
                                color: model.outgoing ? theme.accentSoft : theme.surfaceAlt
                                border.width: 1
                                border.color: model.outgoing ? "#1E5E59" : theme.border

                                Text {
                                    id: bubbleText
                                    x: 15
                                    y: 11
                                    width: bubble.width - 30
                                    text: model.text
                                    color: theme.text
                                    font.pixelSize: 13
                                    wrapMode: Text.Wrap
                                    lineHeight: 1.2
                                }
                            }

                            Text {
                                anchors.top: bubble.bottom
                                anchors.topMargin: 4
                                anchors.right: model.outgoing ? parent.right : undefined
                                anchors.left: model.outgoing ? undefined : parent.left
                                anchors.rightMargin: 20
                                anchors.leftMargin: 20
                                text: model.timestamp
                                color: theme.textMuted
                                font.pixelSize: 10
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 68
                    color: "transparent"

                    Rectangle {
                        anchors.top: parent.top
                        width: parent.width
                        height: 1
                        color: theme.border
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 16
                        anchors.rightMargin: 16
                        spacing: 10

                        AppTextField {
                            id: msgInput
                            Layout.fillWidth: true
                            placeholderText: "Write a message…"
                            onAccepted: {
                                if (msgInput.text.trim().length > 0) {
                                    app.sendMessage(msgInput.text);
                                    msgInput.text = "";
                                }
                            }
                        }
                        AppButton {
                            text: "Send"
                            iconName: "send"
                            variant: "primary"
                            enabled: msgInput.text.trim().length > 0
                            onClicked: {
                                if (msgInput.text.trim().length > 0) {
                                    app.sendMessage(msgInput.text);
                                    msgInput.text = "";
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Connections {
        target: app
        function onConversationReset() {
            Qt.callLater(function() {
                if (msgList.count > 0)
                    msgList.positionViewAtEnd();
            });
        }
        function onCurrentPeerChanged() {
            msgInput.text = "";
        }
    }
}
