#!/usr/bin/env bash
# Build a Debian/Ubuntu .deb package for the Peeria desktop app (Qt 6 Quick/QML).
#
# Usage: scripts/package-peeria-desktop.sh [BUILD_DIR] [OUT_DIR]
#   BUILD_DIR defaults to ./build and must contain desktop-qml/peeria_desktop
#   OUT_DIR   defaults to ./dist
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-$REPO_ROOT/build}"
OUT_DIR="${2:-$REPO_ROOT/dist}"
BIN="$BUILD_DIR/desktop-qml/peeria_desktop"

if [ ! -x "$BIN" ]; then
    echo "Error: $BIN not found or not executable. Build peeria_desktop first." >&2
    exit 1
fi
if ! command -v dpkg-deb >/dev/null 2>&1; then
    echo "Error: dpkg-deb is required (Debian/Ubuntu)." >&2
    exit 1
fi

VERSION="$(sed -n 's/^project([^)]* VERSION \([0-9][0-9.]*\).*/\1/p' "$REPO_ROOT/CMakeLists.txt" | head -1)"
VERSION="${VERSION:-0.15.0}"
ARCH="$(dpkg --print-architecture)"
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/peeria-deb.XXXXXX")"
TARSTAGE="$(mktemp -d "${TMPDIR:-/tmp}/peeria-desktop-tar.XXXXXX")"
cleanup() { rm -rf "$STAGE" "$TARSTAGE"; }
trap cleanup EXIT

mkdir -p "$OUT_DIR"
mkdir -p "$STAGE/DEBIAN" \
         "$STAGE/usr/bin" \
         "$STAGE/usr/share/applications" \
         "$STAGE/usr/share/icons/hicolor/scalable/apps" \
         "$STAGE/usr/share/metainfo" \
         "$STAGE/usr/share/doc/peeria"

install -m 0755 "$BIN" "$STAGE/usr/bin/peeria_desktop"
install -d "$STAGE/usr/share/peeria/scripts"
for helper in \
    scripts/peeria-byo-vm.py \
    scripts/install-peeria-node.sh \
    scripts/peeria-node-preflight.sh \
    scripts/harden-peeria-vps.sh \
    scripts/peeria_vps_hardening.py \
    scripts/peeria-recovery.py \
    scripts/peeria-device-pair.py
do
    install -m 0755 "$REPO_ROOT/$helper" "$STAGE/usr/share/peeria/scripts/"
done
# Bundle the server package when it has been built alongside the desktop app.
NODE_DEB=""
for node_dir in "$OUT_DIR" "$REPO_ROOT/dist"; do
    if compgen -G "$node_dir/peeria-node_*.deb" >/dev/null; then
        NODE_DEB="$(ls -t "$node_dir"/peeria-node_*.deb | head -1)"
        break
    fi
done
if [ -n "$NODE_DEB" ]; then
    install -m 0644 "$NODE_DEB" "$STAGE/usr/share/peeria/peeria-node.deb"
fi
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.desktop" "$STAGE/usr/share/applications/peeria.desktop"
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.svg" "$STAGE/usr/share/icons/hicolor/scalable/apps/peeria.svg"
[ -f "$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.metainfo.xml" ] && \
    install -m 0644 "$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.metainfo.xml" \
        "$STAGE/usr/share/metainfo/org.peeria.Peeria.metainfo.xml"
[ -f "$REPO_ROOT/README.md" ] && install -m 0644 "$REPO_ROOT/README.md" "$STAGE/usr/share/doc/peeria/README.md"
[ -f "$REPO_ROOT/BRANDING.md" ] && install -m 0644 "$REPO_ROOT/BRANDING.md" "$STAGE/usr/share/doc/peeria/BRANDING.md"
[ -f "$REPO_ROOT/LICENSE" ] && install -m 0644 "$REPO_ROOT/LICENSE" "$STAGE/usr/share/doc/peeria/copyright"
[ -f "$REPO_ROOT/DISCLAIMER.md" ] && install -m 0644 "$REPO_ROOT/DISCLAIMER.md" "$STAGE/usr/share/doc/peeria/DISCLAIMER.md"
install -m 0644 "$REPO_ROOT/third_party/qrcodegen/LICENSE" "$STAGE/usr/share/doc/peeria/qrcodegen.LICENSE"
install -m 0644 "$REPO_ROOT/third_party/qrcodejs/LICENSE" "$STAGE/usr/share/doc/peeria/qrcodejs.LICENSE"

# Runtime library dependencies from ldd; QML modules are loaded at runtime and
# are not visible to ldd, so list the required QML packages explicitly.
DEPS=""
declare -A SEEN_DEPS=()
add_dep() {
    local pkg="$1"
    [ -n "$pkg" ] || return 0
    pkg="${pkg%%:*}"
    [ -n "${SEEN_DEPS[$pkg]:-}" ] && return 0
    SEEN_DEPS[$pkg]=1
    DEPS="${DEPS:+$DEPS, }$pkg"
}

# shellcheck source=scripts/package-deps.sh
. "$REPO_ROOT/scripts/package-deps.sh"
peeria_add_elf_depends "$BIN"
printf '%s\n' "$DEPS" | grep -q 'libqt6' || {
    echo "Error: failed to derive Qt runtime dependencies for $BIN." >&2
    exit 1
}
for pkg in \
    qml6-module-qtquick \
    qml6-module-qtquick-controls \
    qml6-module-qtquick-dialogs \
    qml6-module-qtquick-layouts \
    qml6-module-qtquick-window \
    qml6-module-qtquick-templates \
    qml6-module-qtmultimedia \
    qml6-module-qtqml \
    qml6-module-qtqml-models \
    qml6-module-qtqml-workerscript \
    qt6-qpa-plugins \
    gstreamer1.0-plugins-base \
    gstreamer1.0-plugins-good \
    libqt6svg6 \
    qt6-svg-plugins
do
    if dpkg -s "$pkg" >/dev/null 2>&1; then
        add_dep "$pkg"
    fi
done

cat > "$STAGE/DEBIAN/control" <<EOF
Package: peeria
Version: $VERSION
Architecture: $ARCH
Maintainer: antzi <agiokov@gmail.com>
Depends: $DEPS
Recommends: tor
Section: net
Priority: optional
Homepage: https://github.com/antzi/p2pp
Description: Peeria — Your people. Your media. Your network — nobody else's.
 Peeria is an independent, censorship-free peer-to-peer social network,
 media-sharing and messaging desktop application. It combines a social feed
 of signed catalog posts with inline image/video/audio collection previews,
 private messaging, contacts and Merkle-verified P2P media collections, with
 no central service provider. Built with a C core (libp2pp) and Qt 6
 Quick/QML.
EOF

chmod 0644 "$STAGE/DEBIAN/control"
find "$STAGE" -type d -exec chmod 0755 {} +

OUT="$OUT_DIR/peeria_${VERSION}_${ARCH}.deb"
dpkg-deb --build --root-owner-group "$STAGE" "$OUT" >/dev/null

# Portable desktop tarball (binary, BYO-VM helper scripts, desktop entry, icon, docs)
UNAME_ARCH="$(uname -m)"
TARDIR="$TARSTAGE/peeria-${VERSION}-linux-${UNAME_ARCH}"
mkdir -p "$TARDIR"
install -m 0755 "$BIN" "$TARDIR/peeria_desktop"
install -d "$TARDIR/scripts"
for helper in \
    scripts/peeria-byo-vm.py \
    scripts/install-peeria-node.sh \
    scripts/peeria-node-preflight.sh \
    scripts/harden-peeria-vps.sh \
    scripts/peeria_vps_hardening.py \
    scripts/peeria-recovery.py \
    scripts/peeria-device-pair.py
do
    install -m 0755 "$REPO_ROOT/$helper" "$TARDIR/scripts/"
done
if compgen -G "$REPO_ROOT/dist/peeria-node_*.deb" >/dev/null; then
    NODE_DEB="$(ls -t "$REPO_ROOT"/dist/peeria-node_*.deb | head -1)"
    install -m 0644 "$NODE_DEB" "$TARDIR/peeria-node.deb"
fi
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.desktop" "$TARDIR/peeria.desktop"
install -m 0644 "$REPO_ROOT/desktop-qml/peeria.svg" "$TARDIR/peeria.svg"
[ -f "$REPO_ROOT/README.md" ] && install -m 0644 "$REPO_ROOT/README.md" "$TARDIR/README.md"
[ -f "$REPO_ROOT/BRANDING.md" ] && install -m 0644 "$REPO_ROOT/BRANDING.md" "$TARDIR/BRANDING.md"
[ -f "$REPO_ROOT/DISCLAIMER.md" ] && install -m 0644 "$REPO_ROOT/DISCLAIMER.md" "$TARDIR/DISCLAIMER.md"
install -m 0644 "$REPO_ROOT/third_party/qrcodegen/LICENSE" "$TARDIR/qrcodegen.LICENSE"
install -m 0644 "$REPO_ROOT/third_party/qrcodejs/LICENSE" "$TARDIR/qrcodejs.LICENSE"
OUT_TAR="$OUT_DIR/peeria_${VERSION}_linux_${UNAME_ARCH}.tar.gz"
tar -C "$TARSTAGE" -czf "$OUT_TAR" "$(basename "$TARDIR")"

echo "$OUT"
echo "$OUT_TAR"
