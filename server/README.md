# Peeria Node (`p2ppd`)

Peeria Node is the headless server edition of Peeria: the same C core daemon
(`libp2pp`) wrapped with a small configuration layer, a JSON HTTP API and an
embedded dark-themed Web UI. It runs without Qt and is designed for a VPS,
NAS, Raspberry Pi or a Docker container.

> **Your people. Your media. Your network — nobody else's.**

## What it does

- Participates in the BitTorrent DHT and LAN discovery with a persistent
  Ed25519 identity in `~/.peeria` (or `/data` in Docker), using dual-stack
  IPv4+IPv6 DHT and peer sockets when IPv6 is available and falling back to
  IPv4-only when it is not.
- Runs as a **personal backup / seed node**: auto-shares files from a folder as
  signed catalog collections and batched feed entries, keeps pinned/cached
  collections verifiable with Merkle block roots, and persists state across
  restarts.
- Keeps contacts, profile name/catalog profile entry and the full auto-share
  folder/dedupe state across restarts.
- **Signed catalog feed:** posts, reactions and profile updates are signed by
  the author/device and sealed into immutable batched feed segments
  (`/api/catalog/feed`, cursor pagination) that contacts pull directly. No
  global feed index, no per-post torrent or descriptor file is created.
- **Collections with Merkle-verified media:** media files are grouped into
  immutable signed multi-file collections (`/api/catalog/collections`), with
  block-level fetch/serve over the content peer extension and progressive
  HTTP range streaming under `/api/catalog/collections/<id>/files/<path>` for
  complete or still-downloading media. Chat messages
  embed catalog collection/path references and recipients fetch missing
  manifests/blocks on demand.
- **Link previews, video cards & progressive media:** the embedded Web UI
  safely linkifies shared URLs in catalog posts and message threads, fetches
  cached OpenGraph/oEmbed/PeerTube previews and thumbnails with strict SSRF
  guards (including official social oEmbed metadata for X/Twitter, TikTok,
  Instagram and Facebook without automatic third-party embeds), and renders
  video-platform/direct media cards with in-app `<video>`/`<audio>` playback
  plus fullscreen modal and browser fallback. Official provider embeds are
  opt-in **Load embed** actions only: the Web UI places an allowlisted provider
  iframe in a sandboxed, no-referrer frame (`frame-src` restricted by CSP); raw
  oEmbed HTML is never injected into the DOM and nothing is loaded from
  providers until the user clicks. Catalog posts also expose
  Share-to portable text/Web Share actions with the Peeria download link;
  restricted-audience posts are blocked from external sharing.
  Preview fetching is automatic by default and can be disabled with
  `--no-link-previews` / `PEERIA_LINK_PREVIEWS=0` or the Settings toggle.
  Optional `yt-dlp` (`PEERIA_YTDLP_BIN` or `PATH`) resolves platform pages;
  `/api/link-preview/resolve` returns a direct stream URL or an error for
  browser fallback. Catalog audio/video file URLs stream progressively over
  HTTP Range while blocks are still downloading: missing blocks are requested
  by range and awaited on demand, only needed blocks are fetched, and active
  streams are excluded from cache pruning.
- **Local-first AI assistance (off by default):** optional OpenAI-compatible
  local provider (Ollama/llama.cpp) or explicitly-consented remote HTTPS
  provider; Settings AI card, Feed post Summarize/Review/Ask actions,
  comment-thread Summarize discussion/Review comments/Draft reply actions and a
  pinned browser-local AI Assistant chat in Messages. Only explicit selected
  context is sent; API keys stay write-only in mode-0600 `ai_config.json`; output
  is labeled as an AI-generated draft and never published automatically.
  Optional encrypted own-device sync covers non-secret settings/histories, and
  an opt-in relay endpoint lets linked own devices use this node's provider
  without receiving its API key.
- Stores a local message log (`messages.log`) of incoming and outgoing chat
  messages (including structured media messages) so you can test messaging with
  the desktop app headlessly.
- Serves a local **Web UI** at `http://127.0.0.1:8787/` and a JSON API for
  scripting/automation.

## One-command VM install (recommended)

From a clone of the repository on an Ubuntu/Debian server run:

```sh
./scripts/install-peeria-node.sh --preflight   # inspect host/conflicts/plan
./scripts/install-peeria-node.sh
```

Deployment policy (`--mode auto`):

- A **first primary** on a host installs natively as a hardened systemd service
  (no Docker prerequisite), using `/etc/peeria-node/node.conf`,
  `/etc/peeria-node/peeria-node.env` (mode 600), `/var/lib/peeria-node` and
  `/usr/bin/p2ppd`. Supply the native artifact with `--native-binary PATH`,
  `--native-deb PATH`, `--package-url URL`, or an auto-detected
  `build/server/p2ppd`/`/usr/bin/p2ppd`; use `--mode container` to force Docker
  Compose instead.
- A **secondary primary** on a host that already has a primary installs
  container-first as isolated Compose project/container/volume
  (`peeria-node-2`, `peeria-node-2-data`, `/opt/peeria-node-2`) with
  auto-selected free HTTP/TCP/DHT ports.
- If an existing installation is detected, interactive runs ask whether to
  update it; `--update` performs non-interactive in-place update and otherwise
  a new non-conflicting container instance is created. `--preflight`/
  `--dry-run` shows the inventory and plan without changes. See
  `scripts/peeria-node-preflight.sh`.
- On a new VM reached as root with a password, pass
  `--harden-ssh --deploy-user deploy --ssh-key-file /root/your_key.pub` (run
  directly as root without `sudo`, or prefix with `sudo` only from a non-root
  admin user) so preparatory key-only SSH/user hardening runs first
  (`scripts/harden-peeria-vps.sh` merges existing authorized keys, inherits
  `/root/.ssh/authorized_keys` when switching from root to the deploy user, and
  preserves existing `AllowUsers` entries).
- Container mode installs Docker/Compose when missing, writes
  `/opt/peeria-node/docker-compose.yml` plus `.env` (mode 600), builds/pulls
  the image (`--pull` uses Docker Hub), opens UFW/firewalld ports when active,
  starts the instance and waits for `/api/health`.
  Pass `--companion --public-host node.example.com` with container mode to
  enable the companion SSH gateway (`docker-compose.companion.yml`).
  Run `./scripts/install-peeria-node.sh --help` for all options. See
  [../scripts/README.md](../scripts/README.md) for full details.

## Run with Docker (manual)

Published image: **Docker Hub `antzi/peeria-node`** (`:latest` and version tags).

```sh
docker run -d --name peeria-node \
  --restart unless-stopped \
  -p 8787:8787 \
  -p 6881:6881/tcp -p 6881:6881/udp \
  -e PEERIA_NAME="My Peeria Node" \
  -e PEERIA_BACKUP_ALL=1 \
  -e PEERIA_AUTO_SHARE=/shared \
  -e PEERIA_AUTO_SHARE_RECURSIVE=1 \
  -e PEERIA_API_TOKEN="$(openssl rand -hex 24)" \
  -v peeria-data:/data \
  -v "$PWD/shared:/shared:ro" \
  antzi/peeria-node:latest
```

Or build locally with `docker build -t antzi/peeria-node:latest .` and use
`docker-compose.yml` from the repository root:

```sh
mkdir -p shared
export PEERIA_API_TOKEN="$(openssl rand -hex 24)"
docker compose up -d --build

# with the companion SSH gateway (ports 2222/tcp + 16881/tcp):
PEERIA_PUBLIC_HOST=node.example.com \
  docker compose -f docker-compose.yml -f docker-compose.companion.yml up -d --build
```

Open `http://<vm-ip>:8787/` (or use an SSH tunnel
`ssh -L 8787:127.0.0.1:8787 user@vm` and keep the port bound to localhost).
When the API token is configured (required for non-loopback binds), the Web UI prompts for it on first load.

Data lives in the `peeria-data` volume (`/data` in the container):
`identity.seed` (or encrypted `identity.seed.enc` when seed-at-rest is enabled),
`root.seed`/`root.seed.enc`, `state.db`, `catalog.db`, `autoshare.json`,
`contact_auto_download.json`, `messages.log`, `peeria.log` and `backup_all`.
Mount `/shared` with the files you want the node to seed.

### Docker image defaults

| Setting | Value |
|---|---|
| Data directory | `/data` |
| Web/API bind | `0.0.0.0:8787` |
| Peer TCP / DHT UDP ports | `6881` |
| User | `peeria` (unprivileged system user) |
| Healthcheck | `GET /api/health` |
| Entrypoint | `tini -- /usr/local/bin/p2ppd` |

## Run directly on a VM (without Docker)

Build with CMake (no Qt needed):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DP2PP_NO_DESKTOP=ON -DP2PP_QML_UI=OFF -DP2PP_SERVER=ON
cmake --build build --target p2ppd -j"$(nproc)"
./build/server/p2ppd --data-dir ~/.peeria --name "My Node" \
  --listen-port 6881 --dht-port 6881 --http-port 8787
```

## Command-line options

```
--data-dir DIR          State directory (default: $PEERIA_DATA_DIR or ~/.peeria)
--listen-port N         BitTorrent listen port (default: 6881)
--dht-port N            DHT UDP port (default: 6881)
--http-bind ADDR        Web/API bind address (default: 127.0.0.1)
--http-port N           Web/API port (default: 8787)
--name NAME             Profile display name
--auto-share DIR        Publish and seed every file in DIR as catalog content
--recursive             Include sub-folders for --auto-share
--backup-all            Auto-fetch and cache catalog collections shared by contacts
--publish-profile       Publish the profile on startup
--upnp / --no-upnp      Enable or disable UPnP discovery (default: disabled)
--dht-read-only / --no-dht-read-only  BEP-43 read-only DHT mode (no query replies, ro=1)
--utp / --no-utp        Enable opt-in BEP-29 uTP peer transport with TCP fallback (default: off)
--log-level LEVEL       trace, debug, info, warn, error, fatal
--token TOKEN           Require this API token for /api/* requests (required for non-loopback binds)
--http-allowed-host H   Extra allowed Host header (repeatable; for reverse proxies)
--advertise-addrs LIST  Comma-separated public host:port list for the BEP-46 identity record
--public-url URL        Public http(s) base URL for explicit public collection WebSeed exports
--dht-assist / --no-dht-assist  Companion node announces the parent tunnel endpoint in the DHT (default: on)
--parent-tunnel HOST:PORT  Reuse a paired companion reverse tunnel to reach the primary device (delegated/mobile nodes)
--seed-key-file PATH    Encrypt identity/root/device seed files at rest with key material from PATH
--lan-discovery / --no-lan-discovery  Enable/disable LAN multicast discovery
--companion             Enable managed OpenSSH companion gateway for the parent user
--ssh-bind ADDR         Companion SSH listen address (default: 127.0.0.1)
--ssh-port N            Companion SSH port (default: 2222)
--public-host HOST      Public host advertised for SSH and the parent tunnel
--tunnel-port N         Public TCP port allocated for the parent reverse tunnel (default: 16881)
--sshd-bin PATH         Explicit sshd binary path (default: autodetect)
--mirror-quota-mb N     Companion parent-only mirror quota in MiB (0 = unlimited)
--mailbox-ttl-hours N   Encrypted offline mailbox item TTL in hours (default: 72)
--mailbox-max-items N   Encrypted offline mailbox item quota (default: 500)
--ssh-max-sessions N    Managed sshd MaxSessions limit (default: 4)
--ssh-idle-timeout N    Managed sshd idle timeout in seconds (default: 90)
--companion-url URL     Paired companion node base URL for automatic directory updates
--companion-api-token T API token for the paired companion node (if required)
--unix-socket PATH      Also serve the HTTP API on a Unix-domain socket (mode 0600)
--cache-quota-mb N      Automatic unpinned cached-media quota in MiB (0 = unlimited)
--socks-proxy URL       Optional SOCKS5/HTTP proxy for outbound channel relay fetches (e.g. socks5h://127.0.0.1:9050)
--link-previews / --no-link-previews  Fetch/cache page and video-link previews automatically (default: on)
--allow-private-relays  Allow loopback/LAN hosts for channel relay fetches and public fallback fetches (default: off)
--worker-provider ID=CMD  Child-node provider command (repeatable; JSON stdin/stdout protocol)
--worker-provisioner-env-file PATH  KEY=VALUE secrets passed only to provider commands
--worker-daily-provision-limit N  Max child workers provisioned per UTC day (0 = unlimited)
--worker-primary-host HOST  Address child workers use to connect back to this primary
--config FILE           Config file (default: <data-dir>/node.conf)
--version / --help
```

Every option has an environment equivalent with a `PEERIA_` prefix:
`PEERIA_DATA_DIR`, `PEERIA_LISTEN_PORT`, `PEERIA_DHT_PORT`, `PEERIA_HTTP_BIND`,
`PEERIA_HTTP_PORT`, `PEERIA_NAME`, `PEERIA_AUTO_SHARE`,
`PEERIA_AUTO_SHARE_RECURSIVE`, `PEERIA_BACKUP_ALL`, `PEERIA_PUBLISH_PROFILE`,
`PEERIA_UPNP`, `PEERIA_LOG_LEVEL`, `PEERIA_API_TOKEN`,
`PEERIA_HTTP_ALLOWED_HOSTS`, `PEERIA_ALLOW_PRIVATE_RELAYS`,
`PEERIA_ADVERTISE_ADDRS`, `PEERIA_PUBLIC_URL`, `PEERIA_DHT_READ_ONLY`, `PEERIA_UTP`, `PEERIA_LAN_DISCOVERY`, `PEERIA_COMPANION`,
`PEERIA_SSH_BIND`, `PEERIA_SSH_PORT`, `PEERIA_PUBLIC_HOST`,
`PEERIA_TUNNEL_PORT`, `PEERIA_SSHD_BIN`, `PEERIA_MIRROR_QUOTA_MB`,
`PEERIA_MAILBOX_TTL_HOURS`, `PEERIA_MAILBOX_MAX_ITEMS`,
`PEERIA_CACHE_QUOTA_MB`, `PEERIA_DHT_ASSIST`, `PEERIA_PARENT_TUNNEL`,
`PEERIA_SEED_KEY_FILE`, `PEERIA_SSH_MAX_SESSIONS`, `PEERIA_SSH_IDLE_TIMEOUT`,
`PEERIA_COMPANION_URL`, `PEERIA_COMPANION_API_TOKEN`, `PEERIA_UNIX_SOCKET`,
`PEERIA_CACHE_QUOTA_MB`, `PEERIA_SOCKS_PROXY`, `PEERIA_LINK_PREVIEWS`,
`PEERIA_WORKER_PROVIDER`,
`PEERIA_WORKER_PROVISIONER_ENV_FILE`, `PEERIA_WORKER_DAILY_PROVISION_LIMIT`,
`PEERIA_WORKER_PRIMARY_HOST`. Optional video-link resolution also honours
`PEERIA_YTDLP_BIN` (otherwise `yt-dlp` is looked up on `PATH`; if missing,
video cards fall back to opening the original link in the browser).

Config file format is `key=value` per line (`#` comments), e.g.:

```ini
listen_port=6881
dht_port=6881
http_bind=0.0.0.0
http_port=8787
api_token=change-me
name=My Peeria Node
backup_all=true
auto_share=/shared
auto_share_recursive=true
# Optional: encrypt identity/root/device seed files at rest (keep key outside data_dir)
# seed_key_file=/etc/peeria-node/seed.key
```

Note: `api_token` is required whenever `http_bind` is not loopback.

CLI flags override environment variables, which override the config file.

## HTTP API

All responses are JSON. If `PEERIA_API_TOKEN` / `--token` is set, requests to
`/api/*` (except `/api/health`) must include `X-Peeria-Token: <token>`,
`Authorization: Bearer <token>`, or `?token=<token>`. A non-empty token is
required whenever `http_bind` is not loopback (for example, the Docker image's
`0.0.0.0` bind and `docker-compose.yml` require `PEERIA_API_TOKEN`).

The HTTP API validates `Host` against loopback names, literal IPs (when bound
to a wildcard address), `public_host`, `advertise_addrs`, `public_url`, `utp`,
and any
additional `http_allowed_hosts` / `--http-allowed-host` entries. State-changing requests
from a different `Origin`/`Referer` (or `Sec-Fetch-Site: cross-site`) are
rejected. When placing a reverse proxy in front of a hostname such as
`node.example.com`, add `http_allowed_hosts=node.example.com` (or pass
`--http-allowed-host node.example.com`) and set the API token. Collection files
with active content types (HTML, SVG, JavaScript, PDF, etc.) are served as
sandboxed `application/octet-stream` downloads; only media/text allowlisted
types are rendered inline. Local collection/message imports reject the node
data directory and kernel pseudo-filesystems; loopback/LAN channel relay and public
fallback URLs are rejected unless `allow_private_relays` /
`PEERIA_ALLOW_PRIVATE_RELAYS=1` is explicitly enabled for trusted local
services.

| Method | Path | Body / Query | Description |
|---|---|---|---|
| GET | `/` | — | Embedded Web UI |
| GET | `/api/health` | — | Health check (`{"ok":true}`) |
| GET | `/api/version` | — | Current Peeria Node application version |
| GET | `/api/version/check` | optional `?force=1` | Best-effort update check using the latest published GitHub Release (`https://api.github.com/repos/antzi/p2pp/releases/latest`) as canonical source of truth; draft/prerelease/assetless releases are not advertised; returns `current_version`, `latest_version`, `update_available`, status, `update_url` and `source_url` (cached 1h per source unless forced; `PEERIA_VERSION_CHECK_URL`/`PEERIA_UPDATE_URL` are test/private-mirror overrides) |
| GET | `/api/retention` | — | Effective retention policy defaults, per-post/per-author overrides and synced override `conflicts` (`retention_policy.json`) |
| POST | `/api/retention/policy` | partial policy JSON (`tiers`, engagement durations/priorities including `comment_attachment_retention_seconds`/`comment_attachment_priority`, auto-fetch flags) | Update retention defaults and clear stale conflicts; persisted mode 0600 |
| GET | `/api/retention/plan` | optional `?post_id=<64 hex>` | Explainable retention decisions for posts and referenced collections (keep/evict, auto-fetch, reasons, availability hold/deadline, complete/partial replica counts, priority, expiry, completeness, pin state) |
| POST | `/api/retention/override` | `{"scope":"post"|"author","id":"<64 hex>","pin":true|"stop_seeding":true|"priority":N|"auto_fetch":bool|"ttl_seconds":N|"expires_at":N|"replace":bool|"clear":true}` | Set/clear a per-post or per-author retention override; `replace:true` replaces all fields (omitted fields are cleared) and clears stale conflicts |
| POST | `/api/retention/conflicts/clear` | `{}` | Dismiss recorded cross-device retention override conflicts and sync the cleared list |
| POST | `/api/retention/run` | `{}` | Run retention maintenance now (expiry/stop-seeding eviction, priority-aware pruning, throttled quota-aware auto-fetch) and return the refreshed plan |
| GET | `/api/retention/inventory` | — | Local/remote owned-device retention inventory summaries (role, bytes/quota, complete/partial/protected counts, retained collections, comment-only attachment collection counts/IDs for cross-device availability) and aggregate totals |
| POST | `/api/retention/node` | `{"role":"archive"|"opportunistic"|"limited"}` | Set this node's retention role (persisted mode 0600, synced in own-device inventory; limited skips auto-fetch) |
| GET | `/api/state` | — | Full snapshot: identity (`identity_pk`/`root_pk`, `device_pk`, `device_cert`, `delegated_device`), profile, network, contacts, messages, activity, catalog cache quota/usage/pins, companion mirror status, endorsements |
| GET | `/api/network/diagnostics` | — | Runtime transport diagnostics: uTP enabled/shared-DHT/active links/connect/accept/fallback counters, holepunch rendezvous/connect/error counters, DHT node counts and read-only mode, peers, cache usage, public export URL and private relay/fetch policy state |
| GET | `/api/status` | — | Snapshot without messages/activity |
| GET | `/api/contacts` | — | Contacts with catalog auto-fetch flags (`auto_download`), `contact_shares` and fork warnings |
| GET | `/api/contacts/shares` | — | Visible feed and private signed contact shares with resolved subject/sharer names, `direct` marker, profile-entry state, signed device-directory state/count, provenance/trust labels, notes and timestamps |
| GET | `/api/files` | — | Files available in the auto-share folder (for message attachments) |
| GET | `/api/catalog/peer-review` | `?post_id=<64 hex>` | Graph-weighted post-quality peer-review summary (raw/weighted counts, contact/endorsed breakdown, self state, trusted positive/negative weights) |
| GET | `/api/catalog/activity` | `?post_id=<64 hex>&limit=N` | Signed post-swarm activity records (comments, content reactions, post assessments), oldest-first; only records for locally held posts are available |
| GET | `/api/catalog/comments` | `?post_id=<64 hex>&limit=N` | Signed comment/reply activity records for a post, oldest-first, plus `media_info` status map for explicit attachment rendering |
| POST | `/api/catalog/comments` | `{"post_id":"<post-id>","parent_id":"<optional-reply-to>","text":"…","media":[…],"media_paths":[…],"media_alt":["…"],"strip_metadata":true}` | Publish a signed post-scoped comment/reply activity record for a locally held post (max 4 attachments, 16 KiB text, 25 MiB file/total); `media` refs must resolve to known collections, `media_paths` publishes commenter-owned collections and strips JPEG/PNG/WebP metadata by default (`strip_metadata:false` opts out), `media_alt` supplies per-attachment alt text/captions; never enters author feeds |
| POST | `/api/catalog/comments/retract` | `{"post_id":"<64 hex>","comment_id":"<64 hex>","reason":"…"}` | Author-signed comment tombstone (`comment_retract`); only the comment author can retract; deletes the local comment/FTS entry and attachment references, replicates through post activity and survives late replay suppression |
| POST | `/api/catalog/comments/attachment/fetch` | `{"post_id":"<64 hex>","activity_id":"<64 hex>","collection":"<64 hex>","path":"…"}` | Explicit comment attachment load: requests missing collection metadata from the commenter/post swarm and fetches the selected path blocks; never auto-fetched on publish |
| GET | `/api/catalog/feed` | `?limit=N&before_ts=&before_id=&authors=a,b` | Signed catalog feed entries (`post`/`profile`; comments/reactions/assessments and `live_state` overlay entries excluded from the main feed; retracted posts excluded) with cursor pagination and author feed heads |
| GET | `/api/live/events` | — | Effective live events (announcement post + merged signed live-state/replay/tombstone metadata, local seeded chunk count/bytes, local audience eligibility) and global live seeding settings |
| POST | `/api/live/events` | `{"text":"…","media":"video"\|"audio","audience":"anyone","scheduled_at":0,"chunk_ms":2000,"codec":"…"}` | Create a signed live announcement/state for this node's identity (headless ingest/recording); schedules when `scheduled_at` is in the future |
| GET | `/api/live/events/<id>` | — | One effective live event by 64-hex announcement post id |
| GET / HEAD | `/api/live/events/<id>/stream` | — | Chunked WebM playback stream of locally seeded live/ended chunks; enforces audience for the node identity; waits for new chunks on live events |
| POST | `/api/live/events/<id>/chunks` | raw chunk bytes (`Content-Type: video/webm` or `audio/webm`; optional `?final=1`, `?mime=…`) | Sign, hash-chain, store and relay the next ≤ 64 KiB live chunk (author/node identity only) |
| POST | `/api/live/events/<id>/start` / `end` / `cancel` / `replay/remove` | `{}` | Signed lifecycle transitions: start scheduled event, finalize `replay.webm` into a signed replay collection, cancel and purge chunks, or publish replay-removal tombstone and purge local copies |
| GET | `/api/live/seed-settings` | — | Global live background-seeding limits (`enabled`, `background_seeding`, `max_storage_mb`, `max_events`, `max_chunks_per_relay`) |
| POST | `/api/live/seed-settings` | partial settings JSON | Update/persist global live background-seeding limits in `<data_dir>/live_seed.json` |
| GET | `/api/catalog/posts/overlay` | `?post_id=<64 hex>` | Effective hashtags/discoverability/comment policy plus signed update/retraction overlay and retracted status |
| GET | `/api/catalog/collections` | `?limit=N` | Catalog collections with block progress, completeness, pin state and explicit `public_exported`/`public_infohash` status |
| GET | `/api/catalog/collections/<id>` | — | Collection manifest, block index status, present block count and public export flags |
| GET | `/api/catalog/collections/<id>/public-export` | — | Metadata for an explicit public BitTorrent/WebSeed export (`infohash`, `magnet`, `webseeds`, `torrent_url`, warning); 404 when not exported |
| GET | `/api/catalog/collections/<id>/files/<path>` | optional `Range` header | Streams a verified collection file (`Content-Type` by extension; supports Range for video seeking and progressively serves still-downloading audio/video by requesting/awaiting only the blocks needed for the requested range). If API token auth is on, use `?token=<token>` in media URLs. |
| GET | `/api/catalog/pins` | — | Pinned collection IDs |
| GET | `/api/catalog/content/status` | — | Content scheduler diagnostics (pending blocks, provider hints, received/served blocks, retries) |
| GET | `/api/link-preview?url=<url>` | optional `fetch=0`, `force=1` | Cached OpenGraph/oEmbed/PeerTube link preview metadata (state, title, description, host, thumbnail endpoint, platform/media kind); `force=1` fetches even when automatic previews are disabled (Load preview). Private/local addresses, credentials and non-http(s) URLs are rejected. |
| GET | `/api/link-preview/image/<key>` | — | Serves a cached preview thumbnail with its detected image MIME type |
| POST | `/api/link-preview/resolve` | `{"url":"https://…"}` | Resolves a direct media URL or optional `yt-dlp` platform page to `{"stream_url","media_kind","title"}`; returns an error when `yt-dlp` is missing/fails so clients fall back to the browser |
| GET | `/api/ai/config` | — | AI assistance status/config without API key (`enabled`, `allow_remote`, `sync_enabled`, `allow_relay`, provider options, limits, `has_api_key`, `ready`) |
| POST | `/api/ai/config` | partial config JSON (`enabled`, `allow_remote`, `sync_enabled`, `allow_relay`, `endpoint`, `model`, `api_key`, `clear_api_key`, provider options, limits) | Validate/save mode-0600 `<data_dir>/ai_config.json`; remote endpoints require explicit `allow_remote` + HTTPS; API key is write-only; relay/sync flags stay local |
| POST | `/api/ai/chat` | `{"task":"…","post_id":"…","question":"…","messages":[…],"post_id":"…","include_comments":false,"include_comment_attachments":false,"context_text":"…"}` | Streaming SSE (`event: delta/done/error`) OpenAI-compatible AI draft completion over explicit selected post/comment/chat context; `include_comment_attachments:true` explicitly adds comment attachment metadata (names/kind/MIME/size/alt text; never file bytes, default false); supports client-disconnect cancellation, timeout/rate limits and key redaction |
| POST | `/api/ai/relay` | `{"messages":[{"role":"system\|user\|assistant","content":"…"}],"task":"relay"}` | Opt-in (`allow_relay`) authenticated SSE relay for linked own devices using this node's configured provider/model/options/key; validates explicit messages and never returns the API key |
| GET | `/api/search` | `?q=<text>&scope=all\|posts\|tags\|comments\|people\|messages\|files&limit=N` | Local FTS5 catalog search (posts, comments, collections, hashtags, contacts, messages) with Unicode hashtag canonicalization and discoverability-aware tag results |
| GET | `/api/peer-policy` | — | Current message/comment audience policies, `allow_conversation`, `blocked` and `declined_requests` state (persisted mode 0600) |
| GET | `/api/relations` | — | Current relation model sets: `followers`, `following`, `friends` (follower/followee signed follow records + contacts) with names |
| GET | `/api/moderation` | `?post_id=<64 hex>` | Signed moderation actions/grants/revocations applicable to a post (hidden comments, banned authors, revokes, relevant user bans) |
| GET | `/api/moderation/bans` | optional `?owner=<64 hex>` | Signed user-level ban/unban records owned by this identity (default owner=self); also exchanged via catalog sync `WantUserBans`/`UserBans` |
| GET | `/api/moderation/audit` | optional `?limit=N&action=&actor=&post_id=&channel=` | Unified newest-first audit of signed moderation actions, grants/revocations, user-level bans, channel actions and channel manifests |
| POST | `/api/moderation/grant` | `{"moderator":"<64 hex>","scope":"all"\|"post","post_id":"<64 hex>","expires_at":N}` | OP-signed delegation grant for a moderator (embedded as proof in delegated actions) |
| POST | `/api/moderation/revoke` | `{"grant_id":"<64 hex>","seq":N}` | Revoke a previously issued moderation grant |
| POST | `/api/moderation/action` | `{"action":"hide_comment\|unhide_comment\|ban_author\|unban_author","author":"<64 hex>","post_id":"<64 hex>","activity_id":"<64 hex>","target_author":"<64 hex>","delegation":"<grant envelope>"}` | Sign/store a moderation action (author defaults to self; delegated actions require a valid grant proof), enforce it on comments and relay to post-swarm peers |
| POST | `/api/peer-policy` | partial policy JSON (`message_policy`, `comment_policy`, `allow_conversation`, `blocked`, `declined_requests`) | Update peer reception/comment policies; syncs to own devices and persists |
| GET | `/api/messages` | `?peer=<hex>` | Local message log with parsed `text` and embedded `media` (optionally filtered) |
| GET | `/api/messages/requests` | — | Pending message requests (non-blocked, non-declined senders not directly allowed by policy/allowlist) |
| POST | `/api/messages/accept` / `allow-conversation` | `{"peer":"<64 hex>"}` | Add sender to the independent Allow conversation list and clear decline state |
| POST | `/api/messages/decline` | `{"peer":"<64 hex>"}` | Hide the current message request without blocking future messages |
| POST | `/api/messages/block` / `unblock` | `{"peer":"<64 hex>"}` | Explicit block (suppresses future messages/requests) or unblock |
| POST | `/api/messages/remove-allow-conversation` | `{"peer":"<64 hex>"}` | Remove a peer from the Allow conversation list |
| GET | `/api/channels` | optional `?limit=N` | Discoverable hashtag channels aggregated from signed entries/relay cache |
| GET | `/api/channels/<tag>/posts` | `?limit=N&before_ts=&before_id=` | Signed discoverable posts for a canonical hashtag channel (newest-first cursor paging) |
| POST | `/api/channels/fetch-relay` | `{"url":"https://relay.example","tag":"#hashtag","token":"optional relay API token"}` | Node-side relay fetch (client device does not contact third-party relay directly): validates HTTP(S) URL, fetches `/api/channels/<tag>/posts`, verifies signed discoverable entries, ingests/prunes/pushes, updates subscribed channel `sources` status/cursors and returns fetched entries + `source` status |
| POST | `/api/channels/ingest` | signed feed entry object or `{"entry":{…}}` | Relay ingestion of a signed discoverable hashtag post; verifies signature, signed `discoverable` flag and hashtags, dedupes |
| GET | `/api/channels/<tag>/manifest` | — | Owner-signed curated channel manifests for a canonical tag (title, description, rules, moderators, seq, raw) |
| POST | `/api/channels/manifest` | `{"tag":"#hashtag","title":"…","description":"…","rules":"…","moderators":["<64 hex>"]}` | Publish/update this identity's signed curated channel manifest (`peeria-channel-manifest-v1`) and broadcast it through catalog sync |
| GET | `/api/channels/<tag>/actions` | optional `?owner=<64 hex>&limit=N` | Signed channel moderation actions (hide/unhide post, ban/unban author) and history |
| POST | `/api/channels/<tag>/action` | `{"action":"hide_post","post_id":"<64 hex>"}` or `{"action":"ban_author","target_author":"<64 hex>","owner":"<owner pk optional>"}` | Owner/moderator-signed channel action (`peeria-channel-action-v1`); moderator actions embed the manifest proof and are checked against the current manifest |
| GET | `/api/channels/blocks` | — | Identity-signed private channel tag/author block records (synced across own devices only) |
| POST | `/api/channels/block` | `{"target_type":"tag","target":"#hashtag"}` or `{"target_type":"author","target":"<64 hex>"}` | Create a signed private block record; hides the tag/author in this identity's channel queries |
| POST | `/api/channels/unblock` | same as block | Create a newer signed unblock record |
| GET | `/api/channels/subscriptions` | — | Private local channel subscriptions (`tag`, `added_at`, `last_seen`, `last_sync_at`, `include_in_main_feed`, `muted`, `cache_limit`, `sources`) |
| POST | `/api/channels/subscribe` | `{"tag":"#hashtag","include_in_main_feed":false,"cache_limit":100,"push":false,"sources":{...}}` | Subscribe locally/private (never published in profile/catalog; synced only across own devices); optional per-channel cache retention limit (10–2000, default 200 on Node), explicit opt-in `push` channel updates (sends `WantChannelPush`/`CancelChannelPush` to contacts) and synced per-source status/cursor map |
| POST | `/api/channels/unsubscribe` | `{"tag":"#hashtag"}` | Unsubscribe from a channel |
| POST | `/api/channels/include-main` | `{"tag":"#hashtag","enabled":true}` | Toggle merging a subscribed channel into the main feed |
| POST | `/api/channels/mute` | `{"tag":"#hashtag","muted":true}` | Toggle channel mute |
| GET | `/api/events` | optional `Last-Event-ID` / `?since=` | Server-Sent Events push stream (`hello`, `activity`, `peer`, `download`, `cache`); works with `EventSource` and `?token=…` auth |
| GET | `/api/activity` | — | Recent activity events |
| POST | `/api/cache/prune` | `{}` | Prune oldest unpinned cached contact downloads until under `cache_quota_mb`; returns removed count/freed bytes |
| POST | `/api/contacts` | `{"pk":"<hex64>","name":"…","auto_download":true}` | Add or update a contact |
| POST | `/api/contacts/share` | `{"subject":"<hex64>","profile_entry_id":"<optional hex64>","note":"…","via":"<optional hex64>","recipients":["<optional contact hex64>"]}` | Without `recipients`, publish a signed catalog `contact_share` entry in this node's feed (all contacts can sync/re-share it); with `recipients`, send a private signed `contact_share` envelope only to those contacts (must be contacts of this node), including optional verified signed profile and root-signed device-directory snapshots; feed shares also carry any cached root-signed subject directory |
| POST | `/api/contacts/shares/dismiss` | `{"id":"<hex64>"}` | Hide a feed or private contact share locally and persist the dismissal |
| POST | `/api/contacts/remove` | `{"pk":"<hex64>"}` | Remove a contact |
| GET | `/api/endorsements` | optional `?subject=<hex64>` | Verified endorsements (with claims/tokens and graph-relative `summary` for the subject) |
| GET | `/api/endorsements/token/<id>` | — | Raw signed endorsement token (and withdrawal token if withdrawn) by content id |
| POST | `/api/endorsements` | `{"subject":"<hex64>","claims":[{"type":"identity_verified"},{"type":"name","value":"Alice"},{"type":"role","value":"moderator"},{"type":"custom.x","value":"…"}],"note":"…","visibility":"public","expires_days":730}` | Sign and publish an endorsement (root key on primary, or delegated/rotated device cert with `endorse` capability); notifies subject, contacts and linked devices |
| POST | `/api/endorsements/withdraw` | `{"id":"<64 hex>","reason":"…"}` | Endorser-only signed withdrawal; propagates to subject/contacts/linked devices |
| POST | `/api/contacts/auto-download` | `{"pk":"<hex64>","enabled":true}` | Toggle per-contact catalog collection auto-fetch |
| POST | `/api/catalog/posts` | `{"text":"…","media":[…],"repost_of":"<entry id>","discoverable":false,"comment_policy":"anyone\|nobody\|followers\|following\|followers+following\|friends"}` | Queue a signed catalog post/share entry (sealed within ~1s); canonical hashtags, effective channel `discoverable` flag and `comment_policy` (defaults to the node's account comment policy) are signed into `extra`; `repost_of` must reference a locally held post and carries a signed `referenced_author` hint so contacts resolve the original post/feed from the sharer |
| POST | `/api/catalog/posts/update` | `{"post_id":"<64 hex>","hashtags":["tag"],"discoverable":true,"comment_policy":"friends"}` | Author-signed metadata update overlay (`peeria-post-update-v1`); unspecified fields preserve effective metadata; broadcast to post-swarm peers |
| POST | `/api/catalog/posts/retract` | `{"post_id":"<64 hex>","reason":"…"}` | Author-signed terminal retraction (`peeria-post-retract-v1`); hides the post from feed/search/channels and rejects new comments |
| POST | `/api/catalog/comments` | `{"post_id":"<64 hex>","parent_id":"","text":"…","media":[…],"media_paths":[…],"media_alt":["…"],"strip_metadata":true}` | Publish a signed comment; enforces the post's signed comment audience (OP always allowed), attaching/verifying signed follow/unfollow proofs for restricted audiences, plus bounded comment attachment refs/paths, alt text and default image metadata stripping |
| POST | `/api/catalog/comments/retract` | `{"post_id":"<64 hex>","comment_id":"<64 hex>","reason":"…"}` | Publish an author-signed comment retraction/tombstone; removes local text/media references and syncs removal to post-swarm peers/delegated devices |
| POST | `/api/catalog/comments/attachment/fetch` | `{"post_id":"<64 hex>","activity_id":"<64 hex>","collection":"<64 hex>","path":"…"}` | Explicit comment attachment load for the commenter-owned collection model (metadata request + block fetch) |
| POST | `/api/catalog/reactions` | `{"post_id":"<64 hex>","reaction":"❤️","remove":false,"scope":"content|post"}` | Publish signed post-swarm activity: `scope:"content"` stores a `reaction`; `scope:"post"` stores an `assessment` (trust/doubt/quality signals) |
| POST | `/api/catalog/profile` | `{"name":"…"}` | Queue a signed catalog profile entry |
| POST | `/api/catalog/collections/local` | `{"title":"…","files":[{"path":"/shared/photo.jpg","collection_path":"media/photo.jpg"}]}` | Publish a signed local collection from files (Merkle block root + hashes) |
| POST | `/api/catalog/collections/folder` | `{"folder":"/shared/album","recursive":true,"title":"…","max_files":64,"max_bytes":…}` | Share a folder as bounded signed collections |
| POST | `/api/catalog/collections` | raw signed collection manifest JSON | Import a signed collection manifest (signature verified) |
| POST | `/api/catalog/collections/cleanup` | `{"dry_run":true,"min_age_seconds":86400,"max_collections":256,"include_sanitized":true}` (body optional; dry-run is the default) | Preview or apply cleanup of locally unreferenced collections older than `min_age_seconds` (referenced/pinned/public-exported collections are preserved; `dry_run:false` purges) and orphaned `<data>/sanitized_media/` comment sources; returns IDs/counts/bytes and skip counters |
| POST | `/api/catalog/collections/<id>/fetch` | `{"files":["media/photo.jpg"]}` or `{}` | Schedule verified block fetch for selected files (or all blocks) |
| POST | `/api/catalog/collections/<id>/pin` | `{"pinned":true|false}` | Pin/unpin a collection from cache pruning |
| POST | `/api/catalog/collections/<id>/public-export` | `{"confirm_public":true,"format":"v1\|v2\|hybrid"}` | Explicitly export a complete public collection as a deterministic standard BitTorrent `.torrent` + BEP-19 WebSeed (`format` defaults to `v1`; v2/hybrid use BEP-52 file trees/piece layers, hybrid adds BEP-47 padding files and both v1/v2 multihashes; requires configured `public_url`, explicit confirmation and a signed discoverable author post; rejects private/message/comment content) |
| POST | `/api/catalog/collections/<id>/public-export/magnet` | `{"files":["dir/a.bin",…]}` | Append BEP-53 `so=` selected-file indices/ranges to the exported magnet (v1/hybrid only; hybrid indices include padding entries) |
| POST | `/api/catalog/collections/<id>/public-export/remove` | `{}` | Stop this Node's public WebSeed/torrent serving (cannot recall copies already downloaded by legacy clients) |
| POST | `/api/catalog/collections/<id>/public-fetch` | `{"files":[…],"webseed":"https://…/","torrent_url":"https://….torrent"}` | Explicit public-only fallback fetch of missing blocks from an explicit WebSeed, a legacy torrent's `url-list`, or a local public export; every block is verified against the signed collection manifest before storage; private/loopback destinations require `allow_private_relays` |
| POST | `/api/messages` | `{"peer":"<hex64>","text":"…","media":[{"path":"/shared/photo.jpg"}]}` | Send a chat message; `media` is optional and is published as signed catalog collections referenced from the message |
| POST | `/api/messages/read` | `{"peer":"<hex64>","timestamp":123}` | Mark a conversation read up to a timestamp (default now); syncs read state to linked devices |
| POST | `/api/profile` | `{"name":"…","publish":true}` | Set display name and/or publish a signed catalog profile entry (`profile_entry_id`); delegated devices propagate the profile to the primary/contacts |
| POST | `/api/settings` | `{"auto_share_enabled":true,"auto_share_folder":"/shared","auto_share_recursive":true}`, `{"backup_all":true}`, `{"auto_rotate_on_compromise":true}`, `{"cache_quota_mb":1024}` or `{"link_previews":false}` | Update auto-share folder, catalog auto-fetch backup mode, opt-in automatic emergency root rotation on backup-compromise alerts, cache quota (applies prune when quota > 0) or automatic link-preview fetching (persisted) |
| POST | `/api/peers/connect` | `{"pk":"<hex64>","host":"127.0.0.1","port":16881}` (or `addr`), `{"pk":"…","device_pk":"<hex64>"}`, or `{"pk":"…","endpoints":["host:port",…]}` | Explicitly connect to a contact/device at known endpoint(s) (LAN, forwarded/tunnel address, or cached/BEP-46 device resolution) |
| POST | `/api/peers/holepunch` | `{"relay":"<hex64>","host":"<ip>","port":<n>}` (or `addr`) | BEP-55 rendezvous request to a connected holepunch-capable relay (uTP enabled); initiates direct uTP connect to the target endpoint |
| GET | `/api/companion/status` | — | Companion gateway, pairing, device fingerprints, SSH limits/tunnel status and suggested tunnel command |
| POST | `/api/companion/pair/start` | `{}` | Create a one-time pairing nonce/request (valid 10 minutes) for the companion SSH gateway |
| POST | `/api/companion/pair` | `{"parent_pk":"…","node_pk":"…","capabilities":"tunnel","issued_at":…,"expires_at":…,"nonce":"…","ssh_public_key":"ssh-ed25519 …","signature":"<128 hex>"}` | Complete delegated pairing; verifies the parent's Ed25519 signature over the canonical grant; repeated calls add another parent device key (up to 16) |
| POST | `/api/companion/unpair` | `{}` | Revoke the parent pairing, clear authorized_keys and terminate active SSH sessions |
| POST | `/api/companion/devices/revoke` | `{"fingerprint":"<64 hex>"}` or `{"ssh_public_key":"ssh-ed25519 …"}` | Node admin API: revoke one registered parent device key (cannot revoke the last key) and restart sshd |
| GET | `/api/companion/mirror` | — | Parent-only catalog mirror status: parent feed entries, referenced collections, block/completion/pin state, bytes used and quota |
| POST | `/api/companion/mirror/unpin` | `{"post_id":"<entry id>"}` or `{"collection":"<64 hex>"}` or `{"all":true}` | Unpin and evict mirrored parent collections (persisted exclusion prevents automatic re-fetch) |
| GET | `/api/companion/mailbox` | — | Presence + encrypted mailbox status/count |
| GET | `/api/companion/directory` | — | Companion parent-directory status (revision/devices/revoked/root_pk/witness) |
| POST | `/api/companion/directory` | raw root-signed `peeria-device-directory-v1` JSON | Upload/update the paired parent's device directory; rejects rollback/conflicting revisions, enforces revocations, and automatically returns a `peeria-rotation-witness-v1` for the latest parent rotation when present |
| POST | `/api/companion/control/heartbeat` | `{}` (signed headers) | Signed parent heartbeat/presence; accepts root v1 or linked-device v2 signed requests; updates `presence.online`/`last_seen` |
| POST | `/api/companion/control/poll` | `{"limit":N}` (signed headers) | Fetch sealed mailbox envelopes for the parent (parent-seed `payload` + per-device `device_payloads`) |
| POST | `/api/companion/control/ack` | `{"ids":["…"]}` (signed headers) | Acknowledge/remove delivered mailbox items |
| POST | `/api/companion/control/status` | `{}` (signed headers) | Signed parent status snapshot: companion devices/limits, mirror, presence and mailbox |
| POST | `/api/companion/control/revoke` | `{"fingerprint":"<64 hex>"}` or `{"ssh_public_key":"ssh-ed25519 …"}` (signed headers) | Signed parent request to revoke one registered device key (cannot revoke the last key) |
| GET | `/api/devices` | — | Device directory/management status: identity/root/device keys, own certificate expiry, devices, pending pairing requests |
| GET | `/api/devices/directory` | — | Raw root-signed `peeria-device-directory-v1` JSON |
| POST | `/api/devices/pair/start` | `{}` | Create one-time 10-minute device pairing code/URI (primary/root device) |
| POST | `/api/devices/pair/request` | `{"code":"…","device_pk":"<64 hex>","name":"…","kind":"mobile"}` | Submit a pairing request for primary approval |
| POST | `/api/devices/pair/approve` / `reject` | `{"request_id":"…"}` | Approve (issue root-signed device cert) or reject a pending request |
| GET | `/api/devices/pair/requests/<id>` | — | Poll pairing request status; approved requests return certificate, metadata and `root_chain` |
| POST | `/api/devices/renew` | `{"serial":"…","expires_days":540}` | Renew a non-primary device certificate (max 2 years) |
| POST | `/api/devices/revoke` | `{"serial":"…"}` | Revoke a non-primary device certificate and add its serial to directory revocations |
| POST | `/api/devices/rotate` | `{"serial":"…","device_pk":"<64 hex>"}` | Issue a replacement certificate for a new device key and revoke the old serial |
| GET | `/api/identity/root` | — | Identity/current root key, rotation chain tokens and accepted witnesses |
| POST | `/api/identity/root/rotate` | `{"reason":"planned"}` | Rotate root key, persist chain, reissue active device certs, return rotation token/chain/devices |
| POST | `/api/identity/root/witness` | `{"witness":"peeria-rotation-witness-v1.…"}` | Verify and store a contact's countersignature for the latest root rotation |
| POST | `/api/identity/backup` | `{"passphrase":"…"}` | Export passphrase-encrypted `peeria-identity-backup-v1` root seed backup + chain metadata |
| POST | `/api/identity/recovery/export` | `{"passphrase":"…"}` | Export signed versioned `peeria-recovery-bundle-v1` containing encrypted genesis identity + current root seeds (`peeria-identity-recovery-v1`), root chain, device directory and Ed25519-signed manifest |
| POST | `/api/identity/recovery/verify` | raw `peeria-recovery-bundle-v1` JSON body | Verify bundle manifest signature, root chain/current root, directory hash/signature and metadata |
| POST | `/api/identity/recovery/device-share` | `{"device_pk":"<linked-device-hex64>"}` | Export a root-signed `peeria-own-device-share-v1` sealed to that active linked device's certificate encryption key (also sent automatically over P2P as signed `own_share` envelopes when linked devices connect; delegated nodes store mode-0600 `own_recovery_share.json` ciphertext for server-loss fallback) |
| GET | `/api/identity/backup/replicas` | — | Offsite backup-vault target status (URL/label/last bundle/root seq/last error/needs-push; tokens never returned) plus cached latest bundle id/root seq |
| POST | `/api/identity/backup/replicas/targets` | `{"url":"http://vault:8787","token":"…","label":"Offsite Vault"}` | Add a separate-threat-domain backup-vault replication target (stored mode-0600; recovery bundles replicate automatically and retry on failure) |
| POST | `/api/identity/backup/replicas/targets/remove` | `{"id":"…"}` | Remove a backup-vault replication target |
| POST | `/api/identity/backup/replicas/push` | `{"id":"…","force":true}` | Push the cached encrypted recovery bundle to one/all backup-vault targets immediately |
| POST | `/api/backup/vault/store` | raw `peeria-recovery-bundle-v1` JSON body | Backup-vault role: validate the root-signed recovery bundle and store ciphertext only |
| GET | `/api/backup/vault/backups` | query `owner`, `bundle_id` | Backup-vault role: list/fetch stored encrypted recovery bundles by owner/root sequence |
| POST | `/api/identity/state/export` | `{"passphrase":"…"}` | Export root-signed `peeria-state-snapshot-v1` with Argon2id+XSalsa20-Poly1305 encrypted operational state (profile/contacts/messages/read state/endorsements/catalog/controller/mailbox/workers/contact directories), cached mode-0600 and auto-replicated |
| POST | `/api/identity/state/verify` | raw `peeria-state-snapshot-v1` JSON body | Verify state snapshot manifest signature, root chain, device directory and hashes |
| POST | `/api/identity/state/import` | `{"snapshot":"<snapshot JSON string>","passphrase":"…"}` | Verify/decrypt a state snapshot against the current primary identity/root chain and restore contacts/messages/read state/endorsements/catalog metadata/controller/mailbox/worker state |
| POST | `/api/backup/vault/store-state` | raw `peeria-state-snapshot-v1` JSON body | Backup-vault role: validate root-signed state snapshot and store ciphertext only |
| GET | `/api/backup/vault/states` | query `owner`, `snapshot_id` | Backup-vault role: list/fetch stored encrypted state snapshots by owner/root sequence |
| POST | `/api/devices/emergency-rotate` | `{"serial":"<lost serial>","reason":"lost-device"}` | Immediately revoke the lost device, rotate the root generation, reissue active device certs, update directory, acknowledge backup compromise alerts and record activity |
| POST | `/api/identity/backup/share` | `{"peer":"<trusted-contact-hex64>","passphrase":"…"}` | Generate and send an encrypted recovery bundle to a trusted contact via signed `backup_share` envelope; records holder metadata (no secrets) |
| GET | `/api/identity/backup/shares` | — | Bundles shared with trusted holders (`bundle_id`, `peer_pk`, issued/root seq) |
| GET | `/api/identity/backup/received` | — | Encrypted recovery bundles received from trusted contacts (stored ciphertext only) |
| POST | `/api/identity/backup/notify-compromise` | `{"owner":"<hex64>","bundle_id":"…","reason":"…"}` | Signed `backup_compromise` notification from a backup holder whose device was lost/compromised (requires a received backup from that owner) |
| GET | `/api/identity/backup/alerts` | — | Persisted backup-compromise alerts and unacknowledged count |
| POST | `/api/identity/backup/alerts/ack` | `{"id":"…"}` or `{"all":true}` | Acknowledge backup compromise alert(s) |

### Catalog posts, collections and embedded media

Feed content lives in the signed catalog plane. Each post, reaction and profile
update is a signed feed entry in the author's append-only log; pending entries
are sealed in ~1s maintenance ticks into immutable batched segments (up to 256
entries/~400 KiB) and pulled by contacts via catalog sync. Media files are
grouped into signed multi-file **collections** (Merkle block index, verified
128 KiB transfer chunks, content-addressed storage under
`<data>/collections/<id>/`). One collection is one swarm identity; blocks can
be fetched selectively by file/range and served by any peer holding verified
data.

- `POST /api/catalog/posts` queues a post/repost; attach media by referencing a
  collection returned from `POST /api/catalog/collections/local` or
  `POST /api/catalog/collections/folder`.
- `POST /api/catalog/reactions` adds/removes a signed reaction entry targeting a
  post entry id; clients aggregate reactions from the feed.
- `POST /api/catalog/collections/<id>/fetch` downloads missing blocks (from
  provider hints/author/contacts) and verifies each against the collection
  Merkle root before storing; `GET .../files/<path>` serves complete files
  and progressively streams incomplete audio/video files by requesting and
  awaiting the needed block range on demand.
- Chat messages with `media` publish single-file catalog collections and carry
  structured `collection`/`path` references
  (`{"peeria_message":1,"text":"…","media":[…]}`); recipients request missing
  collection manifests/block indices via catalog sync and fetch verified blocks
  on demand.
- **Catalog backup-all / contact auto-fetch:** `--backup-all` / `backup_all`
  and per-contact `auto_download` no longer toggle legacy core torrent
  auto-download. They drive the catalog maintenance loop instead: collections
  referenced by selected contacts' catalog feed entries are automatically
  fetched (verified blocks) and cached, respecting `cache_quota_mb` when set;
  enabling backup-all turns auto-fetch on for all current contacts and new
  contacts inherit it. `backup_all` and per-contact preferences persist across
  restarts (`backup_all`, `contact_auto_download.json`).
- Legacy post descriptors, per-post torrents, `/api/posts`, `/api/posts/react`,
  `/api/feed` and `/api/media/<infohash>` are retired (no coexistence path).

```sh
# Create a collection from a file on the server, then publish a catalog post
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"title":"photo","files":[{"path":"/shared/photo.jpg","collection_path":"media/photo.jpg"}]}' \
  http://127.0.0.1:8787/api/catalog/collections/local
# use the returned id/path/name/size/mime/kind in the post media reference
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"text":"Check out this photo","media":[{"collection":"<id>","path":"media/photo.jpg","name":"photo.jpg","size":6302,"mime":"image/jpeg","kind":"image"}]}' \
  http://127.0.0.1:8787/api/catalog/posts

# Send a message embedding an image (published as a catalog collection)
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"peer":"<contact-hex64>","text":"Look at this","media":[{"path":"/shared/photo.jpg"}]}' \
  http://127.0.0.1:8787/api/messages
```

### Explicit public BitTorrent/WebSeed collection export

Legacy BitTorrent is supported only as an untrusted **public**
publication/mirroring layer; it never carries Peeria's catalog/social protocol
and is never used for private or contact-scoped data (see
`LEGACY_BITTORRENT.md` in the repository root). Public export is always an
explicit operator action:

1. Configure `public_url=https://node.example.com` (`--public-url` /
   `PEERIA_PUBLIC_URL` / `public_url=...`).
2. Ensure the collection is complete and verified locally and is referenced by
   at least one signed **discoverable** feed post by the collection author.
   Non-discoverable posts, message attachments, commenter-owned comment
   attachments and audience-restricted live replays are rejected.
3. Call `POST /api/catalog/collections/<id>/public-export` with
   `{"confirm_public":true}` and optionally `"format":"v1"|"v2"|"hybrid"`
   (`v1` default; or use the Web UI **Public torrent** button and
   confirmation warning).

The Node deterministically maps the signed collection manifest to a
trackerless standard multi-file torrent: `info.name` is
`peeria-<id prefix>`, `info.piece length` equals the collection `block_size`
(power of two, 16 KiB–16 MiB), files are listed in signed manifest path order,
and every piece hash is computed only after verifying the corresponding block
against the signed SHA-256 Merkle manifest. `v1` uses standard SHA-1
`info.pieces`. `v2` (BEP-52) emits a `meta version: 2` file tree with 16 KiB
leaf Merkle roots and `piece layers` for files larger than one piece. `hybrid`
combines both: the v1 `info.files` list includes BEP-47 `attr=p` padding files
so every file starts on a piece boundary, the v2 file tree/piece layers are
present, and the magnet/export metadata carry both `btih` (v1) and
`btmh:1220` (v2) multihashes. The outer `url-list` points to
`<public_url>/webseed/<id>/` with a trailing slash (BEP-19 multi-file WebSeed
root); clients append the torrent name and relative file path. The `format`,
primary `infohash`, `infohash_v1`/`infohash_v2`, `magnet` link and `.torrent`
URL are returned and stored in `catalog.db` (`collection_public_exports`, with
additive schema migrations); the cached `.torrent` is written mode 0600 under
`<data>/public_exports/<id>.torrent`.

For v1/hybrid exports, `POST
/api/catalog/collections/<id>/public-export/magnet` with a `files` array appends
a BEP-53 `so=` select-only index list/range list (hybrid indices account for
padding files); v2-only exports reject selected-file magnets. To fetch missing
blocks explicitly through a legacy public WebSeed, call `POST
/api/catalog/collections/<id>/public-fetch` with `files`, an explicit
`webseed` URL, or a `torrent_url` (its `url-list` is used only to discover the
WebSeed URL); a local public export can also be used as the source. The
collection must still be referenced by a signed discoverable author post,
every received block is verified against the signed collection manifest before
storage, and private/loopback destinations are rejected unless
`allow_private_relays` is enabled. No fallback fetch is automatic.

While exported, the Node serves:

- `GET /public/collections/<id>.torrent` (no API token; `application/x-bittorrent`),
- `GET`/`HEAD /webseed/<id>/<torrent-name>/<path>` (no API token; Range/HEAD
  support, exact manifest path matching, safe download-only headers, served
  from the existing verified collection files).

Exported collections are protected from cache pruning and retention eviction.
Removing the export (`POST .../public-export/remove`) stops serving on this
Node and deletes the cached torrent, but cannot recall copies already
downloaded by standard BitTorrent/WebSeed clients. Exports are plaintext and
permanently copyable; only export content intended for unrestricted public
distribution. The Web UI Collections card shows public export status,
format/infohashes, a permanence warning, `.torrent`/magnet/WebSeed details,
format selection (`v1`/`hybrid`/`v2`), **Selected magnet** BEP-53 generation,
**WebSeed fallback** fetch and a **Stop export** action.

### Link previews and video links

The Web UI automatically enriches `http(s)` links in catalog posts and message
threads with cached metadata (title, description, site name and a cached
thumbnail). Video platforms and direct media links also show a play action:
`POST /api/link-preview/resolve` returns a direct stream for direct media URLs
or, when the optional `yt-dlp` executable is installed, a resolved platform
stream URL; if resolution fails the Web UI opens the original link in a new
browser tab. Preview fetching is guarded against SSRF (only http/https,
credential-free standard ports, no localhost/private/link-local IP literals or
DNS results, redirect targets revalidated, bounded response size/time) and is
fetched server-side then served from a local cache to avoid leaking users'
browser IPs to arbitrary sites. Set `link_previews=false` in `node.conf`,
`PEERIA_LINK_PREVIEWS=0`, `--no-link-previews`, or use the Settings toggle to
require an explicit **Load preview** click; `GET /api/link-preview?force=1`
still works for that action.

For platforms with deterministic official embeds (YouTube, Vimeo, Dailymotion,
Rumble, Bitchute, Odysee, Twitch, TikTok, X/Twitter, Instagram and Facebook),
the card offers an explicit **Load embed** button. Only then does the Web UI
create an `<iframe>` using an allowlisted `https://` provider origin with
`sandbox="allow-scripts allow-same-origin allow-presentation allow-popups"`,
`referrerpolicy="no-referrer"` and `loading="lazy"`; **Unload embed** removes it
again. The Web UI CSP includes a matching `frame-src` allowlist, no raw oEmbed
HTML is ever inserted into the page, and arbitrary PeerTube instance origins are
not automatically framed (they keep the native card/Open/Play actions).
`embed_url` is returned by `/api/link-preview` only from provider-detected
metadata and is revalidated in the browser against the same allowlist.

```sh
# Preview a page and resolve a direct video URL
curl -s "http://127.0.0.1:8787/api/link-preview?url=https%3A%2F%2Fexample.com%2Fpage"
curl -s -X POST -H 'Content-Type: application/json' \
  -d '{"url":"https://cdn.example/clip.mp4"}' \
  http://127.0.0.1:8787/api/link-preview/resolve
# Disable automatic previews
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"link_previews":false}' http://127.0.0.1:8787/api/settings
```

### Local-first AI assistance (off by default)

The Web UI includes an optional AI assistance layer backed by an
OpenAI-compatible `/chat/completions` endpoint. It is disabled by default and
prefers local Ollama (`http://127.0.0.1:11434/v1`) or llama.cpp
(`http://127.0.0.1:8080/v1`) providers. Remote public HTTPS providers require
explicit `allow_remote` consent; HTTP/private/credentialed remote endpoints are
rejected. Provider config (including the write-only API key) is stored in
mode-0600 `<data_dir>/ai_config.json`; `/api/ai/config` never returns the key,
and request errors are redacted before streaming.

Explicit context only: post actions send only the selected post text; comment
actions send the selected post plus its local comments; dedicated AI chat sends
the browser-local conversation history plus any explicitly attached post/
comments/context text. Comment-thread/discussion AI requests and explicit
chat-with-comments requests may opt in with `include_comment_attachments:true`
to include attachment names, kind/MIME/size and user-provided alt captions;
attachment metadata is omitted by default and file bytes are never read or
sent for AI context. Output is streamed as SSE deltas, labeled as an
AI-generated draft, and never posted/sent automatically (Draft reply fills the
comment box; AI chat has an explicit **Insert last reply into conversation**
step before the user reviews and presses Send). Timeout, max context/output
tokens and per-minute request rate limits are enforced.

```sh
# Example: configure a local OpenAI-compatible provider
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"enabled":true,"endpoint":"http://127.0.0.1:11434/v1","model":"llama3.2","max_context_chars":12000}' \
  http://127.0.0.1:8787/api/ai/config
# Stream a post summary draft
curl -s -N -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"task":"summarize_post","post_id":"<64-hex-post-id>"}' \
  http://127.0.0.1:8787/api/ai/chat
```

The desktop and Android Qt Quick apps use the same shared config/prompt/SSE
policy locally (device-local mode-0600 `ai_config.json` and AI chat history).
Optional encrypted own-device sync (`sync_enabled`, off by default) exchanges
non-secret AI settings and bounded histories without API keys. Linked own
devices may opt in to **Use linked primary server AI provider** (`use_relay`):
their prompts stream through `POST /api/ai/relay` using the configured node
provider and its server-side key, never receiving or sending the provider key.
See [../AI.md](../AI.md).

### Live events background seeding, ingest/recording and playback (0.8.0 + follow-up)

Peeria Node participates in live events as a headless seeder/relayer and
recorder: it syncs signed live announcement posts and `live_state` feed entries,
verifies and relays signed hash-chained live chunks for events it is allowed to
seed, and auto-fetches permitted replay catalog collections
(`processPendingLiveReplays`). Seeding eligibility follows contact content
auto-sharing / `backup_all` plus the global limits from `live_seed.json` **and
is never disabled by a per-event broadcaster listener switch**. Signed
replay-removal tombstones purge local collection/chunk copies.

The node can also host a live broadcast from an external encoder without any
camera/microphone capture on the server: `POST /api/live/events` creates the
signed announcement, `POST /api/live/events/<id>/chunks` accepts raw encoded
chunk bytes (≤ 64 KiB; `?final=1` marks the last chunk), and
`POST /api/live/events/<id>/end` assembles `replay.webm` and publishes a signed
replay collection. `GET /api/live/events/<id>/stream` serves a chunked WebM
playback stream, and the embedded Web UI **Live** tab plays active streams and
signed replays with a status/audience card and exposes the live seeding limits
in Settings. Example external ingest flow:

```sh
# Create an event (returns event.id)
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"text":"Live from my encoder","media":"video","audience":"anyone"}' \
  http://127.0.0.1:8787/api/live/events
# Push encoded chunks in order, then finalize
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: video/webm' \
  --data-binary @chunk-0001.webm \
  http://127.0.0.1:8787/api/live/events/$EVENT/chunks
curl -s -X POST -H "X-Peeria-Token: $TOKEN" \
  http://127.0.0.1:8787/api/live/events/$EVENT/end
```

See [../LIVE_EVENTS.md](../LIVE_EVENTS.md). Live media is signed/access-controlled
initially; AEAD chunk encryption is deferred until cross-device benchmarks
validate performance.

### Child-node deployment controller (parent-app API)

The primary node runs a persistent worker controller used by the desktop/mobile
**Child nodes** page. Configure one or more provider commands (JSON stdin/stdout
protocol; see `scripts/peeria-worker-pool.py` and `scripts/provisioner-*.py`) on
the primary; provider secrets belong only in the env file:

```sh
p2ppd --worker-provider "hetzner=python3 /opt/peeria/scripts/provisioner-hetzner.py --server-type cx22 --image ubuntu-24.04 --ssh-keys 7 --node-deb-url https://example/peeria-node.deb" \
  --worker-provisioner-env-file /etc/peeria/provider.env \
  --worker-daily-provision-limit 4 --worker-primary-host node.example.com
```

Generated cloud-init for the built-in VPS providers performs the preparatory
SSH/user hardening first, then installs a persistent hardened per-worker
systemd unit (`/etc/systemd/system/peeria-worker-<safe-id>.service`) with
`DynamicUser=yes`, `StateDirectory=peeria-worker-<safe-id>`,
`NoNewPrivileges=true`, `ProtectSystem=strict`, `ProtectHome=true`,
`Restart=on-failure`, preflights ports/data dir/unit against existing Peeria
Node configs so workers can coexist with a primary or siblings, and runs
`/usr/bin/p2ppd` with unique ports/data dir. Each provider generates a random
per-worker API token (`secrets.token_hex`), writes it only to a mode-0600
`EnvironmentFile` (`/etc/peeria-worker-<safe-id>.env`, `PEERIA_API_TOKEN=...`)
and returns it as `worker_api_token`; the unit's `ExecStart` never carries
`--token`. The controller stores the token internally in its mode-0600 state
file (`<data-dir>/worker_controller.json`), sends `X-Peeria-Token` for worker
API calls (`/api/health` stays exempt), and never exposes tokens in
instances/jobs/providers/audit APIs or logs. A built-in `local` provider spawns
child `p2ppd` processes on the primary host with separate per-worker data dirs
and free ports avoiding the primary’s configured ports, passing its generated
per-worker token through the child environment only; the Docker provider
preflights container names and host ports and passes its token via container
env (`-e PEERIA_API_TOKEN`, not argv). Desired state, instances, jobs,
assignments, audit events and the daily budget persist under the primary data
directory; stopping the primary/app client does not destroy managed instances.
After restart and periodically while idle, the controller probes managed
workers' `/api/health`; unreachable workers transition to state `unreachable`
(never auto-destroyed), recover to `ready` when healthy again, and refresh
assignments on recovery.

| Method | Path | Body / Query | Description |
|---|---|---|---|
| GET | `/api/workers/providers` | — | Configured provider IDs/builtin flags/credential-file readiness, primary worker-connect host/port and daily limit (no secret values) |
| GET | `/api/workers/instances` | — | Managed instances, states (`provisioning`, `connecting`, `ready`, `unreachable`, `draining`), placement/failure-domain metadata, endpoints, assigned collections, auto-scale settings and assignment map (no tokens) |
| POST | `/api/workers/deploy` | `{"provider":"local|ID","count":1,"name_prefix":"worker-","dry_run":false,"options":{...}}` | Queue asynchronous provisioning: provider command -> health -> signed worker enrollment -> primary connection -> catalog sync/assignment; returns job id |
| GET | `/api/workers/jobs/<id>` | — | Persistent job status, completed count, worker/removed ids and error |
| POST | `/api/workers/scale` | `{"count":3}` or `{"auto_scale":true,"min_workers":1,"max_workers":4,"collections_per_worker":4}` | Scale managed workers to an explicit target or enable persistent autoscaling from the primary autoscale plan |
| POST | `/api/workers/instances/<id>/drain` | `{}` | Remove assignments and signed-directory entry while keeping the instance |
| POST | `/api/workers/instances/<id>/remove` | `{}` | Destroy through the originating provider/local process manager and unregister the worker (for `byo-vm` workers only detach/unregister; the user-owned VM and service are preserved) |
| POST | `/api/workers/byo` | `{"host":"...","endpoint":"tcp://...","http_url":"http://...","worker_api_token":"...","worker_id":"optional","placement":{...}}` | Adopt an app-installed BYO-VM worker: queued health/identity check, signed-directory enrollment, primary connection and assignment sync; returns a job id. Tokens are stored only in mode-0600 controller state and never exposed by APIs/audit |
| GET | `/api/workers/audit` | `?limit=N` | Sanitized lifecycle, budget, health and assignment audit events (never provider or worker secrets) |

All endpoints require the primary API token when configured. The desktop app's
**Expert → Child nodes** page (`qml/pages/NodesPage.qml`) connects to this API
via `WorkerControllerClient`; configure the controller URL/token in the page
(saved mode 600 at `<data-dir>/controller.json`) or `PEERIA_CONTROLLER_URL` /
`PEERIA_CONTROLLER_TOKEN`. **Normal mode** hides the low-level child-node
controller and instead offers the simple **Servers** BYO-VM wizard
(`qml/pages/DeployPage.qml` + `desktop-qml/src/byo_vm_client.cpp`), which runs
`scripts/peeria-byo-vm.py` over SSH to harden/install a primary or child worker
and automatically saves the new primary connection. The BYO workflow accepts a
VM address, SSH username and SSH key or one-time password (never persisted or
logged), runs preparatory hardening first for password access, installs a
primary node or hardened worker with per-worker env-file token, and registers
workers through `/api/workers/byo`. Expert mode exposes the full controller,
deployment overrides, raw endpoints/ports/paths, storage/network stats and
recent logs. The embedded Web UI **Devices & identity** card exposes signed
recovery-bundle export/download, encrypted backup sharing with selected trusted
contacts, trusted-holder lists and backup compromise alerts with Acknowledge /
Rotate now controls, plus a per-device **Lost/seized** action that performs
immediate revocation + root rotation.

**Identity anchoring and recovery (design):** installing a server creates a
Peeria Node identity for the node's functional role; choosing between a
**My devices — device-held identity** and **A dedicated server — server-held
identity** anchor is a separate app onboarding decision (see
[IDENTITY.md](../IDENTITY.md) §8). "Primary" describes node functionality, not
the identity-anchor option. In the target model the app links as a delegated
device of the same `identity_id` instead of creating a second identity. All
server-held data is ultimately to be encrypted at rest by Peeria itself rather
than relying on VPS provider disk encryption or VM isolation; full at-rest/E2E
content encryption is planned together with future E2E privacy work, while
identity/controller critical state and encrypted backups must be restorable
from a backup server in another threat domain and/or connected devices. Loss
of the only server falls back to device-held mode under the same identity; any
lost/seized device or server triggers immediate emergency root/device/encryption
key rotation (revocation, reissued device certificates, updated directory and
witnesses, rotated tokens and re-wrapped backups) to counter store-and-decrypt
attacks.

### Quick test with curl

```sh
curl -s http://127.0.0.1:8787/api/health
TOKEN=...   # if configured
curl -s -H "X-Peeria-Token: $TOKEN" http://127.0.0.1:8787/api/state | python3 -m json.tool
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"name":"Test Node","publish":true}' http://127.0.0.1:8787/api/profile
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"pk":"<contact-public-key>","name":"Alice","auto_download":true}' \
  http://127.0.0.1:8787/api/contacts
```

## Realtime events, Unix socket, cache pins & operations (Phase 7.7)

- **SSE push events:** `GET /api/events` streams `text/event-stream` events
  (`hello`, `activity`, `peer`, `download`, `cache`) with `id:` sequence
  numbers, 1-second keepalive comments and `Last-Event-ID`/`?since=` resume
  support. The embedded Web UI subscribes with `EventSource` (and falls back to
  its periodic refresh); reverse proxies should disable buffering
  (`X-Accel-Buffering: no` is sent; nginx: `proxy_buffering off`). Use
  `?token=<token>` for the EventSource connection when API auth is enabled.
- **Unix-domain socket API:** `--unix-socket /run/peeria-node/peeria.sock`
  (or `PEERIA_UNIX_SOCKET`/`unix_socket=…`) starts a second HTTP/1.1 listener
  over `AF_UNIX` with mode `0600` alongside TCP. Same routes/auth; the socket
  file is removed on clean shutdown. Example:
  `curl --unix-socket /run/peeria-node/peeria.sock http://localhost/api/state`.
- **Opt-in uTP transport and holepunch (BEP-29/BEP-55):**
  `--utp` / `utp=true` / `PEERIA_UTP=1` enables the vendored libutp uTP peer
  transport on the TCP listening port over UDP; if `listen_port` equals
  `dht_port` the DHT UDP socket is shared and demultiplexed, otherwise
  dedicated IPv4/IPv6 UDP sockets are opened. Connections bridge into the
  existing peer state machine, use a 100 ms LEDBAT target and 512 KiB
  buffers, enforce UDP/peer/per-IP/link limits, and fall back to TCP when a
  remote uTP connect fails or times out. `ut_holepunch` is advertised only
  while uTP is active and `POST /api/peers/holepunch` asks a connected relay
  to coordinate a direct uTP connection. Defaults to off.
- **Network diagnostics:** `GET /api/network/diagnostics` reports live uTP
  connection/fallback and BEP-55 holepunch counters plus DHT, cache, public
  export URL and private-relay policy state; the Web UI overview renders these
  in the **Network & storage** card. The Collections card exposes v1/v2/hybrid
  public export format selection, selected-file magnet generation and explicit
  WebSeed/torrent fallback fetch.
- **Comment attachment permanence/privacy:** new local image attachments strip
  JPEG EXIF/XMP/IPTC/comments, PNG text/EXIF chunks and WebP EXIF/XMP chunks by
  default (Node `strip_metadata:false` opts out; desktop/Android comment local
  publication persists sanitized sources under `<data>/sanitized_media/`);
  comments can carry per-attachment alt text/captions and authors can retract
  their own comments with signed tombstones (`POST
  /api/catalog/comments/retract`). Peers that already downloaded copies may
  retain them. Collections referenced only by live comments are reported in
  retention plans/inventories (`comment_attachment:owned`/`:cached` and
  `comment_only_collection_ids`): commenter-owned copies stay protected while
  referenced, cached remote copies use the explicit-load cache TTL (default
  30 days) and low eviction priority without auto-fetch, and
  `POST /api/catalog/collections/cleanup` safely previews/removes older
  unreferenced collections and orphan sanitized sources (Node Web UI
  Collections exposes a preview/confirm action).
- **Read-only DHT mode (BEP-43):** `--dht-read-only`, `dht_read_only=true`
  in `node.conf`, `PEERIA_DHT_READ_ONLY=1`, or the desktop/Android Settings →
  Network toggle put this node in read-only DHT mode. It still queries the DHT
  (outgoing queries carry `ro=1`) but does not respond to inbound queries and
  other nodes do not add it to their routing tables, reducing battery/data use
  behind restrictive NATs. Catalog/content traffic and direct connections are
  unaffected.
- **Catalog pins and cache quota:** `POST /api/catalog/collections/<id>/pin`
  persists collection pins in `catalog.db`; `GET /api/catalog/pins` and
  `GET /api/catalog/collections` expose them, and pinned collections (as well
  as explicitly public-exported collections while the export exists) are
  protected from automatic cache pruning. `cache_quota_mb`
  (`--cache-quota-mb` / `PEERIA_CACHE_QUOTA_MB` / `/api/settings`) prunes the
  oldest unpinned cached collections (authored collections with sources are
  never pruned) when usage exceeds the quota; pruning also runs on demand via
  `POST /api/cache/prune`. The Web UI Collections/Settings cards expose
  Pin/Unpin, quota and Prune controls.
- **systemd & tarballs:** the `.deb` and tarball from
  `scripts/package-peeria-node.sh` include `peeria-node.service` and
  `node.conf.example`; `scripts/peeria-node.service` is the standalone unit
  template. Install the `.deb`, edit `/etc/peeria-node/node.conf`, then
  `systemctl enable --now peeria-node`.
- **HTTPS reverse proxy:** terminate TLS at nginx/Caddy and proxy to
  `http://127.0.0.1:8787` (keep `http_bind=127.0.0.1` or use the Unix socket).
  Set `api_token` on the node and forward WebSocket/SSE-friendly headers, e.g.
  nginx:
  ```nginx
  location / {
      proxy_pass http://127.0.0.1:8787;
      proxy_http_version 1.1;
      proxy_buffering off;
      proxy_read_timeout 3600s;
      proxy_set_header Host $host;
      proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
      proxy_set_header X-Forwarded-Proto https;
  }
  ```
  Caddy: `reverse_proxy 127.0.0.1:8787 { flush_interval -1 }`. Add the public
  proxy hostname to `http_allowed_hosts` (or pass `--http-allowed-host`), and
  keep the API token configured.

### Availability, anti-DoS and anti-spam hardening

Peeria Node bounds work per connection, per peer and on disk so a single
hostile peer or remote client cannot exhaust the node's slots, memory, CPU or
disk:

- **HTTP server:** only 8 fixed request workers are used; up to 128 additional
  accepted clients may wait in the queue (later connections get `503`), and
  SSE streams are separately capped at 64. Requests have an absolute header
  deadline (default 5 s) and total request deadline (default 30 s), so
  slowloris/trickled bodies are closed even if every read makes a little
  progress. Bodies over 64 MiB are rejected from `Content-Length` before being
  read. Overrides: `PEERIA_HTTP_HEADER_TIMEOUT_MS` and
  `PEERIA_HTTP_REQUEST_TIMEOUT_MS`.
- **P2P peers:** handshake/MSE connections must finish within 15 s and
  established peers are dropped after 120 s without traffic
  (`P2PP_PEER_HANDSHAKE_TIMEOUT_S`, `P2PP_PEER_IDLE_TIMEOUT_S`). At most 32
  simultaneous peers are accepted per source IP (`P2PP_MAX_PEERS_PER_IP`); when
  the global peer table is full the least-active/handshake peer is evicted
  instead of accumulating half-open sockets. Inbound accepts are globally
  capped at 200/s to dampen connection-churn/MSE CPU floods. Per-peer
  receive/send buffers are hard-capped at 2 MiB / 4 MiB (`P2PP_BT_RECV_MAX`,
  `P2PP_BT_SEND_MAX`), and inbound extension frames are rate-limited per peer.
- **Outbox / DHT:** outbox forwarding only accepts bounded signed-envelope chat
  payloads, drops invalid/expired TTLs, forwards to at most 8 peers, and is
  rate-limited; the dedupe cache holds 1024 recent IDs. Inbound DHT UDP packets
  are globally rate-limited to 2000/s so spoofed UDP floods cannot monopolise
  the event loop.
- **Logs and messages:** `peeria.log` rotates to `peeria.log.1` at 10 MiB
  (`P2PP_LOG_MAX_BYTES`), and `messages.log` rotates to `messages.log.1` at
  8 MiB (`PEERIA_MESSAGE_LOG_MAX_BYTES`). Startup reads only the bounded tail
  of the message log. Desktop `messages.json` loading/saving is capped at 5000
  messages and refuses oversized files.
- **Catalog/storage:** collection manifests cap files (10 000), total size
  (16 GiB) and block count (65 536); pending content block requests are capped
  at 4096 globally; catalog rows are capped per author/post (feed segments,
  entries, collections, post activity, channel entries) and channel
  subscription cache limits are enforced for every ingest path. Node inbound
  message and catalog frame rates are limited per identity.
- **Compose/install defaults:** full contact mirroring (`PEERIA_BACKUP_ALL`) is
  now opt-in (`0`) in `docker-compose.yml` and generated installs, with a
  default 1 GiB automatic collection cache quota
  (`PEERIA_CACHE_QUOTA_MB=1024`); raise both deliberately for a dedicated
  backup node.
- **Network-edge DDoS guidance:** the node is not a substitute for volumetric
  DDoS protection. For internet-facing deployments, bind the HTTP API to
  loopback and expose it only through a TLS reverse proxy (nginx/Caddy) with
  connection/request rate limits, body-size limits, `proxy_read_timeout` for
  SSE, and ACLs for `/api/*`; firewall 6881 TCP/UDP and companion SSH/tunnel
  ports to expected peers or place them behind a DDoS-scrubbing provider;
  restrict `--http-bind 0.0.0.0` deployments to a strong `PEERIA_API_TOKEN`,
  run under a dedicated unprivileged user with a disk quota/volume ceiling,
  and keep companion `--ssh-max-sessions`, `--ssh-idle-timeout`,
  `--mailbox-max-items`, and `--mirror-quota-mb` set to deliberate values.
  For shared hosting, also enable fail2ban/edge rate limits on repeated `401`/
  `403`/`413` responses and monitor disk usage of `/data` (`catalog.db`,
  collections, rotated logs).

## Companion SSH gateway (Phase 7.5 M1)

Peeria Node can act as an always-online companion for its parent user: the
parent opens an outbound SSH connection to the node and creates a **reverse
TCP tunnel** from a stable public node port to the parent's local Peeria P2P
listen port. Contacts connect to the node's tunnel endpoint exactly as if the
parent had a public IP (an additional NAT). The node does not decrypt or relay
arbitrary traffic and is **not an open relay**.

Security model:
- Node keeps its own Ed25519 identity; the parent signs a delegated companion
  grant (`peeria-companion-grant-v1`, verified by the node with libsodium).
  The node never stores the parent's private key.
- Pairing registers dedicated `ssh-ed25519` device keys under one parent
  identity. The managed `sshd` config disables passwords, PTY,
  agent/X11/stream-local forwarding and interactive commands, allows only
  restricted TCP forwarding, and restricts every key via `authorized_keys` to
  `permitlisten="0.0.0.0:<tunnel_port>"` plus
  `permitopen="127.0.0.1:<http_port>"` (local forward only to the node’s own
  loopback control API).
- Multiple parent devices are supported through repeated signed pairings
  (up to 16 device keys per node). Each device gets a SHA-256 fingerprint in
  `/api/companion/status` and can be revoked individually by the parent (signed
  control API) or the node admin (Web UI / token API). The last key cannot be
  revoked; unpair instead. Revocation restarts sshd and drops active sessions.
- The managed sshd applies `MaxSessions` (`--ssh-max-sessions`, default 4) and
  an idle timeout (`--ssh-idle-timeout`, default 90s via
  `ClientAliveInterval`/`ClientAliveCountMax`).
- Unpairing clears all `authorized_keys` and restarts sshd so active tunnels
  are terminated immediately.
- Standard SSH forwarding is TCP-only; DHT is UDP. The parent's identity record
  can advertise the tunnel endpoint via `--advertise-addrs HOST:PORT`, so
  contacts that resolve the BEP-46 record connect to the tunneled TCP endpoint.
  One tunnel port is allocated per node; multiple parent devices can share it
  for failover and use their own SSH control local forward concurrently.
- **Node-assisted DHT reachability:** in companion mode the node also announces
  the parent's safe identity hash (and active device keys from the signed parent
  directory) on the DHT from its own public UDP/DHT socket, advertising the
  node's public IP with the `--tunnel-port` TCP port. Contacts that discover the
  parent via DHT therefore reach the tunnel endpoint even though the parent is
  behind NAT and cannot receive inbound UDP. This is enabled by default in
  companion mode (`--dht-assist`), can be disabled with `--no-dht-assist` or
  `PEERIA_DHT_ASSIST=0`, and is reported in `/api/companion/status` under
  `companion.dht_assist` (targets, count, last announce timestamp).
- **Mobile/delegated parent tunnel reuse:** a delegated secondary device can
  reuse the parent's existing reverse tunnel instead of opening its own SSH
  session. Start the delegated/mobile `p2ppd` with
  `--parent-tunnel HOST:tunnel_port` (or `PEERIA_PARENT_TUNNEL`); it connects to
  its primary device automatically through the tunnel's TCP endpoint and retries
  when disconnected. `scripts/peeria-companion.py tunnel --reuse` reuses an
  active local tunnel helper session for the same profile/ports, and `pair`
  prints the matching `--parent-tunnel` hint.

### Quick setup

The node must have OpenSSH server/client installed (`openssh-server`,
`openssh-client`; included in the Docker image). Start the node with companion
mode enabled, listening on a public interface and advertising the public host:

```sh
./build/server/p2ppd --data-dir ~/.peeria --companion \
  --ssh-bind 0.0.0.0 --ssh-port 2222 \
  --public-host node.example.com --tunnel-port 16881 \
  --advertise-addrs node.example.com:16881
```

Or in Docker: enable `PEERIA_COMPANION=1`, set `PEERIA_PUBLIC_HOST` (and
optional `PEERIA_SSH_PORT`/`PEERIA_TUNNEL_PORT`) and publish `2222/tcp` and
`16881/tcp` in addition to `8787`/`6881`.

Pair from the parent side using the parent's `~/.peeria/identity.seed`:

```sh
scripts/peeria-companion.py pair \
  --node-url http://node.example.com:8787 --token "$TOKEN"

# start the parent's local p2ppd/desktop on port 6881, then open the tunnel:
scripts/peeria-companion.py tunnel --local-port 6881 --control-port 18787
```

`pair` creates `~/.peeria/companion_ed25519` (dedicated SSH key) and saves
`~/.peeria/companion.json`. `tunnel` runs:

```sh
ssh -N -T -o ExitOnForwardFailure=yes -o IdentitiesOnly=yes \
  -i ~/.peeria/companion_ed25519 -p 2222 \
  -R 0.0.0.0:16881:127.0.0.1:6881 <ssh-user>@node.example.com
```

Without the helper script, the API flow is:

1. `POST /api/companion/pair/start` → returns `node_pk`, `nonce`, `expires_at`,
   `ssh`, `tunnel` and `control` connection details, and advertised
   capabilities (`mailbox`, `mirror`, `tunnel`).
2. Parent signs the canonical grant string (capabilities sorted
   alphabetically, comma-separated):
   ```text
   peeria-companion-grant-v1
   parent_pk=<hex>
   node_pk=<hex>
   capabilities=mailbox,mirror,tunnel
   issued_at=<unix>
   expires_at=<unix>
   nonce=<hex>
   ssh_public_key=ssh-ed25519 <base64>
   ```
   with the parent Ed25519 key (64-byte signature, hex encoded).
3. `POST /api/companion/pair` with the fields + `signature`.
4. On another host/process start `ssh -N -T ... -R 0.0.0.0:<tunnel>:127.0.0.1:<local-port> user@node`.
5. Contacts discover/connect to `node.example.com:<tunnel_port>` (or use
   `POST /api/peers/connect` for an explicit endpoint in tests).

The Web UI Settings page shows companion status, parent key, capabilities,
authorized device fingerprints with per-device revoke, SSH limits/endpoints,
host key fingerprint, parent presence, sealed mailbox count, parent mirror
posts with unpin controls, the suggested SSH command, and buttons to create a
pairing request or unpair/revoke the parent.

### Parent-only catalog mirroring (Phase 7.5 M2, catalog redesign)

Post descriptors and descriptor media torrents are retired. Companion nodes in
`--companion` mode mirror only their paired parent's **catalog** feed and
collections:

- `backup-all`, auto-share, contact auto-download, `/api/catalog/posts`,
  `/api/catalog/reactions`, `/api/catalog/profile`, `/api/catalog/collections/...`
  publishing and `/api/settings` are disabled in companion mode.
- Catalog sync accepts feed segments only for the paired parent identity and
  collections referenced by the parent feed (collections may be authored by
  another identity when referenced by a parent repost/attachment). Feed and
  collection payloads from other contacts are ignored; requests for cached
  parent segments/collections may still be served. Segments/collections signed
  by device certificates revoked in the companion parent directory are dropped.
- `GET /api/companion/mirror` reports parent feed entries, referenced media
  collections (`blocks_present`, `block_count`, `complete`, `pinned`),
  `bytes_used` and `quota_bytes` (`--mirror-quota-mb`/`PEERIA_MIRROR_QUOTA_MB`,
  0 = unlimited). The companion automatically pins and fetches referenced
  collections into content-addressed catalog storage (skipping collections
  that would exceed the mirror quota), so they remain verified and served
  across restarts and peer requests.
- `POST /api/companion/mirror/unpin` with `{"post_id":"<entry id>"}`,
  `{"collection":"<64 hex>"}` or `{"all":true}` unpins and evicts the
  corresponding collections (persisted in `companion/mirror_unpinned.json`);
  evicted collections are excluded from automatic mirroring until re-enabled.

```sh
TOKEN=...
curl -s -H "X-Peeria-Token: $TOKEN" http://node:8787/api/companion/mirror
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"post_id":"<parent-entry-id>"}' http://node:8787/api/companion/mirror/unpin
```

### SSH control channel, presence and encrypted offline mailbox (Phase 7.5 M3)

The parent can use the SSH connection as a private control channel: open a
local forward to the node’s loopback HTTP API (restricted by `permitopen`),
e.g. `scripts/peeria-companion.py tunnel --local-port 6881 --control-port 18787`
runs `ssh ... -L 127.0.0.1:18787:127.0.0.1:<node_http_port> -R ...`.
Control endpoints under `/api/companion/control/` do not require the node API
token; instead every request is Ed25519-signed by the paired parent:

- Headers: `X-Peeria-Timestamp`, `X-Peeria-Nonce`, and
  `X-Peeria-Signature` (128 hex chars).
- Signed canonical string (exact request body bytes hashed):
  ```text
  peeria-companion-control-v1
  method=POST
  path=/api/companion/control/...
  timestamp=<unix>
  nonce=<hex>
  body_sha256=<hex sha256 of raw HTTP body>
  ```
- Timestamp must be within ±300 seconds; nonces are single-use for 10 minutes;
  the pairing grant must include the `mailbox` capability.

Presence:
- `POST /api/companion/control/heartbeat` marks the parent online
  (`last_seen`, `last_heartbeat`); any authenticated control request refreshes
  `last_seen`. `presence.online` is true for 90 seconds after the last control
  request; `/api/companion/status` and `/api/state` expose `presence` and
  `mailbox` status.

Encrypted mailbox:
- Incoming chat messages addressed to the companion node (from non-parent
  senders) and relayed endorsement tokens are queued for the offline parent
  when the pairing has the `mailbox` capability. (Catalog reactions are signed
  feed entries and sync through the catalog plane rather than mailbox events.)
- **End-to-end encryption:** each item’s JSON payload is sealed with
  `libsodium crypto_box_seal` to the parent Ed25519 key converted to X25519.
  The node stores only the sealed envelope (`companion/mailbox.json`); it
  cannot read message text/reactions; only the parent’s identity seed can
  decrypt.
- `POST /api/companion/control/poll` returns unacknowledged sealed items;
  `POST /api/companion/control/ack` removes delivered IDs. Items persist across
  node restarts; TTL (`--mailbox-ttl-hours`, default 72) prunes expired items;
  quota (`--mailbox-max-items`, default 500) evicts the oldest item; messages
  and endorsement relay items are deduplicated by content/dedupe keys while
  queued. Unpair clears the mailbox.
- Parent helper:
  ```sh
  scripts/peeria-companion.py heartbeat --node-url http://127.0.0.1:18787
  scripts/peeria-companion.py mailbox --node-url http://127.0.0.1:18787 --ack
  ```
  `mailbox` polls, decrypts sealed payloads with the parent identity seed
  (via libsodium), prints them, and with `--ack` acknowledges delivery.

### Companion hardening and operations (Phase 7.5 M4)

- **Multi-device parent keys:** repeating signed pairing with another
  `ssh_public_key` adds a device key to the same parent identity (up to 16).
  `/api/companion/status` lists each key as
  `{"fingerprint":"<sha256 hex of normalized ssh-ed25519 line>","label":"peeria-parent"}`
  and exposes `limits`. Older single-key `pairing.conf` files load
  transparently.
- **Device revocation:** the parent can revoke a non-last device through the
  signed control API (`POST /api/companion/control/revoke` with
  `fingerprint` or `ssh_public_key`); the node admin can revoke via
  `POST /api/companion/devices/revoke` or the Web UI. Revocation rewrites
  `authorized_keys`, restarts sshd and terminates active sessions.
- **Limits / quotas:** managed sshd `MaxSessions` and idle timeout
  (`--ssh-max-sessions`/`--ssh-idle-timeout`), mirror quota
  (`--mirror-quota-mb`), mailbox TTL/quota (`--mailbox-ttl-hours`/
  `--mailbox-max-items`), and a bounded control-nonce replay cache
  (10-minute window, max 4096 entries).
- **Signed status:** `POST /api/companion/control/status` returns the paired
  parent a status snapshot (devices, limits, mirror, presence, mailbox) over
  the SSH-forwarded control channel without the node API token.
- **Parent helper:** `scripts/peeria-companion.py devices` lists devices and
  `revoke-device --fingerprint HEX` (or `--key PATH` /
  `--ssh-public-key LINE`) revokes one over the signed control channel.
- **Operations:** `docker-compose.companion.yml` is an optional compose
  override (publishes 2222/tcp + 16881/tcp, forces companion mode and disables
  auto-share/backup-all). `scripts/install-peeria-node.sh --companion
  --public-host HOST` writes it alongside the base compose file and opens the
  companion firewall ports. The generated `.env`/`.env.example` include
  `PEERIA_SSH_MAX_SESSIONS`, `PEERIA_SSH_IDLE_TIMEOUT`,
  `PEERIA_MAILBOX_TTL_HOURS`, `PEERIA_MAILBOX_MAX_ITEMS` and
  `PEERIA_MIRROR_QUOTA_MB`.
- DHT assist and mobile parent-app tunnel reuse are implemented (see above);
  the `companion` multi-peer scenario validates both.

### Contact/profile sharing

Contacts can be shared with a user's own contacts through signed catalog
`contact_share` feed entries (design in
[CONTACT_SHARING.md](../CONTACT_SHARING.md)). A share references the subject's
stable `identity_id` and optional signed `profile` entry, plus an optional note
and re-share provenance (`via`). Recipients sync the sharer's feed, resolve the
subject's signed profile/feed from the sharer when needed, see the subject's
signed profile name and explicit trust provenance (`Trusted contact`, `Other
key`, fork warning), and add the contact manually. Re-sharing publishes a new
`contact_share` entry referencing the same original subject/profile entry and is
not an endorsement. `GET /api/contacts/shares`, `/api/contacts` and `/api/state`
expose known feed/direct shares; `POST /api/contacts/share` publishes a feed
share or sends a private signed envelope to selected contacts;
`POST /api/contacts/shares/dismiss` hides a share persistently. The embedded Web
UI People tab provides Share, a feed/private recipient form, Add person,
re-Share and Hide actions, with private shares marked in the list.

### Optional key-file at-rest encryption

By default `p2ppd` stores `identity.seed`, `root.seed` and `device.seed` as
mode-0600 plaintext files in the data directory. Set `seed_key_file` in
`node.conf` (or `--seed-key-file PATH` / `PEERIA_SEED_KEY_FILE=PATH`) to
encrypt them at rest as `*.seed.enc` (mode 0600) using libsodium
XSalsa20-Poly1305 under a 32-byte key derived with domain-separated BLAKE2b
from the key file. The same key also protects sensitive Node operational files
with a distinct domain-separation context: `messages.log` (and rotated
`messages.log.1`), `ai_config.json` (including the device-local provider API
key), `ai_sync_state.json`, `backup_replica_targets.json` (vault tokens),
`worker_controller.json` (worker API tokens/state) and `workers.json` are
written as mode-0600 `PEF1` blobs. The key file must contain at least 16 bytes
(use 32 random bytes) and must live outside the data directory; for systemd
deployments keep it in a root-only file and pass it as a service credential,
for example:

```ini
# /etc/peeria-node/seed.key, mode 0600 root:root
# in the systemd unit:
# LoadCredential=seed_key:/etc/peeria-node/seed.key
# Environment=PEERIA_SEED_KEY_FILE=%d/seed_key
```

Legacy plaintext seed files are encrypted and removed automatically on first
load when the key file is configured, and legacy plaintext sensitive
operational files are encrypted in place on first read. If an encrypted
`*.seed.enc` or `PEF1` file exists but the key file is missing, wrong,
corrupted or unreadable, startup/reads fail closed instead of generating a
replacement identity or silently discarding data. Recovery-bundle export,
own-device recovery shares, root rotation, emergency rotation and encrypted
state snapshot export/import all use the configured key transparently, and the
key file itself is blocked from local Node file-import/message-attachment APIs.
Still plaintext at rest: `state.db`, `catalog.db`, `peeria.log`,
`worker_audit.jsonl`, peer-policy/channel/retention/contact-directory settings,
mailbox metadata, cached content and media collections; full server at-rest/E2E
encryption of those files remains future work. Keep a working encrypted recovery
bundle export before enabling a key file, and store the key separately from
backups and the data directory.

### Multi-device identity, linking, routing, sync & endorsements (Phase 7.6 M1–M4)

`p2ppd` can run as a **primary/root device** or as a **delegated device** sharing
the same stable `identity_id`:

- Primary: existing `<data>/identity.seed` remains the genesis device/anchor
  key; `p2ppd` auto-generates a root-signed `peeria-device-cert-v1` in
  `<data>/device_cert.json`; rotation state lives in `<data>/root.seed` and
  `<data>/root_chain.json`; the root-signed device directory is persisted in
  `<data>/devices.json`. Primary and delegated devices sign catalog feed
  entries and collections with device certificates and carry `root_chain`
  proof; device-signed envelopes carry profile/endorsement/directory/sync
  control payloads.
- Delegated: place a 32-byte Ed25519 `device.seed`, root-signed
  `device_cert.json` and optional `root_chain.json` in `<data>` (no
  `identity.seed`). Startup verifies the certificate and root chain and refuses
  to run if invalid/expired/tampered; delegated devices never hold the root
  key. `/api/state`/`/api/status` expose `identity_pk`/`root_pk`, `root_chain`,
  `device_pk`, `device_cert`, `delegated_device`, `seed_at_rest` and `devices`.
- **Pairing/linking:** primary creates a 10-minute code via
  `POST /api/devices/pair/start`; the new device submits its `device_pk` via
  `POST /api/devices/pair/request` (or `scripts/peeria-device-pair.py request
  --node-url … --code … --data-dir …`); primary approves in Web UI Settings →
  Devices & identity or via `POST /api/devices/pair/approve`. Approved requests
  return the certificate + `root_chain`; the script writes `device.seed`,
  `device_cert.json` and `root_chain.json`.
- **Directory/renewal/revocation/rotation:** root-signed
  `peeria-device-directory-v1` (`->v`, `identity_pk`, `root_pk`, `revision`,
  `issued_at`, `root_chain`, device entries with cert/name/kind/device_pk/
  serial/expiry/revoked, `revoked_serials`, `sig`) is exposed at
  `/api/devices/directory`; renew/revoke/rotate-device-key endpoints update it.
  Web UI shows expiry warnings and pending pairing requests; desktop Profile
  shows the device key and expiry warning.
- **Root rotation:** `/api/identity/root/rotate` creates a new root key and
  dual-signed `peeria-root-rotation-v1` record, persists `root.seed` +
  `root_chain.json`, reissues active device certificates under the new root,
  and updates the primary certificate/directory. Contacts verify root-chain
  proofs in catalog entries/collections/envelopes and `p2pp_chain` in peer handshakes;
  `/api/identity/root/witness` accepts verified `peeria-rotation-witness-v1`
  countersignatures from contacts. `/api/identity/backup` exports the
  passphrase-encrypted `peeria-identity-backup-v1` recovery backup.
- **Companion:** `POST /api/companion/directory` accepts the root-signed parent
  directory (verified to paired parent identity/chain, monotonic revision,
  rollback/conflict rejected); catalog mirror sync drops feed segments and
  collections signed by device certificates revoked in that directory.
  Device-signed control v2 uses headers `X-Peeria-Device-Cert`
  and `X-Peeria-Root-Chain` (optional; chain verified to parent, cert needs
  `control`, canonical `peeria-companion-control-v2`), and revoked devices are
  rejected once the parent directory is loaded. Mailbox items include per-device
  `device_payloads[device_pk]` sealed to each active certificate's X25519
  `enc_pk` in addition to the root-seed `payload`; delegated devices decrypt
  with their device seed (`scripts/peeria-companion.py --device-dir`).
- **Routing/sync (M3):** peers exchange signed `directory` envelopes
  automatically on contact-online and whenever the primary directory changes
  (pair/renew/revoke/rotate/root rotation); contacts verify/cache directories
  in `<data>/contact_directories.json`, expose cached `devices[]` /
  `root_pk` / `directory_revision` on `/api/contacts`, and automatically submit
  rotation witnesses (`witness` envelopes, persisted in `root_witnesses.json`).
  Each device advertises `p2pp_port` in the extension handshake and publishes a
  BEP-46 reachability record keyed by `device_pk`; daemons cache endpoints and
  resolve/reconnect a contact's devices (`p2pp_daemon_connect_device`), and
  `/api/peers/connect` accepts `endpoints`/`device_pk`. Messages fan out by
  recipient `identity_id` to all connected devices with stable message-ID
  deduplication (including direct/outbox/own-sync duplicates). Linked devices
  exchange encrypted chunked state sync sealed to each device certificate's
  X25519 `enc_pk` inside signed `sync` envelopes: profile name, contacts,
  messages, read state, endorsements and profile updates (device-local
  paths/ports/settings excluded); own catalog feed entries sync through the
  catalog protocol under the shared author identity. Delegated/rotated
  devices publish device-signed `profile` envelopes; primary applies delegated
  updates and republishes its profile record, contacts expose the updated
  `profile_name`, and desktop `AppController` signs/applies profile envelopes.
- **Automatic companion updates:** start a primary with
  `--companion-url http://companion:8787` (and optional
  `--companion-api-token`, env `PEERIA_COMPANION_URL`/
  `PEERIA_COMPANION_API_TOKEN`) to upload every rebuilt directory to the paired
  companion automatically. The companion auto-creates/persists
  `companion/parent_witness.json` for the latest parent rotation, returns it in
  the upload response and directory status, and the parent verifies/stores it.
- **Fork warnings:** conflicting/diverging root chains from the same identity
  are rejected while the previously verified directory is kept; evidence is
  persisted in `<data>/fork_warnings.json`, exposed as `fork_warnings` and
  per-contact `fork_warning` in `/api/state`/`/api/status`/`/api/contacts`, and
  shown as a Web UI warning banner/contact badge.
- **Cross-person endorsements (M4):** `peeria-endorsement-v1` tokens use
  content-addressed ids over `peeria-endorsement-sign-v1` canonical bytes with
  claims (`identity_verified`, `name`, `role`, `custom.*`), note, visibility,
  optional expiry, subject root/chain snapshot and root-chain proof; signatures
  may be by the endorser root key or an `endorse`-capable device certificate.
  Withdrawals use `peeria-endorsement-withdrawal-v1` /
  `peeria-endorsement-withdrawal-sign-v1` and are accepted only from the same
  endorser identity. Verified records persist in `<data>/endorsements.json`,
  distribute as signed `endorsement`/`withdrawal` envelopes (deduplicated
  forwarding + raw-token fallback + encrypted own-device sync), and companion
  nodes verify/store relayed items and enqueue non-parent endorsements into the
  sealed offline mailbox. `/api/state`/`/api/contacts`/`/api/endorsements`
  expose `endorsement_count`, `endorsed_by_me`, `unendorsed`,
  `endorsement_summary` (trusted contact count, endorsers, fork warning) and
  `endorsements`; untrusted/Sybil endorsements are visible but excluded from
  the trusted contact count, and forked endorsers are not trusted. The Web UI
  People tab includes the endorsements form/list/withdraw, contact trust
  badges/unendorsed warnings and overview/Profile own summary; the desktop app
  includes endorsement storage/sending/receiving, People Endorse/Withdraw
  dialog + badges and Profile own-endorsement summary.
- Core identity module (`core/include/p2pp/identity.h`, `core/src/identity.c`)
  provides device certs, root rotation/witness chains, recovery backup
  export/import, generic envelope canonicalization and chain verification,
  endorsement/withdrawal canonicalization and verification.
- Tests: `test_device_identity` and `test_endorsement` (C units) and multi-peer scenarios `device`
  (`test_multi_device_identity`: delegated signed catalog post/media/reaction,
  envelopes, pairing/startup/renew/revoke/directory/backup/root
  rotation/witness/restart/chain handshake/rotated-root catalog entry +
  OpenSSL check), `endorse`
  (`test_multi_peer_endorsements`: signed claims, graph-relative trust and
  unendorsed warnings, rotation survival + witnesses, untrusted/Sybil exclusion,
  non-endorser withdrawal rejection, rotated-root withdrawal, device-signed
  endorsement with chain proof, missing `endorse` capability rejection, Web UI
  surface), `sync` (`test_multi_device_sync`: encrypted own-device sync of
  messages/contacts/profile/read state and catalog feed post/reaction entries,
  delegated profile envelopes, automatic directory+witness exchange,
  fan-out/dedupe, multi-endpoint reconnect after phone restart via cached
  endpoint + directory renewal, and conflicting root-chain fork warning + Web
  UI banner), `mirror` (catalog parent-only mirroring/pin/unpin plus directory
  upload/revocation/rollback and automatic companion directory update +
  rotation witness collection), and `mailbox` (per-device payload decryption,
  device-signed control v2 accept/replay/revoke, and sealed endorsement mailbox
  relay).

## Multi-peer test harness

For repeatable multi-peer scenarios (feed posts, media auto-fetch, reactions,
re-shares, embedded messages, restart/offline queueing), use the headless
multi-peer testbed in [`tests/multi_peer/`](../tests/multi_peer/README.md):

```sh
# Run every scenario (also part of ctest as test_multi_peer; SSH scenarios
# also run as test_companion_* / test_parent_mirror when sshd is available)
./scripts/run-multi-peer-tests.sh

# Focused debugging run, keeping node data dirs and logs
./scripts/run-multi-peer-tests.sh --scenario social --keep

# SSH companion/NAT scenario (needs openssh-server/sshd + ssh client)
./scripts/run-multi-peer-tests.sh --scenario companion --keep

# Companion hardening scenario (multi-device keys, sshd limits, revocation)
./scripts/run-multi-peer-tests.sh --scenario hardening --keep
```

It starts several isolated `p2ppd` nodes on unique ports/data directories and
drives them solely through the HTTP API; roles map to parent, companion node,
contacts, delegated device and an unconnected observer. The `device` scenario
tests delegated-device signed catalog posts/media/reactions and envelopes,
pairing, renewal/revocation, directory, backup export, root rotation/witness
and rotated catalog content (`test_multi_device_identity`). The `companion` scenario tests
managed sshd startup, delegated signed pairing, no-open-relay restrictions,
parent reverse tunnel forwarding, catalog post/collection/reaction traffic
through the tunnel, and unpair revocation. The `mirror` scenario tests catalog
parent-only feed/collection mirroring, tampered manifest rejection,
companion-mode restrictions, non-parent non-retention, restart persistence,
selective/all unpin eviction and directory/revocation/rotation-witness updates
(`test_parent_mirror` when OpenSSH is available). The `mailbox` scenario tests
SSH-forwarded signed control requests, heartbeat/presence,
replay/timestamp/identity rejection, sealed mailbox message/endorsement relay
with parent-side libsodium decryption, dedupe/quota/acks, restart persistence
and unpair clearing (`test_companion_mailbox`). The `hardening` scenario tests
multi-device pairings, sshd `MaxSessions`/idle config, signed
control status/fingerprint revocation, admin API revocation, last-device
rejection, session termination on revoke and unpair cleanup
(`test_companion_hardening`).

## Testing with the desktop app

1. Start Peeria Node on the VM/container and open the Web UI to copy its
   public key from the Overview page (or `GET /api/status`).
2. On the desktop, add that public key as a contact (People → Add person).
3. Copy the desktop's public key from Profile → Public key; add it to the node
   (Web UI → People, or `POST /api/contacts`).
4. Put files in the node's `/shared` folder (auto-share) or share a folder from
   the Web UI Catalog tab; signed catalog collections and feed posts are
   announced to contacts and appear in the desktop Feed with inline previews.
5. Messages sent from the desktop appear in the node's Messages tab (and are
   written to `/data/messages.log`); messages sent from the Web UI are queued
   and delivered to the desktop contact. Use the Attach button in Feed/Messages
   (or `media` in the JSON API) to embed media; the media is published as a
   signed catalog collection and rendered inside the post or message on the
   recipient's side.

Make sure peer TCP/DHT UDP ports (`6881` by default) are reachable from the
desktop — on the same LAN discovery works via multicast; across the internet
forward the ports on the VM/router or use a VPN. On IPv6-capable hosts the same
TCP/UDP ports listen on IPv6 too and peers can connect to `[ipv6]:port`
endpoints directly; configure additional public IPv4/IPv6 or tunnel endpoints
with `--advertise-addrs` so they are included in the signed BEP-46 identity
record.
