# p2pp — P2P Media Sharing Daemon

A background daemon (C) that participates in the BitTorrent Mainline DHT network (BEP-5) with BEP-44 extensions for metadata storage, and uses the BitTorrent wire protocol for file transfer. Cryptographic author authentication for published media. Platform-specific GUIs: Qt6 desktop app and Android app.

---

## Decisions

| Decision | Choice |
|----------|--------|
| BEP-44 approach | Fork `jech/dht`, add BEP-44 natively (Option B) |
| Persistence | SQLite (bundled amalgamation) |
| GUI | Qt6 desktop + Android (NDK/JNI) |
| Build system | CMake |
| Crypto | libsodium (Ed25519 + SHA-256) |
| Event loop | epoll (Linux), poll fallback |
| Threading | C event loop in worker thread (QThread / pthread) |
| Author auth | BEP-44/46 + Ed25519 key hierarchy + TOFU trust |
| Tor | External subprocess + SOCKS5 + libcurl (bootstrap discovery only) |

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
│       ├── store.c
│       ├── auth.c
│       ├── trust.c
│       ├── revocation.c
│       ├── bootstrap.c
│       ├── tor_bootstrap.c
│       ├── anti_censor.c
│       ├── local_disc.c
│       └── log.c
├── desktop/
│   ├── CMakeLists.txt
│   └── src/
│       ├── main.cpp
│       ├── mainwindow.cpp
│       ├── mainwindow.h
│       ├── core_thread.cpp
│       ├── core_thread.h
│       ├── share_dialog.cpp
│       └── message_panel.cpp
├── android/
│   ├── app/
│   │   ├── build.gradle.kts
│   │   └── src/main/
│   │       ├── AndroidManifest.xml
│   │       ├── java/com/p2pp/app/
│   │       │   ├── MainActivity.kt
│   │       │   ├── P2PPService.kt
│   │       │   └── P2PPViewModel.kt
│   │       └── cpp/
│   │           ├── CMakeLists.txt
│   │           ├── jni_bridge.c
│   │           └── native_service.c
│   └── gradle/
├── third_party/
│   └── sqlite3/
│       ├── sqlite3.c
│       └── sqlite3.h
└── tests/
    ├── CMakeLists.txt
    ├── test_bencode.c
    ├── test_dht.c
    └── test_bt_wire.c
```

---

## Core Library API

```c
// daemon.h — Public API

// Lifecycle
p2pp_daemon_t* p2pp_daemon_create(const p2pp_config_t *config);
int            p2pp_daemon_run(p2pp_daemon_t *d);     // blocks until stop
void           p2pp_daemon_stop(p2pp_daemon_t *d);
void           p2pp_daemon_destroy(p2pp_daemon_t *d);

// Publishing (with author signing)
int  p2pp_publish(p2pp_daemon_t *d, const char *path,
                  const p2pp_identity_t *author,
                  char *magnet_out, size_t magnet_len);

// Downloading
int  p2pp_download(p2pp_daemon_t *d, const char *magnet,
                   p2pp_progress_cb *cb, void *ud);

// Text messaging via BEP-44 mutable items
int  p2pp_send_message(p2pp_daemon_t *d, const uint8_t *recipient_key,
                       const char *msg);
int  p2pp_get_messages(p2pp_daemon_t *d, const uint8_t *sender_key,
                       p2pp_message_cb *cb, void *ud);

// Trust management
int  p2pp_trust_author(p2pp_daemon_t *d, const uint8_t *pk, const char *name);
int  p2pp_block_author(p2pp_daemon_t *d, const uint8_t *pk);

// Identity management
p2pp_identity_t* p2pp_identity_create(const char *password);
p2pp_identity_t* p2pp_identity_load(const char *path, const char *password);
int  p2pp_identity_save(const p2pp_identity_t *id, const char *path,
                        const char *password);
void p2pp_identity_destroy(p2pp_identity_t *id);

// Callbacks
void p2pp_daemon_set_event_cb(p2pp_daemon_t *d, p2pp_event_cb cb, void *userdata);
```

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
1. Try hardcoded bootstrap nodes directly
   (router.bittorrent.com:6881, etc.)
   Timeout: 2s per node
   └── Any reachable? → Use them, done
   └── All failed → 2.

2. Try cached DHT nodes from previous sessions
   (learned during prior DHT interactions,
    stored in SQLite, ordered by last_seen DESC)
   Timeout: 2s per node
   └── Any reachable? → Use them, done
   └── All failed → 3.

3. Tor bootstrap discovery (last resort)
   a. Write minimal torrc
   b. fork() + exec("tor")
   c. Wait for SOCKS port (up to 60s)
   d. libcurl GET https://p2pp.example.com/bootstrap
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

- External `tor` binary via subprocess (not embedded)
- SOCKS5 proxy on 127.0.0.1:19050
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
| 4 | Multiple bootstrap sources (20+ nodes, HTTPS fallback) | Low | High |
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
  - Multiple hardcoded bootstrap nodes (20+)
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

### Phase 1: Core Infrastructure + Anti-Censorship Basics
1. CMake project setup with dependencies (libsodium, SQLite bundled, jech/dht fork)
2. Event loop abstraction (epoll + poll fallback)
3. Fork `jech/dht`, integrate into build
4. Bootstrap manager (multiple sources, HTTPS fallback, cached node support)
5. Anti-censorship basics (port randomization, BEP-42 node ID)
6. Daemon lifecycle: create → run → stop → destroy
7. Basic logging and configuration

### Phase 2: BitTorrent Transfer + Transport
8. Bencode encoder/decoder
9. BT wire protocol (handshake, messages)
10. MSE/PE protocol encryption
11. Piece management (request scheduling, SHA-1 verify)
12. Torrent creation from files
13. Magnet link generation
14. File I/O and assembly
15. PEX (BEP-11)
16. uTP support (libutp)

### Phase 3: Metadata, Discovery, Authentication
17. BEP-9/10 metadata exchange (ut_metadata)
18. BEP-44 layer on DHT fork (get/put messages)
19. Immutable item storage/retrieval
20. Mutable item storage/retrieval (Ed25519)
21. BEP-46 mutable torrent publisher
22. Author authentication (key hierarchy, signing, TOFU)
23. Trust store and revocation

### Phase 4: Daemon Polish
24. Seeding (respond to incoming BT connections)
25. Peer management (slots, bans, rate limiting)
26. SQLite state persistence (resume data, node cache)
27. Tor bootstrap discovery (subprocess + libcurl)
28. Traffic padding and timing randomization
29. Local mDNS discovery
30. Public API surface (daemon.h)

### Phase 5: Qt Desktop App
31. CMake integration with Qt6
32. CoreThread QThread wrapper
33. Main window with media browser
34. Share dialog (select files, show magnet link)
35. Download panel (progress, cancel)
36. Text messaging panel

### Phase 6: Android App
37. Android project setup (Gradle + NDK)
38. JNI bridge (jni_bridge.c)
39. P2PPService (Foreground Service)
40. MainActivity with tabs (Browse, Share, Messages)
41. ViewModel + StateFlow for UI state

---

## Dependencies

| Dependency | Purpose | How Included |
|------------|---------|-------------|
| jech/dht | Mainline DHT (BEP-5) | Vendored + forked |
| libsodium | Ed25519, SHA-256, crypto_kdf | FetchContent (robinlinden/libsodium-cmake) |
| SQLite | Torrent resume, node cache | Bundled amalgamation |
| libcurl | HTTPS through SOCKS5 (Tor) | find_package |
| libutp | uTP transport | Vendored |
| Qt6 Widgets | Desktop GUI | find_package (desktop only) |
| Android NDK | Android JNI | System (via Gradle) |

---

## Binary Size Estimate

- Core library: ~200-400KB
- Qt desktop app: ~5-10MB (with Qt libs)
- Android APK: ~2-5MB
