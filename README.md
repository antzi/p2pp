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
- **Desktop app (Qt 6, Linux):** Feed/Browse, Torrents (downloads + seeding in one list), Messages, Profile, Contacts, Tools → Settings, persistent downloads and resume.

---

## Project layout

```
core/          C core engine (libp2pp): DHT, BitTorrent, crypto, messaging, discovery, persistence
desktop/       Qt 6 desktop application
server/        (planned) headless daemon + Peeria Node + local Web API/UI
qml/           (planned) shared Qt Quick/QML UI for desktop and mobile
android/       (planned) Android application
tests/         unit and integration tests
```

---

## Building (Linux desktop)

Prerequisites: CMake ≥ 3.20, a C/C++17 compiler, Qt 6 Widgets (`qt6-base-dev`), libsodium/OpenSSL, sqlite3 (bundled), miniupnpc.

```sh
cmake -S . -B build          # configure first
cmake --build build -j$(nproc)
./build/desktop/p2pp_desktop
```

- Run unit tests: `ctest --test-dir build`
- Core only (no GUI): `cmake -S . -B build -DP2PP_NO_DESKTOP=ON`
- More detail, packaging (`.deb` via Docker) and troubleshooting: see [INSTALL.md](INSTALL.md).

---

## Roadmap

The next major milestone is a modern **Qt 6 Quick/QML** user interface shared across all platforms, followed by the headless **Peeria Node**, then Windows/macOS, Android and iOS. See [PLAN.md](PLAN.md) for the full phased plan.

## Repository

- GitHub: `git@github.com:antzi/p2pp.git` (branch: `master`)
- License: see [LICENSE](LICENSE)
