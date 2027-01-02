import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "../components"
import "../dialogs"

Item {
    id: root
    objectName: "settingsPage"

    property bool draftEnabled: false
    property string draftFolder: ""
    property bool draftRecursive: false
    property bool dirty: false
    property string liveStorageDraft: "512"
    property string liveEventsDraft: "16"
    property bool aiEnabledDraft: false
    property bool aiAllowRemoteDraft: false
    property string aiEndpointDraft: ""
    property string aiModelDraft: ""
    property string aiTimeoutDraft: "30000"
    property string aiMaxOutputDraft: "512"
    property string aiMaxContextDraft: "12000"
    property string aiRateDraft: "20"
    property string aiMaxHistoryDraft: "20"
    property string aiTemperatureDraft: "0.2"
    property string aiTopPDraft: "1.0"
    property string aiSystemPromptDraft: ""
    readonly property var aiProviderPresetLabels: [
        "Provider preset…",
        "Ollama (localhost:11434)",
        "llama.cpp (localhost:8080)",
        "LM Studio (localhost:1234)",
        "vLLM (localhost:8000)"
    ]
    readonly property var aiProviderPresetUrls: [
        "",
        "http://127.0.0.1:11434/v1",
        "http://127.0.0.1:8080/v1",
        "http://127.0.0.1:1234/v1",
        "http://127.0.0.1:8000/v1"
    ]
    readonly property var policyNames: ["Anyone", "Nobody", "Followers", "Following", "Followers + Following", "Friends"]
    readonly property var policyValues: ["anyone", "nobody", "followers", "following", "followers+following", "friends"]
    readonly property var channelCacheValues: [50, 100, 200, 500]
    readonly property var policyDescriptions: [
        "Anyone can start a direct conversation or comment.",
        "No one is automatically allowed; message requests still arrive unless blocked.",
        "People who added you as a contact.",
        "People you added as a contact.",
        "Union of Followers and Following.",
        "Mutual contacts only."
    ]
    property var storage: ({})
    property var moderationAuditItems: []
    property string logText: ""
    readonly property bool mobilePlatform: Qt.platform.os === "android" ||
                                           Qt.platform.os === "ios"
    readonly property bool narrow: width < 760 || root.mobilePlatform
    readonly property var retentionOverrides: {
        var out = [];
        try {
            var parsed = JSON.parse(app.retentionSettingsJson || "{}");
            var scopes = [["post", parsed.post_overrides || {}],
                          ["author", parsed.author_overrides || {}]];
            for (var si = 0; si < scopes.length; si++) {
                var scope = scopes[si][0];
                var map = scopes[si][1];
                var ids = Object.keys(map);
                for (var i = 0; i < ids.length; i++)
                    out.push({ scope: scope, id: ids[i], value: map[ids[i]] });
            }
        } catch (e) {
            return [];
        }
        return out;
    }
    readonly property var retentionConflicts: {
        try {
            var parsed = JSON.parse(app.retentionSettingsJson || "{}");
            return Array.isArray(parsed.conflicts) ? parsed.conflicts : [];
        } catch (e) {
            return [];
        }
    }
    readonly property var retentionInventory: {
        try {
            return JSON.parse(app.retentionInventoryJson || "{}");
        } catch (e) {
            return {};
        }
    }
    readonly property var retentionRoleNames: [
        "Archive (always-on)",
        "Opportunistic desktop",
        "Limited storage"
    ]
    readonly property var retentionRoleValues: [
        "archive", "opportunistic", "limited"
    ]
    property string retScopeDraft: "post"
    property bool retPinDraft: false
    property bool retStopDraft: false
    property int retAutoFetchDraft: 0
    property string retPriorityDraft: ""
    property string retTtlDraft: ""
    property string retExpiresDraft: ""
    readonly property var retTierDefs: [
        { key: "own", label: "Own posts" },
        { key: "endorsed_contact", label: "Endorsed contact" },
        { key: "regular_contact", label: "Regular contact" },
        { key: "shared_by_endorsed", label: "Shared by endorsed contact" },
        { key: "shared_by_regular", label: "Shared by regular contact" },
        { key: "unknown", label: "Unknown / other" }
    ]
    readonly property var retEngagementDefs: [
        { key: "shared", label: "Shared by me" },
        { key: "commented", label: "Commented by me" },
        { key: "comment_attachment", label: "Comment attachment (explicit load only)" },
        { key: "positive_reaction", label: "Positive content reaction" },
        { key: "positive_assessment", label: "Positive post assessment" },
        { key: "negative_assessment", label: "Negative post assessment" }
    ]
    property var retTierDrafts: []
    property var retEngagementDrafts: []
    property string retPolicyJsonText: "{}"
    property bool retPolicyAutoShare: true
    property bool retPolicyAutoComment: true
    property bool retPolicyAutoReaction: true
    property bool retPolicyNegativeNeutral: true
    property bool retPolicyPeerReview: false
    property string retPolicyThresholdDraft: "2"
    property string retPolicyFreshnessDraft: "1800"
    property string retPolicyHysteresisDraft: "21600"
    property string retPolicyJitterDraft: "10"

    function policyIndex(name) {
        var idx = root.policyValues.indexOf(String(name || ""));
        return idx < 0 ? 0 : idx;
    }

    function channelCacheIndex(value) {
        var idx = root.channelCacheValues.indexOf(Number(value || 100));
        return idx < 0 ? 1 : idx;
    }

    function shortRetentionId(id) {
        var s = String(id || "");
        return s.length > 14 ? s.substring(0, 10) + "…" : s;
    }

    function retHas(obj, key) {
        return obj && Object.prototype.hasOwnProperty.call(obj, key);
    }

    function retentionRoleIndex(role) {
        var idx = root.retentionRoleValues.indexOf(String(role || ""));
        return idx < 0 ? 1 : idx;
    }

    function retentionInventorySummary() {
        var inv = root.retentionInventory || {};
        var local = inv.local || {};
        var agg = inv.aggregate || {};
        var role = local.role || app.retentionRole || "opportunistic";
        var quota = Number(agg.quota_bytes || 0);
        return "Role: " + role + " · " + Number(agg.device_count || 1) +
                " owned device(s) · used " + root.formatBytes(Number(agg.used_bytes || 0)) +
                (quota > 0 ? " / " + root.formatBytes(quota) : " / unlimited") +
                " · " + Number(agg.complete_collections || 0) + " complete, " +
                Number(agg.partial_collections || 0) + " partial, " +
                Number(agg.protected_collections || 0) + " protected";
    }

    function formatRetentionExpires(sec) {
        var n = Number(sec || 0);
        if (!isFinite(n) || n <= 0)
            return "0";
        var d = new Date(n * 1000);
        function p(v) { return v < 10 ? "0" + v : String(v); }
        return d.getFullYear() + "-" + p(d.getMonth() + 1) + "-" +
                p(d.getDate()) + " " + p(d.getHours()) + ":" + p(d.getMinutes());
    }

    function parseRetentionExpires(raw) {
        var s = String(raw || "").trim();
        if (s.length === 0)
            return null;
        if (/^-?\d+$/.test(s))
            return parseInt(s, 10);
        var m = s.match(/^(\d{4})-(\d{2})-(\d{2})[ T](\d{2}):(\d{2})$/);
        if (!m)
            return NaN;
        var d = new Date(Number(m[1]), Number(m[2]) - 1, Number(m[3]),
                         Number(m[4]), Number(m[5]), 0, 0);
        if (isNaN(d.getTime()))
            return NaN;
        return Math.floor(d.getTime() / 1000);
    }

    function formatRetentionOverride(value) {
        var v = value || {};
        var parts = [];
        if (v.pin) parts.push("pin");
        if (v.stop_seeding) parts.push("stop seeding");
        if (root.retHas(v, "priority"))
            parts.push("priority " + v.priority);
        if (root.retHas(v, "auto_fetch"))
            parts.push("auto-fetch " + (v.auto_fetch ? "on" : "off"));
        if (root.retHas(v, "ttl_seconds"))
            parts.push("TTL " + v.ttl_seconds + "s");
        if (root.retHas(v, "expires_at"))
            parts.push("expires " + root.formatRetentionExpires(v.expires_at));
        return parts.length > 0 ? parts.join(" · ") : "(empty)";
    }

    function formatRetentionOverrideJson(raw) {
        var s = String(raw || "").trim();
        if (s.length === 0)
            return "(none)";
        try {
            return root.formatRetentionOverride(JSON.parse(s));
        } catch (e) {
            return s;
        }
    }

    function formatRetentionConflict(c) {
        if (!c)
            return "";
        var scope = c.scope === "author" ? "Author" : "Post";
        return scope + " " + root.shortRetentionId(c.id) +
                " · local: " + root.formatRetentionOverrideJson(c.local_value) +
                " · remote: " + root.formatRetentionOverrideJson(c.remote_value) +
                " · " + (c.kept_remote ? "remote value kept"
                                       : "local value kept");
    }

    function retentionPolicyObject() {
        try {
            var parsed = JSON.parse(app.retentionSettingsJson || "{}") || {};
            return parsed.policy && typeof parsed.policy === "object"
                    ? parsed.policy : {};
        } catch (e) {
            return {};
        }
    }

    function loadRetentionPolicyDraft() {
        var p = root.retentionPolicyObject();
        var tiers = p.tiers || {};
        var tierList = [];
        for (var ti = 0; ti < root.retTierDefs.length; ti++) {
            var td = root.retTierDefs[ti];
            var t = tiers[td.key] || {};
            tierList.push({
                key: td.key,
                label: td.label,
                ttl: t.ttl_seconds !== undefined ? String(t.ttl_seconds) : "0",
                priority: t.priority !== undefined ? String(t.priority) : "0",
                replicas: t.min_complete_replicas !== undefined
                          ? String(t.min_complete_replicas) : "0",
                protectedTier: !!t.protected_tier,
                autoFetch: !!t.auto_fetch
            });
        }
        root.retTierDrafts = tierList;
        var engagementList = [];
        for (var ei = 0; ei < root.retEngagementDefs.length; ei++) {
            var ed = root.retEngagementDefs[ei];
            engagementList.push({
                key: ed.key,
                label: ed.label,
                ttl: p[ed.key + "_retention_seconds"] !== undefined
                     ? String(p[ed.key + "_retention_seconds"]) : "0",
                priority: p[ed.key + "_priority"] !== undefined
                          ? String(p[ed.key + "_priority"]) : "0"
            });
        }
        root.retEngagementDrafts = engagementList;
        root.retPolicyAutoShare = p.auto_fetch_on_share !== false;
        root.retPolicyAutoComment = p.auto_fetch_on_comment !== false;
        root.retPolicyAutoReaction = p.auto_fetch_on_positive_reaction !== false;
        root.retPolicyNegativeNeutral = p.negative_content_reaction_neutral !== false;
        root.retPolicyPeerReview = !!p.peer_review_in_retention;
        root.retPolicyThresholdDraft = String(
            p.peer_review_negative_threshold !== undefined
            ? p.peer_review_negative_threshold : 2);
        root.retPolicyFreshnessDraft = String(
            p.availability_freshness_seconds !== undefined
            ? p.availability_freshness_seconds : 1800);
        root.retPolicyHysteresisDraft = String(
            p.availability_hysteresis_seconds !== undefined
            ? p.availability_hysteresis_seconds : 21600);
        root.retPolicyJitterDraft = String(
            p.availability_jitter_percent !== undefined
            ? p.availability_jitter_percent : 10);
        root.retPolicyJsonText = JSON.stringify(p, null, 2);
    }

    function updateRetEngagementDraft(index, field, value) {
        var list = root.retEngagementDrafts.slice();
        var item = list[index];
        if (!item)
            return;
        var updated = {
            key: item.key,
            label: item.label,
            ttl: item.ttl,
            priority: item.priority
        };
        updated[field] = value;
        list[index] = updated;
        root.retEngagementDrafts = list;
    }

    function updateRetTierDraft(index, field, value) {
        var list = root.retTierDrafts.slice();
        var item = list[index];
        if (!item)
            return;
        var updated = {
            key: item.key,
            label: item.label,
            ttl: item.ttl,
            priority: item.priority,
            replicas: item.replicas,
            protectedTier: item.protectedTier,
            autoFetch: item.autoFetch
        };
        updated[field] = value;
        list[index] = updated;
        root.retTierDrafts = list;
    }

    function retPolicyInt(raw, label, min, max, allowNegative) {
        var s = String(raw || "").trim();
        if (!/^-?\d+$/.test(s))
            throw new Error(label + " must be an integer");
        var value = parseInt(s, 10);
        if (!allowNegative && value < min)
            throw new Error(label + " must be >= " + min);
        if (max !== null && value > max)
            throw new Error(label + " must be <= " + max);
        return value;
    }

    function saveRetentionPolicyStructured() {
        var payload = {
            auto_fetch_on_share: root.retPolicyAutoShare,
            auto_fetch_on_comment: root.retPolicyAutoComment,
            auto_fetch_on_positive_reaction: root.retPolicyAutoReaction,
            negative_content_reaction_neutral: root.retPolicyNegativeNeutral,
            peer_review_in_retention: root.retPolicyPeerReview,
            tiers: {}
        };
        try {
            payload.peer_review_negative_threshold = root.retPolicyInt(
                root.retPolicyThresholdDraft, "Peer review threshold", 1, 100, false);
            payload.availability_freshness_seconds = root.retPolicyInt(
                root.retPolicyFreshnessDraft, "Availability freshness", 0, null, false);
            payload.availability_hysteresis_seconds = root.retPolicyInt(
                root.retPolicyHysteresisDraft, "Availability hysteresis", 0, null, false);
            payload.availability_jitter_percent = root.retPolicyInt(
                root.retPolicyJitterDraft, "Availability jitter", 0, 50, false);
            for (var ei = 0; ei < root.retEngagementDrafts.length; ei++) {
                var e = root.retEngagementDrafts[ei];
                payload[e.key + "_retention_seconds"] = root.retPolicyInt(
                    e.ttl, e.label + " TTL", 0, null, false);
                payload[e.key + "_priority"] = root.retPolicyInt(
                    e.priority, e.label + " priority", 0, null, true);
            }
            for (var ti = 0; ti < root.retTierDrafts.length; ti++) {
                var t = root.retTierDrafts[ti];
                payload.tiers[t.key] = {
                    ttl_seconds: root.retPolicyInt(
                        t.ttl, t.label + " TTL", 0, null, false),
                    priority: root.retPolicyInt(
                        t.priority, t.label + " priority", 0, null, true),
                    min_complete_replicas: root.retPolicyInt(
                        t.replicas, t.label + " min replicas", 0, null, false),
                    protected_tier: !!t.protectedTier,
                    auto_fetch: !!t.autoFetch
                };
            }
        } catch (e) {
            app.showToast(String(e.message || e));
            return;
        }
        app.saveRetentionPolicyJson(JSON.stringify(payload));
    }

    function saveRetentionPolicyJsonText() {
        var raw = retentionPolicyArea.text.trim();
        try {
            var parsed = JSON.parse(raw);
            if (parsed && parsed.policy && typeof parsed.policy === "object")
                parsed = parsed.policy;
            app.saveRetentionPolicyJson(JSON.stringify(parsed));
        } catch (e) {
            app.showToast("Invalid retention policy JSON");
        }
    }

    function loadRetentionOverrideForm(value, scope, id) {
        var v = value || {};
        root.retScopeDraft = scope === "author" ? "author" : "post";
        retentionIdField.text = id || "";
        root.retPinDraft = !!v.pin;
        root.retStopDraft = !!v.stop_seeding;
        if (root.retHas(v, "auto_fetch"))
            root.retAutoFetchDraft = v.auto_fetch ? 1 : 2;
        else
            root.retAutoFetchDraft = 0;
        root.retPriorityDraft = root.retHas(v, "priority")
                ? String(v.priority) : "";
        root.retTtlDraft = root.retHas(v, "ttl_seconds")
                ? String(v.ttl_seconds) : "";
        root.retExpiresDraft = root.retHas(v, "expires_at")
                ? root.formatRetentionExpires(v.expires_at) : "";
    }

    function clearRetentionOverrideForm() {
        root.retScopeDraft = "post";
        retentionIdField.text = "";
        root.retPinDraft = false;
        root.retStopDraft = false;
        root.retAutoFetchDraft = 0;
        root.retPriorityDraft = "";
        root.retTtlDraft = "";
        root.retExpiresDraft = "";
    }

    function saveRetentionOverrideForm() {
        var id = retentionIdField.text.trim().toLowerCase();
        if (!/^[0-9a-f]{64}$/.test(id)) {
            app.showToast("Override ID must be 64 hexadecimal characters");
            return;
        }
        var payload = { replace: true };
        if (root.retPinDraft)
            payload.pin = true;
        if (root.retStopDraft)
            payload.stop_seeding = true;
        if (root.retAutoFetchDraft === 1)
            payload.auto_fetch = true;
        else if (root.retAutoFetchDraft === 2)
            payload.auto_fetch = false;
        var pri = String(root.retPriorityDraft || "").trim();
        if (pri.length > 0) {
            if (!/^-?\d+$/.test(pri)) {
                app.showToast("Priority must be an integer");
                return;
            }
            payload.priority = parseInt(pri, 10);
        }
        var ttl = String(root.retTtlDraft || "").trim();
        if (ttl.length > 0) {
            if (!/^\d+$/.test(ttl)) {
                app.showToast("TTL seconds must be a non-negative integer");
                return;
            }
            payload.ttl_seconds = parseInt(ttl, 10);
        }
        var exp = root.parseRetentionExpires(root.retExpiresDraft);
        if (exp !== null) {
            if (isNaN(exp)) {
                app.showToast("Expiry must be YYYY-MM-DD HH:MM or Unix seconds");
                return;
            }
            payload.expires_at = exp;
        }
        app.saveRetentionOverrideJson(root.retScopeDraft, id,
                                      JSON.stringify(payload));
    }

    function clearRetentionOverrideFromForm() {
        var id = retentionIdField.text.trim().toLowerCase();
        if (!/^[0-9a-f]{64}$/.test(id)) {
            app.showToast("Override ID must be 64 hexadecimal characters");
            return;
        }
        app.saveRetentionOverrideJson(root.retScopeDraft, id, "{\"clear\":true}");
    }

    function formatBytes(value) {
        var n = Number(value || 0);
        if (n < 1024)
            return n + " B";
        if (n < 1024 * 1024)
            return (n / 1024).toFixed(1) + " KB";
        if (n < 1024 * 1024 * 1024)
            return (n / (1024 * 1024)).toFixed(1) + " MB";
        return (n / (1024 * 1024 * 1024)).toFixed(2) + " GB";
    }

    function refreshDiagnostics() {
        if (typeof app === "undefined")
            return;
        root.storage = app.storageStats();
    }

    function loadRecentLog() {
        if (typeof app === "undefined")
            return;
        root.logText = app.logTail(80);
    }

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
        liveStorageDraft = String(app.liveSeedMaxStorageMb);
        liveEventsDraft = String(app.liveSeedMaxEvents);
        root.syncAiDraftFromApp();
        root.loadRetentionPolicyDraft();
    }

    function syncAiDraftFromApp() {
        if (typeof app === "undefined")
            return;
        aiEnabledDraft = app.aiEnabled;
        aiAllowRemoteDraft = app.aiAllowRemote;
        aiEndpointDraft = app.aiEndpoint;
        aiModelDraft = app.aiModel;
        aiTimeoutDraft = String(app.aiTimeoutMs);
        aiMaxOutputDraft = String(app.aiMaxOutputTokens);
        aiMaxContextDraft = String(app.aiMaxContextChars);
        aiRateDraft = String(app.aiMaxRequestsPerMinute);
        aiMaxHistoryDraft = String(app.aiMaxHistoryMessages);
        aiTemperatureDraft = String(app.aiTemperature);
        aiTopPDraft = String(app.aiTopP);
        aiSystemPromptDraft = app.aiSystemPrompt;
        if (aiApiKeyField)
            aiApiKeyField.text = "";
    }

    function intOr(raw, fallback, min, max) {
        var s = String(raw || "").trim();
        if (s.length === 0)
            return fallback;
        var n = Number(s);
        if (!isFinite(n))
            return fallback;
        return Math.max(min, Math.min(max, Math.round(n)));
    }

    function floatOr(raw, fallback, min, max) {
        var s = String(raw || "").trim();
        if (s.length === 0)
            return fallback;
        var n = Number(s);
        if (!isFinite(n))
            return fallback;
        return Math.max(min, Math.min(max, n));
    }

    function saveAiDraft() {
        var ok = app.saveAiConfig(
            root.aiEnabledDraft,
            root.aiAllowRemoteDraft,
            root.aiEndpointDraft.trim(),
            root.aiModelDraft.trim(),
            aiApiKeyField.text.trim(),
            false,
            root.intOr(root.aiTimeoutDraft, 30000, 1000, 300000),
            root.intOr(root.aiMaxOutputDraft, 512, 1, 8192),
            root.intOr(root.aiMaxContextDraft, 12000, 500, 200000),
            root.intOr(root.aiRateDraft, 20, 1, 600),
            root.floatOr(root.aiTemperatureDraft, 0.2, 0.0, 2.0),
            root.floatOr(root.aiTopPDraft, 1.0, 0.0, 1.0),
            root.aiSystemPromptDraft.substring(0, 4000).trim(),
            root.intOr(root.aiMaxHistoryDraft, 20, 0, 200));
        if (ok) {
            aiApiKeyField.text = "";
            root.syncAiDraftFromApp();
        }
    }

    Component.onCompleted: {
        loadFromApp();
        refreshDiagnostics();
        moderationAuditItems = app.moderationAudit();
    }

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: root.narrow ? 16 : 28
        anchors.rightMargin: root.narrow ? 16 : 28
        anchors.topMargin: root.narrow ? 14 : 22
        title: "Settings"
        subtitle: "Sharing, network and app preferences"
    }

    Flickable {
        id: flick
        anchors.top: header.bottom
        anchors.topMargin: root.narrow ? 12 : 16
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.narrow ? 14 : 28
        anchors.rightMargin: root.narrow ? 14 : 28
        anchors.bottomMargin: root.narrow ? 14 : 24
        contentWidth: width
        contentHeight: contentCol.implicitHeight
        clip: true

        ColumnLayout {
            id: contentCol
            width: flick.width
            spacing: 16

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: anchorCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: anchorCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            text: "Identity anchor"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "“Primary” describes server node functionality and is not the identity-anchor option. Provisioning a server node from Servers does not change this anchor or replace your identity on this device. Dedicated-server onboarding and remote repository sync are available. Use Manage to link or move a device-held identity to a dedicated server."
                        }
                        Rectangle {
                            implicitWidth: anchorPill.implicitWidth + 16
                            implicitHeight: 22
                            radius: 11
                            color: theme.accentSoft
                            Text {
                                id: anchorPill
                                anchors.centerIn: parent
                                text: (typeof app !== "undefined" && app.identityAnchor === "server")
                                      ? "A dedicated server" : "My devices"
                                color: theme.accent
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: (typeof app !== "undefined" && app.identityAnchor === "server")
                              ? "Server-held identity — root identity and data live on a dedicated Peeria Node; this app is a delegated device."
                              : "Device-held identity — root identity and data live on this device."
                        color: theme.text
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Manage identity anchor"
                            iconName: "network"
                            keepText: true
                            variant: "primary"
                            small: true
                            accessibleName: "Manage identity anchor and server connection"
                            onClicked: anchorDialog.open()
                        }
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        visible: typeof app !== "undefined" && app.identityAnchor === "server"
                        implicitHeight: linkRow.implicitHeight + 16
                        radius: 8
                        color: theme.surfaceAlt
                        RowLayout {
                            id: linkRow
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.margins: 10
                            spacing: 8
                            Rectangle {
                                implicitWidth: 8
                                implicitHeight: 8
                                radius: 4
                                color: (typeof app !== "undefined" && app.primaryLinkConnected)
                                       ? theme.green : theme.textMuted
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: (typeof app !== "undefined" &&
                                       app.primaryLinkStatus.length > 0)
                                      ? app.primaryLinkStatus
                                      : "Dedicated server sync is not configured yet"
                                color: theme.text
                                font.pixelSize: 11
                                wrapMode: Text.Wrap
                                Accessible.role: Accessible.StaticText
                                Accessible.name: "Dedicated server sync: " + text
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: modeCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: modeCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 12

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            text: "Interface mode"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "Normal mode keeps Peeria focused on everyday tasks: feed, messages, contacts, media, transfers and the simple Set up a server wizard. Expert mode adds the full child-node controller, worker jobs and audit, controller URL/token, deployment overrides, raw endpoints/ports/paths and diagnostics. The mode is saved on this device; Ctrl+Shift+E toggles it."
                        }
                        Rectangle {
                            implicitWidth: modePill.implicitWidth + 16
                            implicitHeight: 22
                            radius: 11
                            color: app.expertMode ? theme.accentSoft : theme.surfaceAlt
                            Text {
                                id: modePill
                                anchors.centerIn: parent
                                text: app.expertMode ? "Expert" : "Normal"
                                color: app.expertMode ? theme.accent : theme.textMuted
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Normal"
                            iconName: "feed"
                            small: true
                            variant: app.expertMode ? "secondary" : "primary"
                            accessibleName: "Use Normal mode"
                            onClicked: app.setExpertMode(false)
                        }
                        AppButton {
                            text: "Expert"
                            iconName: "settings"
                            small: true
                            variant: app.expertMode ? "primary" : "secondary"
                            accessibleName: "Use Expert mode"
                            onClicked: app.setExpertMode(true)
                        }
                        Item { Layout.fillWidth: true }
                        Text {
                            visible: !root.narrow
                            text: app.expertMode ? "All advanced controls are visible"
                                                 : "Advanced controls are hidden"
                            color: theme.textMuted
                            font.pixelSize: 11
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: app.iconOnlyButtons
                            accessibleName: "Use icon-only action buttons"
                            onToggled: function(value) {
                                app.setIconOnlyButtons(value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Icon-only action buttons"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                        InfoTip {
                            text: "Show compact icon buttons where supported instead of text labels; accessible names and tooltips remain available. Turn off to show text labels again."
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: app.discoverableHashtagPosts
                            accessibleName: "Make my hashtagged posts discoverable in channels"
                            onToggled: function(value) {
                                app.setDiscoverableHashtagPosts(value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Make my hashtagged posts discoverable in channels"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                        InfoTip {
                            text: "Default for new posts. When enabled, posts with #hashtags can be found through open hashtag channel search and channel relays. Each post can override this in the composer."
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: app.searchMessagesEnabled
                            accessibleName: "Include local messages in search"
                            onToggled: function(value) {
                                app.setSearchMessagesEnabled(value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Include local messages in search"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                        InfoTip {
                            text: "Off by default. When enabled, Search also scans your local message history on this device. Message content is never published or synced to other peers by this setting."
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: policyCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: policyCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 12

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            text: "Message and comment policies"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "Audience sets: Followers are people who added you as a contact (they follow you); Following are people you added; Friends are mutual contacts. Followers and Following combine as a union, while Friends is exclusive. Message requests are always enabled for non-blocked senders unless allowed. Comment policies restrict who can comment immediately using signed follow records; disallowed users can still repost with their own comment."
                        }
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 8
                        Text {
                            text: "Who can message me"
                            color: theme.text
                            font.pixelSize: 13
                        }
                        ComboBox {
                            id: messagePolicyCombo
                            Layout.fillWidth: true
                            Layout.maximumWidth: root.narrow ? 9999 : 280
                            model: root.policyNames
                            currentIndex: root.policyIndex(app.messagePolicy)
                            Accessible.role: Accessible.ComboBox
                            Accessible.name: "Message audience policy"
                            onActivated: function(index) {
                                app.setMessagePolicy(root.policyValues[index]);
                            }
                        }
                        Text {
                            text: "Default comment audience"
                            color: theme.text
                            font.pixelSize: 13
                        }
                        ComboBox {
                            id: commentPolicyCombo
                            Layout.fillWidth: true
                            Layout.maximumWidth: root.narrow ? 9999 : 280
                            model: root.policyNames
                            currentIndex: root.policyIndex(app.commentPolicy)
                            Accessible.role: Accessible.ComboBox
                            Accessible.name: "Default comment audience policy"
                            onActivated: function(index) {
                                app.setCommentPolicy(root.policyValues[index]);
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.policyDescriptions[root.policyIndex(app.messagePolicy)] +
                              " New posts default to the comment audience above; each post can override it."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: app.policyRevision >= 0
                              ? "Relations — Followers (added you): " + app.relationCount("followers") +
                                " · Following (you added): " + app.relationCount("following") +
                                " · Friends (mutual): " + app.relationCount("friends")
                              : ""
                        color: theme.text
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 6
                        visible: app.policyRevision >= 0 && app.relationPeers("followers").length > 0
                        Repeater {
                            model: app.policyRevision >= 0 ? app.relationPeers("followers") : []
                            delegate: Rectangle {
                                height: 22
                                radius: 11
                                color: theme.surfaceAlt
                                border.width: 1
                                border.color: theme.border
                                width: followerChip.implicitWidth + 16
                                Text {
                                    id: followerChip
                                    anchors.centerIn: parent
                                    text: "Follower · " + modelData.name
                                    color: theme.textMuted
                                    font.pixelSize: 10
                                }
                            }
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.border }

                    Text {
                        text: "Allow conversation (independent of contacts/followers)"
                        color: theme.text
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppTextField {
                            id: allowPkField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: "Public key to allow directly"
                            accessibleName: "Public key to allow conversation"
                        }
                        AppButton {
                            text: "Allow"
                            iconName: "plus"
                            small: true
                            enabled: allowPkField.text.trim().length === 64
                            accessibleName: "Add peer to conversation allowlist"
                            onClicked: {
                                app.allowConversation(allowPkField.text.trim(), true);
                                allowPkField.text = "";
                            }
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: app.allowConversationList.length > 0
                        spacing: 4
                        Repeater {
                            model: app.allowConversationList
                            delegate: RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: modelData.name + " · " + String(modelData.pk).substring(0, 12) + "…"
                                    color: theme.text
                                    font.pixelSize: 12
                                    elide: Text.ElideMiddle
                                }
                                AppButton {
                                    text: "Remove"
                                    small: true
                                    variant: "ghost"
                                    accessibleName: "Remove from conversation allowlist"
                                    onClicked: app.allowConversation(String(modelData.pk), false)
                                }
                            }
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.border }

                    Text {
                        text: "Blocked peers"
                        color: theme.text
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppTextField {
                            id: blockPkField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: "Public key to block"
                            accessibleName: "Public key to block"
                        }
                        AppButton {
                            text: "Block"
                            iconName: "trash"
                            variant: "danger"
                            small: true
                            enabled: blockPkField.text.trim().length === 64
                            accessibleName: "Block peer"
                            onClicked: {
                                app.setPeerBlocked(blockPkField.text.trim(), true);
                                blockPkField.text = "";
                            }
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: app.blockedPeerList.length > 0
                        spacing: 4
                        Repeater {
                            model: app.blockedPeerList
                            delegate: RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: modelData.name + " · " + String(modelData.pk).substring(0, 12) + "…"
                                    color: theme.text
                                    font.pixelSize: 12
                                    elide: Text.ElideMiddle
                                }
                                AppButton {
                                    text: "Unblock"
                                    small: true
                                    variant: "ghost"
                                    accessibleName: "Unblock peer"
                                    onClicked: app.setPeerBlocked(String(modelData.pk), false)
                                }
                            }
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.border }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            text: "Open hashtag channel relay Nodes"
                            color: theme.text
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        InfoTip {
                            text: "Peeria Nodes queried per subscribed hashtag for discoverable signed posts. Subscriptions are private and never published in your profile or catalog; use your own or trusted relay Nodes. Format: http://host:port or http://host:port|api-token."
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppTextField {
                            id: relayField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: "http://host:port or http://host:port|token"
                            accessibleName: "Channel relay Node URL"
                        }
                        AppButton {
                            text: "Add"
                            iconName: "plus"
                            small: true
                            enabled: relayField.text.trim().length > 0
                            accessibleName: "Add channel relay Node"
                            onClicked: {
                                app.setChannelRelays(app.channelRelays.concat([relayField.text.trim()]));
                                relayField.text = "";
                            }
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: app.channelRelays.length > 0
                        spacing: 4
                        Repeater {
                            model: app.channelRelays
                            delegate: RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: String(modelData)
                                    color: theme.text
                                    font.pixelSize: 11
                                    font.family: "monospace"
                                    elide: Text.ElideMiddle
                                }
                                AppButton {
                                    text: "Remove"
                                    small: true
                                    variant: "ghost"
                                    accessibleName: "Remove channel relay Node"
                                    onClicked: {
                                        var out = [];
                                        for (var i = 0; i < app.channelRelays.length; i++)
                                            if (app.channelRelays[i] !== modelData)
                                                out.push(app.channelRelays[i]);
                                        app.setChannelRelays(out);
                                    }
                                }
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppTextField {
                            id: relayProxyField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: app.channelRelayProxy
                            placeholderText: "Relay proxy (optional: socks5h://127.0.0.1:9050 or http://host:port)"
                            accessibleName: "Channel relay HTTP or SOCKS5 proxy"
                        }
                        AppButton {
                            text: "Save proxy"
                            small: true
                            accessibleName: "Save channel relay proxy"
                            onClicked: app.setChannelRelayProxy(relayProxyField.text)
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Default channel cache retention (posts per channel)"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                        ComboBox {
                            Layout.preferredWidth: root.narrow ? 108 : 130
                            model: ["50 posts", "100 posts", "200 posts", "500 posts"]
                            currentIndex: root.channelCacheIndex(app.channelCacheLimit)
                            Accessible.role: Accessible.ComboBox
                            Accessible.name: "Default channel cache retention"
                            onActivated: function(index) {
                                app.setChannelCacheLimitDefault(root.channelCacheValues[index]);
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: auditCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: auditCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 8

                    Text {
                        text: "Moderation audit"
                        color: theme.text
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "Recent signed moderation actions, delegation grants/revocations, user-level bans/blocks and channel moderation/manifests."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                    Text {
                        visible: root.moderationAuditItems.length === 0
                        text: "No moderation records yet."
                        color: theme.textMuted
                        font.pixelSize: 11
                    }
                    Repeater {
                        model: root.moderationAuditItems
                        delegate: RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                Layout.maximumWidth: root.narrow ? 120 : 220
                                text: String(modelData.kind || "") + " · " +
                                      String(modelData.action || "")
                                color: theme.text
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: String(modelData.actor || "").substring(0, 8) + "…" +
                                      (String(modelData.channelTag || "").length > 0
                                          ? " #" + modelData.channelTag : "") +
                                      (String(modelData.postId || "").length > 0
                                          ? " post " + String(modelData.postId).substring(0, 8) + "…" : "") +
                                      (String(modelData.targetAuthor || "").length > 0
                                          ? " target " + String(modelData.targetAuthor).substring(0, 8) + "…" : "")
                                color: theme.textMuted
                                font.pixelSize: 10
                                elide: Text.ElideMiddle
                            }
                            Text {
                                text: Number(modelData.timestamp || 0) > 0
                                      ? Qt.formatDateTime(new Date(Number(modelData.timestamp) * 1000),
                                                          "yyyy-MM-dd HH:mm")
                                      : ""
                                color: theme.textMuted
                                font.pixelSize: 10
                            }
                        }
                    }
                }
            }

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
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 14

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Auto-share folder"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        InfoTip {
                            text: "Files in this folder are published as signed catalog collections and feed posts, then served to contacts and cached peers. New files are picked up without restarting."
                        }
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
                            Layout.minimumWidth: 0
                            text: "Share files from a folder"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        AppTextField {
                            id: folderField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            enabled: root.draftEnabled
                            placeholderText: "/home/you/Shared"
                            accessibleName: "Auto-share folder path"
                            onTextEdited: {
                                root.draftFolder = text;
                                root.dirty = true;
                            }
                        }
                        AppButton {
                            text: root.narrow ? "Choose" : "Choose folder"
                            iconName: "folder"
                            enabled: root.draftEnabled
                            accessibleName: "Choose auto-share folder"
                            onClicked: {
                                if (root.mobilePlatform)
                                    app.pickAutoShareFolder();
                                else
                                    folderDialog.open();
                            }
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
                            Layout.minimumWidth: 0
                            text: "Include files from sub-folders"
                            color: root.draftEnabled ? theme.text : theme.textMuted
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Item { Layout.fillWidth: true }
                        AppButton {
                            Layout.fillWidth: root.narrow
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
                visible: app.expertMode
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
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 12

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Network"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        InfoTip {
                            text: "Peeria has no central server. Peers are found through the BitTorrent DHT and local network discovery; media and messages are exchanged directly."
                        }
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
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: app.dhtGood > 0 ? "Connected to the network" : "Connecting to the network…"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: "DHT nodes"; color: theme.textMuted; font.pixelSize: 12 }
                        Item { Layout.fillWidth: true }
                        Text { text: app.dhtGood; color: theme.text; font.pixelSize: 12; font.weight: Font.DemiBold }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: app.dhtReadOnly
                            accessibleName: "Read-only DHT mode (low data and battery)"
                            onToggled: function(value) {
                                app.setDhtReadOnly(value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Read-only DHT mode (low data and battery)"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                        InfoTip {
                            text: "For mobile devices, battery savers or restrictive NATs: Peeria still queries the DHT for contacts and content, but does not answer incoming DHT queries and asks other nodes not to add it to their routing tables. Outgoing queries are marked with ro=1 (BEP-43)."
                        }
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
                visible: app.expertMode
                implicitHeight: diagCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: diagCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Advanced diagnostics (Expert)"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "Raw identity, paths, controller endpoint and transport details for troubleshooting and administration."
                        }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "Data directory"; color: theme.textMuted; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; Layout.minimumWidth: 0; text: app.dataDirectory; color: theme.text; font.pixelSize: 11; font.family: "monospace"; wrapMode: Text.WrapAnywhere; Accessible.role: Accessible.StaticText; Accessible.name: text }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "Log file"; color: theme.textMuted; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; Layout.minimumWidth: 0; text: app.logFile; color: theme.text; font.pixelSize: 11; font.family: "monospace"; wrapMode: Text.WrapAnywhere; Accessible.role: Accessible.StaticText; Accessible.name: text }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "Identity key"; color: theme.textMuted; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; Layout.minimumWidth: 0; text: app.identityPkHex; color: theme.text; font.pixelSize: 11; font.family: "monospace"; wrapMode: Text.WrapAnywhere; Accessible.role: Accessible.StaticText; Accessible.name: text }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "Device key"; color: theme.textMuted; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; Layout.minimumWidth: 0; text: app.devicePkHex + (app.delegatedDevice ? " (delegated device)" : " (root device)"); color: theme.text; font.pixelSize: 11; font.family: "monospace"; wrapMode: Text.WrapAnywhere; Accessible.role: Accessible.StaticText; Accessible.name: text }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "Device certificate"; color: theme.textMuted; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; Layout.minimumWidth: 0; text: (app.deviceCertSerial || "self-signed") + " · " + app.deviceCertDaysLeft + " days left"; color: theme.text; font.pixelSize: 11; font.family: "monospace"; wrapMode: Text.WrapAnywhere }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "Controller endpoint"; color: theme.textMuted; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; Layout.minimumWidth: 0; text: typeof workerController !== "undefined" && workerController.configured ? workerController.url : "Not configured"; color: theme.text; font.pixelSize: 11; font.family: "monospace"; wrapMode: Text.WrapAnywhere }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "DHT / peers"; color: theme.textMuted; font.pixelSize: 12 }
                        Text { Layout.fillWidth: true; Layout.minimumWidth: 0; text: app.dhtGood + " DHT nodes · " + app.peerCount + " connected peers"; color: theme.text; font.pixelSize: 11; wrapMode: Text.Wrap }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text { Layout.preferredWidth: 150; Layout.fillWidth: root.narrow; text: "Storage"; color: theme.textMuted; font.pixelSize: 12 }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "data " + root.formatBytes(root.storage.data_bytes) +
                                  " (" + (root.storage.file_count || 0) + " files) · log " +
                                  root.formatBytes(root.storage.log_bytes) +
                                  " · state.db " + root.formatBytes(root.storage.state_db_bytes) +
                                  " · catalog.db " + root.formatBytes(root.storage.catalog_db_bytes) +
                                  " · free " + root.formatBytes(root.storage.free_bytes)
                            color: theme.text
                            font.pixelSize: 11
                            font.family: "monospace"
                            wrapMode: Text.Wrap
                        }
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Refresh stats"
                            iconName: "refresh"
                            small: true
                            onClicked: root.refreshDiagnostics()
                        }
                        AppButton {
                            text: "Load recent log"
                            iconName: "feed"
                            small: true
                            onClicked: root.loadRecentLog()
                        }
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        visible: root.logText.length > 0
                        implicitHeight: 180
                        radius: 9
                        color: theme.bg
                        border.width: 1
                        border.color: theme.border
                        ScrollView {
                            anchors.fill: parent
                            anchors.margins: 10
                            clip: true
                            TextArea {
                                id: logArea
                                readOnly: true
                                text: root.logText
                                color: theme.textMuted
                                font.pixelSize: 10
                                font.family: "monospace"
                                selectByMouse: true
                                wrapMode: TextArea.NoWrap
                                background: Rectangle { color: "transparent" }
                                Accessible.role: Accessible.StaticText
                                Accessible.name: "Recent Peeria log lines"
                            }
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
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 12

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Link previews"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "Automatically fetch page titles, descriptions and video thumbnails for links in feed and messages. Private/local addresses are blocked; turn this off to fetch previews only when Load preview is clicked."
                        }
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
                            Layout.minimumWidth: 0
                            text: "Load link previews automatically"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: aiCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: aiCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            text: "AI assistance"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "Local-first and off by default. Prefer a local Ollama/llama.cpp OpenAI-compatible endpoint; remote HTTPS providers require explicit consent below. Only the selected post/comment/chat context is sent, output is labeled as an AI-generated draft and nothing is published automatically. API keys stay on this device in a mode-0600 config and are never returned or synced. Optional cross-device sync sends only non-secret settings and bounded histories through the existing encrypted own-device channel."
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: "Local-first and off by default. Prefer a local Ollama/llama.cpp OpenAI-compatible endpoint; remote HTTPS providers require explicit consent below. Only the selected post/comment/chat context is sent, output is labeled as an AI-generated draft and nothing is published automatically. API keys stay on this device and are never returned or synced. Optional cross-device sync sends only non-secret settings and bounded histories through the existing encrypted own-device channel."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: root.aiEnabledDraft
                            accessibleName: "Enable AI assistance"
                            onToggled: function(value) {
                                root.aiEnabledDraft = value;
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Enable AI assistance"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: root.aiAllowRemoteDraft
                            accessibleName: "Allow remote HTTPS AI provider"
                            onToggled: function(value) {
                                root.aiAllowRemoteDraft = value;
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Allow remote HTTPS provider (consent to send selected context off-device)"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: app.aiSyncEnabled
                            accessibleName: "Sync AI settings and local history across linked devices"
                            onToggled: function(value) {
                                app.setAiSyncEnabled(value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Sync non-secret AI settings, AI Assistant chat history and per-post thread histories across my linked devices through the encrypted own-device channel (API key stays local)"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: app.aiUseRelay
                            accessibleName: "Use linked primary server AI provider"
                            onToggled: function(value) {
                                app.setAiUseRelay(value);
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Use linked primary server AI provider (explicit context is relayed to the paired primary node; provider API key stays on the server)"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 8
                        Text {
                            text: "Provider preset"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        ComboBox {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            model: root.aiProviderPresetLabels
                            Accessible.role: Accessible.ComboBox
                            Accessible.name: "Fill AI provider endpoint from a local preset"
                            onActivated: function(index) {
                                var url = root.aiProviderPresetUrls[index] || "";
                                if (url.length > 0)
                                    root.aiEndpointDraft = url;
                            }
                        }
                        Text {
                            text: "Provider endpoint"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: "http://127.0.0.1:11434/v1 or https://…"
                            accessibleName: "AI provider endpoint"
                            text: root.aiEndpointDraft
                            onTextChanged: {
                                if (root.aiEndpointDraft !== text)
                                    root.aiEndpointDraft = text;
                            }
                        }
                        Text {
                            text: "Model"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: "Model name (e.g. llama3.2)"
                            accessibleName: "AI model name"
                            text: root.aiModelDraft
                            onTextChanged: {
                                if (root.aiModelDraft !== text)
                                    root.aiModelDraft = text;
                            }
                        }
                    }
                    Text {
                        text: "API key (optional, write-only)"
                        color: theme.text
                        font.pixelSize: 12
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppTextField {
                            id: aiApiKeyField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            placeholderText: "API key (optional; leave blank to keep)"
                            echoMode: TextInput.Password
                            maximumLength: 4096
                            accessibleName: "AI provider API key"
                            accessibleDescription: "Write-only device-local API key; never displayed again after saving."
                        }
                        AppButton {
                            text: "Clear key"
                            variant: "ghost"
                            small: true
                            enabled: app.aiHasApiKey
                            accessibleName: "Clear stored AI provider API key"
                            onClicked: {
                                app.clearAiApiKey();
                                aiApiKeyField.text = "";
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: app.aiHasApiKey
                              ? "API key configured (write-only)"
                              : "No API key configured"
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 8
                        Text {
                            text: "Request timeout (ms)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            placeholderText: "30000"
                            accessibleName: "AI request timeout milliseconds"
                            text: root.aiTimeoutDraft
                            onTextChanged: {
                                if (root.aiTimeoutDraft !== text)
                                    root.aiTimeoutDraft = text;
                            }
                        }
                        Text {
                            text: "Max output tokens"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            placeholderText: "512"
                            accessibleName: "AI maximum output tokens"
                            text: root.aiMaxOutputDraft
                            onTextChanged: {
                                if (root.aiMaxOutputDraft !== text)
                                    root.aiMaxOutputDraft = text;
                            }
                        }
                        Text {
                            text: "Max context characters"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            placeholderText: "12000"
                            accessibleName: "AI maximum context characters"
                            text: root.aiMaxContextDraft
                            onTextChanged: {
                                if (root.aiMaxContextDraft !== text)
                                    root.aiMaxContextDraft = text;
                            }
                        }
                        Text {
                            text: "Max requests per minute"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            placeholderText: "20"
                            accessibleName: "AI maximum requests per minute"
                            text: root.aiRateDraft
                            onTextChanged: {
                                if (root.aiRateDraft !== text)
                                    root.aiRateDraft = text;
                            }
                        }
                        Text {
                            text: "Max history messages"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            placeholderText: "20"
                            accessibleName: "AI maximum history messages"
                            text: root.aiMaxHistoryDraft
                            onTextChanged: {
                                if (root.aiMaxHistoryDraft !== text)
                                    root.aiMaxHistoryDraft = text;
                            }
                        }
                        Text {
                            text: "Temperature (0–2)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            placeholderText: "0.2"
                            accessibleName: "AI sampling temperature"
                            text: root.aiTemperatureDraft
                            onTextChanged: {
                                if (root.aiTemperatureDraft !== text)
                                    root.aiTemperatureDraft = text;
                            }
                        }
                        Text {
                            text: "Top-p (0–1)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            placeholderText: "1.0"
                            accessibleName: "AI nucleus sampling top-p"
                            text: root.aiTopPDraft
                            onTextChanged: {
                                if (root.aiTopPDraft !== text)
                                    root.aiTopPDraft = text;
                            }
                        }
                    }
                    Text {
                        text: "Custom system instructions (optional)"
                        color: theme.text
                        font.pixelSize: 12
                    }
                    TextArea {
                        id: aiSystemPromptArea
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.preferredHeight: 90
                        text: root.aiSystemPromptDraft
                        color: theme.text
                        selectionColor: theme.accent
                        selectByMouse: true
                        wrapMode: TextArea.Wrap
                        font.pixelSize: 12
                        Accessible.role: Accessible.EditableText
                        Accessible.name: "AI custom system instructions"
                        onTextChanged: {
                            var bounded = text.length > 4000 ? text.substring(0, 4000) : text;
                            if (root.aiSystemPromptDraft !== bounded)
                                root.aiSystemPromptDraft = bounded;
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: "Optional instructions are appended to the fixed local-first safety rules and still use only explicit request context. They are non-secret and sync with AI settings only when sync is enabled."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Save AI settings"
                            iconName: "settings"
                            variant: "primary"
                            small: true
                            keepText: true
                            accessibleName: "Save AI assistance settings"
                            onClicked: root.saveAiDraft()
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: !app.aiEnabled
                              ? "AI assistance is disabled (off by default)."
                              : (app.aiUseRelay
                                 ? (app.aiReady
                                    ? "AI ready via linked primary server relay (provider API key stays on the primary node)"
                                    : (!app.aiRelayAvailable
                                       ? "AI relay enabled but no linked primary server connection is configured."
                                       : "AI relay enabled but the primary node provider is not ready; enable and configure AI on the primary node."))
                                 : (!app.aiReady
                                    ? "AI assistance is enabled but needs a valid local endpoint and model (remote endpoints require HTTPS consent)."
                                    : "AI ready · " + app.aiEndpoint + " · model " +
                                      app.aiModel +
                                      (app.aiAllowRemote
                                       ? " · remote providers allowed"
                                       : " · local/loopback only")))
                        color: app.aiReady ? theme.green : theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: "AI status: " + text
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: liveSeedCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: liveSeedCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            Layout.fillWidth: true
                            text: "Live broadcasts"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "Live broadcasts create a signed announcement post with an optional start time, relay signed hash-chained chunks, and publish a replay on the same post. Audience limits are signed initially; chunk encryption is planned for a later phase. Background seeding (including non-watching and headless server seeding) is allowed under contact content auto-sharing permissions and the global storage/event limits below; there is no per-event broadcaster listener disable switch. Removing a replay signs a tombstone and purges local, linked-device and server copies, but peers already holding a copy cannot be forced to delete it."
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Toggle {
                            checked: app.liveBackgroundSeeding
                            accessibleName: "Allow live background seeding"
                            onToggled: function(value) {
                                app.setLiveBackgroundSeeding(
                                    value,
                                    parseInt(root.liveStorageDraft || "512"),
                                    parseInt(root.liveEventsDraft || "16"));
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: "Allow background/non-watching live seeding (own events, eligible contact shares and replays)"
                            color: theme.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: "Max live storage (MB)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.preferredWidth: 90
                            text: root.liveStorageDraft
                            onTextChanged: {
                                if (root.liveStorageDraft !== text)
                                    root.liveStorageDraft = text;
                            }
                            Accessible.name: "Maximum live storage in megabytes (0 unlimited)"
                        }
                        Text {
                            text: "Max live events"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.preferredWidth: 70
                            text: root.liveEventsDraft
                            onTextChanged: {
                                if (root.liveEventsDraft !== text)
                                    root.liveEventsDraft = text;
                            }
                            Accessible.name: "Maximum live events seeded (0 unlimited)"
                        }
                        AppButton {
                            text: "Save live limits"
                            iconName: "settings"
                            small: true
                            onClicked: app.setLiveBackgroundSeeding(
                                           app.liveBackgroundSeeding,
                                           parseInt(root.liveStorageDraft || "512"),
                                           parseInt(root.liveEventsDraft || "16"))
                        }
                    }
                }
            }

            Rectangle {
                visible: !root.mobilePlatform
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
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Keyboard shortcuts"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: text
                        }
                        InfoTip {
                            text: "Use Tab and Shift+Tab to move through controls, Enter or Space to activate buttons and toggles, and Escape to close dialogs."
                        }
                    }
                    Repeater {
                        model: [
                            { keys: "Ctrl+1 … Ctrl+9", action: "Switch pages: Feed, Messages, People, Transfers, Profile, Settings, Search, Servers and (Expert) Child nodes" },
                            { keys: "Ctrl+Shift+E", action: "Toggle Normal / Expert mode" },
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
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Appearance"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        InfoTip {
                            text: "Peeria is dark-first. A light theme is planned for a future release."
                        }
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
                }
            }

            Rectangle {
                Layout.fillWidth: true
                visible: app.expertMode
                implicitHeight: retentionCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: retentionCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Retention policy"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        InfoTip {
                            text: "Defaults for seeding/retention tiers and auto-fetch, with structured default-policy fields, structured per-post/per-author overrides for pin, stop seeding, auto-fetch, priority, TTL and expiry, and an advanced JSON fallback. Concurrent cross-device override conflicts are shown above the editor and resolved by the newest/deterministic value."
                        }
                    }
                    Text {
                        text: "Default policy (structured)"
                        color: theme.text
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 14
                        RowLayout {
                            spacing: 8
                            Toggle {
                                checked: root.retPolicyAutoShare
                                accessibleName: "Auto-fetch media when sharing"
                                onToggled: function(value) {
                                    root.retPolicyAutoShare = value;
                                }
                            }
                            Text {
                                text: "Auto-fetch on share"
                                color: theme.text
                                font.pixelSize: 12
                            }
                        }
                        RowLayout {
                            spacing: 8
                            Toggle {
                                checked: root.retPolicyAutoComment
                                accessibleName: "Auto-fetch media when commenting"
                                onToggled: function(value) {
                                    root.retPolicyAutoComment = value;
                                }
                            }
                            Text {
                                text: "Auto-fetch on comment"
                                color: theme.text
                                font.pixelSize: 12
                            }
                        }
                        RowLayout {
                            spacing: 8
                            Toggle {
                                checked: root.retPolicyAutoReaction
                                accessibleName: "Auto-fetch media on positive reaction"
                                onToggled: function(value) {
                                    root.retPolicyAutoReaction = value;
                                }
                            }
                            Text {
                                text: "Auto-fetch on positive reaction"
                                color: theme.text
                                font.pixelSize: 12
                            }
                        }
                        RowLayout {
                            spacing: 8
                            Toggle {
                                checked: root.retPolicyNegativeNeutral
                                accessibleName: "Negative content reaction is neutral"
                                onToggled: function(value) {
                                    root.retPolicyNegativeNeutral = value;
                                }
                            }
                            Text {
                                text: "Negative content reaction neutral"
                                color: theme.text
                                font.pixelSize: 12
                            }
                        }
                        RowLayout {
                            spacing: 8
                            Toggle {
                                checked: root.retPolicyPeerReview
                                accessibleName: "Use trusted peer review in retention"
                                onToggled: function(value) {
                                    root.retPolicyPeerReview = value;
                                }
                            }
                            Text {
                                text: "Peer review in retention"
                                color: theme.text
                                font.pixelSize: 12
                            }
                        }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 10
                        rowSpacing: 8
                        Text {
                            text: "Availability freshness (seconds)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            text: root.retPolicyFreshnessDraft
                            accessibleName: "Retention availability freshness seconds"
                            onTextChanged: {
                                if (root.retPolicyFreshnessDraft !== text)
                                    root.retPolicyFreshnessDraft = text;
                            }
                        }
                        Text {
                            text: "Availability hysteresis (seconds)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            text: root.retPolicyHysteresisDraft
                            accessibleName: "Retention availability hysteresis seconds"
                            onTextChanged: {
                                if (root.retPolicyHysteresisDraft !== text)
                                    root.retPolicyHysteresisDraft = text;
                            }
                        }
                        Text {
                            text: "Availability jitter (0–50%)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            text: root.retPolicyJitterDraft
                            accessibleName: "Retention availability jitter percent"
                            onTextChanged: {
                                if (root.retPolicyJitterDraft !== text)
                                    root.retPolicyJitterDraft = text;
                            }
                        }
                        Text {
                            text: "Peer review negative threshold"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 220
                            text: root.retPolicyThresholdDraft
                            accessibleName: "Retention peer review negative threshold"
                            onTextChanged: {
                                if (root.retPolicyThresholdDraft !== text)
                                    root.retPolicyThresholdDraft = text;
                            }
                        }
                    }
                    Text {
                        text: "Engagement defaults (TTL seconds; priority)"
                        color: theme.text
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }
                    Repeater {
                        model: root.retEngagementDefs
                        delegate: GridLayout {
                            Layout.fillWidth: true
                            columns: root.narrow ? 1 : 3
                            columnSpacing: 10
                            rowSpacing: 4
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: modelData.label
                                color: theme.text
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                            AppTextField {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                Layout.maximumWidth: root.narrow ? 9999 : 170
                                placeholderText: "TTL seconds"
                                text: root.retEngagementDrafts[index]
                                      ? root.retEngagementDrafts[index].ttl : "0"
                                accessibleName: modelData.label + " TTL seconds"
                                onEditingFinished: root.updateRetEngagementDraft(
                                                       index, "ttl", text)
                            }
                            AppTextField {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                Layout.maximumWidth: root.narrow ? 9999 : 140
                                placeholderText: "Priority"
                                text: root.retEngagementDrafts[index]
                                      ? root.retEngagementDrafts[index].priority : "0"
                                accessibleName: modelData.label + " priority"
                                onEditingFinished: root.updateRetEngagementDraft(
                                                       index, "priority", text)
                            }
                        }
                    }
                    Text {
                        text: "Author / share tier defaults"
                        color: theme.text
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }
                    Repeater {
                        model: root.retTierDefs
                        delegate: ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10
                                Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: modelData.label
                                    color: theme.text
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.Wrap
                                }
                                Toggle {
                                    checked: root.retTierDrafts[index]
                                             ? root.retTierDrafts[index].protectedTier
                                             : false
                                    accessibleName: modelData.label + " protected tier"
                                    onToggled: function(value) {
                                        root.updateRetTierDraft(index, "protectedTier", value);
                                    }
                                }
                                Text {
                                    text: "Protected"
                                    color: theme.text
                                    font.pixelSize: 11
                                }
                                Toggle {
                                    checked: root.retTierDrafts[index]
                                             ? root.retTierDrafts[index].autoFetch
                                             : false
                                    accessibleName: modelData.label + " auto-fetch"
                                    onToggled: function(value) {
                                        root.updateRetTierDraft(index, "autoFetch", value);
                                    }
                                }
                                Text {
                                    text: "Auto-fetch"
                                    color: theme.text
                                    font.pixelSize: 11
                                }
                            }
                            GridLayout {
                                Layout.fillWidth: true
                                columns: root.narrow ? 1 : 3
                                columnSpacing: 10
                                rowSpacing: 4
                                AppTextField {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    Layout.maximumWidth: root.narrow ? 9999 : 170
                                    placeholderText: "TTL seconds"
                                    text: root.retTierDrafts[index]
                                          ? root.retTierDrafts[index].ttl : "0"
                                    accessibleName: modelData.label + " TTL seconds"
                                    onEditingFinished: root.updateRetTierDraft(
                                                           index, "ttl", text)
                                }
                                AppTextField {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    Layout.maximumWidth: root.narrow ? 9999 : 140
                                    placeholderText: "Priority"
                                    text: root.retTierDrafts[index]
                                          ? root.retTierDrafts[index].priority : "0"
                                    accessibleName: modelData.label + " priority"
                                    onEditingFinished: root.updateRetTierDraft(
                                                           index, "priority", text)
                                }
                                AppTextField {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    Layout.maximumWidth: root.narrow ? 9999 : 170
                                    placeholderText: "Min replicas"
                                    text: root.retTierDrafts[index]
                                          ? root.retTierDrafts[index].replicas : "0"
                                    accessibleName: modelData.label + " minimum complete replicas"
                                    onEditingFinished: root.updateRetTierDraft(
                                                           index, "replicas", text)
                                }
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Save default policy"
                            variant: "primary"
                            small: true
                            accessibleName: "Save structured retention default policy"
                            onClicked: root.saveRetentionPolicyStructured()
                        }
                        AppButton {
                            text: "Reload defaults"
                            variant: "ghost"
                            small: true
                            accessibleName: "Reload structured retention default policy"
                            onClicked: root.loadRetentionPolicyDraft()
                        }
                    }
                    Text {
                        text: "Advanced policy JSON (full policy object fallback)"
                        color: theme.text
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }
                    TextArea {
                        id: retentionPolicyArea
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.preferredHeight: 150
                        text: root.retPolicyJsonText
                        color: theme.text
                        selectionColor: theme.accent
                        selectByMouse: true
                        wrapMode: TextArea.NoWrap
                        font.family: "monospace"
                        font.pixelSize: 11
                        Accessible.role: Accessible.EditableText
                        Accessible.name: "Retention policy JSON"
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            AppButton {
                                text: "Reload"
                                small: true
                                accessibleName: "Reload retention policy"
                                onClicked: app.refreshRetentionSettings()
                            }
                            AppButton {
                                text: "Save policy"
                                variant: "primary"
                                small: true
                                accessibleName: "Save retention policy"
                                onClicked: root.saveRetentionPolicyJsonText()
                            }
                            Item { Layout.fillWidth: true }
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            visible: text.length > 0
                            text: app.retentionStatus
                            color: theme.textMuted
                            font.pixelSize: 10
                            wrapMode: Text.Wrap
                            Accessible.role: Accessible.StaticText
                            Accessible.name: "Retention status: " + text
                        }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 10
                        rowSpacing: 6
                        Text {
                            text: "This device's retention role"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            ComboBox {
                                id: retentionRoleCombo
                                Layout.fillWidth: true
                                Layout.maximumWidth: root.narrow ? 9999 : 240
                                model: root.retentionRoleNames
                                currentIndex: root.retentionRoleIndex(app.retentionRole)
                                Accessible.role: Accessible.ComboBox
                                Accessible.name: "Retention node role"
                                onActivated: function(index) {
                                    app.setRetentionRole(root.retentionRoleValues[index]);
                                }
                            }
                            InfoTip {
                                text: "Archive nodes keep protected content and serve as always-on replicas. Opportunistic desktop/Android devices defer duplicate automatic fetches when a synced archive already holds a complete copy. Limited storage skips automatic media fetching."
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.retentionInventorySummary()
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: "Retention inventory: " + text
                    }
                    Rectangle {
                        visible: root.retentionConflicts.length > 0
                        Layout.fillWidth: true
                        implicitHeight: conflictCol.implicitHeight + 20
                        radius: 9
                        color: "#2b2212"
                        border.width: 1
                        border.color: theme.amber

                        ColumnLayout {
                            id: conflictCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            spacing: 6

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    text: "Cross-device override conflicts (" +
                                          root.retentionConflicts.length + ")"
                                    color: theme.amber
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.Wrap
                                }
                                AppButton {
                                    text: "Dismiss"
                                    variant: "ghost"
                                    small: true
                                    accessibleName: "Dismiss retention override conflicts"
                                    onClicked: app.clearRetentionConflicts()
                                }
                            }
                            Repeater {
                                model: root.retentionConflicts
                                delegate: Text {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: root.formatRetentionConflict(modelData)
                                    color: theme.text
                                    font.pixelSize: 10
                                    wrapMode: Text.Wrap
                                    Accessible.role: Accessible.StaticText
                                    Accessible.name: "Retention override conflict: " + text
                                }
                            }
                        }
                    }
                    Text {
                        text: "Structured override editor"
                        color: theme.text
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 10
                        rowSpacing: 8
                        Text {
                            text: "Scope"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        ComboBox {
                            id: retentionScopeCombo
                            Layout.fillWidth: true
                            Layout.maximumWidth: root.narrow ? 9999 : 240
                            model: ["Post", "Author / OP"]
                            currentIndex: root.retScopeDraft === "author" ? 1 : 0
                            Accessible.role: Accessible.ComboBox
                            Accessible.name: "Retention override scope"
                            onActivated: function(index) {
                                root.retScopeDraft = index === 1 ? "author" : "post";
                            }
                        }
                        Text {
                            text: "Target ID"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: retentionIdField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            mono: true
                            placeholderText: "64-hex post id or author identity"
                            accessibleName: "Retention override id"
                        }
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 14
                        RowLayout {
                            spacing: 8
                            Toggle {
                                checked: root.retPinDraft
                                accessibleName: "Pin and protect this target"
                                onToggled: function(value) {
                                    root.retPinDraft = value;
                                }
                            }
                            Text {
                                text: "Pin / protect"
                                color: theme.text
                                font.pixelSize: 12
                            }
                        }
                        RowLayout {
                            spacing: 8
                            Toggle {
                                checked: root.retStopDraft
                                accessibleName: "Stop seeding this target"
                                onToggled: function(value) {
                                    root.retStopDraft = value;
                                }
                            }
                            Text {
                                text: "Stop seeding"
                                color: theme.text
                                font.pixelSize: 12
                            }
                        }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: root.narrow ? 1 : 2
                        columnSpacing: 10
                        rowSpacing: 8
                        Text {
                            text: "Auto-fetch"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        ComboBox {
                            id: retentionAutoFetchCombo
                            Layout.fillWidth: true
                            Layout.maximumWidth: root.narrow ? 9999 : 240
                            model: ["Inherit default", "On", "Off"]
                            currentIndex: root.retAutoFetchDraft
                            Accessible.role: Accessible.ComboBox
                            Accessible.name: "Retention override auto-fetch"
                            onActivated: function(index) {
                                root.retAutoFetchDraft = index;
                            }
                        }
                        Text {
                            text: "Priority (optional)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: retentionPriorityField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 240
                            placeholderText: "Inherit default"
                            accessibleName: "Retention override priority"
                            text: root.retPriorityDraft
                            onTextChanged: {
                                if (root.retPriorityDraft !== text)
                                    root.retPriorityDraft = text;
                            }
                        }
                        Text {
                            text: "TTL seconds (optional)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: retentionTtlField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 240
                            placeholderText: "Inherit default"
                            accessibleName: "Retention override TTL seconds"
                            text: root.retTtlDraft
                            onTextChanged: {
                                if (root.retTtlDraft !== text)
                                    root.retTtlDraft = text;
                            }
                        }
                        Text {
                            text: "Expires at (optional)"
                            color: theme.text
                            font.pixelSize: 12
                        }
                        AppTextField {
                            id: retentionExpiresField
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: root.narrow ? 9999 : 240
                            placeholderText: "YYYY-MM-DD HH:MM or Unix seconds"
                            accessibleName: "Retention override expiry"
                            text: root.retExpiresDraft
                            onTextChanged: {
                                if (root.retExpiresDraft !== text)
                                    root.retExpiresDraft = text;
                            }
                        }
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Save override"
                            variant: "primary"
                            small: true
                            accessibleName: "Save structured retention override"
                            onClicked: root.saveRetentionOverrideForm()
                        }
                        AppButton {
                            text: "Clear override"
                            variant: "ghost"
                            small: true
                            accessibleName: "Clear retention override"
                            onClicked: root.clearRetentionOverrideFromForm()
                        }
                        AppButton {
                            text: "Reset form"
                            variant: "ghost"
                            small: true
                            accessibleName: "Reset retention override editor"
                            onClicked: root.clearRetentionOverrideForm()
                        }
                    }
                    Text {
                        visible: root.retentionOverrides.length > 0
                        text: "Saved overrides (" + root.retentionOverrides.length + ")"
                        color: theme.textMuted
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                    Repeater {
                        model: root.retentionOverrides
                        delegate: RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: modelData.scope + " " +
                                      root.shortRetentionId(modelData.id) + " · " +
                                      root.formatRetentionOverride(modelData.value)
                                color: theme.textMuted
                                font.pixelSize: 10
                                wrapMode: Text.Wrap
                                Accessible.role: Accessible.StaticText
                                Accessible.name: modelData.scope + " override " +
                                                  modelData.id + ": " +
                                                  root.formatRetentionOverride(modelData.value)
                            }
                            AppButton {
                                text: "Edit"
                                variant: "ghost"
                                small: true
                                accessibleName: "Edit " + modelData.scope +
                                                " retention override"
                                onClicked: root.loadRetentionOverrideForm(
                                    modelData.value, modelData.scope, modelData.id)
                            }
                            AppButton {
                                text: "Clear"
                                variant: "ghost"
                                small: true
                                accessibleName: "Clear " + modelData.scope +
                                                " retention override"
                                onClicked: app.saveRetentionOverrideJson(
                                    modelData.scope, modelData.id,
                                    "{\"clear\":true}")
                            }
                        }
                    }
                }
            }

            Rectangle {
                visible: root.mobilePlatform
                Layout.fillWidth: true
                implicitHeight: mobileBackgroundCol.implicitHeight + 44
                radius: 14
                color: theme.surface
                border.width: 1
                border.color: theme.border

                ColumnLayout {
                    id: mobileBackgroundCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "Background sync"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        InfoTip {
                            text: "Peeria keeps a foreground notification while syncing, receiving messages and sharing retained media in the background. Allow notifications and exclude Peeria from aggressive battery optimization if background sync stops. Android may pause long-running background sync after its time limit; reopen Peeria to resume."
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            Layout.fillWidth: true
                            text: "Notifications"
                            iconName: "messages"
                            small: true
                            accessibleName: "Open Android notification settings for Peeria"
                            onClicked: app.openAndroidNotificationSettings()
                        }
                        AppButton {
                            Layout.fillWidth: true
                            text: "App & battery"
                            iconName: "settings"
                            variant: "secondary"
                            small: true
                            accessibleName: "Open Android app and battery settings for Peeria"
                            onClicked: app.openAndroidAppSettings()
                        }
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
                    anchors.margins: root.narrow ? 16 : 22
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "About"
                            color: theme.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        InfoTip {
                            text: "Independent, censorship-free peer-to-peer social, media and messaging app. Repository: github.com/antzi/p2pp"
                        }
                    }
                    Text {
                        text: "Peeria " + app.appVersion
                        color: theme.text
                        font.pixelSize: 13
                    }
                    Text {
                        visible: app.fDroidBuild
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: "Updates for this build are managed by F-Droid."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: "Version status: " + text
                    }
                    ColumnLayout {
                        visible: !app.fDroidBuild
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: app.versionCheckStatus.length > 0
                                  ? app.versionCheckStatus
                                  : "Check whether a newer Peeria version is available."
                            color: app.updateAvailable ? theme.amber : theme.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.Wrap
                            Accessible.role: Accessible.StaticText
                            Accessible.name: "Version status: " + text
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8
                            AppButton {
                                text: app.versionCheckBusy ? "Checking…" : "Check for updates"
                                iconName: "check"
                                small: true
                                enabled: !app.versionCheckBusy
                                accessibleName: "Check for Peeria updates"
                                onClicked: app.checkForUpdates()
                            }
                            AppButton {
                                visible: app.updateAvailable
                                text: "Open download page"
                                iconName: "share"
                                variant: "primary"
                                small: true
                                accessibleName: "Open Peeria download page"
                                onClicked: app.openExternalUrl(app.updateUrl)
                            }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: "Peeria is provided \"as is\", without warranty of any kind. The developers, maintainers, and contributors accept no liability for your use of the app, content you share or receive, peer or node actions, data loss, or third-party services; you are solely responsible for how you use Peeria and for complying with applicable law."
                        color: theme.textMuted
                        font.pixelSize: 11
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.StaticText
                        Accessible.name: "Legal disclaimer summary"
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "Legal disclaimer"
                            small: true
                            accessibleName: "Open the legal disclaimer and limitation of liability"
                            onClicked: disclaimerDialog.open()
                        }
                        AppButton {
                            text: "Open online"
                            variant: "ghost"
                            small: true
                            accessibleName: "Open the legal disclaimer on peeria.social"
                            onClicked: app.openExternalUrl("https://peeria.social/disclaimer")
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: "Your people. Your media. Your network — nobody else's."
                        color: theme.accent
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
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
        function onExpertModeChanged() {
            if (app.expertMode)
                root.refreshDiagnostics();
        }
        function onAiConfigChanged() {
            root.syncAiDraftFromApp();
        }
        function onRetentionSettingsChanged() {
            root.loadRetentionPolicyDraft();
            if (!retentionPolicyArea.activeFocus)
                retentionPolicyArea.text = root.retPolicyJsonText;
        }
        function onFolderPicked(path, name) {
            root.draftFolder = path;
            folderField.text = path;
            root.dirty = true;
            app.showToast("Folder imported for auto-share" +
                          (name && name.length > 0 ? ": " + name : ""));
        }
        function onFolderPickFailed(error) {
            app.showToast(error);
        }
        function onModerationAuditChanged() {
            root.moderationAuditItems = app.moderationAudit();
        }
    }

    Dialog {
        id: anchorDialog
        objectName: "identityAnchorDialog"
        width: Math.min(540, Overlay.overlay ? Overlay.overlay.width - 28 : 540)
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

        contentItem: ColumnLayout {
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    text: "Identity anchor"
                    color: theme.text
                    font.pixelSize: 18
                    font.weight: Font.Bold
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                }
                InfoTip {
                    text: "Device-held identity keeps root seeds on this device. Server-held identity links this app as a delegated device of a Peeria Node server. Moving a device-held identity requires restoring the exported migration bundle on the server first so both hold the same identity."
                }
            }
            Text {
                Layout.fillWidth: true
                text: app.identityAnchor === "server"
                      ? "This app is linked to a dedicated server as a delegated device."
                      : "This device holds your root identity."
                color: theme.text
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }

            ColumnLayout {
                visible: app.identityAnchor !== "server"
                Layout.fillWidth: true
                spacing: 8

                Text {
                    text: "Move identity / connect to a Peeria Node server"
                    color: theme.text
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
                AppTextField {
                    id: migrationUrlField
                    Layout.fillWidth: true
                    placeholderText: "https://peeria.example.com or http://VM-IP:8787"
                    accessibleName: "Migration server URL"
                }
                AppTextField {
                    id: migrationTokenField
                    Layout.fillWidth: true
                    placeholderText: "Server API token"
                    echoMode: TextInput.Password
                    accessibleName: "Migration server API token"
                }
                AppTextField {
                    id: migrationNameField
                    Layout.fillWidth: true
                    text: root.mobilePlatform ? "Android device" : "Desktop device"
                    placeholderText: "This device name on the server"
                    accessibleName: "Migrated device name"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Text {
                        visible: !root.mobilePlatform
                        text: "Migration bundle passphrase"
                        color: theme.textMuted
                        font.pixelSize: 11
                    }
                    InfoTip {
                        text: root.mobilePlatform
                              ? "To move a device-held identity to a server, export the migration bundle from the desktop app, restore it on the Peeria Node server with peeria-recovery.py restore-bundle, start the server, then return here and tap Move identity to server."
                              : "Export an encrypted migration bundle, stop the Peeria Node server and restore it with peeria-recovery.py restore-bundle --bundle <file> --data-dir <server-data-dir> --force, start the server, then tap Move identity to server. Your local root seeds are backed up as .pre-migration.bak and the app restarts as a delegated device."
                    }
                }
                AppTextField {
                    id: migrationPassField
                    visible: !root.mobilePlatform
                    Layout.fillWidth: true
                    placeholderText: "Passphrase used to encrypt/restore the bundle"
                    echoMode: TextInput.Password
                    accessibleName: "Migration bundle passphrase"
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    AppButton {
                        visible: !root.mobilePlatform
                        text: "Save migration bundle…"
                        iconName: "download"
                        keepText: true
                        small: true
                        enabled: migrationPassField.text.length > 0
                        accessibleName: "Export encrypted identity migration bundle"
                        onClicked: migrationBundleDialog.open()
                    }
                    AppButton {
                        text: app.anchorMigrationBusy ? "Working…" : "Move identity to server"
                        iconName: "link"
                        keepText: true
                        variant: "primary"
                        small: true
                        enabled: !app.anchorMigrationBusy &&
                                 migrationUrlField.text.trim().length > 0 &&
                                 migrationTokenField.text.length > 0
                        accessibleName: "Move this identity to the configured Peeria Node server"
                        onClicked: app.moveIdentityToServer(
                            migrationUrlField.text, migrationTokenField.text,
                            migrationNameField.text)
                    }
                }
            }

            ColumnLayout {
                visible: app.identityAnchor === "server"
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    text: app.primaryLinkStatus.length > 0
                          ? app.primaryLinkStatus
                          : "Dedicated server sync is not configured yet"
                    color: theme.text
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
                InfoTip {
                    text: "To return to a device-held identity, export a recovery bundle from the server Web UI and restore it on this device with the desktop recovery helper (peeria-recovery.py migrate-to-device)."
                }
            }

            Text {
                visible: app.anchorMigrationStatus.length > 0
                Layout.fillWidth: true
                text: app.anchorMigrationStatus
                color: theme.text
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Text {
                visible: app.anchorMigrationError.length > 0
                Layout.fillWidth: true
                text: app.anchorMigrationError
                color: theme.red
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                AppButton {
                    visible: app.migrationRestartRequired
                    text: "Restart Peeria"
                    iconName: "refresh"
                    keepText: true
                    variant: "primary"
                    onClicked: app.restartApp()
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    text: "Close"
                    variant: "ghost"
                    onClicked: anchorDialog.close()
                }
            }
        }
    }

    FileDialog {
        id: migrationBundleDialog
        title: "Save identity migration bundle"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "json"
        nameFilters: ["JSON files (*.json)"]
        onAccepted: app.exportMigrationBundle(migrationPassField.text, selectedFile)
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

    DisclaimerDialog {
        id: disclaimerDialog
    }

}
