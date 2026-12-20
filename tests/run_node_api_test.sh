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

wait_catalog_post() {
    local text="$1"
    local i
    for i in $(seq 1 75); do
        if curl -fsS "$BASE/api/catalog/feed?limit=200" | python3 -c '
import json,sys
text=sys.argv[1]
d=json.load(sys.stdin)
raise SystemExit(0 if any(e.get("kind") == "post" and e.get("text") == text
                          for e in d.get("entries", [])) else 1)
' "$text"; then
            return 0
        fi
        sleep 0.2
    done
    echo "catalog post was not sealed into a feed segment: $text" >&2
    return 1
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

echo "[3/7] backup-all, catalog posts, collections/media and messages"
post /api/settings '{"backup_all":true}' >/dev/null
json 'assert d["backup_all"] and d["contacts"][0]["auto_download"]' < <(curl -fsS "$BASE/api/state")

# Legacy post/feed/media endpoints are retired.
CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' \
    -d '{"text":"legacy"}' "$BASE/api/posts")
[ "$CODE" = "404" ] || { echo "expected 404 for legacy /api/posts, got $CODE" >&2; exit 1; }
CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'Content-Type: application/json' \
    -d '{}' "$BASE/api/posts/react")
[ "$CODE" = "404" ] || { echo "expected 404 for legacy /api/posts/react, got $CODE" >&2; exit 1; }
CODE=$(curl -s -o /dev/null -w '%{http_code}' "$BASE/api/feed")
[ "$CODE" = "405" ] || { echo "expected 405 for legacy GET /api/feed, got $CODE" >&2; exit 1; }

# Text-only catalog post (sealed in <=1s maintenance tick).
post /api/catalog/posts '{"text":"hello post"}' >/dev/null
wait_catalog_post "hello post"
curl -fsS "$BASE/api/catalog/feed?limit=50" | json '
assert any(e.get("kind") == "post" and e.get("text") == "hello post" and e.get("media") == []
           for e in d["entries"])
'

# Catalog post with a locally published collection attachment.
COLL=$(post /api/catalog/collections/local '{"title":"post with file","files":[{"path":"'"$SHARE"'/sample.txt","collection_path":"media/sample.txt","name":"sample.txt","mime":"text/plain; charset=utf-8","kind":"text"}]}')
echo "$COLL" | json '
assert d["ok"] and len(d["id"]) == 64 and d["block_count"] >= 1 and d["files"] == 1
'
CID=$(echo "$COLL" | python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])')
SIZE=$(stat -c%s "$SHARE/sample.txt")
post /api/catalog/posts '{"text":"post with file","media":[{"collection":"'"$CID"'","path":"media/sample.txt","name":"sample.txt","size":'"$SIZE"',"mime":"text/plain; charset=utf-8","kind":"text"}]}' >/dev/null
wait_catalog_post "post with file"
curl -fsS "$BASE/api/catalog/feed?limit=50" | json '
e = [x for x in d["entries"] if x.get("text") == "post with file"][0]
assert e["media"][0]["collection"] == "'"$CID"'" and e["media"][0]["path"] == "media/sample.txt", e
assert e["media"][0]["kind"] == "text" and e["media"][0]["size"] == '"$SIZE"'
'
curl -fsS "$BASE/api/catalog/collections/$CID/files/media/sample.txt" | grep -q "peeria node smoke test payload"
CODE=$(curl -s -o "$TMPDIR/range.bin" -D "$TMPDIR/range.hdr" -w '%{http_code}' \
    -H 'Range: bytes=0-5' "$BASE/api/catalog/collections/$CID/files/media/sample.txt")
[ "$CODE" = "206" ] || { echo "expected 206 for catalog file range, got $CODE" >&2; exit 1; }
grep -q "Content-Range: bytes 0-5/" "$TMPDIR/range.hdr" || { echo "missing Content-Range" >&2; exit 1; }

# Chat message with embedded catalog media
post /api/messages '{"peer":"'"$PK"'","text":"look at this","media":[{"path":"'"$SHARE"'/sample.txt"}]}' >/dev/null
post /api/messages '{"peer":"'"$PK"'","text":"hello from node test"}' >/dev/null
json '
msgs = [m for m in d["messages"] if m["text"] == "look at this"]
assert msgs and msgs[0]["outgoing"] and msgs[0]["media"][0]["kind"] == "text" and msgs[0]["media"][0]["available"]
assert len(msgs[0]["media"][0].get("collection", "")) == 64 and msgs[0]["media"][0].get("path")
assert any(m["text"] == "hello from node test" and m["outgoing"] for m in d["messages"])
' < <(curl -fsS "$BASE/api/state")

echo "  ok: backup-all, catalog posts/collection media streaming/range, embedded message media"

echo "[4/7] catalog folder share, pins and cache"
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
post /api/catalog/collections/$CAT_ID/pin '{"pinned":true}' | json 'assert d["ok"] and d["pinned"] is True'
curl -fsS "$BASE/api/catalog/pins" | json 'assert "'"$CAT_ID"'" in d["pins"]'
curl -fsS "$BASE/api/catalog/collections?limit=200" | json '
cols = {c["id"]: c for c in d["collections"]}
assert cols["'"$CAT_ID"'"]["pinned"] is True and cols["'"$CAT_ID"'"]["complete"]
'
post /api/cache/prune '{}' | json 'assert d["ok"]'
curl -fsS "$BASE/api/catalog/collections?limit=200" | json '
cols = {c["id"]: c for c in d["collections"]}
assert cols["'"$CAT_ID"'"]["pinned"] is True and cols["'"$CAT_ID"'"]["complete"]
'
echo "  ok: folder sharing batches files into bounded collections; catalog pins survive prune"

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
assert d["contacts"][0]["auto_download"] is True
assert any(m["text"] == "look at this" and m["media"][0]["available"] for m in d["messages"])
assert any(m["text"] == "hello from node test" for m in d["messages"])
assert d["cache"]["quota_bytes"] == 0
' < <(curl -fsS "$BASE/api/state")
curl -fsS "$BASE/api/catalog/feed?limit=50" | json '
assert any(e.get("kind") == "post" and e.get("text") == "hello post" and e.get("media") == []
           for e in d["entries"])
assert any(e.get("kind") == "post" and e.get("text") == "post with file" and
           e.get("media") and e["media"][0].get("kind") == "text"
           for e in d["entries"])
'
curl -fsS "$BASE/api/catalog/pins" | json 'assert "'"$CAT_ID"'" in d["pins"]'
curl -fsS "$BASE/api/catalog/collections?limit=200" | json '
cols = {c["id"]: c for c in d["collections"]}
assert cols["'"$CAT_ID"'"]["pinned"] is True and cols["'"$CAT_ID"'"]["complete"]
'
echo "  ok: identity, profile, auto-share, backup-all, contacts, catalog feed, messages and catalog pins persisted"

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
