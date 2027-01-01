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

## Stage 2 — connectivity (planned)

- ⬜ **BEP-32 + BEP-45 IPv6 DHT and dual-stack peer transport**: the vendored
  `dht_fork` contains IPv6 routing-table structures and compact helpers, but
  the daemon still opens only IPv4 UDP/TCP and calls `dht_init(fd, -1, ...)`;
  add IPv6 sockets/listeners, peer connect/format/parse support, bootstrap,
  PEX IPv6, BEP-46 endpoint advertising for IPv6/multi-address, and tests.
- ⬜ **BEP-29 uTP** evaluation/transport (LEDBAT; needs a vendored library,
  peer handshake integration, rate/DoS controls and TCP fallback).
- ⬜ **BEP-55 holepunch** only if uTP lands; keep private/contact NAT handling
  on existing outbox/companion SSH/LAN paths until then.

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
