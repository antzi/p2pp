import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "components"
import "pages"

ApplicationWindow {
    id: window
    visible: true
    width: 1180
    height: 760
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    minimumWidth: mobilePlatform ? 320 : 720
    minimumHeight: mobilePlatform ? 320 : 540
    title: "Peeria"
    color: theme.bg

    property int currentPage: 0
    readonly property bool compact: width < 900
    /* Normal mode keeps everyday pages plus the simple BYO-VM setup wizard.
       Expert mode adds the full child-node controller and diagnostics. */
    readonly property var navModel: [
        { label: "Feed", icon: "feed", page: 0, mobile: true },
        { label: "Messages", icon: "messages", page: 1, mobile: true },
        { label: "People", icon: "people", page: 2, mobile: true },
        { label: "Transfers", icon: "transfers", page: 3, mobile: false },
        { label: "Profile", icon: "profile", page: 4, mobile: true },
        { label: "Search", icon: "search", page: 6, mobile: true },
        { label: "Channels", icon: "hash", page: 9, mobile: true },
        { label: "Servers", icon: "network", page: 7, mobile: false },
        { label: "Child nodes", icon: "network", page: 8, advanced: true, mobile: false },
        { label: "Settings", icon: "settings", page: 5, mobile: true }
    ]
    readonly property var visibleNavModel: navModel.filter(function(item) {
        if (window.mobilePlatform && !item.mobile)
            return false;
        return !item.advanced || app.expertMode;
    })
    readonly property var sidebarNavModel: visibleNavModel.filter(function(item) {
        return item.page !== 5;
    })

    function goToPage(index) {
        if (index < 0 || index > 9)
            return;
        if (index === 8 && !app.expertMode)
            return;
        window.currentPage = index;
    }

    function focusSearch() {
        window.goToPage(6);
        searchPage.focusSearch();
    }

    function focusComposer() {
        window.goToPage(0);
        feedPage.focusComposer();
    }

    /* Mobile tabs come first so swipe navigation stays within Feed, Messages,
       People, Profile, Search and Settings. Desktop-only pages follow and are
       reachable from the sidebar/keyboard but are skipped by mobile swipes. */
    readonly property var pageOrder: [0, 1, 2, 4, 6, 9, 5, 3, 7, 8]
    function pageToSwipeIndex(page) {
        var idx = pageOrder.indexOf(page);
        return idx < 0 ? 0 : idx;
    }
    function swipeIndexToPage(index) {
        return (index >= 0 && index < pageOrder.length) ? pageOrder[index] : 0;
    }

    Shortcut { sequence: "Ctrl+1"; onActivated: window.goToPage(0) }
    Shortcut { sequence: "Ctrl+2"; onActivated: window.goToPage(1) }
    Shortcut { sequence: "Ctrl+3"; onActivated: window.goToPage(2) }
    Shortcut { sequence: "Ctrl+4"; onActivated: window.goToPage(3) }
    Shortcut { sequence: "Ctrl+5"; onActivated: window.goToPage(4) }
    Shortcut { sequence: "Ctrl+6"; onActivated: window.goToPage(5) }
    Shortcut { sequence: "Ctrl+7"; onActivated: window.goToPage(6) }
    Shortcut { sequence: "Ctrl+8"; onActivated: window.goToPage(7) }
    Shortcut { sequence: "Ctrl+9"; onActivated: window.goToPage(8) }
    Shortcut { sequence: "Ctrl+,"; onActivated: window.goToPage(5) }
    Shortcut { sequence: "Ctrl+Shift+E"; onActivated: app.setExpertMode(!app.expertMode) }
    Shortcut { sequence: "Ctrl+F"; onActivated: window.focusSearch() }
    Shortcut { sequence: "Ctrl+K"; onActivated: window.focusSearch() }
    Shortcut { sequence: "Ctrl+N"; onActivated: window.focusComposer() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: Qt.quit() }

    Item {
        anchors.fill: parent

        RowLayout {
            anchors.fill: parent
            anchors.bottomMargin: window.compact ? 64 : 0
            spacing: 0

            Rectangle {
                visible: !window.compact
                Layout.fillHeight: true
                Layout.preferredWidth: 232
                color: theme.surface

                Rectangle {
                    anchors.right: parent.right
                    width: 1
                    height: parent.height
                    color: theme.border
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 14
                    anchors.topMargin: 18
                    anchors.bottomMargin: 14
                    spacing: 4

                    RowLayout {
                        Layout.leftMargin: 6
                        Layout.bottomMargin: 16
                        spacing: 10

                        Rectangle {
                            width: 34
                            height: 34
                            radius: 10
                            color: theme.accent
                            Icon {
                                anchors.centerIn: parent
                                name: "peeria"
                                size: 21
                                color: theme.onAccent
                            }
                        }
                        ColumnLayout {
                            spacing: 0
                            Text {
                                text: "Peeria"
                                color: theme.text
                                font.pixelSize: 18
                                font.weight: Font.Bold
                            }
                            Text {
                                text: app.expertMode
                                      ? "Expert mode · full controls"
                                      : "Your people. Your network."
                                color: app.expertMode ? theme.accent : theme.textMuted
                                font.pixelSize: 10
                            }
                        }
                    }

                    Repeater {
                        model: window.sidebarNavModel
                        delegate: NavItem {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 40
                            iconName: modelData.icon
                            label: modelData.label
                            badge: modelData.page === 1 ? app.unreadTotal : 0
                            active: window.currentPage === modelData.page
                            onClicked: window.goToPage(modelData.page)
                        }
                    }

                    Item { Layout.fillHeight: true }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 76
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 4

                            RowLayout {
                                spacing: 7
                                Rectangle {
                                    width: 8
                                    height: 8
                                    radius: 4
                                    color: app.dhtGood > 0 ? theme.green : theme.amber
                                }
                                Text {
                                    text: app.dhtGood > 0 ? "Connected to peers" : "Connecting…"
                                    color: theme.text
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                }
                            }
                            Text {
                                text: app.dhtGood + " DHT nodes · " + app.peerCount
                                      + (app.peerCount === 1 ? " peer" : " peers")
                                color: theme.textMuted
                                font.pixelSize: 11
                            }
                            Text {
                                visible: app.identityPkHex.length > 0
                                text: "You · " + app.identityPkHex.substring(0, 10) + "…"
                                color: theme.textMuted
                                font.pixelSize: 10
                                font.family: "monospace"
                            }
                        }
                    }

                    NavItem {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 40
                        iconName: "settings"
                        label: "Settings"
                        active: window.currentPage === 5
                        onClicked: window.goToPage(5)
                    }
                }
            }

            SwipeView {
                id: mainSwipe
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                interactive: window.mobilePlatform
                currentIndex: window.pageToSwipeIndex(window.currentPage)
                onCurrentIndexChanged: {
                    if (window.mobilePlatform && currentIndex >= 7) {
                        window.goToPage(5);
                        return;
                    }
                    window.currentPage = window.swipeIndexToPage(currentIndex);
                }

                FeedPage {
                    id: feedPage
                    clip: true
                    onNavigate: function(page) { window.goToPage(page); }
                    onOpenMediaTheater: function(url, name, kind, poster) {
                        mediaTheater.openMedia(url, name, kind, poster);
                    }
                }
                MessagesPage {
                    id: messagesPage
                    clip: true
                    onOpenMediaTheater: function(url, name, kind, poster) {
                        mediaTheater.openMedia(url, name, kind, poster);
                    }
                }
                PeoplePage {
                    id: peoplePage
                    clip: true
                    onMessageRequested: function(pkHex) {
                        app.selectConversation(pkHex);
                        window.goToPage(1);
                    }
                }
                ProfilePage {
                    id: profilePage
                    clip: true
                }
                SearchPage {
                    id: searchPage
                    clip: true
                    onActivate: function(page, pk) {
                        if (pk.length > 0 && (page === 1 || page === 2))
                            app.selectConversation(pk);
                        window.goToPage(page === 2 ? 1 : page);
                    }
                }
                ChannelsPage {
                    id: channelsPage
                    clip: true
                    onActivate: function(page, pk) {
                        if (pk.length > 0 && (page === 1 || page === 2))
                            app.selectConversation(pk);
                        window.goToPage(page === 2 ? 1 : page);
                    }
                }
                SettingsPage {
                    id: settingsPage
                    clip: true
                }
                TransfersPage {
                    id: transfersPage
                    clip: true
                }
                DeployPage {
                    id: deployPage
                    clip: true
                }
                NodesPage {
                    id: nodesPage
                    clip: true
                }
            }
        }

        Rectangle {
            visible: window.compact
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 64
            color: theme.surface

            Rectangle {
                anchors.top: parent.top
                width: parent.width
                height: 1
                color: theme.border
            }

            RowLayout {
                anchors.fill: parent
                spacing: 0

                Repeater {
                    model: window.visibleNavModel
                    delegate: NavItem {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        compact: true
                        iconName: modelData.icon
                        label: modelData.label
                        badge: modelData.page === 1 ? app.unreadTotal : 0
                        active: window.currentPage === modelData.page
                        onClicked: window.goToPage(modelData.page)
                    }
                }
            }
        }

        MediaTheater {
            id: mediaTheater
            hostWindow: window
            anchors.fill: parent
        }

        Toast {
            id: toast
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: window.compact ? 78 : 22
            z: 1100
        }
    }

    OnboardingPage {
        id: onboardingPage
        anchors.fill: parent
        visible: app.onboardingRequired
        z: 2000
    }

    Connections {
        target: app
        function onExpertModeChanged() {
            if (!app.expertMode && window.currentPage === 8)
                window.goToPage(7);
        }
        function onToastRequested(message) {
            toast.show(message);
        }
        function onVideoPlaybackRequested(url, streamUrl, title, mediaKind) {
            mediaTheater.openMedia(streamUrl, title, mediaKind, "");
        }
        function onVideoPlaybackFailed(url, error, openedExternally) {
            if (openedExternally)
                toast.show("Opened link in browser" + (error.length > 0 ? " (" + error + ")" : ""));
            else
                toast.show("Video playback failed: " + error);
        }
        function onSharedContentReceived(text, path, name) {
            window.goToPage(0);
            feedPage.acceptSharedContent(text, path, name);
            toast.show("Shared content is ready to post");
        }
        function onSharedContentBatchReceived(text, paths, names) {
            window.goToPage(0);
            feedPage.acceptSharedBatch(text, paths, names);
            toast.show("Shared content is ready to post");
        }
        function onContactQrScanned(pkHex) {
            window.goToPage(2);
            peoplePage.openContactFromQr(pkHex);
        }
        function onPostLinkOpenRequested(postId) {
            window.goToPage(0);
            Qt.callLater(function() { feedPage.openPost(postId); });
        }
        function onSearchRequested(query) {
            window.goToPage(6);
            Qt.callLater(function() { searchPage.setQuery(query); });
        }
    }
}
