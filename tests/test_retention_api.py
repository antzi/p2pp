#!/usr/bin/env python3
"""Retention settings/override API and auto-fetch opt-out checks."""

from __future__ import annotations

import json
import os
import shutil
import stat
import sys
import tempfile
import time
from pathlib import Path

from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def connect_pair(a, b):
    a_pk = a.state()["identity_pk"]
    b_pk = b.state()["identity_pk"]
    a.post("/api/peers/connect", {"pk": b_pk, "host": "127.0.0.1", "port": b.tcp})
    b.post("/api/peers/connect", {"pk": a_pk, "host": "127.0.0.1", "port": a.tcp})


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-retention-api-"))
    node = Node(p2ppd, root / "node", "retention-token")
    author = Node(p2ppd, root / "author", "author-token")
    try:
        node.start()
        author.start()
        status, settings = node.get("/api/retention")
        check(status == 200 and settings.get("v") == 1 and
              isinstance(settings.get("conflicts"), list) and
              len(settings["conflicts"]) == 0 and
              settings.get("policy", {}).get("tiers", {}).get("own", {}).get("protected_tier") is True and
              settings["policy"]["tiers"]["endorsed_contact"]["min_complete_replicas"] == 3 and
              settings["policy"]["auto_fetch_on_comment"] is True and
              settings["policy"]["comment_attachment_retention_seconds"] == 2592000 and
              settings["policy"]["comment_attachment_priority"] == 8,
              "retention API exposes editable defaults and empty conflict list")

        status, updated = node.post("/api/retention/policy", {
            "tiers": {"regular_contact": {"ttl_seconds": 123456}},
            "auto_fetch_on_comment": False,
            "commented_retention_seconds": 777,
            "comment_attachment_retention_seconds": 456,
            "comment_attachment_priority": 3,
        })
        check(status == 200 and
              updated["policy"]["tiers"]["regular_contact"]["ttl_seconds"] == 123456 and
              updated["policy"]["tiers"]["endorsed_contact"]["ttl_seconds"] == 7776000 and
              updated["policy"]["auto_fetch_on_comment"] is False and
              updated["policy"]["commented_retention_seconds"] == 777 and
              updated["policy"]["comment_attachment_retention_seconds"] == 456 and
              updated["policy"]["comment_attachment_priority"] == 3,
              "retention policy accepts partial user edits")

        status, _ = node.post("/api/retention/policy", {
            "tiers": {"regular_contact": {"ttl_seconds": -1}}})
        check(status == 400, "retention policy rejects negative TTL")

        override_post = "a" * 64
        override_author = "b" * 64
        status, updated = node.post("/api/retention/override", {
            "scope": "post", "id": override_post, "pin": True, "priority": 88})
        check(status == 200 and
              updated["post_overrides"][override_post].get("pin") is True and
              updated["post_overrides"][override_post].get("priority") == 88,
              "per-post retention override is stored")
        status, updated = node.post("/api/retention/override", {
            "scope": "author", "id": override_author,
            "stop_seeding": True, "expires_at": 2000000000})
        check(status == 200 and
              updated["author_overrides"][override_author].get("stop_seeding") is True and
              updated["author_overrides"][override_author].get("expires_at") == 2000000000,
              "per-author retention override is stored")
        status, _ = node.post("/api/retention/override", {
            "scope": "post", "id": "bad", "pin": True})
        check(status == 400, "retention override validates ids")

        override_replace = "d" * 64
        status, replaced = node.post("/api/retention/override", {
            "scope": "post", "id": override_replace,
            "pin": True, "priority": 88})
        check(status == 200 and
              replaced["post_overrides"][override_replace].get("pin") is True and
              replaced["post_overrides"][override_replace].get("priority") == 88,
              "structured override fields store pin and priority")
        status, replaced = node.post("/api/retention/override", {
            "scope": "post", "id": override_replace, "replace": True,
            "stop_seeding": True, "auto_fetch": False, "ttl_seconds": 0})
        check(status == 200 and
              replaced["post_overrides"][override_replace] == {
                  "stop_seeding": True, "auto_fetch": False, "ttl_seconds": 0},
              "structured replace override clears unselected fields")
        status, replaced = node.post("/api/retention/override", {
            "scope": "post", "id": override_replace, "replace": True})
        check(status == 200 and
              override_replace not in replaced.get("post_overrides", {}),
              "empty structured replace override clears the entry")
        status, cleared_conflicts = node.post(
            "/api/retention/conflicts/clear", {})
        check(status == 200 and
              isinstance(cleared_conflicts.get("conflicts"), list) and
              len(cleared_conflicts["conflicts"]) == 0,
              "retention conflict dismiss endpoint returns empty conflicts")

        settings_path = Path(node.data_dir) / "retention_policy.json"
        check(settings_path.is_file() and
              stat.S_IMODE(settings_path.stat().st_mode) == 0o600,
              "retention policy file is persisted mode 0600")

        # Own post plan: protected indefinite retention.
        own_asset = root / "own-retention.bin"
        own_asset.write_bytes(b"own" * 4096)
        status, own_made = node.post("/api/catalog/collections/local", {
            "title": "Own retention media",
            "files": [{
                "path": str(own_asset),
                "collection_path": "media/own-retention.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        own_collection = own_made.get("id", "")
        status, own_post = node.post("/api/catalog/posts", {
            "text": "own retention plan post",
            "media": [{
                "collection": own_collection,
                "path": "media/own-retention.bin",
                "name": "own-retention.bin",
                "size": own_asset.stat().st_size,
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        own_post_id = own_post.get("id", "")
        wait_until(lambda: any(
            e.get("id") == own_post_id
            for e in node.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=20, description="own retention post flushes")
        status, plan = node.get("/api/retention/plan?post_id=" + own_post_id)
        own_plan = next((p for p in plan.get("posts", [])
                         if p.get("post_id") == own_post_id), {})
        own_col_plan = next((c for c in plan.get("collections", [])
                             if c.get("collection") == own_collection), {})
        check(status == 200 and
              own_plan.get("decision", {}).get("protected_item") is True and
              own_plan.get("decision", {}).get("keep") is True and
              "author:own" in own_plan.get("decision", {}).get("reasons", []) and
              own_col_plan.get("complete") is True,
              "retention plan exposes explainable post and collection decisions")

        # Remote media post: auto_fetch_on_comment is currently disabled, so
        # commenting must not fetch or pin the original blocks.
        node_pk = node.state()["identity_pk"]
        author_pk = author.state()["identity_pk"]
        node.post("/api/contacts", {"pk": author_pk, "name": "Author"})
        author.post("/api/contacts", {"pk": node_pk, "name": "Node"})
        connect_pair(node, author)
        remote_asset = root / "remote-retention.bin"
        remote_asset.write_bytes(bytes((i * 29 + 5) % 256 for i in range(200 * 1024)))
        status, made = author.post("/api/catalog/collections/local", {
            "title": "Remote retention media",
            "files": [{
                "path": str(remote_asset),
                "collection_path": "media/remote-retention.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        remote_collection = made.get("id", "")
        status, post = author.post("/api/catalog/posts", {
            "text": "remote retention policy post",
            "media": [{
                "collection": remote_collection,
                "path": "media/remote-retention.bin",
                "name": "remote-retention.bin",
                "size": remote_asset.stat().st_size,
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        remote_post_id = post.get("id", "")
        check(status == 200 and len(remote_post_id) == 64,
              "remote retention test post created")
        wait_until(lambda: any(
            e.get("id") == remote_post_id
            for e in node.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=25, description="node receives remote retention post")
        wait_until(lambda: node.get(
            "/api/catalog/collections/" + remote_collection)[1].get("blocks_known") is True,
            timeout=25, description="node receives remote collection manifest")

        status, _ = node.post("/api/catalog/comments", {
            "post_id": remote_post_id,
            "text": "comment with auto-fetch opted out"})
        check(status == 200, "comment accepted with auto-fetch opted out")
        time.sleep(1.5)
        info = node.get("/api/catalog/collections/" + remote_collection)[1]
        check(info.get("blocks_present", 1) == 0 and info.get("pinned") is False,
              "auto-fetch opt-out does not fetch or pin original media")

        # Explicit post override auto_fetch=true beats global opt-out.
        status, _ = node.post("/api/retention/override", {
            "scope": "post", "id": remote_post_id, "auto_fetch": True})
        check(status == 200, "post auto_fetch override set")
        status, _ = node.post("/api/catalog/comments", {
            "post_id": remote_post_id,
            "text": "comment with explicit post fetch override"})
        check(status == 200, "second comment accepted")
        wait_until(lambda: node.get(
            "/api/catalog/collections/" + remote_collection)[1].get("blocks_present", 0) >=
            node.get("/api/catalog/collections/" + remote_collection)[1].get("block_count", 1),
            timeout=25, description="post auto_fetch override fetches media")

        status, plan = node.get("/api/retention/plan?post_id=" + remote_post_id)
        remote_plan = next((p for p in plan.get("posts", [])
                            if p.get("post_id") == remote_post_id), {})
        remote_col_plan = next((c for c in plan.get("collections", [])
                                if c.get("collection") == remote_collection), {})
        check(status == 200 and
              remote_plan.get("decision", {}).get("auto_fetch") is True and
              remote_plan.get("decision", {}).get("keep") is True and
              remote_col_plan.get("complete") is True and
              remote_col_plan.get("pinned") is False,
              "policy-managed fetch retains media without forcing a manual pin")

        # Protected content that cannot fit any owned quota is surfaced as an
        # explicit warning rather than silently evicted/left unretained.
        big_asset = root / "big-retention.bin"
        big_asset.write_bytes(bytes((i * 17 + 3) % 256
                                    for i in range(1200 * 1024)))
        status, big_made = author.post("/api/catalog/collections/local", {
            "title": "Big retention media",
            "files": [{
                "path": str(big_asset),
                "collection_path": "media/big-retention.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        big_collection = big_made.get("id", "")
        status, big_post = author.post("/api/catalog/posts", {
            "text": "big protected retention post",
            "media": [{
                "collection": big_collection,
                "path": "media/big-retention.bin",
                "name": "big-retention.bin",
                "size": big_asset.stat().st_size,
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        big_post_id = big_post.get("id", "")
        check(status == 200 and len(big_post_id) == 64,
              "big protected retention test post created")
        wait_until(lambda: any(
            e.get("id") == big_post_id
            for e in node.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=25, description="node receives big protected post")
        wait_until(lambda: node.get(
            "/api/catalog/collections/" + big_collection)[1].get("blocks_known") is True,
            timeout=25, description="node receives big collection manifest")
        status, _ = node.post("/api/retention/override", {
            "scope": "post", "id": big_post_id, "pin": True})
        check(status == 200, "big post protected by pin override")
        status, _ = node.post("/api/settings", {"cache_quota_mb": 1})
        check(status == 200, "node quota lowered below protected media size")
        status, plan = node.get(
            "/api/retention/plan?post_id=" + big_post_id)
        warnings = plan.get("warnings", [])
        check(status == 200 and any(
            w.get("code") == "protected_item_cannot_fit" and
            w.get("collection") == big_collection and
            int(w.get("size_bytes", 0)) >= 1200 * 1024
            for w in warnings),
            "retention plan warns when protected content cannot fit owned quota")
        node.post("/api/settings", {"cache_quota_mb": 0})

        # Persistence across restart.
        node.stop()
        node.start()
        status, reloaded = node.get("/api/retention")
        check(status == 200 and
              reloaded["policy"]["auto_fetch_on_comment"] is False and
              reloaded["post_overrides"][override_post].get("pin") is True and
              reloaded["author_overrides"][override_author].get("stop_seeding") is True and
              reloaded["post_overrides"][remote_post_id].get("auto_fetch") is True,
              "retention policy and overrides survive restart")

        status, cleared = node.post("/api/retention/override", {
            "scope": "post", "id": override_post, "clear": True})
        check(status == 200 and override_post not in cleared.get("post_overrides", {}),
              "retention override can be cleared")

        web = (ROOT / "server/web/index.html").read_text(encoding="utf-8")
        settings = (ROOT / "qml/pages/SettingsPage.qml").read_text(encoding="utf-8")
        check("retention-override-pin" in web and
              "retention-override-stop" in web and
              "retention-override-auto-fetch" in web and
              "retention-override-priority" in web and
              "retention-override-ttl" in web and
              "retention-override-expires" in web and
              "buildRetentionOverridePayload" in web and
              "replace: true" in web and
              "retention-override-json" not in web and
              "retention-conflicts" in web and
              "formatRetentionConflict" in web and
              "clear-retention-conflicts" in web,
              "Node Web UI uses structured override fields and conflict display")
        check("retention-policy-structured" in web and
              "save-retention-policy-structured" in web and
              "renderRetentionPolicyStructured" in web and
              "buildRetentionPolicyStructuredPayload" in web and
              "RETENTION_TIER_DEFS" in web and
              "RETENTION_ENGAGEMENT_DEFS" in web and
              "Comment attachment (explicit load only)" in web and
              "ret-policy-auto-fetch-share" in web and
              "ret-policy-freshness" in web and
              "ret-tier-" in web and
              "ret-eng-" in web and
              "Default policy (structured)" in web and
              "Advanced policy JSON" in web and
              "catalog-collection-cleanup" in web and
              "/api/catalog/collections/cleanup" in web,
              "Node Web UI edits default retention policy with structured fields/JSON fallback and cleanup")
        check("Structured override editor" in settings and
              "retPinDraft" in settings and "retStopDraft" in settings and
              "retAutoFetchDraft" in settings and
              "retPriorityDraft" in settings and "retTtlDraft" in settings and
              "retExpiresDraft" in settings and
              "saveRetentionOverrideForm" in settings and
              "replace: true" in settings and
              "loadRetentionOverrideForm" in settings and
              "retentionConflicts" in settings and
              "formatRetentionConflict" in settings and
              "clearRetentionConflicts" in settings and
              "retentionOverrideField" not in settings and
              "retentionRoleCombo" in settings and
              "setRetentionRole" in settings and
              "retentionInventorySummary" in settings and
              "retentionInventoryJson" in settings,
              "Desktop Settings uses structured override fields, conflict display and retention role/inventory")
        check("Default policy (structured)" in settings and
              "retPolicyAutoShare" in settings and
              "retPolicyPeerReview" in settings and
              "retPolicyFreshnessDraft" in settings and
              "retTierDrafts" in settings and
              "retEngagementDrafts" in settings and
              "Comment attachment (explicit load only)" in settings and
              "loadRetentionPolicyDraft" in settings and
              "updateRetTierDraft" in settings and
              "updateRetEngagementDraft" in settings and
              "saveRetentionPolicyStructured" in settings and
              "retPolicyJsonText" in settings and
              "saveRetentionPolicyJsonText" in settings and
              "parsed.policy && typeof parsed.policy" in settings and
              "Advanced policy JSON" in settings,
              "Desktop Settings edits default retention policy with structured fields and fixed JSON fallback")
        app_h = (ROOT / "desktop-qml/src/app_controller.h").read_text(encoding="utf-8")
        app_cpp = (ROOT / "desktop-qml/src/app_controller.cpp").read_text(encoding="utf-8")
        cc_h = (ROOT / "common/catalog_client.h").read_text(encoding="utf-8")
        cc_cpp = (ROOT / "common/catalog_client.cpp").read_text(encoding="utf-8")
        sync_h = (ROOT / "desktop-qml/src/own_device_sync.h").read_text(encoding="utf-8")
        sync_cpp = (ROOT / "desktop-qml/src/own_device_sync.cpp").read_text(encoding="utf-8")
        check("retentionRole" in app_h and "retentionInventoryJson" in app_h and
              "setRetentionRole" in app_cpp and
              "applyRetentionInventorySyncJson" in app_cpp and
              "retentionInventory" in sync_h and
              "retention_inventory" in sync_cpp and
              "applyRetentionNodeRequest" in cc_h and
              "retentionPlacementAllowsFetch" in cc_h and
              "retention_node.json" in cc_cpp and
              'm_retention_role = "opportunistic"' in cc_h and
              "retentionInventorySyncJson" in cc_cpp and
              "retentionInventoryJson" in cc_cpp and
              "cleanupLocalCollections" in cc_h and
              "comment_only_collection_ids" in cc_cpp and
              "collection_cleanup" in cc_cpp,
              "Desktop/Android retention role, inventory sync and placement gating are wired")

        print("test_retention_api: all checks passed")
        return 0
    finally:
        author.stop()
        node.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
