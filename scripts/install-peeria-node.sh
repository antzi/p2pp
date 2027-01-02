#!/usr/bin/env bash
#
# Peeria Node installer for a Linux server (Ubuntu/Debian).
#
# Deployment policy (auto mode):
#   - First primary on a host: native OS/systemd service (no Docker required).
#   - Additional secondary primary: container-first (unique Compose instance,
#     container, volume and auto-selected free ports).
#   - Existing installation: interactive prompt asks whether to update it;
#     --update selects in-place update (preserves data/config); otherwise a new
#     non-conflicting instance is installed.
#
# For a brand-new VM/server reached as root with a password, pass
# --harden-ssh --ssh-key-file <your-public-key> (and optionally --deploy-user):
# preparatory user/SSH hardening runs as the very first installation step.
# See scripts/harden-peeria-vps.sh and scripts/README.md.
#
# Run directly as root when logged in as root (without sudo), or as a normal
# user with sudo available.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEFAULT_REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
PREFLIGHT="$SCRIPT_DIR/peeria-node-preflight.sh"

# External environment overrides.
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
EXT_MODE="${PEERIA_DEPLOY_MODE:-}"
EXT_INSTANCE="${PEERIA_INSTANCE:-}"
EXT_UPDATE="${PEERIA_UPDATE:-}"
EXT_NATIVE_BINARY="${PEERIA_NATIVE_BINARY:-}"
EXT_NATIVE_DEB="${PEERIA_NATIVE_DEB:-}"
EXT_PACKAGE_URL="${PEERIA_PACKAGE_URL:-}"

# CLI overrides.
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
OPT_BUILD_FLAG=""
OPT_FIREWALL=1
OPT_BACKUP_ALL=""
OPT_COMPANION=""
OPT_PUBLIC_HOST=""
OPT_SSH_PORT=""
OPT_TUNNEL_PORT=""
OPT_HARDEN_SSH=""
OPT_DEPLOY_USER=""
OPT_SSH_KEY_FILES=()
OPT_MODE=""
OPT_INSTANCE=""
OPT_UPDATE=0
OPT_PREFLIGHT=0
OPT_NATIVE_BINARY=""
OPT_NATIVE_DEB=""
OPT_PACKAGE_URL=""

usage() {
    cat <<EOF
Peeria Node installer

Usage: $0 [options]

Run directly as root when logged in as root (do not prefix with sudo), or as a
normal user with sudo available (for example: sudo $0 ...).

Deployment policy (auto mode):
  - First primary on this host installs natively with systemd (no Docker needed).
  - Additional secondary primaries install as isolated Docker Compose instances
    with unique container/volume names and auto-selected free ports.
  - If an existing primary is detected, an interactive prompt asks whether to
    update it; use --update for non-interactive in-place updates.

Options:
  --mode MODE          auto (default), native, or container
  --instance NAME      Instance name (default peeria-node; secondary auto-selects
                       peeria-node-2, -3, ...). Prefix "peeria-node-" is added
                       automatically for plain names.
  --update             Update an existing installation in place
  --preflight          Show detected installation/plan and exit without changes
  --dry-run            Alias for --preflight
  --dir DIR            Container installation directory (default /opt/<instance>)
  --name NAME          Node display/profile name (default "Peeria Node (<host>)")
  --token TOKEN        API token (default: generate a random token on first run)
  --http-port PORT     Web UI / API host port (default: 8787, auto-free on conflict)
  --http-bind ADDR     Web UI / API bind address inside container (default: 0.0.0.0)
  --listen-port PORT   BitTorrent TCP listen port (default: 6881, auto-free)
  --dht-port PORT      DHT UDP port (default: 6881, auto-free)
  --image IMAGE        Container image tag (default: antzi/peeria-node:latest)
  --source DIR         Repository source directory for building (default: parent of script)
  --pull               Pull the image from a registry instead of building from source
  --build              Build the image from source (default when Dockerfile exists)
  --no-firewall        Do not modify UFW/firewalld rules
  --no-backup-all      Disable automatic backup-all mirroring mode
  --companion          Enable companion SSH gateway (requires container mode;
                       auto mode uses container when requested on a new node)
  --no-companion       Disable companion SSH gateway (default)
  --public-host HOST   Public host/IP advertised for companion SSH/tunnel
  --ssh-port PORT      Companion SSH gateway port (default: 2222)
  --tunnel-port PORT   Companion parent reverse-tunnel port (default: 16881)
  --native-binary PATH Local p2ppd binary for native installation
  --native-deb PATH    Local p2ppd .deb package for native installation
  --package-url URL    Download p2ppd .deb or .tar.gz for native installation
  --harden-ssh         FIRST STEP: run preparatory VPS hardening before install
  --deploy-user NAME   Regular sudo user for --harden-ssh (default: deploy)
  --ssh-key-file PATH  SSH public key file for --harden-ssh (repeatable)
  -h, --help           Show this help

Environment variables:
  PEERIA_INSTALL_DIR, PEERIA_IMAGE, PEERIA_NAME, PEERIA_API_TOKEN,
  PEERIA_HTTP_PORT, PEERIA_HTTP_BIND, PEERIA_LISTEN_PORT, PEERIA_DHT_PORT,
  PEERIA_BACKUP_ALL, PEERIA_AUTO_SHARE_RECURSIVE, PEERIA_COMPANION,
  PEERIA_PUBLIC_HOST, PEERIA_SSH_PORT, PEERIA_TUNNEL_PORT,
  PEERIA_DEPLOY_MODE, PEERIA_INSTANCE, PEERIA_UPDATE, PEERIA_NATIVE_BINARY,
  PEERIA_NATIVE_DEB, PEERIA_PACKAGE_URL, PEERIA_HARDEN_SSH,
  PEERIA_DEPLOY_USER, PEERIA_SSH_KEY_FILE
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
        --pull) OPT_PULL=1; OPT_BUILD_FLAG="pull"; shift ;;
        --build) OPT_PULL=0; OPT_BUILD_FLAG="build"; shift ;;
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
        --mode) OPT_MODE="${2:?--mode requires a value}"; shift 2 ;;
        --mode=*) OPT_MODE="${1#*=}"; shift ;;
        --instance) OPT_INSTANCE="${2:?--instance requires a value}"; shift 2 ;;
        --instance=*) OPT_INSTANCE="${1#*=}"; shift ;;
        --update) OPT_UPDATE=1; shift ;;
        --preflight|--dry-run) OPT_PREFLIGHT=1; shift ;;
        --native-binary) OPT_NATIVE_BINARY="${2:?--native-binary requires a value}"; shift 2 ;;
        --native-binary=*) OPT_NATIVE_BINARY="${1#*=}"; shift ;;
        --native-deb) OPT_NATIVE_DEB="${2:?--native-deb requires a value}"; shift 2 ;;
        --native-deb=*) OPT_NATIVE_DEB="${1#*=}"; shift ;;
        --package-url) OPT_PACKAGE_URL="${2:?--package-url requires a value}"; shift 2 ;;
        --package-url=*) OPT_PACKAGE_URL="${1#*=}"; shift ;;
        --harden-ssh) OPT_HARDEN_SSH=1; shift ;;
        --deploy-user) OPT_DEPLOY_USER="${2:?--deploy-user requires a value}"; shift 2 ;;
        --deploy-user=*) OPT_DEPLOY_USER="${1#*=}"; shift ;;
        --ssh-key-file) OPT_SSH_KEY_FILES+=("${2:?--ssh-key-file requires a value}"); shift 2 ;;
        --ssh-key-file=*) OPT_SSH_KEY_FILES+=("${1#*=}"); shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

REPO_ROOT="${OPT_SOURCE:-$DEFAULT_REPO_ROOT}"

# ------------------------------------------------------------- helpers ------
conf_value() {
    local file="$1" key="$2" default="${3:-}"
    local content=""
    if [ -r "$file" ]; then
        content="$(cat "$file" 2>/dev/null || true)"
    elif [ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null 2>&1; then
        content="$(sudo cat "$file" 2>/dev/null || true)"
    fi
    [ -n "$content" ] || { printf '%s' "$default"; return 0; }
    local value
    value="$(printf '%s\n' "$content" | awk -v key="$key" '
        /^[[:space:]]*#/ { next }
        {
            line=$0
            sub(/^[[:space:]]+/, "", line)
            if (index(line, key "=") == 1) {
                val=substr(line, length(key) + 2)
                sub(/[[:space:]]+$/, "", val)
                if (length(val) >= 2 && ((substr(val,1,1)=="\"" && substr(val,length(val),1)=="\"") ||
                                         (substr(val,1,1)=="\047" && substr(val,length(val),1)=="\047"))) {
                    val=substr(val, 2, length(val)-2)
                }
                print val
                exit
            }
        }')"
    printf '%s' "${value:-$default}"
}
set_conf_key() {
    local file="$1" key="$2" value="$3"
    local tmp
    tmp="$(mktemp)"
    awk -v key="$key" -v value="$value" '
        BEGIN { done=0 }
        /^[[:space:]]*#/ { print; next }
        {
            line=$0
            sub(/^[[:space:]]+/, "", line)
            if (index(line, key "=") == 1) {
                print key "=" value
                done=1
            } else {
                print
            }
        }
        END { if (!done) print key "=" value }
    ' "$file" > "$tmp"
    run_root install -m 0644 -o root -g root "$tmp" "$file"
    rm -f "$tmp"
}

slugify() {
    printf '%s' "$1" | tr '[:upper:]' '[:lower:]' | sed -E 's/[^a-z0-9-]+/-/g; s/^-+//; s/-+$//; s/-+/-/g'
}

normalize_instance_name() {
    local raw="$1"
    local slug
    slug="$(slugify "$raw")"
    if [ -z "$slug" ]; then
        echo "Error: invalid instance name: $raw" >&2
        return 1
    fi
    case "$slug" in
        peeria-node|peeria-node-*) ;;
        *) slug="peeria-node-$slug" ;;
    esac
    if [ "${#slug}" -gt 63 ]; then
        echo "Error: instance name is too long (max 63 chars): $slug" >&2
        return 1
    fi
    printf '%s' "$slug"
}

preflight_inventory() {
    "$PREFLIGHT" inventory 2>/dev/null || true
}

preflight_name_exists() {
    "$PREFLIGHT" name-exists "$1" >/dev/null 2>&1
}

preflight_port_free() {
    "$PREFLIGHT" port-free "$1" "$2" >/dev/null 2>&1
}

choose_free_port() {
    local proto="$1" start="$2" exclude="${3:-}"
    local p="$start"
    while [ "$p" -le 65535 ]; do
        if [ "$p" != "$exclude" ] && ! port_reserved "$proto" "$p" && \
           preflight_port_free "$proto" "$p"; then
            printf '%s' "$p"
            return 0
        fi
        p=$((p + 1))
    done
    echo "Error: could not find a free $proto port starting at $start" >&2
    return 1
}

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

mode_arg_from() {
    local v
    v="$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]')"
    case "$v" in
        ''|auto) printf 'auto' ;;
        native|os|systemd|deb) printf 'native' ;;
        container|docker|compose) printf 'container' ;;
        *) echo "Error: invalid deployment mode: $1 (use auto, native or container)" >&2; exit 2 ;;
    esac
}

[ -x "$PREFLIGHT" ] || [ -f "$PREFLIGHT" ] || {
    echo "Error: preflight helper missing: $PREFLIGHT" >&2; exit 1
}
[ -f "$PREFLIGHT" ] && PREFLIGHT_CMD=(bash "$PREFLIGHT") || PREFLIGHT_CMD=("$PREFLIGHT")
# Redefine wrappers to use bash explicitly for robustness on filesystems without +x.
preflight_inventory() { "${PREFLIGHT_CMD[@]}" inventory 2>/dev/null || true; }
preflight_name_exists() { "${PREFLIGHT_CMD[@]}" name-exists "$1" >/dev/null 2>&1; }
preflight_port_free() { "${PREFLIGHT_CMD[@]}" port-free "$1" "$2" >/dev/null 2>&1; }

# ------------------------------------------------- preflight & policy ------
REQ_MODE="$(mode_arg_from "${OPT_MODE:-$EXT_MODE}")"
WANT_UPDATE="$OPT_UPDATE"
case "${EXT_UPDATE,,}" in 1|true|yes|on) WANT_UPDATE=1 ;; esac

INVENTORY_LINES=()
mapfile -t INVENTORY_LINES < <(preflight_inventory)
PRIMARY_LINES=()
for line in "${INVENTORY_LINES[@]}"; do
    kind="${line%%$'\t'*}"
    case "$kind" in NATIVE|CONTAINER_INSTALL|DOCKER_PRIMARY) PRIMARY_LINES+=("$line") ;; esac
done
HAS_PRIMARY=0
[ "${#PRIMARY_LINES[@]}" -gt 0 ] && HAS_PRIMARY=1

line_instance() {
    local line="$1"
    local IFS=$'\t'
    local -a f
    read -r -a f <<< "$line"
    case "${f[0]}" in
        NATIVE) printf '%s' "${f[1]}" ;;
        CONTAINER_INSTALL) printf '%s' "${f[1]}" ;;
        DOCKER_PRIMARY) printf '%s' "${f[1]}" ;;
        *) printf '' ;;
    esac
}
line_kind() { printf '%s' "${1%%$'\t'*}"; }
line_container_dir() {
    local line="$1"
    local IFS=$'\t'
    local -a f
    read -r -a f <<< "$line"
    [ "${f[0]}" = "CONTAINER_INSTALL" ] && printf '%s' "${f[5]}" || printf ''
}
line_container_install_field() {
    local line="$1" idx="$2"
    local IFS=$'\t'
    local -a f
    read -r -a f <<< "$line"
    local v="${f[$idx]:-}"
    [ "$v" = "-" ] && v=""
    printf '%s' "$v"
}
line_native_field() {
    local line="$1" idx="$2"
    local IFS=$'\t'
    local -a f
    read -r -a f <<< "$line"
    local v="${f[$idx]:-}"
    [ "$v" = "-" ] && v=""
    printf '%s' "$v"
}

port_reserved() {
    local proto="$1" port="$2"
    local line kind http listen dht
    for line in "${PRIMARY_LINES[@]}"; do
        kind="$(line_kind "$line")"
        case "$kind" in
            NATIVE)
                http="$(line_native_field "$line" 6)"
                listen="$(line_native_field "$line" 7)"
                dht="$(line_native_field "$line" 8)" ;;
            CONTAINER_INSTALL)
                http="$(line_container_install_field "$line" 6)"
                listen="$(line_container_install_field "$line" 7)"
                dht="$(line_container_install_field "$line" 8)" ;;
            *) continue ;;
        esac
        case "$proto" in
            tcp) [ "$port" = "$http" ] || [ "$port" = "$listen" ] && return 0 ;;
            udp) [ "$port" = "$dht" ] && return 0 ;;
        esac
    done
    return 1
}

find_line_by_instance() {
    local want="$1"
    local line
    for line in "${PRIMARY_LINES[@]}"; do
        if [ "$(line_instance "$line")" = "$want" ]; then
            printf '%s' "$line"
            return 0
        fi
    done
    return 1
}
find_container_line_by_dir() {
    local want="$1"
    local line
    for line in "${PRIMARY_LINES[@]}"; do
        if [ "$(line_kind "$line")" = "CONTAINER_INSTALL" ] &&
           [ "$(line_container_dir "$line")" = "$want" ]; then
            printf '%s' "$line"
            return 0
        fi
    done
    return 1
}

EXISTING_LINE=""
ACTION="install"
if [ "$WANT_UPDATE" -eq 1 ]; then
    if [ "${#PRIMARY_LINES[@]}" -eq 0 ]; then
        echo "Error: --update requested but no existing Peeria Node installation was found." >&2
        exit 1
    fi
    if [ -n "$OPT_INSTANCE" ]; then
        wanted="$(normalize_instance_name "$OPT_INSTANCE")"
        if ! EXISTING_LINE="$(find_line_by_instance "$wanted")"; then
            echo "Error: existing installation '$wanted' not found." >&2
            exit 1
        fi
    elif [ -n "$OPT_DIR" ]; then
        if ! EXISTING_LINE="$(find_container_line_by_dir "$OPT_DIR")"; then
            echo "Error: no existing container installation at $OPT_DIR." >&2
            exit 1
        fi
    elif [ "${#PRIMARY_LINES[@]}" -eq 1 ]; then
        EXISTING_LINE="${PRIMARY_LINES[0]}"
    else
        echo "Error: multiple Peeria Node installations found; pass --instance NAME with --update:" >&2
        printf '  %s\n' "${PRIMARY_LINES[@]}" >&2
        exit 1
    fi
    ACTION="update"
elif [ "$HAS_PRIMARY" -eq 1 ] && [ "$OPT_PREFLIGHT" -eq 0 ] && [ -t 0 ]; then
    echo "Existing Peeria Node installation(s) detected:"
    for line in "${PRIMARY_LINES[@]}"; do
        case "$(line_kind "$line")" in
            NATIVE)
                echo "  native  $(line_native_field "$line" 1) (config $(line_native_field "$line" 3), ports $(line_native_field "$line" 6)/$(line_native_field "$line" 7)/$(line_native_field "$line" 8))" ;;
            CONTAINER_INSTALL)
                echo "  container $(line_container_install_field "$line" 1) (dir $(line_container_install_field "$line" 5), container $(line_container_install_field "$line" 2), ports $(line_container_install_field "$line" 6)/$(line_container_install_field "$line" 7)/$(line_container_install_field "$line" 8))" ;;
            DOCKER_PRIMARY)
                echo "  docker  $(line_instance "$line") (container $(line_container_install_field "$line" 2))" ;;
        esac
    done
    reply=""
    read -r -p "Update an existing installation? [y/N]: " reply || true
    case "${reply,,}" in
        y|yes)
            if [ -n "$OPT_INSTANCE" ]; then
                wanted="$(normalize_instance_name "$OPT_INSTANCE")"
                if ! EXISTING_LINE="$(find_line_by_instance "$wanted")"; then
                    echo "Error: existing installation '$wanted' not found." >&2; exit 1
                fi
            elif [ "${#PRIMARY_LINES[@]}" -eq 1 ]; then
                EXISTING_LINE="${PRIMARY_LINES[0]}"
            else
                echo "Error: multiple installations found; specify which to update with --instance NAME." >&2
                exit 1
            fi
            ACTION="update"
            ;;
    esac
fi

# Defaults that can be overridden by persisted install/.env, env and CLI.
INSTANCE_NAME="peeria-node"
CONTAINER_NAME=""
VOLUME_NAME=""
INSTALL_DIR=""
CONFIG_DIR=""
DATA_DIR=""
SERVICE_NAME=""
SERVICE_FILE=""
IMAGE="antzi/peeria-node:latest"
NODE_NAME=""
API_TOKEN=""
HTTP_PORT="8787"
HTTP_BIND="0.0.0.0"
LISTEN_PORT="6881"
DHT_PORT="6881"
BACKUP_ALL="0"
AUTO_SHARE="/shared"
AUTO_SHARE_RECURSIVE="1"
COMPANION="0"
PUBLIC_HOST=""
SSH_PORT="2222"
TUNNEL_PORT="16881"
NATIVE_ARTIFACT_KIND=""
NATIVE_ARTIFACT_VALUE=""
EXISTING_MODE=""

if [ "$ACTION" = "update" ]; then
    EXISTING_MODE="container"
    [ "$(line_kind "$EXISTING_LINE")" = "NATIVE" ] && EXISTING_MODE="native"
    INSTANCE_NAME="$(line_instance "$EXISTING_LINE")"
    if [ -n "$REQ_MODE" ] && [ "$REQ_MODE" != "auto" ] && [ "$REQ_MODE" != "$EXISTING_MODE" ]; then
        echo "Error: existing installation '$INSTANCE_NAME' is $EXISTING_MODE; refusing to change mode during update." >&2
        exit 1
    fi
    DEPLOY_MODE="$EXISTING_MODE"
    if [ "$DEPLOY_MODE" = "container" ]; then
        if [ "$(line_kind "$EXISTING_LINE")" = "CONTAINER_INSTALL" ]; then
            INSTALL_DIR="$(line_container_dir "$EXISTING_LINE")"
            CONTAINER_NAME="$(line_container_install_field "$EXISTING_LINE" 2)"
            VOLUME_NAME="$(line_container_install_field "$EXISTING_LINE" 3)"
        else
            INSTALL_DIR="${OPT_DIR:-${EXT_INSTALL_DIR:-/opt/$INSTANCE_NAME}}"
            CONTAINER_NAME="$INSTANCE_NAME"
            VOLUME_NAME="${INSTANCE_NAME}-data"
        fi
        ENV_FILE="$INSTALL_DIR/.env"
        IMAGE="$(conf_value "$ENV_FILE" PEERIA_IMAGE "$IMAGE")"
        NODE_NAME="$(conf_value "$ENV_FILE" PEERIA_NAME "$NODE_NAME")"
        API_TOKEN="$(conf_value "$ENV_FILE" PEERIA_API_TOKEN "$API_TOKEN")"
        HTTP_PORT="$(conf_value "$ENV_FILE" PEERIA_HTTP_PORT "$HTTP_PORT")"
        HTTP_BIND="$(conf_value "$ENV_FILE" PEERIA_HTTP_BIND "$HTTP_BIND")"
        LISTEN_PORT="$(conf_value "$ENV_FILE" PEERIA_LISTEN_PORT "$LISTEN_PORT")"
        DHT_PORT="$(conf_value "$ENV_FILE" PEERIA_DHT_PORT "$DHT_PORT")"
        BACKUP_ALL="$(conf_value "$ENV_FILE" PEERIA_BACKUP_ALL "$BACKUP_ALL")"
        AUTO_SHARE="$(conf_value "$ENV_FILE" PEERIA_AUTO_SHARE "$AUTO_SHARE")"
        AUTO_SHARE_RECURSIVE="$(conf_value "$ENV_FILE" PEERIA_AUTO_SHARE_RECURSIVE "$AUTO_SHARE_RECURSIVE")"
        COMPANION="$(conf_value "$ENV_FILE" PEERIA_COMPANION "$COMPANION")"
        PUBLIC_HOST="$(conf_value "$ENV_FILE" PEERIA_PUBLIC_HOST "$PUBLIC_HOST")"
        SSH_PORT="$(conf_value "$ENV_FILE" PEERIA_SSH_PORT "$SSH_PORT")"
        TUNNEL_PORT="$(conf_value "$ENV_FILE" PEERIA_TUNNEL_PORT "$TUNNEL_PORT")"
        CONTAINER_NAME="$(conf_value "$ENV_FILE" PEERIA_CONTAINER_NAME "$CONTAINER_NAME")"
        VOLUME_NAME="$(conf_value "$ENV_FILE" PEERIA_VOLUME_NAME "$VOLUME_NAME")"
    else
        CONFIG_DIR="$(line_native_field "$EXISTING_LINE" 3)"
        SERVICE_FILE="$(line_native_field "$EXISTING_LINE" 4)"
        DATA_DIR="$(line_native_field "$EXISTING_LINE" 5)"
        SERVICE_NAME="${INSTANCE_NAME}.service"
        NODE_NAME="$(conf_value "$CONFIG_DIR/node.conf" name "$NODE_NAME")"
        HTTP_PORT="$(conf_value "$CONFIG_DIR/node.conf" http_port "$HTTP_PORT")"
        HTTP_BIND="$(conf_value "$CONFIG_DIR/node.conf" http_bind "$HTTP_BIND")"
        LISTEN_PORT="$(conf_value "$CONFIG_DIR/node.conf" listen_port "$LISTEN_PORT")"
        DHT_PORT="$(conf_value "$CONFIG_DIR/node.conf" dht_port "$DHT_PORT")"
        BACKUP_ALL="$(conf_value "$CONFIG_DIR/node.conf" backup_all "$BACKUP_ALL")"
        API_TOKEN="$(conf_value "$CONFIG_DIR/peeria-node.env" PEERIA_API_TOKEN "$API_TOKEN")"
    fi
else
    if [ -n "$REQ_MODE" ] && [ "$REQ_MODE" != "auto" ]; then
        DEPLOY_MODE="$REQ_MODE"
    elif [ "$HAS_PRIMARY" -eq 1 ]; then
        DEPLOY_MODE="container"
    else
        DEPLOY_MODE="native"
    fi
    # Companion mode requires container placement by default.
    companion_hint="${OPT_COMPANION:-$EXT_COMPANION}"
    case "${companion_hint,,}" in 1|true|yes|on)
        if [ -z "$REQ_MODE" ] || [ "$REQ_MODE" = "auto" ]; then
            DEPLOY_MODE="container"
        fi
        ;;
    esac
    if [ -n "$OPT_INSTANCE" ]; then
        INSTANCE_NAME="$(normalize_instance_name "$OPT_INSTANCE")"
    fi
fi

# Apply environment overrides.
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

# Apply CLI overrides.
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

req_port_explicit() {
    local name="$1"
    case "$name" in
        http) [ -n "$OPT_HTTP_PORT" ] || [ -n "$EXT_HTTP_PORT" ] ;;
        listen) [ -n "$OPT_LISTEN_PORT" ] || [ -n "$EXT_LISTEN_PORT" ] ;;
        dht) [ -n "$OPT_DHT_PORT" ] || [ -n "$EXT_DHT_PORT" ] ;;
        ssh) [ -n "$OPT_SSH_PORT" ] || [ -n "$EXT_SSH_PORT" ] ;;
        tunnel) [ -n "$OPT_TUNNEL_PORT" ] || [ -n "$EXT_TUNNEL_PORT" ] ;;
    esac
}

# Select non-conflicting names for a new instance.
if [ "$ACTION" = "install" ]; then
    if [ "$DEPLOY_MODE" = "container" ]; then
        if [ -n "$OPT_INSTANCE" ]; then
            if preflight_name_exists "$INSTANCE_NAME"; then
                echo "Error: instance/container/volume '$INSTANCE_NAME' already exists; choose another --instance." >&2
                exit 1
            fi
        else
            candidate="${INSTANCE_NAME:-peeria-node}"
            base="peeria-node"
            index=1
            if [ "$HAS_PRIMARY" -eq 1 ]; then
                index=2
                candidate="peeria-node-${index}"
            fi
            while preflight_name_exists "$candidate" || \
                  { [ -z "$OPT_DIR" ] && [ -f "/opt/$candidate/.env" ]; }; do
                index=$((index + 1))
                candidate="peeria-node-${index}"
            done
            INSTANCE_NAME="$candidate"
        fi
        if [ -n "$OPT_DIR" ]; then
            INSTALL_DIR="$OPT_DIR"
            if [ -f "$INSTALL_DIR/.env" ] || [ -f "$INSTALL_DIR/docker-compose.yml" ]; then
                echo "Error: $INSTALL_DIR already contains a Peeria Node installation; use --update or choose another --dir." >&2
                exit 1
            fi
        else
            INSTALL_DIR="/opt/$INSTANCE_NAME"
        fi
        CONTAINER_NAME="$INSTANCE_NAME"
        VOLUME_NAME="${INSTANCE_NAME}-data"
        ENV_FILE="$INSTALL_DIR/.env"
    else
        if [ -n "$OPT_INSTANCE" ]; then
            if preflight_name_exists "$INSTANCE_NAME"; then
                echo "Error: instance '$INSTANCE_NAME' already exists; choose another --instance." >&2
                exit 1
            fi
        else
            index=1
            candidate="peeria-node"
            while preflight_name_exists "$candidate"; do
                index=$((index + 1))
                candidate="peeria-node-${index}"
            done
            INSTANCE_NAME="$candidate"
        fi
        CONFIG_DIR="/etc/$INSTANCE_NAME"
        DATA_DIR="/var/lib/$INSTANCE_NAME"
        SERVICE_NAME="${INSTANCE_NAME}.service"
        SERVICE_FILE="/etc/systemd/system/${INSTANCE_NAME}.service"
    fi
else
    if [ "$DEPLOY_MODE" = "container" ]; then
        INSTALL_DIR="${INSTALL_DIR:-/opt/$INSTANCE_NAME}"
        ENV_FILE="$INSTALL_DIR/.env"
    else
        SERVICE_NAME="${INSTANCE_NAME}.service"
        SERVICE_FILE="${SERVICE_FILE:-/etc/systemd/system/${INSTANCE_NAME}.service}"
    fi
fi

# Native artifact selection for installs and updates.
if [ "$DEPLOY_MODE" = "native" ]; then
    if [ -n "$OPT_NATIVE_DEB" ] || [ -n "$EXT_NATIVE_DEB" ]; then
        NATIVE_ARTIFACT_KIND="deb"
        NATIVE_ARTIFACT_VALUE="${OPT_NATIVE_DEB:-$EXT_NATIVE_DEB}"
    elif [ -n "$OPT_NATIVE_BINARY" ] || [ -n "$EXT_NATIVE_BINARY" ]; then
        NATIVE_ARTIFACT_KIND="binary"
        NATIVE_ARTIFACT_VALUE="${OPT_NATIVE_BINARY:-$EXT_NATIVE_BINARY}"
    elif [ -n "$OPT_PACKAGE_URL" ] || [ -n "$EXT_PACKAGE_URL" ]; then
        NATIVE_ARTIFACT_KIND="url"
        NATIVE_ARTIFACT_VALUE="${OPT_PACKAGE_URL:-$EXT_PACKAGE_URL}"
    else
        for cand in "$DEFAULT_REPO_ROOT/build/server/p2ppd" "$DEFAULT_REPO_ROOT/server/p2ppd" "/usr/bin/p2ppd"; do
            if [ -x "$cand" ]; then
                NATIVE_ARTIFACT_KIND="binary"
                NATIVE_ARTIFACT_VALUE="$cand"
                break
            fi
        done
    fi
fi

# Resolve ports and conflict checks.
if [ "$ACTION" = "install" ]; then
    if ! req_port_explicit http; then
        HTTP_PORT="$(choose_free_port tcp 8787)"
    elif ! preflight_port_free tcp "$HTTP_PORT" || port_reserved tcp "$HTTP_PORT"; then
        echo "Error: HTTP port $HTTP_PORT is already in use/reserved by an existing Peeria instance; choose a free --http-port." >&2
        exit 1
    fi
    if ! req_port_explicit listen; then
        LISTEN_PORT="$(choose_free_port tcp 6881 "$HTTP_PORT")"
    elif ! preflight_port_free tcp "$LISTEN_PORT" || port_reserved tcp "$LISTEN_PORT"; then
        echo "Error: listen port $LISTEN_PORT is already in use/reserved by an existing Peeria instance; choose a free --listen-port." >&2
        exit 1
    fi
    if [ "$LISTEN_PORT" = "$HTTP_PORT" ]; then
        echo "Error: listen port and HTTP port must differ." >&2; exit 1
    fi
    if ! req_port_explicit dht; then
        DHT_PORT="$(choose_free_port udp 6881)"
    elif ! preflight_port_free udp "$DHT_PORT" || port_reserved udp "$DHT_PORT"; then
        echo "Error: DHT port $DHT_PORT is already in use/reserved by an existing Peeria instance; choose a free --dht-port." >&2
        exit 1
    fi
fi

validate_port "http port" "$HTTP_PORT"
validate_port "listen port" "$LISTEN_PORT"
validate_port "dht port" "$DHT_PORT"
validate_port "ssh port" "$SSH_PORT"
validate_port "tunnel port" "$TUNNEL_PORT"

if [ "$COMPANION" = "1" ] || [ "$COMPANION" = "true" ]; then
    COMPANION="1"
    if [ "$DEPLOY_MODE" = "native" ]; then
        echo "Error: companion SSH gateway requires container mode (use --mode container)." >&2
        exit 1
    fi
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
    if [ "$ACTION" = "install" ]; then
        if ! req_port_explicit ssh; then
            SSH_PORT="$(choose_free_port tcp 2222 "$HTTP_PORT")"
            if [ "$SSH_PORT" = "$LISTEN_PORT" ] || [ "$SSH_PORT" = "$TUNNEL_PORT" ]; then
                SSH_PORT="$(choose_free_port tcp "$((SSH_PORT + 1))" "$HTTP_PORT")"
            fi
        elif ! preflight_port_free tcp "$SSH_PORT" || port_reserved tcp "$SSH_PORT"; then
            echo "Error: companion SSH port $SSH_PORT is already in use." >&2; exit 1
        fi
        if ! req_port_explicit tunnel; then
            TUNNEL_PORT="$(choose_free_port tcp 16881 "$HTTP_PORT")"
            if [ "$TUNNEL_PORT" = "$LISTEN_PORT" ] || [ "$TUNNEL_PORT" = "$SSH_PORT" ]; then
                TUNNEL_PORT="$(choose_free_port tcp "$((TUNNEL_PORT + 1))" "$HTTP_PORT")"
            fi
        elif ! preflight_port_free tcp "$TUNNEL_PORT" || port_reserved tcp "$TUNNEL_PORT"; then
            echo "Error: companion tunnel port $TUNNEL_PORT is already in use." >&2; exit 1
        fi
    fi
else
    COMPANION="0"
fi

if [ -z "$NODE_NAME" ]; then
    HOST_SHORT="$(hostname -s 2>/dev/null || hostname 2>/dev/null || echo peeria)"
    NODE_NAME="Peeria Node ($HOST_SHORT)"
    if [ "$INSTANCE_NAME" != "peeria-node" ]; then
        NODE_NAME="Peeria Node ($HOST_SHORT / $INSTANCE_NAME)"
    fi
fi

# ------------------------------------------------------------- preflight output
print_plan() {
    echo "Peeria Node preflight/plan"
    echo "  detected existing primary : $([ "$HAS_PRIMARY" -eq 1 ] && echo "yes (${#PRIMARY_LINES[@]} install/container record(s))" || echo "no")"
    for line in "${PRIMARY_LINES[@]}"; do
        echo "    $line"
    done
    echo "  action                    : $ACTION"
    echo "  deployment mode           : $DEPLOY_MODE"
    echo "  instance                  : $INSTANCE_NAME"
    echo "  node name                 : $NODE_NAME"
    echo "  ports                     : http=$HTTP_PORT listen=$LISTEN_PORT/tcp dht=$DHT_PORT/udp"
    if [ "$DEPLOY_MODE" = "container" ]; then
        echo "  container                 : $CONTAINER_NAME"
        echo "  volume                    : $VOLUME_NAME"
        echo "  install dir               : $INSTALL_DIR"
        echo "  image                     : $IMAGE"
        echo "  companion                 : $([ "$COMPANION" = "1" ] && echo "yes (ssh=$SSH_PORT/tunnel=$TUNNEL_PORT)" || echo no)"
    else
        echo "  systemd service           : $SERVICE_NAME"
        echo "  config dir                : $CONFIG_DIR"
        echo "  data dir                  : $DATA_DIR"
        echo "  unit file                 : $SERVICE_FILE"
        echo "  artifact                  : ${NATIVE_ARTIFACT_KIND:-<missing>} ${NATIVE_ARTIFACT_VALUE:-}"
    fi
    if [ "$ACTION" = "install" ] && { [ -n "$OPT_HARDEN_SSH" ] || [ "${EXT_HARDEN_SSH:-}" = "1" ]; }; then
        echo "  preparatory hardening     : yes (runs before installation)"
    fi
}

if [ "$OPT_PREFLIGHT" -eq 1 ]; then
    print_plan
    exit 0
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

# Preparatory hardening settings.
HARDEN_SSH="${EXT_HARDEN_SSH:-0}"
case "${HARDEN_SSH,,}" in 1|true|yes|on) HARDEN_SSH="1" ;; *) HARDEN_SSH="0" ;; esac
if [ -n "$OPT_HARDEN_SSH" ]; then HARDEN_SSH="$OPT_HARDEN_SSH"; fi
DEPLOY_USER="${EXT_DEPLOY_USER:-deploy}"
[ -n "$OPT_DEPLOY_USER" ] && DEPLOY_USER="$OPT_DEPLOY_USER"
if [ "${#OPT_SSH_KEY_FILES[@]}" -gt 0 ]; then
    HARDEN_KEY_FILES=("${OPT_SSH_KEY_FILES[@]}")
elif [ -n "$EXT_HARDEN_KEY_FILE" ]; then
    HARDEN_KEY_FILES=("$EXT_HARDEN_KEY_FILE")
else
    HARDEN_KEY_FILES=()
fi

TMPDIR_WORK="$(mktemp -d "${TMPDIR:-/tmp}/peeria-install.XXXXXX")"
cleanup() { rm -rf "$TMPDIR_WORK"; }
trap cleanup EXIT

harden_vps_if_requested() {
    if [ "$HARDEN_SSH" != "1" ]; then return 0; fi
    local helper="$SCRIPT_DIR/harden-peeria-vps.sh"
    if [ ! -f "$helper" ]; then
        echo "Error: --harden-ssh requires $helper" >&2
        exit 1
    fi
    echo "==> Step 1: preparatory VPS hardening (user '$DEPLOY_USER', key-only SSH)"
    local args=(--user "$DEPLOY_USER")
    if [ "$DEPLOY_USER" != "root" ]; then
        # Switching from root/initial admin access to a regular deploy user
        # must not silently drop existing operator keys.
        args+=(--inherit-authorized-keys /root/.ssh/authorized_keys)
    fi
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

harden_vps_if_requested

# ------------------------------------------------------------- common utils --
open_firewall_ports() {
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

wait_for_health() {
    local ok=0
    echo "==> Waiting for Peeria Node to become healthy..."
    for _ in $(seq 1 150); do
        if curl -fsS --max-time 2 "http://127.0.0.1:${HTTP_PORT}/api/health" >/dev/null 2>&1; then
            ok=1
            break
        fi
        sleep 0.4
    done
    if [ "$ok" -ne 1 ]; then
        echo "Warning: health check at http://127.0.0.1:${HTTP_PORT}/api/health did not respond yet." >&2
        return 1
    fi
    return 0
}

# ================================================================ NATIVE ====
install_native() {
    if ! command -v systemctl >/dev/null 2>&1; then
        echo "Error: native deployment requires systemd (systemctl not found). Use --mode container." >&2
        exit 1
    fi
    if [ "$COMPANION" = "1" ]; then
        echo "Error: companion SSH gateway requires container mode (use --mode container)." >&2
        exit 1
    fi

    local artifact_kind="$NATIVE_ARTIFACT_KIND"
    local artifact_value="$NATIVE_ARTIFACT_VALUE"
    if [ "$ACTION" = "update" ] && [ -x /usr/bin/p2ppd ] && [ -z "$artifact_kind" ]; then
        artifact_kind="binary"
        artifact_value="/usr/bin/p2ppd"
    fi

    echo "==> Installing native Peeria Node ($INSTANCE_NAME) with systemd"
    if [ "$artifact_kind" = "url" ]; then
        local downloaded="$TMPDIR_WORK/download"
        echo "==> Downloading native package from $artifact_value"
        curl -fsSL -o "$downloaded" "$artifact_value"
        case "${artifact_value%%\?*}" in
            *.deb) artifact_kind="deb"; artifact_value="$downloaded" ;;
            *.tar.gz|*.tgz) artifact_kind="tarball"; artifact_value="$downloaded" ;;
            *) echo "Error: --package-url must point to a .deb or .tar.gz." >&2; exit 1 ;;
        esac
    fi

    if [ "$artifact_kind" = "binary" ]; then
        if [ ! -x "$artifact_value" ]; then
            echo "Error: native p2ppd binary not found/executable: ${artifact_value:-<none>}." >&2
            echo "Pass --native-binary PATH, --native-deb PATH, --package-url URL, or use --mode container." >&2
            exit 1
        fi
        if ! command -v curl >/dev/null 2>&1; then
            if command -v apt-get >/dev/null 2>&1; then
                run_root apt-get update -y
                run_root apt-get install -y --no-install-recommends ca-certificates curl
            else
                echo "Error: curl is required for health checks and package downloads." >&2
                exit 1
            fi
        fi
        local missing
        missing="$(ldd "$artifact_value" 2>/dev/null | awk '/not found/ {print $1}' | tr '\n' ' ' || true)"
        if [ -n "$missing" ]; then
            echo "Error: native p2ppd is missing shared libraries: $missing" >&2
            echo "Install the package via --native-deb/--package-url or install the missing runtime libraries." >&2
            exit 1
        fi
        artifact_real="$(readlink -f "$artifact_value" 2>/dev/null || printf '%s' "$artifact_value")"
        target_real="$(readlink -f /usr/bin/p2ppd 2>/dev/null || true)"
        if [ "$artifact_real" != "$target_real" ]; then
            run_root install -m 0755 -o root -g root "$artifact_value" /usr/bin/p2ppd
        fi
    elif [ "$artifact_kind" = "deb" ]; then
        if [ ! -f "$artifact_value" ]; then
            echo "Error: native .deb not found: $artifact_value" >&2
            exit 1
        fi
        local deb_path="$artifact_value"
        if [ "$INSTANCE_NAME" = "peeria-node" ]; then
            echo "==> Installing peeria-node package via apt"
            run_root apt-get update -y
            run_root apt-get install -y "$deb_path"
        else
            # Extract only the binary so we do not install the default
            # peeria-node service/config alongside a secondary native instance.
            local extract="$TMPDIR_WORK/deb-extract"
            mkdir -p "$extract"
            if command -v dpkg-deb >/dev/null 2>&1; then
                dpkg-deb -x "$deb_path" "$extract"
            else
                echo "Error: dpkg-deb is required to extract $deb_path for a secondary native instance." >&2
                exit 1
            fi
            run_root install -m 0755 -o root -g root "$extract/usr/bin/p2ppd" /usr/bin/p2ppd
        fi
    elif [ "$artifact_kind" = "tarball" ]; then
        local extract="$TMPDIR_WORK/tar-extract"
        mkdir -p "$extract"
        tar -xzf "$artifact_value" -C "$extract"
        local found_bin
        found_bin="$(find "$extract" -type f -name p2ppd -perm -u+x | head -1 || true)"
        if [ -z "$found_bin" ]; then
            echo "Error: tarball contains no executable p2ppd." >&2; exit 1
        fi
        run_root install -m 0755 -o root -g root "$found_bin" /usr/bin/p2ppd
    else
        if ! [ -x /usr/bin/p2ppd ]; then
            echo "Error: no native p2ppd artifact available." >&2
            echo "Pass --native-binary PATH, --native-deb PATH, --package-url URL, or use --mode container." >&2
            exit 1
        fi
    fi

    local config_file="$CONFIG_DIR/node.conf"
    local env_file="$CONFIG_DIR/peeria-node.env"
    run_root install -d -m 0755 -o root -g root "$CONFIG_DIR"
    if [ "$ACTION" != "update" ] || [ ! -f "$config_file" ]; then
        cat > "$TMPDIR_WORK/node.conf" <<EOF
# Peeria Node configuration ($config_file)
# Edit and restart the service: sudo systemctl restart $SERVICE_NAME

data_dir=$DATA_DIR
listen_port=$LISTEN_PORT
dht_port=$DHT_PORT
http_bind=$HTTP_BIND
http_port=$HTTP_PORT
name=$NODE_NAME
backup_all=$BACKUP_ALL
# Share files placed in $DATA_DIR/shared (optional):
# auto_share=$DATA_DIR/shared
# auto_share_recursive=true
# UPnP discovery (off by default):
# upnp=false
# Optional seed-at-rest encryption key file (keep outside $DATA_DIR):
# seed_key_file=$CONFIG_DIR/seed.key
EOF
        run_root install -m 0644 -o root -g root "$TMPDIR_WORK/node.conf" "$config_file"
        run_root install -d -m 0755 -o root -g root "$DATA_DIR"
        run_root install -d -m 0755 -o root -g root "$DATA_DIR/shared"
    else
        # Preserve existing config but apply explicit port/name overrides.
        [ -n "$OPT_HTTP_PORT" ] || [ -n "$EXT_HTTP_PORT" ] && set_conf_key "$config_file" http_port "$HTTP_PORT"
        [ -n "$OPT_LISTEN_PORT" ] || [ -n "$EXT_LISTEN_PORT" ] && set_conf_key "$config_file" listen_port "$LISTEN_PORT"
        [ -n "$OPT_DHT_PORT" ] || [ -n "$EXT_DHT_PORT" ] && set_conf_key "$config_file" dht_port "$DHT_PORT"
        [ -n "$OPT_NAME" ] || [ -n "$EXT_NAME" ] && set_conf_key "$config_file" name "$NODE_NAME"
        [ -n "$OPT_BACKUP_ALL" ] || [ -n "$EXT_BACKUP_ALL" ] && set_conf_key "$config_file" backup_all "$BACKUP_ALL"
        [ -n "$OPT_HTTP_BIND" ] || [ -n "$EXT_HTTP_BIND" ] && set_conf_key "$config_file" http_bind "$HTTP_BIND"
    fi

    if [ -z "$API_TOKEN" ]; then
        API_TOKEN="$(openssl rand -hex 24)"
    fi
    cat > "$TMPDIR_WORK/peeria-node.env" <<EOF
PEERIA_API_TOKEN=$API_TOKEN
EOF
    run_root install -m 0600 -o root -g root "$TMPDIR_WORK/peeria-node.env" "$env_file"

    cat > "$TMPDIR_WORK/${SERVICE_NAME}" <<EOF
[Unit]
Description=Peeria Node ($INSTANCE_NAME)
Documentation=https://github.com/antzi/p2pp
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
DynamicUser=yes
StateDirectory=$INSTANCE_NAME
ConfigurationDirectory=$INSTANCE_NAME
ExecStart=/usr/bin/p2ppd --config $config_file
EnvironmentFile=-$env_file
# Optional seed-at-rest encryption key (store a 32-byte key outside $DATA_DIR):
# LoadCredential=seed_key:$CONFIG_DIR/seed.key
# Environment=PEERIA_SEED_KEY_FILE=%d/seed_key
Restart=on-failure
RestartSec=5
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
ReadWritePaths=$DATA_DIR
AmbientCapabilities=
CapabilityBoundingSet=

[Install]
WantedBy=multi-user.target
EOF
    run_root install -m 0644 -o root -g root "$TMPDIR_WORK/${SERVICE_NAME}" "$SERVICE_FILE"
    run_root systemctl daemon-reload
    run_root systemctl enable "$SERVICE_NAME" >/dev/null 2>&1 || true
    if [ "$ACTION" = "update" ]; then
        run_root systemctl restart "$SERVICE_NAME"
    else
        run_root systemctl restart "$SERVICE_NAME" 2>/dev/null || run_root systemctl start "$SERVICE_NAME"
    fi

    open_firewall_ports
    if ! wait_for_health; then
        echo "Inspect logs with: sudo journalctl -u $SERVICE_NAME -n 100 --no-pager" >&2
        exit 1
    fi
    print_success_native
}

print_success_native() {
    local host_ip
    host_ip="$(hostname -I 2>/dev/null | awk '{print $1}')"
    [ -n "$host_ip" ] || host_ip="<server-ip>"
    echo ""
    echo "Peeria Node installation complete"
    echo "  deployment  : native systemd"
    echo "  instance    : $INSTANCE_NAME"
    echo "  service     : $SERVICE_NAME"
    echo "  config      : $CONFIG_DIR/node.conf"
    echo "  env file    : $CONFIG_DIR/peeria-node.env (mode 600)"
    echo "  data dir    : $DATA_DIR"
    echo "  shared dir  : $DATA_DIR/shared"
    echo "  Web UI      : http://${host_ip}:${HTTP_PORT}/"
    echo "  API token   : $API_TOKEN"
    echo "  peer port   : ${LISTEN_PORT}/tcp"
    echo "  DHT port    : ${DHT_PORT}/udp"
    echo ""
    echo "Useful commands:"
    echo "  sudo systemctl status $SERVICE_NAME"
    echo "  sudo journalctl -u $SERVICE_NAME -f"
    echo "  sudo systemctl restart $SERVICE_NAME"
    echo ""
    echo "Health check: OK"
}

# =============================================================== CONTAINER ===
install_container() {
    local do_build=1
    if [ "$OPT_PULL" -eq 1 ]; then
        do_build=0
    elif [ ! -f "$REPO_ROOT/Dockerfile" ]; then
        echo "==> Dockerfile not found in $REPO_ROOT; will pull $IMAGE instead of building."
        do_build=0
    fi

    if ! command -v apt-get >/dev/null 2>&1; then
        echo "Error: this installer currently supports Debian/Ubuntu (apt-get) systems." >&2
        exit 1
    fi
    echo "==> Installing system dependencies (apt-get)..."
    run_root apt-get update -y
    run_root apt-get install -y --no-install-recommends ca-certificates curl openssl

    if ! command -v docker >/dev/null 2>&1; then
        echo "==> Installing Docker Engine..."
        if ! run_root apt-get install -y --no-install-recommends docker.io; then
            echo "Error: failed to install docker.io. Install Docker Engine and retry." >&2
            exit 1
        fi
        # Debian 13 splits the docker CLI into the docker-cli package, which
        # is only a Recommends of docker.io. Install it explicitly when
        # docker.io was installed with --no-install-recommends.
        if ! command -v docker >/dev/null 2>&1 && [ ! -x /usr/bin/docker ]; then
            run_root apt-get install -y --no-install-recommends docker-cli >/dev/null 2>&1 || true
        fi
    fi
    if ! command -v docker >/dev/null 2>&1 && [ ! -x /usr/bin/docker ]; then
        echo "Error: Docker CLI ('docker') is not available; install the docker-cli package and retry." >&2
        exit 1
    fi
    if command -v systemctl >/dev/null 2>&1; then
        run_root systemctl enable --now docker >/dev/null 2>&1 || true
    fi
    have_docker_access() { command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; }
    docker_cmd() { if have_docker_access; then docker "$@"; else run_root docker "$@"; fi; }
    standalone_compose_version() {
        command -v docker-compose >/dev/null 2>&1 || return 1
        local out=""
        if have_docker_access; then
            out="$(docker-compose version 2>&1 || true)"
        else
            out="$(run_root docker-compose version 2>&1 || true)"
        fi
        case "$out" in
            *"Compose version v2"*|*"Compose version 2"*|*"compose version v2"*|*"compose version 2"*) return 0 ;;
        esac
        return 1
    }
    compose_v2_available() {
        docker_cmd compose version >/dev/null 2>&1 && return 0
        standalone_compose_version
    }
    for _ in $(seq 1 20); do
        if have_docker_access || run_root docker info >/dev/null 2>&1; then break; fi
        sleep 0.5
    done
    if ! compose_v2_available; then
        echo "==> Installing Docker Compose v2..."
        for pkg in docker-compose-v2 docker-compose-plugin docker-compose; do
            if run_root apt-get install -y --no-install-recommends "$pkg" >/dev/null 2>&1; then
                if compose_v2_available; then break; fi
            fi
        done
    fi
    if ! compose_v2_available; then
        echo "Error: Docker Compose v2 ('docker compose' or 'docker-compose' v2) is not available." >&2
        exit 1
    fi
    if [ "$(id -u)" -ne 0 ] && id -u "$TARGET_USER" >/dev/null 2>&1; then
        if ! id -nG "$TARGET_USER" | tr ' ' '\n' | grep -qx docker; then
            run_root usermod -aG docker "$TARGET_USER" >/dev/null 2>&1 || true
            echo "    Added $TARGET_USER to the docker group (log out/in to run docker without sudo)."
        fi
    fi

    if [ -z "$API_TOKEN" ]; then API_TOKEN="$(openssl rand -hex 24)"; fi
    if [ -z "$NODE_NAME" ]; then NODE_NAME="Peeria Node ($(hostname -s 2>/dev/null || hostname || echo peeria))"; fi
    INSTALL_DIR="${INSTALL_DIR:-/opt/$INSTANCE_NAME}"
    CONTAINER_NAME="${CONTAINER_NAME:-$INSTANCE_NAME}"
    VOLUME_NAME="${VOLUME_NAME:-$INSTANCE_NAME-data}"
    ENV_FILE="$INSTALL_DIR/.env"

    echo "==> Preparing $INSTALL_DIR (instance $INSTANCE_NAME)"
    run_root install -d -o "$TARGET_USER" -g "$TARGET_GROUP" -m 0755 "$INSTALL_DIR"
    run_root install -d -o "$TARGET_USER" -g "$TARGET_GROUP" -m 0755 "$INSTALL_DIR/shared"
    run_root chmod a+rX "$INSTALL_DIR/shared" || true

    cat > "$TMPDIR_WORK/env.example" <<'EOF'
# Peeria Node example configuration.
# Copy this file to .env and adjust values, then run:
#   sudo docker compose up -d
PEERIA_IMAGE=antzi/peeria-node:latest
PEERIA_NAME=Peeria Node
PEERIA_HTTP_PORT=8787
PEERIA_HTTP_BIND=0.0.0.0
PEERIA_LISTEN_PORT=6881
PEERIA_DHT_PORT=6881
PEERIA_BACKUP_ALL=0
PEERIA_CACHE_QUOTA_MB=1024
PEERIA_AUTO_SHARE=/shared
PEERIA_AUTO_SHARE_RECURSIVE=1
PEERIA_API_TOKEN=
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
# Multi-instance identity/names (preserve on --update):
PEERIA_INSTANCE=peeria-node
PEERIA_CONTAINER_NAME=peeria-node
PEERIA_VOLUME_NAME=peeria-node-data
EOF

    cat > "$TMPDIR_WORK/.env" <<EOF
# Peeria Node deployment environment (generated by install-peeria-node.sh).
# Edit this file, then re-run:
#   sudo docker compose -p $INSTANCE_NAME -f $INSTALL_DIR/docker-compose.yml --env-file $INSTALL_DIR/.env up -d
PEERIA_DEPLOY_MODE=container
PEERIA_INSTANCE=$INSTANCE_NAME
PEERIA_CONTAINER_NAME=$CONTAINER_NAME
PEERIA_VOLUME_NAME=$VOLUME_NAME
PEERIA_IMAGE=$IMAGE
PEERIA_NAME=$NODE_NAME
PEERIA_HTTP_PORT=$HTTP_PORT
PEERIA_HTTP_BIND=$HTTP_BIND
PEERIA_LISTEN_PORT=$LISTEN_PORT
PEERIA_DHT_PORT=$DHT_PORT
PEERIA_BACKUP_ALL=$BACKUP_ALL
PEERIA_CACHE_QUOTA_MB=${PEERIA_CACHE_QUOTA_MB:-1024}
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
    container_name: ${PEERIA_CONTAINER_NAME:-peeria-node}
    restart: unless-stopped
    labels:
      peeria.role: "primary"
      peeria.instance: "${PEERIA_INSTANCE:-peeria-node}"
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
      PEERIA_BACKUP_ALL: ${PEERIA_BACKUP_ALL:-0}
      PEERIA_CACHE_QUOTA_MB: ${PEERIA_CACHE_QUOTA_MB:-1024}
      PEERIA_AUTO_SHARE: ${PEERIA_AUTO_SHARE:-/shared}
      PEERIA_AUTO_SHARE_RECURSIVE: ${PEERIA_AUTO_SHARE_RECURSIVE:-1}
      PEERIA_API_TOKEN: ${PEERIA_API_TOKEN:?set PEERIA_API_TOKEN in .env}
    volumes:
      - peeria-data:/data
      - ./shared:/shared:ro
    healthcheck:
      test: ["CMD-SHELL", "curl -fsS http://127.0.0.1:${PEERIA_HTTP_PORT:-8787}/api/health || exit 1"]
      interval: 30s
      timeout: 5s
      start_period: 20s
      retries: 3

volumes:
  peeria-data:
    name: ${PEERIA_VOLUME_NAME:-peeria-node-data}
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
        if docker_cmd compose version >/dev/null 2>&1; then
            docker_cmd compose -p "$INSTANCE_NAME" "${COMPOSE_FILES[@]}" --env-file "$ENV_FILE" "$@"
        elif have_docker_access; then
            docker-compose -p "$INSTANCE_NAME" "${COMPOSE_FILES[@]}" --env-file "$ENV_FILE" "$@"
        else
            run_root docker-compose -p "$INSTANCE_NAME" "${COMPOSE_FILES[@]}" --env-file "$ENV_FILE" "$@"
        fi
    }
    if docker_cmd compose version >/dev/null 2>&1; then
        COMPOSE_DISPLAY="sudo docker compose -p $INSTANCE_NAME ${COMPOSE_FILES[*]} --env-file $ENV_FILE"
    else
        COMPOSE_DISPLAY="sudo docker-compose -p $INSTANCE_NAME ${COMPOSE_FILES[*]} --env-file $ENV_FILE"
    fi

    if [ "$do_build" -eq 1 ]; then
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

    open_firewall_ports
    echo "==> Starting Peeria Node container ($CONTAINER_NAME)"
    compose_run up -d --remove-orphans
    if ! wait_for_health; then
        echo "Inspect logs with: sudo docker logs $CONTAINER_NAME" >&2
        exit 1
    fi
    print_success_container "$COMPOSE_DISPLAY"
}

print_success_container() {
    local compose_display="$1"
    local host_ip
    host_ip="$(hostname -I 2>/dev/null | awk '{print $1}')"
    [ -n "$host_ip" ] || host_ip="<server-ip>"
    echo ""
    echo "Peeria Node installation complete"
    echo "  deployment  : container (Compose)"
    echo "  instance    : $INSTANCE_NAME"
    echo "  container   : $CONTAINER_NAME"
    echo "  volume      : $VOLUME_NAME"
    echo "  install dir : $INSTALL_DIR"
    echo "  compose     : $INSTALL_DIR/docker-compose.yml"
    if [ "$COMPANION" = "1" ]; then
        echo "  compose+    : $INSTALL_DIR/docker-compose.companion.yml"
    fi
    echo "  env file    : $ENV_FILE (mode 600)"
    echo "  env example : $INSTALL_DIR/.env.example"
    echo "  shared dir  : $INSTALL_DIR/shared (read-only inside container; chmod a+r files)"
    echo "  Web UI      : http://${host_ip}:${HTTP_PORT}/"
    echo "  API token   : $API_TOKEN"
    echo "  peer port   : ${LISTEN_PORT}/tcp"
    echo "  DHT port    : ${DHT_PORT}/udp"
    if [ "$COMPANION" = "1" ]; then
        echo "  companion   : SSH ${PUBLIC_HOST}:${SSH_PORT}, parent tunnel ${PUBLIC_HOST}:${TUNNEL_PORT}"
        echo "  pair helper : scripts/peeria-companion.py pair --node-url http://${PUBLIC_HOST}:${HTTP_PORT} --token \"$API_TOKEN\""
    fi
    echo ""
    echo "Useful commands:"
    echo "  $compose_display logs -f"
    echo "  $compose_display restart"
    echo "  $compose_display pull && $compose_display up -d"
    echo "  sudo docker logs $CONTAINER_NAME"
    echo ""
    echo "Health check: OK"
}

if [ "$DEPLOY_MODE" = "native" ]; then
    install_native
else
    install_container
fi
