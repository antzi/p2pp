import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

/* Parent-app view for deploying and managing child Peeria Node workers.
   Talks to the persistent controller on a primary Peeria Node; provider
   credentials stay on that controller and never enter the QML layer. */
Item {
    id: root
    objectName: "nodesPage"

    property string pendingRemoveId: ""
    property bool draftAutoScale: false

    function reload() {
        if (typeof workerController === "undefined")
            return;
        workerController.refresh();
        workerController.loadAudit();
    }

    function instanceCount() {
        if (typeof workerController === "undefined")
            return 0;
        return workerController.instances.length;
    }

    Component.onCompleted: {
        if (typeof workerController === "undefined")
            return;
        urlField.text = workerController.url;
        tokenField.text = workerController.token;
        root.draftAutoScale = workerController.autoScale;
        root.reload();
    }

    Connections {
        target: typeof workerController !== "undefined" ? workerController : null
        function onConnectionChanged() {
            if (!urlField.activeFocus)
                urlField.text = workerController.url;
            if (!tokenField.activeFocus)
                tokenField.text = workerController.token;
            root.draftAutoScale = workerController.autoScale;
        }
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        title: "Child nodes"
        subtitle: "Manage server nodes and child workers — infrastructure only, independent of your app identity"

        AppButton {
            text: "Refresh"
            iconName: "refresh"
            small: true
            onClicked: root.reload()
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
                    spacing: 10

                    Text {
                        text: "Server node controller"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "The controller API runs on a Peeria Node server with primary/controller functionality. Provider commands and cloud credentials stay there; this app only sends authenticated worker-management requests. Managing this controller does not change your identity anchor."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppTextField {
                            id: urlField
                            Layout.fillWidth: true
                            placeholderText: "http://127.0.0.1:8787"
                            accessibleName: "Server node controller URL"
                        }
                        AppTextField {
                            id: tokenField
                            Layout.preferredWidth: 240
                            placeholderText: "API token"
                            echoMode: TextInput.Password
                            accessibleName: "Server node API token"
                        }
                        AppButton {
                            text: "Save & connect"
                            iconName: "check"
                            variant: "primary"
                            small: true
                            onClicked: {
                                if (typeof workerController !== "undefined")
                                    workerController.setConnection(urlField.text, tokenField.text);
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: typeof workerController !== "undefined" &&
                                 workerController.statusMessage.length > 0
                        text: typeof workerController !== "undefined"
                              ? (workerController.busy ? "Working… " : "") +
                                workerController.statusMessage : ""
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: deployCol.implicitHeight + 40
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: deployCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 10

                    Text {
                        text: "Deploy a worker"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Provision new child nodes through a configured provider command. Cloud-init installs and hardens new VPS workers before node enrollment; use a dry run to validate configuration without provisioning."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        ComboBox {
                            id: providerBox
                            Layout.preferredWidth: 210
                            model: typeof workerController !== "undefined"
                                   ? workerController.providers.map(function(p) {
                                         return p.id;
                                     }) : []
                            Accessible.name: "Worker provider"
                        }
                        AppTextField {
                            id: countField
                            Layout.preferredWidth: 100
                            text: "1"
                            validator: IntValidator { bottom: 1; top: 32 }
                            accessibleName: "Worker count"
                        }
                        AppButton {
                            text: "Deploy"
                            iconName: "plus"
                            variant: "primary"
                            small: true
                            enabled: typeof workerController !== "undefined" &&
                                     providerBox.currentText.length > 0
                            onClicked: workerController.deploy(
                                providerBox.currentText,
                                parseInt(countField.text || "1"), false)
                        }
                        AppButton {
                            text: "Dry run"
                            small: true
                            enabled: typeof workerController !== "undefined" &&
                                     providerBox.currentText.length > 0
                            onClicked: workerController.deploy(
                                providerBox.currentText,
                                parseInt(countField.text || "1"), true)
                        }
                        Item { Layout.fillWidth: true }
                    }
                    Text {
                        Layout.fillWidth: true
                        visible: typeof workerController !== "undefined" &&
                                 !!workerController.lastJob &&
                                 Object.keys(workerController.lastJob).length > 0
                        text: typeof workerController !== "undefined"
                              ? "Last job " + (workerController.lastJob.id || "") +
                                " · " + (workerController.lastJob.action || "") +
                                " · " + (workerController.lastJob.status || "") +
                                ((workerController.lastJob.error || "").length > 0
                                 ? " · " + workerController.lastJob.error : "")
                              : ""
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: scaleCol.implicitHeight + 40
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: scaleCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 10

                    Text {
                        text: "Pool size & auto-scaling"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text {
                            text: "Managed workers: " + root.instanceCount()
                            color: theme.text
                            font.pixelSize: 13
                        }
                        Item { Layout.fillWidth: true }
                        Text {
                            visible: typeof workerController !== "undefined"
                            text: typeof workerController !== "undefined"
                                  ? "auto-scale bounds " + workerController.minWorkers +
                                    "–" + workerController.maxWorkers +
                                    " · " + workerController.collectionsPerWorker +
                                    " collection(s)/worker"
                                  : ""
                            color: theme.textMuted
                            font.pixelSize: 11
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: root.draftAutoScale
                            accessibleName: "Enable automatic worker scaling"
                            onToggled: function(value) { root.draftAutoScale = value; }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: "Auto-scale from catalog collection load"
                            color: theme.text
                            font.pixelSize: 13
                        }
                        AppTextField {
                            Layout.preferredWidth: 90
                            id: targetField
                            text: root.instanceCount().toString()
                            enabled: !root.draftAutoScale
                            validator: IntValidator { bottom: 0; top: 64 }
                            accessibleName: "Target worker count"
                        }
                        AppButton {
                            text: root.draftAutoScale ? "Apply auto-scale" : "Apply target count"
                            small: true
                            variant: "primary"
                            onClicked: {
                                if (typeof workerController === "undefined")
                                    return;
                                if (root.draftAutoScale)
                                    workerController.scaleTo(-1, true);
                                else
                                    workerController.scaleTo(
                                        parseInt(targetField.text || "0"), false);
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: nodesCol.implicitHeight + 40
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: nodesCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 10

                    Text {
                        text: "Managed instances"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        visible: root.instanceCount() === 0
                        Layout.fillWidth: true
                        text: "No managed child nodes yet. Connect a server node controller and deploy a worker above."
                        color: theme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        model: typeof workerController !== "undefined"
                               ? workerController.instances : []
                        delegate: Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: instCol.implicitHeight + 28
                            radius: 11
                            color: theme.surfaceAlt
                            border.width: 1
                            border.color: theme.border

                            ColumnLayout {
                                id: instCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 14
                                spacing: 5

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Text {
                                        text: modelData.id || ""
                                        color: theme.text
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                    }
                                    Rectangle {
                                        implicitWidth: stateLabel.implicitWidth + 14
                                        implicitHeight: 20
                                        radius: 10
                                        color: theme.accentSoft
                                        Text {
                                            id: stateLabel
                                            anchors.centerIn: parent
                                            text: modelData.state || "unknown"
                                            color: theme.accent
                                            font.pixelSize: 10
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: (modelData.provider || "") +
                                              ((modelData.placement_provider || "").length > 0 &&
                                               modelData.placement_provider !== modelData.provider
                                               ? " / " + modelData.placement_provider : "") +
                                              ((modelData.host || "").length > 0
                                               ? " · " + modelData.host : "") +
                                              ((modelData.region || "").length > 0
                                               ? " · " + modelData.region : "")
                                        color: theme.textMuted
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                    }
                                    AppButton {
                                        text: "Drain"
                                        small: true
                                        enabled: (modelData.state || "") !== "draining"
                                        onClicked: workerController.drainInstance(modelData.id || "")
                                    }
                                    AppButton {
                                        text: root.pendingRemoveId === modelData.id
                                              ? "Confirm remove" : "Remove"
                                        small: true
                                        variant: "danger"
                                        onClicked: {
                                            if (root.pendingRemoveId === modelData.id) {
                                                root.pendingRemoveId = "";
                                                workerController.removeInstance(modelData.id || "");
                                            } else {
                                                root.pendingRemoveId = modelData.id || "";
                                            }
                                        }
                                    }
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: "endpoint " + (modelData.endpoint || "") +
                                          (modelData.http_url ? " · API " + modelData.http_url : "")
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                    font.family: "monospace"
                                    elide: Text.ElideMiddle
                                }
                                Text {
                                    Layout.fillWidth: true
                                    visible: (modelData.assigned_collections || []).length > 0
                                    text: "assigned: " +
                                          (modelData.assigned_collections || []).join(", ")
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                }
                                Text {
                                    Layout.fillWidth: true
                                    visible: modelData.provider === "byo-vm"
                                    text: "BYO VM worker — Remove detaches it from the pool; the VM is not deleted."
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                    wrapMode: Text.Wrap
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: auditCol.implicitHeight + 40
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: auditCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 20
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        Text {
                            Layout.fillWidth: true
                            text: "Controller audit"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        AppButton {
                            text: "Refresh audit"
                            small: true
                            onClicked: workerController.loadAudit()
                        }
                    }
                    Text {
                        visible: typeof workerController !== "undefined" &&
                                 workerController.auditEvents.length === 0
                        text: "No audit events loaded."
                        color: theme.textMuted
                        font.pixelSize: 12
                    }
                    Repeater {
                        model: typeof workerController !== "undefined"
                               ? workerController.auditEvents.slice(0, 40) : []
                        delegate: Text {
                            Layout.fillWidth: true
                            text: JSON.stringify(modelData)
                            color: theme.textMuted
                            font.pixelSize: 10
                            font.family: "monospace"
                            elide: Text.ElideRight
                        }
                    }
                }
            }
        }
    }
}
