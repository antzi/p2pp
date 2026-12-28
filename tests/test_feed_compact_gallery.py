#!/usr/bin/env python3
"""Static checks for compact feed previews, inline expansion, comment threads
and the detailed-post media gallery."""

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
    linkified = read("qml/components/LinkifiedText.qml")
    preview = read("qml/components/LinkPreviewCard.qml")
    thread = read("qml/dialogs/CommentThreadDialog.qml")
    peer_card = read("qml/dialogs/PeerProfileDialog.qml")
    app_cpp = read("desktop-qml/src/app_controller.cpp")

    check("id: feedPostText" in feed and
          "clickable: true" in feed and
          "onActivated: root.openPost(postCard.postId)" in feed and
          "function handleLink(link)" in linkified and
          "signal activated()" in linkified and
          'text: "see more..."' in feed and
          "postCard.hasMoreAttachments" in feed and
          "attachmentCount: postMedia.length + postLinks.length" in feed and
          "attachmentCount > 1" in feed and
          "maximumLineCount: postCard.expanded ? 0 : (root.narrow ? 5 : 6)" in feed and
          "postCard.expanded = true" in feed and
          'text: "Read more"' not in feed and
          'text: "View post"' not in feed and
          'text: "View all " + postCard.postLinks.length + " links in post"' not in feed and
          'text: "View all " + postCard.embeddedPosts.length + " shared posts in post"' not in feed,
          "feed text opens the post view, see more expands multiple attachments inline "
          "and legacy View post/link buttons are removed")

    check("visible: !postCard.expanded && !postCard.hasMedia" in feed and
          "firstLink: (!hasMedia && postLinks.length > 0)" in feed and
          "compact: true" in feed and
          "model: postCard.expanded ? postCard.postLinks : []" in feed and
          "visible: postCard.hasMedia && !postCard.expanded" in feed and
          "visible: postCard.hasMedia && postCard.expanded" in feed and
          "model: postCard.postMedia" in feed and
          "MediaGalleryThumb" in feed and
          "feedMediaViewer.openGallery" in feed and
          "MediaGalleryViewer {" in feed,
          "feed shows a compact preview when collapsed and every media/link preview when expanded")

    check("model: postCard.expanded ? postCard.embeddedPosts" in feed and
          "feedEmbedded: embeddedPosts.length > 0" in feed and
          "embeddedCard.embeddedMedia" in feed,
          "feed shows one compact shared-post summary collapsed and all shared posts expanded")

    check("fromEndorsed" in app_cpp and
          "c.fromEndorsed === true || c.self === true" in feed and
          "postCard.postComments.length" in feed and
          "Comments (" in feed,
          "main feed comment display is limited to endorsed contacts (plus own comments)")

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

    check("spacing: 0" in preview and
          "Layout.preferredHeight: root.hasImage" in preview and
          "text: root.title" in preview and
          "id: fullCard" in preview,
          "post-view link previews render a full-width picture with the headline below")

    check('objectName: "commentThreadDialog"' in thread and
          'objectName: "commentReturnButton"' in thread and
          'text: "Return"' in thread and
          "function collectResponses(" in thread and
          'text: "Responses (" + root.responses.length + ")"' in thread and
          "function openResponse(" in thread and
          "function goBack()" in thread and
          "app.createComment(root.postId, root.currentCommentId" in thread and
          "commentThreadDialog.openFor(root.postId, commentId)" in detail and
          "root.openCommentThread(postCard.postId" in feed,
          "clicking a comment opens a nested thread view with responses and a Return button")

    check("postQualityButton" in feed and
          'text: "Post quality: " + activeLabel' in feed and
          'text: "Neutral"' in feed and
          'objectName: "postQualityTrust"' in feed and
          'objectName: "postQualityDoubt"' in feed and
          'objectName: "postQualitySpam"' in feed and
          "function setPostQuality(" in feed and
          "Post quality: signed Trust/Doubt/Spam assessments" in feed and
          "postQualityMenu" in feed and
          "detailPostQualityButton" in detail and
          "Post quality: signed Trust/Doubt/Spam assessments" in detail and
          'text: "Neutral"' in detail and
          "function setPostQuality(" in detail,
          "post quality is one neutral-default dropdown with inline explanation")

    check('objectName: "postShareButton"' in feed and
          'text: "Share"' in feed and
          'text: "Repost"' in feed and
          'text: "Share to…"' in feed and
          "postShareMenu" in feed and
          'objectName: "detailShareButton"' in detail and
          'text: "Repost"' in detail and
          'text: "Share to…"' in detail and
          "detailShareMenu" in detail,
          "Repost and Share to are combined into one Share dropdown")

    check('visible: !root.post.selfPost && root.isContact()' not in detail and
          'text: "Message"' not in detail and
          "function openPeerProfile()" in detail and
          "PeerProfileDialog {" in detail and
          "openPeerProfile()" in detail and
          "root.openPeerProfile(" in feed and
          'objectName: "peerProfileDialog"' in peer_card and
          'text: "Add person"' in peer_card,
          "post view omits the top-right Message button and author click opens the feed contact card")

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
