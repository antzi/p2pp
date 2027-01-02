#!/usr/bin/env bash
# Build Linux packages for Peeria Node (headless server p2ppd):
#   - peeria-node_<version>_<arch>.deb
#   - peeria-node_<version>_linux_<arch>.tar.gz
#
# Usage: scripts/package-peeria-node.sh [BUILD_DIR] [OUT_DIR]
#   BUILD_DIR defaults to ./build and must contain server/p2ppd
#   OUT_DIR   defaults to ./dist
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-$REPO_ROOT/build}"
OUT_DIR="${2:-$REPO_ROOT/dist}"
BIN="$BUILD_DIR/server/p2ppd"

if [ ! -x "$BIN" ]; then
    echo "Error: $BIN not found or not executable. Build p2ppd first." >&2
    exit 1
fi
if ! command -v dpkg-deb >/dev/null 2>&1; then
    echo "Error: dpkg-deb is required (Debian/Ubuntu)." >&2
    exit 1
fi

VERSION="$(sed -n 's/^project([^)]* VERSION \([0-9][0-9.]*\).*/\1/p' "$REPO_ROOT/CMakeLists.txt" | head -1)"
VERSION="${VERSION:-0.18.0}"
ARCH="$(dpkg --print-architecture)"
case "$ARCH" in
    amd64) UNAME_ARCH="x86_64" ;;
    arm64) UNAME_ARCH="aarch64" ;;
    armhf) UNAME_ARCH="armv7l" ;;
    *) UNAME_ARCH="$(uname -m)" ;;
esac

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/peeria-node-deb.XXXXXX")"
TARSTAGE="$(mktemp -d "${TMPDIR:-/tmp}/peeria-node-tar.XXXXXX")"
cleanup() { rm -rf "$STAGE" "$TARSTAGE"; }
trap cleanup EXIT

mkdir -p "$OUT_DIR"

# ------------------------------------------------------------------ .deb ----
mkdir -p "$STAGE/DEBIAN" \
         "$STAGE/usr/bin" \
         "$STAGE/usr/lib/systemd/system" \
         "$STAGE/etc/peeria-node" \
         "$STAGE/usr/share/doc/peeria-node"

install -m 0755 "$BIN" "$STAGE/usr/bin/p2ppd"

cat > "$STAGE/usr/lib/systemd/system/peeria-node.service" <<'EOF'
[Unit]
Description=Peeria Node (headless P2P server)
Documentation=https://github.com/antzi/p2pp
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
DynamicUser=yes
StateDirectory=peeria-node
ConfigurationDirectory=peeria-node
ExecStart=/usr/bin/p2ppd --config /etc/peeria-node/node.conf
Restart=on-failure
RestartSec=5
# Optional: override environment variables in /etc/peeria-node/peeria-node.env
EnvironmentFile=-/etc/peeria-node/peeria-node.env
# Optional seed-at-rest encryption key (store a 32-byte key outside StateDirectory):
# LoadCredential=seed_key:/etc/peeria-node/seed.key
# Environment=PEERIA_SEED_KEY_FILE=%d/seed_key
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
ReadWritePaths=/var/lib/peeria-node
AmbientCapabilities=
CapabilityBoundingSet=

[Install]
WantedBy=multi-user.target
EOF

cat > "$STAGE/etc/peeria-node/node.conf" <<'EOF'
# Peeria Node configuration (/etc/peeria-node/node.conf)
# Edit and restart the service: sudo systemctl restart peeria-node

data_dir=/var/lib/peeria-node
listen_port=6881
dht_port=6881
http_bind=127.0.0.1
http_port=8787
name=Peeria Node
backup_all=false
# Share files placed in /var/lib/peeria-node/shared (optional):
# auto_share=/var/lib/peeria-node/shared
# auto_share_recursive=true
# To expose the Web UI on other interfaces, set http_bind=0.0.0.0 and
# configure a strong API token (required for non-loopback binds):
# http_bind=0.0.0.0
# api_token=change-me
# Enable UPnP discovery if this host is behind a home router (off by default):
# upnp=false
# Optional seed-at-rest encryption key file (mode 0600, stored outside data_dir):
# seed_key_file=/etc/peeria-node/seed.key
# Optional public base URL for explicit public collection BitTorrent/WebSeed exports
# (only discoverable public collections can be exported; see LEGACY_BITTORRENT.md):
# public_url=https://node.example.com
EOF
printf '/etc/peeria-node/node.conf\n' > "$STAGE/DEBIAN/conffiles"
chmod 0644 "$STAGE/DEBIAN/conffiles"

if [ -f "$REPO_ROOT/server/README.md" ]; then
    install -m 0644 "$REPO_ROOT/server/README.md" "$STAGE/usr/share/doc/peeria-node/README.md"
fi
if [ -f "$REPO_ROOT/README.md" ]; then
    install -m 0644 "$REPO_ROOT/README.md" "$STAGE/usr/share/doc/peeria-node/PROJECT_README.md"
fi
install -m 0644 "$REPO_ROOT/third_party/qrcodejs/LICENSE" "$STAGE/usr/share/doc/peeria-node/qrcodejs.LICENSE"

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
printf '%s\n' "$DEPS" | grep -q 'libcurl' || {
    echo "Error: failed to derive curl/libc runtime dependencies for $BIN." >&2
    exit 1
}
add_dep ca-certificates
add_dep curl

cat > "$STAGE/DEBIAN/control" <<EOF
Package: peeria-node
Version: $VERSION
Architecture: $ARCH
Maintainer: antzi <agiokov@gmail.com>
Depends: $DEPS
Recommends: curl, tor
Section: net
Priority: optional
Homepage: https://github.com/antzi/p2pp
Description: Peeria Node — headless peer-to-peer backup and media server.
 Runs the Peeria core without a GUI, with a JSON HTTP API and embedded Web UI,
 auto-share folder seeding, catalog backup-all auto-fetch caching of contacts' collections, persistent
 message log, and Docker/VM deployment support.
EOF
chmod 0644 "$STAGE/DEBIAN/control"
find "$STAGE" -type d -exec chmod 0755 {} +

OUT_DEB="$OUT_DIR/peeria-node_${VERSION}_${ARCH}.deb"
dpkg-deb --build --root-owner-group "$STAGE" "$OUT_DEB" >/dev/null

# --------------------------------------------------------------- tar.gz -----
TARDIR="$TARSTAGE/peeria-node-${VERSION}-linux-${UNAME_ARCH}"
mkdir -p "$TARDIR"
install -m 0755 "$BIN" "$TARDIR/p2ppd"
install -m 0644 "$STAGE/usr/lib/systemd/system/peeria-node.service" "$TARDIR/peeria-node.service.example"
install -m 0644 "$STAGE/etc/peeria-node/node.conf" "$TARDIR/node.conf.example"
[ -f "$REPO_ROOT/server/README.md" ] && install -m 0644 "$REPO_ROOT/server/README.md" "$TARDIR/README.md"
[ -f "$REPO_ROOT/docker-compose.yml" ] && install -m 0644 "$REPO_ROOT/docker-compose.yml" "$TARDIR/docker-compose.yml.example"
install -m 0644 "$REPO_ROOT/third_party/qrcodejs/LICENSE" "$TARDIR/qrcodejs.LICENSE"
OUT_TAR="$OUT_DIR/peeria-node_${VERSION}_linux_${UNAME_ARCH}.tar.gz"
tar -C "$TARSTAGE" -czf "$OUT_TAR" "$(basename "$TARDIR")"

echo "$OUT_DEB"
echo "$OUT_TAR"
