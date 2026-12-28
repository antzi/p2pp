#!/usr/bin/env python3
"""Static checks for Phase 6 polish: shortcuts, accessibility, video posters,
and AppImage/Flatpak packaging recipes (redesign-independent, no Qt runtime)."""

from __future__ import annotations

import subprocess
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
    main_qml = read("qml/Main.qml")
    for seq in ["Ctrl+1", "Ctrl+2", "Ctrl+3", "Ctrl+4", "Ctrl+5",
                "Ctrl+6", "Ctrl+7", "Ctrl+8", "Ctrl+," , "Ctrl+F", "Ctrl+K",
                "Ctrl+N", "Ctrl+Q"]:
        check(f'sequence: "{seq}"' in main_qml, f"Main.qml defines shortcut {seq}")
    check("function focusSearch()" in main_qml and
          "function focusComposer()" in main_qml,
          "Main.qml routes shortcuts to page focus helpers")
    for page_id in ["feedPage", "messagesPage", "peoplePage", "transfersPage",
                    "profilePage", "settingsPage", "searchPage", "nodesPage"]:
        check(page_id in main_qml, f"Main.qml names {page_id} for shortcut routing")

    for rel, role, focusable in [
        ("qml/components/AppButton.qml", "Accessible.Button", "activeFocusOnTab: true"),
        ("qml/components/NavItem.qml", "Accessible.PageTab", "activeFocusOnTab: true"),
        ("qml/components/Toggle.qml", "Accessible.CheckBox", "activeFocusOnTab: true"),
        ("qml/components/AppTextField.qml", "Accessible.EditableText", "Accessible.focusable: true"),
    ]:
        text = read(rel)
        check(role in text, f"{rel} exposes accessible role {role}")
        check("Accessible.name:" in text, f"{rel} exposes an accessible name")
        check(focusable in text, f"{rel} is keyboard focusable")
        check("Keys.onPressed" in text or "TextField" in rel,
              f"{rel} supports keyboard activation")

    for rel in ["qml/components/MediaView.qml", "qml/components/VideoPlayer.qml",
                "qml/components/AudioPlayer.qml", "qml/components/ImageViewer.qml",
                "qml/components/LinkPreviewCard.qml", "qml/components/LinkifiedText.qml",
                "qml/components/MediaTheater.qml",
                "qml/components/PageHeader.qml", "qml/components/MediaThumb.qml",
                "qml/components/Toast.qml", "qml/components/EmptyState.qml",
                "qml/components/Avatar.qml", "qml/pages/SearchPage.qml",
                "qml/pages/MessagesPage.qml", "qml/pages/SettingsPage.qml",
                "qml/pages/ProfilePage.qml", "qml/pages/NodesPage.qml",
                "qml/dialogs/ContactDialog.qml",
                "qml/dialogs/ShareDialog.qml"]:
        check("Accessible." in read(rel), f"{rel} exposes accessibility metadata")

    feed = read("qml/pages/FeedPage.qml")
    check("Accessible.name: \"Post text\"" in feed and
          "activeFocusOnTab: true" in feed and "Keys.onPressed" in feed,
          "Feed composer and gallery tiles are keyboard/accessibility enabled")
    check("function focusComposer()" in feed, "FeedPage exposes focusComposer()")
    search = read("qml/pages/SearchPage.qml")
    check("function focusSearch()" in search, "SearchPage exposes focusSearch()")
    messages = read("qml/pages/MessagesPage.qml")
    check('sequence: "Ctrl+Return"' in messages and
          "Accessible.role: Accessible.ListItem" in messages,
          "Messages supports Ctrl+Return send and accessible conversation rows")
    settings = read("qml/pages/SettingsPage.qml")
    check("Keyboard shortcuts" in settings and "Ctrl+N" in settings and
          "Ctrl+F or Ctrl+K" in settings,
          "Settings documents keyboard shortcuts")
    video_player = read("qml/components/VideoPlayer.qml")
    audio_player = read("qml/components/AudioPlayer.qml")
    check("Qt.Key_Left" in video_player and "Qt.Key_Right" in video_player and
          "Qt.Key_Space" in video_player,
          "VideoPlayer supports keyboard play/pause and seeking")
    check("autoPlay: root.autoPlay" not in video_player and
          "autoPlay: root.autoPlay" not in audio_player and
          "MediaPlayer.LoadedMedia" in video_player and
          "MediaPlayer.LoadedMedia" in audio_player,
          "MediaPlayer components stay compatible with Qt 6.4 (no autoPlay property)")
    ci_workflow = read(".github/workflows/ci.yml")
    check("gstreamer1.0-plugins-base" in ci_workflow and
          "gstreamer1.0-plugins-good" in ci_workflow and
          "qt6-qpa-plugins" in ci_workflow and "qml6-module-qtqml" in ci_workflow,
          "CI installs Qt offscreen/QML runtime and GStreamer backend plugins")
    viewer = read("qml/components/ImageViewer.qml")
    check('sequence: "+"' in viewer and 'sequence: "-"' in viewer,
          "ImageViewer supports keyboard zoom")

    # Link previews, platform video cards and progressive media streaming.
    feed = read("qml/pages/FeedPage.qml")
    messages = read("qml/pages/MessagesPage.qml")
    preview_card = read("qml/components/LinkPreviewCard.qml")
    check("LinkifiedText" in feed and "LinkPreviewCard" in feed and
          "LinkifiedText" in messages and "LinkPreviewCard" in messages,
          "Feed posts, reposts and message threads render linkified text and preview cards")
    linkified = read("qml/components/LinkifiedText.qml")
    check("Play video" not in preview_card and "Play audio" not in preview_card and
          'text: "Open"' not in preview_card and "Load preview" in preview_card and
          "openExternalUrl" in preview_card and
          "Copy link URL" in preview_card and "app.copyText(root.url)" in preview_card and
          "onPressAndHold" in preview_card and
          'objectName: "linkPreviewContextMenu"' in preview_card,
          "LinkPreviewCard opens on tap, keeps click-to-load, and copies URL via long-press menu")
    check("property bool hideLinks" in linkified and
          "stripLinkPreviews" in linkified and
          "hideLinks: !postCard.hasMedia && postCard.postLinks.length > 0" in feed and
          "hideLinks: !!(root.post && root.post.links" in read("qml/dialogs/PostDetailDialog.qml") and
          "hideLinks: msgDelegate.msgLinks.length > 0" in messages,
          "posts/messages hide previewed URLs from body text and keep links on cards")
    check(("onRequestVideoFullscreen" in messages or "MediaGalleryViewer" in messages) and
          "MediaGalleryViewer" in feed and "MediaGalleryThumb" in feed,
          "Feed/post media previews open the full-screen media gallery with switching")
    theater = read("qml/components/MediaTheater.qml")
    check("Window.FullScreen" in theater and "Escape" in theater and
          'sequence: "F"' in theater,
          "MediaTheater supports fullscreen playback and keyboard exit")
    media_view = read("qml/components/MediaView.qml")
    check("streamUrl" in media_view and "Play video while fetching" in media_view and
          "Play audio" in media_view,
          "MediaView streams incomplete catalog video/audio on demand")
    check("stageUrl" not in media_view and
          'root.kind !== "video" ? ""' in media_view and
          'root.kind !== "audio" ? ""' in media_view,
          "MediaView gates inactive audio/video players to avoid duplicate playback")
    app_controller = read("desktop-qml/src/app_controller.cpp")
    desktop_build = read("desktop-qml/CMakeLists.txt")
    check("linkPreviewsEnabled" in read("qml/pages/SettingsPage.qml") and
          "setLinkPreviewsEnabled" in read("qml/pages/SettingsPage.qml") and
          "loadLinkPreviewSettings" in app_controller and
          "linkifyText" in app_controller and "stripLinkPreviews" in app_controller and
          "playVideoLink" in app_controller,
          "Desktop settings opt-out and AppController link/video bridge are wired")
    service_cpp = read("desktop-qml/src/link_preview_service.cpp")
    check("link_preview_service.cpp" in desktop_build and
          "video_link_resolver.cpp" in desktop_build and
          "media_stream_server.cpp" in desktop_build and
          "Qt6::Network" in desktop_build and
          "Http2AllowedAttribute, false" in service_cpp and
          "setPeerVerifyName(cleanHost)" in service_cpp and
          'state")).toString() ==' in service_cpp,
          "desktop build includes pinned HTTP/1.1 link-preview fetcher and media streaming server")
    nodes_page = read("qml/pages/NodesPage.qml")
    client = read("desktop-qml/src/worker_controller_client.cpp")
    check("Child nodes" in nodes_page and "workerController.deploy" in nodes_page and
          "workerController.scaleTo" in nodes_page and
          "workerController.drainInstance" in nodes_page and
          "workerController.removeInstance" in nodes_page and
          "workerController.auditEvents" in nodes_page,
          "Child nodes page deploys, scales, drains, removes and audits workers")
    check("workerController" in read("desktop-qml/src/main.cpp") and
          "worker_controller_client.cpp" in desktop_build and
          "/api/workers/deploy" in client and "/api/workers/instances" in client and
          "/api/workers/providers" in client and "/api/workers/audit" in client,
          "AppController exposes the primary node child-worker controller API client")
    server_html = read("server/web/index.html")
    check("renderLinkPlaceholders" in server_html and
          "renderLinkPreviewHtml" in server_html and
          "play-link-media" in server_html and
          "openVideoModal" in server_html,
          "Web UI renders link previews and opens platform media player")
    check("link_previews_enabled" in server_html and
          "save-link-previews" in server_html and
          "Streaming while fetching" in server_html,
          "Web UI exposes preview opt-out and progressive catalog media streaming")
    common_lp = read("common/link_preview.cpp")
    post_share_dialog = read("qml/dialogs/PostShareDialog.qml")
    post_detail = read("qml/dialogs/PostDetailDialog.qml")
    android_activity = read("android/package/src/org/peeria/app/PeeriaActivity.java")
    android_manifest = read("android/package/AndroidManifest.xml")
    check("publish.x.com/oembed" in common_lp and
          "www.tiktok.com/oembed" in common_lp and
          "instagram_oembed" in common_lp and
          "oembed_post" in common_lp and
          "social" in read("qml/components/LinkPreviewCard.qml") and
          "social" in server_html,
          "Social-network oEmbed detection and native/Web UI social cards are wired")
    check("m_catalogAllPosts" in app_controller and
          "contactSharedPostIds" in app_controller and
          "makeHelloFor" in read("common/catalog_sync.cpp") and
          "makeHelloFor" in read("common/catalog_client.cpp") and
          "makeHelloFor" in read("server/src/catalog.cpp") and
          "explicit_channel_ids" in read("server/src/catalog.cpp") and
          (ROOT / "scripts/peeria-announce-release.py").is_file() and
          "peeria-release-announcer.timer" in read("scripts/install-release-announcer.sh"),
          "Default feed visibility, own-head sync hello filtering and release announcer are wired")
    check("post_share.cpp" in read("common/CMakeLists.txt") and
          "renderPostCard" in read("desktop-qml/src/qr_share.cpp") and
          "PostShareDialog" in feed and "postShareDialog" in feed and
          "Repost post on Peeria" in feed and "Share to…" in feed and
          "Share to…" in post_detail and
          "Restricted-audience posts cannot be shared outside Peeria" in post_share_dialog and
          "Only already-cached thumbnails are used" in post_share_dialog and
          "https://peeria.social/download" in post_share_dialog and
          "sharePost" in android_activity and
          'android:host="post"' in android_manifest and
          "copyPostShareText" in app_controller and
          "sharePostCard" in app_controller and
          "postLinkOpenRequested" in app_controller and
          "catalog-share" in server_html and
          "catalogPostExternallyShareable" in server_html and
          "peeria://post/v1/" in server_html and
          "https://peeria.social/download" in server_html,
          "Share-to portable text/card, download link, deep links and restricted-post blocking are wired")

    # Large-video poster thumbnails: QML renders cached poster images and no
    # longer creates a MediaPlayer per thumbnail; C++ poster cache exists.
    thumb = read("qml/components/MediaThumb.qml")
    check("MediaPlayer" not in thumb and "VideoOutput" not in thumb,
          "MediaThumb does not create per-tile video decoders")
    check("videoPosterUrl" in thumb and "posterUrl" in thumb,
          "MediaThumb uses cached C++ poster URLs")
    poster_cpp = read("desktop-qml/src/video_poster.cpp")
    poster_h = read("desktop-qml/src/video_poster.h")
    check("QCryptographicHash::Sha256" in poster_cpp and
          "QMediaPlayer" in poster_cpp and "QProcess" in poster_cpp,
          "VideoPosterCache extracts frames asynchronously with ffmpeg fallback")
    check("m_maxConcurrent = 2" in poster_h and "pruneCache" in poster_h,
          "VideoPosterCache bounds concurrency and prunes old posters")
    controller = read("desktop-qml/src/app_controller.cpp")
    check("VideoPosterCache" in controller and "videoPosterReady" in controller,
          "AppController exposes poster cache to QML")
    desktop_cmake = read("desktop-qml/CMakeLists.txt")
    check("video_poster.cpp" in desktop_cmake and "Qt6::Multimedia" in desktop_cmake,
          "desktop build links the poster cache and Qt Multimedia")

    # Packaging recipes.
    appimage = ROOT / "scripts/package-peeria-appimage.sh"
    flatpak_sh = ROOT / "scripts/package-peeria-flatpak.sh"
    manifest = ROOT / "packaging/flatpak/org.peeria.Peeria.yaml"
    metainfo = ROOT / "packaging/flatpak/org.peeria.Peeria.metainfo.xml"
    desktop = ROOT / "packaging/flatpak/org.peeria.Peeria.desktop"
    for path in (appimage, flatpak_sh, manifest, metainfo, desktop):
        check(path.is_file(), f"packaging file exists: {path.relative_to(ROOT)}")
    check("--stage-only" in appimage.read_text() and
          "linuxdeploy" in appimage.read_text() and
          "appimagetool" in appimage.read_text(),
          "AppImage recipe supports staging and linuxdeploy/appimagetool")
    subprocess.run(["bash", "-n", str(appimage)], check=True)
    subprocess.run(["bash", "-n", str(flatpak_sh)], check=True)
    manifest_text = manifest.read_text()
    check("app-id: org.peeria.Peeria" in manifest_text and
          "runtime: org.kde.Platform" in manifest_text and
          "name: libsodium" in manifest_text and "name: miniupnpc" in manifest_text,
          "Flatpak manifest defines app id, KDE runtime and bundled dependencies")
    subprocess.run(["bash", str(flatpak_sh), "--validate-only"], check=True,
                   capture_output=True)
    release = read(".github/workflows/release.yml")
    check("build-linux:" in release and "build-linux-deb:" in release and
          "build-android:" in release and
          "debian:12" in release and
          "package-peeria-node.sh" in release and
          "package-peeria-desktop.sh" in release and
          "package-peeria-appimage.sh" in release and
          "package-peeria-flatpak.sh" in release and
          "appimagetool" in release and
          "org.kde.Sdk//6.8" in release and
          "librsvg2-common" in release and
          "ANDROID_KEYSTORE_BASE64" in release and
          "PEERIA_ANDROID_VERSION_CODE" in release and
          "build-android-release" in release and
          "peeria-${VERSION}-android-arm64.apk" in release and
          "SHA256SUMS" in release and
          "needs: [build-linux, build-linux-deb, build-android]" in release,
          "release workflow builds Debian 12-compatible packages, AppImage/Flatpak, signed Android APK/AAB and checksums")
    package_deps = read("scripts/package-deps.sh")
    p2pp_core_cmake = read("core/CMakeLists.txt")
    deps_cmake = read("cmake/dependencies.cmake")
    check("P2PP_USE_SYSTEM_MINIUPNPC" in deps_cmake and
          "P2PP_BUNDLED_MINIUPNPC" in p2pp_core_cmake and
          "third_party/miniupnpc/src/miniupnpc.c" in p2pp_core_cmake and
          "P2PP_BUNDLED_MINIUPNPC" in read("core/src/upnp.c") and
          "P2PP_USE_SYSTEM_MINIUPNPC=ON" in manifest_text and
          "peeria_add_elf_depends" in read("scripts/package-peeria-desktop.sh") and
          "peeria_add_elf_depends" in read("scripts/package-peeria-node.sh") and
          "readelf -d" in package_deps and
          "t64" in package_deps and
          "libminiupnpc" not in package_deps,
          "miniupnpc is statically bundled and .deb dependencies are distro-portable")
    for script in ("scripts/package-deps.sh", "scripts/package-peeria-desktop.sh",
                   "scripts/package-peeria-node.sh"):
        subprocess.run(["bash", "-n", str(ROOT / script)], check=True)
    check("peeria-node_*.deb" in read("scripts/package-peeria-desktop.sh") and
          "OUT_DIR" in read("scripts/package-peeria-desktop.sh") and
          "peeria-<version>-android-arm64.apk" in read("scripts/README.md") and
          "Download prebuilt releases" in read("README.md"),
          "release docs and package embedding paths are wired")
    print("test_phase6_ux_packaging: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
