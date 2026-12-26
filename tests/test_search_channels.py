#!/usr/bin/env python3
"""Hashtag, FTS search and open hashtag channel API/static checks."""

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
          "Open hashtag interest feeds" in channels and
          "Include in main feed" in channels and
          "ChannelsPage" in main and "page: 9" in main and
          "isChannelSubscribed" in search,
          "private open hashtag channels page, main-feed toggle and search subscription wired")
    check("/api/search" in web and "web-search-query" in web and
          "hashtagifyPlainJs" in web and "web-search-open" in web and
          "/api/channels" in read("server/src/api.cpp") and
          "channelPostsJson" in read("server/src/catalog.cpp"),
          "Node API and Web UI search/hashtag/channel surfaces wired")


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
