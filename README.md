# Peeria

> **Your people. Your media. Your network — nobody else's.**

Peeria is a **free, independent, censorship‑resistant peer‑to‑peer social network, media‑sharing and messaging app**. It has no central service provider, no accounts server and no gatekeepers: every participant is a peer, and everything is published, found and exchanged directly between peers.

The GitHub repository keeps its original working name **p2pp** for continuity; the product, user interface and documentation use the **Peeria** brand.

---

## Why Peeria

- **Independent by design.** No company operates Peeria. Peer discovery uses the BitTorrent Mainline DHT, local network discovery and relayed store‑and‑forward ("outbox") messages. There is no service that can be shut down to silence the network.
- **Censorship‑free by architecture.** Nothing is hosted on a central server, and there is no phone number, e‑mail or account provider required. Profiles are authenticated by Ed25519 key pairs.
- **Social, media and messaging in one place.** A familiar feed of signed catalog posts and Merkle-verified media collections shared by your contacts, private text messaging, contact management and peer-to-peer content distribution.
- **Resilient storage.** Published content is cached and mirrored across peers, and can be backed up on **Peeria Node** — an always‑on headless server the user runs on a VPS, NAS or Raspberry Pi. Content stays available for as long as at least one peer holds a copy, which makes it very hard to erase.
- **Private‑ready.** Identity is already based on public/private key pairs, so stronger privacy features (such as end‑to‑end encrypted chats) can be added on top without changing the architecture — to be added according to user demand.

Read the full brand identity in [BRANDING.md](BRANDING.md), the planned multi-device identity / key rotation / endorsements design in [IDENTITY.md](IDENTITY.md) and the roadmap in [PLAN.md](PLAN.md).

---

## Current features

- **BitTorrent core (C):** DHT (BEP‑5) with BEP‑44 mutable/immutable items and BEP‑46 torrent publishing (SHA‑1 targets, Ed25519 signatures, token‑authenticated puts), BitTorrent wire protocol, MSE/PE encryption, BEP‑9 metadata exchange, piece management, torrent creation, magnet links, seeding, resume and persistence (SQLite).
- **Contacts & identity:** Ed25519 identity, profile publication (signed catalog profile entry + BEP‑46 record announcing address and connectivity status), contact list with rename, per‑contact *auto-download*. **Multi-device identity (Phase 7.6 M1–M4):** delegated per-device certificates under a stable root identity (`device.seed` + root-signed `device_cert.json` + `root_chain.json`), one-time-code device pairing (`/api/devices/pair/*` + `scripts/peeria-device-pair.py`), root-signed device directory with renewal/revocation/key-rotation, root-key rotation with persisted rotation chain/witness acceptance and encrypted recovery backup export, Web UI/desktop device management and expiry warnings, signed catalog feed entries/collections sealed by device certificates with chain proof, message/profile/directory/sync/endorsement envelopes, peer handshake root/cert/chain verification, companion directory/revocation/per-device sealed mailbox payloads and device-signed control v2; automatic contact directory + witness exchange, BEP-46 device endpoint resolution and multi-endpoint contact connections, message fan-out/dedupe with offline delivery, encrypted own-device state sync (contacts, conversations/read state, catalog feed sync, profile), device-signed profile updates, automatic companion directory upload + rotation witnesses and fork warnings in the Web UI, signed cross-person endorsements (`peeria-endorsement-v1`) with claims/withdrawal, graph-relative trust summaries/warnings and companion mailbox relay, plus core rotation/witness/backup primitives.
- **Discovery & NAT traversal:** DHT, LAN discovery beacons, UPnP port mapping, connectivity status (strict NAT / NAT with opened ports / direct) that is republished as the network changes, direct connects, and an **outbox** store‑and‑forward relay so leechers can ask a peer behind a strict NAT to connect back.
- **Catalog & collections (Phase 7.8 clean-slate redesign):** append-only signed author feed logs batched into immutable segments, cursor-paginated catalog feed sync, immutable multi-file collections with SHA-256 Merkle block trees and selective verified block fetch/serve, independent peer seeding/caching within quota, collections pins/pruning, worker pools with restricted delegated certificates and failure-domain-aware placement, auto-deployment/auto-scaling provisioners (Hetzner/DigitalOcean VPS workers include a preparatory cloud-init hardening step creating a key-only sudo `deploy` user, disabling root/password SSH and validating/reloading sshd; `scripts/harden-peeria-vps.sh` performs the same hardening on an existing VPS), and folder-to-collection sharing with a catalog-only Web UI. Legacy post-descriptor/torrent feed and companion mirror paths are retired.
- **Messaging:** contact‑to‑contact chat with delivery queueing, identity verification, deduplicated outbox delivery and retry.
- **Link previews, video cards & progressive media:** links in feed posts, reposts/embedded posts and message threads are safely linkified and enriched with locally cached link previews on both the Qt Quick desktop app and the Peeria Node Web UI, keyed by normalized URL with no feed/message schema change. Recognized video platforms (YouTube, Vimeo, PeerTube, Dailymotion, Rumble, BitChute, plus direct audio/video URLs) render thumbnail/video cards with embedded or fullscreen playback in the media theater; an optional `yt-dlp` executable (`PEERIA_YTDLP_BIN` or `PATH`) resolves platform streams in-app and falls back to the system browser when unavailable or on failure. Previews are automatic by default with strict SSRF guards (http(s)-only, no credentials/non-standard ports/local or private IPs, checked redirects, size/time limits) and an opt-out setting in desktop Settings and Node Web UI. Shared catalog audio/video files stream progressively over HTTP Range while blocks are still downloading — the desktop uses a loopback tokenized range server and the Node upgrades `/api/catalog/collections/<id>/files/<path>` to fetch and wait for needed blocks on demand, protecting active streams from cache pruning. Cross-origin preview thumbnails are fetched/cached server-side; browser/desktop text rendering escapes all content.

- **Peeria Node headless server (`p2ppd`):** runs the same core without Qt on a VM, NAS, Raspberry Pi or Docker; config/CLI/env vars, persistent identity/profile/contacts/catalog state, auto-share folder publishing signed catalog collections and feed posts, catalog-native backup-all/contact auto-fetch caching, parent-only catalog companion mirror, local message log, optional API token, embedded dark Web UI and JSON HTTP API. The catalog-only Web UI shows signed feed entries with media collection fetch/pin links, profile publish, Collections, people/endorsements, messages and device/companion settings. Companion nodes also provide node-assisted UDP/DHT reachability (announcing the parent tunnel endpoint from the node's own public DHT socket) and paired parent tunnel reuse for delegated/mobile nodes (`--parent-tunnel`, `peeria-companion.py tunnel --reuse`). Ships with a multi-stage `Dockerfile`, `docker-compose.yml` and healthcheck; SSE event push, optional Unix-socket API, persistent collection pins/cache quota, standalone systemd unit and reverse-proxy docs — see [server/README.md](server/README.md).
- **Peeria desktop app (Qt 6 Quick/QML, Linux):** new dark-first adaptive shell (`peeria_desktop`) with left navigation rail on wide windows and bottom tab bar on compact widths; **Feed** (signed catalog posts, reactions/reposts, inline collection media previews with cached large-video poster frames), **Messages** (conversations, unread badges, chat thread, catalog collection media attachments, Ctrl+Return send), **People** (contacts, add/edit/remove, endorsements, auto-download), **Transfers** (catalog collections with verified block progress, pin/cache state), **Profile** (identity, display name, publish signed catalog profile entry) and **Settings** (auto-share catalog collection folder, network, keyboard shortcuts, about). Global shortcuts (Ctrl+1–7, Ctrl+N, Ctrl+F/Ctrl+K, Ctrl+,, Ctrl+Return, video play/seek keys) and keyboard-focusable controls with accessibility names/roles cover the UI. Data lives in `~/.peeria`. Packaging: `.deb`/tarball, plus AppImage (`scripts/package-peeria-appimage.sh`) and Flatpak (`scripts/package-peeria-flatpak.sh`, `packaging/flatpak/`) recipes.

---

## Project layout

```
core/          C core engine (libp2pp): DHT, BitTorrent, crypto, messaging, discovery, persistence
server/        Peeria Node headless server (p2ppd): config/CLI, JSON HTTP API, embedded Web UI
IDENTITY.md    planned multi-device identity: device certs, root/device key rotation, witnesses, endorsements
desktop-qml/   Peeria Qt 6 Quick/QML desktop app + shared C++ daemon/catalog bridge/models (peeria_desktop)
qml/           shared Qt Quick/QML UI module (theme tokens, shell, components, pages, dialogs)
Dockerfile     multi-stage Peeria Node container image (Ubuntu 24.04, non-root, healthcheck)
docker-compose.yml  ready-to-deploy VM/container setup
scripts/       install/helper scripts: VM installer, .deb/tarball packaging, release builder
.github/       CI workflows (tag releases build Linux packages + push Docker Hub image)
android/       (planned) Android application
tests/         unit and integration tests
```

---

## Building (Linux desktop)

Prerequisites: CMake ≥ 3.20, a C/C++17 compiler, libsodium/OpenSSL, sqlite3 (bundled), miniupnpc, and Qt 6 base/Widgets (`qt6-base-dev`) plus Quick/QML and multimedia (`qt6-declarative-dev`, `qml6-module-qtquick-controls`, `qml6-module-qtquick-dialogs`, `qml6-module-qtquick-layouts`, `qml6-module-qtquick-window`, `qml6-module-qtquick-templates`, `qml6-module-qtmultimedia`, `libqt6svg6`) for Peeria.

```sh
cmake -S . -B build          # configure first
cmake --build build -j$(nproc)
./build/desktop-qml/peeria_desktop   # Peeria (Qt Quick/QML)
```

- Run unit tests: `ctest --test-dir build` (includes the headless multi-peer testbed `test_multi_peer`; run scenarios directly with `./scripts/run-multi-peer-tests.sh [--scenario smoke|social|offline|all]`, see [tests/multi_peer/README.md](tests/multi_peer/README.md))
- Core + headless Peeria Node only (no Qt): `cmake -S . -B build -DP2PP_NO_DESKTOP=ON && cmake --build build --target p2ppd`
- Skip the QML desktop app: `cmake -S . -B build -DP2PP_QML_UI=OFF`
- Data directory: `~/.peeria` (existing `~/.p2pp` data is copied over on first run).
- One-command server install (Ubuntu/Debian VM): `./scripts/install-peeria-node.sh` (uses `sudo` to install Docker/Compose, writes `/opt/peeria-node/docker-compose.yml`, `.env.example`, `.env`, builds/starts the container and opens UFW/firewalld when active). Options and details: [scripts/README.md](scripts/README.md).
- Docker Hub image: `docker pull antzi/peeria-node:latest` (also `:0.1.0`). `docker compose up -d --build` in the repo root also works → Web UI on `http://<host>:8787/`. See [server/README.md](server/README.md) for configuration, API and testing with the desktop app.
- Release packages: `./scripts/release.sh [VERSION]` builds Linux `.deb`/`.tar.gz` artifacts; pushing a `vX.Y.Z` tag triggers `.github/workflows/release.yml` to build packages, push the Docker Hub image and attach binaries to the GitHub Release. See [scripts/README.md](scripts/README.md).
- More detail, packaging (`.deb`/tarball via `scripts/package-peeria-desktop.sh` and `scripts/package-peeria-node.sh`) and troubleshooting: see [INSTALL.md](INSTALL.md).

---

## Roadmap

Phase 6 — the **Qt 6 Quick/QML** Peeria desktop UX — now has a post-based feed (text + media, attach-existing gallery, re-shares, reactions/stats, inline image zoom/video/audio previews) and media-embedding messages in addition to People, Transfers, Profile and Settings. Phase 7 — the headless **Peeria Node** (`p2ppd` + JSON HTTP API + embedded Web UI with the same rich feed/messages + backup-all mode + Docker image) — is available for VM/container deployment and testing alongside the desktop app. Phase 7.5 now includes the headless multi-peer testbed (`tests/multi_peer/`), the **companion SSH gateway** (managed OpenSSH reverse tunnel for the parent user, signed parent pairing, no open relay; Docker image includes OpenSSH, parent helper `scripts/peeria-companion.py`), **signed parent-only post mirroring/re-sharing** (v3 Ed25519 post signatures, parent upload/unpin API, quota, no durable mirroring of other contacts’ posts) the **SSH-forwarded signed control channel + E2E encrypted offline mailbox** (heartbeat/presence, libsodium sealed envelopes, TTL/quota/dedupe/acks) and **companion hardening/operations** (multi-device parent SSH keys with fingerprints and revocation, sshd session/idle limits, Web UI device/mirror/unpin/presence/mailbox panels, `docker-compose.companion.yml` override, installer `--companion` flags and the `hardening` multi-peer scenario). **Phase 7.6 (complete, design in [IDENTITY.md](IDENTITY.md))** adds a stable person identity across desktop and mobile through a root identity plus time-limited delegated device certificates, CA-style key rotation (device certs ≤2y, root generations default 5y with overlapping dual-signed rotation chains, peer witnesses and fork detection), algorithm-tagged formats for future/post-quantum migration, encrypted recovery backup, and stable-identity cross-person endorsements (web of trust with claims, withdrawal/expiry and trust relative to your contacts). **M1, M2, M3 and M4 are implemented:** algorithm-agile device-cert/root-rotation/witness formats, encrypted backup, delegated `p2ppd`/desktop mode with v4 posts + signed event/message envelope chain proofs, legacy v3 compatibility, companion mirror v4 acceptance, one-time-code pairing + `peeria-device-pair.py`, root-signed device directory with renewal/revocation/key rotation and Web UI/desktop expiry warnings, root-key rotation with persisted rotation chain/witness acceptance/recovery backup export, companion directory/revocation/per-device sealed mailbox payloads and device-signed control v2, automatic directory/witness exchange, multi-endpoint device resolution, fan-out/dedupe/offline delivery, encrypted own-device state sync, device-signed profile updates, automatic companion directory updates/witnesses, fork warnings in the Web UI, and signed cross-person endorsements/withdrawals with graph-relative trusted-contact summaries and desktop/Web endorsement UI, plus the extended `device`/`sync`/`endorse`/`mirror`/`mailbox` multi-peer scenarios. Phase 7.7 adds SSE push events, a Unix socket API, transfer pins/cache quota controls, systemd/reverse-proxy docs; Phase 6.5 adds desktop search, onboarding, availability holders, transfer pins, delivery states, tray notifications and desktop tarball packaging. Phase 7.8 is a clean-slate network redesign for millions of peers and hundreds of posts/day: batched signed feed segments, multi-file Merkle collections with block-range swarming, bounded ephemeral transfer sessions, catalog-based companion mirroring, and auto-deployable worker pools under one identity with failure-domain-aware placement; legacy server post-descriptor/feed, companion mirror torrent paths and the legacy Qt 6 Widgets desktop app are retired — see [CATALOG.md](CATALOG.md). Phase 6 polish is complete (AppImage/Flatpak recipes, cached large-video poster thumbnails, shortcuts and accessibility), and companion node-assisted UDP/DHT reachability plus mobile parent-tunnel reuse are implemented. Next: Phase 8 Windows/macOS, Phase 9 Android and Phase 10 iOS. See [PLAN.md](PLAN.md), [IDENTITY.md](IDENTITY.md) and [server/README.md](server/README.md).

## Repository

- GitHub: `git@github.com:antzi/p2pp.git` (branch: `master`)
- License: see [LICENSE](LICENSE)
