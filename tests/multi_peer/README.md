# Peeria multi-peer testbed

This directory contains a stdlib-only harness that runs multiple isolated
Peeria Node (`p2ppd`) peers on one machine and drives them through the JSON
HTTP API.  It is the foundation for testing multi-peer scenarios and the
future companion-node/SSH-gateway work (Phase 7.5 in `PLAN.md`).

## Quick start

```sh
# Build the headless node
cmake -S . -B build -DP2PP_NO_DESKTOP=ON -DP2PP_QML_UI=OFF
cmake --build build --target p2ppd -j"$(nproc)"

# Run every scenario (also runs as `ctest -R test_multi_peer`)
./scripts/run-multi-peer-tests.sh

# Run a single scenario and keep node data/logs for debugging
./scripts/run-multi-peer-tests.sh --scenario social --keep

# Or invoke the Python runner directly
python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario smoke
```

Scenarios:

- `smoke` — two peers connect, exchange a post and a message, reject invalid
  contacts, restart with persisted identity/contacts.
- `social` — 5 nodes: parent, companion, contact-a, contact-b and an
  unconnected observer; image post fetch, seen/reaction/reshare stats,
  reshare with embedded post + attached existing media, message with embedded
  media, protocol-event filtering.
- `offline` — node stops/restarts cleanly, message queued while a peer is
  offline is delivered after reconnect, posts persist across restart.
- `device` — Phase 7.6 M1+M2: delegated secondary device (`device.seed` +
  root-signed `device_cert.json`) under the primary root identity; primary v3
  post compatibility; v4 phone post/media verified under the same root author;
  independent OpenSSL verification of v4 canonical bytes; signed reaction and
  message envelopes both directions; restart persistence; tampered device
  certificate startup rejection. M2 lifecycle on the primary: pairing
  start/request/approve, paired second device startup, certificate renewal with
  expiry warning, revocation, root-signed directory contents, encrypted recovery
  backup export, root-key rotation with reissued primary certificate, contact
  witness acceptance/tamper rejection, persisted rotation chain across restart,
  chain-carrying peer handshake reconnect, rotated-root v4 post verification and
  OpenSSL canonical check. CMake registers this as `test_multi_device_identity`
  (no `sshd` required).
- `sync` — Phase 7.6 M3: linked device encrypted own-device state sync
  (profile, contacts, messages, read state, own post descriptor, reactions/
  stats), delegated device-signed profile update propagated to primary and
  contact, automatic directory + root-rotation witness exchange, message
  fan-out to both linked devices with dedupe, automatic multi-endpoint contact
  reconnect after a phone restart via cached handshake endpoint + directory
  renewal, and conflicting root-chain fork detection/rejection with persisted
  warning and Web UI fork-banner check. CMake registers this as
  `test_multi_device_sync` (no `sshd` required).
- `endorse` — Phase 7.6 M4: signed endorsement with multiple claims and
  graph-relative trusted-contact summary, unendorsed→endorsed warning state,
  root rotation survival + contact witness co-signing, forwarded untrusted/Sybil
  endorsement excluded from trusted counts, non-endorser withdrawal rejection,
  post-rotation withdrawal, delegated device-signed endorsement with embedded
  certificate/chain proof, device without `endorse` capability rejection, and
  Web UI endorsement/warning surface. CMake registers this as
  `test_multi_peer_endorsements` (no `sshd` required).
- `companion` — Phase 7.5 M1: managed OpenSSH gateway, signed parent pairing,
  restricted `authorized_keys` (`permitlisten`), parent reverse tunnel, contact
  connecting through the tunnel to fetch post/media and send a reaction,
  no-open-relay negative tests (rogue key, extra port, shell denied), and
  unpair terminating the active tunnel. Requires `sshd`/`openssh-server`,
  `ssh-keygen`, `ssh` and `openssl`; pass `--sshd-bin PATH` if `sshd` is not in
  a standard location (CMake registers this as `test_companion_ssh` when
  `sshd`/`ssh` are found).
- `mirror` — Phase 7.5 M2: signed v3 post/re-share mirroring and media upload,
  parent re-share of another contact's post (embedded snapshot/media retained),
  non-parent posts not durably fetched/retained/reshared, companion mode
  restriction checks, tampered signature/mismatched media rejection, mirror
  index persistence across restart, selective unpin and unpin-all cleanup
  (CMake registers this as `test_parent_mirror` when OpenSSH is found). Also
  covers Phase 7.6 v4 parent-device content: a simulated delegated phone linked
  via the pairing API uploads a v4 post accepted/verified under the paired
  parent root, tampered v4 signatures/certificates are rejected, then the
  root-signed parent directory is uploaded/status-checked, revocation propagated,
  stale-directory rollback rejected, and posts signed by the revoked device
  certificate rejected. M3 adds automatic companion directory upload from the
  parent (`--companion-url`), automatic companion rotation witness creation/
  status after root rotation, and automatic parent witness collection.
- `mailbox` — Phase 7.5 M3: signed control API through an SSH local forward,
  heartbeat/presence, replay/stale-timestamp/wrong-identity rejection, E2E
  sealed mailbox envelopes decrypted by the parent seed (ctypes libsodium),
  encrypted message and parent post reaction/stats events, dedupe, quota
  eviction, partial acks, restart persistence, and unpair clearing presence/
  mailbox (CMake registers this as `test_companion_mailbox` when OpenSSH is
  found). M2 additions cover directory-mediated per-device sealed mailbox
  payloads (decrypted with the delegated phone seed), device-signed control v2
  through the SSH local forward, replay rejection, and rejection of a revoked
  device's control request after directory revocation. M4 adds sealed
  endorsement relay through the companion mailbox (token encrypted to parent +
  per-device payloads) and companion-side verification/storage.
- `hardening` — Phase 7.5 M4: multiple parent device SSH keys under one grant,
  sshd `MaxSessions`/idle config, signed control status with device
  fingerprints, revocation by fingerprint via the signed control API and the
  node admin API, active session termination after revocation, last-device and
  unknown-key rejection, and unpair clearing all device keys (CMake registers
  this as `test_companion_hardening` when OpenSSH is found). `all` includes
  `companion`, `mirror`, `mailbox` and `hardening` when `sshd` is found.

## Harness API (`harness.py`)

Each `PeerNode` gets its own temporary data directory, HTTP port, TCP listen
port and DHT UDP port.  Processes are launched concurrently by
`Cluster.start_all()` so a five-node cluster becomes ready in a few seconds.

```python
from harness import Cluster, wait_until

cluster = Cluster("build/server/p2ppd")
parent = cluster.add_node("Parent", role="parent")
companion = cluster.add_node("Companion", role="companion")
contact = cluster.add_node("Contact", role="contact")
cluster.start_all()

parent.connect_mutual(companion)
companion.connect_mutual(contact)
parent.wait_peers(1)
companion.wait_peers(2)

post = parent.create_post("hello")
contact.wait_post(post["post_id"])
```

Useful helpers on `PeerNode`:

- `start()`, `launch()`, `stop()`, `restart()`, `wait_healthy()`
- `state()`, `get()`, `post()`, `identity_pk()`
- `add_contact()`, `connect_mutual()`, `wait_peers()`
- `create_post()`, `react()`, `find_post()`, `wait_post()`
- `send_message()`, `wait_messages()`
- `wait_seeding()`
- `log_tail()` — printed automatically on scenario failure

`Cluster` cleans up child processes and temporary workspaces on exit; pass
`--keep` to preserve logs and data directories for inspection.

## Adding scenarios

Add a function `scenario_<name>(cluster: Cluster)` in `run.py`, register it in
`SCENARIOS`, and use `cluster.add_node(...)` / `cluster.start_all()` to build
the topology.  Tests should assert user-visible API state rather than internal
implementation details where possible.

## Companion-node integration

The harness roles map directly to the Phase 7.5 companion-node tests:

- **parent** — runs with `--no-lan-discovery` and `--advertise-addrs`, so the
  only path from contact to parent is through the companion tunnel
- **companion** — runs `--companion` with managed sshd, a restricted
  `permitlisten` reverse-tunnel port, parent-only signed post mirroring
  (`mirror` scenario) including re-shares and v4 linked-parent-device content,
  encrypted offline mailbox/control channel (`mailbox` scenario) and
  multi-device SSH limits/revocation (`hardening` scenario)
- **delegated device** — `device` scenario: a secondary `p2ppd` running with
  `device.seed` + `device_cert.json` under a parent root identity signs v4
  posts/envelopes while contacts see the same person; simulated phone tests
  keep desktop/mobile API paths verified headlessly
- **contact-a / contact-b** — direct peers; in `companion`, the contact uses
  `POST /api/peers/connect` to reach the parent via the tunnel endpoint
- **observer** — unconnected peer used for isolation and security checks

The parent-side helper is `scripts/peeria-companion.py` (`pair`, `tunnel
--control-port`, `heartbeat`, `mailbox`, `devices`, `revoke-device`). Parent
nodes can pass `--companion-url`/`--companion-api-token` for automatic directory
uploads and rotation-witness collection. Future
harness extensions will add a Docker/network-isolation profile for
containerized NAT/SSH tests without changing the `PeerNode` HTTP helpers.
