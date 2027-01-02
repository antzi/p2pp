# Peeria scripts and deployment helpers

This folder contains installation, deployment and release tooling for Peeria
(desktop app and headless **Peeria Node**).

```
scripts/
├── install-peeria-node.sh      One-command VM/server installer (native-first policy + conflict-safe secondary containers)
├── peeria-node-preflight.sh    Read-only host inventory (native/Docker installs, ports, names, processes)
├── package-peeria-desktop.sh   Build Linux .deb + portable .tar.gz for the Qt 6 Quick/QML desktop app
├── package-peeria-appimage.sh  Build a portable AppImage recipe/stage for the desktop app
├── package-peeria-flatpak.sh   Build a Flatpak bundle from packaging/flatpak/org.peeria.Peeria.yaml
├── package-peeria-node.sh      Build Linux .deb + .tar.gz for p2ppd
├── release.sh                  Local Linux release builder (+ optional Docker/gh upload)
├── peeria-release-torrents.py  Deterministic .torrent/magnet/WebSeed metadata for release artifacts
├── run-multi-peer-tests.sh     Run headless multi-peer scenarios against p2ppd
├── run-sanitizer-tests.sh      Build/run ASan+UBSan unit, parser and fuzz checks
├── build-android.sh            Build the Qt 6 Quick Android APK/AAB (debug, signed release or F-Droid variant)
├── build-android-openssl.sh    Build OpenSSL 3 libssl_3/libcrypto_3 for Android TLS
├── fdroid-build.sh             Build an unsigned arm64 F-Droid APK from Qt/OpenSSL source
├── test-android-emulator.sh    Smoke-test a debug APK on a connected Android emulator
├── peeria-companion.py         Pair, heartbeat, encrypted mailbox, devices/revoke, device-dir v2 control + SSH tunnel
├── peeria-device-pair.py       Link a new delegated device using a one-time pairing code
├── peeria-node.service         Standalone systemd unit template for p2ppd
└── README.md
```

The GitHub Actions workflow **`.github/workflows/release.yml`** automates tag
releases: it builds the Linux packages, pushes the Docker image to Docker Hub,
and attaches the artifacts to the GitHub Release. **`.github/workflows/ci.yml`**
runs the build and full test suite (including multi-peer tests), a
comma-decimal locale regression batch (`bg_BG.UTF-8`) and a separate ASan+UBSan
unit/fuzz job on pushes and pull requests. Locally:

```sh
./scripts/run-sanitizer-tests.sh
```

configures a Debug headless build with `-fsanitize=address,undefined`, runs the
unit/locale/sanitizer tests under leak detection and executes the deterministic
`test_catalog_fuzz` parser/activity/media fuzz harness.

## Live encryption benchmark

`scripts/benchmark-live-encryption.py --label "device" --iterations 400` measures XChaCha20-Poly1305 sealing/opening for 64 KiB live chunks via libsodium on desktop, Android/Termux and Peeria Node VPS. Record results in [../LIVE_ENCRYPTION_BENCHMARKS.md](../LIVE_ENCRYPTION_BENCHMARKS.md) before enabling encrypted live chunks.

## Android build

`scripts/build-android.sh` configures the Qt 6 Quick Android target (`peeria_android`)
against a Qt for Android kit and builds the APK/AAB with Gradle 8.11.1 and
Android Gradle Plugin 8.10.1 (targetSdk 36 / Android 16, minSdk 28 / Android 9+,
16 KB page-size-compatible native libraries for Google Play). It requires
Qt 6.10.2 for Android (`android_arm64_v8a`, or `android_x86_64` for the
emulator) plus matching host tools, Android SDK platform 36/build-tools 36.0.0,
NDK 28.2.13676358 and JDK 17+ (tested with 17). The first build needs network access to fetch the
Gradle wrapper/AGP; see [`android/README.md`](../android/README.md) for signing,
`PEERIA_ANDROID_VERSION_CODE` and Play Store metadata under `android/play-store/`.
The default versionCode comes from `android/version.properties` when
`PEERIA_ANDROID_VERSION_CODE` is not set.
Build the bundled OpenSSL 3 TLS libraries for each ABI, then the APK. Point
`PEERIA_QT_ANDROID`/`PEERIA_QT_HOST`/`PEERIA_JAVA_HOME` at local installs:

```sh
./scripts/build-android-openssl.sh --abi all
./scripts/build-android.sh --build-dir build-android
# F-Droid variant:
./scripts/build-android.sh --build-dir build-android-fdroid --release --fdroid
# emulator target:
PEERIA_QT_ANDROID="$HOME/.local/qt-android-610/6.10.2/android_x86_64" \
  ./scripts/build-android.sh --build-dir build-android-x86
# verify 16 KB page-size alignment of APK/AAB
./scripts/check-android-16k.sh dist/peeria-0.20.0-android-arm64.apk \
  dist/peeria-0.20.0-android-arm64.aab
```

See [`android/README.md`](../android/README.md) for current spike scope and
known limitations (background-service policy hardening and folder-tree
auto-share selection are still pending). Signed release APK/AAB builds use
`--release`/`--aab` with `PEERIA_ANDROID_KEYSTORE_*` variables.

F-Droid builds use the same application ID and versionCode with the
`PEERIA_FDROID=ON` variant (no automatic GitHub update check; live link
previews default off and remain opt-in):

```sh
./scripts/build-android.sh --build-dir build-android-fdroid --release --fdroid
# Full F-Droid recipe from source (Qt host+Android, OpenSSL 3, arm64 APK):
./scripts/fdroid-build.sh --qt-src /path/to/qt5-v6.10.2 --openssl-src /path/to/openssl-3.0.22
```

See [`fdroid/README.md`](../fdroid/README.md) for the fdroiddata metadata,
policy investigation, blockers and self-hosted repository notes.

Smoke-test a debug APK on a connected emulator (KVM-accelerated AVD):

```sh
./scripts/test-android-emulator.sh \
  --apk build-android/android/android-build/build/outputs/apk/debug/android-build-debug.apk
```

The same script runs in CI via `.github/workflows/android.yml` after building
the x86_64 debug APK with Qt for Android and the bundled OpenSSL libraries.

## Multi-peer test harness

Peeria Node can be run as several isolated headless peers on one machine to
test feed, messaging, contacts, re-shares and event propagation before trying
the desktop/QML UI. See [`tests/multi_peer/README.md`](../tests/multi_peer/README.md).

```sh
# Node 7.7 runtime helpers:
# --unix-socket /run/peeria-node/peeria.sock : local HTTP API socket
# --cache-quota-mb 4096                      : prune oldest unpinned cached media
# GET /api/events                            : SSE push stream (Web UI subscribes)
# POST /api/catalog/collections/<id>/pin    : keep/pin catalog collections

# Optional video-platform resolver for link cards (desktop + Node):
#   export PEERIA_YTDLP_BIN=/path/to/yt-dlp   (or install yt-dlp on PATH)
# Without it, video cards still show previews and open the link in the browser.
# Link previews can be disabled per node with --no-link-previews / PEERIA_LINK_PREVIEWS=0.
# after building build/server/p2ppd
./scripts/run-multi-peer-tests.sh                       # all scenarios
./scripts/run-multi-peer-tests.sh --scenario social --keep
./scripts/run-multi-peer-tests.sh --p2ppd /path/to/p2ppd --scenario smoke
```

Scenarios currently cover: `smoke` (two peers), `social` (five nodes with a
catalog post/collection media, reactions, repost, message media and observer
isolation), `offline` (queued message + catalog post delivery after reconnect
and restart persistence), `device` (delegated device under root identity,
signed catalog post/media/reaction, messages, tampered cert rejection and
OpenSSL catalog-entry cross-check; needs `openssl` + libsodium runtime via
ctypes but no `sshd`), `sync` (linked devices: encrypted own-device state sync,
catalog feed post/reaction sync, delegated signed profile updates, automatic
directory/witness exchange, fan-out/dedupe, multi-endpoint reconnect and fork
warnings), `endorse` (signed endorsements/withdrawals, claims, graph-relative
trusted-contact trust, untrusted/Sybil exclusion, rotation survival,
device-signed endorsement and Web UI surface), `companion` (managed OpenSSH
gateway, signed parent pairing, reverse tunnel, catalog post/collection/reaction
traffic through the tunnel, no-open-relay restrictions and unpair revocation),
`mirror` (parent-only catalog feed/collection mirroring, auto-pin/fetch,
quota, selective/all unpin, non-parent non-retention, directory/revocation/
rotation-witness updates), `mailbox` (SSH control channel, presence heartbeat,
encrypted offline mailbox with decrypt/ack, endorsement relay) and `hardening`
(multi-device parent keys, sshd session/idle limits, fingerprint/device
revocation, last-key rejection). `companion`, `mirror`,
`mailbox` and `hardening` require `openssh-server`/`sshd` + `ssh` client +
`openssl` (mailbox decrypt uses the libsodium runtime via ctypes).

## Companion SSH gateway helper

`scripts/peeria-companion.py` pairs a parent's Peeria identity/seed with a
Peeria Node running in `--companion` mode (default capabilities
`mailbox,mirror,tunnel`), saves `~/.peeria/companion.json` and opens the
parent reverse tunnel / SSH-forwarded control channel:

```sh
# On the parent machine (needs openssl, ssh-keygen, ssh, libsodium runtime)
scripts/peeria-companion.py pair \
  --node-url http://node.example.com:8787 --token "$TOKEN"

# After starting the parent Peeria app/node on local port 6881:
scripts/peeria-companion.py tunnel --local-port 6881 --control-port 18787

# Reuse the already-running tunnel helper (e.g. from another parent/mobile
# launcher) instead of opening a second SSH session:
scripts/peeria-companion.py tunnel --reuse --local-port 6881 --control-port 18787

# A delegated/mobile node reuses the parent's tunnel endpoint directly:
p2ppd --data-dir ~/.peeria-device --parent-tunnel node.example.com:16881

# Primary node can push its device directory to the paired companion
# automatically (and collect companion rotation witnesses):
#   p2ppd --companion-url http://node.example.com:8787 --companion-api-token "$TOKEN"

# Presence heartbeat and encrypted offline mailbox (through the SSH local forward)
scripts/peeria-companion.py heartbeat --node-url http://127.0.0.1:18787
scripts/peeria-companion.py mailbox --node-url http://127.0.0.1:18787 --ack

# Multi-device management for the same parent identity
scripts/peeria-companion.py devices --node-url http://127.0.0.1:18787
scripts/peeria-companion.py revoke-device --node-url http://127.0.0.1:18787 \
  --fingerprint <sha256-hex-from-devices>

# Delegated device identity (Phase 7.6 M2): sign control v2 and decrypt
# per-device sealed mailbox payloads without holding the root seed
scripts/peeria-companion.py heartbeat --node-url http://127.0.0.1:18787 \
  --device-dir ~/.peeria-device
scripts/peeria-companion.py mailbox --node-url http://127.0.0.1:18787 \
  --device-dir ~/.peeria-device --ack
```

## Device pairing helper

`scripts/peeria-device-pair.py` links a new device to a primary Peeria Node /
Web UI using a one-time pairing code:

```sh
# On the primary Web UI Settings → Devices & identity click "Create pairing code".
# The Web UI shows a short-lived pairing QR containing the pairing secret and
# server URL; scan it with the Peeria Android app (Onboarding → A dedicated
# server → Scan pairing QR), or paste the peeria-pair: link in the desktop
# onboarding form, then approve the pending request in the primary Web UI.
# The QR path does not require sharing the long-lived API token with the new
# device. The CLI helper remains available for scripted/token-authenticated
# pairing:

# On the new device (needs Python stdlib + libsodium runtime):
scripts/peeria-device-pair.py request \
  --node-url http://primary:8787 --code <CODE> \
  --data-dir ~/.peeria-device --name "Alice's phone" --kind mobile

# Approve in the primary Web UI (or pass --approve with --token on the request).
# The script writes device.seed, device_cert.json and root_chain.json; then:
p2ppd --data-dir ~/.peeria-device ...

# Inspect local device metadata
scripts/peeria-device-pair.py show --data-dir ~/.peeria-device
```

Primary device management is also available via the Web UI (Devices & identity
card: pairing code/approve/reject, renew/revoke, root-key rotation, recovery
backup export) and `/api/devices/*` + `/api/identity/*` APIs.

The node side requires OpenSSH server (`--companion`, `--ssh-bind 0.0.0.0`,
`--public-host node.example.com`, `--tunnel-port 16881`); see
[`server/README.md`](../server/README.md) for the full flow, API reference and
no-open-relay restrictions.

---

## Install Peeria Node on a VM/server

`scripts/install-peeria-node.sh` is intended to be run on a fresh Ubuntu/Debian
server. It uses `sudo` internally for privileged steps (or you can run it as
root), and is safe to re-run.

### Step 1 (required on a new VM/server): preparatory SSH/user hardening

If your fresh VPS is reached as **root with a password**, harden it **before**
running the Peeria Node installer. The installer includes that preparatory step
via `--harden-ssh`, so it runs first — before apt packages, Docker or the
container are touched:

```sh
# Upload your public key first (from your workstation):
#   scp ~/.ssh/peeria_vps.pub root@VPS_IP:/root/peeria_vps.pub

git clone https://github.com/antzi/p2pp.git   # or copy your checkout to the server
cd p2pp
chmod +x scripts/install-peeria-node.sh
# Already logged in as root (the usual fresh-VPS case): run WITHOUT sudo:
./scripts/install-peeria-node.sh --harden-ssh \
  --deploy-user deploy \
  --ssh-key-file /root/peeria_vps.pub
# If instead you are an existing sudo-capable user, prefix with sudo:
#   sudo ./scripts/install-peeria-node.sh --harden-ssh ...
```

Both scripts detect `id -u == 0` and run privileged operations directly when
started as root (they do not call `sudo`, so root works even on minimal images
without sudo installed); `sudo` is only used automatically when a non-root user
runs them. Do not write `sudo` in front when you are already root.

`--harden-ssh` invokes `scripts/harden-peeria-vps.sh` as the first installation
step. It creates the regular sudo user (`deploy` by default, with
`NOPASSWD:ALL` since login is key-only), installs the supplied public key(s),
writes `/etc/ssh/sshd_config.d/00-peeria-hardening.conf` (`PermitRootLogin no`,
`PasswordAuthentication no`, `KbdInteractiveAuthentication no`,
`PubkeyAuthentication yes`, `AllowUsers deploy` merged with any existing
`AllowUsers` entries), merges the supplied keys into existing
`authorized_keys`, backs up/validates the effective sshd configuration and
reloads SSH. Existing target-user keys are always preserved, including raw
options; when switching from root to a regular deploy user, existing
`/root/.ssh/authorized_keys` entries are inherited via
`--inherit-authorized-keys /root/.ssh/authorized_keys` so previous operator
access is not lost. If you omit `--ssh-key-file`, it uses
`/root/.ssh/authorized_keys` when present; pass `--ssh-key-file` multiple times
for several keys. `PEERIA_HARDEN_SSH=1`, `PEERIA_DEPLOY_USER` and
`PEERIA_SSH_KEY_FILE` are the environment equivalents. If root initially
connected only with a password and had no `authorized_keys` entries, there is
nothing to migrate: reconnect after hardening with the `deploy` username and
the newly authorized Peeria key (`~/.peeria/byo_vm_ed25519` on desktop, or the
app data directory's `byo_vm_ed25519` on Android).

**Keep the current root SSH session open** and verify in a second terminal
before closing it:

```sh
ssh -i ~/.ssh/peeria_vps deploy@VPS_IP
sudo whoami                     # root
ssh root@VPS_IP                 # should fail
ssh -o PubkeyAuthentication=no deploy@VPS_IP   # password auth should fail
```

You can also run the hardening helper standalone first, then continue as the new
user:

```sh
# As root (no sudo):
./scripts/harden-peeria-vps.sh --user deploy --ssh-key-file /root/peeria_vps.pub
# From an existing non-root sudo user instead:
#   sudo ./scripts/harden-peeria-vps.sh --user deploy --ssh-key-file /root/peeria_vps.pub
# verify key login in a second terminal, then:
ssh deploy@VPS_IP
./scripts/install-peeria-node.sh
```

Hardening is opt-in for the installer so re-runs on existing servers or servers
where you already use a different SSH user do not change SSH access
unexpectedly; for a brand-new root/password VM always pass `--harden-ssh` (or
run `harden-peeria-vps.sh` first).

### Deployment policy and conflict handling

`install-peeria-node.sh` implements the split server policy:

- **First primary on a target host:** native OS/systemd service (no Docker
  prerequisite). Uses `/etc/<instance>/node.conf`, `/var/lib/<instance>` and a
  hardened `peeria-node.service`/dynamic user.
- **Secondary primary on a host that already has a primary:** container-first
  Docker Compose instance with a unique instance/container/volume name
  (`peeria-node-2`, `peeria-node-2-data`), unique `/opt/peeria-node-2`
  directory and auto-selected free HTTP/TCP/UDP ports.
- **Existing installation detected:** in an interactive terminal the script
  asks whether to update the existing installation. Use `--update` for
  non-interactive in-place updates; otherwise (or if you decline) it installs a
  new non-conflicting secondary container. `--preflight`/`--dry-run` shows the
  detected resources and planned action without changing anything.
- **Companion SSH gateway:** requires container mode; auto mode chooses
  container placement for a new node when `--companion` is requested.
- **Coexistence:** the shared `scripts/peeria-node-preflight.sh` inventory
  detects native configs/units, container `.env` installs, Docker
  primary/worker containers and volumes, running `p2ppd` processes, and
  checks port/name conflicts. Existing installation files/containers/volumes
  are never modified unless updating that installation.

### What the installer does

1. Runs the read-only preflight inventory and applies the update/conflict
   policy above (auto-selecting free instance/container/volume/ports as needed).
2. When `--harden-ssh` is passed, runs the preparatory user/SSH hardening above
   before any install action.
3. **Native mode:** installs `p2ppd` from `--native-binary PATH`,
   `--native-deb PATH`, `--package-url URL` (`.deb`/`.tar.gz`), or auto-detected
   `build/server/p2ppd`/`/usr/bin/p2ppd`; writes config/env (mode 600)/unit,
   enables and starts systemd service, opens firewall ports and health-checks.
   Native package/binary is required because Docker is not installed in this
   mode; pass `--mode container` to use Compose instead.
4. **Container mode:** installs Docker Engine/Compose v2 if missing, writes
   parameterized Compose files (`.env` includes instance/container/volume names
   and labels), builds or pulls the image (`--pull`), starts the instance with
   `docker compose -p <instance>`, opens firewall ports and waits for health.
5. Opens the local firewall when `ufw` or `firewalld` is active for the selected
   HTTP TCP, peer TCP and DHT UDP ports (plus companion SSH/tunnel in container
   companion mode).
6. Prints the chosen instance/mode/ports, Web UI URL, token, config/data or
   compose paths and useful commands.

### Common options

```sh
./scripts/install-peeria-node.sh --help

# Inspect detected nodes and the planned choice without changing anything
./scripts/install-peeria-node.sh --preflight

# Fresh root/password VPS: harden first, then native first-primary install
./scripts/install-peeria-node.sh --harden-ssh \
  --deploy-user deploy --ssh-key-file /root/peeria_vps.pub \
  --package-url https://example.invalid/peeria-node_0.1.0_amd64.deb

# Native first primary from a local binary/package (no Docker installed)
./scripts/install-peeria-node.sh --mode native --native-binary ./build/server/p2ppd

# Secondary primary next to an existing node (auto container + free ports)
./scripts/install-peeria-node.sh --instance backup-primary

# Update the existing primary in place (non-interactive)
./scripts/install-peeria-node.sh --update

# Enable containerized companion SSH gateway on a new node
./scripts/install-peeria-node.sh --mode container --companion \
  --public-host node.example.com --ssh-port 2222 --tunnel-port 16881
```

The script also honours `PEERIA_INSTALL_DIR`, `PEERIA_IMAGE`, `PEERIA_NAME`,
`PEERIA_API_TOKEN`, `PEERIA_HTTP_PORT`, `PEERIA_HTTP_BIND`,
`PEERIA_LISTEN_PORT`, `PEERIA_DHT_PORT`, `PEERIA_BACKUP_ALL`,
`PEERIA_AUTO_SHARE_RECURSIVE`, `PEERIA_COMPANION`, `PEERIA_PUBLIC_HOST`,
`PEERIA_SSH_PORT`, `PEERIA_TUNNEL_PORT`, `PEERIA_DEPLOY_MODE`,
`PEERIA_INSTANCE`, `PEERIA_UPDATE`, `PEERIA_NATIVE_BINARY`,
`PEERIA_NATIVE_DEB`, `PEERIA_PACKAGE_URL`, `PEERIA_HARDEN_SSH`,
`PEERIA_DEPLOY_USER` and `PEERIA_SSH_KEY_FILE`. Companion mode uses the
generated `docker-compose.companion.yml` override (sets `PEERIA_COMPANION=1`,
disables auto-share/backup-all, publishes SSH/tunnel ports). Precedence: CLI
flags > environment > persisted `.env`/config > defaults.

### After installation

- Web UI: `http://<server-ip>:8787/` — enter the API token printed by the
  script (also stored in `/opt/peeria-node/.env`).
- Put files to share in `/opt/peeria-node/shared` (make them readable, e.g.
  `chmod -R a+rX /opt/peeria-node/shared`); they are auto-shared because
  `PEERIA_AUTO_SHARE=/shared` by default; full contact mirroring is opt-in
  (`PEERIA_BACKUP_ALL=1`) and automatic collection caching defaults to a
  1 GiB quota (`PEERIA_CACHE_QUOTA_MB=1024`).
- Logs: `sudo docker compose -f /opt/peeria-node/docker-compose.yml [ -f /opt/peeria-node/docker-compose.companion.yml ] --env-file /opt/peeria-node/.env logs -f`
- Update: re-run the installer (or `... pull && ... up -d`).
- Data is stored in the Docker volume `peeria-node-data` (`/data` in the
  container): identity, SQLite state, profile, posts, messages log.

### Docker Hub image

The image is published at **Docker Hub → `antzi/peeria-node`**:

```sh
docker pull antzi/peeria-node:latest
docker pull antzi/peeria-node:0.1.0
```

---

## Release binaries

Release artifacts are published to **GitHub Releases** for tags `vX.Y.Z`.
The release workflow builds all currently developed formats on Linux and
Android, generates `SHA256SUMS`, and uploads them to the GitHub Release.

| Target platform | Distribution format | Release asset / status |
|---|---|---|
| Linux desktop (Debian/Ubuntu) | `.deb`, portable `.tar.gz` | `peeria_<version>_amd64.deb`, `peeria_<version>_linux_x86_64.tar.gz` — built on Debian 12 (glibc 2.36/Qt 6.4 baseline) with bundled static miniupnpc and t64/non-t64 dependency alternatives so the `.deb` installs on Debian 12/13 and Ubuntu 24.04/26.04; portable tarball needs Qt 6/QML runtime packages |
| Linux desktop (portable) | AppImage | `peeria_<version>_x86_64.AppImage` — built by `scripts/package-peeria-appimage.sh` with `appimagetool` |
| Linux desktop (sandboxed) | Flatpak bundle | `peeria_<version>_x86_64.flatpak` — `packaging/flatpak/org.peeria.Peeria.yaml` + `scripts/package-peeria-flatpak.sh` (org.kde.Sdk//6.8) |
| Linux headless server (Peeria Node) | `.deb`, `.tar.gz`, Docker image | `peeria-node_<version>_amd64.deb` (Debian 12/13 and Ubuntu 24.04/26.04-compatible dependency alternatives, static miniupnpc), `peeria-node_<version>_linux_x86_64.tar.gz`, `antzi/peeria-node:<version>` / `:latest` |
| Android | signed `.apk` (sideload) and `.aab` (Play Store upload) | `peeria-<version>-android-arm64.apk`, `peeria-<version>-android-arm64.aab` — targetSdk 36, 16 KB page-size-compatible, built with Qt 6.10.2/NDK 28.2 by `scripts/build-android.sh --release --aab` with the stable release keystore secrets |
| Windows | `.msi` installer (and optional portable `.zip`) | Planned after Windows core port (Phase 8) |
| macOS | notarized `.dmg` | Planned after macOS core port (Phase 8) |
| iOS | `.ipa` via TestFlight / App Store | Planned (Phase 10) |

### Cut a release (automated)

1. Set the new version in `CMakeLists.txt` (`project(p2pp VERSION x.y.z ...)`)
   and update docs as needed.
2. Commit and tag:
   ```sh
   git tag -a v0.1.0 -m "Peeria 0.1.0"
   git push origin v0.1.0
   ```
3. The `Release` workflow runs:
   - builds `peeria_desktop` and `p2ppd`;
   - packages desktop/Node `.deb`/`.tar.gz` inside a Debian 12 container for Debian 12/13 + Ubuntu compatibility, plus AppImage and Flatpak bundle on Ubuntu 24.04;
   - builds the signed Android arm64 `.apk`/`.aab` (targetSdk 36, Qt 6.10.2, NDK 28.2, 16 KB verified) with `PEERIA_ANDROID_VERSION_CODE` derived from the project version;
   - generates `dist/SHA256SUMS`;
   - builds and pushes `antzi/peeria-node:<version>` and
     `antzi/peeria-node:latest` to Docker Hub;
   - generates deterministic trackerless `.torrent` files with BEP-19 WebSeed URLs plus
     `peeria-<version>-release-torrents.json` (infohashes, magnet links, WebSeed URLs) for
     every release artifact, includes them in `SHA256SUMS`, and creates the GitHub Release
     `v<version>` uploading all files.

GitHub repository secrets required for releases:
- Docker Hub: `DOCKERHUB_USERNAME` = `antzi`, `DOCKERHUB_TOKEN` = a Docker Hub access token with Read & Write permission.
- Android signing (stable keystore, kept outside the repository): `ANDROID_KEYSTORE_BASE64` (base64 of the PKCS12/JKS keystore), `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`, `ANDROID_KEY_PASSWORD`. The workflow decodes the keystore only for the Android release job and removes it afterward.

To create/back up a stable release keystore locally (do not commit it):

```sh
keytool -genkeypair -keystore ~/peeria-android-release.jks -storetype PKCS12 \
  -alias peeria-release -keyalg RSA -keysize 4096 -validity 10000 \
  -dname "CN=Peeria Release, OU=Peeria, O=Peeria, C=XX"
base64 -w0 ~/peeria-android-release.jks | gh secret set ANDROID_KEYSTORE_BASE64 -R antzi/p2pp
printf '%s' 'your-store-password' | gh secret set ANDROID_KEYSTORE_PASSWORD -R antzi/p2pp
printf '%s' 'peeria-release' | gh secret set ANDROID_KEY_ALIAS -R antzi/p2pp
printf '%s' 'your-key-password' | gh secret set ANDROID_KEY_PASSWORD -R antzi/p2pp
```

Keep a secure offline backup of the `.jks` and passwords; losing/changing the
keystore breaks Android app signing and in-place upgrades. The CI release job
also uploads workflow artifacts for non-tag `workflow_dispatch` runs but only
tagged `v*` runs publish the GitHub Release.

### Cut a release locally (Linux)

```sh
# builds p2ppd + desktop if the Qt 6 Quick/QML toolchain is installed,
# writes packages to ./dist
./scripts/release.sh 0.1.0

# also build and push Docker Hub image (docker login required)
./scripts/release.sh 0.1.0 --docker

# also create/update GitHub release and upload ./dist/* (gh auth required)
./scripts/release.sh 0.1.0 --upload

# also build optional AppImage / Flatpak desktop artifacts (tooling required)
./scripts/release.sh 0.1.0 --appimage --flatpak

# server-only artifacts (no Qt required)
./scripts/release.sh 0.1.0 --skip-desktop
```

### Installing the Linux packages

```sh
# Desktop app (Ubuntu/Debian with Qt 6 QML runtime packages from the .deb Depends)
sudo apt install ./dist/peeria_0.1.0_amd64.deb
# Or use the portable desktop tarball (peeria_0.1.0_linux_x86_64.tar.gz)

# AppImage / Flatpak recipes (optional tooling)
./scripts/package-peeria-appimage.sh build dist
./scripts/package-peeria-appimage.sh build dist --stage-only  # AppDir without tooling
./scripts/package-peeria-flatpak.sh --bundle dist/org.peeria.Peeria.flatpak

# Headless server as a systemd service
sudo apt install ./dist/peeria-node_0.1.0_amd64.deb
sudo systemctl enable --now peeria-node
sudo editor /etc/peeria-node/node.conf   # set api_token, auto_share, etc.
# Optional key-file at-rest encryption (seeds + sensitive Node operational files):
# keep a 32-byte key outside the data dir and pass it via PEERIA_SEED_KEY_FILE /
# seed_key_file (prefer systemd LoadCredential).
sudo systemctl restart peeria-node
```

Or extract the server tarball and run it directly:

```sh
tar -xzf peeria-node_0.1.0_linux_x86_64.tar.gz
cd peeria-node-0.1.0-linux-x86_64
./p2ppd --help
```


## BYO-VM application helper (Normal/Expert app flow)

`scripts/peeria-byo-vm.py` is the app-side SSH orchestrator used by the shared
QML `Servers` page (and future mobile builds). It reads one JSON request from
stdin and emits JSON-lines progress/result events on stdout:

```json
{"action":"deploy","host":"203.0.113.10","username":"root","auth":"password",
 "password":"one-time","role":"primary","package_path":"/path/peeria-node.deb"}
```

`action` may be `probe`, `plan` or `deploy`; `auth` is `key` (with `key_path`)
or one-time `password`; `role` is `primary` or `worker`. The helper validates
options, inspects OS/arch/sudo/existing Peeria instances/listening ports, and
for password access creates a dedicated app key (`~/.peeria/byo_vm_ed25519`),
uploads the hardening helper, runs `harden-peeria-vps.sh` **before**
installation, verifies key-only login, then uploads scripts and a local
`peeria-node*.deb` (or package URL) and installs via the regular installer or
the hardened per-worker systemd bootstrap. Passwords are passed to OpenSSH
through a transient `SSH_ASKPASS` helper (or `sudo -S` for non-root
bootstrap), never appeared in argv/files/output, and are redacted from all
diagnostics; returned API tokens are stripped by `ByoVmClient` before reaching
QML and forwarded only to the C++ controller/worker client. For workers, the
primary controller adopts the installed service via authenticated
`POST /api/workers/byo` (`worker_api_token` stored only in mode-0600 controller
state; `remove` detaches without deleting the user-owned VM). Expert mode
exposes mode/instance/ports/hardening/package overrides, while Normal mode asks
only for VM address, SSH username, access and role.
Identity anchoring is separate from server installation and controller tokens:
the planned first-run choice is **My devices — device-held identity** versus
**A dedicated server — server-held identity**, with the app joining the chosen
identity as a delegated device rather than silently creating another identity
("primary" names a node's functional role, not the anchor). See
[../IDENTITY.md](../IDENTITY.md) §8 for the loss/seizure recovery, immediate
emergency key rotation (anti store-and-decrypt), separate-threat-domain backup,
device-held fallback on server loss and self-managed server at-rest/E2E
encryption design direction.

## Identity recovery, backup sharing and emergency rotation helper

`scripts/peeria-recovery.py` implements the first recovery slice described in
`IDENTITY.md` §8. It reads API tokens from `PEERIA_API_TOKEN` and backup
passphrases from `PEERIA_BACKUP_PASSPHRASE` (or prompts interactively), never
placing secrets in argv or output:

```sh
# Full signed recovery bundle (identity+root seeds encrypted with Argon2id)
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py export-bundle \
  --node-url http://127.0.0.1:8787 --output backup.json
peeria-recovery.py verify-bundle --bundle backup.json

# Share ciphertext with a trusted contact; holder gets signed backup_share
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py share-backup \
  --node-url http://127.0.0.1:8787 --peer <trusted-contact-hex64>

# Retrieve the latest encrypted bundle ciphertext from a trusted holder
peeria-recovery.py fetch-shared --node-url http://backup-holder:8787 \
  --owner <owner-hex64> --output recovered-bundle.json

# Export a root-signed recovery share sealed to one linked own device
peeria-recovery.py export-device-share --node-url http://127.0.0.1:8787 \
  --device-pk <linked-device-pk-hex64> --output own-share.json

# Server-loss fallback: promote a delegated device using its stored share
# (defaults to <data-dir>/own_recovery_share.json) while the app/node is stopped
peeria-recovery.py promote-device --data-dir ~/.peeria

# Explicit identity migration (stop the app/node before offline conversion)
# Device-held -> server-held:
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py export-local-bundle \
  --data-dir ~/.peeria --output migration.json
# On the server host, with Peeria Node stopped (backs up old server identity):
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py restore-bundle \
  --bundle migration.json --data-dir /var/lib/peeria --force
# Start migrated server, then convert the original device to delegated:
PEERIA_API_TOKEN=... peeria-device-pair.py migrate-to-server \
  --node-url http://server:8787 --data-dir ~/.peeria --name "My laptop"
# Server-held -> device-held (backs up delegated credentials, anchor -> devices):
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py migrate-to-device \
  --bundle server-recovery.json --data-dir ~/.peeria

# Encrypted operational state snapshot (profile/contacts/messages/catalog/etc.)
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py export-state \
  --node-url http://127.0.0.1:8787 --output state-snapshot.json
peeria-recovery.py verify-state --node-url http://127.0.0.1:8787 \
  --snapshot state-snapshot.json
peeria-recovery.py fetch-vault-state --node-url http://vault-host:8787 \
  --owner <owner-hex64> --output fetched-state.json
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py import-state \
  --node-url http://replacement-primary:8787 --snapshot fetched-state.json

# Offsite backup vault replication (vault token via PEERIA_BACKUP_VAULT_TOKEN)
PEERIA_BACKUP_VAULT_TOKEN=... peeria-recovery.py add-replica \
  --node-url http://127.0.0.1:8787 --backup-url http://vault-host:8787 \
  --label "Offsite Vault"
peeria-recovery.py list-replicas --node-url http://127.0.0.1:8787
peeria-recovery.py push-replica --node-url http://127.0.0.1:8787
peeria-recovery.py fetch-vault --node-url http://vault-host:8787 \
  --owner <owner-hex64> --output recovered-from-vault.json

# Backup holder reports a lost/compromised holder device (signed alert to owner)
peeria-recovery.py notify-compromise --node-url http://127.0.0.1:8787 \
  --owner <owner-hex64> --bundle-id <id> --reason device-seized

# Owner immediately revokes a lost device and rotates the root generation
peeria-recovery.py emergency-rotate --node-url http://127.0.0.1:8787 \
  --serial <lost-device-serial> --reason device-lost
# Restored server / backup-compromise rotation has no lost delegated serial:
peeria-recovery.py emergency-rotate --node-url http://127.0.0.1:8787 \
  --reason server-lost-or-compromised

# Offline restore of a replacement primary data dir from a recovery bundle
PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py restore-bundle \
  --bundle backup.json --data-dir /srv/peeria-node
```

`peeria-device-pair.py pair --node-url URL --data-dir DIR --name NAME` is used
by the desktop first-run **A dedicated server — Server-held identity** option:
with `PEERIA_API_TOKEN` in the environment it starts a pairing code, submits
and approves its own delegated device request, and writes only
`device.seed`/`device_cert.json`/`root_chain.json` (no local root seed), so the
app shares the server's `identity_id`. The token is never printed or passed in
argv. The existing `request --code` flow remains available for approving from
the server Web UI. `restore-bundle` verifies the manifest signature and encrypted seeds, then
writes mode-0600 `identity.seed`, `root.seed`, `root_chain.json`, `devices.json`
and the primary `device_cert.json`; a replacement `p2ppd` started on that data
dir keeps the same `identity_id`/root key (including after rotation).
Trusted-peer sharing stores only ciphertext; if a holder's device is lost or
compromised the holder notifies the owner, who treats it like a lost own device
and runs the emergency revocation/rotation procedure immediately so the old
encrypted backup/root cannot be used against the rotated identity. The server
Web UI **Devices & identity** card exposes the same operations: signed recovery
bundle export/download, trusted-contact sharing picker, backup-holder alerts
with Acknowledge/Rotate now controls, and a per-device **Lost/seized** button
for immediate revocation + root rotation. `fetch-shared` lets the owner pull
stored ciphertext from a holder after losing the primary, then `restore-bundle`
into a replacement data directory.

Own-device recovery shares (`peeria-own-device-share-v1`) are created by the
primary for each active linked device, sealing the identity/root seeds to that
device certificate's X25519 key with a root-signed manifest over the root
chain, directory hash and ciphertext hash. They are sent automatically over
P2P as signed `own_share` envelopes when the device connects; the delegated
node stores ciphertext mode-0600 in `own_recovery_share.json`.
Explicit migration uses the same seed format without silently creating a new
identity: `export-local-bundle` builds and root-signs a `devices.json` directory
from local primary seed/certificate files when needed, `restore-bundle --force`
backs up existing primary/delegated identity files as `.pre-restore.bak`, and
`migrate-to-server` verifies the target server reports the same identity,
pairs a fresh device key, transfers the profile name via the server API, backs
up/removes local root seeds as `.pre-migration.bak`, writes delegated
credentials + controller config mode 0600 and switches anchor prefs to
`server`. `migrate-to-device` is the reverse (anchor prefs to `devices`); after
starting the promoted primary run serial-less `emergency-rotate` to retire the
old server root.

`promote-device` verifies the share and root-chain extension, decrypts it with
the local `device.seed`, backs up delegated credentials (`.pre-promote.bak`),
writes primary `identity.seed`/`root.seed`/`root_chain.json`/`devices.json`,
updates desktop anchor/onboarding metadata to `devices`, and lets the same
`identity_id` continue as a device-held primary after server loss; running
serial-less `emergency-rotate` on it immediately rotates the root.

`export-state` creates a root-signed `peeria-state-snapshot-v1` whose
Argon2id + XSalsa20-Poly1305 ciphertext encrypts profile/contacts/messages/
read state/endorsements, catalog segments/collections/pins/pending entries,
mailbox, worker/controller files and contact directories. Snapshots are cached
mode-0600 (`latest_state_snapshot.json`) and auto-replicated to the same
separate-threat-domain vault targets with retry; vaults validate the manifest/
directory/root chain and store ciphertext only. `fetch-vault-state` retrieves
the newest snapshot, and `import-state` restores it into a replacement primary
whose identity/root chain matches the snapshot (wrong passphrase rejected).

Offsite backup vaults are independent Peeria Nodes in another threat domain.
The primary caches the latest exported/shared recovery bundle ciphertext in
mode-0600 `latest_recovery_bundle.json` and pushes it to every configured
replica target (`backup_replica_targets.json`, mode 0600; vault tokens are
never returned by list APIs or logged) via `POST /api/backup/vault/store`.
Pushes retry automatically every few seconds while the vault is unreachable.
The vault validates the root-signed bundle manifest and stores ciphertext
only; `fetch-vault` returns the newest bundle by root sequence, which restores
offline with `restore-bundle` (including rotated root generations).

## Primary-node child-worker controller (parent-app API)

`p2ppd` now embeds a persistent child-node controller so desktop/mobile apps can
deploy and manage workers without running provider scripts or holding cloud
credentials in the UI. Configure providers with repeatable
`--worker-provider ID=COMMAND` (JSON stdin/stdout protocol, same as
`peeria-worker-pool.py`), keep secrets in
`--worker-provisioner-env-file PATH` (passed only in the provider command
environment, never argv/audit/API), optionally cap daily provisioning with
`--worker-daily-provision-limit N`, and set the address workers use to reach
the primary with `--worker-primary-host HOST`. The built-in `local` provider
spawns child `p2ppd` processes directly. Example:

```sh
p2ppd --worker-provider "hetzner=python3 scripts/provisioner-hetzner.py --server-type cx22 --image ubuntu-24.04 --ssh-keys 7 --node-deb-url https://example/peeria-node.deb" \
  --worker-provisioner-env-file ~/.peeria/provider.env \
  --worker-primary-host node.example.com
```

The controller persists desired state, instances, jobs, assignments and audit
under the primary data dir; app exit does not destroy child nodes. App-facing
endpoints: `GET /api/workers/providers`, `GET /api/workers/instances`,
`POST /api/workers/deploy` (`provider`, `count`, optional `dry_run`),
`GET /api/workers/jobs/<id>`, `POST /api/workers/scale` (`count` or
`auto_scale`/bounds/`collections_per_worker`), `POST
/api/workers/instances/<id>/drain`, `POST /api/workers/instances/<id>/remove`
and `GET /api/workers/audit`. The shared QML **Child nodes** page
(`qml/pages/NodesPage.qml` + `desktop-qml/src/worker_controller_client.cpp`)
uses this API from the desktop app (and future mobile builds); configure the
controller URL/token in the page or with `PEERIA_CONTROLLER_URL` /
`PEERIA_CONTROLLER_TOKEN`. New VPS workers still get the preparatory cloud-init
SSH/user hardening before enrollment, then install a persistent hardened
per-worker systemd unit (`/etc/systemd/system/peeria-worker-<safe-id>.service`)
with `DynamicUser=yes`, `StateDirectory=peeria-worker-<safe-id>`,
`NoNewPrivileges=true`, `ProtectSystem=strict`, `ProtectHome=true`,
`Restart=on-failure`, unique ports/data dir and a fail-fast port/data-dir/unit
preflight. The generated per-worker API token (`secrets.token_hex`) is written
only to a mode-0600 root-owned `EnvironmentFile`
(`/etc/peeria-worker-<safe-id>.env`, `PEERIA_API_TOKEN=...`) and returned to
the controller as `worker_api_token`; `ExecStart=/usr/bin/p2ppd` never gets
`--token` in argv. The controller stores tokens internally in mode-0600 state
(`worker_controller.json`), never exposes them through instances/jobs/providers/
audit APIs or logs, and sends `X-Peeria-Token` on worker API calls (`/api/health`
stays exempt). The built-in `local` provider also generates a per-worker token
and passes it through the child process environment only. After a primary
restart and periodically in the background, the controller probes managed
workers, marks dead ones `unreachable` (never auto-destroying them) and recovers
them to `ready` when healthy again, refreshing assignments on recovery. The
Docker provider passes its generated token with `docker run -e PEERIA_API_TOKEN`
(client environment, not argv) and redacts it from errors. For an existing VPS
run `scripts/harden-peeria-vps.sh` first as root/with sudo. Local provider
workers use per-worker data dirs and free ports that avoid the primary’s
configured ports; Docker worker provisioning preflights container names and
host ports against existing configs.

## Sanitizer, fuzz and locale checks

`scripts/run-sanitizer-tests.sh` builds the core/server unit and fuzz targets
(`test_catalog_fuzz`, `test_locale_json`, `test_seed_at_rest`,
`test_media_sanitize`, `test_comment_attachments`, `test_ai_assist`,
`test_catalog*`, retention/policy/moderation/link-preview targets) with
AddressSanitizer and UndefinedBehaviorSanitizer, then runs them with
`ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:strict_string_checks=1` and
`UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1` followed by the fuzz harness.
`test_locale_json` installs a comma-decimal C++ global locale and exercises a
comma-decimal `LC_NUMERIC` when available, guarding JSON number parse/serialize
and AI config/request JSON against locale-dependent output. CI runs the same
script in the `sanitize-linux` job, generates `de_DE.UTF-8`/`bg_BG.UTF-8` and
runs the locale-sensitive CTest batch with `PEERIA_REQUIRE_COMMA_LOCALE=1`.

## Redesign validation (run only during protocol/infrastructure redesign)

`scripts/validate-redesign.sh [build/server/p2ppd]` runs the redesign-only checks (intentionally not part of routine CI): catalog sync with offline/takedown/reshare/failover/cache scenarios, provider PEX/auto-connect, local worker auto-deploy (`scripts/peeria-worker-pool.py`), worker directory enrollment/placement, multi-worker join/failure failover/drain/leave, cache-quota pressure and authored-collection protection, a 150-post catalog burst with follower ingestion/pagination/persistence/zero-torrent checks, deterministic parser fuzzing (`tests/test_catalog_fuzz`), API traversal/range/input security validation, companion mirror quota and revoked-device catalog sync rejection (`PEERIA_SSHD_BIN` enables the sshd-backed companion check), auto-scaling and provider backends. The fuzz target is built with the test targets (`cmake --build build`).

## Local worker-pool auto-deployer

`scripts/peeria-worker-pool.py --primary-url http://127.0.0.1:8787 --p2ppd build/server/p2ppd --count N --workers-dir DIR` spawns independent `p2ppd` workers, enrolls their identities in the primary worker directory, syncs catalog metadata, fetches placement-assigned collections, and keeps them running as independent content providers until SIGTERM. Provider-agnostic provisioning is available via `--provisioner command --provisioner-command "CMD"`: the command receives JSON on stdin (`{"action":"provision","spec":{...}}` / `{"action":"destroy","instance":{...}}`) and returns JSON with `http_url`, `endpoint`/`listen_port`, and opaque `instance` metadata; see `tests/multi_peer/mock_local_provisioner.py` for a reference implementation. A concrete Docker/Podman-compatible provider is included as `scripts/provisioner-docker.py` (build/use a worker image, e.g. `docker build -t peeria-worker:validation .`; runs one detached container per worker with mounted data dir, unique ports, labels, a generated per-worker `PEERIA_API_TOKEN` passed via container env (`-e PEERIA_API_TOKEN`, never argv) and cleanup; defaults to host networking for straightforward P2P/control connectivity, with `--network bridge` and publish/advertise host options for isolated setups; validate with `tests/multi_peer/validation_provider_docker.py`). A Nomad HTTP API provider is included as `scripts/provisioner-nomad.py` (one Docker service job per worker, host networking + `/data` bind mount, a generated per-worker `PEERIA_API_TOKEN` in the task environment, Meta labels/resources/datacenter/node-class options, `NOMAD_TOKEN` from env only or `--allow-anonymous` for ACL-disabled dev clusters, waits for a running allocation, discovers the node address, purges the job on destroy; validate against an authenticated mock API with `validation_provider_nomad.py`). Provider results may include an optional `worker_api_token`; the supervisor stores it only in memory, sends it as `X-Peeria-Token` on worker API calls and never logs/summarizes it (providers without tokens remain supported). A DigitalOcean VPS provider is included as `scripts/provisioner-digitalocean.py` (token from `DIGITALOCEAN_TOKEN` env; creates a tagged droplet with cloud-init installing `--node-deb-url` and a persistent hardened per-worker systemd unit with env-file API token, or custom `--user-data-file` where `__WORKER_API_TOKEN__` is substituted; polls until active IPv4; deletes on destroy; validate with `tests/multi_peer/validation_provider_digitalocean.py`). A Hetzner Cloud VPS provider is included as `scripts/provisioner-hetzner.py` (token from `HCLOUD_TOKEN` env; creates a labeled server with the same persistent hardened per-worker unit/env-file token cloud-init or custom `--user-data-file`; validated against a mock API with `validation_provider_hetzner.py`). Hetzner and DigitalOcean generated cloud-init also performs preparatory VPS hardening by default: it creates a regular locked-password sudo user (`--deploy-user`, default `deploy`, with `NOPASSWD:ALL` since login is key-only), resolves `--ssh-keys` provider ids/fingerprints/names to public keys and/or reads repeatable `--deploy-public-key-file` files to populate that user's `~/.ssh/authorized_keys`, writes `/etc/ssh/sshd_config.d/00-peeria-hardening.conf` (`PermitRootLogin no`, `PasswordAuthentication no`, `KbdInteractiveAuthentication no`, `AllowUsers deploy`), and runs `sshd -t` plus reload before installing/starting the worker. Pass `--no-hardening` to skip; custom `--user-data-file` is passed through verbatim, so include hardening yourself (render the fragment with `python3 scripts/peeria_vps_hardening.py --user deploy --ssh-key-file ~/.ssh/peeria_vps.pub`). For an existing VPS, run the one-time helper as root from your current session: `sudo scripts/harden-peeria-vps.sh --user deploy --ssh-key-file /root/.ssh/authorized_keys` (or a local public key file); it writes the same `00-peeria-hardening.conf`, sudoers drop-in and authorized_keys and reminds you to verify key login in a second terminal before closing the current session. A Kubernetes Pod-per-worker provider is included as `scripts/provisioner-k8s.py` (hostNetwork + hostPath data dir, generated per-worker `PEERIA_API_TOKEN` in the container environment; configurable image/namespace/node/limits; validate against the `kubectl` JSON protocol with `tests/multi_peer/mock_kubectl.py` and `validation_provider_k8s.py`). Pass `--provisioner-command` multiple times to round-robin new workers across providers (destroy is routed back to the originating provider command; validated with `validation_provider_multiprovider.py`). Provider commands may return optional `placement` metadata (`host`, `provider`, `asn`, `region`) which the supervisor enrolls in the signed worker directory so failure-domain-aware placement reflects the actual backend (Docker host, Kubernetes cluster/node, Nomad node, Hetzner server, DigitalOcean droplet). Add `--auto-scale --collections-per-worker N --min-workers 1 --max-workers M` to keep `ceil(collections/N)` workers within bounds; the supervisor periodically re-evaluates catalog collections (and consults the primary `GET /api/workers/autoscale-plan`), scales workers up/down and redistributes placement assignments. Provider credentials can be injected with `--provisioner-env-file` (KEY=VALUE lines passed only in the provider command environment, never argv/logs; re-read on every provider call so atomic file replacement rotates credentials without restarting the supervisor, with changed key names audited as `credentials_reloaded`), lifecycle events recorded with `--audit-log` (JSONL), and new provisions hard-capped per UTC day with `--daily-provision-limit N` (state persisted in `--budget-file`, default `<workers-dir>/provision-budget.json`, resets on a new UTC day). External provider research is in [../AUTOSCALING.md](../AUTOSCALING.md).


## System identity release announcements

`scripts/peeria-announce-release.py` polls the latest published GitHub Release
(`https://api.github.com/repos/antzi/p2pp/releases/latest`) and, when a new
release tag with downloadable assets appears, publishes a signed discoverable
catalog post from the Peeria Node's system identity via its local API. It skips
draft/prerelease/assetless releases and records announced tags in
`/var/lib/peeria-release-announcer/state.json` to avoid duplicates.

Install/update the systemd timer on the system-node VPS:

```sh
scripts/install-release-announcer.sh --run-now
```

The timer checks every 15 minutes (`peeria-release-announcer.timer`) and uses
the node's own `/etc/peeria-node/peeria-node.env` API token; no GitHub Actions
secret or public Node API access is required.
