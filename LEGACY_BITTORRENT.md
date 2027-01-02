# Legacy BitTorrent interoperability (public content only)

## Decision (accepted 2027-01-01)

Legacy BitTorrent nodes are useful to Peeria as an **untrusted public
byte-distribution and availability layer**, not as participants in Peeria's
social/catalog protocol.

Peeria's catalog content uses signed feed entries/segments, signed collection
manifests, identity/device certificates, audience policies and the custom
`ut_catalog`/`ut_content` extension frames. Standard BitTorrent clients cannot
validate or relay any of that. Therefore:

- **Use legacy BitTorrent for:** explicit release-artifact mirrors and
  explicitly exported **public** collections (WebSeed plus standard torrents
  that legacy seeders can help seed).
- **Never use legacy BitTorrent for:** private/contact-scoped content,
  direct messages, own-device sync, comment attachments, AI data, or any
  catalog/social envelope. Legacy swarms are plaintext and permanently
  copyable.
- **Keep Peeria authoritative:** Peeria's signed collection manifest and
  SHA-256 Merkle block index remain the source of truth. Standard torrent
  pieces are generated from, and verified against, the signed manifest. A
  legacy swarm is only a dumb block source.
- **No automatic export:** exporting is an explicit operator action with a
  confirmation flag and persistent status. Private/non-discoverable content
  must never be exported automatically.

## Stage 1 — release artifacts (low effort, no app protocol changes)

Status: ✅ implemented (`scripts/peeria-release-torrents.py`, release
workflow wiring, EN/BG download-page links, `test_release_artifacts`).

- Each release artifact gets a deterministic standard v1 `.torrent` (single
  file, SHA-1 pieces, trackerless/BEP-5 DHT compatible) with a BEP-19
  `url-list` WebSeed pointing at the exact GitHub Release asset URL.
- Generate a `peeria-<version>-release-torrents.json` manifest with artifact
  sizes, SHA-256 digests, torrent names, infohashes, magnet links and WebSeed
  URLs; include torrents and the manifest in `SHA256SUMS`.
- Publish the torrent links, magnet links and WebSeed details on
  `peeria.social/download` (EN/BG) alongside `SHA256SUMS`.
- Release artifacts are already public; there are no privacy caveats beyond
  normal public download/mirroring behaviour.

## Stage 2 — explicit public collection export (Node first)

Status: ✅ implemented (`common/collection_torrent.*`, Node public export
API/public torrent/WebSeed routes, Web UI controls, `test_collection_torrent`,
`test_public_export_api`).

### Eligibility (public content only)

`POST /api/catalog/collections/<id>/public-export` requires:

1. `confirm_public: true` in the JSON body; a missing/false flag is rejected.
2. A configured public base URL (`--public-url` / `public_url` /
   `PEERIA_PUBLIC_URL`) used to build the WebSeed URL.
3. A locally complete, verified collection: signed manifest valid, block
   hashes match the SHA-256 Merkle root, every block/file can be read and
   verifies against its leaf hash.
4. At least one signed, **discoverable** feed post by the collection's author
   that references the collection as media, whose effective metadata (after
   signed post updates/retractions) remains `discoverable=true` and is not
   retracted.
5. A standard-compatible piece length: the collection `block_size` must be a
   power of two between 16 KiB and 16 MiB (Peeria's normal 256 KiB–16 MiB
   ladder satisfies this).

This deliberately excludes non-discoverable feed posts, direct-message
attachments, commenter-owned comment attachments (not referenced by a feed
post media list), audience-restricted live replays and arbitrary cached
collections. Exports are not inferred: a cached or public-looking collection is
never exported until the operator confirms.

### Deterministic torrent mapping

Peeria collections are already laid out as contiguous files sorted by path,
hashed in fixed-size `block_size` chunks. This maps directly to a standard v1
multi-file torrent:

- `info.name` = deterministic `peeria-<first 16 hex of collection id>`
- `info.piece length` = `manifest.block_size`
- `info.files` = manifest files in path order with `length` and split `path`
  components (UTF-8)
- `info.pieces` = concatenated 20-byte SHA-1 of every collection block. Because
  pieces and collection blocks are the same fixed-size concatenated chunks,
  every piece is verified against the signed manifest's SHA-256 leaf before it
  is hashed.
- Outer `url-list` = `["<public_url>/webseed/<collection-id>/"]` (trailing
  slash, BEP 19 multi-file root; clients append the torrent `name` and file
  path).
- Outer `comment` identifies the Peeria collection id and signed manifest
  Merkle root; outer `created by` is `Peeria Node`.
- The v1 infohash is SHA-1 of the canonical info dict. It is deterministic for
  the same collection and independent of the WebSeed URL. Rebuilding from the
  same signed manifest must reproduce the same infohash; the Node stores the
  expected infohash with the export and rejects mismatches.

### Node endpoints and serving

- `GET /api/catalog/collections/<id>/public-export` (authenticated): export
  metadata (`infohash`, `magnet`, `webseeds`, `torrent_url`, `exported_at`,
  warning).
- `POST /api/catalog/collections/<id>/public-export` (authenticated): create or
  re-confirm an export after the eligibility/content checks; stored in
  `catalog.db` (`collection_public_exports`) and cached as a `.torrent` under
  `<data_dir>/public_exports/<id>.torrent`.
- `POST /api/catalog/collections/<id>/public-export/remove` (authenticated):
  stop the Node WebSeed and remove cached torrent. This cannot recall copies
  already downloaded by legacy clients.
- `GET /public/collections/<id>.torrent` (unauthenticated, only while exported):
  serves the `.torrent` bytes with `application/x-bittorrent`; no listing.
- `GET`/`HEAD /webseed/<id>/<torrent-name>/<path>` (unauthenticated, only while
  exported): range-capable HTTP WebSeed backed by the existing verified
  collection file serving. Only GET/HEAD, safe inline MIME handling,
  active-content download-only, path matched exactly against the signed
  manifest, no directory listing or API access. WebSeed/config responses are
  not token-gated because legacy clients cannot send Peeria tokens.
- Exported collections are protected from cache pruning/retention eviction
  while the export exists. The collection API/list marks `public_exported` and
  the Node Web UI exposes an explicit warning, export/remove buttons and the
  `.torrent`/magnet/WebSeed details.

### Revocation and threats

Removing an export stops this Node from serving the `.torrent` and WebSeed and
removes its cached torrent; it cannot erase copies at legacy seeders or peers.
The Node emits an explicit warning at export and removal. Private/comment/
message content is blocked by eligibility; even if an author later retracts a
post, already-exported copies are outside Peeria's control. Public exports are
plaintext and should only be used for content intended for unrestricted
distribution.

## Stage 3 — optional legacy-swarm fallback (implemented)

Status: ✅ implemented (`common/collection_torrent.*` BEP-52/BEP-53 support,
`server/src/public_export.cpp` public-fetch/public-export-format,
`POST .../public-export/magnet`, `POST .../public-fetch`,
`test_collection_torrent`, `test_public_export_api`,
`test_public_fallback_api`).

- **BEP-52 v2/hybrid export:** `POST
  /api/catalog/collections/<id>/public-export` keeps `format: "v1"` as the
  default and accepts `"v1"`, `"v2"` or `"hybrid"`. v2 and hybrid align each
  file to a piece boundary using BEP-47 `attr=p` padding files in the v1 list
  (hybrid only), build the BEP-52 file tree and per-file 16 KiB-leaf Merkle
  roots, include `piece layers` for files larger than one piece, and store
  `format`/`infohash_v1`/`infohash_v2` with the export. Hybrid magnets carry
  both `xt=urn:btih:` and `xt=urn:btmh:1220`; v2-only magnets carry the
  truncated SHA-256 multihash only.
- **BEP-53 selected-file magnets:** `POST
  /api/catalog/collections/<id>/public-export/magnet` with
  `{"files":["path",...]}` appends `&so=` indices/ranges for v1 and hybrid
  exports (hybrid indices include padding entries); v2-only exports reject
  selected-file magnets.
- **Public-only fallback fetch:** `POST
  /api/catalog/collections/<id>/public-fetch` is explicit/opt-in and accepts
  `{"files":[...], "webseed":"https://…/", "torrent_url":"https://….torrent"}`
  or a local public export. It requires the collection to remain referenced by
  a signed discoverable author post, fetches only missing blocks from the
  resolved HTTP(S) multi-file WebSeed (never legacy wire peer connections or
  piece metadata), verifies every block against the signed collection manifest
  before storing/serving it, and rejects private/loopback destinations unless
  the operator enabled `allow_private_relays` (DNS pinning and redirect checks
  still apply). Legacy torrent metadata is only used to discover `url-list`
  WebSeed URLs; it is never trusted for content.
- The same guardrails apply: public explicit action only, no automatic export
  or fetch, and no contact/private/comment/message content routed through
  legacy BitTorrent or WebSeed paths.

## Explicit non-goals

- No standard BitTorrent client participation in catalog/feed/comments/
  messages/device sync/private collections.
- No automatic public export, tracker announcement or WebSeed publication of
  non-public data.
- No BEP-52 migration of the custom Peeria content protocol; any v2/hybrid
  work is limited to the public export layer in Stage 3.
