#!/usr/bin/env bash
# Build Peeria release artifacts for the current platform and optionally
# publish them to GitHub Releases / Docker Hub.
#
# Usage:
#   scripts/release.sh [VERSION] [options]
#
# Options:
#   --build-dir DIR   Build directory (default: ./build-release)
#   --dist-dir DIR    Output directory (default: ./dist)
#   --skip-desktop    Only build Peeria Node artifacts
#   --appimage        Also build the desktop AppImage (requires linuxdeploy/qt plugin or appimagetool)
#   --flatpak         Also build the desktop Flatpak bundle (requires flatpak-builder + org.kde.Sdk//6.8)
#   --docker          Also build/tag/push the Docker image
#   --upload          Create/update the GitHub Release v<VERSION> and upload assets (requires gh)
#   --tag             Tag/push logic is not performed here; create/push git tag yourself first
#
# Current platform coverage (local Linux release helper; CI release workflow
# also builds Android signed APK/AAB, AppImage and Flatpak on tags):
#   - Linux desktop (Qt 6 Quick/QML): peeria_<version>_<arch>.deb, .tar.gz
#     (optional --appimage / --flatpak)
#   - Peeria Node headless server:    peeria-node_<version>_<arch>.deb
#                                     peeria-node_<version>_linux_<arch>.tar.gz
#   - Docker image:                   antzi/peeria-node:<version> + :latest
#   - Android signed APK/AAB:         scripts/build-android.sh --release --aab
#                                     or .github/workflows/release.yml
#
# Planned target platforms (once ported/buildable):
#   - Windows:  .msi installer (plus optional portable .zip)
#   - macOS:    notarized .dmg
#   - iOS:      .ipa via TestFlight/App Store
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION=""
BUILD_DIR="$REPO_ROOT/build-release"
DIST_DIR="$REPO_ROOT/dist"
SKIP_DESKTOP=0
DO_APPIMAGE=0
DO_FLATPAK=0
DO_DOCKER=0
DO_UPLOAD=0

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir) BUILD_DIR="${2:?--build-dir requires a value}"; shift 2 ;;
        --build-dir=*) BUILD_DIR="${1#*=}"; shift ;;
        --dist-dir) DIST_DIR="${2:?--dist-dir requires a value}"; shift 2 ;;
        --dist-dir=*) DIST_DIR="${1#*=}"; shift ;;
        --skip-desktop) SKIP_DESKTOP=1; shift ;;
        --appimage) DO_APPIMAGE=1; shift ;;
        --flatpak) DO_FLATPAK=1; shift ;;
        --docker) DO_DOCKER=1; shift ;;
        --upload) DO_UPLOAD=1; shift ;;
        -h|--help) sed -n '2,32p' "$0"; exit 0 ;;
        -*) echo "Unknown option: $1" >&2; exit 2 ;;
        *) VERSION="$1"; shift ;;
    esac
done

if [ -z "$VERSION" ]; then
    VERSION="$(sed -n 's/^project([^)]* VERSION \([0-9][0-9.]*\).*/\1/p' "$REPO_ROOT/CMakeLists.txt" | head -1)"
fi
VERSION="${VERSION:-0.20.0}"

if [ "$(uname -s)" != "Linux" ]; then
    echo "Error: scripts/release.sh currently packages Linux artifacts." >&2
    echo "Build Android with scripts/build-android.sh; Windows/macOS/iOS are planned." >&2
    exit 1
fi

mkdir -p "$DIST_DIR"

echo "==> Configuring cmake $VERSION in $BUILD_DIR"
CMAKE_ARGS=(-S "$REPO_ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DP2PP_SERVER=ON)
if [ "$SKIP_DESKTOP" -eq 1 ]; then
    CMAKE_ARGS+=(-DP2PP_NO_DESKTOP=ON -DP2PP_QML_UI=OFF)
fi
cmake "${CMAKE_ARGS[@]}"

echo "==> Building Peeria Node (p2ppd)"
cmake --build "$BUILD_DIR" --target p2ppd -j"$(nproc 2>/dev/null || echo 2)"
"$REPO_ROOT/scripts/package-peeria-node.sh" "$BUILD_DIR" "$DIST_DIR"

if [ "$SKIP_DESKTOP" -eq 0 ]; then
    if cmake --build "$BUILD_DIR" --target peeria_desktop -j"$(nproc 2>/dev/null || echo 2)"; then
        "$REPO_ROOT/scripts/package-peeria-desktop.sh" "$BUILD_DIR" "$DIST_DIR"
        if [ "$DO_APPIMAGE" -eq 1 ]; then
            "$REPO_ROOT/scripts/package-peeria-appimage.sh" "$BUILD_DIR" "$DIST_DIR"
        fi
        if [ "$DO_FLATPAK" -eq 1 ]; then
            "$REPO_ROOT/scripts/package-peeria-flatpak.sh" \
                --bundle "$DIST_DIR/org.peeria.Peeria.flatpak"
        fi
    else
        echo "Warning: peeria_desktop target was not built (Qt 6 Quick/QML toolchain may be missing); skipping desktop packages." >&2
    fi
fi

if [ "$DO_DOCKER" -eq 1 ]; then
    echo "==> Building and pushing Docker image antzi/peeria-node:$VERSION / :latest"
    docker build -t "antzi/peeria-node:$VERSION" -t "antzi/peeria-node:latest" "$REPO_ROOT"
    docker push "antzi/peeria-node:$VERSION"
    docker push "antzi/peeria-node:latest"
fi

if [ "$DO_UPLOAD" -eq 1 ]; then
    if ! command -v gh >/dev/null 2>&1; then
        echo "Error: gh CLI is required for --upload." >&2
        exit 1
    fi
    TAG="v$VERSION"
    if ! gh release view "$TAG" -R "$(git -C "$REPO_ROOT" remote get-url origin | sed -E 's#(git@github.com:|https://github.com/)##; s#\.git$##')" >/dev/null 2>&1; then
        gh release create "$TAG" --generate-notes --title "Peeria $VERSION" -R "$(git -C "$REPO_ROOT" remote get-url origin | sed -E 's#(git@github.com:|https://github.com/)##; s#\.git$##')"
    fi
    gh release upload "$TAG" "$DIST_DIR"/* -R "$(git -C "$REPO_ROOT" remote get-url origin | sed -E 's#(git@github.com:|https://github.com/)##; s#\.git$##')" --clobber
fi

echo "==> Release artifacts in $DIST_DIR:"
ls -lh "$DIST_DIR"
