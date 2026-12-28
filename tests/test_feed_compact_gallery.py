#!/usr/bin/env python3
"""Static checks for compact feed previews and detailed-post media gallery."""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def main() -> int:
    feed = read("qml/pages/FeedPage.qml")
    detail = read("qml/dialogs/PostDetailDialog.qml")
    viewer = read("qml/components/MediaGalleryViewer.qml")
    thumb = read("qml/components/MediaGalleryThumb.qml")

    check("id: feedPostText" in feed and
          "maximumLineCount: root.narrow ? 5 : 6" in feed and
          "elide: Text.ElideRight" in feed and
          "feedPostText.truncated" in feed and
          'text: "Read more"' in feed and
          'text: "View post"' in feed and
          "root.openPost(postCard.postId)" in feed and
          "function openPost(postId)" in feed,
          "feed post text is clamped with Read more and View post actions")

    check("hasMedia: postMedia.length > 0" in feed and
          "firstMedia: hasMedia ? postMedia[0] : ({})" in feed and
          "firstLink: (!hasMedia && postLinks.length > 0)" in feed and
          "visible: !postCard.hasMedia && postCard.postLinks.length > 0" in feed and
          "compact: true" in feed and
          'text: "View all " + postCard.postLinks.length + " links in post"' in feed and
          "visible: postCard.hasMedia" in feed and
          "MediaGalleryThumb" in feed and
          "feedMediaViewer.openGallery" in feed and
          "MediaGalleryViewer {" in feed,
          "feed shows at most one compact link or media preview with gallery viewer")

    check("GridLayout" not in feed.split("delegate: Rectangle {", 2)[2].split("Embedded / attached posts")[0] or
          "model: postCard.postMedia" not in feed,
          "feed no longer renders every post media attachment in full")
    check("model: postCard.feedEmbedded" in feed and
          "feedEmbedded: embeddedPosts.length > 0" in feed and
          "maximumLineCount: 3" in feed and
          "embeddedCard.embeddedMedia" in feed,
          "feed embeds only one compact shared-post summary")

    check("LinkifiedText" in detail and
          "plainText: root.post.text || \"\"" in detail and
          "Repeater {\n                            model: root.post.links || []" in detail and
          "mediaItems: (root.post && root.post.media) ? root.post.media : []" in detail and
          "function mediaThumbSize()" in detail and
          "MediaGalleryThumb {" in detail and
          "mediaGalleryViewer.openGallery(" in detail and
          "MediaGalleryViewer {" in detail and
          "model: root.mediaItems" in detail,
          "detailed post dialog shows full text/links and media gallery thumbnails")

    for needle, message in [
        ("objectName: \"mediaGalleryViewer\"", "full-window media gallery dialog exists"),
        ("function openGallery(items, index, pk)", "gallery accepts a media list and start index"),
        ("function previous()", "gallery switches to previous media"),
        ("function next()", "gallery switches to next media"),
        ("sequence: \"Left\"", "gallery supports left arrow key"),
        ("sequence: \"Right\"", "gallery supports right arrow key"),
        ("accessibleName: \"Previous media\"", "gallery exposes previous arrow button"),
        ("accessibleName: \"Next media\"", "gallery exposes next arrow button"),
        ("root.count > 1", "gallery arrows appear for multiple media"),
        ("showImage", "gallery renders versioned image media"),
        ("VideoPlayer", "gallery renders video media"),
        ("AudioPlayer", "gallery renders audio media"),
        ("TextEdit", "gallery renders text media previews"),
        ("width: Overlay.overlay ? Overlay.overlay.width", "gallery fills the window"),
    ]:
        check(needle in viewer, message)

    check("objectName: \"mediaGalleryThumb\"" not in thumb and
          "Accessible.role: Accessible.Button" in thumb and
          "Open full-screen media viewer" in thumb and
          "Keys.onPressed" in thumb and
          "MediaThumb {" in thumb and
          "signal activated()" in thumb and
          "kindLabel()" in thumb,
          "gallery thumbnail is accessible/keyboard-clickable and reuses MediaThumb")

    media_view = read("qml/components/MediaView.qml")
    media_thumb = read("qml/components/MediaThumb.qml")
    controller_cpp = read("desktop-qml/src/app_controller.cpp")
    check("function refreshVideoPoster()" in media_view and
          "onVideoPosterReady" in media_view and
          "posterUrl: root.videoPoster" in media_view,
          "MediaView video poster updates asynchronously when posterReady fires")
    check("function refreshVideoPoster()" in viewer and
          "onVideoPosterReady" in viewer and
          "posterUrl: root.videoPoster" in viewer,
          "MediaGalleryViewer video poster updates asynchronously when posterReady fires")
    check("posterImageReady" in media_thumb and
          "onMediaChanged: refreshPoster()" in media_thumb and
          "status === Image.Ready" in media_thumb,
          "MediaThumb keeps video placeholder until cached poster image loads")
    check("embeddedDetailCard.embeddedMedia" in detail and
          "mediaGalleryViewer.openGallery(\n" in detail,
          "detailed post dialog renders shared-post media previews")
    check("loadPostSharePreview(const QVariantMap &post," in controller_cpp and
          "posters->posterPathForFile(path)" in controller_cpp and
          "buildPostShareCardImage(info, post, m_posters)" in controller_cpp,
          "shared post card reuses cached video posters as preview images")
    print("test_feed_compact_gallery: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
