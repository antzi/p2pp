import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

/* First-run identity-anchor choice. This is intentionally about identity,
   not UI density or server location. Normal/Expert remains a separate setting. */
Item {
    id: root
    objectName: "onboardingPage"

    function urlToPathSafe(u) {
        return u.toString();
    }

    Rectangle {
        anchors.fill: parent
        color: theme.bg
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 32
        anchors.rightMargin: 32
        anchors.topMargin: 26
        title: "Welcome to Peeria"
        subtitle: "One identity, hosted the way you choose"
    }

    Flickable {
        id: flick
        anchors.top: header.bottom
        anchors.topMargin: 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 32
        anchors.rightMargin: 32
        anchors.bottomMargin: 24
        contentWidth: width
        contentHeight: contentCol.implicitHeight
        clip: true

        ColumnLayout {
            id: contentCol
            width: flick.width
            spacing: 18

            Text {
                Layout.fillWidth: true
                text: "What should your identity be linked to?"
                color: theme.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            Text {
                Layout.fillWidth: true
                text: "Your identity is independent of where Peeria runs. Choose the infrastructure that will hold your identity and recover it if a device or server is lost. Normal/Expert UI mode is a separate setting you can change later in Settings. You can move your identity later only through an explicit migration — deploying a server node never silently creates a second identity."
                color: theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 16

                Rectangle {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    implicitHeight: deviceCol.implicitHeight + 36
                    radius: 14
                    color: theme.surface
                    border.width: 1
                    border.color: theme.border

                    ColumnLayout {
                        id: deviceCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 20
                        spacing: 9

                        Text {
                            text: "My devices"
                            color: theme.text
                            font.pixelSize: 18
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        Text {
                            text: "Device-held identity"
                            color: theme.accent
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "Your root identity lives on one of your devices. Other devices can link as delegated devices of the same identity, with no dedicated server required."
                            color: theme.textMuted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "• Best for one device or occasional multi-device use\n• Simplest and cheapest — no server to run or maintain\n• Data stays on your devices; works offline\n• Root-holding device is needed for linking/root operations; lost or seized devices rely on recovery backup/shares\n• No always-on central repository, mailbox or worker controller"
                            color: theme.textMuted
                            font.pixelSize: 11
                            lineHeight: 1.25
                            wrapMode: Text.Wrap
                        }
                        AppButton {
                            text: "Start on my devices"
                            iconName: "check"
                            variant: "primary"
                            enabled: !app.onboardingBusy
                            accessibleName: "Start with device-held identity on my devices"
                            onClicked: app.completeDeviceHeldOnboarding()
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    implicitHeight: serverCol.implicitHeight + 36
                    radius: 14
                    color: theme.surface
                    border.width: 1
                    border.color: theme.border

                    ColumnLayout {
                        id: serverCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 20
                        spacing: 9

                        Text {
                            text: "A dedicated server"
                            color: theme.text
                            font.pixelSize: 18
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        Text {
                            text: "Server-held identity"
                            color: theme.accent
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "An always-on Peeria Node server on your VM (VPS, NAS, home lab or office) holds your root identity, data and controller. This app links to it as a delegated device of the same identity."
                            color: theme.textMuted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "• Best for desktop + mobile + always-on services\n• Central repository, mailbox, controller and worker pool\n• Losing a phone/desktop only requires revoking that device\n• Server must be secured, updated and backed up; server loss falls back to your devices (planned)\n• Future server at-rest and E2E encryption is planned"
                            color: theme.textMuted
                            font.pixelSize: 11
                            lineHeight: 1.25
                            wrapMode: Text.Wrap
                        }
                        AppTextField {
                            id: serverUrlField
                            Layout.fillWidth: true
                            placeholderText: "https://peeria.example.com or http://VM-IP:8787"
                            accessibleName: "Dedicated server URL"
                        }
                        AppTextField {
                            id: tokenField
                            Layout.fillWidth: true
                            placeholderText: "Server API token"
                            echoMode: TextInput.Password
                            accessibleName: "Dedicated server API token"
                        }
                        AppTextField {
                            id: nameField
                            Layout.fillWidth: true
                            text: "Desktop device"
                            placeholderText: "This device name"
                            accessibleName: "This device name"
                        }
                        AppButton {
                            text: app.onboardingBusy ? "Linking…" : "Link this device to server"
                            iconName: "link"
                            variant: "primary"
                            enabled: !app.onboardingBusy &&
                                     serverUrlField.text.trim().length > 0 &&
                                     tokenField.text.length > 0
                            accessibleName: "Link this app as a delegated device of the dedicated server"
                            onClicked: {
                                app.completeServerHeldOnboarding(
                                    serverUrlField.text, tokenField.text,
                                    nameField.text);
                                tokenField.text = "";
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "Pairing creates this device's delegated certificate in ~/.peeria; the root key stays on the server. Install the server independently first with scripts/install-peeria-node.sh."
                            color: theme.textMuted
                            font.pixelSize: 10
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                visible: app.onboardingStatus.length > 0 || app.onboardingError.length > 0
                implicitHeight: onboardStatusCol.implicitHeight + 24
                radius: 10
                color: theme.surfaceAlt
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: onboardStatusCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 12
                    spacing: 6
                    Text {
                        Layout.fillWidth: true
                        visible: app.onboardingStatus.length > 0
                        text: app.onboardingStatus
                        color: theme.text
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: app.onboardingError.length > 0
                        text: app.onboardingError
                        color: theme.red
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                }
            }

            Text {
                Layout.fillWidth: true
                text: "Your existing local data is never overwritten silently; current installations remain device-held."
                color: theme.textMuted
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }
        }
    }
}
