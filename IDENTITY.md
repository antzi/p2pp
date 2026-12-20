# Peeria Multi-Device Identity, Key Rotation & Endorsements

> Status: **Phase 7.6 complete — Milestones 1–4 implemented.**
> M1 delivered algorithm-agile certificate/rotation/witness/backup primitives,
> delegated device mode, v4 posts/envelopes and legacy compatibility. M2 added
> one-time-code device linking and management (`p2ppd` API + Web UI +
> `scripts/peeria-device-pair.py`), root-signed device directories and
> revocation, certificate renewal/rotation, root rotation with persisted
> rotation chains/witness acceptance, encrypted recovery backup export,
> chain-carrying v4 content/peer handshakes, and companion directory/revocation
> plus per-device control signatures and sealed mailbox payloads. M3 adds
> automatic directory/witness exchange, multi-endpoint device resolution and
> fan-out/dedupe, encrypted own-device state sync, device-signed profile
> updates, automatic companion directory updates + rotation witnesses and
> fork warnings in the Web UI. M4 adds signed cross-person endorsements and
> withdrawals, distribution/forwarding via P2P and companion mailbox relay,
> graph-relative trust summaries/warnings and desktop/Web endorsement UI.

This document defines how one person can use Peeria on multiple devices (desktop,
mobile, tablet) under a single identity, how keys expire and rotate like a
lightweight certificate hierarchy, how identities survive algorithm changes, and
how people can cryptographically endorse each other.

The design stays decentralized: there is no central authority or account server.
Existing Ed25519 identities and v3 signed posts remain valid throughout the
migration.

## 1. Goals and non-goals

### Goals

- One person is represented by one stable `identity_id` on all of their devices.
- Contacts see one person, one conversation and one author even when posts or
  messages originate from different devices.
- Each device has its own revocable key and certificate; the root/private key is
  not copied to secondary devices.
- Device keys expire on a short schedule (2 years or less); root keys live longer
  and rotate with an overlapping, verifiable continuity chain.
- A person's identity survives root key rotation and future algorithm changes
  (including post-quantum migration) without losing contacts or history.
- Contacts and companion nodes detect conflicting root rotations (forks) and
  reject rollbacks.
- People can publish signed endorsements for another person's stable identity,
  forming an opt-in web of trust that resists impersonation and Sybil-only
  authority.
- Existing installs, contacts, v3 posts/events and companion flows keep working.

### Non-goals (for Phase 7.6)

- No global username registry, central certificate authority, or mandatory
  network-wide identity verification.
- Endorsements are claims by peers, not absolute proof of real-world identity.
- The companion node never holds the parent's root key.
- Mobile UI/keystore integration is Phase 9; the core APIs and testbed are built
  first using a simulated secondary `p2ppd` device.

## 2. Terminology and identity hierarchy

| Concept | Meaning |
|---|---|
| `identity_id` | Stable person identifier derived from the genesis root key. For current Ed25519 identities this is the existing 64-hex `identity_pk`, preserving contacts and content compatibility. It never changes. |
| Root key / root generation | Time-limited key (default 5 years) authorized to sign device certificates, root rotations, witnesses and identity-level endorsements. It is not the normal transport/content key. |
| Device key | Per-device signing key (Ed25519 now; algorithm-tagged for the future) used for peer transport and signing content, events, messages and sync envelopes. |
| Device certificate | Root-signed certificate binding `identity_id`, current root, device key, encryption key, name/kind and capabilities. |
| Device encryption key (`enc_pk`) | Per-device X25519 key used for encrypted own-device sync and mailbox sealing. |
| Device directory | Root-signed list of active device certificates, revocations and sequence/revision, published for contacts/companion nodes. |
| Companion node | A delegated service device (separate node identity) authorized by the parent/root grant for `mirror`, `mailbox` and `tunnel`; it never receives the root key. |
| Witness | A contact or peer that countersigns a root rotation after verifying it, helping distribute and protect the rotation chain against forks/rollbacks. |
| Endorsement | A signed claim by one identity about another stable `identity_id` (e.g. verified identity, display name, role/authority). |

Root key custody (decided):

- The root/admin key lives on the **primary device** in OS secure storage where
  available (Keychain / Android Keystore / Secret Service; permission-0600 file
  fallback on Linux), protected by encrypted recovery backup.
- The long-term target is a **separate primary device key** as well, so the root
  key is only used for certificates, rotations and witnesses. Existing installs
  map `identity.seed` to both the root key and the legacy primary device key
  (`device_pk == root_pk`, self-signed certificate) so contacts, BEP-46 records
  and v3 content keep working. Once v4 is deployed, the primary can rotate to a
  separate device key without changing `identity_id`.
- Secondary devices hold only `device.seed` + `device_cert.json` (and never
  `identity.seed`).
- Recovery backup: passphrase-encrypted root backup
  (`peeria-identity-backup-v1`, libsodium `crypto_pwhash` + `crypto_secretbox`),
  restorable on a new primary. Normal planned root rotation requires the old root
  key; if the root key itself may be compromised, recovery rotates to a new
  identity (and witnesses help detect conflicting chains).

### Key and signature agility

All new canonical formats are algorithm-agile from day one:

- Keys and signatures carry an explicit algorithm identifier (e.g. `ed25519`,
  future `ml-dsa-65`, hybrid `ed25519+ml-dsa-65`).
- Key IDs/fingerprints hash over `(alg, key_bytes)`, not just raw key bytes.
- Signatures are domain-separated, versioned and length-prefixed; unknown
  algorithms are rejected, not guessed.
- Envelopes/certificates may carry multiple signatures so algorithm migrations
  can use dual/hybrid signatures during a transition period.
- Root rotation can authorize a new algorithm while keeping `identity_id`;
  rotation records from the old algorithm are dual-signed by the new key and
  preserved/witnessed so a later break of the old algorithm cannot silently
  forge an alternative rotation chain.

## 3. Identity lifecycle

### 3.1 Primary/root mode and migration

- Existing `identity.seed` remains the root key and `identity_pk`/`identity_id`.
- A self-signed primary device certificate (`device_pk == root_pk`, full
  capabilities) is generated for v4 verification and linked-device flows.
- Primary continues emitting legacy v3 posts / v1 events while compatibility is
  needed; it accepts both legacy and v4.
- New installations can generate the root key plus a separate primary device
  key from the start; existing installs can adopt the separate primary device
  key after v4-aware contacts are available.

### 3.2 Device linking (Milestone 2 UI, protocol in Milestone 1)

1. New device generates its `device_pk` + `enc_pk` and a pairing request
   (device name/kind, nonce, ephemeral endpoint/relay details) shown as QR or
   one-time code.
2. Primary/root device confirms the device and signs
   `peeria-device-cert-v1` with the root key.
3. New device imports and stores the certificate; root key never leaves the
   primary.
4. Both devices perform an encrypted bootstrap sync of contacts/profile/
   conversations/pins (Milestone 3) and the primary publishes an updated
   root-signed device directory.
5. Any device can be primary; the flow is symmetric. Desktop can display the QR
   and receive the request over LAN/companion relay; phone scans it later.

### 3.3 Device certificate

`peeria-device-cert-v1` canonical fields (length-prefixed signing input;
JSON is the wire/display representation):

```text
peeria-device-cert-v1
root_alg=<alg>
root_pk=<key>
device_alg=<alg>
device_pk=<key>
enc_alg=<alg>
enc_pk=<key>
name=<device name>
kind=desktop|mobile|tablet|server
capabilities=<sorted comma-separated: post,message,react,endorse,profile,sync>
issued_at=<unix>
expires_at=<unix>
serial=<random hex>
signature=<root signature>
```

Defaults and rules:

- Device certificate lifetime: **default 18 months, hard maximum 2 years**; it
  must never outlive the signing root generation.
- Renewal window opens around 90 days before expiry; the device generates a new
  device key, requests renewal from the current root, and old/new certs overlap
  briefly before the old key expires or is explicitly revoked.
- The root-signed directory/revocations invalidate a device before expiry when
  needed (lost/stolen device).
- Capabilities are explicit so a device cannot sign operations it was not
  authorized for.

## 4. Root key rotation and witnesses

### 4.1 Root rotation record

```text
peeria-root-rotation-v1
identity_id=<hex>
seq=<monotonic integer>
prev_root_alg=<alg>
prev_root_pk=<key>
new_root_alg=<alg>
new_root_pk=<key>
issued_at=<unix>
effective_at=<unix>
new_not_after=<unix>
old_retire_at=<unix>
reason=planned|algorithm|other
old_root_sig=<signature over canonical record>
new_root_sig=<signature by new root proving possession>
optional_witness_sigs=[...]
```

Validation rules:

- Chain starts at the genesis root recorded for `identity_id`; sequence numbers
  are contiguous and monotonic.
- Each rotation has a valid signature by the previous root (authorization) and by
  the new root (possession). During algorithm migrations both algorithms sign.
- Historical signatures are verified against the key that signed them **at
  issuance time**, even after that key has expired. The current root generation
  and device certificate must be valid at present time.
- `old_retire_at` defines an overlap window. Old-root-signed device certs remain
  accepted until `min(cert.expires_at, old_retire_at)`; active devices are
  reissued certificates under the new root during the overlap.
- A valid rotation with a higher sequence supersedes an older chain; rollbacks
  to lower sequences are rejected.
- Default root lifetime is **5 years**; planned rotation starts around 6 months
  before expiry. The identity itself never expires.

Distribution and discovery:

- Rotation chains are distributed via signed P2P events, own-device sync,
  companion relay/mailbox, profile/identity descriptors and contact cards.
- Existing contacts cache the latest verified chain and the companion node
  updates its paired-parent root chain on rotation.
- During overlap the old root's BEP-46 identity record points to the new identity
  descriptor. New contacts receive `identity_id` plus the current chain (or a
  chain reference/current root proof) in the contact card; there is no global
  username lookup dependency.

### 4.2 Fork detection and witnesses

Recovery uses the encrypted root backup plus witness-protected rotation chains
(decided). Contacts, endorsers and optionally companion nodes can countersign a
verified rotation:

```text
peeria-rotation-witness-v1
identity_id=<hex>
seq=<n>
prev_root=<alg:key>
new_root=<alg:key>
chain_hash=<sha256 of canonical rotation record>
witness_identity=<hex>
witness_root=<alg:key>
issued_at=<unix>
signature=<witness signature>
```

- Witnesses sign only after verifying authorization, possession and chain
  continuity.
- Peers cache the highest valid chain and gossip new rotation/witness records.
- Two valid records for the same `identity_id`/`seq` with different keys are a
  **fork**: peers never auto-switch, keep both chains as evidence, and surface a
  clear warning.
- Local policy treats a rotation as confirmed once it has old/new signatures
  plus enough witnesses from trusted contacts; a fork conflicting with a
  previously witnessed chain is rejected.
- Witnesses also make algorithm migrations safer: they preserve evidence of the
  intended successor even if an old algorithm is later broken.
- Optional future strengthening (not chosen now): a pre-authorized offline
  recovery key or threshold admin devices for emergency rotation when the root
  key is lost/compromised.

## 5. Device directory, contacts and routing (Milestone 3)

- Contacts stay keyed by `identity_id`; local contact state includes a cached
  `devices[]` list from the root-signed device directory
  (`peeria-device-directory-v1`: certificates, revoked serials, revision).
- Primary/root publishes directory updates on link/revoke/rotation. Each device
  publishes its own BEP-46 reachability record keyed by `device_pk` with current
  addresses/connection status, so device roaming does not need the root key.
- Peer extension handshake carries `p2pp_root` + compact device certificate
  alongside the existing transport `p2pp_pk`. Verification maps `device_pk` to
  `identity_id`; legacy peers omit both fields, so root == device.
- Messages addressed to a person resolve the directory and fan out to reachable
  devices, deduplicated by stable message IDs; offline devices are served by the
  companion mailbox/outbox.
- Own-device state sync uses encrypted pairwise device channels (direct
  LAN/P2P or companion node as a payload-blind relay/mailbox) and syncs
  contacts, conversations/read state, own posts, reactions/stats, profile,
  blocks and pinned/keep state. Device-local settings (paths, ports, bind
  addresses) stay local. Sync uses cursors, idempotent upserts and tombstones.

## 6. Signed content v4

Canonical names (all length-prefixed and domain-separated, with algorithm tags):

- **Post descriptor v4** (`peeria-post-sign-v4`): descriptor has `v:4`,
  `author=<identity_id>`, `root_pk`, `device_pk`, embedded `device_cert`
  (compact `peeria-device-cert-v1` token), `root_chain` (array of
  `peeria-root-rotation-v1` tokens; empty when root == identity), existing post
  fields and `sig` by the device key. The v4 canonical signature input binds
  the certificate hash, root/device keys and post fields. Verification follows
  the root chain from `author` to `root_pk`, verifies it is currently effective
  and matches the certificate root, then verifies the certificate and device
  signature. Primary devices keep emitting v3 until the root is rotated or a
  delegated device signs; both formats are verified by contacts and companion
  mirror.
- **Events** (`peeria-event-sign-v1`): generic signed envelope
  (`peeria_envelope:1`, kind `event`, author/root, `root_chain`, embedded
  device certificate, base64url payload, Ed25519 signature over
  `peeria-envelope-sign-v1` canonical bytes) wraps
  `post_seen`/`post_reaction`/`post_reshare`/`post_stats`; reactions/stats are
  keyed by the person's `identity_id`.
- **Messages** (`peeria-message-sign-v1`): signed envelope (kind `message`)
  with sender `identity_id`, `root_chain`, embedded device certificate, payload
  body (text/media) and signature. Incoming valid envelopes are unwrapped to the
  inner payload for storage/UI; certificates are compact tokens and the core
  pending-message buffer was enlarged (4 KB) to fit signed envelopes offline.
- **Profile** (`peeria-profile-sign-v1` / envelope kind `profile`): delegated
  devices publish `{"peeria_profile":1,"name":…,"updated_at":…}` signed with
  their `profile` capability; the primary device applies the update, refreshes
  its root-signed BEP-46 profile record and the primary/contacts also receive
  the signed profile envelope. Primary legacy profile publishing remains intact;
  desktop `AppController` signs and applies delegated profile envelopes too.
- **Peer handshake:** `p2pp_chain` carries the root chain CSV alongside
  `p2pp_pk`/`p2pp_root`/`p2pp_cert`; receivers verify the chain to the
  certificate root before mapping the device to the root contact.

Verification accepts:

1. **Legacy v3 / v1:** signed by `author`/sender directly (genesis/current root
   key acts as unit chain).
2. **v4:** `author == identity_id`, root chain valid from genesis to current
   root, device certificate signed by current root, `cert.device_pk == signer`,
   capability allows the operation, certificate not expired/revoked, and then
   the content signature verifies with the device key.

Primary devices continue producing legacy formats during transition for old
peers; delegated devices produce v4/signed envelopes. Existing contacts and v3
content remain readable; old clients see primary content as before, while
secondary-device content requires updated peers to verify.

Companion integration:

- Pairing binds `parent_pk` to the parent's `identity_id` (root).
- Companion mirror accepts v4 parent posts/re-shares when `author == paired
  parent identity_id` and the device certificate chains to the paired parent's
  trusted root chain; unknown, revoked or non-parent certificates are rejected.
- Companion mailbox/event handling verifies v4 parent events. Per-device
  certificate control signatures and per-device mailbox sealing are part of the
  device-linking/control work after Milestone 1 (root-key sealing stays for
  primary compatibility until then).

## 7. Cross-person endorsements (web of trust)

Stable identity + claims (decided). Endorsements bind to the person's stable
`identity_id` with current root/chain context, so they survive legitimate root
rotation and are not inherited by a new/impersonating identity.

```text
peeria-endorsement-v1
id=<content id>
endorser_identity=<identity_id>
endorser_root_chain=<proof or chain reference>
subject_identity=<identity_id>
subject_root=<current root key + chain seq snapshot>
claims=[
  {"type":"identity_verified"},
  {"type":"name","value":"Alice"},
  {"type":"role","value":"community-moderator"},
  {"type":"custom.<namespace>","value":"..."}
]
issued_at=<unix>
expires_at=<unix or 0>
visibility=public|contacts
note="optional text"
signature=<endorser root or device cert with endorse capability>
```

- Canonical signing input: `peeria-endorsement-sign-v1`, algorithm-tagged and
  length-prefixed.
- Signing authority: normally the endorser's root key on the primary device;
  delegated device certificates with the `endorse` capability may sign after
  explicit user confirmation.
- Withdrawal: a signed `peeria-endorsement-withdrawal-v1` removes an
  endorsement; optional expiry (default configurable, e.g. 2 years) and renewal
  are supported.
- Distribution: small signed content-addressed descriptors/events announced to
  contacts, forwarded via outbox/companion mailbox, referenced from the subject's
  identity/profile descriptor and cached in the local `endorsements` store. No
  central registry is required.
- Trust evaluation: UI shows "endorsed by N of your contacts" and the endorser
  list/identities relative to the viewer's trusted graph (direct endorsements
  first, optional transitive weighting). A raw global count is not treated as
  proof: Sybil keys can endorse each other, but they cannot inherit another
  identity's continuity chain, history or endorsements. Unendorsed or
  conflicting/forked identities are clearly warned about.
- Rotation synergy: contacts/endorsers may co-sign root rotation records as
  witnesses; legitimate rotations keep endorsements tied to the same
  `identity_id`, while forks/compromises surface through conflicting witnesses
  and require re-verification.

**Implementation (M4):** tokens use `peeria-endorsement-v1.` /
`peeria-endorsement-withdrawal-v1.` prefixes over `peeria-endorsement-sign-v1`
canonical bytes (content id = SHA-256 of signing bytes). The signer may be the
endorser's root key (with `root_chain` proof for rotated roots) or a device
certificate carrying the `endorse` capability, with chain verification at
issuance time. Server nodes store verified tokens in `endorsements.json`,
expose `/api/endorsements` (with graph-relative summary), and distribute signed
`endorsement` / `withdrawal` envelopes to contacts, the subject, linked devices
with deduplicated forwarding. Companion nodes verify/store relayed endorsements
and seal non-parent endorsements into the offline mailbox for the parent.
`/api/state` exposes per-contact endorsement counts, whether you endorsed the
subject, `unendorsed`/fork warnings and an own-identity `endorsement_summary`;
the Web UI adds the People “Endorsements (web of trust)” signing/withdrawal
form, per-contact trust badges and an overview summary, while the desktop
People/Profile pages add an endorsement dialog, contact badges and own summary.
Verified non-contact/Sybil endorsements are visible but excluded from
`trusted_contacts`, and forked endorsers are not counted as trusted.

## 8. Milestones (Phase 7.6)

### M1 — Identity core + v4 protocol ✅ COMPLETE
> **Phase 7.8 update:** The clean-slate catalog redesign retired the legacy
> v3/v4 post descriptor format, post-stats event envelopes and companion mirror
> upload API described in the historical M1/M2/M3 notes below. Device
> certificate/root-chain envelope verification remains the foundation: catalog
> feed entries and collection manifests are signed via the same device-cert
> envelope scheme, and companion nodes mirror the paired parent's signed
> catalog feed/collections. Linked-device catalog entries sync through the
> catalog protocol under the shared identity instead of shipping post
> descriptors inside encrypted state sync.


Implemented in `core/include/p2pp/identity.h` / `core/src/identity.c`,
`core/src/daemon.c`, `core/src/bt_wire.c`, `server/src/media.cpp`,
`server/src/node.cpp`, `server/src/api.cpp` and `desktop-qml/src/app_controller.cpp`:

- Algorithm-tagged device certificates (`peeria-device-cert-v1`) with
  Ed25519 device keys + derived X25519 encryption keys, capabilities, serial,
  max lifetime 2 years (default 540 days), expiry/clock-skew/tamper checks and
  token encoding/hash helpers.
- Root rotation records (`peeria-root-rotation-v1`) with old-root + new-root
  signatures, monotonic chain enforcement, rollback/fork/gap rejection, expiry
  checks and optional witness records (`peeria-rotation-witness-v1`).
- Encrypted `peeria-identity-backup-v1` export/import using libsodium
  `crypto_pwhash` + `crypto_secretbox`.
- Generic signed envelope canonical bytes (`peeria-envelope-sign-v1`) with
  event/message/profile capability checks.
- Delegated device mode in the core daemon: `device.seed` + `device_cert.json`
  (no root seed) or primary/legacy `identity.seed` with auto-generated
  self-signed `device_cert.json`; `device_pk`/`device_sk` separated from
  `root_pk`/`root_sk`; profile publishing/identity-record updates require the
  root key; pending-message buffer enlarged to 4 KB.
- Peer extension handshake carries `p2pp_pk` (transport device), `p2pp_root`
  and compact `p2pp_cert`; receivers verify the certificate and map
  `device_pk -> root identity`; legacy peers without cert map root == device.
- v4 post descriptors (`peeria-post-sign-v4`, certificate hash/root/device/post
  fields signed by device key), verified in `server/src/media.cpp` and desktop;
  primary/legacy v3 descriptors remain readable/verifiable. `p2ppd` emits v3
  on primary devices and v4 when running as a delegated device.
- Signed event/message envelopes used by delegated devices for
  `post_seen`/`post_reaction`/`post_reshare`/`post_stats` and chat messages;
  legacy primary content remains accepted; desktop `AppController` signs and
  verifies v4 posts, envelopes and shows root/device keys in Profile.
- `p2ppd` `/api/state`/`/api/status` expose `identity_pk`/`root_pk`,
  `device_pk`, `device_cert` and `delegated_device`. Companion mirror accepts
  v4 parent-device posts/re-shares whose certificate chains to the paired
  parent root and rejects tampered v4 signatures/certificates.
- Tests: `test_device_identity` (certs, alg/tamper/expiry, root chain rotation/
  rollback/fork, witnesses, encrypted backup, envelopes) and multi-peer
  `device` scenario / `test_multi_device_identity` (primary v3 compatibility,
  delegated device root continuity, v4 post/media fetch, signed reaction and
  message envelopes both ways, restart persistence, tampered-cert startup
  rejection, independent OpenSSL verification of v4 canonical bytes). The
  `mirror` scenario also verifies v4 phone-signed content via the companion
  mirror.
- Deferred to M2+: live root-rotation chain distribution/wiring in content
  and contacts, device linking UI, device directory/routing/fan-out, state
  sync, device-signed companion control/per-device mailbox sealing, mobile
  keystores.

### M2 — Linking + key lifecycle ✅ COMPLETE

Implemented in `core/src/identity.c`, `core/src/daemon.c`,
`server/src/devices.cpp`, `server/src/api.cpp`, `server/src/companion.cpp`,
`server/src/mailbox.cpp`, `server/src/media.cpp`, `server/web/index.html`,
`desktop-qml/src/core_thread.cpp`, `desktop-qml/src/app_controller.cpp`,
`qml/pages/ProfilePage.qml` and `scripts/peeria-device-pair.py`:

- **One-time-code device linking:** primary `POST /api/devices/pair/start`
  creates a 10-minute code + `peeria-pair:` URI; a new device submits
  `device_pk`/name/kind via `POST /api/devices/pair/request`; primary approves
  (`POST /api/devices/pair/approve`) or rejects; approved request status yields
  the root-signed device certificate + chain, saved by
  `scripts/peeria-device-pair.py` as `device.seed`, `device_cert.json` and
  `root_chain.json`. The script supports polling or `--approve` with an API
  token and `show` for local metadata.
- **Device directory / management:** primary persists a root-signed
  `peeria-device-directory-v1` descriptor (`devices.json`) with revision,
  root chain, device certificate tokens and sorted `revoked_serials`; API
  `GET /api/devices`, `GET /api/devices/directory`,
  `POST /api/devices/renew` (up to 2 years, expiry warnings),
  `POST /api/devices/revoke` (primary cannot be revoked), and
  `POST /api/devices/rotate` (new device key, old serial revoked). Primary
  state/Web UI exposes device list, fingerprints/keys, expiry countdown/warning,
  pending pairing requests with approve/reject, revoke/renew actions, root
  rotation and recovery backup controls. Desktop Profile shows device key and
  certificate expiry warning.
- **Recovery backup:** `POST /api/identity/backup` exports the passphrase-
  encrypted `peeria-identity-backup-v1` root seed backup plus identity/root/
  chain metadata (Web UI form exposes it).
- **Root rotation workflow:** `POST /api/identity/root/rotate` generates a new
  root key, creates/signs `peeria-root-rotation-v1` with old+new root
  signatures, persists `root.seed` + `root_chain.json`, reissues active device
  certificates under the new root (dropping revoked old-root entries while
  preserving `revoked_serials`), updates primary state/certificate and returns
  the rotation token/chain/updated devices. Primary restarts verify and load
  the persisted chain; v4 posts/envelopes include `root_chain`, peer handshakes
  carry `p2pp_chain`, and contacts verify rotated-root content as the same
  identity. `GET /api/identity/root` reports chain/witness state;
  `POST /api/identity/root/witness` accepts and verifies countersignatures
  from contacts against the latest rotation (`peeria-rotation-witness-v1`),
  rejecting tampered witnesses. Old genesis seed remains the primary device
  anchor key; root rotation replaces the root signing key.
- **Companion integration:** `POST /api/companion/directory` accepts raw
  root-signed parent directories (verified against paired parent identity and
  root chain), persists them, rejects rollback/conflicting revisions, exposes
  status via `/api/companion/status`/`/api/companion/directory`, and rejects
  mirror uploads signed by revoked device certificates. Per-device signed
  control uses `X-Peeria-Device-Cert` + `X-Peeria-Root-Chain` headers and
  `peeria-companion-control-v2` canonical input signed by a device cert with
  `control` capability (chain verified to parent); revoked devices are rejected
  via the loaded parent directory. Mailbox items keep the parent-seed `payload`
  and add per-device `device_payloads[device_pk]` sealed to each active
  certificate's X25519 `enc_pk`; delegated devices decrypt without the root
  seed. `scripts/peeria-companion.py --device-dir` signs v2 control requests and
  selects/decrypts per-device mailbox payloads.
- **Tests added/extended:** `device` scenario (`test_multi_device_identity`)
  now covers pairing API, paired device startup, renewal/expiry warning,
  revocation, signed directory contents, backup export, root rotation,
  persisted chain/restart, rotated-root handshake reconnection, witness
  acceptance/rejection, rotated-root v4 post verification and OpenSSL canonical
  check; `mirror` covers pairing-linked phone, directory upload/status,
  revocation propagation, stale-directory rollback rejection and rejection of
  revoked-device posts; `mailbox` covers directory-mediated per-device sealed
  payload decryption and device-signed control v2 acceptance/replay/revocation.
- **M3 routing/sync additions** (see M3 below): automatic directory/witness
  exchange, multi-endpoint device resolution, fan-out/dedupe, encrypted
  own-device sync, device-signed profile updates and companion auto updates.

### M3 — Multi-device routing + sync ✅ COMPLETE

Implemented in `core/src/daemon.c`, `core/src/bt_wire.c`,
`core/src/bt_metadata.c`, `core/src/bep46.c`, `server/src/sync.cpp`,
`server/src/devices.cpp`, `server/src/node.cpp`, `server/src/api.cpp`,
`server/src/config.cpp`, `server/web/index.html`, `desktop-qml/src/app_controller.cpp`
and `tests/multi_peer/run.py`:

- **Automatic directory + witness exchange:** on peer contact-online each side
  sends its signed `peeria-device-directory-v1` as a `directory` signed
  envelope; directory changes (pair/renew/revoke/rotate/root rotation) are
  broadcast to contacts and linked devices. Contacts verify and cache latest
  revisions in `contact_directories.json` (rejecting rollback/conflicting
  same-revision content), expose cached `devices[]`/root/directory revision per
  contact, and automatically generate `peeria-rotation-witness-v1` countersignatures
  for observed root rotations, delivered as `witness` envelopes and persisted in
  `root_witnesses.json`. Forked root chains (diverging tokens/history) are
  rejected while the previously verified directory is retained.
- **Multi-endpoint connections:** device reachability records are published via
  BEP-46 keyed by `device_pk` as well as `identity_pk`; peer extension handshakes
  report `p2pp_port`; daemons cache observed `(device_pk → ip/port)` endpoints
  from peer connections. Directory ingestion/contact-online resolves each active
  contact device via cached endpoint or BEP-46 lookup
  (`p2pp_daemon_connect_device`). `POST /api/peers/connect` accepts `endpoints`
  arrays or a `device_pk` lookup in addition to single `host`/`port`.
- **Fan-out, dedupe, offline queue:** `p2pp_send_message` fans a stable 16-byte
  message ID out to all connected devices of the recipient `identity_id`;
  receivers deduplicate direct/outbox copies and own-device sync copies; own
  identity announcements skip self-queue/self-lookup; pending/outbox delivery
  and companion mailbox/outbox paths remain available for offline peers.
  Pending-message buffers were enlarged for directory/sync envelopes.
- **Encrypted own-device state sync:** linked devices exchange libsodium
  `crypto_box_seal` payloads (sealed to each device certificate's X25519
  `enc_pk`, inside `sync` signed envelopes, with automatic chunk reassembly for
  large states) covering profile name, contacts, conversations/messages, read
  state (`POST /api/messages/read`), endorsements and profile updates (catalog
  feed post/reaction entries sync through the catalog protocol under the shared
  identity). Applying is idempotent with
  cross-device message deduplication; device-local paths/ports/settings are
  excluded. State changes trigger refreshes to connected linked devices.
- **Device-signed profile updates:** delegated and rotated devices publish
  profile changes as signed `profile` envelopes to contacts and linked devices;
  the primary applies delegated updates, republishes its profile record, and
  contacts expose the updated `profile_name` alongside cached device info.
  Desktop `AppController` signs delegated/rotated profile envelopes and applies
  signed updates from linked devices.
- **Companion auto updates + witness:** primary nodes can be configured with
  `--companion-url URL` (plus optional `--companion-api-token`) or config/env
  equivalents; every directory rebuild automatically POSTs the root-signed
  directory to `/api/companion/directory`. Companion nodes automatically create
  and persist a rotation witness for the latest parent rotation
  (`companion/parent_witness.json`), return it in the upload response and expose
  it in directory status; the parent verifies and stores the witness
  automatically.
- **Fork warnings in UI:** `/api/state`/`/api/status` expose `fork_warnings` and
  per-contact `fork_warning`/directory metadata; the embedded Web UI renders a
  persistent identity fork warning banner and contact warning badge. Warnings
  are persisted in `fork_warnings.json` while evidence of conflicting root keys
  is retained.
- **Tests:** new `sync` scenario / CTest `test_multi_device_sync` covers
  two-way encrypted device sync (messages, contacts, profile, read state) plus
  catalog feed post/reaction sync, delegated profile envelope propagation to
  primary/contact, directory exchange + automatic witness collection, fan-out to
  both devices with dedupe, automatic multi-endpoint reconnect after restart via
  cached endpoint + directory update, and fork detection/rejection with Web UI
  warning output. `mirror` additionally verifies automatic companion directory
  upload and companion rotation witness collection.

### M4 — Cross-person endorsements ✅ COMPLETE

Implemented in `core/include/p2pp/identity.h`, `core/src/identity.c`,
`server/src/endorsements.cpp`, `server/src/api.cpp`, `server/src/node.cpp`,
`server/src/sync.cpp`, `server/web/index.html`,
`desktop-qml/src/app_controller.{h,cpp}`, `desktop-qml/src/contact_model.{h,cpp}`,
`qml/pages/PeoplePage.qml` and `qml/pages/ProfilePage.qml`:

- **Formats / verification:** algorithm-tagged `peeria-endorsement-v1` and
  `peeria-endorsement-withdrawal-v1` tokens (`peeria-endorsement-sign-v1` /
  `peeria-endorsement-withdrawal-sign-v1` canonical inputs), content-addressed
  endorsement `id`, `endorser_identity` + root chain snapshot, `subject_identity`
  + current root/chain seq snapshot, claims (`identity_verified`, `name`,
  `role`, `custom.*`), `issued_at`, optional `expires_at`, `visibility`
  (`public`/`contacts`), note, and either root-key or `endorse`-capable device
  certificate signatures with chain proof. Self-endorsement, future/expired
  records, malformed claims, missing capability and tampered signatures are
  rejected.
- **Store / distribution:** server persists verified records in
  `endorsements.json`; APIs `GET /api/endorsements[?subject=…]`,
  `GET /api/endorsements/token/<id>`, `POST /api/endorsements` (claims, note,
  visibility, expiry) and `POST /api/endorsements/withdraw` (endorser-only).
  Signed `endorsement` / `withdrawal` envelopes (capability `endorse`) are sent
  to contacts, the subject and linked devices, deduplicated and forwarded across
  contacts; raw bearer tokens are accepted for compatibility; own-device state
  sync includes endorsement records. Companion nodes verify/store endorsements
  and relay non-parent endorsements/withdrawals as sealed offline mailbox items
  for the parent.
- **Graph-relative trust + UI:** trust counts only active endorsements from
  direct non-forked contacts (or your own); untrusted/Sybil endorsements are
  shown with `from_contact=false`/`trusted=false` but do not inflate the count.
  `/api/state`, `/api/contacts` and `/api/endorsements` expose
  `endorsement_count`, `endorsed_by_me`, `unendorsed`, `endorsement_summary`
  and fork warnings. Web UI adds the People “Endorsements (web of trust)” form
  and list/withdraw actions, contact badges/“Unendorsed” warning and overview
  own summary; desktop People adds an Endorse/Withdraw dialog and badges, and
  Profile shows “Endorsed by N of your contacts” (or a warning).
- **Rotation synergy:** signed endorsements survive legitimate root rotation
  because they bind to `identity_id` with issuance-time chain validation;
  withdrawals/device endorsements carry the rotated chain; existing automatic
  contact rotation witnessing (`peeria-rotation-witness-v1`) provides
  co-signing from contacts/endorsers.
- **Tests:** new C unit `test_endorsement` (root/device signatures, claims,
  content-id determinism, tamper/expiry/future/self checks, missing `endorse`
  capability rejection, withdrawals) and multi-peer `endorse` scenario /
  `test_multi_peer_endorsements` (claims propagation, graph-relative trusted
  count, unendorsed→endorsed transition, root rotation survival + witness
  co-signing, untrusted forwarded endorsement does not count, non-endorser
  withdrawal rejection, post-rotation withdrawal, device-signed endorsement
  with chain proof, missing-capability device rejection, Web UI surface);
  `mailbox` additionally covers sealed endorsement relay via companion mailbox.

### Phase 9 — Mobile integration

- Android Keystore / iOS Keychain storage, QR scanning, device renewal prompts,
  rotation/recovery UI, background sync/notifications using the same core APIs.
