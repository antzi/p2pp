#!/bin/bash
# P2P Media Sharing Integration Test
#
# Tests file sharing between two daemon instances on the same machine.
# Instance 1 (sharer): creates torrent, seeds file
# Instance 2 (downloader): downloads from magnet link, connects directly to sharer
#
# Usage: ./run_sharing_test.sh [harness_path]

set -euo pipefail

HARNESS="${1:-./test_sharing}"
TESTDIR=$(mktemp -d /tmp/p2pp_test_sharing.XXXXXX)
SHARER_DIR="$TESTDIR/sharer"
DOWNLOADER_DIR="$TESTDIR/downloader"
FILE="$TESTDIR/testfile.bin"
SHARER_LOG="$TESTDIR/sharer.log"
DOWNLOADER_LOG="$TESTDIR/downloader.log"

# Ports (avoid conflicts)
SHARER_TCP=40100
SHARER_UDP=40101
DOWNLOADER_TCP=40200
DOWNLOADER_UDP=40201

cleanup() {
    [ -n "${SHARER_PID:-}" ] && kill "$SHARER_PID" 2>/dev/null || true
    [ -n "${DOWNLOADER_PID:-}" ] && kill "$DOWNLOADER_PID" 2>/dev/null || true
    wait "${SHARER_PID:-}" 2>/dev/null || true
    wait "${DOWNLOADER_PID:-}" 2>/dev/null || true
    rm -rf "$TESTDIR"
}
trap cleanup EXIT

pass() { echo -e "\033[32mPASS\033[0m: $1"; }
fail() { echo -e "\033[31mFAIL\033[0m: $1"; }
info() { echo -e "\033[36mINFO\033[0m: $1"; }

echo "============================================"
echo "  P2P Media Sharing Integration Test"
echo "============================================"
echo ""

# Verify harness exists
if [ ! -x "$HARNESS" ]; then
    fail "Harness not found: $HARNESS"
    exit 1
fi

# Create test file (100KB random data)
info "Creating test file: $FILE"
dd if=/dev/urandom of="$FILE" bs=1024 count=100 2>/dev/null
FILEHASH=$(sha256sum "$FILE" | cut -d' ' -f1)
FILESIZE=$(stat -c%s "$FILE")
info "File: ${FILESIZE} bytes, sha256=${FILEHASH:0:16}..."
echo ""

# ===================== Phase 1: Start Sharer =====================
info "Starting SHARER daemon (TCP=$SHARER_TCP, UDP=$SHARER_UDP)..."
"$HARNESS" \
    --mode share \
    --file "$FILE" \
    --data-dir "$SHARER_DIR" \
    --port "$SHARER_TCP" \
    --dht-port "$SHARER_UDP" \
    --duration 60 \
    --log-level 3 \
    2>"$SHARER_LOG" &
SHARER_PID=$!

info "Sharer PID: $SHARER_PID"

# Wait for magnet link to appear in sharer log
info "Waiting for torrent creation..."
MAGNET=""
for i in $(seq 1 20); do
    if grep -q "\[MAGNET\]" "$SHARER_LOG" 2>/dev/null; then
        MAGNET=$(grep "\[MAGNET\]" "$SHARER_LOG" | head -1 | sed 's/.*\[MAGNET\] //')
        break
    fi
    sleep 1
done

if [ -z "$MAGNET" ]; then
    fail "Sharer did not produce magnet link within 20s"
    echo "Sharer log:"
    cat "$SHARER_LOG"
    exit 1
fi

info "Got magnet link: ${MAGNET:0:80}..."
echo ""

# ===================== Phase 2: Start Downloader =====================
info "Starting DOWNLOADER daemon (TCP=$DOWNLOADER_TCP, UDP=$DOWNLOADER_UDP)..."
"$HARNESS" \
    --mode download \
    --magnet "$MAGNET" \
    --data-dir "$DOWNLOADER_DIR" \
    --port "$DOWNLOADER_TCP" \
    --dht-port "$DOWNLOADER_UDP" \
    --connect "127.0.0.1:$SHARER_TCP" \
    --duration 20 \
    --log-level 3 \
    2>"$DOWNLOADER_LOG" &
DOWNLOADER_PID=$!

info "Downloader PID: $DOWNLOADER_PID"

# Wait for downloader to finish
info "Waiting for download (max 25s)..."
wait "$DOWNLOADER_PID" 2>/dev/null
DL_EXIT=$?
DOWNLOADER_PID=""

echo ""
echo "============================================"
echo "  Results"
echo "============================================"
echo ""

# Parse results from logs
SHARER_RESULT=$(grep "\[RESULT\]" "$SHARER_LOG" 2>/dev/null | tail -1 || echo "")
DL_RESULT=$(grep "\[RESULT\]" "$DOWNLOADER_LOG" 2>/dev/null | tail -1 || echo "")

# Count peers from sharer's perspective
SHARER_PEERS=$(grep -c "\[PEER\] connected" "$SHARER_LOG" 2>/dev/null || echo "0")

# Check downloader events
DL_CONNECTED=$(grep -c "\[PEER\] connected" "$DOWNLOADER_LOG" 2>/dev/null || echo "0")
DL_PROGRESS=$(grep "\[PROGRESS\]" "$DOWNLOADER_LOG" 2>/dev/null | tail -1 || echo "")
DL_COMPLETE=$(grep "\[DOWNLOAD\] complete" "$DOWNLOADER_LOG" 2>/dev/null | head -1 || echo "")

info "Sharer result:   $SHARER_RESULT"
info "Sharer peers:    $SHARER_PEERS connection(s)"
info "Downloader result: $DL_RESULT"
info "Downloader peer connections: $DL_CONNECTED"
[ -n "$DL_PROGRESS" ] && info "Download progress: $DL_PROGRESS"
[ -n "$DL_COMPLETE" ] && info "Download completed: YES"

echo ""

# Determine overall result
if echo "$DL_RESULT" | grep -q "PASS"; then
    pass "File sharing between two daemon instances"
    echo ""
    info "The two instances successfully:"
    info "  1. Discovered each other via DHT / direct connect"
    info "  2. Completed BitTorrent handshake"
    info "  3. Established peer connection"
    [ -n "$DL_COMPLETE" ] && info "  4. Transferred file data"
    echo ""
    exit 0
else
    fail "File sharing test did not pass"
    echo ""
    echo "--- Sharer log (last 30 lines) ---"
    tail -30 "$SHARER_LOG" 2>/dev/null || true
    echo ""
    echo "--- Downloader log (last 30 lines) ---"
    tail -30 "$DOWNLOADER_LOG" 2>/dev/null || true
    exit 1
fi
