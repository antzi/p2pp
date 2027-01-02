#!/usr/bin/env bash
# Build a portable AppImage for the Peeria Qt 6 Quick/QML desktop app.
#
# Usage:
#   scripts/package-peeria-appimage.sh [BUILD_DIR] [OUT_DIR] [--stage-only]
#
# BUILD_DIR defaults to ./build and must contain desktop-qml/peeria_desktop.
# OUT_DIR   defaults to ./dist. With --stage-only the AppDir is staged at
#           OUT_DIR/Peeria.AppDir and no AppImage tooling is required.
#
# Preferred tooling: linuxdeploy + linuxdeploy-plugin-qt (bundles Qt libraries,
# QML modules and plugins). If only appimagetool is installed a lightweight
# manual Qt/QML bundle is assembled before invoking appimagetool.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR=""
OUT_DIR=""
STAGE_ONLY=0

usage() {
    sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE_ONLY=1; shift ;;
        -h|--help) usage; exit 0 ;;
        -*)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
        *)
            if [ -z "$BUILD_DIR" ]; then
                BUILD_DIR="$1"
            elif [ -z "$OUT_DIR" ]; then
                OUT_DIR="$1"
            else
                echo "Unexpected argument: $1" >&2
                exit 2
            fi
            shift
            ;;
    esac
done

BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/build}"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/dist}"
BIN="$BUILD_DIR/desktop-qml/peeria_desktop"

if [ ! -x "$BIN" ]; then
    echo "Error: $BIN not found or not executable. Build peeria_desktop first." >&2
    exit 1
fi

VERSION="$(sed -n 's/^project([^)]* VERSION \([0-9][0-9.]*\).*/\1/p' "$REPO_ROOT/CMakeLists.txt" | head -1)"
VERSION="${VERSION:-0.17.0}"
case "$(uname -m)" in
    x86_64|amd64) APPIMAGE_ARCH="x86_64" ;;
    aarch64|arm64) APPIMAGE_ARCH="aarch64" ;;
    armv7l|armhf) APPIMAGE_ARCH="armhf" ;;
    *) APPIMAGE_ARCH="$(uname -m)" ;;
esac

mkdir -p "$OUT_DIR"

WORK_DIR=""
cleanup() {
    if [ -n "$WORK_DIR" ]; then
        rm -rf "$WORK_DIR"
    fi
}
trap cleanup EXIT

if [ "$STAGE_ONLY" -eq 1 ]; then
    APPDIR="$OUT_DIR/Peeria.AppDir"
    rm -rf "$APPDIR"
    WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/peeria-appimage-work.XXXXXX")"
else
    WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/peeria-appimage-work.XXXXXX")"
    APPDIR="$WORK_DIR/Peeria.AppDir"
fi

mkdir -p "$APPDIR/usr/bin" \
         "$APPDIR/usr/share/applications" \
         "$APPDIR/usr/share/icons/hicolor/scalable/apps" \
         "$APPDIR/usr/share/metainfo" \
         "$APPDIR/usr/share/peeria/scripts"
install -m 0755 "$BIN" "$APPDIR/usr/bin/peeria_desktop"
for helper in \
    scripts/peeria-byo-vm.py \
    scripts/install-peeria-node.sh \
    scripts/peeria-node-preflight.sh \
    scripts/harden-peeria-vps.sh \
    scripts/peeria_vps_hardening.py \
    scripts/peeria-recovery.py \
    scripts/peeria-device-pair.py
do
    install -m 0755 "$REPO_ROOT/$helper" "$APPDIR/usr/share/peeria/scripts/"
done
NODE_DEB=""
for node_dir in "$OUT_DIR" "$REPO_ROOT/dist"; do
    if compgen -G "$node_dir/peeria-node_*.deb" >/dev/null; then
        NODE_DEB="$(ls -t "$node_dir"/peeria-node_*.deb | head -1)"
        break
    fi
done
if [ -n "$NODE_DEB" ]; then
    install -m 0644 "$NODE_DEB" "$APPDIR/usr/share/peeria/peeria-node.deb"
fi
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.desktop" \
    "$APPDIR/usr/share/applications/peeria.desktop"
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.svg" \
    "$APPDIR/usr/share/icons/hicolor/scalable/apps/peeria.svg"
if [ -f "$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.metainfo.xml" ]; then
    install -m 0644 "$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.metainfo.xml" \
        "$APPDIR/usr/share/metainfo/org.peeria.Peeria.metainfo.xml"
fi
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.desktop" "$APPDIR/peeria.desktop"
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.svg" "$APPDIR/peeria.svg"

cat > "$APPDIR/AppRun" <<'APPRUN'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
export PATH="$HERE/usr/bin:$PATH"
export LD_LIBRARY_PATH="$HERE/usr/lib:$HERE/usr/lib/x86_64-linux-gnu:$HERE/usr/lib/aarch64-linux-gnu:${LD_LIBRARY_PATH:-}"
export QT_PLUGIN_PATH="$HERE/usr/plugins:${QT_PLUGIN_PATH:-}"
export QML2_IMPORT_PATH="$HERE/usr/qml:${QML2_IMPORT_PATH:-}"
export XDG_DATA_DIRS="$HERE/usr/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
exec "$HERE/usr/bin/peeria_desktop" "$@"
APPRUN
chmod 0755 "$APPDIR/AppRun"

if [ "$STAGE_ONLY" -eq 1 ]; then
    echo "$APPDIR"
    exit 0
fi

find_qmake() {
    if [ -n "${QMAKE:-}" ] && command -v "$QMAKE" >/dev/null 2>&1; then
        command -v "$QMAKE"
        return 0
    fi
    local candidate
    for candidate in qmake6 qmake-qt6 qmake; do
        if command -v "$candidate" >/dev/null 2>&1; then
            command -v "$candidate"
            return 0
        fi
    done
    return 1
}

bundle_qt_manually() {
    local qmake_bin="$1"
    local qt_plugins qt_qml qt_libs
    qt_plugins="$("$qmake_bin" -query QT_INSTALL_PLUGINS 2>/dev/null || true)"
    qt_qml="$("$qmake_bin" -query QT_INSTALL_QML 2>/dev/null || true)"
    qt_libs="$("$qmake_bin" -query QT_INSTALL_LIBS 2>/dev/null || true)"

    mkdir -p "$APPDIR/usr/lib" "$APPDIR/usr/plugins" "$APPDIR/usr/qml"

    copy_ldd_deps() {
        local target="$1"
        ldd "$target" 2>/dev/null | awk '{
            if ($1 ~ /\//) print $1;
            else if ($3 ~ /^\//) print $3;
        }' | while IFS= read -r lib; do
            [ -f "$lib" ] || continue
            case "$(basename "$lib")" in
                ld-linux*|libc.so*|libm.so*|libpthread.so*|libdl.so*|librt.so*|libresolv.so*)
                    continue ;;
            esac
            cp -L "$lib" "$APPDIR/usr/lib/" 2>/dev/null || true
        done
    }
    copy_ldd_deps "$BIN"

    if [ -n "$qt_plugins" ] && [ -d "$qt_plugins" ]; then
        local dir
        for dir in platforms imageformats iconengines generic multimedia \
                   wayland-decoration-client wayland-graphics-integration-client \
                   wayland-shell-integration xcbglintegrations tls networkinformation; do
            if [ -d "$qt_plugins/$dir" ]; then
                mkdir -p "$APPDIR/usr/plugins/$dir"
                cp -a "$qt_plugins/$dir/." "$APPDIR/usr/plugins/$dir/" 2>/dev/null || true
                find "$APPDIR/usr/plugins/$dir" -name '*.so' -type f -print0 |
                    while IFS= read -r -d '' plugin; do copy_ldd_deps "$plugin"; done
            fi
        done
    fi

    if [ -n "$qt_qml" ] && [ -d "$qt_qml" ]; then
        local module
        for module in QtQuick QtQuick.2 QtQml Qt QtMultimedia QtQuick3D; do
            if [ -d "$qt_qml/$module" ]; then
                cp -a "$qt_qml/$module" "$APPDIR/usr/qml/" 2>/dev/null || true
            fi
        done
        find "$APPDIR/usr/qml" -name '*.so' -type f -print0 2>/dev/null |
            while IFS= read -r -d '' plugin; do copy_ldd_deps "$plugin"; done
    fi

    if [ -n "$qt_libs" ] && [ -d "$qt_libs" ]; then
        find "$qt_libs" -maxdepth 1 -name 'libQt6*.so.*' -type f -print0 2>/dev/null |
            while IFS= read -r -d '' lib; do
                cp -L "$lib" "$APPDIR/usr/lib/" 2>/dev/null || true
            done
    fi
}

if command -v linuxdeploy >/dev/null 2>&1 && command -v linuxdeploy-plugin-qt >/dev/null 2>&1; then
    OUTPUT_WORK="$WORK_DIR/out"
    mkdir -p "$OUTPUT_WORK"
    if QMAKE_BIN="$(find_qmake || true)" && [ -n "$QMAKE_BIN" ]; then
        export QMAKE="$QMAKE_BIN"
    fi
    (
        cd "$OUTPUT_WORK"
        ARCH="$APPIMAGE_ARCH" linuxdeploy --appdir "$APPDIR" --plugin qt --output appimage
    )
    generated="$(find "$OUTPUT_WORK" -maxdepth 1 -type f -name '*.AppImage' | head -1)"
    if [ -z "$generated" ]; then
        echo "Error: linuxdeploy did not produce an AppImage." >&2
        exit 1
    fi
    OUT="$OUT_DIR/peeria_${VERSION}_${APPIMAGE_ARCH}.AppImage"
    install -m 0755 "$generated" "$OUT"
elif command -v appimagetool >/dev/null 2>&1; then
    if qmake_bin="$(find_qmake)"; then
        bundle_qt_manually "$qmake_bin"
    else
        echo "Warning: qmake not found; building an AppImage without bundling Qt libraries." >&2
    fi
    OUT="$OUT_DIR/peeria_${VERSION}_${APPIMAGE_ARCH}.AppImage"
    ARCH="$APPIMAGE_ARCH" appimagetool "$APPDIR" "$OUT"
else
    echo "Error: AppImage tooling not found." >&2
    echo "Install linuxdeploy + linuxdeploy-plugin-qt (recommended), or appimagetool," >&2
    echo "or run with --stage-only to create the AppDir recipe without packaging." >&2
    exit 1
fi

echo "$OUT"
