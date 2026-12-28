import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    objectName: "messagesPage"
    signal openMediaTheater(string url, string name, string kind, string posterUrl)
    property var localAttachments: []
    property bool aiChatSelected: false
    property var aiChatHistory: []
    property var aiChatRows: []
    property string aiChatStreamingText: ""
    property bool aiChatBusy: false
    property int aiChatRequestId: 0
    property string aiContextText: ""
    property string aiContextLabel: ""
    property string aiContextPeerPk: ""
    property string pendingConversationDraft: ""
    property string aiLastReply: ""
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: root.width < 760 || root.mobilePlatform

    function focusMessageInput() {
        if (root.aiChatSelected)
            aiChatInput.forceActiveFocus();
        else
            msgInput.forceActiveFocus();
    }

    function rebuildAiRows() {
        var rows = [];
        for (var i = 0; i < root.aiChatHistory.length; i++) {
            var item = root.aiChatHistory[i];
            rows.push({
                role: item.role,
                content: item.content,
                streaming: false
            });
        }
        if (root.aiChatStreamingText.length > 0) {
            rows.push({
                role: "assistant",
                content: root.aiChatStreamingText,
                streaming: true
            });
        }
        root.aiLastReply = root.lastAiAssistantReply().trim();
        root.aiChatRows = rows;
        Qt.callLater(root.scrollAiChatToEnd);
    }

    function scrollAiChatToEnd() {
        if (aiChatList && aiChatList.count > 0)
            aiChatList.positionViewAtEnd();
    }

    function loadAiHistory() {
        var parsed = [];
        try {
            parsed = JSON.parse(app.aiChatHistoryJson() || "[]");
        } catch (e) {
            parsed = [];
        }
        var clean = [];
        if (Array.isArray(parsed)) {
            var start = Math.max(0, parsed.length - 100);
            for (var i = start; i < parsed.length; i++) {
                var item = parsed[i];
                if (!item || typeof item !== "object")
                    continue;
                if (item.role !== "user" && item.role !== "assistant")
                    continue;
                var content = String(item.content || "");
                if (content.trim().length === 0)
                    continue;
                clean.push({ role: item.role, content: content });
            }
        }
        root.aiChatHistory = clean;
        root.aiChatStreamingText = "";
        root.aiChatBusy = false;
        root.aiChatRequestId = 0;
        root.rebuildAiRows();
    }

    function persistAiChatHistory() {
        app.saveAiChatHistoryJson(
            JSON.stringify(root.aiChatHistory.slice(-100)));
    }

    function openAiChat() {
        root.aiChatSelected = true;
        root.refreshAiInsertTargets();
        root.rebuildAiRows();
        if (app.aiReady)
            Qt.callLater(function() { aiChatInput.forceActiveFocus(); });
    }

    function closeAiChatToList() {
        root.aiChatSelected = false;
        app.selectConversation("");
    }

    function refreshAiInsertTargets() {
        aiInsertTargetsModel.clear();
        var targets = app.aiInsertTargets() || [];
        for (var i = 0; i < targets.length; i++)
            aiInsertTargetsModel.append({ pk: targets[i].pk, name: targets[i].name });
        if (app.currentPeerPk.length > 0) {
            for (var j = 0; j < aiInsertTargetsModel.count; j++) {
                var item = aiInsertTargetsModel.get(j);
                if (item && item.pk === app.currentPeerPk) {
                    aiInsertPeerCombo.currentIndex = j;
                    break;
                }
            }
        }
    }

    function attachAiConversation() {
        if (app.currentPeerPk.length === 0) {
            app.showToast("Select a conversation first to attach it");
            return;
        }
        var excerpt = app.aiConversationExcerpt(app.currentPeerPk, 40);
        if (!excerpt || excerpt.trim().length === 0) {
            app.showToast("No local messages in this conversation to attach");
            return;
        }
        root.aiContextText = excerpt;
        root.aiContextLabel = "conversation with " + (app.currentPeerName ||
                app.currentPeerPk.substring(0, 8));
        root.aiContextPeerPk = app.currentPeerPk;
        app.showToast("Conversation attached as explicit AI context");
    }

    function attachAiContact() {
        if (app.currentPeerPk.length === 0) {
            app.showToast("Select a conversation first to attach its contact");
            return;
        }
        var context = app.aiContactContext(app.currentPeerPk);
        if (!context || context.trim().length === 0) {
            app.showToast("No contact details available to attach");
            return;
        }
        root.aiContextText = context;
        root.aiContextLabel = "contact " + (app.currentPeerName ||
                app.currentPeerPk.substring(0, 8));
        root.aiContextPeerPk = app.currentPeerPk;
        app.showToast("Contact attached as explicit AI context");
    }

    function clearAiContext() {
        root.aiContextText = "";
        root.aiContextLabel = "";
        root.aiContextPeerPk = "";
    }

    function sendAiChat() {
        var text = aiChatInput.text.trim();
        if (text.length === 0 || root.aiChatBusy)
            return;
        if (!app.aiReady) {
            app.showToast("Enable AI assistance in Settings first");
            return;
        }
        var history = root.aiChatHistory.slice();
        history.push({ role: "user", content: text });
        var res = app.aiStartChat(JSON.stringify(history),
                                  root.aiContextText || "");
        if (!res || !res.ok) {
            app.showToast(String((res && res.error) || "AI request failed"));
            return;
        }
        root.aiChatRequestId = Number(res.request_id || 0);
        root.aiChatBusy = true;
        root.aiChatHistory = history;
        root.aiChatStreamingText = "";
        aiChatInput.text = "";
        root.persistAiChatHistory();
        root.rebuildAiRows();
    }

    function cancelAiChat() {
        if (!root.aiChatBusy)
            return;
        if (root.aiChatRequestId > 0)
            app.aiCancel(root.aiChatRequestId);
    }

    function clearAiChat() {
        var rid = root.aiChatRequestId;
        root.aiChatBusy = false;
        root.aiChatRequestId = 0;
        if (rid > 0)
            app.aiCancel(rid);
        root.aiChatHistory = [];
        root.aiChatStreamingText = "";
        app.clearAiChatHistory();
        root.rebuildAiRows();
        app.showToast("AI chat history cleared");
    }

    function lastAiAssistantReply() {
        for (var i = root.aiChatHistory.length - 1; i >= 0; i--) {
            var item = root.aiChatHistory[i];
            if (item && item.role === "assistant")
                return String(item.content || "");
        }
        return "";
    }

    function insertLastAiReply() {
        var reply = root.lastAiAssistantReply().trim();
        if (reply.length === 0) {
            app.showToast("No AI reply to insert yet");
            return;
        }
        if (!aiInsertTargetsModel || aiInsertTargetsModel.count <= 0) {
            app.showToast("Add a contact to start a conversation first");
            return;
        }
        var idx = aiInsertPeerCombo.currentIndex;
        if (idx < 0 || idx >= aiInsertTargetsModel.count)
            idx = 0;
        var target = aiInsertTargetsModel.get(idx);
        if (!target || !target.pk) {
            app.showToast("Add a contact to start a conversation first");
            return;
        }
        root.pendingConversationDraft = reply;
        root.aiChatSelected = false;
        app.selectConversation(target.pk);
        Qt.callLater(function() {
            if (root.pendingConversationDraft.length > 0) {
                msgInput.text = root.pendingConversationDraft;
                root.pendingConversationDraft = "";
                msgInput.forceActiveFocus();
            }
        });
        app.showToast("AI reply inserted as draft — review and press Send");
    }

    Component.onCompleted: {
        root.loadAiHistory();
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
            visible: !root.narrow ||
                     (!root.aiChatSelected && app.currentPeerPk.length === 0)
            Layout.preferredWidth: root.narrow ? 100 : 290
            Layout.fillWidth: root.narrow
            Layout.fillHeight: true
            radius: 14
            color: theme.surface
            border.width: 1
            border.color: theme.border

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 4

                Rectangle {
                    id: pinnedAiRow
                    objectName: "aiAssistantRow"
                    Layout.fillWidth: true
                    implicitHeight: 62
                    radius: 9
                    activeFocusOnTab: true
                    Accessible.role: Accessible.ListItem
                    Accessible.name: "AI Assistant" +
                                      (app.aiReady ? ", ready" : ", disabled; configure in Settings")
                    Accessible.description: "Local AI chat with explicit context and labeled AI-generated drafts"
                    Accessible.focusable: true
                    Accessible.focused: activeFocus
                    color: root.aiChatSelected ? theme.accentSoft
                           : (pinnedAiMouse.containsMouse ? theme.surfaceAlt : "transparent")
                    border.width: 1
                    border.color: root.aiChatSelected ? theme.accent : theme.border
                    Behavior on color { ColorAnimation { duration: 100 } }

                    Keys.onPressed: function(event) {
                        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
                            event.key === Qt.Key_Space) {
                            root.openAiChat();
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
                        Rectangle {
                            width: 36
                            height: 36
                            radius: 18
                            color: theme.accentSoft
                            border.width: 1
                            border.color: theme.accent
                            Icon {
                                anchors.centerIn: parent
                                name: "ai"
                                size: 18
                                color: theme.accent
                            }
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
                                    text: "AI Assistant"
                                    color: theme.text
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                                Rectangle {
                                    width: 44
                                    height: 16
                                    radius: 8
                                    color: app.aiReady ? theme.accentSoft : theme.surfaceAlt
                                    border.width: 1
                                    border.color: app.aiReady ? theme.accent : theme.border
                                    Text {
                                        anchors.centerIn: parent
                                        text: app.aiReady
                                              ? (app.aiAllowRemote ? "Remote" : "Local")
                                              : "Off"
                                        color: app.aiReady ? theme.accent : theme.textMuted
                                        font.pixelSize: 9
                                        font.weight: Font.DemiBold
                                    }
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: app.aiReady
                                      ? "AI-generated drafts · explicit context only"
                                      : "Disabled — enable in Settings"
                                color: theme.textMuted
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }
                    }
                    MouseArea {
                        id: pinnedAiMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            parent.forceActiveFocus();
                            root.openAiChat();
                        }
                    }
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    ListView {
                        id: contactList
                        anchors.fill: parent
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
                            color: !root.aiChatSelected &&
                                   app.currentPeerPk === model.pkHex ? theme.accentSoft
                                   : (rowMouse.containsMouse ? theme.surfaceAlt : "transparent")
                            Behavior on color { ColorAnimation { duration: 100 } }

                            Keys.onPressed: function(event) {
                                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
                                    event.key === Qt.Key_Space) {
                                    root.aiChatSelected = false;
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
                            root.aiChatSelected = false;
                            app.selectConversation(model.pkHex);
                        }
                    }
                        }
                    }

                    EmptyState {
                        visible: conversations.count === 0
                        anchors.centerIn: parent
                        width: parent.width
                        iconName: "people"
                        title: "No conversations yet"
                        subtitle: "Add people from the People page to start messaging. Messages from people outside your contacts appear here as requests."
                    }
                }
            }
        }

        Rectangle {
            visible: !root.narrow || root.aiChatSelected ||
                     app.currentPeerPk.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 14
            color: theme.surface
            border.width: 1
            border.color: theme.border
            clip: true

            EmptyState {
                visible: !root.aiChatSelected && app.currentPeerPk.length === 0
                anchors.centerIn: parent
                width: parent.width - 48
                iconName: "messages"
                title: "Select a conversation"
                subtitle: root.narrow
                          ? "Choose a contact to read and send messages."
                          : "Choose a contact on the left to read and send messages."
            }

            ColumnLayout {
                visible: root.aiChatSelected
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

                        Rectangle {
                            width: 36
                            height: 36
                            radius: 18
                            color: theme.accentSoft
                            border.width: 1
                            border.color: theme.accent
                            Icon {
                                anchors.centerIn: parent
                                name: "ai"
                                size: 18
                                color: theme.accent
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            spacing: 1
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 6
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: "AI Assistant"
                                    color: theme.text
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                    maximumLineCount: 1
                                }
                                Rectangle {
                                    width: 44
                                    height: 18
                                    radius: 9
                                    color: app.aiReady ? theme.accentSoft : theme.surfaceAlt
                                    border.width: 1
                                    border.color: app.aiReady ? theme.accent : theme.border
                                    Text {
                                        anchors.centerIn: parent
                                        text: app.aiReady
                                              ? (app.aiAllowRemote ? "Remote" : "Local")
                                              : "Off"
                                        color: app.aiReady ? theme.accent : theme.textMuted
                                        font.pixelSize: 9
                                        font.weight: Font.DemiBold
                                    }
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: root.aiContextText.length > 0
                                      ? "Attached context: " + root.aiContextLabel
                                      : "Local history · AI-generated drafts (not sent to contacts)"
                                color: theme.textMuted
                                font.pixelSize: 11
                                elide: Text.ElideMiddle
                                maximumLineCount: 1
                            }
                        }
                        AppButton {
                            visible: root.aiChatHistory.length > 0
                            text: root.narrow ? "" : "Clear history"
                            iconName: "trash"
                            variant: "ghost"
                            small: true
                            accessibleName: "Clear AI chat history"
                            onClicked: root.clearAiChat()
                        }
                        AppButton {
                            visible: root.narrow
                            text: "Chats"
                            iconName: "back"
                            variant: "ghost"
                            small: true
                            keepText: true
                            accessibleName: "Back to conversations"
                            onClicked: root.closeAiChatToList()
                        }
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

                    ListView {
                        id: aiChatList
                        anchors.fill: parent
                        anchors.margins: root.narrow ? 10 : 14
                        clip: true
                        spacing: 6
                        model: root.aiChatRows
                        Accessible.role: Accessible.List
                        Accessible.name: "AI chat messages"
                        onCountChanged: if (count > 0) Qt.callLater(positionViewAtEnd)

                        delegate: Item {
                            id: aiRow
                            readonly property bool isUser: modelData.role === "user"
                            readonly property string content: String(modelData.content || "")
                            readonly property bool streaming: !!modelData.streaming
                            width: aiChatList.width
                            height: aiBubble.height + 16

                            Rectangle {
                                id: aiBubble
                                anchors.right: aiRow.isUser ? parent.right : undefined
                                anchors.left: aiRow.isUser ? undefined : parent.left
                                anchors.leftMargin: 8
                                anchors.rightMargin: 8
                                width: Math.min(aiChatList.width - 24,
                                                aiRow.isUser ? 430 : 600)
                                height: aiBubbleCol.implicitHeight + 22
                                radius: 12
                                color: aiRow.isUser ? theme.accentSoft : theme.surfaceAlt
                                border.width: 1
                                border.color: aiRow.isUser ? "#1E5E59" : theme.border

                                ColumnLayout {
                                    id: aiBubbleCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.margins: 11
                                    spacing: 4
                                    Text {
                                        visible: !aiRow.isUser
                                        Layout.fillWidth: true
                                        text: "AI-generated draft" +
                                              (aiRow.streaming ? " · generating…" : "")
                                        color: theme.accent
                                        font.pixelSize: 10
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: aiRow.content
                                        color: theme.text
                                        font.pixelSize: 13
                                        lineHeight: 1.2
                                        wrapMode: Text.Wrap
                                        textFormat: Text.PlainText
                                    }
                                }
                            }
                        }
                    }

                    EmptyState {
                        visible: root.aiChatRows.length === 0
                        anchors.centerIn: parent
                        width: Math.min(parent.width - 40, 380)
                        iconName: "ai"
                        title: "Ask the AI Assistant"
                        subtitle: app.aiReady
                                  ? "Ask about anything or attach the current conversation as explicit context. History stays on this device and is never sent to contacts automatically. Output is labeled as an AI-generated draft."
                                  : "Enable AI assistance in Settings first. History stays on this device; output is labeled as an AI-generated draft."
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: aiInputCol.implicitHeight + 24
                    color: "transparent"

                    Rectangle {
                        anchors.top: parent.top
                        width: parent.width
                        height: 1
                        color: theme.border
                    }

                    ColumnLayout {
                        id: aiInputCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.topMargin: 12
                        anchors.leftMargin: 14
                        anchors.rightMargin: 14
                        spacing: 8

                        Rectangle {
                            visible: root.aiContextText.length > 0
                            Layout.fillWidth: true
                            implicitHeight: attachedContextRow.implicitHeight + 14
                            radius: 9
                            color: theme.accentSoft
                            border.width: 1
                            border.color: "#1E5E59"
                            RowLayout {
                                id: attachedContextRow
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.leftMargin: 10
                                anchors.rightMargin: 6
                                spacing: 6
                                Icon {
                                    name: "ai"
                                    size: 14
                                    color: theme.accent
                                }
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: "Attached context: " + root.aiContextLabel
                                    color: theme.accent
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideMiddle
                                }
                                AppButton {
                                    text: "Remove"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Remove attached AI chat context"
                                    onClicked: root.clearAiContext()
                                }
                            }
                        }

                        ColumnLayout {
                            visible: app.currentPeerPk.length > 0 &&
                                     root.aiContextText.length === 0
                            Layout.fillWidth: true
                            spacing: 6
                            Flow {
                                Layout.fillWidth: true
                                spacing: 6
                                AppButton {
                                    text: "Attach conversation"
                                    iconName: "link"
                                    variant: "ghost"
                                    small: true
                                    keepText: true
                                    accessibleName: "Attach current conversation as explicit AI context"
                                    onClicked: root.attachAiConversation()
                                }
                                AppButton {
                                    text: "Select messages…"
                                    iconName: "messages"
                                    variant: "ghost"
                                    small: true
                                    keepText: true
                                    accessibleName: "Select specific conversation messages as AI context"
                                    onClicked: aiContextDialog.openFor(
                                        app.currentPeerPk,
                                        app.currentPeerName.length > 0
                                            ? app.currentPeerName
                                            : app.currentPeerPk.substring(0, 8))
                                }
                                AppButton {
                                    text: "Attach contact"
                                    iconName: "people"
                                    variant: "ghost"
                                    small: true
                                    keepText: true
                                    accessibleName: "Attach selected contact details as AI context"
                                    onClicked: root.attachAiContact()
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: "Optional explicit context: attachment sends only what you choose (conversation excerpt, selected messages or contact details); nothing else."
                                color: theme.textMuted
                                font.pixelSize: 10
                                wrapMode: Text.Wrap
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            AppTextField {
                                id: aiChatInput
                                objectName: "aiChatInput"
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                placeholderText: app.aiReady
                                               ? "Ask AI Assistant…"
                                               : "Enable AI assistance in Settings first"
                                accessibleName: "AI chat message"
                                enabled: app.aiReady && !root.aiChatBusy
                                onAccepted: root.sendAiChat()
                            }
                            AppButton {
                                text: "Ask AI"
                                iconName: "send"
                                variant: "primary"
                                small: true
                                keepText: true
                                enabled: app.aiReady && !root.aiChatBusy &&
                                         aiChatInput.text.trim().length > 0
                                accessibleName: "Send message to AI Assistant"
                                onClicked: root.sendAiChat()
                            }
                            AppButton {
                                visible: root.aiChatBusy
                                text: "Stop"
                                variant: "ghost"
                                small: true
                                accessibleName: "Stop AI response"
                                onClicked: root.cancelAiChat()
                            }
                        }

                        GridLayout {
                            Layout.fillWidth: true
                            columns: root.narrow ? 1 : 2
                            columnSpacing: 8
                            rowSpacing: 6

                            ComboBox {
                                id: aiInsertPeerCombo
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                model: ListModel { id: aiInsertTargetsModel }
                                textRole: "name"
                                valueRole: "pk"
                                enabled: aiInsertTargetsModel.count > 0
                                Accessible.role: Accessible.ComboBox
                                Accessible.name: "Conversation to insert AI reply into"
                            }
                            AppButton {
                                objectName: "aiInsertButton"
                                Layout.fillWidth: root.narrow
                                text: "Insert last reply into conversation"
                                iconName: "send"
                                variant: "secondary"
                                small: true
                                keepText: true
                                enabled: root.aiLastReply.length > 0 &&
                                         aiInsertTargetsModel.count > 0 &&
                                         !root.aiChatBusy
                                accessibleName: "Insert last AI reply as a draft in the selected conversation for review"
                                onClicked: root.insertLastAiReply()
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "AI-generated drafts are never sent automatically. Inserting a reply fills the conversation composer; review it and press Send yourself."
                            color: theme.textMuted
                            font.pixelSize: 10
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            ColumnLayout {
                visible: !root.aiChatSelected && app.currentPeerPk.length > 0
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
                                objectName: "messageInput"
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
                                objectName: "messageSendButton"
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

    AiContextDialog {
        id: aiContextDialog
        onAttachSelected: function(indices) {
            var pk = app.currentPeerPk;
            var text = app.aiSelectedMessagesExcerpt(pk, indices);
            if (!text || text.trim().length === 0) {
                app.showToast("Select at least one local message to attach");
                return;
            }
            root.aiContextText = text;
            var peer = app.currentPeerName.length > 0
                    ? app.currentPeerName : pk.substring(0, 8);
            root.aiContextLabel = "conversation with " + peer + " (" +
                    indices.length +
                    (indices.length === 1 ? " selected message)" : " selected messages)");
            root.aiContextPeerPk = pk;
            aiContextDialog.close();
            app.showToast("Selected messages attached as explicit AI context");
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
        function onAiHistoryChanged() {
            if (!root.aiChatBusy)
                root.loadAiHistory();
        }
        function onConversationReset() {
            Qt.callLater(function() {
                if (msgList.count > 0)
                    msgList.positionViewAtEnd();
            });
        }
        function onCurrentPeerChanged() {
            msgInput.text = "";
            root.localAttachments = [];
            if (root.aiContextPeerPk.length > 0 &&
                root.aiContextPeerPk !== app.currentPeerPk)
                root.clearAiContext();
        }
        function onMediaFilePicked(purpose, path, name) {
            if (purpose === "message")
                root.addLocalAttachment(path, name);
        }
        function onMediaPickFailed(purpose, error) {
            if (purpose === "message")
                app.showToast(error);
        }
        function onAiDelta(requestId, text) {
            if (!root.aiChatBusy || requestId !== root.aiChatRequestId)
                return;
            root.aiChatStreamingText += text;
            root.rebuildAiRows();
        }
        function onAiDone(requestId, text, model) {
            if (!root.aiChatBusy || requestId !== root.aiChatRequestId)
                return;
            var finalText = text.length > 0 ? text : root.aiChatStreamingText;
            root.aiChatStreamingText = "";
            root.aiChatBusy = false;
            root.aiChatRequestId = 0;
            if (finalText.trim().length > 0) {
                root.aiChatHistory = root.aiChatHistory.concat([
                    { role: "assistant", content: finalText }
                ]);
                root.persistAiChatHistory();
            }
            root.rebuildAiRows();
        }
        function onAiError(requestId, message) {
            if (!root.aiChatBusy || requestId !== root.aiChatRequestId)
                return;
            root.aiChatStreamingText = "";
            root.aiChatBusy = false;
            root.aiChatRequestId = 0;
            root.aiChatHistory = root.aiChatHistory.concat([
                { role: "assistant", content: "Error: " + message }
            ]);
            root.persistAiChatHistory();
            root.rebuildAiRows();
            app.showToast(message);
        }
        function onAiCancelled(requestId) {
            if (!root.aiChatBusy || requestId !== root.aiChatRequestId)
                return;
            var partial = root.aiChatStreamingText;
            root.aiChatStreamingText = "";
            root.aiChatBusy = false;
            root.aiChatRequestId = 0;
            if (partial.trim().length > 0) {
                root.aiChatHistory = root.aiChatHistory.concat([
                    { role: "assistant", content: partial + "\n\n[stopped]" }
                ]);
                root.persistAiChatHistory();
            }
            root.rebuildAiRows();
            app.showToast("AI response stopped");
        }
    }
}
