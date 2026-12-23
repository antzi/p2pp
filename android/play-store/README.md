# Google Play release metadata and checklist

This directory holds the text listing, privacy policy and Play Console notes
for the Peeria Android app (`org.peeria.app`). Store graphics still need to be
produced before submitting (see the checklist below).

## Current target and packaging

- `minSdkVersion`: 24
- `compileSdkVersion` / `targetSdkVersion`: 35 (Android 15)
- Release format: signed Android App Bundle (`.aab`) built with
  `scripts/build-android.sh --release --aab` and a release keystore supplied
  through `PEERIA_ANDROID_KEYSTORE_*`.
- Gradle/AGP: Gradle 8.7 + Android Gradle Plugin 8.6.1 (pinned in
  `android/package/build.gradle` and `android/package/gradle/wrapper/`), with
  SDK platform 35 and build-tools 35.0.0.
- `versionName` follows the repository `VERSION` / CMake project version;
  `versionCode` defaults to 1 and must be incremented for each upload via
  `PEERIA_ANDROID_VERSION_CODE`.

## Files

- `listing/en-US/title.txt` — app title (max 30 characters)
- `listing/en-US/short_description.txt` — short description (max 80 characters)
- `listing/en-US/full_description.txt` — full description (max 4000 characters)
- `privacy-policy.md` — privacy policy text; host it at a public HTTPS URL and
  enter that URL in Play Console. GitHub Pages or the repository raw URL can be
  used if acceptable to the reviewer.
- `console-declarations.md` — answers/notes for Data safety, foreground-service
  declaration, permissions, content rating and testing tracks.

## Store graphics checklist (not committed yet)

Play Console requires final assets, which should be produced from the Peeria
brand assets:

- [ ] 512×512 high-resolution app icon (PNG, 32-bit)
- [ ] 1024×500 feature graphic (PNG/JPEG, no transparency required)
- [ ] At least 2 phone screenshots (16:9 or 9:16, min 320px; capture Feed,
      Messages, People/Shared contacts and Settings on a real device)
- [ ] Optional 7-inch/10-inch tablet screenshots and promotional video

Existing launcher mipmaps are in `android/package/res/mipmap-*/`, but the
192×192 xxhdpi launcher icon is below Play's 512×512 high-res requirement.

GitHub Actions repository secrets used by `.github/workflows/release.yml`:
`ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`,
`ANDROID_KEY_PASSWORD`. Keep the `.jks` file outside the repository and back it
up securely; losing the key prevents in-place app upgrades.

## Release checklist

1. Bump the CMake `project(... VERSION ...)` / `VERSION` if this is a new
   release, and set a new `PEERIA_ANDROID_VERSION_CODE`.
2. Build a signed release AAB:

   ```sh
   PEERIA_ANDROID_VERSION_CODE=2 \
   PEERIA_ANDROID_KEYSTORE_PATH=/path/to/release.jks \
   PEERIA_ANDROID_KEYSTORE_PASSWORD=... \
   PEERIA_ANDROID_KEY_ALIAS=... \
   PEERIA_ANDROID_KEY_PASSWORD=... \
     ./scripts/build-android.sh --build-dir build-android-release --release --aab
   ```

3. Test the signed AAB/APK on a clean physical device: first-run onboarding,
   server pairing, identity persistence, background service notification/Stop
   and Android 15 timeout fallback where possible, file picker, camera capture
   (real camera), share intents, SAF folder import, feed/media playback,
   contacts/contact sharing, and update check.
4. Complete the Play Console declarations described in
   `console-declarations.md`, host the privacy policy URL, and upload the
   screenshots/icon/feature graphic.
5. Upload to Internal testing first, then promote after reviewing pre-launch
   report crashes/anomalies.

## Android 15/16 background policy notes

- `PeeriaBackgroundService` uses foreground-service type `dataSync` with a
  persistent notification and Stop action. On Android 15+ with targetSdk 35+,
  the system limits `dataSync` foreground services to six hours per 24 hours.
  The service overrides `Service.onTimeout(int, int)`: it stops the foreground
  service gracefully, posts a "Background sync paused" notification and asks
  the user to reopen Peeria; `onResume` restarts the service and resets the
  budget.
- Automatic start-on-boot is intentionally not implemented. Android 15
  restricts starting `dataSync` foreground services from `BOOT_COMPLETED`, and
  the app should not start background syncing without user action. Users who
  want background sync resume after a reboot simply open Peeria.
- The app targets SDK 35 today (Android 16/API 36 will require updating the
  Gradle/AGP toolchain again; see `android/README.md`).
