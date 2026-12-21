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
  action) is started from the Android entry point so the embedded core keeps
  syncing/seeding when the activity is backgrounded. On Android 13+ the entry
  point requests notification permission via the Qt activity.
- Android manifest/package metadata (`org.peeria.app`, label `Peeria`, launcher
  icon, minSdk 24/targetSdk 34, network/foreground-service/notification/
  multicast permissions) and custom FileProvider paths.
- Emulator compatibility: the Android emulator's SwiftShader OpenGL path
  mis-renders Qt Quick content, so the entry point selects the software scene
  graph on `ranchu` emulators only; physical devices keep the normal GPU path.

## Known limitations / next steps

- **Secure storage:** identity/device seed files are currently mode 0600 in
  app-private storage. Wrap keys with Android Keystore before beta/release.
- **File/media picking and sharing:** desktop `FileDialog`/`FolderDialog`
  flows need Android SAF/MediaStore pickers, share intents and camera capture.
  Desktop-only BYO-VM provisioning is hidden on mobile; the worker/child-node
  pages are not in the mobile navigation yet.
- **Background/release hardening:** foreground-service start-on-boot/battery
  optimization guidance, Android 15 `dataSync` foreground-service time-limit
  policy (or Play `specialUse` review), wake-lock polish, touch sizing,
  insets/safe areas, media playback on real hardware, opportunistic/limited
  default retention role, release signing, AAB packaging and CI emulator smoke
  tests remain.
