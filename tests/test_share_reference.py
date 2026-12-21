#!/usr/bin/env python3
"""Integration checks for signed share/repost reference propagation."""

from __future__ import annotations

import json
import shutil
import sys
import tempfile
import time
from pathlib import Path

from test_recovery_workflow import Node, wait_until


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
    root = Path(tempfile.mkdtemp(prefix="peeria-share-ref-"))
    alice = Node(p2ppd, root / "alice", "alice-token")
    bob = Node(p2ppd, root / "bob", "bob-token")
    carol = Node(p2ppd, root / "carol", "carol-token")
    try:
        alice.start()
        bob.start()
        carol.start()
        alice_pk = alice.state()["identity_pk"]
        bob_pk = bob.state()["identity_pk"]
        carol_pk = carol.state()["identity_pk"]
        for node, pk, name in [
            (alice, bob_pk, "Bob"),
            (bob, alice_pk, "Alice"),
            (bob, carol_pk, "Carol"),
            (carol, bob_pk, "Bob"),
        ]:
            check(node.post("/api/contacts", {"pk": pk, "name": name})[0] == 200,
                  f"contact {name} added")
        connect_pair(alice, bob)
        connect_pair(bob, carol)
        time.sleep(1.0)

        asset = root / "share-media.bin"
        asset.write_bytes(bytes((i * 17 + 3) % 256 for i in range(220 * 1024)))
        status, made = alice.post("/api/catalog/collections/local", {
            "title": "Shared media",
            "files": [{
                "path": str(asset),
                "collection_path": "media/share-media.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        collection_id = made.get("id", "")
        check(status == 200 and len(collection_id) == 64,
              "original author creates collection for share test")
        status, post = alice.post("/api/catalog/posts", {
            "text": "post to be shared",
            "media": [{
                "collection": collection_id,
                "path": "media/share-media.bin",
                "name": "share-media.bin",
                "size": asset.stat().st_size,
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        post_id = post.get("id", "")
        check(status == 200 and len(post_id) == 64,
              "original author publishes post")

        wait_until(lambda: any(
            e.get("id") == post_id
            for e in bob.get("/api/catalog/feed?limit=50")[1].get("entries", [])),
            timeout=25, description="Bob receives Alice post")
        wait_until(lambda: bob.get(
            "/api/catalog/collections/" + collection_id)[1].get("blocks_known") is True,
            timeout=25, description="Bob receives collection manifest")

        status, share = bob.post("/api/catalog/posts", {
            "text": "Bob shares this",
            "repost_of": post_id,
        })
        share_id = share.get("id", "")
        check(status == 200 and len(share_id) == 64,
              "Bob publishes a share entry referencing the original post")
        wait_until(lambda: any(
            e.get("id") == share_id
            for e in bob.get("/api/catalog/feed?limit=50")[1].get("entries", [])),
            timeout=15, description="share flushes into Bob feed")
        share_entries = [e for e in bob.get("/api/catalog/feed?limit=50")[1].get("entries", [])
                         if e.get("id") == share_id]
        share_extra = json.loads(share_entries[0].get("extra", "{}"))
        check(share_entries[0].get("repost_of") == post_id and
              share_extra.get("referenced_author") == alice_pk and
              share_entries[0].get("media") == [],
              "share entry references the original author/post without duplicating media")

        def carol_has_post_and_share():
            entries = carol.get("/api/catalog/feed?limit=50")[1].get("entries", [])
            by_id = {e.get("id"): e for e in entries}
            return by_id if post_id in by_id and share_id in by_id else None

        entries = wait_until(carol_has_post_and_share, timeout=35,
                             description="Carol resolves original post through Bob share")
        check(entries[post_id].get("author") == alice_pk and
              entries[post_id].get("text") == "post to be shared" and
              entries[share_id].get("author") == bob_pk,
              "Carol receives Alice's signed original post and Bob's share")
        wait_until(lambda: carol.get(
            "/api/catalog/collections/" + collection_id)[1].get("blocks_known") is True,
            timeout=35, description="Carol receives original collection manifest")

        def bob_media_retained():
            info = bob.get("/api/catalog/collections/" + collection_id)[1]
            return info if info.get("blocks_known") and \
                info.get("blocks_present", 0) >= info.get("block_count", 1) and \
                info.get("pinned") else None

        wait_until(bob_media_retained, timeout=35,
                   description="sharer fetches and retains original media")

        alice.stop()
        status, fetch = carol.post(
            "/api/catalog/collections/" + collection_id + "/fetch", {})
        check(status == 200 and fetch.get("ok") is True,
              "Carol fetches original media through the sharer")

        def carol_complete():
            info = carol.get("/api/catalog/collections/" + collection_id)[1]
            return info if info.get("blocks_known") and \
                info.get("blocks_present", 0) >= info.get("block_count", 1) else None

        wait_until(carol_complete, timeout=35,
                   description="Carol fetches blocks from Bob with Alice offline")
        check(True, "sharer seeds original content after the author is offline")

        status, bad = bob.post("/api/catalog/posts", {
            "text": "bad share", "repost_of": "f" * 64})
        check(status == 400 and "post" in bad.get("error", "").lower(),
              "sharing requires the original post to be held locally")

        print("test_share_reference: all checks passed")
        return 0
    finally:
        carol.stop()
        bob.stop()
        alice.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
