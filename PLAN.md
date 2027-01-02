# Peeria — Product & Engineering Plan

> **Your people. Your media. Your network — nobody else's.**

Peeria is a free, independent, **censorship‑free** peer‑to‑peer social network, media‑sharing and messaging application. It has no central service provider and no account gatekeepers: identity is built on Ed25519 keys (currently one key pair per install; Phase 7.6 extends this to a stable root identity with time-limited delegated device certificates, key rotation and peer endorsements), content is discovered and exchanged over the BitTorrent DHT and direct peer connections, and everything published is cached across peers and can be mirrored on user‑run **Peeria Node** backup servers. See [README.md](README.md), [IDENTITY.md](IDENTITY.md) and [BRANDING.md](BRANDING.md) for the product description, identity design and brand identity.

The GitHub repository keeps its working name **p2pp** for continuity; the product brand is **Peeria**.

## Project Status

**Phases 1–5 (core engine + Qt 6 Widgets desktop): COMPLETE** — all unit tests passing (bencode 5, phase2 17, phase3 12, phase4 15) plus integration harnesses.

The running Linux desktop app now supports: contacts & profiles (BEP‑46 identity record with address and connectivity status), messaging (queueing, identity verification, outbox relay, deduplication), torrent sharing between contacts, auto‑share folders, per‑contact auto‑download, profile auto‑fetch, persistent/resumable downloads, strict‑NAT connect‑back via the outbox, LAN discovery, UPnP, and automatic re‑publishing of the identity record on network changes.

**Phase 6 (Peeria desktop Qt 6 Quick/QML UX): COMPLETE (including Phase 6.5)** — walking skeleton complete: `peeria_desktop` builds and runs with Feed, Messages, People, Transfers, Profile and Settings pages wired to the real core through the C++ bridge (`AppController` + list models); `test_peeria_models` passing; data directory migrated to `~/.peeria`. The feed now supports attach-existing media/posts, re-share as a new post with optional text/media, reactions and seen/re-share stats, embedded posts, and a thumbnail gallery picker with delayed tooltips. Final Phase 6 polish adds AppImage and Flatpak packaging recipes (`scripts/package-peeria-appimage.sh`, `scripts/package-peeria-flatpak.sh`, `packaging/flatpak/`), asynchronous disk-cached large-video poster thumbnails (`VideoPosterCache`, Qt Multimedia with a bounded ffmpeg fallback, no per-tile decoder), and global keyboard shortcuts (Ctrl+1–7, Ctrl+N, Ctrl+F/Ctrl+K, Ctrl+,, Ctrl+Return, video play/seek keys) with keyboard-focusable controls, accessible names/roles and help text across the QML UI.

**Phase 7 (Peeria Node headless server): COMPLETE (incl. Phase 7.7)** — `p2ppd` builds without Qt on the same core; CLI/config-file/env configuration, graceful shutdown, persistent identity/profile/contacts/transfers/message log, auto-share folder, backup-all mirroring mode, optional API token, local JSON HTTP API and embedded Web UI; multi-stage `Dockerfile`, `docker-compose.yml` and VM deployment/API docs in `server/README.md`. The server has parity with the social feed features (attach existing media/posts, re-shares, reactions/stats protocol events) and the embedded Web UI now includes the thumbnail gallery picker. Phase 7.7 adds SSE push events (`/api/events`), a Unix-domain socket API (`--unix-socket`), persistent torrent pins + cache quota/pruning (`/api/torrents/pin`, `/api/cache/prune`) with Web UI controls, and systemd/reverse-proxy operations docs.

**Phase 7.5 (Companion Node & multi-peer testbed): COMPLETE (M0–M4)** — `tests/multi_peer/` provides a reusable headless multi-peer harness (`smoke`/`social`/`offline`/`device`/`sync`/`endorse`/`companion`/`mirror`/`mailbox`/`hardening` scenarios). M1 adds the managed OpenSSH companion gateway with delegated parent pairing (signed Ed25519 grant), restricted `authorized_keys` (`permitlisten` reverse tunnel + `permitopen` loopback control API), `--advertise-addrs` endpoint override, `POST /api/peers/connect`, `scripts/peeria-companion.py` parent CLI, Settings Web UI status/pairing, and the `companion` NAT/SSH testbed scenario. M2 adds signed v3 post descriptors (server + desktop sign, node/contacts verify), parent-only signed post/re-share mirroring via upload/unpin APIs, mirror quota/eviction, companion-mode restrictions on auto-share/backup-all/local posting, and the `mirror` testbed scenario. M3 adds the SSH-forwarded signed control channel, parent heartbeat/presence, and an E2E encrypted offline mailbox (`crypto_box_seal` to the parent) with TTL/quota/dedupe/acks/persistence and the `mailbox` testbed scenario. M4 adds multi-device parent SSH keys with fingerprints and per-device revocation (signed control + admin API/Web UI), sshd session/idle limits, UI device/mirror/presence/mailbox panels with mirror unpin, `docker-compose.companion.yml` + installer `--companion` operations, parent CLI device commands and the `hardening` testbed scenario.

**Phase 7.6 (Multi-device identity, key rotation & cross-person endorsements): COMPLETE (M1–M4)** — see [IDENTITY.md](IDENTITY.md). A stable `identity_id` (genesis root key, backward-compatible with existing `identity_pk`) anchors rotating root generations and per-device certificates, so desktop and mobile share one contact identity while each device remains separately revocable. Device certificates default to 18 months (max 2 years); root generations default to 5 years with dual-signed, overlapping rotation records, optional peer witnesses and fork detection; algorithm-tagged canonical formats allow future algorithm/post-quantum migration without losing identities. Primary root key lives in OS secure storage plus passphrase-encrypted recovery backup; secondary devices hold only their device key/cert. **M1 is implemented:** algorithm-agile `peeria-device-cert-v1`/`peeria-root-rotation-v1`/`peeria-rotation-witness-v1`, encrypted `peeria-identity-backup-v1`, delegated device mode (`device.seed` + `device_cert.json`), v4 post descriptors + signed event/message/profile envelopes, peer handshake root/cert mapping, legacy v3 compatibility, companion mirror v4 acceptance, desktop signing/verification/profile device key, and `test_device_identity` + `device` multi-peer scenario (`test_multi_device_identity`). **M2 is implemented:** one-time-code pairing API + `scripts/peeria-device-pair.py`, root-signed `peeria-device-directory-v1` with revision/revocation, device renewal/revocation/key rotation, Web UI device management/expiry warnings/pair approval/root rotation/recovery backup, desktop expiry warning, persisted root rotation chain (`root.seed`/`root_chain.json`) with reissued device certs, witness endpoint, chain-carrying v4 content/peer handshake, companion directory/revocation/rollback rejection, device-signed control v2 and per-device sealed mailbox payloads. **M3 is implemented:** automatic peer/companion directory + witness exchange, BEP-46 device endpoint records and multi-endpoint contact reconnection, message fan-out/dedupe and offline delivery, encrypted chunked own-device state sync (messages/contacts/read state/own posts/reactions/profile), device-signed profile updates, automatic companion directory upload + rotation witness collection, and persisted identity fork warnings in the Web UI. **M4 is implemented:** signed `peeria-endorsement-v1`/withdrawal tokens (root or `endorse`-capable device certificates with chain proofs, claims, expiry/visibility, content-addressed ids), persistent endorsement store + `/api/endorsements` APIs, P2P envelope distribution/forwarding + own-device sync + companion sealed-mailbox relay, graph-relative trusted-contact summaries and unendorsed/forked warnings, and desktop/Web endorsement signing/withdrawal UI.

**Phase 7.8 (Catalog, collections & worker-pool network redesign): IN PROGRESS (M0–M3 implemented; catalog/content plane, server/desktop/companion integration, worker pools/provisioners, and redesign-only resilience/scale validation complete)** — clean-slate redesign for millions of peers and hundreds of posts/day, documented in [CATALOG.md](CATALOG.md). Replaces per-post descriptor torrents and per-file seed slots with signed append-only author feed logs segmented into batched immutable segments, immutable multi-file Merkle-verified **collections** with block-range selective download/streaming, ephemeral bounded transfer sessions, and logical peers backed by a primary node plus auto-deployable restricted content/catalog workers with failure-domain-aware placement. No legacy post/torrent format compatibility is kept (no network data to migrate); identity/device/contact/endorsement primitives remain. Resilience relies on independent peer caching/seeding; redesign-only takedown/scale simulations are not part of routine CI. Future task: research VPS/k8s/container provisioning providers for generic auto-scaling integration.

**Next:** Phase 7.8 catalog sync and selective collection block exchange are live between `p2ppd` nodes (signed feed segments, collection manifests + Merkle block indices, `want_block`/`block_chunk` content extension id 7, 128 KiB chunks, verified content-addressed storage, selective file-range fetch, HTTP file serving, restart persistence; `test_content_sync` + `catalog_sync` scenario). Independent peer seeding and multi-source block scheduling are now implemented: `have_blocks` range announcements/provider hints let cached peers serve blocks when the author is offline (`catalog_sync` verifies Carol downloads from Bob after Alice stops). Collection cache/pin policies and reconnect availability announcements are implemented (catalog pins API, DB-persisted pins, cache quota/prune for downloaded collections, provider hints rebuild on reconnect; extended `catalog_sync` scenario covers pinned retention and unpinned eviction). Failed-provider block failover, timeout-based background retry, content diagnostics, worker-pool control plane, and a Catalog Web UI tab are implemented; redesign-only validation script `scripts/validate-redesign.sh` covers catalog takedown/reshare/failover, worker directory controls/placement, and 150-post catalog burst without torrent slots. Content provider PEX (relayed provider hints with endpoints, `want_providers`/`providers`, auto-connect to hinted providers, `catalog_pex` scenario) is implemented. Local worker-pool auto-deployment is implemented (`scripts/peeria-worker-pool.py`, independent worker identities in the signed directory, catalog sync + placement-selected collection fetch + worker serving validated by `validation_workers.py`, included in `scripts/validate-redesign.sh`). Catalog post batching is implemented (pending signed entries persisted, 1s background sealing into batched segments up to 256 entries/~400 KiB, batched head announcements; burst validation 150 posts ~0.06s / ~2400 posts/s). Worker-pool supervisor auto-scaling and command provisioner protocol are implemented; primary exposes `GET /api/workers/autoscale-plan`; provider research/abstraction documented in [AUTOSCALING.md](AUTOSCALING.md). Folder sharing into bounded multi-file catalog collections is implemented (`POST /api/catalog/collections/folder` + Web UI action). Catalog social events (signed profile and reaction entries, UI rendering/reaction buttons) are implemented. Docker/Podman-compatible provider command and validation are implemented; Kubernetes Pod provider command + mock-kubectl validation, Hetzner Cloud VPS, DigitalOcean and Nomad HTTP API provider commands + mock-API validations are implemented; provisioner placement metadata (host/provider/asn/region) propagates into signed worker-directory failure domains, and repeatable `--provisioner-command` round-robins multi-provider worker pools with anti-affinity validation (`validation_provider_multiprovider.py`); credential env-file injection/reload rotation (atomic env-file updates audited by key name), JSONL audit logs and persisted UTC-day provision budgets are implemented and validated (`validation_provider_command.py`, `validation_provider_rotation.py`). Shared `common/catalog_client` engine (store + sync + sealing + collection publish + verified block fetch/serve behind callbacks) with two-client `test_catalog_client` is implemented and wired into desktop `CoreThread`/`AppController`/QML feed: catalog posts, profiles, reactions, reposts/attachments, signed collection sharing, gallery attachments and media fetching now use catalog/collections (`test_core_thread_catalog` validates daemon-thread signing/publish/seal). Desktop message attachments and profile publication now use signed catalog collections/profile entries, and Transfers lists catalog collections with cached progress/pinning (legacy desktop profile publication removed). Desktop manual-magnet/legacy transfer fallback and legacy profile/auto-share/torrent paths are retired (auto-share now publishes catalog collections/feed posts). Web UI is catalog-only (legacy Feed tab/composer and magnet/raw-transfer forms removed; profile publish via catalog; new `GET /api/catalog/collections` powers a Collections tab with pin/fetch). Server auto-share publishes signed catalog collections/feed posts with persisted folder/dedupe state, profile publication uses signed catalog profile entries (`profile_entry_id`), server message attachments publish/fetch catalog collections, and legacy direct-share/download/torrent-pin HTTP endpoints are removed. Server legacy post-descriptor/feed/mirror torrent paths are retired: `/api/posts`, `/api/posts/react`, `/api/feed`, `/api/media/<infohash>` and `/api/companion/mirror/{posts,media}` are removed, legacy post parsing/post-stats event protocol and own-device post-descriptor sync are deleted, and companion mirroring now uses parent-only catalog feed/collection sync with auto-pin/fetch, quota and persisted unpin exclusions (`GET /api/companion/mirror`, `POST /api/companion/mirror/unpin`). Server `backup-all`/contact auto-download is now catalog-native (auto-fetch/cache of selected contacts' referenced collections within cache quota, persisted per-contact prefs, legacy core auto-download disabled), and desktop `AppController` legacy post-descriptor signing/verification and post-stats event/file code is retired. The legacy Qt 6 Widgets desktop app (`desktop/`, target `p2pp_desktop`) and its old `.deb` scripts were removed; `CoreThread`/`contact_entry`/`p2pp_compat` now live under `desktop-qml/src`. Phase 7.8 M3 redesign-only resilience/scale validation is implemented and wired into `scripts/validate-redesign.sh`: multi-worker join/failure failover/drain/leave (`validation_worker_lifecycle.py`), cache-quota pressure and authored-collection protection (`validation_cache_pressure.py`), burst ingestion with follower sync (`validation_burst.py`), deterministic parser fuzzing (`test_catalog_fuzz`), API traversal/range/input validation (`validation_security.py`), companion mirror quota and revoked-device catalog sync rejection (`validation_companion_limits.py`), alongside origin-loss/peer-replication/PEX/provisioner/auto-scale validations. Link previews and platform video cards are implemented on desktop and Web UI for feed posts, reposts and messages, with cached OpenGraph/oEmbed/PeerTube metadata, strict SSRF guards, opt-out settings, optional `yt-dlp` resolution and browser fallback. Shared catalog audio/video now streams progressively before full collection download using on-demand priority block requests and HTTP Range serving (tokenized loopback media server on desktop; on-demand block wait/stream on the Node file route, with active-stream cache-prune protection). Server deployment policy is split: first primary on a host installs natively via systemd, secondary primaries and container-capable child-worker hosts are container-first with unique resources/preflight, and fresh cloud-init VPS child workers stay native with per-worker unit/data dirs and fail-fast port checks (`scripts/peeria-node-preflight.sh`, updated `install-peeria-node.sh`, hardening key/AllowUsers merge). The primary Peeria Node now embeds a persistent authenticated child-worker deployment controller (`/api/workers/providers|instances|deploy|jobs|scale|drain|remove|audit`, env-file-only provider credentials, built-in local provider, desired-state/audit persistence and daily provisioning budget) and the shared QML desktop app adds the **Child nodes** page/client for deploying, scaling, draining, removing and auditing child workers from the parent app; provider-created VPS workers inherit preparatory cloud-init SSH/user hardening and run as persistent hardened per-worker systemd units (`DynamicUser`, `StateDirectory`, `NoNewPrivileges`, `ProtectSystem=strict`, `ProtectHome`, `Restart=on-failure`) with per-worker API tokens injected only through mode-0600 `EnvironmentFile`s, returned to the controller, stored in mode-0600 controller state, sent via `X-Peeria-Token`, and never exposed through APIs/audit/logs; the controller and provider scripts also support per-worker tokens through local/Docker env mechanisms and background health reconciliation (`unreachable`/`ready`). Phase 6 polish and the optional companion UDP/DHT reachability + mobile parent tunnel reuse are complete. Next: Phase 8 Windows/macOS, Phase 9 Android and Phase 10 iOS. Legacy BitTorrent public-content interoperability Stage 1 (release artifact torrents/WebSeed metadata), Stage 2 (explicit public collection export/WebSeed on Peeria Node) and Stage 3 (BEP-52 v1/v2/hybrid public exports, BEP-53 selected-file magnets, explicit public-only WebSeed fallback verified against the signed manifest) are implemented; see [LEGACY_BITTORRENT.md](LEGACY_BITTORRENT.md). BitTorrent BEP hardening Stage 1 (BEP-44 CAS/errors, content `drop_blocks` eviction notices, BEP-43 read-only DHT), Stage 2 connectivity (BEP-32/45 dual-stack DHT/peer transport, BEP-46 IPv6/multi-address identity records, opt-in BEP-29 uTP over vendored libutp with TCP fallback, BEP-55 holepunch), Stage 3 interop/scale (BEP-52 v2/hybrid public export, BEP-53 selected-file magnets, public-only fallback fetch, BEP-40 canonical peer priority) and cleanup (PEX advertisement/PLAN reconciliation) are implemented; see [BEP_INTEROP.md](BEP_INTEROP.md).

**Phase 7.9 (Peer policies, local search, hashtags & open hashtag channels): IMPLEMENTED (0.5.0; expanded in 0.6.0 with moderation/post overlays, curated channels, channel blocks, push and privacy-preserving retrieval)** — audience algebra and policy defaults (messages Following, comments Anyone), signed `peeria-follow-v1`/`peeria-unfollow-v1` records with monotonic sequences and revocation filtering, message request allow/decline/block flows with independent Allow conversation/Block lists, proof-backed immediate comment audience enforcement and per-post comment policies, shared Unicode hashtag canonicalization and signed discoverability metadata, SQLite FTS5 local search across posts/comments/collections/tags plus opt-in local message search, dedicated post detail, private open-hashtag channel subscriptions synced only via own-device state, Channels page with include-in-main-feed/mute controls, peer `WantChannel`/`ChannelPosts`/`WantEntry`/`Entry` catalog sync, Node relay ingestion/query/subscription APIs, signed-entry verification/dedupe/quotas, and desktop/Android/Web UI parity. Post-0.5.0 additions: signed moderation grant/revoke/action records with delegation proofs, catalog-sync exchange, Node `/api/moderation` APIs and desktop/Web post-detail controls; channel unread/new state, per-channel cache retention/default, source/cache status, own-device sync of channel metadata and desktop/Node cache pruning. Post-0.5.0 post metadata overlays: author-signed `peeria-post-update-v1`/`peeria-post-retract-v1` records, `post_overlays` store/enforcement/reindexing, feed/search/channel exclusion, `WantPostOverlay`/`PostOverlay` sync, Node update/retract/overlay APIs and desktop/Web post-detail controls; per-source channel status/cursor tracking (relay/peer status, errors, fetched/new counts, newest/older cursors, last sync/OK), synced across own devices and shown as Channels page source rows; curated/owned channel manifests (`peeria-channel-manifest-v1`, owner/title/description/rules/moderators/seq) stored in `channel_manifests`, synced via `WantChannelManifest`/`ChannelManifests`, exposed by Node `/api/channels/manifest` + `/api/channels/<tag>/manifest` and desktop Channels manifest list/publish dialog; channel-scoped moderation actions (`peeria-channel-action-v1`: hide/unhide post, ban/unban author) with embedded manifest proof, current-manifest revocation checks, `channel_actions` latest-state channel filtering, `WantChannelActions`/`ChannelActions` sync, Node `/api/channels/<tag>/action` + `/actions` and desktop channel moderation controls/restore list; unified moderation audit (`listModerationAudit`, Node `/api/moderation/audit`, Web/Settings audit views); private identity-signed channel tag/author block records (`peeria-channel-block-v1`, `channel_blocks`, own-device encrypted sync, viewer-scoped channel query filtering, Node `/api/channels/block|unblock|blocks` and desktop/Web controls); opt-in channel push updates (`WantChannelPush`/`CancelChannelPush`/`ChannelUpdate`, `channel_push_subscribers`, verified discoverability import, desktop/Node `push` subscription flag and publish/ingest broadcasts); privacy-preserving retrieval (Node server-side `/api/channels/fetch-relay` with optional relay token and SOCKS5/HTTP proxy config, desktop relay proxy setting, relay fetch source cursor/status updates for subscription sync, blocked-author filtering across channel/fetch/feed/search results). Designs remain in [PEER_POLICIES.md](PEER_POLICIES.md) and [SEARCH_CHANNELS.md](SEARCH_CHANNELS.md); future layers (curated/owned channels, delegated channel moderation, privacy-preserving retrieval) are noted there.

### Peer relations, message and comment policy model (0.5.0)

The relation model is shared across desktop/Android (`AppController`/`common/peer_policy`), Peeria Node and the Web UI, and is backed by signed follow records rather than a published contact graph:

- **Relation sets for user X:** Followers = peers who added X as a contact (`P → X`), Following = peers X added as a contact (`X → P`), Friends = Followers ∩ Following. Adding a contact is a one-way follow and never auto-adds the reverse contact. Removal unfollows. Selecting Followers + Following means their union; Friends is exclusive in an audience selector (validation rejects `friends` combined with `followers`/`following`). Node exposes the live sets through `GET /api/relations`, contact flags, and desktop/People/Post-detail relation labels.
- **Signed relation records:** `peeria-follow-v1`/`peeria-unfollow-v1` signed envelopes carry follower, followee, action, monotonic per-pair sequence and issued timestamp. Clients/Node keep the latest record per `(follower, followee)`, reject lower-sequence stale proofs, send follow/unfollow records when contacts are added/removed and migrate existing contacts on startup/connect. Revocation hides previously accepted comments whose proof relied on the withdrawn follow.
- **Directional feed/subscription semantics:** incoming catalog `Hello`/`HeadUpdate` feed announcements are accepted only from peers the local identity follows (or its own identity); a non-followed peer cannot push its feed by adding us. A followed peer may relay public signed feeds it holds for contextual visibility/post-swarm resolution. A follower pulls missing segments from the followee, a followee announces its own head to its followers (and own devices), and mutual follows form the normal bidirectional contact feed. Non-contact posts remain visible in context when shared/reposted by a followed contact.
- **Audience policy algebra and defaults:** one audience structure supports Anyone (clears narrower sets), Nobody (empty automatic set), Followers, Following, Followers + Following (union), and Friends (intersection, exclusive). Defaults: messages = Following, comments = Anyone. Evaluation is `anyone OR selected follower/following/friend match OR explicit allowlist (messages only)`. Legacy posts without a signed `comment_policy` default to Anyone.
- **Message semantics:** direct messages are allowed by the audience policy or the independent per-peer **Allow conversation** list (not contacts/friends). Message requests are always enabled for valid non-blocked senders, including under Nobody; requests are unobtrusive and reviewable. Accept/Allow adds to Allow conversation only; Decline hides the request without blocking future messages; Block is the explicit condition that suppresses future requests/messages. Policies, allowlist/decline/block state sync privately across own devices.
- **Comment semantics:** the effective comment audience is selected at publish time (account default + per-post override) and signed into the post `extra` alongside hashtags/discoverability. Comments are enforced immediately, with no pending-approval queue: OP is always allowed; restricted policies require signed relation proofs in the signed comment activity (`followers`: commenter→OP; `following`: OP→commenter; `friends`: both; Nobody rejects non-OP; Anyone/legacy requires none). Invalid/unauthorized/stale-proof comments are rejected/ignored and hidden; disallowed users can repost the post with their own comment as a separate signed post. `common/peer_policy` exposes reserved moderation/delegation/ban overlay hooks (`ModerationHooks`: hidden activity ids, banned authors, delegated moderators) that apply after proof verification; user-level block lists suppress comments/messages/requests today.
- **Migration/fallback:** existing contacts become Following and exchange signed follow records; existing non-contact threads appear as requests until accepted; old peers/posts without signed policy/proof data fall back permissively while new clients enforce all verifiable signed policy data.
- **Moderation/delegation/ban overlay (post-0.5.0 implemented slice):** `common/moderation.*` defines signed grant, revoke and action envelopes (`hide_comment`, `unhide_comment`, `ban_author`, `unban_author`) with embedded delegation proofs, scope/expiry/revocation checks. Catalog store persists and enforces overlays across listing, validation and FTS search; catalog sync adds `WantModeration`/`Moderation`; Node exposes `/api/moderation` endpoints; desktop/Web post detail exposes OP Hide/Ban controls; `test_moderation` and `test_moderation_api` cover the matrix. Post-0.5.0 completion: desktop moderation history with restore/unban, active delegated-moderator list/revoke and delegate-moderator field; signed `peeria-user-ban-v1` user-level ban records stored/enforced in `user_bans` (all/comments/messages scopes) and created by Node/desktop block actions with `GET /api/moderation/bans`; own-device peer-policy sync re-creates matching signed records; owner-scoped catalog-sync `WantUserBans`/`UserBans` transport, post-moderation inclusion and block/unblock broadcast; delegation grants included in moderation sync, embedded grant proofs persisted on action receipt, and post-scoped grant/revoke broadcasts from Node/desktop. Future: broader moderation audit views and channel moderation.

**Next product direction — Identity anchoring, recovery and infrastructure modes (design; desktop BYO/UI + first recovery slice implemented):**

Peeria is organized around one user `identity_id` and the choice of what that identity is linked to, not around UI density or server location. The two infrastructure types are orthogonal to the persisted **Normal / Expert** UI-complexity mode:

- **My devices — Device-held identity (`identity_anchor=devices`):** the root identity lives on one of the user's devices; other devices link as delegated devices of the same identity. No dedicated server is required. Multiple devices are supported and sync via encrypted own-device state sync through P2P/LAN/companion relay when available. A server may optionally serve as companion/relay/backup/worker infrastructure without holding root authority unless the user explicitly migrates the anchor.
- **A dedicated server — Server-held identity (`identity_anchor=server`):** the root identity, data and controller live on an always-on Peeria Node server (VPS, NAS, home lab or office host). Desktop/mobile apps link to that server as delegated devices of the same identity. **"Primary" describes node functionality (controller/coordinator role), not the identity-anchor option.** The first-run question ("What should your identity be linked to?") should present both choices with concise pros/cons covering cost, offline availability, multi-device sync, recovery, trust/encryption and worker infrastructure so users choose a long-term strategy, not only a current-device setup.

**Deployment and onboarding:** installing a server node with a fresh identity remains a headless operation using the standalone script locally on the VM, over SSH or via cloud-init/automation, independent of any app eventually running there. The app must never silently create a second unrelated identity when it already has one: first-run onboarding either creates a device-held identity or links/pairs the app as a delegated device of an existing/new server-held identity; explicit migration flows cover moving a device-held identity to a server (encrypted backup/state transfer + device re-enrollment) or back. Normal/Expert mode stays a persisted UI preference and does not define where identity lives.

**Loss recovery, rotation and at-rest protection:**
- **Device-held loss/seizure:** losing, seizing or wiping any one device (including the root-holding device) must not stop the remaining devices; they continue operating under the same identity. The lost device is treated as adversary-controlled: revoke its certificate, rotate device/root keys immediately, reissue remaining device certificates, restore full identity/state to a replacement device from the other device(s) and encrypted recovery backup/shares, and keep root authority recoverable without depending on the lost device. Design must account for border device seizures (minimal long-lived plaintext secrets, remote revocation, no need for data from the seized device).
- **Server-held loss/seizure/outage:** if the only dedicated server is lost, the user's network falls back to device-held mode with the same `identity_id`: connected devices keep operating, coordinate recovery through device directory/root chain/witnesses (no split-brain fork), and promote an authorized device to root authority using recovery material from connected devices or a backup server in another threat domain. Identity-critical operational data — root/identity keys, root chain/witnesses, device directory, contacts/profile, own feed/collection manifests, mailbox/outbox, controller/catalog state and required config — must be easily restorable from that separate-threat-domain backup server and/or connected devices; large content blobs can be re-fetched from peers. Backup copies are authenticated and encrypted; a backup server cannot read secrets or impersonate the identity.
- **Immediate emergency key rotation (anti store-and-decrypt):** any lost/seized/suspected-compromised device or server triggers immediate revocation and key rotation rather than waiting for scheduled renewal: rotate affected device keys and the root generation early (dual-signed rotation chain, new certs for remaining devices, updated directory/contacts/companions), rotate API tokens/companion grants/session/transport keys, and re-wrap/re-encrypt critical state/backups under new keys. If the root key was on the lost device/server, recover through pre-authorized recovery shares/encrypted backups on remaining devices or the separate-threat-domain backup; if continuity is questionable, warn contacts and treat the old root as untrusted. Future at-rest/E2E content encryption must use epoch/ratcheted keys with forward secrecy and immediate rekeying so post-loss ciphertext cannot be decrypted with recovered old keys; old keys are retired/erased where possible and long-lived plaintext retention minimized.
- **Server at-rest encryption:** all server-held data (identity/root/device keys, databases, logs, messages, catalogs, cached content) must eventually be encrypted at rest by Peeria itself, not relying on VPS provider disk encryption or VM isolation (providers may omit it and virtualization exploits can bypass it). Full content secrecy is not the primary goal yet, so complete server at-rest encryption is planned together with future end-to-end encryption/key management; identity/controller recovery material and backups must already be encrypted with user-held secrets and separated across threat domains.

**Implemented so far / implementation gap:** the shared QML desktop app has the `Servers` BYO-VM wizard (`qml/pages/DeployPage.qml`, `ByoVmClient`, `scripts/peeria-byo-vm.py`) with VM address/username/key-or-one-time-password input, OS/arch/sudo/existing-Peeria preflight, hardening-first password bootstrap (transient password never persisted/logged), native-first/container-fallback server-node installation or hardened worker bootstrap, health verification, `/api/workers/byo` worker adoption/detach-only removal, and persisted Normal/Expert UI modes gating child-node controller details, overrides, raw endpoints/ports/paths, diagnostics/storage stats and recent logs. The BYO page is relabeled as independent **Server infrastructure** (server node has its own identity and does not replace the app identity), and `app_preferences.json` now stores a separate `identity_anchor` (`devices` default / `server`) reported in Settings. First recovery slice implemented: `peeria-identity-recovery-v1` core export/import; signed `peeria-recovery-bundle-v1` manifest (`/api/identity/recovery/export|verify`) with root chain and device directory; offline restore via `scripts/peeria-recovery.py restore-bundle`; encrypted backup sharing with trusted contacts (`backup_share` signed envelopes, `/shares`, `/received`); signed compromise alerts from backup holders (`backup_compromise`, `/alerts`, `/alerts/ack`); and owner-initiated emergency lost-device revocation + immediate root rotation (`/api/devices/emergency-rotate`; serial optional for restored-server/backup-compromise rotation). First-run onboarding slice implemented: fresh installs hold core startup until `OnboardingPage.qml` records an explicit identity-anchor choice; **My devices** starts the local core, while **A dedicated server** can link an existing server via `peeria-device-pair.py pair` (token via child env only) or provision a new BYO VM server through the SSH helper and then auto-pair, writing `device.seed`/`device_cert.json`/`root_chain.json` (no local root seed), saving controller connection and starting core in delegated mode sharing server's `identity_id`; existing installs stay device-held. A linked delegated device restores profile/contacts/messages/read state/catalog feed via encrypted own-device + catalog sync, and in server-held mode the desktop app automatically discovers the primary P2P endpoint from `/api/state` (`p2p_host`/`p2p_port` or env overrides) and reconnects its delegated core so repository/state sync works without manual peer configuration; Settings reports sync status. Own-device recovery shares implemented: the primary seals identity+root seeds to each active linked device's certificate encryption key in a root-signed `peeria-own-device-share-v1` manifest and sends it automatically over P2P (`own_share`) when the device connects (also `/api/identity/recovery/device-share` and `peeria-recovery.py export-device-share`); delegated devices verify and store ciphertext in mode-0600 `own_recovery_share.json`. `peeria-recovery.py promote-device` opens the share with the local device key, backs up delegated credentials, writes primary seeds/chain/directory, switches desktop anchor metadata to `devices`, and starts the same identity/root as a device-held primary (server-loss fallback), after which serial-less emergency rotation retires the old server root. Offsite encrypted backup vault replication implemented: exported/shared recovery bundles are cached as ciphertext and automatically replicated to configured backup-vault nodes (`/api/identity/backup/replicas/targets|push`, `/api/backup/vault/store|backups`, helper `add-replica`/`list-replicas`/`push-replica`/`remove-replica`/`fetch-vault`) with token redaction, root-manifest validation, scheduled retry after failures and offline restore from the newest replicated root generation. Automatic emergency rotation trigger implemented: persisted `auto_rotate_on_compromise` setting (off by default; `/api/settings`, state and Web UI) makes a root-holding primary immediately rotate root and acknowledge alerts when a trusted holder sends a signed `backup_compromise` notification. Desktop app-side encrypted own-device sync implemented (`OwnDeviceSyncCodec`, `CoreThread::openDeviceSealed`, verified signed directory storage, chunked sealed state apply/send, persisted messages/read state, contact-removal tombstones, reconnect/echo handling; unit + offscreen primary/desktop integration tests). Explicit standalone↔server identity migration implemented: offline `export-local-bundle` (local primary directory construction + signed encrypted bundle), `restore-bundle --force` with `.pre-restore.bak` backups and anchor preference updates, `migrate-to-server` delegated re-enrollment/profile transfer/state sync and prefs switch, and reverse `migrate-to-device` plus serial-less emergency rotation to retire the old server root (`test_identity_migration`). Encrypted operational-state snapshot replication implemented (`peeria-state-snapshot-v1`: root-signed manifest, Argon2id+XSalsa20-Poly1305 ciphertext, profile/contacts/messages/read-state/endorsements/catalog feed+collections+pins+pending/controller/mailbox/workers/contact directories; cached mode-0600, auto-replicated and retried through the vault targets, verified/stored ciphertext-only, fetched via `fetch-vault-state` and applied via `import-state` into a replacement primary; covered in `test_recovery_workflow`). Signed post comments/replies landed in 0.2.0 and were superseded in 0.3.0 by the accepted strict post-swarm distribution model: comments, replies, content reactions and post-quality assessments are now signed post-scoped activity records (`post_activity` catalog frames, separate store table, `/api/catalog/activity`, updated comments/reactions APIs, desktop/Web UI with contact highlighting) exchanged only between peers holding the post and excluded from author feeds. Shares reference a locally held original post with a signed `referenced_author` hint; contacts resolve the original signed feed/collection metadata from the sharer without duplicating content. Initial retention hooks fetch and pin original post media on comment/share/content reaction and make present blocks seedable; the accepted full distribution/retention model (author/share tiers, separate content reactions vs post-quality assessments, availability floors, quotas/opt-outs, per-post/per-author overrides, cumulative owned-device/server policy and placement) is documented in `RETENTION.md`. The retention evaluation engine (`common/retention.{h,cpp}`) now provides editable default tiers, engagement/reaction/assessment/availability logic and per-post/per-author overrides; Node exposes persisted policy/override APIs (`GET /api/retention`, `POST /api/retention/policy|override`, mode-0600 `retention_policy.json`), an explainable `GET /api/retention/plan` with `POST /api/retention/run` and periodic maintenance applying expiry/`stop_seeding` eviction, priority-aware quota pruning (protected/manual pins preserved) and throttled quota-aware auto-fetch for retained/protected missing media; availability observation supports configurable freshness, jitter, hysteresis grace and complete/partial replica counts; retention policy/overrides sync through encrypted own-device state with monotonic timestamps across Node/desktop (`test_retention_sync`); auto-fetch hooks honor policy flags/overrides (`test_retention_policy`, `test_retention_api`, `test_post_activity_swarm`). Integration coverage: `test_comments_workflow`, `test_post_activity_swarm`, `test_share_reference`; application version bumped to 0.3.0 (`VERSION`, CMake/package metadata, `CHANGELOG.md` semantic versioning policy). Local-first AI assistance implemented on the shared core, Peeria Node/Web UI and desktop/Android Qt Quick UI (off-by-default OpenAI-compatible local/consented-remote provider config, streaming post/comment/draft-reply actions, labeled draft dialog, browser-local Web and device-local mode-0600 desktop/Android AI chat with explicit conversation excerpt attachment and manual insert-before-send, selected-message/contact context attachments, an optional clearly labeled ongoing comment-thread AI conversation with bounded browser/device-local per-post history and draft-only insertion into the comment composer, and opt-in encrypted own-device sync of non-secret AI settings and bounded histories through the existing own-device channel with API keys always excluded, context/key/redaction/rate-limit/sync tests); local AI provider presets and configurable temperature/top_p/custom system instructions/max history are implemented and synced, and opt-in server-hosted provider relay for linked own devices is implemented; future provider-specific enhancements remain possible, design documented in `AI.md`. Optional Node key-file at-rest encryption implemented (`seed_key_file`/`--seed-key-file`/`PEERIA_SEED_KEY_FILE`): `identity.seed`/`root.seed`/`device.seed` are stored as mode-0600 `*.seed.enc` (XSalsa20-Poly1305, BLAKE2b key derivation from a key file kept outside the data directory, e.g. a systemd credential), and sensitive operational files (`messages.log`/rotation, `ai_config.json`, `ai_sync_state.json`, `backup_replica_targets.json`, `worker_controller.json`, `workers.json`) use mode-0600 `PEF1` blobs with a distinct domain context; legacy plaintext files migrate automatically, missing/wrong/corrupted keys fail closed, recovery/own-device shares/root rotation/state snapshots use encrypted state transparently, the key path is blocked from local import/message attachment APIs, and `/api/state` reports `seed_at_rest` (`test_seed_at_rest`, `test_seed_at_rest_api`, `test_node_file_at_rest`, `test_node_file_at_rest_api`, encrypted-owner `test_recovery_workflow`). Comment retraction now also purges locally unreferenced commenter-owned attachment collections and their internal sanitized sources (retaining collections referenced by comments/messages/pins/exports and honoring `delete_attachments:false`). Optional explicit AI attachment context is implemented: shared `commentAttachmentContext` formats bounded attachment metadata (name/kind/MIME/size/alt captions only, never file bytes); Node `/api/ai/chat` accepts opt-in `include_comment_attachments` (default false) for comment/discussion tasks and explicit chat-with-comments; Node Web AI thread/chat and desktop/Android `AiThreadDialog`/`AiDraftDialog` expose default-off toggles wired through `AppController::loadAiPostContext`. Comment-only attachment retention/cleanup is implemented: live comment-only collections are classified and evaluated separately (`comment_attachment_retention_seconds`/`comment_attachment_priority`, owned copies protected, cached remote copies explicit-load-only and low priority with cache TTL), owned-device retention inventories report `comment_only_collection_ids`, and dry-run-by-default cleanup removes older unreferenced collections/orphan sanitized sources via `/api/catalog/collections/cleanup` and `CatalogClient::cleanupLocalCollections` (Node Web UI exposes preview/confirm). CI hardening added `scripts/run-sanitizer-tests.sh` and a `sanitize-linux` job (ASan+UBSan with leak detection over unit/sanitizer/fuzz targets including `test_catalog_fuzz` post-activity/comment/media coverage), `test_locale_json` (custom comma-decimal C++ global locale plus comma `LC_NUMERIC` parse/serialize/AI-JSON regression coverage; CI generates `de_DE.UTF-8`/`bg_BG.UTF-8` and runs a locale batch with `PEERIA_REQUIRE_COMMA_LOCALE=1`), and fixed `json::parse` to use the classic locale instead of locale-sensitive `std::strtod`. Remaining next work: full tiered retention-policy engine and encrypted own-device policy/inventory sync/placement (RETENTION.md next milestones), full remote-primary API client mode for repository mutations without a local core, coordinated multi-device promotion/server-loss detection for other triggers, and full self-managed at-rest/E2E encryption of databases/logs/messages/catalogs/cached content beyond the seed-file slice (see `IDENTITY.md` §8.5).

**Integration verification:**
- MSE/PE initiator test (`test_mse_initiator` + `run_mse_test.sh`): **PASS** — full MSE key exchange → BT handshake → ext handshake → BEP-9 metadata fetch → piece download works end-to-end.
- Two-daemon sharing test (`test_sharing` + `run_sharing_test.sh`): **PASS** — torrent creation, magnet exchange, DHT/direct connect, BT handshake, peer connection, file transfer.
- `test_bep46`: BEP‑44 official test vectors, signed put/get, wire lookup. **PASS**
- `test_msg`: two‑process LAN discovery, contact chat and torrent auto‑download. **PASS**
- `test_peeria_models`: Torrent/Contact/Feed/Conversation models roles, updates and refresh preservation. **PASS**
- External BT clients (BitComet, Deluge, libtorrent, µTorrent): connect, exchange ext handshake, metadata and pieces.

---

## Decisions

| Decision | Choice |
|----------|--------|
| BEP-44 approach | Fork `jech/dht`, add BEP-44 natively (Option B) |
| Persistence | SQLite (bundled amalgamation) |
| GUI | **Qt 6 Quick/QML everywhere** (Linux/Windows/macOS desktop, Android, iOS) — shared QML module over the C core; legacy Qt 6 Widgets app retired |
| Headless server | **Peeria Node** (`p2ppd`): same core, config + CLI + JSON HTTP API (WebSocket/SSE planned) + embedded Web UI; backup‑all mode |
| Brand | **Peeria** — *"Your people. Your media. Your network — nobody else's."* (repo name stays `p2pp`) |
| Network catalog/content redesign | Phase 7.8 clean-slate: signed feed segments + SQLite catalog, multi-file Merkle collections/swarms, ephemeral bounded sessions, worker pools with delegated serve-only certs, failure-domain placement; no legacy post/torrent compatibility; see [CATALOG.md](CATALOG.md) |
| Build system | CMake |
| Crypto | libsodium (Ed25519 + SHA-256, crypto_kdf, crypto_kx, crypto_generichash, crypto_secretbox, crypto_pwhash) + OpenSSL (SHA-1 for BT, BN for DH); Phase 7.6 introduces algorithm-tagged keys/signatures for future algorithm agility |
| Multi-device identity | Stable `identity_id` = genesis root key; root generations rotate (default 5y) and sign time-limited per-device certs (≤2y); encrypted recovery backup on primary; peer-witnessed rotation chains; stable-identity endorsements with claims (Phase 7.6, [IDENTITY.md](IDENTITY.md)) |
| Identity anchoring | **My devices — device-held identity** vs **A dedicated server — server-held identity**; same `identity_id` across devices, separate from Normal/Expert UI mode; headless server scripts deploy node roles independent of app identity; loss/seizure triggers immediate emergency key rotation, recovery from other devices/separate-threat-domain backup, device-held fallback on server loss, and future self-managed at-rest/E2E encryption ([IDENTITY.md](IDENTITY.md) §8) |
| Event loop | epoll (Linux, fd-indexed, level-triggered), poll fallback |
| Threading | C event loop in worker thread (QThread / pthread) |
| Author auth | BEP-44/46 + Ed25519 key hierarchy + TOFU trust |
| Tor | External subprocess + SOCKS5 + libcurl (bootstrap discovery only) |
| UPnP / NAT-PMP | System libminiupnpc (compat shim for v17 vs v21 API) |
| Network | Forced MSE/PE, port randomization, random node ID via libsodium (BEP-42-style prefix with zero IP; not bound to external IP discovery), optional BEP-43 read-only DHT, dual-stack IPv4/IPv6 DHT and peer transport |

---

## Project Structure

```
p2pp/                               (Peeria — repository name kept)
├── CMakeLists.txt
├── README.md                       (Peeria description & quick start)
├── BRANDING.md                     (brand identity, tagline, messaging, naming)
├── PLAN.md                         (this plan)
├── IDENTITY.md                     (Phase 7.6 design: multi-device keys, rotation, witnesses, endorsements)
├── CATALOG.md                      (Phase 7.8 redesign: catalog/feeds, collections, worker pool, threat model)
├── AUTOSCALING.md                  (VPS/K8s/container provisioning research & provider abstraction)
├── common/                         (shared C++ catalog library: signing, feed segments, collections, SQLite store, placement)
├── INSTALL.md
├── cmake/
│   └── dependencies.cmake
├── core/
│   ├── CMakeLists.txt
│   ├── include/p2pp/
│   │   ├── daemon.h
│   │   ├── event_loop.h
│   │   ├── bt_wire.h
│   │   ├── bt_metadata.h
│   │   ├── bt_pieces.h
│   │   ├── bt_create.h
│   │   ├── bep44.h
│   │   ├── bencode.h
│   │   ├── store.h
│   │   ├── auth.h
│   │   ├── trust.h
│   │   ├── bootstrap.h
│   │   ├── tor_bootstrap.h
│   │   ├── anti_censor.h
│   │   ├── peer_manager.h
│   │   ├── rate_limit.h
│   │   ├── pex.h
│   │   ├── local_disc.h
│   │   ├── upnp.h
│   │   ├── mse.h
│   │   └── log.h
│   └── src/
│       ├── daemon.c
│       ├── event_loop.c
│       ├── dht_fork/
│       │   ├── dht.c
│       │   ├── dht.h
│       │   └── bep44.c
│       ├── bt_wire.c
│       ├── bt_metadata.c
│       ├── bt_pieces.c
│       ├── bt_create.c
│       ├── bt_tracker.c
│       ├── bep44.c
│       ├── bep46.c
│       ├── bencode.c
│       ├── peer.c
│       ├── peer_manager.c
│       ├── pex.c
│       ├── rate_limit.c
│       ├── store.c
│       ├── auth.c
│       ├── trust.c
│       ├── revocation.c
│       ├── bootstrap.c
│       ├── tor_bootstrap.c
│       ├── anti_censor.c
│       ├── local_disc.c
│       ├── upnp.c
│       ├── mse.c
│       └── log.c
├── desktop-qml/                   (Peeria Qt 6 Quick/QML desktop app — target peeria_desktop)
│   ├── CMakeLists.txt
│   ├── peeria.desktop
│   ├── peeria.svg
│   └── src/
│       ├── core_thread.{cpp,h}    (shared daemon/catalog worker thread)
│       ├── contact_entry.h
│       ├── p2pp_compat.h          (extern "C" wrapper)
│       ├── main.cpp
│       ├── app_controller.{cpp,h}
│       ├── torrent_model.{cpp,h}
│       ├── contact_model.{cpp,h}
│       ├── feed_model.{cpp,h}
│       ├── conversation_model.{cpp,h}
│       ├── theme.h                (design tokens exposed to QML)
│       └── peeria_util.h
├── qml/                           shared Qt Quick/QML UI module:
│   ├── Main.qml                   adaptive shell (desktop rail / compact bottom tabs)
│   ├── components/                Icon, AppButton, AppTextField, Toggle, Avatar,
│   │                              EmptyState, NavItem, Toast, PageHeader,
│   │                              MediaView, MediaThumb, ImageViewer, VideoPlayer, AudioPlayer
│   ├── dialogs/                   ShareDialog, AddDownloadDialog, ContactDialog
│   └── pages/                     FeedPage, MessagesPage, PeoplePage,
│                                  TransfersPage, ProfilePage, SettingsPage
├── server/                        Peeria Node headless server (p2ppd)
│   ├── CMakeLists.txt             embeds web/index.html into the binary
│   ├── README.md                  Docker/VM deployment, CLI, HTTP API reference
│   ├── web/index.html             embedded dark Web UI (single page, no dependencies)
│   └── src/                       main, config, json, node, companion (OpenSSH gateway/pairing/control), mailbox (encrypted offline queue), http_server, api
├── Dockerfile                     multi-stage Peeria Node image (Ubuntu 24.04, non-root, healthcheck)
├── docker-compose.yml             VM deployment example (ports 8787/6881, /data + /shared)
├── docker-compose.companion.yml   optional companion SSH gateway compose override (2222/16881)
├── scripts/                       install/release tooling:
│   ├── install-peeria-node.sh     sudo installer (Docker/Compose, config/env, optional companion, firewall)
│   ├── package-peeria-desktop.sh  Linux desktop .deb packaging
│   ├── package-peeria-node.sh     Linux server .deb + .tar.gz packaging
│   ├── release.sh                 local release builder (+ optional Docker/gh upload)
│   ├── run-multi-peer-tests.sh    developer entry point for the multi-peer testbed
│   ├── peeria-companion.py        parent CLI: pairing, status, tunnel/control forward, heartbeat, mailbox, devices/revoke, device-dir v2 control
│   ├── peeria-device-pair.py      link a new delegated device via one-time pairing code (writes device seed/cert/root chain)
│   └── README.md                  install/release instructions & platform formats
├── .github/workflows/release.yml  tag-triggered CI release (Linux desktop/Node, AppImage, Flatpak, signed Android APK/AAB, checksums + Docker Hub push)
├── .github/workflows/ci.yml       push/PR CI: build + unit/API/multi-peer tests
├── android/                       Qt 6 Quick Android target, package template and build notes (Phase 9 in progress)
├── third_party/
│   ├── sqlite3/
│   │   ├── sqlite3.c
│   │   └── sqlite3.h
│   └── miniupnpc/                 (include/ + src/, bundled compat)
└── tests/
    ├── CMakeLists.txt
    ├── test_bencode.c
    ├── test_phase2.c              (BT wire, MSE, pex, pieces, create)
    ├── test_phase3.c              (metadata, magnet, bep44, auth, trust)
    ├── test_phase4.c              (peer mgr, rate limit, store, mDNS)
    ├── test_sharing.c             (seeder/downloader integration harness)
    ├── test_mse_initiator.c       (MSE/PE client simulator)
    ├── test_actions.c             (daemon action-queue wrap/concurrency regression)
    ├── run_sharing_test.sh
    ├── run_mse_test.sh
    ├── run_node_api_test.sh       (single-node API/persistence smoke test)
    ├── run_multi_peer_test.sh     (multi-peer test wrapper)
    └── multi_peer/                (harness.py, run.py, README.md — headless multi-peer testbed)
```

---

## Core Library API

```c
// daemon.h — Public API (implemented)

// Lifecycle
p2pp_config_t* p2pp_config_default(void);
p2pp_daemon_t* p2pp_daemon_create(const p2pp_config_t *config);
void           p2pp_daemon_destroy(p2pp_daemon_t *d);
int            p2pp_daemon_run(p2pp_daemon_t *d);     // blocks until stop
void           p2pp_daemon_stop(p2pp_daemon_t *d);

// Publishing (with author signing)
int  p2pp_publish(p2pp_daemon_t *d, const char *path,
                  const p2pp_identity_t *author,
                  char *magnet_out, size_t magnet_len);

// Torrents
int p2pp_torrent_create(p2pp_daemon_t *d, const char *filepath,
                        const char *name, char *magnet_out, size_t magnet_len);
int p2pp_torrent_seed(p2pp_daemon_t *d, const char *magnet,
                      const char *data_dir, p2pp_progress_cb *cb, void *ud);

// Downloading
int  p2pp_download(p2pp_daemon_t *d, const char *magnet,
                   p2pp_progress_cb *cb, void *ud);

// Text messaging via BEP-44 mutable items
int  p2pp_send_message(p2pp_daemon_t *d, const uint8_t recipient_pk[32],
                       const char *msg, size_t msg_len);
int  p2pp_get_messages(p2pp_daemon_t *d, const uint8_t sender_pk[32],
                       p2pp_message_cb *cb, void *ud);

// Trust management
int  p2pp_trust_author(p2pp_daemon_t *d, const uint8_t pk[32], const char *name);
int  p2pp_block_author(p2pp_daemon_t *d, const uint8_t pk[32]);

// Identity management
p2pp_identity_t* p2pp_identity_create(void);
p2pp_identity_t* p2pp_identity_load(const char *path, const char *password);
int  p2pp_identity_save(const p2pp_identity_t *id, const char *path,
                        const char *password);
void p2pp_identity_destroy(p2pp_identity_t *id);
const uint8_t *p2pp_identity_get_pk(const p2pp_identity_t *id);

// Contacts
int p2pp_daemon_add_contact(p2pp_daemon_t *d, const uint8_t pk[32], const char *name);
int p2pp_daemon_remove_contact(p2pp_daemon_t *d, const uint8_t pk[32]);
int p2pp_daemon_list_contacts(p2pp_daemon_t *d, p2pp_contact_t *contacts,
                              int max_count, int *out_count);

// Profile (BEP-46 publication)
int p2pp_daemon_publish_profile(p2pp_daemon_t *d, uint64_t seq,
                                char *magnet_out, size_t magnet_len);
const char *p2pp_daemon_get_profile_name(const p2pp_daemon_t *d);
int  p2pp_daemon_set_profile_name(p2pp_daemon_t *d, const char *name);

// Peer / networking control
int  p2pp_connect_peer(p2pp_daemon_t *d, const char *ip, uint16_t port,
                       const uint8_t infohash[20]);
int  p2pp_set_mse_enabled(p2pp_daemon_t *d, int enabled);
int  p2pp_get_peer_count(p2pp_daemon_t *d);
const uint8_t *p2pp_daemon_get_identity_pk(const p2pp_daemon_t *d);
int  p2pp_daemon_regenerate_identity(p2pp_daemon_t *d);

// Cross-thread / event plumbing
int  p2pp_daemon_post(p2pp_daemon_t *d, void (*fn)(void *), void *userdata);
void p2pp_daemon_set_event_cb(p2pp_daemon_t *d, p2pp_event_cb cb, void *userdata);

// Events (emitted asynchronously)
//   P2PP_EVENT_PEER_CONNECTED / PEER_DISCONNECTED
//   P2PP_EVENT_DOWNLOAD_COMPLETE / DOWNLOAD_PROGRESS
//   P2PP_EVENT_MESSAGE_RECEIVED
//   P2PP_EVENT_SEEDING_STATS / DHT_STATS / ERROR
```

### Threading model

- The C event loop lives in a dedicated worker thread (wrapped by `CoreThread` in the desktop app or a plain pthread).
- The daemon posts work across threads via `p2pp_daemon_post()` (pipe wakeup + action ring buffer).
- Events are emitted with `p2pp_event_t` structures for the GUI layer.

---

## Cryptographic Author Authentication

### Protocol

```
PUBLISH:
  1. Compute SHA-256 hash of each file
  2. Create torrent, obtain infohash H
  3. Sign: sig = Ed25519_sign("p2pp-v1:" || H || seq, author_sk)
  4. Store (H, sig, author_pk) as BEP-44 mutable item under SHA1(author_pk)
  5. Republish every ~30 minutes (DHT record expiry)

VERIFY:
  1. Look up SHA1(author_pk) in DHT
  2. Receive {v: bencode({ih: H, name: "..."}), seq: N, sig: 64 bytes}
  3. Verify: Ed25519_verify(sig, canonical_bencoded_msg, author_pk)
  4. Verify sequence is highest seen (anti-rollback)
  5. Join swarm for H; BT piece hashes verify integrity
```

### Key Hierarchy (libsodium crypto_kdf)

```
Master Seed (32 bytes, stored encrypted)
  ├── Identity Key (derived, stable, for TOFU pinning)
  ├── Publication Key 1 (derived per-publication, signs torrent infohash)
  ├── Publication Key 2
  ├── ...
  └── Revocation Key (signs revocation lists)
```

### Key Management

- Encrypted storage (XSalsa20-Poly1305, password-derived key via crypto_pwhash)
- Hierarchical derivation (one master seed, unlimited publication keys)
- Revocation via BEP-44 mutable item (signed list of revoked pubkeys)
- Device sync via seed (only 32 bytes need to cross devices)
- BEP-44 canonical signing format:
  ```
  With salt:  "4:salt" + len + ":" + salt + "3:seqi" + seq + "e1:v" + bencode(value)
  Without:    "3:seqi" + seq + "e1:v" + bencode(value)
  ```

### Trust Model

TOFU (Trust On First Use) — first time you see an author's key, pin it. Optional social trust: import keys from contacts. Three levels: blocked (-1), unknown (0), trusted (1).

---

## Bootstrap Discovery (Reordered)

```
1. Try hardcoded bootstrap nodes directly (implemented in bootstrap.c)
   Nodes: router.bittorrent.com:6881, router.utorrent.com:6881,
          dht.transmissionbt.com:6881, dht.aelitis.com:6881
   Resolved via getaddrinfo, pinged with dht_ping, 2s timeout per node
   └── Any reachable? → Insert into DHT, done
   └── All failed → 2.

2. Try cached DHT nodes from previous sessions
   (learned during prior DHT interactions,
    stored in SQLite `dht_node_cache`, ordered by last_seen DESC)
   Timeout: 2s per node
   └── Any reachable? → Use them, done
   └── All failed → 3.

3. Tor bootstrap discovery (last resort)
   a. Write minimal torrc
   b. fork() + exec("tor")
   c. Wait for SOCKS port (up to 60s)
   d. libcurl GET https://<provider>/bootstrap
      through socks5h://127.0.0.1:19050
   e. Parse node list
   f. SIGTERM tor, waitpid()
   g. Cache fetched nodes for next time
   └── Fetched nodes? → Use them, done
   └── Tor failed or unavailable → 4.

4. Last resort: PEX from any peer we somehow find
   (e.g. if user manually provided a peer address)
   Or: wait and retry periodically
```

### Cached DHT Nodes Schema

```sql
CREATE TABLE dht_node_cache (
    ip          TEXT NOT NULL,
    port        INTEGER NOT NULL,
    node_id     BLOB,
    last_seen   INTEGER NOT NULL,
    response_ms INTEGER,
    fail_count  INTEGER DEFAULT 0,
    PRIMARY KEY (ip, port)
);
```

### Tor Integration

- External `tor` binary via subprocess (not embedded) — `tor_bootstrap.c`
- SOCKS5 proxy on 127.0.0.1:19050 (configurable via `config.tor_socks_addr`)
- libcurl with `socks5h://` for HTTPS through Tor (DNS resolved by Tor)
- Minimal torrc: SocksPort, DataDirectory, ControlPort, CookieAuthentication, ClientOnly
- Bridge support: obfs4, snowflake, meek if Tor itself is blocked
- On Android: Orbot provides SOCKS5 proxy on 127.0.0.1:9050

---

## Censorship Resistance

### Priority-Ordered Features

| Priority | Feature | Effort | Impact |
|----------|---------|--------|--------|
| 1 | Port randomization | Trivial | Medium |
| 2 | BEP-42 node ID (external-IP binding — privacy/mobility tradeoff; not used) | Low | Low |
| 3 | MSE/PE encryption (forced mode) | Medium | High |
| 4 | Multiple bootstrap sources (4 hardcoded + DNS + cached DB + Tor) | Low | High |
| 5 | PEX (BEP-11) | Low | Medium (codec-only; not advertised) |
| 6 | Tor bootstrap discovery | Medium | High |
| 7 | uTP support (libutp) | Medium | High (implemented opt-in; TCP fallback) |
| 8 | DHT over TCP fallback | Medium | Medium |
| 9 | Traffic padding | Medium | Medium |
| 10 | mDNS local discovery | Medium | High |

### Architecture Layers

```
Layer 1: Obfuscation (defeat DPI)
  - MSE/PE encryption (forced mode)
  - Port randomization
  - Traffic padding
  - Timing randomization

Layer 2: Transport Diversity
  - TCP + uTP (dual transport)
  - DHT over TCP fallback (if UDP blocked)

Layer 3: Discovery Resilience
  - Hardcoded bootstrap nodes (router.bittorrent.com, router.utorrent.com, dht.transmissionbt.com, dht.aelitis.com)
  - DNS seed resolution
  - HTTPS bootstrap list fetch via Tor (last resort)
  - DNS seed resolution
  - HTTPS bootstrap list fetch
  - Catalog/content provider PEX (custom `have_blocks`/`providers`); legacy
    BEP-11 `ut_pex` codec kept but not advertised/live-wired
  - Embedded bootstrap in torrent metadata

Layer 4: Network Identity
  - Random node ID via libsodium (BEP-42-style prefix with zero IP; optional
    external-IP binding is not used for privacy/mobility)

Layer 5: Local/Offline (survives shutdowns)
  - mDNS local peer discovery
  - LAN-only seeding mode
```

---

## Similar Applications Comparison

| App | Core Protocol | Uses BT DHT | Auth | Media | Platforms | Censorship Resist. |
|-----|--------------|-------------|------|-------|-----------|-------------------|
| PeerTube | ActivityPub + WebTorrent | Browser only | Account | Video | Web | Strong |
| ZeroNet | Bitcoin crypto + BT trackers | Trackers only | Bitcoin keys | Websites | Desktop | Excellent |
| IPFS/Kubo | libp2p DHT + Bitswap | Own DHT | None (CID) | Any file | All | Strong |
| Briar | Bramble (Tor) | No | Ed25519 | Text, images | Android/Linux | Excellent |
| SSB | Gossip + append-only | No | Ed25519+WOT | Text, images | Desktop/Android | Strong |
| Session | Onion routing + service nodes | No | X25519 | Text, files, calls | All | Very strong |
| Tox | Custom DHT + NaCl | Yes | NaCl keys | Text, files, calls | Desktop | Moderate |
| Resilio Sync | Modified BT | Yes | Read/write keys | Any file (sync) | All | Moderate |

**Gap**: No existing app combines BT DHT for content discovery + cryptographic author authentication + media sharing + social/messaging features in a fully P2P app, independent of any service provider. This is **Peeria's** differentiation.

---

## Implementation Phases

Status legend: ✅ done, ⏳ in progress, ⬜ not started

### Phase 1: Core Infrastructure + Anti-Censorship Basics ✅
1. ✅ CMake project setup with dependencies (libsodium, SQLite bundled, jech/dht fork)
2. ✅ Event loop abstraction (epoll + poll fallback)
3. ✅ Fork `jech/dht`, integrate into build
4. ✅ Bootstrap manager (hardcoded nodes, DNS resolution, cached-node support via SQLite)
5. ✅ Anti-censorship basics: port randomization, random libsodium node ID (no external-IP-bound BEP-42), forced MSE/PE
6. ✅ Daemon lifecycle: create → run → stop → destroy
7. ✅ Basic logging (levels TRACE..FATAL, file redirect) and configuration

### Phase 2: BitTorrent Transfer + Transport ✅
8. ✅ Bencode encoder/decoder
9. ✅ BT wire protocol (handshake, messages, keep-alive)
10. ✅ MSE/PE protocol encryption (DH prime, RC4, infohash block, initiator + responder)
11. ✅ Piece management (request scheduling, SHA-1 verify, piece state)
12. ✅ Torrent creation from files
13. ✅ Magnet link generation
14. ✅ File I/O and assembly (bt_write_piece)
15. 🟨 PEX (BEP-11) codec only (`pex.c`); not advertised/live-wired (see [BEP_INTEROP.md](BEP_INTEROP.md))
16. ✅ uTP support (libutp, BEP-29) — opt-in (`--utp`/`PEERIA_UTP`) with TCP fallback; BEP-55 holepunch extension and API

### Phase 3: Metadata, Discovery, Authentication ✅
17. ✅ BEP-9/10 metadata exchange (ut_metadata) — request, data, reject
18. ✅ BEP-44 layer on DHT fork (get/put messages)
19. ✅ Immutable item storage/retrieval
20. ✅ Mutable item storage/retrieval (Ed25519)
21. ✅ BEP-46 mutable torrent publisher
22. ✅ Author authentication (key hierarchy, signing, TOFU)
23. ✅ Trust store and revocation

### Phase 4: Daemon Polish ✅
24. ✅ Seeding (respond to incoming BT connections, serve pieces from file)
25. ✅ Peer management (slots, bans, rate limiting)
26. ✅ SQLite state persistence (resume data, node cache, info_dict for BEP-9 serving)
27. ✅ Tor bootstrap discovery (subprocess + libcurl + SOCKS5)
28. ✅ Traffic padding framework + timing randomization (anti_censor.c)
29. ✅ Local mDNS discovery
30. ✅ Public API surface (daemon.h), event callbacks, cross-thread posting (pipe wakeup)

### Phase 5: Qt Desktop App ✅
31. ✅ CMake integration with Qt6
32. ✅ CoreThread QThread wrapper
33. ✅ Main window with media browser
34. ✅ Share dialog (select files, show magnet link)
35. ✅ Download panel (progress, cancel)
36. ✅ Text messaging panel
  - ✅ Contacts tab, seeding tab, profile tab
  - ✅ `.desktop` entry, icon, Debian packaging (prevents Qt autogen output issues)

### Phase 6: Peeria Desktop UX (Qt 6 Quick/QML) 🚧 IN PROGRESS
- ✅ Shared QML module (`qml/`): dark‑first `Theme` tokens (teal accent), `AppShell` (left navigation rail on desktop, bottom tab bar on compact widths), reusable components (`Icon`, `AppButton`, `AppTextField`, `Toggle`, `Avatar`, `EmptyState`, `NavItem`, `Toast`, `PageHeader`) and dialogs (`ShareDialog`, `AddDownloadDialog`, `ContactDialog`).
- ✅ C++ bridge over `libp2pp` (`desktop-qml/`): `AppController` + `QAbstractListModel`s (`TorrentModel`, `ContactModel`, `FeedModel`, `ConversationModel`), driven by the existing `CoreThread`/event API; `test_peeria_models` CTest.
- ✅ Pages: **Feed** (post composer with text + media attachment; feed shows posts not a file list, with inline image previews + zoom viewer, inline video/audio playback, embedded text previews and file attachments; auto-fetches referenced media), **Messages** (conversation list, unread badges, chat thread, attach/embed media in messages with inline preview/zoom/play), **People** (contacts, add/edit/remove, auto‑download), **Transfers** (unified downloads + seeding with progress/peers/uploaded), **Profile** (identity, display name, publish profile + magnet, regenerate), **Settings** (auto-share folder + subfolders, network stats, appearance/about).
- ✅ Post descriptor protocol (`peeria-post-*.json` seeding text + independently seeded media references; auto-fetch descriptors and referenced media; raw shares rendered as text/media/file posts; structured chat messages `peeria_message` with embedded media).
- ✅ Social feed v2 in desktop app: attach existing shared media/posts, re-share a post as a new post with optional text/media, reactions sent to the original author as structured protocol events, seen/reaction/re-share stats with per-emoji breakdown, embedded post snapshots; `~/.peeria/post_stats.json`; protocol events filtered from chat. Attach-existing picker is a thumbnail gallery with delayed hover tooltips, preview cards and distinct selected state (`MediaThumb.qml`).
- ✅ Shutdown hardening: core action queue mutex/wrap fix (`test_actions`), `CoreThread::stopAndWait()` prevents destroying a running `QThread`, daemon stop wakes the event loop via the action pipe, and UPnP unmap has a short reachability precheck.
- ✅ Peeria branding in app: title/strings, `~/.peeria` data dir with migration from `~/.p2pp`, `peeria.desktop` + icon; legacy Widgets app was retained alongside and retired in Phase 7.8.
- ✅ **Phase 6.5 desktop polish:** holder/availability counts (`p2pp_torrent_info_t.availability` = connected peers + self seed, shown as "Held by N nodes" in desktop Transfers and server torrents/API/Web UI); local persisted transfer pins (`pins.json`, Pin/Unpin button + badge, pinned removal guard); global local search page across contacts/feed posts/messages/transfers with jump-to-context; Feed onboarding checklist (profile/contact/first post with page shortcuts + dismiss); outgoing message delivery states (`sending`/`sent`/`failed` in ConversationModel + bubble metadata); system tray icon/menu (Show/Quit) with desktop message notifications connected to `notificationRequested`; desktop package script now emits both `.deb` and portable `.tar.gz` alongside existing `.deb`/AppImage-ready docs.
- ✅ **Phase 6 final polish:** AppImage recipe (`scripts/package-peeria-appimage.sh`, `--stage-only` AppDir staging, linuxdeploy/appimagetool), Flatpak manifest + bundle wrapper (`packaging/flatpak/org.peeria.Peeria.yaml`, `scripts/package-peeria-flatpak.sh`, AppStream metadata), cached large-video poster thumbnails (`desktop-qml/src/video_poster.{h,cpp}`), global desktop shortcuts + focus/keyboard navigation + accessibility roles/names (`qml/`, documented in Settings), and static UX/packaging regression test (`test_phase6_ux_packaging`).

### Phase 7: Peeria Node — headless server (`p2ppd`) 🚧 IN PROGRESS
- ✅ `server/` C++17 target built on the same core without Qt: config file + CLI + `PEERIA_*` env vars, logs (`peeria.log`), graceful SIGINT/SIGTERM shutdown, UPnP optional (off by default for containers), no Qt dependency.
- ✅ Local **JSON HTTP API** + embedded dependency-free dark **Web UI** (served at `/`, localhost by default): identity/profile publish, network stats, activity, transfers/add magnet/share file/remove, **Feed posts** (composer with text + attached files/existing media/posts, re-share with optional text/media, reactions/stats, inline images with zoom lightbox, inline video/audio players, text previews, embedded post snapshots, thumbnail gallery picker with delayed tooltips), contacts (add/remove/auto-download), messages with embedded media (local persistent log), auto-share folder settings, backup-all toggle; optional `X-Peeria-Token` / `?token=` auth; `/api/health`, `/api/posts`, `/api/posts/react`, `/api/media/<infohash>` (Range streaming), `/api/files`.
- ✅ Core additions for the server/feed: `p2pp_daemon_list_torrents` (progress/upload stats + local file paths), `p2pp_daemon_list_announced.last_seen`, post descriptor auto-fetch on announcement, immediate seed announcements to connected contacts, `p2pp_config.skip_upnp`, host-installed signal handlers preserved; `text_preview`/kind metadata in `/api/state` torrents for the gallery.
- ✅ **Social protocol events:** structured `peeria_event` payloads (`post_seen`, `post_reaction`, `post_reshare`, `post_stats`) sent to original authors, filtered from chat, persisted in `post_stats.json`, with author broadcasts to contacts.
- ✅ **Personal backup node:** `--backup-all`/`PEERIA_BACKUP_ALL` mirrors all contact shares (auto-download), auto-share folder seeding, persistent state across restarts; content stays available as long as at least one peer holds a copy.
- ✅ **Docker image:** multi-stage `Dockerfile` (Ubuntu 24.04 build, non-root runtime user, tini, healthcheck, `/data` volume, ports 8787/6881), published on Docker Hub as `antzi/peeria-node` (`:latest` / version tags); `docker-compose.yml` for VM deployment; docs + API reference in `server/README.md`.
- ✅ **Server installer & release automation:** `scripts/install-peeria-node.sh` (sudo: dependencies, Docker/Compose, config + `.env.example`/`.env`, build, run, UFW/firewalld), `scripts/package-peeria-desktop.sh`/`package-peeria-node.sh` (`.deb`/`.tar.gz`), AppImage/Flatpak recipes, `scripts/release.sh`, and `.github/workflows/release.yml` (tag releases: Linux desktop `.deb`/`.tar.gz`/AppImage/Flatpak, Peeria Node `.deb`/`.tar.gz`, signed Android arm64 `.apk`/`.aab`, `SHA256SUMS` + Docker Hub push). Platform format table (Linux and Android now; Windows `.msi`, macOS `.dmg`, iOS `.ipa` planned) in `scripts/README.md`.
- ✅ **Phase 7.7 realtime/ops/storage:** SSE push event stream `GET /api/events` (`hello`/`activity`/`peer`/`download`/`cache`, sequence ids, keepalive, `Last-Event-ID`/`?since=`, EventSource in Web UI with polling fallback); optional Unix-domain HTTP/1.1 API listener `--unix-socket PATH` (mode 0600, same auth/routes, cleanup on shutdown); persistent pins (`pins.json`, `/api/pins`, `POST /api/torrents/pin`, pinned removal guard) + cache quota policy (`--cache-quota-mb`/`PEERIA_CACHE_QUOTA_MB`/`/api/settings`, automatic/on-demand `POST /api/cache/prune`, only old unpinned data-dir downloads pruned) with Web UI Transfers pin badges/actions and Settings cache card; `scripts/peeria-node.service` standalone unit + packaged `.deb`/tarball systemd docs and HTTPS nginx/Caddy reverse-proxy docs for SSE. Tests: `test_node_api` extended for Unix-socket health/state, SSE hello/activity payloads, pins persistence/protection, cache quota prune and cleanup.
- Remaining (optional future polish): WebSocket transport in addition to SSE.

### Phase 7.5: Companion Node — SSH gateway, parent-only mirror, mailbox & multi-peer testbed ✅ COMPLETE (M0–M4)

**Decisions**
- **Delegated companion:** Peeria Node keeps its own Ed25519 identity. A parent signs a pairing grant (capabilities, expiry, parent pk, node pk). The node never stores the parent’s private key by default; revocation and multiple parent devices/keys are supported.
- **Managed OpenSSH gateway:** the node manages/launches a restricted OpenSSH instance. Key-only auth, no shell/PTY/agent/X11, forced command/restricted `authorized_keys`, remote forwarding only with pre-allocated `permitlisten` ports, no SOCKS/dynamic forwarding and no arbitrary targets. **No open relay.**
- **Additional NAT via reverse SSH tunnel:** parent opens outbound SSH to node; node’s stable public TCP port forwards to the parent’s local Peeria TCP port. Parent’s signed BEP-46 identity record advertises the node public `host:port` so contacts reach it like a directly reachable peer. Node stays payload-blind.
- **TCP-only caveat:** standard SSH forwarding is TCP-only. Outbound DHT still works from the parent; inbound UDP/DHT reachability can be addressed later with node-assisted announce or optional UDP/WireGuard.
- **Parent-only content:** only posts with `author == parent_pk`, including parent-authored re-shares, are pinned/seeded/announced/retained long-term. Re-shares keep their embedded snapshot and referenced media; the original author’s other posts are not mirrored. Other contacts’ posts may be processed transiently for feed/stats/event forwarding but are **not durably mirrored** (`backup-all` isolated as a separate explicit legacy mode).
- **Signed post descriptors:** add `sig` over canonical descriptor fields using the parent Ed25519 key so the node can verify and re-share/seed parent content without the parent key; contacts can verify provenance even when the node announces it.

**Milestones**
- ✅ **M0 — Multi-peer testbed (complete):** `tests/multi_peer/` stdlib Python harness (`harness.py`) launches isolated headless `p2ppd` peers on unique ports/data dirs concurrently, drives them through the JSON HTTP API, and supports role-labelled topologies. `run.py` covers `smoke` (2 peers, post/message/restart), `social` (5 nodes / 4-peer graph: media post fetch, seen/reaction/re-share stats, re-share with embedded post + attached media, message media, observer isolation, protocol-event filtering) and `offline` (SIGTERM clean stop/restart, queued message delivery after reconnect, persistence). CTest `test_multi_peer`, `tests/run_multi_peer_test.sh`, `scripts/run-multi-peer-tests.sh`, `.github/workflows/ci.yml` and docs in `tests/multi_peer/README.md`.
- ✅ **M1 — Companion pairing + managed OpenSSH gateway (complete; single parent/tunnel port per node):** `server/src/companion.{h,cpp}` manages host key generation via `ssh-keygen`, a restricted `sshd_config` (key-only, no PAM/passwords/PTY/agent/X11/stream-local forwarding, remote forwarding only, `GatewayPorts clientspecified`, `ForceCommand /bin/false`, `AllowTcpForwarding remote`), supervised sshd process lifecycle, and pairing persisted in `<data>/companion/pairing.conf`. API: `GET /api/companion/status`, `POST /api/companion/pair/start`, `POST /api/companion/pair` (verifies `peeria-companion-grant-v1` Ed25519 signature over parent_pk/node_pk/capabilities/issued_at/expires_at/nonce/normalized ssh-ed25519 key), `POST /api/companion/unpair` (clears `authorized_keys` and restarts sshd, terminating active sessions). `authorized_keys` restricts the key to `restrict,port-forwarding,permitlisten="0.0.0.0:<tunnel_port>"`; no shell/SOCKS/open relay. CLI/config: `--companion`, `--ssh-bind`, `--ssh-port`, `--public-host`, `--tunnel-port`, `--sshd-bin`, `--advertise-addrs`, `--no-lan-discovery`; core BEP-46 identity record appends configured advertise addresses; `p2pp_daemon_connect_contact_addr` + `POST /api/peers/connect`; `scripts/peeria-companion.py` pairs (using parent `identity.seed` + openssl signing) and opens the `ssh -N -T ... -R` tunnel; Web UI Settings companion card with pairing request/unpair; Docker image includes OpenSSH server/client and exposes 2222/16881. Testbed: `--scenario companion` / CTest `test_companion_ssh` covers signed pairing/replay/identity checks, tunnel reverse forwarding from parent with `--no-lan-discovery`, contact post/media/reaction traffic through the tunnel, rogue key/unauthorized port/shell denial, and unpair revoking and terminating the active tunnel.
- ✅ **M2 — Signed post descriptors + parent-only mirror/re-share (complete):** descriptor v3 with deterministic `peeria-post-sign-v3` payload and Ed25519 `sig`; `p2ppd` `/api/posts` and desktop `AppController` sign with identity keys; `ParsedPost`/`verifyPostSignature` in `server/src/media.cpp`; node/contacts reject invalid signed descriptors and expose `verified`; core `p2pp_daemon_sign` + `p2pp_daemon_set_parent_post_filter` (only auto-fetch parent post descriptors in companion mode). Companion mirror API: raw media upload `POST /api/companion/mirror/media/<ih>?name=…` (verifies infohash/seed/quota), raw signed descriptor upload `POST /api/companion/mirror/posts` (requires paired parent + `mirror` capability, verifies signature/author/referenced media, mirrors parent posts and parent re-shares incl. embedded snapshot/media), `GET /api/companion/mirror`, `POST /api/companion/mirror/unpin` (post/infohash/all, removes unreferenced media), persistence in `companion/mirror/mirror.json` with re-seed on restart, `--mirror-quota-mb`/`PEERIA_MIRROR_QUOTA_MB`; companion mode disables auto-share/backup-all/contact auto-download and rejects `/api/posts`, `/api/share`, `/api/settings`; other contacts’ posts are processed transiently only (no durable fetch/pin/seed/announce); `pair/start` advertises `mirror,tunnel`; testbed `mirror` scenario / CTest `test_parent_mirror` covers signed parent own post, re-share of another author’s post, non-parent non-retention, tampered signature/mismatched media rejection, restart persistence and selective/all unpin.
- ✅ **M3 — SSH control channel + presence + encrypted offline mailbox (complete):** authorized_keys adds `permitopen="127.0.0.1:<http_port>"` (local forward restricted to node loopback control API; remote still limited by `permitlisten`); control endpoints `/api/companion/control/{heartbeat,poll,ack}` exempt the node API token and require parent Ed25519 signature over `peeria-companion-control-v1` (method/path/timestamp/nonce/body_sha256), ±300s timestamp window, 10-minute nonce replay cache, and `mailbox` capability; `/api/companion/status`, `/api/state`, `/api/companion/mailbox` expose presence (online for 90s after authenticated heartbeat/control) and mailbox status. New `server/src/mailbox.{h,cpp}`: 32-byte random IDs, kind, created/expires timestamps, dedupe hash, sealed payload with libsodium `crypto_box_seal` to parent Ed25519→X25519 key (node cannot read content), `--mailbox-ttl-hours`/`--mailbox-max-items` (oldest eviction), persistent `companion/mailbox.json`, ack removal, clear on pair/unpair. Node enqueues received non-parent chat messages and parent-authored post events (`post_seen`/`post_reaction`/`post_reshare` with updated stats, deduped) when the grant has mailbox capability; rejected events for other authors. Parent CLI adds `heartbeat`, `mailbox` (ctypes libsodium decrypt + `--ack`), and `tunnel --control-port` local forward; `pair/start` advertises `mailbox,mirror,tunnel` and scripts/peeria-companion.py defaults to all three. Testbed `mailbox` scenario / CTest `test_companion_mailbox` covers SSH local-forward control endpoint, signed heartbeat/presence, unsigned/replay/stale/wrong-identity rejection (401), sealed message/event decrypt by parent seed, dedupe, quota eviction, partial acks, restart persistence, unpair clearing/rejection.
- ✅ **M4 — Companion hardening & operations (complete; optional UDP/mobile tunnel reuse implemented):** multi-device parent SSH keys under one grant (up to 16; repeated signed pairings append authorized devices; persisted multiple `ssh_public_key=` lines; SHA-256 fingerprints exposed in `/api/companion/status`); signed control `POST /api/companion/control/status` (devices/limits/mirror/presence/mailbox without API token) and `POST /api/companion/control/revoke` (by fingerprint or key; last device key protected), plus token-authenticated node admin `POST /api/companion/devices/revoke`; revocation rewrites `authorized_keys`, restarts sshd and terminates active sessions; managed sshd applies `MaxSessions`/`ClientAlive` idle limits (`--ssh-max-sessions`, `--ssh-idle-timeout`, `PEERIA_SSH_MAX_SESSIONS`, `PEERIA_SSH_IDLE_TIMEOUT`); control nonce replay cache bounded (4096 entries); Web UI Settings companion card shows authorized device fingerprints with per-device revoke, SSH limits, parent presence, sealed mailbox count, mirror quota/usage and mirrored parent posts with selective/all unpin actions. Operations: `docker-compose.companion.yml` override (publishes 2222/16881, companion mode, disables auto-share/backup-all); `scripts/install-peeria-node.sh --companion --public-host HOST` writes the override, adds companion env/firewall rules and prints pairing command. Parent CLI adds `devices` and `revoke-device` (`--fingerprint`/`--key`/`--ssh-public-key`). Testbed `hardening` scenario / CTest `test_companion_hardening` covers multi-device pairing, restricted `authorized_keys` entries, sshd limits config, signed control status/fingerprint revocation, session termination, re-pairing, admin API revocation, last/unknown key rejection and unpair clearing. M4 follow-up (implemented): node-assisted UDP/DHT reachability (`--dht-assist`, on by default in companion mode; companion announces the parent tunnel endpoint for the parent identity and active directory devices from its own public DHT socket; exposed as `dht_assist` in companion status, disabled with `--no-dht-assist`) and mobile parent-app tunnel reuse (`--parent-tunnel HOST:PORT` on a delegated/mobile `p2ppd` automatically connects to the primary through the paired companion reverse tunnel without opening another SSH tunnel; `scripts/peeria-companion.py tunnel --reuse` reuses an active local tunnel helper session). The `companion` scenario covers both.

### Phase 7.6: Multi-device identity, key rotation & cross-person endorsements ✅ COMPLETE (M1–M4)

**Design:** complete and documented in [IDENTITY.md](IDENTITY.md). **M1 identity core + v4 protocol, M2 linking + key lifecycle, M3 routing/sync and M4 cross-person endorsements are implemented.**

**Decisions**
- **Stable person identity:** `identity_id` is derived from the genesis root key (the existing 64-hex `identity_pk` for current installs) and never expires or changes. Existing contacts/content stay keyed to it.
- **Root identity + delegated devices:** primary device holds the root/admin key in OS secure storage plus a passphrase-encrypted recovery backup (`peeria-identity-backup-v1`, libsodium `crypto_pwhash` + `crypto_secretbox`); secondary devices hold only `device.seed` + root-signed `device_cert.json`, never the root key. Target design separates the primary device key from the root key; existing installs map `identity.seed` to root + legacy primary device key (`device_pk == root_pk`, self-signed cert) for compatibility.
- **Short-lived devices:** `peeria-device-cert-v1` binds root, device Ed25519 + X25519 encryption key, device name/kind, capabilities (`post`, `message`, `react`, `endorse`, `profile`, `sync`) and validity; default 18 months, hard max 2 years, never outliving its signing root; renewed with overlap (~90-day window) and individually revocable.
- **Root generation rotation:** `peeria-root-rotation-v1` with monotonic `seq`, old-root authorization + new-root possession signatures, `effective_at`, `new_not_after`, `old_retire_at` overlap and reason. Root generations default to 5 years and rotate ~6 months before expiry; historical signatures are validated at issuance time, current keys at present time. Old-root device certs stay valid until `min(expires_at, old_retire_at)` while devices are reissued under the new root. Rotation chains/contact cards are distributed via P2P events, device sync, companion relay/mailbox and identity/profile descriptors.
- **Witnesses & fork detection:** contacts/endorsers (and companion nodes) can countersign verified rotations with `peeria-rotation-witness-v1`; peers cache the highest valid chain, gossip updates, reject rollbacks and flag same-`seq` conflicting chains as forks (no auto-switch, keep evidence, warn user). Recovery backup + witnesses (chosen over offline recovery key/threshold); root compromise requires a new identity. Witnessing also preserves evidence across algorithm migrations.
- **Algorithm agility:** algorithm-tagged keys/signatures from day one (`ed25519`, future PQC/hybrid), key IDs hash `(alg, key_bytes)`, domain-separated length-prefixed canonical inputs, optional multiple/hybrid signatures for transitions; root rotation can authorize a new algorithm without changing `identity_id`. Unknown algorithms are rejected.
- **v4 content + legacy compatibility:** `peeria-post-sign-v4` descriptors carry `author=identity_id`, root chain proof, `device_pk`, embedded `device_cert` and device signature; events/messages use `peeria-event-sign-v1` / `peeria-message-sign-v1`; profile v2 verification; reactions/stats keyed by `identity_id`. Primary keeps emitting legacy v3/v1 during transition; existing v3/v1 stays valid. Peer extension handshake adds `p2pp_root` + compact cert; legacy peers map root == device. Companion pairing binds `parent_pk` to the parent's `identity_id`; mirror accepts valid v4 parent-device content and rejects unknown/revoked/non-parent certs.
- **Cross-person endorsements (web of trust):** `peeria-endorsement-v1` binds to stable `identity_id` with current root/chain snapshot, supports claims (`identity_verified`, `name`, `role`/authority, namespaced custom), signed by endorser root (or device cert with `endorse` capability), with `issued_at`/optional `expires_at`, `visibility`, and signed withdrawal. Distributed as signed content-addressed descriptors/events via contacts/P2P/companion mailbox and referenced from identity/profile; survives root rotation, is not transferred to new identities. UI shows endorsement relative to the viewer's trusted contact graph ("endorsed by N of your contacts"), warning on unendorsed/forked identities; Sybil keys cannot inherit continuity/history/endorsements. Contacts/endorsers can optionally witness rotations.

**Milestones**
- ✅ **M1 — Identity core + v4 protocol (complete):** `core.{h,c}` identity module (`core/include/p2pp/identity.h`, `core/src/identity.c`) with algorithm-tagged `peeria-device-cert-v1` (Ed25519 device + derived X25519 encryption key, capabilities, serial, expiry/clock-skew/tamper checks, max lifetime 2y/default 540d, token encode/decode/hash), `p2pp_root_chain_t`/`peeria-root-rotation-v1` (old+new signatures, monotonic seq, rollback/fork/gap rejection, expiry/overlap rules, token serialization) and `peeria-rotation-witness-v1` (chain-hash binding, witness signature verification/token), encrypted `peeria-identity-backup-v1` export/import (`crypto_pwhash` + `crypto_secretbox`), `p2pp_envelope_signing_bytes/verify` (`peeria-envelope-sign-v1`, capability checks) and base64url/key-id helpers. Daemon: primary root mode loads/generates `identity.seed`, auto-generates/persists self-signed `device_cert.json`; secondary mode loads `device.seed` (32-byte Ed25519) + `device_cert.json` (JSON with `token` + metadata), verifies certificate (`device_pk` match, root/expiry), never loads root seed; `root_sk` separated from `device_sk`, profile/BEP-46 publishing requires root key; peer ext handshake sends `p2pp_pk` (device), `p2pp_root` and `p2pp_cert`; `bt_wire.c` verifies cert and maps `device_pk -> root identity` (legacy fallback root==device); pending-message buffer enlarged to 4 KB for envelopes. New daemon API: root/device pk, device cert token, delegated flag; `/api/state`/`/api/status` expose `identity_pk`/`root_pk`, `device_pk`, `device_cert`, `delegated_device`. Server/desktop: `media.cpp` v4 post canonical `peeria-post-sign-v4` (cert hash/root/device/post fields signed by device), v3 legacy verify preserved, generic envelope builder/parser/verifier for event/message/profile payloads; `p2ppd` emits v3 on primary and v4/signed envelopes on delegated devices, unwraps/verifies incoming envelopes, attributes to root identity; companion mirror accepts valid v4 parent-device posts/re-shares and rejects tampered v4 signatures/certificates; desktop `AppController` signs v4 when delegated, verifies v3/v4 descriptors and envelopes, Profile shows root/device key and delegated status. Tests: `test_device_identity` (C unit), `device` scenario / `test_multi_device_identity` (simulated secondary phone v4 post/media, OpenSSL independent canonical verification, signed reaction/message envelopes both directions, legacy v3 verification, restart persistence, tampered-cert startup rejection), `mirror` scenario extended for v4 phone-signed parent content; all existing tests pass. Deferred to M2: live root-rotation chain proof propagation in content/directory/contacts/companion, linking UI, device directory/routing/sync, device-signed companion control, per-device mailbox sealing, mobile keystores.
- ✅ **M2 — Linking + key lifecycle (complete):** primary pairing API (`/api/devices/pair/{start,request,approve,reject}` + request status polling) and `scripts/peeria-device-pair.py` write `device.seed`/`device_cert.json`/`root_chain.json`; primary device management (`/api/devices`, `/api/devices/directory`, `/api/devices/renew`, `/api/devices/revoke`, `/api/devices/rotate`) persists root-signed `peeria-device-directory-v1` (`devices.json`) with revision, root chain, device cert tokens and `revoked_serials`; Web UI Settings “Devices & identity” card shows root/device keys, certificate expiry/warnings, pending pairing request approve/reject, device renew/revoke, root rotation and recovery backup form; desktop Profile shows device key + expiry warning. Passphrase-encrypted backup export `/api/identity/backup`. Root rotation workflow `/api/identity/root/rotate` generates new root key, dual-signs `peeria-root-rotation-v1`, persists `root.seed`/`root_chain.json`, reissues active device certs, drops revoked old-root entries, updates primary certificate/state and returns rotation token/chain/devices; `/api/identity/root` status and `/api/identity/root/witness` verify/store contact countersignatures (rejects tampered witnesses); restart validates persisted chain; v4 descriptors/envelopes include `root_chain`, peer handshake sends `p2pp_chain`, contacts verify rotated-root posts as same identity. Companion: `POST /api/companion/directory` verifies/stores root-signed parent directory (rejects rollback/conflicting revisions), status exposes directory revision, mirror rejects revoked-device posts; device-signed control v2 (`X-Peeria-Device-Cert`/`X-Peeria-Root-Chain`, canonical `peeria-companion-control-v2`, cert `control` capability, chain to parent, revoked-device rejection) and per-device sealed mailbox payloads (`device_payloads` sealed to active device `enc_pk`s); `scripts/peeria-companion.py --device-dir` signs v2 control and decrypts per-device mailbox. Tests extended: `device` scenario covers pairing/startup/renew/revoke/directory/backup/root-rotate/witness/chain restart/handshake/reconnect/rotated v4 post + OpenSSL; `mirror` covers pairing-linked phone, directory upload/status/revocation/rollback/revoked post rejection; `mailbox` covers directory-mediated per-device payload decrypt and device control v2 accept/replay/revoke. Remaining automatic directory/witness gossip and companion directory auto-upload are part of M3.
- ✅ **M3 — Multi-device routing + sync (complete):** automatic signed directory exchange on contact-online plus broadcast on pair/renew/revoke/rotate/root-rotation; cached/verified contact directories (`contact_directories.json`) with revision/rollback/conflict protection and automatic `peeria-rotation-witness-v1` countersignatures (`root_witnesses.json`); BEP-46 reachability records published per `device_pk`, peer handshake `p2pp_port` endpoint advertisement/cache, cached-endpoint/BEP-46 device resolution (`p2pp_daemon_connect_device`), multi-endpoint `/api/peers/connect` (`endpoints`/`device_pk`), and automatic reconnection of a contact's linked device after directory updates; stable message-ID fan-out to all connected devices of an identity with receiver/direct/outbox/own-sync dedupe and offline pending/outbox/companion mailbox delivery (self-identity announcements no longer self-queue/self-lookup); encrypted chunked own-device state sync via libsodium sealed envelopes (`crypto_box_seal` to each device cert `enc_pk`) covering profile name, contacts, conversations/messages, read state (`/api/messages/read`), own post descriptors, reactions/stats and profile updates with idempotent merge and device-local settings excluded; device-signed `profile` envelopes (server delegated/rotated + desktop, primary applies/republishes and contacts expose profile name); `--companion-url`/`--companion-api-token` automatic directory push, companion auto-witness persistence/status/return and parent automatic witness storage; persisted fork warnings (`fork_warnings.json`) rejected/flagged on diverging root chains with cached verified directory retained, exposed in state/contacts and Web UI banner/badges. Tests: `sync` scenario / `test_multi_device_sync` covers encrypted two-way sync (messages, contacts, read state, own post+reaction stats), delegated profile updates, directory/witness exchange, fan-out/dedupe, automatic multi-endpoint reconnect after phone restart via cached endpoint + directory renewal, and fork detection/rejection + Web UI warning; `mirror` additionally verifies automatic companion directory upload and companion rotation witness collection; desktop delegated profile publish/apply added. Offline queueing also covered by existing `offline`/`mailbox`/`outbox` tests.
- ✅ **M4 — Cross-person endorsements (complete):** core `peeria-endorsement-v1` / `peeria-endorsement-withdrawal-v1` tokens over algorithm-tagged `peeria-endorsement-sign-v1` / `peeria-endorsement-withdrawal-sign-v1` canonical inputs with content-addressed ids, claims (`identity_verified`, `name`, `role`, `custom.*`), note, visibility, expiry, subject root/chain snapshot, endorser root chain proof and root-key or `endorse`-capable device-certificate signatures; verification rejects tamper/expiry/future/self/malformed claims/missing capability. Server persists verified records in `endorsements.json`, exposes `GET /api/endorsements[?subject=…]`, `GET /api/endorsements/token/<id>`, `POST /api/endorsements`, `POST /api/endorsements/withdraw`; distributes signed `endorsement`/`withdrawal` envelopes to contacts/subject/linked devices with deduplicated forwarding and raw-token fallback, includes records in encrypted own-device sync, and companion nodes verify/store relayed endorsements and seal non-parent items into the parent mailbox. Trust evaluation in `/api/state`/`/api/contacts`/`/api/endorsements` counts active endorsements only from non-forked direct contacts (plus self flag), marks untrusted/Sybil endorsers as visible but not trusted, exposes `endorsement_count`/`endorsed_by_me`/`unendorsed`/`endorsement_summary` and fork warnings. Web UI adds the People “Endorsements (web of trust)” form/list/withdraw, contact badges/unendorsed warnings and overview summary; desktop AppController/ContactModel/QML add endorsement storage, envelope send/receive, People Endorse/Withdraw dialog + badges and Profile own-endorsement summary. Endorsements survive legitimate root rotation, withdrawals/device endorsements carry rotated root chains, and existing automatic contact rotation witnessing provides endorsement/contact co-signing. Tests: `test_endorsement` (C unit), `endorse` scenario (`test_multi_peer_endorsements`: claims propagation, graph-relative trust/unendorsed transition, rotation survival + witnesses, untrusted forwarded endorsement exclusion, non-endorser withdrawal rejection, post-rotation withdrawal, device-signed endorsement with chain proof, missing-capability rejection, Web UI surface), plus `mailbox` sealed endorsement relay cover.
- 🟨 **Phase 9 mobile integration (in progress):** Qt Android build/run spike, embedded core, mobile shell, native pairing, TLS, foreground-service background operation with targetSdk 35 Android 15 timeout handling, SAF picking, share intents, Android Keystore seed wrapping, signed APK/AAB builds, emulator CI and Play Store listing/privacy/Console metadata (`android/play-store/`) are implemented; remaining work is physical-device validation, final Play graphics and biometrics/final polish (Android opportunistic retention role and desktop/mobile role/inventory UI are implemented).

Detailed formats, verification rules, threat notes and rollout are in [IDENTITY.md](IDENTITY.md).

### Phase 8: Windows + macOS desktop ⬜
- Core portability: event loop abstraction beyond Linux `epoll` (kqueue for macOS/iOS/BSD, IOCP/select for Windows), Winsock, path/config dirs, dependency build.
- Qt Quick shell builds on both; packaging (MSI/NSIS, notarized `.dmg`); CI matrix.

### Phase 9: Android 🟨 (in progress — release readiness)
- Qt for Android project reusing the QML module and shared AppController/CoreThread; mobile bottom-tab navigation, stacked onboarding, app-private storage, embedded core daemon, native in-app server pairing, bundled OpenSSL 3 TLS (`scripts/build-android-openssl.sh`), a `dataSync` foreground service with persistent notification/stop action, SAF document picking, camera capture, multi-file share-intent import/attachments, SAF folder-snapshot import for auto-share with periodic foreground/resume refresh, Android Keystore seed encryption, background-running lifecycle flag, mobile background-settings shortcuts/touch sizing, signed release APK/AAB builds (Gradle 8.7/AGP 8.6.1, targetSdk 35, configurable versionCode), an emulator smoke script wired into `.github/workflows/android.yml`, Android manifest/icon, Android 15 `Service.onTimeout` foreground-service fallback and `scripts/build-android.sh` are implemented (`android/README.md`). Play Store listing text, privacy policy and Play Console/FGS/data-safety notes are in `android/play-store/`; start-on-boot is intentionally not implemented because Android 15 restricts launching `dataSync` foreground services from `BOOT_COMPLETED`.
- Next: Play Store graphics (512×512 icon, feature graphic, real-device screenshots), physical-device validation (camera, media, background timeout), optional biometric Keystore gating and final touch/safe-area polish. Android defaults to the opportunistic retention role with Settings role selection/inventory sync.

### Phase 10: iOS ⬜
- Qt for iOS build; foreground‑first scope with limited background refresh (documented iOS constraints), permissions, TestFlight/App Store.

### Contact/profile sharing (Phase 7.6/7.8 extension) 🟨
- Design and milestones in [CONTACT_SHARING.md](CONTACT_SHARING.md): signed `contact_share` catalog feed entries reuse the subject's signed `profile` entry as the contact card, resolve the subject's signed profile/feed from the sharer via catalog reference sync, surface verified shared contacts with provenance in Node/desktop/mobile People UIs, and support explicit re-sharing of received contact shares without endorsement semantics. The feed-based share is a broadcast to contacts; selective signed envelopes and dismissal/withdrawal are follow-up milestones.
- M1 protocol/catalog sync, M2 Node API/Web UI/integration tests, M3 desktop/QML/Android UI and M4 selective signed contact-share envelopes + recipient dismissal + optional root-signed device-directory snapshots are implemented.

### Cross‑cutting tracks

**Branding & rename to Peeria**
- Product copy in README/BRANDING and all UI surfaces; rename window titles, icons, `.desktop`, packages, data dir (`~/.peeria`, migrating `~/.p2pp`), app/bundle IDs. Wire identifiers (`p2pp_pk`, `P2PPD1`, `-p2pp`, extension names) may stay for backward compatibility or be renamed together before public launch.

**Content availability & caching**
- Replica/availability tracking ("held by N peers"), pinning/keep, cache size and policy settings, caching contacts' media, Peeria Node backup‑all, UI indicators. Core promise: published content remains available while at least one peer holds a copy.

**Privacy (demand‑driven, later)**
- Identity builds on Ed25519 keys; Phase 7.6 adds delegated per-device keys (with X25519 encryption keys), encrypted own-device sync and algorithm agility ([IDENTITY.md](IDENTITY.md)). Optional future features: end‑to‑end encrypted 1:1 chats (X25519/Ed25519 with libsodium), encrypted storage on backup nodes, metadata minimization. Hooks reserved; implemented when users ask for it.

### PR #1 review, CI repairs and live events (0.8.0, 2026-12-27)

- **PR #1 review and merge:** reviewed the pen-test hardening branch against
  current master (legal/site/i18n, compact feed/media gallery, security and
  multi-device behavior), verified the diff with the local test suite, resolved
  no merge conflicts, and merged PR #1 as `01a8cda` (`security/harden-pentest-fixes`).
- **CI fixes:** `test_website` now checks the service file through `ROOT` so it
  passes from CTest's build-directory working directory; `test_desktop_sync`
  launches the desktop process with `PEERIA_SKIP_UPNP=1` and
  `PEERIA_DISABLE_UPDATE_CHECK=1` so offline CI runners do not block on SSDP;
  Android CI opts into TCG software emulation (`ANDROID_I_WANT_MY_TCG=yes`) and
  a 900s boot timeout for the emulator 37+ runner behavior.
- **PR follow-up hardening fixes:** endorsement tokens carried in signed message
  payloads are detected after envelope verification on Node and desktop
  (restores mailbox/companion relay tests); loopback Host/Origin validation
  parses 127/8 literals rather than accepting any `127.*` DNS name; outbox
  signed-envelope gating requires JSON-object shape matching the app verifiers.
- **Live events (released in v0.8.0):** signed announcement post (default
  audience Anyone with optional audience limits), optional scheduled start,
  local recording + signed live-state feed updates (the announcement post
  remains the event/replay surface), flexible `LiveEncoder` abstraction,
  signed/hash-chained bounded chunks relayed through the catalog transport with
  viewer/swarm seeding, background seeding controlled by contact content
  auto-sharing + global resource limits (no per-event broadcaster kill switch),
  finalization into a signed catalog replay collection, signed replay
  tombstone + local/own-device/Node purge, and the `live` device capability.
  Desktop + Android broadcast/viewing UI and Peeria Node discovery, chunk
  relaying, replay auto-seeding and seeding-limit APIs are implemented
  (`test_live_events`, `test_live_network`, `test_live_encoder`,
  `test_live_events_api`). Follow-up implements headless Node HTTP chunk
  ingest/recording (`POST /api/live/events`, `/chunks`, `/start|end|cancel`,
  `/replay/remove`), chunked live playback streaming
  (`GET /api/live/events/<id>/stream`) and the Node Web UI **Live** tab with
  active stream/replay playback and Settings live seeding limits. Release `v0.8.0` published GitHub assets (Linux/Node/Android/Docker/checksums), F-Droid recipe finalized, VPS Node upgraded to 0.8.0 preserving system identity, website news updated/deployed and release announcer posted v0.8.0. Chunk AEAD encryption/key wrapping is deferred until
  cross-device benchmarks validate performance; hardware/MediaCodec-native
  fragmented Android encoders remain a follow-up. See
  [LIVE_EVENTS.md](LIVE_EVENTS.md).

### Recent Fixes / Hardening (post-phase work)
- **Action queue / shutdown crash**: fixed daemon action ring buffer to wrap both indices modulo `MAX_ACTIONS` under a mutex (`test_actions`); `CoreThread::stopAndWait()` waits for the worker thread before destruction, `p2pp_daemon_stop()` wakes the event loop through the action pipe, and UPnP unmap performs a short reachability precheck so an unreachable router cannot make `QThread` destruction abort the desktop app.
- **BEP-9 metadata serving**: served in the standard wire format (dict followed by the raw metadata piece); an earlier inline `data` key broke downloads.
- **BEP-44/46 imports**: SHA‑1 mutable targets, valid bencode keys (`1:v`/`1:k`), token‑authenticated `put`, iterative lookup with node eviction; official BEP‑44 test vectors.
- **Messaging**: identity (`p2pp_pk`) in extension handshake, LAN discovery, LAN contact connect, reliable non‑blocking connect flush, use‑after‑free on peer teardown fixed (ASan‑verified), `SIGPIPE` ignored, duplicate sends removed, 16‑byte message ids with dedupe.
- **NAT traversal**: outbox store‑and‑forward relay (`req` connect‑back for torrents + `msg` for chat, TTL forwarding, dedupe), seeds connect to DHT peers and to contacts, connectivity status (strict NAT / NAT open ports / direct) announced in ext handshake and identity record, identity record republished on network changes, UPnP retry.
- **Persistence & transfers**: in‑progress downloads saved and resumed, speed/availability, info dict stored and rebuilt when missing, combined Torrents tab, working remove (infohash hex no longer truncated).
- **MSE/PE, DHT announce and peer stack** fixes retained from earlier phases.
- **MSE test use-after-free** and **stack buffer overflow** in ext‑handshake debug logging fixed.

---

### Release 0.9.0 (2026-12-29)

- Integrated the 0.8.4 feed/post view refinements into main development and
  shipped them with the completed local-first AI assistance stage so the
  current master can be released as 0.9.0.
- Scope since 0.8.0: local-first AI assistance across Node/Web UI and
  desktop/Android (off by default, explicit context only, no auto-publish,
  device/server-local write-only keys), comment-thread AI conversations,
  provider presets/options, opt-in encrypted own-device AI settings/history
  sync, and opt-in server-hosted provider relay; structured retention
  override/default policy editors, node roles and own-device inventory sync;
  Node live ingest/recording and Web UI playback; click-to-load provider
  embeds; availability/anti-spam hardening; plus the 0.8.1-0.8.4 preview fixes
  and feed/post view refinements (post-quality dropdown, see more expansion,
  comment thread dialog, endorsed-contact comments, full-width post views,
  combined Share dropdown, contact-card author click).
- Release verification: targeted container builds/tests, desktop QML offscreen
  load, full AI/post-view tests; tag `v0.9.0` workflow publishes Linux/Node/
  Android/Docker assets, F-Droid recipe pinned to the tag commit, VPS Node
  upgraded and website news announced.

### Comment attachments (Option A accepted, 2026-12-31)

- Accepted design and phased plan in [COMMENT_ATTACHMENTS.md](COMMENT_ATTACHMENTS.md):
  commenter-owned catalog collections store attachment bytes (and are seeded by
  the commenter and any reader that explicitly fetches them), while the post
  swarm/author stores only a tightly bounded signed comment index (max 4 refs,
  16 KiB text, 25 MiB file/total, validated against local manifests).
- ✅ Phase 0 (implemented): shared activity caps/reference validation
  (`kMaxCommentMediaRefs=4`, 16 KiB text, 25 MiB file/total, safe kind/MIME),
  local manifest path/size validation in `CatalogStore`, Node/desktop publish
  validation, and removal of desktop comment-media auto-fetch/shared-media
  pollution; explicit fetch only.
- ✅ Phase 1 (implemented): `CommentMediaGrid` rendering with manual load and
  active-content download-only handling in desktop Feed/post detail/thread
  dialogs; Node Web UI manual comment media rendering; explicit
  `fetchCommentAttachment` / `/api/catalog/comments/attachment/fetch` with
  commenter/post-swarm manifest discovery and quota-aware block fetch;
  hidden/blocked comments suppress attachments.
- ✅ Phase 2 (implemented): desktop/Android comment composers (inline, post
  detail, thread) with local file + existing shared-media pickers, removable
  chips, count/size limits, media-only comments, Android picker purpose
  `comment`; Node Web UI `media_paths` shared-file composer attachments and
  privacy copy.
- ✅ Phase 3 (implemented): author-side comment retraction/tombstone, metadata
  stripping/alt text, optional explicit AI attachment context, comment-only
  collection retention tuning (`comment_attachment_retention_seconds`/
  `comment_attachment_priority`, protected owned copies, explicit-load-only
  cached copies), cross-device `comment_only_collection_ids` inventory and
  dry-run-by-default unreferenced collection/sanitized-source cleanup.
- Threat controls: comment policies do not encrypt/ACL collections (warn
  explicitly), active content stays download-only, hidden/blocked comments
  suppress attachments, and attachment bytes are never sent to AI automatically.

### Legacy BitTorrent interoperability (public content only, accepted 2027-01-01)

- Accepted design and phased plan in [LEGACY_BITTORRENT.md](LEGACY_BITTORRENT.md):
  legacy BitTorrent nodes are used only as an untrusted **public**
  byte-distribution/availability layer (release mirrors and explicit public
  collection exports), never for Peeria's social/catalog protocol, private or
  contact-scoped content, messages, comment attachments, own-device sync or AI
  data. Peeria signs remain authoritative; standard torrents are generated
  deterministically from signed collection manifests with SHA-256-verified
  blocks.
- ✅ Stage 1 (implemented): deterministic standard v1 `.torrent` + magnet +
  BEP-19 WebSeed metadata for every GitHub Release artifact
  (`scripts/peeria-release-torrents.py`, release workflow), included in
  `SHA256SUMS` and linked from the EN/BG download page alongside direct
  downloads; `test_release_artifacts` covers bencode/piece hashes/WebSeed and
  manifest determinism.
- ✅ Stage 2 (implemented): explicit opt-in Node **Public collection export**
  (`--public-url`/`public_url`/`PEERIA_PUBLIC_URL`, `confirm_public: true`,
  discoverable author post + complete verified collection eligibility,
  deterministic v1 multi-file torrent with `piece length = collection block_size`
  in `common/collection_torrent.*`, Node WebSeed/range serving at
  `/webseed/<id>/<name>/<path>`, tokenless public `.torrent` download,
  remove/stop action, cache-prune/retention protection, DB persistence and
  Node Web UI warning/controls). Non-discoverable posts, message/comment
  attachments and audience-restricted content are rejected;
  `test_collection_torrent` + `test_public_export_api` cover mapping,
  authorization, range serving, restart/removal and guards.
- ✅ Stage 3 (implemented): public export `format` supports v1 (default), v2
  (BEP-52) and hybrid (BEP-47 padding + BEP-52 file trees/piece layers, both
  infohashes); BEP-53 selected-file magnets via
  `POST /api/catalog/collections/<id>/public-export/magnet`; explicit
  public-only `POST /api/catalog/collections/<id>/public-fetch` resolves an
  explicit WebSeed, legacy torrent `url-list`, or local public export and
  verifies every block against the signed collection manifest before storing
  (private/loopback destinations blocked unless `allow_private_relays`).
  `test_collection_torrent`, `test_public_export_api`,
  `test_public_fallback_api` and `test_utp_api` cover the behavior.
- Guardrails: no automatic export, no legacy peer participation in
  `ut_catalog`/`ut_content`, no private/comment/message content in public
  swarms, and visible permanence warnings because exported copies cannot be
  recalled from legacy peers.

### BitTorrent BEP hardening & interoperability (accepted 2027-01-01)

- Detailed accepted sequence and implementation notes in
  [BEP_INTEROP.md](BEP_INTEROP.md).
- ✅ Stage 1 quick wins/hardening: BEP-44 CAS/error-code completion
  (`301`/`302`/`205`/`206`/`207`/`203`, conditional-seq `get`, implied
  `SHA1(k+salt)` target, canonical put bencode); content-protocol `drop_blocks`
  eviction notices (BEP-54 concept) with provider-hint subtraction, pending
  failover and prune/retention/live-purge announcements; BEP-43 read-only DHT
  mode (`ro=1`, ignore inbound queries, peers skip routing insertion) with
  Node CLI/config/env and desktop/Android Settings toggle.
- ✅ Stage 2 connectivity: BEP-32/45 IPv6 dual-stack DHT (`dht_init(v4,v6)`,
  dual-family searches/announces/mutable get+put, `values6` handling, A/AAAA
  bootstrap) and peer transport (IPv4/IPv6 listeners/connectors, endpoint
  helpers, API bracketed IPv6 endpoints, cached multi-family device
  endpoints), plus BEP-46 IPv6/multi-address identity record advertising.
  BEP-29 uTP (vendored MIT libutp, opt-in `--utp`/`utp`/`PEERIA_UTP`, shared
  DHT/uTP UDP socket when ports match, dedicated otherwise, socketpair bridge
  to the BitTorrent peer state machine, 100 ms LEDBAT target, bounded queues,
  rate/per-IP/peer/link limits, TCP fallback) and BEP-55 `ut_holepunch`
  (rendezvous/connect/error binary messages, relay lookup/NoSelf errors,
  `/api/peers/holepunch`, advertised only when uTP is active) are implemented.
- ✅ Stage 2/3 tests: `test_bep_ipv6` (dual-stack DHT/protocol/helpers/PEX
  compact6), `test_bep_connectivity_api` (Node logs, IPv6 peer connection and
  catalog/content flow; BEP-46 multi-address record), `test_utp_api` (shared
  DHT/uTP socket, bulk catalog transfer over uTP, TCP fallback, BEP-55
  holepunch/NoSelf/disabled-uTP guards), `test_bep40` (BEP-40 vectors).
- ✅ Stage 3 interop/scale: public v1 torrent/WebSeed export (0.11.0), BEP-52
  v2/hybrid public export, BEP-53 selected-file magnets, explicit public-only
  fallback fetching verified against the signed manifest, and BEP-40
  canonical peer priority sorting of DHT `values` candidates are implemented
  (`test_collection_torrent`, `test_public_export_api`,
  `test_public_fallback_api`, `test_bep40`).
- ✅ Stage 4 cleanup: stopped advertising unimplemented `ut_pex` (codec kept),
  and reconciled PLAN PEX/BEP-42 status notes with current code. Guardrails
  unchanged: no IP-bound BEP-42 requirement, no public DHT/PEX/WebSeed for
  private/contact-scoped content, signed catalog model authoritative.

### Release 0.10.0 (2026-12-31)

- Comment attachments Phases 0–2 implemented (Option A): commenter-owned
  collections store attachment bytes, bounded signed comment index replicated
  on post swarm (max 4 refs, 16 KiB text, 25 MiB file/total), explicit-load
  rendering on desktop/Android and Node Web UI, local/shared-media comment
  composers, active-content download-only handling and privacy warnings.
- Version markers bumped to 0.10.0 / Android versionCode 10000; CHANGELOG,
  Flatpak/Fastlane/F-Droid metadata, README/scripts and EN/BG website news
  updated. Phase 3 comment retraction/tombstone and metadata-strip/alt-text
  polish are implemented in 0.15.0.

### Release 0.11.0 (2027-01-01)

- Legacy BitTorrent public-content interoperability Stages 1–2 implemented:
  release-artifact `.torrent`/magnet/BEP-19 WebSeed generation and download-page
  links; Node explicit public collection export with signed-manifest-authoritative
  deterministic v1 multi-file torrent mapping, tokenless public `.torrent` and
  `/webseed` Range serving, persistence/pruning protection, removal and Web UI
  warning/controls; private/comment/message/non-discoverable content rejected.
- Added `test_collection_torrent`, `test_release_artifacts` and
  `test_public_export_api`; all targeted local tests passed. Stage 3 remains
  optional/later in [LEGACY_BITTORRENT.md](LEGACY_BITTORRENT.md).

### Release 0.12.0 (2027-01-01)

- BitTorrent BEP hardening Stage 1 and cleanup implemented: BEP-44 CAS/error
  codes/conditional gets/implied target, content `drop_blocks` eviction notices
  on all pruning/retention/purge paths, BEP-43 read-only DHT mode (Node
  CLI/config/env + desktop/Android Settings toggle), and removal of unused
  `ut_pex` advertising with reconciled PEX/BEP-42 plan notes.
- Added `test_bep44_codes`, `test_bep43`, `test_bep_interop`,
  `test_bep_hardening_api`; expanded content/catalog/phase3 tests. Next:
  [BEP_INTEROP.md](BEP_INTEROP.md) Stage 2 connectivity (BEP-32/45 IPv6 DHT and
  dual-stack transport, then uTP/holepunch evaluation).

### Release 0.13.0 (2027-01-01)

- BitTorrent BEP Stage 2 connectivity implemented: dual-stack IPv4/IPv6 DHT
  (`dht_init(v4,v6)`, dual-family searches/announces/mutable get+put,
  `values6` handling, A/AAAA bootstrap) and peer transport (IPv6
  listeners/connects, endpoint helpers, bracketed IPv6 Node API/contact/catalog
  endpoints, multi-family device endpoint cache), plus multi-address BEP-46
  identity record advertising including IPv6. BEP-29 uTP evaluated/deferred;
  BEP-55 gated on uTP.
- Added `test_bep_ipv6` and `test_bep_connectivity_api`; updated multi-peer
  stale-provider scenario for `drop_blocks` notices. Next: optional Stage 3
  interop/scale items (BEP-52 v2/hybrid public export, selected-file magnets,
  public-only fallback fetching, BEP-40) and broader roadmap items.

### Release 0.14.0 (2027-01-02)

- Completed optional/deferred BitTorrent BEP stages: BEP-52 v2/hybrid public
  collection export with BEP-47 padding, BEP-53 selected-file `so=` magnets,
  explicit public-only WebSeed fallback verified against the signed manifest,
  and BEP-40 canonical peer priority sorting. Added opt-in BEP-29 uTP over
  vendored libutp (shared/dedicated UDP sockets, socketpair peer bridge,
  rate/peer/link limits, TCP fallback) and BEP-55 `ut_holepunch` extension/API.
  Added `test_bep40`, `test_public_fallback_api` and `test_utp_api`; extended
  `test_collection_torrent`, `test_public_export_api`, `test_bep_interop` and
  docs. Guardrails unchanged: public-only legacy BitTorrent/WebSeed, signed
  manifest authoritative, no private/contact content in public swarms.

### Release 0.15.0 (2027-01-02)

- **Comment attachments Phase 3:** signed author-only `comment_retract`
  tombstones (`POST /api/catalog/comments/retract`) remove local comments/FTS
  and attachment refs and sync retractions to post-swarm peers and delegated
  devices; optional `media_alt` alt text/captions are signed in comment extra
  metadata with Node Web UI/desktop/Android composer and viewer support; new
  image comment attachments strip JPEG EXIF/XMP/IPTC/comments, PNG text/EXIF
  chunks and WebP EXIF/XMP chunks by default (Node `strip_metadata:false` opt
  out; desktop/Android local uploads persist sanitized sources under
  `<data>/sanitized_media/`). Added `test_media_sanitize`; expanded comment
  unit/workflow/static tests and `COMMENT_ATTACHMENTS.md`.
- **Node Web UI + diagnostics:** Collections card exposes v1/hybrid/v2 public
  export format selection, BEP-53 selected-file magnet generation and explicit
  WebSeed/torrent fallback fetch; `GET /api/network/diagnostics` reports uTP
  connect/accept/fallback and BEP-55 holepunch counters plus DHT/cache/policy
  state, rendered in the Network & storage card. Extended `test_utp_api` with
  diagnostics assertions.

### Release 0.16.0 (2027-01-02)

- **Comment attachment retraction cleanup:** retracting a comment now purges
  locally unreferenced commenter-owned attachment collections (shared catalog
  client + Node) and removes internal sanitized source files under
  `<data>/sanitized_media/`; collections still referenced by comments,
  messages, pins or public exports are retained, and
  `POST /api/catalog/comments/retract` supports `delete_attachments:false`.
  Extended `test_comments_workflow`, `test_catalog_client` and
  `test_media_sanitize` robustness checks; updated `COMMENT_ATTACHMENTS.md`.
- **Optional Node seed-at-rest encryption (first server at-rest slice):**
  `seed_key_file` / `--seed-key-file` / `PEERIA_SEED_KEY_FILE` encrypts
  `identity.seed`, `root.seed` and `device.seed` as mode-0600 `*.seed.enc`
  files using XSalsa20-Poly1305 with a BLAKE2b-derived key from an external key
  file (systemd `LoadCredential` examples in unit/config templates). Legacy
  plaintext seeds migrate and are removed on first load; missing/wrong/corrupt
  keys fail closed; recovery export, own-device shares and root rotation use
  encrypted seeds; the key file is blocked from Node local import/attachment
  endpoints; `/api/state` exposes `seed_at_rest`. Added `test_seed_at_rest` and
  `test_seed_at_rest_api`, extended `test_recovery_workflow` to run with an
  encrypted owner seed, and documented the slice and its plaintext-data scope
  in `server/README.md`, `IDENTITY.md`, `scripts/README.md` and `PLAN.md`.

### Release 0.17.0 (2027-01-02)

- **Sanitizer, fuzz and locale CI hardening:**
  - Added `scripts/run-sanitizer-tests.sh` and a `sanitize-linux` GitHub
    Actions job to build headless core/server unit and fuzz targets with
    ASan+UBSan, run leak-detecting unit/sanitizer tests and execute the
    deterministic `test_catalog_fuzz` harness.
  - Expanded `test_catalog_fuzz` with post-activity/comment metadata parser
    fuzzing (`parsePostActivityJson`, `parseCommentMediaAlt`,
    `parseCommentRetractExtra`) and mutated/random JPEG/PNG/WebP sanitizer
    inputs.
  - Added `test_locale_json` covering a comma-decimal C++ global locale and C
    `LC_NUMERIC` parse/serialize behavior for JSON and AI config/status/chat
    payloads; CI now generates `de_DE.UTF-8`/`bg_BG.UTF-8` and runs a
    locale-sensitive batch with `PEERIA_REQUIRE_COMMA_LOCALE=1`.
  - Fixed locale-dependent `json::parse` number parsing (classic stream instead
    of `std::strtod`) and added classic-locale imbuing to AI config/status/sync
    JSON streams. Added `test_ci_hardening` static workflow/script checks and
    documented the local workflow in `README.md` / `scripts/README.md`.

### Release 0.18.0 (2027-01-02)

- **Node sensitive operational-file at-rest encryption:**
  - Added `server/src/node_file_at_rest.{h,cpp}` (`PEF1` magic, random nonce,
    XSalsa20-Poly1305, BLAKE2b key derivation from the external
    `seed_key_file` with a distinct context, atomic mode-0600 writes, legacy
    plaintext migration, fail-closed missing/wrong-key reads).
  - Protected `messages.log` (including rotation), `ai_config.json` (API key),
    `ai_sync_state.json`, `backup_replica_targets.json` (vault tokens),
    `worker_controller.json` (worker tokens/state) and `workers.json` when
    `seed_key_file` is configured; updated encrypted state snapshot export/
    import to decrypt/re-encrypt worker/controller state for the target node.
  - Added `test_node_file_at_rest` and `test_node_file_at_rest_api`, included
    the unit test in the sanitizer job, and updated `server/README.md`,
    `IDENTITY.md`, `README.md` and `PLAN.md` with the exact protected vs
    still-plaintext scope.

### Release 0.20.0 (2027-01-02)

- **Comment attachment retention, cross-device availability and safe cleanup:**
  - Added `CollectionReferences`/`getCollectionReferences` and
    `collectionPresentBytes` in `CatalogStore` to distinguish live signed
    comment references from feed/pending/pin/public-export references
    (excluding retracted comments).
  - Added retention policy fields `comment_attachment_retention_seconds`
    (default 30 days) and `comment_attachment_priority` (default 8) in the
    shared retention engine and Node/desktop structured editors; comment-only
    collections are evaluated in Node retention plans (`comment_attachment:owned`/
    `:cached`) with protected owned copies, low-priority cached remote copies,
    explicit-load-only (`auto_fetch=false`, replica floor cleared) and cache
    TTL expiry.
  - Added `comment_only_collections`/`comment_only_collection_ids` to shared/
    Node retention inventories (load/save/sync/aggregate) for cross-device
    availability reporting.
  - Added `common/collection_cleanup.{h,cpp}` and dry-run-by-default cleanup:
    Node `POST /api/catalog/collections/cleanup`, shared
    `CatalogClient::cleanupLocalCollections`, and Node Web UI Collections
    preview/confirm action; preserves referenced/pinned/exported collections,
    honors `min_age_seconds` (default 24h) and prunes orphaned sanitized
    comment sources.
  - Extended `test_retention_policy`, `test_catalog_client`,
    `test_comments_workflow`, `test_retention_api` and `test_retention_sync`;
    updated `COMMENT_ATTACHMENTS.md`, `RETENTION.md`, `README.md`,
    `server/README.md`, `PLAN.md`.

### Release 0.19.0 (2027-01-02)

- **Comment attachment explicit AI metadata context:**
  - Added shared `commentAttachmentContext` (`common/post_activity.*`) that
    formats bound attachment names, kind/MIME/size and user-provided alt text
    with control/newline sanitization and never includes file bytes.
  - Node `/api/ai/chat` accepts `include_comment_attachments:true` (default
    false) for `comment_chat`, discussion tasks and explicit
    `chat`+`include_comments`, including media-only comments when enabled.
  - Added default-off explicit opt-in toggles in Node Web AI thread chat and
    AI-chat comments context, desktop/Android `AiThreadDialog` and
    `AiDraftDialog` (Regenerate), wired through
    `AppController::loadAiPostContext`; file bytes are never read or sent.
  - Added unit/API/static/QML test updates (`test_comment_attachments`,
    `test_ai_api`, `test_ai_desktop.py`, `test_ai_desktop_ui`) and updated
    `AI.md`, `COMMENT_ATTACHMENTS.md`, `README.md`, `server/README.md` and
    `PLAN.md`.

## Known Remaining Work

High priority (programme):
- Phase 7.6: multi-device identity, key rotation & endorsements — complete (M1–M4, [IDENTITY.md](IDENTITY.md)); next polish is Phase 6/7 UX/ops and mobile integration.
- Phase 6: desktop QML polish — complete (Phase 6.5 plus AppImage/Flatpak recipes, cached video poster thumbnails, shortcuts and accessibility).
- Phase 7: complete (including SSE push events, Unix socket API, systemd/packaging, pin/cache policies and reverse-proxy docs).
- Phase 7.5: complete (M0–M4 plus node-assisted DHT reachability and mobile parent-tunnel reuse); keep extending `tests/multi_peer/` for regressions and future NAT/SSH/Docker profile scenarios.
- Phases 8–10: Windows/macOS portability, Android, iOS.
- Content availability/caching (holder estimates + pins/policies done in 6.5/7.7; DHT replica counts optional) and remaining Peeria branding rename work.

Core hardening:
- Test with real BT clients on the DHT (announce lifetime, seeding behavior).
- uTP (libutp) and BEP-55 holepunch are implemented opt-in; keep live TCP+MSE/PE parity validation and real-client interoperability testing on the roadmap.
- Traffic padding on live flows (framework present, tuning needed).
- DHT mailbox polling (offline message pickup) if wanted; today's outbox requires at least one live connection.
- Legacy PEX live wiring only if prioritized (currently codec-only and not advertised).
- BEP-29 uTP (libutp/LEDBAT, opt-in with TCP fallback), BEP-55 holepunch, BEP-40 peer priority, BEP-44/46 extension, IPv6 dual-stack DHT/peer transport, public v2/hybrid export with BEP-53 selected-file magnets and public-only fallback fetching are implemented; remaining follow-ups are real-client/Android on-device validation and broader roadmap items.

Polish:
- Move EPOLLOUT/EPOLLIN diagnostics behind TRACE.
- Sweep for remaining fixed-size stack buffers in debug/hex paths.

---

## Dependencies

| Dependency | Purpose | How Included |
|------------|---------|-------------|
| jech/dht (fork) | Mainline DHT (BEP-5) + BEP-44 | `core/src/dht_fork/` (vendored + forked) |
| libsodium | Ed25519, SHA-256, crypto_kdf, crypto_kx, generichash, secretbox | FetchContent (robinlinden/libsodium-cmake) |
| OpenSSL | SHA-1 (BT protocol compatibility), BN big-num (DH) | system (find_package) |
| SQLite | Torrent resume, node cache, info_dict persistence | `third_party/sqlite3/` (bundled amalgamation) |
| miniupnpc | UPnP/NAT-PMP port mapping | system lib + `third_party/miniupnpc` compat shim |
| libcurl | HTTPS through SOCKS5 (Tor bootstrap) | find_package |
| OpenSSH server/client | Managed companion SSH gateway + parent reverse tunnels (Phase 7.5 M1) | ✅ `openssh-server` / `openssh-client` in Docker/CI; `server/src/companion.cpp` manages sshd + host keys; parent CLI uses `ssh`/`ssh-keygen`/`openssl` |
| Python 3 (stdlib) | Multi-peer test harness (`tests/multi_peer/`) | system (CI/dev only) |
| libutp | uTP transport (BEP-29) | ✅ bundled `third_party/libutp` (MIT), opt-in |
| Qt6 Quick/QML (+ base Widgets) | Peeria desktop GUI | find_package (desktop only) |
| Android NDK | Android JNI | ⬜ system (via Gradle, Phase 6) |

### Censorship-Resistance Implementation Status

| Priority | Feature | Status |
|----------|---------|--------|
| 1 | Port randomization | ✅ `anti_censor.c` |
| 2 | BEP-42 node ID | 🟨 random node ID via libsodium (BEP-42-style prefix with zero IP; no external-IP binding) |
| 3 | MSE/PE encryption (forced mode) | ✅ verified end-to-end |
| 4 | Multiple bootstrap sources | ✅ 4 hardcoded + DNS resolution + cached DB + Tor |
| 5 | PEX (BEP-11) | 🟨 codec only (`pex.c`); not advertised/live-wired |
| 6 | Tor bootstrap discovery | ✅ `tor_bootstrap.c` (subprocess + libcurl + SOCKS5) |
| 7 | uTP support (libutp) | ✅ opt-in (`--utp`), shared/dedicated UDP sockets, TCP fallback, BEP-55 holepunch |
| 8 | DHT over TCP fallback | ⬜ not started |
| 9 | Traffic padding | ✅ framework (`anti_censor.c` padding + timing) |
| 10 | mDNS local discovery | ✅ `local_disc.c` |
| 11 | BEP-40 peer priority | ✅ DHT `values` candidates sorted by CRC32C priority |
| 12 | Public export v2/hybrid + BEP-53 magnets | ✅ `format=v1\|v2\|hybrid`, selected-file `so=` magnets |

---

## Binary Size Estimate

- Core library: ~200-400KB
- Qt desktop app: ~5-10MB (with Qt libs)
- Peeria Node (headless): ~1-2MB (no Qt)
- Android/iOS app: ~10-20MB with Qt runtime (Phase 9–10)

## Packaging

- **GitHub Releases:** `.github/workflows/release.yml` builds and attaches Linux desktop `.deb`/`.tar.gz`/AppImage/Flatpak, Peeria Node `.deb`/`.tar.gz`, Docker image `antzi/peeria-node:<version>`, signed Android arm64 `.apk`/`.aab` (stable release keystore via repository secrets) and `SHA256SUMS` for `v*` tags.
- **Linux desktop:** Debian packages built for Ubuntu 24.04 and 26.04 (`.deb`) via `scripts/package-peeria-desktop.sh` / `scripts/package-peeria-node.sh`; legacy Qt 6 Widgets app and its `build_deb*.sh`/`debian` packaging retired; AppImage and Flatpak recipes provided by `scripts/package-peeria-appimage.sh`, `scripts/package-peeria-flatpak.sh` and `packaging/flatpak/` (miniupnpc API v17 vs v21 handled by `#if MINIUPNPC_API_VERSION >= 18` compat shim)
- **Peeria Node:** tarball + systemd unit (Phase 7)
- **Windows:** MSI/NSIS; **macOS:** notarized `.dmg` (Phase 8)
- **Android:** APK/AAB; **iOS:** TestFlight/App Store (Phases 9–10)

## Test Suites

| Test | Coverage | Status |
|------|----------|--------|
| `test_bencode` | bencode encode/decode, dict access, edge cases | ✅ 5 tests |
| `test_phase2` | BT wire, MSE, pieces, torrent create, PEX, magnet | ✅ 17 tests |
| `test_phase3` | metadata, magnet parse, BEP-44, auth, trust | ✅ 12 tests |
| `test_phase4` | peer mgr, rate limit, store, mDNS | ✅ 15 tests |
| `test_bep46` | BEP-44 vectors, signed put/get, mutable lookup over the wire | ✅ |
| `test_bep43` | BEP-43 read-only DHT routing-table handling | ✅ |
| `test_bep44_codes` | BEP-44 CAS/error codes/conditional get + BEP-43 queries | ✅ |
| `test_bep_ipv6` | BEP-32/45 dual-stack DHT, `values6`, IPv6 mutable put/get, endpoint helpers, PEX compact6 | ✅ |
| `test_bep_connectivity_api` | Node dual-stack sockets, IPv6 peer/catalog/content transport, BEP-46 IPv6/multi-address record | ✅ |
| `test_sharing` | integration: two daemons share/download | ✅ |
| `test_mse_initiator` | integration: MSE client fetches metadata + piece | ✅ |
| `test_msg` | two-process LAN discovery, chat, torrent auto-download | ✅ |
| `test_peeria_models` | QML bridge models: roles, updates, refresh preservation, transfer availability/pin/search and message delivery status | ✅ |
| `test_actions` | daemon action queue wrap/ring buffer concurrency and shutdown regression | ✅ |
| `test_node_api` | headless `p2ppd` API smoke: health, contacts, profile, auto-share, backup-all, posts/media streaming, embedded message media, persistence, SIGTERM | ✅ |
| `test_multi_peer` | headless multi-peer harness: `smoke` (2 peers), `social` (5 nodes / 4-peer graph, media/re-share/reactions/stats/messages/observer isolation), `offline` (queued delivery + restart persistence) | ✅ |
| `test_companion_ssh` | Phase 7.5 M1: managed OpenSSH gateway, signed parent pairing, reverse tunnel post/media/reaction traffic, no-open-relay restrictions, unpair revocation (requires `sshd`/`ssh`) | ✅ |
| `test_parent_mirror` | Phase 7.5 M2: signed v3 post/re-share mirroring, media upload/hash verification, embedded re-share media, companion restrictions, non-parent non-retention, tampered signature rejection, restart persistence, selective/all unpin (requires `sshd`) | ✅ |
| `test_companion_mailbox` | Phase 7.5 M3: SSH-forwarded signed control channel, heartbeat/presence, auth replay/timestamp/identity rejection, E2E sealed mailbox message/event envelopes with parent decryption, dedupe, quota eviction, partial acks, restart persistence, unpair clear (requires `sshd` + libsodium runtime) | ✅ |
| `test_companion_hardening` | Phase 7.5 M4: multi-device parent SSH keys, sshd `MaxSessions`/idle config, signed control status/fingerprint revocation, session termination, admin API revocation, last/unknown key rejection, unpair cleanup (requires `sshd`/`ssh`) | ✅ |
| `test_device_identity` | Phase 7.6 M1: device certs (Ed25519/X25519, capabilities, expiry/max-lifetime/tamper), algorithm-tagged keys/key IDs, root rotation-chain rollback/fork/gap/expiry rules, witnesses, encrypted recovery backup, signed event/message/profile envelopes | ✅ |
| `test_endorsement` | Phase 7.6 M4: root/device-signed endorsements, claims, content-id determinism, tamper/expiry/future/self/root-mismatch checks, missing `endorse` capability rejection, withdrawal signing/verification/tamper | ✅ |
| `test_multi_device_identity` | Phase 7.6 M1+M2 `device` scenario: simulated delegated phone under root `identity_id`; v4 post + media verified same person by contact; signed reaction/message envelopes both directions; legacy v3 still verifies; restart persistence; tampered device cert startup rejection; OpenSSL v4 canonical check; pairing request/approve + paired device startup; renewal/expiry warning; revocation; signed directory; backup export; root rotation + witness accept/reject + chain persistence/restart; rotated-root handshake reconnect and contact-verified v4 post (also `mirror` covers directory upload/revocation/rollback/revoked post rejection + automatic companion directory update/witness; `mailbox` covers per-device payloads and device-signed control v2 accept/replay/revoke) | ✅ |
| `test_multi_device_sync` | Phase 7.6 M3 `sync` scenario: two-way encrypted own-device state sync (profile, contacts, messages, read state, own post descriptor, reactions/stats), delegated device-signed profile update propagated to primary/contact, automatic directory exchange + root witness collection, fan-out to both linked devices with dedupe, automatic multi-endpoint contact reconnect after phone restart via cached endpoint + directory renewal, and conflicting root-chain fork detection/rejection with persisted alert + Web UI fork warning surface | ✅ |
| `test_install_preflight` | Host preflight inventory (native/container/Docker/ports/names), first-primary native vs secondary container policy, update prompt/`--update` preservation, auto-selected free names/ports, companion container policy, hardening merge/backup static checks | ✅ |
| `test_vps_hardening` | Preparatory VPS cloud-init SSH/user hardening, persistent hardened per-worker systemd unit (`DynamicUser`/`StateDirectory`/`NoNewPrivileges`/`ProtectSystem=strict`/`ProtectHome`/`Restart=on-failure`), env-file worker API token not in argv, cloud-init YAML/`bash -n` validity, per-worker token generation/provider result and Docker token/redaction handling | ✅ |
| `test_worker_controller_api` | Primary-node child-worker controller API: provider config/env-only secrets, per-worker API tokens stored in mode-0600 state and hidden from APIs/jobs/audit/logs, token-authenticated worker calls, deploy/dry-run/jobs, signed enrollment/connect/collection assignment, scale/drain/remove, restart persistence, daily budget, local provider env-only token + cleanup, unreachable/ready health reconciliation, backward-compatible tokenless providers and audit sanitization | ✅ |
| `test_link_preview` | Shared URL extraction/normalization/SSRF guards, video-platform detection, OpenGraph/oEmbed/PeerTube parsing and safe HTML linkification | ✅ |
| `test_link_preview_services` | Desktop async link preview fixture fetch/cache/thumbnail/disabled-mode/SSRF rejection and direct/yt-dlp video resolver | ✅ |
| `test_link_preview_api` | Peeria Node `/api/link-preview` cache/thumbnail/opt-out/SSRF guards, direct/yt-dlp resolve fallback and embedded Web UI preview/video/streaming surface | ✅ |
| `test_core_thread_catalog` | Daemon-thread catalog publish + loopback media stream server token auth, HEAD/full/suffix/Range/416 and traversal checks | ✅ |
| `test_multi_peer_endorsements` | Phase 7.6 M4 `endorse` scenario: multi-claim endorsement propagation, graph-relative trusted count/unendorsed warnings, endorser root rotation survival + contact witness co-signing, untrusted/Sybil forwarded endorsement excluded from trusted count, non-endorser withdrawal rejected, withdrawal under rotated chain, delegated device-signed endorsement with embedded cert/chain proof, device without `endorse` capability rejected, Web UI endorsement/warning surface (also `mailbox` covers sealed companion mailbox endorsement relay) | ✅ |
| `test_bep40` | BEP-40 canonical peer priority IPv4/IPv6 mask CRC32C vectors and invalid-argument handling | ✅ |
| `test_media_sanitize` | JPEG/PNG/WebP metadata stripping (EXIF/XMP/IPTC/text/comments, WebP RIFF/VP8X updates), truncated/random-input robustness and invalid/unsupported inputs | ✅ |
| `test_seed_at_rest` | Node seed-at-rest key validation (length, missing, outside data dir), encrypted roundtrip/tamper/wrong-key/truncation, plaintext migration/removal and `.enc`-without-key fail-closed checks | ✅ |
| `test_seed_at_rest_api` | Node `--seed-key-file`/`node.conf`/`PEERIA_SEED_KEY_FILE` startup, encrypted identity/root seed files, recovery export, root rotation/restart, fail-closed wrong/missing/inside-data keys, key-path import/attachment blocking and migration | ✅ |
| `test_node_file_at_rest` | `PEF1` blob/key validation/roundtrip/tamper/wrong-key/truncated checks, atomic mode-0600 writes, plaintext migration and fail-closed reads | ✅ |
| `test_node_file_at_rest_api` | Node messages log/rotation, AI config/sync state, backup vault targets and worker controller encrypted at rest, restart persistence, rotation/worker-state handling and legacy plaintext migration | ✅ |
| `test_locale_json` | Comma-decimal C++ global locale and C `LC_NUMERIC` JSON parse/serialize plus AI config/status/chat JSON regression checks | ✅ |
| `test_ci_hardening` | CI workflow/script static checks for ASan+UBSan job, locale generation/regression batch, fuzz coverage and locale-safe JSON parser | ✅ |
| `test_comment_attachments` / `test_ai_api` / `test_ai_desktop_ui` | Comment attachment metadata context formatting/sanitization, default-off or opt-in Node API/Web behavior, no file bytes sent, and desktop/Android thread/draft opt-in toggles | ✅ |
| `test_collection_torrent` | Deterministic public collection v1/v2/hybrid torrent mapping (BEP-47 padding, BEP-52 file tree/piece layers, v1/v2 infohashes), SHA-1/SHA-256 verification against signed manifest, magnets, BEP-53 selected-file `so=` indices and unsafe/invalid rejection | ✅ |
| `test_public_export_api` | Node explicit public collection export guards (confirm flag, public_url, discoverable author post, comment-attachment rejection), v1/v2/hybrid format switching, tokenless torrent/WebSeed Range/HEAD serving, selected-file magnet endpoint (padding indices, v2-only rejection), restart persistence/regeneration, removal and Web UI controls | ✅ |
| `test_public_fallback_api` | Explicit public-only WebSeed/torrent_url/local-export fallback fetch, signed discoverable author eligibility, SSRF/private opt-in guard, tampered-block rejection without storage, idempotency and verified file serving | ✅ |
| `test_utp_api` | Opt-in BEP-29 uTP shared DHT/UDP socket transport, bulk catalog transfer, TCP fallback, extension advertisement and BEP-55 holepunch/NoSelf/disabled-uTP guards | ✅ |
| `test_release_artifacts` | Release artifact `.torrent`/magnet/BEP-19 WebSeed generation, canonical info hash/piece verification, manifest determinism and download-page/release-workflow wiring | ✅ |

Run with: `ctest --test-dir build` (unit/integration incl. `test_device_identity`/`test_endorsement`/`test_multi_peer`/`test_multi_device_identity`/`test_multi_device_sync`/`test_multi_peer_endorsements`, plus `test_companion_ssh`/`test_parent_mirror`/`test_companion_mailbox`/`test_companion_hardening` when OpenSSH is available) or `scripts/run-multi-peer-tests.sh [--scenario smoke|social|offline|device|sync|endorse|companion|mirror|mailbox|hardening|all] [--keep]`; manual two-process harnesses: `tests/run_mse_test.sh`, `tests/run_sharing_test.sh`. CI workflow `.github/workflows/ci.yml` installs OpenSSH and runs the build and test suite on push/PR.

## Repository

- GitHub: `git@github.com:antzi/p2pp.git` (private; default/working branch `master`; repository name kept `p2pp`, product brand **Peeria**)
- Docs: [README.md](README.md) · [BRANDING.md](BRANDING.md) · [IDENTITY.md](IDENTITY.md) · [INSTALL.md](INSTALL.md) · [server/README.md](server/README.md)
- LICENSE at repo root
