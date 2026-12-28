import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

/* Rich link preview card for feed posts and message bubbles. Video-platform
   and direct media links show a thumbnail; generic pages show OpenGraph
   metadata. Tapping opens the original link; long-press copies its URL. */
Rectangle {
    id: root
    property var link: ({})
    property bool compact: false

    readonly property string url: (link && link.url) ? link.url : ""
    readonly property string host: (link && link.host) ? link.host : ""
    readonly property string siteName: (link && link.siteName) ? link.siteName : host
    readonly property string title: (link && link.title) ? link.title : ""
    readonly property string description: (link && link.description) ? link.description : ""
    readonly property string imageFileUrl: (link && link.imageFileUrl) ? link.imageFileUrl : ""
    readonly property string state: (link && link.state) ? link.state : "idle"
    readonly property string errorText: (link && link.error) ? link.error : ""
    readonly property string platform: (link && link.platform) ? link.platform : ""
    readonly property string platformLabel: (link && link.platformLabel) ? link.platformLabel : ""
    readonly property string authorName: (link && link.authorName) ? link.authorName : ""
    readonly property string mediaKind: (link && link.mediaKind) ? link.mediaKind : "page"
    readonly property bool directMedia: !!(link && link.directMedia)
    readonly property bool social: !!(link && link.social)
    readonly property bool isVideo: !social && (mediaKind === "video" ||
                                      (platform.length > 0 && platform !== "direct"))
    readonly property bool isAudio: mediaKind === "audio"
    readonly property bool hasImage: imageFileUrl.length > 0

    visible: url.length > 0
    Layout.fillWidth: true
    implicitHeight: compact ? compactCard.implicitHeight + 20 : fullCard.implicitHeight
    radius: 11
    color: theme.surfaceAlt
    border.width: 1
    border.color: theme.border
    clip: true

    Accessible.role: Accessible.Grouping
    Accessible.name: (title.length > 0 ? title : url) +
                     (isVideo || isAudio ? ", media link" : ", link preview")
    Accessible.description: "Activate to open link; press and hold to copy link URL"

    function openPage() {
        if (typeof app !== "undefined" && url.length > 0)
            app.openExternalUrl(url);
    }

    /* Inline clickable card: tap opens the original page, long-press/right-click
       opens a context menu to copy the link URL. */
    MouseArea {
        id: previewMouse
        anchors.fill: parent
        enabled: root.state !== "loading"
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.PointingHandCursor
        property bool longPressHandled: false
        onPressed: function(mouse) {
            if (mouse.button === Qt.RightButton) {
                longPressHandled = true;
                contextMenu.popup();
            } else {
                longPressHandled = false;
            }
        }
        onPressAndHold: {
            if (!longPressHandled) {
                longPressHandled = true;
                contextMenu.popup();
            }
        }
        onReleased: function(mouse) {
            if (mouse.button === Qt.RightButton)
                return;
            var wasLongPress = longPressHandled;
            longPressHandled = false;
            if (!wasLongPress && enabled)
                root.openPage();
        }
        onCanceled: longPressHandled = false
    }

    Menu {
        id: contextMenu
        objectName: "linkPreviewContextMenu"
        MenuItem {
            objectName: "copyLinkUrlMenuItem"
            text: "Copy link URL"
            onTriggered: {
                if (typeof app !== "undefined" && root.url.length > 0)
                    app.copyText(root.url);
            }
        }
    }

    /* Post-detail layout: edge-to-edge picture on top, headline below it. */
    ColumnLayout {
        id: fullCard
        visible: !root.compact
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            visible: root.hasImage
            Layout.preferredHeight: root.hasImage
                  ? Math.min(320, Math.max(160, Math.round(root.width * 0.5625))) : 0
            color: theme.bg
            clip: true

            Image {
                anchors.fill: parent
                source: root.imageFileUrl
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                cache: false
                sourceSize: Qt.size(Math.ceil(width * 1.5), Math.ceil(height * 1.5))
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            spacing: 8

            Text {
                Layout.fillWidth: true
                visible: root.title.length > 0
                text: root.title
                color: theme.text
                font.pixelSize: 15
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Rectangle {
                    visible: root.platformLabel.length > 0 || root.isVideo || root.isAudio
                    implicitWidth: badgeText.implicitWidth + 14
                    implicitHeight: 20
                    radius: 10
                    color: theme.accentSoft
                    Text {
                        id: badgeText
                        anchors.centerIn: parent
                        text: root.platformLabel.length > 0 ? root.platformLabel
                              : (root.isAudio ? "Audio" : (root.isVideo ? "Video" : ""))
                        color: theme.accent
                        font.pixelSize: 10
                        font.weight: Font.DemiBold
                    }
                }
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: (root.siteName.length > 0 ? root.siteName : root.host) +
                          (root.authorName.length > 0 && root.authorName !== root.title
                           ? " · " + root.authorName : "")
                    color: theme.textMuted
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }
                Text {
                    visible: root.state === "loading"
                    text: "Loading preview…"
                    color: theme.textMuted
                    font.pixelSize: 10
                }
            }

            Text {
                Layout.fillWidth: true
                visible: root.description.length > 0
                text: root.description
                color: theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }
            Text {
                Layout.fillWidth: true
                visible: !root.title.length && !root.description.length &&
                         root.state !== "loading"
                text: root.url
                color: theme.textMuted
                font.pixelSize: 11
                elide: Text.ElideMiddle
            }
            Text {
                Layout.fillWidth: true
                visible: root.state === "error" && root.errorText.length > 0
                text: root.errorText
                color: theme.textMuted
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }

            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: root.state === "disabled" || root.state === "error" ||
                         root.state === "idle"
                AppButton {
                    text: "Load preview"
                    small: true
                    variant: "ghost"
                    onClicked: app.requestLinkPreview(root.url)
                }
            }
        }
    }

    ColumnLayout {
        id: compactCard
        visible: root.compact
        anchors.fill: parent
        anchors.margins: 10
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: 9

            Rectangle {
                visible: root.hasImage
                Layout.preferredWidth: 58
                Layout.preferredHeight: 58
                radius: 7
                color: theme.bg
                clip: true
                Image {
                    anchors.fill: parent
                    source: root.imageFileUrl
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    cache: false
                    sourceSize: Qt.size(116, 116)
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 2
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: root.title.length > 0 ? root.title : root.url
                    color: theme.text
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    maximumLineCount: 2
                    wrapMode: Text.Wrap
                }
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: root.siteName.length > 0 ? root.siteName : root.host
                    color: theme.textMuted
                    font.pixelSize: 10
                    elide: Text.ElideRight
                }
                Text {
                    visible: root.state === "loading"
                    text: "Loading preview…"
                    color: theme.textMuted
                    font.pixelSize: 10
                }
            }
        }

        Flow {
            Layout.fillWidth: true
            spacing: 6
            visible: root.state === "disabled" || root.state === "error" ||
                     root.state === "idle"
            AppButton {
                text: "Load"
                small: true
                variant: "ghost"
                onClicked: app.requestLinkPreview(root.url)
            }
        }
    }
}
