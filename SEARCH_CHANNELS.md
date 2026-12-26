# Hashtags, Local Search and Open Hashtag Channels

Status: phases 1–10 implemented (0.5.0 baseline: hashtag/search/post detail,
private open-hashtag subscriptions + own-device sync + channel cache/feed
inclusion, channel transport with catalog sync WantChannel/ChannelPosts/
WantEntry/Entry, Node relay ingest/query APIs and relay Node HTTP refresh;
0.6.0: unread/retention/source status, post update/retraction overlays,
curated channel manifests, delegated channel moderation, channel blocks,
opt-in channel push updates and privacy-preserving Node/SOCKS relay fetch).
Only the pairing-with-additional-peer-policies layer remains future.

## 1. Goals

- Hashtags in posts are signed, normalized, clickable and searchable.
- Fast local full-text search over the user's visible feed, comments, contacts,
  collections and (opt-in) local messages.
- Dedicated post detail view for search results, hashtag browsing and future
  comment moderation.
- Open hashtag channels: subscribe to an interest (`#tag`) without knowing
  authors upfront, discover posts through relay Nodes and followed/friend
  peers, and optionally include a channel in the main Feed.
- No central search index or global DHT keyword index.

## 2. Hashtags

### Syntax and canonicalization

Shared parser in `common/hashtags.{h,cpp}`:

- `#` followed by Unicode letters, digits or underscore; configurable maximum
  (64 code points), minimum one letter.
- Ignore `#` fragments inside URLs (`https://host/path#section`).
- Normalize to canonical form for indexing/matching:
  - Unicode NFC,
  - Unicode case-fold/lowercase,
  - deduplicated per post,
  - capped number of tags per post (32).
- Preserve the original spelling in post text for display (`#Peeria`); links
  target canonical `#peeria`.
- Hashtags in messages do not become public metadata; message text is only
  searchable in the opt-in local message index.

### Signed metadata and discoverability

- Publisher parses tags with the shared parser and stores canonical tags in
  signed feed-entry `extra`:
  ```json
  {"hashtags":["peeria","p2p"],"discoverable":true}
  ```
- `discoverable` is an effective signed flag:
  - account setting: **Make my hashtagged posts discoverable in channels**
    (default: off),
  - per-post override in the composer: use account default / discoverable /
    not discoverable.
- Legacy or unmarked posts are not channel-discoverable by default.
- Feed entries are immutable; changing discoverability or hashtags later uses
  an author-signed update record, and retraction uses an author-signed
  terminal retraction record (see phase 5).

### Rendering

- Linkify hashtags in QML (`LinkifiedText`) and Web UI using an internal
  `peeria-tag:<canonical>` scheme handled by the app (not an external browser).
- Clicking a hashtag opens Search with `#tag` or the channel page.
- Post detail and feed cards show clickable tags; composer can preview tags.
- A JS equivalent parser in the Web UI must match the shared C++ behavior.

## 3. Local search

### Index

Catalog FTS5 tables in `catalog.db` (SQLite already builds with FTS5 and
JSON1):

- `entries_fts` — post/repost text, author, hashtags, timestamp.
- `post_activity_fts` — comments/replies text.
- `collections_fts` or indexed collection/file metadata.
- `hashtags(tag, entry_id, author, ts, kind, discoverable)` table with
  `(tag, ts DESC)` index.

Local message search is **opt-in** (privacy/disk usage):

- Setting: **Include local messages in search** (default off).
- When enabled, maintain an app/device-local FTS index for messages; never
  publish it or include it in catalog sync.

### Query behavior

- Safe query parser (no raw FTS MATCH injection), quoted phrases, plain terms,
  exact `#tag` filter.
- FTS5 `snippet()`/`highlight()` excerpts; ranking by exact tag boost, BM25
  relevance, recency and deterministic ID tie-break.
- Scopes/tabs: All, Posts, Tags, People, Messages, Files, optionally Comments.
- Search must respect feed visibility, relation policies, blocked/muted peers
  and future comment moderation/revocation rules.
- Server Node adds `GET /api/search` and Web UI search over its own catalog,
  contacts, collections and messages (authenticated when token configured).

### Dedicated post detail

- Search results and hashtag/channel results open a dedicated post detail view
  showing full content/media, author/profile, follow/add-contact action,
  hashtags with subscribe links, reactions/assessments/comments according to
  policy, and repost action.

## 4. Open hashtag channels

Open channels are identified by canonical hashtag (`channel:<tag>`); no owner
or central index. Curated/owned channels are a future layer.

### Private subscriptions

Local state, synced only across the user's own devices (including server-held
identity state for own devices; never published in profile/catalog):

```text
channel_subscriptions(
  tag,
  added_at,
  include_in_main_feed,
  muted,
  last_sync_cursor per source,
  last_seen/read state,
  cache/retention settings
)
```

- Subscriptions are not broadcast as a bulk interest list.
- Queries are made per tag to selected sources; using one's own Node minimizes
  third-party disclosure.
- Per-channel **Include in main feed** toggle: separate Channels page by
  default; enabled channels merge matching posts into the main Feed with a
  channel source badge, deduplicated against normal feed/other channels.

### Sources from the start

1. **Configured channel relay Nodes** (own Peeria Node, friend/community relay):
   - ingest signed discoverable post entries, verify signature/chain,
     discoverability and hashtags,
   - index by tag with quotas/cursors,
   - expose HTTP API:
     - `GET /api/channels/<tag>/posts?cursor=...&limit=...`
     - `GET /api/channels`
     - relay ingestion endpoint for signed discoverable entries,
   - Web UI channel browse/search.
   - Relays cannot forge entries; clients verify and may use multiple relays.

2. **Followed/friend peers**:
   - catalog sync messages `WantChannel { tag, cursor, limit }` and
     `ChannelPosts { tag, entries, next_cursor, more }`,
   - optional later push `ChannelUpdate` for explicitly subscribed connections,
   - only return locally stored entries with `discoverable: true` and matching
     canonical tag, subject to rate limits/pagination/filters.

3. **Single-entry fetch**
   - bounded `WantEntry`/`Entry` to retrieve one signed post entry (and
     referenced shared posts) without requesting the author's full feed.

### Refresh and cache

- Pull/cursor refresh on foreground, periodic intervals and manual refresh;
  optional push from own relay later.
- Merge relay/peer results, verify signatures/discoverability, dedupe by post
  ID, apply block/mute filters, and store in a channel cache separate from
  followed-author feed entries.
- Per-channel quotas/retention; media auto-fetch is opt-in, not automatic for
  unknown channel posts.
- Unsubscribe removes subscription; cached posts follow retention/purge rules.

### Spam and moderation guardrails

- Signed discoverable posts and relays as untrusted transport.
- Per-author/per-tag rate limits, relay quotas, pagination.
- Client block/mute author or tag, per-channel cache limits, no global trending
  metric.
- Future: curated channels with signed manifests, delegated moderation,
  revocations and privacy-preserving retrieval.

## 5. UI

- **Search page**: scopes, highlighted snippets, `#tag` results with
  Search channel/Subscribe actions, load more, opt-in message results.
- **Channels page** (separate page, accessible on mobile):
  - subscribed tags list, unread/new indicators,
  - channel detail/post list, refresh/source status,
  - include in main feed toggle, mute, block author, retention settings,
  - subscribe/unsubscribe and open post detail.
- **Post detail**: full post, author profile/follow, clickable tags, channel
  subscribe, reactions/assessments/comments per policy, repost with comment.
- **Web UI**: search and channel views/management, hashtag links, dedicated
  post detail analogous view.
- **Settings**: discoverability default, opt-in message search, relay list,
  channel cache/retention defaults.

## 6. Implementation phases

1. **Implemented (0.5.0):** hashtag parser/canonicalization, signed
   metadata/discoverability, account + per-post override; SQLite FTS5
   schema/backfill/local search; post detail; clickable hashtags in QML/Web UI;
   opt-in local message search.
2. **Implemented (0.5.0):** private channel subscriptions + own-device sync
   (desktop app state and Node state); channel cache/index (SQLite channel
   table + signed-entry cache); Channels page with subscribe/unsubscribe,
   include-in-main-feed/mute controls and mobile access; search-tag subscribe
   flow; blocked-author filtering and per-channel caps.
3. **Implemented (0.5.0):** Node relay ingestion (`POST /api/channels/ingest`,
   client-side signature/discoverability verification, dedupe/quotas) and query
   APIs; peer catalog `WantChannel`/`ChannelPosts` cursor paging; bounded
   single-entry `WantEntry`/`Entry` fetch; pull/cursor refresh on foreground,
   periodic timer and manual refresh; relay HTTP refresh; Web UI search/channel
   query and post detail parity.
4. **Implemented (post-0.5.0):** per-channel unread/new state (`last_seen`),
   per-channel cache retention (`cache_limit`, default 100, Settings default,
   desktop memory/SQLite/FTS pruning and Node relay pruning), subscription
   `added_at`/`last_sync_at` metadata, Channels page unread badges, retention
   selector and cache/source status, plus own-device sync of all channel
   subscription fields.
5. **Implemented (post-0.5.0):** author-signed post metadata update and
   terminal retraction records (`peeria-post-update-v1`/`peeria-post-retract-v1`)
   with `post_overlays` persistence, effective metadata/comment-policy
   enforcement, FTS/hashtag reindexing, feed/search/channel exclusion on
   retraction, `WantPostOverlay`/`PostOverlay` catalog sync, Node
   update/retract/overlay APIs and desktop/Web post-detail controls.
   Per-source channel status/cursors (`sources` in subscriptions, synced
   across own devices): relay/peer kind, label, status/error, fetched/new
   counts, newest cursor and next older page cursor, last sync/OK timestamps,
   Channels page **Source status** rows, and Node subscription
   storage/sync/API exposure.
6. **Implemented (post-0.5.0):** curated/owned channel manifests
   (`peeria-channel-manifest-v1`) keyed by canonical tag/owner with title,
   description, rules, monotonic sequence and delegated moderator list;
   `channel_manifests` persistence, `WantChannelManifest`/`ChannelManifests`
   catalog sync, Node `POST /api/channels/manifest` and
   `GET /api/channels/<tag>/manifest`, desktop `channelManifests`/
   `publishChannelManifest` and Channels page manifest list + publish dialog.
7. **Implemented (post-0.5.0):** channel-scoped owner/delegated-moderator
   actions (`peeria-channel-action-v1`): `hide_post`/`unhide_post`,
   `ban_author`/`unban_author` with embedded manifest proof, current-manifest
   authorization (removed moderators rejected), `channel_actions` persistence,
   latest-state channel query filtering, `WantChannelActions`/`ChannelActions`
   catalog sync, Node `POST /api/channels/<tag>/action` and
   `GET /api/channels/<tag>/actions`, desktop and Web UI channel moderation
   controls and reversible Channel moderation list (Web UI also shows curated
   manifests with a publish form).
8. **Implemented (post-0.5.0):** private identity-signed channel tag/author
   block records (`peeria-channel-block-v1`) stored in `channel_blocks`,
   viewer-scoped hiding in channel tag/author queries, own-device encrypted
   sync of raw block records, Node `/api/channels/block|unblock|blocks`,
   desktop Channels Block tag/Hide author controls and Web UI Block/Unblock
   tag + Block author controls; channel block records appear in moderation
   audit.
9. **Implemented (post-0.5.0):** explicit opt-in channel push
   (`WantChannelPush`/`CancelChannelPush`/`ChannelUpdate` catalog sync,
   `channel_push_subscribers`, subscribers only receive updates for tags they
   explicitly requested; verification/discoverability/tag checks on receive;
   desktop/Node subscription `push` flag sync, publish/ingest broadcast and
   desktop/Web UI Push updates toggles).
10. **Implemented (post-0.5.0):** privacy-preserving channel retrieval:
    server-side Node relay fetch (`POST /api/channels/fetch-relay`) verifies
    and ingests signed discoverable entries with optional relay API token and
    outbound SOCKS5/HTTP proxy config (`--socks-proxy`/`PEERIA_SOCKS_PROXY`,
    DNS-safe `socks5h://`), so clients can route relay queries through their
    own Node; desktop relay HTTP fetches support a persisted SOCKS5/HTTP proxy
    setting for Tor/Orbot or operator proxies. Node fetch updates subscribed
    channel `sources` status/cursors/errors for own-device/UI parity and
    filters locally blocked authors from fetched/channel/search results.
11. **Future:** pairing channels with additional peer policies/moderation
    layers (channel posts already honor peer blocks, channel blocks, retractions
    and channel moderation actions).

## 7. Tests

- Hashtag parser Unicode/URL/limits/canonicalization and JS parity.
- FTS search/ranking/snippets/pagination; opt-in message indexing; visibility
  filtering.
- Channel discoverability opt-in/out; relay ingest/query verification;
  peer `WantChannel` pagination/rate limits; dedupe/merge.
- Private subscription sync across own devices; include-in-main-feed toggle;
  unsubscribe/cleanup.
- Dedicated post detail navigation from search/tag/channel; comment/reaction
  policy integration; block/mute filtering.
- Node/Web UI search and channel parity.
