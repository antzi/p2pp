# Peeria Node (`p2ppd`)

Peeria Node is the headless server edition of Peeria: the same C core daemon
(`libp2pp`) wrapped with a small configuration layer, a JSON HTTP API and an
embedded dark-themed Web UI. It runs without Qt and is designed for a VPS,
NAS, Raspberry Pi or a Docker container.

> **Your people. Your media. Your network — nobody else's.**

## What it does

- Participates in the BitTorrent DHT and LAN discovery with a persistent
  Ed25519 identity in `~/.peeria` (or `/data` in Docker).
- Runs as a **personal backup / seed node**: auto-shares files from a folder,
  can mirror everything contacts share (`backup-all` mode), persists downloads
  and resumes seeding on restart.
- Keeps contacts, auto-download settings, profile name, published profile
  magnet and the full auto-share state across restarts.
- **Social feed of posts, not a file list:** text posts, images, videos, audio
  and other files are shared as posts. Images render inline with click-to-zoom
  and wheel zoom controls; videos play inline; audio has player controls; text
  shares appear as readable posts.
- **Independent media with embedded references:** media files are seeded as
  their own torrents and referenced from a small post descriptor
  (`peeria-post-*.json`). Contacts fetch descriptors automatically and cache the
  referenced media so previews/playback work in their feed. Chat messages can
  embed the same media elements (shared independently) and render inside the
  message bubble for the recipient.
- Stores a local message log (`messages.log`) of incoming and outgoing chat
  messages (including structured media messages) so you can test messaging with
  the desktop app headlessly.
- Serves a local **Web UI** at `http://127.0.0.1:8787/` and a JSON API for
  scripting/automation.

## One-command VM install (recommended)

From a clone of the repository on an Ubuntu/Debian server run:

```sh
./scripts/install-peeria-node.sh
```

The script uses `sudo` to install Docker/Compose and dependencies, writes
`/opt/peeria-node/docker-compose.yml`, `/opt/peeria-node/.env.example` and a
mode-600 `/opt/peeria-node/.env` with a generated API token, builds the image
from source, opens UFW/firewalld ports when active, starts the container and
waits for `/api/health`. Run `./scripts/install-peeria-node.sh --help` for
options, or `--pull` to use the published Docker Hub image instead of building.
See [../scripts/README.md](../scripts/README.md) for full details.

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
```

Open `http://<vm-ip>:8787/` (or use an SSH tunnel
`ssh -L 8787:127.0.0.1:8787 user@vm` and keep the port bound to localhost).
If an API token is configured, the Web UI prompts for it on first load.

Data lives in the `peeria-data` volume (`/data` in the container):
`identity.seed`, `state.db`, `profile_name`, `profile.dat`, `autoshare.conf`,
`messages.log`, `peeria.log` and `backup_all`. Mount `/shared` with the files
you want the node to seed.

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
--auto-share DIR        Share and seed every file in DIR
--recursive             Include sub-folders for --auto-share
--backup-all            Auto-download everything shared by contacts
--publish-profile       Publish the profile on startup
--upnp / --no-upnp      Enable or disable UPnP discovery (default: disabled)
--log-level LEVEL       trace, debug, info, warn, error, fatal
--token TOKEN           Require this API token for /api/* requests
--config FILE           Config file (default: <data-dir>/node.conf)
--version / --help
```

Every option has an environment equivalent with a `PEERIA_` prefix:
`PEERIA_DATA_DIR`, `PEERIA_LISTEN_PORT`, `PEERIA_DHT_PORT`, `PEERIA_HTTP_BIND`,
`PEERIA_HTTP_PORT`, `PEERIA_NAME`, `PEERIA_AUTO_SHARE`,
`PEERIA_AUTO_SHARE_RECURSIVE`, `PEERIA_BACKUP_ALL`, `PEERIA_PUBLISH_PROFILE`,
`PEERIA_UPNP`, `PEERIA_LOG_LEVEL`, `PEERIA_API_TOKEN`.

Config file format is `key=value` per line (`#` comments), e.g.:

```ini
listen_port=6881
dht_port=6881
http_bind=0.0.0.0
http_port=8787
name=My Peeria Node
backup_all=true
auto_share=/shared
auto_share_recursive=true
```

CLI flags override environment variables, which override the config file.

## HTTP API

All responses are JSON. If `PEERIA_API_TOKEN` / `--token` is set, requests to
`/api/*` (except `/api/health`) must include `X-Peeria-Token: <token>`,
`Authorization: Bearer <token>`, or `?token=<token>`.

| Method | Path | Body / Query | Description |
|---|---|---|---|
| GET | `/` | — | Embedded Web UI |
| GET | `/api/health` | — | Health check (`{"ok":true}`) |
| GET | `/api/state` | — | Full snapshot: identity, profile, network, torrents, contacts, posts (feed), messages, activity |
| GET | `/api/status` | — | Snapshot without messages/activity |
| GET | `/api/torrents` | — | Active downloads and seeds (includes `is_post` for descriptor torrents) |
| GET | `/api/contacts` | — | Contacts with auto-download flags |
| GET | `/api/feed` | — | Feed posts with author, text and embedded media (availability/progress) |
| GET | `/api/files` | — | Files available in the auto-share folder (for the post composer) |
| GET | `/api/media/<infohash>` | optional `Range` header | Streams a locally seeded media file (`Content-Type` by extension; supports Range for video seeking). If API token auth is on, use `?token=<token>` in `<img>`/`<video>` URLs. |
| GET | `/api/messages` | `?peer=<hex>` | Local message log with parsed `text` and embedded `media` (optionally filtered) |
| GET | `/api/activity` | — | Recent activity events |
| POST | `/api/contacts` | `{"pk":"<hex64>","name":"…","auto_download":true}` | Add or update a contact |
| POST | `/api/contacts/remove` | `{"pk":"<hex64>"}` | Remove a contact |
| POST | `/api/contacts/auto-download` | `{"pk":"<hex64>","enabled":true}` | Toggle per-contact auto-download |
| POST | `/api/posts` | `{"text":"…","media":[{"path":"/shared/photo.jpg","name":"…"}]}` | Create a feed post: each media file is seeded independently, then embedded in a post descriptor |
| POST | `/api/messages` | `{"peer":"<hex64>","text":"…","media":[{"path":"/shared/photo.jpg"}]}` | Send a chat message; `media` is optional and gets seeded independently and embedded in the message |
| POST | `/api/download` | `{"magnet":"…"}`, or `{"infohash":"<hex40>","name":"…","sender_pk":"<hex64>"}` | Add a download (from a contact when `sender_pk` is given) |
| POST | `/api/torrents/remove` | `{"infohash":"<hex40>","delete_file":false}` | Stop seeding/downloading a torrent |
| POST | `/api/share` | `{"path":"/shared/file","name":"…"}` | Share a raw file torrent directly (legacy/file sharing; use `/api/posts` for feed posts) |
| POST | `/api/profile` | `{"name":"…","publish":true}` | Set display name and/or publish the profile |
| POST | `/api/settings` | `{"auto_share_enabled":true,"auto_share_folder":"/shared","auto_share_recursive":true}` or `{"backup_all":true}` | Update auto-share folder or backup mode |

### Feed posts and embedded media

A post is a small JSON descriptor torrent named `peeria-post-<id>.json` that
holds the author, timestamp, post text, and a list of embedded media elements.
Each media element is a **separate torrent** seeded independently; the post
descriptor only contains references:

```json
{
  "v": 1, "type": "post", "id": "…", "author": "<pk hex>", "ts": 1797559999,
  "text": "Check out this photo",
  "media": [
    {"infohash":"<40 hex>","name":"photo.jpg","size":6302,"mime":"image/jpeg","kind":"image"}
  ]
}
```

- Peers automatically fetch descriptors for announced posts (no need to
  enable auto-download for the whole contact) and then fetch referenced media
  so thumbnails, videos and audio can be previewed inline.
- Standalone file shares (like files from an auto-share folder) that are not
  embedded in a post are also shown as posts: text files render as text posts,
  images/videos/audio render with previews/players, and other files show as
  attachment cards.
- Chat messages with `media` use a structured payload
  (`{"peeria_message":1,"text":"…","media":[…]}`); recipients auto-fetch the
  referenced media and render it inside the message bubble, and the media is
  also seeded in the transfer list.

```sh
# Create a post with text and an image on the server (path inside the container)
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"text":"Check out this photo","media":[{"path":"/shared/photo.jpg","name":"photo.jpg"}]}' \
  http://127.0.0.1:8787/api/posts

# Send a message embedding an image (shared independently as its own torrent)
curl -s -X POST -H "X-Peeria-Token: $TOKEN" -H 'Content-Type: application/json' \
  -d '{"peer":"<contact-hex64>","text":"Look at this","media":[{"path":"/shared/photo.jpg"}]}' \
  http://127.0.0.1:8787/api/messages
```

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

## Multi-peer test harness

For repeatable multi-peer scenarios (feed posts, media auto-fetch, reactions,
re-shares, embedded messages, restart/offline queueing), use the headless
multi-peer testbed in [`tests/multi_peer/`](../tests/multi_peer/README.md):

```sh
# Run every scenario (also part of ctest as test_multi_peer)
./scripts/run-multi-peer-tests.sh

# Focused debugging run, keeping node data dirs and logs
./scripts/run-multi-peer-tests.sh --scenario social --keep
```

It starts several isolated `p2ppd` nodes on unique ports/data directories and
drives them solely through the HTTP API; roles map to parent, companion node,
contacts and an unconnected observer. This harness is the foundation for the
Phase 7.5 companion-node SSH-gateway/NAT tests.

## Testing with the desktop app

1. Start Peeria Node on the VM/container and open the Web UI to copy its
   public key from the Overview page (or `GET /api/status`).
2. On the desktop, add that public key as a contact (People → Add person).
3. Copy the desktop's public key from Profile → Public key; add it to the node
   (Web UI → People, or `POST /api/contacts`).
4. Put files in the node's `/shared` folder (auto-share) or use the Feed tab
   to compose a post with text and attached media files; they are announced to
   contacts and appear as posts with inline previews in the desktop Feed.
5. Messages sent from the desktop appear in the node's Messages tab (and are
   written to `/data/messages.log`); messages sent from the Web UI are queued
   and delivered to the desktop contact. Use the Attach button in Feed/Messages
   (or `media` in the JSON API) to embed media; the media torrent is shared
   independently and rendered inside the post or message on the recipient's
   side.

Make sure peer TCP/DHT UDP ports (`6881` by default) are reachable from the
desktop — on the same LAN discovery works via multicast; across the internet
forward the ports on the VM/router or use a VPN.
