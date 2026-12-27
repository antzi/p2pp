#!/usr/bin/env bash
# Build OpenSSL shared libraries for the Peeria Android app.
#
# Qt's OpenSSL TLS backend loads libssl_3.so / libcrypto_3.so from the APK.
# This script builds OpenSSL 3.0.x with the Android NDK and places the renamed,
# soname-patched libraries under android/prebuilt/openssl/<abi>/ where
# android/CMakeLists.txt picks them up via QT_ANDROID_EXTRA_LIBS. Libraries
# are linked with 16 KB page alignment for Android 15+ / Google Play.
#
# Usage:
#   scripts/build-android-openssl.sh [--abi arm64-v8a|x86_64|all] [--api 28]
#                                    [--version 3.0.22] [--output DIR]
#                                    [--source-dir DIR] [--help]
#   --source-dir uses an existing OpenSSL source checkout (for example an
#   F-Droid srclib) instead of downloading/extracting the release tarball.
#
# Requires: curl, tar, perl, make, Android NDK r28+ and the NDK LLVM toolchain.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ABI_ARG="arm64-v8a"
API=28
VERSION="3.0.22"
VERSION_SHA256="67ebca7e50d17383028045486653492195b83db95f8558709701bb47b5c1ef81"
OUTPUT_DIR="$ROOT/android/prebuilt/openssl"
SOURCE_DIR=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --abi)
            shift
            [ "$#" -gt 0 ] || { echo "--abi needs a value" >&2; exit 2; }
            ABI_ARG="$1"
            shift
            ;;
        --api)
            shift
            [ "$#" -gt 0 ] || { echo "--api needs a value" >&2; exit 2; }
            API="$1"
            shift
            ;;
        --version)
            shift
            [ "$#" -gt 0 ] || { echo "--version needs a value" >&2; exit 2; }
            VERSION="$1"
            shift
            ;;
        --output)
            shift
            [ "$#" -gt 0 ] || { echo "--output needs a value" >&2; exit 2; }
            OUTPUT_DIR="$1"
            shift
            ;;
        --source-dir)
            shift
            [ "$#" -gt 0 ] || { echo "--source-dir needs a value" >&2; exit 2; }
            SOURCE_DIR="$1"
            shift
            ;;
        --source-dir=*)
            SOURCE_DIR="${1#--source-dir=}"
            shift
            ;;
        --help|-h)
            sed -n '2,17p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

case "$ABI_ARG" in
    arm64-v8a) ABIS=("arm64-v8a") ;;
    x86_64) ABIS=("x86_64") ;;
    armeabi-v7a) ABIS=("armeabi-v7a") ;;
    all) ABIS=("arm64-v8a" "x86_64") ;;
    *)
        echo "Unsupported ABI: $ABI_ARG (use arm64-v8a, x86_64, armeabi-v7a or all)" >&2
        exit 2
        ;;
esac

ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
export ANDROID_SDK_ROOT
if [ -z "${ANDROID_NDK_ROOT:-}" ]; then
    ANDROID_NDK_ROOT="$(find "$ANDROID_SDK_ROOT/ndk" -mindepth 1 -maxdepth 1 -type d 2>/dev/null | sort -V | tail -1 || true)"
fi
if [ -z "${ANDROID_NDK_ROOT:-}" ] || [ ! -d "$ANDROID_NDK_ROOT" ]; then
    echo "Android NDK not found; set ANDROID_NDK_ROOT." >&2
    exit 1
fi
export ANDROID_NDK_ROOT

NDK_REV="$(sed -n 's/^Pkg.Revision *= *//p' "$ANDROID_NDK_ROOT/source.properties" 2>/dev/null | head -1)"
NDK_MAJOR="${NDK_REV%%.*}"
if [ -n "$NDK_MAJOR" ] && [ "$NDK_MAJOR" -lt 28 ]; then
    echo "Android NDK r28+ is required for 16 KB page-size compatible libraries (found r$NDK_MAJOR at $ANDROID_NDK_ROOT)." >&2
    exit 1
fi

TOOLCHAIN="$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64"
if [ ! -d "$TOOLCHAIN/bin" ]; then
    TOOLCHAIN="$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64"
fi
if [ ! -d "$TOOLCHAIN/bin" ]; then
    echo "NDK LLVM toolchain not found under $ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64" >&2
    exit 1
fi

CACHE_DIR="${XDG_CACHE_HOME:-$HOME/.cache}/peeria-android-openssl"
mkdir -p "$CACHE_DIR"
SRC_TAR="$CACHE_DIR/openssl-$VERSION.tar.gz"
URL="https://github.com/openssl/openssl/releases/download/openssl-$VERSION/openssl-$VERSION.tar.gz"

if [ -n "$SOURCE_DIR" ]; then
    SOURCE_DIR="$(cd "$SOURCE_DIR" && pwd)"
    if [ ! -f "$SOURCE_DIR/Configure" ]; then
        echo "OpenSSL source directory does not contain Configure: $SOURCE_DIR" >&2
        exit 1
    fi
else
    if [ ! -f "$SRC_TAR" ]; then
        echo "Downloading OpenSSL $VERSION..."
        curl -L --fail --retry 3 -o "$SRC_TAR.part" "$URL"
        mv "$SRC_TAR.part" "$SRC_TAR"
    fi
    if [ "$VERSION" = "3.0.22" ]; then
        ACTUAL_SHA="$(sha256sum "$SRC_TAR" | awk '{print $1}')"
        if [ "$ACTUAL_SHA" != "$VERSION_SHA256" ]; then
            echo "OpenSSL source checksum mismatch: expected $VERSION_SHA256, got $ACTUAL_SHA" >&2
            exit 1
        fi
    fi
fi

build_one() {
    local abi="$1"
    local target
    case "$abi" in
        arm64-v8a) target="android-arm64" ;;
        x86_64) target="android-x86_64" ;;
        armeabi-v7a) target="android-arm" ;;
        *) echo "Unsupported ABI: $abi" >&2; exit 2 ;;
    esac
    local work="$CACHE_DIR/build-$VERSION-$abi"
    rm -rf "$work"
    mkdir -p "$work"
    local src="$work/openssl-$VERSION"
    if [ -n "$SOURCE_DIR" ]; then
        mkdir -p "$src"
        tar -C "$SOURCE_DIR" --exclude=.git -cf - . | tar -C "$src" -xf -
    else
        tar -xzf "$SRC_TAR" -C "$work"
    fi
    echo "Building OpenSSL $VERSION for $abi ($target, API $API)..."
    (
        cd "$src"
        export PATH="$TOOLCHAIN/bin:$PATH"
        ./Configure "$target" "-D__ANDROID_API__=$API" shared no-tests \
            > "$work/configure.log" 2>&1 || {
                tail -60 "$work/configure.log" >&2
                exit 1
            }
        # Qt loads libssl_3.so / libcrypto_3.so on Android. Patch the SONAME
        # and cross-library NEEDED entry before building, and align ELF LOAD
        # segments for 16 KB page-size Android devices / Google Play.
        sed -i 's/-Wl,-soname=libcrypto\.so/-Wl,-soname=libcrypto_3.so/g; s/-Wl,-soname=libssl\.so/-Wl,-soname=libssl_3.so/g' Makefile
        sed -i 's/^LDFLAGS=.*/LDFLAGS=-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384/' Makefile
        make -j"$(nproc)" build_libs > "$work/build.log" 2>&1 || {
            tail -80 "$work/build.log" >&2
            exit 1
        }
    )
    local dest="$OUTPUT_DIR/$abi"
    mkdir -p "$dest"
    cp "$src/libssl.so" "$dest/libssl_3.so"
    cp "$src/libcrypto.so" "$dest/libcrypto_3.so"
    chmod 0644 "$dest/libssl_3.so" "$dest/libcrypto_3.so"
    if [ -x "$TOOLCHAIN/bin/llvm-strip" ]; then
        "$TOOLCHAIN/bin/llvm-strip" --strip-unneeded \
            "$dest/libssl_3.so" "$dest/libcrypto_3.so"
    fi
    for lib in libssl_3.so libcrypto_3.so; do
        while IFS= read -r align; do
            case "$align" in
                0x*) ;;
                *) echo "Unexpected LOAD alignment for $lib: $align" >&2; exit 1 ;;
            esac
            if (( align < 16384 || align % 16384 != 0 )); then
                echo "$lib is not 16 KB page-size aligned (LOAD align $align)" >&2
                exit 1
            fi
        done < <("$TOOLCHAIN/bin/llvm-readelf" -l "$dest/$lib" | awk '/LOAD/ {print $NF}' | sort -u)
    done
    "$TOOLCHAIN/bin/llvm-readelf" -d "$dest/libssl_3.so" \
        | grep -q 'SONAME.*libssl_3\.so' || {
            echo "libssl_3.so SONAME was not patched correctly" >&2
            exit 1
        }
    "$TOOLCHAIN/bin/llvm-readelf" -d "$dest/libssl_3.so" \
        | grep -q 'NEEDED.*libcrypto_3\.so' || {
            echo "libssl_3.so NEEDED does not reference libcrypto_3.so" >&2
            exit 1
        }
    rm -rf "$work"
    ls -lh "$dest/libssl_3.so" "$dest/libcrypto_3.so"
}

for abi in "${ABIS[@]}"; do
    build_one "$abi"
done
echo "Android OpenSSL libraries installed under $OUTPUT_DIR"
