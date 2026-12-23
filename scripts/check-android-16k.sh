#!/usr/bin/env bash
# Verify that an Android APK/AAB contains 16 KB page-size-compatible native
# libraries (and that APKs are zipaligned for 16 KB uncompressed .so loading).
#
# Usage: scripts/check-android-16k.sh ARTIFACT [ARTIFACT...]
set -euo pipefail

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 APK_OR_AAB [APK_OR_AAB...]" >&2
    exit 2
fi

ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
NDK_ROOT="${ANDROID_NDK_ROOT:-$(find "$ANDROID_SDK_ROOT/ndk" -mindepth 1 -maxdepth 1 -type d 2>/dev/null | sort -V | tail -1 || true)}"
READELF="$NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
if [ ! -x "$READELF" ]; then
    echo "llvm-readelf not found under NDK: $NDK_ROOT" >&2
    exit 1
fi
ZIPALIGN="$(find "$ANDROID_SDK_ROOT/build-tools" -mindepth 1 -maxdepth 1 -type d 2>/dev/null | sort -V | tail -1)/zipalign"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/peeria-android-16k.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

for artifact in "$@"; do
    if [ ! -f "$artifact" ]; then
        echo "Missing artifact: $artifact" >&2
        exit 1
    fi
    rm -rf "$WORK/unpack"
    mkdir -p "$WORK/unpack"
    unzip -q "$artifact" 'lib/*.so' 'base/lib/*.so' -d "$WORK/unpack" 2>/dev/null || true
    mapfile -t libs < <(find "$WORK/unpack" -type f -name '*.so' | sort)
    if [ "${#libs[@]}" -eq 0 ]; then
        echo "No native libraries found in $artifact" >&2
        exit 1
    fi
    for lib in "${libs[@]}"; do
        found=0
        while IFS= read -r align; do
            [ -n "$align" ] || continue
            found=1
            if ! [[ "$align" == 0x* ]] || (( align < 16384 || align % 16384 != 0 )); then
                echo "$artifact: $(basename "$lib") has 16KB-incompatible LOAD alignment $align" >&2
                exit 1
            fi
        done < <("$READELF" -l "$lib" | awk '/LOAD/ { print $NF }' | sort -u)
        if [ "$found" -ne 1 ]; then
            echo "$artifact: could not read LOAD segments for $(basename "$lib")" >&2
            exit 1
        fi
    done
    case "$artifact" in
        *.apk)
            if [ -x "$ZIPALIGN" ]; then
                "$ZIPALIGN" -c -P 16 4 "$artifact" >/dev/null || {
                    echo "$artifact failed zipalign -c -P 16 (16 KB uncompressed .so alignment)" >&2
                    exit 1
                }
            fi
            ;;
    esac
    echo "16 KB alignment OK: $artifact (${#libs[@]} native libraries)"
done
