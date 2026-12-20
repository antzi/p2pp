import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Item {
    id: root
    objectName: "searchPage"
    signal activate(int page, string pk)
    property var results: []
    property string lastQuery: ""

    function focusSearch() {
        searchField.forceActiveFocus();
        searchField.selectAll();
    }

    function runSearch() {
        var q = searchField.text.trim();
        lastQuery = q;
        results = q.length > 0 ? app.search(q, 60) : [];
    }

    function kindLabel(kind) {
        if (kind === "contact") return "Person";
        if (kind === "post") return "Post";
        if (kind === "message") return "Message";
        if (kind === "collection") return "Collection";
        return kind;
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "Search"
        subtitle: "Find people, posts, messages and transfers"
    }

    ColumnLayout {
        anchors.top: header.bottom
        anchors.topMargin: 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.bottomMargin: 24
        spacing: 12

        AppTextField {
            id: searchField
            Layout.fillWidth: true
            placeholderText: "Search your people, feed, messages and transfers…"
            accessibleName: "Search"
            accessibleDescription: "Find people, posts, messages and collections. Press Ctrl+F to focus."
            onTextEdited: root.runSearch()
            onAccepted: root.runSearch()
        }

        Text {
            visible: searchField.text.trim().length > 0
            text: root.results.length + (root.results.length === 1 ? " result" : " results")
            color: theme.textMuted
            font.pixelSize: 11
        }

        ListView {
            id: resultList
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.results.length > 0
            clip: true
            spacing: 8
            model: root.results
            Accessible.role: Accessible.List
            Accessible.name: "Search results"

            delegate: Rectangle {
                width: resultList.width
                height: 68
                radius: 11
                color: theme.surface
                border.width: 1
                border.color: theme.border

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 14
                    spacing: 12

                    Rectangle {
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
                        Layout.fillWidth: true
                        spacing: 2
                        Text {
                            Layout.fillWidth: true
                            text: modelData.title || ""
                            color: theme.text
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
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
                    AppButton {
                        text: "Open"
                        small: true
                        onClicked: root.activate(Number(modelData.page || 0),
                                                 String(modelData.pk || ""))
                    }
                }
            }
        }

        EmptyState {
            visible: searchField.text.trim().length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            iconName: "search"
            title: "Search Peeria"
            subtitle: "Type a name, post text, message or file name to search locally."
        }
        EmptyState {
            visible: searchField.text.trim().length > 0 && root.results.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            iconName: "search"
            title: "No matches"
            subtitle: "Nothing matched \"" + searchField.text.trim() + "\"."
        }
    }
}
