#!/bin/bash
# Build p2pp for Ubuntu 24.04 using Docker
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
IMAGE="ubuntu:24.04"
CONTAINER="p2pp-build-2404"
OUT_DIR="${SCRIPT_DIR}/dist"

mkdir -p "$OUT_DIR"

echo "=== Building p2pp deb for Ubuntu 24.04 ==="

docker run --rm \
    --name "$CONTAINER" \
    -v "$SCRIPT_DIR:/src:ro" \
    -v "$OUT_DIR:/out" \
    "$IMAGE" \
    bash /src/build_deb_inner.sh

echo ""
echo "=== Build complete ==="
ls -lh "$OUT_DIR/p2pp_0.1.0_amd64.deb"
