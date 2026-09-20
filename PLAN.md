# p2pp — P2P Media Sharing Daemon

A background daemon (C) that participates in the BitTorrent Mainline DHT network (BEP-5) with BEP-44 extensions for metadata storage, and uses the BitTorrent wire protocol for file transfer. Cryptographic author authentication for published media. Platform-specific GUIs: Qt6 desktop app and Android app.

## Project Status

**Phase 1–4 (core daemon): COMPLETE** — all unit tests passing (bencode 5, phase2 17, phase3 12, phase4 15).

**Phase 5 (Qt6 desktop app): COMPLETE** — builds and links against the core library.

**Phase 6 (Android app): NOT STARTED** — `android/` contains only empty stub directories.

**Integration verification:**
- MSE/PE initiator test (`test_mse_initiator` + `run_mse_test.sh`): **PASS** — full MSE key exchange → BT handshake → ext handshake → BEP-9 metadata fetch → piece download works end-to-end.
- Two-daemon sharing test (`test_sharing` + `run_sharing_test.sh`): **PASS** — torrent creation, magnet exchange, DHT/direct connect, BT handshake, peer connection, file transfer.
- External BT clients: connect, exchange ext handshake (ut_metadata, ut_pex) — after the hex-buffer overflow fix, no crash.

---

## Decisions

| Decision | Choice |
|----------|--------|
| BEP-44 approach | Fork `jech/dht`, add BEP-44 natively (Option B) |
| Persistence | SQLite (bundled amalgamation) |
| GUI | Qt6 desktop + Android (NDK/JNI) |
| Build system | CMake |
| Crypto | libsodium (Ed25519 + SHA-256, crypto_kdf, crypto_kx, crypto_generichash, crypto_secretbox) + OpenSSL (SHA-1 for BT, BN for DH) |
| Event loop | epoll (Linux, fd-indexed, level-triggered), poll fallback |
| Threading | C event loop in worker thread (QThread / pthread) |
| Author auth | BEP-44/46 + Ed25519 key hierarchy + TOFU trust |
| Tor | External subprocess + SOCKS5 + libcurl (bootstrap discovery only) |
| UPnP / NAT-PMP | System libminiupnpc (compat shim for v17 vs v21 API) |
| Network | Forced MSE/PE, port randomization, BEP-42 no longer used (no external IP), randomize via libsodium |

---

## Project Structure

```
p2pp/
├── CMakeLists.txt
├── PLAN.md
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
├── desktop/
│   ├── CMakeLists.txt
│   ├── p2pp.desktop
│   ├── p2pp.svg
│   └── src/
│       ├── main.cpp
│       ├── mainwindow.cpp
│       ├── mainwindow.h
│       ├── core_thread.cpp
│       ├── core_thread.h
│       ├── share_dialog.cpp
│       ├── share_dialog.h
│       ├── contacts_tab.cpp
│       ├── contacts_tab.h
│       ├── download_panel.cpp
│       ├── download_panel.h
│       ├── seeding_tab.cpp
│       ├── seeding_tab.h
│       ├── profile_tab.cpp
│       ├── profile_tab.h
│       ├── message_panel.cpp
│       ├── message_panel.h
│       └── p2pp_compat.h          (extern "C" wrapper)
├── android/
│   └── app/src/                   (stub — empty, Phase 6 not started)
├── debian/                        (packaging for Ubuntu 24.04 + 26.04)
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
    ├── run_sharing_test.sh
    └── run_mse_test.sh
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
| 2 | BEP-42 node ID (CRC32C of external IP) | Low | High |
| 3 | MSE/PE encryption (forced mode) | Medium | High |
| 4 | Multiple bootstrap sources (4 hardcoded + DNS + cached DB + Tor) | Low | High |
| 5 | PEX (BEP-11) | Low | Medium |
| 6 | Tor bootstrap discovery | Medium | High |
| 7 | uTP support (libutp) | Medium | High |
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
  - PEX (BEP-11)
  - Embedded bootstrap in torrent metadata

Layer 4: Network Identity
  - BEP-42 (node ID = CRC32C of external IP)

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

**Gap**: No existing app combines BT DHT for content discovery + cryptographic author authentication + media sharing + social features in a fully P2P daemon. This is p2pp's differentiation.

---

## Implementation Phases

Status legend: ✅ done, ⏳ in progress, ⬜ not started

### Phase 1: Core Infrastructure + Anti-Censorship Basics ✅
1. ✅ CMake project setup with dependencies (libsodium, SQLite bundled, jech/dht fork)
2. ✅ Event loop abstraction (epoll + poll fallback)
3. ✅ Fork `jech/dht`, integrate into build
4. ✅ Bootstrap manager (hardcoded nodes, DNS resolution, cached-node support via SQLite)
5. ✅ Anti-censorship basics: port randomization, BEP-42 node ID, forced MSE/PE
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
15. ✅ PEX (BEP-11)
16. ⬜ uTP support (libutp) — deferred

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

### Phase 6: Android App ⬜
37. ⬜ Android project setup (Gradle + NDK)
38. ⬜ JNI bridge (jni_bridge.c)
39. ⬜ P2PPService (Foreground Service)
40. ⬜ MainActivity with tabs (Browse, Share, Messages)
41. ⬜ ViewModel + StateFlow for UI state

### Recent Fixes / Hardening (post-phase work)
- **BEP-9 metadata serving**: response now encodes the info-dict as a proper `"data"` bencode string key inside the dict (was: raw bytes appended after the dict, which real clients rejected).
- **MSE test use-after-free**: initiator copied `data_ptr` after `bencode_free` — moved the copy before the free.
- **Stack buffer overflow** (`bt_wire.c` ext-handshake hex dump): `char hex[256]` overflowed with ~181-byte real-client ext handshakes (`n=128` × 3 chars = 384 bytes) → crash with external BT clients. Capped to 64 bytes / 193-byte buffer.
- **EPOLLOUT busy loop**: peers were registered with `EPOLLIN|EPOLLOUT` from the start, so epoll fired EPOLLOUT continuously (socket always writable). Now registered `EPOLLIN` only; `EPOLLOUT` is added via `EPOLL_CTL_MOD` only while `send_len > 0` and removed when drained.
- **MSE/PE state machine**: several state/flow fixes (post-MSE handshake parsing, infohash block min-len, key derivation, leftover-buffer preservation).
- **DHT announce fixes**: 3 root causes (node-state reset on re-announce, response-node ordering, search-node reply bookkeeping) to make announces stick.

---

## Known Remaining Work

High priority:
- Test with real BT clients on the DHT (announce/re-announce lifetime, seeding behavior).
- Verify ext-handshake interplay when peer advertises `ut_pex` we don't yet act on peer-side PEX beyond announce.
- Decide uTP (libutp) vs TCP-only transport.
- Traffic padding on live flows (framework present, tuning needed).

Android:
- Entire Phase 6 (empty stubs).

Polish:
- EPOLLOUT/EPOLLIN diagnostics should be moved behind TRACE level (still fires a lot on active flows).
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
| libutp | uTP transport | ⬜ deferred (not yet vendored) |
| Qt6 Widgets | Desktop GUI | find_package (desktop only) |
| Android NDK | Android JNI | ⬜ system (via Gradle, Phase 6) |

### Censorship-Resistance Implementation Status

| Priority | Feature | Status |
|----------|---------|--------|
| 1 | Port randomization | ✅ `anti_censor.c` |
| 2 | BEP-42 node ID | ✅ (recognized; not tied to external IP discovery) |
| 3 | MSE/PE encryption (forced mode) | ✅ verified end-to-end |
| 4 | Multiple bootstrap sources | ✅ 4 hardcoded + DNS resolution + cached DB + Tor |
| 5 | PEX (BEP-11) | ✅ `pex.c` |
| 6 | Tor bootstrap discovery | ✅ `tor_bootstrap.c` (subprocess + libcurl + SOCKS5) |
| 7 | uTP support (libutp) | ⬜ deferred |
| 8 | DHT over TCP fallback | ⬜ not started |
| 9 | Traffic padding | ✅ framework (`anti_censor.c` padding + timing) |
| 10 | mDNS local discovery | ✅ `local_disc.c` |

---

## Binary Size Estimate

- Core library: ~200-400KB
- Qt desktop app: ~5-10MB (with Qt libs)
- Android APK: ~2-5MB (Phase 6)

## Packaging

- Debian packages built for Ubuntu 24.04 and 26.04 (`.deb`) via `build_deb.sh` / `build_deb_inner.sh`
  (miniupnpc API v17 vs v21 handled by `#if MINIUPNPC_API_VERSION >= 18` compat shim)

## Test Suites

| Test | Coverage | Status |
|------|----------|--------|
| `test_bencode` | bencode encode/decode, dict access, edge cases | ✅ 5 tests |
| `test_phase2` | BT wire, MSE, pieces, torrent create, PEX, magnet | ✅ 17 tests |
| `test_phase3` | metadata, magnet parse, BEP-44, auth, trust | ✅ 12 tests |
| `test_phase4` | peer mgr, rate limit, store, mDNS | ✅ 15 tests |
| `test_sharing` | integration: two daemons share/download | ✅ |
| `test_mse_initiator` | integration: MSE client fetches metadata + piece | ✅ |

Run with: `ctest --test-dir build` (unit) or `tests/run_mse_test.sh` / `tests/run_sharing_test.sh` (integration).

## Repository

- GitHub: `git@github.com:antzi/p2pp.git` (private, main branch)
- LICENSE at repo root
