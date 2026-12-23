# Peeria Contact & Profile Sharing

This document specifies how a Peeria user shares one of their contacts with
their own contacts, how recipients verify and add the shared contact, and how
shared contact profiles are re-shared. It extends the stable identity and
endorsement model in [IDENTITY.md](IDENTITY.md) and the catalog feed model in
[CATALOG.md](CATALOG.md).

## Goals

- Let a user share a known contact (a person's stable `identity_id` and signed
  profile) with all of their own contacts using existing catalog feed sync.
- Keep the shared profile **self-authenticating**: the profile content must be
  signed by the subject's root/device identity, never merely asserted by the
  sharer.
- Support re-sharing a received contact share while preserving the original
  subject and profile signature and without treating re-shares as endorsements.
- Never auto-add contacts; recipients explicitly accept or dismiss a share.
- Do not leak the sharer's private local contact data (local label, notes,
  auto-download preference, messages, connectivity endpoints).

## Non-goals (first milestone)

- Selective recipient lists or private one-to-one contact cards. The first
  milestone publishes a signed `contact_share` catalog entry in the sharer's
  append-only feed, which is visible to all contacts that sync that feed.
  Recipient-scoped signed envelopes are a follow-up milestone.
- A global username/contact directory or automatic transitive contact import.
- Sharing private endpoint or device-directory snapshots. Recipients resolve
  fresh connectivity through normal BEP-46/DHT and device-directory exchange
  after adding the contact.

## Reused primitives

Current profile sharing already provides the canonical contact payload:

1. **Signed catalog profile entry** — a `profile` feed entry in the subject's
   append-only feed (`kind="profile"`, `extra={"name":"..."}`), signed by the
   subject's device certificate with root-chain proof and a content-addressed
   entry ID. Profile names are derived from these entries by desktop and Node.
2. **Catalog feed sync and reference resolution** — feed head exchange,
   segment pull, and the `referenced_author` hint used by post shares to fetch
   a missing original author's signed feed segments from the sharer.
3. **Contact add/discovery** — adding a 64-hex `identity_id` starts BEP-46/DHT
   discovery, profile fetch, device-directory exchange and fork checking.
4. **Trust model** — direct contacts are trusted sources; forwarded or
   non-contact items remain visible with an explicit provenance/trust label,
   following the endorsement trust rules.
5. **Profile names/envelopes** — profile envelopes remain a fast name-update
   notification; they are not the shared contact card because they lack a
   signed catalog entry ID.

## Protocol

### `contact_share` catalog feed entry

A contact share is a signed catalog feed entry in the **sharer's** feed:

```json
{
  "kind": "contact_share",
  "author": "<sharer identity_id>",
  "extra": {
    "subject": "<contact identity_id, 64 hex>",
    "referenced_author": "<same as subject>",
    "profile_entry_id": "<optional signed profile entry id, 64 hex>",
    "note": "optional text (max 511 bytes)",
    "via": "<optional original contact_share entry id, 64 hex>"
  }
}
```

- `author` and the feed entry signature identify who shared the contact. The
  entry uses the existing `post` device-certificate capability.
- `subject` is the shared contact's stable identity ID. It never changes across
  device or root rotation.
- `referenced_author` always equals `subject` and is the catalog-sync hint used
  to request the subject's signed feed segments from the sharer when the
  referenced profile entry is not locally available.
- `profile_entry_id` identifies the subject's signed `profile` entry. It is
  included when the sharer has a cached, verified profile entry for the subject
  and must declare `kind="profile"` and `author=subject` when present. The
  recipient still resolves the newest verified profile entry it can obtain.
- `via` records the original contact-share entry ID when the sharer received
  the contact through someone else's share (provenance only; it does not grant
  additional trust).
- No local display name, auto-download flag, note history or endpoint data is
  copied into the entry. Profile display names come from the subject's signed
  profile entry.

### Publication rules

- The sharer must either have `subject` in their contacts or have a verified
  signed profile entry / received contact share for `subject` (which enables
  re-sharing a received share).
- Publishing signs a normal feed entry, adds it to the pending batch, seals it
  into a segment, and broadcasts the new feed head to contacts using the
  existing catalog sync path.
- The entry is append-only like all catalog feed entries; sharing is visible to
  contacts syncing the sharer's feed and cannot be unshared from their caches.

### Resolution and verification

- Contacts that sync the sharer's feed receive `contact_share` entries and
  show them in People as "Shared with you" (or equivalent), with the sharer's
  provenance.
- When a received `contact_share` names a `profile_entry_id` that is not held
  locally (or names no profile entry yet), catalog sync requests the subject's
  feed segments from the sharer using the existing missing-reference-author
  path. Imported profile entries are verified and cached normally.
- The recipient resolves the subject display name from the subject's newest
  verified `profile` entry available locally, falling back to the profile entry
  named by the share, then to the identity prefix. The sharer's local contact
  label is never used.
- A share from a direct non-forked contact is labelled as trusted provenance; a
  forwarded/re-shared share is visible with its provenance and is not counted
  as a direct-contact trust claim. A share is never treated as an endorsement.
- Adding the subject is explicit and uses the normal contact flow: add by
  `identity_id`, then discover/refresh profile, device directory and fork
  status. Recipients can also copy the identity key or start a message.

### Re-sharing

Re-sharing reuses the same entry shape:

- A re-sharer publishes their own signed `contact_share` entry with the same
  `subject` and the original subject's signed `profile_entry_id` (or their
  newest cached profile entry), optionally setting `via` to the share entry
  they received.
- The original subject's profile entry and signature are preserved; the
  re-sharer only signs the new share entry.
- Re-shares resolve the subject's original signed feed/profile from the
  re-sharer (or any other holder) through the same reference resolution path.
- Re-shares do not alter the subject's identity, create an endorsement, or
  compound trust; provenance records the direct sharer and optionally the
  original share they passed along.

## API and UI surface

### Node JSON API

- `POST /api/contacts/share` — body:

  ```json
  {
    "subject": "<64 hex identity>",
    "profile_entry_id": "<optional 64 hex>",
    "note": "optional note",
    "via": "<optional 64 hex share entry id>"
  }
  ```

  Signs, queues and reports the `contact_share` feed entry. Requires the
  subject to be a contact or have a verified signed profile/received share.

- `GET /api/contacts/shares` — lists known `contact_share` entries visible in
  the local catalog store with resolved subject/sharer names, profile entry
  state, trust/provenance labels and timestamps. The same list is included as
  `contact_shares` in `GET /api/state` and `GET /api/contacts`.

### UIs

- **Node Web UI / People:** a Share action on each contact, a Shared contacts
  section showing incoming shares with Add/Message and re-Share actions.
- **Desktop shared QML / People:** the same actions, plus a share dialog for an
  optional note and a responsive narrow/mobile layout shared with Android.
- **Android:** inherits the shared People page and AppController actions.

## Milestones

- **M1 — Protocol and catalog sync (implemented):** `contact_share` feed entry
  validation, extra parsing/building helpers, catalog reference resolution for
  shares, latest-profile and kind listing support in the catalog store, and C++
  unit coverage (`test_contact_share`).
- **M2 — Node API, Web UI and integration tests (implemented):** publish share
  endpoint, contact-shares listing/state, profile-name cache updates from
  catalog entries, People Web UI Share/Add/re-Share actions, and multi-peer
  integration coverage (`test_contact_sharing`) including offline subject
  resolution and re-share provenance.
- **M3 — Desktop/QML/Android UI (implemented):** `ContactShareModel`,
  AppController share/re-share plumbing, People page contact Share action,
  Shared contacts section with signed-profile verification/Add/re-Share,
  responsive narrow/mobile layout, model/static tests and Android debug build.
- **M4 — Follow-ups (planned):** selective signed `contact_share`
  envelopes/messages, recipient dismissal/hiding, profile-update refresh hints,
  and optional root-signed device-directory snapshot sharing.

## Security and privacy notes

- The subject's signed profile entry is the only authoritative profile payload;
  `contact_share` entries add attribution and an optional note only.
- The feed-based share is a broadcast to contacts and is append-only. Selective
  sharing requires the follow-up envelope path.
- Private local labels, contact notes, auto-download preferences, conversation
  history and private/unadvertised endpoints are never included.
- A forked or revoked subject identity is still subject to normal contact
  add/fork-warning checks; a share entry cannot suppress those warnings.
