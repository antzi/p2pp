#!/bin/bash
set -euo pipefail

echo "[1/6] Installing build dependencies..."
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
    build-essential cmake pkg-config git ca-certificates \
    debhelper devscripts \
    qt6-base-dev libminiupnpc-dev libssl-dev libsodium-dev curl \
    >/dev/null 2>&1

echo "[2/6] Copying source tree..."
cp -a /src /build
cd /build

# Remove existing build dirs and .git to save space
rm -rf build .git

echo "[3/6] Configuring cmake..."
mkdir build && cd build
cmake .. \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_TESTING=OFF \
    2>&1 | tail -3

echo "[4/6] Building..."
make -j"$(nproc)" 2>&1 | tail -5

echo "[5/6] Building deb package..."
cd /build

# Determine runtime library package names for Ubuntu 24.04
MINIUPNPC_PKG=$(dpkg -S libminiupnpc.so.17 2>/dev/null | head -1 | cut -d: -f1)
QT_WIDGETS_PKG=$(dpkg -S libQt6Widgets.so.6 2>/dev/null | head -1 | cut -d: -f1)
QT_CORE_PKG=$(dpkg -S libQt6Core.so.6 2>/dev/null | head -1 | cut -d: -f1)
QT_GUI_PKG=$(dpkg -S libQt6Gui.so.6 2>/dev/null | head -1 | cut -d: -f1)
QT_DBUS_PKG=$(dpkg -S libQt6DBus.so.6 2>/dev/null | head -1 | cut -d: -f1)
SSL_PKG=$(dpkg -S libssl.so.3 2>/dev/null | head -1 | cut -d: -f1)

echo "  Runtime deps: $MINIUPNPC_PKG $QT_WIDGETS_PKG $QT_CORE_PKG $QT_GUI_PKG $QT_DBUS_PKG $SSL_PKG"

# Build the deb manually
PKGDIR=/tmp/p2pp_pkg
rm -rf "$PKGDIR"
mkdir -p "$PKGDIR/DEBIAN" \
         "$PKGDIR/usr/bin" \
         "$PKGDIR/usr/share/applications" \
         "$PKGDIR/usr/share/icons/hicolor/scalable/apps"

cp build/desktop/p2pp_desktop "$PKGDIR/usr/bin/p2pp_desktop"
chmod 755 "$PKGDIR/usr/bin/p2pp_desktop"
cp desktop/p2pp.desktop "$PKGDIR/usr/share/applications/"
cp desktop/p2pp.svg "$PKGDIR/usr/share/icons/hicolor/scalable/apps/"

cat > "$PKGDIR/DEBIAN/control" <<CTRL
Package: p2pp
Version: 0.1.0
Architecture: amd64
Maintainer: antzi <antzi@localhost>
Depends: $MINIUPNPC_PKG, $QT_CORE_PKG, $QT_DBUS_PKG, $QT_GUI_PKG, $QT_WIDGETS_PKG, $SSL_PKG
Recommends: tor
Section: net
Priority: optional
Homepage: https://github.com/antzi/p2pp_ai
Description: P2P Media Sharing application
 Share and download files via peer-to-peer BitTorrent DHT network.
 Supports BEP-5 DHT, BEP-44/46 metadata storage, BitTorrent wire protocol,
 MSE/PE encryption, author authentication with Ed25519 keys, and
 censorship resistance features.
CTRL

chmod 644 "$PKGDIR/DEBIAN/control"
find "$PKGDIR" -type d -exec chmod 755 {} +

dpkg-deb --build --root-owner-group "$PKGDIR" /out/p2pp_0.1.0_amd64.deb 2>&1

echo "[6/6] Done."
echo ""
echo "=== Package info ==="
dpkg-deb -I /out/p2pp_0.1.0_amd64.deb
echo ""
echo "=== Contents ==="
dpkg-deb -c /out/p2pp_0.1.0_amd64.deb
