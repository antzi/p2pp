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
UNIX_SOCK="$TMPDIR/peeria.sock"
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
        --unix-socket "$UNIX_SOCK" \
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

echo "[1/7] start node with auto-share and Unix socket API"
start_node --name "Test Node" --auto-share "$SHARE"

json '
assert d["ok"] and d["profile_name"] == "Test Node", d
assert len(d["identity_pk"]) == 64
assert d["auto_share"]["enabled"] and d["auto_share"]["folder"] == "'"$SHARE"'"
' < <(curl -fsS "$BASE/api/state")
curl -fsS "$BASE/api/catalog/collections?limit=200" | json '
assert any(c["title"] == "sample.txt" and c["complete"] for c in d["collections"]), d
'
curl -fsS "$BASE/api/catalog/feed?limit=50" | json '
assert any(e.get("kind") == "post" and
           any(m.get("name") == "sample.txt" for m in e.get("media", []))
           for e in d["entries"]), d
'

[ -S "$UNIX_SOCK" ] || { echo "unix socket not created" >&2; exit 1; }
json 'assert d["ok"] and d["status"] == "ok"' < <(curl -fsS --unix-socket "$UNIX_SOCK" http://localhost/api/health)
json 'assert d["profile_name"] == "Test Node" and len(d["identity_pk"]) == 64' \
    < <(curl -fsS --unix-socket "$UNIX_SOCK" http://localhost/api/state)
echo "  ok: state, identity, auto-share seed, Unix-domain HTTP API"

echo "[2/7] publish profile, add contact and SSE push"
SSE_FILE="$TMPDIR/sse.txt"
curl -sN --max-time 5 "$BASE/api/events" > "$SSE_FILE" 2>/dev/null &
SSE_PID=$!
sleep 0.5
json 'assert d["ok"] and d["profile_published"] and len(d["profile_entry_id"]) == 64' \
    < <(post /api/profile '{"name":"Test Node","publish":true}')
post /api/contacts '{"pk":"'"$PK"'","name":"Alice","auto_download":false}' >/dev/null
json '
assert len(d["contacts"]) == 1 and d["contacts"][0]["name"] == "Alice"
assert d["contacts"][0]["auto_download"] is False
assert d["profile_published"] and len(d["profile_entry_id"]) == 64
' < <(curl -fsS "$BASE/api/state")
wait $SSE_PID 2>/dev/null || true
grep -q "event: hello" "$SSE_FILE" || { echo "SSE missing hello event" >&2; cat "$SSE_FILE" >&2; exit 1; }
grep -q "event: activity" "$SSE_FILE" || { echo "SSE missing activity event" >&2; cat "$SSE_FILE" >&2; exit 1; }
grep -q "Profile published" "$SSE_FILE" || { echo "SSE missing profile activity payload" >&2; cat "$SSE_FILE" >&2; exit 1; }
# Keepalive comments also keep HTTP streaming alive.
grep -q ": keepalive" "$SSE_FILE" || true
echo "  ok: profile published, contact stored, SSE event stream works"

echo "[3/7] backup-all, posts, media, messages and sharing"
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
assert len(msgs[0]["media"][0].get("collection", "")) == 64 and msgs[0]["media"][0].get("path")
assert any(m["text"] == "hello from node test" and m["outgoing"] for m in d["messages"])
' < <(curl -fsS "$BASE/api/state")

post /api/share '{"path":"'"$SHARE"'/sample.txt","name":"Shared Sample"}' \
    | json 'assert d["ok"] and d["magnet"].startswith("magnet:?")'
json '
assert any(t["name"] == "Shared Sample" and t["is_seed"] for t in d["torrents"])
' < <(curl -fsS "$BASE/api/state")
echo "  ok: backup-all, posts, media streaming/range, embedded message media, share"

echo "[4/7] pins, cache quota/prune and pins persistence"
# Create two cacheable files inside the data dir and share them.
head -c $((1536 * 1024)) /dev/urandom > "$DATA/cache-keep.bin"
head -c $((1536 * 1024)) /dev/urandom > "$DATA/cache-drop.bin"
KEEP_IH=$(post /api/share '{"path":"'"$DATA"'/cache-keep.bin","name":"Cache Keep"}' | python3 -c 'import json,sys,urllib.parse; m=json.load(sys.stdin)["magnet"]; print(m.split("btih:")[1].split("&")[0].lower())')
DROP_IH=$(post /api/share '{"path":"'"$DATA"'/cache-drop.bin","name":"Cache Drop"}' | python3 -c 'import json,sys; m=json.load(sys.stdin)["magnet"]; print(m.split("btih:")[1].split("&")[0].lower())')
post /api/torrents/pin '{"infohash":"'"$KEEP_IH"'","pinned":true}' | json 'assert d["ok"] and d["pinned"] is True'
json '
ts = {t["infohash"]: t for t in d["torrents"]}
assert ts["'"$KEEP_IH"'"]["pinned"] is True
assert ts["'"$DROP_IH"'"]["pinned"] is False
' < <(curl -fsS "$BASE/api/state")
curl -fsS "$BASE/api/pins" | json 'assert "'"$KEEP_IH"'" in d["pins"]'
CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' \
    -d '{"infohash":"'"$KEEP_IH"'","delete_file":true}' "$BASE/api/torrents/remove")
[ "$CODE" = "400" ] || { echo "expected 400 removing pinned torrent, got $CODE" >&2; exit 1; }
post /api/settings '{"cache_quota_mb":1}' | json 'assert d["ok"] and d["cache_pruned"] >= 1'
json '
ts = {t["name"]: t for t in d["torrents"]}
assert "Cache Keep" in ts and "Cache Drop" not in ts, ts.keys()
assert ts["Cache Keep"]["pinned"] is True
c = d["cache"]
assert c["quota_bytes"] == 1024 * 1024 and c["pinned_count"] >= 1
' < <(curl -fsS "$BASE/api/state")
[ -f "$DATA/cache-keep.bin" ] && [ ! -f "$DATA/cache-drop.bin" ] || {
    echo "cache prune did not preserve pinned/delete unpinned files" >&2; exit 1; }
post /api/torrents/pin '{"infohash":"'"$KEEP_IH"'","pinned":false}' >/dev/null
post /api/cache/prune '{}' | json 'assert d["ok"] and d["removed"] >= 1 and d["freed_bytes"] > 0'
[ ! -f "$DATA/cache-keep.bin" ] || { echo "unpinned cache file survived prune" >&2; exit 1; }
post /api/settings '{"cache_quota_mb":0}' >/dev/null
SHARED_IH=$(curl -fsS "$BASE/api/state" | python3 -c '
import json,sys
d=json.load(sys.stdin)
t=[t for t in d["torrents"] if t["name"] == "Shared Sample"][0]
print(t["infohash"])
')
post /api/torrents/pin '{"infohash":"'"$SHARED_IH"'","pinned":true}' >/dev/null
echo "  ok: pins protect from automatic cache pruning; quota and manual prune work"

# Catalog folder share: batch files into bounded collections
CAT_FOLDER="$TMPDIR/catalog-folder"
mkdir -p "$CAT_FOLDER/sub"
printf 'cat file one\n' > "$CAT_FOLDER/f1.txt"
printf 'cat file two\n' > "$CAT_FOLDER/f2.txt"
printf 'cat file three\n' > "$CAT_FOLDER/sub/f3.txt"
CATF=$(post /api/catalog/collections/folder '{"folder":"'"$CAT_FOLDER"'","recursive":true,"title":"Batch","max_files":2}')
echo "$CATF" | json '
assert d["ok"] and len(d["collections"]) == 2 and d["total_files"] == 3, d
assert all(len(c["id"]) == 64 and c["blocks"] >= 1 for c in d["collections"])
'
CAT_ID=$(echo "$CATF" | python3 -c 'import json,sys; print(json.load(sys.stdin)["collections"][0]["id"])')
curl -fsS "$BASE/api/catalog/collections/$CAT_ID" | json '
assert d["ok"] and d["blocks_known"] and d["block_count"] >= 1 and d["collection"]["files"]
'
curl -fsS "$BASE/api/catalog/collections?limit=200" | json '
cols = {c["id"]: c for c in d["collections"]}
assert "'"$CAT_ID"'" in cols and cols["'"$CAT_ID"'"]["blocks_known"] and cols["'"$CAT_ID"'"]["complete"]
'
echo "  ok: folder sharing batches files into bounded collections"

# Auto-share folder publishes new files as catalog collections/posts and persists settings.
printf 'auto-share after startup\n' > "$SHARE/later.txt"
post /api/settings '{"auto_share_enabled":true,"auto_share_folder":"'"$SHARE"'","auto_share_recursive":false}' >/dev/null
curl -fsS "$BASE/api/catalog/collections?limit=200" | json '
assert any(c["title"] == "later.txt" and c["complete"] for c in d["collections"]), d
'
echo "  ok: auto-share folder publishes catalog collections and feed posts"

echo "[5/7] stop and restart (persistence)"
IDENTITY=$(curl -fsS "$BASE/api/state" | python3 -c 'import json,sys; print(json.load(sys.stdin)["identity_pk"])')
stop_node
start_node
json '
assert d["identity_pk"] == "'"$IDENTITY"'"
assert d["profile_name"] == "Test Node"
assert d["profile_published"] and len(d["profile_entry_id"]) == 64
assert d["backup_all"] is True
assert d["auto_share"]["enabled"] and d["auto_share"]["folder"] == "'"$SHARE"'"
assert len(d["contacts"]) == 1 and d["contacts"][0]["name"] == "Alice"
assert any(p["self"] and p["text"] == "hello post" for p in d["posts"])
assert any(p["text"] == "post with file" and p["media"][0]["available"] for p in d["posts"])
assert any(m["text"] == "look at this" and m["media"][0]["available"] for m in d["messages"])
assert any(m["text"] == "hello from node test" for m in d["messages"])
assert any(t["name"] == "Shared Sample" and t["is_seed"] and t["pinned"] for t in d["torrents"])
c = d["cache"]
assert c["quota_bytes"] == 0 and c["pinned_count"] >= 1
' < <(curl -fsS "$BASE/api/state")
curl -fsS "$BASE/api/pins" | json 'assert "'"$SHARED_IH"'" in d["pins"]'
echo "  ok: identity, profile, auto-share, backup-all, contacts, posts, messages, pins and seeds persisted"

echo "[6/7] reject invalid input"
CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' \
    -d '{"pk":"not-a-key","name":"Bad"}' "$BASE/api/contacts")
[ "$CODE" = "400" ] || { echo "expected 400 for invalid contact, got $CODE" >&2; exit 1; }
CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' \
    -d '{not json' "$BASE/api/contacts")
[ "$CODE" = "400" ] || { echo "expected 400 for malformed JSON, got $CODE" >&2; exit 1; }
echo "  ok: validation errors return 400"

echo "[7/7] web UI and graceful shutdown"
HTML=$(curl -fsS "$BASE/")
case "$HTML" in
    *Peeria*) ;;
    *) echo "web UI missing branding" >&2; exit 1 ;;
esac
case "$HTML" in
    *"Catalog post (new signed feed)"*) ;;
    *) echo "web UI missing catalog panel" >&2; exit 1 ;;
esac
stop_node
[ ! -e "$UNIX_SOCK" ] || { echo "unix socket was not removed on shutdown" >&2; exit 1; }
echo "  ok: web UI served, Unix socket cleaned, SIGTERM shutdown clean"
echo "test_node_api: all checks passed"
