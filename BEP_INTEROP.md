# BitTorrent BEP hardening and interoperability plan

Accepted 2027-01-01. This plan covers core BitTorrent protocol improvements
separate from the public-content-only legacy interoperability plan in
[LEGACY_BITTORRENT.md](LEGACY_BITTORRENT.md). The same guardrails apply:
DHT privacy (external-IP-bound BEP-42 node IDs at most optional), no public
DHT/PEX/WebSeed announcement for private or contact-scoped content, and no
torrent interop path that bypasses Peeria's signed/access-controlled catalog
model.

## Stage 1 — quick wins / hardening (implemented)

- ✅ **BEP-44 CAS + error-code completion**
  - `put` computes the storage target from `SHA1(k || salt)` (no wire `target`
    required, matching BEP-44); outgoing mutable puts use canonical sorted
    bencode keys.
  - Stores enforce compare-and-swap (`cas`), monotonic sequence numbers and
    identical-value refresh; mismatches return BEP-44 error `301` (CAS) or
    `302` (sequence); oversized values/salts and invalid signatures return
    `205`/`207`/`206`; missing fields return `203`.
  - `get` honors conditional `seq` (omitting `k`/`v`/`sig` when the stored
    sequence is not newer) and error replies clear pending put requests.
  - Covered by `test_bep44_codes` (plus existing `test_bep46` vectors).
- ✅ **Content-protocol “blocks evicted / don't have” announcement (BEP-54
  concept)**
  - New content frame `drop_blocks` carries inclusive dropped block ranges.
  - Receivers subtract ranges from provider hints, drop empty provider hints,
    and immediately fail over pending block requests assigned to the evicting
    provider. Senders announce drops when cache pruning, retention eviction,
    live-replay purge or mirror unpin removes blocks, and the shared
    `CatalogClient` does so on local collection purge.
  - Covered by `test_content_sync` and `test_catalog_client`.
- ✅ **BEP-43 read-only DHT mode**
  - Core flag/API `dht_set_read_only()` / `dht_get_read_only()`; read-only
    daemons ignore inbound queries (no responses), put `2:roi1e` in every
    outgoing query, and peers receiving `ro=1` service the query without
    adding the sender to their routing table.
  - Configurable via `--dht-read-only` / `dht_read_only=...` /
    `PEERIA_DHT_READ_ONLY`, desktop/Android Settings → Network toggle
    (persisted in `app_preferences.json`), and runtime daemon API.
  - Covered by `test_bep43` and `test_bep44_codes`.

## Stage 2 — connectivity (implemented)

- ✅ **BEP-32 + BEP-45 IPv6 DHT and dual-stack peer transport**
  - The daemon opens IPv4 plus `IPV6_V6ONLY` UDP/TCP sockets on the same
    configured ports, passes both DHT sockets to `dht_init(v4, v6, ...)`, and
    degrades cleanly to IPv4-only when IPv6 is unavailable.
  - All DHT searches/announces and mutable get/put announcements iterate the
    enabled address families; incoming IPv6 `get_peers`/`values6` compact
    peers (18 bytes) and `nodes6` are handled; bootstrapping resolves A and
    AAAA records and accepts cached IPv6 bootstrap nodes.
  - Peer transport is address-family agnostic: accepted peers record 4- or
    16-byte addresses, outbound connections support IPv4/IPv6 literals or
    AF_UNSPEC hostnames, learned device endpoints retain both families, and
    `/api/peers/connect` accepts bracketed IPv6 `host:port` endpoints.
  - Shared helpers (`core/include/p2pp/net_addr.h`) parse/format bracketed
    IPv6 endpoints and drive BEP-46 identity records, content provider
    endpoint hints, outbox/contact/device resolution, and `--parent-tunnel`.
  - BEP-46 identity records advertise multiple endpoints, including configured
    bracketed IPv6 entries and one global-unicast IPv6 address when available
    (link-local/ULA/Teredo/loopback are omitted). BEP-45 guidance: the single
    IPv4 and IPv6 sockets share one node ID per BEP-32, and multi-address peer
    reachability is provided via the advertised endpoint list rather than
    spawning distinct-ID DHT sockets per address.
  - PEX compact6 codec support remains available and tested even though
    legacy `ut_pex` is not advertised.
  - Covered by `test_bep_ipv6` (dual-stack DHT, values6, mutable over IPv6,
    endpoint helpers, compact6) and `test_bep_connectivity_api` (Node startup
    logs, multi-address bracketed IPv6 BEP-46 record, IPv6 peer connection and
    catalog/content exchange over IPv6 loopback).
- ✅ **BEP-29 uTP transport (opt-in, TCP fallback)**
  - Vendored the MIT-licensed `libutp` under `third_party/libutp/` with a thin
    C wrapper (`core/include/p2pp/utp.h`, `core/src/utp.cpp`) and POSIX/Android
    CMake integration; no Windows-only `inet_ntop` source is built.
  - Controlled by `--utp` / `--no-utp`, `utp=true|false` in `node.conf` and
    `PEERIA_UTP=1|0` (default **off**). uTP uses the TCP listening port over
    UDP; when `listen_port == dht_port`, the existing IPv4/IPv6 DHT UDP
    sockets are shared and demultiplexed by the uTP version nibble, otherwise
    dedicated UDP sockets are opened per address family.
  - uTP connections bridge to the existing `p2pp_bt_peer_t` state machine via
    non-blocking socketpairs with bounded 1 MiB queues, LEDBAT target delay
    100 ms and 512 KiB send/receive buffers. Outbound attempts fall back to
    TCP after a short connect timeout or immediate error; peers remain on TCP
    when the remote side does not speak uTP.
  - DoS controls: global UDP packet-rate limit, per-IP peer cap, maximum peer
    slots with least-active eviction, active uTP link cap, and the existing
    handshake/idle peer timeouts. Extension handshakes advertise
    `ut_holepunch` only while uTP is active.
  - Covered by `test_utp_api` (shared DHT/uTP UDP socket, uTP handshake and
    bulk signed catalog transfer, TCP fallback against a non-uTP peer,
    extension advertisement, holepunch flow).
- ✅ **BEP-55 holepunch extension**
  - Implements the binary `ut_holepunch` extension payload (msg_type 0x00
    rendezvous, 0x01 connect, 0x02 error, IPv4/IPv6 address types, big-endian
    port and error code) over BEP-10 extended messages.
  - A connected relay looks up the target by observed endpoint/listening port,
    checks target support, rejects self-targets with `NoSelf` (0x04), returns
    `NotConnected`/`NotSupported`/`NoSuchPeer` errors as appropriate, and sends
    connect messages to both peers with their external endpoints. Receivers
    ignore connect messages when already connected or when they did not
    advertise `ut_holepunch`; redundant simultaneous connections are allowed
    per BEP-55.
  - Initiation API: `POST /api/peers/holepunch` with
    `{"relay":"<identity pk>","host":"<ip>","port":<n>}` (or `addr`), plus
    core `p2pp_daemon_holepunch_via()`. Holepunch is available only when uTP is
    enabled; messages are rate-limited and ignored from peers that did not
    advertise the extension. Private/contact NAT handling remains on the
    existing outbox/companion SSH/LAN paths.
  - Covered by `test_utp_api` (relay rendezvous, direct uTP connection,
    validation, NoSelf error without extra peer slot, disabled-uTP rejection).

## Stage 3 — interop / scale (implemented)

- ✅ Public-content standard v1 torrent + BEP-19 WebSeed export and serving
  (release artifacts and explicit Node public collection export; see
  [LEGACY_BITTORRENT.md](LEGACY_BITTORRENT.md)).
- ✅ **BEP-52 v2/hybrid public collection export** (`common/collection_torrent.*`,
  `server/src/public_export.cpp`, `POST .../public-export` `format` field):
  - Default remains `v1` for backward compatibility; `format` accepts `v1`,
    `v2` or `hybrid`. v2/hybrid align every file to a piece boundary using
    BEP-47 `attr=p` padding files in the hybrid v1 file list, build BEP-52 file
    trees with 16 KiB leaf Merkle roots, include `piece layers` for files
    larger than one piece, and embed both `btih` (v1) and `btmh:1220` (v2)
    multihashes in hybrid magnets. Each collection block is verified against
    the signed SHA-256 Merkle manifest before hashing.
  - Export metadata/DB migration stores `format`, `infohash_v1` and
    `infohash_v2` alongside the existing primary `infohash` (v1 when present,
    otherwise v2); existing databases are migrated additively.
- ✅ **BEP-53 selected-file magnets** (`POST
  .../public-export/magnet`): `so=` index lists/ranges for v1 and hybrid
  exports (hybrid indices account for BEP-47 padding entries); v2-only exports
  reject selected-file magnets because no v1 file indices exist.
- ✅ **Optional public-only fallback fetch** (`POST
  .../public-fetch`): explicit operator request only, requires a signed
  discoverable author post referencing the collection, accepts an explicit
  `webseed` URL, a `torrent_url` whose `url-list` provides the WebSeed, or a
  local public export. Fetches only missing blocks needed by selected files
  (or all files), verifies every block against the signed collection manifest
  before storage, and rejects private/loopback destinations unless the
  existing `allow_private_relays` operator option is enabled (with DNS
  pinning and redirect re-validation). Tampered data is rejected and never
  stored.
- ✅ **BEP-40 canonical peer priority**: shared core implementation
  (`core/include/p2pp/peer_priority.h`, `core/src/peer_priority.c`) using
  CRC32C matching the BEP-40 IPv4/IPv6 masking and libtorrent vectors; DHT
  `values` peer candidates for a torrent are sorted by runtime-computed
  route-local IP + listening port priority (lower value first) before
  connection attempts. Covered by `test_bep40`.
- ✅ Tests: extended `test_collection_torrent` and `test_public_export_api`
  (v1/v2/hybrid structure, infohashes, magnets, padding indices, selected-file
  magnets) and added `test_public_fallback_api` (signed-manifest verification,
  SSRF/private opt-in, tampered rejection, idempotency, local export source)
  and `test_utp_api` (uTP/holepunch).

## Stage 4 — cleanup (implemented)

- ✅ **BEP-11 PEX decision:** PEX is codec-only (`core/src/pex.c`); the daemon
  never sends or processes legacy `ut_pex` messages. Stop advertising it in
  the extension handshake; keep the codec for a future explicit legacy PEX
  project. Custom catalog/content provider PEX remains the supported PEX
  mechanism.
- ✅ **PLAN.md status reconciliation:** PEX rows now state codec-only / not
  advertised, and BEP-42 rows state node IDs are randomized (BEP-42-style
  prefix with zero IP) rather than bound to external IP discovery.
