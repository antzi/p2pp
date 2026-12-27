#!/usr/bin/env python3
"""Feed visibility checks: non-contact feeds must not leak via Hello/sync."""

from __future__ import annotations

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


def feed_entries(node):
    return node.get("/api/catalog/feed?limit=100")[1].get("entries", [])


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-feed-visibility-"))
    alice = Node(p2ppd, root / "alice", "alice-token")
    bob = Node(p2ppd, root / "bob", "bob-token")
    carol = Node(p2ppd, root / "carol", "carol-token")
    try:
        for node in (alice, bob, carol):
            node.start()
        alice_pk = alice.state()["identity_pk"]
        bob_pk = bob.state()["identity_pk"]
        carol_pk = carol.state()["identity_pk"]

        for node, pk, name in [(alice, bob_pk, "Bob"), (bob, alice_pk, "Alice")]:
            check(node.post("/api/contacts", {"pk": pk, "name": name})[0] == 200,
                  f"contact {name} added")
        connect_pair(alice, bob)
        time.sleep(0.8)

        post = alice.post("/api/catalog/posts", {
            "text": "Alice post for Bob only",
            "comment_policy": "anyone",
        })[1]
        alice_post_id = post["id"]
        wait_until(lambda: any(e.get("id") == alice_post_id for e in feed_entries(bob)),
                   timeout=25, description="Bob receives Alice post")

        # Bob has Alice's feed cached locally. Connect Carol (Bob's contact)
        # only after that: Bob's Hello must not relay Alice's feed head to Carol.
        for node, pk, name in [(bob, carol_pk, "Carol"), (carol, bob_pk, "Bob")]:
            check(node.post("/api/contacts", {"pk": pk, "name": name})[0] == 200,
                  f"contact {name} added")
        connect_pair(bob, carol)
        wait_until(lambda: carol.get("/api/state")[1].get("network", {}).get("peers", 0) >= 1,
                   timeout=20, description="Bob and Carol connected")
        time.sleep(1.5)
        carol_ids = {e.get("id") for e in feed_entries(carol)}
        check(alice_post_id not in carol_ids,
              "non-contact Alice post is not shown to Carol merely via Bob's cached feed")
        search = carol.get("/api/search?q=Alice%20post&scope=posts")[1]
        check(all(r.get("id") != alice_post_id for r in search.get("results", [])),
              "unsynced non-contact post is absent from Carol search until found locally")

        # When Bob explicitly shares Alice's post, Carol may see the share and
        # the original post (shared by one of her contacts).
        share = bob.post("/api/catalog/posts", {
            "text": "Bob shares Alice's post",
            "repost_of": alice_post_id,
            "comment_policy": "anyone",
        })[1]
        share_id = share["id"]
        wait_until(lambda: {alice_post_id, share_id}.issubset(
            {e.get("id") for e in feed_entries(carol)}),
                   timeout=25,
                   description="Carol receives Bob share and referenced post")
        eventually_ids = {e.get("id") for e in feed_entries(carol)}
        check(share_id in eventually_ids and alice_post_id in eventually_ids,
              "contact-shared non-contact post becomes visible in Carol feed")
    finally:
        for node in (carol, bob, alice):
            node.stop()
        shutil.rmtree(root, ignore_errors=True)
    print("test_feed_visibility: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
