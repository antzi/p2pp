# Hashtags, Local Search and Open Hashtag Channels

Status: phases 1–3 implemented for 0.5.0 (hashtag/search/post detail, private
open-hashtag subscriptions + own-device sync + channel cache/feed inclusion,
and channel transport with catalog sync WantChannel/ChannelPosts/WantEntry/
Entry, Node relay ingest/query APIs, followed/friend peer queries and relay
Node HTTP refresh). Phase 4 future layers remain as described below.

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
- Feed entries are immutable; changing discoverability later requires a future
  signed retraction/update record.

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
4. **Future:** curated/owned channels, delegated moderation, privacy-preserving
   retrieval, pairing channels with peer policies/moderation, signed
   retraction/update records, optional relay push updates.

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
