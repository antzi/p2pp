#!/usr/bin/env bash
# Deploy the static Peeria websites to the existing VPS with Caddy.
# Usage: ./website/deploy-vps.sh [--host HOST] [--tls]
# Default host is the existing Contabo VPS SSH alias (185.239.208.220, deploy user).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HOST="${PEERIA_WEB_HOST:-185.239.208.220}"
USE_TLS=0
while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST="${2:?--host requires a value}"; shift 2 ;;
        --host=*) HOST="${1#*=}"; shift ;;
        --tls) USE_TLS=1; shift ;;
        -h|--help) sed -n '2,5p' "$0"; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

CONFIG="$ROOT/vps/Caddyfile.http"
if [ "$USE_TLS" -eq 1 ]; then
    CONFIG="$ROOT/vps/Caddyfile"
fi

echo "==> Ensuring Caddy and rsync are installed on $HOST"
ssh "$HOST" 'if ! command -v caddy >/dev/null 2>&1 || ! command -v rsync >/dev/null 2>&1; then sudo -n apt-get update && sudo -n env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends caddy rsync; fi'

echo "==> Preparing /var/www directories"
ssh "$HOST" 'sudo -n install -d -o deploy -g deploy -m 755 /var/www/peeria.social /var/www/peeria.net'

echo "==> Syncing peeria.social"
rsync -az --delete --chmod=D755,F644 "$ROOT/peeria.social/" "$HOST:/var/www/peeria.social/"

echo "==> Syncing peeria.net"
rsync -az --delete --chmod=D755,F644 "$ROOT/peeria.net/" "$HOST:/var/www/peeria.net/"

echo "==> Installing anonymous language preference collector"
ssh "$HOST" 'sudo -n install -d -m 755 /usr/local/lib/peeria'
ssh "$HOST" 'sudo -n tee /usr/local/lib/peeria/lang-pref-server.py >/dev/null' < "$ROOT/lang-pref-server.py"
ssh "$HOST" 'sudo -n chmod 755 /usr/local/lib/peeria/lang-pref-server.py && sudo -n tee /etc/systemd/system/peeria-lang-pref.service >/dev/null' < "$ROOT/vps/peeria-lang-pref.service"
ssh "$HOST" 'sudo -n systemctl daemon-reload && sudo -n systemctl enable peeria-lang-pref.service >/dev/null && sudo -n systemctl restart peeria-lang-pref.service && systemctl is-active --quiet peeria-lang-pref.service && for i in $(seq 1 40); do curl -fsS http://127.0.0.1:8790/health >/dev/null 2>&1 && exit 0; sleep 0.25; done; echo "peeria-lang-pref health check failed" >&2; exit 1'

echo "==> Installing Caddy configuration ($([ "$USE_TLS" -eq 1 ] && echo production-TLS || echo initial-HTTP))"
ssh "$HOST" 'sudo -n tee /etc/caddy/Caddyfile >/dev/null' < "$CONFIG"
ssh "$HOST" 'sudo -n caddy validate --config /etc/caddy/Caddyfile && sudo -n systemctl enable caddy >/dev/null && sudo -n systemctl reload-or-restart caddy && systemctl is-active --quiet caddy'

if ssh "$HOST" 'command -v ufw >/dev/null 2>&1 && sudo -n ufw status 2>/dev/null | grep -qi "Status: active"'; then
    echo "==> Opening HTTP/HTTPS in UFW"
    ssh "$HOST" 'sudo -n ufw allow 80/tcp >/dev/null && sudo -n ufw allow 443/tcp >/dev/null'
fi

echo "==> Local verification"
if [ "$USE_TLS" -eq 1 ]; then
    ssh "$HOST" 'curl -fsSk --resolve peeria.social:443:127.0.0.1 https://peeria.social/ | grep -q "Peeria" && echo "peeria.social: OK"; curl -fsSk --resolve peeria.net:443:127.0.0.1 https://peeria.net/ | grep -q "peeria.social" && echo "peeria.net: OK"'
else
    ssh "$HOST" 'curl -fsS -H "Host: peeria.social" http://127.0.0.1/ | grep -q "Peeria" && echo "peeria.social: OK"; curl -fsS -H "Host: peeria.net" http://127.0.0.1/ | grep -q "peeria.social" && echo "peeria.net: OK"'
fi

if [ "$USE_TLS" -eq 1 ]; then
    echo "Deployed with automatic HTTPS. Verify public access at https://peeria.social/ and https://peeria.net/."
else
    echo "Deployed HTTP-only. DNS must point peeria.social/peeria.net to $HOST before public traffic or --tls issuance works."
fi
