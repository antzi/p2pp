import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    objectName: "aiDraftDialog"

    property string task: ""
    property string postId: ""
    property string askQuestion: ""
    property string output: ""
    property string modelName: ""
    property bool busy: false
    property bool failed: false
    property int requestId: 0
    property bool includeAttachmentMetadata: false

    readonly property bool commentTask: root.task === "summarize_discussion" ||
                                        root.task === "review_comments" ||
                                        root.task === "draft_reply"

    signal useAsCommentDraft(string text)

    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"

    function taskTitle(name) {
        if (name === "summarize_post") return "Summarize post";
        if (name === "review_post") return "Review post";
        if (name === "ask_post") return "Ask about post";
        if (name === "summarize_discussion") return "Summarize discussion";
        if (name === "review_comments") return "Review comments";
        if (name === "draft_reply") return "Draft reply";
        return "AI draft";
    }

    function openFor(taskName, postIdIn, questionIn) {
        if (root.busy && root.requestId > 0) {
            var oldId = root.requestId;
            root.busy = false;
            root.requestId = 0;
            app.aiCancel(oldId);
        }
        root.task = taskName || "";
        root.postId = postIdIn || "";
        root.askQuestion = questionIn || "";
        root.includeAttachmentMetadata = false;
        root.output = "";
        root.modelName = "";
        root.failed = false;
        root.busy = false;
        root.requestId = 0;
        askField.text = root.askQuestion;
        root.open();
        if (root.task === "ask_post") {
            root.output = "Enter a question and click Ask.";
            Qt.callLater(function() { askField.forceActiveFocus(); });
        } else {
            root.run();
        }
    }

    function run() {
        if (root.busy && root.requestId > 0) {
            var oldId = root.requestId;
            root.busy = false;
            root.requestId = 0;
            app.aiCancel(oldId);
        }
        if (root.task === "ask_post") {
            root.askQuestion = askField.text.trim();
            if (root.askQuestion.length === 0) {
                app.showToast("Enter a question first");
                return;
            }
        }
        root.output = "";
        root.modelName = "";
        root.failed = false;
        root.busy = true;
        var res = app.aiStartTask(root.task, root.postId, root.askQuestion,
                                  root.includeAttachmentMetadata);
        if (!res || !res.ok) {
            root.busy = false;
            root.failed = true;
            root.output = String((res && res.error) || "AI request failed");
            return;
        }
        root.requestId = Number(res.request_id || 0);
        root.output = "Generating…";
    }

    onClosed: {
        if (root.busy && root.requestId > 0) {
            var oldId = root.requestId;
            root.busy = false;
            root.requestId = 0;
            app.aiCancel(oldId);
        }
    }

    width: Math.min(680, Overlay.overlay ? Overlay.overlay.width - 28 : 680)
    height: Math.min(620, Overlay.overlay ? Overlay.overlay.height - 32 : 620)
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
        function onAiDelta(requestId, text) {
            if (!root.busy || requestId !== root.requestId)
                return;
            if (root.output === "Generating…")
                root.output = "";
            root.output += text;
        }
        function onAiDone(requestId, text, model) {
            if (requestId !== root.requestId)
                return;
            root.busy = false;
            root.requestId = 0;
            root.failed = false;
            root.output = text;
            root.modelName = model || "";
        }
        function onAiError(requestId, message) {
            if (requestId !== root.requestId)
                return;
            root.busy = false;
            root.requestId = 0;
            root.failed = true;
            root.output = "Error: " + message;
            app.showToast(message);
        }
        function onAiCancelled(requestId) {
            if (requestId !== root.requestId)
                return;
            root.busy = false;
            root.requestId = 0;
            if (root.output.trim().length === 0 ||
                root.output === "Generating…")
                root.output = "Cancelled.";
            app.showToast("AI request cancelled");
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: root.taskTitle(root.task)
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
                accessibleName: "Close AI draft dialog"
                onClicked: root.close()
            }
        }

        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "Context: selected post and its local comments only. Output is an AI-generated draft; nothing is published automatically."
            color: theme.textMuted
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }

        RowLayout {
            visible: root.commentTask
            Layout.fillWidth: true
            spacing: 8
            Toggle {
                objectName: "aiDraftIncludeAttachmentsToggle"
                checked: root.includeAttachmentMetadata
                accessibleName: "Include comment attachment names and captions (metadata only)"
                onToggled: function(value) {
                    root.includeAttachmentMetadata = value;
                }
            }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: "Include attachment names/captions on Regenerate (metadata only; file bytes are never sent)"
                color: theme.text
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
        }

        RowLayout {
            visible: root.task === "ask_post"
            Layout.fillWidth: true
            spacing: 8
            AppTextField {
                id: askField
                objectName: "aiDraftAskField"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: "Ask a question about this post…"
                accessibleName: "Question about this post"
                enabled: !root.busy
                onAccepted: root.run()
            }
            AppButton {
                text: "Ask"
                iconName: "send"
                variant: "primary"
                small: true
                keepText: true
                enabled: !root.busy && askField.text.trim().length > 0
                accessibleName: "Send AI question"
                onClicked: root.run()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 150
            radius: 10
            color: theme.surfaceAlt
            border.width: 1
            border.color: root.failed ? theme.red : theme.border

            ScrollView {
                id: outputScroll
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                TextArea {
                    id: outputArea
                    objectName: "aiDraftOutput"
                    width: outputScroll.availableWidth
                    readOnly: true
                    selectByMouse: true
                    text: root.output
                    color: root.failed ? theme.red : theme.text
                    font.pixelSize: 13
                    wrapMode: TextArea.Wrap
                    background: Rectangle { color: "transparent" }
                    Accessible.role: Accessible.StaticText
                    Accessible.name: "AI-generated draft output"
                    Accessible.description: root.output
                    onTextChanged: {
                        if (root.busy)
                            Qt.callLater(function() {
                                outputArea.cursorPosition = outputArea.length;
                            });
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "AI-generated draft · Model: " +
                  (root.modelName.length > 0 ? root.modelName : "—") +
                  " · Nothing is published automatically; review before using or copying."
            color: theme.textMuted
            font.pixelSize: 11
            wrapMode: Text.Wrap
            Accessible.role: Accessible.StaticText
            Accessible.name: "AI-generated draft disclosure: " + text
        }

        Flow {
            Layout.fillWidth: true
            spacing: 8

            AppButton {
                text: "Copy"
                iconName: "copy"
                variant: "primary"
                small: true
                enabled: root.output.trim().length > 0 && !root.busy
                accessibleName: "Copy AI-generated draft"
                onClicked: app.copyText(root.output)
            }
            AppButton {
                text: "Regenerate"
                iconName: "refresh"
                small: true
                enabled: !root.busy && (root.task !== "ask_post" ||
                                        askField.text.trim().length > 0)
                accessibleName: "Regenerate AI-generated draft"
                onClicked: root.run()
            }
            AppButton {
                objectName: "aiDraftUseCommentButton"
                visible: root.task === "draft_reply" &&
                         root.output.trim().length > 0 && !root.busy &&
                         !root.failed
                text: "Use as comment draft"
                variant: "secondary"
                small: true
                accessibleName: "Insert AI reply as a comment draft for review"
                onClicked: root.useAsCommentDraft(root.output.trim())
            }
            AppButton {
                objectName: "aiDraftStopButton"
                visible: root.busy
                text: "Stop"
                variant: "ghost"
                small: true
                accessibleName: "Stop AI request"
                onClicked: {
                    if (root.requestId > 0)
                        app.aiCancel(root.requestId);
                }
            }
            AppButton {
                text: "Dismiss"
                variant: "ghost"
                small: true
                accessibleName: "Dismiss AI draft window"
                onClicked: root.close()
            }
        }
    }
}
