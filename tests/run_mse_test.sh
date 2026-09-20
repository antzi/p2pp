#!/bin/bash
set -x

BUILD=/home/antzi/projects/p2pp_ai/build
TESTFILE=/tmp/p2pp_mse_test/testfile.bin
SEEDER_DIR=/tmp/p2pp_mse_test/seeder2
PORT=17301
DHT_PORT=17302

rm -rf "$SEEDER_DIR"
mkdir -p "$SEEDER_DIR"

# Start seeder
$BUILD/tests/test_sharing --mode share \
    --file "$TESTFILE" \
    --port $PORT \
    --dht-port $DHT_PORT \
    --data-dir "$SEEDER_DIR" \
    --duration 60 \
    --log-level 4 \
    > "$SEEDER_DIR/stdout.log" 2> "$SEEDER_DIR/stderr.log" &
SEEDER_PID=$!
echo "SEEDER_PID=$SEEDER_PID"

# Wait for magnet
MAGNET=""
for i in $(seq 1 20); do
    if grep -q '\[MAGNET\]' "$SEEDER_DIR/stderr.log" 2>/dev/null; then
        MAGNET=$(grep '\[MAGNET\]' "$SEEDER_DIR/stderr.log" | head -1 | sed 's/.*\[MAGNET\] //')
        break
    fi
    sleep 1
done

if [ -z "$MAGNET" ]; then
    echo "FAIL: no magnet"
    cat "$SEEDER_DIR/stderr.log"
    exit 1
fi

echo "MAGNET=$MAGNET"

# Extract infohash (40 hex chars after btih:)
IH=$(echo "$MAGNET" | grep -oP 'btih:\K[a-fA-F0-9]{40}')
echo "IH=$IH"
echo "IH_LEN=${#IH}"

sleep 2

# Run MSE initiator
echo "=== Running MSE initiator ==="
$BUILD/tests/test_mse_initiator "127.0.0.1:$PORT" "$IH" 2>&1
RC=$?

echo ""
echo "=== Seeder stderr ==="
cat "$SEEDER_DIR/stderr.log"

# Cleanup
kill $SEEDER_PID 2>/dev/null
wait $SEEDER_PID 2>/dev/null

exit $RC
