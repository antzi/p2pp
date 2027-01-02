import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    objectName: "postDetailDialog"
    property string postId: ""
    property var post: ({})
    property string commentDraft: ""
    property string commentAltText: ""
    property var commentAttachments: []
    property bool commentPickerActive: false
    property bool contactAdded: false
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property string peerReviewBreakdown: {
        if (!post || !post.stats)
            return "";
        var w = post.stats.assessmentWeights || ({});
        var keys = Object.keys(w);
        var parts = [];
        for (var i = 0; i < keys.length; i++)
            parts.push(keys[i] + " " + w[keys[i]]);
        return parts.join(" · ");
    }
    readonly property var mediaItems: (root.post && root.post.media) ? root.post.media : []
    readonly property var liveInfo: (root.post && root.post.stats && root.post.stats.live)
                                    ? root.post.stats.live : ({})
    readonly property bool hasLive: !!(liveInfo && liveInfo.eventId)
    readonly property int mediaColumns: {
        if (mediaItems.length <= 1) return 1;
        return root.width < 480 ? 2 : 3;
    }

    function mediaThumbSize() {
        var available = Math.max(120, root.width - 32);
        if (mediaItems.length <= 1)
            return Math.min(280, available);
        return Math.max(84, Math.floor((available - (mediaColumns - 1) * 8) / mediaColumns));
    }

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

    function openFor(id) {
        postId = id;
        commentDraft = "";
        commentAttachments = [];
        commentPickerActive = false;
        contactAdded = false;
        reload();
        open();
    }

    function addCommentAttachment(path, name) {
        if (!path || path.length === 0)
            return;
        if (commentAttachments.length >= 4) {
            app.showToast("Comments can include up to 4 attachments");
            return;
        }
        var list = commentAttachments.slice();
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
        commentAttachments = list;
    }

    function removeCommentAttachment(index) {
        var list = commentAttachments.slice();
        list.splice(index, 1);
        commentAttachments = list;
    }

    function addSharedCommentMedia(media) {
        if (!media)
            return;
        if (commentAttachments.length >= 4) {
            app.showToast("Comments can include up to 4 attachments");
            return;
        }
        var key = media.infohash ||
                  ((media.collection || "") + ":" + (media.path || ""));
        if (!key)
            return;
        var list = commentAttachments.slice();
        for (var i = 0; i < list.length; i++) {
            if (list[i].infohash === key)
                return;
        }
        list.push({
            infohash: key,
            name: media.name || "attachment",
            preview: media
        });
        commentAttachments = list;
    }

    function startCommentAttachment() {
        commentPickerActive = true;
        if (mobilePlatform)
            commentMediaAttachDialog.open();
        else
            commentAttachDialog.open();
    }

    function startCommentSharedAttachment() {
        commentSharedMediaDialog.open();
    }

    function submitComment() {
        var hasText = commentDraft.trim().length > 0;
        if (!hasText && commentAttachments.length === 0)
            return;
        var paths = [];
        var names = [];
        var mediaIhs = [];
        for (var i = 0; i < commentAttachments.length; i++) {
            var item = commentAttachments[i];
            if (item.infohash)
                mediaIhs.push(item.infohash);
            else {
                paths.push(item.path);
                names.push(item.name);
            }
        }
        if (paths.length > 0 || mediaIhs.length > 0) {
            app.createCommentWithMedia(root.postId, "", root.commentDraft,
                                       paths, names, mediaIhs,
                                       root.commentAltText.trim());
        } else {
            app.createComment(root.postId, "", root.commentDraft);
        }
        root.commentDraft = "";
        root.commentAltText = "";
        root.commentAttachments = [];
        detailCommentField.text = "";
        Qt.callLater(root.reload);
    }

    function authorPk() {
        return post && post.authorPk ? post.authorPk : "";
    }

    function authorName() {
        return post && post.authorName ? post.authorName : "";
    }

    function isContact() {
        if (contactAdded)
            return true;
        if (!post || post.selfPost)
            return true;
        return post.authorInContacts === true || app.contactExists(authorPk());
    }

    function firstTag() {
        if (!post || !post.hashtags || post.hashtags.length === 0)
            return "";
        return String(post.hashtags[0]);
    }

    function moderationLabel(action) {
        if (action === "hide_comment") return "Hidden comment";
        if (action === "unhide_comment") return "Restored comment";
        if (action === "ban_author") return "Banned author from post";
        if (action === "unban_author") return "Unbanned author";
        return String(action || "");
    }

    function policyLabel(name) {
        if (name === "contacts") return "Contacts";
        if (name === "followers") return "Followers";
        if (name === "following") return "Following";
        if (name === "followers+following") return "Followers + Following";
        if (name === "friends") return "Friends";
        if (name === "nobody") return "Nobody";
        return "Anyone";
    }

    function liveStatusLabel(live) {
        if (!live || !live.eventId)
            return "";
        if (live.state === "live") return "LIVE now";
        if (live.state === "scheduled")
            return Number(live.scheduledAt || 0) > 0 ? "Scheduled live" : "Live ready";
        if (live.state === "ended")
            return (live.replay && live.replay.collection)
                    ? "Live ended · replay available" : "Live ended";
        if (live.state === "replay_removed") return "Live ended · replay removed";
        if (live.state === "cancelled") return "Live cancelled";
        return "Live";
    }

    function liveMediaObject() {
        if (!root.hasLive)
            return ({});
        var live = root.liveInfo;
        return {
            collection: "",
            infohash: live.eventId,
            path: live.eventId,
            name: live.media === "audio" ? "Live audio stream" : "Live video stream",
            kind: live.media === "audio" ? "audio" : "video",
            streamUrl: live.streamUrl || "",
            available: false,
            progress: 0
        };
    }

    Connections {
        target: app
        function onLiveChanged() {
            if (root.opened)
                root.reload();
        }
    }

    function statCount(name) {
        if (!post || !post.stats)
            return 0;
        if (name === "reactions")
            return Number(post.stats.reacted || 0);
        if (name === "shares")
            return Number(post.stats.reshares || 0);
        if (name === "comments")
            return post.comments ? post.comments.length : 0;
        var a = post.stats.assessments || ({});
        return Number(a[name] || 0);
    }

    function assessmentActive(name) {
        if (!post || !post.stats)
            return false;
        var mine = post.stats.myAssessments || ({});
        return !!mine[name];
    }

    function assessmentValue() {
        if (assessmentActive("trust")) return "trust";
        if (assessmentActive("doubt")) return "doubt";
        if (assessmentActive("spam")) return "spam";
        return "neutral";
    }

    function assessmentLabel(value) {
        if (value === "trust") return "Trust";
        if (value === "doubt") return "Doubt";
        if (value === "spam") return "Spam";
        return "Neutral";
    }

    function setPostQuality(value) {
        if (assessmentValue() === value)
            return;
        var values = ["trust", "doubt", "spam"];
        for (var qi = 0; qi < values.length; qi++) {
            if (values[qi] !== value && assessmentActive(values[qi]))
                app.assessPost(root.postId, values[qi], true);
        }
        if (value !== "neutral")
            app.assessPost(root.postId, value, false);
        Qt.callLater(root.reload);
    }

    function openPeerProfile() {
        if (!root.post || !root.post.id)
            return;
        peerProfileDialog.openFor(root.authorPk(), root.authorName(),
                                  root.isContact(),
                                  root.post.authorProfileKnown === true);
    }

    function openCommentThread(commentId) {
        if (!root.postId || !commentId)
            return;
        commentThreadDialog.openFor(root.postId, commentId);
    }

    function formatTimestamp(ts) {
        if (!ts)
            return "Just now";
        return Qt.formatDateTime(new Date(Number(ts) * 1000), "MMM d, hh:mm");
    }

    function relationStatus() {
        if (!root.post)
            return "";
        if (root.post.selfPost)
            return "Your post";
        if (app.policyRevision >= 0)
            return app.peerRelationLabel(root.authorPk());
        return root.isContact() ? "Contact" : "Not in contacts";
    }

    contentItem: Item {
        id: page
        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                spacing: 10

                Text {
                    Layout.fillWidth: true
                    text: "Post"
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
                    accessibleName: "Close post details"
                    onClicked: root.close()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: theme.border
            }

            Flickable {
                id: flick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: detailCol.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                ColumnLayout {
                    id: detailCol
                    width: flick.width
                    spacing: 12

                    Text {
                        visible: !root.post || !root.post.id
                        Layout.fillWidth: true
                        Layout.margins: 24
                        horizontalAlignment: Text.AlignHCenter
                        text: "Post is no longer available locally."
                        color: theme.textMuted
                        font.pixelSize: 13
                    }

                    ColumnLayout {
                        visible: !!(root.post && root.post.id)
                        Layout.fillWidth: true
                        Layout.margins: 16
                        spacing: 12

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            Item {
                                id: detailAuthorInfo
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                implicitWidth: detailAuthorRow.implicitWidth
                                implicitHeight: detailAuthorRow.implicitHeight
                                Accessible.role: Accessible.Button
                                Accessible.name: "View profile of " + root.authorName()
                                Accessible.focusable: true

                                RowLayout {
                                    id: detailAuthorRow
                                    anchors.fill: parent
                                    spacing: 10
                                    Avatar {
                                        name: root.authorName()
                                        pk: root.authorPk()
                                        size: 42
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: 2
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 6
                                            Text {
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                text: root.authorName().length > 0
                                                      ? root.authorName() : root.authorPk().substring(0, 8)
                                                color: theme.text
                                                font.pixelSize: 15
                                                font.weight: Font.DemiBold
                                                elide: Text.ElideRight
                                                maximumLineCount: 1
                                            }
                                            Rectangle {
                                                visible: root.relationStatus().length > 0
                                                implicitWidth: relationTxt.implicitWidth + 14
                                                implicitHeight: 18
                                                radius: 9
                                                color: (root.post && root.post.selfPost)
                                                       ? theme.accentSoft : theme.surfaceAlt
                                                border.width: (!root.post.selfPost &&
                                                              !root.isContact()) ? 1 : 0
                                                border.color: theme.amber
                                                Text {
                                                    id: relationTxt
                                                    anchors.centerIn: parent
                                                    text: root.relationStatus()
                                                    color: (root.post && root.post.selfPost)
                                                           ? theme.accent
                                                           : (root.isContact() ? theme.textMuted
                                                                              : theme.amber)
                                                    font.pixelSize: 10
                                                    font.weight: Font.DemiBold
                                                }
                                            }
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            text: root.formatTimestamp(root.post.timestamp)
                                            color: theme.textMuted
                                            font.pixelSize: 11
                                        }
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (root.post.selfPost) {
                                            root.close();
                                            root.navigateRequested(4);
                                        } else {
                                            root.openPeerProfile();
                                        }
                                    }
                                }
                            }
                            AppButton {
                                visible: !root.post.selfPost && !root.isContact()
                                text: "Add contact"
                                iconName: "plus"
                                variant: "primary"
                                small: true
                                keepText: true
                                accessibleName: "Add " + root.authorName() + " as contact"
                                onClicked: {
                                    app.addContact(root.authorPk(),
                                                   root.post.authorProfileKnown
                                                       ? root.authorName() : "",
                                                   false);
                                    root.contactAdded = true;
                                }
                            }
                        }

                        LinkifiedText {
                            id: detailPostText
                            visible: detailPostText.displayText.length > 0
                            Layout.fillWidth: true
                            plainText: root.post.text || ""
                            hideLinks: !!(root.post && root.post.links &&
                                          root.post.links.length > 0)
                            color: theme.text
                            font.pixelSize: 14
                            lineHeight: 1.3
                        }

                        Flow {
                            visible: !!(root.post && root.post.hashtags && root.post.hashtags.length > 0)
                            Layout.fillWidth: true
                            spacing: 6
                            Repeater {
                                model: root.post.hashtags || []
                                delegate: AppButton {
                                    text: "#" + modelData
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Open hashtag " + modelData
                                    onClicked: {
                                        app.openTag(modelData);
                                        root.close();
                                    }
                                }
                            }
                            AppButton {
                                visible: root.firstTag().length > 0 &&
                                         !app.isChannelSubscribed(root.firstTag())
                                text: "Subscribe #" + root.firstTag()
                                iconName: "plus"
                                variant: "secondary"
                                small: true
                                accessibleName: "Subscribe to hashtag channel " + root.firstTag()
                                onClicked: app.subscribeChannel(root.firstTag())
                            }
                        }

                        Repeater {
                            model: root.post.links || []
                            delegate: LinkPreviewCard {
                                Layout.fillWidth: true
                                link: modelData
                            }
                        }

                        Rectangle {
                            visible: root.hasLive
                            Layout.fillWidth: true
                            implicitHeight: detailLiveCol.implicitHeight + 22
                            radius: 11
                            color: root.liveInfo.isLive ? "#2A1530" : theme.surfaceAlt
                            border.width: 1
                            border.color: root.liveInfo.isLive ? "#E2557A" : theme.border
                            ColumnLayout {
                                id: detailLiveCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 11
                                spacing: 8
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        Layout.fillWidth: true
                                        text: root.liveStatusLabel(root.liveInfo) +
                                              " · " + (root.liveInfo.media === "audio" ? "Audio" : "Video") +
                                              " · Audience: " +
                                              root.policyLabel(root.liveInfo.audience)
                                        color: theme.text
                                        font.pixelSize: 13
                                        font.weight: Font.DemiBold
                                        wrapMode: Text.Wrap
                                    }
                                }
                                Text {
                                    visible: !root.liveInfo.allowed && !root.liveInfo.self
                                    Layout.fillWidth: true
                                    text: root.liveInfo.denied
                                          ? "Access to this live event was denied for your audience relation."
                                          : "This live event's audience does not include you."
                                    color: theme.amber
                                    font.pixelSize: 11
                                    wrapMode: Text.Wrap
                                }
                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    AppButton {
                                        visible: root.liveInfo.self && root.liveInfo.isScheduled
                                        text: "Start now"
                                        iconName: "play"
                                        variant: "primary"
                                        small: true
                                        onClicked: app.beginScheduledLive(root.postId)
                                    }
                                    AppButton {
                                        visible: root.liveInfo.self &&
                                                 (root.liveInfo.isScheduled || root.liveInfo.isLive)
                                        text: root.liveInfo.isLive ? "End live" : "Cancel"
                                        variant: "ghost"
                                        small: true
                                        onClicked: {
                                            if (root.liveInfo.isLive)
                                                app.endLiveBroadcast();
                                            else
                                                app.cancelLiveBroadcast(root.postId);
                                        }
                                    }
                                    AppButton {
                                        visible: root.liveInfo.isLive &&
                                                 !root.liveInfo.self &&
                                                 root.liveInfo.allowed
                                        text: "Join live swarm"
                                        iconName: "play"
                                        variant: "primary"
                                        small: true
                                        onClicked: app.joinLiveEvent(root.postId)
                                    }
                                    AppButton {
                                        visible: root.liveInfo.isLive &&
                                                 !root.liveInfo.self &&
                                                 root.liveInfo.allowed
                                        text: "Leave"
                                        variant: "ghost"
                                        small: true
                                        onClicked: app.leaveLiveEvent(root.postId)
                                    }
                                    AppButton {
                                        visible: root.liveInfo.self &&
                                                 root.liveInfo.replay &&
                                                 root.liveInfo.replay.collection &&
                                                 root.liveInfo.replay.collection.length > 0 &&
                                                 !root.liveInfo.replayRemoved
                                        text: "Remove replay"
                                        variant: "ghost"
                                        small: true
                                        onClicked: app.removeLiveReplay(root.postId)
                                    }
                                    InfoTip {
                                        text: "Live viewing joins the signed chunk swarm and relays chunks while you watch. Background seeding can continue under the live seeding limits and contact auto-sharing permissions. Signed access control applies initially; encrypted chunks are deferred. Replay removal signs a tombstone and purges local, linked-device and server copies; peers already holding copies cannot be forced to delete them."
                                    }
                                }
                                MediaView {
                                    visible: root.liveInfo.isLive &&
                                             root.liveInfo.allowed &&
                                             !!root.liveInfo.streamUrl
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: root.liveInfo.media === "audio"
                                                            ? 58 : 230
                                    media: root.liveMediaObject()
                                    senderPk: root.authorPk()
                                }
                            }
                        }

                        Flow {
                            id: mediaGallery
                            visible: root.mediaItems.length > 0
                            Layout.fillWidth: true
                            spacing: 8

                            Repeater {
                                model: root.mediaItems
                                delegate: MediaGalleryThumb {
                                    size: root.mediaThumbSize()
                                    media: modelData
                                    onActivated: mediaGalleryViewer.openGallery(
                                                     root.mediaItems, index,
                                                     root.authorPk())
                                }
                            }
                        }

                        Repeater {
                            model: root.post.embedded || []
                            delegate: Rectangle {
                                id: embeddedDetailCard
                                readonly property string embAuthorPk: modelData.authorPk || ""
                                readonly property var embeddedMedia: modelData.media || []
                                Layout.fillWidth: true
                                implicitHeight: embCol.implicitHeight + 20
                                radius: 10
                                color: theme.surfaceAlt
                                border.width: 1
                                border.color: theme.border
                                ColumnLayout {
                                    id: embCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.margins: 10
                                    spacing: 6
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.authorName ||
                                              (modelData.authorPk || "").substring(0, 8)
                                        color: theme.text
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                    LinkifiedText {
                                        visible: (modelData.text || "").length > 0
                                        Layout.fillWidth: true
                                        plainText: modelData.text || ""
                                        color: theme.text
                                        font.pixelSize: 13
                                    }
                                    MediaFilmStrip {
                                        visible: embeddedDetailCard.embeddedMedia.length > 0
                                        Layout.fillWidth: true
                                        items: embeddedDetailCard.embeddedMedia
                                        senderPk: embeddedDetailCard.embAuthorPk
                                        thumbSize: 84
                                        onItemActivated: function(index) {
                                            mediaGalleryViewer.openGallery(
                                                embeddedDetailCard.embeddedMedia,
                                                index,
                                                embeddedDetailCard.embAuthorPk);
                                        }
                                    }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            height: 1
                            color: theme.border
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            Item {
                                id: detailShareControl
                                width: detailShareButton.implicitWidth
                                height: detailShareButton.implicitHeight
                                AppButton {
                                    id: detailShareButton
                                    anchors.fill: parent
                                    objectName: "detailShareButton"
                                    text: "Share"
                                    iconName: "share"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Share post"
                                    accessibleDescription: "Open share options: Repost or Share to another app"
                                    onClicked: detailShareMenu.opened ? detailShareMenu.close()
                                                                      : detailShareMenu.popup()
                                }
                                Menu {
                                    id: detailShareMenu
                                    objectName: "detailShareMenu"
                                    y: detailShareButton.height + 2
                                    x: 0
                                    width: 200
                                    MenuItem {
                                        objectName: "detailShareRepostItem"
                                        text: "Repost"
                                        Accessible.name: "Repost post on Peeria"
                                        onTriggered: root.repostRequested(
                                                         root.postId, root.authorPk(),
                                                         root.authorName(),
                                                         root.post.text || "",
                                                         root.post.title || "")
                                    }
                                    MenuItem {
                                        objectName: "detailShareToItem"
                                        text: "Share to…"
                                        Accessible.name: "Share post to another app"
                                        onTriggered: {
                                            if (!root.post || root.post.externalShareable !== true) {
                                                app.showToast("Restricted-audience posts cannot be shared outside Peeria.");
                                            } else {
                                                postShareDialog.openFor(root.postId);
                                            }
                                        }
                                    }
                                }
                            }
                            AppButton {
                                iconName: "heart"
                                text: root.post.stats && root.post.stats.myReaction ? "Reacted" : "React"
                                variant: root.post.stats && root.post.stats.myReaction ? "primary" : "secondary"
                                small: true
                                accessibleName: root.post.stats && root.post.stats.myReaction
                                                ? "Remove reaction" : "React to post"
                                onClicked: {
                                    var active = !!(root.post && root.post.stats && root.post.stats.myReaction);
                                    app.reactToPost(root.postId, "", root.authorPk(), "❤️", active);
                                    Qt.callLater(root.reload);
                                }
                            }
                            AppButton {
                                visible: app.aiReady
                                text: "Summarize"
                                variant: "ghost"
                                small: true
                                accessibleName: "Summarize this post with AI assistance"
                                onClicked: aiDraftDialog.openFor("summarize_post", root.postId, "")
                            }
                            AppButton {
                                visible: app.aiReady
                                text: "Review"
                                variant: "ghost"
                                small: true
                                accessibleName: "Review this post with AI assistance"
                                onClicked: aiDraftDialog.openFor("review_post", root.postId, "")
                            }
                            AppButton {
                                visible: app.aiReady
                                text: "Ask"
                                variant: "ghost"
                                small: true
                                accessibleName: "Ask AI about this post"
                                onClicked: aiDraftDialog.openFor("ask_post", root.postId, "")
                            }
                            Item {
                                id: detailQualityControl
                                width: detailQualityButton.implicitWidth
                                height: detailQualityButton.implicitHeight
                                AppButton {
                                    id: detailQualityButton
                                    anchors.fill: parent
                                    objectName: "detailPostQualityButton"
                                    readonly property string activeValue: root.assessmentValue()
                                    text: "Post quality: " + root.assessmentLabel(activeValue)
                                    variant: activeValue === "neutral" ? "ghost" : "primary"
                                    small: true
                                    accessibleName: "Post quality: " +
                                                    root.assessmentLabel(activeValue) +
                                                    ". Open assessment options"
                                    onClicked: detailQualityMenu.opened
                                               ? detailQualityMenu.close()
                                               : detailQualityMenu.popup()
                                }
                                Menu {
                                    id: detailQualityMenu
                                    objectName: "detailPostQualityMenu"
                                    y: detailQualityButton.height + 2
                                    x: 0
                                    width: Math.min(360, root.width - 32)
                                    MenuItem {
                                        enabled: false
                                        implicitHeight: detailQualityExplanation.implicitHeight + 18
                                        contentItem: Text {
                                            id: detailQualityExplanation
                                            width: detailQualityMenu.width - 24
                                            text: "Post quality: signed Trust/Doubt/Spam assessments from you and your contacts. " +
                                                  (root.peerReviewBreakdown.length > 0
                                                   ? "Weighted peer review: " + root.peerReviewBreakdown
                                                   : "No weighted peer review yet.")
                                            color: theme.textMuted
                                            font.pixelSize: 11
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                    MenuSeparator {}
                                    MenuItem {
                                        objectName: "detailPostQualityNeutral"
                                        text: "Neutral"
                                        checkable: true
                                        checked: detailQualityButton.activeValue === "neutral"
                                        onTriggered: root.setPostQuality("neutral")
                                    }
                                    MenuItem {
                                        objectName: "detailPostQualityTrust"
                                        text: "Trust" + (root.statCount("trust") > 0
                                                         ? " " + root.statCount("trust") : "")
                                        checkable: true
                                        checked: detailQualityButton.activeValue === "trust"
                                        onTriggered: root.setPostQuality("trust")
                                    }
                                    MenuItem {
                                        objectName: "detailPostQualityDoubt"
                                        text: "Doubt" + (root.statCount("doubt") > 0
                                                         ? " " + root.statCount("doubt") : "")
                                        checkable: true
                                        checked: detailQualityButton.activeValue === "doubt"
                                        onTriggered: root.setPostQuality("doubt")
                                    }
                                    MenuItem {
                                        objectName: "detailPostQualitySpam"
                                        text: "Spam" + (root.statCount("spam") > 0
                                                        ? " " + root.statCount("spam") : "")
                                        checkable: true
                                        checked: detailQualityButton.activeValue === "spam"
                                        onTriggered: root.setPostQuality("spam")
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            visible: !!(root.post && root.post.selfPost)
                            Layout.fillWidth: true
                            spacing: 6

                            Text {
                                text: "Moderation"
                                color: theme.text
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    text: "Discoverable in channels"
                                    color: theme.text
                                    font.pixelSize: 12
                                }
                                Toggle {
                                    checked: !!(root.post && root.post.discoverable)
                                    accessibleName: "Post discoverable in hashtag channels"
                                    onToggled: function(value) {
                                        if (!root.post || value === !!root.post.discoverable)
                                            return;
                                        app.setPostDiscoverable(root.postId, value);
                                    }
                                }
                                AppButton {
                                    text: "Retract post"
                                    variant: "danger"
                                    small: true
                                    accessibleName: "Retract this post"
                                    onClicked: {
                                        app.retractPost(root.postId);
                                        root.close();
                                    }
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                AppTextField {
                                    id: moderatorField
                                    Layout.fillWidth: true
                                    placeholderText: "Delegate moderator public key (64 hex)"
                                    accessibleName: "Moderator public key to delegate"
                                }
                                AppButton {
                                    text: "Delegate 7d"
                                    iconName: "plus"
                                    variant: "secondary"
                                    small: true
                                    enabled: moderatorField.text.trim().length === 64
                                    accessibleName: "Delegate moderator for this post"
                                    onClicked: {
                                        app.delegatePostModerator(root.postId,
                                                                  moderatorField.text.trim());
                                        moderatorField.text = "";
                                    }
                                }
                            }
                            Repeater {
                                model: (root.post && root.post.moderationGrants) || []
                                delegate: RowLayout {
                                    visible: modelData.active === true
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Text {
                                        Layout.fillWidth: true
                                        text: "Moderator " +
                                              String(modelData.moderator || "").substring(0, 8) +
                                              "… · " +
                                              (Number(modelData.expiresAt || 0) > 0
                                                  ? "until " +
                                                    new Date(Number(modelData.expiresAt) * 1000)
                                                        .toLocaleDateString()
                                                  : "no expiry")
                                        color: theme.textMuted
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                    }
                                    AppButton {
                                        text: "Revoke"
                                        variant: "ghost"
                                        small: true
                                        accessibleName: "Revoke delegated moderator"
                                        onClicked: {
                                            app.revokePostModerator(root.postId,
                                                                    String(modelData.id));
                                            Qt.callLater(root.reload);
                                        }
                                    }
                                }
                            }
                            Repeater {
                                model: (root.post && root.post.moderationActions) || []
                                delegate: RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Text {
                                        Layout.fillWidth: true
                                        text: root.moderationLabel(modelData.action) +
                                              " · " + String(modelData.actor || "").substring(0, 8) +
                                              "…"
                                        color: theme.textMuted
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                    }
                                    AppButton {
                                        visible: modelData.action === "hide_comment"
                                        text: "Restore comment"
                                        variant: "ghost"
                                        small: true
                                        accessibleName: "Restore hidden comment"
                                        onClicked: {
                                            app.moderateComment(root.postId,
                                                                String(modelData.activityId), false);
                                            Qt.callLater(root.reload);
                                        }
                                    }
                                    AppButton {
                                        visible: modelData.action === "ban_author"
                                        text: "Unban author"
                                        variant: "ghost"
                                        small: true
                                        accessibleName: "Unban comment author from post"
                                        onClicked: {
                                            app.banPostCommentAuthor(root.postId,
                                                                     String(modelData.targetAuthor),
                                                                     false);
                                            Qt.callLater(root.reload);
                                        }
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                Layout.fillWidth: true
                                text: "Comments (" +
                                      ((root.post.comments && root.post.comments.length) || 0) + ")"
                                color: theme.text
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Rectangle {
                                implicitWidth: policyPill.implicitWidth + 14
                                implicitHeight: 20
                                radius: 10
                                color: theme.surfaceAlt
                                border.width: 1
                                border.color: theme.border
                                Text {
                                    id: policyPill
                                    anchors.centerIn: parent
                                    text: "Audience: " + root.policyLabel(root.post.commentPolicy)
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                }
                            }
                        }
                        Text {
                            visible: !!(root.post && root.post.commentPolicy &&
                                        root.post.commentPolicy !== "anyone")
                            Layout.fillWidth: true
                            text: "Comments are restricted to this audience using signed follow proofs. The post author can always comment; if you are outside the audience you can still share the post with your own comment."
                            color: theme.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.Wrap
                        }

                        Flow {
                            visible: app.aiReady
                            Layout.fillWidth: true
                            spacing: 6
                            AppButton {
                                visible: !!((root.post && root.post.comments &&
                                             root.post.comments.length) || 0)
                                text: "Summarize discussion"
                                variant: "ghost"
                                small: true
                                accessibleName: "Summarize this comment discussion with AI assistance"
                                onClicked: aiDraftDialog.openFor("summarize_discussion", root.postId, "")
                            }
                            AppButton {
                                visible: !!((root.post && root.post.comments &&
                                             root.post.comments.length) || 0)
                                text: "Review comments"
                                variant: "ghost"
                                small: true
                                accessibleName: "Review these comments with AI assistance"
                                onClicked: aiDraftDialog.openFor("review_comments", root.postId, "")
                            }
                            AppButton {
                                text: "Draft reply"
                                variant: "ghost"
                                small: true
                                accessibleName: "Draft an AI reply for this post"
                                onClicked: aiDraftDialog.openFor("draft_reply", root.postId, "")
                            }
                            AppButton {
                                text: "AI conversation"
                                variant: "ghost"
                                small: true
                                accessibleName: "Open ongoing AI conversation about this comment thread"
                                onClicked: aiThreadDialog.openFor(root.postId)
                            }
                        }

                        Repeater {
                            model: root.post.comments || []
                            delegate: Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: commentCol.implicitHeight + 16
                                radius: 9
                                color: theme.bg
                                border.width: 1
                                border.color: theme.border
                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: root.openCommentThread(modelData.id || "")
                                }
                                ColumnLayout {
                                    id: commentCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.margins: 10
                                    spacing: 4
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        Avatar {
                                            name: modelData.authorName || ""
                                            pk: modelData.authorPk || ""
                                            size: 22
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            text: modelData.authorName ||
                                                  (modelData.authorPk || "").substring(0, 8)
                                            color: (modelData.fromEndorsed || modelData.fromContact)
                                                   ? theme.accent : theme.text
                                            font.pixelSize: 11
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                        }
                                        Text {
                                            visible: !modelData.self
                                            text: modelData.fromEndorsed
                                                  ? "Endorsed" : (modelData.fromContact ? "Contact" : "Other")
                                            color: (modelData.fromEndorsed || modelData.fromContact)
                                                   ? theme.accent : theme.textMuted
                                            font.pixelSize: 9
                                        }
                                        AppButton {
                                            visible: modelData.self === true
                                            text: "Delete"
                                            variant: "ghost"
                                            small: true
                                            accessibleName: "Retract comment"
                                            onClicked: {
                                                app.retractComment(root.postId,
                                                                   modelData.id || "");
                                                Qt.callLater(root.reload);
                                            }
                                        }
                                        AppButton {
                                            visible: !!(root.post && root.post.selfPost)
                                            text: "Hide"
                                            variant: "ghost"
                                            small: true
                                            accessibleName: "Hide comment"
                                            onClicked: {
                                                app.moderateComment(root.postId,
                                                                    modelData.id, true);
                                                Qt.callLater(root.reload);
                                            }
                                        }
                                        AppButton {
                                            visible: !!(root.post && root.post.selfPost) && !modelData.self
                                            text: "Ban"
                                            variant: "ghost"
                                            small: true
                                            accessibleName: "Ban comment author from this post"
                                            onClicked: {
                                                app.banPostCommentAuthor(root.postId,
                                                                         modelData.authorPk, true);
                                                Qt.callLater(root.reload);
                                            }
                                        }
                                    }
                                    LinkifiedText {
                                        Layout.fillWidth: true
                                        plainText: modelData.text || ""
                                        color: theme.text
                                        font.pixelSize: 12
                                        clickable: true
                                        activationDescription: "Open comment and its responses"
                                        onActivated: root.openCommentThread(modelData.id || "")
                                    }
                                    CommentMediaGrid {
                                        visible: (modelData.media || []).length > 0
                                        Layout.fillWidth: true
                                        postId: root.postId
                                        commentId: modelData.id || ""
                                        commentAuthorPk: modelData.authorPk || ""
                                        items: modelData.media || []
                                    }
                                }
                            }
                        }

                        CommentAttachmentChips {
                            visible: root.commentAttachments.length > 0
                            Layout.fillWidth: true
                            attachments: root.commentAttachments
                            onRemoveRequested: function(index) {
                                root.removeCommentAttachment(index);
                            }
                        }
                        Text {
                            visible: root.commentAttachments.length > 0
                            Layout.fillWidth: true
                            text: "Attachments stay on your devices and are shared as commenter-owned Peeria media (not encrypted)."
                            color: theme.textMuted
                            font.pixelSize: 9
                            wrapMode: Text.Wrap
                        }
                        AppTextField {
                            visible: root.commentAttachments.length > 0
                            Layout.fillWidth: true
                            placeholderText: "Alt text / caption for first attachment (optional)"
                            accessibleName: "Comment attachment alt text"
                            text: root.commentAltText
                            onTextChanged: {
                                if (root.commentAltText !== text)
                                    root.commentAltText = text;
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            AppButton {
                                iconName: "plus"
                                variant: "ghost"
                                small: true
                                accessibleName: "Attach media to comment"
                                onClicked: root.startCommentAttachment()
                            }
                            AppButton {
                                text: "Shared"
                                variant: "ghost"
                                small: true
                                keepText: true
                                accessibleName: "Attach existing shared media to comment"
                                onClicked: root.startCommentSharedAttachment()
                            }
                            AppTextField {
                                id: detailCommentField
                                Layout.fillWidth: true
                                placeholderText: "Write a comment…"
                                accessibleName: "Comment text"
                                text: root.commentDraft
                                onTextChanged: {
                                    if (root.commentDraft !== text)
                                        root.commentDraft = text;
                                }
                                onAccepted: root.submitComment()
                            }
                            AppButton {
                                iconName: "send"
                                text: "Comment"
                                variant: "primary"
                                small: true
                                enabled: root.commentDraft.trim().length > 0 ||
                                         root.commentAttachments.length > 0
                                accessibleName: "Post comment"
                                onClicked: root.submitComment()
                            }
                        }
                    }
                }
            }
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
        function onPostStatsChanged(postId) {
            if (root.opened && postId === root.postId)
                root.reload();
        }
        function onMediaFilePicked(purpose, path, name) {
            if (purpose === "comment" && root.opened && root.commentPickerActive) {
                root.addCommentAttachment(path, name);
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

    MediaAttachDialog {
        id: commentMediaAttachDialog
        objectName: "postCommentMediaAttachDialog"
        onChooseFile: app.pickMediaFile("comment")
        onTakePhoto: app.captureMediaPhoto("comment")
    }

    FileDialog {
        id: commentAttachDialog
        objectName: "postCommentAttachDialog"
        title: "Attach media to comment"
        onAccepted: {
            var raw = selectedFile.toString();
            var path = raw.indexOf("file://") === 0
                       ? decodeURIComponent(raw.substring(7)) : raw;
            root.addCommentAttachment(path, "");
            root.commentPickerActive = false;
        }
        onRejected: root.commentPickerActive = false
    }

    CommentSharedMediaDialog {
        id: commentSharedMediaDialog
        objectName: "postCommentSharedMediaDialog"
        items: app.sharedMedia
        onMediaPicked: function(media) {
            root.addSharedCommentMedia(media);
        }
    }

    PostShareDialog {
        id: postShareDialog
    }

    PeerProfileDialog {
        id: peerProfileDialog
        objectName: "postPeerProfileDialog"
        onNavigateRequested: function(page) {
            root.close();
            root.navigateRequested(page);
        }
    }

    CommentThreadDialog {
        id: commentThreadDialog
        objectName: "postCommentThreadDialog"
    }

    AiDraftDialog {
        id: aiDraftDialog
        objectName: "postAiDraftDialog"
        onUseAsCommentDraft: function(text) {
            root.commentDraft = text;
            aiDraftDialog.close();
            app.showToast("AI reply inserted as comment draft — review and press Comment");
            Qt.callLater(function() { detailCommentField.forceActiveFocus(); });
        }
    }

    AiThreadDialog {
        id: aiThreadDialog
        objectName: "postAiThreadDialog"
        onUseAsCommentDraft: function(text) {
            root.commentDraft = text;
            aiThreadDialog.close();
            app.showToast("AI reply inserted as comment draft — review and press Comment");
            Qt.callLater(function() { detailCommentField.forceActiveFocus(); });
        }
    }

    MediaGalleryViewer {
        id: mediaGalleryViewer
    }

    signal navigateRequested(int page)
    signal repostRequested(string postId, string authorPk, string authorName,
                           string text, string title)
}
