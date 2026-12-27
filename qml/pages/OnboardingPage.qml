import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../dialogs"

/* First-run identity-anchor choice. This is intentionally about identity,
   not UI density or server location. Normal/Expert remains a separate setting. */
Item {
    id: root
    objectName: "onboardingPage"

    property string provisionAuth: "key"
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: width < 760 || root.mobilePlatform
    readonly property bool provisionBusy: typeof byoVm !== "undefined" &&
                                          byoVm.busy
    readonly property bool provisionValid: vmHostField.text.trim().length > 0 &&
                                           vmUserField.text.trim().length > 0 &&
                                           (root.provisionAuth === "key"
                                            ? vmKeyField.text.trim().length > 0
                                            : vmPassField.text.length > 0)
    readonly property string provisionStatus: typeof byoVm !== "undefined"
                                              ? byoVm.statusMessage : ""
    readonly property string provisionError: typeof byoVm !== "undefined"
                                             ? byoVm.error : ""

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
        anchors.leftMargin: root.narrow ? 16 : 32
        anchors.rightMargin: root.narrow ? 16 : 32
        anchors.topMargin: root.narrow ? 14 : 26
        title: "Welcome to Peeria"
        subtitle: "One identity, hosted the way you choose"
    }

    Flickable {
        id: flick
        anchors.top: header.bottom
        anchors.topMargin: root.narrow ? 12 : 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.narrow ? 14 : 32
        anchors.rightMargin: root.narrow ? 14 : 32
        anchors.bottomMargin: root.narrow ? 14 : 24
        contentWidth: width
        contentHeight: contentCol.implicitHeight
        clip: true

        ColumnLayout {
            id: contentCol
            width: flick.width
            spacing: 18

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    text: "What should your identity be linked to?"
                    color: theme.text
                    font.pixelSize: 20
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                }
                InfoTip {
                    text: "Your identity is independent of where Peeria runs. Choose the infrastructure that will hold your identity and recover it if a device or server is lost. Normal/Expert UI mode is a separate setting in Settings. Moving your identity later requires explicit migration — deploying a server node never silently creates a second identity."
                }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: root.narrow || root.width < 860 ? 1 : 2
                columnSpacing: 16
                rowSpacing: 16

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
                        anchors.margins: root.narrow ? 16 : 20
                        spacing: 9

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Text {
                                Layout.fillWidth: true
                                text: "My devices"
                                color: theme.text
                                font.pixelSize: 18
                                font.weight: Font.DemiBold
                                Accessible.role: Accessible.Heading
                                Accessible.name: text
                            }
                            InfoTip {
                                text: "Device-held identity: your root identity lives on one of your devices and other devices can link as delegated devices of the same identity. Best for one device or occasional multi-device use, simplest and cheapest with no server to run, data stays on your devices and works offline. Root-holding device is needed for linking/root operations; lost or seized devices rely on recovery backup/shares. No always-on central repository, mailbox or worker controller."
                            }
                        }
                        Text {
                            text: "Device-held identity"
                            color: theme.accent
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                        AppButton {
                            Layout.fillWidth: root.narrow
                            text: "Start on my devices"
                            iconName: "check"
                            keepText: true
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
                        anchors.margins: root.narrow ? 16 : 20
                        spacing: 9

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Text {
                                Layout.fillWidth: true
                                text: "A dedicated server"
                                color: theme.text
                                font.pixelSize: 18
                                font.weight: Font.DemiBold
                                Accessible.role: Accessible.Heading
                                Accessible.name: text
                            }
                            InfoTip {
                                text: "An always-on Peeria Node server on your VM (VPS, NAS, home lab or office) holds your root identity, data and controller; this app links as a delegated device of the same identity. Best for desktop + mobile + always-on services with central repository, mailbox, controller and worker pool. Losing a phone/desktop only requires revoking that device. Server must be secured, updated and backed up; server loss falls back to your devices (planned). Future server at-rest and E2E encryption is planned."
                            }
                        }
                        Text {
                            text: "Server-held identity"
                            color: theme.accent
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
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
                            text: root.mobilePlatform ? "Android device" : "Desktop device"
                            placeholderText: "This device name"
                            accessibleName: "This device name"
                        }
                        AppButton {
                            Layout.fillWidth: root.narrow
                            visible: root.mobilePlatform
                            text: app.onboardingBusy ? "Pairing…" : "Scan pairing QR"
                            iconName: "scan"
                            keepText: true
                            variant: "primary"
                            enabled: !app.onboardingBusy
                            accessibleName: "Scan the device pairing QR code from the primary server"
                            onClicked: app.scanQrCode("pair")
                        }
                        AppTextField {
                            id: pairingLinkField
                            Layout.fillWidth: true
                            visible: !root.mobilePlatform
                            placeholderText: "Or paste a peeria-pair: pairing link"
                            accessibleName: "Device pairing link from the primary server"
                        }
                        AppButton {
                            Layout.fillWidth: root.narrow
                            visible: !root.mobilePlatform
                            text: app.onboardingBusy ? "Pairing…" : "Pair from link"
                            iconName: "link"
                            keepText: true
                            enabled: !app.onboardingBusy &&
                                     pairingLinkField.text.trim().length > 0
                            accessibleName: "Pair this app from a device pairing link"
                            onClicked: {
                                app.pairFromQrPayload(pairingLinkField.text,
                                                      nameField.text);
                                pairingLinkField.text = "";
                            }
                        }
                        InfoTip {
                            text: "Pairing QR: open the primary server's Web UI → Settings → Devices & identity → Create pairing code, then scan or paste it here. Approve the pending request on the primary device."
                        }
                        AppButton {
                            Layout.fillWidth: root.narrow
                            text: app.onboardingBusy ? "Linking…" : "Link this device to server"
                            iconName: "link"
                            keepText: true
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
                        InfoTip {
                            text: root.mobilePlatform
                                  ? "Pairing creates this device's delegated certificate in the app's private storage; the root key stays on the server."
                                  : "Pairing creates this device's delegated certificate in ~/.peeria; the root key stays on the server. Install the server independently first with scripts/install-peeria-node.sh, or provision a new VM below."
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            visible: !root.mobilePlatform
                            height: 1
                            color: theme.border
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            visible: !root.mobilePlatform
                            spacing: 6
                            Text {
                                Layout.fillWidth: true
                                text: "Or provision a new dedicated server on your VM"
                                color: theme.text
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                                Accessible.role: Accessible.Heading
                                Accessible.name: text
                            }
                            InfoTip {
                                text: "The existing installer runs over SSH (hardening first for password access), creates the server's root identity there, then this app links only as a delegated device."
                            }
                        }
                        AppTextField {
                            id: vmHostField
                            Layout.fillWidth: true
                            visible: !root.mobilePlatform
                            placeholderText: "VM address / hostname"
                            accessibleName: "New server VM address"
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            visible: !root.mobilePlatform
                            spacing: 8
                            AppTextField {
                                id: vmUserField
                                Layout.fillWidth: true
                                placeholderText: "SSH username (root)"
                                accessibleName: "New server SSH username"
                            }
                            ComboBox {
                                id: vmAuthBox
                                Layout.preferredWidth: 130
                                model: ["SSH key", "Password"]
                                currentIndex: root.provisionAuth === "key" ? 0 : 1
                                Accessible.name: "New server SSH access method"
                                onActivated: function(index) {
                                    root.provisionAuth = index === 0 ? "key" : "password";
                                }
                            }
                        }
                        AppTextField {
                            id: vmKeyField
                            Layout.fillWidth: true
                            visible: !root.mobilePlatform && root.provisionAuth === "key"
                            text: "~/.ssh/id_ed25519"
                            placeholderText: "SSH private key path"
                            accessibleName: "New server SSH private key"
                        }
                        AppTextField {
                            id: vmPassField
                            Layout.fillWidth: true
                            visible: !root.mobilePlatform && root.provisionAuth === "password"
                            placeholderText: "One-time SSH password"
                            echoMode: TextInput.Password
                            accessibleName: "New server one-time SSH password"
                        }
                        AppButton {
                            text: root.provisionBusy ? "Provisioning…" : "Provision server & link this device"
                            iconName: "download"
                            keepText: true
                            variant: "primary"
                            visible: !root.mobilePlatform
                            enabled: !app.onboardingBusy && !root.provisionBusy &&
                                     root.provisionValid
                            accessibleName: "Provision a new dedicated server on my VM and link this device"
                            onClicked: {
                                if (typeof byoVm === "undefined")
                                    return;
                                var req = {
                                    host: vmHostField.text.trim(),
                                    port: 22,
                                    username: vmUserField.text.trim(),
                                    auth: root.provisionAuth,
                                    key_path: root.provisionAuth === "key"
                                              ? vmKeyField.text.trim() : "",
                                    password: root.provisionAuth === "password"
                                              ? vmPassField.text : "",
                                    role: "primary",
                                    harden: root.provisionAuth === "password"
                                };
                                byoVm.deploy(req);
                                if (root.provisionAuth === "password")
                                    vmPassField.text = "";
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                visible: app.onboardingStatus.length > 0 || app.onboardingError.length > 0 ||
                         (typeof byoVm !== "undefined" &&
                          (byoVm.busy || byoVm.error.length > 0))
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
                        visible: root.provisionStatus.length > 0 && root.provisionBusy
                        text: (typeof byoVm !== "undefined" && byoVm.step.length > 0
                               ? byoVm.step + " — " : "") + root.provisionStatus
                        color: theme.text
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: app.onboardingError.length > 0
                        text: app.onboardingError
                        color: theme.red
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: root.provisionError.length > 0
                        text: root.provisionError
                        color: theme.red
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                }
            }

            InfoTip {
                text: "Your existing local data is never overwritten silently; current installations remain device-held."
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: legalCol.implicitHeight + 28
                radius: 12
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: legalCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 14
                    spacing: 8
                    Text {
                        Layout.fillWidth: true
                        text: "Before you start"
                        color: theme.text
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Peeria is free, open-source software provided \"as is\", without warranty of any kind. By using it you accept the legal disclaimer: the developers, maintainers, and contributors accept no liability for how you use the app, content you publish or receive, peer or node actions, data loss, or third-party services. You are solely responsible for your use of Peeria and for complying with applicable law."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: "Legal disclaimer notice"
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Legal disclaimer"
                            small: true
                            accessibleName: "Open the legal disclaimer and limitation of liability"
                            onClicked: onboardingDisclaimerDialog.open()
                        }
                        AppButton {
                            text: "Open online"
                            variant: "ghost"
                            small: true
                            accessibleName: "Open the legal disclaimer on peeria.social"
                            onClicked: app.openExternalUrl("https://peeria.social/disclaimer")
                        }
                    }
                }
            }
        }
    }

    Connections {
        target: app
        function onPairQrScanned(payload) {
            if (app.onboardingRequired)
                app.pairFromQrPayload(payload, nameField.text);
        }
    }

    DisclaimerDialog {
        id: onboardingDisclaimerDialog
    }

}
