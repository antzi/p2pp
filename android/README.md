# Peeria for Android (Phase 9)

This directory contains the Qt 6 Quick/QML Android target. It reuses the shared
C++ core, catalog client, `AppController`/`CoreThread` bridge and the `qml/`
UI module from the desktop app, with a thin Android entry point in
`android/src/main.cpp` and an Android package template under `android/package/`.

## Build prerequisites

- Qt 6 for Android (`android_arm64_v8a` for phones; add `android_x86_64` only
  for the x86_64 emulator) and the matching desktop host Qt for `QT_HOST_PATH`.
  The spike is currently built/tested with Qt 6.6.3.
- Android SDK platform `android-35`, build-tools `35.0.0`, and NDK
  `25.1.8937393` (targetSdk 35 / Android 15).
- JDK 17 (`PEERIA_JAVA_HOME`). The build uses Gradle 8.7 and Android Gradle
  Plugin 8.6.1 (pinned under `android/package/gradle/wrapper/`); the first
  build needs network access so the Gradle wrapper/AGP can be fetched into the
  Gradle cache.

Example one-time Qt/Qt-Android setup on Linux:

```sh
pip install aqtinstall
aqt install-qt linux android 6.6.3 android_arm64_v8a -m qtmultimedia \
    --autodesktop -O "$HOME/.local/qt-android"
sdkmanager "platforms;android-35" "build-tools;35.0.0" \
    "ndk;25.1.8937393"
```

## Build

First build the Android OpenSSL TLS libraries (once per ABI; output goes to
`android/prebuilt/openssl/<abi>/`, which is gitignored):

```sh
./scripts/build-android-openssl.sh --abi all
```

Then build the APK:

```sh
./scripts/build-android.sh --build-dir build-android
# For an emulator APK with the x86_64 Qt kit:
PEERIA_QT_ANDROID="$HOME/.local/qt-android/6.6.3/android_x86_64" \
  ./scripts/build-android.sh --build-dir build-android-x86
```

Signed release APK / Play Store AAB builds use a keystore supplied through
environment variables (never committed; the script maps them to Qt's
`QT_ANDROID_KEYSTORE_*` variables and `androiddeployqt --sign`):

```sh
PEERIA_ANDROID_KEYSTORE_PATH=/path/to/release.jks \
PEERIA_ANDROID_KEYSTORE_PASSWORD=... \
PEERIA_ANDROID_KEY_ALIAS=... \
PEERIA_ANDROID_KEY_PASSWORD=... \
  ./scripts/build-android.sh --build-dir build-android-release --release --aab
# omit --aab for a signed APK instead of an AAB
```

The script configures with `qt-cmake`, installs the repository's Gradle 8.7
wrapper properties into the generated Android build, builds the `apk`/`aab`
target and prints the artifact path under `build-android/android/android-build/`.
Set `PEERIA_ANDROID_VERSION_CODE` to a new integer for every Play Store upload
(default `1`).
Debug builds are signed for `adb install -r`; release builds need a release
keystore configured separately. When `android/prebuilt/openssl/<abi>/libssl_3.so`
and `libcrypto_3.so` exist, CMake bundles them into the APK through
`QT_ANDROID_EXTRA_LIBS` so QtNetwork's OpenSSL backend can perform HTTPS.

## Implemented in this spike

- Shared QML application launched through a QGuiApplication/Qt Quick Android
  entry point, including the compact bottom-tab navigation (Feed, Messages,
  People, Profile, Settings) and stacked onboarding cards.
- Embedded in-process core daemon using app-private storage
  (`QStandardPaths::AppDataLocation`, not `~/.peeria`) with local root identity
  generation, catalog store and device certificate files.
- Android core build without desktop OpenSSL/miniupnpc: self-contained SHA-1,
  legacy MSE responder stub, UPnP stub and `skip_upnp`; libsodium and SQLite are
  built by CMake for Android.
- Native first-run server pairing in `AppController` using QtNetwork +
  libsodium (no Python helper needed): calls the device pairing API, writes
  `device.seed`, `device_cert.json` and `root_chain.json`, and starts the core
  as a delegated server-held device. HTTPS works with bundled OpenSSL 3
  (`libssl_3.so`/`libcrypto_3.so`, built by `scripts/build-android-openssl.sh`),
  including update checks against the canonical GitHub VERSION URL.
- Background lifecycle: `PeeriaBackgroundService` (`dataSync` foreground
  service, persistent low-importance notification with tap-to-open and Stop
  action) is started from the Android entry point and restarted on activity
  resume after Stop, so the embedded core keeps syncing/seeding when the
  activity is backgrounded. `android.app.background_running=true` keeps Qt
  event loops alive while suspended; Android 13+ notification permission is
  requested via the Qt activity. The app targets SDK 35; on Android 15+ the
  service handles the six-hour `dataSync` foreground-service timeout via
  `Service.onTimeout(int, int)`, stops foreground mode gracefully, posts a
  "Background sync paused" notification and resumes when Peeria is reopened.
- Native Android document picker, camera capture and share intents:
  `PeeriaActivity` extends QtActivity and uses Storage Access Framework
  `ACTION_OPEN_DOCUMENT` to pick attachments for Feed posts, Messages and file
  sharing. Selected content is copied on a background thread into app-private
  `files/incoming/` and delivered to QML via JNI. A mobile "Add media" dialog
  offers "Choose file or photo" and "Take photo"; the latter launches
  `MediaStore.ACTION_IMAGE_CAPTURE` with a FileProvider output URI, grants URI
  write permission to camera handlers and imports the captured JPEG.
  `ACTION_SEND`/`ACTION_SEND_MULTIPLE` text or file shares from other apps
  populate the Feed composer; multiple stream attachments are copied and
  attached together (published as one multi-file catalog collection on the
  post or message). Settings' auto-share "Choose folder" uses the SAF
  `ACTION_OPEN_DOCUMENT_TREE` picker to import a recursive snapshot of the
  selected folder into app-private `files/autoshare/imported-*` for local
  auto-share scanning. The selected tree URI is persisted and the snapshot is
  refreshed atomically every minute while the activity is in the foreground
  (and immediately on resume), so later additions/changes/deletions in the
  provider tree propagate while using the app or on reopen. The manifest
  declares only the permissions Peeria needs
  (internet/network, wake lock, foreground service, notifications, Wi-Fi
  multicast); Qt's default camera/audio/storage permissions are not inserted.
- Android Keystore seed protection: the core accepts optional seed
  load/save callbacks (`p2pp_config_t.seed_load`/`seed_save`), and the Android
  app stores `identity.seed`, `root.seed` and `device.seed` only as
  AES-256-GCM encrypted `*.seed.enc` blobs via `PeeriaSeedStore` using a
  non-exportable AndroidKeyStore key (`peeria.identity.seed.v1`). Existing raw
  seed files are migrated into the Keystore on first load and removed.
- Android manifest/package metadata (`org.peeria.app`, label `Peeria`, launcher
  icon, minSdk 24/targetSdk 35, network/foreground-service/notification/
  multicast permissions) and custom FileProvider paths. Play Store listing
  text, privacy policy and Play Console/FGS/data-safety declaration notes are
  in `android/play-store/`. The GitHub release workflow builds a signed arm64
  APK/AAB with the stable keystore secrets (`ANDROID_KEYSTORE_BASE64`,
  `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`, `ANDROID_KEY_PASSWORD`) and
  attaches them to GitHub Releases.
- Mobile layout polish: touch-height buttons, Messages switches to a
  single-pane conversation list/thread view with a "Chats" back button on
  narrow/mobile screens, People is responsive with a contact Share action and
  a Shared contacts section (verified signed-profile names, provenance, Add
  person, re-Share and Hide), private recipient selection in the Share dialog,
  Settings retention override fields stack vertically
  on narrow screens, the keyboard-shortcut card is hidden on Android, and
  Settings has a "Background sync" card with shortcuts to the app's Android
  notification settings and app/battery settings. On Android 15+ the activity
  applies edge-to-edge system-bar/IME insets and the dark DeviceDefault window
  theme to the Qt content container so the status bar, navigation bar and
  keyboard never overlap headers or the bottom tabs; Feed composer actions
  stack, Profile/People/Messages/Settings/dialogs constrain or wrap long keys,
  names, fields and action buttons, and Feed's centered onboarding/empty cards
  stay clipped below the composer when the keyboard shrinks the viewport.
- Emulator compatibility: the Android emulator's SwiftShader OpenGL path
  mis-renders Qt Quick content, so the entry point selects the software scene
  graph on `ranchu` emulators only; physical devices keep the normal GPU path.
- Smoke script: `scripts/test-android-emulator.sh --apk PATH` installs a debug
  APK on a connected emulator, checks activity + foreground service launch,
  runs first-run onboarding, and verifies encrypted seed files, daemon startup
  and absence of fatal crashes.

## Known limitations / next steps

- **Folder tree sharing:** SAF folder selection imports a snapshot into
  app-private storage for auto-share and refreshes it periodically while
  foregrounded / on resume; changes made while the app is fully backgrounded
  propagate on the next foreground refresh. Desktop-only BYO-VM provisioning
  is hidden on mobile; the worker/child-node pages are not in the mobile
  navigation yet.
- **Android platform/Play version requirements:** the manifest targets SDK
  35 (Android 15) with minSdk 24 (Android 7.0), so on newer releases such as
  Android 17 (API 37) the app runs with Android's target-35 compatibility
  behavior; edge-to-edge/IME insets and dark system bars are handled for
  Android 15+. Google Play now requires new apps and updates to target API 36
  or higher (deadline August 31, 2026, extensions ended November 1, 2026), and
  requires 64-bit native libraries to support 16 KB page sizes (Play
  requirement since November 1, 2025). The current Qt 6.6.3/NDK 25.1 build's
  prebuilt ELF segments are 4 KB-aligned, so before the next Play upload or
  for Android 16+ devices configured with 16 KB pages, upgrade the Qt for
  Android kit (Qt 6.10, or 6.8.5+/6.9.3+), rebuild with NDK r28+ (16 KB
  alignment), rebuild the bundled OpenSSL libraries with
  `-Wl,-z,max-page-size=16384`, and review target-36/37 behavior changes
  (including the Android 17 local-network runtime permission for LAN
  discovery/SSDP if targeting API 37). Sideload APKs continue to work on
  4 KB-page Android 7–17 devices.
- **Background/release hardening:** start-on-boot is intentionally not
  implemented. Android 15 restricts launching `dataSync` foreground services
  from `BOOT_COMPLETED`, and Peeria should not start background syncing
  without user action; opening the app (or `onResume`) restarts the service.
  Android 15's six-hour threshold is handled by `Service.onTimeout` with a
  graceful stop and "Background sync paused" notification, and the in-app
  Background sync card links to app/notification/battery settings for OEM
  battery managers. Remaining before production: Play Store graphics (512×512
  icon, feature graphic, real-device screenshots), physical-device validation
  (camera capture, media playback, background/timeout behavior), optional
  biometric user-auth gating for the Keystore key, remaining touch polish, and
  opportunistic/limited default retention role. Signed release
  APK/AAB builds and `--aab` packaging are implemented via
  `scripts/build-android.sh`; `.github/workflows/android.yml` builds the
  x86_64 debug APK and runs the emulator smoke test in CI.
