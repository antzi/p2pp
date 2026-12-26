import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    objectName: "channelsPage"
    signal activate(int page, string pk)
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: width < 760 || root.mobilePlatform
    property string selectedTag: ""
    readonly property var cacheLimitValues: [50, 100, 200, 500]
    property var channelPostList: []
    property var channelSourceList: []
    property var channelManifestList: []
    property var channelActionList: []
    property var activeChannelActionList: []
    property string channelModerationOwner: ""
    property bool mainFeedIncluded: false
    property bool channelMuted: false
    property bool channelTagBlocked: false
    property bool channelPushEnabled: false
    property int selectedCacheLimit: 100

    function refreshChannelState() {
        var manifests = channelManifestList || [];
        var self = app.identityPkHex;
        var owner = "";
        for (var i = 0; i < manifests.length; i++) {
            if (manifests[i].owner === self) {
                owner = self;
                break;
            }
        }
        if (owner.length === 0) {
            for (var j = 0; j < manifests.length; j++) {
                var mods = manifests[j].moderators || [];
                if (mods.indexOf(self) >= 0) {
                    owner = String(manifests[j].owner || "");
                    break;
                }
            }
        }
        channelModerationOwner = owner;
        var latestPost = {};
        var latestAuthor = {};
        var active = [];
        var actions = channelActionList || [];
        for (var k = 0; k < actions.length; k++) {
            var a = actions[k];
            var act = String(a.action || "");
            var postId = String(a.postId || "");
            var target = String(a.targetAuthor || "");
            if (postId.length > 0 &&
                (act === "hide_post" || act === "unhide_post") &&
                latestPost[postId] === undefined) {
                latestPost[postId] = act;
                if (act === "hide_post") {
                    active.push({
                        kind: "post", key: postId, owner: a.owner,
                        action: "unhide_post",
                        label: "Hidden post #" + postId.substring(0, 8) + "…",
                        button: "Restore"
                    });
                }
            } else if (target.length > 0 &&
                       (act === "ban_author" || act === "unban_author") &&
                       latestAuthor[target] === undefined) {
                latestAuthor[target] = act;
                if (act === "ban_author") {
                    active.push({
                        kind: "author", key: target, owner: a.owner,
                        action: "unban_author",
                        label: "Banned author " + target.substring(0, 10) + "…",
                        button: "Unban"
                    });
                }
            }
        }
        activeChannelActionList = active;
    }

    function reloadPosts() {
        if (selectedTag.length === 0) {
            channelPostList = [];
            channelSourceList = [];
            channelManifestList = [];
            channelActionList = [];
            activeChannelActionList = [];
            channelModerationOwner = "";
            channelTagBlocked = false;
            channelPushEnabled = false;
            mainFeedIncluded = false;
            channelMuted = false;
            selectedCacheLimit = app.channelCacheLimit;
            return;
        }
        channelPostList = app.channelPosts(selectedTag, 80);
        channelSourceList = app.channelSourceDetails(selectedTag);
        channelManifestList = app.channelManifests(selectedTag);
        channelActionList = app.channelActions(selectedTag);
        channelTagBlocked = app.isChannelBlocked("tag", selectedTag);
        refreshChannelState();
        var subs = app.channelSubscriptions;
        mainFeedIncluded = false;
        channelMuted = false;
        channelPushEnabled = false;
        selectedCacheLimit = app.channelCacheLimit;
        for (var i = 0; i < subs.length; i++) {
            if (subs[i].tag === selectedTag) {
                mainFeedIncluded = subs[i].includeInMainFeed === true;
                channelMuted = subs[i].muted === true;
                channelPushEnabled = subs[i].push === true;
                selectedCacheLimit = Number(subs[i].cacheLimit || app.channelCacheLimit);
            }
        }
        if (root.visible)
            app.markChannelSeen(selectedTag);
    }

    function selectTag(tag) {
        selectedTag = tag;
        reloadPosts();
    }

    function ensureSelection() {
        var subs = app.channelSubscriptions;
        if (selectedTag.length > 0) {
            for (var i = 0; i < subs.length; i++)
                if (subs[i].tag === selectedTag)
                    return;
        }
        if (subs.length > 0)
            selectTag(subs[0].tag);
        else {
            selectedTag = "";
            reloadPosts();
        }
    }

    function subscribeFromField() {
        var raw = tagField.text.trim();
        if (raw.length === 0)
            return;
        var tag = raw.replace(/^#/, "");
        app.subscribeChannel(tag);
        tagField.text = "";
        Qt.callLater(function() {
            var subs = app.channelSubscriptions;
            for (var i = 0; i < subs.length; i++) {
                if (subs[i].tag.toLowerCase() === tag.toLowerCase() ||
                    subs[i].tag === tag) {
                    selectTag(subs[i].tag);
                    return;
                }
            }
        });
    }

    Component.onCompleted: ensureSelection()
    onSelectedTagChanged: reloadPosts()

    Connections {
        target: app
        function onChannelSubscriptionsChanged() {
            root.ensureSelection();
            root.reloadPosts();
        }
        function onPostShared() {
            root.reloadPosts();
        }
        function onChannelPostsChanged() {
            root.reloadPosts();
        }
        function onChannelRelaysChanged() {
            root.reloadPosts();
        }
        function onChannelSourcesChanged() {
            root.reloadPosts();
        }
        function onChannelManifestsChanged() {
            root.reloadPosts();
        }
        function onChannelActionsChanged() {
            root.reloadPosts();
        }
        function onChannelBlocksChanged() {
            root.reloadPosts();
        }
    }

    Timer {
        interval: 4000
        repeat: true
        running: root.visible
        onTriggered: root.reloadPosts()
    }

    Timer {
        interval: 60000
        repeat: true
        running: root.visible && app.channelSubscriptions.length > 0
        onTriggered: app.refreshChannels()
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: root.narrow ? 16 : 28
        anchors.rightMargin: root.narrow ? 16 : 28
        anchors.topMargin: root.narrow ? 14 : 22
        title: "Channels"
        subtitle: "Open hashtag interest feeds"

        AppButton {
            iconName: "refresh"
            small: true
            accessibleName: "Refresh channel posts from peers and relay Nodes"
            onClicked: {
                app.refreshChannels();
                root.reloadPosts();
            }
        }
    }

    ColumnLayout {
        anchors.top: header.bottom
        anchors.topMargin: root.narrow ? 12 : 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.narrow ? 14 : 28
        anchors.rightMargin: root.narrow ? 14 : 28
        anchors.bottomMargin: root.narrow ? 14 : 24
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            AppTextField {
                id: tagField
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: "Subscribe to #hashtag"
                accessibleName: "Subscribe to hashtag"
                onAccepted: root.subscribeFromField()
            }
            AppButton {
                text: "Subscribe"
                iconName: "plus"
                variant: "primary"
                small: true
                keepText: true
                enabled: tagField.text.trim().length > 0
                accessibleName: "Subscribe to hashtag"
                onClicked: root.subscribeFromField()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            InfoTip {
                text: "Open hashtag channels are public topic streams. Subscriptions are stored locally/private and synced only across your own devices. A post is channel-discoverable only when hashtagged and allowed by the author's discoverability setting."
            }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: "Subscribed channels"
                color: theme.text
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
        }

        Flow {
            Layout.fillWidth: true
            spacing: 6
            Repeater {
                model: app.channelSubscriptions
                delegate: AppButton {
                    readonly property int unread: app.channelRevision >= 0
                        ? app.channelUnreadCount(modelData.tag) : 0
                    text: "#" + modelData.tag + (unread > 0 ? " · " + unread + " new" : "")
                    variant: root.selectedTag === modelData.tag ? "primary" : "secondary"
                    small: true
                    keepText: true
                    accessibleName: "Open channel " + modelData.tag +
                                    (unread > 0 ? ", " + unread + " new posts" : "")
                    onClicked: root.selectTag(modelData.tag)
                }
            }
        }

        Text {
            visible: app.channelSubscriptions.length === 0
            Layout.fillWidth: true
            text: "No subscribed channels yet. Subscribe above or open Channels from a #hashtag search."
            color: theme.textMuted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }

        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "Sources: followed/friend peers and " + app.channelRelays.length +
                  " configured relay Node" + (app.channelRelays.length === 1 ? "" : "s") +
                  ". Subscriptions stay private/local and sync only across your own devices."
            color: theme.textMuted
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        Flow {
            visible: app.channelSubscriptions.length === 0
            Layout.fillWidth: true
            spacing: 6
            Repeater {
                model: app.localHashtags(24)
                delegate: AppButton {
                    text: "#" + modelData.tag + " · " + modelData.count
                    variant: "ghost"
                    small: true
                    keepText: true
                    accessibleName: "Discover hashtag " + modelData.tag
                    onClicked: {
                        app.subscribeChannel(modelData.tag);
                        root.selectTag(modelData.tag);
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            height: 1
            color: theme.border
        }

        RowLayout {
            visible: root.selectedTag.length > 0
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: "#" + root.selectedTag
                color: theme.text
                font.pixelSize: 16
                font.weight: Font.Bold
                elide: Text.ElideRight
            }
            AppButton {
                text: "Manifest"
                variant: "ghost"
                small: true
                keepText: true
                accessibleName: "Publish or update curated manifest for this channel"
                onClicked: manifestDialog.openForTag(root.selectedTag)
            }
            AppButton {
                iconName: "trash"
                variant: "danger"
                small: true
                accessibleName: "Unsubscribe from " + root.selectedTag
                onClicked: app.unsubscribeChannel(root.selectedTag)
            }
        }

        Flow {
            visible: root.selectedTag.length > 0
            Layout.fillWidth: true
            spacing: 10
            RowLayout {
                spacing: 4
                Toggle {
                    checked: root.mainFeedIncluded
                    enabled: !root.channelMuted
                    accessibleName: "Include this channel in main feed"
                    onToggled: function(value) {
                        root.mainFeedIncluded = value;
                        app.setChannelInMainFeed(root.selectedTag, value);
                    }
                }
                Text {
                    text: "Include in main feed"
                    color: theme.text
                    font.pixelSize: 11
                }
            }
            RowLayout {
                spacing: 4
                Toggle {
                    checked: root.channelMuted
                    accessibleName: "Mute this channel"
                    onToggled: function(value) {
                        root.channelMuted = value;
                        app.setChannelMuted(root.selectedTag, value);
                    }
                }
                Text {
                    text: "Mute"
                    color: theme.text
                    font.pixelSize: 11
                }
            }
            RowLayout {
                spacing: 4
                Toggle {
                    checked: root.channelTagBlocked
                    accessibleName: "Block this hashtag channel on this device"
                    onToggled: function(value) {
                        if (value === root.channelTagBlocked)
                            return;
                        root.channelTagBlocked = value;
                        app.setChannelBlock("tag", root.selectedTag, value);
                    }
                }
                Text {
                    text: "Block tag"
                    color: theme.text
                    font.pixelSize: 11
                }
            }
            RowLayout {
                spacing: 4
                Toggle {
                    checked: root.channelPushEnabled
                    enabled: !root.channelTagBlocked
                    accessibleName: "Receive opt-in push updates for this channel"
                    onToggled: function(value) {
                        if (value === root.channelPushEnabled)
                            return;
                        root.channelPushEnabled = value;
                        app.setChannelPush(root.selectedTag, value);
                    }
                }
                Text {
                    text: "Push updates"
                    color: theme.text
                    font.pixelSize: 11
                }
            }
        }

        Text {
            visible: root.selectedTag.length > 0 && root.channelTagBlocked
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "This tag is blocked in channel discovery on this device. Unblock it to fetch and show channel posts."
            color: theme.textMuted
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        RowLayout {
            visible: root.selectedTag.length > 0
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.minimumWidth: 0
                text: "Keep cached posts"
                color: theme.textMuted
                font.pixelSize: 11
            }
            ComboBox {
                id: channelCacheCombo
                Layout.preferredWidth: root.narrow ? 108 : 130
                model: ["50", "100", "200", "500"]
                currentIndex: Math.max(0, root.cacheLimitValues.indexOf(root.selectedCacheLimit))
                Accessible.role: Accessible.ComboBox
                Accessible.name: "Channel cache retention limit"
                onActivated: function(index) {
                    root.selectedCacheLimit = root.cacheLimitValues[index];
                    app.setChannelCacheLimit(root.selectedTag, root.selectedCacheLimit);
                }
            }
            Text {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: app.channelRevision >= 0
                      ? app.channelSourceStatus(root.selectedTag) : ""
                color: theme.textMuted
                font.pixelSize: 10
                elide: Text.ElideRight
            }
        }

        ColumnLayout {
            visible: root.selectedTag.length > 0 && root.channelSourceList.length > 0
            Layout.fillWidth: true
            spacing: 3
            Text {
                text: "Source status"
                color: theme.text
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
            Repeater {
                model: root.channelSourceList
                delegate: RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Text {
                        text: String(modelData.kind || "source")
                        color: theme.textMuted
                        font.pixelSize: 9
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: String(modelData.label || "") + " · " +
                              String(modelData.statusText || "") + " · " +
                              String(modelData.cursorText || "") + " · " +
                              String(modelData.lastSyncText || "")
                        color: modelData.ok === true ? theme.text : theme.textMuted
                        font.pixelSize: 10
                        elide: Text.ElideRight
                        Accessible.name: "Source " + String(modelData.label || "") +
                                          ": " + String(modelData.statusText || "")
                    }
                }
            }
        }

        ColumnLayout {
            visible: root.selectedTag.length > 0 && root.channelManifestList.length > 0
            Layout.fillWidth: true
            spacing: 3
            Text {
                text: "Curated channels"
                color: theme.text
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
            Repeater {
                model: root.channelManifestList
                delegate: ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: String(modelData.title || "") + " · by " +
                              String(modelData.owner || "").substring(0, 8) + "…" +
                              (modelData.moderators && modelData.moderators.length > 0
                                  ? " · " + modelData.moderators.length + " moderator(s)"
                                  : "")
                        color: theme.text
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        Accessible.name: "Curated channel " +
                                          String(modelData.title || "") +
                                          " owned by " +
                                          String(modelData.owner || "").substring(0, 8)
                    }
                    Text {
                        visible: String(modelData.description || "").length > 0 ||
                                 String(modelData.rules || "").length > 0
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: String(modelData.description || "") +
                              (String(modelData.rules || "").length > 0
                                  ? (String(modelData.description || "").length > 0
                                      ? " · Rules: " : "Rules: ")
                                    + String(modelData.rules)
                                  : "")
                        color: theme.textMuted
                        font.pixelSize: 10
                        wrapMode: Text.Wrap
                        maximumLineCount: 3
                        elide: Text.ElideRight
                    }
                }
            }
        }

        ColumnLayout {
            visible: root.selectedTag.length > 0 && root.activeChannelActionList.length > 0
            Layout.fillWidth: true
            spacing: 3
            Text {
                text: "Channel moderation"
                color: theme.text
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
            Repeater {
                model: root.activeChannelActionList
                delegate: RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: String(modelData.label || "")
                        color: theme.textMuted
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                    AppButton {
                        text: String(modelData.button || "Undo")
                        variant: "ghost"
                        small: true
                        keepText: true
                        accessibleName: String(modelData.button || "Undo") +
                                        " channel moderation action"
                        onClicked: app.moderateChannelPost(
                            root.selectedTag, String(modelData.owner || ""),
                            String(modelData.action || ""),
                            modelData.kind === "post" ? String(modelData.key) : "",
                            modelData.kind === "author" ? String(modelData.key) : "")
                    }
                }
            }
        }

        ListView {
            id: channelList
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.selectedTag.length > 0 && root.channelPostList.length > 0
            clip: true
            spacing: 8
            model: root.channelPostList
            Accessible.role: Accessible.List
            Accessible.name: "Channel posts"

            delegate: Rectangle {
                width: channelList.width
                height: postCol.implicitHeight + 20
                radius: 11
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: postCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 12
                    spacing: 5
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Avatar {
                            name: modelData.authorName || ""
                            pk: modelData.authorPk || ""
                            size: 26
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: modelData.authorName || (modelData.authorPk || "").substring(0, 8)
                            color: theme.text
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                        Text {
                            text: Qt.formatDateTime(new Date(Number(modelData.timestamp) * 1000),
                                                    "yyyy-MM-dd HH:mm")
                            color: theme.textMuted
                            font.pixelSize: 10
                        }
                    }
                    LinkifiedText {
                        Layout.fillWidth: true
                        plainText: modelData.text || ""
                        color: theme.text
                        font.pixelSize: 12
                        maximumLineCount: 4
                        elide: Text.ElideRight
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 6
                        AppButton {
                            text: "Open post"
                            small: true
                            accessibleName: "Open channel post"
                            onClicked: postDetailDialog.openFor(modelData.id)
                        }
                        AppButton {
                            visible: !modelData.selfPost && modelData.authorPk &&
                                     modelData.authorPk.length > 0 &&
                                     !app.isPeerBlocked(modelData.authorPk)
                            text: "Block author"
                            variant: "ghost"
                            small: true
                            accessibleName: "Block channel post author"
                            onClicked: {
                                app.setPeerBlocked(modelData.authorPk, true);
                                root.reloadPosts();
                            }
                        }
                        AppButton {
                            visible: modelData.authorPk &&
                                     modelData.authorPk.length > 0 &&
                                     modelData.authorPk !== app.identityPkHex &&
                                     !app.isChannelBlocked("author", modelData.authorPk)
                            text: "Hide author"
                            variant: "ghost"
                            small: true
                            keepText: true
                            accessibleName: "Block this author in channels"
                            onClicked: app.setChannelBlock("author", modelData.authorPk, true)
                        }
                        AppButton {
                            visible: root.channelModerationOwner.length > 0
                            text: "Hide post"
                            variant: "ghost"
                            small: true
                            keepText: true
                            accessibleName: "Hide post from this curated channel"
                            onClicked: app.moderateChannelPost(
                                root.selectedTag, root.channelModerationOwner,
                                "hide_post", modelData.id, "")
                        }
                        AppButton {
                            visible: root.channelModerationOwner.length > 0 &&
                                     modelData.authorPk &&
                                     modelData.authorPk !== app.identityPkHex &&
                                     modelData.authorPk !== root.channelModerationOwner
                            text: "Ban author"
                            variant: "ghost"
                            small: true
                            keepText: true
                            accessibleName: "Ban author from this curated channel"
                            onClicked: app.moderateChannelPost(
                                root.selectedTag, root.channelModerationOwner,
                                "ban_author", "", modelData.authorPk)
                        }
                    }
                }
            }
        }

        EmptyState {
            visible: root.selectedTag.length > 0 && root.channelPostList.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            iconName: "hash"
            title: "No channel posts yet"
            subtitle: "Posts with #" + root.selectedTag + " will appear here when they are shared by your contacts or discovered through channel sources."
        }

        EmptyState {
            visible: root.selectedTag.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            iconName: "hash"
            title: "Follow an interest"
            subtitle: "Subscribe to a hashtag channel to build a separate interest feed without following authors."
        }
    }

    PostDetailDialog {
        id: postDetailDialog
        onNavigateRequested: function(page) {
            root.activate(page, "");
        }
    }

    Dialog {
        id: manifestDialog
        property string tag: ""
        function openForTag(t) {
            tag = t;
            open();
        }
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(520, Overlay.overlay ? Overlay.overlay.width - 28 : 520)
        title: "Curated manifest for #" + tag
        contentItem: ColumnLayout {
            spacing: 8
            AppTextField {
                id: manifestTitleField
                Layout.fillWidth: true
                placeholderText: "Title (required)"
                accessibleName: "Channel manifest title"
            }
            AppTextField {
                id: manifestDescriptionField
                Layout.fillWidth: true
                placeholderText: "Description"
                accessibleName: "Channel manifest description"
            }
            AppTextField {
                id: manifestRulesField
                Layout.fillWidth: true
                placeholderText: "Rules"
                accessibleName: "Channel manifest rules"
            }
            AppTextField {
                id: manifestModeratorsField
                Layout.fillWidth: true
                placeholderText: "Moderators (comma-separated public keys)"
                accessibleName: "Channel manifest moderators"
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                AppButton {
                    text: "Publish manifest"
                    variant: "primary"
                    small: true
                    keepText: true
                    enabled: manifestTitleField.text.trim().length > 0
                    accessibleName: "Publish channel manifest"
                    onClicked: {
                        app.publishChannelManifest(
                            manifestDialog.tag,
                            manifestTitleField.text,
                            manifestDescriptionField.text,
                            manifestRulesField.text,
                            manifestModeratorsField.text.split(","));
                        manifestDialog.close();
                    }
                }
                AppButton {
                    text: "Cancel"
                    variant: "ghost"
                    small: true
                    keepText: true
                    onClicked: manifestDialog.close()
                }
            }
        }
    }
}
