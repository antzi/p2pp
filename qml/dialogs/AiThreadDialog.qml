import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    objectName: "aiThreadDialog"

    property string postId: ""
    property var history: []
    property var rows: []
    property string streamingText: ""
    property bool busy: false
    property int requestId: 0
    property bool failed: false
    property string errorText: ""
    property bool includeAttachmentMetadata: false

    signal useAsCommentDraft(string text)

    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"

    function loadHistory() {
        var parsed = [];
        try {
            parsed = JSON.parse(app.aiThreadHistoryJson(root.postId) || "[]");
        } catch (e) {
            parsed = [];
        }
        var clean = [];
        if (Array.isArray(parsed)) {
            var start = Math.max(0, parsed.length - 40);
            for (var i = start; i < parsed.length; i++) {
                var item = parsed[i];
                if (!item || typeof item !== "object")
                    continue;
                if (item.role !== "user" && item.role !== "assistant")
                    continue;
                var content = String(item.content || "");
                if (content.trim().length === 0)
                    continue;
                if (content.length > 32000)
                    content = content.substring(0, 32000) + "…";
                clean.push({ role: item.role, content: content });
            }
        }
        root.history = clean;
    }

    function rebuildRows() {
        var rows = [];
        for (var i = 0; i < root.history.length; i++) {
            var item = root.history[i];
            rows.push({
                role: item.role,
                content: String(item.content || ""),
                streaming: false,
                historyIndex: i
            });
        }
        if (root.streamingText.length > 0) {
            rows.push({
                role: "assistant",
                content: root.streamingText,
                streaming: true,
                historyIndex: -1
            });
        }
        root.rows = rows;
        Qt.callLater(root.scrollToEnd);
    }

    function scrollToEnd() {
        if (responseList && responseList.count > 0)
            responseList.positionViewAtEnd();
    }

    function persistHistory() {
        app.saveAiThreadHistoryJson(
            root.postId, JSON.stringify(root.history.slice(-40)));
    }

    function openFor(postIdIn) {
        if (root.busy && root.requestId > 0) {
            var oldId = root.requestId;
            root.busy = false;
            root.requestId = 0;
            app.aiCancel(oldId);
        }
        root.postId = postIdIn || "";
        root.streamingText = "";
        root.busy = false;
        root.requestId = 0;
        root.failed = false;
        root.errorText = "";
        root.includeAttachmentMetadata = false;
        threadInput.text = "";
        root.loadHistory();
        root.rebuildRows();
        root.open();
        if (app.aiReady)
            Qt.callLater(function() { threadInput.forceActiveFocus(); });
    }

    function clearHistory() {
        if (root.busy && root.requestId > 0) {
            var oldId = root.requestId;
            root.busy = false;
            root.requestId = 0;
            app.aiCancel(oldId);
        }
        root.history = [];
        root.streamingText = "";
        root.failed = false;
        root.errorText = "";
        app.clearAiThreadHistory(root.postId);
        root.rebuildRows();
        app.showToast("AI thread history cleared");
    }

    function sendMessage() {
        if (root.busy || root.postId.length === 0)
            return;
        var text = threadInput.text.trim();
        if (text.length === 0)
            return;
        if (!app.aiReady) {
            app.showToast("Enable AI assistance in Settings first");
            return;
        }
        var history = root.history.slice(-39);
        history.push({ role: "user", content: text });
        var res = app.aiStartCommentChat(root.postId, JSON.stringify(history),
                                         root.includeAttachmentMetadata);
        if (!res || !res.ok) {
            app.showToast(String((res && res.error) || "AI request failed"));
            return;
        }
        root.requestId = Number(res.request_id || 0);
        root.busy = true;
        root.failed = false;
        root.errorText = "";
        root.history = history;
        root.streamingText = "";
        threadInput.text = "";
        root.persistHistory();
        root.rebuildRows();
    }

    function cancelRequest() {
        if (!root.busy)
            return;
        if (root.requestId > 0)
            app.aiCancel(root.requestId);
    }

    function useAsDraft(index) {
        if (index < 0 || index >= root.history.length)
            return;
        var item = root.history[index];
        if (!item || item.role !== "assistant")
            return;
        var text = String(item.content || "").trim();
        if (text.length === 0)
            return;
        root.useAsCommentDraft(text);
    }

    onClosed: {
        if (root.busy && root.requestId > 0) {
            var oldId = root.requestId;
            root.busy = false;
            root.requestId = 0;
            app.aiCancel(oldId);
        }
    }

    width: Math.min(720, Overlay.overlay ? Overlay.overlay.width - 28 : 720)
    height: Math.min(680, Overlay.overlay ? Overlay.overlay.height - 32 : 680)
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 22
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Overlay.modal: Rectangle { color: "#99000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    Connections {
        target: app
        function onAiHistoryChanged() {
            if (root.opened && !root.busy) {
                root.loadHistory();
                root.rebuildRows();
            }
        }
        function onAiDelta(requestId, text) {
            if (!root.busy || requestId !== root.requestId)
                return;
            root.streamingText += text;
            root.rebuildRows();
        }
        function onAiDone(requestId, text, model) {
            if (!root.busy || requestId !== root.requestId)
                return;
            var finalText = text.length > 0 ? text : root.streamingText;
            root.streamingText = "";
            root.busy = false;
            root.requestId = 0;
            root.failed = false;
            root.errorText = "";
            if (finalText.trim().length > 0) {
                root.history = root.history.concat([
                    { role: "assistant", content: finalText }
                ]).slice(-40);
                root.persistHistory();
            }
            root.rebuildRows();
        }
        function onAiError(requestId, message) {
            if (!root.busy || requestId !== root.requestId)
                return;
            root.streamingText = "";
            root.busy = false;
            root.requestId = 0;
            root.failed = true;
            root.errorText = message;
            root.rebuildRows();
            app.showToast(message);
        }
        function onAiCancelled(requestId) {
            if (!root.busy || requestId !== root.requestId)
                return;
            var partial = root.streamingText;
            root.streamingText = "";
            root.busy = false;
            root.requestId = 0;
            if (partial.trim().length > 0) {
                root.history = root.history.concat([
                    { role: "assistant", content: partial + "\n\n[stopped]" }
                ]).slice(-40);
                root.persistHistory();
            }
            root.rebuildRows();
            app.showToast("AI response stopped");
        }
    }

    contentItem: ColumnLayout {
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: "AI conversation · comments"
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
                accessibleName: "Close AI thread conversation"
                onClicked: root.close()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Toggle {
                objectName: "aiThreadIncludeAttachmentsToggle"
                checked: root.includeAttachmentMetadata
                accessibleName: "Include comment attachment names and captions (metadata only)"
                onToggled: function(value) {
                    root.includeAttachmentMetadata = value;
                }
            }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: "Include attachment names/captions (metadata only; file bytes are never sent)"
                color: theme.text
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
        }

        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "AI-generated drafts, not comments. Only this post and its local comments are sent to the AI provider; attachment metadata is included only when you enable the option above, and file bytes are never sent. The conversation stays on this device for this post. Insert a draft into the comment composer, review it, and press Comment/Post yourself."
            color: theme.textMuted
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 190
            radius: 10
            color: theme.surfaceAlt
            border.width: 1
            border.color: root.failed ? theme.red : theme.border
            clip: true

            ListView {
                id: responseList
                objectName: "aiThreadMessageList"
                anchors.fill: parent
                anchors.margins: 10
                spacing: 8
                clip: true
                model: root.rows
                Accessible.role: Accessible.List
                Accessible.name: "AI thread conversation drafts"
                onCountChanged: if (count > 0) Qt.callLater(positionViewAtEnd)

                delegate: Item {
                    id: messageRow
                    readonly property bool isUser: modelData.role === "user"
                    readonly property string content: String(modelData.content || "")
                    readonly property bool streaming: !!modelData.streaming
                    readonly property int historyIndex: Number(modelData.historyIndex)
                    width: responseList.width
                    height: bubble.height + 14

                    Rectangle {
                        id: bubble
                        anchors.left: messageRow.isUser ? undefined : parent.left
                        anchors.right: messageRow.isUser ? parent.right : undefined
                        width: Math.min(responseList.width - 16,
                                        messageRow.isUser ? 470 : 600)
                        height: bubbleCol.implicitHeight + 22
                        radius: 12
                        color: messageRow.isUser ? theme.accentSoft : theme.bg
                        border.width: 1
                        border.color: messageRow.isUser ? "#1E5E59" : theme.border

                        ColumnLayout {
                            id: bubbleCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 11
                            spacing: 5

                            Text {
                                visible: !messageRow.isUser
                                Layout.fillWidth: true
                                text: "AI-generated draft" +
                                      (messageRow.streaming ? " · generating…" : "")
                                color: theme.accent
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.fillWidth: true
                                text: messageRow.content
                                color: theme.text
                                font.pixelSize: 13
                                lineHeight: 1.2
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                                Accessible.role: Accessible.StaticText
                                Accessible.name: (messageRow.isUser ? "You: " : "AI-generated draft: ") +
                                                  messageRow.content
                            }
                            AppButton {
                                objectName: "aiThreadUseDraftButton"
                                visible: !messageRow.isUser && !messageRow.streaming &&
                                         messageRow.content.trim().length > 0
                                enabled: !root.busy && messageRow.historyIndex >= 0
                                text: "Use as comment draft"
                                variant: "secondary"
                                small: true
                                accessibleName: "Insert this AI reply as a comment draft for review"
                                onClicked: root.useAsDraft(messageRow.historyIndex)
                            }
                        }
                    }
                }
            }

            Text {
                visible: root.rows.length === 0
                anchors.centerIn: parent
                width: parent.width - 48
                horizontalAlignment: Text.AlignHCenter
                text: app.aiReady
                      ? "Ask a question about this post and its local comments. Nothing is posted automatically."
                      : "Enable AI assistance in Settings first."
                color: theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
        }

        Text {
            visible: root.failed && root.errorText.length > 0
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "Error: " + root.errorText
            color: theme.red
            font.pixelSize: 11
            wrapMode: Text.Wrap
            Accessible.role: Accessible.StaticText
            Accessible.name: "AI thread error: " + root.errorText
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            AppTextField {
                id: threadInput
                objectName: "aiThreadInput"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: app.aiReady
                               ? "Ask AI about this thread…"
                               : "Enable AI assistance in Settings first"
                accessibleName: "AI conversation message for this comment thread"
                enabled: app.aiReady && !root.busy
                onAccepted: root.sendMessage()
            }
            AppButton {
                objectName: "aiThreadSendButton"
                text: "Ask AI"
                iconName: "send"
                variant: "primary"
                small: true
                keepText: true
                enabled: app.aiReady && !root.busy &&
                         threadInput.text.trim().length > 0
                accessibleName: "Send message to AI about this comment thread"
                onClicked: root.sendMessage()
            }
            AppButton {
                objectName: "aiThreadStopButton"
                visible: root.busy
                text: "Stop"
                variant: "ghost"
                small: true
                accessibleName: "Stop AI thread response"
                onClicked: root.cancelRequest()
            }
        }

        Flow {
            Layout.fillWidth: true
            spacing: 8

            AppButton {
                objectName: "aiThreadClearButton"
                text: "Clear history"
                iconName: "trash"
                variant: "ghost"
                small: true
                enabled: root.history.length > 0 || root.busy
                accessibleName: "Clear local AI conversation history for this post"
                onClicked: root.clearHistory()
            }
            AppButton {
                text: "Dismiss"
                variant: "ghost"
                small: true
                accessibleName: "Dismiss AI thread conversation"
                onClicked: root.close()
            }
        }

        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "AI-generated drafts are never posted automatically. Use as comment draft only fills the comment composer; review it and press Comment/Post yourself."
            color: theme.textMuted
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }
    }
}
