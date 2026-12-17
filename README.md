# Peeria

> **Your people. Your media. Your network — nobody else's.**

Peeria is a **free, independent, censorship‑resistant peer‑to‑peer social network, media‑sharing and messaging app**. It has no central service provider, no accounts server and no gatekeepers: every participant is a peer, and everything is published, found and exchanged directly between peers.

The GitHub repository keeps its original working name **p2pp** for continuity; the product, user interface and documentation use the **Peeria** brand.

---

## Why Peeria

- **Independent by design.** No company operates Peeria. Peer discovery uses the BitTorrent Mainline DHT, local network discovery and relayed store‑and‑forward ("outbox") messages. There is no service that can be shut down to silence the network.
- **Censorship‑free by architecture.** Nothing is hosted on a central server, and there is no phone number, e‑mail or account provider required. Profiles are authenticated by Ed25519 key pairs.
- **Social, media and messaging in one place.** A familiar feed of media shared by your contacts, private text messaging, contact management and a full BitTorrent client for downloading and seeding.
- **Resilient storage.** Published content is cached and mirrored across peers, and can be backed up on **Peeria Node** — an always‑on headless server the user runs on a VPS, NAS or Raspberry Pi. Content stays available for as long as at least one peer holds a copy, which makes it very hard to erase.
- **Private‑ready.** Identity is already based on public/private key pairs, so stronger privacy features (such as end‑to‑end encrypted chats) can be added on top without changing the architecture — to be added according to user demand.

Read the full brand identity in [BRANDING.md](BRANDING.md) and the roadmap in [PLAN.md](PLAN.md).

---

## Current features

- **BitTorrent core (C):** DHT (BEP‑5) with BEP‑44 mutable/immutable items and BEP‑46 torrent publishing (SHA‑1 targets, Ed25519 signatures, token‑authenticated puts), BitTorrent wire protocol, MSE/PE encryption, BEP‑9 metadata exchange, piece management, torrent creation, magnet links, seeding, resume and persistence (SQLite).
- **Contacts & identity:** Ed25519 identity, profile publishing (profile torrent + BEP‑46 record announcing address and connectivity status), contact list with rename, per‑contact *auto‑download*.
- **Discovery & NAT traversal:** DHT, LAN discovery beacons, UPnP port mapping, connectivity status (strict NAT / NAT with opened ports / direct) that is republished as the network changes, direct connects, and an **outbox** store‑and‑forward relay so leechers can ask a peer behind a strict NAT to connect back.
- **Sharing:** seed files, auto‑share a folder (optionally including sub‑folders), announce seeding lists to contacts, pull contacts' profiles automatically, browse torrents announced by contacts and download them.
- **Messaging:** contact‑to‑contact chat with delivery queueing, identity verification, deduplicated outbox delivery and retry.
- **Peeria desktop app (Qt 6 Quick/QML, Linux):** new dark-first adaptive shell (`peeria_desktop`) with left navigation rail on wide windows and bottom tab bar on compact widths; **Feed** (media shared by contacts), **Messages** (conversations, unread badges, chat thread), **People** (contacts, add/edit/remove, auto-download), **Transfers** (downloads + seeding in one list), **Profile** (identity, display name, publish profile + magnet, regenerate) and **Settings** (auto-share folder, network, about). Data lives in `~/.peeria` (migrates from `~/.p2pp`).
- **Legacy desktop app (Qt 6 Widgets, Linux):** existing tabbed UI (`p2pp_desktop`) kept buildable during the transition.

---

## Project layout

```
core/          C core engine (libp2pp): DHT, BitTorrent, crypto, messaging, discovery, persistence
desktop/       Qt 6 Widgets desktop app (legacy, kept during transition)
desktop-qml/   Peeria Qt 6 Quick/QML desktop app + C++ bridge/models (peeria_desktop)
qml/           shared Qt Quick/QML UI module (theme tokens, shell, components, pages, dialogs)
server/        (planned) headless daemon + Peeria Node + local Web API/UI
android/       (planned) Android application
tests/         unit and integration tests
```

---

## Building (Linux desktop)

Prerequisites: CMake ≥ 3.20, a C/C++17 compiler, libsodium/OpenSSL, sqlite3 (bundled), miniupnpc, and Qt 6 — Widgets (`qt6-base-dev`) for the legacy app plus Quick/QML (`qt6-declarative-dev`, `qml6-module-qtquick-controls`, `qml6-module-qtquick-dialogs`, `qml6-module-qtquick-layouts`, `qml6-module-qtquick-window`, `qml6-module-qtquick-templates`, `qt6-svg-plugins`) for Peeria.

```sh
cmake -S . -B build          # configure first
cmake --build build -j$(nproc)
./build/desktop-qml/peeria_desktop   # Peeria (Qt Quick/QML)
./build/desktop/p2pp_desktop         # legacy Qt Widgets UI
```

- Run unit tests: `ctest --test-dir build`
- Core only (no GUI): `cmake -S . -B build -DP2PP_NO_DESKTOP=ON`
- Skip the QML desktop app: `cmake -S . -B build -DP2PP_QML_UI=OFF`
- Data directory: `~/.peeria` (existing `~/.p2pp` data is copied over on first run).
- More detail, packaging (`.deb` via Docker) and troubleshooting: see [INSTALL.md](INSTALL.md).

---

## Roadmap

Phase 6 — the **Qt 6 Quick/QML** Peeria desktop UX — is in progress: the shared QML shell, C++ bridge/models and all six pages (Feed, Messages, People, Transfers, Profile, Settings) are working against the core. Remaining: media previews/player, availability indicators, notifications, onboarding/search and packaging. Next up is the headless **Peeria Node**, then Windows/macOS, Android and iOS. See [PLAN.md](PLAN.md) for the full phased plan.

## Repository

- GitHub: `git@github.com:antzi/p2pp.git` (branch: `master`)
- License: see [LICENSE](LICENSE)
