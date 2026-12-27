#!/usr/bin/env bash
# Build an unsigned arm64-v8a APK for F-Droid from source.
#
# Mirrors fdroid/metadata/org.peeria.app.yml: builds Qt 6.10.2 for the host
# (toolchain) and Android arm64-v8a from a Qt source checkout, builds OpenSSL
# 3.0.22 for Android, then builds the Peeria F-Droid variant (PEERIA_FDROID=ON).
# F-Droid's own buildserver normally runs these steps through its metadata.
#
# Usage:
#   scripts/fdroid-build.sh --qt-src DIR --openssl-src DIR [options]
#
# Options:
#   --qt-src DIR        Qt supermodule source checkout (v6.10.2, submodules
#                       initialised with init-repository --module-subset=...)
#   --openssl-src DIR   OpenSSL 3.0.22 source checkout (or omit to download)
#   --work-dir DIR      Build/install workspace (default: ./build-fdroid)
#   --version-code N    Android versionCode (default: android/version.properties)
#   --skip-qt-build     Reuse an existing Qt prefix (--qt-prefix DIR or
#                       PEERIA_QT_ANDROID/PEERIA_QT_HOST)
#   --qt-prefix DIR     Installed Qt prefix containing gcc_64 and
#                       android_arm64_v8a (used with --skip-qt-build)
#   --skip-openssl-build  Reuse android/prebuilt/openssl/arm64-v8a
#   -h, --help          Show this help
#
# Requires: CMake >= 3.20, Ninja, a C++17 compiler, Perl, JDK 17+, Android SDK
# platform 36 / build-tools 36.0.0 / NDK 28.2.13676358. The first build needs
# network access for Gradle/AGP and CMake FetchContent (libsodium-cmake).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
QT_SRC=""
OPENSSL_SRC=""
WORK_DIR="$ROOT/build-fdroid"
VERSION_CODE=""
QQT_PREFIX=""
SKIP_QT_BUILD=0
SKIP_OPENSSL_BUILD=0
QT_MODULES="qtbase,qtdeclarative,qtmultimedia,qtsvg,qtimageformats,qtshadertools"

usage() {
    sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --qt-src)
            shift; [ "$#" -gt 0 ] || { echo "--qt-src needs a value" >&2; exit 2; }
            QT_SRC="$1"; shift ;;
        --qt-src=*) QT_SRC="${1#*=}"; shift ;;
        --openssl-src)
            shift; [ "$#" -gt 0 ] || { echo "--openssl-src needs a value" >&2; exit 2; }
            OPENSSL_SRC="$1"; shift ;;
        --openssl-src=*) OPENSSL_SRC="${1#*=}"; shift ;;
        --work-dir)
            shift; [ "$#" -gt 0 ] || { echo "--work-dir needs a value" >&2; exit 2; }
            WORK_DIR="$1"; shift ;;
        --work-dir=*) WORK_DIR="${1#*=}"; shift ;;
        --version-code)
            shift; [ "$#" -gt 0 ] || { echo "--version-code needs a value" >&2; exit 2; }
            VERSION_CODE="$1"; shift ;;
        --version-code=*) VERSION_CODE="${1#*=}"; shift ;;
        --qt-prefix)
            shift; [ "$#" -gt 0 ] || { echo "--qt-prefix needs a value" >&2; exit 2; }
            QQT_PREFIX="$1"; shift ;;
        --qt-prefix=*) QQT_PREFIX="${1#*=}"; shift ;;
        --skip-qt-build) SKIP_QT_BUILD=1; shift ;;
        --skip-openssl-build) SKIP_OPENSSL_BUILD=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

mkdir -p "$WORK_DIR"
WORK_DIR="$(cd "$WORK_DIR" && pwd)"
QT_PREFIX="${QQT_PREFIX:-${PEERIA_QT_PREFIX:-$WORK_DIR/qt}}"
QT_HOST_PREFIX="$QT_PREFIX/gcc_64"
QT_ANDROID_PREFIX="$QT_PREFIX/android_arm64_v8a"

if [ "$SKIP_QT_BUILD" != "1" ] && { [ -z "$QT_SRC" ] || [ ! -d "$QT_SRC" ]; }; then
    echo "Error: --qt-src must point to an initialised Qt source checkout." >&2
    exit 1
fi
if [ -n "$QT_SRC" ]; then
    QT_SRC="$(cd "$QT_SRC" && pwd)"
    if [ ! -d "$QT_SRC/qtbase" ]; then
        echo "Error: Qt submodules are not initialised in $QT_SRC." >&2
        echo "Run: (cd \"$QT_SRC\" && perl init-repository -f --module-subset=$QT_MODULES)" >&2
        exit 1
    fi
fi
if [ "$SKIP_QT_BUILD" = "1" ]; then
    QT_HOST_PREFIX="${PEERIA_QT_HOST:-$QT_HOST_PREFIX}"
    QT_ANDROID_PREFIX="${PEERIA_QT_ANDROID:-$QT_ANDROID_PREFIX}"
fi
if [ -n "$OPENSSL_SRC" ]; then
    OPENSSL_SRC="$(cd "$OPENSSL_SRC" && pwd)"
    if [ ! -f "$OPENSSL_SRC/Configure" ]; then
        echo "Error: $OPENSSL_SRC is not an OpenSSL source checkout." >&2
        exit 1
    fi
fi

ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
export ANDROID_SDK_ROOT
if [ -z "${ANDROID_NDK_ROOT:-}" ]; then
    ANDROID_NDK_ROOT="$(find "$ANDROID_SDK_ROOT/ndk" -mindepth 1 -maxdepth 1 -type d 2>/dev/null | sort -V | tail -1 || true)"
fi
if [ -z "${ANDROID_NDK_ROOT:-}" ] || [ ! -d "$ANDROID_NDK_ROOT" ]; then
    echo "Error: Android NDK not found (set ANDROID_NDK_ROOT)." >&2
    exit 1
fi
export ANDROID_NDK_ROOT

JAVA_HOME_USE="${PEERIA_JAVA_HOME:-${JAVA_HOME:-}}"
if [ -z "$JAVA_HOME_USE" ]; then
    for candidate in /usr/lib/jvm/java-17-openjdk-amd64 /usr/lib/jvm/java-17-openjdk; do
        if [ -x "$candidate/bin/java" ]; then JAVA_HOME_USE="$candidate"; break; fi
    done
fi
if [ -z "$JAVA_HOME_USE" ] || [ ! -x "$JAVA_HOME_USE/bin/java" ]; then
    if command -v javac >/dev/null 2>&1; then
        JAVA_HOME_USE="$(readlink -f "$(command -v javac)" | sed 's:/bin/javac::')"
    fi
fi
if [ -z "$JAVA_HOME_USE" ] || [ ! -x "$JAVA_HOME_USE/bin/java" ]; then
    echo "Error: JDK 17+ not found (set PEERIA_JAVA_HOME)." >&2
    exit 1
fi
export JAVA_HOME="$JAVA_HOME_USE"
export PATH="$JAVA_HOME/bin:$PATH"

if [ -z "$VERSION_CODE" ] && [ -f "$ROOT/android/version.properties" ]; then
    VERSION_CODE="$(sed -n 's/^VERSION_CODE=\([0-9][0-9]*\)$/\1/p' \
        "$ROOT/android/version.properties" | head -1)"
fi
if [ -z "$VERSION_CODE" ]; then
    VERSION_CODE=1
fi

export LC_ALL=C
export LANG=C
if [ -z "${SOURCE_DATE_EPOCH:-}" ] && git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
    SOURCE_DATE_EPOCH="$(git -C "$ROOT" log -1 --pretty=%ct 2>/dev/null || echo 0)"
    export SOURCE_DATE_EPOCH
fi

QT_CMAKE_REPRO=(
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_UNITY_BUILD=OFF
    -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF
)
# Android uses the platform MediaPlayer backend; avoids needing a separate
# cross-compiled FFmpeg for QtMultimedia inside the F-Droid build.
QT_CMAKE_ANDROID=(
    "${QT_CMAKE_REPRO[@]}"
    -DFEATURE_ffmpeg=OFF
)

if [ "$SKIP_QT_BUILD" != "1" ]; then
    echo "==> Building Qt host tools from $QT_SRC"
    rm -rf "$WORK_DIR/build-qt-host" "$QT_HOST_PREFIX"
    mkdir -p "$WORK_DIR/build-qt-host"
    (
        cd "$WORK_DIR/build-qt-host"
        "$QT_SRC/configure" \
            -prefix "$QT_HOST_PREFIX" \
            -release -opensource -confirm-license \
            -nomake examples -nomake tests -no-warnings-are-errors \
            -- "${QT_CMAKE_REPRO[@]}"
    )
    cmake --build "$WORK_DIR/build-qt-host" --parallel "$(nproc)"
    cmake --install "$WORK_DIR/build-qt-host"

    echo "==> Building Qt for Android arm64-v8a from $QT_SRC"
    rm -rf "$WORK_DIR/build-qt-android" "$QT_ANDROID_PREFIX"
    mkdir -p "$WORK_DIR/build-qt-android"
    (
        cd "$WORK_DIR/build-qt-android"
        "$QT_SRC/configure" \
            -prefix "$QT_ANDROID_PREFIX" \
            -release -opensource -confirm-license \
            -nomake examples -nomake tests -no-warnings-are-errors \
            -platform android-clang \
            -android-abis arm64-v8a \
            -android-sdk "$ANDROID_SDK_ROOT" \
            -android-ndk "$ANDROID_NDK_ROOT" \
            -android-ndk-platform android-28 \
            -qt-host-path "$QT_HOST_PREFIX" \
            -android-javac-source 17 -android-javac-target 17 \
            -- "${QT_CMAKE_ANDROID[@]}"
    )
    cmake --build "$WORK_DIR/build-qt-android" --parallel "$(nproc)"
    cmake --install "$WORK_DIR/build-qt-android"
fi

if [ "$SKIP_OPENSSL_BUILD" != "1" ]; then
    echo "==> Building OpenSSL 3.0.22 for Android arm64-v8a"
    if [ -n "$OPENSSL_SRC" ]; then
        "$ROOT/scripts/build-android-openssl.sh" --abi arm64-v8a \
            --source-dir "$OPENSSL_SRC"
    else
        "$ROOT/scripts/build-android-openssl.sh" --abi arm64-v8a
    fi
fi

echo "==> Building Peeria F-Droid APK (versionCode $VERSION_CODE)"
PEERIA_QT_ANDROID="$QT_ANDROID_PREFIX" \
PEERIA_QT_HOST="$QT_HOST_PREFIX" \
PEERIA_JAVA_HOME="$JAVA_HOME" \
PEERIA_ANDROID_VERSION_CODE="$VERSION_CODE" \
    "$ROOT/scripts/build-android.sh" \
        --build-dir "$WORK_DIR/peeria-build" \
        --release --fdroid

APK="$WORK_DIR/peeria-build/android/android-build/build/outputs/apk/release/android-build-release-unsigned.apk"
if [ ! -f "$APK" ]; then
    echo "Error: expected unsigned APK not found at $APK" >&2
    exit 1
fi
echo "F-Droid unsigned APK: $APK"
