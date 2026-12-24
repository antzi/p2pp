import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    width: Math.min(500, Overlay.overlay ? Overlay.overlay.width - 28 : 500)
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

    property string selectedPath: ""
    property string selectedName: ""
    property string collectionId: ""
    property string errorText: ""
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"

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

    function resetForm() {
        selectedPath = "";
        selectedName = "";
        collectionId = "";
        errorText = "";
        nameField.text = "";
        if (fileDialog)
            fileDialog.close();
    }

    onOpened: resetForm()

    Connections {
        target: app
        function onShareResult(collectionIdOut, errorOut) {
            if (root.visible) {
                if (collectionIdOut.length > 0) {
                    root.collectionId = collectionIdOut;
                    root.errorText = "";
                } else if (errorOut.length > 0) {
                    root.errorText = errorOut;
                }
            }
        }
        function onMediaFilePicked(purpose, path, name) {
            if (purpose === "share" && root.visible) {
                root.selectedPath = path;
                root.selectedName = name.length > 0
                        ? name : root.fileNameFromPath(path);
                if (nameField.text.trim().length === 0)
                    nameField.text = root.selectedName;
                root.errorText = "";
            }
        }
        function onMediaPickFailed(purpose, error) {
            if (purpose === "share" && root.visible)
                root.errorText = error;
        }
    }

    MediaAttachDialog {
        id: mediaAttachDialog
        onChooseFile: app.pickMediaFile("share")
        onTakePhoto: app.captureMediaPhoto("share")
    }

    FileDialog {
        id: fileDialog
        title: "Select a file to share"
        onAccepted: {
            root.selectedPath = root.urlToPath(selectedFile);
            root.selectedName = root.fileNameFromPath(root.selectedPath);
            if (nameField.text.trim().length === 0)
                nameField.text = root.selectedName;
            root.errorText = "";
        }
    }

    contentItem: ColumnLayout {
        spacing: 14

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                Layout.fillWidth: true
                text: "Share a file"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            InfoTip {
                text: "The file stays on your device and is served directly to your contacts and peers."
            }
        }

        ColumnLayout {
            visible: root.collectionId.length === 0
            Layout.fillWidth: true
            spacing: 12

            Text { text: "File"; color: theme.textMuted; font.pixelSize: 12 }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 38
                    radius: 9
                    color: theme.surfaceAlt
                    border.width: 1
                    border.color: theme.border
                    Text {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        verticalAlignment: Text.AlignVCenter
                        text: root.selectedName.length > 0 ? root.selectedName : "No file selected"
                        color: root.selectedName.length > 0 ? theme.text : theme.textMuted
                        font.pixelSize: 13
                        elide: Text.ElideMiddle
                    }
                }
                AppButton {
                    text: "Choose file"
                    iconName: "folder"
                    keepText: true
                    onClicked: {
                        if (root.mobilePlatform)
                            mediaAttachDialog.open();
                        else
                            fileDialog.open();
                    }
                }
            }

            Text { text: "Display name"; color: theme.textMuted; font.pixelSize: 12 }
            AppTextField {
                id: nameField
                Layout.fillWidth: true
                placeholderText: "Name shown to contacts"
                accessibleName: "Display name"
                maximumLength: 255
            }

            Text {
                visible: root.errorText.length > 0
                Layout.fillWidth: true
                text: root.errorText
                color: theme.red
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.topMargin: 2
                Item { Layout.fillWidth: true }
                AppButton {
                    text: "Cancel"
                    variant: "ghost"
                    onClicked: root.close()
                }
                AppButton {
                    text: "Share"
                    iconName: "share"
                    keepText: true
                    variant: "primary"
                    onClicked: {
                        if (root.selectedPath.length === 0) {
                            root.errorText = "Choose a file to share first.";
                            return;
                        }
                        root.errorText = "";
                        app.shareFile(root.selectedPath, nameField.text);
                    }
                }
            }
        }

        ColumnLayout {
            visible: root.collectionId.length > 0
            Layout.fillWidth: true
            spacing: 12

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 42
                radius: 9
                color: "#12351F"
                border.width: 1
                border.color: "#1E5E38"
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    spacing: 8
                    Icon { name: "check"; size: 16; color: theme.green }
                    Text { text: "Your file is now being shared"; color: theme.green; font.pixelSize: 13; font.weight: Font.DemiBold; Layout.fillWidth: true }
                }
            }
            Text {
                Layout.fillWidth: true
                text: "This signed collection is shared with your contacts. Media stays available from you and any peers that cache it."
                color: theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: Math.min(collectionText.implicitHeight + 24, 130)
                radius: 9
                color: theme.bg
                border.width: 1
                border.color: theme.border
                TextEdit {
                    id: collectionText
                    anchors.fill: parent
                    anchors.margins: 12
                    readOnly: true
                    selectByMouse: true
                    Accessible.role: Accessible.EditableText
                    Accessible.name: "Collection id"
                    text: root.collectionId
                    color: theme.text
                    font.family: "monospace"
                    font.pixelSize: 11
                    wrapMode: TextEdit.WrapAnywhere
                }
            }
            RowLayout {
                Layout.topMargin: 2
                AppButton {
                    text: "Copy collection id"
                    iconName: "copy"
                    variant: "primary"
                    onClicked: app.copyText(root.collectionId)
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    text: "Done"
                    variant: "secondary"
                    onClicked: root.close()
                }
            }
        }
    }
}
