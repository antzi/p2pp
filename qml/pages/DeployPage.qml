import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"

/* BYO-VM onboarding: asks only for the VM address, SSH username and access
   method, then hands off to the app-side SSH helper for preflight, hardening,
   install and health verification. Expert mode adds deployment overrides and
   raw endpoint/port details; Normal mode keeps the flow minimal. */
Item {
    id: root
    objectName: "deployPage"

    property string authMode: "key" // key | password
    property string role: "primary" // primary | worker
    property bool hardenSsh: true
    readonly property bool advanced: typeof app !== "undefined" && app.expertMode
    readonly property bool controllerReady: typeof workerController !== "undefined" &&
                                            workerController.configured
    readonly property bool formValid: hostField.text.trim().length > 0 &&
                                      userField.text.trim().length > 0 &&
                                      (authMode === "key"
                                       ? keyField.text.trim().length > 0
                                       : passField.text.length > 0)
    readonly property bool canDeploy: formValid &&
                                      typeof byoVm !== "undefined" && !byoVm.busy &&
                                      (role !== "worker" || controllerReady)

    function urlToPath(u) {
        var s = u.toString();
        if (s.indexOf("file://") === 0)
            return decodeURIComponent(s.substring(7));
        return s;
    }

    function buildRequest() {
        var req = {
            host: hostField.text.trim(),
            port: advanced ? parseInt(portField.text || "22") : 22,
            username: userField.text.trim(),
            auth: root.authMode,
            key_path: root.authMode === "key" ? keyField.text.trim() : "",
            password: root.authMode === "password" ? passField.text : "",
            role: root.role
        };
        if (root.advanced) {
            req.harden = root.hardenSsh;
            if (nameField.text.trim().length > 0)
                req.name = nameField.text.trim();
            if (instanceField.text.trim().length > 0)
                req.instance = instanceField.text.trim();
            if (publicHostField.text.trim().length > 0)
                req.public_host = publicHostField.text.trim();
            if (deployUserField.text.trim().length > 0)
                req.deploy_user = deployUserField.text.trim();
            req.mode = modeBox.currentIndex === 0 ? "auto"
                      : (modeBox.currentIndex === 1 ? "native" : "container");
            if (httpPortField.text.trim().length > 0)
                req.http_port = parseInt(httpPortField.text);
            if (listenPortField.text.trim().length > 0)
                req.listen_port = parseInt(listenPortField.text);
            if (dhtPortField.text.trim().length > 0)
                req.dht_port = parseInt(dhtPortField.text);
            if (packagePathField.text.trim().length > 0)
                req.package_path = packagePathField.text.trim();
            if (packageUrlField.text.trim().length > 0)
                req.package_url = packageUrlField.text.trim();
        } else {
            // Password access always hardens first; key access reuses the
            // existing admin account/key without changing sshd.
            req.harden = root.authMode === "password";
        }
        return req;
    }

    function startProbe() {
        if (typeof byoVm === "undefined" || byoVm.busy || !root.formValid)
            return;
        var req = root.buildRequest();
        byoVm.probe(req);
    }

    function startDeploy() {
        if (typeof byoVm === "undefined" || !root.canDeploy)
            return;
        var req = root.buildRequest();
        byoVm.deploy(req);
        if (root.authMode === "password")
            passField.text = "";
    }

    function roleSummary() {
        if (root.role === "worker")
            return "Installs a hardened child worker and registers it with your server node controller. No Docker required.";
        return "Installs a Peeria server node (primary/controller functionality) with its own identity. Fresh hosts use native systemd; secondary hosts prefer containers with a native fallback.";
    }

    function probeSummary() {
        var p = byoVm.probeInfo;
        if (!p || Object.keys(p).length === 0)
            return "";
        var text = (p.os_name || p.os_id || "Linux") +
                   (p.os_version ? " " + p.os_version : "") +
                   (p.arch ? " · " + p.arch : "");
        if (p.has_primary)
            text += " · existing Peeria Node detected";
        else
            text += " · fresh host";
        return text;
    }

    function resultRows() {
        var d = typeof byoVm !== "undefined" ? byoVm.lastResult : {};
        if (!d || Object.keys(d).length === 0)
            return [];
        var keys = ["role", "host", "public_host", "deployment", "instance",
                    "http_url", "endpoint", "http_port", "listen_port",
                    "dht_port", "ssh_user", "ssh_key_path", "hardened",
                    "identity_pk", "worker_unit", "name"];
        var rows = [];
        for (var i = 0; i < keys.length; ++i) {
            var k = keys[i];
            if (d[k] !== undefined && d[k] !== "" && d[k] !== null)
                rows.push({ label: k, value: String(d[k]) });
        }
        return rows;
    }

    Component.onCompleted: {
        if (typeof byoVm !== "undefined")
            byoVm.clearResult();
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "Server infrastructure"
        subtitle: "Provision a Peeria server node on your own VM — independent of your app identity"

        Rectangle {
            implicitWidth: modeLabel.implicitWidth + 18
            implicitHeight: 24
            radius: 12
            color: theme.accentSoft
            Text {
                id: modeLabel
                anchors.centerIn: parent
                text: root.advanced ? "Expert mode" : "Normal mode"
                color: theme.accent
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
        }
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
                implicitHeight: connectCol.implicitHeight + 40
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: connectCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 12

                    Text {
                        text: "Connect to your VM"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Create a VM with any provider you like, then enter its address and SSH access. Peeria hardens SSH first (when using password access), installs the server node and verifies it before reporting success."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Text {
                            Layout.preferredWidth: 138
                            text: "VM address"
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: hostField
                            Layout.fillWidth: true
                            placeholderText: "203.0.113.10 or vm.example.com"
                            accessibleName: "VM address or hostname"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Text {
                            Layout.preferredWidth: 138
                            text: "SSH username"
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: userField
                            Layout.fillWidth: true
                            placeholderText: "root"
                            accessibleName: "SSH username"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Text {
                            Layout.preferredWidth: 138
                            text: "SSH port"
                            visible: root.advanced
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: portField
                            visible: root.advanced
                            Layout.preferredWidth: 96
                            text: "22"
                            validator: IntValidator { bottom: 1; top: 65535 }
                            accessibleName: "SSH port"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Text {
                            Layout.preferredWidth: 138
                            text: "Access"
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        ComboBox {
                            id: authBox
                            Layout.preferredWidth: 190
                            model: ["SSH key", "Password (one-time)"]
                            currentIndex: root.authMode === "key" ? 0 : 1
                            Accessible.name: "SSH access method"
                            onActivated: function(index) {
                                root.authMode = index === 0 ? "key" : "password";
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.authMode === "key"
                        Text {
                            Layout.preferredWidth: 138
                            text: "Private key"
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: keyField
                            Layout.fillWidth: true
                            text: "~/.ssh/id_ed25519"
                            placeholderText: "~/.ssh/id_ed25519"
                            accessibleName: "SSH private key file"
                        }
                        AppButton {
                            text: "Choose…"
                            iconName: "folder"
                            small: true
                            onClicked: keyDialog.open()
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: root.authMode === "password"
                        Text {
                            Layout.preferredWidth: 138
                            text: "Password"
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: passField
                            Layout.fillWidth: true
                            placeholderText: "One-time SSH password"
                            echoMode: TextInput.Password
                            accessibleName: "One-time SSH password"
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: root.authMode === "password"
                        text: "Used once to add a Peeria access key and harden SSH. It is never saved, logged or sent to the primary server."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Text {
                            Layout.preferredWidth: 138
                            text: "Server role"
                            color: theme.textMuted
                            font.pixelSize: 12
                        }
                        AppButton {
                            text: "Server node"
                            iconName: "network"
                            small: true
                            variant: root.role === "primary" ? "primary" : "secondary"
                            accessibleName: "Install as server node"
                            onClicked: root.role = "primary"
                        }
                        AppButton {
                            text: "Child worker"
                            iconName: "plus"
                            small: true
                            variant: root.role === "worker" ? "primary" : "secondary"
                            accessibleName: "Install as child worker"
                            onClicked: root.role = "worker"
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: root.roleSummary()
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: root.role === "worker" && !root.controllerReady
                        text: "Connect to a server node first (Expert mode → Child nodes), or provision a server node before adding child workers."
                        color: theme.amber
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "A server node has its own identity. Provisioning it does not replace your identity on this device; moving an existing identity to a dedicated server requires explicit migration (planned)."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Check VM"
                            iconName: "search"
                            small: true
                            enabled: root.formValid && typeof byoVm !== "undefined" &&
                                     !byoVm.busy
                            onClicked: root.startProbe()
                        }
                        AppButton {
                            text: typeof byoVm !== "undefined" && byoVm.busy
                                  ? "Working…" : "Deploy Peeria"
                            iconName: "download"
                            variant: "primary"
                            small: true
                            enabled: root.canDeploy
                            onClicked: root.startDeploy()
                        }
                        AppButton {
                            text: "Cancel"
                            iconName: "close"
                            small: true
                            visible: typeof byoVm !== "undefined" && byoVm.busy
                            onClicked: byoVm.cancel()
                        }
                        Item { Layout.fillWidth: true }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        visible: typeof byoVm !== "undefined" &&
                                 (byoVm.statusMessage.length > 0 || byoVm.busy)
                        implicitHeight: statusCol.implicitHeight + 20
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border
                        ColumnLayout {
                            id: statusCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 5
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Rectangle {
                                    width: 8
                                    height: 8
                                    radius: 4
                                    color: byoVm.error.length > 0 ? theme.red : theme.accent
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: (byoVm.step.length > 0 ? byoVm.step + " — " : "") +
                                          byoVm.statusMessage
                                    color: theme.text
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                    Accessible.role: Accessible.StaticText
                                    Accessible.name: text
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: typeof byoVm !== "undefined" &&
                                         byoVm.error.length > 0
                                text: byoVm.error
                                color: theme.red
                                font.pixelSize: 11
                                wrapMode: Text.Wrap
                            }
                            Repeater {
                                model: root.advanced && typeof byoVm !== "undefined"
                                       ? byoVm.progressLog.slice(-8) : []
                                delegate: Text {
                                    Layout.fillWidth: true
                                    text: "· " + modelData
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                    font.family: "monospace"
                                    elide: Text.ElideRight
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        visible: typeof byoVm !== "undefined" &&
                                 Object.keys(byoVm.probeInfo).length > 0
                        implicitHeight: probeCol.implicitHeight + 20
                        radius: 10
                        color: theme.surfaceAlt
                        border.width: 1
                        border.color: theme.border
                        ColumnLayout {
                            id: probeCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 5
                            Text {
                                text: "VM check"
                                color: theme.text
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.fillWidth: true
                                text: root.probeSummary()
                                color: theme.text
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: root.advanced
                                text: "uid " + byoVm.probeInfo.uid +
                                      " · sudo " + (byoVm.probeInfo.sudo_nopasswd ? "ready" : "not passwordless") +
                                      " · systemd " + (byoVm.probeInfo.has_systemd ? "yes" : "no") +
                                      " · docker " + (byoVm.probeInfo.has_docker ? "yes" : "no") +
                                      " · recommended mode " + (byoVm.probeInfo.recommended_mode || "auto")
                                color: theme.textMuted
                                font.pixelSize: 11
                                wrapMode: Text.Wrap
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                visible: root.advanced
                implicitHeight: advancedCol.implicitHeight + 40
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: advancedCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 10

                    Text {
                        text: "Deployment overrides (Expert)"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Optional advanced controls. Defaults follow Peeria's native-first/container-first policy and auto-select free ports."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Mode"; color: theme.textMuted; font.pixelSize: 12 }
                        ComboBox {
                            id: modeBox
                            Layout.preferredWidth: 230
                            model: ["auto (recommended)", "native systemd", "container"]
                            Accessible.name: "Deployment mode override"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Display name"; color: theme.textMuted; font.pixelSize: 12 }
                        AppTextField {
                            id: nameField
                            Layout.fillWidth: true
                            placeholderText: "Peeria Node"
                            accessibleName: "Node display name"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Instance override"; color: theme.textMuted; font.pixelSize: 12 }
                        AppTextField {
                            id: instanceField
                            Layout.fillWidth: true
                            placeholderText: "auto (peeria-node / peeria-node-2)"
                            accessibleName: "Instance name override"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Public host override"; color: theme.textMuted; font.pixelSize: 12 }
                        AppTextField {
                            id: publicHostField
                            Layout.fillWidth: true
                            placeholderText: "defaults to VM address"
                            accessibleName: "Public host override"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Deploy user"; color: theme.textMuted; font.pixelSize: 12 }
                        AppTextField {
                            id: deployUserField
                            Layout.fillWidth: true
                            placeholderText: "deploy"
                            accessibleName: "Hardening deploy user"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: root.hardenSsh
                            accessibleName: "Harden SSH and disable password and root login"
                            onToggled: function(value) { root.hardenSsh = value; }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "Harden SSH first (key-only login, no root/password SSH; create or update the deploy user)"
                            color: theme.text
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Ports (optional)"; color: theme.textMuted; font.pixelSize: 12 }
                        AppTextField {
                            id: httpPortField
                            Layout.preferredWidth: 100
                            placeholderText: "HTTP"
                            validator: IntValidator { bottom: 1; top: 65535 }
                            accessibleName: "HTTP port override"
                        }
                        AppTextField {
                            id: listenPortField
                            Layout.preferredWidth: 100
                            placeholderText: "P2P"
                            validator: IntValidator { bottom: 1; top: 65535 }
                            accessibleName: "Peer listen port override"
                        }
                        AppTextField {
                            id: dhtPortField
                            Layout.preferredWidth: 100
                            placeholderText: "DHT/UDP"
                            validator: IntValidator { bottom: 1; top: 65535 }
                            accessibleName: "DHT port override"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Package .deb path"; color: theme.textMuted; font.pixelSize: 12 }
                        AppTextField {
                            id: packagePathField
                            Layout.fillWidth: true
                            placeholderText: "auto-detected (dist/peeria-node_*.deb)"
                            accessibleName: "Local Node package path"
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text { Layout.preferredWidth: 150; text: "Package URL"; color: theme.textMuted; font.pixelSize: 12 }
                        AppTextField {
                            id: packageUrlField
                            Layout.fillWidth: true
                            placeholderText: "https://…/peeria-node.deb (optional)"
                            accessibleName: "Remote Node package URL"
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                visible: typeof byoVm !== "undefined" &&
                         Object.keys(byoVm.lastResult).length > 0
                implicitHeight: resultCol.implicitHeight + 40
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: resultCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Rectangle {
                            width: 26
                            height: 26
                            radius: 13
                            color: theme.accentSoft
                            Icon {
                                anchors.centerIn: parent
                                name: "check"
                                size: 15
                                color: theme.accent
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: byoVm.lastResult.role === "worker"
                                  ? "Child worker installed"
                                  : "Server node installed"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: byoVm.lastResult.role === "worker"
                              ? "The hardened worker is installed and is being registered with your server node. " +
                                (typeof workerController !== "undefined"
                                 ? workerController.statusMessage : "")
                              : "The server node is healthy and connected to this app as the controller. It keeps its own identity; your identity on this device is unchanged."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: byoVm.lastResult.hardened === true
                        text: "SSH is key-only for user '" +
                              String(byoVm.lastResult.ssh_user || "deploy") +
                              "'. To connect manually later, use that username with the private key at " +
                              String(byoVm.lastResult.ssh_key_path || "~/.peeria/byo_vm_ed25519") +
                              ". If the first login used only a password, no previous root key existed to migrate; use this key after hardening."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                    Repeater {
                        model: root.advanced ? root.resultRows() : []
                        delegate: RowLayout {
                            Layout.fillWidth: true
                            spacing: 12
                            Text {
                                Layout.preferredWidth: 130
                                text: modelData.label
                                color: theme.textMuted
                                font.pixelSize: 11
                            }
                            Text {
                                Layout.fillWidth: true
                                text: modelData.value
                                color: theme.text
                                font.pixelSize: 11
                                font.family: "monospace"
                                wrapMode: Text.Wrap
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        visible: root.role === "worker" &&
                                 typeof workerController !== "undefined" &&
                                 workerController.lastJob &&
                                 workerController.lastJob.id !== undefined
                        Text {
                            Layout.fillWidth: true
                            text: "Registration job " + (workerController.lastJob.id || "") +
                                  " · " + (workerController.lastJob.status || "")
                            color: theme.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.Wrap
                        }
                    }
                    AppButton {
                        text: "Set up another server"
                        small: true
                        onClicked: {
                            if (typeof byoVm !== "undefined")
                                byoVm.clearResult();
                        }
                    }
                }
            }

            Text {
                Layout.fillWidth: true
                visible: !root.advanced
                text: "Switch to Expert mode in Settings for server-node controller details, raw endpoints and ports, deployment overrides, logs and diagnostics."
                color: theme.textMuted
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
        }
    }

    FileDialog {
        id: keyDialog
        title: "Choose SSH private key"
        fileMode: FileDialog.OpenFile
        onAccepted: {
            keyField.text = root.urlToPath(selectedFile);
        }
    }
}
