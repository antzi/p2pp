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
        "$ROOT/dist/peeria-0.8.0-debug-arm64.apk" \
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
    local attempts="$2"
    shift 2
    local i
    for ((i = 0; i < attempts; i++)); do
        if "$@" >/dev/null 2>&1; then
            return 0
        fi
        if [ $((i % 20)) -eq 19 ]; then
            echo "Still waiting for $description (attempt $((i + 1))/$attempts)..."
        fi
        sleep 1
    done
    echo "Timed out waiting for: $description" >&2
    echo "Timed out waiting for: $description"
    return 1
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

echo "Launching $ACTIVITY..."
# Software-emulated (TCG) CI devices can take several minutes to cold-start
# Qt and reach the resumed state; retry `am start` rather than failing silently.
launched=0
for launch_attempt in 1 2 3 4; do
    start_out="$(adb_cmd shell am start -n "$ACTIVITY" 2>&1 || true)"
    echo "$start_out"
    if wait_for "activity resumed" 120 activity_resumed; then
        launched=1
        break
    fi
    sleep 5
done
if [ "$launched" != "1" ]; then
    echo "Activity did not resume after launch retries."
    exit 1
fi
wait_for "foreground service" 120 service_foreground
APP_PID=""
for attempt in $(seq 1 60); do
    APP_PID="$(adb_cmd shell pidof "$PACKAGE" 2>/dev/null | tr -d '\r' | awk '{print $1}')"
    [ -n "$APP_PID" ] && break
    sleep 1
done
if [ -z "$APP_PID" ]; then
    echo "Could not determine app PID after launch." >&2
    exit 1
fi

# Tap the first-run "Start on my devices" button. Prefer its accessibility
# bounds from uiautomator so layout/compact changes do not break the smoke
# test; fall back to proportional coordinates if the dump is unavailable.
tap_onboarding_start() {
    local xml bounds x1 y1 x2 y2
    xml="$(adb_cmd shell uiautomator dump /sdcard/peeria_ui.xml >/dev/null 2>&1 &&            adb_cmd exec-out cat /sdcard/peeria_ui.xml 2>/dev/null || true)"
    bounds="$(printf '%s' "$xml" | sed 's/></>\n</g' | \
        grep -m1 'Start with device-held identity' | \
        sed -n 's/.*bounds="\[\([0-9]*\),\([0-9]*\)\]\[\([0-9]*\),\([0-9]*\)\]".*/\1 \2 \3 \4/p' || true)"
    if [[ "$bounds" =~ ^[0-9]+\ [0-9]+\ [0-9]+\ [0-9]+$ ]]; then
        read -r x1 y1 x2 y2 <<<"$bounds"
        adb_cmd shell input tap $(( (x1 + x2) / 2 )) $(( (y1 + y2) / 2 ))
    elif [[ "$WIDTH" =~ ^[0-9]+$ ]] && [[ "$HEIGHT" =~ ^[0-9]+$ ]]; then
        adb_cmd shell input tap $((WIDTH * 50 / 100)) $((HEIGHT * 28 / 100))
    fi
}

SIZE="$(adb_cmd shell wm size 2>/dev/null | tr -d '\r' | awk -F': ' '/Physical size/ {print $2}' | tail -1 || true)"
if [ -z "$SIZE" ]; then
    SIZE="$(adb_cmd shell wm size 2>/dev/null | tr -d '\r' | awk '/Override size/ {print $NF}' | tail -1 || true)"
fi
WIDTH="${SIZE%x*}"
HEIGHT="${SIZE#*x}"
sleep 4
onboarding_started=0
for attempt in 1 2 3 4 5 6 7 8 9 10; do
    if onboarding_file_exists onboarding.json; then
        onboarding_started=1
        break
    fi
    tap_onboarding_start
    for tick in $(seq 1 20); do
        if onboarding_file_exists onboarding.json; then
            onboarding_started=1
            break 2
        fi
        sleep 1
    done
    sleep 2
done
if [ "$onboarding_started" != "1" ]; then
    echo "Timed out waiting for fresh-onboarding Start button" >&2
    echo "Timed out waiting for fresh-onboarding Start button"
    exit 1
fi
wait_for "encrypted identity seed" 120 onboarding_file_exists identity.seed.enc
wait_for "embedded daemon startup" 180 daemon_started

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
