# Installing p2pp

p2pp is a peer-to-peer media sharing daemon with a Qt6 desktop GUI. This guide
covers prerequisites and installation on Linux (Ubuntu/Debian).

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
    libsodium-dev \
    libssl-dev \
    libminiupnpc-dev \
    libcurl4-openssl-dev \
    qt6-base-dev \
    tor
```

| Package | Needed for |
|---------|-----------|
| `build-essential` | gcc, g++, make |
| `cmake` (>= 3.20) | build system |
| `pkg-config` | dependency detection |
| `libsodium-dev` | Ed25519, SHA-256, key derivation, secretbox |
| `libssl-dev` | SHA-1 (BitTorrent wire), big-number math for MSE/PE |
| `libminiupnpc-dev` | UPnP/NAT port mapping |
| `libcurl4-openssl-dev` | HTTPS through SOCKS5 (Tor bootstrap) |
| `qt6-base-dev` | Qt6 Widgets GUI (desktop app) |
| `tor` | optional; Tor-based bootstrap discovery fallback |
| `docker` | optional; only needed to build `.deb` packages |

> **Note:** libsodium and SQLite can also be fetched/bundled automatically.
> Only the system packages above are strictly required.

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

> If the desktop build fails with `Qt6 Widgets not found`, install
> `qt6-base-dev` (see prerequisites) or pass `-DP2PP_NO_DESKTOP=ON` to build
> the core daemon and tests without the GUI.

| Binary | Purpose |
|--------|---------|
| `build/desktop/p2pp_desktop` | Qt6 desktop GUI (daemon embedded) |
| `build/tests/test_bencode` | unit tests |
| `build/tests/test_phase2` .. `test_phase4` | unit tests |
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

### Option B: Build a `.deb` package (Ubuntu)

Using Docker (builds for Ubuntu 24.04):

```bash
./build_deb.sh
```

Produces `dist/p2pp_0.1.0_amd64.deb`. Then install with:

```bash
sudo apt install ./dist/p2pp_0.1.0_amd64.deb
```

---

## 5. Run

```bash
# Desktop GUI
./build/desktop/p2pp_desktop
```

On first run the daemon will:

1. Create a data directory (`~/.p2pp/`) with your identity key and SQLite store.
2. Discover the NAT gateway via UPnP and map the listen/DHT ports.
3. Bootstrap into the BitTorrent Mainline DHT (hardcoded nodes → cached nodes
   → Tor bootstrap as last resort).
4. Restore torrents you previously seeded/downloaded.

Data persists across restarts:
- identity: `~/.p2pp/identity.seed`
- state: `~/.p2pp/state.db`

---

## 6. Troubleshooting

- **`cmake` not found or too old:** install `cmake` via apt, or download a
  newer static build from cmake.org; the project requires 3.20+.
- **`miniupnpc` API mismatch (`MINIUPNPC_API_VERSION`):** Ubuntu 24.04 ships
  miniupnpc 2.3 (v17 API); 26.04 ships a newer one. The code detects the
  version at compile time, so just ensure `libminiupnpc-dev` is installed.
- **GUI not showing:** ensure a display is available and Qt6 works
  (`export QT_QPA_PLATFORM=xcb` if on Wayland-only sessions).
- **Daemon cannot bootstrap (offline/censored):** try the Tor fallback by
  starting with Tor installed and configured (`tor` must be in PATH).
- **Firewall:** the daemon uses two random high ports (TCP + UDP, range
  10000–60000). Allow them outbound if a host firewall is enabled.