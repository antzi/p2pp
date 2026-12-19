#!/bin/bash
# Developer entry point for the Peeria Node multi-peer testbed.
#
# Builds nothing by default: point P2PPD at an existing p2ppd binary or use
# --p2ppd, and pass --scenario smoke|social|offline|all / --keep to run.py.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
P2PPD="${P2PPD:-}"
ARGS=()

while [ "$#" -gt 0 ]; do
    case "$1" in
        --p2ppd)
            shift
            [ "$#" -gt 0 ] || { echo "--p2ppd needs a path" >&2; exit 2; }
            P2PPD="$1"
            shift
            ;;
        --p2ppd=*)
            P2PPD="${1#--p2ppd=}"
            shift
            ;;
        --help|-h)
            echo "usage: $0 [--p2ppd PATH] [--scenario smoke|social|offline|device|sync|endorse|companion|mirror|mailbox|hardening|all] [--sshd-bin PATH] [--keep]"
            echo "If --p2ppd is omitted, build/server/p2ppd is used when present."
            echo "The companion, mirror, mailbox and hardening scenarios need openssh-server/sshd plus ssh/ssh-keygen/openssl."
            exit 0
            ;;
        *)
            ARGS+=("$1")
            shift
            ;;
    esac
done

if [ -z "$P2PPD" ]; then
    for candidate in \
        "$ROOT/build/server/p2ppd" \
        "$ROOT/build/server/Release/p2ppd" \
        "$ROOT/build/server/Debug/p2ppd"
    do
        if [ -x "$candidate" ]; then
            P2PPD="$candidate"
            break
        fi
    done
fi

if [ -z "$P2PPD" ] || [ ! -x "$P2PPD" ]; then
    cat >&2 <<EOF
p2ppd binary not found.
Build it first, for example:
  cmake -S "$ROOT" -B "$ROOT/build" -DP2PP_NO_DESKTOP=ON -DP2PP_QML_UI=OFF
  cmake --build "$ROOT/build" --target p2ppd -j"\$(nproc)"
or pass --p2ppd /path/to/p2ppd
EOF
    exit 1
fi

exec python3 "$ROOT/tests/multi_peer/run.py" --p2ppd "$P2PPD" "${ARGS[@]}"
