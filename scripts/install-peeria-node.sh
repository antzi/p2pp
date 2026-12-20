#!/usr/bin/env bash
#
# Peeria Node installer for a Linux server (Ubuntu/Debian).
#
# Installs dependencies (Docker Engine + Compose v2), creates a deployment
# directory with docker-compose.yml, .env.example and .env, builds the
# application container from this repository (or pulls the Docker Hub image),
# starts it, and opens the local firewall (UFW / firewalld) when active.
#
# Usage:
#   ./scripts/install-peeria-node.sh [options]
#
# For a brand-new VM/server reached as root with a password, pass
# --harden-ssh --ssh-key-file <your-public-key> (and optionally --deploy-user):
# the preparatory user/SSH hardening then runs as the very first installation
# step, before apt/dependencies/container setup. See scripts/harden-peeria-vps.sh
# and scripts/README.md.
#
# Run directly as root when logged in as root (without sudo), or as a normal
# user with sudo available (sudo is invoked conditionally when needed).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEFAULT_REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

# External environment overrides (captured before an existing .env is loaded).
EXT_IMAGE="${PEERIA_IMAGE:-}"
EXT_NAME="${PEERIA_NAME:-}"
EXT_TOKEN="${PEERIA_API_TOKEN:-}"
EXT_HTTP_PORT="${PEERIA_HTTP_PORT:-}"
EXT_HTTP_BIND="${PEERIA_HTTP_BIND:-}"
EXT_LISTEN_PORT="${PEERIA_LISTEN_PORT:-}"
EXT_DHT_PORT="${PEERIA_DHT_PORT:-}"
EXT_BACKUP_ALL="${PEERIA_BACKUP_ALL:-}"
EXT_RECURSIVE="${PEERIA_AUTO_SHARE_RECURSIVE:-}"
EXT_INSTALL_DIR="${PEERIA_INSTALL_DIR:-}"
EXT_COMPANION="${PEERIA_COMPANION:-}"
EXT_PUBLIC_HOST="${PEERIA_PUBLIC_HOST:-}"
EXT_SSH_PORT="${PEERIA_SSH_PORT:-}"
EXT_TUNNEL_PORT="${PEERIA_TUNNEL_PORT:-}"
EXT_HARDEN_SSH="${PEERIA_HARDEN_SSH:-}"
EXT_DEPLOY_USER="${PEERIA_DEPLOY_USER:-}"
EXT_HARDEN_KEY_FILE="${PEERIA_SSH_KEY_FILE:-}"

# CLI overrides (empty/unset = not given).
OPT_DIR=""
OPT_NAME=""
OPT_TOKEN=""
OPT_HTTP_PORT=""
OPT_HTTP_BIND=""
OPT_LISTEN_PORT=""
OPT_DHT_PORT=""
OPT_IMAGE=""
OPT_SOURCE=""
OPT_PULL=0
OPT_FIREWALL=1
OPT_BACKUP_ALL=""
OPT_COMPANION=""
OPT_PUBLIC_HOST=""
OPT_SSH_PORT=""
OPT_TUNNEL_PORT=""
OPT_HARDEN_SSH=""
OPT_DEPLOY_USER=""
OPT_SSH_KEY_FILES=()

usage() {
    cat <<EOF
Peeria Node installer

Usage: $0 [options]

Run directly as root when logged in as root (do not prefix with sudo), or as a
normal user with sudo available (for example: sudo $0 ...).

Options:
  --dir DIR            Installation directory (default: /opt/peeria-node)
  --name NAME          Node display/profile name (default: "Peeria Node (<host>)")
  --token TOKEN        API token (default: generate a random token on first run)
  --http-port PORT     Web UI / API host port (default: 8787)
  --http-bind ADDR     Web UI / API bind address inside container (default: 0.0.0.0)
  --listen-port PORT   BitTorrent TCP listen port (default: 6881)
  --dht-port PORT      DHT UDP port (default: 6881)
  --image IMAGE        Container image tag (default: antzi/peeria-node:latest)
  --source DIR         Repository source directory for building (default: parent of script)
  --pull               Pull the image from a registry instead of building from source
  --build              Build the image from source (default when Dockerfile exists)
  --no-firewall        Do not modify UFW/firewalld rules
  --no-backup-all      Disable automatic backup-all mirroring mode
  --companion          Enable companion SSH gateway (parent tunnel + control channel)
  --no-companion       Disable companion SSH gateway (default)
  --public-host HOST   Public host/IP advertised for companion SSH/tunnel
  --ssh-port PORT      Companion SSH gateway port (default: 2222)
  --tunnel-port PORT   Companion parent reverse-tunnel port (default: 16881)
  --harden-ssh         FIRST STEP: run preparatory VPS hardening (regular sudo
                       user, key-only SSH, no root/password login) before
                       installing anything. Keep the current session open
                       until key login is verified.
  --deploy-user NAME   Regular sudo user for --harden-ssh (default: deploy)
  --ssh-key-file PATH  SSH public key file to authorize for --harden-ssh
                       (repeatable; default: /root/.ssh/authorized_keys)
  -h, --help           Show this help

Environment variables:
  PEERIA_INSTALL_DIR, PEERIA_IMAGE, PEERIA_NAME, PEERIA_API_TOKEN,
  PEERIA_HTTP_PORT, PEERIA_HTTP_BIND, PEERIA_LISTEN_PORT, PEERIA_DHT_PORT,
  PEERIA_BACKUP_ALL, PEERIA_AUTO_SHARE_RECURSIVE, PEERIA_COMPANION,
  PEERIA_PUBLIC_HOST, PEERIA_SSH_PORT, PEERIA_TUNNEL_PORT,
  PEERIA_HARDEN_SSH, PEERIA_DEPLOY_USER, PEERIA_SSH_KEY_FILE
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --dir) OPT_DIR="${2:?--dir requires a value}"; shift 2 ;;
        --dir=*) OPT_DIR="${1#*=}"; shift ;;
        --name) OPT_NAME="${2:?--name requires a value}"; shift 2 ;;
        --name=*) OPT_NAME="${1#*=}"; shift ;;
        --token) OPT_TOKEN="${2:?--token requires a value}"; shift 2 ;;
        --token=*) OPT_TOKEN="${1#*=}"; shift ;;
        --http-port) OPT_HTTP_PORT="${2:?--http-port requires a value}"; shift 2 ;;
        --http-port=*) OPT_HTTP_PORT="${1#*=}"; shift ;;
        --http-bind) OPT_HTTP_BIND="${2:?--http-bind requires a value}"; shift 2 ;;
        --http-bind=*) OPT_HTTP_BIND="${1#*=}"; shift ;;
        --listen-port) OPT_LISTEN_PORT="${2:?--listen-port requires a value}"; shift 2 ;;
        --listen-port=*) OPT_LISTEN_PORT="${1#*=}"; shift ;;
        --dht-port) OPT_DHT_PORT="${2:?--dht-port requires a value}"; shift 2 ;;
        --dht-port=*) OPT_DHT_PORT="${1#*=}"; shift ;;
        --image) OPT_IMAGE="${2:?--image requires a value}"; shift 2 ;;
        --image=*) OPT_IMAGE="${1#*=}"; shift ;;
        --source) OPT_SOURCE="${2:?--source requires a value}"; shift 2 ;;
        --source=*) OPT_SOURCE="${1#*=}"; shift ;;
        --pull) OPT_PULL=1; shift ;;
        --build) OPT_PULL=0; shift ;;
        --no-firewall) OPT_FIREWALL=0; shift ;;
        --no-backup-all) OPT_BACKUP_ALL=0; shift ;;
        --companion) OPT_COMPANION=1; shift ;;
        --no-companion) OPT_COMPANION=0; shift ;;
        --public-host) OPT_PUBLIC_HOST="${2:?--public-host requires a value}"; shift 2 ;;
        --public-host=*) OPT_PUBLIC_HOST="${1#*=}"; shift ;;
        --ssh-port) OPT_SSH_PORT="${2:?--ssh-port requires a value}"; shift 2 ;;
        --ssh-port=*) OPT_SSH_PORT="${1#*=}"; shift ;;
        --tunnel-port) OPT_TUNNEL_PORT="${2:?--tunnel-port requires a value}"; shift 2 ;;
        --tunnel-port=*) OPT_TUNNEL_PORT="${1#*=}"; shift ;;
        --harden-ssh) OPT_HARDEN_SSH=1; shift ;;
        --deploy-user) OPT_DEPLOY_USER="${2:?--deploy-user requires a value}"; shift 2 ;;
        --deploy-user=*) OPT_DEPLOY_USER="${1#*=}"; shift ;;
        --ssh-key-file) OPT_SSH_KEY_FILES+=("${2:?--ssh-key-file requires a value}"); shift 2 ;;
        --ssh-key-file=*) OPT_SSH_KEY_FILES+=("${1#*=}"); shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

INSTALL_DIR="${OPT_DIR:-${EXT_INSTALL_DIR:-/opt/peeria-node}}"
REPO_ROOT="${OPT_SOURCE:-$DEFAULT_REPO_ROOT}"
IMAGE="antzi/peeria-node:latest"
NODE_NAME=""
API_TOKEN=""
HTTP_PORT="8787"
HTTP_BIND="0.0.0.0"
LISTEN_PORT="6881"
DHT_PORT="6881"
BACKUP_ALL="1"
AUTO_SHARE="/shared"
AUTO_SHARE_RECURSIVE="1"
COMPANION="0"
PUBLIC_HOST=""
SSH_PORT="2222"
TUNNEL_PORT="16881"

# Load persisted deployment settings from an existing installation.
ENV_FILE="$INSTALL_DIR/.env"
if [ -f "$ENV_FILE" ]; then
    set -a
    # shellcheck disable=SC1090
    . "$ENV_FILE"
    set +a
    IMAGE="${PEERIA_IMAGE:-$IMAGE}"
    NODE_NAME="${PEERIA_NAME:-$NODE_NAME}"
    API_TOKEN="${PEERIA_API_TOKEN:-$API_TOKEN}"
    HTTP_PORT="${PEERIA_HTTP_PORT:-$HTTP_PORT}"
    HTTP_BIND="${PEERIA_HTTP_BIND:-$HTTP_BIND}"
    LISTEN_PORT="${PEERIA_LISTEN_PORT:-$LISTEN_PORT}"
    DHT_PORT="${PEERIA_DHT_PORT:-$DHT_PORT}"
    BACKUP_ALL="${PEERIA_BACKUP_ALL:-$BACKUP_ALL}"
    AUTO_SHARE_RECURSIVE="${PEERIA_AUTO_SHARE_RECURSIVE:-$AUTO_SHARE_RECURSIVE}"
    COMPANION="${PEERIA_COMPANION:-$COMPANION}"
    PUBLIC_HOST="${PEERIA_PUBLIC_HOST:-$PUBLIC_HOST}"
    SSH_PORT="${PEERIA_SSH_PORT:-$SSH_PORT}"
    TUNNEL_PORT="${PEERIA_TUNNEL_PORT:-$TUNNEL_PORT}"
fi

# Environment variables override the persisted file.
[ -n "$EXT_IMAGE" ] && IMAGE="$EXT_IMAGE"
[ -n "$EXT_NAME" ] && NODE_NAME="$EXT_NAME"
[ -n "$EXT_TOKEN" ] && API_TOKEN="$EXT_TOKEN"
[ -n "$EXT_HTTP_PORT" ] && HTTP_PORT="$EXT_HTTP_PORT"
[ -n "$EXT_HTTP_BIND" ] && HTTP_BIND="$EXT_HTTP_BIND"
[ -n "$EXT_LISTEN_PORT" ] && LISTEN_PORT="$EXT_LISTEN_PORT"
[ -n "$EXT_DHT_PORT" ] && DHT_PORT="$EXT_DHT_PORT"
[ -n "$EXT_BACKUP_ALL" ] && BACKUP_ALL="$EXT_BACKUP_ALL"
[ -n "$EXT_RECURSIVE" ] && AUTO_SHARE_RECURSIVE="$EXT_RECURSIVE"
[ -n "$EXT_COMPANION" ] && COMPANION="$EXT_COMPANION"
[ -n "$EXT_PUBLIC_HOST" ] && PUBLIC_HOST="$EXT_PUBLIC_HOST"
[ -n "$EXT_SSH_PORT" ] && SSH_PORT="$EXT_SSH_PORT"
[ -n "$EXT_TUNNEL_PORT" ] && TUNNEL_PORT="$EXT_TUNNEL_PORT"

# Command-line options have the highest precedence.
[ -n "$OPT_IMAGE" ] && IMAGE="$OPT_IMAGE"
[ -n "$OPT_NAME" ] && NODE_NAME="$OPT_NAME"
[ -n "$OPT_TOKEN" ] && API_TOKEN="$OPT_TOKEN"
[ -n "$OPT_HTTP_PORT" ] && HTTP_PORT="$OPT_HTTP_PORT"
[ -n "$OPT_HTTP_BIND" ] && HTTP_BIND="$OPT_HTTP_BIND"
[ -n "$OPT_LISTEN_PORT" ] && LISTEN_PORT="$OPT_LISTEN_PORT"
[ -n "$OPT_DHT_PORT" ] && DHT_PORT="$OPT_DHT_PORT"
[ -n "$OPT_BACKUP_ALL" ] && BACKUP_ALL="$OPT_BACKUP_ALL"
[ -n "$OPT_COMPANION" ] && COMPANION="$OPT_COMPANION"
[ -n "$OPT_PUBLIC_HOST" ] && PUBLIC_HOST="$OPT_PUBLIC_HOST"
[ -n "$OPT_SSH_PORT" ] && SSH_PORT="$OPT_SSH_PORT"
[ -n "$OPT_TUNNEL_PORT" ] && TUNNEL_PORT="$OPT_TUNNEL_PORT"

# Preparatory VPS hardening settings (disabled unless explicitly requested).
HARDEN_SSH="0"
case "${EXT_HARDEN_SSH,,}" in
    1|true|yes|on) HARDEN_SSH="1" ;;
esac
if [ -n "$OPT_HARDEN_SSH" ]; then
    HARDEN_SSH="$OPT_HARDEN_SSH"
fi
DEPLOY_USER="${EXT_DEPLOY_USER:-deploy}"
[ -n "$OPT_DEPLOY_USER" ] && DEPLOY_USER="$OPT_DEPLOY_USER"
if [ "${#OPT_SSH_KEY_FILES[@]}" -gt 0 ]; then
    HARDEN_KEY_FILES=("${OPT_SSH_KEY_FILES[@]}")
elif [ -n "$EXT_HARDEN_KEY_FILE" ]; then
    HARDEN_KEY_FILES=("$EXT_HARDEN_KEY_FILE")
else
    HARDEN_KEY_FILES=()
fi

# ----------------------------------------------------------- privilege utils --
if [ "$(id -u)" -eq 0 ]; then
    SUDO=()
    TARGET_USER="${SUDO_USER:-root}"
else
    if ! command -v sudo >/dev/null 2>&1; then
        echo "Error: sudo is required to run this installer as a non-root user." >&2
        exit 1
    fi
    SUDO=(sudo)
    TARGET_USER="$(id -un)"
fi
TARGET_GROUP="$(id -gn "$TARGET_USER" 2>/dev/null || id -gn)"

run_root() {
    if [ "${#SUDO[@]}" -gt 0 ]; then
        "${SUDO[@]}" "$@"
    else
        "$@"
    fi
}

harden_vps_if_requested() {
    if [ "$HARDEN_SSH" != "1" ]; then
        return 0
    fi
    local helper="$SCRIPT_DIR/harden-peeria-vps.sh"
    if [ ! -f "$helper" ]; then
        echo "Error: --harden-ssh requires $helper" >&2
        exit 1
    fi
    echo "==> Step 1: preparatory VPS hardening (user '$DEPLOY_USER', key-only SSH)"
    local args=(--user "$DEPLOY_USER")
    if [ "${#HARDEN_KEY_FILES[@]}" -gt 0 ]; then
        local key_file
        for key_file in "${HARDEN_KEY_FILES[@]}"; do
            args+=(--ssh-key-file "$key_file")
        done
    fi
    run_root bash "$helper" "${args[@]}"
    echo "    Hardening applied before installation. Keep this session open until"
    echo "    you verify 'ssh -i <key> $DEPLOY_USER@<host>' and 'sudo whoami'."
}

have_docker_access() {
    command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1
}

docker_cmd() {
    if have_docker_access; then
        docker "$@"
    else
        run_root docker "$@"
    fi
}

TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/peeria-install.XXXXXX")"
cleanup() { rm -rf "$TMPDIR_WORK"; }
trap cleanup EXIT

# ------------------------------------------------------------ validation ----
validate_port() {
    local name="$1" value="$2"
    case "$value" in
        ''|*[!0-9]*) echo "Error: $name must be a number: $value" >&2; exit 1 ;;
    esac
    if [ "$value" -lt 1 ] || [ "$value" -gt 65535 ]; then
        echo "Error: $name out of range: $value" >&2
        exit 1
    fi
}
validate_port "http port" "$HTTP_PORT"
validate_port "listen port" "$LISTEN_PORT"
validate_port "dht port" "$DHT_PORT"
validate_port "ssh port" "$SSH_PORT"
validate_port "tunnel port" "$TUNNEL_PORT"
if [ "$COMPANION" = "1" ] || [ "$COMPANION" = "true" ]; then
    COMPANION="1"
    if [ -z "$PUBLIC_HOST" ]; then
        PUBLIC_HOST="$(hostname -I 2>/dev/null | awk '{print $1}')"
    fi
    if [ -z "$PUBLIC_HOST" ]; then
        echo "Error: --companion requires --public-host HOST (or PEERIA_PUBLIC_HOST)." >&2
        exit 1
    fi
    if [ "$SSH_PORT" = "$HTTP_PORT" ] || [ "$SSH_PORT" = "$LISTEN_PORT" ] || \
       [ "$TUNNEL_PORT" = "$HTTP_PORT" ] || [ "$TUNNEL_PORT" = "$LISTEN_PORT" ] || \
       [ "$SSH_PORT" = "$TUNNEL_PORT" ]; then
        echo "Error: companion ssh/tunnel ports conflict with web/listen ports." >&2
        exit 1
    fi
else
    COMPANION="0"
fi

# Hardening is the first privileged/installation step when requested.
harden_vps_if_requested

DO_BUILD=1
if [ "$OPT_PULL" -eq 1 ]; then
    DO_BUILD=0
elif [ ! -f "$REPO_ROOT/Dockerfile" ]; then
    echo "==> Dockerfile not found in $REPO_ROOT; will pull $IMAGE instead of building."
    DO_BUILD=0
fi

# ---------------------------------------------------------- install packages --
install_dependencies() {
    if ! command -v apt-get >/dev/null 2>&1; then
        echo "Error: this installer currently supports Debian/Ubuntu (apt-get) systems." >&2
        exit 1
    fi
    echo "==> Installing system dependencies (sudo apt-get)..."
    run_root apt-get update -y
    run_root apt-get install -y --no-install-recommends \
        ca-certificates curl openssl

    if ! command -v docker >/dev/null 2>&1; then
        echo "==> Installing Docker Engine..."
        if ! run_root apt-get install -y --no-install-recommends docker.io; then
            echo "Error: failed to install docker.io. Install Docker Engine and retry." >&2
            exit 1
        fi
    fi
    if command -v systemctl >/dev/null 2>&1; then
        run_root systemctl enable --now docker >/dev/null 2>&1 || true
    fi
    # Ensure the daemon is reachable before continuing.
    for _ in $(seq 1 20); do
        if have_docker_access || run_root docker info >/dev/null 2>&1; then
            break
        fi
        sleep 0.5
    done

    if ! docker_cmd compose version >/dev/null 2>&1; then
        echo "==> Installing Docker Compose v2 plugin..."
        for pkg in docker-compose-v2 docker-compose-plugin; do
            if run_root apt-get install -y --no-install-recommends "$pkg" >/dev/null 2>&1; then
                break
            fi
        done
    fi
    if ! docker_cmd compose version >/dev/null 2>&1; then
        echo "Error: Docker Compose v2 ('docker compose') is not available." >&2
        echo "Install docker-compose-v2 (Ubuntu) or docker-compose-plugin (Docker repo) and retry." >&2
        exit 1
    fi

    if [ "$(id -u)" -ne 0 ] && id -u "$TARGET_USER" >/dev/null 2>&1; then
        if ! id -nG "$TARGET_USER" | tr ' ' '\n' | grep -qx docker; then
            run_root usermod -aG docker "$TARGET_USER" >/dev/null 2>&1 || true
            echo "    Added $TARGET_USER to the docker group (log out/in to run docker without sudo)."
        fi
    fi
}

install_dependencies

# --------------------------------------------- prepare install directory ----
echo "==> Preparing $INSTALL_DIR"
run_root install -d -o "$TARGET_USER" -g "$TARGET_GROUP" -m 0755 "$INSTALL_DIR"
run_root install -d -o "$TARGET_USER" -g "$TARGET_GROUP" -m 0755 "$INSTALL_DIR/shared"
run_root chmod a+rX "$INSTALL_DIR/shared" || true

# ------------------------------------------------------ env/config generation --
if [ -z "$API_TOKEN" ]; then
    API_TOKEN="$(openssl rand -hex 24)"
fi
if [ -z "$NODE_NAME" ]; then
    HOST_SHORT="$(hostname -s 2>/dev/null || hostname 2>/dev/null || echo peeria)"
    NODE_NAME="Peeria Node ($HOST_SHORT)"
fi

cat > "$TMPDIR_WORK/env.example" <<'EOF'
# Peeria Node example configuration.
# Copy this file to .env and adjust values, then run:
#   sudo docker compose up -d
#
# Container image to run. The public image is published on Docker Hub:
#   antzi/peeria-node:latest
# Use a version tag (e.g. antzi/peeria-node:0.1.0) for reproducible deploys.
PEERIA_IMAGE=antzi/peeria-node:latest

# Display/profile name shown to contacts.
PEERIA_NAME=Peeria Node

# Web UI / JSON API port. Exposed on the host and inside the container.
PEERIA_HTTP_PORT=8787
# Bind address inside the container (0.0.0.0 makes the Web UI reachable).
PEERIA_HTTP_BIND=0.0.0.0

# BitTorrent peer wire (TCP) and DHT (UDP) ports.
# Forward the same ports on your router/cloud firewall.
PEERIA_LISTEN_PORT=6881
PEERIA_DHT_PORT=6881

# Backup node mode: automatically download and seed everything contacts share.
PEERIA_BACKUP_ALL=1

# Auto-share every file placed in the mounted ./shared folder.
# Inside the container the folder is mounted at /shared.
PEERIA_AUTO_SHARE=/shared
PEERIA_AUTO_SHARE_RECURSIVE=1

# Optional API token; when set, the Web UI and /api/* require it.
# Leave empty for no token (not recommended on a public VM).
PEERIA_API_TOKEN=

# Optional companion SSH gateway (enable with --companion; see docker-compose.companion.yml).
PEERIA_COMPANION=0
PEERIA_PUBLIC_HOST=
PEERIA_SSH_BIND=0.0.0.0
PEERIA_SSH_PORT=2222
PEERIA_TUNNEL_PORT=16881
PEERIA_SSH_MAX_SESSIONS=4
PEERIA_SSH_IDLE_TIMEOUT=90
PEERIA_MAILBOX_TTL_HOURS=72
PEERIA_MAILBOX_MAX_ITEMS=500
PEERIA_MIRROR_QUOTA_MB=0
EOF

cat > "$TMPDIR_WORK/.env" <<EOF
# Peeria Node deployment environment (generated by install-peeria-node.sh).
# Edit this file, then re-run:
#   sudo docker compose -f $INSTALL_DIR/docker-compose.yml --env-file $INSTALL_DIR/.env up -d
PEERIA_IMAGE=$IMAGE
PEERIA_NAME=$NODE_NAME
PEERIA_HTTP_PORT=$HTTP_PORT
PEERIA_HTTP_BIND=$HTTP_BIND
PEERIA_LISTEN_PORT=$LISTEN_PORT
PEERIA_DHT_PORT=$DHT_PORT
PEERIA_BACKUP_ALL=$BACKUP_ALL
PEERIA_AUTO_SHARE=$AUTO_SHARE
PEERIA_AUTO_SHARE_RECURSIVE=$AUTO_SHARE_RECURSIVE
PEERIA_API_TOKEN=$API_TOKEN
PEERIA_COMPANION=$COMPANION
PEERIA_PUBLIC_HOST=$PUBLIC_HOST
PEERIA_SSH_BIND=0.0.0.0
PEERIA_SSH_PORT=$SSH_PORT
PEERIA_TUNNEL_PORT=$TUNNEL_PORT
PEERIA_SSH_MAX_SESSIONS=4
PEERIA_SSH_IDLE_TIMEOUT=90
PEERIA_MAILBOX_TTL_HOURS=72
PEERIA_MAILBOX_MAX_ITEMS=500
PEERIA_MIRROR_QUOTA_MB=0
EOF

cat > "$TMPDIR_WORK/docker-compose.yml" <<'EOF'
services:
  peeria-node:
    image: ${PEERIA_IMAGE:-antzi/peeria-node:latest}
    container_name: peeria-node
    restart: unless-stopped
    ports:
      - "${PEERIA_HTTP_PORT:-8787}:${PEERIA_HTTP_PORT:-8787}"
      - "${PEERIA_LISTEN_PORT:-6881}:${PEERIA_LISTEN_PORT:-6881}/tcp"
      - "${PEERIA_DHT_PORT:-6881}:${PEERIA_DHT_PORT:-6881}/udp"
    environment:
      PEERIA_DATA_DIR: /data
      PEERIA_HTTP_BIND: ${PEERIA_HTTP_BIND:-0.0.0.0}
      PEERIA_HTTP_PORT: ${PEERIA_HTTP_PORT:-8787}
      PEERIA_LISTEN_PORT: ${PEERIA_LISTEN_PORT:-6881}
      PEERIA_DHT_PORT: ${PEERIA_DHT_PORT:-6881}
      PEERIA_NAME: ${PEERIA_NAME:-Peeria Node}
      PEERIA_BACKUP_ALL: ${PEERIA_BACKUP_ALL:-1}
      PEERIA_AUTO_SHARE: ${PEERIA_AUTO_SHARE:-/shared}
      PEERIA_AUTO_SHARE_RECURSIVE: ${PEERIA_AUTO_SHARE_RECURSIVE:-1}
      PEERIA_API_TOKEN: ${PEERIA_API_TOKEN:-}
    volumes:
      - peeria-data:/data
      # Read-only host folder of files to auto-share/seed. Files must be
      # world-readable inside the container (chmod a+r).
      - ./shared:/shared:ro
    healthcheck:
      test: ["CMD-SHELL", "curl -fsS http://127.0.0.1:${PEERIA_HTTP_PORT:-8787}/api/health || exit 1"]
      interval: 30s
      timeout: 5s
      start_period: 20s
      retries: 3

volumes:
  peeria-data:
    name: peeria-node-data
EOF

cat > "$TMPDIR_WORK/docker-compose.companion.yml" <<'EOF'
services:
  peeria-node:
    ports:
      - "${PEERIA_SSH_PORT:-2222}:${PEERIA_SSH_PORT:-2222}/tcp"
      - "${PEERIA_TUNNEL_PORT:-16881}:${PEERIA_TUNNEL_PORT:-16881}/tcp"
    environment:
      PEERIA_COMPANION: "1"
      PEERIA_SSH_BIND: "${PEERIA_SSH_BIND:-0.0.0.0}"
      PEERIA_SSH_PORT: "${PEERIA_SSH_PORT:-2222}"
      PEERIA_TUNNEL_PORT: "${PEERIA_TUNNEL_PORT:-16881}"
      PEERIA_PUBLIC_HOST: "${PEERIA_PUBLIC_HOST:?set PEERIA_PUBLIC_HOST to the node public host/IP}"
      PEERIA_BACKUP_ALL: "0"
      PEERIA_AUTO_SHARE: ""
      PEERIA_AUTO_SHARE_RECURSIVE: "0"
      PEERIA_SSH_MAX_SESSIONS: "${PEERIA_SSH_MAX_SESSIONS:-4}"
      PEERIA_SSH_IDLE_TIMEOUT: "${PEERIA_SSH_IDLE_TIMEOUT:-90}"
      PEERIA_MAILBOX_TTL_HOURS: "${PEERIA_MAILBOX_TTL_HOURS:-72}"
      PEERIA_MAILBOX_MAX_ITEMS: "${PEERIA_MAILBOX_MAX_ITEMS:-500}"
      PEERIA_MIRROR_QUOTA_MB: "${PEERIA_MIRROR_QUOTA_MB:-0}"
EOF

run_root install -m 0600 -o "$TARGET_USER" -g "$TARGET_GROUP" "$TMPDIR_WORK/.env" "$ENV_FILE"
run_root install -m 0644 -o "$TARGET_USER" -g "$TARGET_GROUP" "$TMPDIR_WORK/env.example" "$INSTALL_DIR/.env.example"
run_root install -m 0644 -o "$TARGET_USER" -g "$TARGET_GROUP" "$TMPDIR_WORK/docker-compose.yml" "$INSTALL_DIR/docker-compose.yml"
run_root install -m 0644 -o "$TARGET_USER" -g "$TARGET_GROUP" "$TMPDIR_WORK/docker-compose.companion.yml" "$INSTALL_DIR/docker-compose.companion.yml"
echo "    Wrote $INSTALL_DIR/docker-compose.yml, $INSTALL_DIR/docker-compose.companion.yml, $INSTALL_DIR/.env.example and $INSTALL_DIR/.env"

COMPOSE_FILES=(-f "$INSTALL_DIR/docker-compose.yml")
if [ "$COMPANION" = "1" ]; then
    COMPOSE_FILES+=(-f "$INSTALL_DIR/docker-compose.companion.yml")
fi
compose_run() {
    docker_cmd compose "${COMPOSE_FILES[@]}" --env-file "$ENV_FILE" "$@"
}
COMPOSE_DISPLAY="sudo docker compose ${COMPOSE_FILES[*]} --env-file $ENV_FILE"

# ----------------------------------------------------------- build / pull ----
if [ "$DO_BUILD" -eq 1 ]; then
    echo "==> Building container image $IMAGE from $REPO_ROOT"
    docker_cmd build -t "$IMAGE" "$REPO_ROOT"
    VERSION="$(sed -n 's/^project([^)]* VERSION \([0-9][0-9.]*\).*/\1/p' "$REPO_ROOT/CMakeLists.txt" | head -1)"
    if [ -n "$VERSION" ]; then
        REPO_TAG="${IMAGE%:*}"
        [ "$REPO_TAG" = "$IMAGE" ] && REPO_TAG="$IMAGE"
        docker_cmd tag "$IMAGE" "$REPO_TAG:$VERSION" 2>/dev/null || true
    fi
else
    echo "==> Pulling container image $IMAGE"
    if ! docker_cmd pull "$IMAGE"; then
        echo "Error: could not pull $IMAGE." >&2
        echo "If you have the repository checkout on this server, re-run without --pull to build locally." >&2
        exit 1
    fi
fi

# ------------------------------------------------------------- firewall ------
open_firewall() {
    if [ "$OPT_FIREWALL" -eq 0 ]; then
        echo "==> Skipping firewall configuration (--no-firewall)"
        return
    fi
    local opened=0
    if command -v ufw >/dev/null 2>&1; then
        if run_root ufw status 2>/dev/null | grep -qi "Status: active"; then
            echo "==> Opening UFW ports: ${HTTP_PORT}/tcp, ${LISTEN_PORT}/tcp, ${DHT_PORT}/udp"
            run_root ufw allow "${HTTP_PORT}/tcp" comment 'Peeria Node Web UI' >/dev/null || true
            run_root ufw allow "${LISTEN_PORT}/tcp" comment 'Peeria Node peer wire' >/dev/null || true
            run_root ufw allow "${DHT_PORT}/udp" comment 'Peeria Node DHT' >/dev/null || true
            if [ "$COMPANION" = "1" ]; then
                echo "==> Opening UFW companion ports: ${SSH_PORT}/tcp, ${TUNNEL_PORT}/tcp"
                run_root ufw allow "${SSH_PORT}/tcp" comment 'Peeria Node companion SSH' >/dev/null || true
                run_root ufw allow "${TUNNEL_PORT}/tcp" comment 'Peeria Node companion tunnel' >/dev/null || true
            fi
            opened=1
        fi
    fi
    if command -v firewall-cmd >/dev/null 2>&1; then
        if run_root firewall-cmd --state >/dev/null 2>&1; then
            echo "==> Opening firewalld ports: ${HTTP_PORT}/tcp, ${LISTEN_PORT}/tcp, ${DHT_PORT}/udp"
            run_root firewall-cmd --permanent --add-port="${HTTP_PORT}/tcp" >/dev/null || true
            run_root firewall-cmd --permanent --add-port="${LISTEN_PORT}/tcp" >/dev/null || true
            run_root firewall-cmd --permanent --add-port="${DHT_PORT}/udp" >/dev/null || true
            if [ "$COMPANION" = "1" ]; then
                echo "==> Opening firewalld companion ports: ${SSH_PORT}/tcp, ${TUNNEL_PORT}/tcp"
                run_root firewall-cmd --permanent --add-port="${SSH_PORT}/tcp" >/dev/null || true
                run_root firewall-cmd --permanent --add-port="${TUNNEL_PORT}/tcp" >/dev/null || true
            fi
            run_root firewall-cmd --reload >/dev/null || true
            opened=1
        fi
    fi
    if [ "$opened" -eq 0 ]; then
        echo "==> No active UFW/firewalld detected; remember to open ${HTTP_PORT}/tcp, ${LISTEN_PORT}/tcp and ${DHT_PORT}/udp in your cloud firewall/router if needed."
    fi
}

open_firewall

# --------------------------------------------------------------- run --------
echo "==> Starting Peeria Node container"
compose_run up -d --remove-orphans

echo "==> Waiting for Peeria Node to become healthy..."
HEALTH_OK=0
for _ in $(seq 1 150); do
    if curl -fsS --max-time 2 "http://127.0.0.1:${HTTP_PORT}/api/health" >/dev/null 2>&1; then
        HEALTH_OK=1
        break
    fi
    sleep 0.4
done

HOST_IP="$(hostname -I 2>/dev/null | awk '{print $1}')"
[ -n "$HOST_IP" ] || HOST_IP="<server-ip>"
echo ""
echo "Peeria Node installation complete"
echo "  install dir : $INSTALL_DIR"
echo "  compose     : $INSTALL_DIR/docker-compose.yml"
if [ "$COMPANION" = "1" ]; then
    echo "  compose+    : $INSTALL_DIR/docker-compose.companion.yml"
fi
echo "  env file    : $ENV_FILE (mode 600)"
echo "  env example : $INSTALL_DIR/.env.example"
echo "  shared dir  : $INSTALL_DIR/shared (read-only inside container; chmod a+r files)"
echo "  Web UI      : http://${HOST_IP}:${HTTP_PORT}/"
echo "  API token   : $API_TOKEN"
echo "  peer port   : ${LISTEN_PORT}/tcp"
echo "  DHT port    : ${DHT_PORT}/udp"
if [ "$HARDEN_SSH" = "1" ]; then
    echo "  SSH hardened: key-only login for '$DEPLOY_USER' (test it before closing this session)"
fi
if [ "$COMPANION" = "1" ]; then
    echo "  companion   : SSH ${PUBLIC_HOST}:${SSH_PORT}, parent tunnel ${PUBLIC_HOST}:${TUNNEL_PORT}"
    echo "  pair helper : scripts/peeria-companion.py pair --node-url http://${PUBLIC_HOST}:${HTTP_PORT} --token \"$API_TOKEN\""
fi
echo ""
echo "Useful commands:"
echo "  $COMPOSE_DISPLAY logs -f"
echo "  $COMPOSE_DISPLAY restart"
echo "  $COMPOSE_DISPLAY pull && $COMPOSE_DISPLAY up -d"
echo ""
if [ "$HEALTH_OK" -eq 1 ]; then
    echo "Health check: OK"
else
    echo "Warning: health check at http://127.0.0.1:${HTTP_PORT}/api/health did not respond yet." >&2
    echo "Inspect logs with: sudo docker logs peeria-node" >&2
    exit 1
fi
