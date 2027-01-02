import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"

/* Drill-down comment view: shows the selected comment together with its
   responses below. Clicking a response opens a new view for that response;
   Return walks back to the previous view. */
Dialog {
    id: root
    objectName: "commentThreadDialog"
    property string postId: ""
    property var stack: []
    property var post: ({})
    property string replyDraft: ""
    property string replyAltText: ""
    property var replyAttachments: []
    property bool commentPickerActive: false
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"

    readonly property var allComments: (post && post.comments) ? post.comments : []
    readonly property string currentCommentId: (stack && stack.length > 0)
                                               ? String(stack[stack.length - 1]) : ""
    readonly property var currentComment: root.findComment(root.currentCommentId)
    readonly property var responses: root.collectResponses(root.currentCommentId)
    readonly property bool hasCurrent: !!(currentComment && currentComment.id !== undefined &&
                                          String(currentComment.id || "").length > 0)

    width: Math.min(620, Overlay.overlay ? Overlay.overlay.width - 28 : 620)
    height: Math.min(760, Overlay.overlay ? Overlay.overlay.height - 32 : 760)
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 0
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: "#99000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    function reload() {
        post = app.postDetail(postId);
    }

    function openFor(pId, commentId) {
        postId = pId || "";
        stack = commentId ? [String(commentId)] : [];
        replyDraft = "";
        replyAttachments = [];
        commentPickerActive = false;
        reload();
        open();
    }

    function findComment(id) {
        var list = root.allComments || [];
        var target = String(id || "");
        if (target.length === 0)
            return ({});
        for (var i = 0; i < list.length; i++) {
            var c = list[i] || {};
            if (String(c.id || "") === target)
                return c;
        }
        return ({});
    }

    function collectResponsesInto(parentId, depth, list, out) {
        for (var i = 0; i < list.length; i++) {
            var c = list[i] || {};
            if (String(c.parentId || "") === String(parentId) &&
                    String(c.id || "").length > 0) {
                out.push({ comment: c, depth: depth });
                root.collectResponsesInto(String(c.id || ""), depth + 1, list, out);
            }
        }
    }

    function collectResponses(id) {
        var out = [];
        var target = String(id || "");
        if (target.length === 0)
            return out;
        root.collectResponsesInto(target, 0, root.allComments || [], out);
        return out;
    }

    function openResponse(commentId) {
        if (!commentId)
            return;
        var next = (root.stack || []).slice();
        next.push(String(commentId));
        root.stack = next;
        root.replyDraft = "";
        root.replyAltText = "";
        root.replyAttachments = [];
    }

    function goBack() {
        if ((root.stack || []).length > 1) {
            root.stack = root.stack.slice(0, root.stack.length - 1);
            root.replyDraft = "";
            root.replyAltText = "";
            root.replyAttachments = [];
        } else {
            root.close();
        }
    }

    function addReplyAttachment(path, name) {
        if (!path || path.length === 0)
            return;
        if (root.replyAttachments.length >= 4) {
            app.showToast("Comments can include up to 4 attachments");
            return;
        }
        var list = root.replyAttachments.slice();
        for (var i = 0; i < list.length; i++) {
            if (list[i].path === path)
                return;
        }
        var slash = path.replace(/\\/g, "/").lastIndexOf("/");
        list.push({
            path: path,
            name: (name && name.length > 0) ? name
                  : (slash >= 0 ? path.substring(slash + 1) : path)
        });
        root.replyAttachments = list;
    }

    function removeReplyAttachment(index) {
        var list = root.replyAttachments.slice();
        list.splice(index, 1);
        root.replyAttachments = list;
    }

    function addSharedReplyMedia(media) {
        if (!media)
            return;
        if (root.replyAttachments.length >= 4) {
            app.showToast("Comments can include up to 4 attachments");
            return;
        }
        var key = media.infohash ||
                  ((media.collection || "") + ":" + (media.path || ""));
        if (!key)
            return;
        var list = root.replyAttachments.slice();
        for (var i = 0; i < list.length; i++) {
            if (list[i].infohash === key)
                return;
        }
        list.push({
            infohash: key,
            name: media.name || "attachment",
            preview: media
        });
        root.replyAttachments = list;
    }

    function startReplyAttachment() {
        root.commentPickerActive = true;
        if (root.mobilePlatform)
            commentMediaAttachDialog.open();
        else
            commentAttachDialog.open();
    }

    function startReplySharedAttachment() {
        commentSharedMediaDialog.open();
    }

    function submitReply() {
        if (root.currentCommentId.length === 0)
            return;
        var hasText = root.replyDraft.trim().length > 0;
        if (!hasText && root.replyAttachments.length === 0)
            return;
        var paths = [];
        var names = [];
        var mediaIhs = [];
        for (var i = 0; i < root.replyAttachments.length; i++) {
            var item = root.replyAttachments[i];
            if (item.infohash)
                mediaIhs.push(item.infohash);
            else {
                paths.push(item.path);
                names.push(item.name);
            }
        }
        if (paths.length > 0 || mediaIhs.length > 0) {
            app.createCommentWithMedia(root.postId, root.currentCommentId,
                                       root.replyDraft, paths, names, mediaIhs,
                                       root.replyAltText.trim());
        } else {
            app.createComment(root.postId, root.currentCommentId, root.replyDraft);
        }
        root.replyDraft = "";
        root.replyAltText = "";
        root.replyAttachments = [];
        Qt.callLater(root.reload);
    }

    function timestampText(comment) {
        var ts = Number((comment && comment.timestamp) || 0);
        if (ts <= 0)
            return "";
        return Qt.formatDateTime(new Date(ts * 1000), "MMM d, hh:mm");
    }

    contentItem: Item {
        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 14
                spacing: 10
                AppButton {
                    objectName: "commentReturnButton"
                    text: "Return"
                    iconName: "back"
                    variant: "ghost"
                    small: true
                    keepText: true
                    accessibleName: "Return to previous view"
                    onClicked: root.goBack()
                }
                Text {
                    Layout.fillWidth: true
                    text: root.stack && root.stack.length > 1 ? "Comment thread" : "Comment"
                    color: theme.text
                    font.pixelSize: 18
                    font.weight: Font.Bold
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                }
                AppButton {
                    iconName: "close"
                    variant: "ghost"
                    small: true
                    accessibleName: "Close comment view"
                    onClicked: root.close()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: theme.border
            }

            Flickable {
                id: threadFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: threadCol.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                ColumnLayout {
                    id: threadCol
                    width: threadFlick.width
                    spacing: 12

                    ColumnLayout {
                        visible: root.hasCurrent
                        Layout.fillWidth: true
                        Layout.margins: 16
                        spacing: 10

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            Avatar {
                                name: root.currentComment.authorName || ""
                                pk: root.currentComment.authorPk || ""
                                size: 38
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 2
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: root.currentComment.authorName ||
                                          String(root.currentComment.authorPk || "").substring(0, 8)
                                    color: theme.text
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                    maximumLineCount: 1
                                }
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: root.timestampText(root.currentComment) +
                                          (root.currentComment.self ? " · you" :
                                           (root.currentComment.fromEndorsed ? " · endorsed contact" :
                                            (root.currentComment.fromContact ? " · contact" : "")))
                                    color: root.currentComment.fromEndorsed ? theme.accent : theme.textMuted
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                    maximumLineCount: 1
                                }
                            }
                            AppButton {
                                visible: root.currentComment.self === true
                                text: "Delete"
                                variant: "ghost"
                                small: true
                                accessibleName: "Retract comment"
                                onClicked: app.retractComment(root.postId,
                                                              root.currentComment.id || "")
                            }
                        }

                        LinkifiedText {
                            Layout.fillWidth: true
                            plainText: root.currentComment.text || ""
                            color: theme.text
                            font.pixelSize: 14
                            lineHeight: 1.3
                        }
                        CommentMediaGrid {
                            visible: (root.currentComment.media || []).length > 0
                            Layout.fillWidth: true
                            postId: root.postId
                            commentId: root.currentComment.id || ""
                            commentAuthorPk: root.currentComment.authorPk || ""
                            items: root.currentComment.media || []
                        }
                    }

                    Text {
                        visible: !root.hasCurrent
                        Layout.fillWidth: true
                        Layout.margins: 24
                        horizontalAlignment: Text.AlignHCenter
                        text: "Comment is no longer available locally."
                        color: theme.textMuted
                        font.pixelSize: 13
                    }

                    ColumnLayout {
                        visible: root.hasCurrent
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.bottomMargin: 16
                        spacing: 8

                        Text {
                            Layout.fillWidth: true
                            text: "Responses (" + root.responses.length + ")"
                            color: theme.text
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        Text {
                            visible: root.responses.length === 0
                            Layout.fillWidth: true
                            text: "No responses yet."
                            color: theme.textMuted
                            font.pixelSize: 11
                        }

                        Repeater {
                            model: root.responses
                            delegate: Rectangle {
                                id: responseCard
                                readonly property var entry: modelData || ({})
                                readonly property var comment: entry.comment || ({})
                                readonly property int depth: Number(entry.depth || 0)
                                Layout.fillWidth: true
                                Layout.leftMargin: Math.min(responseCard.depth * 18, 54)
                                implicitHeight: responseCol.implicitHeight + 16
                                radius: 9
                                color: theme.bg
                                border.width: 1
                                border.color: theme.border

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: root.openResponse(responseCard.comment.id || "")
                                }

                                ColumnLayout {
                                    id: responseCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.margins: 10
                                    spacing: 4

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        Avatar {
                                            name: responseCard.comment.authorName || ""
                                            pk: responseCard.comment.authorPk || ""
                                            size: 22
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            text: responseCard.comment.authorName ||
                                                  String(responseCard.comment.authorPk || "").substring(0, 8)
                                            color: responseCard.comment.fromEndorsed ? theme.accent : theme.text
                                            font.pixelSize: 11
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                        }
                                        Text {
                                            text: root.timestampText(responseCard.comment)
                                            color: theme.textMuted
                                            font.pixelSize: 10
                                        }
                                        AppButton {
                                            visible: responseCard.comment.self === true
                                            text: "Delete"
                                            variant: "ghost"
                                            small: true
                                            accessibleName: "Retract comment"
                                            onClicked: app.retractComment(
                                                root.postId,
                                                responseCard.comment.id || "")
                                        }
                                    }
                                    LinkifiedText {
                                        Layout.fillWidth: true
                                        plainText: responseCard.comment.text || ""
                                        color: theme.text
                                        font.pixelSize: 12
                                        clickable: true
                                        activationDescription: "Open this comment and its responses"
                                        onActivated: root.openResponse(responseCard.comment.id || "")
                                    }
                                    CommentMediaGrid {
                                        visible: (responseCard.comment.media || []).length > 0
                                        Layout.fillWidth: true
                                        postId: root.postId
                                        commentId: responseCard.comment.id || ""
                                        commentAuthorPk: responseCard.comment.authorPk || ""
                                        items: responseCard.comment.media || []
                                    }
                                }
                            }
                        }

                        CommentAttachmentChips {
                            visible: root.replyAttachments.length > 0
                            Layout.fillWidth: true
                            attachments: root.replyAttachments
                            onRemoveRequested: function(index) {
                                root.removeReplyAttachment(index);
                            }
                        }
                        Text {
                            visible: root.replyAttachments.length > 0
                            Layout.fillWidth: true
                            text: "Attachments stay on your devices and are shared as commenter-owned Peeria media (not encrypted)."
                            color: theme.textMuted
                            font.pixelSize: 9
                            wrapMode: Text.Wrap
                        }
                        AppTextField {
                            visible: root.replyAttachments.length > 0
                            Layout.fillWidth: true
                            placeholderText: "Alt text / caption for first attachment (optional)"
                            accessibleName: "Reply attachment alt text"
                            text: root.replyAltText
                            onTextChanged: {
                                if (root.replyAltText !== text)
                                    root.replyAltText = text;
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            spacing: 8
                            AppButton {
                                iconName: "plus"
                                variant: "ghost"
                                small: true
                                accessibleName: "Attach media to reply"
                                onClicked: root.startReplyAttachment()
                            }
                            AppButton {
                                text: "Shared"
                                variant: "ghost"
                                small: true
                                keepText: true
                                accessibleName: "Attach existing shared media to reply"
                                onClicked: root.startReplySharedAttachment()
                            }
                            AppTextField {
                                id: replyField
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                placeholderText: "Write a response…"
                                accessibleName: "Reply text"
                                text: root.replyDraft
                                onTextChanged: {
                                    if (root.replyDraft !== text)
                                        root.replyDraft = text;
                                }
                                onAccepted: root.submitReply()
                            }
                            AppButton {
                                iconName: "send"
                                text: "Reply"
                                variant: "primary"
                                small: true
                                enabled: root.replyDraft.trim().length > 0 ||
                                         root.replyAttachments.length > 0
                                accessibleName: "Post reply"
                                onClicked: root.submitReply()
                            }
                        }
                    }
                }
            }
        }
    }

    MediaAttachDialog {
        id: commentMediaAttachDialog
        objectName: "threadCommentMediaAttachDialog"
        onChooseFile: app.pickMediaFile("comment")
        onTakePhoto: app.captureMediaPhoto("comment")
    }

    FileDialog {
        id: commentAttachDialog
        objectName: "threadCommentAttachDialog"
        title: "Attach media to reply"
        onAccepted: {
            var raw = selectedFile.toString();
            var path = raw.indexOf("file://") === 0
                       ? decodeURIComponent(raw.substring(7)) : raw;
            root.addReplyAttachment(path, "");
            root.commentPickerActive = false;
        }
        onRejected: root.commentPickerActive = false
    }

    CommentSharedMediaDialog {
        id: commentSharedMediaDialog
        objectName: "threadCommentSharedMediaDialog"
        items: app.sharedMedia
        onMediaPicked: function(media) {
            root.addSharedReplyMedia(media);
        }
    }

    Connections {
        target: app
        function onModerationChanged() {
            if (root.opened)
                root.reload();
        }
        function onPostOverlaysChanged() {
            if (root.opened)
                root.reload();
        }
        function onMediaFilePicked(purpose, path, name) {
            if (purpose === "comment" && root.opened && root.commentPickerActive) {
                root.addReplyAttachment(path, name);
                root.commentPickerActive = false;
            }
        }
        function onMediaPickFailed(purpose, error) {
            if (purpose === "comment" && root.opened && root.commentPickerActive) {
                app.showToast(error);
                root.commentPickerActive = false;
            }
        }
    }
}
