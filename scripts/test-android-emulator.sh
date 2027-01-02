#!/usr/bin/env bash
# Smoke-test a debug Peeria Android APK on a connected emulator/device.
#
# Checks launch, foreground service/notification, onboarding/data-directory
# creation, Android Keystore seed encryption (no raw seed files), daemon start
# in the embedded core, and absence of fatal Java/native crashes.
#
# Usage:
#   scripts/test-android-emulator.sh [--apk PATH] [--serial SERIAL]
#
# Requires a debug APK (run-as is used for private app-file checks) and adb.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APK="${PEERIA_ANDROID_APK:-}"
SERIAL="${ANDROID_SERIAL:-}"
PACKAGE="org.peeria.app"
ACTIVITY="${PACKAGE}/.PeeriaActivity"

while [ "$#" -gt 0 ]; do
    case "$1" in
        --apk)
            shift
            [ "$#" -gt 0 ] || { echo "--apk needs a path" >&2; exit 2; }
            APK="$1"
            shift
            ;;
        --apk=*)
            APK="${1#--apk=}"
            shift
            ;;
        --serial)
            shift
            [ "$#" -gt 0 ] || { echo "--serial needs a value" >&2; exit 2; }
            SERIAL="$1"
            shift
            ;;
        --serial=*)
            SERIAL="${1#--serial=}"
            shift
            ;;
        --help|-h)
            sed -n '2,13p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

if [ -z "$APK" ]; then
    for candidate in \
        "$ROOT/dist/peeria-0.18.0-debug-arm64.apk" \
        "$ROOT/build-android/android/android-build/build/outputs/apk/debug/android-build-debug.apk"
    do
        if [ -f "$candidate" ]; then
            APK="$candidate"
            break
        fi
    done
fi
if [ -z "$APK" ] || [ ! -f "$APK" ]; then
    echo "Debug APK not found. Build one with scripts/build-android.sh or pass --apk PATH." >&2
    exit 1
fi

ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
ADB="${ADB:-$ANDROID_SDK_ROOT/platform-tools/adb}"
if [ ! -x "$ADB" ]; then
    ADB="$(command -v adb || true)"
fi
if [ -z "$ADB" ]; then
    echo "adb not found (set ANDROID_SDK_ROOT or ADB)." >&2
    exit 1
fi

ADB_ARGS=()
if [ -n "$SERIAL" ]; then
    ADB_ARGS=(-s "$SERIAL")
fi
adb_cmd() {
    if [ "${#ADB_ARGS[@]}" -gt 0 ]; then
        "$ADB" "${ADB_ARGS[@]}" "$@"
    else
        "$ADB" "$@"
    fi
}

if [ "$(adb_cmd get-state 2>/dev/null | tr -d '\r')" != "device" ]; then
    echo "No Android emulator/device connected (adb get-state != device)." >&2
    exit 1
fi

wait_for() {
    local description="$1"
    local timeout_sec="$2"
    shift 2
    local start=$SECONDS
    local next_log=$((SECONDS + 30))
    until "$@" >/dev/null 2>&1; do
        local elapsed=$((SECONDS - start))
        if [ "$elapsed" -ge "$timeout_sec" ]; then
            echo "Timed out waiting for: $description" >&2
            echo "Timed out waiting for: $description"
            return 1
        fi
        if [ "$SECONDS" -ge "$next_log" ]; then
            echo "Still waiting for $description (${elapsed}s/${timeout_sec}s)..."
            next_log=$((SECONDS + 30))
        fi
        sleep 1
    done
}

echo "Installing $APK..."
adb_cmd install -r "$APK" >/dev/null
adb_cmd shell pm clear "$PACKAGE" >/dev/null
# Android 13+ shows a runtime notification-permission prompt that would cover
# the onboarding screen; grant it up front on API 33+ (older APIs ignore this).
adb_cmd shell pm grant "$PACKAGE" android.permission.POST_NOTIFICATIONS >/dev/null 2>&1 || true
adb_cmd logcat -c

activity_resumed() {
    adb_cmd shell dumpsys activity activities 2>/dev/null \
        | grep -Eq '(mResumedActivity|topResumedActivity|ResumedActivity).*org.peeria.app/.PeeriaActivity'
}
service_foreground() {
    local out
    out="$(adb_cmd shell dumpsys activity services "$PACKAGE" 2>/dev/null || true)"
    grep -q 'PeeriaBackgroundService' <<<"$out" &&
        grep -q 'isForeground=true' <<<"$out"
}
onboarding_file_exists() {
    adb_cmd shell "run-as $PACKAGE test -f /data/user/0/$PACKAGE/files/$1" >/dev/null 2>&1
}
daemon_started() {
    adb_cmd shell "run-as $PACKAGE grep -q 'daemon created' /data/user/0/$PACKAGE/files/peeria.log" >/dev/null 2>&1
}

APP_PID=""
diagnostics() {
    local status=$?
    trap - EXIT
    if [ "$status" -ne 0 ] && [ -n "$APP_PID" ]; then
        echo "--- Peeria smoke diagnostics ---" >&2
        adb_cmd logcat -d --pid="$APP_PID" 2>/dev/null | tail -120 >&2 || true
        adb_cmd shell "run-as $PACKAGE ls /data/user/0/$PACKAGE/files" 2>/dev/null >&2 || true
    fi
    exit "$status"
}
trap diagnostics EXIT

echo "Launching $ACTIVITY..."
# Debug builds accept this intent extra and run the same device-held onboarding
# completion path as the UI button. This keeps the smoke test reliable on
# software-emulated (TCG) CI runners where QML UI rendering and uiautomator are
# extremely slow, while still exercising seed encryption and daemon startup.
launched=0
for launch_attempt in 1 2; do
    start_out="$(adb_cmd shell am start -n "$ACTIVITY" --ez peeria_smoke_onboarding true 2>&1 || true)"
    echo "$start_out"
    if wait_for "activity resumed" 240 activity_resumed; then
        launched=1
        break
    fi
    sleep 5
done
if [ "$launched" != "1" ]; then
    echo "Activity did not resume after launch retries."
    exit 1
fi
wait_for "foreground service" 240 service_foreground
for attempt in $(seq 1 60); do
    APP_PID="$(adb_cmd shell pidof "$PACKAGE" 2>/dev/null | tr -d '\r' | awk '{print $1}' || true)"
    [ -n "$APP_PID" ] && break
    sleep 1
done
if [ -z "$APP_PID" ]; then
    echo "Could not determine app PID after launch." >&2
    echo "Could not determine app PID after launch."
    exit 1
fi
wait_for "onboarding completion (debug smoke hook)" 600 onboarding_file_exists onboarding.json
wait_for "encrypted identity seed" 300 onboarding_file_exists identity.seed.enc
wait_for "embedded daemon startup" 300 daemon_started

FILES="$(adb_cmd shell "run-as $PACKAGE ls /data/user/0/$PACKAGE/files" | tr -d '\r')"
for required in onboarding.json device_cert.json identity.seed.enc root.seed.enc peeria.log; do
    if ! grep -qx "$required" <<<"$FILES"; then
        echo "Missing expected app file: $required" >&2
        echo "$FILES" >&2
        exit 1
    fi
done
for forbidden in identity.seed root.seed device.seed; do
    if grep -qx "$forbidden" <<<"$FILES"; then
        echo "Unexpected raw seed file on disk: $forbidden" >&2
        exit 1
    fi
done

if ! adb_cmd shell pidof "$PACKAGE" >/dev/null 2>&1; then
    echo "Peeria process exited during smoke test." >&2
    exit 1
fi
if adb_cmd logcat -d --pid="$APP_PID" 2>/dev/null \
        | grep -qE 'FATAL EXCEPTION|AndroidRuntime: FATAL'; then
    echo "Fatal exception found in Peeria logcat:" >&2
    adb_cmd logcat -d --pid="$APP_PID" 2>/dev/null \
        | grep -E -A20 'FATAL EXCEPTION|AndroidRuntime: FATAL' >&2
    exit 1
fi

echo "Android emulator smoke test passed."
