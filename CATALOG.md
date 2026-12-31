# Peeria Catalog, Collections & Worker-Pool Redesign

This document is the clean-slate design for scaling Peeria to millions of peers,
hundreds of posts per day per active creator, and content distribution across
independent peers. Legacy post descriptors, per-file torrent seeding, legacy
post formats and torrent state are intentionally **not** kept compatible: there
is no network data that needs migration.

## Goals and non-goals

- **Scale:** no global feed/content index or broadcast. Work per node is bounded
  by its contacts, visible catalog pages and active content sessions.
- **Post throughput:** hundreds of posts/day are batched into a few signed feed
  segments; publishing a post never creates a torrent or DHT record.
- **Media:** files are grouped into immutable multi-file **collections** with a
  Merkle block index. One collection is one swarm; only needed files/ranges are
  downloaded and verified independently.
- **Resilience:** origin workers provide speed and baseline availability;
  independent peers holding/caching blocks provide censorship resilience.
  Discovery and metadata must not depend on the original author once copies
  exist.
- **Worker pool:** a logical peer can run a primary/controller node plus one or
  more auto-deployed content/catalog workers under the same identity.
- **No legacy compatibility:** no v3/v4 post parser, no `peeria-post-*.json`
  descriptor torrents, no single-file seed table, no legacy `torrent_state`
  migration.

Identity keys, device certificates, contacts, messages and endorsement
cryptography remain the foundational primitives. Profiles move into the new
catalog/identity records; profile torrents are removed.

## Architecture

```text
Peer identity (root key, contacts, feed author)
|
+-- Primary / controller node
|     feed/catalog writes, signing, public API, placement, supervision
+-- Content worker A/B/...   (delegated serve-content certs)
|     block storage, swarm sessions, direct P2P endpoints
+-- optional catalog replicas/companions
      immutable feed segment/cache replicas
```

### 1. Catalog plane

Each identity owns an append-only feed log:

- **Entry:** signed post/reaction/reshare/profile event with an author-local
  monotonically increasing `seq`. Every entry is independently verifiable.
- **Segment:** immutable, content-addressed batch of contiguous entries
  (target by size/count/age, e.g. ~256 KiB / 100 entries / 15 min), signed and
  hash-linked to the previous segment. Segment ID is SHA-256 of canonical
  segment bytes.
- **Head:** author feed cursor `(seq, segment_id)` exchanged on connect; no DHT
  write per post. Online contacts get a small coalesced head notification and
  pull missing segments; offline contacts catch up on reconnect. DHT identity
  records are low-frequency rendezvous hints only.
- Feed segments are cached/replicated by followers/companions/catalog workers.
  Entries and segments are verified before storage. A node keeps only its own
  feed plus followed/visible windows, paginated from SQLite.

Wire protocol objects are canonical, signed and content-addressed; JSON is used
at HTTP/UI edges and persisted raw objects, with transport batching/compression
allowed by the segment layer.

### 2. Content plane: collections

A collection manifest is signed by the author/device and lists files inside one
multi-file bundle:

```json
{
  "v": 1, "type": "collection",
  "id": "<sha256 of canonical payload>",
  "author": "<identity_id>",
  "ts": 0, "infohash": "<torrent/content root>",
  "title": "",
  "block_size": 262144, "total_size": 0,
  "files": [
    {"path": "photos/a.jpg", "name": "a.jpg", "size": 0,
     "mime": "image/jpeg", "kind": "image",
     "offset": 0, "block_start": 0, "block_end": 0}
  ],
  "auth/signature fields": "..."
}
```

- One collection is one swarm identity regardless of file count. Text-only
  posts create zero collections. Attaching existing media references the same
  collection (same swarm). Auto-share folders create bounded batches.
- Blocks are verified against a Merkle root; peers can download/stream a single
  file or byte range, seed partial ranges, and share blocks before a whole
  download completes.
- Paths are validated: relative only, no `..`/absolute paths/duplicates;
  downloads are stored under a content-addressed collection directory.
- Block/task sizes scale dynamically with collection size; no fixed 64-slot
  table or per-torrent TCP connections.

### 3. Transfer sessions and peer swarming

- Catalog/collections are metadata; **content sessions** are ephemeral and
  bounded by configurable budgets (active swarms, swarm degree, connections,
  bandwidth, cache quota). Idle unpinned sessions park; local files remain
  cataloged and can be activated on demand (including on peer request).
- Peer connections are multiplexed across catalog sync and collection swarms.
- Swarm discovery is tiered: origin worker directory/contacts first, peer
  exchange in the swarm, DHT provider lookup only on demand/debounced for
  public/hot content. No full seed-list broadcasts.
- Interested peers cache and seed blocks within quota/pins; auto-cache/seed of
  recent contact media is an explicit policy. Origin workers are ordinary
  swarm peers plus always-on baseline capacity. Reposts reuse the same
  collection ID so demand converges on one swarm.
- Any holder may announce/relay content; clients race all available peers.
  Metadata (post entry + collection manifest) is retained with cached content.

### 4. Worker pool and auto-deployment

- Workers use their own transport/device keys and root-signed delegated
  certificates restricted to `serve-content` (optionally `serve-catalog`).
  Workers never hold the root/feed-signing key and cannot publish posts,
  manage devices or endorse.
- A signed **worker directory** lists worker id/device key/cert, endpoints,
  capacity/weight, supported roles, failure domains (host/provider/ASN/region)
  and directory epoch. Directory updates are coalesced.
- Placement uses weighted rendezvous hashing over collections (minimal
  movement on join/leave), with signed overrides for replicas, hot content,
  block-range shards and draining workers. Large collections split by Merkle
  block ranges across workers; pinned content gets replicas across distinct
  failure domains.
- Local auto-deployment: primary supervisor spawns worker processes/systemd
  units/containers with isolated data dirs, ports, quotas and restricted certs;
  control API on Unix socket/localhost; health/heartbeat, drain, restart,
  revocation and hysteresis-based scale-up/down. A remote-worker registration
  interface is kept generic for later providers.
- Workers cache signed assignments and manifests so they keep serving if the
  primary is offline. Seizure of the primary pauses new publishing/placement;
  cached feed segments, workers and independent peers continue serving.

### 5. APIs and UI

- Cursor-paginated feed/catalog APIs and incremental SSE events replace full
  snapshot polling.
- Collection-level fetch/pin/seed/session APIs and local HTTP range streaming;
  desktop Transfers groups collections/sessions and shows cached/seeding
  state, replicas and pins.
- Desktop and server share the catalog/protocol/store library to avoid format
  and verification drift.

## Threat model and resilience

| Threat | Effect | Mitigation |
|---|---|---|
| Primary host seized/offline | No new posts/placements | Signed segments/collection manifests cached by contacts/workers; authorized backup device resumes publishing; workers serve cached assignments; optional standby primary later |
| One worker seized/fails | Missing collection/ranges | Replicas, block-range sharding, peer fallback, reassignment; Merkle verification |
| Whole co-located worker pool seized | All origin copies lost together | Failure-domain-aware replica placement; multi-host/remote workers; independent peer caching/seeding; auto-deploy must not treat same-host workers as resilience |
| Hosting/provider takedown, IP/port/DNS blocking | Origin unreachable | Multiple bootstrap/DHT relays, PEX/cached peer lists, outbound-only workers/relays, endpoint/port rotation, multiple addresses/transports |
| Device/worker key compromise | Forged worker data or (for primary) posts until revoked | Worker certs are serve-only/short-lived/revocable; offline root authority + existing rotation/witness/revocation; Merkle + signatures reject tampered blocks |
| Malicious peer/Sybil/spam/eclipsing | Noise, withholding, fake metadata | Signed objects, contact-scoped private sync, rate/size limits, multi-path lookups, quotas, verification before store |
| Traffic analysis | Leaks contact/content interest/IPs | Contacts-first fetch, cached peer lists, optional no-DHT private mode, encrypted transport, pluggable transports; no anonymity claim by default |
| Origin disappears, no peers hold content | Unavailable | Pin/replication policies, interest-driven seeding within quota, origin worker baseline; honest limit: no copies means no availability |

Resilience depends on **independent peers** sharing content; worker pools only
provide launch speed, bandwidth and baseline/long-tail availability. Replication
diversity counts independent identities/failure domains, not process count.

## Testing policy

- Normal CI keeps fast unit/integration correctness tests for the new protocol
  and store.
- Takedown/origin-loss/peer-replication/large-scale churn simulations are
  **redesign-validation only**: run during protocol/infrastructure redesign
  milestones (M0/M4) or explicitly through a separate resilience suite, not as
  routine CI on every change.

## Future task: auto-scaling infrastructure research

After local worker-pool supervision stabilizes, research external provisioning
backends behind a generic provider interface:

- VPS APIs across multiple providers/regions (provision/destroy, pricing,
  quotas, storage/bandwidth, IPv6/firewall, auth/secrets, lock-in)
- Kubernetes/operator, k3s, Nomad, Docker/Podman/Compose, systemd
- failure-domain metadata, anti-affinity placement, self-hosted/privacy options
- deliverable: provider abstraction + comparison/architecture spike.

Initial implementation scope remains local processes/systemd/containers.

## Milestones

- **M0 — Spec + common catalog library:** canonical feed entries/segments,
  collection manifests, signing/verification with device cert chains, SQLite
  catalog store + pagination/sync cursors, weighted failure-domain placement
  helper, tests. (complete; `common/`, `test_catalog`)
- **M1 — Core transport/content rewrite (in progress):** dynamic peer/session
  scheduler, multiplexed sessions, multi-file Merkle block engine with
  selective ranges, lazy seeding, DHT/PEX discovery, worker-capable daemon
  role. Started: core Merkle tree/proofs (`p2pp/merkle.h`, `test_merkle`),
  collection content layout/block verification (`common/collection_content.*`),
  signed worker directory with restricted capability checks and failure-domain
  placement (`common/worker_directory.*`). Also implemented: bencode catalog
  sync framing/session (`common/catalog_sync.*`, `test_catalog_sync`), core
  `catalog` peer extension (ext id 6) with `p2pp_send_catalog_message` and
  `P2PP_EVENT_CATALOG_MESSAGE`, and server `p2ppd` integration (`catalog.db`,
  contact-online hello, segment/collection pull sync, `/api/catalog/posts`,
  `/api/catalog/collections`, `/api/catalog/feed`, `/api/catalog/collections/<id>`)
  validated end-to-end by the `catalog_sync` multi-peer scenario (no torrent
  descriptor is created for catalog posts). Content plane slice now working:
  collection manifests/block indices sync, local collections are created from
  files with signed manifests + Merkle block hashes, `content` peer extension
  (ext id 7) exchanges `want_block`/`block_chunk`/`block_unavailable` frames in
  128 KiB chunks, blocks are verified against the collection Merkle root before
  writing to content-addressed `collections/<id>/` storage, selective file
  block ranges are fetched via `POST /api/catalog/collections/<id>/fetch`, and
  completed files are served from `GET /api/catalog/collections/<id>/files/<path>`
  (survives restart). `test_content_sync` + the extended `catalog_sync`
  scenario cover selective cross-file block download and restart persistence.
  Peer-to-peer seeding now works too: completed blocks are announced to
  contacts as `have_blocks` ranges, provider hints are used to schedule block
  requests across multiple sources (preferring independent cached peers and
  falling back to the author/contacts), and the `catalog_sync` scenario verifies
  that a third node fetches from Bob after the author goes offline. Pending
  block requests are bounded (2048/request, 30s stale cleanup, assigned-provider
  checks) and block hashes are exposed through `/api/catalog/collections/<id>`
  (`blocks_known`, `block_count`, `blocks_present`). Availability resilience:
  nodes announce cached collection block ranges when contacts reconnect,
  authored collections mark blocks locally present/announce them, and
  `have_blocks` provider hints rebuild after restarts. Collection cache/pin
  controls are integrated: `POST /api/catalog/collections/<id>/pin`,
  `GET /api/catalog/pins`, DB-persisted pins, catalog cache usage/pinned counts
  in `/api/state` `cache`, and `/api/cache/prune` evicts oldest unpinned
  downloaded collections (files + block state) while preserving pinned
  collections and never pruning authored source collections. Failed providers
  (`block_unavailable`) trigger immediate per-block failover: the scheduler
  retries alternative cached providers/author/contacts while excluding already
  tried providers and resetting the chunk assembly; the `catalog_sync` scenario
  verifies a stale provider hint falls back to the author without restarting
  the fetch. A background content maintenance loop (1s tick, 5s response
  timeout) retries silent providers using the same failover path; the scenario
  verifies a suspended provider's block is retried from another peer and the
  file completes. Diagnostics are exposed at `GET /api/catalog/content/status`
  (pending blocks, provider hints, received/served block counters, retries,
  limits). Worker-pool control plane APIs are available: `POST /api/workers`
  enrolls a worker and issues a root-signed restricted `serve-content` /
  `serve-catalog` device certificate, `GET /api/workers` /
  `GET /api/workers/directory` expose the signed directory, `POST
  /api/workers/remove` bumps the epoch, and `GET
  /api/catalog/collections/<id>/placement?replicas=N` computes failure-domain
  aware placements. The Web UI now has a Catalog tab for signed catalog posts,
  collection media fetch buttons, and directory heads. Redesign-only validation
  lives in `scripts/validate-redesign.sh` (catalog_sync, worker_pool, and
  `validation_burst.py` 150-post burst/pagination/zero-torrent-slot/restart
  checks) and is intentionally outside routine CTest. Content provider PEX is
  implemented: `have_blocks` announcements are relayed as `providers` hints
  (identity, ranges, endpoint) one hop to other contacts, `want_providers` /
  `providers` request-response exists for explicit catch-up, and fetch attempts
  auto-connect to hinted providers that are not currently connected (core
  `p2pp_daemon_get_peer_endpoint` lookup; pending connect retries bounded to 5
  maintenance ticks). The `catalog_pex` scenario verifies a star topology where
  Bob caches blocks, the hub Alice goes offline, and Carol learns Bob through
  relayed provider hints, auto-connects to Bob and downloads the collection.
- **M2 — Server/desktop/companion integration (complete):** catalog sync is
  already integrated in `p2ppd` with new `/api/catalog/*` endpoints and the
  `catalog_sync` scenario; this milestone switched server/desktop/companion
  feed/UI and publishing fully to catalog/collections, added collection content
  serving and fetch/pin/cache, SSE catalog events, the worker-pool controller
  and local auto-deployer, and removed legacy descriptor/torrent feed paths,
  profile torrents and companion mirror upload APIs. Shared client engine
  slice: `common/catalog_client.{h,cpp}` owns a
  SQLite catalog store, pull sync session, pending-entry sealing, local
  collection publishing, content provider hints/PEX, selective verified block
  fetch/serve and maintenance retries behind transport/crypto callbacks;
  `tests/test_catalog_client.cpp` exercises two independent clients
  (signed post + collection sync, Merkle-verified block download and file
  reassembly) so desktop/server can embed the same catalog logic without drift.
  Desktop integration slice: `CoreThread` now embeds `CatalogClient` on the
  daemon thread, handles contact-online catalog hello/content availability,
  catalog/content message events and maintenance/pending sealing;
  `AppController` maps catalog feed entries/profile names/reactions/reposts into
  `FeedModel`, publishes posts/attachments/profiles/reactions and shared files
  as signed catalog entries/collections, resolves media through
  `collectionFileInfo`/`fetchCollection`, and exposes catalog shared media to
  the QML attach gallery. `MediaView` fetches by collection/path and the
  composer attaches existing catalog media/posts. `test_core_thread_catalog`
  verifies the real daemon thread signing/publish/seal/feed path. Desktop
  message attachments now publish signed collections and travel as catalog
  `collection`/`path` media references (received peers resolve/fetch them via
  `CatalogClient`); profile publishing uses signed catalog `profile` entries
  (Profile UI shows the profile entry id and no longer publishes/loads legacy
  profile torrents); Transfers lists catalog collections with progress,
  completion/seeding state and DB-persisted pin/unpin; shared-file dialog shares
  signed collections. Desktop legacy torrent paths are retired: the manual
  magnet/add-download dialog, legacy message-media download/fetch fallback,
  profile-magnet UI, legacy torrent transfer signals and delete-by-infohash UI
  are removed; desktop auto-share now scans the configured folder and publishes
  signed catalog collections + feed posts (persisted dedupe state, core legacy
  torrent auto-share disabled). Web UI: the legacy Feed tab/composer and magnet/
  raw-file transfer forms are removed; the Catalog tab is the feed surface,
  profile publish uses signed catalog `profile` entries, and the Collections tab
  lists catalog collections from new `GET /api/catalog/collections` with fetch
  and pin/unpin actions. Server auto-share is retired from legacy core torrents:
  `--auto-share`/settings now persist folder config + dedupe state in
  `autoshare.json`, disable core torrent auto-share, and periodically publish
  new files as signed catalog collections + feed posts (with legacy core
  auto-share config migrated once). Server profile publication is retired from
  profile torrents: `POST /api/profile` with `publish=true` (and
  `--publish-profile`) queues/seals a signed catalog profile entry, returns
  `profile_entry_id`, persists the entry id/state, and keeps signed profile
  envelopes for linked-device/contact profile-name propagation. Server message
  attachments use catalog collections (`collection`/`path` refs in structured
  messages) and receivers request missing collection manifests/block indices
  from the sender via catalog sync, then fetch verified blocks; structured
  message parsing/JSON/Web UI media URLs support catalog refs (legacy infohash
  message refs remain readable). Server legacy direct-share/download/torrent
  pin/remove HTTP endpoints (`/api/share`, `/api/download`, `/api/torrents*`,
  `/api/pins`) are removed; catalog collection pin/fetch/prune APIs and
  `/api/cache/prune` remain. Server legacy post descriptor/feed and companion
  mirror torrent paths are now retired: `/api/posts`, `/api/posts/react`,
  `/api/feed`, `/api/media/<infohash>` and `/api/companion/mirror/{posts,media}`
  are removed, legacy post/descriptor parsing and post-stats event protocol are
  deleted, and own-device sync no longer ships post descriptors/reaction stats
  (catalog feed entries sync through the catalog protocol under the shared
  identity). Companion mirroring uses the catalog plane: only the paired
  parent's feed entries and collections referenced by them are accepted from
  catalog sync (other contacts' payloads are ignored while cached parent
  requests may still be served; revoked-device certificates in the parent
  directory are rejected), referenced collections are auto-pinned and
  verified-block fetched within `mirror_quota_mb`, `GET /api/companion/mirror`
  reports entries/collections/bytes/pins, and `POST
  /api/companion/mirror/unpin` evicts collections and persists exclusions.
  Server/Web UI dead legacy feed/mirror code and validation tests were migrated
  to catalog equivalents (`test_node_api`, multi-peer `social`/`offline`/
  `companion`/`mirror`/`mailbox`/`device`/`sync` scenarios). Server `backup-all`
  and per-contact `auto_download` now drive catalog auto-fetch/caching of
  collections referenced by selected contacts' feed entries (bounded by
  `cache_quota_mb`), persisted in `contact_auto_download.json`, with legacy
  core contact auto-download disabled at server startup; the desktop
  `AppController` no longer carries legacy post-descriptor signing/verification,
  post-stats files or `peeria_event` post protocol handling. The legacy Qt 6
  Widgets desktop app (`desktop/`, target `p2pp_desktop`) and its old
  `build_deb*.sh`/`debian` packaging are removed; the shared daemon/catalog
  `CoreThread`, `contact_entry` and `p2pp_compat` now live under
  `desktop-qml/src`.
- **M3 — Resilience/scale validation (complete; redesign-only tests):**
  `scripts/validate-redesign.sh` runs the full redesign-only suite (not routine
  CI). Coverage now includes: catalog sync/offline catch-up/selective fetch/
  independent peer seeding/provider failover/timeout retry/pins/cache pruning
  (`catalog_sync`), provider relay and auto-connect after hub loss
  (`catalog_pex`), worker directory enrollment/placement/removal
  (`worker_pool`), auto-deployed workers serving after origin stop
  (`validation_workers.py`), multi-worker join/failure failover/drain/leave
  (`validation_worker_lifecycle.py`), multi-collection cache-quota pressure
  and authored-collection protection (`validation_cache_pressure.py`), burst
  catalog posting with connected follower ingestion/pagination/persistence/
  zero-torrent-slot checks (`validation_burst.py`), deterministic malformed
  frame/JSON/manifest parser fuzzing (`tests/test_catalog_fuzz.cpp`), API
  malformed-input/traversal/range/worker-enrollment security validation
  (`validation_security.py`), companion mirror quota skip/release and
  revoked-device catalog sync rejection (`validation_companion_limits.py`),
  auto-scaling and multi-provider/credential-rotation/budget provisioner
  validations. Device revocation remains covered by `device`/`mirror` mailbox
  and directory scenarios.

## Post-swarm activity (comments, reactions, assessments)

Comments, replies, content reactions and post-quality assessments are signed
post-scoped activity records stored separately from author feed segments.
Canonical signed records use `peeria-post-activity-v1` with `kind` = `comment`,
`reaction` or `assessment`, `post_id`, optional `parent_id`, `author`,
`root_pk`/`device_pk`/`device_cert`/`root_chain`, `ts`, optional `text`/media,
`extra` JSON and `sig`. Content reactions use `extra` `{reaction, scope:"content",
remove}`; post assessments use `kind:"assessment"` with `scope:"post"` (for
example `trust`, `doubt`, `informative`, `spam`). Activity is only accepted and
served for posts held locally and is exchanged between post-swarm peers through
`want_post_activity` / `post_activity` catalog frames. `GET /api/catalog/feed`
never returns activity. `GET /api/catalog/activity?post_id=…` returns raw signed
records; `GET /api/catalog/comments?post_id=…` returns comment records; `POST
/api/catalog/comments` and `POST /api/catalog/reactions` publish activity for a
locally-held post. Desktop Feed and the Node Web UI render threads/reactivity
with contacts highlighted. Comment attachments (optional `media` refs on comment
activities) follow the accepted commenter-owned model in
[COMMENT_ATTACHMENTS.md](COMMENT_ATTACHMENTS.md): attachment bytes live in
collections authored/seeded by the commenter, the signed comment carries only a
bounded reference index (max 4 refs, 16 KiB text, 25 MiB file/total), and peers
display/fetch them only on explicit user action rather than auto-fetching or
mirroring them on the post author.

## Shares referencing original posts

A share/repost is a `post` feed entry with `repost_of` referencing an original
post held locally. Its `extra` carries `referenced_author` (root identity hint).
Peers that receive the share entry but lack the original post request the
referenced author's signed feed segments from the sharer via normal catalog sync
and verify the original signatures/chain; collection manifests and content are
then fetched from the sharer/original author swarm without duplicating content.
See [RETENTION.md](RETENTION.md) for the accepted distribution/retention model.

## Contact/profile shares

A contact share is a signed `contact_share` feed entry in the sharer's feed. Its
`extra` JSON carries the shared contact's stable `subject` identity,
`referenced_author` (same as subject), optional `profile_entry_id` pointing to
the subject's signed `profile` entry, an optional `note`, and optional `via`
provenance for re-shares. Contact shares never carry the sharer's local contact
label, auto-download setting or endpoint hints. Catalog sync treats
`referenced_author` on `contact_share` entries like post-share reference hints:
if the subject's signed profile entry/feed is missing, the recipient requests
the subject's feed segments from the sharer and verifies the original subject
signature before showing the contact card. Re-sharing publishes a new
`contact_share` entry referencing the same original subject/profile entry; it
does not re-sign or alter the subject's profile and is not an endorsement.
Contact-share extras may also carry an optional root-signed `device_directory`
snapshot (verified against the subject identity with rollback/fork protection)
for advisory device/continuity display; connectivity endpoints are still
resolved normally. See
[CONTACT_SHARING.md](CONTACT_SHARING.md) for the full protocol, UI and trust
model. Selective private sharing uses directly addressed signed `contact_share`
envelopes rather than catalog feed entries; recipients verify the embedded
signed profile snapshot and request the subject's feed from the sender for
re-sharing.
