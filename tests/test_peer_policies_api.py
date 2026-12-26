#!/usr/bin/env python3
"""Integration checks for Node peer policies, message requests and relay channels."""

from __future__ import annotations

import shutil
import sys
import tempfile
import time
import urllib.parse
from pathlib import Path

from test_onboarding_pairing import Node, check

ROOT = Path(__file__).resolve().parent.parent


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def static_checks() -> None:
    common = read("common/peer_policy.cpp") + read("common/peer_policy.h")
    store = read("common/catalog_store.cpp")
    sync = read("common/catalog_sync.cpp")
    node = read("server/src/peer_policy.cpp") + read("server/src/node.cpp")
    api = read("server/src/api.cpp")
    web = read("server/web/index.html")
    app = read("desktop-qml/src/app_controller.cpp")
    feed_qml = read("qml/pages/FeedPage.qml")
    settings_qml = read("qml/pages/SettingsPage.qml")
    messages_qml = read("qml/pages/MessagesPage.qml")
    channels_qml = read("qml/pages/ChannelsPage.qml")
    check("AudiencePolicy" in common and "friends is exclusive" in common and
          "verifyCommentPolicy" in common and "verifyFollowEnvelopeJson" in common and
          "defaultMessagePolicy" in common and "defaultCommentPolicy" in common,
          "shared peer policy algebra and signed follow/comment proof verification exist")
    check("follow_records" in store and "channel_entries" in store and
          "verifyCommentAllowedLocked" in store and
          "During add" not in store,
          "catalog store enforces comment policy and caches follow/channel records")
    check("WantChannel" in sync and "ChannelPosts" in sync and
          "WantEntry" in sync and "CatalogSyncType::Entry" in sync,
          "catalog sync carries channel and single-entry fetch messages")
    client = read("common/catalog_client.cpp")
    check("listFollowing" in store and "listFollowers" in store and
          "requestFollowedFeed" in client and "sendOwnHeadUpdateTo" in client and
          "incoming.heads" in client and "sendOwnCatalogHeadTo" in node and
          "requestCatalogAuthorFeed" in node and
          "ModerationHooks" in common and "moderationAllowsComment" in common,
          "directional follow-filtered feed sync and moderation hook model are wired")
    check("commentProofsForPost" in node and "messageRequestsJson" in node and
          "handleFollowEnvelope" in node and "peerPolicyStateJson" in node and
          "channelSubscriptionsJson" in node,
          "Node enforces policies, records follow proofs and stores channels")
    check("/api/peer-policy" in api and "/api/relations" in api and
          "/api/messages/requests" in api and
          "/api/messages/accept" in api and "/api/channels/ingest" in api and
          "/api/channels/subscribe" in api and
          "publishCatalogPost" in read("server/src/catalog.cpp"),
          "Node API exposes policy, request, channel ingest and subscription endpoints")
    check("settings-message-policy" in web and "message-request-actions" in web and
          "renderPeerPolicy" in web and "conversationPeers" in web and
          "web-search-query" in web and "web-post-detail" in web,
          "Web UI has policy settings, request actions, search and post detail")
    check("setMessagePolicy" in app and "acceptConversationRequest" in app and
          "setPeerBlocked" in app and "isRequestPeer" in app and
          "createComment" in app and "handleIncomingFollowEnvelope" in app and
          "fetchChannelFromRelays" in app and "channelRelays" in app and
          "peerPolicy" in read("desktop-qml/src/own_device_sync.cpp"),
          "desktop app wires policy, requests, follow proofs, relays and own-device sync")
    check("postCommentPolicy" in feed_qml and "Who can comment" in feed_qml and
          "Message and comment policies" in settings_qml and
          "channelRelays" in settings_qml and
          "isRequest" in messages_qml and "declineConversationRequest" in messages_qml and
          "setChannelMuted" in channels_qml and
          "app.refreshChannels" in channels_qml,
          "QML exposes policies, request actions, channel relay/mute controls")


def api_checks(p2ppd: str) -> None:
    root = Path(tempfile.mkdtemp(prefix="peeria-peer-policy-test-"))
    node = Node(p2ppd, root / "node", "policy-test-token")
    relay = Node(p2ppd, root / "relay", "relay-test-token")
    try:
        # Seed an inbound message from an unknown peer to exercise requests.
        peer1 = "1" * 64
        peer2 = "2" * 64
        node.data_dir.mkdir(parents=True, exist_ok=True)
        now = int(time.time())
        def logline(peer: str, text: str) -> str:
            return f"{now}\t0\t{peer}\t{text.encode().hex()}\n"
        (node.data_dir / "messages.log").write_text(
            logline(peer1, "hello request one") + logline(peer2, "hello request two"),
            encoding="utf-8")
        node.start()

        status, policy = node.get("/api/peer-policy")
        check(status == 200 and policy.get("message_policy") == "following" and
              policy.get("comment_policy") == "anyone",
              "Node default policies are message Following and comment Anyone")
        status, relations = node.get("/api/relations")
        check(status == 200 and isinstance(relations.get("followers"), list) and
              isinstance(relations.get("following"), list) and
              isinstance(relations.get("friends"), list),
              "Node exposes followers/following/friends relation model")
        status, reqs = node.get("/api/messages/requests")
        peers = [r.get("peer") for r in reqs.get("requests", [])]
        check(status == 200 and peer1 in peers and peer2 in peers,
              "unknown non-blocked senders appear as pending requests under default policy")

        status, updated = node.post("/api/messages/accept", {"peer": peer1})
        check(status == 200 and peer1 in updated.get("allow_conversation", []),
              "accept adds sender to Allow conversation")
        status, reqs = node.get("/api/messages/requests")
        check(peer1 not in [r.get("peer") for r in reqs.get("requests", [])],
              "accepted sender leaves request queue")
        status, _ = node.post("/api/messages/block", {"peer": peer2})
        check(status == 200, "block endpoint works")
        status, reqs = node.get("/api/messages/requests")
        check(peer2 not in [r.get("peer") for r in reqs.get("requests", [])],
              "blocked sender removed from request queue")
        status, policy = node.post("/api/peer-policy", {
            "message_policy": "nobody",
            "comment_policy": "followers",
            "allow_conversation": [peer1],
            "blocked": [peer2],
        })
        check(status == 200 and policy.get("message_policy") == "nobody" and
              policy.get("comment_policy") == "followers" and
              policy.get("allow_conversation") == [peer1] and
              policy.get("blocked") == [peer2],
              "policy update persists audience and allow/block lists")
        status, state = node.get("/api/state")
        check(state.get("peer_policy", {}).get("message_policy") == "nobody" and
              state.get("channel_subscriptions", {}).get("ok") is True,
              "state snapshot includes peer policy and channel subscriptions")

        # Channel subscriptions and own-device state fields.
        sources = {
            "relay:https://relay.example": {
                "kind": "relay", "label": "https://relay.example",
                "ok": True, "status": 200, "cursorTs": 1234,
                "cursorId": "a" * 64, "lastOkAt": 1234,
            },
        }
        status, subs = node.post("/api/channels/subscribe",
                                 {"tag": "Peeria", "include_in_main_feed": True,
                                  "cache_limit": 60, "sources": sources})
        check(status == 200 and any(s.get("tag") == "peeria" and
                                    s.get("include_in_main_feed") is True and
                                    s.get("cache_limit") == 60 and
                                    s.get("sources", {}).get(
                                        "relay:https://relay.example", {}
                                    ).get("cursorTs") == 1234
                                    for s in subs.get("subscriptions", [])),
              "channel subscription stored privately with include-main-feed toggle, retention and source status")
        status, subs = node.post("/api/channels/include-main",
                                 {"tag": "peeria", "enabled": False})
        check(status == 200 and subs["subscriptions"][0]["include_in_main_feed"] is False,
              "channel include-in-main-feed toggle updates")
        status, subs = node.post("/api/channels/mute",
                                 {"tag": "peeria", "muted": True})
        check(status == 200 and subs["subscriptions"][0]["muted"] is True,
              "channel mute toggle updates")
        status, _ = node.post("/api/channels/unsubscribe", {"tag": "peeria"})
        check(status == 200, "unsubscribe removes private channel")
        status, subs = node.post("/api/channels/subscribe",
                                 {"tag": "syncedtag", "cache_limit": 80,
                                  "push": True, "sources": sources})
        check(status == 200, "private channel saved for own-device sync test")

        # Pair a delegated device and verify policy/channel state syncs privately.
        import os
        import subprocess
        device_dir = root / "device"
        env = os.environ.copy()
        env["PEERIA_API_TOKEN"] = node.token
        proc = subprocess.run([
            sys.executable, str(ROOT / "scripts" / "peeria-device-pair.py"),
            "pair", "--node-url", node.base, "--data-dir", str(device_dir),
            "--name", "Policy Sync Device", "--kind", "desktop",
            "--wait-timeout", "30", "--poll-interval", "0.1",
        ], env=env, text=True, capture_output=True, timeout=60)
        check(proc.returncode == 0, "delegated test device pairs")
        delegated = Node(p2ppd, device_dir, "delegated-policy-token")
        delegated.start()
        try:
            _, ns = node.get("/api/state")
            status, _ = delegated.post("/api/peers/connect", {
                "pk": ns.get("identity_pk"), "host": "127.0.0.1", "port": node.tcp,
            })
            check(status == 200, "delegated device connects to primary")
            deadline = time.time() + 20
            synced = False
            while time.time() < deadline:
                _, ds = delegated.get("/api/state")
                dps = ds.get("peer_policy", {})
                dchs = ds.get("channel_subscriptions", {}).get("subscriptions", [])
                if (dps.get("message_policy") == "nobody" and
                        dps.get("comment_policy") == "followers" and
                        any(c.get("tag") == "syncedtag" and
                            c.get("cache_limit") == 80 and
                            c.get("push") is True and
                            c.get("sources", {}).get(
                                "relay:https://relay.example", {}
                            ).get("ok") is True for c in dchs)):
                    synced = True
                    break
                time.sleep(0.2)
            check(synced, "own-device sync carries peer policy and private channel subscriptions")
            status, _ = node.post("/api/channels/block", {
                "target_type": "tag", "target": "syncblock"})
            check(status == 200, "primary channel block recorded for sync")
            block_deadline = time.time() + 12
            block_synced = False
            while time.time() < block_deadline:
                _, dblocks = delegated.get("/api/channels/blocks")
                if any(b.get("target_type") == "tag" and
                       b.get("target") == "syncblock" and
                       b.get("action") == "block"
                       for b in dblocks.get("blocks", [])):
                    block_synced = True
                    break
                time.sleep(0.2)
            check(block_synced, "own-device sync carries signed channel block records")
        finally:
            delegated.stop()

        # Discoverability / relay ingest and query across Nodes.
        status, posted = node.post("/api/catalog/posts", {
            "text": "Discoverable #relaytag hello",
            "discoverable": True,
            "comment_policy": "anyone",
        })
        check(status == 200 and posted.get("id"), "discoverable post published")
        post_id = posted["id"]
        status, posted2 = node.post("/api/catalog/posts", {
            "text": "Not discoverable #relaytag secret",
            "discoverable": False,
        })
        check(status == 200, "non-discoverable post published")
        deadline = time.time() + 8
        entry = None
        while time.time() < deadline:
            status, feed = node.get("/api/catalog/feed?limit=10")
            for e in feed.get("entries", []):
                if e.get("id") == post_id:
                    entry = e
                    break
            if entry:
                break
            time.sleep(0.2)
        check(bool(entry) and "comment_policy" in entry.get("extra", "") and
              "relaytag" in entry.get("extra", ""),
              "signed post extra carries hashtags, discoverability and comment policy")
        relay.start()
        status, ingested = relay.post("/api/channels/ingest", {"entry": entry})
        check(status == 200 and ingested.get("inserted") is True,
              "relay Node ingests signed discoverable entry")
        status, ingested_again = relay.post("/api/channels/ingest", {"entry": entry})
        check(status == 200 and ingested_again.get("inserted") is False,
              "relay ingest deduplicates entries")
        status, channel = relay.get("/api/channels/relaytag/posts")
        check(status == 200 and any(e.get("id") == post_id
                                    for e in channel.get("entries", [])),
              "relay channel query exposes ingested discoverable entry")
        # Non-discoverable entry from feed cannot be ingested into relay channels.
        status, feed = node.get("/api/catalog/feed?limit=10")
        hidden = next((e for e in feed.get("entries", [])
                       if e.get("id") != post_id), None)
        if hidden:
            status, err = relay.post("/api/channels/ingest", {"entry": hidden})
            check(status == 400, "relay rejects non-discoverable signed entry")
    finally:
        node.stop()
        relay.stop()
        shutil.rmtree(root, ignore_errors=True)


def directional_feed_checks(p2ppd: str) -> None:
    root = Path(tempfile.mkdtemp(prefix="peeria-directional-feed-"))
    alice = Node(p2ppd, root / "alice", "alice-token")
    bob = Node(p2ppd, root / "bob", "bob-token")
    try:
        alice.start()
        bob.start()
        _, sa = alice.get("/api/state")
        _, sb = bob.get("/api/state")
        alice_pk = sa["identity_pk"]
        bob_pk = sb["identity_pk"]
        check(alice.post("/api/contacts", {"pk": bob_pk, "name": "Bob"})[0] == 200,
              "directional test: alice follows bob without bob following alice")
        time.sleep(0.3)
        status, _ = alice.post("/api/peers/connect", {
            "pk": bob_pk, "host": "127.0.0.1", "port": bob.tcp})
        check(status == 200, "directional test: alice connects to bob")
        deadline = time.time() + 15
        while time.time() < deadline:
            if alice.get("/api/state")[1].get("network", {}).get("peers", 0) >= 1:
                break
            time.sleep(0.2)
        check(alice.post("/api/catalog/posts", {"text": "alice directional post"})[0] == 200,
              "directional test: alice publishes post")
        time.sleep(1.5)
        check(bob.post("/api/catalog/posts", {"text": "bob directional post"})[0] == 200,
              "directional test: bob publishes post")
        deadline = time.time() + 12
        alice_ok = False
        while time.time() < deadline:
            _, feed = alice.get("/api/catalog/feed?limit=20")
            texts = [e.get("text") for e in feed.get("entries", [])]
            if "bob directional post" in texts:
                alice_ok = True
                break
            time.sleep(0.25)
        check(alice_ok,
              "directional test: follower alice receives bob's feed")
        time.sleep(1.0)
        _, feed_b = bob.get("/api/catalog/feed?limit=20")
        bob_texts = [e.get("text") for e in feed_b.get("entries", [])]
        check("bob directional post" in bob_texts and
              "alice directional post" not in bob_texts,
              "directional test: non-follower bob never receives alice's feed")
        _, relations = bob.get("/api/relations")
        check(any(p.get("pk") == alice_pk for p in relations.get("followers", [])),
              "directional test: bob relation model lists alice as follower")
    finally:
        alice.stop()
        bob.stop()
        shutil.rmtree(root, ignore_errors=True)


def main() -> int:
    static_checks()
    if len(sys.argv) > 1:
        api_checks(sys.argv[1])
        directional_feed_checks(sys.argv[1])
    else:
        check(True, "API checks skipped without p2ppd path")
    print("test_peer_policies_api: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
