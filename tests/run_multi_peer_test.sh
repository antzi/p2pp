#!/bin/bash
# Multi-peer scenario smoke test for Peeria Node (p2ppd).
# Usage: run_multi_peer_test.sh /path/to/p2ppd [run.py options]
set -euo pipefail

if [ "$#" -lt 1 ]; then
    echo "usage: $0 /path/to/p2ppd [--scenario NAME] [--keep]" >&2
    exit 2
fi

P2PPD="$1"
shift
HERE="$(cd "$(dirname "$0")" && pwd)"

exec python3 "$HERE/multi_peer/run.py" --p2ppd "$P2PPD" "$@"
