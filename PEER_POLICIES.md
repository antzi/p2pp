# Peer Relations, Message Policies and Comment Policies

Status: implemented across common/peer_policy, desktop/Android, Peeria Node,
Web UI and encrypted own-device sync for the 0.5.0 feature batch. This
document records the peer-relation model and the user-controlled
reception/comment policies that sit on top of it.

## 1. Relation vocabulary

For a user **X**, peers belong to three overlapping sets:

| Set | Meaning |
| --- | --- |
| **Followers** | Peers who added X as a contact (`P → X`) |
| **Following** | Peers whom X added as a contact (`X → P`) |
| **Friends** | Mutual contacts: `Followers ∩ Following` |

Properties:

- Friends is always a subset of both Followers and Following.
- Selecting Followers and Following together means their **union**.
- Selecting Friends is exclusive in an audience selector: it clears/disables
  Followers and Following, and selecting either one clears Friends. Policy
  validation rejects invalid combinations such as `friends + followers`.
- Adding a contact is a one-way follow. It does not automatically add the
  reverse relation or create a mutual contact.
- Removal unfollows the peer. Message requests for non-allowed senders remain
  possible unless the sender is explicitly blocked.

## 2. Signed follow state and directional feeds

Follow/unfollow state is represented with signed records so peers can verify
follow/friend checks without publishing a private contact graph:

- `peeria-follow-v1`: signed by the follower identity/device certificate;
  contains follower identity, followee identity, monotonic sequence and issued
  timestamp.
- `peeria-unfollow-v1`: signed by the follower with a higher sequence; revokes
  the follow record.
- When A adds B, A sends the signed follow record to B. B stores A as a
  follower but does **not** add A to B's own contact list. B can therefore push
  B's feed to A and evaluate policies that include Followers.
- When both sides follow each other, both possess the two signed records needed
  to prove Friends.
- Follow/unfollow records are versioned. Clients keep the latest known state
  per `(follower, followee)` and reject lower-sequence stale proofs. Revocation
  updates are propagated to interested peers; the followee (and future
  moderators) can stop honoring withdrawn permissions immediately on their own
  node.

Feed sync is directional and driven by the follow relation (implemented in
`CatalogClient`, `CoreThread`, Node `catalog.cpp` and catalog `follow_records`):
incoming `Hello`/`HeadUpdate` announcements are accepted only from peers the
local identity follows (or its own identity), while a followed peer may relay
public signed feeds it holds for contextual visibility/post-swarm resolution;
followers pull missing segments from the followee and followees announce their
own head to followers; a non-followed peer cannot push its feed merely by
following us.

- A follows B → A receives B's feed and profile, and can endorse B.
- B does not follow A → B does not subscribe to A's feed.
- Both follow each other → normal bidirectional contact feed.
- Non-contact posts are still visible in context when shared/reposted by a
  followed contact, and can be opened in the dedicated post detail view.

## 3. Audience policy model

Messages and comments share one audience-policy structure:

- **Anyone** — preset that clears narrower sets.
- **Nobody** — empty automatic set.
- **Group selection**:
  - Followers
  - Following
  - Friends (exclusive with Followers/Following)

Evaluation:

```text
allowed = anyone
       OR (followers selected AND peer is Follower)
       OR (following selected AND peer is Following)
       OR (friends selected AND peer is Friend)
       OR peer is in explicit allowlist   # where the feature supports one
```

Defaults:

- **Messages:** Following (people I follow).
- **Comments:** Anyone.

## 4. Messages policy

Policy owner X selects who can start a **direct** conversation:

- Anyone
- Nobody
- Followers
- Following
- Followers + Following (union)
- Friends (intersection; exclusive)

A separate per-peer **Allow conversation** list is independent of contacts,
followers and friends:

```text
directAllowed = policyMatch(sender) || allowConversation.contains(sender)
```

Message requests:

- Requests are **always enabled** for valid senders who are not directly
  allowed, including when policy is Nobody, unless the sender is explicitly
  blocked.
- A request is stored separately as a pending message request and is
  accessible for review. It should be unobtrusive (no normal conversation
  notification), but still visible/accessible.
- Accept / Allow conversation adds the sender to `Allow conversation`. This
  does not automatically add them as a contact/friend.
- Decline/dismiss hides the request without blocking future messages.
- Block suppresses future requests/messages; explicit Block is the only
  condition that prevents requests.
- Accepting a request grants direct conversation permission until revoked.
- Future: request review and moderation can be delegated to other peers; the
  request state model should reserve signed delegation hooks.

## 5. Comments policy

- Account default: **Anyone**.
- Per-post override: audience selection at publish time. The effective policy is
  signed into the post entry so every peer can verify it. Legacy posts without
  a policy field default to Anyone.
- No separate per-peer comment allowlist.
- The OP author is always allowed to comment on their own post.
- Disallowed peers can always **repost with their own comment**; the repost is
  a separate signed post governed by the reposter's feed, not the original
  post's comment policy.

### Verification without pending approval

Comments are published and displayed immediately when verifiable against the
post policy. There is no "pending until OP approves" step.

For restricted policies (`Followers`, `Following`, `Friends`):

- A comment includes the required signed relation proof(s) in its signed
  activity payload:
  - Followers policy → commenter's `A→B` follow record
  - Following policy → post author's `B→A` follow record
  - Friends policy → both records
  - Anyone / Nobody → no relation proof (Nobody rejects all non-author
    comments)
- Receivers verify:
  - post signature and embedded policy,
  - comment signature and device/root chain,
  - proof signatures and sequences against known revocations/bans.
- The post author's node also rejects/ignores unauthorized comments for its own
  authoritative view and relaying.
- Unauthorized/invalid comments are not displayed.

### Revocation, moderation and future delegation

- Follow/unfollow records are signed and versioned; revocation updates are
  propagated so clients can reject stale proofs and hide already accepted
  comments when a revocation is learned.
- Future moderation will allow the OP author to delegate moderation authority
  to other peers. Moderation actions (hide comment, per-post/per-author ban)
  are signed records carrying the moderator signature plus delegation proof
  verified against the post author. Reserved shared hooks are implemented in
  `common/peer_policy` (`ModerationHooks`: hidden activity ids, banned authors,
  delegated moderators; `moderationAllowsComment`, `isDelegatedModerator`)
  ready for signed records to populate after proof verification.
- Individual bans/blocklists are user-level signed lists that can suppress
  messages, requests and comments. Blocking suppresses message requests;
  comment bans/revocations can remove/hide comments when learned.
- Comment acceptance is policy-based and immediate; moderation is a later
  revocation/ban overlay rather than a pre-approval queue.

## 6. Integration scope

- **Desktop/Android (`AppController`, QML)**
  - relation badges/follow records, audience policy selector,
  - Settings: message audience, Allow conversation list, blocklist, default
    comment audience,
  - composer per-post comment policy selector,
  - Messages: request queue with Accept/Decline/Block/Add contact,
  - Feed/post detail/comment composer: restriction indicator, proof-backed
    comment publishing, repost fallback.
- **Core/catalog (`common/*`)**
  - signed follow/unfollow record format and helpers,
  - audience-policy serialization/evaluation,
  - comment activity proof fields and verification hooks,
  - directional feed/subscription sync using follow records.
- **Server/Node (`server/*`, Web UI)**
  - identical policy evaluation, follow records, request queue and allowlist,
  - comment proof verification and moderation hooks,
  - settings/API/Web UI parity and own-device sync of private policy and
    allowlist state.
- **Tests**
  - audience algebra (union, intersection, friends exclusivity, allowlist),
  - follow/unfollow verification and stale-proof rejection,
  - directional feed isolation (one-way follow does not leak follower feed to
    followee),
  - message direct/request/accept/decline/block flows, including Nobody +
    requests,
  - comment policy matrix and repost fallback,
  - server/Web UI parity and cross-device sync.

## 7. Migration notes

- Existing local contacts become **Following** entries.
- On connect/upgrade, peers exchange signed follow records for existing
  contacts so follower/friend state populates over time.
- Existing non-contact message threads become pending requests until accepted;
  default message policy is Following.
- Legacy posts without comment policy default to Anyone.
- Old peers without policy/proof support remain permissive fallbacks; new
  clients enforce all verifiable policy data they receive and converge as peers
  upgrade.
