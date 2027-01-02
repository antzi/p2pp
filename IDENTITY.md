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
| Identity anchor | Where the root identity/key authority lives: **device-held** ("My devices") or **server-held** ("A dedicated server"). This is separate from node functionality roles such as primary/controller or worker; see Section 8. |
| Device-held identity | Root identity held on one of the user's devices; additional devices are delegated devices of the same identity. Multiple devices are supported without a dedicated server. |
| Server-held identity | Root identity held on a dedicated always-on Peeria Node server; desktop/mobile apps are delegated devices connected to it. "Server" is location-neutral (VPS, NAS, home lab, office, etc.) and "primary" describes node functionality, not the anchor choice. |

Root key custody depends on the **identity anchor** (Section 8):

- **Device-held:** the root/admin key lives on one of the user's devices in OS
  secure storage where available (Keychain / Android Keystore / Secret Service;
  permission-0600 file fallback on Linux), protected by encrypted recovery
  backup and, in the target design, recovery shares/replicas on other trusted
  devices so loss or seizure of one device does not strand the identity.
- **Server-held:** the root/admin key lives on the dedicated always-on Peeria
  Node server. Desktop/mobile devices hold only delegated device keys and
  certificates. Critical identity/controller data must be restorable from an
  encrypted backup in a separate threat domain and/or from the connected
  devices; losing the server must fall back to device-held operation with the
  same `identity_id` (Section 8).
- The long-term target is a **separate identity-holding primary device key** as
  well, so the root key is only used for certificates, rotations and witnesses.
  Existing installs map `identity.seed` to both the root key and the legacy
  primary device key (`device_pk == root_pk`, self-signed certificate) so
  contacts, BEP-46 records and v3 content keep working. Once v4 is deployed, the
  primary can rotate to a separate device key without changing `identity_id`.
- Secondary devices hold only `device.seed` + `device_cert.json` (and never
  `identity.seed`).
- Recovery backup: passphrase-encrypted root backup
  (`peeria-identity-backup-v1`, libsodium `crypto_pwhash` + `crypto_secretbox`),
  restorable on a new primary/device. Normal planned root rotation requires the
  old root key; if the root key itself may be compromised, recovery rotates to a
  new identity (and witnesses help detect conflicting chains).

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

#### 3.2.1 QR pairing format (implemented)

Pairing QR codes are deliberately separate from public contact/profile QR
codes (`peeria://contact/v1/<identity_id>`). A primary server creates a
short-lived pairing session and the Web UI renders:

```text
peeria-pair:<8-hex-code>?identity=<64-hex>&secret=<32-hex>&server=<urlencoded http(s) origin>
```

- `secret` is a 128-bit random one-time pairing secret generated with the
  session; it is embedded in `pairing_uri` and is required for tokenless
  request submission (`POST /api/devices/pair/request`) and status polling
  (`GET /api/devices/pair/requests/<request_id>?secret=...`). Missing or wrong
  secrets are rejected; admin-token callers and the existing
  `scripts/peeria-device-pair.py` flow remain compatible.
- The new device must still be explicitly approved on the primary (`POST
  /api/devices/pair/approve`), which issues the root-signed certificate and
  root chain. The approved status includes the primary's P2P `listen_port` so
  the new device can connect to the primary without receiving the long-lived
  API token.
- The Web UI supplies the current browser origin as `server`; it warns when
  the page is opened via `localhost`/`127.0.0.1` because a phone cannot reach
  it. The Android app scans the QR in-app, and third-party QR readers can open
  the link via Android's `peeria-pair:` intent filter. Android/desktop also
  accept the pairing link pasted manually. The QR is a temporary secret and
  must not be posted or reused; profile QR codes never authorize device
  linking.
- Pairing QR data is validated strictly (code/identity/secret lengths, known
  query keys, escaped values, http/https server URL without credentials) and the
  server may be reached only through the URL carried in the QR.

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
capabilities=<sorted comma-separated: post,message,react,endorse,profile,sync,live>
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
- Contact/profile sharing reuses the subject's signed catalog `profile` entry
  as the contact card: a sharer publishes a signed `contact_share` feed entry
  referencing the subject identity/profile entry, and recipients resolve and
  verify the subject's signed feed from the sharer. Re-sharing publishes a new
  share entry referencing the same original subject/profile entry and is not
  an endorsement; see [CONTACT_SHARING.md](CONTACT_SHARING.md).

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
- Recovery direction (Section 8): combine the encrypted root backup with
  pre-authorized recovery shares/threshold among trusted devices (device-held
  anchor) or encrypted backups in a separate threat domain plus connected
  devices (server-held anchor), so loss/seizure of a single device or the only
  server does not strand the identity. If the root key may be compromised,
  recovery still favors rotating to a new root/identity with witness-detected
  chains over silently trusting a single recovered key.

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

## 8. Identity anchoring, loss recovery and at-rest protection (design direction)

This section records the next product/engineering direction. It is **not yet
implemented** unless explicitly noted; the existing primitives are device certs,
revocation/renewal, root rotation/witnesses, encrypted recovery backup,
own-device encrypted state sync, companion relay/mailbox and the multi-device
test scenarios.

### 8.1 Identity anchor modes (orthogonal to Normal/Expert UI mode)

The first-run question is about identity, not UI density or server location:

> **What should your identity be linked to?**
>
> - **My devices — Device-held identity** (`identity_anchor=devices`)
>   The root identity lives on one of your devices; other devices are linked as
>   delegated devices of the same identity. No dedicated server is required.
> - **A dedicated server — Server-held identity** (`identity_anchor=server`)
>   The root identity lives on an always-on Peeria Node server; your desktop and
>   mobile apps link to it as delegated devices. "Server" may be a VPS, NAS,
>   home-lab machine or office host. **"Primary" describes node functionality
>   (controller/coordinator role), not the identity-anchor option.**

The choice UI should show concise pros/cons and long-term implications (cost,
offline availability, multi-device sync, recovery, trust/encryption, worker
controller) so the user chooses a strategy for the future, not only for the
current device. Normal/Expert remain persisted UI-complexity preferences and
must not be conflated with the identity anchor.

Rules:

- There is **one `identity_id` per person**; deploying a server from an app that
  already has an identity must not silently create a second unrelated identity
  in the app. Headless server installation (`install-peeria-node.sh`, cloud-init
  or SSH automation) is independent of the app and creates/operates server node
  roles; app onboarding either joins an existing primary as a delegated device
  or performs an explicit identity migration. A standalone device can later move
  its identity to a server (encrypted backup/state transfer + re-enrollment as
  device); the reverse move is also explicit. Neither is an automatic new
  identity.
- In server-held mode, the server may hold the root identity and run the
  primary/controller role; in device-held mode one device holds the root
  identity and is the implicit local primary, while any server is optional
  (companion/relay/backup/worker infrastructure) and does not receive root
  authority unless the user explicitly migrates the anchor.

### 8.2 Recovery requirements

**Device-held identity — single-device loss or seizure:**

- Losing, seizing or wiping any one device must not stop the remaining devices
  from operating under the same identity. Remaining devices continue signing
  content/events/messages with their device certificates, syncing state and
  communicating with contacts (subject to their own connectivity/relay).
- The lost device is treated as untrusted: revoke its device certificate in the
  root-signed device directory; rotate the device key and, if root compromise is
  possible, rotate the root and publish the new chain/witnesses.
- Full identity and state for a replacement device must be easily restorable
  from the other device(s): contacts, profile, conversations/read state, own
  content/catalog state, pins, endorsements, device directory and root chain.
  Root authority must remain recoverable from other trusted devices (encrypted
  recovery shares/threshold or encrypted backup) without depending on the lost
  device. Device-to-device transfer should work over P2P/LAN/companion relay,
  not only through a central service.
- This must remain workable at border/device-seizure scenarios: minimize
  plaintext long-term secrets on mobile devices, support remote revocation,
  avoid requiring credentials/data from the seized device for recovery, and
  make the loss of the root-holding device recoverable from the remaining
  devices' encrypted recovery state.

**Server-held identity — server loss, destruction, seizure or provider outage:**

- If the only dedicated server is lost, the user's network must **fall back to
  device-held mode** with the same `identity_id`: connected desktop/mobile
  devices continue operating using their delegated certificates and promote an
  authorized device to hold/restore root authority once recovery material is
  unlocked. The fallback must be coordinated through the device directory,
  root chain/witnesses and rotation sequence so it does not create a split-brain
  fork; a replacement server can later rejoin/resync or remain a secondary
  server.
- Identity-critical operational data must be restorable easily from **a backup
  server in another threat domain** (different provider/network/admin domain)
  and/or from the connected devices. At minimum: root key/encrypted identity
  backup, root chain/rotation witnesses, device directory/certificates/
  revocations, contacts/profile, own feed/posts/collections manifests, mailbox/
  outbox, catalog/controller state and node configuration needed to resume
  network operation. Large content blobs may be re-fetched/re-seeded from peers
  and workers after metadata recovery.
- Backup copies must be authenticated and encrypted so a backup server or
  intermediary cannot read secrets or impersonate the identity; recovery
  material is unlockable with user-held passphrases/device approvals. Backups in
  a separate threat domain are a design requirement so losing one VPS/provider
  does not lose both the primary and its only backup.

### 8.3 Immediate key rotation on device or server loss (anti store-and-decrypt)

Any lost, stolen, seized, wiped or suspected-compromised device or server is
treated as adversary-controlled. Loss initiates an **immediate emergency key
rotation**, not waiting for the normal renewal/rotation schedule:

- Revoke the lost device or server certificate in the root-signed device
  directory and publish a new revision; reject the old certificate/directory
  revision and notify contacts, companions and backup targets.
- Rotate the affected device keys **and the root generation immediately**
  (early `peeria-root-rotation-v1`, dual-signed by old and new root), reissue
  certificates for all remaining devices under the new root, distribute the new
  directory/chain through P2P/companion channels, and require witnesses for the
  emergency rotation. If the root key was on the lost device/server, unlock the
  pre-authorized recovery shares/encrypted backup held by remaining trusted
  devices or a separate-threat-domain backup and perform the rotation there;
  if continuity/recovery material is unavailable or compromise is suspected,
  warn contacts and treat the old root as untrusted rather than accepting a
  forged successor.
- Rotate operational credentials and encryption material affected by the loss:
  server/controller API tokens, companion grants and device SSH keys,
  transport/session keys, and the future server at-rest/E2E epoch keys. Old
  tokens, grants, sessions and keys are invalidated; remaining devices and the
  replacement server/device receive fresh material. Critical state and backups
  are re-wrapped or re-encrypted under the new keys and the backup server in the
  separate threat domain is updated.
- **Device-held:** the remaining devices coordinate the emergency rotation and
  continue operating; a replacement device receives a fresh device certificate
  and restored state from them/recovery backup. A lost device must never be able
  to sign new operations or decrypt future data.
- **Server-held:** connected devices detect the server loss, start the
  device-held fallback and coordinate emergency root/encryption-key rotation
  with the backup server/devices; the old server cannot sign new operations or
  decrypt future data, and a replacement server is restored only under the new
  keys.
- **Store-and-decrypt defense:** the key hierarchy for future server at-rest
  and E2E content encryption must use epoch/ratcheted keys with forward secrecy
  and support immediate rekeying, so ciphertext produced after a loss cannot be
  decrypted with keys recovered later from the seized device/server. Already
  captured old ciphertext cannot be retroactively protected if its old keys are
  also captured, so old keys must be retired/erased where possible, long-lived
  plaintext key retention minimized, recovery keys separated from data keys,
  and encrypted backups re-wrapped immediately after any loss.
- **Shared encrypted backups with trusted peers:** the owner may give an
  encrypted recovery bundle to trusted peers/contacts as backup custodians. A
  holder stores only ciphertext and cannot decrypt or impersonate without the
  owner's passphrase/keys. If a holder's device is lost, seized or compromised,
  the holder notifies the owner with a signed compromise notification; the
  owner records an alert and initiates the same emergency procedure as for a
  lost own device/server — immediately revoke/rotate the root and affected
  keys, reissue certificates, update the directory/contacts/companions and
  re-wrap/re-share fresh backups. The old root/backup is thereby useless for
  attacking the rotated identity; the holder registry and alerts identify who
  held which bundle. Holders should notify promptly; any delay is treated as a
  known exposure risk.

### 8.4 Encryption at rest (server-held mode)

- All server-held data must eventually be **encrypted at rest by Peeria
  itself**, including root/device keys, state databases, logs, catalogs,
  messages and cached content. Do not rely solely on the VPS provider's disk
  encryption or virtual-machine isolation: providers may not offer it and
  virtualization exploits can bypass it.
- Full content secrecy and end-to-end encryption are not the primary goals yet;
  full server at-rest encryption should be designed and implemented together
  with future E2E encryption/key management. Until then, identity/controller
  recovery material and backups must already be encrypted with user-held
  secrets and separated across threat domains; server compromise must not
  silently yield an unrecoverable or impersonable identity.

### 8.5 Implementation status / next work

**Implemented in the first recovery slice (current master):**

- Desktop identity-anchor preference (`identity_anchor`: `devices` default or
  `server`) stored separately from Normal/Expert UI mode and controller
  connection; Settings reports the active anchor, and the BYO `Servers` flow is
  relabeled as independent server-node infrastructure whose provisioning does
  not replace the app identity.
- `peeria-identity-recovery-v1` core token encrypting genesis identity seed +
  current root seed (Argon2id + XSodium secretbox); server
  `peeria-recovery-bundle-v1` signed manifest with root chain, device directory,
  directory hash and full recovery token (`POST /api/identity/recovery/export`
  and `/verify`).
- Offline replacement-primary restore via `scripts/peeria-recovery.py
  restore-bundle` (verifies manifest/signature and seeds, writes mode-0600
  `identity.seed`, `root.seed`, `root_chain.json`, `devices.json`,
  `device_cert.json`); restored node keeps the same `identity_id`/root and can
  serve after restart, including after root rotation.
- Encrypted backup sharing with trusted contacts via signed `backup_share`
  envelopes (`POST /api/identity/backup/share`, `/shares`, `/received`); holders
  store ciphertext only.
- Signed `backup_compromise` notifications from trusted backup holders,
  persisted owner alerts and activity warnings (`/notify-compromise`,
  `/api/identity/backup/alerts`, `/alerts/ack`).
- Emergency lost-device revocation + immediate root rotation in one operation
  (`POST /api/devices/emergency-rotate`, `scripts/peeria-recovery.py
  emergency-rotate`): revokes the lost device (serial optional when rotating a
  restored server after server/backup compromise), advances the root
  generation, reissues active device certs, publishes directory updates,
  acknowledges alerts and records the warning activity.
- **First-run identity-anchor onboarding slice:** fresh installs wait for an
  explicit choice (`onboarding.json`) before starting the local core, so no
  local identity seed is created before the decision. `OnboardingPage.qml`
  asks "What should your identity be linked to?" with **My devices —
  Device-held identity** and **A dedicated server — Server-held identity**,
  including concise pros/cons. Device-held starts the local core normally
  (`identity.seed`); server-held uses `scripts/peeria-device-pair.py pair`
  (admin API token passed only in the child environment) to create/submit/
  approve a pairing request, writes only `device.seed`, `device_cert.json` and
  `root_chain.json` (no local root seed), stores the server controller
  connection, and starts the core in delegated-device mode sharing the server's
  `identity_id`. The same onboarding card can also provision a new dedicated
  server on a user VM through the BYO SSH helper (password hardens first,
  transient password never persisted), then automatically links this app as a
  delegated device of the newly created server identity. Existing installs with
  an identity seed remain device-held without interruption. A freshly linked
  delegated device that connects to its primary restores profile, contacts,
  message history, conversation read state and catalog feed entries through
  encrypted own-device sync and catalog sync (covered by
  `test_onboarding_pairing`).
- **Remote-primary repository/link slice:** in server-held mode the desktop
  app's delegated core automatically queries the configured controller's
  `/api/state` (with the controller token), verifies the server reports the
  same `identity_pk` as a non-delegated primary, derives the P2P endpoint from
  the controller host and advertised `listen_port` (overridable via
  `controller.json` `p2p_host`/`p2p_port` or `PEERIA_PRIMARY_P2P_HOST` /
  `PEERIA_PRIMARY_P2P_PORT` for reverse proxies/custom networks), and connects
  the local delegated daemon to the primary, retrying periodically. This
  triggers encrypted own-device state sync and catalog exchange while keeping
  local offline app data. Settings shows dedicated-server sync status.

- **Own-device recovery shares and server-loss promotion slice:** the primary
  seals the genesis identity seed and current root seed to each active linked
  device's certificate X25519 key (`peeria-own-device-share-v1`, root-signed
  manifest covering root chain, device directory hash/signature, ciphertext
  hash and recipient device/encryption keys). Shares are delivered
  automatically over P2P as signed `own_share` envelopes when the device
  connects (and can be exported via `POST /api/identity/recovery/device-share`
  / `peeria-recovery.py export-device-share`). The delegated node (and the
  desktop app's delegated core) verifies identity, recipient and root-chain
  extension, then stores only ciphertext in mode-0600
  `own_recovery_share.json`. Failed UPnP discovery now has a 5-minute backoff
  so repeated BEP-46 address builds cannot starve the desktop/core event loop
  and delay peer handshakes. `peeria-recovery.py promote-device`
  verifies and opens the share with the local device key, enforces monotonic
  root-chain extension, backs up delegated `device.seed`/certificate, writes
  mode-0600 primary seeds/chain/directory and updates desktop anchor metadata
  to `devices`; the node then starts as root-holding primary with the same
  `identity_id`/root (server-loss fallback). Running `emergency-rotate` without
  a lost serial on the promoted primary immediately retires the old server
  root. Covered end-to-end by `test_recovery_workflow` (pairing, automatic P2P
  share delivery, offline promotion, primary continuity and emergency
  rotation).

- **Offsite encrypted backup vault replication slice:** recovery bundles
  exported or shared by a primary are cached locally as ciphertext
  (`latest_recovery_bundle.json`) and automatically replicated to configured
  backup-vault nodes in separate threat domains (`POST
  /api/identity/backup/replicas/targets`, `/api/identity/backup/replicas`,
  `/push`, `/targets/remove`; `peeria-recovery.py add-replica`,
  `list-replicas`, `push-replica`, `remove-replica`). Vault tokens live only in
  env/argv-free helper input and mode-0600 `backup_replica_targets.json`, never
  in list responses, activity or logs. Vault nodes expose `POST
  /api/backup/vault/store` (validates the root-signed manifest and stores only
  ciphertext) and `GET /api/backup/vault/backups`; failed replications are
  retried periodically by the primary's maintenance thread, and successful
  pushes record bundle/root sequence metadata. `peeria-recovery.py fetch-vault`
  retrieves the newest ciphertext (highest root sequence) for offline
  `restore-bundle` after primary loss, including rotated root generations.
  Covered in `test_recovery_workflow` including delayed-vault retry and
  token-redaction checks.
- **Automatic emergency rotation trigger slice:** persisted
  `auto_rotate_on_compromise` setting (off by default; `/api/settings`, Node
  state and Web UI checkbox). When enabled on a root-holding primary, a signed
  `backup_compromise` alert from a trusted holder queues and executes immediate
  serial-less emergency root rotation on the maintenance thread (alerts are
  acknowledged and activity records the automatic rotation). Covered in
- **Desktop app-side encrypted own-device sync slice:** desktop delegated
  cores now handle binary-safe signed `directory`/`sync` envelopes via
  `OwnDeviceSyncCodec` (`desktop-qml/src/own_device_sync.{h,cpp}`): verify
  root-signed own-device directories against the root chain/certificates,
  store mode-0600 `devices.json`, decrypt sealed sync chunks through
  `CoreThread::openDeviceSealed`, reassemble chunked state, and apply
  profile/contacts/read state/messages/endorsements to the desktop UI and core
  (persisting `messages.json`/`read_state.json` mode 0600 with deduplication).
  Desktop-originated contact/message/read/endorsement changes are chunked,
  sealed to each active own-device certificate encryption key, signed as
  `sync` envelopes and pushed back to the primary (with contact-removal
  tombstones applied by the server); state is re-pushed on reconnect and
  deduplicated against echoes. Covered by `test_own_device_sync` (codec/
  directory/chunk/seal/parse unit checks) and `test_desktop_sync` (headless
  primary + offscreen desktop integration in both directions, plus removal).

- **Explicit standalone ↔ server identity migration slice:** documented offline
  commands and helpers move an identity between anchor modes without creating
  a second identity. Device-held → server-held:
  `peeria-recovery.py export-local-bundle --data-dir …` builds/signs the
  recovery bundle offline from local primary seeds/certificate (even when
  `devices.json` is absent); `restore-bundle --force` replaces a server data
  dir with the same identity while backing up the old server identity files as
  `.pre-restore.bak` and switching desktop prefs; `peeria-device-pair.py
  migrate-to-server` verifies the server reports the same identity, pairs a
  fresh device key, transfers the old profile name, backs up/removes the local
  root seeds (`.pre-migration.bak`), writes delegated credentials/controller
  config mode 0600 and switches anchor prefs to `server`; starting the device
  delegates to the migrated server and encrypted own-device sync transfers
  contacts/messages. Server-held → device-held:
  `peeria-recovery.py migrate-to-device --bundle … --data-dir …` restores the
  server identity onto the delegated device, backs up delegated credentials
  (`.pre-restore.bak`), switches anchor prefs to `devices`; then serial-less
  `emergency-rotate` retires the old server root. Covered end-to-end by
  `test_identity_migration` (including old server backup, delegated
  re-enrollment, state transfer, reverse migration and root retirement).

- **In-app identity-anchor migration UI (0.4.1):** desktop/Android Settings →
  Identity anchor → Manage identity anchor exposes the device-held→server
  workflow: verify the target server reports the same `identity_pk`, auto-pair
  a fresh delegated device key, back up local primary/root files as
  `.pre-migration.bak`, switch `identity_anchor=server`, and prompt for restart.
  Desktop can export an encrypted migration bundle via the bundled
  `peeria-recovery.py export-local-bundle` process; Android directs the user to
  export from desktop and hides the desktop-only passphrase export field.
  Server-held mode shows reverse-migration guidance and dedicated-server sync
  status. Contact auto-naming fills an empty local contact name from the
  contact's verified signed profile entry on feed refresh and persists it,
  preserving explicit local names.

- **Optional server seed-at-rest slice (0.16.0):** `p2ppd` supports
  `seed_key_file` / `--seed-key-file` / `PEERIA_SEED_KEY_FILE` to encrypt
  `identity.seed`, `root.seed` and `device.seed` at rest as mode-0600
  `*.seed.enc` blobs (XSalsa20-Poly1305, domain-separated BLAKE2b key
  derivation from a key file kept outside the data directory, e.g. a systemd
  credential). Existing plaintext seeds migrate and are removed on first load;
  missing/wrong/corrupt keys fail closed instead of generating a new identity;
  recovery export, own-device shares and root rotation use the key
  transparently; the configured key file is blocked from local import/message
  attachment endpoints; `/api/state` reports `seed_at_rest`. Covered by
  `test_seed_at_rest` and `test_seed_at_rest_api`, and the recovery workflow
  runs with an encrypted owner seed. **Follow-up slice (0.18.0):** the same
  external key file also protects `messages.log` (including rotation),
  `ai_config.json`, `ai_sync_state.json`, `backup_replica_targets.json`,
  `worker_controller.json` and `workers.json` as mode-0600 `PEF1`
  XSalsa20-Poly1305 blobs with a distinct domain context; legacy plaintext
  files migrate in place on first read and encrypted files fail closed without
  the correct key; encrypted state snapshot export/import decrypts and
  re-protects worker/controller state for the target node. Still plaintext:
  `state.db`, `catalog.db`, `peeria.log`, `worker_audit.jsonl`, peer
  policy/channel/retention/contact-directory metadata, mailbox metadata, cached
  content and media collections.
- **Encrypted operational-state snapshot replication slice:** primary nodes can
  export a root-signed, passphrase-encrypted `peeria-state-snapshot-v1`
  (`POST /api/identity/state/export`, `peeria-recovery.py export-state`)
  containing device directory/root chain plus encrypted operational state:
  profile, contacts, read state, all stored messages, endorsements, catalog
  segments/collections/pins/pending entries, `companion/mailbox.json`,
  `workers.json`, `worker_controller.json` and contact directories. Snapshots
  use Argon2id + XSalsa20-Poly1305 ciphertext (`peeria-state-snapshot-v1.*`)
  with a root-signed manifest/hash checks, are cached mode-0600 as
  `latest_state_snapshot.json`, and automatically replicate with the same
  separate-threat-domain vault targets and scheduled retry to `POST
  /api/backup/vault/store-state` / `GET /api/backup/vault/states`. Vaults
  validate manifest/directory/root-chain signatures and store ciphertext only
  (no plaintext profile/contacts/messages). `peeria-recovery.py
  fetch-vault-state` retrieves the newest snapshot by root sequence, and
  `import-state` (`POST /api/identity/state/import`) verifies the snapshot
  against the restored primary identity/root chain, decrypts with the user
  passphrase and restores profile/contacts/read state/messages/endorsements/
  catalog feed metadata/pins and controller/mailbox/worker files. Covered in
  `test_recovery_workflow` including wrong-passphrase rejection and full
  replacement-primary restore.

**Still next:** full remote-primary API client mode for repository mutations
when no local core is running, per-device catalog/pin sync beyond feed/state,
coordinated multi-device promotion/quorum and server-loss detection (fallback
promotion and device-loss rotation remain explicit except opt-in backup-
compromise auto-rotation), full conflict resolution for removals across all
linked devices (desktop/primary tombstone path is implemented), and full
self-managed server at-rest/E2E encryption of databases/logs/messages/catalogs/
cached content (identity/root/device seeds and sensitive Node operational files
now have an optional key-file at-rest slice).

## 9. Milestones (Phase 7.6)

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
  creates a 10-minute code + `peeria-pair:` URI with a 128-bit pairing
  secret; a new device submits `device_pk`/name/kind via
  `POST /api/devices/pair/request` (with the secret for tokenless QR pairing);
  the Node Web UI renders the pairing QR including the server URL, and primary
  approves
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
- **Notification policy:** adding a contact or publishing an endorsement does
  not send an automatic push/activity notification to the subject or added
  person. Contacts, profile discovery and endorsements propagate through
  catalog sync and pull-based synthesis; outreach remains a manual message so
  popular identities and contact requests cannot be turned into notification
  spam.
- **Peer-relation semantics (0.4.2):** a contact is a local, one-sided trust
  entry; adding someone never silently adds the reverse relation or sends a
  notification. Instead, incoming non-contact messages are persisted and
  surfaced as message requests with unread state and an Add contact action,
  feed posts expose the author profile and Add person action, and removing a
  contact retains message history. Endorsements are evaluated per unique
  trusted endorser identity (not per token): Profile/People/Web UI list who
  endorsed, re-signing replaces the previous active self endorsement, and
  withdrawing clears legacy duplicate self claims for that subject. Adding a
  contact immediately refreshes the own endorsement summary.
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

- Android Keystore / iOS Keychain storage, device renewal prompts,
  rotation/recovery UI, background sync/notifications using the same core APIs.
  Android QR scanning and QR-based pairing are implemented in 0.4.0 for the
  primary-Web-UI pairing flow; 0.4.1 fixes first-run permission/preview races,
  preview rotation and all-angle QR decoding. iOS remains planned.
