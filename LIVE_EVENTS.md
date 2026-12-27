# Peeria Live Events

Status: implemented baseline in **0.8.0** for desktop and Android broadcast/viewing, with Peeria Node live discovery, background seeding/relaying, replay auto-seeding and seeding-limit APIs; post-0.8.0 follow-up adds headless Node chunk ingest/recording/replay finalization and Node Web UI live/replay playback. Chunk AEAD encryption/key wrapping is deliberately deferred to a later phase after cross-device benchmarks; hardware/MediaCodec-native fragmented Android encoders remain a follow-up.

## Goals and accepted decisions

- Users can broadcast **video** or **audio**, with an **optional scheduled start time**.
- A broadcast creates a **signed announcement post**. The default audience is **Anyone**; limiting the audience is explicit opt-in: **Contacts**, **Followers**, **Following**, **Followers + Following**, **Friends** or **Nobody**.
- The announcement post represents the event throughout its lifecycle: `scheduled` → `live` → `ended` / replay, or `cancelled`. Mutable state and the final replay collection reference are merged from signed live-state records instead of creating a second replay post when recording succeeds.
- Recording is local and replicated in real time to the broadcaster's linked devices and servers; the final recording is published as a signed catalog collection referenced by the event's replay state.
- Followers/viewers join the live swarm while watching and relay verified chunks to other interested peers.
- Background/non-watching seeding is allowed, including on headless Peeria Node servers. It is controlled by contact content auto-sharing / `backup_all` permissions plus global storage/event/network limits. There is **no per-event broadcaster listener disable switch**.
- Access control is signed initially (audience policy + signed follow proofs). Chunk AEAD encryption and key wrapping are deferred until performance benchmarks across Android/low-end devices, desktop and VPS validate them.
- Replay removal uses a **signed tombstone** plus local/own-device/Node purge. Peers that already downloaded a copy cannot be forced to delete it; the UI and documentation state this explicitly.
- Live broadcasts signed by a device require the `live` capability in its device certificate (added to default primary/delegated certificate issuance; existing primary device certificates without it are regenerated on startup).

## Signed data model

### Announcement post

The announcement is an ordinary author-signed feed entry (`kind="post"`) so older clients remain compatible and it appears in the existing feed. Its `extra` JSON gains an immutable `live` object:

```json
{
  "live": {
    "v": 1,
    "media": "video",
    "audience": "anyone",
    "scheduled_at": 0,
    "chunk_ms": 2000,
    "codec": "webm-vp8-opus",
    "encryption": "none"
  }
}
```

The post id (64-hex SHA-256 of the canonical signed entry) **is the live event id**. Existing hashtag/comment metadata is preserved when merging this object.

### Signed live-state records

State transitions are separate signed feed entries with `kind="live_state"` and empty text/media. Their `extra` contains:

```json
{
  "live_state": {
    "v": 1,
    "event_id": "<announcement post id>",
    "author": "<identity id>",
    "state": "scheduled|live|ended|cancelled|replay_removed",
    "seq": 1,
    "issued_at": 0,
    "scheduled_at": 0,
    "started_at": 0,
    "ended_at": 0,
    "media": "video",
    "audience": "anyone",
    "replay_removed": false,
    "chunk_count": 0,
    "final_chunk_hash": "",
    "replay": {
      "collection": "<64-hex catalog collection id>",
      "path": "replay.webm",
      "name": "replay.webm",
      "size": 0,
      "mime": "video/webm",
      "kind": "video",
      "duration_ms": 0,
      "chunk_count": 0,
      "final_chunk_hash": ""
    }
  }
}
```

Rules enforced by `common/feed.cpp` / `common/live_events.{h,cpp}`:

- `event_id`, `author` and replay collection id are 64-hex; `author` matches both the feed entry author and the announcement post author.
- `seq`/`issued_at` are positive; the highest `seq` wins when merging (older/conflicting states are ignored).
- Replay references are only valid with `state="ended"` (or carried in a `replay_removed` tombstone so peers can purge the referenced collection).
- Live announcements and state updates are distributed by the existing signed feed/catalog sync path (`CatalogSyncSession`), so followers, contacts, linked devices and Peeria Node servers receive them without a new feed type.
- `live_state` entries are hidden from feed/API feed listings; the announcement post is enriched with the merged effective state.

### Audience enforcement

`peeria::live::LiveAudience` supports `anyone`, `contacts`, `followers`, `following`, `followers+following`, `friends` and `nobody`. The author is always allowed. Followers/following/friends checks verify signed follow envelopes (latest follow state used to reject revoked proofs); `contacts` checks the receiver's verified contact list. Broadcasters check Join/Want requests and drop/send `deny` without serving chunks when the viewer is outside the audience. Announcements are also filtered to authorized peers when possible. This is signed access control, not encryption yet: peers that receive chunks can inspect them.

### Signed, hash-chained live chunks

`LiveChunk` frames (`common/live_events.*`) carry:

- `event_id`, `author`, `seq`, `ts`, `prev_hash`, `hash`, `final`, `mime`, bounded encoded data (≤ 64 KiB), and device-certificate auth fields + signature.
- `payload = "peeria-live-chunk-v1\n" + canonical fields`; `hash = SHA-256(payload)`; `prev_hash` is 64 zeros for seq 1 and the previous chunk's hash otherwise.
- The envelope signature uses the `live` device capability; verification checks the hash, signature, author/announcement binding, contiguous sequence and previous hash before accepting/relaying a chunk.
- Storage layout: `<data_dir>/live/<event_id>/<seq>.json` (signed frame) and `<seq>.bin` (payload); `LiveChunkStore` also assembles replay files.

## Wire protocol and swarm behavior

Live signaling frames use the catalog transport with a `peeria-live-v1\n` prefix and JSON body (`Announce`, `Join`, `Deny`, `Want`, `Chunk`, `Have`, `Stop`). Frames are separate from catalog sync bencode, so existing catalog peers ignore them safely and peers without live support simply never send them.

- On announcement/state sync, a peer with background seeding allowed sends `Join` (with signed follow proofs when needed) to the broadcaster or announcing relay.
- `Join` is audience-checked; authorized peers receive `Have` ranges. Missing contiguous chunks are requested with bounded `Want` (`max_chunks_per_relay`, default 4) and served as signed `Chunk` frames.
- Receivers verify the signature/hash chain before storing. Accepted chunks are relayed to other interested peers (excluding sender, broadcaster and self), forming a viewer/relay swarm.
- Viewers can stop watching (`Stop`); background seeding remains governed by global/contact permissions. Storage/event limits reject new events or chunks when exhausted.
- `Deny` is recorded for the event on the requesting client and access is not retried for that event.

## Recording, replay and removal

- Desktop/Android uses the `LiveEncoder` abstraction (`desktop-qml/src/live_encoder.{h,cpp}`):
  - `PEERIA_LIVE_ENCODER` command override (receives `{media}` substitution, writes encoded stream bytes to stdout),
  - `ffmpeg` process capture on Linux (fragmented WebM with live cluster limits, VP8/VP9+Opus; platform override for other OSes),
  - Qt Multimedia `QMediaRecorder` capture fallback (WebM/Opus/VP8 where supported),
  - `PEERIA_LIVE_TEST_MEDIA` file-backed encoder for deterministic tests.
- Captured bytes are split into ≤ 64 KiB pieces, signed/hash-chained by `CatalogClient::publishLiveChunk`, stored locally and relayed to interested peers/own devices.
- Ending a broadcast stops capture, assembles the chunk payloads into `replay.webm`, publishes it as a normal signed catalog collection, publishes an `ended` live-state entry carrying the replay reference, flushes/broadcasts the state and announces it on the live wire.
- Peeria Node can act as a headless broadcaster/recorder for an external encoder: `POST /api/live/events` creates the signed announcement/state, `POST /api/live/events/<id>/chunks` accepts raw ≤ 64 KiB WebM chunk bytes (optionally `?final=1`) and signs/hash-chains/relays them, and `POST /api/live/events/<id>/end` assembles and publishes the signed replay collection. No camera/microphone capture is attempted on headless servers.
- The initial announcement post's effective state/metadata exposes the replay collection; desktop adds it to the post media/gallery so no duplicate post is required.
- Local live playback uses `LocalMediaStreamServer`'s `/live/<token>/<event_id>` endpoint, which serves stored chunks as a chunked HTTP stream and waits for more chunks until the event ends/cancels or times out.
- Node Web UI adds a **Live** tab that lists synced events with lifecycle/audience status, plays active streams through `GET /api/live/events/<id>/stream`, plays completed replays through the signed replay collection file route, and exposes global live-seeding limits in Settings.
- Author replay removal publishes a `replay_removed` tombstone with the removed collection id, purges the local catalog collection/files and live chunk directory, and broadcasts the state. Receivers (desktop linked devices and Peeria Node) purge their local collection metadata/files and live chunks on seeing the signed tombstone. Peers already holding copies cannot be forced to delete them; UI and docs state this limitation.

## Background seeding and global limits

- Per-contact auto-sharing: desktop uses the contact `auto_download` content auto-sharing flag; Peeria Node uses contact auto-download preference / `backup_all`; replays are fetched automatically when seeding is permitted. Own events and linked devices are always eligible.
- Global limits: `enabled`/`background_seeding`, `max_storage_mb`, `max_events`, `max_chunks_per_relay`. Desktop Settings exposes these under **Live broadcasts**; Node exposes `GET/POST /api/live/seed-settings` and persists them in `<data_dir>/live_seed.json`. `0` for storage/events means unlimited in the stored settings API.
- There is no per-event broadcaster flag that disables listeners/seeders; removal is via the signed replay tombstone.

## Peeria Node and API

- Node syncs signed live announcements/state entries and chunks, exposes:
  - `GET /api/live/events` — effective live events with merged lifecycle, replay metadata, local seeded chunk count/bytes, local audience eligibility and seed settings.
  - `GET /api/live/events/<64-hex event id>` — one effective live event.
  - `POST /api/live/events` — create a signed live announcement/state for this node's identity (`text`, `media`, `audience`, optional `scheduled_at`, `chunk_ms`, `codec`).
  - `POST /api/live/events/<id>/chunks` — ingest raw encoded chunk bytes (`Content-Type: video/webm`/`audio/webm` or `?mime=…`, optional `?final=1`); the node signs/hash-chains/relays the chunk and records it locally.
  - `POST /api/live/events/<id>/start|end|cancel|replay/remove` — signed lifecycle transitions; `end` assembles `replay.webm` and publishes the signed replay collection, while `replay/remove` publishes a tombstone and purges local/mirrored copies.
  - `GET /api/live/events/<id>/stream` — chunked WebM live/ended playback endpoint (audience enforced against the node's identity; `HEAD` supported).
  - `GET /api/live/seed-settings` / `POST /api/live/seed-settings` — read/update global seeding limits.
- Node participates in live chunk relaying/background seeding, purges replay collections/chunks on signed tombstones, and automatically fetches permitted replay collections (`processPendingLiveReplays`).
- The embedded Node Web UI **Live** tab renders synced events and plays active streams or signed replay collections in `<video>`/`<audio>`, including replay-removal and audience/denial messaging; Settings exposes the global live seeding/relay/storage limits. Node ingest/recording is HTTP-driven (external encoder bytes rather than server camera/microphone capture).
- **Deferred to follow-up milestones:** hardware/MediaCodec-native fragmented encoders on Android. Desktop/Android capture currently relies on the `LiveEncoder`/Qt recorder path with the `PEERIA_LIVE_ENCODER` override for platform pipelines.

## Deferred encryption phase and benchmarks

Live media is signed and hash-chained, but **not end-to-end encrypted per chunk yet**. Before enabling AEAD chunk encryption + key wrapping (e.g. XChaCha20-Poly1305 with per-device X25519 wrapped event keys), run cross-device benchmarks on:

1. Android low-end and mid-range devices (arm64, hardware MediaCodec/capture path) — encrypt/decrypt + relay CPU, battery, thermal, memory.
2. Desktop Linux (x86_64 AVX2 and baseline) — throughput per chunk and live-edge latency overhead.
3. Peeria Node VPS / headless relay — concurrent seeding/relaying memory and bandwidth overhead.

Only enable encrypted chunks by default after latency/CPU/battery overhead is acceptable and key distribution to restricted audiences/own devices is validated. Keep `encryption:"none"` as the only accepted config value until then.

## Tests

- `tests/test_live_events.cpp` — config/extra parse/merge, signed state lifecycle/validation/tombstone, audience proofs/revocation, chunk signing/hash-chain/tamper rejection, wire round-trip, chunk store assembly/purge, catalog store live_state indexing.
- `tests/test_live_network.cpp` — two `CatalogClient` peers: signed announcement/state sync over feed, background Join/want/chunk swarm relay, hash chain, restricted audience denial, replay collection fetch, signed tombstone purge.
- `tests/test_live_encoder.cpp` — test-file and configured-command encoder chunk emission/reassembly.
- `tests/test_live_events_api.py` — Node live event discovery, seeding settings, HTTP chunk ingest/recording, stream endpoint, replay finalization/purge, scheduled start/cancel lifecycle, and embedded Web UI live-page checks.
- `scripts/benchmark-live-encryption.py` / `LIVE_ENCRYPTION_BENCHMARKS.md` — pre-enablement XChaCha20-Poly1305 chunk benchmark harness and recorded desktop/VPS baselines.

## Encryption benchmark harness

`scripts/benchmark-live-encryption.py` seals/opens 64 KiB chunks with
XChaCha20-Poly1305 via libsodium so the planned AEAD phase can be measured on
desktop, Android/low-end devices and Peeria Node VPS before changing
`encryption:"none"`. Recorded baseline results and release criteria are in
[LIVE_ENCRYPTION_BENCHMARKS.md](LIVE_ENCRYPTION_BENCHMARKS.md).
