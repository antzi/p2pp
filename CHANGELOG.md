# Changelog

Peeria follows semantic versioning for the application and node packages:

- **Major** (`X.0.0`): incompatible protocol/storage/identity changes.
- **Minor** (`x.Y.0`): significant redesign or new user-facing functionality.
- **Patch** (`x.y.Z`): backwards-compatible fixes and small improvements.

Significant redesigns and new functionality must bump the version in
`VERSION` and the CMake `project(... VERSION ...)` declaration. The desktop app
and Node report their version and include a best-effort update check that
recommends upgrading when the latest published version is newer.

## 0.5.0 — 2026-12-26

- **Peer relations, message/comment policies, search and open hashtag channels:**
  - Added the shared peer-policy module (`common/peer_policy.*`): audience
    presets (Anyone, Nobody, Followers, Following, union Followers+Following,
    exclusive Friends), message default Following, comment default Anyone,
    signed `peeria-follow-v1`/`peeria-unfollow-v1` records with monotonic
    sequences, and comment relation-proof verification.
  - The catalog store now persists signed follow records and follow edges,
    enforces comment audience policies immediately on publish/import, filters
    revoked comments from local listing and FTS search, and keeps comments from
    disallowed authors out of verified feeds. Post extras sign the effective
    `comment_policy` alongside canonical hashtags and `discoverable`.
  - Directional feed sync now follows the relation model: incoming catalog
    Hello/HeadUpdate announcements are accepted only from followed peers/self
    (followed peers may relay public signed feeds they hold for contextual
    visibility), followers pull missing segments and followees announce their
    own heads to followers, so a non-followed peer cannot subscribe to or push
    its feed.
    Added `GET /api/relations` and reserved shared moderation/delegation/ban
    hooks (`ModerationHooks`).
  - Desktop/Android `AppController` and QML now manage message/comment
    policies, independent Allow conversation and Blocked peer lists, follow
    records (including migration/resend for existing contacts), message
    request Allow/Decline/Block flows, per-post comment audience selection in
    the composer, and relation labels; disallowed commenters get a repost
    fallback hint. Peer policies, follow records and private channel
    subscriptions sync through encrypted own-device state.
  - Peeria Node adds persisted peer policies, allow/block/decline state,
    signed follow record creation and receive handling, message request
    queue/accept/decline/block APIs, comment policy enforcement with proof
    fields, and own-device sync of policies and channel subscriptions.
  - Added a shared Unicode hashtag parser/canonicalizer (`common/hashtags.*`)
    with URL-fragment exclusion, case-folding for common scripts, deduplication,
    length/count limits and signed post metadata (`hashtags`, `discoverable`).
    Settings supplies the discoverable default (off) and per-post composer
    override; legacy/unmarked posts are not channel-discoverable.
  - Added SQLite FTS5 search indexes (schema migration + backfill) for signed
    feed entries, comments and collections plus a `hashtags` index with
    discoverability flag; new `CatalogStore` search/query APIs, ranking,
    snippets, Unicode tag filters and visibility/block/moderation filtering.
  - Added `AppController` structured search (`searchAll`) across posts,
    comments, tags, contacts, files and opt-in local message search, plus
    `postDetail()`/`PostDetailDialog` (full post, author/follow action,
    clickable tags/channel subscribe, media/embedded posts,
    reactions/assessments/comments and comment audience indicator). SearchPage
    has scope tabs, debouncing, snippets and tag/channel actions; QML/Android
    and Web UI hashtags are clickable.
  - Added private local open-hashtag channel subscriptions (`channels.json`),
    a dedicated mobile-accessible Channels page with subscribe/unsubscribe,
    include-in-main-feed toggle, mute, relay controls and cached/post-detail
    views. Desktop refreshes channels from followed/friend peers via catalog
    sync `WantChannel`/`ChannelPosts` and from configured relay Nodes over
    HTTP, verifies every signed entry client-side, dedupes/caches it separately,
    and merges enabled channels into the main Feed with blocked-author
    filtering.
  - Added bounded catalog sync `WantChannel`, `ChannelPosts`, `WantEntry` and
    `Entry` messages with cursor pagination and discoverable-only responses.
    Node adds relay ingestion (`POST /api/channels/ingest`), channel query and
    subscription APIs (`/api/channels`, `/api/channels/<tag>/posts`,
    `/api/channels/subscribe|unsubscribe|include-main|mute`), plus
    `GET /api/search`, `GET /api/peer-policy`, message request actions and
    Web UI policy settings, request controls, search and post detail.
  - Added `test_hashtags_search`, `test_peer_policies`,
    `test_directional_feed`, `test_peer_policies_api` (static, p2ppd API/relay
    and two-node directional feed relations) and `test_search_channels`
    static/API coverage; updated design documents `PEER_POLICIES.md` and
    `SEARCH_CHANNELS.md`.

## 0.4.2 — 2026-12-24

- Peer-relations UX and correctness:
  - Contact additions remain local and manual (no automatic reciprocal add or
    notification), but every incoming relationship is now discoverable. Feed
    posts show a "not in contacts" hint, open the author's profile card (full
    public key, signed-profile status, Contact/Not-in-contacts state), and
    offer Add person directly from the post. Non-contact messages now appear in
    Messages as "Not in contacts" message requests with unread state, preview,
    notification and an Add contact action in the thread header; adding the
    sender moves the conversation into contacts while preserving history.
  - Removing a contact keeps existing message history visible as a message
    request instead of hiding it, and synced/contact-name updates refresh the
    conversation list and current peer identity. The Node Web UI adds contact
    actions to feed posts and non-contact message threads too.
  - Endorsements: contact-level trust counts now count unique trusted endorser
    identities instead of raw tokens; Profile and People (and Node Web UI/API)
    list the endorser names; adding a contact now immediately refreshes the
    own-endorsement summary and emits `endorsementsChanged`, so endorsements
    received before the contact add become visible without waiting for another
    endorsement. Signing a new endorsement for the same subject replaces
    (withdraws) the previous active claim, and Withdraw clears legacy duplicate
    active claims for that contact so counts drop cleanly to zero. Withdrawal-
    only records now reload correctly and endorsement files are mode 0600.
  - Added `test_peer_relations` static coverage, extended model tests for
    message-request/endorsement roles and multi-peer endorsement replacement/
    deduplication coverage.

## 0.4.1 — 2026-12-24

- Android QR scanner fixes and UX: fixed the first-run permission flow that
  could leave Camera2 preview configuration failing after granting `CAMERA`
  (background looper/surface race and retry handling), corrected preview
  orientation, normalized camera focus/stream selection, and made decoding try
  all four right-angle rotations so QR codes are recognized regardless of
  scanner/device orientation. The scanner now uses a no-action-bar dark theme.
- Profile and information-density redesign: the Public key is shown in full in
  a wrapped selectable field (no longer scrolled to only the last digits);
  device key/certificate details and the profile entry ID moved to Expert mode;
  onboarding and settings hints collapse behind circled `?` InfoTip buttons
  instead of occupying space; detailed diagnostics/network/retention policy
  controls are Expert-only. Added a persisted **Icon-only action buttons**
  setting (default on for mobile, off for desktop), with critical dialog and
  composer actions retaining labels.
- Feed fixes: post-quality actions now use compact icon buttons consistent with
  reaction/share/comments; fixed nested Repeater `model.postId` handling and
  added optimistic assessment updates plus queued refresh so Trust/Doubt/Spam
  state persists across tab switches; retention information is now opened as a
  full wrapped panel from a retention icon instead of being truncated on one
  line. The always-open "Share a post" block is hidden by default: a floating
  `+` button opens the composer, Share on a post opens it as a repost composer,
  and it closes again after publishing.
- Navigation and mobile layout: mobile tabs can now be switched by swiping
  left/right using a SwipeView (vertical scrolling remains unaffected); empty
  state descriptions are behind `?` InfoTips; remaining cramped pages/dialogs
  use narrower spacing and compact controls.
- Contact names: adding a contact with an empty Name now discovers and applies
  the contact's verified signed profile display name once fetched, instead of
  showing only the public-key prefix; explicit local names are preserved.
- Identity anchor management: added **Settings → Identity anchor → Manage
  identity anchor** with explicit device-held→server migration guidance and
  actions. On desktop, export an encrypted migration bundle via the bundled
  recovery helper, restore it on a stopped Peeria Node server, then use Move
  identity to server; the app verifies the server holds the same identity,
  pairs as a delegated device, backs up local root files as `.pre-migration.bak`,
  writes delegated credentials/controller config, switches the anchor and
  prompts to restart. Mobile can complete the move after the server has the
  identity and can scan/paste pairing links.
- Notifications policy: adding a contact or publishing an endorsement does not
  send an automatic push notification to the subject; contacts/endorsements
  remain pull/sync-based and users can message manually. This avoids turning
  popularity into notification spam and avoids unsolicited contact-add spam.
- Added/updated static and runtime coverage for QR payload/API, scanner smoke,
  feed assessment persistence, compact UI wiring, and release version 0.4.1.
- QR contact/pairing formats, Android permissions and 0.4.0 changelog remain
  documented from the 0.4.0 release.

## 0.4.0 — 2026-12-24

- Added contact QR sharing on every UI version: the desktop, Android and Node
  Web UI Profile/Identity views render a QR for the versioned public contact
  payload `peeria://contact/v1/<identity-id>` (generated offline with the
  vendored MIT-licensed Nayuki C++ and Kazuhiko Arase JS QR encoders). Desktop
  and Android also generate a high-resolution 1080×1350 contact-card PNG with
  display name, readable identity ID, QR code and Peeria branding; desktop saves
  it through a file dialog, Android shares it through the system share sheet
  (`FileProvider`), and the Web UI downloads it or uses Web Share.
- Added Android QR scanning for both contact and device-pairing codes using a
  self-contained Camera2 `QrScanActivity` and pure-Java ZXing core decoder
  (no Play Services or native ML/Camera libraries; 16 KB packaging checks stay
  unchanged). Contact scans open the existing Add Person confirmation prefilled
  with the ID; duplicates, own ID and wrong QR type are rejected with messages.
- Device-linking QR codes are now separate, short-lived secrets distinct from
  public profile QR codes. `POST /api/devices/pair/start` now issues a 128-bit
  pairing secret embedded in the `peeria-pair:` URI; the Node Web UI displays a
  pairing QR containing the pairing code, identity, secret and current server
  URL (warning if the Web UI was opened via localhost). New devices can submit
  and poll their own pairing request using only the QR code/secret — no admin
  API token — while approval remains explicit on the primary device. Approved
  status advertises the primary P2P listen port so QR-paired mobile/desktop
  clients can link without the long-lived API token. Existing token-authenticated
  script and onboarding flows remain compatible.
- Added Android `VIEW` intent filters for `peeria://contact/...` and
  `peeria-pair:...` links opened from third-party QR readers, with strict shared
  payload validation, cold/warm-start queuing, and no automatic contact add.
  Android declares the `CAMERA` permission only for the in-app QR scanner
  (frames are processed locally, never stored or uploaded) and shares generated
  contact-card images via the existing app FileProvider.
- Added `test_qr_payload`, `test_qr_pairing_contacts` and static QR/UI/docs
  wiring checks; updated Play Store permission/privacy notes and Android/Web UI
  documentation.

## 0.3.1 — 2026-12-23

- Linux packaging portability: build and statically link the bundled
  miniupnpc 2.2.8 sources by default, removing the distro-specific
  `libminiupnpc.so.17`/`.so.21` runtime dependency from desktop and Node
  packages (system linkage remains available via
  `-DP2PP_USE_SYSTEM_MINIUPNPC=ON` for Flatpak). Rework `.deb` dependency
  extraction to inspect direct ELF `NEEDED` entries, resolve merged-/usr
  paths, add t64/non-t64 package alternatives and fail on unresolved/missing
  library mappings; packages built on Ubuntu 24.04 (Qt 6.4 baseline) now
  install and run on Ubuntu 24.04 and 26.04 via `apt`. Added explicit
  `qt6-qpa-plugins` and QtQml module dependencies to desktop packages.

- Android UI hardening: applied Android 15+ edge-to-edge system-bar and IME
  insets to the Qt content container, forced the dark DeviceDefault window
  theme and cleared light system-bar appearance so status/navigation bars
  match the app and never overlap page headers or the bottom tabs. Keyboard
  IME insets now keep the Messages input and Feed controls above the keyboard.
- Narrow-screen/mobile layout fixes: Feed composer actions stack on phones and
  the Feed column clips/hides centered onboarding/empty cards when the keyboard
  shrinks the viewport; Profile identity/key rows and People/Messages headers
  wrap/elide long names and keys; Settings, onboarding and dialogs use
  responsive margins, stacked diagnostics/fields and screen-capped widths;
  link-preview, attachment and dialog action buttons wrap instead of
  overflowing to the right.
- Linux packaging verified for Debian 12/13 and Ubuntu 24.04/26.04: release
  `.deb`/`.tar.gz` artifacts are built in a Debian 12 (glibc 2.36 / Qt 6.4)
  container with static bundled miniupnpc and t64/non-t64 dependency
  alternatives; added direct-ELF dependency extraction and explicit Qt
  QPA/QtQml runtime dependencies. Release workflow now builds Debian-compatible
  packages separately from the Ubuntu-built AppImage/Flatpak.
- Android Play compliance: upgraded to Qt 6.10.2 for Android, NDK 28.2 (r28c),
  Gradle 8.11.1/AGP 8.10.1, compileSdk/targetSdk 36 and minSdk 28 (Android 9+,
  Android 15/16/17 supported). All native libraries (including bundled OpenSSL)
  now have 16 KB page-size-aligned ELF LOAD segments and are stored uncompressed;
  added `scripts/check-android-16k.sh` (ELF + `zipalign -c -P 16` verification),
  updated Play Store metadata/checklists, and adapted the Activity dark-theme
  override to Qt 6.10's `QtActivityBase` theme API.

## 0.3.0 — 2026-12-21

- Moved comments, replies, content reactions and post-quality assessments to a
  strict post-swarm signed activity stream (`post_activity` protocol, separate
  catalog-store table, `/api/catalog/activity`, updated comments/reactions
  APIs, desktop/Web UI and contact highlighting); activity never enters author
  catalog feeds and is only exchanged with peers holding the post.
- Added share reference hints (`referenced_author`) with automatic original
  post/feed resolution from the sharer, preserving original signatures and
  avoiding content duplication.
- Added initial retention hooks: commenting, sharing and positive content
  reactions fetch and retain original post media and make verified blocks
  seedable to other post-swarm peers; documented the accepted versioned
  distribution and retention model in `RETENTION.md`.
- Added the retention evaluation engine (`common/retention.{h,cpp}`) with
  editable default tiers, provenance/engagement/content-reaction vs
  post-assessment/availability-floor decisions and per-post/per-author
  overrides, plus Node policy/override APIs persisted to mode-0600
  `retention_policy.json` and respected by auto-fetch hooks.
- Added explainable retention plan and maintenance: `GET /api/retention/plan`,
  `POST /api/retention/run`, periodic expiry/`stop_seeding` block eviction
  (metadata retained), priority/expiry-aware quota pruning that preserves
  protected items and manual pins, throttled quota-aware auto-fetch for
  retained posts, and explicit plan warnings when protected content cannot fit
  any owned-device quota (shown in Node Web UI).
- Started Phase 9 Android with a Qt 6 Quick/QML target reusing the shared C++
  app/QML layers: embedded core daemon with app-private storage, compact mobile
  bottom-tab shell, native QtNetwork+libsodium server pairing (no Python helper),
  Android package/manifest/icon and `scripts/build-android.sh`. Core gained
  Android-compatible SHA-1, legacy MSE responder and UPnP stubs without
  OpenSSL/miniupnpc; bootstrap persistence now follows the configured DB path.
  `scripts/build-android-openssl.sh` builds OpenSSL 3.0.22 Android
  `libssl_3.so`/`libcrypto_3.so` libraries bundled via `QT_ANDROID_EXTRA_LIBS`,
  enabling HTTPS server pairing and update checks. Added a `dataSync`
  foreground service with a persistent notification (tap-to-open/Stop action)
  and Android 13+ notification-permission request so the embedded core keeps
  syncing and seeding while backgrounded. Added a custom `PeeriaActivity` with
  native SAF `ACTION_OPEN_DOCUMENT` media/file picking for Feed/Messages/Share
  (copied into app-private `files/incoming/` on a background thread) and
  `ACTION_SEND`/`ACTION_SEND_MULTIPLE` share-intent import into the Feed
  composer. Added core seed load/save callbacks and Android Keystore
  AES-256-GCM encryption of `identity.seed`/`root.seed`/`device.seed`
  (`*.seed.enc`), migrating and removing legacy raw seed files on first load.
  Added `android.app.background_running` and activity-resume service restart,
  plus signed release APK/AAB builds via `PEERIA_ANDROID_KEYSTORE_*` and
  `scripts/build-android.sh --release --aab`. Added a mobile "Add media" source
  dialog with camera capture (`MediaStore.ACTION_IMAGE_CAPTURE` + FileProvider
  URI grants), trimmed Qt's default CAMERA/RECORD_AUDIO/storage permissions
  from the Android manifest, and moved SAF/camera/notification launches onto
  the Android UI thread. Added mobile touch-height buttons, a Settings
  "Background sync" card linking to Android notification and app/battery
  settings, and `scripts/test-android-emulator.sh` for automated debug-APK
  emulator smoke checks (launch, foreground service, onboarding, encrypted
  seeds, daemon startup). Feed and Messages now support multiple local
  attachments (published as one multi-file catalog collection) and
  `ACTION_SEND_MULTIPLE` share bundles import all streams. Android Settings can
  import a selected SAF folder tree snapshot for auto-share scanning; the
  persisted tree URI is refreshed atomically on resume and periodically while
  the activity is foregrounded. Added an Android CI workflow that builds the
  x86_64 debug APK and runs the emulator smoke test. Android Messages now uses
  a single-pane conversation/thread layout with back navigation on narrow
  screens, and retention override editors stack vertically on mobile. The
  emulator smoke check now filters fatal logs to the Peeria PID.
- Added contact/profile sharing ([CONTACT_SHARING.md](CONTACT_SHARING.md)):
  signed `contact_share` catalog feed entries reference a contact's stable
  identity and signed `profile` entry, resolve the subject's feed/profile from
  the sharer when needed (even when the subject is offline), expose verified
  shares with provenance/trust labels and notes in Node Web UI and shared
  desktop/Android People pages, and support explicit re-sharing without
  endorsement semantics; recipients add shared contacts manually through the
  normal discovery/fork-check flow. Added `/api/contacts/share` and
  `/api/contacts/shares` (also in `/api/state` and `/api/contacts`). Added
  selective private sharing via directly addressed signed `contact_share`
  envelopes with verified embedded profile snapshots and automatic subject-feed
  fetch, recipient pickers in Web UI and shared QML, and persisted
  dismissal/hiding (`POST /api/contacts/shares/dismiss`, desktop Hide) without
  network withdrawal. Contact cards can optionally carry the subject's
  root-signed device-directory snapshot (verified with rollback/fork checks and
  shown as device counts in Node/desktop/mobile People views). GitHub Release
  automation now builds and attaches Linux desktop `.deb`/`.tar.gz`/AppImage/Flatpak,
  Peeria Node `.deb`/`.tar.gz`, signed Android arm64 `.apk`/`.aab` (stable
  release keystore configured through repository secrets) and `SHA256SUMS`.
  Android release readiness: bumped targetSdk to 35 (Android 15) with Gradle 8.7/AGP 8.6.1,
  added Android 15 `Service.onTimeout` foreground-service handling with a
  "Background sync paused" notification and resume-on-open behavior,
  configurable `PEERIA_ANDROID_VERSION_CODE`, and added Play Store listing
  text, privacy policy and Play Console/FGS/data-safety declaration notes
  under `android/play-store/`.
- Added `test_post_activity_swarm`, `test_share_reference`,
  `test_retention_policy`, `test_retention_api` and updated comment sync tests.
- Made GitHub repository `VERSION` the explicit canonical source of truth for
  desktop/Node update checks (`source_url` returned/recorded), with env URL
  overrides limited to tests/private mirrors.
- Added desktop retention policy persistence/auto-fetch opt-out handling in the
  shared catalog client and a Settings retention editor with override controls.
- Replaced bootstrap media auto-pinning with policy-managed retention: media is
  fetched for comments/shares/positive reactions but kept/evicted by the
  retention policy, availability floor, quotas and explicit overrides.
- Refined availability observation with configurable freshness, deterministic
  jitter, hysteresis grace periods, complete-vs-partial provider counts and
  protected re-fetch in the retention plan/maintenance loop.
- Added encrypted own-device sync of retention policy and per-post/per-author
  overrides with monotonic timestamps across primary Node, delegated devices and
  desktop `OwnDeviceSyncCodec` (`test_retention_sync`).
- Added separate post-quality assessment controls (`trust`/`doubt`/`spam`) in
  the desktop Feed and Node Web UI, distinct from content reactions and feeding
  local retention decisions, plus graph-weighted peer-review summaries
  (`/api/catalog/peer-review`, desktop weighted breakdown) and opt-in
  trusted-contact influence on retention.
- Added per-post and expandable per-collection retention explainability in the
  desktop Feed (keep/evict, auto-fetch, protection, availability hold,
  stop-seeding, priority, expiry, completeness/pin state and decision reasons),
  a Node Web UI retention-plan viewer, and explicit clear-override controls in
  desktop/Web Settings. Saved post/author overrides are listed in desktop and
  Web Settings with edit and per-row clear actions.
- Added retention node roles (`archive`/`opportunistic`/`limited`) and
  encrypted own-device retention inventory sync/reporting
  (`/api/retention/inventory`, `/api/retention/node`, Web UI role/inventory
  controls), with archive-preferred placement so non-archive nodes skip
  duplicate fetches when an archive owner holds a complete copy; archive
  owners cap duplicate copies at the protected replica floor with
  quota-aware deterministic rendezvous assignment (`test_retention_placement`).

## 0.2.0 — 2026-12-21

- Added signed catalog post comments and threaded replies (`comment` feed
  entries, `/api/catalog/comments`, desktop Feed comment/reply UI, Node Web UI
  comment threads, catalog sync across delegated devices).
- Added desktop and Node version reporting plus update checks that recommend
  upgrading when a newer version is available.
- Added identity-anchored recovery, offsite encrypted backup vaults, encrypted
  operational-state snapshots, desktop own-device encrypted sync, standalone ↔
  dedicated-server identity migration, automatic compromise rotation, and
  first-run identity-anchor onboarding.
- Added queued AI-assistance design (`AI.md`).

## 0.1.0 — initial public baseline

- Core P2P identity/catalog/messaging foundation and Linux desktop/headless
  Peeria Node packages.
