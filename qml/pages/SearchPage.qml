import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    objectName: "searchPage"
    signal activate(int page, string pk)
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: width < 760 || root.mobilePlatform
    property string currentScope: "all"
    property string lastQuery: ""
    readonly property var scopes: [
        { id: "all", label: "All" },
        { id: "posts", label: "Posts" },
        { id: "tags", label: "Tags" },
        { id: "comments", label: "Comments" },
        { id: "people", label: "People" },
        { id: "messages", label: "Messages" },
        { id: "files", label: "Files" }
    ]

    function focusSearch() {
        searchField.forceActiveFocus();
        searchField.selectAll();
    }

    function setQuery(q) {
        searchField.text = q;
        lastQuery = q.trim();
        runSearch();
        if (q.trim().length > 0)
            searchField.forceActiveFocus();
    }

    function runSearch() {
        var q = searchField.text.trim();
        lastQuery = q;
        if (q.length === 0) {
            app.searchAll("", currentScope);
            return;
        }
        app.searchAll(q, currentScope);
    }

    function kindLabel(kind) {
        if (kind === "contact") return "Person";
        if (kind === "post") return "Post";
        if (kind === "comment") return "Comment";
        if (kind === "message") return "Message";
        if (kind === "collection") return "File";
        if (kind === "tag") return "Tag";
        return kind;
    }

    function openResult(item) {
        if (!item)
            return;
        if (item.kind === "post" || item.kind === "comment") {
            postDetailDialog.openFor(item.postId || item.id || "");
            return;
        }
        if (item.kind === "tag") {
            currentScope = "posts";
            setQuery("#" + item.tag);
            return;
        }
        if (item.kind === "message" || item.kind === "contact") {
            root.activate(Number(item.page || 1), String(item.pk || ""));
            return;
        }
        root.activate(Number(item.page || 0), String(item.pk || ""));
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: root.narrow ? 16 : 28
        anchors.rightMargin: root.narrow ? 16 : 28
        anchors.topMargin: root.narrow ? 14 : 22
        title: "Search"
        subtitle: "Posts, hashtags, comments, people and files"

        AppButton {
            text: "Channels"
            iconName: "hash"
            small: true
            accessibleName: "Open hashtag channels"
            onClicked: root.activate(9, "")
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

        AppTextField {
            id: searchField
            Layout.fillWidth: true
            placeholderText: "Search text or #hashtag…"
            accessibleName: "Search"
            accessibleDescription: "Find posts, hashtags, comments, people, messages and files. Press Ctrl+F to focus."
            onTextEdited: debounce.restart()
            onAccepted: {
                debounce.stop();
                root.runSearch();
            }
        }

        Timer {
            id: debounce
            interval: 180
            repeat: false
            onTriggered: root.runSearch()
        }

        Flow {
            Layout.fillWidth: true
            spacing: 6
            Repeater {
                model: root.scopes
                delegate: AppButton {
                    text: modelData.label
                    variant: root.currentScope === modelData.id ? "primary" : "ghost"
                    small: true
                    keepText: true
                    accessibleName: "Search scope " + modelData.label
                    onClicked: {
                        root.currentScope = modelData.id;
                        root.runSearch();
                    }
                }
            }
        }

        Text {
            visible: searchField.text.trim().length > 0
            text: app.searchBusy
                  ? "Searching…"
                  : (app.searchResults.length +
                     (app.searchResults.length === 1 ? " result" : " results"))
            color: theme.textMuted
            font.pixelSize: 11
        }

        ListView {
            id: resultList
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: app.searchResults.length > 0
            clip: true
            spacing: 8
            model: app.searchResults
            Accessible.role: Accessible.List
            Accessible.name: "Search results"

            delegate: Rectangle {
                width: resultList.width
                height: resultCol.implicitHeight + 20
                radius: 11
                color: theme.surface
                border.width: 1
                border.color: theme.border

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 12

                    Rectangle {
                        Layout.alignment: Qt.AlignTop
                        Layout.preferredWidth: kindBadge.implicitWidth + 16
                        Layout.preferredHeight: 22
                        radius: 11
                        color: theme.accentSoft
                        Text {
                            id: kindBadge
                            anchors.centerIn: parent
                            text: root.kindLabel(modelData.kind || "")
                            color: theme.accent
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }
                    ColumnLayout {
                        id: resultCol
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        spacing: 3
                        Text {
                            Layout.fillWidth: true
                            text: modelData.title || ""
                            color: theme.text
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                            wrapMode: Text.Wrap
                            maximumLineCount: 3
                            elide: Text.ElideRight
                        }
                        Text {
                            Layout.fillWidth: true
                            text: modelData.subtitle || ""
                            color: theme.textMuted
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }
                    }
                    ColumnLayout {
                        Layout.alignment: Qt.AlignTop
                        spacing: 4
                        AppButton {
                            text: "Open"
                            small: true
                            accessibleName: "Open search result"
                            onClicked: root.openResult(modelData)
                        }
                        AppButton {
                            visible: modelData.kind === "tag" &&
                                     !app.isChannelSubscribed(String(modelData.tag || ""))
                            text: "Subscribe"
                            variant: "primary"
                            small: true
                            keepText: true
                            accessibleName: "Subscribe to hashtag " + String(modelData.tag || "")
                            onClicked: app.subscribeChannel(String(modelData.tag || ""))
                        }
                        AppButton {
                            visible: modelData.kind === "tag" &&
                                     app.isChannelSubscribed(String(modelData.tag || ""))
                            text: "Subscribed"
                            variant: "ghost"
                            small: true
                            keepText: true
                            accessibleName: "Unsubscribe from hashtag " + String(modelData.tag || "")
                            onClicked: app.unsubscribeChannel(String(modelData.tag || ""))
                        }
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    z: -1
                    onClicked: root.openResult(modelData)
                }
            }
        }

        EmptyState {
            visible: searchField.text.trim().length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            iconName: "search"
            title: "Search Peeria"
            subtitle: "Search local posts, hashtags, comments, contacts and files. Local message search is opt-in in Settings."
        }
        EmptyState {
            visible: searchField.text.trim().length > 0 && !app.searchBusy &&
                     app.searchResults.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            iconName: "search"
            title: "No matches"
            subtitle: "Nothing matched \"" + searchField.text.trim() + "\"."
        }
    }

    PostDetailDialog {
        id: postDetailDialog
        onNavigateRequested: function(page) {
            root.activate(page, "");
        }
    }

}
