# Post distribution, post-swarm activity and retention policy

This document records the accepted model for how posts, comments, reactions
and shares are distributed, and how long their content is seeded/retained.

## Distribution scenarios

1. **Seeing a contact's post.** Signed post metadata reaches the node through
   catalog sync. The node fetches text/media collections from the original
   author and other swarm peers; large audio/video blocks can be streamed while
   downloading. Every block a node holds can be served to other peers in the
   same post swarm. Link previews remain locally fetched web metadata unless
   explicitly cached.
2. **Commenting or reacting on a post.** This includes seeing the post first.
   Comments, replies, content reactions and post-quality assessments are
   **post-scoped signed activity records**, not catalog feed entries. They are
   only exchanged with peers that already hold the referenced post. Comments
   and reactions therefore never make a post appear in a commenter's
   contacts' feeds; if a contact receives the post alongside a comment, that is
   scenario 3 (a share), not a comment.
3. **Sharing a received post.** This includes seeing the post first. A share
   is a new signed feed entry by the sharer referencing `repost_of` and carrying
   the sharer's optional text/media. The original post content is not duplicated
   or re-signed: contacts receive the reference and resolve the original signed
   post (and its collection manifests) from the sharer/original author swarm.
   The sharer's node seeds cached original content according to retention
   policy.

## Strict post-swarm activity

- Activity records are immutable content-addressed signed objects with kinds
  `comment`, `reaction` (content reaction, `scope=content`) and `assessment`
  (post-quality/trust signal such as trust/doubt/spam, `scope=post`). Reaction
  updates/withdrawals are new signed records.
- Activity is stored by `post_id` in a separate catalog-store table and
  exchanged with `want_post_activity` / `post_activity` catalog frames among
  peers that already hold the post. Requests for posts the receiver does not
  hold are ignored, so activity cannot leak through unrelated contact feeds.
- A node records post-swarm peers and requests missing activity when it imports
  a post; publishing activity pushes new records to known post-swarm peers and
  the original author, and recipients relay/dedupe to other holders.
- Comments/reactions are excluded from `/api/catalog/feed`. The APIs are
  `GET/POST /api/catalog/comments`, `GET /api/catalog/activity?post_id=…` and
  `POST /api/catalog/reactions` (with optional `scope:"content"|"post"`).
- Comment attachments follow [COMMENT_ATTACHMENTS.md](COMMENT_ATTACHMENTS.md):
  attachment blocks are commenter-owned collections, not auto-fetched or
  auto-pinned by post authors/readers; explicit loads follow normal content
  quota/retention rules, and hidden/blocked comments suppress attachments.
- Activity follows the post metadata retention lifetime. A user's own activity
  is retained locally so it can be re-announced when the post is available.

## Retention policy

Retention applies to content blocks and is separate from small signed metadata
retention. Multiple posts referencing the same collection combine their
requirements (longest retention, highest priority, any protection reason).

### Factors

- **Author/provenance tier** keyed by root identity (not device keys):
  own, endorsed contact, regular contact, shared by endorsed contact, shared
  by regular contact, unknown. The highest-priority provenance path wins.
- **User engagement:** shared by user, commented by user, positive content
  reaction, no interaction. Sharing creates a retention reference for as long
  as the share exists; commenting and positive interaction extend retention.
- **Content reactions vs post assessments:** content reactions describe how
  content makes the user feel and never shorten retention (negative content
  reactions are neutral). Post-quality assessments (`trust`, `doubt`,
  `informative`, `spam`, `scam`, `off-topic`, etc.) are separate signed
  signals evaluated locally; negative assessments may lower seeding priority or
  stop automatic fetching unless overridden. They are never a global score or
  automatic censorship mechanism.
- **Availability:** locally observed complete-copy availability from provider
  hints/PEX/`have_blocks`, with freshness, hysteresis and jitter. Own,
  endorsed-contact and explicitly protected posts are not removed while
  observed complete replicas are below the configured floor; if missing they
  are re-fetched. Partial streamers are tracked separately from complete
  replicas.
- **User overrides:** per-post and per-author/root-identity overrides (pin /
  keep forever, stop seeding, custom duration) take precedence over defaults.
- **Resources:** per-node quotas, aggregate user quota, bandwidth/concurrency
  limits and per-post/per-author/global opt-outs.

### Starter defaults (editable)

| Situation | Default intent |
|---|---|
| Own post | Archive/pin until removed; protect against eviction |
| Endorsed contact | Long retention/high priority; availability floor |
| Shared by user | Retain while share exists |
| Commented by user | Extended retention and full-media fetch |
| Comment-only attachment collection | Commenter-owned copies stay protected while referenced; cached remote copies use explicit-load cache TTL (default 30 days), low priority (default 8) and never auto-fetch |
| Positive content reaction | Modest extension and full-media fetch |
| Regular contact | Moderate retention |
| Shared by endorsed contact | Longer baseline than regular/unknown share |
| Shared by regular contact / unknown | Short baseline |
| Negative content reaction | Neutral for retention |
| Negative post assessment | Lower priority / stop automatic seeding locally |
| Availability below floor | Protect beyond TTL or re-fetch important content |

### Cumulative policy across owned devices and servers

- Policy defaults, per-post/per-author overrides and a compact retention
  inventory sync through encrypted own-device sync.
- Nodes have roles (archive server, opportunistic desktop, storage-limited
  device). A placement algorithm selects owned replica holders (servers
  preferred as always-on anchors) rather than requiring every device to hold
  every protected collection; protected items target a configurable minimum
  number of owned copies.
- Each node enforces local quotas while respecting global protection; if a
  protected item cannot fit, the UI surfaces an explicit warning instead of
  silently evicting it.

## Implementation status

Implemented in this slice (`0.3.0`):

- Strict post-scoped signed activity store/protocol, APIs, desktop/Web UI
  integration, contact highlighting and legacy feed exclusion.
- Share reference hints (`referenced_author`) and automatic original-feed
  resolution from the sharer.
- Retention hooks: commenting, sharing and positive content reactions fetch
  original post media under policy/override control without forcing permanent
  manual pins; policy maintenance retains, auto-fetches, or evicts it, and
  verified available blocks become seedable through the content protocol.
- Retention evaluation engine (`common/retention.{h,cpp}`): editable default
  tiers (author/share provenance, engagement, positive/negative content
  reactions vs post assessments, availability floors, priorities) and
  per-post/per-author overrides with JSON persistence; unit coverage in
  `test_retention_policy`.
- Node persistence and API: `GET /api/retention`, `POST /api/retention/policy`
  and `POST /api/retention/override` expose/edit defaults and overrides
  (`retention_policy.json` mode 0600), and auto-fetch hooks honor policy flags
  and per-post/per-author opt-outs (`test_retention_api`). The Node Web UI
  Settings page includes a retention policy and override editor.
- Explainability and maintenance: `GET /api/retention/plan` reports per-post and
  per-collection decisions with reasons, availability hold/deadline, complete
  and partial replica counts, priority, expiry, completeness and pin state;
  `POST /api/retention/run` and a periodic content maintenance pass apply
  expiry/`stop_seeding` removal (blocks/files removed, metadata retained), quota
  pruning ordered by stop/priority/expiry/received time while skipping
  protected items and manual pins, and throttled quota-aware auto-fetch for
  missing blocks of retained/protected posts. The plan reports explicit
  `warnings` when a protected/pinned incomplete collection cannot fit within
  any owned device's remaining quota instead of silently evicting it; Node Web
  UI displays these warnings in the plan viewer.
- Availability observation uses configurable provider-hint freshness,
  deterministic per-node jitter on the required protected replica floor, and a
  hysteresis grace period so protected content stays seeded while availability
  recovers; complete and partial providers are tracked separately.
- Desktop client integration: `CatalogClient` persists `retention_policy.json`,
  honors policy/override auto-fetch flags, and the desktop Settings page exposes
  the retention policy JSON plus a structured per-field override editor
  (scope/target plus pin, stop seeding, auto-fetch, priority, TTL and expiry
  fields) and a human-readable saved-override list with edit/clear controls;
  the Node Web UI provides the same structured override editor and saved list.
  `replace: true` on `POST /api/retention/override` replaces the whole
  override with the selected fields (empty replaces clear the entry), while
  omitted fields keep partial-update behavior. Desktop/Android clients also
  persist `retention_node.json` with an embedded-device default role of
  `opportunistic` (selectable archive/opportunistic/limited in Settings),
  display local/aggregated owned-device inventory, sync their inventory to the
  primary through encrypted own-device state, store synced primary/remote
  inventories, and apply role-aware auto-fetch gating (limited skips automatic
  media fetch; opportunistic defers duplicate automatic fetch when a synced
  archive holds a complete copy; archive fetches normally).
- Encrypted own-device policy sync: retention policy and overrides carry a
  monotonic `updated_at` timestamp and sync through the existing encrypted
  own-device state channel between primary Node and delegated devices,
  including the desktop `OwnDeviceSyncCodec`; newer policy/overrides win and
  clear operations propagate (`test_retention_sync`, `test_own_device_sync`).
  Concurrent offline override changes that would be overwritten (or tie at the
  same revision) record local/remote override values, timestamps and
  `kept_remote` in the synced `conflicts` list; equal-timestamp ties resolve
  deterministically and propagate, local saves clear stale conflicts, and
  `POST /api/retention/conflicts/clear` dismisses conflicts across devices.
  Both desktop Settings and the Node Web UI display these conflicts with
  formatted local/remote values and a Dismiss action.
- Post-quality assessment controls are exposed in the desktop Feed and Node Web
  UI (`trust`/`doubt`/`spam` actions stored as signed `assessment` activity,
  separate from content reactions), with counts and self state reflected in
  retention decisions. `GET /api/catalog/peer-review?post_id=…` returns
  graph-weighted peer-review counts (self=100 separate, endorsed contact=5,
  contact=2, other=1) and trusted-contact positive/negative weights; Node Web UI
  displays the weighted peer-review summary, and optional
  `peer_review_in_retention` policy (default off, threshold 2) can let trusted
  contact negative consensus inform retention without overriding self
  assessment, protection, sharing or commenting. The desktop Feed also computes
  endorsed/contact weighting and displays the weighted peer-review breakdown,
  plus per-post retention decisions (keep/evict, auto-fetch, protection,
  availability hold, stop-seeding, priority, expiry and reasons) derived from
  the same retention engine and local policy/overrides. Per-collection
  retention details are expandable in the Feed showing completeness, local pin
  state and decision reasons for each media collection.
- Comment-only attachment retention/cleanup: collections referenced only by
  live signed comments are classified separately (`getCollectionReferences`,
  excluding retracted comments, feed/pending entries, pins and public exports).
  The retention policy adds editable `comment_attachment_retention_seconds`
  (default 30 days) and `comment_attachment_priority` (default 8) fields in the
  Node/desktop structured editors. Commenter-owned copies remain protected
  while referenced; cached remote copies are explicitly-load-only
  (`auto_fetch=false`, minimum-replica floor cleared), evict under quota before
  ordinary content and expire after the cache window; plans include
  `comment_attachment:owned`/`:cached` reasons. Explicit pins/overrides can
  still keep/fetch. `POST /api/catalog/collections/cleanup` and
  `CatalogClient::cleanupLocalCollections` provide dry-run-by-default cleanup
  of unreferenced collections older than `min_age_seconds` (default 24h),
  preserving referenced/pinned/exported collections and removing orphaned
  sanitized comment sources; Node Web UI exposes a preview/confirm action.
- Retention inventory and node roles: `GET /api/retention/inventory` reports
  local/remote owned-device retention summaries (role, used/quota bytes,
  complete/partial/protected collections, comment-only collection counts/IDs,
  retained and complete collection IDs) and aggregate totals; `POST /api/retention/node` sets local role
  (`archive`/`opportunistic`/`limited`, persisted mode 0600); compact
  inventories sync through encrypted own-device state and are persisted on the
  primary and on desktop/Android clients (`retention_inventories.json`).
  Node Web UI Settings exposes role selection, aggregate inventory and
  an explainable retention-plan viewer (per-post/collection reasons, expiry,
  priority, availability hold and replica counts); desktop/Android Settings
  exposes device role selection and local/aggregate owned-device inventory
  summary;
  limited-role nodes skip automatic media fetching while archive nodes may
  protected-re-fetch. Placement prefers archive nodes for protected copies:
  opportunistic/limited nodes skip duplicate automatic fetches when a synced
  archive node already holds a complete copy, and archive nodes stop adding
  duplicate copies once the observed owned archive count meets the protected
  replica floor (`test_retention_placement`). Capacity-aware assignment filters
  eligible archive nodes by remaining quota and uses deterministic rendezvous
  ranking over `(collection, device)` so only the needed archive nodes fetch a
  missing protected copy.
- Integration tests: `test_post_activity_swarm`, `test_share_reference`,
  `test_retention_api`, `test_retention_sync`, `test_retention_placement`,
  `test_catalog_client`, updated `test_comments_workflow`.

Completed UI polish follow-up: structured per-field override editors (replacing
the raw override JSON input), human-readable saved-override summaries, and
cross-device override conflict detection/display/dismissal are implemented in
both desktop Settings and the Node Web UI. Structured default-policy editors
now cover auto-fetch/neutral-reaction toggles, availability freshness/
hysteresis/jitter, peer-review settings, engagement TTL/priority defaults and
all author/share tier defaults (TTL, priority, protected flag, auto-fetch and
minimum complete replicas) in both UIs; an advanced JSON policy fallback
remains available (desktop now edits/saves the policy object rather than the
full settings envelope).
