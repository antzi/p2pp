#!/usr/bin/env bash
# Install/update the Peeria release announcer timer on the system Peeria Node VPS.
# Usage: scripts/install-release-announcer.sh [--host HOST] [--run-now]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST="${PEERIA_SYSTEM_HOST:-185.239.208.220}"
RUN_NOW=0
while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST="${2:?--host requires a value}"; shift 2 ;;
        --host=*) HOST="${1#*=}"; shift ;;
        --run-now) RUN_NOW=1; shift ;;
        -h|--help) sed -n '2,3p' "$0"; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
scp -q "$ROOT/scripts/peeria-announce-release.py" \
       "$ROOT/scripts/peeria-release-announcer.service" \
       "$ROOT/scripts/peeria-release-announcer.timer" "$HOST:/tmp/"
ssh "$HOST" 'set -e; sudo -n install -d -m 700 /var/lib/peeria-release-announcer; sudo -n install -m 755 /tmp/peeria-announce-release.py /usr/local/bin/peeria-announce-release.py; sudo -n install -m 644 /tmp/peeria-release-announcer.service /etc/systemd/system/peeria-release-announcer.service; sudo -n install -m 644 /tmp/peeria-release-announcer.timer /etc/systemd/system/peeria-release-announcer.timer; rm -f /tmp/peeria-announce-release.py /tmp/peeria-release-announcer.service /tmp/peeria-release-announcer.timer; sudo -n systemctl daemon-reload; sudo -n systemctl enable --now peeria-release-announcer.timer'
if [ "$RUN_NOW" -eq 1 ]; then
    ssh "$HOST" 'sudo -n systemctl start peeria-release-announcer.service; sudo -n systemctl status peeria-release-announcer.service --no-pager -l | tail -20'
fi
echo "Release announcer installed on $HOST"
