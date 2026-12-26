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
    property var channelPostList: []
    property bool mainFeedIncluded: false
    property bool channelMuted: false

    function reloadPosts() {
        if (selectedTag.length === 0) {
            channelPostList = [];
            mainFeedIncluded = false;
            channelMuted = false;
            return;
        }
        channelPostList = app.channelPosts(selectedTag, 80);
        var subs = app.channelSubscriptions;
        mainFeedIncluded = false;
        channelMuted = false;
        for (var i = 0; i < subs.length; i++) {
            if (subs[i].tag === selectedTag) {
                mainFeedIncluded = subs[i].includeInMainFeed === true;
                channelMuted = subs[i].muted === true;
            }
        }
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
                    text: "#" + modelData.tag
                    variant: root.selectedTag === modelData.tag ? "primary" : "secondary"
                    small: true
                    keepText: true
                    accessibleName: "Open channel " + modelData.tag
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
                text: "#" + root.selectedTag
                color: theme.text
                font.pixelSize: 16
                font.weight: Font.Bold
                elide: Text.ElideRight
            }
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
            AppButton {
                iconName: "trash"
                variant: "danger"
                small: true
                accessibleName: "Unsubscribe from " + root.selectedTag
                onClicked: app.unsubscribeChannel(root.selectedTag)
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
                    RowLayout {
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
}
