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
    app_h = read("desktop-qml/src/app_controller.h")
    film = read("qml/components/MediaFilmStrip.qml")
    image_viewer = read("qml/components/ImageViewer.qml")
    android_activity = read("android/package/src/org/peeria/app/PeeriaActivity.java")

    check("id: feedPostText" in feed and
          "clickable: true" in feed and
          "onActivated: root.openPost(postCard.postId)" in feed and
          "function handleLink(link)" in linkified and
          "signal activated()" in linkified and
          "property bool showSeeMore" in linkified and
          "property string seeMoreLabel" in linkified and
          "peeria-see-more" in linkified and
          "root.seeMoreActivated()" in linkified and
          "showSeeMore: !postCard.expanded && postCard.hasMoreAttachments" in feed and
          'seeMoreLabel: "see more..."' in feed and
          "onSeeMoreActivated: postCard.expanded = true" in feed and
          "id: feedSeeMore" not in feed and
          "postCard.hasMoreAttachments" in feed and
          "attachmentCount: postMedia.length + postLinks.length" in feed and
          "attachmentCount > 1" in feed and
          "maximumLineCount: postCard.expanded ? 0 : (root.narrow ? 5 : 6)" in feed and
          "postCard.expanded = true" in feed and
          'text: "Read more"' not in feed and
          'text: "View post"' not in feed and
          'text: "View all " + postCard.postLinks.length + " links in post"' not in feed and
          'text: "View all " + postCard.embeddedPosts.length + " shared posts in post"' not in feed,
          "feed text opens the post view, see more is inline in the post text and "
          "legacy View post/link buttons are removed")

    check("visible: !postCard.expanded && !postCard.hasMedia" in feed and
          "firstLink: (!hasMedia && postLinks.length > 0)" in feed and
          "compact: true" in feed and
          "model: postCard.expanded ? postCard.postLinks : []" in feed and
          "visible: postCard.hasMedia && !postCard.expanded" in feed and
          "visible: postCard.hasMedia && postCard.expanded" in feed and
          "model: postCard.postMedia" in feed and
          "MediaGalleryThumb" in feed and
          "feedMediaViewer.openGallery" in feed and
          "MediaGalleryViewer {" in feed and
          "MediaFilmStrip {" in feed and
          "items: postCard.postMedia" in feed and
          "onItemActivated: function(index)" in feed and
          "Tap the thumbnail to open the full-screen gallery" not in feed and
          "Tap the thumbnail to view full screen" not in feed and
          'text: root.kindLabel(postCard.firstMedia.kind || "file")' not in feed,
          "feed uses a horizontal media film roll and hides right-side media info")

    check("model: postCard.expanded ? postCard.embeddedPosts" in feed and
          "feedEmbedded: embeddedPosts.length > 0" in feed and
          "embeddedCard.embeddedMedia" in feed and
          "items: embeddedCard.embeddedMedia" in feed,
          "feed shows one compact shared-post summary collapsed and all shared posts expanded")

    check("itemCount" in film and
          "ListView.Horizontal" in film and
          "orientation: ListView.Horizontal" in film and
          "ScrollBar.horizontal" in film and
          "onActivated: root.itemActivated(index)" in film,
          "MediaFilmStrip scrolls media left/right at one fixed height")

    check("anchors.bottomMargin: root.narrow ? 0 : 24" in feed and
          "footer: Item {" in feed and
          "height: root.narrow ? 78 : 56" in feed and
          "id: composeFab" in feed,
          "Android feed list extends behind the floating compose button instead of clipping above it")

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
          "model: root.mediaItems" in detail and
          "MediaFilmStrip {" in detail and
          "items: embeddedDetailCard.embeddedMedia" in detail and
          "media items · click a thumbnail to view full screen" not in detail,
          "detailed post dialog shows full text/links and clean media gallery thumbnails")

    check("function formatTimestamp(" in detail and
          'Qt.formatDateTime(new Date(Number(ts) * 1000), "MMM d, hh:mm")' in detail and
          "text: root.formatTimestamp(root.post.timestamp)" in detail and
          "function relationStatus()" in detail and
          "id: relationTxt" in detail and
          "Layout.fillWidth: true\n                                                Layout.minimumWidth: 0\n                                                text: root.authorName()" in detail and
          "root.post.timestamp" in detail,
          "post detail shows date under author name and lifts relation status beside the name")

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
          "kindLabel()" in thumb and
          "visible: root.kind === \"video\"" in thumb and
          "height: 26" not in thumb and
          "text: root.mediaName" not in thumb,
          "gallery thumbnail is accessible, overlays only videos and hides image names")

    check("if (root.currentIndex > 0)" in viewer and
          "if (root.currentIndex < root.count - 1)" in viewer and
          "% root.count" not in viewer and
          "visible: root.count > 1 && root.currentIndex > 0" in viewer and
          "visible: root.count > 1 && root.currentIndex < root.count - 1" in viewer and
          "Screen.devicePixelRatio" in viewer and
          "viewerImage.sourceSize.width" in viewer and
          "actualScale: fitScale * root.zoom * root.pixelRatio" in viewer and
          "Math.round(root.actualScale * 100) + \"%\"" in viewer and
          "app.copyMediaImage(root.currentLocalPath" in viewer and
          "app.shareMediaFile(root.currentLocalPath" in viewer and
          "app.saveMediaFile(root.currentLocalPath" in viewer and
          'accessibleName: "Copy image"' in viewer and
          'accessibleName: "Share image as file to another app"' in viewer and
          'accessibleName: "Save image to local device"' in viewer,
          "image gallery clamps prev/next at ends, shows real pixel ratio and offers copy/share/save")

    check("Screen.devicePixelRatio" in image_viewer and
          "img.sourceSize.width" in image_viewer and
          "actualScale: fitScale * root.zoom * root.pixelRatio" in image_viewer and
          "zoomRatioText" in image_viewer and
          "app.copyMediaImage(root.imageSource" in image_viewer and
          "app.shareMediaFile(root.imageSource" in image_viewer and
          "app.saveMediaFile(root.imageSource" in image_viewer,
          "single-image viewer uses real pixel zoom and offers copy/share/save")

    check("copyMediaImage" in app_h and "shareMediaFile" in app_h and
          "saveMediaFile" in app_h and
          "void AppController::copyMediaImage(" in app_cpp and
          "void AppController::shareMediaFile(" in app_cpp and
          "void AppController::saveMediaFile(" in app_cpp and
          "mime->setImageData(image)" in app_cpp and
          "QFileDialog::getSaveFileName(" in app_cpp and
          "copyImageToClipboard" in android_activity and
          "shareMediaFile" in android_activity and
          "saveImageToDevice" in android_activity and
          "ClipboardManager" in android_activity and
          "MediaStore.Images.Media" in android_activity and
          "Environment.DIRECTORY_PICTURES" in android_activity,
          "copy/share/save picture actions are wired on desktop and Android")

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

    comment_grid = read("qml/components/CommentMediaGrid.qml")
    comment_chips = read("qml/components/CommentAttachmentChips.qml")
    web_ui = read("server/web/index.html")
    check("objectName: \"commentMediaGrid\"" in comment_grid and
          "app.fetchCommentAttachment(" in comment_grid and
          "MediaGalleryViewer" in comment_grid and
          "isActiveMime" in comment_grid and
          "Load attachment" in comment_grid and
          "CommentMediaGrid {" in feed and
          "CommentMediaGrid {" in detail and
          "CommentMediaGrid {" in thread,
          "comment attachments render in feed/post detail/thread views with explicit load and safe active-content handling")
    check("CommentAttachmentChips {" in feed and
          "CommentAttachmentChips {" in detail and
          "CommentAttachmentChips {" in thread and
          "createCommentWithMedia" in app_h and
          "void AppController::createCommentWithMedia(" in app_cpp and
          "publishLocalMediaFiles(catalog, paths, names" in app_cpp and
          "fetchCommentAttachment" in app_h and
          "void AppController::fetchCommentAttachment(" in app_cpp and
          "validateCommentMediaReferences" in app_cpp and
          "purpose == QLatin1String(\"comment\") ? 4" in controller_cpp and
          "commentMediaAttachDialog" in feed and
          "commentAttachDialog" in feed and
          "commentMediaAttachDialog" in detail and
          "commentAttachDialog" in detail and
          "commentMediaAttachDialog" in thread and
          "commentAttachDialog" in thread and
          "Attachments stay on your devices" in feed and
          "not encrypted" in feed and
          "not encrypted" in detail and
          "not encrypted" in thread and
          "Remove comment attachment" in comment_chips and
          "CommentSharedMediaDialog {" in feed and
          "CommentSharedMediaDialog {" in detail and
          "CommentSharedMediaDialog {" in thread and
          "addSharedCommentMedia" in feed and
          "attachMediaInfohashes" in app_h,
          "comment composer media chips, local/shared picker and media publication are wired on desktop and Android")
    check("resolveMedia(\n                            QString::fromStdString(m.collection),\n                            QString::fromStdString(m.path),\n                            QString::fromStdString(m.name), m.size,\n                            QString::fromStdString(m.mime),\n                            QString::fromStdString(m.kind), false, false, false)" in controller_cpp and
          "comment attachments are never auto-fetched on feed refresh" not in controller_cpp,
          "desktop feed refresh resolves comment attachments without auto-fetch or shared-media pollution")
    check("catalogActivityMediaData" in web_ui and
          "renderCommentMedia(c," in web_ui and
          "catalog-comment-fetch" in web_ui and
          "media_paths" in web_ui and
          "comment-media-input-" in web_ui and
          "/api/catalog/comments/attachment/fetch" in web_ui and
          "commentMimeIsActive" in web_ui and
          "Load attachment" in web_ui,
          "Node Web UI renders comment attachments manually and posts bounded media_paths")
    check("media_alt" in web_ui and "comment-alt-input-" in web_ui and
          "altText" in web_ui and
          "web-comment-retract" in web_ui and
          "/api/catalog/comments/retract" in web_ui and
          "comment-alt-input-" in web_ui,
          "Node Web UI supports comment alt text, metadata stripping notice and retraction")
    check("app.retractComment(" in feed and
          "app.retractComment(" in detail and
          "app.retractComment(" in thread and
          "retractComment" in app_h and
          "void AppController::retractComment(" in app_cpp and
          "publishCommentRetract" in app_cpp and
          "altText" in app_cpp and
          "altText" in comment_grid and
          "media_sanitize.h" in app_cpp and
          "stripImageMetadataFile" in app_cpp,
          "desktop/Android comment retraction, alt text display and image metadata stripping are wired")
    check("public-export-format" in web_ui and
          "catalog-collection-public-export-magnet" in web_ui and
          "catalog-collection-public-fetch" in web_ui and
          "infohash_v1" in web_ui and "infohash_v2" in web_ui and
          "refreshNetworkDiagnostics" in web_ui and
          "/api/network/diagnostics" in web_ui and
          "stat-utp-links" in web_ui and "stat-holepunch" in web_ui,
          "Node Web UI exposes public export formats/magnets/fallback and network diagnostics")
    print("test_feed_compact_gallery: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
