#!/usr/bin/env python3
"""Integration checks for signed post-swarm comments, reactions and replies.

Covers publishing top-level comments/replies/content reactions/post assessments,
validation, feed exclusion, catalog-sync propagation to a paired delegated
device, and activity published from the delegated device syncing back to the
primary.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import urllib.request
from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def raw_get(node, path):
    req = urllib.request.Request(node.base + path,
                                 headers={"X-Peeria-Token": node.token})
    with urllib.request.urlopen(req, timeout=20) as resp:
        return resp.status, resp.read()


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-comments-test-"))
    primary = Node(p2ppd, root / "primary", "comments-primary-token")
    device = Node(p2ppd, root / "device", "comments-device-token")
    try:
        primary.start()
        status, post = primary.post("/api/catalog/posts", {
            "text": "post with comments"})
        post_id = post.get("id", "")
        check(status == 200 and len(post_id) == 64,
              "primary publishes a catalog post for comment threads")
        wait_until(lambda: any(
            e.get("id") == post_id
            for e in primary.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=15, description="post flushes into catalog feed")

        status, comment = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "first comment"})
        comment_id = comment.get("id", "")
        check(status == 200 and len(comment_id) == 64 and
              comment.get("kind") == "comment",
              "primary publishes signed top-level comment")
        wait_until(lambda: any(
            c.get("id") == comment_id
            for c in primary.get("/api/catalog/comments?post_id=" + post_id)[1].get("comments", [])),
            timeout=15, description="top-level comment flushes")
        status, reply = primary.post("/api/catalog/comments", {
            "post_id": post_id, "parent_id": comment_id, "text": "reply comment"})
        reply_id = reply.get("id", "")
        check(status == 200 and len(reply_id) == 64,
              "primary publishes threaded reply comment")

        def primary_comments():
            status, data = primary.get("/api/catalog/comments?post_id=" + post_id)
            comments = data.get("comments", [])
            return data if status == 200 and len(comments) >= 2 else None

        data = wait_until(primary_comments, timeout=15,
                          description="reply comment flushes into comments API")
        rows = {c.get("id"): c for c in data.get("comments", [])}
        first = rows.get(comment_id, {})
        second = rows.get(reply_id, {})
        check(first.get("text") == "first comment" and
              second.get("text") == "reply comment" and
              first.get("device_cert") and len(first.get("sig", "")) == 128 and
              second.get("device_cert") and len(second.get("sig", "")) == 128,
              "comments are signed post-activity records with text and parent metadata")
        reply_extra = json.loads(second.get("extra", "{}"))
        check(reply_extra.get("post_id") == post_id and
              reply_extra.get("parent_id") == comment_id,
              "reply stores post_id and parent_id metadata")
        status, reaction = primary.post("/api/catalog/reactions", {
            "post_id": post_id, "reaction": "👍"})
        check(status == 200 and reaction.get("kind") == "reaction",
              "primary publishes a content reaction activity")
        status, assessment = primary.post("/api/catalog/reactions", {
            "post_id": post_id, "reaction": "trust", "scope": "post"})
        check(status == 200 and assessment.get("kind") == "assessment",
              "primary publishes a post-quality assessment activity")

        def primary_activity():
            status, data = primary.get("/api/catalog/activity?post_id=" + post_id)
            kinds = [r.get("kind") for r in data.get("records", [])]
            return data if status == 200 and "reaction" in kinds and \
                "assessment" in kinds else None

        act = wait_until(primary_activity, timeout=15,
                         description="activity API exposes reactions and assessments")
        scopes = {r.get("kind"): json.loads(r.get("extra", "{}")).get("scope")
                  for r in act.get("records", []) if r.get("kind") != "comment"}
        check(scopes.get("reaction") == "content" and
              scopes.get("assessment") == "post",
              "activity API separates content reactions from post assessments")

        _, feed = primary.get("/api/catalog/feed?limit=50")
        feed_kinds = {e.get("kind") for e in feed.get("entries", [])}
        check(not ({"comment", "reaction", "assessment"} & feed_kinds) and
              any(e.get("id") == post_id for e in feed.get("entries", [])),
              "main feed excludes post activity while keeping the post")

        status, _ = primary.post("/api/catalog/comments", {
            "post_id": "not-a-post", "text": "bad"})
        check(status == 400, "comment rejects invalid post_id")
        status, _ = primary.post("/api/catalog/comments", {
            "post_id": "f" * 64, "text": "unknown"})
        check(status == 400, "comment rejects post that is not held locally")
        status, _ = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "   "})
        check(status == 400, "comment rejects empty text")
        status, _ = primary.post("/api/catalog/comments", {
            "post_id": post_id, "parent_id": "bad-parent", "text": "bad"})
        check(status == 400, "comment rejects invalid parent_id")
        status, _ = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "x" * 17000})
        check(status == 400, "comment rejects text above the 16 KiB limit")

        # Commenter-owned attachment collections, bounded signed comment refs,
        # media-only comments and explicit attachment fetch API.
        asset = root / "comment-photo.png"
        asset.write_bytes(b"\x89PNG\r\n\x1a\n" + bytes(range(256)) * 256)
        status, made = primary.post("/api/catalog/collections/local", {
            "title": "Comment photo",
            "files": [{
                "path": str(asset),
                "collection_path": "media/comment-photo.png",
                "mime": "image/png",
                "kind": "image",
            }],
        })
        collection_id = made.get("id", "")
        check(status == 200 and len(collection_id) == 64,
              "commenter publishes an attachment collection locally")
        media_ref = {
            "collection": collection_id,
            "path": "media/comment-photo.png",
            "name": "comment-photo.png",
            "size": asset.stat().st_size,
            "mime": "image/png",
            "kind": "image",
        }
        status, media_comment = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "", "media": [media_ref],
        })
        media_comment_id = media_comment.get("id", "")
        check(status == 200 and len(media_comment_id) == 64,
              "comment accepts a media-only comment with a known collection ref")
        status, media_data = primary.get(
            "/api/catalog/comments?post_id=" + post_id)
        media_row = next((c for c in media_data.get("comments", [])
                          if c.get("id") == media_comment_id), {})
        media_key = collection_id + ":media/comment-photo.png"
        media_info = (media_data.get("media_info") or {}).get(media_key, {})
        check(media_row.get("media") and
              len(media_row["media"]) == 1 and
              media_row["media"][0].get("collection") == collection_id and
              media_info.get("available") is True and
              media_info.get("kind") == "image",
              "comment media refs survive signing and expose attachment status")
        status, fetched = primary.post(
            "/api/catalog/comments/attachment/fetch", {
                "post_id": post_id,
                "activity_id": media_comment_id,
                "collection": collection_id,
                "path": "media/comment-photo.png",
            })
        check(status == 200 and fetched.get("ok") is True,
              "explicit comment attachment fetch endpoint serves the commenter collection")

        status, plan = primary.get("/api/retention/plan?post_id=" + post_id)
        col_plan = next((c for c in plan.get("collections", [])
                         if c.get("collection") == collection_id), {})
        reasons = col_plan.get("reasons", [])
        check(status == 200 and col_plan.get("keep") is True and
              col_plan.get("auto_fetch") is False and
              "comment_attachment" in reasons and
              "comment_attachment:owned" in reasons,
              "retention plan protects commenter-owned attachment without auto-fetch")
        status, inv = primary.get("/api/retention/inventory")
        check(status == 200 and
              collection_id in inv.get("local", {}).get(
                  "comment_only_collection_ids", []) and
              inv.get("local", {}).get("comment_only_collections", 0) >= 1 and
              "unique_comment_only_collections" in inv.get("aggregate", {}),
              "retention inventory advertises comment-only attachment availability")

        status, bad = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "too many",
            "media": [media_ref] * 5,
        })
        check(status == 400 and "too many" in bad.get("error", "").lower(),
              "comment rejects more than 4 attachment references")
        status, bad = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "unknown collection",
            "media": [dict(media_ref, collection="a" * 64)],
        })
        check(status == 400 and "collection" in bad.get("error", "").lower(),
              "comment rejects an attachment collection not held locally")
        status, bad = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "mismatched size",
            "media": [dict(media_ref, size=1)],
        })
        check(status == 400 and "size" in bad.get("error", "").lower(),
              "comment rejects attachment metadata that does not match the collection")

        path_asset = root / "comment-path.jpg"
        path_asset.write_bytes(
            b"\xff\xd8\xff\xe0\x00\x10JFIF\x00"
            b"\x01\x01\x00\x00\x01\x00\x01\x00\x00"
            b"\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00"
            b"\x11\x22\x33\xff\xd9")
        status, path_comment = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "shared file attachment",
            "media_paths": [str(path_asset)],
        })
        path_activity = path_comment.get("activity") or {}
        check(status == 200 and len(path_activity.get("media") or []) == 1 and
              path_activity["media"][0].get("kind") == "image",
              "comment media_paths publishes a commenter-owned collection and ref")
        path_collection_id = (path_activity.get("media") or [{}])[0].get("collection", "")
        status, path_collection = primary.get(
            "/api/catalog/collections/" + path_collection_id)
        check(status == 200 and
              (path_collection.get("collection") or {}).get("author") ==
              primary.state()["identity_pk"],
              "comment attachment collection is authored by the commenter")

        # New image comment attachments strip EXIF/text metadata by default and
        # carry optional per-attachment alt text; callers can opt out.
        import struct

        def png_chunk(kind, data):
            return (struct.pack(">I", len(data)) + kind + data +
                    b"\x00\x00\x00\x00")

        meta_bytes = (b"\x89PNG\r\n\x1a\n" +
                      png_chunk(b"IHDR", b"\x00" * 13) +
                      png_chunk(b"tEXt", b"Comment\x00SECRET-LOCATION") +
                      png_chunk(b"IDAT", b"\x11\x22\x33\x44") +
                      png_chunk(b"IEND", b""))
        meta_asset = root / "comment-meta.png"
        meta_asset.write_bytes(meta_bytes)
        status, meta_comment = primary.post("/api/catalog/comments", {
            "post_id": post_id,
            "text": "image with alt text",
            "media_paths": [{"path": str(meta_asset), "name": "comment-meta.png"}],
            "media_alt": ["A tiny diagram of the network"],
        })
        meta_activity = meta_comment.get("activity") or {}
        meta_extra = json.loads(meta_activity.get("extra", "{}"))
        meta_ref = (meta_activity.get("media") or [{}])[0]
        meta_comment_id = meta_comment.get("id", "")
        check(status == 200 and len(meta_comment_id) == 64 and
              meta_extra.get("media_alt") == ["A tiny diagram of the network"] and
              meta_ref.get("size", 0) < len(meta_bytes),
              "comment media_alt is signed and image metadata stripping shrinks attachment")
        status, stored_meta = raw_get(
            primary, "/api/catalog/collections/" + meta_ref.get("collection", "") +
            "/files/" + meta_ref.get("path", ""))
        check(status == 200 and b"SECRET-LOCATION" not in stored_meta and
              stored_meta.startswith(b"\x89PNG\r\n\x1a\n") and
              len(stored_meta) == meta_ref.get("size"),
              "stripped image attachment has no metadata and matches signed size")
        sanitized_dir = primary.data_dir / "sanitized_media"
        sanitized_before = len(list(sanitized_dir.glob("*"))) if sanitized_dir.is_dir() else 0
        status, keep_comment = primary.post("/api/catalog/comments", {
            "post_id": post_id,
            "text": "metadata kept opt-out",
            "media_paths": [str(meta_asset)],
            "strip_metadata": False,
        })
        keep_ref = ((keep_comment.get("activity") or {}).get("media") or [{}])[0]
        status2, kept_bytes = raw_get(
            primary, "/api/catalog/collections/" + keep_ref.get("collection", "") +
            "/files/" + keep_ref.get("path", ""))
        check(status == 200 and status2 == 200 and
              b"SECRET-LOCATION" in kept_bytes,
              "comment attachment metadata stripping can be explicitly disabled")

        # Pinned commenter-owned attachment collections survive comment
        # retraction; unreferenced ones are cleaned up locally.
        primary.post("/api/catalog/collections/" + meta_ref["collection"] +
                     "/pin", {"pinned": True})
        status, _ = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": meta_comment_id,
            "reason": "keep pinned attachment",
        })
        meta_col_state = primary.get(
            "/api/catalog/collections/" + meta_ref["collection"])
        check(status == 200 and meta_col_state[0] == 200,
              "pinned comment attachment collection is retained after retraction")

        # Author-signed comment retraction tombstones the comment and its
        # attachment references without touching other comments.
        retract_comment_id = path_activity.get("id", "")
        status, retracted = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": retract_comment_id,
            "reason": "posted by mistake",
        })
        check(status == 200 and retracted.get("retracted") is True and
              retracted.get("kind") == "comment_retract" and
              retracted.get("comment_id") == retract_comment_id,
              "comment author retracts own comment with a signed tombstone")
        retract_extra = json.loads((retracted.get("activity") or {}).get("extra", "{}"))
        check(retract_extra.get("target_id") == retract_comment_id and
              retract_extra.get("reason") == "posted by mistake",
              "comment retraction tombstone records target/reason")
        _, comments_after = primary.get("/api/catalog/comments?post_id=" + post_id)
        check(retract_comment_id not in
              {c.get("id") for c in comments_after.get("comments", [])} and
              media_comment_id in
              {c.get("id") for c in comments_after.get("comments", [])},
              "retracted comment disappears while other comments remain")
        _, activity_after = primary.get("/api/catalog/activity?post_id=" + post_id)
        retract_record = next(
            (r for r in activity_after.get("records", [])
             if r.get("kind") == "comment_retract" and
             json.loads(r.get("extra", "{}")).get("target_id") == retract_comment_id),
            None)
        check(retract_record is not None and retract_record.get("author") ==
              primary.state()["identity_pk"],
              "signed comment retraction is visible in post activity")
        primary_collections = {
            c.get("id") for c in primary.get(
                "/api/catalog/collections?limit=200")[1].get("collections", [])
        }
        sanitized_after = len(list(sanitized_dir.glob("*"))) if sanitized_dir.is_dir() else 0
        check(path_collection_id not in primary_collections and
              sanitized_after == sanitized_before - 1,
              "unreferenced comment attachment collection and sanitized source are cleaned up")
        status, _ = primary.get(
            "/api/catalog/collections/" + path_collection_id)
        check(status in (400, 404),
              "cleaned-up comment attachment collection is no longer served")
        status, bad = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": retract_comment_id,
        })
        check(status == 400, "retracting an already retracted comment is rejected")
        status, bad = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": comment_id,
            "reason": "x" * 513,
        })
        check(status == 400 and "reason" in bad.get("error", "").lower(),
              "comment retraction rejects oversized reason")
        status, bad = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": "not-a-comment",
        })
        check(status == 400, "comment retraction validates comment id")
        # Reply threads keep working and the reply remains after its parent is
        # retracted. A collection still referenced by another comment is kept.
        status, ref_comment = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "another reference to same media",
            "media": [media_ref],
        })
        ref_comment_id = ref_comment.get("id", "")
        check(status == 200 and len(ref_comment_id) == 64,
              "second comment references the same attachment collection")
        status, retracted_media = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": media_comment_id,
        })
        check(status == 200, "retracting a media comment succeeds")
        # The collection remains because ref_comment still references it.
        status, still_ref = primary.get(
            "/api/catalog/collections/" + collection_id)
        check(status == 200, "collection referenced by another comment is retained")
        status, ref_retract = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": ref_comment_id,
            "delete_attachments": False,
        })
        check(status == 200, "comment retraction can opt out of attachment cleanup")
        status, kept_col = primary.get(
            "/api/catalog/collections/" + collection_id)
        check(status == 200, "delete_attachments=false retains the unreferenced collection")
        _, after_media_retract = primary.get(
            "/api/catalog/comments?post_id=" + post_id)
        check(media_comment_id not in
              {c.get("id") for c in after_media_retract.get("comments", [])},
              "retracted media comment is removed from comments API")
        # Recreate a known media comment for the delegated-device sync check
        # below (the original media_comment_id was intentionally retracted).
        status, media_comment = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "synced media comment",
            "media": [media_ref],
        })
        media_comment_id = media_comment.get("id", "")
        check(status == 200 and len(media_comment_id) == 64,
              "replacement media comment created for delegated sync")

        too_big = root / "comment-too-big.bin"
        with open(too_big, "wb") as fh:
            fh.truncate(26 * 1024 * 1024)
        status, bad = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "too big",
            "media_paths": [str(too_big)],
        })
        check(status == 400 and "large" in bad.get("error", "").lower(),
              "comment rejects attachments above the 25 MiB limit")

        # Pair a delegated device and verify comments sync over catalog sync.
        env = os.environ.copy()
        env["PEERIA_API_TOKEN"] = primary.token
        proc = subprocess.run([
            sys.executable, str(PAIR_SCRIPT), "pair",
            "--node-url", primary.base, "--data-dir", str(device.data_dir),
            "--name", "Comment Device", "--kind", "desktop",
            "--wait-timeout", "30", "--poll-interval", "0.1",
        ], env=env, text=True, capture_output=True, timeout=60)
        check(proc.returncode == 0,
              "delegated device pairs for comment sync")
        device.start()
        primary_state = primary.state()
        device.post("/api/peers/connect", {
            "pk": primary_state["identity_pk"],
            "host": "127.0.0.1", "port": primary.tcp})

        def device_has_comments():
            status, d = device.get("/api/catalog/comments?post_id=" + post_id)
            ids = {c.get("id") for c in d.get("comments", [])}
            return {comment_id, reply_id}.issubset(ids)

        wait_until(device_has_comments, timeout=35,
                   description="delegated device syncs comments via catalog protocol")
        check(True, "delegated device receives synced comments and reply threading")

        def device_has_media_comment():
            status, d = device.get("/api/catalog/comments?post_id=" + post_id)
            row = next((c for c in d.get("comments", [])
                        if c.get("id") == media_comment_id), {})
            return row if row.get("media") else None

        wait_until(device_has_media_comment, timeout=35,
                   description="delegated device syncs comment attachment refs")
        check(True, "delegated device receives comment attachment references")

        status, delegated_comment = device.post("/api/catalog/comments", {
            "post_id": post_id, "parent_id": reply_id,
            "text": "comment from delegated device"})
        delegated_id = delegated_comment.get("id", "")
        check(status == 200 and len(delegated_id) == 64,
              "delegated device publishes a signed comment")

        def primary_has_delegated_comment():
            status, d = primary.get("/api/catalog/comments?post_id=" + post_id)
            return any(c.get("id") == delegated_id and
                       c.get("text") == "comment from delegated device"
                       for c in d.get("comments", []))

        wait_until(primary_has_delegated_comment, timeout=35,
                   description="delegated comment syncs back to primary")
        check(True, "delegated device comment syncs back to the primary")

        status, delegated_retract = device.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": delegated_id,
        })
        check(status == 200 and delegated_retract.get("retracted") is True,
              "delegated device retracts its own synced comment")

        def primary_hides_delegated_comment():
            status, d = primary.get("/api/catalog/comments?post_id=" + post_id)
            return all(c.get("id") != delegated_id for c in d.get("comments", []))

        wait_until(primary_hides_delegated_comment, timeout=35,
                   description="delegated retraction syncs back to primary")
        check(True, "comment retraction syncs between delegated devices")

        # Retract the final media comment using default cleanup; the now
        # unreferenced attachment collection is removed on the primary.
        status, _ = primary.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": media_comment_id,
        })
        check(status == 200, "replacement media comment retracted")
        remaining_ids = {
            c.get("id") for c in primary.get(
                "/api/catalog/comments?post_id=" + post_id)[1].get("comments", [])
        }
        collection_ids = {
            c.get("id") for c in primary.get(
                "/api/catalog/collections?limit=200")[1].get("collections", [])
        }
        check(media_comment_id not in remaining_ids and
              collection_id not in collection_ids,
              "default retraction cleanup removes the now-unreferenced media collection")

        # Safe unreferenced shared-media cleanup: dry-run previews by default,
        # min_age_seconds protects fresh uploads, and applied cleanup removes
        # only unreferenced collections.
        orphan_asset = root / "orphan-shared.bin"
        orphan_asset.write_bytes(b"orphan-shared-media" * 64)
        status, orphan = primary.post("/api/catalog/collections/local", {
            "title": "Orphan shared media",
            "files": [{
                "path": str(orphan_asset),
                "collection_path": "media/orphan-shared.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        orphan_id = orphan.get("id", "")
        check(status == 200 and len(orphan_id) == 64,
              "unreferenced shared-media collection created for cleanup")
        status, preview = primary.post("/api/catalog/collections/cleanup", {
            "min_age_seconds": 0})
        check(status == 200 and preview.get("dry_run") is True and
              preview.get("applied") is False and
              orphan_id in preview.get("collection_ids", []) and
              preview.get("collection_count", 0) >= 1,
              "cleanup preview reports unreferenced collections without deleting")
        status, aged = primary.post("/api/catalog/collections/cleanup", {
            "dry_run": True, "min_age_seconds": 3600})
        check(status == 200 and orphan_id not in aged.get("collection_ids", []),
              "cleanup age policy protects recently uploaded collections")
        status, bad_cleanup = primary.post("/api/catalog/collections/cleanup", {
            "min_age_seconds": -1})
        check(status == 400 and "min_age_seconds" in
              bad_cleanup.get("error", "").lower(),
              "cleanup validates min_age_seconds")
        status, applied = primary.post("/api/catalog/collections/cleanup", {
            "dry_run": False, "min_age_seconds": 0})
        check(status == 200 and applied.get("applied") is True and
              orphan_id in applied.get("collection_ids", []),
              "explicit cleanup applies to unreferenced shared-media collection")
        status, _ = primary.get("/api/catalog/collections/" + orphan_id)
        check(status in (400, 404),
              "cleaned-up unreferenced shared-media collection is no longer served")

        web = (ROOT / "server/web/index.html").read_text(encoding="utf-8")
        check("catalog-collection-cleanup" in web and
              "/api/catalog/collections/cleanup" in web and
              "Comment attachment (explicit load only)" in web,
              "Node Web UI exposes cleanup and comment-attachment policy controls")

        print("test_comments_workflow: all checks passed")
        return 0
    finally:
        device.stop()
        primary.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
