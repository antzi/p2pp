# Comment Attachments

> Status: **Option A implemented (Phases 0–3)** — commenter-owned attachments
> with a bounded signed comment index on the post swarm, explicit-load display
> on desktop/Android and Node Web UI, bounded composer support, signed
> comment retraction/tombstones, attachment alt text/captions and default
> JPEG/PNG/WebP metadata stripping for newly uploaded image attachments.

Comment attachments reuse Peeria's signed catalog collections and Merkle block
transfer. The comment record stays a small signed `peeria-post-activity-v1`
object so threads remain discoverable and verifiable across the post swarm, while
attachment bytes are published, stored and seeded by the **commenter** (and any
peer that explicitly fetches/pins them), not automatically by the post author.

## Ownership and storage model (accepted Option A)

1. **Commenter owns attachment collections.**
   - When a commenter attaches media, their client publishes normally signed
     catalog collection(s) with the commenter's identity/device chain and keeps
     the blocks locally so their devices can seed them.
   - The signed comment activity contains only the small `FeedMediaRef` index
     entries (`collection`, `path`, `name`, `size`, `mime`, `kind`) in addition
     to text, parent id, timestamp, audience proofs and signature.
   - Post author and other post-holders store only the bounded signed comment
     record/references. They do **not** auto-fetch, auto-pin or seed comment
     attachment blocks.
   - A reader who explicitly loads an attachment caches/seeds it as normal
     content under quota/retention rules; this is opt-in caching, not mandatory
     mirroring.

2. **Bounded replicated comment index.**
   - Keep comment text + attachment references inline in the signed activity so
     threads, reply ordering, audience proofs, moderation and AI discussion
     review continue to work even when a commenter is offline.
   - Bound the replicated object explicitly:
     - max **4** media references per comment;
     - max **16 KiB** comment text;
     - max **25 MiB** per referenced file and **25 MiB** total referenced bytes
       per comment;
     - all refs must have valid collection ids, safe paths, valid MIME text and
       safe kind metadata.
   - Local publishing requires referenced collection manifests to exist locally
     and match the referenced path/size/range and limits. Incoming activities are
     accepted for later display only when within bounds; if a referenced
     manifest is already known locally, mismatches/oversize refs are rejected.
   - Existing per-post/per-author/global activity quotas remain in force.

3. **No implicit fetch or shared-media pollution.**
   - Comment media is never auto-fetched during feed refresh and is not added
     to the post-composer shared-media picker unless explicitly saved by the
     user.
   - Missing attachment content shows an unavailable/load state. On explicit
     action the client requests the collection manifest from the commenter /
     post-swarm peers, then fetches the selected path's blocks under normal
     quota/availability controls.
   - Commentary/hidden/blocked comments never expose attachment UI or trigger
     requests.

4. **Privacy and moderation model.**
   - Comment audience policies gate who may publish/display comments, but
     catalog collections are **not encrypted or ACL-bound**. UI copy must state
     that attached media is shared like other Peeria media and may be copied by
     peers.
   - Moderation hide/ban and peer blocking suppress the full comment including
     attachments; local cleanup may drop comment-only attachment blocks when
     unreferenced. Peers that already downloaded a copy cannot be forced to
     delete it.
   - Active content (HTML/SVG/PDF/JS etc.) is never rendered inline; it is
     treated as a download-only file using the existing safe content-type rules.
   - AI context continues to use comment text only by default; attachment bytes
     are never sent to an AI provider automatically.

## Phases

### Phase 0 — Hardening (implemented)

- [x] Comment-specific limits in shared activity validation
      (`kMaxCommentMediaRefs`, text/size caps, valid MIME/kind fields).
- [x] Manifest-reference validation when known/publishing and safe rejection of
      mismatched or oversized references.
- [x] Desktop comment media resolution no longer auto-fetches or adds media to
      the shared-media list.
- [x] Node comment publishing validates local collection references and limits.
- [x] Regression tests for caps, invalid refs, and no-auto-fetch behavior.

### Phase 1 — Display and explicit load (implemented)

- [x] Reusable comment attachment strip/grid using existing QML media
      components (lazy thumbnails, no autoplay, full-screen gallery).
- [x] Render comment attachments in `FeedPage.qml`, `PostDetailDialog.qml` and
      `CommentThreadDialog.qml`, with load/fetching/unavailable states.
- [x] Explicit fetch action requests missing manifest metadata from the
      commenter/post swarm before fetching blocks; respects quota.
- [x] Node Web UI renders comment attachments with manual `Load attachment`
      actions and safe file/download handling.
- [x] Hidden/blocked comments suppress attachments.

### Phase 2 — Composer attachments (implemented)

- [x] Desktop/Android comment composers (feed, post detail, thread view) add
      attach/remove chips, enforce count/size limits, reuse local file/shared
      media publication, and support media-only comments.
- [x] Android SAF picker purpose for comment attachments.
- [x] Node API accepts bounded `media_paths` (and existing `media` refs) by
      publishing commenter-owned collections; Node Web UI comment composer
      accepts shared-file paths with the same limits.
- [x] Attachment-privacy warning in the composer.

### Phase 3 — Permanence and polish (implemented, with follow-ups)

- [x] Author-side comment retraction/delete via signed `comment_retract`
      activity tombstones (`POST /api/catalog/comments/retract`,
      `CatalogClient::publishCommentRetract`, `Node::retractCatalogComment`).
      Only the original comment author can retract; local storage deletes the
      comment/FTS index entry and records a tombstone keyed by target id so
      late replays are ignored. Tombstones replicate through post-activity sync,
      remove the comment and attachment references from comments/activity APIs
      and AI/social views, and survive sync to delegated devices and post-swarm
      peers. Desktop/Android comment rows and Node Web UI expose Delete
      controls for own comments with the warning that peers holding copies may
      retain them.
- [x] Attachment alt-text/caption support: API accepts bounded `media_alt`
      strings aligned to attachment indexes; the signed comment `extra` stores
      them, Node/desktop/Android composers provide an optional alt-text field,
      and Node Web UI/desktop/Android render alt text/captions (including image
      `alt` attributes and accessible labels).
- [x] Default metadata stripping for newly uploaded comment image
      attachments: shared `common/media_sanitize.*` removes JPEG EXIF/XMP/IPTC/
      comments, PNG textual/tEXt/zTXt/iTXt/eXIf/tIME and WebP EXIF/XMP chunks
      with WebP flag/RIFF size updates. Node `media_paths` strips by default
      (`strip_metadata:false` opts out per request); desktop/Android comment
      local-file publication strips and persists sanitized source files under
      `<data>/sanitized_media/`; non-JPEG/PNG/WebP attachments are untouched.
- [x] Local cleanup for retracted comment attachments: when the comment author
      retracts a comment, unreferenced commenter-owned attachment collections
      are purged locally (Node + shared desktop/Android catalog client) and
      their internal sanitized source files under `<data>/sanitized_media/`
      are deleted. Collections still referenced by another comment, message,
      pin or public export are preserved; `POST /api/catalog/comments/retract`
      accepts `delete_attachments:false` to keep them explicitly. Peers that
      already downloaded copies are not affected.
- [x] Optional explicit AI attachment context: Node `POST /api/ai/chat`
      accepts `include_comment_attachments:true` (default false) for
      `comment_chat`/discussion tasks and explicit `chat`+`include_comments`,
      appending bounded attachment metadata (name, kind/MIME/size and
      user-provided alt captions) to comment context through shared
      `commentAttachmentContext`; file bytes are never read or sent. Node Web
      AI thread/AI-chat panels and desktop/Android `AiThreadDialog`/`AiDraftDialog`
      expose explicit opt-in toggles defaulting off; desktop/Android
      `AppController` passes the flag into `loadAiPostContext`.
- [x] Retention/cleanup tuning and cross-device availability: collections
      referenced only by live signed comments are classified separately
      (`CollectionReferences`/`getCollectionReferences`, excluding retracted
      comments and feed/pending/pin/export references). Retention policy adds
      `comment_attachment_retention_seconds` (default 30 days) and
      `comment_attachment_priority` (default 8) and exposes them in the
      Node/desktop structured policy editors. Commenter-owned attachment
      collections remain protected while referenced; cached remote copies are
      evicted under quota before ordinary content and expire after the cache
      window, and comment attachments are never auto-fetched unless explicitly
      pinned/overridden. Retention plan reports `comment_attachment:owned` /
      `comment_attachment:cached` decisions. Owned-device retention inventories
      include `comment_only_collections` and `comment_only_collection_ids`
      (synced and aggregated) so linked devices know which comment-only copies
      are available. `POST /api/catalog/collections/cleanup` (Node) and
      `CatalogClient::cleanupLocalCollections` (shared desktop/Android core)
      provide safe dry-run-by-default unreferenced collection cleanup with a
      minimum-age policy, preserve pinned/exported/referenced copies, and prune
      orphaned sanitized comment sources; Node Web UI Collections exposes a
      dry-run/confirm action.

## Implementation notes

- Shared bounds live in `common/post_activity.h` (`kMaxCommentMediaRefs = 4`,
  `kMaxCommentTextBytes = 16 KiB`, `kMaxCommentMediaFileBytes`/
  `kMaxCommentMediaTotalBytes = 25 MiB`). `CatalogStore` validates known/local
  manifests and path/size matches.
- Desktop/Android `AppController::createCommentWithMedia` publishes local
  attachments as commenter-owned collections and accepts existing shared-media
  refs; comment media is resolved without auto-fetch/shared-media pollution and
  loaded only through `fetchCommentAttachment`.
- Node `POST /api/catalog/comments` accepts `media` refs, bounded `media_paths`
  and `media_alt`; it strips image metadata from local `media_paths` by default
  (`strip_metadata:false` opts out). `POST /api/catalog/comments/retract`
  publishes an author-signed tombstone; `POST
  /api/catalog/comments/attachment/fetch` performs commenter metadata discovery
  plus explicit block fetch; comments/activity responses include `media_info`
  for manual Web UI rendering.
- Shared `common/media_sanitize.*` performs byte-level JPEG/PNG/WebP metadata
  stripping without image decoding; it is used by Node `media_paths` and the
  desktop/Android comment local-file publisher. Sanitized authored sources are
  persisted under `<data>/sanitized_media/` so collection serving/export keeps
  working after the request.
- Hidden/blocked comments are filtered by the existing listing/moderation path
  before attachment refs or media info are exposed.

## Testing expectations

- `test_comment_attachments` C++ unit checks cover activity caps, media-only
  comments, unsupported kinds/MIME, alt text validation/roundtrip, signed
  comment retractions and malformed retraction rejection.
- `test_media_sanitize` C++ unit checks cover JPEG/PNG/WebP metadata stripping,
  RIFF/VP8X updates, truncated/random-input robustness and invalid/unsupported
  inputs.
- `test_comment_attachments` also covers `commentAttachmentContext` metadata
  formatting/sanitization without file bytes.
- `test_ai_api` verifies attachment metadata is omitted by default, included
  only with explicit opt-in (and never file bytes), and Web UI exposes the
  opt-in controls; `test_ai_desktop.py`/`test_ai_desktop_ui` cover the
  desktop/Android toggle and request flag.
- `test_comments_workflow` covers media refs, media-only comments, Node
  `media_paths`, metadata stripping/opt-out, `media_alt`, signed retraction,
  pinned/referenced/`delete_attachments:false` retention, unreferenced
  collection + sanitized-source cleanup, comment-only retention plan/inventory,
  dry-run/age/applied unreferenced cleanup and delegated-device sync of
  comments/retractions; `test_post_activity_swarm` verifies the post author
  cannot retract another commenter's comment and explicitly discovers/fetches
  commenter-owned attachments. `test_catalog_client` covers shared-core comment
  retraction cleanup of collections and sanitized sources, comment-only
  classification/inventory and dry-run/applied cleanup of unreferenced
  collections plus orphan sanitized sources. `test_retention_policy` covers
  comment-attachment retention/priority/no-auto-fetch decisions;
  `test_retention_api`/`test_retention_sync` cover policy fields, inventory
  fields and structured UI controls.
- `test_feed_compact_gallery` static checks cover comment media rendering,
  explicit load wiring, composer chips/shared picker, alt-text fields,
  retraction controls and Web UI manual load controls.
