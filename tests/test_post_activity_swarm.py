#!/usr/bin/env python3
"""Integration checks for strict post-swarm comments/reactions and retention.

Verifies:
- comments, content reactions and post assessments are signed post-activity
  records and never appear in the author's catalog feed;
- activity is only exchanged between peers that already hold the post;
- a contact that has the post receives the activity when it joins the swarm;
- commenting auto-retains the original post media, and the commenter can seed
  those blocks to another post-swarm peer after the original author goes away.
"""

from __future__ import annotations

import json
import os
import shutil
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
    root = Path(tempfile.mkdtemp(prefix="peeria-activity-swarm-"))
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

        asset = root / "original-media.bin"
        asset.write_bytes(bytes((i * 31 + 7) % 256 for i in range(300 * 1024)))
        status, made = alice.post("/api/catalog/collections/local", {
            "title": "Original media",
            "files": [{
                "path": str(asset),
                "collection_path": "media/original-media.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        collection_id = made.get("id", "")
        check(status == 200 and len(collection_id) == 64,
              "original author creates media collection")
        status, post = alice.post("/api/catalog/posts", {
            "text": "original media post",
            "media": [{
                "collection": collection_id,
                "path": "media/original-media.bin",
                "name": "original-media.bin",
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
            timeout=25, description="Bob receives original post from Alice")
        check(True, "Bob (Alice contact) receives the original post")

        wait_until(lambda: bob.get(
            "/api/catalog/collections/" + collection_id)[1].get("blocks_known") is True,
            timeout=25, description="Bob receives original collection manifest")

        time.sleep(1.5)
        check(all(e.get("id") != post_id for e in
                  carol.get("/api/catalog/feed?limit=50")[1].get("entries", [])),
              "Carol (Bob contact only) does not receive Alice's post")

        status, comment = bob.post("/api/catalog/comments", {
            "post_id": post_id, "text": "Bob's comment"})
        comment_id = comment.get("id", "")
        check(status == 200 and comment.get("kind") == "comment",
              "Bob publishes a signed post-swarm comment")
        status, reply = bob.post("/api/catalog/comments", {
            "post_id": post_id, "parent_id": comment_id,
            "text": "Bob's reply"})
        reply_id = reply.get("id", "")
        check(status == 200 and len(reply_id) == 64,
              "Bob publishes a threaded reply")
        # Commenter-owned attachment: Bob publishes the collection on his own
        # node and references it in a signed comment. Alice (post author) must
        # not auto-fetch the bytes; she fetches them only on explicit request.
        comment_asset = root / "bob-comment-attachment.png"
        comment_asset.write_bytes(b"\x89PNG\r\n\x1a\n" + bytes(range(256)) * 300)
        status, made_comment_media = bob.post("/api/catalog/collections/local", {
            "title": "Bob comment attachment",
            "files": [{
                "path": str(comment_asset),
                "collection_path": "media/bob-comment-attachment.png",
                "mime": "image/png",
                "kind": "image",
            }],
        })
        comment_collection_id = made_comment_media.get("id", "")
        check(status == 200 and len(comment_collection_id) == 64,
              "commenter Bob publishes his own attachment collection")
        comment_media_ref = {
            "collection": comment_collection_id,
            "path": "media/bob-comment-attachment.png",
            "name": "bob-comment-attachment.png",
            "size": comment_asset.stat().st_size,
            "mime": "image/png",
            "kind": "image",
        }
        status, media_comment = bob.post("/api/catalog/comments", {
            "post_id": post_id, "text": "Bob's attachment comment",
            "media": [comment_media_ref],
        })
        media_comment_id = media_comment.get("id", "")
        check(status == 200 and len(media_comment_id) == 64,
              "Bob publishes a signed comment with an attachment ref")

        def alice_has_media_comment():
            data = alice.get("/api/catalog/comments?post_id=" + post_id)[1]
            return next((c for c in data.get("comments", [])
                         if c.get("id") == media_comment_id and
                         c.get("media")), None)

        wait_until(alice_has_media_comment, timeout=25,
                   description="author receives comment attachment ref")
        check(True, "post author receives the bounded comment attachment reference")

        status, pre_info = alice.get(
            "/api/catalog/collections/" + comment_collection_id)
        pre_complete = bool(status == 200 and
                            pre_info.get("blocks_known") and
                            pre_info.get("blocks_present", 0) >=
                            pre_info.get("block_count", 1))
        check(status in (200, 400, 404) and not pre_complete,
              "post author does not auto-fetch commenter-owned attachment blocks")

        fetched = None
        for _ in range(30):
            status, attempt = alice.post(
                "/api/catalog/comments/attachment/fetch", {
                    "post_id": post_id,
                    "activity_id": media_comment_id,
                    "collection": comment_collection_id,
                    "path": "media/bob-comment-attachment.png",
                })
            if status == 200 and attempt.get("ok") and not attempt.get("metadata_requested"):
                fetched = attempt
                break
            time.sleep(0.4)
        check(fetched is not None,
              "explicit attachment request discovers the commenter collection manifest")

        def alice_has_comment_attachment():
            info = alice.get("/api/catalog/collections/" + comment_collection_id)[1]
            return info if (info.get("blocks_known") and
                            info.get("blocks_present", 0) >=
                            info.get("block_count", 1)) else None

        wait_until(alice_has_comment_attachment, timeout=30,
                   description="explicit fetch retrieves comment attachment blocks from Bob")
        media_data = alice.get("/api/catalog/comments?post_id=" + post_id)[1]
        media_info = (media_data.get("media_info") or {}).get(
            comment_collection_id + ":media/bob-comment-attachment.png", {})
        check(media_info.get("available") is True,
              "explicitly loaded comment attachment is available on the post author")
        status, reaction = bob.post("/api/catalog/reactions", {
            "post_id": post_id, "reaction": "👍"})
        check(status == 200 and reaction.get("kind") == "reaction",
              "Bob publishes a content reaction")
        status, assessment = bob.post("/api/catalog/reactions", {
            "post_id": post_id, "reaction": "trust", "scope": "post"})
        check(status == 200 and assessment.get("kind") == "assessment",
              "Bob publishes a separate post-quality assessment")

        def alice_has_activity():
            data = alice.get("/api/catalog/activity?post_id=" + post_id)[1]
            records = data.get("records", [])
            kinds = [r.get("kind") for r in records]
            return data if kinds.count("comment") >= 2 and \
                "reaction" in kinds and "assessment" in kinds else None

        activity = wait_until(alice_has_activity, timeout=25,
                              description="author receives Bob post activity")
        comment_records = [r for r in activity["records"]
                           if r.get("kind") == "comment"]
        check({comment_id, reply_id}.issubset({r.get("id") for r in comment_records}) and
              any(r.get("parent_id") == comment_id for r in comment_records),
              "comments/replies sync as signed post activity")
        check(all(r.get("device_cert") and len(r.get("sig", "")) == 128
                  for r in activity["records"]),
              "post activity records carry signed device provenance")
        reaction_extra = json.loads(next(
            r for r in activity["records"] if r.get("kind") == "reaction")["extra"])
        assessment_extra = json.loads(next(
            r for r in activity["records"] if r.get("kind") == "assessment")["extra"])
        check(reaction_extra.get("scope") == "content" and
              assessment_extra.get("scope") == "post",
              "content reactions and post assessments are distinct signed kinds")
        feed_kinds = {e.get("kind") for e in
                      alice.get("/api/catalog/feed?limit=50")[1].get("entries", [])}
        check("comment" not in feed_kinds and "reaction" not in feed_kinds and
              "assessment" not in feed_kinds,
              "post activity never appears in author catalog feeds")

        status, bad_retract = alice.post("/api/catalog/comments/retract", {
            "post_id": post_id, "comment_id": comment_id,
            "reason": "not mine",
        })
        check(status == 400 and "author" in bad_retract.get("error", "").lower(),
              "non-author cannot retract another commenter's signed comment")

        status, peer = alice.get("/api/catalog/peer-review?post_id=" + post_id)
        trust_counts = (peer.get("counts") or {}).get("trust", {})
        check(status == 200 and trust_counts.get("raw") == 1 and
              trust_counts.get("from_contacts") == 1 and
              trust_counts.get("weighted") == 2 and
              peer.get("peer_positive_weight") == 2 and
              not peer.get("self"),
              "contact post-quality assessment is weighted in peer review")
        status, bob_peer = bob.get("/api/catalog/peer-review?post_id=" + post_id)
        check(status == 200 and bob_peer.get("self", {}).get("trust") is True and
              (bob_peer.get("counts") or {}).get("trust", {}).get("weighted") == 0,
              "own assessment is tracked separately from peer-review weights")
        status, bad_peer = alice.get("/api/catalog/peer-review?post_id=bad")
        check(status == 400, "peer-review endpoint validates post id")

        def bob_media_retained():
            info = bob.get("/api/catalog/collections/" + collection_id)[1]
            return info if info.get("blocks_known") and \
                info.get("blocks_present", 0) >= info.get("block_count", 1) else None

        wait_until(bob_media_retained, timeout=35,
                   description="commenter fetches original media")
        status, bob_plan = bob.get("/api/retention/plan?post_id=" + post_id)
        bob_post_plan = next((p for p in bob_plan.get("posts", [])
                              if p.get("post_id") == post_id), {})
        check(status == 200 and
              bob_post_plan.get("decision", {}).get("auto_fetch") is True and
              "commented_by_user" in bob_post_plan.get("decision", {}).get("reasons", []),
              "commenting fetches original post media under retention policy")

        time.sleep(1.5)
        carol_records = carol.get(
            "/api/catalog/activity?post_id=" + post_id)[1].get("records", [])
        check(carol_records == [],
              "post activity is not delivered to a contact without the post")

        status, bad = bob.post("/api/catalog/comments", {
            "post_id": "f" * 64, "text": "unknown post"})
        check(status == 400 and "post" in bad.get("error", "").lower(),
              "commenting requires the target post to be held locally")

        # Restart Carol and reconnect to Bob only. Bob explicitly shares
        # Alice's post; Carol (Bob's contact) resolves the shared original from
        # Bob, joins the post swarm, receives Bob's post metadata/activity and
        # fetches media from Bob while the original author is offline.
        carol.stop()
        alice.stop()
        share = bob.post("/api/catalog/posts", {
            "text": "Bob shares original media post",
            "repost_of": post_id,
        })[1]
        share_id = share.get("id", "")
        check(len(share_id) == 64, "Bob shares original post before Carol reconnects")
        carol.start()
        connect_pair(bob, carol)

        wait_until(lambda: {post_id, share_id}.issubset(
            {e.get("id") for e in
             carol.get("/api/catalog/feed?limit=50")[1].get("entries", [])}),
            timeout=35, description="Carol receives original post via Bob share")
        wait_until(lambda: len(carol.get(
            "/api/catalog/activity?post_id=" + post_id)[1].get("records", [])) >= 4,
            timeout=35, description="Carol receives Bob activity with the post")
        check(True, "post-swarm peer receives comments/reactions once it has the post")

        wait_until(lambda: carol.get(
            "/api/catalog/collections/" + collection_id)[1].get("blocks_known") is True,
            timeout=35, description="Carol receives collection manifest via Bob")
        status, fetch = carol.post(
            "/api/catalog/collections/" + collection_id + "/fetch", {})
        check(status == 200 and fetch.get("ok") is True,
              "Carol requests original media from the swarm")

        def carol_complete():
            info = carol.get("/api/catalog/collections/" + collection_id)[1]
            return info if info.get("blocks_known") and \
                info.get("blocks_present", 0) >= info.get("block_count", 1) else None

        wait_until(carol_complete, timeout=35,
                   description="Carol fetches blocks from Bob after Alice stops")
        check(True, "commenter acts as a seeder for the original post media")

        status, plan = carol.get("/api/retention/plan?post_id=" + post_id)
        post_plan = next((p for p in plan.get("posts", [])
                          if p.get("post_id") == post_id), {})
        col_plan = next((c for c in plan.get("collections", [])
                         if c.get("collection") == collection_id), {})
        check(status == 200 and post_plan.get("decision", {}).get("keep") is True and
              "author:unknown" in post_plan.get("decision", {}).get("reasons", []) and
              col_plan.get("keep") is True and col_plan.get("complete") is True and
              col_plan.get("auto_fetch") is False,
              "retention plan explains post/collection decisions")

        status, _ = carol.post("/api/retention/override", {
            "scope": "post", "id": post_id, "stop_seeding": True})
        check(status == 200, "Carol overrides retention for the remote post")
        status, run_plan = carol.post("/api/retention/run", {})
        col_after = next((c for c in run_plan.get("collections", [])
                          if c.get("collection") == collection_id), {})
        wait_until(lambda: carol.get(
            "/api/catalog/collections/" + collection_id)[1].get("blocks_present", 1) == 0,
            timeout=15, description="stop_seeding retention maintenance evicts blocks")
        check(col_after.get("stop_seeding") is True and
              col_after.get("evict_allowed") is True and
              any(e.get("id") == post_id for e in
                  carol.get("/api/catalog/feed?limit=50")[1].get("entries", [])),
              "stop_seeding maintenance removes blocks while keeping post metadata")

        print("test_post_activity_swarm: all checks passed")
        return 0
    finally:
        carol.stop()
        bob.stop()
        alice.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
