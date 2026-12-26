# Peeria Contact & Profile Sharing

This document specifies how a Peeria user shares one of their contacts with
their own contacts, how recipients verify and add the shared contact, and how
shared contact profiles are re-shared. It extends the stable identity and
endorsement model in [IDENTITY.md](IDENTITY.md) and the catalog feed model in
[CATALOG.md](CATALOG.md).

## Contact QR and share card

The desktop, Android and Node Web UI show a QR code for the user's stable
identity ID on the Profile / Identity view. The generated payload is versioned
and public:

```text
peeria://contact/v1/<64-hex identity_id>
```

A raw 64-hex identity is also accepted by the scanners/Add Person inputs for
convenience. The QR contains no secret, display name or endpoint data; after a
contact is added, the normal mediated profile fetch and signature verification
provide the current name.

All UI versions also generate a contact-card image (1080×1350 PNG) containing
the display name, readable grouped identity ID, a high-error-correction QR and
Peeria branding. Desktop saves the PNG through a file dialog, Android shares it
through the system share sheet, and the Web UI downloads it or invokes Web
Share. The contact-card image is unsigned; the QR still resolves to the key and
recipients verify the signed profile through the normal flow. If the name is
not yet published, the UI warns before sharing so recipients do not see an
unverified name claim.

On Android, **People → Scan** and the Add Person dialog launch the in-app QR
scanner. Third-party QR reader apps can open the same `peeria://contact/v1/...`
link through the exported `VIEW` intent filter. Scanned IDs open the Add Person
dialog prefilled and always require explicit confirmation; own IDs, existing
contacts and non-Peeria QR codes are rejected. Device-linking QR codes use the
separate `peeria-pair:` format described in [IDENTITY.md](IDENTITY.md) and can
never add a contact or authorize a device.

## Goals

- Let a user share a known contact (a person's stable `identity_id` and signed
  profile) with all of their own contacts using existing catalog feed sync.
- Keep the shared profile **self-authenticating**: the profile content must be
  signed by the subject's root/device identity, never merely asserted by the
  sharer.
- Support re-sharing a received contact share while preserving the original
  subject and profile signature and without treating re-shares as endorsements.
- Support selective private sharing: send a signed contact-share envelope to
  chosen contacts without publishing it in the feed.
- Optionally attach the subject's root-signed device-directory snapshot
  (device certificates/revocations/root chain) so recipients see devices and
  verify continuity without waiting for a direct directory exchange.
- Never auto-add contacts; recipients explicitly accept or dismiss/hide a share.
- Do not leak the sharer's private local contact data (local label, notes,
  auto-download preference, messages, connectivity endpoints).

## Non-goals (current implementation)

- A global username/contact directory or automatic transitive contact import.
- Automatic forwarding of private contact-share envelopes: re-sharing is always
  an explicit action.
- Sharing private or unadvertised connectivity/endpoint snapshots. Only the
  subject's root-signed device directory (certificates, revocations and root
  chain) is shared as an advisory snapshot; recipients still resolve fresh
  connectivity through normal BEP-46/DHT and device-directory exchange after
  adding the contact.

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
    "via": "<optional original contact_share entry id, 64 hex>",
    "device_directory": "<optional root-signed device directory JSON string>"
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
- `device_directory` is an optional raw `peeria-device-directory-v1` JSON
  snapshot signed by the subject's root key. It must verify against the subject
  identity (root chain, signature and certificates); recipients ingest it with
  the same revision/rollback/fork checks as directory exchange and ignore
  invalid/stale snapshots. It contains device certificates, revocations and root
  chain metadata only, never connectivity endpoints.
- No local display name, auto-download flag, note history or endpoint data is
  copied into the entry. Profile display names come from the subject's signed
  profile entry.

### Private signed contact-share envelope

For selective sharing, the sharer sends a directly addressed signed envelope
(kind `contact_share`, signed with the sharer's device certificate/root-chain
proof) to selected contacts instead of publishing a feed entry:

```json
{
  "peeria_contact_share": 1,
  "subject": "<contact identity_id, 64 hex>",
  "referenced_author": "<same as subject>",
  "profile_entry_id": "<optional signed profile entry id, 64 hex>",
  "note": "optional text (max 511 bytes)",
  "via": "<optional provenance entry id, 64 hex>",
  "issued_at": 0,
  "profile_entry": "<optional raw signed subject profile feed entry JSON>",
  "device_directory": "<optional root-signed device directory JSON string>"
}
```

- Recipients must be the sharer's contacts. The envelope is delivered through
  the existing signed message/pending/outbox path and is not published in the
  sharer's catalog feed or forwarded automatically.
- The optional `profile_entry` is the subject's exact signed `profile` entry.
  Recipients verify the envelope signature, then independently verify the
  profile entry signature/chain, kind (`profile`), author (`subject`) and entry
  ID before using its display name. Invalid profile entries are ignored and the
  share is shown as profile-pending.
- On receipt the recipient also requests the subject's signed feed segments
  from the sender using normal catalog sync, so the verified profile entry and
  feed become locally cached for re-sharing.
- If `device_directory` is present, the recipient verifies it against the
  subject identity and ingests it with the same rollback/fork protection as
  normal directory exchange before using it for display/device counts.
- Direct shares are stored locally with a content-derived share ID (persisted
  mode-0600) and merged with feed-share listings with a `direct` marker. They
  follow the same trust/provenance rules and are never auto-added.

### Dismissal

- Recipients can hide/dismiss a shared contact by its share ID (feed or direct),
  and sharers can remove their own feed share with the **Remove** action in the
  shared contacts list. The dismissed ID is persisted locally and filtered from
  API/state/UI listings; it does not delete the sender's feed entry, withdraw it
  from recipients' caches, or remove local catalog state. A later distinct
  share of the same contact can still appear.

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
    "via": "<optional 64 hex share entry id>",
    "recipients": ["<optional contact hex keys>"]
  }
  ```

  Without `recipients` (or with an empty array), signs, seals and reports a
  `contact_share` feed entry visible to all contacts. With one or more
  `recipients` (each must be one of this node's contacts), sends a private
  signed `contact_share` envelope to those recipients only and returns
  `{"ok":true,"direct":true,"recipients":[...]}`. Requires the subject to be a
  contact or have a verified signed profile/received share.

- `POST /api/contacts/shares/dismiss` — `{"id":"<64 hex share id>"}`: hides a
  feed or direct contact share for this node and persists the dismissal.

- `GET /api/contacts/shares` — lists known feed and direct contact shares with
  resolved subject/sharer names, `direct` marker, profile entry state,
  `device_directory_known` / `device_count`, trust/provenance labels and
  timestamps. The same list is included as `contact_shares` in `GET /api/state`
  and `GET /api/contacts`.

### UIs

- **Node Web UI / People:** a Share action on each contact plus a Share a
  contact form supporting feed share or private recipient delivery, a Shared
  contacts section showing incoming shares with Add/Message/Share/Hide and a
  Private marker for direct shares.
- **Desktop shared QML / People:** the same actions, plus a share dialog with
  optional note and contact recipient toggles (none selected = feed share),
  Hide on shared cards, and a responsive narrow/mobile layout shared with
  Android.
- **Android:** inherits the shared People page and AppController actions,
  including private recipient selection and dismissal.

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
- **M4 — Selective sharing, dismissal and directory snapshots
  (implemented):** private signed `contact_share` envelopes to selected
  contacts with embedded verified profile snapshots and optional root-signed
  device-directory snapshots, automatic subject-feed fetch from the sender for
  re-sharing, recipient dismissal/hiding persisted on Node/desktop, Web UI
  recipient selector and Hide actions, and shared QML recipient toggles/Hide
  with signed-directory device counts.

## Security and privacy notes

- The subject's signed profile entry is the only authoritative profile payload;
  `contact_share` entries add attribution and an optional note only.
- The feed-based share is a broadcast to contacts and is append-only. Use the
  signed private envelope path for selective delivery; recipients can still
  explicitly re-share what they receive.
- Private local labels, contact notes, auto-download preferences, conversation
  history and private/unadvertised endpoints are never included.
- A forked or revoked subject identity is still subject to normal contact
  add/fork-warning checks; a share entry cannot suppress those warnings.
- Dismissal is a local visibility filter, not a network withdrawal; the original
  feed entry or a recipient's cached copy is unaffected.
