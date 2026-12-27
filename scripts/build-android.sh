#!/usr/bin/env bash
# Build the Peeria Qt Quick Android application (Phase 9).
#
# Requirements:
#   - Qt 6.10+ for Android (tested with Qt 6.10.2, e.g. installed with aqtinstall)
#     and the matching desktop Qt host tools for QT_HOST_PATH. Qt 6.10's
#     prebuilt Android libraries are 16 KB page-size compatible (Play requirement).
#   - Android SDK with platform 36, build-tools 36.0.0 and NDK 28.2+ (r28c+).
#   - JDK 17+ (Gradle 8.11.1 + Android Gradle Plugin 8.10.1; supports API 36).
#   - Network access on first build so the Gradle wrapper can fetch Gradle
#     8.11.1 and AGP 8.10.1 (subsequent builds use the Gradle cache).
#
# Environment overrides:
#   PEERIA_QT_ANDROID   Qt Android kit dir (e.g. .../6.10.2/android_arm64_v8a)
#   PEERIA_QT_HOST      matching desktop host Qt (default: sibling gcc_64)
#   PEERIA_JAVA_HOME    JDK 17+ home (tested with 17)
#   ANDROID_SDK_ROOT    Android SDK (default: ~/Android/Sdk)
#   ANDROID_NDK_ROOT    Android NDK (default: highest dir under SDK/ndk)
#   PEERIA_ANDROID_KEYSTORE_PATH / PEERIA_ANDROID_KEYSTORE_PASSWORD /
#   PEERIA_ANDROID_KEY_ALIAS / PEERIA_ANDROID_KEY_PASSWORD
#                       Optional release signing keystore for --release builds
#   PEERIA_ANDROID_VERSION_CODE
#                       Optional integer versionCode (default 1); increment for
#                       every Play Store upload
#
# Usage:
#   scripts/build-android.sh [--build-dir DIR] [--release] [--aab] [--fdroid]
#                            [--clean] [--help]
#   --fdroid builds the F-Droid variant (opt-in link previews, no automatic
#   GitHub update check; release APK is unsigned unless a keystore is supplied).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build-android"
BUILD_TYPE="Debug"
TARGET="apk"
CLEAN=0
FDROID=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --build-dir)
            shift
            [ "$#" -gt 0 ] || { echo "--build-dir needs a path" >&2; exit 2; }
            BUILD_DIR="$1"
            shift
            ;;
        --build-dir=*)
            BUILD_DIR="${1#--build-dir=}"
            shift
            ;;
        --release) BUILD_TYPE="Release"; shift ;;
        --aab) TARGET="aab"; shift ;;
        --fdroid) FDROID=1; shift ;;
        --clean) CLEAN=1; shift ;;
        --help|-h)
            sed -n '2,30p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

find_qt_android() {
    if [ -n "${PEERIA_QT_ANDROID:-}" ]; then
        echo "$PEERIA_QT_ANDROID"
        return
    fi
    local candidate
    for candidate in \
        "$HOME/.local/qt-android-610/6.10.2/android_arm64_v8a" \
        "$HOME/.local/qt-android/6.10.2/android_arm64_v8a" \
        "$HOME/Qt/6.10.2/android_arm64_v8a"
    do
        if [ -x "$candidate/bin/qt-cmake" ]; then
            echo "$candidate"
            return
        fi
    done
    return 1
}

QT_ANDROID="$(find_qt_android || true)"
if [ -z "$QT_ANDROID" ] || [ ! -x "$QT_ANDROID/bin/qt-cmake" ]; then
    cat >&2 <<'EOF'
Qt for Android not found.
Install a Qt 6.10+ Android kit + matching host tools (for example with aqtinstall):
  pip install aqtinstall
  aqt install-qt linux desktop 6.10.2 linux_gcc_64 -O "$HOME/.local/qt-android-610"
  aqt install-qt all_os android 6.10.2 android_arm64_v8a -m qtmultimedia \
      -O "$HOME/.local/qt-android-610"
Then set PEERIA_QT_ANDROID=/path/to/6.10.2/android_arm64_v8a.
EOF
    exit 1
fi
QT_ANDROID="$(cd "$QT_ANDROID" && pwd)"

if [ -n "${PEERIA_QT_HOST:-}" ]; then
    QT_HOST="$PEERIA_QT_HOST"
else
    QT_HOST="$(dirname "$QT_ANDROID")/gcc_64"
fi
if [ ! -d "$QT_HOST/lib/cmake/Qt6" ]; then
    echo "Matching desktop Qt host tools not found at $QT_HOST (set PEERIA_QT_HOST)." >&2
    exit 1
fi

ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
export ANDROID_SDK_ROOT
export ANDROID_HOME="$ANDROID_SDK_ROOT"
if [ -z "${ANDROID_NDK_ROOT:-}" ]; then
    ANDROID_NDK_ROOT="$(find "$ANDROID_SDK_ROOT/ndk" -mindepth 1 -maxdepth 1 -type d 2>/dev/null | sort -V | tail -1 || true)"
fi
if [ -z "${ANDROID_NDK_ROOT:-}" ] || [ ! -d "$ANDROID_NDK_ROOT" ]; then
    echo "Android NDK not found; install ndk;28.2.13676358 into $ANDROID_SDK_ROOT/ndk or set ANDROID_NDK_ROOT." >&2
    exit 1
fi
NDK_REV="$(sed -n 's/^Pkg.Revision *= *//p' "$ANDROID_NDK_ROOT/source.properties" 2>/dev/null | head -1)"
NDK_MAJOR="${NDK_REV%%.*}"
if [ -n "$NDK_MAJOR" ] && [ "$NDK_MAJOR" -lt 28 ]; then
    echo "Android NDK r28+ is required for 16 KB page-size support (found r$NDK_MAJOR at $ANDROID_NDK_ROOT)." >&2
    echo "Install ndk;28.2.13676358 or set ANDROID_NDK_ROOT." >&2
    exit 1
fi
export ANDROID_NDK_ROOT

if [ ! -d "$ANDROID_SDK_ROOT/platforms/android-36" ] ||
   [ ! -d "$ANDROID_SDK_ROOT/build-tools/36.0.0" ]; then
    echo "Android SDK platform 36 and build-tools 36.0.0 are required (targetSdk 36, Play requirement)." >&2
    echo "Install them with sdkmanager, e.g.:" >&2
    echo "  sdkmanager \"platforms;android-36\" \"build-tools;36.0.0\" \"ndk;28.2.13676358\"" >&2
    exit 1
fi

JAVA_HOME_USE="${PEERIA_JAVA_HOME:-}"
if [ -z "$JAVA_HOME_USE" ]; then
    for candidate in \
        "$HOME/.local/jdk17" \
        "/usr/lib/jvm/java-17-openjdk-amd64" \
        "/usr/lib/jvm/java-17-openjdk" \
        "${JAVA_HOME:-}"
    do
        if [ -n "$candidate" ] && [ -x "$candidate/bin/java" ]; then
            JAVA_HOME_USE="$candidate"
            break
        fi
    done
fi
if [ -z "$JAVA_HOME_USE" ] || [ ! -x "$JAVA_HOME_USE/bin/java" ]; then
    echo "JDK 17 is required for the Android Gradle build (set PEERIA_JAVA_HOME)." >&2
    exit 1
fi
JAVA_VERSION="$("$JAVA_HOME_USE/bin/java" -version 2>&1 | awk -F'"' '/version/ {print $2; exit}')"
JAVA_MAJOR="${JAVA_VERSION%%.*}"
case "$JAVA_MAJOR" in
    ''|*[!0-9]*)
        echo "Could not determine the Java major version (found '$JAVA_VERSION' at $JAVA_HOME_USE)." >&2
        exit 1
        ;;
esac
if [ "$JAVA_MAJOR" -lt 17 ]; then
    echo "JDK 17 or newer is required for the Android Gradle build; found $JAVA_VERSION at $JAVA_HOME_USE." >&2
    echo "Set PEERIA_JAVA_HOME=/path/to/jdk-17-or-newer and retry." >&2
    exit 1
fi
export JAVA_HOME="$JAVA_HOME_USE"
export PATH="$JAVA_HOME/bin:$PATH"

case "$(basename "$QT_ANDROID")" in
    android_arm64_v8a) ABI="arm64-v8a" ;;
    android_armv7) ABI="armeabi-v7a" ;;
    android_x86_64) ABI="x86_64" ;;
    android_x86) ABI="x86" ;;
    *) ABI="${ANDROID_ABI:-arm64-v8a}" ;;
esac

if [ "$CLEAN" = "1" ]; then
    rm -rf "$BUILD_DIR"
fi

echo "Qt Android : $QT_ANDROID"
echo "Qt host    : $QT_HOST"
echo "SDK / NDK  : $ANDROID_SDK_ROOT / $ANDROID_NDK_ROOT"
echo "JDK        : $JAVA_HOME ($JAVA_VERSION)"
if [ -n "${PEERIA_ANDROID_KEYSTORE_PATH:-}" ]; then
    if [ -z "${PEERIA_ANDROID_KEY_ALIAS:-}" ] ||
       [ -z "${PEERIA_ANDROID_KEYSTORE_PASSWORD:-}" ]; then
        echo "PEERIA_ANDROID_KEY_ALIAS and PEERIA_ANDROID_KEYSTORE_PASSWORD are required with PEERIA_ANDROID_KEYSTORE_PATH." >&2
        exit 1
    fi
    export QT_ANDROID_KEYSTORE_PATH="$PEERIA_ANDROID_KEYSTORE_PATH"
    export QT_ANDROID_KEYSTORE_ALIAS="$PEERIA_ANDROID_KEY_ALIAS"
    export QT_ANDROID_KEYSTORE_STORE_PASS="$PEERIA_ANDROID_KEYSTORE_PASSWORD"
    export QT_ANDROID_KEYSTORE_KEY_PASS="${PEERIA_ANDROID_KEY_PASSWORD:-$PEERIA_ANDROID_KEYSTORE_PASSWORD}"
    SIGNING_STATUS="signed (PEERIA_ANDROID_KEYSTORE_PATH configured)"
else
    SIGNING_STATUS="unsigned (set PEERIA_ANDROID_KEYSTORE_* for signed release)"
fi
echo "Build      : $BUILD_DIR ($BUILD_TYPE, $ABI, $TARGET)"
echo "Signing    : $SIGNING_STATUS"
echo "Variant    : $([ "$FDROID" = "1" ] && echo "F-Droid (PEERIA_FDROID=ON)" || echo "standard")"

CMAKE_EXTRA_ARGS=()
VERSION_CODE="${PEERIA_ANDROID_VERSION_CODE:-}"
if [ -z "$VERSION_CODE" ] && [ -f "$ROOT/android/version.properties" ]; then
    VERSION_CODE="$(sed -n 's/^VERSION_CODE=\([0-9][0-9]*\)$/\1/p' \
        "$ROOT/android/version.properties" | head -1)"
fi
if [ -n "$VERSION_CODE" ]; then
    case "$VERSION_CODE" in
        ''|0|*[!0-9]*|0*)
            echo "PEERIA_ANDROID_VERSION_CODE must be a positive integer without leading zeroes" >&2
            exit 2
            ;;
    esac
    CMAKE_EXTRA_ARGS+=("-DPEERIA_ANDROID_VERSION_CODE=$VERSION_CODE")
fi
if [ "$FDROID" = "1" ]; then
    CMAKE_EXTRA_ARGS+=("-DPEERIA_FDROID=ON")
fi

"$QT_ANDROID/bin/qt-cmake" -S "$ROOT" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DQT_HOST_PATH="$QT_HOST" \
    -DANDROID_SDK_ROOT="$ANDROID_SDK_ROOT" \
    -DANDROID_NDK_ROOT="$ANDROID_NDK_ROOT" \
    -DANDROID_ABI="$ABI" \
    -DANDROID_PLATFORM=android-28 \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    "${CMAKE_EXTRA_ARGS[@]}"

# Use the repository's pinned wrapper distribution (Gradle 8.11.1 + AGP 8.10.1)
# required for compileSdk/targetSdk 36 and 16 KB page-size packaging.
if [ -f "$ROOT/android/package/gradle/wrapper/gradle-wrapper.properties" ]; then
    mkdir -p "$BUILD_DIR/android/android-build/gradle/wrapper"
    cp "$ROOT/android/package/gradle/wrapper/gradle-wrapper.properties" \
       "$BUILD_DIR/android/android-build/gradle/wrapper/gradle-wrapper.properties"
fi

cmake --build "$BUILD_DIR" --target "$TARGET" -j"$(nproc)"

if [ "$TARGET" = "aab" ]; then
    ARTIFACT="$(find "$BUILD_DIR/android/android-build/build/outputs/bundle" -type f -name '*.aab' | sort | tail -1)"
    if [ -n "$ARTIFACT" ]; then
        echo "AAB: $ARTIFACT"
    else
        echo "Bundle build finished but no aab was found under $BUILD_DIR/android/android-build/build/outputs/bundle" >&2
        exit 1
    fi
else
    ARTIFACT="$(find "$BUILD_DIR/android/android-build/build/outputs/apk" -type f -name '*.apk' | sort | tail -1)"
    if [ -n "$ARTIFACT" ]; then
        echo "APK: $ARTIFACT"
    else
        echo "APK build finished but no apk was found under $BUILD_DIR/android/android-build/build/outputs/apk" >&2
        exit 1
    fi
fi
