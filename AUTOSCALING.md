# Peeria Auto-Scaling & Provisioning Research

This document is the research deliverable for integrating external VPS, Kubernetes
and container services with Peeria's worker-pool auto-scaling. It records the
design constraints, a provider survey, a generic provider interface and a phased
integration recommendation. Prices/quotas/APIs are volatile and must be
re-verified when an integration is implemented.

## Requirements

1. **Provider-agnostic control.** The worker-pool supervisor should request
   capacity through a small interface, not hard-code one vendor.
2. **Independent worker trust.** Each worker generates its own identity key,
   enrolls its identity/device certificate/endpoints via the primary signed
   worker directory, and serves Merkle-verified content. No root/feed-signing key
   is ever placed on rented infrastructure.
3. **Failure-domain awareness.** Providers/regions/zones map to
   `host/provider/asn/region` tags used by placement anti-affinity for pinned or
   important collections.
4. **Resilience over centralization.** Rented workers provide bandwidth/baseline
   availability; independent peer caching remains the censorship-resilience
   layer. A single provider/machine is one failure domain.
5. **Safe lifecycle.** Provision -> bootstrap -> health check -> enroll ->
   assign/fetch -> heartbeat/load report -> drain -> destroy. Idempotent,
   authenticated, rate-limited and auditable; leaked instances must be
   discoverable/taggable.
6. **BYOC/self-hosted parity.** Local systemd/containers and user-owned servers
   must work through the same interface as cloud APIs.
7. **Metrics-driven scaling.** The primary exposes
   `GET /api/workers/autoscale-plan` (catalog collection count, current/online
   workers, `desired_workers`, `action`) and content diagnostics; provider
   autoscalers should consume these plus worker load/heartbeat metrics rather
   than only process count.

## Provider survey

### VPS / cloud compute APIs

| Provider | Integration style | Strengths | Considerations |
|---|---|---|---|
| Hetzner Cloud | REST API + cloud-init + volumes | simple API, IPv4/IPv6, regions, good price/performance | fewer regions; project token scope |
| DigitalOcean | REST API, droplets, cloud-init | simple regional API, firewalls, volumes | token scopes; pricing |
| Vultr | REST API, instances | many regions, IPv6, snapshots | API pagination/rate limits |
| Akamai/Linode | REST API | regions, volumes, IPv6 | account/API setup |
| OVHcloud / Scaleway | REST/OpenStack APIs | EU/global regions, BYOC options | more complex APIs; quotas |
| Fly.io Machines | Machines API | fast app/machine launch, regions | networking/ports model needs validation for P2P listeners |
| AWS EC2 / GCP Compute / Azure VM | full cloud APIs | global regions, mature IAM | heavy setup/cost; prefer generic cloud-init + tag-driven lifecycle |

Research criteria for each: token/least-privilege auth, create/destroy/list
tags, cloud-init/user-data, multiple regions/zones for failure domains, IPv4 +
IPv6 ingress/egress, port/firewall configuration, block storage/bandwidth,
billing/quota caps, API rate limits, spot/preemptible behavior, snapshot/image
support for prebuilt Peeria worker images, and provider-level takedown/seizure
jurisdiction.

### Kubernetes / orchestration / containers

- **Kubernetes API / operator:** a `PeeriaWorker` CRD would let a controller
  reconcile desired workers, pods/services, secrets, persistent data volumes,
  failure-domain labels and drains. `k3s`/managed K8s both work; require
  hostNetwork or configured P2P NodePorts for inbound TCP/UDP, or outbound-only
  workers using relays.
- **Nomad:** lightweight job scheduler with host volumes, regions and ACLs;
  good self-hosted alternative.
- **Docker Engine API / Compose / Podman / systemd:** simplest local/self-hosted
  backends; worker image contains `p2ppd`, supervisor creates per-worker
  volumes, port ranges and labels. Good first remote-agent backend for
  user-owned hosts.
- **Serverless platforms** (Cloud Run/ECS Fargate/etc.): poor fit for direct P2P
  listening (UDP/DHT, long-lived TCP, port ranges) unless workers are outbound
  only/relay-assisted; keep out of the first provider wave.

### Self-hosted / federated hosts

Users can register existing servers via SSH/systemd or a signed worker agent.
This maximizes control and resilience; the supervisor treats them like any
other worker with explicit failure domains and quotas.

## Recommended provider abstraction

```text
Provisioner interface (future controller/plugin)
  describe() -> provider metadata/limits
  list() -> managed instances {id, status, endpoints, failure_domain}
  provision(spec) -> instance
      spec: pool_id, count, regions/anti-affinity, worker_image,
            worker_binary_url, disk_mb, bandwidth_cap, tags, ttl
  bootstrap(instance, join_token) -> worker readiness
  destroy(instance_id)
  status(instance_id)
```

Lifecycle:

1. Primary computes desired worker count (local collection threshold / load
   metrics; e.g., `auto-scale-plan` plus bandwidth/session metrics).
2. Provisioner creates instance with cloud-init/systemd unit or K8s pod running
   `p2ppd` and the worker agent; worker generates its own identity key locally.
3. Worker registers endpoints/identity with the primary over authenticated
   control API; primary issues/records it in the signed worker directory.
4. Primary syncs catalog metadata and assigns placement-selected collections;
   worker fetches content and announces block ranges.
5. Workers heartbeat load/disk/bandwidth/session stats; primary re-evaluates
   scaling and rebalancing (drain on scale-down: remove from directory, redirect
   assignments/re-fetch, then destroy).
6. Tags, TTLs and audit logs ensure cleanup; tokens/certs are short-lived and
   revoked on drain.

Security rules: provider credentials stay in the primary controller; cloud-init
receives only a one-time/bounded per-worker API token; worker process runs
unprivileged with per-worker data dirs/cache quota; worker certificates are
restricted (serve-content/catalog) or independent identities authorized by the
signed directory; no root/identity seed on rented hosts. VPS provider cloud-init
also performs preparatory host hardening before the worker starts: it creates a
regular sudo user (`deploy` by default, locked password with NOPASSWD sudo),
installs resolved provider SSH public keys (`--ssh-keys`) and/or local
`--deploy-public-key-file` keys for that user, writes
`/etc/ssh/sshd_config.d/00-peeria-hardening.conf` (`PermitRootLogin no`,
`PasswordAuthentication no`, `KbdInteractiveAuthentication no`,
`AllowUsers deploy`), and validates/reloads sshd (`sshd -t`). It then installs
and enables a persistent hardened systemd unit per worker
(`/etc/systemd/system/peeria-worker-<safe-id>.service`: `DynamicUser=yes`,
`StateDirectory=peeria-worker-<safe-id>`, `NoNewPrivileges=true`,
`ProtectSystem=strict`, `ProtectHome=true`, `Restart=on-failure`) running
`/usr/bin/p2ppd` with the per-worker token supplied only through a mode-0600
`EnvironmentFile` (`PEERIA_API_TOKEN=...`, returned to the controller as
`worker_api_token`), never `--token` on argv. This runs before the node package
install/worker launch in the same cloud-init and is enabled by default for
generated Hetzner/DigitalOcean user-data; use `--deploy-user`,
`--no-hardening`, or a custom `--user-data-file` (with optional
`__WORKER_API_TOKEN__` substitution) as needed. For an existing manually
created VPS, `scripts/harden-peeria-vps.sh --user deploy --ssh-key-file <pubkey>`
applies the same drop-in and only then should deployment proceed.

## Phased integration recommendation

1. **Local/systemd/Docker worker backend** (already covered by
   `scripts/peeria-worker-pool.py`) + generic `Provisioner` interface and
   `GET /api/workers/autoscale-plan`; add worker heartbeat/load metrics.
2. **Docker/Podman remote-agent backend** (user-owned servers) and dry-run
   provisioning tests; strongest BYOC/privacy value.
3. **Kubernetes/CRD operator** for self-hosted and managed clusters; map
   regions/zones to failure domains; hostNetwork/NodePort or relay mode.
4. **First VPS API integration** (e.g. Hetzner Cloud or DigitalOcean) behind the
   same interface with multi-provider failure-domain placement and hard budget
   caps; add 1-2 more providers using the same abstraction.
5. **Hardening:** provider outage/seizure runbooks, quota/billing guards,
   credential rotation, audit logs, image signing/update channel, and
   redesign-only resilience validation across independent providers.

## Parent-app initiated deployment and child-node management

The primary Peeria Node now exposes a persistent child-node deployment
controller so desktop/mobile apps can deploy and manage workers through an
authenticated API instead of running provider scripts or holding cloud
credentials in the UI. The controller lives in `p2ppd`
(`server/src/worker_controller.{h,cpp}`) and persists desired state,
instances, jobs, assignments, audit events and the daily budget under the
primary data directory. Closing the app does not destroy child nodes; `remove`
or `drain` performs explicit teardown/drain via the originating provider
command (or the built-in `local` provider).

- **Provider configuration:** configure command providers on the primary with
  repeatable `--worker-provider ID=COMMAND` / `worker_provider` config lines /
  `PEERIA_WORKER_PROVIDER` (JSON stdin/stdout protocol shared with the
  reference `scripts/peeria-worker-pool.py`; e.g. `hetzner=python3
  scripts/provisioner-hetzner.py ...`). Provider secrets live only in
  `--worker-provisioner-env-file` and are passed in the provider command
  environment; they are never returned by APIs, written to argv or audit logs.
  The built-in `local` provider spawns child `p2ppd` processes on the
  controller host with unique per-worker data dirs and ports that avoid the
  primary’s configured ports; it generates a per-worker API token and passes it
  through the child environment only. Generated Hetzner/DigitalOcean cloud-init
  performs preparatory VPS hardening (key-only sudo deploy user, root/password
  SSH disabled, sshd validated), installs a persistent hardened per-worker
  systemd unit (`peeria-worker-<id>`, `DynamicUser=yes`,
  `StateDirectory=peeria-worker-<id>`, `NoNewPrivileges=true`,
  `ProtectSystem=strict`, `ProtectHome=true`, `Restart=on-failure`) with a
  mode-0600 `EnvironmentFile` carrying the generated `PEERIA_API_TOKEN`, and
  preflights requested TCP/UDP ports, data dir and unit against existing Peeria
  Node configs before installing or starting the worker; busy resources fail
  the cloud-init bootstrap clearly. The controller stores worker tokens only in
  its mode-0600 state file, sends `X-Peeria-Token` on worker API calls
  (`/api/health` exempt), never exposes tokens via APIs/audit/logs, and probes
  managed workers after restart and periodically (marking `unreachable` without
  auto-destroy, recovering to `ready` and refreshing assignments when healthy).
  The Docker provider preflights container names and host ports likewise and
  passes its generated token through container env (`-e PEERIA_API_TOKEN`, never
  argv).
- **Authenticated control API on the primary node** (uses the primary
  `--token` / API token; safe to expose through the existing companion tunnel
  for mobile/remote desktop clients):
  - `GET /api/workers/providers` — configured provider IDs/capabilities and
    credential-env-file readiness (names only, never values), primary connect
    endpoint and daily provision limit.
  - `GET /api/workers/instances` — managed instances with provider,
    placement/failure-domain metadata, state (`provisioning`, `connecting`,
    `ready`, `unreachable`, `draining`), endpoints, identity, assigned
    collections, auto-scale settings and assignment map (worker tokens are
    never exposed).
  - `POST /api/workers/deploy` — `{provider, count, name_prefix?, dry_run?}`;
    queues an asynchronous job provisioning workers, waiting for health,
    enrolling each in the signed worker directory, connecting it to the
    primary and syncing/assigning catalog collections.
  - `GET /api/workers/jobs/<id>` — persistent job status/progress/error.
  - `POST /api/workers/scale` — `{count?, auto_scale?, min_workers?,
    max_workers?, collections_per_worker?, replicas?, provider?}`; explicit
    target or primary autoscale-plan calculation, with persistent auto-scale
    reconciliation.
  - `POST /api/workers/instances/<id>/drain` — remove assignments and signed
    directory entry while keeping the instance for inspection/removal.
  - `POST /api/workers/instances/<id>/remove` — destroy through the provider
    command / local process manager and unregister the worker.
  - `GET /api/workers/audit?limit=N` — sanitized lifecycle/budget/assignment
    audit events.
- **Desktop/mobile UI:** the shared QML `Child nodes` page
  (`qml/pages/NodesPage.qml`, backed by `desktop-qml/src/
  worker_controller_client.cpp`) connects to a primary controller URL/token
  (saved mode 600 in `<data-dir>/controller.json` or supplied with
  `PEERIA_CONTROLLER_URL` / `PEERIA_CONTROLLER_TOKEN`), lists instances and
  providers, supports deploy/dry-run, scale/auto-scale, drain, confirmed
  remove and audit view. Future mobile builds reuse the same page/QML client
  against the remote primary node API over the authenticated companion tunnel.
- **Existing/BYOC VPS and host coexistence:** new provider-created VPS workers
  are hardened by cloud-init automatically. For an existing VPS, run
  `scripts/harden-peeria-vps.sh` (or `install-peeria-node.sh --harden-ssh`) as
  root/from the current session; hardening merges existing authorized keys and
  `AllowUsers` entries rather than replacing them. Verify key login, then
  enroll/start the worker; apps never collect or store root passwords.
- **BYO VM/server onboarding (primary product path):** because provider pricing
  and traffic policies vary, the default server deployment path is user-selected
  BYO VM: server installation scripts run locally on the VM, over SSH or via
  cloud-init/automation and are independent of any app eventually running there.
  The app wizard asks only VM IP/host, SSH username and access method (SSH key
  or optional one-time password bootstrap), while provider-created
  VPS/cloud-init provisioners remain expert automation backends. Via SSH it
  verifies host OS/arch, runs the read-only preflight against existing Peeria
  nodes/ports/resources, performs safe preparatory hardening or reuses an
  existing admin user/key, selects the functional node role/mode (primary/
  controller node native first; secondary primary or child worker
  container-first with native fallback), configures API tokens, health-checks
  and registers the node, and optionally updates/drains/cleans up. Keys/tokens
  live in OS keychain/secure storage; passwords are used only transiently for
  initial key bootstrap and are never persisted or logged. **Implemented in the
  desktop app:** the `Servers` wizard (`qml/pages/DeployPage.qml` +
  `desktop-qml/src/byo_vm_client.cpp`) invokes `scripts/peeria-byo-vm.py` over
  SSH (`probe`/`plan`/`deploy` JSON lines protocol): it validates host/user/
  access, probes OS/arch/sudo/existing Peeria resources, bootstraps a dedicated
  app key and runs hardening first for password access (transient
  `SSH_ASKPASS`/`sudo -S`, never argv/disk/logs), uploads scripts/local `.deb`
  (or package URL), installs a functional primary/controller node or hardened
  child worker with per-worker env-file token, checks health and returns
  sanitized details; the app saves a controller connection in
  `controller.json` and registers worker deployments through the authenticated
  controller `POST /api/workers/byo` adoption job. BYO-vm removal
  detaches/unregisters the worker without deleting the user-owned VM. Server
  installation creates a node with an identity; binding the app to that server
  as the user's **server-held identity** (and avoiding a second app identity)
  is part of the identity-anchor onboarding direction below, not a side effect
  of controller token storage.
- **Identity anchoring and infrastructure modes (design; see
  [IDENTITY.md](IDENTITY.md) §8):** the first-run identity question is **"What
  should your identity be linked to?"** with two choices independent of the
  Normal/Expert UI mode: **My devices — device-held identity** (root identity
  on one of the user's devices; multiple devices supported without a dedicated
  server; optional servers are companions/relays/backups/workers without root
  authority unless migrated) and **A dedicated server — server-held identity**
  (root identity, data and controller on an always-on Peeria Node; desktop/
  mobile apps pair as delegated devices). "Primary" describes node
  functionality only. Loss/seizure recovery is a design requirement: losing any
  device in device-held mode must let remaining devices continue and restore
  identity/full state to a replacement from them/recovery backup; losing the
  only server in server-held mode must fall back to device-held mode under the
  same `identity_id`, with identity-critical operational data restorable from a
  backup server in another threat domain and/or connected devices. Any loss
  triggers **immediate emergency key rotation** (device/root rotation, reissue
  remaining certs, directory/contact/companion updates, token/session/backup
  key rotation) to prevent store-and-decrypt attacks; future at-rest/E2E
  encryption uses epoch/ratcheted keys with forward secrecy and rekeying. All
  server-held data is ultimately encrypted at rest by Peeria itself (not relying
  on VPS provider disk encryption or VM isolation); full at-rest/E2E content
  encryption is deferred together with E2E privacy work, while
  identity/controller recovery material and backups must be encrypted and kept
  in separate threat domains now. The current desktop BYO flow remains a
  server-node deployment/controller client until identity-anchor onboarding and
  same-identity device pairing are implemented. **Implemented first slice:**
  persisted `identity_anchor` preference and clarified BYO server-node labels;
  signed `peeria-recovery-bundle-v1` export/verify/offline restore
  (`scripts/peeria-recovery.py`), trusted-contact encrypted backup sharing
  (signed `backup_share` envelopes, ciphertext only on holders), signed
  `backup_compromise` notifications/alerts, and owner-initiated
  `/api/devices/emergency-rotate` combining lost-device revocation with
  immediate root rotation and reissued device certs.
- **App interface modes:** shared desktop/mobile QML is branched into
  **Normal** (essential feed/messages/contacts/media/transfers, simple BYO-VM
  deploy wizard, basic settings) and **Expert** (all advanced/admin UI:
  catalog/content diagnostics, raw endpoints/ports/paths, provider commands and
  env-file credentials, controller URL/token, worker instances/jobs/assignments
  /audit, network/storage stats, logs/events, hardening/SSH and deployment
  overrides). The mode is a persisted per-device preference, orthogonal to the
  device-held/server-held identity anchor; Normal mode hides complexity and
  accidental destructive controls while the API retains full capabilities.
  **Implemented:** persisted per-device `expertMode` in
  `<data-dir>/app_preferences.json` (`Ctrl+Shift+E` or Settings → Interface
  mode), Normal/Expert navigation (Child nodes hidden in Normal; Servers BYO
  wizard remains), Expert deployment overrides and diagnostics/network/storage
  stats + recent log tail in Settings, and controller URL/token/worker
  jobs/audit only in Expert → Child nodes.
- **Server deployment policy:** first primary on a target host is native
  systemd (minimal, no Docker daemon); secondary primaries and container-capable
  worker hosts are container-first with unique names/volumes/ports; fresh
  cloud-init VPS child workers keep the native `.deb`+systemd lightweight fast
  path with per-worker names/preflight. `install-peeria-node.sh` detects
  existing nodes, prompts/`--update`s in place or auto-selects non-conflicting
  container resources, and `scripts/peeria-node-preflight.sh` provides the
  shared read-only inventory/port/name checks.

## Current status

- Implemented: local worker auto-deployment/auto-scaling, signed independent
  worker identities, placement API, autoscale plan API, content diagnostics, and
  a provider-agnostic command provisioner protocol in
  `scripts/peeria-worker-pool.py` (`--provisioner command` JSON stdin/stdout for
  provision/destroy; reference `tests/multi_peer/mock_local_provisioner.py`,
  validated by `validation_provider_command.py`).
- Implemented Docker/Podman-compatible provider command
  (`scripts/provisioner-docker.py`, validated with
  `tests/multi_peer/validation_provider_docker.py`): one detached container per
  worker from a configurable Peeria worker image, host data dir mounted at
  `/data`, mapped HTTP/TCP/UDP ports, `peeria.worker` labels, optional
  memory/CPU limits, cleanup via `docker rm -f`; configurable publish/advertise
  hosts for remote hosts. Build a worker image from the repo Dockerfile first
  (or set `PEERIA_WORKER_IMAGE`). Defaults to Docker `--network host` so workers
  can bind unique P2P/HTTP ports directly and reach the local primary; use
  `--network bridge` with explicit publish/advertise host options when network
  isolation is required (workers then need a reachable controller address).
- Implemented Kubernetes Pod-per-worker provisioner command
  (`scripts/provisioner-k8s.py`): creates a `Pod` via `kubectl apply` with
  hostNetwork, unique HTTP/TCP/UDP ports, hostPath data directory, labels,
  optional nodeName/serviceAccount/resources and cleanup via
  `kubectl delete pod`; validated through the kubectl protocol with
  `tests/multi_peer/mock_kubectl.py` + `validation_provider_k8s.py`. For
  production clusters use a PVC/CSI volume, RBAC-scoped kubeconfig and
  explicit node placement or Service/NodePort/LoadBalancer exposure.
- Implemented Hetzner Cloud VPS provider command
  (`scripts/provisioner-hetzner.py`): token from `HCLOUD_TOKEN` environment
  only (never argv/logs), `POST /servers` with labels (worker id/ports),
  cloud-init install from `--node-deb-url` + persistent hardened per-worker
  systemd unit with env-file worker API token (returned as `worker_api_token`)
  or custom `--user-data-file` placeholders, poll until running IPv4, return
  endpoints, destroy via `DELETE /servers/{id}`; validated end-to-end against an
  authenticated mock API that launches local token-protected workers
  (`tests/multi_peer/validation_provider_hetzner.py`).
- Implemented preparatory VPS SSH hardening for auto-provisioned VPS workers:
  Hetzner and DigitalOcean generated cloud-init now creates a regular key-only
  sudo deployment user, installs provider `--ssh-keys` public keys (resolved
  through the provider API) and optional local `--deploy-public-key-file`
  keys, writes a highest-precedence `00-peeria-hardening.conf` sshd drop-in
  disabling root/password authentication, and validates/reloads sshd before
  worker bootstrap (`--deploy-user`, `--no-hardening` opt-out; custom
  `--user-data-file` remains verbatim). Shared renderer
  `scripts/peeria_vps_hardening.py` plus standalone existing-VPS bootstrap
  `scripts/harden-peeria-vps.sh` are included and unit-tested by
  `test_vps_hardening`; provider mock validations assert the hardened
  cloud-config and provider-key resolution.
- Implemented the primary-node persistent child-worker controller and app
  integration: authenticated `/api/workers/providers|instances|deploy|jobs|
  scale|drain|remove|audit` endpoints, command-provider protocol with
  env-file-only provider secrets, per-worker API tokens stored only in
  mode-0600 controller state and sent via `X-Peeria-Token`, worker
  health/reconciliation (`unreachable`/`ready`), daily provision budget,
  built-in `local` provider with env-only generated token, durable
  instances/jobs/assignments/audit, cloud-init hardening reuse,
  desktop/shared-QML `Child nodes` page and controller client, validated by
  `test_worker_controller_api` and static UI checks.
- Implemented provider operations hardening in `scripts/peeria-worker-pool.py`:
  `--provisioner-env-file` injects KEY=VALUE credentials into the provider
  command environment only (never argv or logs), `--audit-log` writes JSON-lines
  lifecycle events (supervisor start/stop, provision/enroll/connect failures,
  assignments, scale up/down, budget blocks, worker destruction), and
  `--daily-provision-limit` + `--budget-file` enforce a persistent UTC-day hard
  cap on new provisions (survives restarts and resets on a new UTC day).
  `validation_provider_command.py` verifies secret injection/suppression, budget
  capping/persistence/rollover, and audit events end-to-end.
- Implemented DigitalOcean Cloud VPS provider command
  (`scripts/provisioner-digitalocean.py`): token only from
  `DIGITALOCEAN_TOKEN` (env-file compatible), `POST /droplets` with region/size/
  image, tags (worker id and ports), cloud-init install from `--node-deb-url` +
  persistent hardened per-worker systemd unit with env-file worker API token
  (returned as `worker_api_token`) or custom `--user-data-file`, poll until
  active IPv4, return endpoints and destroy via `DELETE /droplets/{id}`;
  validated end-to-end against an authenticated mock API that launches local
  token-protected workers and verifies failure-domain metadata/placement
  (`tests/multi_peer/validation_provider_digitalocean.py`).
- Provider credential rotation is supported through the env file:
  `EnvFileTracker` re-reads `--provisioner-env-file` on every provision/destroy
  call (shared across multi-provider commands), so operators can atomically
  replace token files while the supervisor runs; only changed key names are
  written to the audit log (`credentials_reloaded`), never values. Validated
  end-to-end (initial token, atomic rotation, auto-scale with new token, audit
  hygiene) by `tests/multi_peer/validation_provider_rotation.py`.
- Multi-provider pools are supported in `scripts/peeria-worker-pool.py`:
  repeating `--provisioner-command` round-robins new workers across provider
  commands and routes destroy back to the originating provider; validated with
  two providers/regions and `--replicas 2` anti-affinity in
  `tests/multi_peer/validation_provider_multiprovider.py`.
- Provisioner results may include optional `placement` metadata (`host`,
  `provider`, `asn`, `region`); `scripts/peeria-worker-pool.py` now enrolls
  that metadata in the signed worker directory instead of hard-coded local
  labels, so placement anti-affinity operates on the actual backend failure
  domains (Docker hostname, Kubernetes cluster/node, Nomad node id, Hetzner
  server id, DigitalOcean droplet id). Provider validations assert directory
  and failure-domain fields.
- Implemented Nomad HTTP API provider command (`scripts/provisioner-nomad.py`):
  one service job/Docker task per worker with host networking, `/data` bind
  mount, task CPU/memory resources, datacenter/namespace/region and optional
  node-class constraint, Meta labels; token only from `NOMAD_TOKEN` (or
  `--allow-anonymous` for ACL-disabled dev clusters), waits for a running
  allocation, discovers node IP via `/v1/node`, and purges the job on destroy.
  Validated against an authenticated mock Nomad API that launches local
  workers and verifies job specs, enrollment, collection fetch and cleanup
  (`tests/multi_peer/validation_provider_nomad.py`).
- Future: additional VPS API providers (Vultr/Linode/AWS/GCP/…), Kubernetes
  operator/CRD polish, image signing/update channels and larger multi-provider
  failure/eviction simulations; keep provider work outside routine CI.
