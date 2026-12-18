#!/bin/bash
# Smoke test for the headless Peeria Node (p2ppd) HTTP API.
# Usage: run_node_api_test.sh /path/to/p2ppd
set -euo pipefail

P2PPD="${1:?usage: run_node_api_test.sh /path/to/p2ppd}"
[ -x "$P2PPD" ] || { echo "p2ppd not executable: $P2PPD" >&2; exit 1; }

TMPDIR="$(mktemp -d "${TMPDIR:-/tmp}/peeria-node-test.XXXXXX")"
DATA="$TMPDIR/data"
SHARE="$TMPDIR/share"
LOG="$TMPDIR/node.log"
mkdir -p "$SHARE"
printf 'peeria node smoke test payload\n' > "$SHARE/sample.txt"

read -r PEER_PORT HTTP_PORT < <(python3 - <<'PY'
import socket
ports = []
for _ in range(2):
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    ports.append(s.getsockname()[1])
    s.close()
print(ports[0], ports[1])
PY
)

BASE="http://127.0.0.1:$HTTP_PORT"
PK="$(printf 'aa%.0s' $(seq 1 32))"
PID=""

cleanup() {
    if [ -n "$PID" ] && kill -0 "$PID" 2>/dev/null; then
        kill -TERM "$PID" 2>/dev/null || true
        for _ in $(seq 1 50); do kill -0 "$PID" 2>/dev/null || break; sleep 0.1; done
        kill -9 "$PID" 2>/dev/null || true
    fi
    rm -rf "$TMPDIR"
}
trap cleanup EXIT

wait_health() {
    local i
    for i in $(seq 1 150); do
        if curl -fsS --max-time 1 "$BASE/api/health" >/dev/null 2>&1; then
            return 0
        fi
        sleep 0.2
    done
    echo "node did not become healthy; log:" >&2
    cat "$LOG" >&2 || true
    return 1
}

start_node() {
    "$P2PPD" \
        --data-dir "$DATA" \
        --listen-port "$PEER_PORT" --dht-port "$PEER_PORT" \
        --http-bind 127.0.0.1 --http-port "$HTTP_PORT" \
        "$@" >>"$LOG" 2>&1 &
    PID=$!
    wait_health
}

post() {
    curl -fsS -X POST -H 'Content-Type: application/json' -d "$2" "$BASE$1"
}

json() {
    python3 -c "import json,sys; d=json.load(sys.stdin); $1"
}

stop_node() {
    kill -TERM "$PID"
    for _ in $(seq 1 100); do kill -0 "$PID" 2>/dev/null || break; sleep 0.1; done
    if kill -0 "$PID" 2>/dev/null; then
        echo "node did not stop on SIGTERM" >&2
        return 1
    fi
    wait "$PID" 2>/dev/null || true
    PID=""
}

echo "[1/6] start node with auto-share"
start_node --name "Test Node" --auto-share "$SHARE"

json '
assert d["ok"] and d["profile_name"] == "Test Node", d
assert len(d["identity_pk"]) == 64
assert d["auto_share"]["enabled"] and d["auto_share"]["folder"] == "'"$SHARE"'"
names = [t["name"] for t in d["torrents"]]
assert "sample.txt" in names, names
' < <(curl -fsS "$BASE/api/state")
echo "  ok: state, identity, auto-share seed"

echo "[2/6] publish profile and add contact"
json 'assert d["ok"] and d["profile_published"] and d["profile_magnet"].startswith("magnet:?")' \
    < <(post /api/profile '{"name":"Test Node","publish":true}')
post /api/contacts '{"pk":"'"$PK"'","name":"Alice","auto_download":false}' >/dev/null
json '
assert len(d["contacts"]) == 1 and d["contacts"][0]["name"] == "Alice"
assert d["contacts"][0]["auto_download"] is False
assert d["profile_published"] and d["profile_magnet"].startswith("magnet:?")
' < <(curl -fsS "$BASE/api/state")
echo "  ok: profile published, contact stored"

echo "[3/6] backup-all, posts, media, messages and sharing"
post /api/settings '{"backup_all":true}' >/dev/null
json 'assert d["backup_all"] and d["contacts"][0]["auto_download"]' < <(curl -fsS "$BASE/api/state")

# Text-only post
post /api/posts '{"text":"hello post"}' >/dev/null
json '
assert any(p["self"] and p["text"] == "hello post" and p["media"] == [] for p in d["posts"])
' < <(curl -fsS "$BASE/api/state")

# Post with an independently seeded media attachment
post /api/posts '{"text":"post with file","media":[{"path":"'"$SHARE"'/sample.txt","name":"sample.txt"}]}' >/dev/null
MIH=$(curl -fsS "$BASE/api/state" | python3 -c '
import json,sys
d=json.load(sys.stdin)
p=[p for p in d["posts"] if p["text"] == "post with file"][0]
assert p["media"][0]["kind"] == "text" and p["media"][0]["available"]
print(p["media"][0]["infohash"])
')
curl -fsS "$BASE/api/media/$MIH" | grep -q "peeria node smoke test payload"
CODE=$(curl -s -o "$TMPDIR/range.bin" -D "$TMPDIR/range.hdr" -w '%{http_code}' \
    -H 'Range: bytes=0-5' "$BASE/api/media/$MIH")
[ "$CODE" = "206" ] || { echo "expected 206 for media range, got $CODE" >&2; exit 1; }
grep -q "Content-Range: bytes 0-5/" "$TMPDIR/range.hdr" || { echo "missing Content-Range" >&2; exit 1; }

# Chat message with embedded media
post /api/messages '{"peer":"'"$PK"'","text":"look at this","media":[{"path":"'"$SHARE"'/sample.txt"}]}' >/dev/null
post /api/messages '{"peer":"'"$PK"'","text":"hello from node test"}' >/dev/null
json '
msgs = [m for m in d["messages"] if m["text"] == "look at this"]
assert msgs and msgs[0]["outgoing"] and msgs[0]["media"][0]["kind"] == "text" and msgs[0]["media"][0]["available"]
assert any(m["text"] == "hello from node test" and m["outgoing"] for m in d["messages"])
' < <(curl -fsS "$BASE/api/state")

post /api/share '{"path":"'"$SHARE"'/sample.txt","name":"Shared Sample"}' \
    | json 'assert d["ok"] and d["magnet"].startswith("magnet:?")'
json '
assert any(t["name"] == "Shared Sample" and t["is_seed"] for t in d["torrents"])
' < <(curl -fsS "$BASE/api/state")
echo "  ok: backup-all, posts, media streaming/range, embedded message media, share"

echo "[4/6] stop and restart (persistence)"
IDENTITY=$(curl -fsS "$BASE/api/state" | python3 -c 'import json,sys; print(json.load(sys.stdin)["identity_pk"])')
stop_node
start_node
json '
assert d["identity_pk"] == "'"$IDENTITY"'"
assert d["profile_name"] == "Test Node"
assert d["profile_published"] and d["profile_magnet"].startswith("magnet:?")
assert d["backup_all"] is True
assert d["auto_share"]["enabled"] and d["auto_share"]["folder"] == "'"$SHARE"'"
assert len(d["contacts"]) == 1 and d["contacts"][0]["name"] == "Alice"
assert any(p["self"] and p["text"] == "hello post" for p in d["posts"])
assert any(p["text"] == "post with file" and p["media"][0]["available"] for p in d["posts"])
assert any(m["text"] == "look at this" and m["media"][0]["available"] for m in d["messages"])
assert any(m["text"] == "hello from node test" for m in d["messages"])
assert any(t["name"] == "Shared Sample" and t["is_seed"] for t in d["torrents"])
' < <(curl -fsS "$BASE/api/state")
echo "  ok: identity, profile, auto-share, backup-all, contacts, posts, messages and seeds persisted"

echo "[5/6] reject invalid input"
CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' \
    -d '{"pk":"not-a-key","name":"Bad"}' "$BASE/api/contacts")
[ "$CODE" = "400" ] || { echo "expected 400 for invalid contact, got $CODE" >&2; exit 1; }
CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' \
    -d '{not json' "$BASE/api/contacts")
[ "$CODE" = "400" ] || { echo "expected 400 for malformed JSON, got $CODE" >&2; exit 1; }
echo "  ok: validation errors return 400"

echo "[6/6] web UI and graceful shutdown"
HTML=$(curl -fsS "$BASE/")
case "$HTML" in
    *Peeria*) ;;
    *) echo "web UI missing branding" >&2; exit 1 ;;
esac
stop_node
echo "  ok: web UI served, SIGTERM shutdown clean"
echo "test_node_api: all checks passed"
