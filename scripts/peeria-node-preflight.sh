#!/usr/bin/env bash
#
# Read-only Peeria Node host inventory / conflict preflight helper.
#
# Detects existing native installs (config/systemd/data dirs), container
# installs (.env files), Docker containers/volumes and running p2ppd
# processes, and provides port/name availability checks for install and child
# provisioning scripts.
#
# Environment overrides are intended for tests/containers:
#   PEERIA_PREFLIGHT_ETC_ROOT, PEERIA_PREFLIGHT_VAR_ROOT,
#   PEERIA_PREFLIGHT_INSTALL_ROOT, PEERIA_PREFLIGHT_SYSTEMD_ROOTS,
#   PEERIA_PREFLIGHT_DOCKER_BIN, PEERIA_PREFLIGHT_SS_BIN,
#   PEERIA_PREFLIGHT_PROC_ROOT
#
# Commands:
#   peeria-node-preflight.sh [inventory] [--json]   List detected Peeria resources
#   peeria-node-preflight.sh has-primary            Exit 0 when a primary exists
#   peeria-node-preflight.sh name-exists NAME       Exit 0 when NAME/container/volume/native dir is used
#   peeria-node-preflight.sh port-free tcp|udp PORT Exit 0 when port is free
set -euo pipefail

ETC_ROOT="${PEERIA_PREFLIGHT_ETC_ROOT:-/etc}"
VAR_ROOT="${PEERIA_PREFLIGHT_VAR_ROOT:-/var/lib}"
INSTALL_ROOT="${PEERIA_PREFLIGHT_INSTALL_ROOT:-/opt}"
SYSTEMD_ROOTS="${PEERIA_PREFLIGHT_SYSTEMD_ROOTS:-/etc/systemd/system:/usr/lib/systemd/system:/lib/systemd/system}"
DOCKER_BIN="${PEERIA_PREFLIGHT_DOCKER_BIN:-docker}"
SS_BIN="${PEERIA_PREFLIGHT_SS_BIN:-ss}"
PROC_ROOT="${PEERIA_PREFLIGHT_PROC_ROOT:-/proc}"

conf_value() {
    local file="$1" key="$2" default="${3:-}"
    [ -r "$file" ] || { printf '%s' "$default"; return 0; }
    local value
    value="$(awk -v key="$key" '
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
        }' "$file")"
    printf '%s' "${value:-$default}"
}

native_lines() {
    local dir service_file config instance data_dir real data http listen dht cfg_candidate found
    local -a configs=()
    if [ -f "$ETC_ROOT/peeria-node/node.conf" ]; then
        configs+=("$ETC_ROOT/peeria-node/node.conf")
    fi
    shopt -s nullglob
    for cfg_candidate in "$ETC_ROOT"/peeria-node-*/node.conf; do
        configs+=("$cfg_candidate")
    done
    shopt -u nullglob
    for real in "${configs[@]}"; do
        dir="$(dirname "$real")"
        instance="$(basename "$dir")"
        service_file=""
        local root
        IFS=':' read -r -a roots <<< "$SYSTEMD_ROOTS"
        for root in "${roots[@]}"; do
            if [ -f "$root/${instance}.service" ]; then
                service_file="$root/${instance}.service"
                break
            fi
        done
        data_dir="$(conf_value "$real" data_dir "$VAR_ROOT/$instance")"
        http="$(conf_value "$real" http_port "8787")"
        listen="$(conf_value "$real" listen_port "6881")"
        dht="$(conf_value "$real" dht_port "6881")"
        [ -n "$service_file" ] || service_file="-"
        printf 'NATIVE\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
            "$instance" "${instance}.service" "$dir" "$service_file" \
            "$data_dir" "$http" "$listen" "$dht"
        found=1
    done
    # Unit files without a corresponding config directory still count as an install.
    local root unit instance
    IFS=':' read -r -a roots <<< "$SYSTEMD_ROOTS"
    for root in "${roots[@]}"; do
        shopt -s nullglob
        for unit in "$root"/peeria-node*.service; do
            instance="$(basename "$unit" .service)"
            local seen=0
            for real in "${configs[@]}"; do
                [ "$(basename "$(dirname "$real")")" = "$instance" ] && seen=1 && break
            done
            [ "$seen" -eq 1 ] && continue
            printf 'NATIVE\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
                "$instance" "${instance}.service" "$ETC_ROOT/$instance" "$unit" \
                "$VAR_ROOT/$instance" "8787" "6881" "6881"
        done
        shopt -u nullglob
    done
}

container_dir_lines() {
    local dir env_file instance container volume http listen dht service_file
    shopt -s nullglob
    for dir in "$INSTALL_ROOT"/peeria-node*; do
        env_file="$dir/.env"
        [ -f "$env_file" ] || continue
        instance="$(conf_value "$env_file" PEERIA_INSTANCE "$(basename "$dir")")"
        container="$(conf_value "$env_file" PEERIA_CONTAINER_NAME "")"
        volume="$(conf_value "$env_file" PEERIA_VOLUME_NAME "")"
        if [ -z "$container" ]; then
            if [ "$(basename "$dir")" = "peeria-node" ]; then
                container="peeria-node"
            else
                container="peeria-node"
            fi
        fi
        if [ -z "$volume" ]; then
            if [ "$(basename "$dir")" = "peeria-node" ]; then
                volume="peeria-node-data"
            else
                volume="peeria-node-data"
            fi
        fi
        http="$(conf_value "$env_file" PEERIA_HTTP_PORT "8787")"
        listen="$(conf_value "$env_file" PEERIA_LISTEN_PORT "6881")"
        dht="$(conf_value "$env_file" PEERIA_DHT_PORT "6881")"
        service_file="$dir/docker-compose.yml"
        printf 'CONTAINER_INSTALL\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
            "$instance" "$container" "$volume" "$service_file" "$dir" "$http" "$listen" "$dht"
    done
    shopt -u nullglob
}

docker_available() {
    command -v "$DOCKER_BIN" >/dev/null 2>&1 || [ -x "$DOCKER_BIN" ] || return 1
    "$DOCKER_BIN" info >/dev/null 2>&1
}

docker_lines() {
    docker_available || return 0
    local name role instance worker
    while IFS='|' read -r name role instance worker; do
        [ -n "$name" ] || continue
        if [ "$role" = "primary" ] || [ "$name" = "peeria-node" ] ||
           { [ "${name#peeria-node-}" != "$name" ] && [ "${name#peeria-worker-}" = "$name" ]; }; then
            printf 'DOCKER_PRIMARY\t%s\t%s\t%s\n' "${instance:-$name}" "$name" "${role:-legacy}"
        elif [ "$role" = "worker" ] || [ -n "$worker" ] || [ "${name#peeria-worker-}" != "$name" ]; then
            printf 'DOCKER_WORKER\t%s\t%s\n' "$name" "${worker:--}"
        fi
    done < <("$DOCKER_BIN" ps -a --format '{{.Names}}|{{.Label "peeria.role"}}|{{.Label "peeria.instance"}}|{{.Label "peeria.worker_id"}}' 2>/dev/null || true)

    local vol
    while IFS= read -r vol; do
        [ -n "$vol" ] || continue
        case "$vol" in
            peeria-node-data|peeria-node-*-data)
                printf 'DOCKER_VOLUME\t%s\n' "$vol" ;;
        esac
    done < <("$DOCKER_BIN" volume ls --format '{{.Name}}' 2>/dev/null || true)
}

process_lines() {
    local proc cmd pid
    [ -d "$PROC_ROOT" ] || return 0
    shopt -s nullglob
    for proc in "$PROC_ROOT"/[0-9]*; do
        [ -r "$proc/cmdline" ] || continue
        cmd="$(tr '\0' ' ' < "$proc/cmdline" 2>/dev/null || true)"
        case " $cmd " in
            *" p2ppd "*|*"/p2ppd "*)
                pid="$(basename "$proc")"
                printf 'PROCESS\t%s\t%s\n' "$pid" "$cmd" ;;
        esac
    done
    shopt -u nullglob
}

inventory_lines() {
    native_lines
    container_dir_lines
    docker_lines
    process_lines
}

has_primary() {
    local kind rest
    while IFS=$'\t' read -r kind rest; do
        case "$kind" in
            NATIVE|CONTAINER_INSTALL|DOCKER_PRIMARY) return 0 ;;
        esac
    done < <(inventory_lines)
    return 1
}

name_exists() {
    local wanted="$1"
    local kind a b c d e f g h rest
    while IFS=$'\t' read -r kind a b c d e f g h rest; do
        case "$kind" in
            NATIVE)
                # instance, service, config dir, unit file, data dir
                if [ "$a" = "$wanted" ] || [ "$b" = "${wanted}.service" ] || \
                   [ "$c" = "$ETC_ROOT/$wanted" ] || [ "$d" = "${wanted}.service" ] || \
                   [ "$c" = "$wanted" ] || [ "$e" = "$VAR_ROOT/$wanted" ] || [ "$e" = "$wanted" ]; then
                    return 0
                fi ;;
            CONTAINER_INSTALL)
                # instance, container, volume, compose, dir
                if [ "$a" = "$wanted" ] || [ "$b" = "$wanted" ] || [ "$c" = "$wanted" ] || \
                   [ "$d" = "$wanted" ] || [ "$e" = "$wanted" ]; then
                    return 0
                fi ;;
            DOCKER_PRIMARY)
                if [ "$a" = "$wanted" ] || [ "$b" = "$wanted" ]; then return 0; fi ;;
            DOCKER_WORKER)
                if [ "$a" = "$wanted" ]; then return 0; fi ;;
            DOCKER_VOLUME)
                if [ "$a" = "$wanted" ]; then return 0; fi ;;
        esac
    done < <(inventory_lines)
    # Filesystem-native names are also conflicts even without a config file.
    [ -e "$ETC_ROOT/$wanted" ] || [ -e "$VAR_ROOT/$wanted" ] && return 0
    return 1
}

port_in_use_proc() {
    local proto="$1" port="$2" hex
    hex="$(printf '%04X' "$port")"
    local file
    local -a files=()
    if [ "$proto" = "tcp" ]; then
        files=("$PROC_ROOT/net/tcp" "$PROC_ROOT/net/tcp6")
    else
        files=("$PROC_ROOT/net/udp" "$PROC_ROOT/net/udp6")
    fi
    for file in "${files[@]}"; do
        [ -r "$file" ] || continue
        while read -r _ _ _ _ local_addr _ _ _ _ state _; do
            [ "$local_addr" = "local_address" ] && continue
            [ -n "$local_addr" ] || continue
            local p="${local_addr##*:}"
            [ "$p" = "$hex" ] || continue
            if [ "$proto" = "udp" ] || [ "$state" = "0A" ]; then
                return 0
            fi
        done < "$file"
    done
    return 1
}

port_in_use() {
    local proto="$1" port="$2"
    if command -v "$SS_BIN" >/dev/null 2>&1 || [ -x "$SS_BIN" ]; then
        local flag="-ltn"
        [ "$proto" = "udp" ] && flag="-lun"
        local out
        out="$("$SS_BIN" -H "$flag" 2>/dev/null | awk -v port="$port" '
            {
                addr=$4
                n=split(addr, parts, ":")
                if (parts[n] == port) { found=1 }
            }
            END { exit(found ? 0 : 1) }')" && return 0
    fi
    port_in_use_proc "$proto" "$port"
}

json_escape() {
    printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g; s/	/\\t/g'
}

inventory_json() {
    local first=1 kind a b c d e f g h rest
    printf '{"instances":['
    while IFS=$'\t' read -r kind a b c d e f g h rest; do
        [ "$first" -eq 1 ] || printf ','
        first=0
        case "$kind" in
            NATIVE)
                printf '{"kind":"native","instance":"%s","service":"%s","config_dir":"%s","service_file":"%s","data_dir":"%s","http_port":%s,"listen_port":%s,"dht_port":%s}' \
                    "$(json_escape "$a")" "$(json_escape "$b")" "$(json_escape "$c")" "$(json_escape "$d")" \
                    "$(json_escape "$e")" "$f" "$g" "$h" ;;
            CONTAINER_INSTALL)
                printf '{"kind":"container_install","instance":"%s","container":"%s","volume":"%s","compose":"%s","install_dir":"%s","http_port":%s,"listen_port":%s,"dht_port":%s}' \
                    "$(json_escape "$a")" "$(json_escape "$b")" "$(json_escape "$c")" "$(json_escape "$d")" \
                    "$(json_escape "$e")" "$f" "$g" "$h" ;;
            DOCKER_PRIMARY)
                printf '{"kind":"docker_primary","instance":"%s","container":"%s","role":"%s"}' \
                    "$(json_escape "$a")" "$(json_escape "$b")" "$(json_escape "$c")" ;;
            DOCKER_WORKER)
                printf '{"kind":"docker_worker","container":"%s","worker_id":"%s"}' \
                    "$(json_escape "$a")" "$(json_escape "$b")" ;;
            DOCKER_VOLUME)
                printf '{"kind":"docker_volume","volume":"%s"}' "$(json_escape "$a")" ;;
            PROCESS)
                printf '{"kind":"process","pid":%s,"cmdline":"%s"}' "$a" "$(json_escape "$b")" ;;
            *)
                printf '{"kind":"%s"}' "$(json_escape "$kind")" ;;
        esac
    done < <(inventory_lines)
    printf ']}\n'
}

command="${1:-inventory}"
case "$command" in
    inventory|list)
        if [ "${2:-}" = "--json" ]; then
            inventory_json
        else
            inventory_lines
        fi
        ;;
    has-primary)
        has_primary && exit 0 || exit 1
        ;;
    name-exists)
        [ -n "${2:-}" ] || { echo "usage: $0 name-exists NAME" >&2; exit 2; }
        name_exists "$2" && exit 0 || exit 1
        ;;
    port-free)
        proto="${2:-}"
        port="${3:-}"
        case "$proto" in tcp|udp) ;; *) echo "usage: $0 port-free tcp|udp PORT" >&2; exit 2 ;; esac
        case "$port" in ''|*[!0-9]*) echo "invalid port" >&2; exit 2 ;; esac
        if [ "$port" -lt 1 ] || [ "$port" -gt 65535 ]; then exit 2; fi
        if port_in_use "$proto" "$port"; then exit 1; else exit 0; fi
        ;;
    -h|--help|help)
        sed -n '1,30p' "$0"
        ;;
    *)
        echo "Unknown command: $command" >&2
        exit 2
        ;;
esac
