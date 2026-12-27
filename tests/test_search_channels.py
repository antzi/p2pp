#!/usr/bin/env python3
"""Hashtag, FTS search and open hashtag channel API/static checks."""

from __future__ import annotations

import os
import re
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
    check((ROOT / "common/hashtags.h").is_file() and
          (ROOT / "common/hashtags.cpp").is_file() and
          (ROOT / "SEARCH_CHANNELS.md").is_file() and
          (ROOT / "PEER_POLICIES.md").is_file(),
          "hashtag parser and design documents exist")
    feed = read("qml/pages/FeedPage.qml")
    search = read("qml/pages/SearchPage.qml")
    channels = read("qml/pages/ChannelsPage.qml")
    main = read("qml/Main.qml")
    settings = read("qml/pages/SettingsPage.qml")
    detail = read("qml/dialogs/PostDetailDialog.qml")
    app = read("desktop-qml/src/app_controller.cpp")
    web = read("server/web/index.html")
    swipe_pages = re.findall(
        r"(FeedPage|MessagesPage|PeoplePage|ProfilePage|SearchPage|ChannelsPage|"
        r"SettingsPage|TransfersPage|DeployPage|NodesPage)\s*\{\s*\n\s*"
        r"id:\s*\w+\s*\n\s*clip:\s*true",
        main)
    check(len(swipe_pages) == 10,
          "all SwipeView pages clip overflowing content so adjacent pages cannot bleed")
    check("Flow {\n            visible: root.selectedTag.length > 0" in channels and
          "id: tagField\n                Layout.fillWidth: true\n                Layout.minimumWidth: 0" in channels and
          "Layout.minimumWidth: 0" in channels and
          "Layout.minimumWidth: 0" in settings and
          "wrapMode: Text.Wrap" in settings,
          "narrow-screen channel/settings controls wrap and shrink without overlapping")
    check("postDiscoverable" in feed and
          "Discoverable in hashtag channels" in feed and
          "createPostAdvancedMulti(" in feed and
          "setDiscoverableHashtagPosts" in settings and
          "setSearchMessagesEnabled" in settings and
          "discoverable_hashtag_posts" in app and
          "search_messages_enabled" in app,
          "composer/settings discoverability and opt-in message search wired")
    check("searchAll" in app and "postDetail" in app and
          "openTag" in app and "peeria-tag:" in app and
          "searchEntries" in app and "searchComments" in app and
          "currentScope" in search and "PostDetailDialog" in search and
          "Subscribe" in search and "linkifyHashtagsInPlain" in
          read("common/link_preview.cpp") and
          "app.openTag" in detail and
          "hashtags" in detail,
          "local FTS search, post detail and clickable hashtags wired")
    check("channelSubscriptions" in app and "subscribeChannel" in app and
          "includeInMainFeed" in app and "channelPosts" in app and
          "localHashtags" in app and
          "channelUnreadCount" in app and "markChannelSeen" in app and
          "setChannelCacheLimit" in app and "channelSourceStatus" in app and
          "channelSourceDetails" in app and "updateChannelSource" in app and
          "channelSourcesChanged" in app and "lastOkAt" in app and
          "pruneChannelCacheForTag" in app and
          "Open hashtag interest feeds" in channels and
          "Include in main feed" in channels and
          "Keep cached posts" in channels and "channelUnreadCount" in channels and
          "Source status" in channels and "channelSourceDetails" in channels and
          "Default channel cache retention" in settings and
          "ChannelsPage" in main and "page: 9" in main and
          "isChannelSubscribed" in search,
          "private open hashtag channels page, main-feed toggle, unread/retention/source status and search subscription wired")
    manifest = read("common/channel_manifest.cpp") + read("common/channel_manifest.h")
    block = read("common/channel_block.cpp") + read("common/channel_block.h")
    relay_cpp = read("server/src/channel_relay.cpp")
    config_cpp = read("server/src/config.cpp")
    node_manifest = read("server/src/channel_manifest.cpp")
    node_policy = read("server/src/peer_policy.cpp")
    overlay = read("common/post_update.cpp") + read("common/post_update.h")
    sync = read("common/catalog_sync.cpp") + read("common/catalog_sync.h")
    store = read("common/catalog_store.cpp")
    api = read("server/src/api.cpp")
    node_overlay = read("server/src/post_overlay.cpp")
    check("/api/search" in web and "web-search-query" in web and
          "hashtagifyPlainJs" in web and "web-search-open" in web and
          "/api/channels" in api and
          "channelPostsJson" in read("server/src/catalog.cpp"),
          "Node API and Web UI search/hashtag/channel surfaces wired")
    check("peeria-post-update-v1" in overlay and
          "peeria-post-retract-v1" in overlay and
          "verifyPostOverlayEnvelope" in overlay and
          "post_overlays" in store and "applyPostOverlayEnvelope" in store and
          "effectivePostMetadata" in store and
          "WantPostOverlay" in sync and "PostOverlay" in sync and
          "updateCatalogPost" in node_overlay and
          "retractCatalogPost" in node_overlay and
          "/api/catalog/posts/update" in api and
          "/api/catalog/posts/retract" in api and
          "/api/catalog/posts/overlay" in api and
          "setPostDiscoverable" in app and "retractPost" in app and
          "Discoverable in channels" in detail and "Retract post" in detail and
          "onPostOverlaysChanged" in detail and "postOverlaysChanged" in app and
          "web-post-retract" in web and "web-post-discoverable" in web,
          "signed post update/retraction overlay, sync and desktop/API surfaces wired")
    check("peeria-channel-manifest-v1" in manifest and
          "verifyManifestEnvelope" in manifest and
          "manifestModeratorAuthorized" in manifest and
          "channel_manifests" in store and
          "applyChannelManifestEnvelope" in store and
          "WantChannelManifest" in sync and "ChannelManifests" in sync and
          "publishChannelManifest" in node_manifest and
          "channelManifestsJson" in node_manifest and
          "/api/channels/manifest" in api and "/manifest" in api and
          "publishChannelManifest" in app and "channelManifests" in app and
          "Curated channels" in channels and "Manifest" in channels and
          "Publish manifest" in channels,
          "owner-signed curated channel manifests, sync, API and UI wired")
    check("peeria-channel-action-v1" in manifest and
          "ChannelAction" in manifest and
          "verifyActionEnvelope" in manifest and
          "channel_actions" in store and
          "applyChannelActionEnvelope" in store and
          "loadChannelModerationStateLocked" in store and
          "WantChannelActions" in sync and "ChannelActions" in sync and
          "createChannelAction" in node_manifest and
          "channelActionsJson" in node_manifest and
          "broadcastChannelAction" in node_manifest and
          "/action" in api and "/actions" in api and
          "moderateChannelPost" in app and "channelActions" in app and
          "Channel moderation" in channels and "Hide post" in channels and
          "Ban author" in channels and "moderateChannelPost" in channels and
          "web-channel-hide" in web and "web-channel-ban" in web and
          "web-channel-undo" in web and "web-channel-manifest-publish" in web and
          "web-channel-hide" in web,
          "channel-scoped owner/moderator actions, enforcement and sync wired")
    check("WantChannelPush" in sync and "CancelChannelPush" in sync and
          "ChannelUpdate" in sync and
          "channel_push_subscribers" in store and
          "addChannelPushSubscriber" in store and
          "listChannelPushSubscribers" in store and
          "setChannelPushSubscription" in read("common/catalog_client.cpp") and
          "broadcastChannelUpdate" in read("common/catalog_client.cpp") and
          "broadcastChannelUpdate" in node_policy and
          "announceChannelPush" in node_policy and
          "setChannelPush" in app and "setChannelPushSubscription" in app and
          "Push updates" in channels and "web-channel-push" in web,
          "explicit opt-in channel push updates and subscriber tracking wired")
    check("fetchChannelFromRelay" in relay_cpp and
          "relay-fetch" in relay_cpp and
          "CURLOPT_PROXY" in relay_cpp and
          "socks5h://" in relay_cpp and
          "updateChannelSourceStatus" in relay_cpp and
          "report_source" in relay_cpp and
          "peerIsBlocked" in relay_cpp and
          "peerIsBlocked" in read("server/src/catalog.cpp") and
          "socks_proxy" in config_cpp and
          "--socks-proxy" in config_cpp and
          "PEERIA_SOCKS_PROXY" in config_cpp and
          "/api/channels/fetch-relay" in api and
          "setChannelRelayProxy" in app and
          "QNetworkProxy" in app and
          "Socks5Proxy" in app and
          "Save proxy" in settings and
          "Relay proxy" in settings,
          "privacy-preserving relay fetch, source status parity, blocked-peer filtering and SOCKS proxy settings wired")
    check("peeria-channel-block-v1" in block and
          "verifyBlockEnvelope" in block and
          "channel_blocks" in store and
          "applyChannelBlockEnvelope" in store and
          "loadChannelBlockedTargetsLocked" in store and
          "setChannelBlock" in node_policy and
          "channelBlocksSyncJson" in node_policy and
          "/api/channels/block" in api and "/api/channels/blocks" in api and
          "setChannelBlock" in app and "isChannelBlocked" in app and
          "state.channelBlocks" in app and
          "Block tag" in channels and "Hide author" in channels and
          "web-channel-block-tag" in web and "web-channel-block-author" in web,
          "signed private channel tag/author block records, sync and UI wired")


def api_checks(p2ppd: str) -> None:
    root = Path(tempfile.mkdtemp(prefix="peeria-search-test-"))
    node = Node(p2ppd, root / "node", "search-test-token")
    try:
        node.start()
        status, posted = node.post("/api/catalog/posts", {
            "text": "Hello #Peeria and #Тест café world",
            "discoverable": True,
        })
        check(status == 200 and posted.get("id"),
              "discoverable hashtag post queued")
        post_id = posted["id"]
        status, _ = node.post("/api/catalog/posts", {
            "text": "Hidden #secret note",
            "discoverable": False,
        })
        check(status == 200, "non-discoverable hashtag post queued")

        def feed_ready():
            _, feed = node.get("/api/catalog/feed?limit=10")
            entries = feed.get("entries", [])
            return entries if len(entries) >= 2 else None

        deadline = time.time() + 8
        entries = None
        while time.time() < deadline:
            entries = feed_ready()
            if entries:
                break
            time.sleep(0.2)
        check(bool(entries) and
              any(e.get("extra", "").find('"peeria"') >= 0 for e in entries),
              "post metadata signed with canonical hashtags and discoverability")
        status, comment = node.post("/api/catalog/comments", {
            "post_id": post_id,
            "text": "Nice #peeria comment",
        })
        check(status == 200 and comment.get("id"),
              "hashtagged comment published")

        def search(q: str, scope: str = "all"):
            encoded = urllib.parse.quote(q)
            return node.get(f"/api/search?q={encoded}&scope={scope}")

        status, res = search("peeria")
        kinds = [r.get("kind") for r in res.get("results", [])]
        check(status == 200 and "post" in kinds and "comment" in kinds and
              "tag" in kinds,
              "search returns post, comment and tag results")
        status, res = search("#ТЕСТ")
        check(status == 200 and any(r.get("kind") == "post" for r in res["results"]) and
              any(r.get("kind") == "tag" and r.get("tag") == "тест"
                  for r in res["results"]),
              "unicode hashtag search is case-folded")
        status, res = search("café")
        check(status == 200 and any(r.get("kind") == "post" for r in res["results"]),
              "unicode text search works")
        status, res = search("Nice", "comments")
        check(status == 200 and any(r.get("kind") == "comment" and
                                    r.get("postId") == post_id
                                    for r in res["results"]),
              "comment scope search works")

        status, channels = node.get("/api/channels")
        check(status == 200 and
              any(c.get("tag") == "peeria" and c.get("count", 0) >= 1
                  for c in channels.get("channels", [])),
              "channel list exposes discoverable tags")
        status, channel = node.get("/api/channels/" +
                                   urllib.parse.quote("ТЕСТ") + "/posts")
        check(status == 200 and len(channel.get("entries", [])) == 1 and
              channel["entries"][0].get("id") == post_id,
              "channel endpoint returns discoverable post for unicode tag")
        status, secret = node.get("/api/channels/secret/posts")
        check(status == 200 and secret.get("entries") == [],
              "non-discoverable post excluded from channel endpoint")
        status, hidden = search("secret")
        check(status == 200 and any(r.get("kind") == "post" for r in hidden["results"]),
              "non-discoverable post still searchable locally")

        moderator_pk = "9" * 64
        status, manifest = node.post("/api/channels/manifest", {
            "tag": "#Peeria",
            "title": "Peeria Curated",
            "description": "Curated Peeria updates",
            "rules": "Be kind",
            "moderators": [moderator_pk],
        })
        check(status == 200 and
              manifest.get("manifest", {}).get("tag") == "peeria" and
              manifest.get("manifest", {}).get("title") == "Peeria Curated" and
              manifest["manifest"].get("moderators") == [moderator_pk] and
              manifest["manifest"].get("raw"),
              "owner-signed curated channel manifest published")
        first_seq = manifest.get("manifest", {}).get("seq", 0)
        status, listed = node.get("/api/channels/peeria/manifest")
        check(status == 200 and len(listed.get("manifests", [])) == 1 and
              listed["manifests"][0].get("title") == "Peeria Curated" and
              listed["manifests"][0].get("rules") == "Be kind",
              "channel manifest endpoint lists published manifest")
        status, updated_manifest = node.post("/api/channels/manifest", {
            "tag": "peeria",
            "title": "Peeria Curated v2",
            "description": "Updated description",
            "rules": "New rules",
            "moderators": [],
        })
        check(status == 200 and
              updated_manifest.get("manifest", {}).get("title") ==
              "Peeria Curated v2" and
              updated_manifest.get("manifest", {}).get("seq", 0) > first_seq,
              "channel manifest update has monotonic sequence")
        status, listed = node.get("/api/channels/peeria/manifest")
        check(status == 200 and listed["manifests"][0].get("title") ==
              "Peeria Curated v2" and
              listed["manifests"][0].get("moderators") == [],
              "updated channel manifest replaces previous metadata")
        status, bad = node.post("/api/channels/manifest", {
            "tag": "peeria", "title": ""})
        check(status == 400, "channel manifest requires title")
        status, bad = node.post("/api/channels/manifest", {
            "tag": "bad tag", "title": "T"})
        check(status == 400, "channel manifest validates hashtag")
        status, empty = node.get("/api/channels/nochannel/manifest")
        check(status == 200 and empty.get("manifests") == [],
              "channel manifest endpoint handles unclaimed tags")

        # Channel-scoped hide/unhide and ban/unban actions.
        status, action = node.post("/api/channels/peeria/action", {
            "action": "hide_post", "post_id": post_id})
        check(status == 200 and
              action.get("action", {}).get("action") == "hide_post" and
              action.get("action", {}).get("channel_tag") == "peeria" and
              action.get("raw"),
              "owner channel hide_post action accepted")
        status, channel = node.get("/api/channels/peeria/posts")
        check(status == 200 and not any(e.get("id") == post_id
                                        for e in channel.get("entries", [])),
              "hidden post excluded from channel endpoint")
        status, action = node.post("/api/channels/peeria/action", {
            "action": "unhide_post", "post_id": post_id})
        check(status == 200, "owner channel unhide_post action accepted")
        status, channel = node.get("/api/channels/peeria/posts")
        check(status == 200 and any(e.get("id") == post_id
                                    for e in channel.get("entries", [])),
              "unhidden post returns to channel endpoint")
        target_author = "9" * 64
        status, action = node.post("/api/channels/peeria/action", {
            "action": "ban_author", "target_author": target_author})
        check(status == 200 and
              action.get("action", {}).get("target_author") == target_author,
              "owner channel ban_author action accepted")
        status, action = node.post("/api/channels/peeria/action", {
            "action": "unban_author", "target_author": target_author})
        check(status == 200, "owner channel unban_author action accepted")
        status, actions = node.get("/api/channels/peeria/actions")
        check(status == 200 and len(actions.get("actions", [])) >= 4 and
              any(a.get("action") == "hide_post"
                  for a in actions.get("actions", [])),
              "channel actions query lists moderation history")
        status, bad = node.post("/api/channels/peeria/action", {
            "action": "hide_comment", "post_id": post_id})
        check(status == 400, "invalid channel action rejected")
        status, bad = node.post("/api/channels/peeria/action", {
            "action": "hide_post", "post_id": "f" * 64})
        check(status == 400, "channel hide_post rejects unknown post")
        status, bad = node.post("/api/channels/peeria/action", {
            "action": "ban_author", "owner": "a" * 64,
            "target_author": target_author})
        check(status == 400, "channel action requires owner manifest")

        status, blocked = node.post("/api/channels/block", {
            "target_type": "tag", "target": "#Peeria"})
        check(status == 200 and any(
                  b.get("action") == "block" and b.get("target_type") == "tag" and
                  b.get("target") == "peeria"
                  for b in blocked.get("blocks", [])),
              "signed channel tag block stored")
        status, channel = node.get("/api/channels/peeria/posts")
        check(status == 200 and channel.get("entries") == [],
              "blocked tag hides channel posts")
        status, chans = node.get("/api/channels")
        check(status == 200 and not any(c.get("tag") == "peeria"
                                        for c in chans.get("channels", [])),
              "blocked tag hidden from channel list")
        status, blocks = node.get("/api/channels/blocks")
        check(status == 200 and any(b.get("target") == "peeria" and
                                    b.get("action") == "block"
                                    for b in blocks.get("blocks", [])),
              "channel block list exposes signed records")
        status, _ = node.post("/api/channels/unblock", {
            "target_type": "tag", "target": "peeria"})
        check(status == 200, "channel tag unblock accepted")
        status, channel = node.get("/api/channels/peeria/posts")
        check(status == 200 and any(e.get("id") == post_id
                                    for e in channel.get("entries", [])),
              "unblocking tag restores channel posts")
        author_target = "8" * 64
        status, _ = node.post("/api/channels/block", {
            "target_type": "author", "target": author_target})
        check(status == 200, "signed channel author block stored")
        status, _ = node.post("/api/channels/unblock", {
            "target_type": "author", "target": author_target})
        check(status == 200, "signed channel author unblock stored")
        status, bad = node.post("/api/channels/block", {
            "target_type": "tag", "target": "bad tag"})
        check(status == 400, "channel block validates tag target")
        status, bad = node.post("/api/channels/block", {
            "target_type": "author", "target": node.get("/api/state")[1].get(
                "identity_pk", "0" * 64)})
        check(status == 400, "channel block rejects self author target")
        status, push_subs = node.post("/api/channels/subscribe", {
            "tag": "pushtag", "push": True})
        check(status == 200 and any(
                  s.get("tag") == "pushtag" and s.get("push") is True
                  for s in push_subs.get("subscriptions", [])),
              "channel subscription stores explicit push opt-in")
        status, push_subs = node.post("/api/channels/subscribe", {
            "tag": "pushtag", "push": False})
        check(status == 200 and any(
                  s.get("tag") == "pushtag" and s.get("push") is False
                  for s in push_subs.get("subscriptions", [])),
              "channel push opt-out updates subscription")
        status, _ = node.post("/api/channels/unsubscribe", {"tag": "pushtag"})
        check(status == 200, "push test subscription removed")

        # Server-side relay fetch (Node as privacy shield) with token header.
        import http.server
        import json
        import threading
        status, channel = node.get("/api/channels/peeria/posts")
        check(status == 200 and channel.get("entries"),
              "relay fetch source entry available")
        entry_obj = channel["entries"][0]
        seen = {"token": None, "path": None}

        class RelayHandler(http.server.BaseHTTPRequestHandler):
            def do_GET(self_inner):
                seen["path"] = self_inner.path
                seen["token"] = self_inner.headers.get("X-Peeria-Token")
                if self_inner.path.startswith("/api/channels/peeria/posts"):
                    payload = json.dumps({
                        "ok": True, "tag": "peeria",
                        "entries": [entry_obj],
                        "next": {"ts": entry_obj.get("ts", 1),
                                 "id": entry_obj.get("id", "")},
                        "more": False
                    }).encode()
                    self_inner.send_response(200)
                    self_inner.send_header("Content-Type", "application/json")
                    self_inner.send_header("Content-Length", str(len(payload)))
                    self_inner.end_headers()
                    self_inner.wfile.write(payload)
                elif self_inner.path.startswith("/api/channels/badtag/posts"):
                    self_inner.send_response(500)
                    self_inner.end_headers()
                else:
                    self_inner.send_response(404)
                    self_inner.end_headers()

            def log_message(self_inner, fmt, *args):
                pass

        relay_server = http.server.ThreadingHTTPServer(
            ("127.0.0.1", 0), RelayHandler)
        relay_thread = threading.Thread(target=relay_server.serve_forever,
                                        daemon=True)
        relay_thread.start()
        relay_base = "http://127.0.0.1:%d" % relay_server.server_port
        # The fixture relay listens on loopback; private/LAN relays are opt-in.
        os.environ["PEERIA_ALLOW_PRIVATE_RELAYS"] = "1"
        node2 = Node(p2ppd, root / "node2", "search-test-token2")
        node2.start()
        try:
            status, _ = node2.post("/api/channels/subscribe", {"tag": "peeria"})
            check(status == 200, "relay-fetch target subscribed to channel")
            status, fetched = node2.post("/api/channels/fetch-relay", {
                "url": relay_base, "tag": "peeria", "token": "relay-secret"})
            check(status == 200 and fetched.get("fetched", 0) >= 1 and
                  fetched.get("added") == 1 and
                  len(fetched.get("entries", [])) >= 1 and
                  fetched.get("source", {}).get("ok") is True and
                  fetched.get("source", {}).get("fetched", 0) >= 1 and
                  fetched.get("source", {}).get("cursorTs") ==
                      entry_obj.get("ts"),
                  "Node server-side relay fetch ingests verified entries and reports source status")
            check(seen.get("token") == "relay-secret" and
                  (seen.get("path") or "").find("/api/channels/peeria/posts") >= 0,
                  "Node relay fetch sends API token and canonical tag path")
            status, subs2 = node2.get("/api/channels/subscriptions")
            relay_source = None
            for sub in subs2.get("subscriptions", []):
                if sub.get("tag") == "peeria":
                    relay_source = sub.get("sources", {}).get(
                        "relay:" + relay_base)
            check(isinstance(relay_source, dict) and
                  relay_source.get("ok") is True and
                  relay_source.get("fetched", 0) >= 1 and
                  relay_source.get("added") == 1 and
                  relay_source.get("nextCursorTs", 0) >= 1 and
                  relay_source.get("lastOkAt", 0) >= 1,
                  "Node fetch updates subscription relay source cursor/status")
            status, channel2 = node2.get("/api/channels/peeria/posts")
            check(status == 200 and any(e.get("id") == post_id
                                        for e in channel2.get("entries", [])),
                  "server-side fetched entry queryable on target Node")
            status, _ = node2.post("/api/channels/subscribe", {"tag": "badtag"})
            status, bad = node2.post("/api/channels/fetch-relay", {
                "url": relay_base, "tag": "badtag"})
            check(status == 502, "relay fetch maps upstream HTTP errors to 502")
            status, subs2 = node2.get("/api/channels/subscriptions")
            bad_source = None
            for sub in subs2.get("subscriptions", []):
                if sub.get("tag") == "badtag":
                    bad_source = sub.get("sources", {}).get(
                        "relay:" + relay_base)
            check(isinstance(bad_source, dict) and
                  bad_source.get("ok") is False and
                  bad_source.get("status") == 500 and
                  "HTTP 500" in str(bad_source.get("error", "")),
                  "Node fetch records relay source failure status")
            status, bad = node2.post("/api/channels/fetch-relay", {
                "url": "ftp://relay.invalid", "tag": "peeria"})
            check(status == 400, "relay fetch validates URL scheme")
        finally:
            node2.stop()
            relay_server.shutdown()
            relay_server.server_close()

        status, updated = node.post("/api/catalog/posts/update", {
            "post_id": post_id,
            "hashtags": ["updatedtag"],
            "discoverable": True,
            "comment_policy": "friends",
        })
        check(status == 200 and updated.get("action") == "update" and
              updated.get("discoverable") is True and
              updated.get("hashtags") == ["updatedtag"] and updated.get("raw"),
              "signed post metadata update accepted")
        status, res = search("updatedtag")
        check(status == 200 and any(r.get("kind") == "post" and
                                    r.get("postId") == post_id
                                    for r in res.get("results", [])),
              "updated hashtag discoverable in search")
        status, overlay = node.get(
            "/api/catalog/posts/overlay?post_id=" + post_id)
        check(status == 200 and overlay.get("retracted") is False and
              overlay.get("has_overlay") is True and
              overlay.get("effective", {}).get("discoverable") is True and
              overlay.get("effective", {}).get("hashtags") == ["updatedtag"] and
              overlay.get("effective", {}).get("comment_policy") == "friends",
              "post overlay endpoint reports effective metadata")
        status, channels = node.get("/api/channels")
        check(status == 200 and
              any(c.get("tag") == "updatedtag" and c.get("count", 0) >= 1
                  for c in channels.get("channels", [])) and
              not any(c.get("tag") == "тест"
                      for c in channels.get("channels", [])),
              "channel tag list reflects updated discoverability metadata")
        status, channel = node.get("/api/channels/updatedtag/posts")
        check(status == 200 and len(channel.get("entries", [])) == 1,
              "updated channel exposes post under new tag")
        status, old_channel = node.get("/api/channels/" +
                                       urllib.parse.quote("ТЕСТ") + "/posts")
        check(status == 200 and old_channel.get("entries") == [],
              "old channel tag no longer exposes post")

        status, retracted = node.post("/api/catalog/posts/retract", {
            "post_id": post_id, "reason": "test cleanup"})
        check(status == 200 and retracted.get("action") == "retract" and
              retracted.get("raw"),
              "signed post retraction accepted")
        status, overlay = node.get(
            "/api/catalog/posts/overlay?post_id=" + post_id)
        check(status == 200 and overlay.get("retracted") is True and
              overlay.get("overlay", {}).get("action") == "retract" and
              overlay.get("overlay", {}).get("reason") == "test cleanup",
              "post overlay endpoint reports retraction")
        status, feed = node.get("/api/catalog/feed?limit=10")
        check(status == 200 and not any(e.get("id") == post_id
                                        for e in feed.get("entries", [])),
              "retracted post excluded from catalog feed")
        status, res = search("updatedtag")
        check(status == 200 and not any(r.get("kind") == "post" and
                                        r.get("postId") == post_id
                                        for r in res.get("results", [])),
              "retracted post excluded from search")
        status, channel = node.get("/api/channels/updatedtag/posts")
        check(status == 200 and channel.get("entries") == [],
              "retracted post excluded from channel query")
        status, rejected = node.post("/api/catalog/comments", {
            "post_id": post_id, "text": "late comment"})
        check(status == 400,
              "comments on retracted post rejected")
        status, bad = node.post("/api/catalog/posts/update", {
            "post_id": "f" * 64,
            "hashtags": ["ghost"], "discoverable": True})
        check(status == 400, "update rejects unknown or non-authored post")
    finally:
        node.stop()
        shutil.rmtree(root, ignore_errors=True)


def main() -> int:
    static_checks()
    if len(sys.argv) > 1:
        api_checks(sys.argv[1])
    else:
        check(True, "API checks skipped without p2ppd path")
    print("test_search_channels: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
