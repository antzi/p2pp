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

## Stage 2 — connectivity (IPv6 implemented; uTP/holepunch evaluated, deferred)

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
- 🟨 **BEP-29 uTP** evaluated: LEDBAT/uTP would require vendoring libutp (or a
  compatible implementation), peer transport and congestion/rate-limit
  integration plus fallback/DoS testing. Peeria currently keeps TCP + MSE/PE
  as the single peer transport; implementation is deferred (no new network
  dependency for this stage).
- ⬜ **BEP-55 holepunch** remains gated on uTP; private/contact NAT handling
  stays on the existing outbox/companion SSH/LAN paths.

## Stage 3 — interop / scale (partially complete, optional)

- ✅ Public-content standard v1 torrent + BEP-19 WebSeed export and serving
  (release artifacts and explicit Node public collection export; see
  [LEGACY_BITTORRENT.md](LEGACY_BITTORRENT.md)).
- ⬜ BEP-52 v2/hybrid public collection export, selected-file magnet export,
  and optional public-only fallback block fetching from legacy swarms (always
  verified against the signed collection manifest).
- ⬜ BEP-40 canonical peer priority for public/live swarms, evaluated after
  IPv6 and uTP work.

## Stage 4 — cleanup (implemented)

- ✅ **BEP-11 PEX decision:** PEX is codec-only (`core/src/pex.c`); the daemon
  never sends or processes legacy `ut_pex` messages. Stop advertising it in
  the extension handshake; keep the codec for a future explicit legacy PEX
  project. Custom catalog/content provider PEX remains the supported PEX
  mechanism.
- ✅ **PLAN.md status reconciliation:** PEX rows now state codec-only / not
  advertised, and BEP-42 rows state node IDs are randomized (BEP-42-style
  prefix with zero IP) rather than bound to external IP discovery.
