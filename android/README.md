# Peeria for Android (Phase 9 developer spike)

This directory contains the Qt 6 Quick/QML Android target. It reuses the shared
C++ core, catalog client, `AppController`/`CoreThread` bridge and the `qml/`
UI module from the desktop app, with a thin Android entry point in
`android/src/main.cpp` and an Android package template under `android/package/`.

## Build prerequisites

- Qt 6 for Android (`android_arm64_v8a` for phones; add `android_x86_64` only
  for the x86_64 emulator) and the matching desktop host Qt for `QT_HOST_PATH`.
  The spike is currently built/tested with Qt 6.6.3.
- Android SDK platform `android-34`, build-tools `34.0.0`, and NDK
  `25.1.8937393` (Qt 6.6's AGP 7.4.1 toolchain).
- JDK 17 (`PEERIA_JAVA_HOME`). Newer JDKs fail the old AGP/R8 dexer.

Example one-time Qt/Qt-Android setup on Linux:

```sh
pip install aqtinstall
aqt install-qt linux android 6.6.3 android_arm64_v8a -m qtmultimedia \
    --autodesktop -O "$HOME/.local/qt-android"
sdkmanager "platforms;android-34" "build-tools;34.0.0" \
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

The script configures with `qt-cmake`, builds the `apk` target and prints the
APK path under `build-android/android/android-build/build/outputs/apk/`.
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
  requested via the Qt activity.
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
  icon, minSdk 24/targetSdk 34, network/foreground-service/notification/
  multicast permissions) and custom FileProvider paths.
- Mobile layout polish: touch-height buttons, Messages switches to a
  single-pane conversation list/thread view with a "Chats" back button on
  narrow/mobile screens, People is responsive with a contact Share action and
  a Shared contacts section (verified signed-profile names, provenance, Add
  person, re-Share and Hide), private recipient selection in the Share dialog,
  Settings retention override fields stack vertically
  on narrow screens, the keyboard-shortcut card is hidden on Android, and
  Settings has a "Background sync" card with shortcuts to the app's Android
  notification settings and app/battery settings.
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
- **Background/release hardening:** background start-on-boot is not
  implemented (Android does not allow starting the Qt activity from a boot
  receiver); the app targets SDK 34, so Android 15's 6-hour `dataSync`
  foreground-service timeout is not yet triggered, but bumping to targetSdk 35
  will require an explicit `Service.onTimeout` fallback or a Play-reviewed
  `specialUse`/other foreground-service strategy. The in-app Background sync
  card links to app/notification/battery settings for OEM battery managers.
  Optional biometric user-auth gating for the Keystore key, final touch/
  safe-area polish, media playback on real hardware, opportunistic/limited
  default retention role and Play Store listing metadata remain. Signed
  release APK/AAB builds and `--aab` packaging are implemented via
  `scripts/build-android.sh`; `.github/workflows/android.yml` builds the
  x86_64 debug APK and runs the emulator smoke test in CI.
