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


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-retention-api-"))
    node = Node(p2ppd, root / "node", "retention-token")
    try:
        node.start()
        status, settings = node.get("/api/retention")
        check(status == 200 and settings.get("v") == 1 and
              settings.get("policy", {}).get("tiers", {}).get("own", {}).get("protected_tier") is True and
              settings["policy"]["tiers"]["endorsed_contact"]["min_complete_replicas"] == 3 and
              settings["policy"]["auto_fetch_on_comment"] is True,
              "retention API exposes editable defaults")

        status, updated = node.post("/api/retention/policy", {
            "tiers": {"regular_contact": {"ttl_seconds": 123456}},
            "auto_fetch_on_comment": False,
            "commented_retention_seconds": 777,
        })
        check(status == 200 and
              updated["policy"]["tiers"]["regular_contact"]["ttl_seconds"] == 123456 and
              updated["policy"]["tiers"]["endorsed_contact"]["ttl_seconds"] == 7776000 and
              updated["policy"]["auto_fetch_on_comment"] is False and
              updated["policy"]["commented_retention_seconds"] == 777,
              "retention policy accepts partial user edits")

        status, bad = node.post("/api/retention/policy", {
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

        settings_path = Path(node.data_dir) / "retention_policy.json"
        check(settings_path.is_file() and
              stat.S_IMODE(settings_path.stat().st_mode) == 0o600,
              "retention policy file is persisted mode 0600")

        # Auto-fetch opt-out controls media retention on comment.  The test node
        # owns the collection so blocks are present; the hook's pin marks that
        # the policy allowed automatic retention.
        asset = root / "retention-media.bin"
        asset.write_bytes(bytes((i * 13 + 1) % 256 for i in range(180 * 1024)))
        status, made = node.post("/api/catalog/collections/local", {
            "title": "Retention media",
            "files": [{
                "path": str(asset),
                "collection_path": "media/retention-media.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        collection_id = made.get("id", "")
        status, post = node.post("/api/catalog/posts", {
            "text": "retention policy post",
            "media": [{
                "collection": collection_id,
                "path": "media/retention-media.bin",
                "name": "retention-media.bin",
                "size": asset.stat().st_size,
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        post_id = post.get("id", "")
        check(status == 200 and len(post_id) == 64,
              "retention test post created")
        wait_until(lambda: any(
            e.get("id") == post_id
            for e in node.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=20, description="retention post flushes")

        # auto_fetch_on_comment is currently disabled by the policy edit above.
        status, _ = node.post("/api/catalog/comments", {
            "post_id": post_id, "text": "comment with auto-fetch opted out"})
        check(status == 200, "comment accepted with auto-fetch opted out")
        time.sleep(1.0)
        info = node.get("/api/catalog/collections/" + collection_id)[1]
        check(info.get("pinned") is False,
              "auto-fetch opt-out does not pin original media")

        # Explicit post override auto_fetch=true beats global opt-out.
        status, _ = node.post("/api/retention/override", {
            "scope": "post", "id": post_id, "auto_fetch": True})
        check(status == 200, "post auto_fetch override set")
        status, _ = node.post("/api/catalog/comments", {
            "post_id": post_id, "text": "comment with explicit post fetch override"})
        check(status == 200, "second comment accepted")
        wait_until(lambda: node.get(
            "/api/catalog/collections/" + collection_id)[1].get("pinned") is True,
            timeout=15, description="post auto_fetch override pins media")

        status, plan = node.get("/api/retention/plan?post_id=" + post_id)
        post_plan = next((p for p in plan.get("posts", [])
                          if p.get("post_id") == post_id), {})
        col_plan = next((c for c in plan.get("collections", [])
                         if c.get("collection") == collection_id), {})
        check(status == 200 and
              post_plan.get("decision", {}).get("protected_item") is True and
              post_plan.get("decision", {}).get("keep") is True and
              "author:own" in post_plan.get("decision", {}).get("reasons", []) and
              col_plan.get("pinned") is True and col_plan.get("complete") is True,
              "retention plan exposes explainable post and collection decisions")

        # Persistence across restart.
        node.stop()
        node.start()
        status, reloaded = node.get("/api/retention")
        check(status == 200 and
              reloaded["policy"]["auto_fetch_on_comment"] is False and
              reloaded["post_overrides"][override_post].get("pin") is True and
              reloaded["author_overrides"][override_author].get("stop_seeding") is True,
              "retention policy and overrides survive restart")

        status, cleared = node.post("/api/retention/override", {
            "scope": "post", "id": override_post, "clear": True})
        check(status == 200 and override_post not in cleared.get("post_overrides", {}),
              "retention override can be cleared")

        print("test_retention_api: all checks passed")
        return 0
    finally:
        node.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
