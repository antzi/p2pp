#!/bin/bash
set -e

BUILD=/home/antzi/projects/p2pp_ai/build
HARNESS="$BUILD/tests/test_sharing"
TMPDIR=$(mktemp -d /tmp/p2pp_loopback_XXXXXX)
TESTFILE="$TMPDIR/testfile.bin"
LOGDIR="$TMPDIR/logs"
mkdir -p "$LOGDIR"

# Create a 1MB test file with known content
dd if=/dev/urandom of="$TESTFILE" bs=1024 count=1024 2>/dev/null
HASH=$(sha256sum "$TESTFILE" | cut -d' ' -f1)
echo "Test file: $TESTFILE (sha256=$HASH)"

SEEDER_PORT=17001
SEEDER_DHT=17002
DOWNLOADER_PORT=17003
DOWNLOADER_DHT=17004

cleanup() {
    echo "Cleaning up..."
    kill $SEEDER_PID $DOWNLOADER_PID 2>/dev/null || true
    wait $SEEDER_PID $DOWNLOADER_PID 2>/dev/null || true
    # Verify downloaded file - written to <data_dir>/<name>
    DOWNLOADED="$LOGDIR/downloader/testfile.bin"
    if [ -f "$DOWNLOADED" ]; then
        DL_HASH=$(sha256sum "$DOWNLOADED" | cut -d' ' -f1)
        if [ "$HASH" = "$DL_HASH" ]; then
            echo "[RESULT] PASS - File integrity verified (sha256 match)"
        else
            echo "[RESULT] FAIL - File hash mismatch! Expected $HASH, got $DL_HASH"
        fi
    else
        echo "[RESULT] FAIL - No downloaded file found at $DOWNLOADED"
        echo "Files in downloader dir:"
        find "$LOGDIR/downloader" -type f 2>/dev/null || true
    fi
    rm -rf "$TMPDIR"
}
trap cleanup EXIT

# Start seeder in background
echo "=== Starting seeder on port $SEEDER_PORT ==="
$HARNESS --mode share \
    --file "$TESTFILE" \
    --port "$SEEDER_PORT" \
    --dht-port "$SEEDER_DHT" \
    --data-dir "$LOGDIR/seeder" \
    --duration 60 \
    --log-level 4 \
    > "$LOGDIR/seeder_stdout.log" 2> "$LOGDIR/seeder_stderr.log" &
SEEDER_PID=$!

# Wait for seeder to print magnet link
echo "Waiting for seeder to initialize..."
MAGNET=""
for i in $(seq 1 30); do
    if grep -q '\[MAGNET\]' "$LOGDIR/seeder_stderr.log" 2>/dev/null; then
        MAGNET=$(grep '\[MAGNET\]' "$LOGDIR/seeder_stderr.log" | head -1 | sed 's/.*\[MAGNET\] //')
        break
    fi
    sleep 1
done

if [ -z "$MAGNET" ]; then
    echo "FAIL: Seeder did not produce magnet link within 30s"
    echo "Seeder stderr:"
    cat "$LOGDIR/seeder_stderr.log"
    exit 1
fi

echo "Magnet: $MAGNET"
sleep 2

# Start downloader with direct connect
echo "=== Starting downloader, connecting to 127.0.0.1:$SEEDER_PORT ==="
$HARNESS --mode download \
    --magnet "$MAGNET" \
    --port "$DOWNLOADER_PORT" \
    --dht-port "$DOWNLOADER_DHT" \
    --data-dir "$LOGDIR/downloader" \
    --connect "127.0.0.1:$SEEDER_PORT" \
    --duration 60 \
    --log-level 4 \
    > "$LOGDIR/downloader_stdout.log" 2> "$LOGDIR/downloader_stderr.log" &
DOWNLOADER_PID=$!

# Monitor progress
echo "Monitoring download progress..."
for i in $(seq 1 120); do
    if ! kill -0 $SEEDER_PID 2>/dev/null && ! kill -0 $DOWNLOADER_PID 2>/dev/null; then
        break
    fi
    if grep -q '\[RESULT\]' "$LOGDIR/downloader_stderr.log" 2>/dev/null; then
        break
    fi
    # Check download progress
    PROGRESS=$(grep '\[PROGRESS\]' "$LOGDIR/downloader_stderr.log" 2>/dev/null | tail -1)
    if [ -n "$PROGRESS" ]; then
        echo "  $PROGRESS"
    fi
    sleep 2
done

echo ""
echo "=== Seeder log (last 30 lines) ==="
tail -30 "$LOGDIR/seeder_stderr.log" 2>/dev/null || true
echo ""
echo "=== Downloader log (last 30 lines) ==="
tail -30 "$LOGDIR/downloader_stderr.log" 2>/dev/null || true

# Kill processes
kill $SEEDER_PID $DOWNLOADER_PID 2>/dev/null || true
wait $SEEDER_PID $DOWNLOADER_PID 2>/dev/null || true
