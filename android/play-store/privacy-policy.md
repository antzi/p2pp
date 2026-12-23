# Peeria privacy policy (Android)

Effective date: 2026-12-24

Peeria for Android (`org.peeria.app`) is an open-source, peer-to-peer social,
media-sharing and messaging application. The Peeria project does not operate a
central account service, analytics service, advertising network or content
server for the app.

## Data collection by the developer

The Peeria project does not collect, sell or share personal data from the app.
The app contains no analytics, crash-reporting, advertising or tracking SDKs,
and no telemetry is sent to the project.

## Data stored on your device

Peeria stores the following locally in app-private storage:

- identity, root and delegated-device seed material, protected by AES-256-GCM
  using a non-exportable Android Keystore key (`*.seed.enc`);
- contacts you add, local labels, auto-download preferences, endorsements,
  contact shares you receive or dismiss, and cached signed profile/device
  directory information;
- messages, read state, your profile, catalog feed entries, collections and
  cached media;
- app preferences and logs needed for local operation.

Android's own backup settings may include app data according to your device
settings. You can clear app data or uninstall Peeria to remove app-private
data from the device. Copies of content you shared with peers may remain on
their devices.

## Peer-to-peer sharing

Peeria connects directly to other peers and devices you choose to add or link,
and to the distributed hash table used for peer discovery. Information you
publish or send (for example signed posts, messages, profile data, shared
contact cards and media collections) is transmitted to those peers. A shared
contact card can include the subject's signed profile, optional note and
provenance, and optional root-signed device-directory snapshot (device
certificates/revocations/root chain, not connectivity endpoints). Those peers
and any companion/backup nodes you configure can store and re-share content
according to their own settings.

## Permissions

- **Internet / network state / Wi-Fi multicast:** connect to peers, discover
  local peers and sync catalog content.
- **Foreground service (`dataSync`) and notifications:** keep syncing and
  seeding while Peeria is backgrounded, with a persistent notification and a
  Stop action. Android may pause background sync after its time limit and show
  a notification to reopen the app.
- **Wake lock:** keep an active transfer/sync running while the screen is off.
- **Files and camera:** file access uses Android's system document picker
  (Storage Access Framework), and photos are captured via the system camera
  intent. Peeria requests the `CAMERA` permission only when you open the
  optional in-app QR scanner (to add a contact from their QR code or link this
  device with a pairing QR). Camera frames are processed locally on your device
  to decode the QR code; they are not stored or transmitted. Peeria does not
  request broad storage or audio permissions. Selected files are copied into
  app-private storage for sharing. Contact-card images are generated on your
  device and leave the app only when you choose to share or save them through
  your device's share sheet.

## Children

Peeria is a peer-to-peer social and media app with user-generated content and
is not directed to children. Do not use it if you are below the minimum age
required by your local law.

## Changes and contact

This policy may be updated as the app evolves; the effective date above will
change. Questions or reports can be filed at
https://github.com/antzi/p2pp/issues.
