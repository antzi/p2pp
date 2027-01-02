# Changelog

Peeria follows semantic versioning for the application and node packages:

- **Major** (`X.0.0`): incompatible protocol/storage/identity changes.
- **Minor** (`x.Y.0`): significant redesign or new user-facing functionality.
- **Patch** (`x.y.Z`): backwards-compatible fixes and small improvements.

Significant redesigns and new functionality must bump the version in
`VERSION` and the CMake `project(... VERSION ...)` declaration. The desktop app
and Node report their version and include a best-effort update check that
recommends upgrading when the latest published version is newer.

## 0.20.0 — 2027-01-02

- **Comment attachment retention, cross-device availability and safe cleanup:**
  - Added detailed collection reference roles (`CatalogStore::getCollectionReferences`,
    `CatalogStore::collectionPresentBytes`) distinguishing live signed comment
    references from feed/pending entry, pin and public-export references while
    ignoring retracted comments.
  - Extended the retention policy with editable
    `comment_attachment_retention_seconds` (default 30 days) and
    `comment_attachment_priority` (default 8) fields, exposed in Node Web and
    desktop/Android structured policy editors. Commenter-owned attachment
    collections remain protected while referenced; cached remote copies are
    explicit-load-only (never auto-fetched, replica floor cleared), evict under
    quota before ordinary content and expire after the cache window, with
    `comment_attachment:owned`/`:cached` plan reasons.
  - Extended owned-device retention inventories with
    `comment_only_collections` and `comment_only_collection_ids` (synced,
    persisted and aggregated) so linked devices report comment-only attachment
    availability.
  - Added dry-run-by-default unreferenced collection cleanup with a minimum-age
    policy, preserving referenced/pinned/exported copies and removing orphaned
    `<data>/sanitized_media/` comment sources: Node
    `POST /api/catalog/collections/cleanup`, shared
    `CatalogClient::cleanupLocalCollections`, and a Node Web UI Collections
    preview/confirm action.
  - Added `common/collection_cleanup.{h,cpp}` and extended
    `test_retention_policy`, `test_catalog_client`, `test_comments_workflow`,
    `test_retention_api` and `test_retention_sync`; updated
    `COMMENT_ATTACHMENTS.md`, `RETENTION.md`, `README.md`, `server/README.md`
    and `PLAN.md`.

## 0.19.0 — 2027-01-02

- **Comment attachment explicit metadata context for assistant drafts:**
  - Added shared `commentAttachmentContext` (`common/post_activity.*`) that
    formats bounded attachment names, kind/MIME/size and user-provided alt
    captions with control/newline sanitization and never includes file bytes.
  - Node `POST /api/ai/chat` accepts `include_comment_attachments:true`
    (default false) for `comment_chat`, discussion tasks and explicit
    `chat`+`include_comments`, including media-only comments when enabled;
    file bytes are never read or transmitted.
  - Added default-off explicit opt-in toggles in Node Web AI thread/AI-chat
    context and desktop/Android `AiThreadDialog` and `AiDraftDialog`
    (Regenerate), wired through `AppController::loadAiPostContext`.
  - Extended `test_comment_attachments`, `test_ai_api`, `test_ai_desktop.py`
    and `test_ai_desktop_ui`; updated `AI.md`, `COMMENT_ATTACHMENTS.md`,
    `README.md`, `server/README.md` and `PLAN.md`.

## 0.18.0 — 2027-01-02

- **Node sensitive operational-file at-rest encryption:**
  - Added `server/src/node_file_at_rest.{h,cpp}` (`PEF1` magic, random nonce,
    XSalsa20-Poly1305, BLAKE2b key derivation from the external
    `seed_key_file` with a distinct domain-separation context, atomic
    mode-0600 writes, legacy plaintext migration and fail-closed
    missing/wrong-key reads).
  - When `seed_key_file` is configured, `p2ppd` now also protects
    `messages.log` (and rotated `messages.log.1`), `ai_config.json` (provider
    API key), `ai_sync_state.json`, `backup_replica_targets.json` (vault
    tokens), `worker_controller.json` (worker API tokens/state) and
    `workers.json`. Legacy plaintext files migrate in place on first read and
    encrypted files fail closed without the key. Encrypted state snapshot
    export/import decrypts and re-protects worker/controller state for the
    target node.
  - Added `test_node_file_at_rest` and `test_node_file_at_rest_api`, included
    the unit test in `scripts/run-sanitizer-tests.sh`, and documented the exact
    protected vs still-plaintext scope (`state.db`, `catalog.db`, `peeria.log`,
    `worker_audit.jsonl`, peer-policy/channel/retention/contact-directory
    metadata, mailbox metadata, cached content and media collections) in
    `server/README.md`, `IDENTITY.md`, `README.md` and `PLAN.md`.

## 0.17.0 — 2027-01-02

- **Locale-safe JSON and sanitizer/fuzz/locale CI hardening:**
  - Fixed `json::parse` to parse numbers with a classic-locale stream instead
    of locale-sensitive `std::strtod`, and imbued the AI config storage,
    status and server sync JSON streams with `std::locale::classic()` so
    comma-decimal system locales cannot produce invalid JSON or thousands
    separators.
  - Added `scripts/run-sanitizer-tests.sh` and a `sanitize-linux` CI job that
    build headless core/server unit and fuzz targets with AddressSanitizer and
    UndefinedBehaviorSanitizer, run leak-detecting unit/sanitizer checks and
    execute deterministic `test_catalog_fuzz`. The fuzz harness now also
    covers post-activity/comment metadata parsers and mutated/random
    JPEG/PNG/WebP sanitizer inputs.
  - Added `test_locale_json` (custom comma-decimal C++ global locale and
    comma `LC_NUMERIC` parse/serialize plus AI config/status/chat JSON
    checks), CI locale generation (`de_DE.UTF-8`, `bg_BG.UTF-8`) and a
    locale-sensitive test batch with `PEERIA_REQUIRE_COMMA_LOCALE=1`.
  - Added `test_ci_hardening` static CI/script coverage checks and documented
    the local sanitizer workflow in `README.md` and `scripts/README.md`.

## 0.16.0 — 2027-01-02

- **Comment attachment retraction cleanup:**
  - Retracting a comment (`CatalogClient::publishCommentRetract`,
    `Node::retractCatalogComment`) now purges locally unreferenced
    commenter-owned attachment collections and deletes internal sanitized source
    files under `<data>/sanitized_media/`. Collections still referenced by
    another comment, message, pin or public export are preserved, and
    `POST /api/catalog/comments/retract` accepts `delete_attachments:false` to
    keep them explicitly. Peers that already downloaded copies are unaffected.
  - Extended `test_comments_workflow`, `test_catalog_client` and
    `test_media_sanitize` (truncated/random-input robustness checks); updated
    `COMMENT_ATTACHMENTS.md`.
- **Optional Node seed-at-rest encryption (first server at-rest slice):**
  - `p2ppd` accepts `seed_key_file` (config), `--seed-key-file` and
    `PEERIA_SEED_KEY_FILE`. When set, `identity.seed`, `root.seed` and
    `device.seed` are stored as mode-0600 `*.seed.enc` blobs using libsodium
    XSalsa20-Poly1305 with a 32-byte key derived via domain-separated BLAKE2b
    from a key file containing at least 16 bytes, which must live outside the
    data directory; commented systemd `LoadCredential` examples were added to
    the unit/config templates.
  - Legacy plaintext seeds are migrated and removed on first load; missing,
    wrong, corrupted or unreadable keys fail closed instead of generating a
    new identity; recovery export, own-device recovery shares, root rotation
    and emergency rotation use encrypted seeds transparently; the configured
    key file is blocked from local collection/message attachment imports;
    `/api/state` and startup output report `seed_at_rest`.
  - Added `test_seed_at_rest` and `test_seed_at_rest_api`, extended
    `test_recovery_workflow` to run its owner node with an encrypted seed, and
    documented the slice plus its remaining plaintext scope (`state.db`,
    `catalog.db`, logs, messages, catalogs, cached content and other
    operational files) in `server/README.md`, `IDENTITY.md`, `scripts/README.md`,
    `PLAN.md` and `README.md`.

## 0.15.0 — 2027-01-02

- **Comment attachments Phase 3 — retraction, alt text and metadata stripping:**
  - **Author-signed comment retraction/tombstones:** new `comment_retract`
    post-activity kind (`POST /api/catalog/comments/retract`, core
    `CatalogClient::publishCommentRetract`, `Node::retractCatalogComment`).
    Only the original comment author can retract; local storage deletes the
    comment row and FTS index while retaining a tombstone keyed by target id
    so late replays are ignored. Tombstones replicate through post-activity
    sync, remove comments/attachment references from comments/activity APIs and
    AI/social views, and sync to delegated devices and post-swarm peers.
    Desktop/Android comment rows and Node Web UI show Delete controls for own
    comments with the warning that peers holding copies may retain them.
  - **Attachment alt text/captions:** bounded `media_alt` strings aligned to
    attachment indexes are stored in signed comment `extra` metadata, accepted
    by the Node API, editable in Node Web UI and desktop/Android comment
    composers, and rendered as captions/accessible image alt text in viewers.
  - **Default image metadata stripping:** shared `common/media_sanitize.*`
    removes JPEG EXIF/XMP/IPTC/comments, PNG text/EXIF/time chunks and WebP
    EXIF/XMP chunks (updating WebP RIFF size and VP8X flags) without decoding
    image pixels. Node comment `media_paths` strips by default with
    `strip_metadata:false` opt-out; desktop/Android local comment uploads strip
    and persist sanitized sources under `<data>/sanitized_media/` so serving
    and public export keep working.
  - Added `test_media_sanitize`; expanded `test_comment_attachments`,
    `test_comments_workflow`, `test_post_activity_swarm`,
    `test_feed_compact_gallery` and `COMMENT_ATTACHMENTS.md` for retraction,
    alt text, metadata stripping and UI wiring.
- **Node Web UI public export, fallback and network diagnostics:**
  - Collections card adds public export format selection (`v1`, `hybrid`,
    `v2`), displays format and v1/v2 infohashes, generates BEP-53 selected-file
    magnets, and adds explicit WebSeed/torrent fallback fetch with fixed/
    private-address guards and signed-manifest verification.
  - Added `GET /api/network/diagnostics` exposing uTP enabled/shared-DHT/
    active-link/connect/accept/fallback counters, BEP-55 holepunch rendezvous/
    connect/error counters, DHT counts/read-only mode, peers, cache usage,
    public export URL and private-relay policy state; the Web UI overview
    renders these in the Network & storage card. Extended `test_utp_api` with
    diagnostics assertions.
  - Documentation updated (`COMMENT_ATTACHMENTS.md`, `PLAN.md`, `README.md`,
    `server/README.md`). Guardrails unchanged: commenter-owned attachment
    storage, explicit-load model, public-only legacy BitTorrent/WebSeed and
    signed-manifest authority.

## 0.14.0 — 2027-01-02

- **Completed optional BitTorrent BEP stages — opt-in uTP/holepunch, v2/hybrid
  public export, selected-file magnets, verified public fallback and peer
  priority:**
  - **BEP-29 uTP (opt-in):** vendored MIT `libutp` (`third_party/libutp/`) with
    a thin C wrapper. Configured with `--utp`/`--no-utp`, `utp=true|false` or
    `PEERIA_UTP` (default off). uTP uses the TCP listening port over UDP,
    shares the DHT UDP sockets when `listen_port == dht_port` (demultiplexed)
    or opens dedicated IPv4/IPv6 sockets, bridges to the existing peer state
    machine via non-blocking socketpairs with bounded queues, 100 ms LEDBAT
    target, 512 KiB buffers, UDP/peer/per-IP/link limits, and falls back to
    TCP when a remote uTP connection fails or times out. `ut_holepunch` is
    advertised only while uTP is active.
  - **BEP-55 holepunch:** binary `ut_holepunch` rendezvous/connect/error
    extension handling with relay endpoint lookup, `NotConnected`/
    `NoSupport`/`NoSelf` error replies, peer-support checks, rate limiting and
    `POST /api/peers/holepunch` (core `p2pp_daemon_holepunch_via()`)
    initiation for connected holepunch-capable relays.
  - **BEP-52 v2/hybrid public collection export:** `POST
    /api/catalog/collections/<id>/public-export` accepts
    `format: "v1"|"v2"|"hybrid"` (default `v1`). v2/hybrid align files with
    BEP-47 padding on hybrid, emit BEP-52 file trees and piece layers, and
    carry both `btih` and `btmh:1220` multihashes for hybrid torrents; the export
    database/metadata stores format and both infohashes with additive schema
    migration.
  - **BEP-53 selected-file magnets:** `POST
    /api/catalog/collections/<id>/public-export/magnet` appends `so=` index and
    range selections for v1/hybrid exports (accounting for hybrid padding
    file indices); v2-only exports reject selected-file magnets.
  - **Public-only fallback fetch:** `POST
    /api/catalog/collections/<id>/public-fetch` explicitly fetches missing
    blocks for selected/all files from an explicit WebSeed, a legacy torrent's
    `url-list`, or a local public export. Requires a signed discoverable author
    post referencing the collection, verifies every received block against the
    signed SHA-256 Merkle manifest before storage, and blocks private/loopback
    destinations unless `allow_private_relays` is enabled (with DNS pinning
    and redirect re-validation). Tampered data is rejected and never stored.
  - **BEP-40 canonical peer priority:** CRC32C/IPv4-IPv6 masking implementation
    matching BEP-40/libtorrent vectors; DHT `values` peer candidates within a
    torrent are sorted by runtime route-local IP + listening port priority
    (lower first) before connection attempts.
  - Fixed JSON number formatting in AI config/request and shared JSON
    serialization to use a locale-independent decimal point (e.g. for
    Bulgarian/system locales) and added `test_bep40`,
    `test_public_fallback_api` and `test_utp_api`; extended
    `test_collection_torrent`, `test_public_export_api`, `test_bep_interop`
    and documentation (`BEP_INTEROP.md`, `LEGACY_BITTORRENT.md`, `PLAN.md`,
    `server/README.md`, `THIRD_PARTY_NOTICES.md`). Guardrails unchanged:
    public-only legacy BitTorrent/WebSeed, signed manifest authoritative, no
    public DHT/PEX/WebSeed announcement for private/contact-scoped content.

## 0.13.0 — 2027-01-01

- **BitTorrent BEP Stage 2 connectivity — dual-stack IPv4/IPv6 DHT and peer
  transport (BEP-32/BEP-45) plus IPv6/multi-address BEP-46 records:**
  - Daemon opens IPv6 UDP/TCP sockets (`IPV6_V6ONLY`) alongside IPv4 on the
    same configured ports, initializes the DHT with both routing tables, and
    degrades cleanly to IPv4-only when IPv6 is unavailable.
  - DHT searches/announces and mutable get/put announcements iterate both
    enabled address families; IPv6 `get_peers`/`values6` (18-byte compact
    peers) and `nodes6` are handled; bootstrapping resolves A and AAAA records
    and accepts cached IPv6 nodes.
  - Peer transport accepts IPv6 literals/hostnames and `/api/peers/connect`
    bracketed IPv6 endpoints (`[::1]:port`); accepted/outbound peers and the
    per-device endpoint cache store both families; contact/device/outbox and
    catalog content provider hints parse/format bracketed IPv6 endpoints.
  - BEP-46 identity records advertise multiple endpoints, including configured
    bracketed IPv6 entries and one global-unicast IPv6 address when available
    (link-local/ULA/Teredo/loopback omitted). IPv4/IPv6 sockets share one node
    ID per BEP-32 with multi-address peer reachability via the advertised list.
  - PEX compact6 encode/decode remains tested (legacy `ut_pex` still not
    advertised). BEP-29 uTP evaluated and deferred (TCP+MSE/PE retained); BEP-55
    holepunch remains gated on uTP.
  - Added `test_bep_ipv6` (dual-stack DHT protocol, values6, IPv6 mutable
    get/put, endpoint helpers, compact6 PEX) and `test_bep_connectivity_api`
    (Node IPv6 startup, bracketed BEP-46 multi-address record, IPv6 peer
    connection and catalog/content exchange over IPv6 loopback); extended
    `test_bep_interop` and updated the multi-peer stale-provider scenario for
    eviction-notice behavior. Includes all 0.12.0 hardening changes.

## 0.12.0 — 2027-01-01

- **BitTorrent protocol hardening / BEP quick wins (Stage 1) and cleanup:**
  - BEP-44 completion: mutable `put` computes the storage target from
    `SHA1(k || salt)`, emits canonical sorted bencode keys, enforces CAS with
    `301` mismatch errors, rejects stale/conflicting sequence numbers with
    `302`, reports oversized values/salts and invalid signatures as
    `205`/`207`/`206` and missing fields as `203`, handles error replies and
    conditional-seq `get` responses, and refreshes identical equal-seq values.
  - Content-protocol `drop_blocks` eviction notices (BEP-54 concept) with
    range subtraction from provider hints, immediate pending-request failover,
    and announcements on cache pruning, retention eviction, live-replay purge,
    mirror unpin and embedded client collection purge.
  - BEP-43 read-only DHT mode: outgoing queries carry `ro=1`, read-only nodes
    ignore inbound queries, and peers do not add `ro=1` query senders to
    routing tables. Configured via `--dht-read-only`/`dht_read_only`/
    `PEERIA_DHT_READ_ONLY` and desktop/Android Settings → Network (persisted).
  - Cleanup: stopped advertising unimplemented legacy `ut_pex` while preserving
    stable extension IDs (codec kept in `core/src/pex.c`) and reconciled
    `PLAN.md` PEX/BEP-42 status notes. Added `test_bep44_codes`, `test_bep43`,
    `test_bep_interop` and `test_bep_hardening_api`; expanded content/catalog
    and phase3 tests; design/sequence documented in
    [BEP_INTEROP.md](BEP_INTEROP.md).

## 0.11.0 — 2027-01-01

- **Legacy BitTorrent public-content interoperability (Stages 1–2):**
  - Release artifacts now get deterministic trackerless standard BitTorrent v1
    `.torrent` files with BEP-19 WebSeed URLs pointing at their exact GitHub
    Release assets, plus a `peeria-<version>-release-torrents.json` manifest
    with sizes, SHA-256 digests, infohashes, magnet links and WebSeed URLs
    (`scripts/peeria-release-torrents.py`; included in `SHA256SUMS`). The EN/BG
    download page resolves `.torrent` links and renders the manifest details
    alongside direct downloads and `SHA256SUMS`.
  - Peeria Node adds explicit **Public torrent** export for complete signed
    collections referenced by a discoverable author post:
    `--public-url`/`public_url`/`PEERIA_PUBLIC_URL`, `confirm_public: true`,
    deterministic standard v1 multi-file mapping (`info.piece length` equals the
    collection `block_size`, SHA-1 pieces generated only after SHA-256 Merkle
    verification), persisted `collection_public_exports` metadata and mode-0600
    cached torrent, tokenless `/public/collections/<id>.torrent` and
    `/webseed/<id>/<name>/<path>` GET/HEAD/Range serving, removal endpoint and
    cache-prune/retention protection. Non-discoverable posts, message/comment
    attachments, audience-restricted content and collections without
    `public_url` are rejected; the Node Web UI exposes a warning, export/remove
    controls and `.torrent`/magnet/WebSeed details.
  - Added `test_collection_torrent`, `test_release_artifacts` and
    `test_public_export_api`; design/guardrails documented in
    [LEGACY_BITTORRENT.md](LEGACY_BITTORRENT.md). Stage 3 (optional public-only
    fallback fetching from legacy swarms) remains planned.

## 0.10.0 — 2026-12-31

- **Comment attachments (commenter-owned, bounded, explicit-load):**
  - Comment activities can now carry bounded attachment references (max 4
    refs/comment, 16 KiB comment text, 25 MiB file/total) while attachment
    bytes remain in signed catalog collections authored, stored and seeded by
    the commenter; local publishing validates manifest paths/sizes and known
    incoming refs are rejected on mismatch/oversize. The post author and other
    post holders store only the bounded signed comment index and never
    auto-fetch, auto-pin or auto-seed comment attachments.
  - Desktop/Android render comment attachments in Feed, post detail and
    comment thread views via a reusable lazy grid with explicit Load actions,
    full-screen gallery viewing, active-content download-only handling and
    commenter metadata discovery on tap. Comment composers accept local files
    and existing shared media with removable chips, enforce limits, support
    media-only comments and show the unencrypted-shared-media warning.
  - Node adds bounded `media_paths` (commenter collection publishing) and the
    explicit `POST /api/catalog/comments/attachment/fetch` endpoint, exposes
    per-attachment `media_info` for comments/activity, and the Node Web UI
    renders comment attachments manually with Load actions and a shared-file
    comment composer. Hidden/blocked comments suppress attachment UI/refs.
  - Added `test_comment_attachments` C++ unit checks and expanded
    `test_comments_workflow`, `test_post_activity_swarm` and
    `test_feed_compact_gallery` coverage (including cross-peer commenter-owned
    storage, explicit manifest discovery/fetch, limits and media-only comments).
  - Design, threat model and follow-ups are documented in
    [COMMENT_ATTACHMENTS.md](COMMENT_ATTACHMENTS.md); author-side comment
    retraction/tombstone and metadata-stripping/alt-text polish remain Phase 3
    follow-ups.

## 0.9.1 — 2026-12-31

- **Feed and media preview polish:**
  - Android feed no longer clips the post list above the compose button: the
    list fills the page behind the floating + button (with scroll footer
    clearance) and media previews become a horizontal film-roll strip of all
    attachments instead of a single thumbnail with right-side metadata.
  - Media thumbnails hide image type labels and filenames; only videos carry
    an overlay badge/play hint, and filenames remain visible in full-screen
    view. Removed media count/label text from expanded feed, embedded media
    cards and post detail.
  - Feed **see more...** is now an inline link concatenated to the post text
    rather than a separate line below it.
  - Post detail puts the date under the author name and lifts the relation
    status badge beside the author name.
  - Full-screen image viewer clamps previous/next at the first and last
    items, shows zoom as the real image-pixel ratio against the displayed
    screen size (including device pixel ratio), and adds **Copy**, **Share**
    (as file to another app) and **Save to device** actions with desktop and
    Android clipboard/share/MediaStore wiring.

## 0.9.0 — 2026-12-29

- **Includes all fixes and refinements released in 0.8.1–0.8.4:**
  - Video preview poster refresh/caching fixes and shared-post media previews.
  - Link-preview fixes for YouTube/Rumble/HTTPS sites (HTTP/1.1 DNS pinning and
    Rumble oEmbed) and failed-preview retry behavior.
  - Link-preview layout cleanup (hidden previewed URLs, no redundant Play/Open
    buttons, tap-to-open, long-press Copy link URL).
  - Feed/post view refinements: unified Post quality dropdown, inline see more
    expansion, comment thread drill-down view, endorsed-contact-only main-feed
    comments, full-width post-view link preview cards, combined Share dropdown
    and contact-card author click.

- **Availability, anti-DoS and anti-spam hardening:**
  - Core P2P enforces handshake (15s) and idle (120s) peer timeouts, a per-IP
    peer cap (32), least-active peer eviction when full, a global accept rate
    limit (200/s), per-peer 2 MiB receive / 4 MiB send buffer caps, per-peer
    extension frame rate limits and DHT UDP packet rate limiting (2000/s). Outbox forwarding now requires bounded
    signed-envelope payloads, drops invalid TTLs, caps fan-out at 8 peers,
    rate-limits forwarding and keeps a 1024-ID dedupe cache.
  - HTTP server adds absolute header/request deadlines (blocking slowloris and
    trickled bodies), a bounded accepted-client queue with `503` rejection and
    early oversized `Content-Length` rejection; SSE remains capped at 64.
  - Logs rotate (`peeria.log` 10 MiB, `messages.log` 8 MiB with bounded tail
    loading); desktop message persistence is capped at 5000 messages and
    rejects oversized files.
  - Catalog/storage quotas bound collection manifests (files/total size/blocks),
    global pending content blocks (4096), per-author feed segments/entries/
    collections/post activity and channel cache entries; channel subscription
    cache limits are applied on all ingest paths. Node limits inbound message
    and catalog frame rates per identity.
  - `docker-compose.yml` and generated installs default `PEERIA_BACKUP_ALL=0`
    (opt-in mirroring) and `PEERIA_CACHE_QUOTA_MB=1024`; operations docs add
    reverse-proxy/firewall/DDoS guidance. Added `test_availability` and
    expanded `test_security_hardening.py`/`test_catalog` regressions.
- **Retention UI polish (structured override editor + conflict display):**
  - Desktop Settings and the Node Web UI now edit per-post/per-author retention
    overrides with structured fields (scope/target, pin, stop seeding,
    auto-fetch inherit/on/off, priority, TTL seconds, expiry) instead of raw
    JSON; saved overrides render as readable summaries and editing populates
    the fields. The API accepts `replace:true` to replace all override fields
    (empty replaces clear the entry) while preserving partial-update behavior.
  - Concurrent offline override changes or equal-revision ties record synced
    `conflicts` entries (scope, id, local/remote values, timestamps,
    `kept_remote`), resolve deterministically on ties, propagate to linked
    devices, display in both UIs with a Dismiss action, and clear on local
    saves/`POST /api/retention/conflicts/clear`.
  - Extended `test_retention_policy`, `test_retention_api.py` and
    `test_retention_sync.py` (including two-device conflict propagation and
    dismissal).
  - Desktop Settings and the Node Web UI now include structured editors for
    the default retention policy (auto-fetch/neutral-reaction toggles,
    availability freshness/hysteresis/jitter, peer-review toggle/threshold,
    engagement TTL/priority defaults and all author/share tiers' TTL, priority,
    protected flag, auto-fetch and minimum complete replicas); the advanced
    JSON fallback remains available and desktop now edits/saves the policy
    object itself.
  - Desktop/Android clients now persist a retention node role (embedded default
    `opportunistic`; archive/opportunistic/limited selectable in Settings),
    show local/aggregate owned-device inventory, send their inventory and
    receive primary/remote inventories via encrypted own-device sync, and gate
    automatic media fetch by role (limited skips; opportunistic defers duplicate
    fetch when a synced archive holds a complete copy; archive fetches
    normally). Covered by `test_catalog_client`, `test_own_device_sync`,
    `test_desktop_sync` and `test_retention_api.py`.
- **Live events Node ingest/recording & Web UI playback (post-0.8.0 follow-up):**
  - Peeria Node can host a live broadcast from an external encoder without
    server camera/microphone capture: `POST /api/live/events` creates the signed
    announcement/state, `POST /api/live/events/<id>/chunks` accepts raw encoded
    chunk bytes (≤ 64 KiB, optional `?final=1`) and signs/hash-chains/relays
    them, and `POST /api/live/events/<id>/start|end|cancel|replay/remove` drives
    signed lifecycle transitions. `end` assembles `replay.webm` and publishes a
    signed replay collection; `replay/remove` publishes the tombstone and purges
    local/mirrored copies.
  - `GET /api/live/events/<id>/stream` (and `HEAD`) serves a chunked WebM
    playback stream of stored chunks, waiting for new chunks while live and
    closing on ended/cancelled state; audience access is enforced against the
    node identity.
  - The embedded Node Web UI adds a **Live** tab with lifecycle/audience cards,
    active stream and signed replay `<video>`/`<audio>` playback,
    replay-removal/denied-audience messaging, and Settings live
    seeding/relay/storage limits. Also removed a stale undefined
    `hideGalleryTooltip` scroll listener that aborted Web UI script startup.
  - `test_live_events_api.py` covers Node ingest/recording/streaming/finalization/
    purge, scheduled start/cancel states, and embedded Web UI live checks.
- **Local-first AI assistance (shared core, Peeria Node/Web UI and desktop/Android QML):**
  - Added shared `common/ai_assist.{h,cpp}` provider/config/prompt/SSE layer:
    off by default, loopback-first validation, explicit remote HTTPS consent,
    write-only key handling/redaction, context/history/token/rate limits,
    task-specific prompts for posts/comments/draft reply/chat, OpenAI-compatible
    streaming SSE parser with finish/error/`[DONE]` handling and JSON fallback.
  - Peeria Node adds mode-0600 `ai_config.json` with `GET/POST /api/ai/config`
    (API key never returned or synced) and streaming `POST /api/ai/chat` with
    explicit post/comment/chat context, client-disconnect cancellation,
    timeout/rate limits and redacted provider errors.
  - Node Web UI adds Settings AI controls, Feed post Summarize/Review/Ask
    actions, comment-thread Summarize discussion/Review comments/Draft reply
    (fills comment composer only), labeled AI-generated draft output modal with
    copy/regenerate/stop/dismiss, and pinned Messages AI Assistant chat with
    browser-local history, explicit post/comments context attachment, stop/clear
    and explicit insert-last-reply-into-conversation step. Nothing is published
    or sent automatically.
  - Desktop and Android Qt Quick apps add device-local `AiService` (shared
    config/prompt/SSE/redaction policy, redirects disabled, mode-0600
    `ai_config.json` and `ai_chat_history.json`, timeout/rate limits, cancel)
    with Settings AI controls, Feed/post-detail post **Summarize**/**Review**/
    **Ask** and comment-thread **Summarize discussion**/**Review comments**/
    **Draft reply** actions, a labeled AI-generated draft dialog (copy/
    regenerate/stop/dismiss/Use as comment draft that only fills the composer),
    and a pinned Messages **AI Assistant** chat with device-local history,
    explicit current-conversation context attachment, stop/clear and **Insert
    last reply into conversation** that fills the conversation composer for
    user review and Send. Nothing is published/sent automatically, and API
    keys/chat history are device-local and excluded from own-device sync.
  - Dedicated AI chat explicit attachments now include a per-message checkbox
    picker that sends only selected local messages (desktop/Android and Node
    Web UI) and contact-details attachment (display name/public key, plus
    relation on desktop/Android). Attached context is shown explicitly and sent
    only as `context_text`; nothing else from local history is included.
  - Optional clearly labeled ongoing AI conversation is now available inside
    comment threads on the Node Web UI (bounded browser-local per-post history
    `peeria_ai_thread_histories_v1`) and desktop/Android Qt Quick
    (`AiThreadDialog` + device-local mode-0600 `ai_thread_history.json`, max 20
    posts/40 messages). The shared `comment_chat` task sends only the selected
    post and its local comments plus explicit conversation history, streams
    with stop/clear, and labels replies as AI-generated drafts that are never
    posted automatically; **Use as comment draft** only fills the comment
    composer for review. Both histories are excluded from own-device sync.
  - Added opt-in encrypted own-device AI settings/history sync
    (`sync_enabled`, default off, on Node config and desktop/Android AI
    settings): linked devices exchange non-secret AI provider settings and
    bounded AI Assistant/per-post thread histories through the existing
    encrypted own-device sync channel; provider API keys are never included
    or overwritten. Merges use monotonic timestamps with deterministic
    tie-breaks and clear tombstones; Node persists the relayed state only
    while opted in in mode-0600 `ai_sync_state.json` and clears it when sync is
    disabled. Settings exposes the toggle, and synced history reloads open AI
    UIs.
  - Added richer provider options across shared config, Node API/Web UI and
    desktop/Android Settings/AiService: local provider presets (Ollama,
    llama.cpp, LM Studio, vLLM), editable `max_history_messages`,
    `temperature` (0–2), `top_p` (0–1) and a bounded non-secret custom
    `system_prompt` appended to the fixed local-first safety rules. Options are
    validated, returned in write-only status (never API keys), included in
    opt-in own-device config sync and sent in provider request JSON; plain
    post/comment tasks now include their system instructions in the request
    messages as well. Added tests for validation, roundtrips, sync, presets,
    request JSON and system-message serialization.
  - Added opt-in server-hosted AI provider relay for linked own devices:
    Node `allow_relay` (default off, local-only and excluded from own-device
    config sync) exposes authenticated `POST /api/ai/relay` SSE streaming of
    explicit prompt messages through the node's configured provider/model/
    options/key with validation, rate limits, redaction and node custom
    instructions, never returning the key. Desktop/Android `AiService` adds
    `use_relay` (local-only), uses the paired primary controller URL/token
    (`X-Peeria-Token`), parses node delta/done/error SSE, supports relay-only
    configs without local endpoint/model/API key, and Settings/Node Web UI add
    relay toggles/status. Added relay API/unit/UI/static tests.
  - Added `test_ai_assist` C++ unit checks, `test_ai_api.py` Node mock-provider
    streaming/JSON/error/slow-cancel/redaction/context-scope/rate-limit/relay/UI
    tests, `test_ai_desktop_service` Qt network/config/history/AI-sync/relay
    checks, `test_ai_desktop_ui` QML AI dialog/chat/context-picker/thread-chat
    checks, `test_ai_desktop.py` static wiring checks and
    `test_desktop_sync.py` primary/desktop and two-desktop AI sync integration
    checks. Future provider-specific enhancements remain possible.
- **Web UI click-to-load provider embeds (link-preview Phase 2):**
  - X/Twitter, Instagram and Facebook platform detection now derives safe
    deterministic official embed URLs alongside existing Twitter/TikTok/video
    platform embed metadata.
  - The Node Web UI adds explicit **Load embed** / **Unload embed** actions for
    approved providers only: iframes are created after the click with an
    allowlisted `https://` origin, `sandbox` restrictions,
    `referrerpolicy="no-referrer"` and lazy loading; raw oEmbed HTML is never
    injected and nothing loads from providers on feed render.
  - The embedded Web UI CSP now pins `frame-src` to the approved provider
    origins (shared `approvedEmbedFrameSources()`/`isApprovedEmbedUrl()` helper);
    `test_link_preview` and `test_link_preview_api.py` cover the allowlist, CSP
    and click-to-load UI contract.

## 0.8.4 — 2026-12-29

- **Feed and post view refinement:**
  - Combined the three post-quality buttons into one **Post quality** dropdown
    with **Neutral** as the default and an inline explanation shown when the
    dropdown opens; removed the question-mark hint icon.
  - Added **see more...** after feed post text when multiple links/media are
    attached; clicking it expands the full text and all media/link previews
    inline. Clicking post text opens the extended post view.
  - Clicking a comment opens a dedicated thread view showing its responses
    below with a **Return** button (and nested drill-down on response clicks).
  - Main-feed post comments are limited to endorsed contacts (plus your own);
    removed the View post and View all links/shared-posts buttons.
  - Post-view link previews now render as full-width cards with the picture
    above the headline, replacing the stripped link URL in the post text.
  - Combined Repost and Share to… into one **Share** dropdown; removed the
    post-view Message button and made the author row open the same contact
    card as the feed.

## 0.8.3 — 2026-12-28

- **Link preview layout cleanup:**
  - Removed previewed URLs from displayed post and message body text while
    preserving surrounding prose, hashtags, punctuation and line breaks; the
    stored post/message text is unchanged.
  - Removed redundant **Play** and **Open** buttons from link/video preview
    cards. Tapping the preview itself opens the link; **Load preview** remains
    when automatic previews are disabled or unavailable.
  - Added a long-press context menu on link previews (right-click on desktop)
    with **Copy link URL**.
  - Applied consistently to feed posts, embedded/shared posts, detailed post
    view and message previews; updated link-preview and QML regression checks.

## 0.8.2 — 2026-12-28

- **Link/video preview bugfix:**
  - Fixed link previews for YouTube, Rumble and other HTTPS sites on desktop and
    Android. DNS-pinned preview requests now force HTTP/1.1 so the preserved
    `Host` header and TLS peer verification are honored; HTTP/2 previously used
    the pinned IP as `:authority`, causing 404/403 responses and leaving cards
    without thumbnails or metadata.
  - Added Rumble oEmbed metadata support (`rumble.com/api/Media/oembed.json`)
    for title, author and thumbnail extraction when the Rumble watch page is
    blocked by Cloudflare.
  - Preview errors are no longer persisted, and older cached error entries are
    ignored so links retry automatically instead of staying blank for 24 hours.
  - Added/updated link-preview unit and static regression checks.

## 0.8.1 — 2026-12-28

- **Video preview bugfix:**
  - Fixed intermittent disappearance of shared video/media previews.
    `MediaView`, `MediaGalleryViewer` and `MediaThumb` now update video poster
    URLs reactively when cached poster extraction completes asynchronously,
    and thumbnails keep their placeholder visible until the poster image has
    actually loaded (preventing blank tiles on pending/failed image loads).
  - Detailed post views now render media previews for shared/embedded posts,
    and exported shared-post cards reuse already-cached video posters as their
    preview image without fetching or exporting original media.
  - Added regression coverage in `tests/test_feed_compact_gallery.py`.

## 0.8.0 — 2026-12-27

- **Live events (video/audio broadcasts, scheduled starts, replay on the announcement post):**
  - Desktop/Android users can start a live video or audio broadcast, optionally
    scheduled for a future local start time, and choose an audience (default
    **Anyone**, or opt-in Contacts, Followers, Following, Followers + Following,
    Friends, Nobody).
  - Each event is a signed announcement post; lifecycle transitions
    (`scheduled` → `live` → `ended`/replay or `cancelled`) are signed
    `live_state` feed entries merged by sequence into the same announcement
    post, so it remains the event/replay surface without duplicate replay posts.
  - Live media uses a flexible `LiveEncoder` abstraction (configured command /
    ffmpeg fragmented WebM VP8/VP9+Opus / Qt Multimedia recorder fallback /
    deterministic test media source), bounded signed and hash-chained chunks,
    signed follow-proof audience enforcement, a viewer/background-seeding
    swarm with Have/Want/Chunk relaying, live-edge streaming via the local media
    stream server, and recording finalization into a signed catalog replay
    collection.
  - Replay removal publishes a signed tombstone and purges local, linked-device
    and Peeria Node copies; peers that already downloaded a copy cannot be
    forced to delete it (documented and shown in UI).
  - Background/non-watching seeding is allowed for eligible own/contact/replay
    content, controlled by contact content auto-sharing / Node `backup_all` and
    global storage/event/relay chunk limits (desktop Settings → Live broadcasts,
    Node `GET/POST /api/live/seed-settings`); there is no per-event broadcaster
    listener disable switch. Device certificates include the `live` capability.
  - Peeria Node gains live event discovery (`GET /api/live/events`,
    `/api/live/events/<id>`), live chunk relaying/background seeding, replay
    auto-seeding, and tombstone purge. Node ingest/recording and Node Web UI
    live playback remain follow-up milestones. Chunk AEAD encryption/key
    wrapping is deferred until cross-device benchmarks (Android/low-end,
    desktop, VPS) validate performance; see `scripts/benchmark-live-encryption.py`
    and [LIVE_ENCRYPTION_BENCHMARKS.md](LIVE_ENCRYPTION_BENCHMARKS.md). See [LIVE_EVENTS.md](LIVE_EVENTS.md).
  - Android adds camera/microphone live capture permissions and foreground
    service types; desktop/Android composer, feed post cards, post detail live
    player/controls and Settings live seeding limits are wired.
  - New tests: `test_live_events`, `test_live_network`, `test_live_encoder`,
    `test_live_events_api`.
- **Security hardening (pen-test follow-up):**
  - Peeria Node now requires a non-empty API token for non-loopback HTTP binds
    (including Docker Compose and worker provisioners), validates the `Host`
    header (with `--http-allowed-host` / `http_allowed_hosts` for reverse
    proxies) and rejects cross-origin state-changing API requests. API token
    comparisons are constant-time.
  - Collection manifests validate MIME strings; active content (HTML/SVG/PDF/
    JS/etc.) is served as a sandboxed attachment while only safe media/text
    types render inline. Collection/message local imports reject the data
    directory and `/proc`, `/sys`, `/dev`.
  - HTTP SSE streams run outside the fixed worker pool (capped) so stream
    clients cannot starve the API.
  - Channel relay fetches reject loopback/private/resolved-private hosts by
    default (opt-in via `PEERIA_ALLOW_PRIVATE_RELAYS`/`allow_private_relays`)
    and DNS-pin resolved addresses; link previews pin validated DNS results on
    the server and desktop clients.
  - Core protocol fixes: bounded bencode nesting depth (prevents remote stack
    overflow), signed device-certificate/root-chain requirement for peer
    identity claims, authenticated chat sender binding, signed-envelope
    enforcement for outbox messages, torrent metadata filename sanitization,
    piece hash verification before disk writes, and bounded piece requests.
  - Android disables app data backup (`allowBackup=false`). Endorsement tokens
    carried inside signed message envelopes are handled after envelope
    verification; loopback Host/Origin checks parse strict 127/8 literals;
    outbox signed-envelope gating requires JSON-object envelope shape.
- **CI fixes:** `test_website` resolves repository files from its script root
  (works from CTest's build working directory); `test_desktop_sync` skips
  blocking UPnP/update checks in headless CI; Android CI opts into TCG emulator
  emulation with an extended boot timeout and a single-line smoke invocation.
- **Compact feed previews and detailed post media gallery:**
  - Feed post text is now clamped to a short excerpt (with a **Read more**
    action) and each post shows at most one preview: attached media wins over
    links; otherwise one compact link preview is shown, with a **View all N
    links** shortcut to the full post. Multiple media items show one thumbnail
    with a count and a full-screen gallery shortcut; embedded posts are limited
    to one compact summary. A **View post** action opens the detailed view.
  - Detailed post view now keeps the full text and all link previews, and shows
    multiple media items as gallery thumbnails. Clicking/tapping a thumbnail
    opens a full-window `MediaGalleryViewer` with previous/next arrow buttons and
    Left/Right keys for images/text/audio, full-screen video/audio playback,
    text previews, unavailable-media download action, and image zoom/pan.
- **Legal disclaimer and F-Droid category research:**
  - Added a legal disclaimer and limitation of liability (`DISCLAIMER.md`) and
    surfaced it in the README, the `peeria.social` legal page and site footers,
    the `peeria.net` portal, the desktop/Android Settings and first-run
    onboarding dialogs, and the Peeria Node Web UI. The top navigation and
    security & privacy page no longer duplicate the legal/AI notices; footer
    links are the footnote entry points.
  - Added `fdroid/SOCIAL_NETWORK_COMPARISON.md`: comparison of Peeria with all
    50 apps in the F-Droid Social Network category as of 2026-12-27.
  - Published the comparison as the only dated news post in the non-technical
    news section with the stated research snapshot date (2026-12-27),
    source/methodology notes and a link to the repository document; removed
    the separate Compare page and all Compare navigation/footer/portal links.
  - Made both websites multilingual (English + Bulgarian) with browser-language
    preference detection, manual language selector, `?lang=` override and `/bg/`
    pages for all `peeria.social` pages plus `peeria.net`. Added a lightweight
    anonymous aggregate language-preference collector (`/api/lang/pref`,
    `/api/lang/stats`) that stores only counts by browser/selected language and
    source, with no IPs, cookies or identifiers.
  - Added a non-technical **News** section/page (`peeria.social/news.html` and
    Bulgarian translation, summarized on the home page) with dated entries for
    features added, releases and events such as the website launch.
- **AI disclosure footnote, software-freedom goals and posters:**
  - Added `AI_DISCLOSURE.md` and kept the AI disclosure separate from the
    freedom/endorsements content as a footnote-style notice: English/Bulgarian
    pages at `peeria.social/ai-disclosure.html` and `/bg/ai-disclosure.html`,
    footer links alongside the legal disclaimer, and a summary on `peeria.net`.
    The site header puts the GitHub button next to the Peeria brand and the
    language selector at the top right.
  - Added `ENDORSEMENTS.md` and reworked the freedom pages to state Peeria's
    goals of freedom of software, freedom from censorship and freedom from
    platform bias, endorsing Qt, OpenSSL, libsodium, SQLite, miniupnpc, ZXing,
    Project Nayuki qrcodegen, qrcode-generator, AndroidX, Gradle, CMake and
    Debian, with links from `THIRD_PARTY_NOTICES.md`, README and both websites.
  - Added English/Bulgarian posters and links for FSF.org, F-Droid.org,
    bittorrent.org and a call to action for https://keepandroidopen.org/ on
    the freedom pages, both home pages, `peeria.net` and the repo README.

## 0.7.1 — 2026-12-27

- **Catalog sync and feed-visibility follow-up fixes:**
  - Catalog sync `Hello` now advertises the sender's own feed head plus the
    recipient's own cached head (when held locally), so a delegated device can
    synchronize its root identity's feed from a contact without advertising
    unrelated cached non-contact feeds. Incoming Hello/head updates remain
    filtered to self, the sender, contacts and followed authors.
  - Updated `test_post_activity_swarm` to deliver a non-contact original post
    to a contact through an explicit share (matching the 0.7.0 feed-visibility
    model) and hardened `test_feed_visibility` against sync timing races.
  - **Website TLS deployment verification fix:** `website/deploy-vps.sh --tls`
    now verifies the Caddy TLS virtual hosts with local HTTPS/SNI requests
    instead of expecting plain HTTP on port 80 after HTTP->HTTPS redirects are
    enabled. DNS for `peeria.social`/`peeria.net` has cut over to the VPS and
    automatic HTTPS is now active.

## 0.7.0 — 2026-12-27

- **Public website contact card & release news:**
  - Added the official Peeria system identity contact card to the websites:
    a downloadable 1080×1350 PNG generated by the same renderer as in-app
    contact cards, a standalone QR, copyable 64-character identity ID and
    `peeria://contact/v1/…` contact link, and step-by-step add/verify guidance
    on a dedicated `peeria.social/contact` page, the landing page and the
    `peeria.net` developer portal. The public identity is
    `aa295059fa7c050f156c8700e975c6c5937d06d8111dad3ee7b958840dc0a681`
    (published profile name **Peeria**); the QR contains only the public ID and
    adding remains manual and verified.
  - **Add person** on desktop/Android now accepts pasted
    `peeria://contact/v1/<id>` contact links as well as raw 64-hex keys, so
    website copy-link onboarding works without a scanner.
- **F-Droid release preparation:**
  - Added `fastlane/metadata/android/en-US/` listing text, 0.7.0 changelog,
    512×512 icon and 1024×500 feature graphic; `android/version.properties`
    (`VERSION_NAME`/`VERSION_CODE`) for consistent versioning and F-Droid
    update checks; and `THIRD_PARTY_NOTICES.md` with a dependency/license
    inventory.
  - Added the `PEERIA_FDROID` CMake option and `scripts/build-android.sh
    --fdroid` variant: disables automatic GitHub update checks (Settings says
    updates are managed by F-Droid) and defaults live link previews off
    (opt-in) to avoid unsolicited third-party requests.
  - Added `fdroid/metadata/org.peeria.app.yml` + `fdroid/srclibs/Qt6.yml` and
    `scripts/fdroid-build.sh` to build Qt 6.10.2 (host + Android arm64) and
    OpenSSL 3.0.22 from source before packaging the unsigned F-Droid APK, plus
    `fdroid/README.md` documenting policy compliance, blockers (Qt source
    build resources, 6-month public-development rule, signing/reproducibility
    tradeoff) and self-hosted F-Droid repository steps. `build-android.sh` now
    accepts JDK 17+ and reads the default version code from
    `android/version.properties`; `build-android-openssl.sh` gained
    `--source-dir` for srclib checkouts.
- **Feed visibility & release operations fixes:**
  - Default feeds now show only the user's own posts, posts from their own
    contacts/following, explicit live-channel inclusions, and posts explicitly
    shared by one of those contacts. Sync `Hello` frames advertise only the
    sender's own feed head and receivers filter relayed heads to self/contacts/
    followed authors; non-contact posts remain available via local Search.
  - Fixed the Android QR scanner preview orientation regression by restoring
    the `(sensorOrientation - displayDegrees)` rotation calculation for both
    TextureView preview and frame decoding.
  - Upgraded the VPS Peeria Node, set/published the system identity profile as
    **Peeria** (`aa295059fa7c050f156c8700e975c6c5937d06d8111dad3ee7b958840dc0a681`),
    and installed `peeria-release-announcer.timer` + `peeria-announce-release.py`
    to publish signed discoverable release posts from that identity whenever a
    newer published GitHub Release with assets appears (initially announced
    `v0.6.2`).
- **Social link previews & Share-To:**
  - Added official oEmbed provider support and metadata cards for X/Twitter,
    TikTok (including safe short-link redirect resolution), Instagram and
    Facebook, with author/safe text attribution, social badge cards, cache
    fields and no automatic third-party scripts/iframes. Existing HTML/OG
    fallback and SSRF guards remain in place.
  - Added Share-To external sharing: portable post text with attribution,
    Peeria `peeria://post/v1/<author>/<post_id>` deep links, locally rendered
    share-card PNGs, Android OS share sheet and copy/save/Web Share flows.
    Shared text/cards always include `https://peeria.social/download`, use only
    already-cached preview thumbnails, never export original media or fetch
    missing content, and block restricted-audience posts.
  - Added Android `peeria://post/...` deep-link handling and local-only post
    opening with a clear unavailable state; renamed the internal share action
    to Repost.
- **Public website & VPS deployment:**
  - Added static `peeria.social` landing/download/docs/security pages and the
    `peeria.net` developer/infrastructure portal under `website/`, with
    platform-aware GitHub Release asset links and no analytics/cookies.
  - Added Caddy HTTP/production-TLS configurations and `website/deploy-vps.sh`;
    installed Caddy on the existing Contabo VPS and deployed initial content
    to `/var/www/peeria.social` and `/var/www/peeria.net` alongside the running
    Peeria Node service. Public HTTPS awaits DNS A/CNAME cutover for the two
    domains.
- **SSH hardening key preservation fix:** when deploying through `root` and
  switching SSH access to the regular `deploy` user, existing
  `/root/.ssh/authorized_keys` entries are now inherited into the deploy user's
  merged `authorized_keys` instead of leaving old operator keys unusable after
  root login is disabled. Existing target-user key lines and SSH options are
  preserved raw; comments are skipped and duplicates are removed. A
  password-only initial root login with no `authorized_keys` entry is not an
  error; the deployment result and hardening output explain to connect as the
  `deploy` user with the newly generated Peeria key
  (`~/.peeria/byo_vm_ed25519` on desktop / app data `byo_vm_ed25519` on
  Android). Covered by merge and BYO helper regression tests.

## 0.6.2 — 2026-12-27

- **Update-check release availability bugfix:** desktop and Node update checks
  now query the latest published GitHub Release
  (`https://api.github.com/repos/antzi/p2pp/releases/latest`) instead of the
  repository `VERSION` file on `master`, so a newly tagged version is not
  advertised before its GitHub Release and downloadable assets are published.
  Draft, prerelease and assetless release responses are not advertised (the
  Node API reports a non-update "not available for download yet" status), and
  the release workflow uploads assets to a draft release and publishes it only
  after all uploads finish.
- **Settings / Channels narrow-screen overlap fix:** SwipeView pages now clip
  their own content so overflowing controls from an adjacent page (Channels)
  no longer bleed over Settings on Android. Channel action buttons and option
  toggles wrap instead of widening the page, and Settings field/label rows
  shrink or wrap safely on narrow screens.

## 0.6.1 — 2026-12-26

- **Contact sharing bugfixes:**
  - Fixed selective/direct contact sharing failing on desktop and Android
    standalone/primary identities (`failed to send contact share`).
    Contact-share envelopes are now signed whenever the primary device
    certificate/root chain is available instead of requiring a rotated/delegated
    root; signing failures are reported separately from send failures.
  - Own contact shares can now be removed from the Shared contacts list on
    desktop/Android (**Remove**) and Web UI; received shares keep **Hide**.
    Removal persists locally and omits the share from API/state/UI listings;
    immutable feed history is not rewritten and recipients' existing copies
    are unaffected.
  - Extended `test_contact_sharing` and static regression checks; updated
    `CONTACT_SHARING.md` and release version markers.

## 0.6.0 — 2026-12-26

- **Signed moderation, delegation and ban records (0.6.0):**
  - Added `common/moderation.*` with self-contained signed envelopes for
    `peeria-moderation-grant-v1` (OP-authored delegation, post/global scope,
    expiry), `peeria-moderation-revoke-v1` and
    `peeria-moderation-action-v1` (`hide_comment`, `unhide_comment`,
    `ban_author`, `unban_author`), including delegation-proof verification,
    expiry/scope checks and revocation checks.
  - `CatalogStores` persists grants/revocations/actions, applies signed
    moderation overlays to comment listing, publish/import validation and FTS
    comment search, supports post-scoped and global author bans, and exchanges
    records through catalog sync `WantModeration`/`Moderation` frames.
  - Peeria Node adds `GET /api/moderation?post_id=` and
    `POST /api/moderation/grant|revoke|action`, signs records with the device
    key, relays actions to post-swarm peers and runs the same enforcement.
  - Desktop `AppController` adds moderation/delegation actions and Post detail
    comment moderation controls plus moderation history with Restore
    comment/Unban author and a Delegate moderator field; Web UI post detail
    adds Hide/Ban author actions. Added signed user-level ban list records
    (`peeria-user-ban-v1`, scopes `all|comments|messages`) stored/enforced by
    the catalog store (`user_bans`), created automatically by Node
    block/unblock and desktop block actions, with `GET /api/moderation/bans`.
    Own-device peer-policy sync creates matching signed ban/unban records on
    the receiving device (Node and desktop), block/unblock broadcasts
    `UserBans` records to contacts/followers/following, and catalog sync adds
    owner-scoped `WantUserBans`/`UserBans` transport plus automatic user-ban
    pulls for newly imported post authors. Delegation records now sync with
    posts: catalog moderation responses include grant records, applying a
    delegated action persists its embedded grant proof, Node and desktop
    broadcast post-scoped grants/revocations, and Post detail lists active
    delegated moderators with a Revoke action. Added `test_moderation`,
    `test_moderation_api` and p2ppd API coverage; `PEER_POLICIES.md`, `PLAN.md`
    and `server/README.md` updated.
- **Signed post metadata update and retraction records (0.6.0):**
  - Added `common/post_update.*` (`peeria-post-update-v1`,
    `peeria-post-retract-v1`): author-signed envelopes carrying complete
    effective metadata snapshots (canonical hashtags, discoverability,
    optional comment policy) or terminal retractions with optional reason,
    verified against the original post author.
  - Catalog store persists `post_overlays`, reindexes FTS/hashtags and
    effective comment-policy enforcement, excludes retracted posts from feed
    paging, search, channel tags/queries and new comments, and exposes
    effective metadata/overlay queries.
  - Catalog sync adds `WantPostOverlay`/`PostOverlay`; desktop/node clients
    request overlays for imported posts/activity and broadcast author-signed
    updates/retractions to post-swarm peers/author.
  - Node adds `POST /api/catalog/posts/update`, `POST /api/catalog/posts/retract`
    and `GET /api/catalog/posts/overlay`. Desktop Post detail adds a
    discoverability toggle and Retract post action; Web UI post detail adds
    Make discoverable/Hide from channels and Retract post buttons.
  - Added `test_post_overlay` and extended `test_search_channels` API checks;
    updated `SEARCH_CHANNELS.md`, `PLAN.md`, `server/README.md` and this log.
- **Curated/owned channel manifests (0.6.0):**
  - Added `common/channel_manifest.*` (`peeria-channel-manifest-v1`):
    owner-signed manifests per canonical tag with title, description, rules,
    monotonic sequence and delegated moderator identities, verified against
    the owner envelope author.
  - Catalog store persists `channel_manifests` per `(tag, owner)` with
    stale/conflicting sequence rejection, tag/owner lookup/listing and
    moderator authorization helper.
  - Catalog sync adds `WantChannelManifest`/`ChannelManifests` with optional
    owner filter and tag/owner verification; desktop and Node request/broadcast
    own manifests across contacts/followers/following.
  - Node adds `POST /api/channels/manifest` and
    `GET /api/channels/<tag>/manifest`; desktop AppController gains
    `channelManifests`/`publishChannelManifest`, and the Channels page lists
    curated manifests with a Manifest publish/update dialog.
  - Added `test_channel_manifest` and extended `test_search_channels` API
    checks; updated `SEARCH_CHANNELS.md`, `PLAN.md`, `server/README.md` and
    this log.
- **Delegated channel moderation actions (0.6.0):**
  - Added `peeria-channel-action-v1` (`ChannelAction`) for channel-scoped
    `hide_post`/`unhide_post` and `ban_author`/`unban_author`, signed by the
    manifest owner or a listed moderator with embedded manifest proof; store
    revalidates against the current manifest so removed moderators are
    rejected.
  - Catalog store persists `channel_actions` and filters channel listings
    (`entriesByHashtag`) by latest per-post hide/unhide and per-author
    ban/unban state; effective state is reversible via newer actions.
  - Catalog sync adds `WantChannelActions`/`ChannelActions`; desktop and Node
    request/broadcast actions.
  - Node adds `POST /api/channels/<tag>/action` and
    `GET /api/channels/<tag>/actions`; desktop AppController adds
    `channelActions`/`moderateChannelPost` and the Channels page exposes
    Hide post/Ban author controls plus a Channel moderation list with
    Restore/Unban.
  - Extended `test_channel_manifest` and `test_search_channels` API checks;
    updated `SEARCH_CHANNELS.md`, `PLAN.md`, `server/README.md` and this log.
  - Web UI Channels page shows curated manifests with a publish form, channel
    Hide post/Ban author controls for authorized curators/moderators and a
    Channel moderation restore/unban list.
- **Unified moderation audit views (0.6.0):**
  - Catalog store `listModerationAudit` unions signed grants, revocations,
    moderation actions, user-level bans, channel actions and channel manifests
    newest-first with action/actor/post/channel filters and validation.
  - Node adds `GET /api/moderation/audit?limit=&action=&actor=&post_id=&channel=`;
    Web UI Settings gains a Moderation audit card with refresh, and desktop
    `AppController` caches the audit for a Settings moderation audit list.
- **Signed private channel tag/author block records (0.6.0):**
  - Added `common/channel_block.*` (`peeria-channel-block-v1`):
    identity-signed block/unblock records for canonical channel tags or
    author identities, stored in `channel_blocks` with monotonic sequence and
    stale/conflict validation and included in the unified moderation audit.
  - Channel queries (`entriesByHashtag`, `listHashtags`) accept an optional
    viewer owner and hide blocked tags/authors for that owner without
    affecting other identities; Node channel endpoints/search use the local
    identity as viewer.
  - Channel block records sync only across the owner's own devices (Node
    encrypted own-device state `channel_blocks`, desktop `OwnDeviceSyncState`
    `channel_blocks` raw envelopes) and are exposed via
    `GET /api/channels/blocks`, `POST /api/channels/block` and
    `POST /api/channels/unblock`.
  - Desktop `AppController` adds `channelBlocks`, `isChannelBlocked` and
    `setChannelBlock`; Channels page adds a Block tag toggle and Hide author
    control. Web UI Channels adds Block/Unblock tag and Block author controls.
  - Added `test_channel_block`, extended `test_search_channels` and
    `test_peer_policies_api`; updated `SEARCH_CHANNELS.md`, `PLAN.md` and
    `server/README.md`.
- **Opt-in channel push updates (0.6.0):**
  - Added catalog sync `WantChannelPush`/`CancelChannelPush`/`ChannelUpdate`
    frames and `channel_push_subscribers` persistence; senders only push to
    peers that explicitly opted in to a tag.
  - `CatalogSyncSession` verifies pushed signed entries, requires discoverable
    metadata containing the pushed tag and imports them into the channel cache.
  - Desktop/Node channel subscriptions persist/sync `push` opt-in; desktop
    announces subscriptions to contacts and broadcasts `ChannelUpdate` when
    publishing discoverable tagged posts. Node announces subscriptions to
    contacts, broadcasts updates on published posts and relay-ingested
    discoverable entries, and records/removes peer push subscribers.
  - Channels pages (desktop/Web UI) add a Push updates toggle; Node subscription
    API accepts/returns `push`.
  - Added `test_channel_push` and extended `test_search_channels` /
    `test_peer_policies_api`; updated docs.
- **Privacy-preserving channel retrieval (0.6.0):**
  - Node adds server-side `POST /api/channels/fetch-relay`: fetches a canonical
    tag feed from an HTTP(S) relay with optional API token, verifies signed
    discoverable entries, ingests them into the channel cache, prunes
    subscribed cache limits and broadcasts push updates. The client device no
    longer has to contact third-party relays directly.
  - Node supports optional outbound proxy configuration (`--socks-proxy`,
    `PEERIA_SOCKS_PROXY`, `socks_proxy` key; `socks5h://host:port`, `http://`
    or bare host:port) applied to relay fetches for Tor/Orbot/SOCKS5 routing.
  - Desktop channel relay fetches honor an optional persisted relay proxy
    (`channel_relay_proxy` preference, `setChannelRelayProxy`, Settings
    "Save proxy" field) using Qt `QNetworkProxy` HTTP/SOCKS5 proxy support.
  - Extended `test_search_channels` with a mock-relay API fetch/token/ingest
    test and proxy wiring checks; updated `SEARCH_CHANNELS.md`, `PLAN.md`,
    `server/README.md` and this log.
  - Node relay fetch now records per-subscription source status/cursors
    (`relay:<base>`, ok/status/error/fetched/added/cursor/next/more/timestamps)
    for own-device sync/UI parity, returns the `source` object in responses,
    and filters locally blocked authors from fetched entries, channel queries,
    channel-inclusive feed and search results.
- **Channel unread indicators, per-channel cache retention and source status:**
  - Channel subscriptions now persist `added_at`, `last_seen`, `last_sync_at`
    and per-channel `cache_limit` (default 100; configurable in Settings),
    sync across own devices including Node storage, and drive unread/new
    counts in the Channels page and search subscription labels.
  - Desktop prunes channel cache memory/SQLite `channel_entries`/tag index/FTS
    rows to the per-channel limit, exposes per-channel retention and cache/source
    status, and lets Settings change the default retention for new channels.
  - Node subscribes accept/return/persist/sync `cache_limit` and prune
    channel cache entries after relay ingestion accordingly.
  - Per-source channel status and cursors: subscriptions persist/sync a
    `sources` map with relay/peer kind, label, HTTP/network status, error,
    fetched/new counts, cursor (newest ts/id), older page cursor and last
    sync/OK timestamps; relay fetches record per-relay status/cursor and
    failures, peer refresh records aggregate peer status/cursor, and the
    Channels page shows per-source status rows (`channelSourceDetails`).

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
