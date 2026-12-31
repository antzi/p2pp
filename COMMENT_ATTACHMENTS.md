# Comment Attachments

> Status: **accepted architecture and phased implementation** (Option A:
> commenter-owned attachments with a bounded signed comment index on the post
> swarm). Phase 0 hardening, Phase 1 read/display + explicit load and Phase 2
> composer support are being implemented; Phase 3 permanence/privacy polish is
> tracked below.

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

### Phase 0 — Hardening (in progress)

- [ ] Comment-specific limits in shared activity validation
      (`kMaxCommentMediaRefs`, text/size caps, valid MIME/kind fields).
- [ ] Manifest-reference validation when known/publishing and safe rejection of
      mismatched or oversized references.
- [ ] Desktop comment media resolution no longer auto-fetches or adds media to
      the shared-media list.
- [ ] Node comment publishing validates local collection references and limits.
- [ ] Regression tests for caps, invalid refs, and no-auto-fetch behavior.

### Phase 1 — Display and explicit load (in progress)

- [ ] Reusable comment attachment strip/grid using existing QML media
      components (lazy thumbnails, no autoplay, full-screen gallery).
- [ ] Render comment attachments in `FeedPage.qml`, `PostDetailDialog.qml` and
      `CommentThreadDialog.qml`, with load/fetching/unavailable states.
- [ ] Explicit fetch action requests missing manifest metadata from the
      commenter/post swarm before fetching blocks; respects quota.
- [ ] Node Web UI renders comment attachments with manual `Load attachment`
      actions and safe file/download handling.
- [ ] Hidden/blocked comments suppress attachments.

### Phase 2 — Composer attachments (in progress)

- [ ] Desktop/Android comment composers (feed, post detail, thread view) add
      attach/remove chips, enforce count/size limits, reuse local file/shared
      media publication, and support media-only comments.
- [ ] Android SAF picker purpose for comment attachments.
- [ ] Node API accepts bounded `media_paths` (and existing `media` refs) by
      publishing commenter-owned collections; Node Web UI comment composer
      accepts shared-file paths with the same limits.
- [ ] Attachment-privacy warning in the composer.

### Phase 3 — Permanence and polish (planned)

- [ ] Author-side comment retraction/delete (signed tombstone/overlay) so
      commenters can request removal of their own text/attachment references;
      document that peers holding copies may retain them.
- [ ] Optional metadata stripping for newly uploaded images and alt-text/caption
      support.
- [ ] Further retention/purge tuning for comment-only collections and
      cross-device availability; optional explicit AI attachment context as a
      later opt-in feature.

## Testing expectations

- Unit tests for `preparePostActivity`/`parsePostActivityJson`/`verifyPostActivity`
  bounds, manifest validation and media-only comments.
- `test_comments_workflow` / `test_post_activity_swarm` coverage for comment
  attachment propagation, manifest discovery, explicit fetch, hidden-comment
  suppression and delegated-device sync.
- Desktop service/QML UI checks for comment media display, explicit load,
  composer limits/chips and no auto-fetch/shared-media pollution.
- Node API/Web UI tests for `media_paths`, limits, manual load rendering and
  active-content handling.
