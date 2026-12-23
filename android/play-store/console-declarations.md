# Play Console declarations worksheet

Review these answers in Play Console before submission; Google occasionally
updates form wording.

## App content

- **App access:** no login or special access is required to open the app. All
  screens are reachable without an account; peer-to-peer features require
  other people/peers to connect to, but no developer-issued credentials.
- **Ads:** the app contains no ads.
- **In-app purchases:** none.
- **Government app / financial / health / news:** no.
- **Target audience:** not designed for children; select the appropriate
  non-child age group and complete the content rating questionnaire. Peeria
  includes user-generated content and peer-to-peer sharing, so the rating will
  depend on the questionnaire answers.
- **Content rating:** user-generated content, sharing and communication;
  complete the IARC questionnaire. No gambling, violence, or developer-hosted
  content.
- **Privacy policy URL:** host `privacy-policy.md` publicly over HTTPS and
  provide that URL.

## Data safety

The developer operates no backend and includes no analytics, crash-reporting,
advertising or tracking SDKs. App data is stored locally on the device and
exchanged directly with peers selected by the user:

- No data is collected by the developer.
- No data is shared with third parties by the developer.
- Data is encrypted in transit for own-device recovery/sync payloads and
  Android Keystore protects seed material; peer content transport/signing is
  implemented by the shared Peeria core.
- Users can delete local app data by clearing app storage or uninstalling the
  app; copies retained by peers are not controlled by the developer.

Verify these answers against the current Play Data safety definitions when
submitting, especially whether peer-to-peer transfers require any disclosure
in addition to "no developer collection".

## Permissions

| Permission | Why Peeria uses it |
|---|---|
| `INTERNET`, `ACCESS_NETWORK_STATE` | Connect to peers, DHT discovery, catalog sync, update check |
| `WAKE_LOCK` | Keep active sync/transfers running while backgrounded |
| `CHANGE_WIFI_MULTICAST_STATE` | Local LAN peer discovery |
| `FOREGROUND_SERVICE`, `FOREGROUND_SERVICE_DATA_SYNC` | Persistent background sync/seeding service |
| `POST_NOTIFICATIONS` | Show the required foreground-service notification and background sync-paused notice (Android 13+ runtime request) |

No `CAMERA`, `RECORD_AUDIO`, broad storage, location or address-book
permissions are requested. Camera capture uses `ACTION_IMAGE_CAPTURE` and
files use SAF/system pickers.

## Foreground service declaration

- **Type:** `dataSync` (`FOREGROUND_SERVICE_DATA_SYNC`).
- **User-visible benefit:** keeps the embedded peer-to-peer core connected so
  the user continues receiving messages, syncing catalog updates and seeding
  retained content while Peeria is not on screen. The persistent notification
  has tap-to-open and Stop actions.
- **Stop / timeout behavior:** the user can stop it from the notification or
  Android settings. On Android 15+ the `Service.onTimeout(int, int)` callback
  stops the service gracefully at the system limit and posts a notification
  asking the user to reopen Peeria; `onResume` restarts the service.
- **No boot receiver:** the service is not launched from `BOOT_COMPLETED` or
  other background broadcasts; it starts when the user opens Peeria.

## Platform/technical compliance

- Target SDK 36 (Android 16) and 16 KB page-size-compatible 64-bit native
  libraries (Qt 6.10.2, NDK 28.2, OpenSSL rebuilt with 16 KB alignment); minSdk
  28 (Android 9.0, covering Android 15/16/17). No new permissions are required
  for target 36; if targeting API 37 later, add the Android 17 local-network
  runtime permission for LAN discovery/SSDP.

## Testing tracks

- Start with **Internal testing** using a signed AAB from
  `scripts/build-android.sh --release --aab`.
- Include release notes from `CHANGELOG.md` for the current version.
- Check the Play pre-launch report and run the physical-device checklist in
  `android/play-store/README.md` before promoting to production.
