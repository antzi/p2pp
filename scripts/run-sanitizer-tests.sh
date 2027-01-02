#!/usr/bin/env bash
# Build headless/core test targets with AddressSanitizer + UndefinedBehaviorSanitizer
# and run the deterministic parser/sanitizer/unit/fuzz checks.
#
# Usage: scripts/run-sanitizer-tests.sh [build-dir]
#   PEERIA_SANITIZER_BUILD_DIR  override build directory (default: build-sanitize)
#   PEERIA_SANITIZER_JOBS       parallel build jobs (default: nproc)
#   PEERIA_SANITIZER_EXTRA_CMAKE_ARGS  optional extra CMake arguments (e.g. local dependency overrides)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-${PEERIA_SANITIZER_BUILD_DIR:-$ROOT/build-sanitize}}"
JOBS="${PEERIA_SANITIZER_JOBS:-$(nproc)}"

SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
TEST_PATTERN='^(test_locale_json|test_seed_at_rest|test_node_file_at_rest|test_media_sanitize|test_comment_attachments|test_ai_assist|test_catalog|test_catalog_sync|test_retention_policy|test_post_overlay|test_channel_manifest|test_moderation|test_link_preview|test_catalog_client)$'

CMAKE_ARGS=(
    -DCMAKE_BUILD_TYPE=Debug
    -DP2PP_NO_DESKTOP=ON -DP2PP_QML_UI=OFF -DP2PP_SERVER=ON
    -DCMAKE_C_FLAGS="$SAN_FLAGS"
    -DCMAKE_CXX_FLAGS="$SAN_FLAGS"
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
)
if [ -f /usr/include/sodium.h ] || pkg-config --exists libsodium 2>/dev/null; then
    CMAKE_ARGS+=(-DP2PP_USE_SYSTEM_SODIUM=ON)
fi
if [ -n "${PEERIA_SANITIZER_EXTRA_CMAKE_ARGS:-}" ]; then
    read -r -a EXTRA_CMAKE_ARGS <<< "$PEERIA_SANITIZER_EXTRA_CMAKE_ARGS"
    CMAKE_ARGS+=("${EXTRA_CMAKE_ARGS[@]}")
fi

echo "== sanitizer configure: $BUILD_DIR =="
cmake -S "$ROOT" -B "$BUILD_DIR" "${CMAKE_ARGS[@]}"

echo "== sanitizer build: unit + fuzz targets =="
cmake --build "$BUILD_DIR" -j"$JOBS" --target \
    test_locale_json test_seed_at_rest test_node_file_at_rest test_media_sanitize \
    test_comment_attachments test_ai_assist test_catalog \
    test_catalog_sync test_retention_policy test_post_overlay \
    test_channel_manifest test_moderation test_link_preview \
    test_catalog_client test_catalog_fuzz

export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1:abort_on_error=1:strict_string_checks=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}"

echo "== sanitizer unit tests =="
ctest --test-dir "$BUILD_DIR" --output-on-failure --timeout 180 -R "$TEST_PATTERN"

echo "== sanitizer deterministic fuzz harness =="
"$BUILD_DIR/tests/test_catalog_fuzz"

echo "sanitizer tests: all checks passed"
