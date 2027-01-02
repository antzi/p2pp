import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    objectName: "feedPage"
    property var localAttachments: []
    property var pendingAttachMedia: []
    property var pendingAttachPosts: []
    property var repostTarget: null
    readonly property var sharedMediaList: app.sharedMedia
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: width < 760 || root.mobilePlatform
    property bool attachPanelOpen: false
    property bool onboardingDismissed: false
    property bool composerOpen: false
    property var commentAttachTarget: null
    property bool liveMode: false
    property string liveMediaKind: "video"
    property string liveAudience: "anyone"
    property string liveScheduleText: ""
    readonly property var liveAudienceLabels: [
        "Anyone", "Contacts", "Followers", "Following",
        "Followers + Following", "Friends", "Nobody"
    ]
    readonly property var liveAudienceValues: [
        "anyone", "contacts", "followers", "following",
        "followers+following", "friends", "nobody"
    ]
    property bool postDiscoverable: false
    property string postCommentPolicy: "account"
    readonly property var commentPolicyLabels: [
        "Comments: account default", "Anyone", "Followers", "Following",
        "Followers + Following", "Friends", "Nobody"
    ]
    readonly property var commentPolicyValues: [
        "account", "anyone", "followers", "following",
        "followers+following", "friends", "nobody"
    ]
    property string peerProfilePk: ""
    property string peerProfileName: ""
    property bool peerProfileIsContact: false
    property bool peerProfileKnown: false
    property string aiCommentTargetPostId: ""
    property string aiThreadTargetPostId: ""
    signal navigate(int page)
    signal openMediaTheater(string url, string name, string kind, string posterUrl)
    signal insertCommentDraft(string postId, string text)
    property var galleryHoverItem: null
    property real galleryHoverX: 0
    property real galleryHoverTop: 0
    property real galleryHoverBottom: 0
    property bool galleryTooltipVisible: false
    readonly property var galleryItem: root.galleryHoverItem || ({})
    onComposerOpenChanged: {
        if (composerOpen) {
            postDiscoverable = app.discoverableHashtagPosts;
            postCommentPolicy = "account";
            liveMode = false;
            liveMediaKind = "video";
            liveAudience = "anyone";
            liveScheduleText = "";
        }
    }
    onAttachPanelOpenChanged: {
        if (!attachPanelOpen)
            endGalleryHover();
    }
    onVisibleChanged: {
        if (!visible)
            endGalleryHover();
    }

    function focusComposer() {
        root.composerOpen = true;
        Qt.callLater(function() { postText.forceActiveFocus(); });
    }

    function openPeerProfile(pk, name, inContacts, profileKnown) {
        root.peerProfilePk = pk || "";
        root.peerProfileName = name || "";
        root.peerProfileIsContact = inContacts === true;
        root.peerProfileKnown = profileKnown === true;
        peerProfileDialog.open();
    }

    function openAddContact(pk, name, profileKnown) {
        contactDialog.openForAdd(pk || "",
                                 profileKnown === true ? (name || "") : "");
    }

    Shortcut {
        sequence: "Ctrl+Return"
        enabled: root.visible
        onActivated: root.submitPost()
    }

    function startGalleryHover(item, tile) {
        galleryHoverItem = item;
        var p = tile.mapToItem(root, 0, 0);
        galleryHoverX = p.x + tile.width / 2;
        galleryHoverTop = p.y;
        galleryHoverBottom = p.y + tile.height;
        galleryTooltipVisible = false;
        galleryTooltipTimer.restart();
    }

    function endGalleryHover() {
        galleryTooltipTimer.stop();
        galleryTooltipVisible = false;
        galleryHoverItem = null;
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

    function clearLocalAttachments() {
        root.localAttachments = [];
    }

    function formatTimestamp(ts) {
        if (!ts) return "Just now";
        return Qt.formatDateTime(new Date(Number(ts) * 1000), "MMM d, hh:mm");
    }

    function fmtSize(bytes) {
        var n = Number(bytes || 0);
        var units = ["B", "KiB", "MiB", "GiB", "TiB"];
        var i = 0;
        while (n >= 1024 && i < units.length - 1) {
            n /= 1024;
            i++;
        }
        return (i === 0 ? Math.round(n) : n.toFixed(1)) + " " + units[i];
    }

    function kindLabel(kind) {
        if (kind === "image") return "Image";
        if (kind === "video") return "Video";
        if (kind === "audio") return "Audio";
        if (kind === "text") return "Text";
        return "File";
    }

    function previewSnippet(text, maxLen) {
        var t = String(text || "").replace(/\s+/g, " ").trim();
        if (t.length > maxLen)
            return t.substring(0, maxLen - 1) + "…";
        return t;
    }

    function mediaAttached(ih) {
        for (var i = 0; i < pendingAttachMedia.length; i++) {
            if (pendingAttachMedia[i].infohash === ih)
                return true;
        }
        return false;
    }

    function postAttached(id) {
        if (repostTarget && repostTarget.id === id)
            return true;
        for (var i = 0; i < pendingAttachPosts.length; i++) {
            if (pendingAttachPosts[i].id === id)
                return true;
        }
        return false;
    }

    function addAttachMedia(ih, name, kind, sizeText, textPreview, fileUrl) {
        if (mediaAttached(ih))
            return;
        var list = pendingAttachMedia.slice();
        list.push({
            infohash: ih,
            name: name,
            kind: kind || "file",
            sizeText: sizeText || "",
            media: {
                infohash: ih,
                name: name,
                kind: kind || "file",
                fileUrl: fileUrl || "",
                textPreview: textPreview || "",
                available: true
            }
        });
        pendingAttachMedia = list;
    }

    function removeAttachMedia(index) {
        var list = pendingAttachMedia.slice();
        list.splice(index, 1);
        pendingAttachMedia = list;
    }

    function removeAttachMediaByIh(ih) {
        for (var i = 0; i < pendingAttachMedia.length; i++) {
            if (pendingAttachMedia[i].infohash === ih) {
                removeAttachMedia(i);
                return;
            }
        }
    }

    function postMediaPreview(item) {
        if (item && item.media && item.media.length > 0)
            return item.media[0];
        return {};
    }

    function addAttachPost(id, authorPk, authorName, timestamp, text, title, media) {
        if (postAttached(id))
            return;
        var list = pendingAttachPosts.slice();
        list.push({
            id: id,
            authorPk: authorPk || "",
            authorName: authorName || "",
            timestamp: timestamp || 0,
            text: text || "",
            title: title || "",
            media: media || []
        });
        pendingAttachPosts = list;
    }

    function removeAttachPost(index) {
        var list = pendingAttachPosts.slice();
        list.splice(index, 1);
        pendingAttachPosts = list;
    }

    function openPost(postId) {
        if (!postId)
            return;
        postDetailDialog.openFor(postId);
    }

    function openCommentThread(postId, commentId) {
        if (!postId || !commentId)
            return;
        commentThreadDialog.openFor(postId, commentId);
    }

    function openAiDraft(task, postId, question) {
        if (!postId)
            return;
        root.aiCommentTargetPostId = postId;
        aiDraftDialog.openFor(task, postId, question || "");
    }

    function openAiThread(postId) {
        if (!postId)
            return;
        root.aiThreadTargetPostId = postId;
        aiThreadDialog.openFor(postId);
    }

    function openMediaGallery(items, index, senderPk) {
        if (!items || items.length === 0)
            return;
        feedMediaViewer.openGallery(items, index || 0, senderPk || "");
    }

    function startRepost(id, infohash, authorPk, authorName, text, title) {
        repostTarget = {
            id: id,
            infohash: infohash,
            authorPk: authorPk,
            authorName: authorName,
            text: text || "",
            title: title || ""
        };
        attachPanelOpen = false;
        composerOpen = true;
        Qt.callLater(function() {
            feedList.positionViewAtBeginning();
            postText.forceActiveFocus();
        });
    }

    function acceptSharedContent(text, path, name) {
        composerOpen = true;
        if (text && text.length > 0) {
            postText.text = postText.text.length > 0
                    ? postText.text + "\n" + text : text;
        }
        if (path && path.length > 0)
            root.addLocalAttachment(path, name);
    }

    function acceptSharedBatch(text, paths, names) {
        composerOpen = true;
        if (text && text.length > 0) {
            postText.text = postText.text.length > 0
                    ? postText.text + "\n" + text : text;
        }
        for (var i = 0; i < (paths || []).length; i++)
            root.addLocalAttachment(paths[i], (names || [])[i] || "");
    }

    function liveStatusLabel(live) {
        if (!live || !live.eventId)
            return "";
        if (live.state === "live")
            return "LIVE now";
        if (live.state === "scheduled")
            return Number(live.scheduledAt || 0) > 0 ? "Scheduled live" : "Live ready";
        if (live.state === "ended")
            return (live.replay && live.replay.collection)
                    ? "Live ended · replay available" : "Live ended";
        if (live.state === "replay_removed")
            return "Live ended · replay removed";
        if (live.state === "cancelled")
            return "Live cancelled";
        return "Live";
    }

    function liveAudienceLabel(name) {
        if (name === "contacts") return "Contacts";
        if (name === "followers") return "Followers";
        if (name === "following") return "Following";
        if (name === "followers+following") return "Followers + Following";
        if (name === "friends") return "Friends";
        if (name === "nobody") return "Nobody";
        return "Anyone";
    }

    function submitPost() {
        if (root.liveMode) {
            var scheduledTs = 0;
            var sched = root.liveScheduleText.trim();
            if (sched.length > 0) {
                var parsed = new Date(sched);
                if (isNaN(parsed.getTime())) {
                    app.showToast("Use a valid date/time such as 2026-12-27 20:00 for scheduled live");
                    return;
                }
                scheduledTs = Math.floor(parsed.getTime() / 1000);
            }
            app.startLiveBroadcast(postText.text, root.liveMediaKind,
                                   root.liveAudience, scheduledTs);
            root.composerOpen = false;
            return;
        }
        var mediaIhs = [];
        for (var i = 0; i < pendingAttachMedia.length; i++)
            mediaIhs.push(pendingAttachMedia[i].infohash);
        var postIds = [];
        for (var j = 0; j < pendingAttachPosts.length; j++)
            postIds.push(pendingAttachPosts[j].id);
        var paths = [];
        var names = [];
        for (var k = 0; k < root.localAttachments.length; k++) {
            paths.push(root.localAttachments[k].path);
            names.push(root.localAttachments[k].name);
        }
        app.createPostAdvancedMulti(postText.text, paths, names,
                                    mediaIhs, postIds,
                                    root.repostTarget ? root.repostTarget.id : "",
                                    root.postDiscoverable ? 1 : 0,
                                    root.postCommentPolicy);
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: root.narrow ? 16 : 28
        anchors.rightMargin: root.narrow ? 16 : 28
        anchors.topMargin: root.narrow ? 14 : 22
        title: "Feed"
        subtitle: "Posts and media shared by your people"
    }

    Rectangle {
        id: composerCard
        visible: root.composerOpen
        anchors.top: header.bottom
        anchors.topMargin: 14
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: root.narrow ? 14 : 28
        anchors.rightMargin: root.narrow ? 14 : 28
        implicitHeight: compCol.implicitHeight + (root.narrow ? 24 : 32)
        radius: 14
        color: theme.surface
        border.width: 1
        border.color: theme.border

        ColumnLayout {
            id: compCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: root.narrow ? 12 : 16
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    text: root.liveMode ? "Go live" :
                          (root.repostTarget !== null ? "Share a post" : "New post")
                    color: theme.text
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                }
                InfoTip {
                    text: "Text, images, videos and audio become one post. Media files are shared as signed catalog collections so contacts can fetch, preview, zoom and play them right in their feed. Attach existing shared media or posts, or share a post with your own comment. Live broadcasts create a signed announcement post with an optional start time, relay signed hash-chained chunks, and publish a replay on the same post."
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    text: root.liveMode ? "Back to post" : "Go live"
                    iconName: "play"
                    variant: root.liveMode ? "primary" : "ghost"
                    small: true
                    keepText: true
                    accessibleName: root.liveMode ? "Switch back to normal post" : "Create live broadcast"
                    onClicked: root.liveMode = !root.liveMode
                }
                AppButton {
                    iconName: "close"
                    variant: "ghost"
                    small: true
                    accessibleName: "Close post composer"
                    onClicked: root.composerOpen = false
                }
            }

            TextArea {
                id: postText
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                implicitHeight: 66
                placeholderText: "Share something with your contacts…"
                placeholderTextColor: theme.textMuted
                color: theme.text
                selectionColor: theme.accent
                selectedTextColor: theme.onAccent
                font.pixelSize: 13
                wrapMode: TextEdit.Wrap
                leftPadding: 12
                rightPadding: 12
                topPadding: 10
                bottomPadding: 10
                Accessible.role: Accessible.EditableText
                Accessible.name: "Post text"
                Accessible.description: "Write a post. Press Ctrl+Return to publish."
                background: Rectangle {
                    radius: 10
                    color: theme.surfaceAlt
                    border.width: 1
                    border.color: postText.activeFocus ? theme.accent : theme.border
                    Behavior on border.color { ColorAnimation { duration: 100 } }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Toggle {
                    checked: root.postDiscoverable
                    accessibleName: "Discoverable in hashtag channels"
                    onToggled: function(value) { root.postDiscoverable = value; }
                }
                Text {
                    Layout.fillWidth: true
                    text: "Discoverable in hashtag channels"
                    color: theme.text
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
                InfoTip {
                    text: "When enabled, hashtags in this post can be found through open hashtag channel search and configured channel relays. Requires at least one #hashtag. Default follows Settings → Posts with hashtags are discoverable."
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    text: "Who can comment"
                    color: theme.text
                    font.pixelSize: 12
                }
                ComboBox {
                    id: commentPolicyCombo
                    Layout.fillWidth: true
                    Layout.maximumWidth: 260
                    model: root.commentPolicyLabels
                    currentIndex: Math.max(0, root.commentPolicyValues.indexOf(root.postCommentPolicy))
                    Accessible.role: Accessible.ComboBox
                    Accessible.name: "Comment audience for this post"
                    onActivated: function(index) {
                        root.postCommentPolicy = root.commentPolicyValues[index];
                    }
                }
                InfoTip {
                    text: "Signed into this post. Restricted audiences require verifiable follower/following/friend records; the post author can always comment. People outside the audience can still repost the post with their own comment."
                }
            }

            Rectangle {
                visible: root.liveMode
                Layout.fillWidth: true
                implicitHeight: liveCol.implicitHeight + 20
                radius: 12
                color: theme.surfaceAlt
                border.width: 1
                border.color: theme.border
                ColumnLayout {
                    id: liveCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 10
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: "Media"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        ComboBox {
                            id: liveMediaCombo
                            Layout.preferredWidth: 140
                            model: ["Video", "Audio"]
                            currentIndex: root.liveMediaKind === "audio" ? 1 : 0
                            Accessible.name: "Live media type"
                            onActivated: function(index) {
                                root.liveMediaKind = index === 1 ? "audio" : "video";
                            }
                        }
                        Text {
                            text: "Audience"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        ComboBox {
                            id: liveAudienceCombo
                            Layout.fillWidth: true
                            Layout.maximumWidth: 240
                            model: root.liveAudienceLabels
                            currentIndex: Math.max(0, root.liveAudienceValues.indexOf(root.liveAudience))
                            Accessible.name: "Live broadcast audience"
                            onActivated: function(index) {
                                root.liveAudience = root.liveAudienceValues[index];
                            }
                        }
                        InfoTip {
                            text: "Default audience is Anyone. You can opt into Contacts, Followers, Following, Followers + Following, Friends or Nobody. Audience limits are signed into the live announcement and enforced with signed follow proofs initially; chunk encryption is planned for a later phase."
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: "Start time"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: liveScheduleField
                            Layout.fillWidth: true
                            placeholderText: "Now (or e.g. 2026-12-27 20:00 local)"
                            text: root.liveScheduleText
                            onTextChanged: {
                                if (root.liveScheduleText !== text)
                                    root.liveScheduleText = text;
                            }
                            Accessible.name: "Optional scheduled live start time"
                        }
                        InfoTip {
                            text: "Leave empty to start immediately. Set a local date/time to publish a scheduled live announcement; you can start it automatically or with Start now. Recording is replicated to your linked devices and servers; background seeding is allowed within contact auto-sharing permissions and the global live seeding limits in Settings."
                        }
                    }
                }
            }

            /* Repost banner */
            Rectangle {
                visible: root.repostTarget !== null
                Layout.fillWidth: true
                implicitHeight: repostRow.implicitHeight + 18
                radius: 10
                color: theme.accentSoft
                border.width: 1
                border.color: "#1E5E59"

                RowLayout {
                    id: repostRow
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 9
                    spacing: 8

                    Text {
                        text: "🔁"
                        font.pixelSize: 13
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: {
                            if (!root.repostTarget)
                                return "";
                            var preview = root.repostTarget.text || root.repostTarget.title ||
                                          root.repostTarget.authorName;
                            if (preview.length > 80)
                                preview = preview.substring(0, 77) + "…";
                            return "Sharing " + root.repostTarget.authorName + "'s post" +
                                   (preview.length > 0 ? ": " + preview : "");
                        }
                        color: theme.text
                        font.pixelSize: 12
                        elide: Text.ElideRight
                    }
                    AppButton {
                        text: "Cancel"
                        variant: "ghost"
                        small: true
                        onClicked: root.repostTarget = null
                    }
                }
            }

            /* Attach existing items panel */
            Rectangle {
                id: attachPanel
                visible: root.attachPanelOpen
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? attachCol.implicitHeight + 24 : 0
                radius: 12
                color: theme.surfaceAlt
                border.width: 1
                border.color: theme.border
                clip: true

                ColumnLayout {
                    id: attachCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 12
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Attach an item already being shared"
                            color: theme.text
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                        Text {
                            text: root.pendingAttachMedia.length + root.pendingAttachPosts.length > 0
                                  ? (root.pendingAttachMedia.length + root.pendingAttachPosts.length) + " selected"
                                  : (root.narrow ? "Select" : "Select items to include")
                            color: theme.textMuted
                            font.pixelSize: 11
                        }
                    }

                    Flickable {
                        id: attachFlick
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.min(320, Math.max(120, attachContent.implicitHeight))
                        contentWidth: width
                        contentHeight: attachContent.implicitHeight
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        onMovementStarted: root.endGalleryHover()
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        ColumnLayout {
                            id: attachContent
                            width: attachFlick.width
                            spacing: 6

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: "Shared media"
                                    color: theme.textMuted
                                    elide: Text.ElideRight
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                }
                                Text {
                                    visible: root.sharedMediaList.length > 0
                                    text: root.sharedMediaList.length +
                                          (root.sharedMediaList.length === 1 ? " item" : " items") +
                                          (root.narrow ? "" : " · hover for details")
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                }
                            }
                            Text {
                                visible: root.sharedMediaList.length === 0
                                text: "No shared media yet."
                                color: theme.textMuted
                                font.pixelSize: 11
                            }

                            /* Thumbnail gallery: click a tile to attach/detach.
                               Filename and details appear as a delayed tooltip. */
                            Flow {
                                id: mediaGallery
                                Layout.fillWidth: true
                                Layout.preferredHeight: implicitHeight
                                spacing: 8

                                Repeater {
                                    model: root.sharedMediaList
                                    delegate: Rectangle {
                                        id: mediaTile
                                        readonly property bool attached: root.mediaAttached(modelData.infohash)
                                        readonly property bool hovered: tileMouse.containsMouse
                                        width: 108
                                        height: 108
                                        radius: 10
                                        color: theme.surface
                                        border.width: mediaTile.attached ? 2 : 1
                                        border.color: mediaTile.attached ? theme.accent
                                                     : (mediaTile.hovered ? theme.accentHover : theme.border)
                                        clip: true
                                        activeFocusOnTab: true
                                        Accessible.role: Accessible.Button
                                        Accessible.name: (modelData.name || "media") + ", " +
                                                         root.kindLabel(modelData.kind) +
                                                         (mediaTile.attached ? ", attached" : "")
                                        Accessible.description: mediaTile.attached
                                                               ? "Activate to detach from post"
                                                               : "Activate to attach to post"
                                        Accessible.focusable: true
                                        Accessible.focused: activeFocus
                                        Behavior on border.color { ColorAnimation { duration: 80 } }

                                        Keys.onPressed: function(event) {
                                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter ||
                                                event.key === Qt.Key_Space) {
                                                if (mediaTile.attached) {
                                                    root.removeAttachMediaByIh(modelData.infohash);
                                                } else {
                                                    root.addAttachMedia(modelData.infohash, modelData.name,
                                                                        modelData.kind, modelData.sizeText,
                                                                        modelData.textPreview, modelData.fileUrl);
                                                }
                                                event.accepted = true;
                                            }
                                        }

                                        Rectangle {
                                            anchors.fill: parent
                                            anchors.margins: 1
                                            radius: 9
                                            color: "transparent"
                                            border.width: 2
                                            border.color: theme.accent
                                            visible: mediaTile.activeFocus
                                            z: 20
                                        }

                                        MediaThumb {
                                            anchors.centerIn: parent
                                            size: 96
                                            media: ({
                                                infohash: modelData.infohash,
                                                collection: modelData.collection || "",
                                                name: modelData.name,
                                                kind: modelData.kind,
                                                fileUrl: modelData.fileUrl,
                                                textPreview: modelData.textPreview,
                                                available: !!modelData.available
                                            })
                                        }

                                        Rectangle {
                                            visible: mediaTile.attached
                                            anchors.top: parent.top
                                            anchors.right: parent.right
                                            anchors.margins: 5
                                            width: 22
                                            height: 22
                                            radius: 11
                                            color: theme.accent
                                            border.width: 2
                                            border.color: theme.surface
                                            Icon {
                                                anchors.centerIn: parent
                                                name: "check"
                                                size: 12
                                                color: theme.onAccent
                                            }
                                        }

                                        Rectangle {
                                            visible: mediaTile.attached
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            anchors.bottom: parent.bottom
                                            height: 22
                                            color: "#E6123A38"
                                            Text {
                                                anchors.centerIn: parent
                                                text: "✓ Attached"
                                                color: theme.accent
                                                font.pixelSize: 10
                                                font.weight: Font.DemiBold
                                            }
                                        }

                                        Rectangle {
                                            visible: mediaTile.hovered && !mediaTile.attached
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            anchors.bottom: parent.bottom
                                            height: 22
                                            color: "#CC0D1117"
                                            Text {
                                                anchors.centerIn: parent
                                                text: "Click to attach"
                                                color: theme.text
                                                font.pixelSize: 10
                                                font.weight: Font.DemiBold
                                            }
                                        }

                                        MouseArea {
                                            id: tileMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                mediaTile.forceActiveFocus();
                                                if (mediaTile.attached) {
                                                    root.removeAttachMediaByIh(modelData.infohash);
                                                } else {
                                                    root.addAttachMedia(modelData.infohash, modelData.name,
                                                                        modelData.kind, modelData.sizeText,
                                                                        modelData.textPreview, modelData.fileUrl);
                                                }
                                            }
                                            onEntered: root.startGalleryHover(modelData, mediaTile)
                                            onExited: root.endGalleryHover()
                                        }
                                    }
                                }
                            }

                            Text {
                                Layout.topMargin: 4
                                text: "Posts"
                                color: theme.textMuted
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                            Text {
                                visible: feed.count === 0
                                text: "No posts to attach yet."
                                color: theme.textMuted
                                font.pixelSize: 11
                            }
                            Repeater {
                                model: feed
                                delegate: Rectangle {
                                    id: postAttachRow
                                    readonly property bool attached: root.postAttached(model.postId)
                                    readonly property bool hasMedia: model.media &&
                                                                     model.media.length > 0
                                    readonly property var firstMedia: hasMedia
                                                                        ? model.media[0] : ({})
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 76
                                    radius: 10
                                    color: attached ? theme.accentSoft : theme.surface
                                    border.width: 1
                                    border.color: attached ? theme.accent : theme.border
                                    Behavior on color { ColorAnimation { duration: 100 } }

                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.margins: 8
                                        spacing: 10

                                        MediaThumb {
                                            visible: postAttachRow.hasMedia
                                            Layout.preferredWidth: 58
                                            Layout.preferredHeight: 58
                                            media: postAttachRow.firstMedia
                                        }
                                        Rectangle {
                                            visible: !postAttachRow.hasMedia
                                            Layout.preferredWidth: 58
                                            Layout.preferredHeight: 58
                                            radius: 8
                                            color: theme.surfaceAlt
                                            border.width: 1
                                            border.color: theme.border
                                            Avatar {
                                                anchors.centerIn: parent
                                                name: model.authorName
                                                pk: model.authorPk
                                                size: 36
                                            }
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
                                                    text: model.authorName
                                                    color: theme.text
                                                    font.pixelSize: 12
                                                    font.weight: Font.DemiBold
                                                    elide: Text.ElideRight
                                                }
                                                Rectangle {
                                                    width: postKindTxt.implicitWidth + 12
                                                    height: 17
                                                    radius: 8
                                                    color: theme.surfaceAlt
                                                    border.width: 1
                                                    border.color: theme.border
                                                    Text {
                                                        id: postKindTxt
                                                        anchors.centerIn: parent
                                                        text: "Post"
                                                        color: theme.textMuted
                                                        font.pixelSize: 9
                                                        font.weight: Font.DemiBold
                                                    }
                                                }
                                            }
                                            Text {
                                                Layout.fillWidth: true
                                                text: root.previewSnippet(
                                                    (model.text || "").length > 0
                                                        ? model.text
                                                        : ((model.title || "").length > 0
                                                               ? model.title : "(media post)"), 150)
                                                color: theme.textMuted
                                                font.pixelSize: 10
                                                wrapMode: Text.Wrap
                                                maximumLineCount: 2
                                                elide: Text.ElideRight
                                                textFormat: Text.PlainText
                                            }
                                            Text {
                                                Layout.fillWidth: true
                                                text: (postAttachRow.hasMedia
                                                       ? model.media.length +
                                                         (model.media.length === 1 ? " media item" : " media items")
                                                       : "Text post") +
                                                      " · " + root.formatTimestamp(model.timestamp)
                                                color: theme.textMuted
                                                font.pixelSize: 10
                                                elide: Text.ElideRight
                                            }
                                        }

                                        AppButton {
                                            text: postAttachRow.attached ? "Attached" : "Attach"
                                            iconName: postAttachRow.attached ? "check" : "plus"
                                            variant: postAttachRow.attached ? "primary" : "secondary"
                                            small: true
                                            onClicked: {
                                                if (postAttachRow.attached) {
                                                    for (var i = 0; i < root.pendingAttachPosts.length; i++) {
                                                        if (root.pendingAttachPosts[i].id === model.postId) {
                                                            root.removeAttachPost(i);
                                                            break;
                                                        }
                                                    }
                                                } else {
                                                    root.addAttachPost(model.postId, model.authorPk,
                                                                       model.authorName, model.timestamp,
                                                                       model.text, model.title, model.media);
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

            RowLayout {
                visible: !root.narrow
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    text: "Attach media"
                    iconName: "plus"
                    keepText: true
                    onClicked: {
                        if (root.mobilePlatform)
                            mediaAttachDialog.open();
                        else
                            attachDialog.open();
                    }
                }
                AppButton {
                    text: root.attachPanelOpen
                          ? "Hide attach list"
                          : (root.pendingAttachMedia.length + root.pendingAttachPosts.length > 0
                                 ? "Attach existing (" +
                                   (root.pendingAttachMedia.length + root.pendingAttachPosts.length) + ")"
                                 : "Attach existing")
                    keepText: true
                    variant: root.attachPanelOpen ? "ghost" : "secondary"
                    onClicked: root.attachPanelOpen = !root.attachPanelOpen
                }

                Item { Layout.fillWidth: true }

                AppButton {
                    text: "Post"
                    iconName: "send"
                    keepText: true
                    variant: "primary"
                    enabled: postText.text.trim().length > 0 ||
                             root.localAttachments.length > 0 ||
                             root.pendingAttachMedia.length > 0 ||
                             root.pendingAttachPosts.length > 0 ||
                             root.repostTarget !== null
                    onClicked: root.submitPost()
                }
            }

            ColumnLayout {
                visible: root.narrow
                Layout.fillWidth: true
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    AppButton {
                        Layout.fillWidth: true
                        text: "Attach media"
                        iconName: "plus"
                        keepText: true
                        onClicked: {
                            if (root.mobilePlatform)
                                mediaAttachDialog.open();
                            else
                                attachDialog.open();
                        }
                    }
                    AppButton {
                        Layout.fillWidth: true
                        text: root.attachPanelOpen
                              ? "Hide"
                              : (root.pendingAttachMedia.length + root.pendingAttachPosts.length > 0
                                     ? "Existing (" +
                                       (root.pendingAttachMedia.length + root.pendingAttachPosts.length) + ")"
                                     : "Existing")
                        keepText: true
                        variant: root.attachPanelOpen ? "ghost" : "secondary"
                        accessibleName: "Attach existing shared media or posts"
                        onClicked: root.attachPanelOpen = !root.attachPanelOpen
                    }
                }
                AppButton {
                    Layout.fillWidth: true
                    text: "Post"
                    iconName: "send"
                    keepText: true
                    variant: "primary"
                    enabled: postText.text.trim().length > 0 ||
                             root.localAttachments.length > 0 ||
                             root.pendingAttachMedia.length > 0 ||
                             root.pendingAttachPosts.length > 0 ||
                             root.repostTarget !== null
                    onClicked: root.submitPost()
                }
            }

            /* Rich previews for the media/posts attached to this new post */
            Flow {
                id: pendingFlow
                visible: root.pendingAttachMedia.length + root.pendingAttachPosts.length +
                         root.localAttachments.length > 0
                Layout.fillWidth: true
                spacing: 8

                /* Freshly picked local media files */
                Repeater {
                    model: root.localAttachments
                    delegate: Rectangle {
                        id: localTile
                        width: Math.min(270, pendingFlow.width > 0 ? pendingFlow.width : 270)
                        height: 76
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: "#1E5E59"
                        readonly property var localPreview:
                            app.localMediaPreview(modelData.path, modelData.name)

                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: 8
                            spacing: 9

                            MediaThumb {
                                Layout.preferredWidth: 58
                                Layout.preferredHeight: 58
                                media: localTile.localPreview
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 2
                                Text {
                                    Layout.fillWidth: true
                                    text: modelData.name.length > 0
                                          ? modelData.name : "media"
                                    color: theme.text
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideMiddle
                                }
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: root.kindLabel(localTile.localPreview.kind || "file") +
                                          " · " + root.fmtSize(localTile.localPreview.size) +
                                          " · new"
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                    maximumLineCount: 1
                                }
                                Text {
                                    visible: (localTile.localPreview.kind || "") === "text" &&
                                             (localTile.localPreview.textPreview || "").length > 0
                                    Layout.fillWidth: true
                                    text: root.previewSnippet(
                                              localTile.localPreview.textPreview || "", 90)
                                    color: theme.textMuted
                                    font.family: "monospace"
                                    font.pixelSize: 9
                                    elide: Text.ElideRight
                                    maximumLineCount: 1
                                    textFormat: Text.PlainText
                                }
                            }
                            AppButton {
                                iconName: "close"
                                variant: "ghost"
                                small: true
                                accessibleName: "Remove attached media"
                                onClicked: root.removeLocalAttachment(index)
                            }
                        }
                    }
                }

                /* Existing shared media attached to the new post */
                Repeater {
                    model: root.pendingAttachMedia
                    delegate: Rectangle {
                        width: Math.min(270, pendingFlow.width > 0 ? pendingFlow.width : 270)
                        height: 76
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border

                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: 8
                            spacing: 9

                            MediaThumb {
                                Layout.preferredWidth: 58
                                Layout.preferredHeight: 58
                                media: modelData.media
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 2
                                Text {
                                    Layout.fillWidth: true
                                    text: modelData.name || "media"
                                    color: theme.text
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideMiddle
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: root.kindLabel(modelData.kind) +
                                          ((modelData.sizeText || "").length > 0
                                               ? " · " + modelData.sizeText : "") + " · attached"
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                }
                                Text {
                                    visible: modelData.kind === "text" &&
                                             (modelData.media &&
                                              (modelData.media.textPreview || "").length > 0)
                                    Layout.fillWidth: true
                                    text: root.previewSnippet(modelData.media.textPreview, 90)
                                    color: theme.textMuted
                                    font.family: "monospace"
                                    font.pixelSize: 9
                                    elide: Text.ElideRight
                                    maximumLineCount: 1
                                    textFormat: Text.PlainText
                                }
                            }
                            AppButton {
                                iconName: "close"
                                variant: "ghost"
                                small: true
                                accessibleName: "Remove attached media"
                                onClicked: root.removeAttachMedia(index)
                            }
                        }
                    }
                }

                /* Existing posts attached to the new post */
                Repeater {
                    model: root.pendingAttachPosts
                    delegate: Rectangle {
                        id: pendingPostCard
                        readonly property bool hasMedia: modelData.media &&
                                                         modelData.media.length > 0
                        readonly property var firstMedia: root.postMediaPreview(modelData)
                        width: Math.min(288, pendingFlow.width > 0 ? pendingFlow.width : 288)
                        height: 76
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border

                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: 8
                            spacing: 9

                            MediaThumb {
                                visible: pendingPostCard.hasMedia
                                Layout.preferredWidth: 58
                                Layout.preferredHeight: 58
                                media: pendingPostCard.firstMedia
                            }
                            Rectangle {
                                visible: !pendingPostCard.hasMedia
                                Layout.preferredWidth: 58
                                Layout.preferredHeight: 58
                                radius: 8
                                color: theme.bg
                                border.width: 1
                                border.color: theme.border
                                Avatar {
                                    anchors.centerIn: parent
                                    name: modelData.authorName || ""
                                    pk: modelData.authorPk || ""
                                    size: 36
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 2
                                Text {
                                    Layout.fillWidth: true
                                    text: (modelData.authorName || "Post") + " · Post"
                                    color: theme.text
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: root.previewSnippet(
                                        (modelData.text || "").length > 0
                                            ? modelData.text
                                            : ((modelData.title || "").length > 0
                                                   ? modelData.title : "(media post)"), 110)
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                    maximumLineCount: 2
                                    wrapMode: Text.Wrap
                                    textFormat: Text.PlainText
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: (pendingPostCard.hasMedia
                                           ? modelData.media.length +
                                             (modelData.media.length === 1 ? " media item" : " media items")
                                           : "Text post") + " · attached"
                                    color: theme.textMuted
                                    font.pixelSize: 9
                                    elide: Text.ElideRight
                                }
                            }
                            AppButton {
                                iconName: "close"
                                variant: "ghost"
                                small: true
                                accessibleName: "Remove attached post"
                                onClicked: root.removeAttachPost(index)
                            }
                        }
                    }
                }
            }

        }
    }

    Item {
        anchors.top: root.composerOpen ? composerCard.bottom : header.bottom
        anchors.topMargin: root.composerOpen ? (root.narrow ? 12 : 14)
                                            : (root.narrow ? 10 : 12)
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.narrow ? 14 : 28
        anchors.rightMargin: root.narrow ? 14 : 28
        anchors.bottomMargin: root.narrow ? 0 : 24
        clip: true

        ListView {
            id: feedList
            anchors.fill: parent
            visible: feed.count > 0
            clip: true
            spacing: 14
            model: feed
            Accessible.role: Accessible.List
            Accessible.name: "Feed posts"
            footer: Item {
                width: 1
                height: root.narrow ? 78 : 56
            }

            delegate: Rectangle {
                id: postCard
                readonly property string postId: model.postId
                readonly property string authorPk: model.authorPk
                readonly property var postMedia: model.media || []
                readonly property var postLinks: model.links || []
                readonly property var embeddedPosts: model.embedded || []
                readonly property bool hasMedia: postMedia.length > 0
                readonly property var firstMedia: hasMedia ? postMedia[0] : ({})
                readonly property var firstLink: (!hasMedia && postLinks.length > 0)
                                                  ? postLinks[0] : ({})
                readonly property var feedEmbedded: embeddedPosts.length > 0
                                                    ? [embeddedPosts[0]] : []
                readonly property var postStats: model.stats || ({})
                readonly property var liveInfo: postStats.live || ({})
                readonly property bool hasLive: !!(liveInfo && liveInfo.eventId)
                /* Main feed only surfaces comments from endorsed contacts
                   (plus your own); the full post/comment view shows all. */
                readonly property var postComments: {
                    var all = model.comments || [];
                    var shown = [];
                    for (var ci = 0; ci < all.length; ci++) {
                        var c = all[ci] || ({});
                        if (c.fromEndorsed === true || c.self === true)
                            shown.push(c);
                    }
                    return shown;
                }
                readonly property int attachmentCount: postMedia.length + postLinks.length
                readonly property bool hasMoreAttachments: attachmentCount > 1 ||
                                                           embeddedPosts.length > 1
                property bool expanded: false
                readonly property bool reacted: !!(postStats.myReaction && postStats.myReaction.length > 0)
                readonly property bool reshared: !!postStats.resharedByMe
                property bool showComments: false
                property string commentDraft: ""
                property string commentAltText: ""
                property string replyTargetId: ""
                property string replyTargetName: ""
                property var commentAttachments: []
                Connections {
                    target: root
                    function onInsertCommentDraft(postId, text) {
                        if (postId !== postCard.postId)
                            return;
                        postCard.showComments = true;
                        postCard.commentDraft = text;
                        Qt.callLater(function() { commentInput.forceActiveFocus(); });
                    }
                }
                function addCommentAttachment(path, name) {
                    if (!path || path.length === 0)
                        return;
                    if (postCard.commentAttachments.length >= 4) {
                        app.showToast("Comments can include up to 4 attachments");
                        return;
                    }
                    var list = postCard.commentAttachments.slice();
                    for (var i = 0; i < list.length; i++) {
                        if (list[i].path === path)
                            return;
                    }
                    list.push({
                        path: path,
                        name: (name && name.length > 0) ? name : root.fileNameFromPath(path)
                    });
                    postCard.commentAttachments = list;
                }
                function removeCommentAttachment(index) {
                    var list = postCard.commentAttachments.slice();
                    list.splice(index, 1);
                    postCard.commentAttachments = list;
                }
                function addSharedCommentMedia(media) {
                    if (!media)
                        return;
                    if (postCard.commentAttachments.length >= 4) {
                        app.showToast("Comments can include up to 4 attachments");
                        return;
                    }
                    var key = media.infohash ||
                              ((media.collection || "") + ":" + (media.path || ""));
                    if (!key)
                        return;
                    var list = postCard.commentAttachments.slice();
                    for (var i = 0; i < list.length; i++) {
                        if (list[i].infohash === key)
                            return;
                    }
                    list.push({
                        infohash: key,
                        name: media.name || "attachment",
                        preview: media
                    });
                    postCard.commentAttachments = list;
                }
                function startCommentAttachment() {
                    root.commentAttachTarget = postCard;
                    if (root.mobilePlatform)
                        root.commentMediaAttachDialog.open();
                    else
                        root.commentAttachDialog.open();
                }
                function startCommentSharedAttachment() {
                    root.commentAttachTarget = postCard;
                    root.commentSharedMediaDialog.open();
                }
                function submitComment() {
                    var hasText = commentDraft.trim().length > 0;
                    if (!hasText && postCard.commentAttachments.length === 0)
                        return;
                    var paths = [];
                    var names = [];
                    var mediaIhs = [];
                    for (var i = 0; i < postCard.commentAttachments.length; i++) {
                        var item = postCard.commentAttachments[i];
                        if (item.infohash)
                            mediaIhs.push(item.infohash);
                        else {
                            paths.push(item.path);
                            names.push(item.name);
                        }
                    }
                    if (paths.length > 0 || mediaIhs.length > 0) {
                        app.createCommentWithMedia(model.postId, replyTargetId,
                                                   commentDraft, paths, names,
                                                   mediaIhs,
                                                   commentAltText.trim());
                    } else {
                        app.createComment(model.postId, replyTargetId, commentDraft);
                    }
                    commentDraft = "";
                    commentAltText = "";
                    postCard.commentAttachments = [];
                    replyTargetId = "";
                    replyTargetName = "";
                }
                function startReply(c) {
                    replyTargetId = c.id || "";
                    replyTargetName = c.authorName || (c.authorPk || "").substring(0, 8);
                }
                function assessmentCount(value) {
                    var a = postStats.assessments || ({});
                    return Number(a[value] || 0);
                }
                function assessmentActive(value) {
                    var a = postStats.myAssessments || ({});
                    return !!a[value];
                }
                function assessmentValue() {
                    if (assessmentActive("trust")) return "trust";
                    if (assessmentActive("doubt")) return "doubt";
                    if (assessmentActive("spam")) return "spam";
                    return "neutral";
                }
                function setPostQuality(value) {
                    if (assessmentValue() === value)
                        return;
                    var values = ["trust", "doubt", "spam"];
                    for (var qi = 0; qi < values.length; qi++) {
                        if (values[qi] !== value && assessmentActive(values[qi]))
                            app.assessPost(postCard.postId, values[qi], true);
                    }
                    if (value !== "neutral")
                        app.assessPost(postCard.postId, value, false);
                }
                readonly property string reactionBreakdown: {
                    var r = postStats.reactions || {};
                    var keys = Object.keys(r);
                    var parts = [];
                    for (var i = 0; i < keys.length; i++)
                        parts.push(keys[i] + " " + r[keys[i]]);
                    return parts.join(" ");
                }
                readonly property string peerReviewBreakdown: {
                    var w = postStats.assessmentWeights || ({});
                    var keys = Object.keys(w);
                    var parts = [];
                    for (var i = 0; i < keys.length; i++)
                        parts.push(keys[i] + " " + w[keys[i]]);
                    return parts.join(" · ");
                }
                readonly property var retentionCollections: {
                    var r = postStats.retention || ({});
                    return r.collections || [];
                }
                readonly property string fullRetentionText: {
                    var lines = [];
                    if (retentionSummary.length > 0)
                        lines.push(retentionSummary);
                    for (var i = 0; i < retentionCollections.length; i++)
                        lines.push(collectionRetentionLine(retentionCollections[i]));
                    return lines.join("\n");
                }
                property bool showRetentionDetails: false
                function collectionRetentionLine(c) {
                    var until = Number(c.retain_until || 0) > 0
                              ? Qt.formatDateTime(new Date(Number(c.retain_until) * 1000),
                                                  "yyyy-MM-dd HH:mm")
                              : "forever";
                    return String(c.id || "").substring(0, 12) + "… " +
                           (c.keep ? "keep" : "evict") +
                           " · " + (c.complete ? "complete"
                                     : (c.blocks_known ? "partial" : "metadata only")) +
                           (c.pinned ? " · pinned" : "") +
                           (c.auto_fetch ? " · auto-fetch" : "") +
                           (c.protected_item ? " · protected" : "") +
                           (c.availability_hold ? " · availability hold" : "") +
                           (c.stop_seeding ? " · stop seeding" : "") +
                           " · priority " + Number(c.priority || 0) +
                           " · until " + until +
                           ((c.reasons || "").length > 0 ? " · " + c.reasons : "");
                }
                readonly property string retentionSummary: {
                    var r = postStats.retention || ({});
                    if (r.keep === undefined)
                        return "";
                    var until = Number(r.retain_until || 0) > 0
                              ? Qt.formatDateTime(new Date(Number(r.retain_until) * 1000),
                                                  "yyyy-MM-dd HH:mm")
                              : "forever";
                    return "Retention: " + (r.keep ? "keep" : "evict") +
                           (r.auto_fetch ? " · auto-fetch" : "") +
                           (r.protected_item ? " · protected" : "") +
                           (r.availability_hold ? " · availability hold" : "") +
                           (r.stop_seeding ? " · stop seeding" : "") +
                           " · priority " + Number(r.priority || 0) +
                           " · until " + until +
                           ((r.reasons || "").length > 0 ? " · " + r.reasons : "");
                }
                width: feedList.width
                height: postCol.implicitHeight + 32
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: postCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 12 : 16
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Item {
                            id: authorInfo
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            implicitWidth: authorInfoRow.implicitWidth
                            implicitHeight: authorInfoRow.implicitHeight
                            Accessible.role: Accessible.Button
                            Accessible.name: "View profile of " + model.authorName
                            Accessible.focusable: true

                            RowLayout {
                                id: authorInfoRow
                                anchors.fill: parent
                                spacing: 10
                                Avatar {
                                    name: model.authorName
                                    pk: model.authorPk
                                    size: 38
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    spacing: 1
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        Text {
                                            Layout.fillWidth: true
                                            text: model.authorName
                                            color: theme.text
                                            font.pixelSize: 14
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                        }
                                        Rectangle {
                                            visible: model.selfPost
                                            width: selfTxt.implicitWidth + 14
                                            height: 18
                                            radius: 9
                                            color: theme.accentSoft
                                            Text {
                                                id: selfTxt
                                                anchors.centerIn: parent
                                                text: "Your post"
                                                color: theme.accent
                                                font.pixelSize: 10
                                                font.weight: Font.DemiBold
                                            }
                                        }
                                        Rectangle {
                                            visible: model.repostOf.length > 0
                                            width: repostTxt.implicitWidth + 14
                                            height: 18
                                            radius: 9
                                            color: theme.surfaceAlt
                                            border.width: 1
                                            border.color: theme.border
                                            Text {
                                                id: repostTxt
                                                anchors.centerIn: parent
                                                text: "Shared post"
                                                color: theme.textMuted
                                                font.pixelSize: 10
                                                font.weight: Font.DemiBold
                                            }
                                        }
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: root.formatTimestamp(model.timestamp) +
                                              ((model.title && model.text) ? " · " + model.title : "") +
                                              (!model.selfPost && !model.authorInContacts
                                               ? " · not in contacts" : "")
                                        color: !model.selfPost && !model.authorInContacts
                                               ? theme.amber : theme.textMuted
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                        maximumLineCount: 1
                                    }
                                }
                            }

                            MouseArea {
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    if (model.selfPost) {
                                        root.navigate(4);
                                        return;
                                    }
                                    root.openPeerProfile(
                                        model.authorPk, model.authorName,
                                        model.authorInContacts, model.authorProfileKnown);
                                }
                            }
                        }

                        AppButton {
                            visible: !model.selfPost && !model.authorInContacts
                            text: "Add"
                            iconName: "plus"
                            variant: "secondary"
                            small: true
                            accessibleName: "Add " + model.authorName + " as contact"
                            onClicked: root.openAddContact(
                                model.authorPk, model.authorName,
                                model.authorProfileKnown)
                        }
                    }

                    LinkifiedText {
                        id: feedPostText
                        visible: feedPostText.displayText.length > 0 ||
                                 feedPostText.showSeeMore
                        Layout.fillWidth: true
                        plainText: model.text || ""
                        hideLinks: !postCard.hasMedia && postCard.postLinks.length > 0
                        clickable: true
                        activationDescription: "Open full post with comments"
                        showSeeMore: !postCard.expanded && postCard.hasMoreAttachments
                        seeMoreLabel: "see more..."
                        color: theme.text
                        font.pixelSize: 14
                        lineHeight: 1.25
                        maximumLineCount: postCard.expanded ? 0 : (root.narrow ? 5 : 6)
                        elide: postCard.expanded ? Text.ElideNone : Text.ElideRight
                        onActivated: root.openPost(postCard.postId)
                        onSeeMoreActivated: postCard.expanded = true
                    }

                    Rectangle {
                        visible: postCard.hasLive
                        Layout.fillWidth: true
                        implicitHeight: liveCardCol.implicitHeight + 20
                        radius: 11
                        color: postCard.liveInfo.isLive ? "#2A1530" : theme.surfaceAlt
                        border.width: 1
                        border.color: postCard.liveInfo.isLive ? "#E2557A" : theme.border
                        ColumnLayout {
                            id: liveCardCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 7
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Rectangle {
                                    width: liveBadgeTxt.implicitWidth + 14
                                    height: 20
                                    radius: 10
                                    color: postCard.liveInfo.isLive ? "#E2557A" : theme.accentSoft
                                    Text {
                                        id: liveBadgeTxt
                                        anchors.centerIn: parent
                                        text: postCard.liveInfo.isLive ? "● LIVE"
                                              : (root.liveStatusLabel(postCard.liveInfo).indexOf("Scheduled") === 0
                                                 ? "SCHEDULED" : "LIVE EVENT")
                                        color: postCard.liveInfo.isLive ? "#FFFFFF" : theme.accent
                                        font.pixelSize: 10
                                        font.weight: Font.Bold
                                    }
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: root.liveStatusLabel(postCard.liveInfo)
                                    color: theme.text
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: (postCard.liveInfo.media === "audio" ? "Audio" : "Video") +
                                      " · Audience: " +
                                      root.liveAudienceLabel(postCard.liveInfo.audience) +
                                      (Number(postCard.liveInfo.scheduledAt || 0) > 0 &&
                                       postCard.liveInfo.isScheduled
                                       ? " · Starts " + Qt.formatDateTime(
                                             new Date(Number(postCard.liveInfo.scheduledAt) * 1000),
                                             "yyyy-MM-dd HH:mm")
                                       : "") +
                                      (postCard.liveInfo.self &&
                                       app.liveBroadcastActive &&
                                       app.liveBroadcastEventId === postCard.postId
                                       ? " · Broadcasting locally" : "")
                                color: theme.textMuted
                                font.pixelSize: 11
                                wrapMode: Text.Wrap
                            }
                            Text {
                                visible: !postCard.liveInfo.allowed && !postCard.liveInfo.self
                                Layout.fillWidth: true
                                text: postCard.liveInfo.denied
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
                                    visible: postCard.liveInfo.self && postCard.liveInfo.isScheduled
                                    text: "Start now"
                                    iconName: "play"
                                    variant: "primary"
                                    small: true
                                    onClicked: app.beginScheduledLive(postCard.postId)
                                }
                                AppButton {
                                    visible: postCard.liveInfo.self &&
                                             (postCard.liveInfo.isScheduled || postCard.liveInfo.isLive)
                                    text: postCard.liveInfo.isLive ? "End live" : "Cancel"
                                    variant: "ghost"
                                    small: true
                                    onClicked: {
                                        if (postCard.liveInfo.isLive)
                                            app.endLiveBroadcast();
                                        else
                                            app.cancelLiveBroadcast(postCard.postId);
                                    }
                                }
                                AppButton {
                                    visible: postCard.liveInfo.isLive &&
                                             !postCard.liveInfo.self &&
                                             postCard.liveInfo.allowed
                                    text: "Join live"
                                    iconName: "play"
                                    variant: "primary"
                                    small: true
                                    onClicked: {
                                        app.joinLiveEvent(postCard.postId);
                                        root.openPost(postCard.postId);
                                    }
                                }
                                AppButton {
                                    visible: postCard.liveInfo.isEnded &&
                                             postCard.liveInfo.replay &&
                                             postCard.liveInfo.replay.collection &&
                                             postCard.liveInfo.replay.collection.length > 0
                                    text: "Open replay"
                                    iconName: "play"
                                    variant: "secondary"
                                    small: true
                                    onClicked: root.openPost(postCard.postId)
                                }
                                AppButton {
                                    visible: postCard.liveInfo.self &&
                                             postCard.liveInfo.replay &&
                                             postCard.liveInfo.replay.collection &&
                                             postCard.liveInfo.replay.collection.length > 0 &&
                                             !postCard.liveInfo.replayRemoved
                                    text: "Remove replay"
                                    variant: "ghost"
                                    small: true
                                    onClicked: app.removeLiveReplay(postCard.postId)
                                }
                                InfoTip {
                                    text: "Live announcement and state updates are signed feed entries. Live media is relayed as signed, hash-chained chunks; encryption is deferred until cross-device benchmarks. Background seeding is allowed on own/linked devices and servers within contact auto-sharing permissions and global limits; there is no per-event listener disable switch. Removing a replay signs a tombstone and purges local/linked-device/Node copies, but peers who already downloaded a copy cannot be forced to delete it."
                                }
                            }
                        }
                    }

                    /* Collapsed feed summary shows attached media first and
                       one compact link card otherwise. Expanding via
                       "see more..." reveals every media/link attachment. */
                    LinkPreviewCard {
                        visible: !postCard.expanded && !postCard.hasMedia &&
                                 postCard.postLinks.length > 0
                        Layout.fillWidth: true
                        compact: true
                        link: postCard.firstLink
                    }

                    Repeater {
                        model: postCard.expanded ? postCard.postLinks : []
                        delegate: LinkPreviewCard {
                            Layout.fillWidth: true
                            compact: true
                            link: modelData
                        }
                    }

                    MediaFilmStrip {
                        id: feedMediaPreview
                        visible: postCard.hasMedia && !postCard.expanded
                        Layout.fillWidth: true
                        items: postCard.postMedia
                        senderPk: postCard.authorPk
                        thumbSize: root.narrow ? 104 : 118
                        onItemActivated: function(index) {
                            root.openMediaGallery(postCard.postMedia, index,
                                                  postCard.authorPk);
                        }
                    }

                    Flow {
                        visible: postCard.hasMedia && postCard.expanded
                        Layout.fillWidth: true
                        spacing: 8
                        Repeater {
                            model: postCard.postMedia
                            delegate: MediaGalleryThumb {
                                size: root.narrow ? 92 : 106
                                media: modelData
                                onActivated: root.openMediaGallery(
                                                 postCard.postMedia, index,
                                                 postCard.authorPk)
                            }
                        }
                    }

                    /* Embedded / attached posts: one compact summary when
                       collapsed; all shared posts when expanded. */
                    Repeater {
                        model: postCard.expanded ? postCard.embeddedPosts
                                                 : postCard.feedEmbedded
                        delegate: Rectangle {
                            id: embeddedCard
                            readonly property string embAuthorPk: modelData.authorPk || ""
                            readonly property var embeddedMedia: modelData.media || []
                            readonly property var embeddedLinks: modelData.links || []
                            Layout.fillWidth: true
                            implicitHeight: embCol.implicitHeight + 24
                            radius: 12
                            color: theme.surfaceAlt
                            border.width: 1
                            border.color: theme.border

                            ColumnLayout {
                                id: embCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 12
                                spacing: 8

                                Text {
                                    text: "Shared post"
                                    color: theme.accent
                                    font.pixelSize: 10
                                    font.weight: Font.DemiBold
                                }
                                RowLayout {
                                    spacing: 8
                                    Avatar {
                                        name: modelData.authorName || ""
                                        pk: modelData.authorPk || ""
                                        size: 26
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: 0
                                        Text {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            text: modelData.authorName || (modelData.authorPk || "").substring(0, 8)
                                            color: theme.text
                                            font.pixelSize: 12
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            text: root.formatTimestamp(modelData.timestamp || 0)
                                            color: theme.textMuted
                                            font.pixelSize: 10
                                            elide: Text.ElideRight
                                        }
                                    }
                                }
                                LinkifiedText {
                                    id: embeddedPostText
                                    visible: embeddedPostText.displayText.length > 0
                                    Layout.fillWidth: true
                                    plainText: modelData.text || ""
                                    hideLinks: embeddedCard.embeddedMedia.length === 0 &&
                                               embeddedCard.embeddedLinks.length > 0
                                    color: theme.text
                                    font.pixelSize: 13
                                    maximumLineCount: postCard.expanded ? 0 : 3
                                    elide: postCard.expanded ? Text.ElideNone
                                                             : Text.ElideRight
                                }
                                LinkPreviewCard {
                                    visible: embeddedCard.embeddedMedia.length === 0 &&
                                             embeddedCard.embeddedLinks.length > 0
                                    Layout.fillWidth: true
                                    compact: true
                                    link: embeddedCard.embeddedLinks.length > 0
                                          ? embeddedCard.embeddedLinks[0] : ({})
                                }
                                MediaFilmStrip {
                                    visible: embeddedCard.embeddedMedia.length > 0
                                    Layout.fillWidth: true
                                    items: embeddedCard.embeddedMedia
                                    senderPk: embeddedCard.embAuthorPk
                                    thumbSize: 84
                                    onItemActivated: function(index) {
                                        root.openMediaGallery(
                                            embeddedCard.embeddedMedia, index,
                                            embeddedCard.embAuthorPk);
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

                        AppButton {
                            text: postCard.reacted ? "Reacted" : "React"
                            iconName: "heart"
                            variant: postCard.reacted ? "primary" : "secondary"
                            small: true
                            accessibleName: postCard.reacted
                                            ? "Remove reaction" : "React to post"
                            onClicked: app.reactToPost(model.postId, model.infohash,
                                                       model.authorPk, "❤️", postCard.reacted)
                        }
                        Item {
                            id: postShareControl
                            width: postShareButton.implicitWidth
                            height: postShareButton.implicitHeight
                            AppButton {
                                id: postShareButton
                                anchors.fill: parent
                                objectName: "postShareButton"
                                text: "Share"
                                iconName: "share"
                                small: true
                                accessibleName: "Share post"
                                accessibleDescription: "Open share options: Repost or Share to another app"
                                onClicked: postShareMenu.opened ? postShareMenu.close()
                                                              : postShareMenu.popup()
                            }
                            Menu {
                                id: postShareMenu
                                objectName: "postShareMenu"
                                y: postShareButton.height + 2
                                x: 0
                                width: 200
                                MenuItem {
                                    objectName: "postShareRepostItem"
                                    text: "Repost"
                                    Accessible.name: "Repost post on Peeria"
                                    onTriggered: root.startRepost(model.postId, model.infohash,
                                                                  model.authorPk, model.authorName,
                                                                  model.text, model.title)
                                }
                                MenuItem {
                                    objectName: "postShareToItem"
                                    text: "Share to…"
                                    Accessible.name: "Share post to another app"
                                    onTriggered: {
                                        if (postCard.postStats.externalShareable !== true) {
                                            app.showToast("Restricted-audience posts cannot be shared outside Peeria.");
                                        } else {
                                            postShareDialog.openFor(model.postId);
                                        }
                                    }
                                }
                            }
                        }
                        AppButton {
                            text: "Comments (" + postCard.postComments.length + ")"
                            iconName: "messages"
                            small: true
                            accessibleName: (postCard.showComments ? "Hide" : "Show") +
                                            " comments (" + postCard.postComments.length + ")"
                            onClicked: postCard.showComments = !postCard.showComments
                        }
                        AppButton {
                            visible: app.aiReady
                            text: "Summarize"
                            variant: "ghost"
                            small: true
                            accessibleName: "Summarize this post with AI assistance"
                            onClicked: root.openAiDraft("summarize_post", postCard.postId, "")
                        }
                        AppButton {
                            visible: app.aiReady
                            text: "Review"
                            variant: "ghost"
                            small: true
                            accessibleName: "Review this post with AI assistance"
                            onClicked: root.openAiDraft("review_post", postCard.postId, "")
                        }
                        AppButton {
                            visible: app.aiReady
                            text: "Ask"
                            variant: "ghost"
                            small: true
                            accessibleName: "Ask AI about this post"
                            onClicked: root.openAiDraft("ask_post", postCard.postId, "")
                        }
                        Item {
                            id: postQualityControl
                            width: postQualityButton.implicitWidth
                            height: postQualityButton.implicitHeight
                            AppButton {
                                id: postQualityButton
                                anchors.fill: parent
                                objectName: "postQualityButton"
                                readonly property string activeValue: postCard.assessmentValue()
                                readonly property string activeLabel: activeValue === "trust" ? "Trust"
                                        : (activeValue === "doubt" ? "Doubt"
                                        : (activeValue === "spam" ? "Spam" : "Neutral"))
                                text: "Post quality: " + activeLabel
                                variant: activeValue === "neutral" ? "ghost" : "primary"
                                small: true
                                accessibleName: "Post quality: " + activeLabel +
                                                ". Open assessment options"
                                onClicked: postQualityMenu.opened ? postQualityMenu.close()
                                                                 : postQualityMenu.popup()
                            }
                            Menu {
                                id: postQualityMenu
                                objectName: "postQualityMenu"
                                y: postQualityButton.height + 2
                                x: 0
                                width: Math.min(360, root.width - 32)
                                MenuItem {
                                    enabled: false
                                    implicitHeight: qualityExplanation.implicitHeight + 18
                                    contentItem: Text {
                                        id: qualityExplanation
                                        width: postQualityMenu.width - 24
                                        text: "Post quality: signed Trust/Doubt/Spam assessments from you and your contacts. " +
                                              (postCard.peerReviewBreakdown.length > 0
                                               ? "Weighted peer review: " + postCard.peerReviewBreakdown
                                               : "No weighted peer review yet.")
                                        color: theme.textMuted
                                        font.pixelSize: 11
                                        wrapMode: Text.Wrap
                                    }
                                }
                                MenuSeparator {}
                                MenuItem {
                                    objectName: "postQualityNeutral"
                                    text: "Neutral"
                                    checkable: true
                                    checked: postQualityButton.activeValue === "neutral"
                                    onTriggered: postCard.setPostQuality("neutral")
                                }
                                MenuItem {
                                    objectName: "postQualityTrust"
                                    text: "Trust" + (postCard.assessmentCount("trust") > 0
                                                     ? " " + postCard.assessmentCount("trust") : "")
                                    checkable: true
                                    checked: postQualityButton.activeValue === "trust"
                                    onTriggered: postCard.setPostQuality("trust")
                                }
                                MenuItem {
                                    objectName: "postQualityDoubt"
                                    text: "Doubt" + (postCard.assessmentCount("doubt") > 0
                                                     ? " " + postCard.assessmentCount("doubt") : "")
                                    checkable: true
                                    checked: postQualityButton.activeValue === "doubt"
                                    onTriggered: postCard.setPostQuality("doubt")
                                }
                                MenuItem {
                                    objectName: "postQualitySpam"
                                    text: "Spam" + (postCard.assessmentCount("spam") > 0
                                                    ? " " + postCard.assessmentCount("spam") : "")
                                    checkable: true
                                    checked: postQualityButton.activeValue === "spam"
                                    onTriggered: postCard.setPostQuality("spam")
                                }
                            }
                        }
                        AppButton {
                            visible: postCard.retentionSummary.length > 0
                            iconName: "retention"
                            text: "Retention"
                            variant: postCard.showRetentionDetails ? "primary" : "ghost"
                            small: true
                            accessibleName: "Show full retention information"
                            onClicked: postCard.showRetentionDetails =
                                       !postCard.showRetentionDetails
                        }
                    }

                    Rectangle {
                        visible: postCard.showRetentionDetails &&
                                 postCard.fullRetentionText.length > 0
                        Layout.fillWidth: true
                        implicitHeight: retText.implicitHeight + 20
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border
                        Text {
                            id: retText
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            text: postCard.fullRetentionText
                            color: theme.text
                            font.pixelSize: 11
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                            Accessible.role: Accessible.StaticText
                            Accessible.name: "Full retention details: " + postCard.fullRetentionText
                        }
                    }

                    Rectangle {
                        visible: postCard.showComments
                        Layout.fillWidth: true
                        implicitHeight: commentsCol.implicitHeight + 24
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border

                        ColumnLayout {
                            id: commentsCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 12
                            spacing: 8

                            Text {
                                visible: postCard.postComments.length === 0
                                text: "No comments from endorsed contacts yet."
                                color: theme.textMuted
                                font.pixelSize: 11
                            }

                            Flow {
                                visible: app.aiReady
                                Layout.fillWidth: true
                                spacing: 6
                                AppButton {
                                    visible: postCard.postComments.length > 0
                                    text: "Summarize discussion"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Summarize this comment discussion with AI assistance"
                                    onClicked: root.openAiDraft("summarize_discussion", postCard.postId, "")
                                }
                                AppButton {
                                    visible: postCard.postComments.length > 0
                                    text: "Review comments"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Review these comments with AI assistance"
                                    onClicked: root.openAiDraft("review_comments", postCard.postId, "")
                                }
                                AppButton {
                                    text: "Draft reply"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Draft an AI reply for this post"
                                    onClicked: root.openAiDraft("draft_reply", postCard.postId, "")
                                }
                                AppButton {
                                    text: "AI conversation"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Open ongoing AI conversation about this comment thread"
                                    onClicked: root.openAiThread(postCard.postId)
                                }
                            }

                            Repeater {
                                model: postCard.postComments
                                delegate: Rectangle {
                                    readonly property bool isReply: (modelData.parentId || "").length > 0
                                    Layout.fillWidth: true
                                    Layout.leftMargin: isReply ? 18 : 0
                                    implicitHeight: commentRow.implicitHeight + 14
                                    radius: 8
                                    color: isReply ? theme.surface : "transparent"
                                    border.width: isReply ? 1 : 0
                                    border.color: theme.border
                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: root.openCommentThread(postCard.postId,
                                                                          modelData.id || "")
                                    }

                                    ColumnLayout {
                                        id: commentRow
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.top: parent.top
                                        anchors.margins: isReply ? 8 : 0
                                        spacing: 4

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 6
                                            Avatar {
                                                name: modelData.authorName || ""
                                                pk: modelData.authorPk || ""
                                                size: 20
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
                                                        text: modelData.authorName || (modelData.authorPk || "").substring(0, 8)
                                                        color: (modelData.fromEndorsed || modelData.fromContact)
                                                               ? theme.accent : theme.text
                                                        font.pixelSize: 11
                                                        font.weight: Font.DemiBold
                                                        elide: Text.ElideRight
                                                        maximumLineCount: 1
                                                    }
                                                    AppButton {
                                                        text: "Reply"
                                                        variant: "ghost"
                                                        small: true
                                                        accessibleName: "Reply to comment"
                                                        onClicked: postCard.startReply(modelData)
                                                    }
                                                    AppButton {
                                                        visible: modelData.self === true
                                                        text: "Delete"
                                                        variant: "ghost"
                                                        small: true
                                                        accessibleName: "Retract comment"
                                                        onClicked: app.retractComment(postCard.postId,
                                                                                      modelData.id || "")
                                                    }
                                                }
                                                Text {
                                                    Layout.fillWidth: true
                                                    Layout.minimumWidth: 0
                                                    text: root.formatTimestamp(modelData.timestamp || 0) +
                                                          (modelData.fromEndorsed
                                                           ? " · endorsed contact"
                                                           : (modelData.fromContact ? " · contact" : "")) +
                                                          (modelData.self ? " · you" : "") +
                                                          (isReply ? " · reply" : "")
                                                    color: theme.textMuted
                                                    font.pixelSize: 10
                                                    elide: Text.ElideRight
                                                    maximumLineCount: 1
                                                }
                                            }
                                        }
                                        LinkifiedText {
                                            visible: (modelData.text || "").length > 0
                                            Layout.fillWidth: true
                                            plainText: modelData.text || ""
                                            color: theme.text
                                            font.pixelSize: 12
                                            clickable: true
                                            activationDescription: "Open comment and its responses"
                                            onActivated: root.openCommentThread(postCard.postId,
                                                                                 modelData.id || "")
                                        }
                                        CommentMediaGrid {
                                            visible: (modelData.media || []).length > 0
                                            Layout.fillWidth: true
                                            postId: postCard.postId
                                            commentId: modelData.id || ""
                                            commentAuthorPk: modelData.authorPk || ""
                                            items: modelData.media || []
                                        }
                                    }
                                }
                            }

                            Text {
                                visible: postCard.replyTargetId.length > 0
                                Layout.fillWidth: true
                                text: "Replying to " + postCard.replyTargetName
                                color: theme.accent
                                font.pixelSize: 10
                            }
                            CommentAttachmentChips {
                                visible: postCard.commentAttachments.length > 0
                                Layout.fillWidth: true
                                attachments: postCard.commentAttachments
                                onRemoveRequested: function(index) {
                                    postCard.removeCommentAttachment(index);
                                }
                            }
                            Text {
                                visible: postCard.commentAttachments.length > 0
                                Layout.fillWidth: true
                                text: "Attachments stay on your devices and are shared as commenter-owned Peeria media (not encrypted)."
                                color: theme.textMuted
                                font.pixelSize: 9
                                wrapMode: Text.Wrap
                            }
                            AppTextField {
                                visible: postCard.commentAttachments.length > 0
                                Layout.fillWidth: true
                                placeholderText: "Alt text / caption for first attachment (optional)"
                                accessibleName: "Comment attachment alt text"
                                text: postCard.commentAltText
                                onTextChanged: {
                                    if (postCard.commentAltText !== text)
                                        postCard.commentAltText = text;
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
                                    onClicked: postCard.startCommentAttachment()
                                }
                                AppButton {
                                    text: "Shared"
                                    variant: "ghost"
                                    small: true
                                    keepText: true
                                    accessibleName: "Attach existing shared media to comment"
                                    onClicked: postCard.startCommentSharedAttachment()
                                }
                                AppTextField {
                                    id: commentInput
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    placeholderText: postCard.replyTargetId.length > 0
                                                     ? "Write a reply…" : "Write a comment…"
                                    text: postCard.commentDraft
                                    accessibleName: "Comment text"
                                    onTextChanged: {
                                        if (postCard.commentDraft !== text)
                                            postCard.commentDraft = text;
                                    }
                                    onAccepted: postCard.submitComment()
                                }
                                AppButton {
                                    text: "Post"
                                    variant: "primary"
                                    small: true
                                    enabled: postCard.commentDraft.trim().length > 0 ||
                                             postCard.commentAttachments.length > 0
                                    accessibleName: "Post comment"
                                    onClicked: postCard.submitComment()
                                }
                                AppButton {
                                    visible: postCard.replyTargetId.length > 0
                                    text: "Cancel"
                                    variant: "ghost"
                                    small: true
                                    onClicked: {
                                        postCard.replyTargetId = "";
                                        postCard.replyTargetName = "";
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            visible: feed.count === 0 && contacts.count === 0 &&
                     !root.onboardingDismissed && parent.height >= 260
            anchors.centerIn: parent
            width: Math.min(parent.width, 560)
            radius: 16
            color: theme.surface
            border.width: 1
            border.color: theme.border
            implicitHeight: onboardCol.implicitHeight + 40

            ColumnLayout {
                id: onboardCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 20
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Text {
                        Layout.fillWidth: true
                        text: "Welcome to Peeria"
                        color: theme.text
                        font.pixelSize: 19
                        font.weight: Font.Bold
                    }
                    InfoTip {
                        text: "Your people. Your media. Your network — nobody else's. Three quick steps to get started:"
                    }
                    AppButton {
                        text: "Dismiss"
                        variant: "ghost"
                        small: true
                        onClicked: root.onboardingDismissed = true
                    }
                }
                Repeater {
                    model: [
                        { title: "Set your profile name and publish it", done: app.profilePublished, page: 4, action: "Open Profile" },
                        { title: "Add a contact by their public key", done: contacts.count > 0, page: 2, action: "Open People" },
                        { title: "Share a first post above", done: feed.count > 0, page: 0, action: "Compose" }
                    ]
                    delegate: Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 48
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: modelData.done ? "#1E5E59" : theme.border

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 12
                            anchors.rightMargin: 10
                            spacing: 10
                            Rectangle {
                                width: 22
                                height: 22
                                radius: 11
                                color: modelData.done ? theme.accent : theme.surface
                                border.width: 1
                                border.color: modelData.done ? theme.accent : theme.border
                                Icon {
                                    anchors.centerIn: parent
                                    visible: modelData.done
                                    name: "check"
                                    size: 13
                                    color: theme.onAccent
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: modelData.title
                                color: modelData.done ? theme.textMuted : theme.text
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            AppButton {
                                visible: !modelData.done
                                text: modelData.action
                                small: true
                                onClicked: {
                                    if (modelData.action === "Compose") {
                                        root.composerOpen = true;
                                        Qt.callLater(function() { postText.forceActiveFocus(); });
                                    } else {
                                        root.navigate(modelData.page);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        EmptyState {
            visible: feed.count === 0 && !(contacts.count === 0 && !root.onboardingDismissed) &&
                     parent.height >= 180
            anchors.centerIn: parent
            width: parent.width
            iconName: "feed"
            title: "Your feed is quiet"
            subtitle: "Tap + to create a post with text, images, video or audio. Media your contacts share will appear here as posts with previews."
        }
    }

    Rectangle {
        id: composeFab
        visible: !root.composerOpen
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.rightMargin: root.narrow ? 18 : 28
        anchors.bottomMargin: root.narrow ? 16 : 22
        width: 54
        height: 54
        radius: 27
        color: fabMouse.containsMouse ? theme.accentHover : theme.accent
        border.width: 1
        border.color: "#0A5A52"
        z: 60

        Accessible.role: Accessible.Button
        Accessible.name: "Create post"
        Accessible.description: "Open the post composer"

        Icon {
            anchors.centerIn: parent
            name: "plus"
            size: 26
            color: theme.onAccent
        }
        MouseArea {
            id: fabMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                root.composerOpen = true;
                Qt.callLater(function() { postText.forceActiveFocus(); });
            }
        }
    }

    MediaAttachDialog {
        id: mediaAttachDialog
        onChooseFile: app.pickMediaFile("post")
        onTakePhoto: app.captureMediaPhoto("post")
    }

    FileDialog {
        id: attachDialog
        title: "Attach media to post"
        onAccepted: {
            var path = root.urlToPath(selectedFile);
            root.addLocalAttachment(path, root.fileNameFromPath(path));
        }
    }

    MediaAttachDialog {
        id: commentMediaAttachDialog
        objectName: "commentMediaAttachDialog"
        onChooseFile: app.pickMediaFile("comment")
        onTakePhoto: app.captureMediaPhoto("comment")
    }

    FileDialog {
        id: commentAttachDialog
        objectName: "commentAttachDialog"
        title: "Attach media to comment"
        onAccepted: {
            var path = root.urlToPath(selectedFile);
            if (root.commentAttachTarget)
                root.commentAttachTarget.addCommentAttachment(
                    path, root.fileNameFromPath(path));
            root.commentAttachTarget = null;
        }
        onRejected: root.commentAttachTarget = null
    }

    CommentSharedMediaDialog {
        id: commentSharedMediaDialog
        objectName: "feedCommentSharedMediaDialog"
        items: app.sharedMedia
        onMediaPicked: function(media) {
            if (root.commentAttachTarget)
                root.commentAttachTarget.addSharedCommentMedia(media);
            root.commentAttachTarget = null;
        }
        onClosed: {
            if (!visible)
                root.commentAttachTarget = null;
        }
    }

    ImageViewer {
        id: imageViewer
    }

    MediaGalleryViewer {
        id: feedMediaViewer
    }

    Dialog {
        id: peerProfileDialog
        objectName: "peerProfileDialog"
        width: Math.min(460, Overlay.overlay ? Overlay.overlay.width - 28 : 460)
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
                spacing: 12
                Avatar {
                    name: root.peerProfileName
                    pk: root.peerProfilePk
                    size: 56
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: 5
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.peerProfileName.length > 0
                              ? root.peerProfileName
                              : root.peerProfilePk.substring(0, 8)
                        color: theme.text
                        font.pixelSize: 18
                        font.weight: Font.Bold
                        elide: Text.ElideRight
                        maximumLineCount: 1
                    }
                    RowLayout {
                        spacing: 6
                        Rectangle {
                            width: contactStatusTxt.implicitWidth + 14
                            height: 18
                            radius: 9
                            color: root.peerProfileIsContact ? theme.accentSoft
                                                             : theme.surfaceAlt
                            border.width: root.peerProfileIsContact ? 0 : 1
                            border.color: theme.amber
                            Text {
                                id: contactStatusTxt
                                anchors.centerIn: parent
                                text: root.peerProfileIsContact
                                      ? "In your contacts" : "Not in contacts"
                                color: root.peerProfileIsContact ? theme.accent
                                                                 : theme.amber
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                            }
                        }
                        Rectangle {
                            visible: root.peerProfileKnown
                            width: profileStatusTxt.implicitWidth + 14
                            height: 18
                            radius: 9
                            color: theme.accentSoft
                            Text {
                                id: profileStatusTxt
                                anchors.centerIn: parent
                                text: "Signed profile"
                                color: theme.accent
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                }
                InfoTip {
                    text: "Post authors can be added to your contacts from here. Adding a contact is a local decision and is not required for them to see your public posts; messages from people outside your contacts appear as message requests in Messages."
                }
            }

            Text {
                text: "Public key"
                color: theme.textMuted
                font.pixelSize: 12
            }
            Rectangle {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                implicitHeight: peerPkEdit.implicitHeight + 18
                radius: 9
                color: theme.bg
                border.width: 1
                border.color: theme.border
                TextEdit {
                    id: peerPkEdit
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 9
                    readOnly: true
                    selectByMouse: true
                    text: root.peerProfilePk
                    color: theme.text
                    font.family: "monospace"
                    font.pixelSize: 12
                    wrapMode: TextEdit.WrapAnywhere
                    activeFocusOnPress: false
                    Accessible.role: Accessible.StaticText
                    Accessible.name: "Public key " + root.peerProfilePk
                }
            }
            Text {
                visible: !root.peerProfileKnown
                Layout.fillWidth: true
                text: "No signed profile entry has been received from this person yet."
                color: theme.textMuted
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }

            Flow {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    text: "Copy key"
                    iconName: "copy"
                    small: true
                    accessibleName: "Copy public key"
                    onClicked: app.copyText(root.peerProfilePk)
                }
                AppButton {
                    visible: !root.peerProfileIsContact
                    text: "Add person"
                    iconName: "plus"
                    variant: "primary"
                    small: true
                    keepText: true
                    accessibleName: "Add " + root.peerProfileName + " to contacts"
                    onClicked: {
                        var prefill = root.peerProfileKnown ? root.peerProfileName : "";
                        peerProfileDialog.close();
                        contactDialog.openForAdd(root.peerProfilePk, prefill);
                    }
                }
                AppButton {
                    visible: root.peerProfileIsContact
                    text: "Message"
                    iconName: "messages"
                    variant: "primary"
                    small: true
                    accessibleName: "Message " + root.peerProfileName
                    onClicked: {
                        app.selectConversation(root.peerProfilePk);
                        root.navigate(1);
                        peerProfileDialog.close();
                    }
                }
                AppButton {
                    text: "Close"
                    variant: "ghost"
                    small: true
                    onClicked: peerProfileDialog.close()
                }
            }
        }
    }

    ContactDialog {
        id: contactDialog
        objectName: "feedContactDialog"
    }

    PostDetailDialog {
        id: postDetailDialog
        onNavigateRequested: function(page) { root.navigate(page); }
        onRepostRequested: function(postId, authorPk, authorName, text, title) {
            postDetailDialog.close();
            root.startRepost(postId, "", authorPk, authorName, text, title);
        }
    }

    CommentThreadDialog {
        id: commentThreadDialog
        objectName: "feedCommentThreadDialog"
    }

    PostShareDialog {
        id: postShareDialog
    }

    AiDraftDialog {
        id: aiDraftDialog
        objectName: "feedAiDraftDialog"
        onUseAsCommentDraft: function(text) {
            root.insertCommentDraft(root.aiCommentTargetPostId, text);
            aiDraftDialog.close();
            app.showToast("AI reply inserted as comment draft — review and press Post");
        }
    }

    AiThreadDialog {
        id: aiThreadDialog
        objectName: "feedAiThreadDialog"
        onUseAsCommentDraft: function(text) {
            root.insertCommentDraft(root.aiThreadTargetPostId, text);
            aiThreadDialog.close();
            app.showToast("AI reply inserted as comment draft — review and press Post");
        }
    }

    /* Delayed tooltip for gallery tiles */
    Timer {
        id: galleryTooltipTimer
        interval: 550
        repeat: false
        onTriggered: {
            if (root.galleryHoverItem !== null)
                root.galleryTooltipVisible = true;
        }
    }

    Rectangle {
        id: galleryTooltip
        visible: root.galleryTooltipVisible && root.galleryHoverItem !== null
        z: 500
        width: Math.min(300, root.width - 16)
        height: tooltipCol.implicitHeight + 20
        radius: 10
        color: theme.surfaceAlt
        border.width: 1
        border.color: theme.accent
        x: Math.max(8, Math.min(root.width - width - 8, root.galleryHoverX - width / 2))
        y: {
            var below = root.galleryHoverBottom + 8;
            if (below + height <= root.height - 8)
                return below;
            return Math.max(8, root.galleryHoverTop - height - 8);
        }

        ColumnLayout {
            id: tooltipCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 3

            Text {
                Layout.fillWidth: true
                text: root.galleryItem.name || "media"
                color: theme.text
                font.pixelSize: 12
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideMiddle
            }
            Text {
                Layout.fillWidth: true
                text: root.kindLabel(root.galleryItem.kind) + " · " +
                      (root.galleryItem.sizeText || root.fmtSize(root.galleryItem.size)) +
                      " · Shared media"
                color: theme.textMuted
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }
            Text {
                visible: root.galleryItem.kind === "text" &&
                         (root.galleryItem.textPreview || "").length > 0
                Layout.fillWidth: true
                text: root.previewSnippet(root.galleryItem.textPreview, 220)
                color: theme.textMuted
                font.family: "monospace"
                font.pixelSize: 10
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
                textFormat: Text.PlainText
            }
        }
    }

    Connections {
        target: app
        function onPostShared() {
            postText.text = "";
            root.localAttachments = [];
            root.pendingAttachMedia = [];
            root.pendingAttachPosts = [];
            root.repostTarget = null;
            root.attachPanelOpen = false;
            root.composerOpen = false;
        }
        function onMediaFilePicked(purpose, path, name) {
            if (purpose === "post") {
                root.addLocalAttachment(path, name);
            } else if (purpose === "comment" && root.commentAttachTarget &&
                       !postDetailDialog.opened && !commentThreadDialog.opened) {
                root.commentAttachTarget.addCommentAttachment(path, name);
                root.commentAttachTarget = null;
            }
        }
        function onMediaPickFailed(purpose, error) {
            if (purpose === "post")
                app.showToast(error);
            else if (purpose === "comment" &&
                     !postDetailDialog.opened && !commentThreadDialog.opened) {
                app.showToast(error);
                root.commentAttachTarget = null;
            }
        }
    }
}
