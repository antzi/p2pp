# F-Droid release preparation

This directory contains the upstream-side preparation for releasing Peeria
(`org.peeria.app`) through F-Droid. It covers both paths F-Droid supports:

1. **Main F-Droid repository (`f-droid.org`)** — submit the build recipe to
   [`fdroid/fdroiddata`](https://gitlab.com/fdroid/fdroiddata); F-Droid builds
   from the public tag and signs/publishes the APK.
2. **A self-hosted F-Droid repository** — publish the existing signed release
   APK from `peeria.social` for users who want F-Droid-style updates before
   main-repository inclusion (or while waiting for the active-development rule).

## Current status (0.17.0)

Prepared in this repository:

- `fastlane/metadata/android/en-US/` — F-Droid/Play store listing text,
  changelog for versionCode `17000`, 512×512 icon and 1024×500 feature graphic.
  F-Droid reads this from the latest release tag automatically.
- `android/version.properties` — single `VERSION_NAME` / `VERSION_CODE` pair
  used by `scripts/build-android.sh` and by F-Droid update checks.
- `fdroid/metadata/org.peeria.app.yml` — draft `fdroiddata` recipe for
  `0.17.0` (signed upstream tag/commit, Qt 6.10.2 and OpenSSL 3.0.22 built from
  source via `srclibs`, NDK 28.2, F-Droid flavor).
- `fdroid/srclibs/Qt6.yml` — Qt supermodule srclib definition for fdroiddata
  (`https://github.com/qt/qt5.git`, tag `v6.10.2`). OpenSSL uses the existing
  fdroiddata `OpenSSL.yml` (`https://github.com/openssl/openssl.git`).
- `scripts/fdroid-build.sh` — reproducible steps mirroring the recipe:
  build host Qt → cross-build Android arm64 Qt → build OpenSSL 3 for Android →
  build unsigned arm64 APK with `PEERIA_FDROID=ON`.
- `PEERIA_FDROID` CMake option / `scripts/build-android.sh --fdroid` —
  F-Droid-specific build variant (same `org.peeria.app` ID and versionCode):
  - disables the automatic GitHub Release update check at startup and in
    Settings (`Updates for this build are managed by F-Droid`) so the app does
    not make unsolicited update-check requests (F-Droid `Tracking`
    anti-feature concern);
  - defaults live link previews to **off** (users can opt in in Settings), so
    opening the app does not automatically contact third-party sites;
  - keeps `PEERIA_VERSION_CHECK_URL` as a test/private-mirror override; the
    Settings update-check button is hidden in the F-Droid variant.
- `THIRD_PARTY_NOTICES.md` — dependency/license inventory for reviewers.

## Inclusion-criteria review against F-Droid policy

| Requirement | Peeria status |
|---|---|
| Free/open-source license | **Pass** — GPL-3.0-or-later (`LICENSE`, `packaging/flatpak/org.peeria.Peeria.metainfo.xml`; metadata uses `License: GPL-3.0-or-later`) |
| Complete public source + release tags | **Pass** — `https://github.com/antzi/p2pp`, tags `vX.Y.Z`; recipe pins a full commit hash |
| No proprietary tracking/ads/GMS/Firebase | **Pass** — no analytics, ads or proprietary SDKs; `THIRD_PARTY_NOTICES.md` lists dependencies; `Tracking` auto-update concern handled by `PEERIA_FDROID` |
| No prebuilt binary blobs in source | **Pass** — only launcher PNGs, fastlane graphics/website assets are tracked; no `.so`/`.a`/`.jar`/`.aar` in git. `android/prebuilt/` is gitignored and regenerated from source (OpenSSL checksum-verified script) |
| Dependencies from source or trusted repos | **Pass/disclose** — AndroidX Core from Google Maven, ZXing Core from Maven Central; Qt/OpenSSL/libsodium/SQLite/miniupnpc/libutp/qrcodegen/qrcodejs built/bundled from source. Qt and OpenSSL are source `srclibs`; CMake fetches pinned `libsodium-cmake` commit (network during configure) and Gradle fetches trusted Maven/Gradle artifacts |
| Unique Android application ID | **Pass** — `org.peeria.app` (note: not derived from `peeria.social`; advisory only, changing ID would break existing installs/upgrades) |
| No anti-features undisclosed | **Pass with F-Droid variant** — F-Droid build disables automatic GitHub update checks and defaults link previews off; no ads/NonFreeNet/TetheredNet requirement (Peeria works P2P without any project server; `peeria.social` is documentation/download only) |
| Actively developed for 6 months in public | **Not yet met by history alone** — repository public history begins 2026-12-18; F-Droid's inclusion policy asks for 6 months unless the app has proven users, the author maintains other F-Droid apps, or F-Droid grants an exception. Submit an RFP/MR when eligible or ask F-Droid maintainers with user evidence; meanwhile use a self-hosted F-Droid repo or sideload APK |

### Build-system investigation

- **Qt 6.10.2 is the main blocker for the main repository recipe.** F-Droid
  forbids downloading prebuilt Qt binaries (e.g. `aqtinstall`) and Debian does
  not package Qt for Android. `fdroid/metadata/org.peeria.app.yml` therefore
  builds Qt host tools and Android arm64 Qt from the Qt supermodule source
  (`srclib Qt6@v6.10.2`, modules `qtbase,qtdeclarative,qtmultimedia,qtsvg,qtimageformats,qtshadertools`)
  following the pattern used by other Qt 6 apps in fdroiddata (e.g. Kid3).
  The host QtMultimedia build can use the installed FFmpeg/GStreamer dev
  packages; the Android QtMultimedia build configures `-DFEATURE_ffmpeg=OFF`
  to use Android's platform MediaPlayer plugin without a cross-compiled FFmpeg.
  This is heavy (host + Android cross build, ~4 h timeout) and can exceed
  buildserver disk/time limits; F-Droid may need infrastructure assistance or
  to build it on a larger runner. `scripts/fdroid-build.sh` mirrors the exact
  steps for local verification.
- **OpenSSL 3.0.22 for Android** is also built from source via existing
  `OpenSSL@openssl-3.0.22` srclib and `scripts/build-android-openssl.sh
  --source-dir`; no prebuilt TLS libraries are committed.
- **Gradle/AGP**: Gradle 8.11.1 + AGP 8.10.1, compile/target SDK 36,
  build-tools 36.0.0, NDK 28.2.13676358. `androidx.core:core:1.16.0` and
  `com.google.zxing:core:3.5.3` come from trusted Google Maven / Maven Central.
  The recipe installs platform 36/build-tools 36.0.0 with `sdkmanager` in
  `prebuild` and uses the buildserver JDK (17 or newer; `scripts/build-android.sh`
  accepts JDK 17+). No custom Gradle repository or local JAR is used.
- **Native stages**: `scripts/build-android-openssl.sh` builds OpenSSL with NDK
  r28c and 16 KB ELF alignment; Qt 6.10.2 is built with the same NDK. The app
  targets minSdk 28/targetSdk 36 with 16 KB page-size-compatible binaries.
- **libsodium** uses CMake `FetchContent` pinned to commit
  `cfebfd3da486d5a86c644c8b47067e5411c7599c`; F-Droid builds need network at
  configure time or can vendor/stub that source as a srclib later. The recipe
  currently relies on the buildserver's network access (as Gradle/Maven do).
- **Source scanner**: no binary `.so`/`.jar` tracked; fastlane/website PNGs are
  documentation assets. `android/prebuilt/` is not in git. If a local release
  tag accidentally contains `android/prebuilt/`, use `scandelete:
  android/prebuilt` in the build entry.

### Signing and reproducible-build choice

F-Droid's main repository normally signs its own APK with the F-Droid key. That
means a user switching from the GitHub-signed APK to the F-Droid APK must
uninstall/reinstall (Android signature mismatch; local data is lost unless
backed up). To keep the upstream signing key, the app must become reproducible
and the metadata must add:

```yaml
Binaries: https://github.com/antzi/p2pp/releases/download/v%v/peeria-%v-android-arm64.apk
AllowedAPKSigningKeys: <SHA-256 of upstream signing certificate>
```

The upstream signing certificate for the 0.7.x APKs has SHA-256 fingerprint
`27bbe6775ba96da1bbe9090e479bcf17172d1f630546f1d6b1f895095afdb434`
(read with `apksigner verify --print-certs`; keep this value for future
`AllowedAPKSigningKeys`). This is **not enabled yet** because our Qt/OpenSSL
build is not yet verified byte-reproducible on the F-Droid buildserver;
F-Droid can still build/sign its own APK without `Binaries`. Revisit
reproducibility (fixed SDK/NDK paths, `SOURCE_DATE_EPOCH`, `--build-id=none`,
prefix maps, Gradle metadata) after the first successful F-Droid build.

## Submitting to the main F-Droid repository

1. Tag a release (e.g. `v0.17.0`) containing the updated `fastlane/` metadata
   and `android/version.properties`; wait for GitHub Release assets.
2. In a fork of `https://gitlab.com/fdroid/fdroiddata`:
   - copy `fdroid/metadata/org.peeria.app.yml` → `metadata/org.peeria.app.yml`;
     it is pinned to the `v0.17.0` commit `ac46aa056bee5b3cbae0195e30e4915bf031f803` (for future releases add a
     new `Builds:` entry using `git rev-list -n1 vX.Y.Z`);
   - add `fdroid/srclibs/Qt6.yml` → `srclibs/Qt6.yml` (OpenSSL already exists
     as `srclibs/OpenSSL.yml`).
3. Validate with fdroidserver:
   ```sh
   fdroid readmeta
   fdroid rewritemeta org.peeria.app
   fdroid lint org.peeria.app
   fdroid build -v -l org.peeria.app
   ```
   The Qt/OpenSSL source build is long; run in the F-Droid buildserver
   container/CI or a machine with sufficient disk/time.
4. Open a merge request (`New App: org.peeria.app`) or an RFP issue first if
   the 6-month rule needs discussion. Physical-device screenshots can be added
   under `fastlane/metadata/android/en-US/images/phoneScreenshots/` before
   submission (the feature graphic and icon already satisfy the metadata
   basics; our emulator screenshots had SwiftShader rendering artifacts and
   were not committed).

## Self-hosted F-Droid repository (immediate option)

Because main-repo inclusion has the 6-month-history condition and a heavy Qt
source build, an own repository can be served from `peeria.social` using the
existing signed arm64 APK (same signing key as GitHub releases). On a machine
with `fdroidserver`:

```sh
fdroid init
# configure repo/keystore (keep the repo signing key secret/backed up)
cp dist/peeria-0.17.0-android-arm64.apk repo/
fdroid update --create-metadata
# deploy repo/ + index files to https://peeria.social/fdroid/repo/
```

Users add `https://peeria.social/fdroid/repo` in an F-Droid client. This can be
scripted/deployed later once the repo signing key is created; no private repo
key is stored in this repository. The upstream GitHub APK remains the source
of truth and the F-Droid main-repo recipe remains ready for submission.

## Social Network category comparison

[`SOCIAL_NETWORK_COMPARISON.md`](SOCIAL_NETWORK_COMPARISON.md) compares Peeria
with all 50 apps in the F-Droid Social Network category (snapshot 2026-12-27):
model/network, identity/server requirements, social features, messaging/media
and licenses, plus a summary of how Peeria differs from the category (P2P,
cryptographic identity, integrated media/collections, optional self-hosted Node,
platform coverage).

## Version bump checklist for future F-Droid releases

1. Update `VERSION`, `CMakeLists.txt`, Android version markers, and
   `android/version.properties` (`VERSION_NAME`, `VERSION_CODE` from the
   formula `major*1000000 + minor*1000 + patch`).
2. Add `fastlane/metadata/android/en-US/changelogs/<versionCode>.txt`
   (max 500 characters) and keep `fastlane` description/icon/graphics current.
3. Add a `Builds:` entry to `fdroid/metadata/org.peeria.app.yml` with the new
   tag's full commit hash and versionName/versionCode; update `CurrentVersion`
   and `CurrentVersionCode`.
4. Run `tests/test_fdroid.py`, `scripts/build-android.sh --fdroid --release`
   (or `scripts/fdroid-build.sh`), and update `THIRD_PARTY_NOTICES.md` if
   dependencies change.
