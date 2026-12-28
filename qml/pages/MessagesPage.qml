import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    objectName: "messagesPage"
    signal openMediaTheater(string url, string name, string kind, string posterUrl)
    property var localAttachments: []
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: root.width < 760 || root.mobilePlatform

    function focusMessageInput() {
        msgInput.forceActiveFocus();
    }

    Shortcut {
        sequence: "Ctrl+Return"
        enabled: root.visible && app.currentPeerPk.length > 0 &&
                 (msgInput.text.trim().length > 0 || root.localAttachments.length > 0)
        onActivated: root.sendCurrent()
    }

    function urlToPath(u) {
        var s = u.toString();
        if (s.indexOf("file://") === 0)
            return decodeURIComponent(s.substring(7));
        return s;
    }

    function fileNameFromPath(p) {
        var s = p.replace(/\\/g, "/");
        var idx = s.lastIndexOf("/");
        return idx >= 0 ? s.substring(idx + 1) : s;
    }

    function addLocalAttachment(path, name) {
        if (!path || path.length === 0)
            return;
        var list = root.localAttachments.slice();
        for (var i = 0; i < list.length; i++) {
            if (list[i].path === path)
                return;
        }
        list.push({
            path: path,
            name: (name && name.length > 0) ? name : root.fileNameFromPath(path)
        });
        root.localAttachments = list;
    }

    function removeLocalAttachment(index) {
        var list = root.localAttachments.slice();
        list.splice(index, 1);
        root.localAttachments = list;
    }

    function contactPrefillName() {
        var name = app.currentPeerName || "";
        if (name === app.currentPeerPk.substring(0, 8))
            return "";
        return name;
    }

    function sendCurrent() {
        var text = msgInput.text.trim();
        if (app.currentPeerPk.length === 0 ||
                (text.length === 0 && root.localAttachments.length === 0))
            return;
        if (root.localAttachments.length > 0) {
            var paths = [];
            var names = [];
            for (var i = 0; i < root.localAttachments.length; i++) {
                paths.push(root.localAttachments[i].path);
                names.push(root.localAttachments[i].name);
            }
            app.sendMessageWithMediaList(text, paths, names);
        } else {
            app.sendMessage(text);
        }
        msgInput.text = "";
        root.localAttachments = [];
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: root.narrow ? 16 : 28
        anchors.rightMargin: root.narrow ? 16 : 28
        anchors.topMargin: root.narrow ? 14 : 22
        title: "Messages"
        subtitle: "Private conversations with your people"
    }

    RowLayout {
        anchors.top: header.bottom
        anchors.topMargin: 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.narrow ? 14 : 28
        anchors.rightMargin: root.narrow ? 14 : 28
        anchors.bottomMargin: root.narrow ? 14 : 24
        spacing: root.narrow ? 0 : 16

        Rectangle {
            visible: !root.narrow || app.currentPeerPk.length === 0
            Layout.preferredWidth: root.narrow ? 100 : 290
            Layout.fillWidth: root.narrow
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
                model: conversations
                Accessible.role: Accessible.List
                Accessible.name: "Conversations"

                delegate: Rectangle {
                    width: contactList.width
                    height: 62
                    radius: 9
                    activeFocusOnTab: true
                    Accessible.role: Accessible.ListItem
                    Accessible.name: model.displayName +
                                      (model.isRequest ? ", message request" :
                                       (!model.isContact ? ", allowed conversation" : "")) +
                                      (model.unread > 0 ? ", " + model.unread + " unread" : "")
                    Accessible.description: model.lastMessage.length > 0
                                            ? model.lastMessage : model.shortId
                    Accessible.focusable: true
                    Accessible.focused: activeFocus
                    color: app.currentPeerPk === model.pkHex ? theme.accentSoft
                           : (rowMouse.containsMouse ? theme.surfaceAlt : "transparent")
                    Behavior on color { ColorAnimation { duration: 100 } }

                    Keys.onPressed: function(event) {
                        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
                            event.key === Qt.Key_Space) {
                            app.selectConversation(model.pkHex);
                            event.accepted = true;
                        }
                    }

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 1
                        radius: 8
                        color: "transparent"
                        border.width: 2
                        border.color: theme.accent
                        visible: parent.activeFocus
                        z: 10
                    }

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
                            Layout.minimumWidth: 0
                            spacing: 2
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 6
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: model.displayName
                                    color: theme.text
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                                Rectangle {
                                    visible: model.isRequest || !model.isContact
                                    width: requestLabel.implicitWidth + 12
                                    height: 16
                                    radius: 8
                                    color: theme.surfaceAlt
                                    border.width: 1
                                    border.color: model.isRequest ? theme.amber : theme.border
                                    Text {
                                        id: requestLabel
                                        anchors.centerIn: parent
                                        text: model.isRequest ? "Request" : "Not in contacts"
                                        color: model.isRequest ? theme.amber : theme.textMuted
                                        font.pixelSize: 9
                                        font.weight: Font.DemiBold
                                    }
                                }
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
                        onClicked: {
                            parent.forceActiveFocus();
                            app.selectConversation(model.pkHex);
                        }
                    }
                }
            }

            EmptyState {
                visible: conversations.count === 0
                anchors.centerIn: parent
                width: parent.width - 16
                iconName: "people"
                title: "No conversations yet"
                subtitle: "Add people from the People page to start messaging. Messages from people outside your contacts appear here as requests."
            }
        }

        Rectangle {
            visible: !root.narrow || app.currentPeerPk.length > 0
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
                subtitle: root.narrow
                          ? "Choose a contact to read and send messages."
                          : "Choose a contact on the left to read and send messages."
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
                        anchors.leftMargin: root.narrow ? 12 : 18
                        anchors.rightMargin: root.narrow ? 12 : 18
                        spacing: 12

                        Avatar {
                            name: app.currentPeerName
                            pk: app.currentPeerPk
                            size: 36
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            spacing: 1
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: app.currentPeerName
                                color: theme.text
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: app.currentPeerPk.substring(0, 16) + "…"
                                color: theme.textMuted
                                font.pixelSize: 11
                                font.family: "monospace"
                                elide: Text.ElideMiddle
                                maximumLineCount: 1
                            }
                        }
                        AppButton {
                            visible: app.currentPeerIsRequest
                            text: root.narrow ? "Allow" : "Allow conversation"
                            iconName: "check"
                            variant: "primary"
                            small: true
                            accessibleName: "Allow conversation with " + app.currentPeerName
                            onClicked: app.acceptConversationRequest(app.currentPeerPk)
                        }
                        AppButton {
                            visible: app.currentPeerIsRequest
                            text: "Decline"
                            iconName: "close"
                            variant: "secondary"
                            small: true
                            accessibleName: "Decline message request from " + app.currentPeerName
                            onClicked: app.declineConversationRequest(app.currentPeerPk)
                        }
                        AppButton {
                            visible: app.currentPeerPk.length > 0 &&
                                     !app.isPeerBlocked(app.currentPeerPk)
                            text: root.narrow ? "Block" : "Block"
                            iconName: "trash"
                            variant: "ghost"
                            small: true
                            accessibleName: "Block " + app.currentPeerName
                            onClicked: app.setPeerBlocked(app.currentPeerPk, true)
                        }
                        AppButton {
                            visible: !app.currentPeerIsContact &&
                                     app.currentPeerPk.length > 0
                            text: "Add contact"
                            iconName: "plus"
                            variant: "primary"
                            small: true
                            accessibleName: "Add " + app.currentPeerName + " to contacts"
                            onClicked: contactDialog.openForAdd(
                                app.currentPeerPk, root.contactPrefillName())
                        }
                        AppButton {
                            visible: root.narrow
                            text: "Chats"
                            iconName: "back"
                            variant: "ghost"
                            small: true
                            accessibleName: "Back to conversations"
                            onClicked: app.selectConversation("")
                        }
                    }
                    Rectangle {
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: 1
                        color: theme.border
                    }
                }

                Rectangle {
                    visible: app.currentPeerIsRequest
                    Layout.fillWidth: true
                    Layout.leftMargin: root.narrow ? 10 : 14
                    Layout.rightMargin: root.narrow ? 10 : 14
                    Layout.topMargin: 8
                    implicitHeight: requestBannerText.implicitHeight + 16
                    radius: 9
                    color: theme.surfaceAlt
                    border.width: 1
                    border.color: theme.amber
                    Text {
                        id: requestBannerText
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 8
                        text: "Message request — this sender is not currently allowed to start a direct conversation. Allow conversation adds them to your allowlist (not contacts/friends); Decline hides the request without blocking future messages; Block stops future messages."
                        color: theme.text
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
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
                        subtitle: "Say hello — messages are delivered directly to your contact, and queued while they are offline. You can also attach media to a message."
                    }

                    ListView {
                        id: msgList
                        anchors.fill: parent
                        visible: conversation.count > 0
                        clip: true
                        spacing: 6
                        model: conversation
                        Accessible.role: Accessible.List
                        Accessible.name: "Messages"
                        onCountChanged: if (count > 0) Qt.callLater(positionViewAtEnd)

                        delegate: Item {
                            id: msgDelegate
                            readonly property bool isOutgoing: model.outgoing
                            readonly property string msgText: model.text || ""
                            readonly property var msgMedia: model.media || []
                            readonly property var msgLinks: model.links || []
                            readonly property bool hasMedia: msgMedia.length > 0
                            readonly property bool hasLinks: msgLinks.length > 0

                            width: msgList.width
                            height: bubble.height + 22

                            readonly property real maxBubbleWidth: Math.max(180, msgList.width * 0.72)

                            TextMetrics {
                                id: metrics
                                font.pixelSize: 13
                                text: msgDelegate.msgText
                            }

                            Rectangle {
                                id: bubble
                                anchors.right: msgDelegate.isOutgoing ? parent.right : undefined
                                anchors.left: msgDelegate.isOutgoing ? undefined : parent.left
                                anchors.leftMargin: 16
                                anchors.rightMargin: 16
                                width: (msgDelegate.hasMedia || msgDelegate.hasLinks)
                                       ? Math.min(msgList.width * 0.86, 410)
                                       : Math.min(msgDelegate.maxBubbleWidth, metrics.advanceWidth + 30)
                                height: msgCol.implicitHeight + 22
                                radius: 12
                                color: msgDelegate.isOutgoing ? theme.accentSoft : theme.surfaceAlt
                                border.width: 1
                                border.color: msgDelegate.isOutgoing ? "#1E5E59" : theme.border

                                ColumnLayout {
                                    id: msgCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.margins: 11
                                    spacing: 8

                                    LinkifiedText {
                                        id: msgTextItem
                                        visible: msgTextItem.displayText.length > 0
                                        Layout.fillWidth: true
                                        plainText: msgDelegate.msgText
                                        hideLinks: msgDelegate.msgLinks.length > 0
                                        color: theme.text
                                        font.pixelSize: 13
                                        lineHeight: 1.2
                                    }

                                    Repeater {
                                        model: msgDelegate.msgLinks
                                        delegate: LinkPreviewCard {
                                            Layout.fillWidth: true
                                            compact: true
                                            link: modelData
                                        }
                                    }

                                    Repeater {
                                        model: msgDelegate.msgMedia
                                        delegate: MediaView {
                                            Layout.fillWidth: true
                                            media: modelData
                                            senderPk: msgDelegate.isOutgoing ? "" : app.currentPeerPk
                                            compact: true
                                            onOpenImage: function(src, name) {
                                                imageViewer.show(src, name);
                                            }
                                            onRequestVideoFullscreen: function(src, name, poster) {
                                                root.openMediaTheater(src, name, "video", poster);
                                            }
                                        }
                                    }
                                }
                            }

                            Text {
                                anchors.top: bubble.bottom
                                anchors.topMargin: 4
                                anchors.right: msgDelegate.isOutgoing ? parent.right : undefined
                                anchors.left: msgDelegate.isOutgoing ? undefined : parent.left
                                anchors.rightMargin: 20
                                anchors.leftMargin: 20
                                text: model.timestamp + (msgDelegate.isOutgoing &&
                                      String(model.status || "").length > 0 &&
                                      model.status !== "sent"
                                      ? " · " + (model.status === "failed" ? "Failed"
                                             : model.status === "sending" ? "Sending…"
                                             : model.status)
                                      : (msgDelegate.isOutgoing && model.status === "sent"
                                         ? " · Sent" : ""))
                                color: model.status === "failed" ? theme.red : theme.textMuted
                                font.pixelSize: 10
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: inputCol.implicitHeight + 24
                    color: "transparent"

                    Rectangle {
                        anchors.top: parent.top
                        width: parent.width
                        height: 1
                        color: theme.border
                    }

                    ColumnLayout {
                        id: inputCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.topMargin: 12
                        anchors.leftMargin: 14
                        anchors.rightMargin: 14
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            AppTextField {
                                id: msgInput
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                placeholderText: "Write a message…"
                                accessibleName: "Message text"
                                accessibleDescription: "Write a message. Press Enter or Ctrl+Return to send."
                                onAccepted: root.sendCurrent()
                            }
                            AppButton {
                                text: root.narrow ? "" : "Attach"
                                iconName: "plus"
                                small: true
                                accessibleName: "Attach media"
                                onClicked: {
                                    if (root.mobilePlatform)
                                        mediaAttachDialog.open();
                                    else
                                        attachDialog.open();
                                }
                            }
                            AppButton {
                                id: sendBtn
                                text: "Send"
                                iconName: "send"
                                variant: "primary"
                                enabled: app.currentPeerPk.length > 0 &&
                                         (msgInput.text.trim().length > 0 || root.localAttachments.length > 0)
                                onClicked: root.sendCurrent()
                            }
                        }

                        Flow {
                            visible: root.localAttachments.length > 0
                            Layout.fillWidth: true
                            spacing: 8

                            Repeater {
                                model: root.localAttachments
                                delegate: Rectangle {
                                    height: 30
                                    radius: 15
                                    color: theme.accentSoft
                                    border.width: 1
                                    border.color: "#1E5E59"
                                    width: Math.min(attachChipRow.implicitWidth + 20,
                                                    Math.max(120, root.width - 56))

                                    RowLayout {
                                        id: attachChipRow
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        anchors.leftMargin: 10
                                        anchors.rightMargin: 6
                                        spacing: 4
                                        Text {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            text: modelData.name.length > 0
                                                  ? modelData.name : "media"
                                            color: theme.accent
                                            font.pixelSize: 12
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideMiddle
                                            maximumLineCount: 1
                                        }
                                        Item {
                                            width: 22
                                            height: 22
                                            activeFocusOnTab: true
                                            Accessible.role: Accessible.Button
                                            Accessible.name: "Remove attachment"
                                            Accessible.focusable: true
                                            Accessible.focused: activeFocus
                                            Keys.onPressed: function(event) {
                                                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
                                                    event.key === Qt.Key_Space) {
                                                    root.removeLocalAttachment(index);
                                                    event.accepted = true;
                                                }
                                            }
                                            Rectangle {
                                                anchors.fill: parent
                                                radius: 11
                                                color: "transparent"
                                                border.width: 2
                                                border.color: theme.accent
                                                visible: parent.activeFocus
                                            }
                                            Text {
                                                anchors.centerIn: parent
                                                text: "✕"
                                                color: theme.textMuted
                                                font.pixelSize: 12
                                            }
                                            MouseArea {
                                                anchors.fill: parent
                                                anchors.margins: -4
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: {
                                                    parent.forceActiveFocus();
                                                    root.removeLocalAttachment(index);
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    ContactDialog {
        id: contactDialog
        objectName: "messageContactDialog"
    }

    MediaAttachDialog {
        id: mediaAttachDialog
        onChooseFile: app.pickMediaFile("message")
        onTakePhoto: app.captureMediaPhoto("message")
    }

    FileDialog {
        id: attachDialog
        title: "Attach media to message"
        onAccepted: {
            var path = root.urlToPath(selectedFile);
            root.addLocalAttachment(path, root.fileNameFromPath(path));
        }
    }

    ImageViewer {
        id: imageViewer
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
            root.localAttachments = [];
        }
        function onMediaFilePicked(purpose, path, name) {
            if (purpose === "message")
                root.addLocalAttachment(path, name);
        }
        function onMediaPickFailed(purpose, error) {
            if (purpose === "message")
                app.showToast(error);
        }
    }
}
