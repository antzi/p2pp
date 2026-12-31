# Comment Attachments

> Status: **Option A implemented (Phases 0–2)** — commenter-owned attachments
> with a bounded signed comment index on the post swarm, explicit-load display
> on desktop/Android and Node Web UI, and bounded composer support across all
> surfaces. Phase 3 permanence/privacy polish remains a tracked follow-up.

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

### Phase 3 — Permanence and polish (planned)

- [ ] Author-side comment retraction/delete (signed tombstone/overlay) so
      commenters can request removal of their own text/attachment references;
      document that peers holding copies may retain them.
- [ ] Optional metadata stripping for newly uploaded images and alt-text/caption
      support.
- [ ] Further retention/purge tuning for comment-only collections and
      cross-device availability; optional explicit AI attachment context as a
      later opt-in feature.

## Implementation notes

- Shared bounds live in `common/post_activity.h` (`kMaxCommentMediaRefs = 4`,
  `kMaxCommentTextBytes = 16 KiB`, `kMaxCommentMediaFileBytes`/
  `kMaxCommentMediaTotalBytes = 25 MiB`). `CatalogStore` validates known/local
  manifests and path/size matches.
- Desktop/Android `AppController::createCommentWithMedia` publishes local
  attachments as commenter-owned collections and accepts existing shared-media
  refs; comment media is resolved without auto-fetch/shared-media pollution and
  loaded only through `fetchCommentAttachment`.
- Node `POST /api/catalog/comments` accepts `media` refs and bounded
  `media_paths`; `POST /api/catalog/comments/attachment/fetch` performs
  commenter metadata discovery plus explicit block fetch; comments/activity
  responses include `media_info` for manual Web UI rendering.
- Hidden/blocked comments are filtered by the existing listing/moderation path
  before attachment refs or media info are exposed.

## Testing expectations

- `test_comment_attachments` C++ unit checks cover activity caps, media-only
  comments, unsupported kinds/MIME and roundtrip verification.
- `test_comments_workflow` covers media refs, media-only comments, Node
  `media_paths`, local manifest validation, explicit fetch, limits and delegated
  device sync; `test_post_activity_swarm` verifies the post author does not
  auto-fetch a commenter's collection and explicitly discovers/fetches it from
  the commenter.
- `test_feed_compact_gallery` static checks cover comment media rendering,
  explicit load wiring, composer chips/shared picker and Web UI manual load
  controls.
