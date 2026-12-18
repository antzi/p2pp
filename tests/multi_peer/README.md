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
- `all` — all of the above.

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

## Planned companion-node integration

The harness roles map directly to the Phase 7.5 companion-node tests:

- **parent** — later runs behind blocked inbound ports, reachable through the
  companion's OpenSSH reverse tunnel
- **companion** — stores/re-seeds only parent-authored posts and re-shares
- **contact-a / contact-b** — direct and graph-hop peers
- **observer** — unconnected peer used for isolation and security checks

Future harness extensions will add a Docker/network-isolation profile for
real SSH tunnel/NAT tests without changing the `PeerNode` HTTP helpers.
