#!/usr/bin/env python3
"""Static checks for contact/device-pairing QR features and release wiring."""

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
    check(read("VERSION").strip() == "0.11.0" and
          "VERSION 0.11.0" in read("CMakeLists.txt") and
          '#define PEERIA_VERSION "0.11.0"' in read("desktop-qml/src/main.cpp") and
          '#define PEERIA_VERSION "0.11.0"' in read("android/src/main.cpp") and
          '#define PEERIA_VERSION "0.11.0"' in read("server/src/api.cpp") and
          '#define PEERIA_VERSION "0.11.0"' in read("server/src/node.cpp") and
          '#define PEERIA_VERSION "0.11.0"' in read("server/src/main.cpp") and
          '#define PEERIA_VERSION "0.11.0"' in read("desktop-qml/src/app_controller.cpp") and
          "0.11.0" in read("server/web/index.html") and
          'release version="0.11.0"' in read(
              "packaging/flatpak/org.peeria.Peeria.metainfo.xml"),
          "release version 0.11.0 is wired across desktop, server, Android and Web UI")

    check((ROOT / "third_party/qrcodegen/qrcodegen.hpp").is_file() and
          (ROOT / "third_party/qrcodegen/qrcodegen.cpp").is_file() and
          (ROOT / "third_party/qrcodegen/LICENSE").is_file() and
          (ROOT / "third_party/qrcodejs/qrcode.js").is_file() and
          (ROOT / "third_party/qrcodejs/LICENSE").is_file() and
          "add_subdirectory(third_party/qrcodegen)" in read("CMakeLists.txt") and
          "peeria_qrcodegen" in read("desktop-qml/CMakeLists.txt") and
          "peeria_qrcodegen" in read("android/CMakeLists.txt") and
          "qr_share.cpp" in read("desktop-qml/CMakeLists.txt") and
          "qr_share.cpp" in read("android/CMakeLists.txt") and
          "qr_payload.cpp" in read("common/CMakeLists.txt"),
          "vendored QR encoder libraries and shared payload/card sources are linked")

    payload = read("common/qr_payload.cpp")
    check("peeria://contact/v1/" in payload and
          "peeria-pair:" in payload and
          "secret" in payload and
          "server" in payload and
          "isSafeHttpServer" in payload and
          "parsePayload" in read("common/qr_payload.h"),
          "shared contact/pairing QR payload parser and generator are implemented")

    app_h = read("desktop-qml/src/app_controller.h")
    app_cpp = read("desktop-qml/src/app_controller.cpp")
    check("contactQrDataUrl" in app_h and "createContactCard" in app_h and
          "saveContactCardTo" in app_h and "shareContactCard" in app_h and
          "scanQrCode" in app_h and "pairFromQrPayload" in app_h and
          "contactQrScanned" in app_h and "pairQrScanned" in app_h and
          "qr_share.h" in app_cpp and "qr_payload.h" in app_cpp and
          "renderContactCard" in app_cpp and
          "startQrScanner" in app_cpp and
          "shareImage" in app_cpp and
          "nativeQrScanned" in app_cpp and
          "startServerPairingWithSession" in app_cpp and
          "connectPrimaryP2p" in app_cpp and
          "primary_p2p_host" in app_cpp and
          'secret' in app_cpp and
          "approvedIdentity" in app_cpp,
          "AppController generates QRs/cards, dispatches scans and pairs tokenlessly from QR sessions")

    profile = read("qml/pages/ProfilePage.qml")
    people = read("qml/pages/PeoplePage.qml")
    contact_dialog = read("qml/dialogs/ContactDialog.qml")
    onboarding = read("qml/pages/OnboardingPage.qml")
    main_qml = read("qml/Main.qml")
    check("app.contactQrDataUrl" in profile and
          "Contact QR code" in profile and
          "Create contact card" in profile and
          "shareCardDialog" in profile and
          "FileDialog" in profile and
          "app.createContactCard" in profile and
          "app.shareContactCard" in profile and
          "app.scanQrCode(\"contact\")" in people and
          "app.scanQrCode(\"contact\")" in contact_dialog and
          'peeria://contact/v1/' in contact_dialog and
          "maximumLength: 1024" in contact_dialog and
          "linkMatch" in contact_dialog and
          "openContactFromQr" in people and
          "onContactQrScanned" in main_qml and
          "app.scanQrCode(\"pair\")" in onboarding and
          "pairingLinkField" in onboarding and
          "onPairQrScanned" in onboarding and
          "app.pairFromQrPayload" in onboarding and
          '"qr":' in read("qml/components/Icon.qml") and
          '"scan":' in read("qml/components/Icon.qml"),
          "desktop/Android QML shows contact QR, share-card preview and scan/pairing entry points")

    manifest = read("android/package/AndroidManifest.xml")
    activity = read("android/package/src/org/peeria/app/PeeriaActivity.java")
    scan = read("android/package/src/org/peeria/app/QrScanActivity.java")
    gradle = read("android/package/build.gradle")
    check('android.permission.CAMERA' in manifest and
          'android:name="org.peeria.app.QrScanActivity"' in manifest and
          'android:scheme="peeria" android:host="contact"' in manifest and
          'android:scheme="peeria-pair"' in manifest and
          'android.intent.action.VIEW' in manifest and
          'com.google.zxing:core:3.5.3' in gradle and
          "startQrScanner" in activity and
          "shareImage" in activity and
          "nativeQrScanned" in activity and
          "dispatchPendingQr" in activity and
          "FileProvider.getUriForFile" in activity and
          "CameraDevice" in scan and "ImageReader" in scan and
          "QRCodeReader" in scan and "matchesPurpose" in scan and
          "requestPermissions" in scan and
          "PlanarYUVLuminanceSource" in scan and
          "ACTION_SEND" in activity,
          "Android QR scanner, contact-card sharing, deep links and CAMERA permission are wired with pure-Java ZXing/Camera2")

    devices = read("server/src/devices.cpp")
    api = read("server/src/api.cpp")
    web = read("server/web/index.html")
    check("session.secret = randomHex(16)" in devices and
          "&secret=" in devices and
          "require_secret" in devices and
          "listen_port" in devices and
          "pairing_exchange_path" in api and
          "secret" in api and
          "kQrCodegenJs" in api and
          'path == "/qrcode.js"' in api and
          "script-src 'self' 'unsafe-inline'" in api and
          "qr_codegen_embedded.h" in read("server/CMakeLists.txt") and
          "third_party/qrcodejs/qrcode.js" in read("server/CMakeLists.txt") and
          "share-contact-card" in web and
          "contact-card-modal" in web and
          "renderContactCardCanvas" in web and
          "pairing-qr-modal" in web and
          "openPairingQrModal" in web and
          "pairing_uri" in web and
          "drawQrToCanvas" in web and
          "parseContactInput" in web and
          'src="qrcode.js"' in web,
          "Node Web UI renders contact QR/cards and pairing QR; server pairing secret/tokenless API and JS route are wired")

    docs = (read("CONTACT_SHARING.md") + read("IDENTITY.md") +
            read("android/README.md") +
            read("android/play-store/console-declarations.md") +
            read("android/play-store/privacy-policy.md") +
            read("CHANGELOG.md"))
    check("peeria://contact/v1/" in read("CONTACT_SHARING.md") and
          "Contact QR and share card" in read("CONTACT_SHARING.md") and
          "peeria-pair:" in read("IDENTITY.md") and
          "QR pairing format" in read("IDENTITY.md") and
          "QrScanActivity" in read("android/README.md") and
          "CAMERA" in read("android/play-store/console-declarations.md") and
          "QR scanner" in read("android/play-store/privacy-policy.md") and
          "## 0.11.0" in read("CHANGELOG.md"),
          "QR contact/pairing formats, Android permissions and 0.11.0 changelog are documented")

    check((ROOT / "tests/test_qr_pairing_contacts.py").is_file() and
          "test_qr_pairing_contacts" in read("tests/CMakeLists.txt") and
          "test_qr_payload" in read("tests/CMakeLists.txt") and
          "test_qr_payload.cpp" in str(list((ROOT / "tests").glob("test_qr_*"))) and
          "third_party/qrcodegen/**" in read(".github/workflows/android.yml") and
          "third_party/qrcodejs/**" in read(".github/workflows/android.yml"),
          "QR payload, parser, pairing API tests and Android workflow paths are registered")

    feed = read("qml/pages/FeedPage.qml")
    profile = read("qml/pages/ProfilePage.qml")
    main_qml = read("qml/Main.qml")
    settings = read("qml/pages/SettingsPage.qml")
    scanner = read("android/package/src/org/peeria/app/QrScanActivity.java")
    check("property bool composerOpen: false" in feed and
          "Create post" in feed and "Open the post composer" in feed and
          "root.composerOpen = false" in feed and
          "postCard.postId" in feed and
          "fullRetentionText" in feed and
          "Show full retention information" in feed and
          "onPostShared" in feed and
          "SwipeView" in main_qml and "pageOrder" in main_qml and
          "interactive: window.mobilePlatform" in main_qml and
          "InfoTip" in feed and "InfoTip" in read("qml/components/EmptyState.qml") and
          "pkText" in profile and "visible: app.expertMode" in profile,
          "feed composer/retention/assessment fixes, swipe navigation, InfoTips and compact Profile are wired")
    check("anchorDialog" in settings and "moveIdentityToServer" in settings and
          "exportMigrationBundle" in settings and "iconOnlyButtons" in settings and
          "setIconOnlyButtons" in read("desktop-qml/src/app_controller.cpp") and
          "backupLocalPrimaryIdentityForMigration" in read("desktop-qml/src/app_controller.cpp") and
          "discoveredContactNames" in read("desktop-qml/src/app_controller.cpp") and
          "updatePostStats" in read("desktop-qml/src/app_controller.cpp") and
          "Theme_DeviceDefault_NoActionBar" in scanner and
          "int rotation = (sensorOrientation - displayDegrees + 360) % 360" in scanner and
          "int preferred = (sensorOrientation - displayDegrees + 360) % 360" in scanner and
          "(displayDegrees - sensorOrientation" not in scanner and
          "rotations" in scanner and "scheduleCameraRetry" in scanner,
          "identity-anchor migration UI, optimistic assessments, profile-derived contact names and scanner fixes are wired")
    check(read("VERSION").strip() == "0.11.0" and
          "VERSION_NAME=0.11.0" in read("android/version.properties") and
          "VERSION_CODE=11000" in read("android/version.properties"),
          "release 0.11.0 version markers are ready")

    print("test_qr_features: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
