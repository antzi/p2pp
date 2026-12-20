#!/usr/bin/env bash
# Build a Flatpak bundle for the Peeria Qt 6 Quick/QML desktop app using the
# recipe in packaging/flatpak/org.peeria.Peeria.yaml.
#
# Usage:
#   scripts/package-peeria-flatpak.sh [--build-dir DIR] [--repo DIR]
#                                      [--bundle FILE] [--validate-only]
#
# Requires flatpak-builder and the org.kde.Sdk//6.8 runtime/SDK
# (flatpak install flathub org.kde.Sdk//6.8 org.kde.Platform//6.8).
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MANIFEST="$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.yaml"
BUILD_DIR="$REPO_ROOT/build-flatpak"
REPO_DIR="$REPO_ROOT/dist/flatpak-repo"
BUNDLE=""
VALIDATE_ONLY=0

usage() {
    sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir) BUILD_DIR="${2:?--build-dir requires a value}"; shift 2 ;;
        --build-dir=*) BUILD_DIR="${1#*=}"; shift ;;
        --repo) REPO_DIR="${2:?--repo requires a value}"; shift 2 ;;
        --repo=*) REPO_DIR="${1#*=}"; shift ;;
        --bundle) BUNDLE="${2:?--bundle requires a value}"; shift 2 ;;
        --bundle=*) BUNDLE="${1#*=}"; shift ;;
        --validate-only) VALIDATE_ONLY=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

required_files=(
    "$MANIFEST"
    "$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.desktop"
    "$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.metainfo.xml"
    "$REPO_ROOT/desktop-qml/peeria.svg"
    "$REPO_ROOT/desktop-qml/peeria.desktop"
)
for f in "${required_files[@]}"; do
    if [ ! -f "$f" ]; then
        echo "Error: required Flatpak recipe file missing: $f" >&2
        exit 1
    fi
done
for needle in 'app-id: org.peeria.Peeria' 'runtime: org.kde.Platform' \
              'command: peeria_desktop' 'name: libsodium' 'name: peeria'; do
    if ! grep -qF "$needle" "$MANIFEST"; then
        echo "Error: Flatpak manifest missing required entry: $needle" >&2
        exit 1
    fi
done
if command -v python3 >/dev/null 2>&1; then
    python3 - "$REPO_ROOT/packaging/flatpak/org.peeria.Peeria.metainfo.xml" <<'PY'
import sys, xml.etree.ElementTree as ET
ET.parse(sys.argv[1])
PY
fi

if [ "$VALIDATE_ONLY" -eq 1 ]; then
    echo "Flatpak recipe validated: $MANIFEST"
    exit 0
fi

if ! command -v flatpak-builder >/dev/null 2>&1; then
    echo "Error: flatpak-builder is required (flatpak install org.flatpak.Builder)." >&2
    echo "Hint: run with --validate-only to check the recipe files." >&2
    exit 1
fi

mkdir -p "$(dirname "$BUILD_DIR")" "$REPO_DIR" "$REPO_ROOT/dist"
echo "==> Building Flatpak: $MANIFEST"
flatpak-builder --force-clean --repo="$REPO_DIR" "$BUILD_DIR" "$MANIFEST"
echo "Required runtime/SDK: org.kde.Platform//6.8 and org.kde.Sdk//6.8"

if [ -n "$BUNDLE" ]; then
    mkdir -p "$(dirname "$BUNDLE")"
    flatpak build-bundle "$REPO_DIR" "$BUNDLE" org.peeria.Peeria
    echo "$BUNDLE"
fi
