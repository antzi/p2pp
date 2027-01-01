# Installing Peeria

Peeria (repository name `p2pp`) is an independent, censorship-free
peer-to-peer social, media-sharing and messaging app with a Qt 6 Quick/QML
desktop GUI and a C core. This guide covers prerequisites and installation on
Linux (Ubuntu/Debian).

---

## 1. Prerequisites (Linux packages)

### Ubuntu 24.04 / 26.04 (and Debian 12+)

```bash
sudo apt update
sudo apt install -y \
    build-essential \
    cmake \
    pkg-config \
    git \
    curl \
    libssl-dev \
    libcurl4-openssl-dev \
    qt6-base-dev \
    qt6-declarative-dev \
    qt6-multimedia-dev \
    qt6-qpa-plugins \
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
    libqt6svg6 \
    gstreamer1.0-plugins-base \
    gstreamer1.0-plugins-good \
    tor
```

| Package | Needed for |
|---------|-----------|
| `build-essential` | gcc, g++, make |
| `cmake` (>= 3.20) | build system |
| `pkg-config` | dependency detection |
| `libssl-dev` | SHA-1 (BitTorrent wire), big-number math for MSE/PE |
| `libsodium-dev` (optional) | Use `-DP2PP_USE_SYSTEM_SODIUM=ON`; otherwise the pinned sodium wrapper is fetched automatically |
| `libminiupnpc-dev` (optional) | Use `-DP2PP_USE_SYSTEM_MINIUPNPC=ON`; otherwise bundled miniupnpc 2.2.8 is statically linked (default, avoids distro SONAME differences) |
| `libcurl4-openssl-dev` | HTTPS through SOCKS5 (Tor bootstrap) and Peeria Node link-preview fetching |
| `qt6-base-dev` | Qt 6 base/Widgets modules used by the Quick/QML desktop build |
| `qt6-declarative-dev` + `qml6-module-qtquick-*` | Peeria Qt 6 Quick/QML desktop app (`peeria_desktop`) |
| `qt6-multimedia-dev` + `qml6-module-qtmultimedia` + `gstreamer1.0-plugins-base`/`-good` | inline video/audio playback and cached video poster thumbnails in the desktop feed and messages (Qt Multimedias GStreamer backend needs the runtime plugins) |
| `libqt6svg6` | SVG icon rendering for the QML UI (on releases that split the image plugin, also `qt6-svg-plugins`) |
| `yt-dlp` | optional; resolves video-platform links (YouTube, Vimeo, PeerTube, Rumble, BitChute, Dailymotion, etc.) for in-app playback on desktop and Node; otherwise links open in the system browser. Override the executable with `PEERIA_YTDLP_BIN`. |
| `tor` | optional; Tor-based bootstrap discovery fallback |
| `docker` | optional; container deployment and worker validation |

> **Note:** SQLite, libsodium and miniupnpc are bundled by default; only
> OpenSSL, libcurl (for Peeria Node) and the Qt 6/QML packages are required
> when building from source.

---

## 2. Build from source

```bash
# Clone
git clone git@github.com:antzi/p2pp.git
cd p2pp

# Configure (build directory: ./build)  <- must run BEFORE building
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release

# Build
cmake --build build -j$(nproc)
```

> **Important:** `cmake --build build` only works after `cmake -S . -B build`
> has generated the build files. Running the build directly on a fresh clone
> (or with a deleted `CMakeCache.txt`) fails with the (misleading) CMake error
> `Error: could not load cache`. Just re-run the configure command first.

### Common options

```bash
cmake -S . -B build \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF \           # skip unit tests
    -DP2PP_NO_DESKTOP=ON \          # build core+tests only, no Qt6 GUI
    -DCMAKE_INSTALL_PREFIX=/usr
```

> If the Peeria QML app is skipped with `Qt6 Quick/QuickControls2 not found`,
> install `qt6-base-dev`, `qt6-declarative-dev`, `qt6-multimedia-dev` and the
> `qml6-module-qtquick-*` packages above (or pass `-DP2PP_QML_UI=OFF`). Pass `-DP2PP_NO_DESKTOP=ON` to
> build the core and tests without any GUI.

| Binary | Purpose |
|--------|---------|
| `build/desktop-qml/peeria_desktop` | Peeria Qt 6 Quick/QML desktop app (daemon embedded) |
| `build/server/p2ppd` | Peeria Node headless server (no Qt required; JSON HTTP API + Web UI) |
| `build/tests/test_peeria_models` | QML bridge model unit tests |
| `build/tests/test_bencode` | unit tests |
| `build/tests/test_phase2` .. `test_phase4` | unit tests |
| `build/tests/test_bep46` | BEP-44/46 unit tests |
| `build/tests/test_bep44_codes` | BEP-44 CAS/error-code and BEP-43 tests |
| `build/tests/test_bep43` | BEP-43 read-only DHT routing tests |
| `build/tests/test_bep_ipv6` | BEP-32/45 IPv6 dual-stack DHT, values6, endpoint helpers, compact6 PEX tests |
| `python3 tests/test_bep_connectivity_api.py build/server/p2ppd` | Node IPv6 peer/catalog transport and BEP-46 multi-address integration test |
| `build/tests/test_sharing` | integration test harness |
| `build/tests/test_mse_initiator` | MSE/PE client simulator |

---

## 3. Run the tests (optional)

```bash
# Unit tests
ctest --test-dir build --output-on-failure

# Integration: full MSE/PE flow (metadata fetch + piece download)
tests/run_mse_test.sh

# Integration: share a file between two daemon instances
tests/run_sharing_test.sh
```

---

## 4. Install

### Option A: `cmake --install` (simple)

```bash
cmake --install build
```

Installs to the prefix configured at configure time (default `/usr/local`).
> Note: the core library + desktop binary are installed; the `.desktop` entry
> and icon are installed under `share/` so the app appears in your app menu.

### Option B: Build Linux packages (Ubuntu/Debian)

```bash
# desktop .deb + portable tarball
./scripts/package-peeria-desktop.sh build dist

# optional desktop formats (recipes)
./scripts/package-peeria-appimage.sh build dist   # needs linuxdeploy + Qt plugin or appimagetool
./scripts/package-peeria-flatpak.sh --bundle dist/org.peeria.Peeria.flatpak  # needs flatpak-builder + org.kde.Sdk//6.8
# server .deb + tarball
./scripts/package-peeria-node.sh build dist
```

Produces `dist/peeria_<version>_<arch>.deb` and `dist/peeria-node_<version>_<arch>.deb`.
Install with:

```bash
sudo apt install ./dist/peeria_0.1.0_amd64.deb
# Release .debs are built on Ubuntu 24.04 with compatibility alternatives for
# Ubuntu 26.04; use the AppImage or Flatpak bundle on other Linux distributions.
```

---

## 5. Run

```bash
# Peeria (Qt 6 Quick/QML desktop app)
./build/desktop-qml/peeria_desktop
```

On first run the daemon will:

1. Create a data directory (`~/.peeria/`, copying any existing `~/.p2pp/`
   data on first launch) with your identity key and SQLite store.
2. Discover the NAT gateway via UPnP and map the listen/DHT ports.
3. Bootstrap into the BitTorrent Mainline DHT (hardcoded nodes → cached nodes
   → Tor bootstrap as last resort).
4. Restore torrents you previously seeded/downloaded.

Data persists across restarts:
- identity: `~/.peeria/identity.seed`
- state: `~/.peeria/state.db`

### Peeria Node (headless server) and Docker

Build only the headless node (no Qt needed):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DP2PP_NO_DESKTOP=ON -DP2PP_QML_UI=OFF -DP2PP_SERVER=ON
cmake --build build --target p2ppd -j"$(nproc)"
./build/server/p2ppd --data-dir ~/.peeria --http-bind 127.0.0.1 --http-port 8787
```

### One-command VM/server install

On an Ubuntu/Debian VM, from a checkout of this repository run:

```bash
# New VM reached as root with a password: harden the VPS first.
# Run directly when logged in as root (no sudo):
./scripts/install-peeria-node.sh --harden-ssh \
  --deploy-user deploy --ssh-key-file /root/your_key.pub \
  --native-binary ./build/server/p2ppd
# From an existing non-root sudo user, prefix with sudo instead:
#   sudo ./scripts/install-peeria-node.sh --harden-ssh ...
# Existing server already using a sudo user/key: install/update directly:
./scripts/install-peeria-node.sh --preflight
./scripts/install-peeria-node.sh
```

`--harden-ssh` runs the preparatory user/SSH hardening helper
(`scripts/harden-peeria-vps.sh`) as the first installation step, before any
package or other install changes; verify key login as the new user in a second
terminal before closing the initial root session. See
[scripts/README.md](scripts/README.md#install-peeria-node-on-a-vmserver) for
details.

Deployment policy (`--mode auto`, default):

- **First primary on a host:** native OS/systemd service, no Docker required.
  Supply `p2ppd` via `--native-binary`, `--native-deb`, `--package-url`
  (`.deb`/`.tar.gz`), or auto-detected `build/server/p2ppd`/`/usr/bin/p2ppd`;
  or add `--mode container` to install Docker Compose instead.
- **Secondary primary on a host with an existing node:** container-first
  isolated Compose instance with unique container/volume names and
  auto-selected free HTTP/TCP/DHT ports; never touches the existing install.
- **Existing installation:** interactive prompt asks whether to update it;
  `--update` performs non-interactive in-place update; otherwise a new
  non-conflicting container instance is created. `--preflight`/`--dry-run`
  prints detected instances/resources and the plan without changes.
- **Companion SSH gateway** requires `--mode container`.
- Native config/data live under `/etc/<instance>/node.conf`,
  `/etc/<instance>/peeria-node.env` (mode 600) and `/var/lib/<instance>`;
  container installs use `/opt/<instance>` (default `/opt/peeria-node`) and
  named volume `<instance>-data`.
- Opens UFW/firewalld ports for the chosen HTTP TCP/peer TCP/DHT UDP ports when
  a local firewall is active, builds/pulls and starts the container or systemd
  service, waits for `/api/health`, and prints the Web UI URL/token/paths.
  Put files to seed in the shared folder. Full details:
  [scripts/README.md](scripts/README.md).

The published Docker Hub image is `antzi/peeria-node`:

```bash
docker pull antzi/peeria-node:latest
# or deploy the repo compose file directly:
docker compose up -d --build      # Web UI/API on port 8787, peer/DHT on 6881
```

See [server/README.md](server/README.md) for configuration options, the HTTP
API, volumes (`/data`, `/shared`) and how to test the node with the desktop app.

### Android (Phase 9)

A Qt 6 Quick Android target lives under `android/` and builds with
`scripts/build-android.sh`; `scripts/build-android-openssl.sh` builds the
bundled OpenSSL 3 TLS libraries for HTTPS. It embeds the core daemon, uses
app-private storage, shares the QML UI with compact bottom-tab navigation,
supports native in-app pairing to a dedicated Peeria Node without a Python
helper, and runs a foreground service/notification so the embedded core keeps
syncing in the background.
Prerequisites, release signing/AAB options and full notes/limitations are in
[android/README.md](android/README.md).
The app targets Android 16 (targetSdk 36) with Gradle 8.11.1/AGP 8.10.1 and
Qt 6.10.2/NDK 28.2, builds 16 KB page-size-compatible native/OpenSSL libraries
required by Google Play, and keeps minSdk 28 (Android 9+; Android 15/16/17
supported). It includes Keystore-wrapped seed storage, SAF document picking,
camera capture, share intents, contact QR display/contact-card sharing, in-app
contact and device-pairing QR scanning, Android 15 foreground-service timeout
handling, signed release APK/AAB builds and Play Store listing/privacy/Console
metadata under `android/play-store/`. Play Store graphics and physical-device
validation are the remaining release steps.

### Releasing binaries

`./scripts/release.sh [VERSION]` builds the current Linux distribution
artifacts (`peeria_<version>_<arch>.deb`, `peeria-node_<version>_<arch>.deb`,
`peeria-node_<version>_linux_<arch>.tar.gz`) into `dist/`. Pushing a tag
`vX.Y.Z` runs `.github/workflows/release.yml`, which builds the Linux packages,
pushes `antzi/peeria-node:<version>` and `:latest` to Docker Hub and creates a
GitHub Release with the binaries attached. Formats for Windows (`.msi`),
macOS (`.dmg`), Android (`.apk`/`.aab`) and iOS (`.ipa`) are planned for their
respective porting phases; see [scripts/README.md](scripts/README.md).

---

## 6. Troubleshooting

- **`cmake` not found or too old:** install `cmake` via apt, or download a
  newer static build from cmake.org; the project requires 3.20+.
- **Linux `.deb` compatibility (Debian 12/13, Ubuntu 24.04/26.04):** Peeria
  builds and statically links the bundled miniupnpc 2.2.8 sources by default,
  so `.deb`/`.tar.gz` builds do not depend on distro-specific
  `libminiupnpc.so.17`/`.so.21`. Release `.deb` packages are built on Debian 12
  (glibc 2.36/Qt 6.4) and use t64/non-t64 package alternatives so they also
  install and run on Debian 13 and Ubuntu 24.04/26.04. Set
  `-DP2PP_USE_SYSTEM_MINIUPNPC=ON` to link the system library instead (used by
  the Flatpak recipe).
- **GUI not showing:** ensure a display is available and Qt6 works
  (`export QT_QPA_PLATFORM=xcb` if on Wayland-only sessions).
- **Daemon cannot bootstrap (offline/censored):** try the Tor fallback by
  starting with Tor installed and configured (`tor` must be in PATH).
- **Firewall:** the daemon uses two random high ports (TCP + UDP, range
  10000–60000). Allow them outbound if a host firewall is enabled.