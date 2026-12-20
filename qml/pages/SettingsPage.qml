import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"

Item {
    id: root
    objectName: "settingsPage"

    property bool draftEnabled: false
    property string draftFolder: ""
    property bool draftRecursive: false
    property bool dirty: false

    function urlToPath(u) {
        var s = u.toString();
        if (s.indexOf("file://") === 0)
            return decodeURIComponent(s.substring(7));
        return s;
    }

    function loadFromApp() {
        draftEnabled = app.autoShareEnabled;
        draftFolder = app.autoShareFolder;
        draftRecursive = app.autoShareRecursive;
        folderField.text = draftFolder;
        dirty = false;
    }

    Component.onCompleted: loadFromApp()

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "Settings"
        subtitle: "Sharing, network and app preferences"
    }

    Flickable {
        id: flick
        anchors.top: header.bottom
        anchors.topMargin: 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.bottomMargin: 24
        contentWidth: width
        contentHeight: contentCol.implicitHeight
        clip: true

        ColumnLayout {
            id: contentCol
            width: flick.width
            spacing: 16

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: shareCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: shareCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 22
                    spacing: 14

                    Text {
                        text: "Auto-share folder"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Files in this folder are published as signed catalog collections and feed posts, then served to contacts and cached peers. New files are picked up without restarting."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    RowLayout {
                        spacing: 10
                        Toggle {
                            checked: root.draftEnabled
                            accessibleName: "Share files from a folder"
                            onToggled: function(value) {
                                root.draftEnabled = value;
                                root.dirty = true;
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "Share files from a folder"
                            color: theme.text
                            font.pixelSize: 13
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        AppTextField {
                            id: folderField
                            Layout.fillWidth: true
                            enabled: root.draftEnabled
                            placeholderText: "/home/you/Shared"
                            accessibleName: "Auto-share folder path"
                            onTextEdited: {
                                root.draftFolder = text;
                                root.dirty = true;
                            }
                        }
                        AppButton {
                            text: "Choose folder"
                            iconName: "folder"
                            enabled: root.draftEnabled
                            onClicked: folderDialog.open()
                        }
                    }

                    RowLayout {
                        spacing: 10
                        Toggle {
                            checked: root.draftRecursive
                            enabled: root.draftEnabled
                            accessibleName: "Include files from sub-folders"
                            onToggled: function(value) {
                                root.draftRecursive = value;
                                root.dirty = true;
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "Include files from sub-folders"
                            color: root.draftEnabled ? theme.text : theme.textMuted
                            font.pixelSize: 13
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Item { Layout.fillWidth: true }
                        AppButton {
                            text: "Save folder settings"
                            iconName: "check"
                            variant: "primary"
                            enabled: root.dirty
                            onClicked: {
                                root.dirty = false;
                                app.setAutoShare(root.draftEnabled, root.draftFolder, root.draftRecursive);
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: netCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: netCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 22
                    spacing: 12

                    Text {
                        text: "Network"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Peeria has no central server. You find peers through the BitTorrent DHT and local network discovery, and exchange media and messages directly."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Rectangle {
                            width: 8
                            height: 8
                            radius: 4
                            color: app.dhtGood > 0 ? theme.green : theme.amber
                        }
                        Text {
                            text: app.dhtGood > 0 ? "Connected to the network" : "Connecting to the network…"
                            color: theme.text
                            font.pixelSize: 13
                        }
                        Item { Layout.fillWidth: true }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: "DHT nodes"; color: theme.textMuted; font.pixelSize: 12 }
                        Item { Layout.fillWidth: true }
                        Text { text: app.dhtGood; color: theme.text; font.pixelSize: 12; font.weight: Font.DemiBold }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: "Connected peers"; color: theme.textMuted; font.pixelSize: 12 }
                        Item { Layout.fillWidth: true }
                        Text { text: app.peerCount; color: theme.text; font.pixelSize: 12; font.weight: Font.DemiBold }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: "Identity"; color: theme.textMuted; font.pixelSize: 12 }
                        Item { Layout.fillWidth: true }
                        Text {
                            text: app.identityPkHex.length > 12 ? app.identityPkHex.substring(0, 12) + "…" : app.identityPkHex
                            color: theme.text
                            font.pixelSize: 11
                            font.family: "monospace"
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: linkCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: linkCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 22
                    spacing: 12

                    Text {
                        text: "Link previews"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Automatically fetch page titles, descriptions and video thumbnails for links in your feed and messages. Private/local addresses are blocked; turn this off to fetch previews only when you click Load preview."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        spacing: 10
                        Toggle {
                            checked: app.linkPreviewsEnabled
                            accessibleName: "Load link previews automatically"
                            onToggled: function(value) {
                                app.setLinkPreviewsEnabled(value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "Load link previews automatically"
                            color: theme.text
                            font.pixelSize: 13
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: shortcutsCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: shortcutsCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 22
                    spacing: 8

                    Text {
                        text: "Keyboard shortcuts"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Use Tab and Shift+Tab to move through controls, Enter or Space to activate buttons and toggles, and Escape to close dialogs."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        model: [
                            { keys: "Ctrl+1 … Ctrl+7", action: "Switch between Feed, Messages, People, Transfers, Profile, Settings and Search" },
                            { keys: "Ctrl+N", action: "Open Feed and focus the new post editor" },
                            { keys: "Ctrl+F or Ctrl+K", action: "Focus search" },
                            { keys: "Ctrl+,", action: "Open Settings" },
                            { keys: "Ctrl+Return", action: "Publish the current post or send the current message" },
                            { keys: "Space / arrows", action: "Play, pause and seek a focused video player; activate focused controls" }
                        ]
                        delegate: RowLayout {
                            Layout.fillWidth: true
                            spacing: 12
                            Text {
                                Layout.preferredWidth: 150
                                text: modelData.keys
                                color: theme.accent
                                font.family: "monospace"
                                font.pixelSize: 11
                                Accessible.role: Accessible.StaticText
                                Accessible.name: modelData.keys
                            }
                            Text {
                                Layout.fillWidth: true
                                text: modelData.action
                                color: theme.textMuted
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                                Accessible.role: Accessible.StaticText
                                Accessible.name: modelData.action
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: appearanceCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: appearanceCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 22
                    spacing: 10

                    Text {
                        text: "Appearance"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Text {
                            text: "Theme"
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        Item { Layout.fillWidth: true }
                        Rectangle {
                            width: themeLabel.implicitWidth + 16
                            height: 22
                            radius: 11
                            color: theme.accentSoft
                            Text {
                                id: themeLabel
                                anchors.centerIn: parent
                                text: "Dark"
                                color: theme.accent
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Peeria is dark-first. A light theme is planned for a future release."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: aboutCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: aboutCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 22
                    spacing: 8

                    Text {
                        text: "About"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: "Peeria 0.1.0"
                        color: theme.text
                        font.pixelSize: 13
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Your people. Your media. Your network — nobody else's."
                        color: theme.accent
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Independent, censorship-free peer-to-peer social, media and messaging app. Repository: github.com/antzi/p2pp"
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }

    Connections {
        target: app
        function onAutoShareChanged() {
            if (!root.dirty)
                root.loadFromApp();
        }
    }

    FolderDialog {
        id: folderDialog
        title: "Select a folder to share"
        onAccepted: {
            root.draftFolder = root.urlToPath(selectedFolder);
            folderField.text = root.draftFolder;
            root.dirty = true;
        }
    }
}
