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

from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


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
        path_asset.write_bytes(bytes(range(256)) * 64)
        status, path_comment = primary.post("/api/catalog/comments", {
            "post_id": post_id, "text": "shared file attachment",
            "media_paths": [str(path_asset)],
        })
        path_activity = path_comment.get("activity") or {}
        check(status == 200 and len(path_activity.get("media") or []) == 1 and
              path_activity["media"][0].get("kind") == "image",
              "comment media_paths publishes a commenter-owned collection and ref")
        status, path_collection = primary.get(
            "/api/catalog/collections/" +
            (path_activity.get("media") or [{}])[0].get("collection", ""))
        check(status == 200 and
              (path_collection.get("collection") or {}).get("author") ==
              primary.state()["identity_pk"],
              "comment attachment collection is authored by the commenter")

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

        print("test_comments_workflow: all checks passed")
        return 0
    finally:
        device.stop()
        primary.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
