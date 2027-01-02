#!/usr/bin/env python3
"""Tests for the app-side BYO-VM SSH helper and Normal/Expert mode wiring."""

from __future__ import annotations

import importlib.util
import json
import os
import re
import stat
import subprocess
import sys
import tempfile
import textwrap
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HELPER = ROOT / "scripts" / "peeria-byo-vm.py"


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


FAKE_SSH = r'''#!/usr/bin/env python3
import hashlib, io, json, os, sys, tarfile

argv = sys.argv[1:]
state_path = os.environ["FAKE_SSH_STATE"]
stdin_bytes = b""
try:
    if not sys.stdin.isatty():
        stdin_bytes = sys.stdin.buffer.read()
except Exception:
    stdin_bytes = b""

record = {
    "argv": argv,
    "stdin_len": len(stdin_bytes),
    "stdin_sha256": hashlib.sha256(stdin_bytes).hexdigest(),
    "askpass_env": bool(os.environ.get("SSH_ASKPASS")),
    "target": argv[-2] if len(argv) >= 2 else "",
    "command": argv[-1] if argv else "",
}
# Inspect uploaded tar contents without retaining package bytes.
if "tar -xzf -" in record["command"] and stdin_bytes:
    try:
        with tarfile.open(fileobj=io.BytesIO(stdin_bytes), mode="r:gz") as tar:
            record["tar_files"] = sorted(tar.getnames())
    except Exception as exc:
        record["tar_error"] = str(exc)
with open(state_path, "a", encoding="utf-8") as fh:
    fh.write(json.dumps(record, sort_keys=True) + "\n")

if os.environ.get("FAKE_SSH_FAIL"):
    pw = os.environ.get("PEERIA_BYO_SSH_PASSWORD", "")
    sys.stderr.write("ssh: authentication failed for password " + pw + "\n")
    sys.exit(255)

cmd = record["command"]
if cmd == "sh -s":
    uid = os.environ.get("FAKE_SSH_UID", "0")
    user = os.environ.get("FAKE_SSH_USER", "root")
    lines = [
        "OS_ID\tdebian",
        "OS_NAME\tDebian GNU/Linux 13 (trixie)",
        "OS_VERSION\t13",
        "ARCH\tx86_64",
        "KERNEL\t6.1.0-test",
        "UID\t" + uid,
        "USER\t" + user,
        "SYSTEMD\t1",
        "DOCKER\t0",
        "SUDO_NOPASSWD\t1",
    ]
    if os.environ.get("FAKE_SSH_HAS_PRIMARY") == "1":
        lines.append("INSTANCE\tpeeria-node\tnative\t8787\t6881\t6881")
        lines.append("LISTEN_TCP\t0.0.0.0:8787")
        lines.append("LISTEN_TCP\t0.0.0.0:6881")
        lines.append("LISTEN_UDP\t0.0.0.0:6881")
    print("\n".join(lines))
    sys.exit(0)

if "harden-peeria-vps.sh" in cmd:
    # Optionally simulate a failed hardening check.
    if os.environ.get("FAKE_SSH_HARDEN_FAIL"):
        sys.stderr.write("sshd test failed\n")
        sys.exit(1)
    print("Hardened SSH for user 'deploy'.")
    sys.exit(0)

if cmd in {"true", "sudo -n true"}:
    sys.exit(0)

if "api/health" in cmd:
    print('{"ok":true,"status":"ok"}')
    sys.exit(0)

if "install-peeria-node.sh" in cmd:
    if os.environ.get("FAKE_SSH_INSTALL_FAIL"):
        print("  API token   : should-not-leak")
        print("Error: simulated installer failure on host", file=sys.stderr)
        sys.exit(1)
    mode = "container" if " --mode container" in (" " + cmd) else "native"
    if "--mode container" in cmd:
        mode = "container"
    print("""
Peeria Node installation complete
  deployment  : {dep}
  instance    : peeria-node
  service     : peeria-node.service
  Web UI      : http://10.0.0.5:8787/
  API token   : {token}
  peer port   : 6881/tcp
  DHT port    : 6881/udp

Health check: OK
""".format(dep="container (Compose)" if mode == "container" else "native systemd",
           token=os.environ.get("FAKE_PRIMARY_TOKEN", "a" * 48)))
    sys.exit(0)

if cmd in {"bash -s", "sudo -n bash -s"}:
    # Worker bootstrap script was delivered over stdin (never argv).
    if b"PEERIA_WORKER_ENV_EOF" not in stdin_bytes:
        sys.stderr.write("worker bootstrap missing env template\n")
        sys.exit(1)
    sys.exit(0)

if "tar -xzf -" in cmd:
    if record.get("tar_error"):
        sys.stderr.write(record["tar_error"] + "\n")
        sys.exit(1)
    sys.exit(0)

if cmd.startswith("rm -rf -- /tmp/peeria-byo-") or \
   cmd.startswith("sudo -n rm -rf -- /tmp/peeria-byo-"):
    sys.exit(0)

if cmd.startswith("sudo -S -p '' bash -c "):
    sys.exit(0)

if cmd.startswith("umask 077; mkdir -p"):
    sys.exit(0)

sys.stderr.write("fake ssh: unhandled command: " + cmd[:200] + "\n")
sys.exit(90)
'''


def load_helper_module():
    spec = importlib.util.spec_from_file_location("peeria_byo_vm", HELPER)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def run_helper(request: dict, env_extra: dict[str, str],
               fake_ssh: Path, state: Path) -> tuple[int, list[dict], str, str]:
    env = os.environ.copy()
    env.update({
        "PEERIA_BYO_SSH_BIN": str(fake_ssh),
        "PEERIA_BYO_KNOWN_HOSTS": str(state.parent / "known_hosts"),
        "FAKE_SSH_STATE": str(state),
    })
    env.update(env_extra)
    proc = subprocess.run(
        [sys.executable, str(HELPER)],
        input=json.dumps(request), text=True, capture_output=True,
        env=env, timeout=90)
    events = []
    for line in proc.stdout.splitlines():
        line = line.strip()
        if not line:
            continue
        events.append(json.loads(line))
    records = []
    if state.exists():
        for line in state.read_text(encoding="utf-8").splitlines():
            if line.strip():
                records.append(json.loads(line))
    return proc.returncode, events, proc.stdout, proc.stderr


def main() -> int:
    helper = load_helper_module()

    check(helper.validate_host("203.0.113.10") == "203.0.113.10" and
          helper.validate_host("vm.example.com") == "vm.example.com",
          "helper accepts IPv4 and DNS VM addresses")
    for bad in ["", "-oProxyCommand=evil", "host name", "host;rm -rf /"]:
        try:
            helper.validate_host(bad)
            raise SystemExit(f"FAIL: bad host accepted: {bad!r}")
        except helper.HelperError:
            pass
    check(True, "helper rejects malformed/option-injected VM addresses")

    root_harden = helper.build_harden_command(
        "/tmp/harden-peeria-vps.sh", "deploy", "/tmp/app_key.pub", "root")
    same_user_harden = helper.build_harden_command(
        "/tmp/harden-peeria-vps.sh", "ubuntu", "/tmp/app_key.pub", "ubuntu")
    check("--inherit-authorized-keys /root/.ssh/authorized_keys" in root_harden and
          "--inherit-authorized-keys" not in same_user_harden,
          "root-to-deploy hardening inherits existing root authorized keys")

    parsed = helper.parse_probe_output(
        "OS_ID\tdebian\nOS_NAME\tDebian 13\nOS_VERSION\t13\nARCH\tx86_64\n"
        "UID\t0\nUSER\troot\nSYSTEMD\t1\nDOCKER\t1\nSUDO_NOPASSWD\t1\n"
        "INSTANCE\tpeeria-node\tnative\t8787\t6881\t6881\n"
        "LISTEN_TCP\t0.0.0.0:8787\nLISTEN_UDP\t0.0.0.0:6881\n")
    check(parsed["os_id"] == "debian" and parsed["arch"] == "x86_64" and
          parsed["has_primary"] is True and
          parsed["instances"][0]["instance"] == "peeria-node" and
          parsed["listening_tcp"] == [8787],
          "helper parses OS/arch/sudo/existing instances and listening ports")

    # Worker bootstrap local-deb mode (no curl/download) and token env-file only.
    sys.path.insert(0, str(ROOT / "scripts"))
    import peeria_vps_hardening as hv  # noqa: E402
    token = "b" * 64
    script = hv.render_worker_bootstrap_script(
        "byo-test", node_deb_path="/tmp/peeria-byo-x/peeria-node.deb",
        http_port=18080, listen_port=16881, dht_port=16882,
        name="BYO Worker", worker_api_token=token)
    check("curl -fsSL" not in script and
          "apt-get install -y \"$deb_path\"" in script and
          f"PEERIA_API_TOKEN={token}" in script and
          "--token" not in script and
          "DynamicUser=yes" in script,
          "worker bootstrap supports uploaded local .deb with env-file token")

    # Static UI/client checks for BYO flow and Normal/Expert modes.
    main_qml = read("qml/Main.qml")
    deploy_qml = read("qml/pages/DeployPage.qml")
    settings_qml = read("qml/pages/SettingsPage.qml")
    app_h = read("desktop-qml/src/app_controller.h")
    app_cpp = read("desktop-qml/src/app_controller.cpp")
    byo_h = read("desktop-qml/src/byo_vm_client.h")
    byo_cpp = read("desktop-qml/src/byo_vm_client.cpp")
    controller_cpp = read("desktop-qml/src/worker_controller_client.cpp")
    server_api = read("server/src/api.cpp")
    server_controller = read("server/src/worker_controller.cpp")
    server_web = read("server/web/index.html")
    recovery_script = read("scripts/peeria-recovery.py")
    onboarding_qml = read("qml/pages/OnboardingPage.qml")
    pair_script = read("scripts/peeria-device-pair.py")
    cmake = read("desktop-qml/CMakeLists.txt")
    check("expertMode" in app_h and "setExpertMode" in app_cpp and
          "app_preferences.json" in app_cpp and "onExpertModeChanged" in main_qml and
          "identityAnchor" in app_h and "setIdentityAnchor" in app_cpp and
          "identity_anchor" in app_cpp and "identityAnchorChanged" in app_h,
          "Normal/Expert and identity-anchor preferences are persisted separately")
    check("visibleNavModel" in main_qml and
          "item.advanced || app.expertMode" in main_qml and
          "if (index === 8 && !app.expertMode)" in main_qml and
          "app.expertMode" in main_qml and
          "DeployPage" in main_qml and "id: deployPage" in main_qml,
          "Main.qml shows Servers in both modes and gates Child nodes to Expert mode")
    check("Interface mode" in settings_qml and "Use Normal mode" in settings_qml and
          "Use Expert mode" in settings_qml and
          "Advanced diagnostics (Expert)" in settings_qml and
          "visible: app.expertMode" in settings_qml and
          "Load recent log" in settings_qml and "storageStats" in app_cpp and
          "logTail" in app_cpp and "Identity anchor" in settings_qml and
          "Device-held identity" in settings_qml and "Server-held identity" in settings_qml and
          "Dedicated-server onboarding" in settings_qml and
          "primaryLinkStatus" in settings_qml and "primaryLinkConnected" in settings_qml,
          "Settings reports identity anchor and server sync status, exposes mode switch and hides diagnostics/log/storage in Normal mode")
    check("VM address" in deploy_qml and "SSH username" in deploy_qml and
          "Access" in deploy_qml and "One-time SSH password" in deploy_qml and
          "SSH key" in deploy_qml and "Server node" in deploy_qml and
          "Child worker" in deploy_qml and "Accessible." in deploy_qml and
          "does not replace your identity" in deploy_qml and
          "explicit migration (planned)" in deploy_qml,
          "BYO deploy wizard provisions a separate server node and clarifies identity on this device is unchanged")
    check("byoVm.probe" in deploy_qml and "byoVm.deploy" in deploy_qml and
          "workerController.configured" in deploy_qml and
          "Deployment overrides (Expert)" in deploy_qml and
          "ssh_key_path" in deploy_qml and
          "To connect manually later" in deploy_qml,
          "Deploy page uses BYO helper and hides overrides/controller details in Normal mode")
    check("registerByoWorker" in controller_cpp and
          "registerByoWorker" in read("desktop-qml/src/worker_controller_client.h") and
          "/api/workers/byo" in controller_cpp,
          "controller client registers BYO workers through /api/workers/byo")
    check("api_token" in byo_cpp and 'm_lastResult.remove(QStringLiteral("api_token"))' in byo_cpp and
          'm_lastResult.remove(QStringLiteral("worker_api_token"))' in byo_cpp and
          "byo_vm_client.cpp" in cmake and "byoVm" in read("desktop-qml/src/main.cpp"),
          "BYO backend strips tokens from QML-visible results and is wired into the app")
    check("/api/workers/byo" in server_api and "registerByo" in server_controller and
          "processByoJob" in server_controller and "byo-vm" in server_controller and
          "byo_vm_detached" in server_controller,
          "server controller exposes BYO-VM adoption and detach-only removal")
    check("identity/recovery/export" in server_api and
          "identity/recovery/verify" in server_api and
          "devices/emergency-rotate" in server_api and
          "identity/backup/share" in server_api and
          "identity/backup/notify-compromise" in server_api and
          "fetch-shared" in recovery_script and "restore-bundle" in recovery_script and
          "device-emergency-rotate" in server_web and
          "backup-alert-rotate" in server_web and
          "Export signed recovery bundle" in server_web and
          "Backup compromise alerts" in server_web,
          "recovery/rotation APIs, helper commands and Web UI controls are wired")
    check("onboardingRequired" in app_h and
          "startCoreAfterOnboarding" in app_cpp and
          "completeDeviceHeldOnboarding" in app_cpp and
          "completeServerHeldOnboarding" in app_cpp and
          "onboarding.json" in app_cpp and
          "PEERIA_API_TOKEN" in app_cpp and
          "OnboardingPage" in main_qml and "onboardingPage" in main_qml and
          "What should your identity be linked to?" in onboarding_qml and
          "My devices" in onboarding_qml and "Device-held identity" in onboarding_qml and
          "A dedicated server" in onboarding_qml and "Server-held identity" in onboarding_qml and
          "Link this device to server" in onboarding_qml and "Accessible." in onboarding_qml and
          "Provision server & link this device" in onboarding_qml and
          "startServerPairing" in app_cpp and "byoVm.deploy(req)" in onboarding_qml and
          "def cmd_pair" in pair_script and
          "peeria-device-pair.py" in read("scripts/package-peeria-desktop.sh"),
          "first-run identity-anchor onboarding, VM provisioning and delegated pairing are wired")
    android_cmake = read("android/CMakeLists.txt")
    android_manifest = read("android/package/AndroidManifest.xml")
    android_main = read("android/src/main.cpp")
    android_readme = read("android/README.md")
    android_script = read("scripts/build-android.sh")
    check("qt_add_executable(peeria_android" in android_cmake and
          "QT_ANDROID_PACKAGE_SOURCE_DIR" in android_cmake and
          "PEERIA_MOBILE" in android_cmake and
          "if(ANDROID)" in read("CMakeLists.txt") and
          "add_subdirectory(android)" in read("CMakeLists.txt") and
          "src/sha1_compat.c" in read("core/CMakeLists.txt") and
          "src/upnp_stub.c" in read("core/CMakeLists.txt") and
          "P2PP_NO_OPENSSL" in read("core/CMakeLists.txt") and
          "p2pp_sha1" in read("core/src/sha1_compat.c") and
          "P2PP_NO_OPENSSL" in read("core/src/mse.c") and
          "snprintf(bcfg.tor_data_dir" in read("core/src/daemon.c") and
          "QStandardPaths::AppDataLocation" in app_cpp and
          "QJniObject" in android_main and
          "QQuickStyle::setStyle" in android_main and
          "org.peeria.app" in android_manifest and
          "android:label=\"Peeria\"" in android_manifest and
          "@mipmap/ic_launcher" in android_manifest and
          "usesCleartextTraffic" in android_manifest and
          "FOREGROUND_SERVICE" in android_manifest and
          "FOREGROUND_SERVICE_DATA_SYNC" in android_manifest and
          "foregroundServiceType=\"dataSync|camera|microphone\"" in android_manifest and
          "PeeriaBackgroundService" in android_manifest and
          "startForeground" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "FOREGROUND_SERVICE_TYPE_DATA_SYNC" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "ACTION_STOP" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "requestNotificationPermission" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "PeeriaBackgroundService" in android_main and
          "requestNotificationPermission" in android_main and
          "org.peeria.app.PeeriaActivity" in android_manifest and
          "android.intent.action.SEND" in android_manifest and
          "ACTION_OPEN_DOCUMENT" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "copyUriToIncoming" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "notifyQtReady" in android_main and
          "notifyQtReady" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "pickMediaFile" in app_h and "pickMediaFile" in app_cpp and
          "mediaFilePicked" in app_h and "sharedContentReceived" in app_h and
          "nativeFilePicked" in app_cpp and "nativeSharedContent" in app_cpp and
          "app.pickMediaFile(\"post\")" in read("qml/pages/FeedPage.qml") and
          "app.pickMediaFile(\"message\")" in read("qml/pages/MessagesPage.qml") and
          "app.pickMediaFile(\"share\")" in read("qml/dialogs/ShareDialog.qml") and
          "acceptSharedContent" in read("qml/pages/FeedPage.qml") and
          "readonly property bool narrow" in read("qml/pages/MessagesPage.qml") and
          "Back to conversations" in read("qml/pages/MessagesPage.qml") and
          "\"back\": \'<path d=\"M15 5l-7 7 7 7\"/>\'" in read("qml/components/Icon.qml") and
          "onSharedContentReceived" in main_qml and
          "Native Android document picker" in android_readme and
          "seed_load" in read("core/include/p2pp/daemon.h") and
          "seed_save" in read("core/include/p2pp/daemon.h") and
          "daemon_load_seed" in read("core/src/daemon.c") and
          "daemon_save_seed" in read("core/src/daemon.c") and
          "AndroidKeyStore" in read("android/package/src/org/peeria/app/PeeriaSeedStore.java") and
          "AES/GCM/NoPadding" in read("android/package/src/org/peeria/app/PeeriaSeedStore.java") and
          "loadSeedBytes" in app_cpp and "saveSeedBytes" in app_cpp and
          "PeeriaSeedStore" in app_cpp and
          "identity.seed.enc" in app_cpp and
          "cfg.seed_load" in app_cpp and "cfg.seed_save" in app_cpp and
          "Android Keystore seed protection" in android_readme and
          "android.app.background_running" in android_manifest and
          "onResume" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "PeeriaBackgroundService.start(this)" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "QT_ANDROID_SIGN_APK" in android_cmake and
          "QT_ANDROID_SIGN_AAB" in android_cmake and
          "PEERIA_ANDROID_KEYSTORE_PATH" in android_script and
          "QT_ANDROID_KEYSTORE_PATH" in android_script and
          "QT_ANDROID_KEYSTORE_STORE_PASS" in android_script and
          "--aab" in android_script and
          "bundle" in android_script and
          "--release --aab" in android_readme and
          "android.media.action.IMAGE_CAPTURE" in android_manifest and
          "<queries>" in android_manifest and
          "%%INSERT_PERMISSIONS" not in android_manifest and
          "capturePhoto" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "FileProvider.getUriForFile" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "REQUEST_CAPTURE_PHOTO" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "runOnUiThread" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "runOnUiThread" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "captureMediaPhoto" in app_h and "captureMediaPhoto" in app_cpp and
          (ROOT / "qml/components/MediaAttachDialog.qml").is_file() and
          "mediaAttachDialog" in read("qml/components/MediaAttachDialog.qml") and
          "mediaAttachDialog" in read("qml/pages/FeedPage.qml") and
          "mediaAttachDialog" in read("qml/pages/MessagesPage.qml") and
          "mediaAttachDialog" in read("qml/dialogs/ShareDialog.qml") and
          "captureMediaPhoto(\"post\")" in read("qml/pages/FeedPage.qml") and
          "camera capture" in android_readme.lower() and
          "openAppSettings" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "openNotificationSettings" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "openAndroidAppSettings" in app_h and "openAndroidAppSettings" in app_cpp and
          "openAndroidNotificationSettings" in app_h and
          "Background sync" in settings_qml and
          "openAndroidNotificationSettings()" in settings_qml and
          "openAndroidAppSettings()" in settings_qml and
          "mobilePlatform" in read("qml/components/AppButton.qml") and
          (ROOT / "scripts/test-android-emulator.sh").is_file() and
          "test-android-emulator.sh" in read("scripts/README.md") and
          "Android emulator smoke test passed" in read("scripts/test-android-emulator.sh") and
          'logcat -d --pid="$APP_PID"' in read("scripts/test-android-emulator.sh") and
          "readonly property bool narrow" in settings_qml and
          "columns: root.narrow ? 1 : 2" in settings_qml and
          "Layout.fillWidth: root.narrow" in settings_qml and
          "identity.seed.enc" in read("scripts/test-android-emulator.sh") and
          "android.permission.POST_NOTIFICATIONS" in read("scripts/test-android-emulator.sh") and
          "topResumedActivity" in read("scripts/test-android-emulator.sh") and
          "peeria_smoke_onboarding" in read("scripts/test-android-emulator.sh") and
          "consumeSmokeOnboarding" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "consumeSmokeOnboarding" in app_cpp and
          "nativeSharedContentBatch" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "queueShareBatch" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "createPostAdvancedMulti" in app_h and "createPostAdvancedMulti" in app_cpp and
          "sendMessageWithMediaList" in app_h and "sendMessageWithMediaList" in app_cpp and
          "sharedContentBatchReceived" in app_h and
          "publishLocalMediaFiles" in app_cpp and
          "localAttachments" in read("qml/pages/FeedPage.qml") and
          "localAttachments" in read("qml/pages/MessagesPage.qml") and
          "createPostAdvancedMulti(" in read("qml/pages/FeedPage.qml") and
          "sendMessageWithMediaList(" in read("qml/pages/MessagesPage.qml") and
          "onSharedContentBatchReceived" in main_qml and
          "android.intent.action.SEND_MULTIPLE" in android_manifest and
          "multiple stream attachments" in android_readme and
          "ACTION_OPEN_DOCUMENT_TREE" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "pickFolderTree" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "copyTreeChildren" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "nativeFolderPicked" in app_cpp and "nativeFolderPickFailed" in app_cpp and
          "pickAutoShareFolder" in app_h and "pickAutoShareFolder" in app_cpp and
          "folderPicked" in app_h and "folderPickFailed" in app_h and
          "app.pickAutoShareFolder()" in settings_qml and
          "onFolderPicked" in settings_qml and
          "ACTION_OPEN_DOCUMENT_TREE" in android_readme and
          "refreshImportedAutoShareTree" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "autoShareRefreshRunnable" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "AUTO_SHARE_WATCH_INTERVAL_MS" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "onPause" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "AUTO_SHARE_PREFS" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          "deleteRecursive" in read("android/package/src/org/peeria/app/PeeriaActivity.java") and
          (ROOT / ".github/workflows/android.yml").is_file() and
          "test-android-emulator.sh" in read(".github/workflows/android.yml") and
          "android-emulator-runner" in read(".github/workflows/android.yml") and
          "aqt install-qt all_os android 6.10.2" in read(".github/workflows/android.yml") and
          "build-android-openssl.sh" in read(".github/workflows/android.yml") and
          "mobilePlatform" in main_qml and "mobile: true" in main_qml and
          "root.mobilePlatform" in onboarding_qml and
          "GridLayout" in onboarding_qml and
          "pairPostJson" in app_cpp and "pairGetJson" in app_cpp and
          "completeServerPairing" in app_cpp and
          "crypto_sign_seed_keypair" in app_cpp and
          "device.seed" in app_cpp and
          "root_chain.json" in app_cpp and
          "build-android.sh" in read("scripts/README.md") and
          "build-android-openssl.sh" in read("scripts/README.md") and
          "QT_ANDROID_EXTRA_LIBS" in android_cmake and
          "libssl_3.so" in android_cmake and
          "libcrypto_3.so" in android_cmake and
          "qt-cmake" in android_script and
          "android_arm64_v8a" in android_script and
          "openssl-" in read("scripts/build-android-openssl.sh") and
          "libssl_3.so" in read("scripts/build-android-openssl.sh") and
          "libcrypto_3.so" in read("scripts/build-android-openssl.sh") and
          "QT_ANDROID_EXTRA_LIBS" in android_readme and
          (ROOT / "android/README.md").is_file() and
          "Android (Phase 9)" in read("INSTALL.md") and "android/play-store" in read("INSTALL.md") and
          "Phase 9: Android" in read("PLAN.md") and
          "PeeriaBackgroundService" in android_readme and
          "contact_share" in read("CONTACT_SHARING.md") and
          "contactShares" in read("desktop-qml/src/main.cpp") and
          "contactShares" in read("android/src/main.cpp") and
          "ContactShareModel" in app_h and
          "shareContact" in app_h and
          "shareContact" in app_cpp and
          "Shared contacts" in read("qml/pages/PeoplePage.qml") and
          "shareContactDialog" in read("qml/pages/PeoplePage.qml") and
          "openForAdd(" in read("qml/pages/PeoplePage.qml") and
          "prefillPk" in read("qml/dialogs/ContactDialog.qml") and
          "contactShares" in read("qml/pages/PeoplePage.qml") and
          "Remove contact share" in read("qml/pages/PeoplePage.qml") and
          "!p2pp_daemon_should_sign_v4(d)" not in app_cpp and
          "contact_share" in read("common/feed.cpp") and
          "parseContactShareExtra" in read("common/catalog_sync.cpp") and
          "publishContactShare" in read("server/src/contact_share.cpp") and
          "contactSharesJson" in read("server/src/contact_share.cpp") and
          "/api/contacts/share" in read("server/src/api.cpp") and
          "contact_shares" in read("server/web/index.html") and
          "renderContactShares" in read("server/web/index.html") and
          "sendDirectContactShare" in read("server/src/contact_share.cpp") and
          "handleContactShareEnvelope" in read("server/src/contact_share.cpp") and
          "dismissContactShare" in read("server/src/contact_share.cpp") and
          "recipients" in read("server/src/api.cpp") and
          "/api/contacts/shares/dismiss" in read("server/src/api.cpp") and
          "buildContactSharePayload" in read("common/feed.cpp") and
          "parseContactSharePayload" in read("common/feed.cpp") and
          "requestCatalogAuthor" in read("desktop-qml/src/core_thread.cpp") and
          "handleContactShareEnvelope" in app_cpp and
          "dismissContactShare" in app_cpp and
          "shareContact(" in read("qml/pages/PeoplePage.qml") and
          "selectedRecipients" in read("qml/pages/PeoplePage.qml") and
          "Hide shared contact" in read("qml/pages/PeoplePage.qml") and
          "share-contact-selected" in read("server/web/index.html") and
          "dismiss-contact-share" in read("server/web/index.html") and
          "desktop-qml/src/live_encoder.cpp" in android_cmake and
          "QT_ANDROID_TARGET_SDK_VERSION 36" in android_cmake and
          "compileSdkVersion 36" in read("android/package/build.gradle") and
          "com.android.tools.build:gradle:8.10.1" in read("android/package/build.gradle") and
          "gradle-8.11.1-bin.zip" in read("android/package/gradle/wrapper/gradle-wrapper.properties") and
          "android-36" in android_script and "android-36" in read(".github/workflows/android.yml") and
          "16 KB" in android_readme and "targetSdk 36" in android_readme and
          "max-page-size=16384" in android_cmake and
          "max-page-size=16384" in read("scripts/build-android-openssl.sh") and
          "useLegacyPackaging false" in read("android/package/build.gradle") and
          "check-android-16k.sh" in read(".github/workflows/release.yml") and
          "check-android-16k.sh" in read(".github/workflows/android.yml") and
          "PEERIA_ANDROID_VERSION_CODE" in android_cmake and "PEERIA_ANDROID_VERSION_CODE" in android_script and
          "onTimeout" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "Background sync paused" in read("android/package/src/org/peeria/app/PeeriaBackgroundService.java") and
          "time limit" in settings_qml and
          (ROOT / "android/play-store/README.md").is_file() and
          (ROOT / "android/play-store/privacy-policy.md").is_file() and
          (ROOT / "android/play-store/console-declarations.md").is_file() and
          len(read("android/play-store/listing/en-US/title.txt").strip()) <= 30 and
          len(read("android/play-store/listing/en-US/short_description.txt").strip()) <= 80 and
          (ROOT / "android/play-store/listing/en-US/full_description.txt").is_file() and
          "device_directory" in read("common/feed.cpp") and
          "verifyDeviceDirectoryJson" in read("server/src/contact_share.cpp") and
          "ingestContactDirectory" in read("server/src/catalog.cpp") and
          "applyContactDirectorySnapshot" in app_cpp and
          "deviceDirectoryKnown" in read("qml/pages/PeoplePage.qml") and
          "device_directory_known" in read("server/web/index.html") and
          (ROOT / "CONTACT_SHARING.md").is_file(),
          "Android Qt Quick target, embedded mobile core, native server pairing, contact sharing and build docs are wired")
    peeria_activity = read("android/package/src/org/peeria/app/PeeriaActivity.java")
    check("applySystemBarInsets" in peeria_activity and
          "setOnApplyWindowInsetsListener" in peeria_activity and
          "WindowInsets.Type.systemBars()" in peeria_activity and
          "WindowInsets.Type.displayCutout()" in peeria_activity and
          "WindowInsets.Type.ime()" in peeria_activity and
          "Build.VERSION.SDK_INT < 35" in peeria_activity and
          "setTheme(android.R.style.Theme_DeviceDefault)" in peeria_activity and
          "anchors.right: actionsRow.left" in read("qml/components/PageHeader.qml") and
          "implicitWidth: 0" in read("qml/components/AppTextField.qml") and
          "readonly property bool narrow" in read("qml/pages/FeedPage.qml") and
          "Regenerate identity" in read("qml/pages/ProfilePage.qml") and
          "Overlay.overlay.width - 28" in read("qml/dialogs/ContactDialog.qml") and
          "Overlay.overlay.width - 28" in read("qml/dialogs/ShareDialog.qml") and
          "Flow {" in read("qml/components/LinkPreviewCard.qml") and
          "Flow {" in read("qml/pages/SettingsPage.qml") and
          "clip: true" in read("qml/pages/FeedPage.qml") and
          "parent.height >= 260" in read("qml/pages/FeedPage.qml"),
          "narrow-screen layouts and Android 15+ safe-area insets are wired")
    server_recovery = read("server/src/recovery.cpp")
    check("identity/state/export" in server_api and
          "identity/state/verify" in server_api and
          "identity/state/import" in server_api and
          "backup/vault/store-state" in server_api and
          "backup/vault/states" in server_api and
          "identityStateExport" in server_recovery and
          "identityStateImport" in server_recovery and
          "vaultStoreState" in server_recovery and
          "pushStateSnapshotToTargets" in server_recovery and
          "peeria-state-snapshot-v1" in server_recovery and
          "export-state" in recovery_script and
          "import-state" in recovery_script and
          "fetch-vault-state" in recovery_script,
          "encrypted operational state snapshot export/replication/import are wired")
    check("own_device_sync.cpp" in cmake and
          "OwnDeviceSyncCodec" in app_cpp and
          "handleDirectoryEnvelope" in app_cpp and
          "handleSyncEnvelope" in app_cpp and
          "applyOwnSyncState" in app_cpp and
          "sendOwnStateSyncNow" in app_cpp and
          "messages.json" in app_cpp and "read_state.json" in app_cpp and
          "removed_contacts" in app_cpp and
          "openDeviceSealed" in read("desktop-qml/src/core_thread.cpp") and
          "removed_contacts" in read("server/src/sync.cpp") and
          "test_own_device_sync" in read("tests/CMakeLists.txt") and
          "test_desktop_sync" in read("CMakeLists.txt"),
          "desktop encrypted own-device sync apply/send, persistence and tests are wired")
    check("identity/backup/replicas" in server_api and
          "backup/vault/store" in server_api and
          "backup/vault/backups" in server_api and
          "identityReplicaTargetAdd" in server_recovery and
          "pushReplicaBundleToTargets" in server_recovery and
          "vaultStoreBackup" in server_recovery and
          "maybeReplicateRecoveryBundles" in read("server/src/content.cpp") and
          "fetch-vault" in recovery_script and
          "add-replica" in recovery_script and
          "PEERIA_BACKUP_VAULT_TOKEN" in recovery_script,
          "offsite backup vault replication, scheduled retry and fetch-vault are wired")
    check("export-local-bundle" in recovery_script and
          "migrate-to-device" in recovery_script and
          ".pre-restore.bak" in recovery_script and
          "migrate-to-server" in pair_script and
          ".pre-migration.bak" in pair_script and
          "test_identity_migration" in read("tests/CMakeLists.txt"),
          "explicit standalone/server identity migration helpers and tests are wired")
    feed_page_qml = read("qml/pages/FeedPage.qml")
    feed_model_h = read("desktop-qml/src/feed_model.h")
    catalog_cpp = read("server/src/catalog.cpp")
    check("publishCatalogComment" in catalog_cpp and
          "catalogCommentsJson" in catalog_cpp and
          "catalog/comments" in read("server/src/api.cpp") and
          "publishCatalogComment" in read("server/src/node.h") and
          "comment" in read("common/feed.cpp") and
          "catalog-comment" in server_web and "loadCommentsForPost" in server_web and
          "comments-list" in server_web and
          "createComment" in app_h and "createComment" in app_cpp and
          "CommentsRole" in feed_model_h and
          "CommentsRole" in read("desktop-qml/src/feed_model.cpp") and
          "QVariantList comments" in feed_model_h and
          "postCard.postComments" in feed_page_qml and
          "app.createComment" in feed_page_qml and "Reply" in feed_page_qml and
          "assessPost" in app_h and "assessPost" in app_cpp and
          "Post quality:" in feed_page_qml and "assessmentActive" in feed_page_qml and
          "assessmentWeights" in app_cpp and "peerReviewBreakdown" in feed_page_qml and
          "retentionSummary" in feed_page_qml and "retentionByPost" in app_cpp and
          "retentionCollections" in feed_page_qml and "showRetentionDetails" in feed_page_qml and
          "collectionRetentionLine" in feed_page_qml and "postMediaCollections" in app_cpp and
          "refresh-retention-plan" in server_web and
          "catalog-assess" in server_web and "Post quality:" in server_web and
          "test_comments_workflow" in read("tests/CMakeLists.txt") and
          "post_activity.cpp" in read("common/CMakeLists.txt") and
          "catalogPostActivityJson" in catalog_cpp and
          "catalog/activity" in read("server/src/api.cpp") and
          "post_activity" in read("common/catalog_sync.cpp") and
          "PostActivity" in app_cpp and
          "referenced_author" in catalog_cpp and
          "test_post_activity_swarm" in read("tests/CMakeLists.txt") and
          "test_share_reference" in read("tests/CMakeLists.txt") and
          "test_retention_api" in read("tests/CMakeLists.txt") and
          "test_retention_sync" in read("tests/CMakeLists.txt") and
          "test_retention_placement" in read("tests/CMakeLists.txt") and
          "complete_collection_ids" in read("server/src/retention.cpp") and
          "retentionPlacementAllowsFetch" in read("server/src/catalog.cpp") and
          "api/retention/inventory" in read("server/src/api.cpp") and
          "api/retention/node" in read("server/src/api.cpp") and
          "retentionInventoryJson" in read("server/src/retention.cpp") and
          "save-retention-role" in server_web and
          "clear-retention-override" in server_web and
          "retention-overrides-list" in server_web and
          "edit-retention-override" in server_web and
          "Clear override" in settings_qml and
          "retentionOverrides" in settings_qml and
          "shortRetentionId" in settings_qml and
          "refresh-retention-plan" in server_web and
          "refreshRetentionPlan" in server_web and
          "protected_item_cannot_fit" in read("server/src/retention.cpp") and
          "plan.warnings" in server_web and
          "retention_inventory" in read("server/src/sync.cpp") and
          "state.retention" in read("desktop-qml/src/own_device_sync.cpp") and
          "\"retention\"" in read("server/src/sync.cpp") and
          "retention.cpp" in read("common/CMakeLists.txt") and
          "retention.cpp" in read("server/CMakeLists.txt") and
          "api/retention" in read("server/src/api.cpp") and
          "api/retention/plan" in read("server/src/api.cpp") and
          "runRetentionMaintenance" in read("server/src/retention.cpp") and
          "catalogPostPeerReviewJson" in read("server/src/retention.cpp") and
          "catalog/peer-review" in read("server/src/api.cpp") and
          "Peer review:" in server_web and "catalog-assess" in server_web and
          "peer_review_in_retention" in read("common/retention.cpp") and
          "retentionShouldAutoFetch" in catalog_cpp and
          "test_retention_policy" in read("tests/CMakeLists.txt") and
          (ROOT / "RETENTION.md").is_file() and
          "Strict post-swarm activity" in read("RETENTION.md"),
          "signed post-swarm activity, share references, retention design and tests are wired")
    check("appVersion" in app_h and "checkForUpdates" in app_h and
          "checkForUpdates" in app_cpp and "version_check.json" in app_cpp and
          "PEERIA_VERSION_CHECK_URL" in app_cpp and
          "retentionSettingsJson" in app_h and
          "saveRetentionPolicyJson" in app_cpp and
          "saveRetentionOverrideJson" in app_cpp and
          "Retention policy" in settings_qml and
          "applyRetentionPolicyRequest" in read("common/catalog_client.cpp") and
          "retention_policy.json" in read("common/catalog_client.cpp") and
          "https://api.github.com/repos/antzi/p2pp/releases/latest" in app_cpp and
          "https://api.github.com/repos/antzi/p2pp/releases/latest" in server_api and
          "raw.githubusercontent.com/antzi/p2pp/master/VERSION" not in app_cpp and
          "raw.githubusercontent.com/antzi/p2pp/master/VERSION" not in server_api and
          "application/vnd.github+json" in app_cpp and
          "application/vnd.github+json" in server_api and
          "draft: true" in read(".github/workflows/release.yml") and
          "gh release edit" in read(".github/workflows/release.yml") and
          "--draft=false --repo \"$GITHUB_REPOSITORY\"" in read(".github/workflows/release.yml") and
          "source_url" in app_cpp and "source_url" in server_api and
          "/api/version/check" in server_api and "/api/version" in server_api and
          "version-check-status" in server_web and "check-updates" in server_web and
          "Check for updates" in settings_qml and
          (ROOT / "VERSION").is_file() and
          (ROOT / "VERSION").read_text().strip() == "0.15.0" and
          "VERSION 0.15.0" in read("CMakeLists.txt") and
          "PEERIA_VERSION" in read("desktop-qml/src/main.cpp") and
          "test_version_check" in read("CMakeLists.txt") and
          "semantic versioning" in read("CHANGELOG.md").lower() and
          (ROOT / "AI.md").is_file() and "AI.md" in read("README.md") and
          "AI.md" in read("PLAN.md"),
          "application version bump, version checks, changelog policy and AI queue docs are wired")
    check("auto_rotate_on_compromise" in server_api and
          "auto_rotate_on_compromise" in server_web and
          "save-auto-rotate" in server_web and
          "Auto-rotate on signed backup-compromise alerts" in server_web and
          "m_auto_rotation_pending" in read("server/src/node.h") and
          "Automatic emergency rotation completed" in read("server/src/content.cpp") and
          "setAutoRotateOnCompromise" in read("server/src/node.cpp") and
          "m_auto_rotation_pending.store(true)" in server_recovery,
          "opt-in automatic emergency rotation on backup compromise is wired")
    check("identity/recovery/device-share" in server_api and
          "identityOwnDeviceShare" in server_recovery and
          "peeria-own-device-share-v1" in server_recovery and
          "sendOwnRecoveryShareToDevice" in read("server/src/sync.cpp") and
          "own_share" in read("server/src/node.cpp") and
          "handleOwnDeviceShareEnvelope" in server_recovery and
          "export-device-share" in recovery_script and
          "promote-device" in recovery_script and
          "own-device-share-manifest-v1" in recovery_script,
          "own-device recovery shares, automatic P2P delivery and promote-device fallback are wired")
    check("own_share" in app_cpp and
          "own_recovery_share.json" in app_cpp and
          "next_discover_attempt" in read("core/src/upnp.c"),
          "desktop delegated core stores own recovery shares and UPnP failure has backoff")
    check("setupRemotePrimaryLink" in app_cpp and
          "pollRemotePrimaryLink" in app_cpp and "/api/state" in app_cpp and
          "p2pp_daemon_connect_contact_addr" in app_cpp and
          "p2pp_daemon_has_peer_identity" in app_cpp and
          "PEERIA_PRIMARY_P2P_HOST" in app_cpp and
          "PEERIA_PRIMARY_P2P_PORT" in app_cpp and
          "p2p_host" in app_cpp and "p2p_port" in app_cpp and
          "primaryLinkStatus" in app_h and "primaryLinkStatusChanged" in app_h,
          "delegated server-held app devices automatically link to the primary P2P/repository endpoint")

    # CLI helper tests against a fake remote SSH endpoint.
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        fake_ssh = tmp / "fake-ssh"
        fake_ssh.write_text(FAKE_SSH, encoding="utf-8")
        os.chmod(fake_ssh, 0o755)
        package = tmp / "peeria-node_0.1.0_amd64.deb"
        package.write_bytes(b"fake-deb-package")
        state = tmp / "ssh-record.jsonl"
        known = tmp / "known_hosts"
        password = "S3cret-OneTime-Passw0rd!"
        request = {
            "action": "deploy", "host": "203.0.113.10", "port": 22,
            "username": "root", "auth": "password", "password": password,
            "role": "primary", "package_path": str(package),
            "app_key_path": str(tmp / "app_byo_key"),
            "harden": True,
        }
        rc, events, stdout, stderr = run_helper(
            request, {"FAKE_PRIMARY_TOKEN": "c" * 48}, fake_ssh, state)
        check(rc == 0 and events and events[-1].get("event") == "result" and
              events[-1].get("ok") is True,
              "password-based primary deploy completes and emits result JSON")
        result = events[-1]
        check(result.get("role") == "primary" and
              result.get("http_url") == "http://203.0.113.10:8787" and
              result.get("api_token") == "c" * 48 and
              result.get("deployment") == "native" and
              result.get("instance") == "peeria-node" and
              result.get("hardened") is True and
              result.get("ssh_user") == "deploy" and
              result.get("ssh_key_path") == str(tmp / "app_byo_key"),
              "primary deploy returns URL/token/instance/health and future SSH access details")
        check(any(e.get("event") == "progress" and "user 'deploy'" in e.get("message", "") and
                  str(tmp / "app_byo_key") in e.get("message", "") for e in events),
              "deploy progress documents deploy username and generated key for future login")
        check(password not in stdout and password not in stderr and
              all(password not in json.dumps(e) for e in events[:-1]),
              "one-time SSH password is never emitted or persisted in progress/output")
        records = [json.loads(l) for l in state.read_text().splitlines() if l.strip()]
        commands = [r["command"] for r in records]
        harden_idx = next((i for i, c in enumerate(commands)
                           if "harden-peeria-vps.sh" in c), -1)
        install_idx = next((i for i, c in enumerate(commands)
                            if "install-peeria-node.sh" in c), -1)
        check(harden_idx >= 0 and install_idx > harden_idx and
              harden_idx >= 0 and
              "--inherit-authorized-keys /root/.ssh/authorized_keys" in commands[harden_idx],
              "preparatory SSH hardening runs before installation and preserves root keys")
        check(any(r.get("askpass_env") for r in records) and
              all(password not in " ".join(r["argv"]) for r in records),
              "password is supplied via transient SSH_ASKPASS, never argv")
        check(any(r.get("tar_files") and
                  "scripts/install-peeria-node.sh" in r["tar_files"] and
                  "peeria-node.deb" in r["tar_files"] and
                  "/tmp/peeria-byo-deploy-" in r["command"] for r in records),
              "scripts and local Node .deb upload to a fresh deploy temp dir")
        check(any(("/tmp/peeria-byo-bootstrap-" in c and
                   (c.startswith("rm -rf -- ") or
                    c.startswith("sudo -n rm -rf -- "))) for c in commands),
              "root-owned bootstrap temp dir is removed using the hardened key login")
        check(any(c.startswith("sudo -n rm -rf -- /tmp/peeria-byo-deploy-") or
                  c.startswith("rm -rf -- /tmp/peeria-byo-deploy-")
                  for c in commands),
              "remote deploy temp dir is cleaned up")
        check(not list(tmp.glob("byo_vm_ed25519*")) or
              (tmp / "app_byo_key").exists(),
              "dedicated app SSH key is created for password bootstrap")
        # One-time password is not written into local files.
        for p in tmp.iterdir():
            if p.is_file() and p != fake_ssh:
                check(password not in p.read_text(errors="replace"),
                      f"local helper file {p.name} does not contain password")

    # Key-auth probe works without requiring a local Node package.
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        fake_ssh = tmp / "fake-ssh"
        fake_ssh.write_text(FAKE_SSH, encoding="utf-8")
        os.chmod(fake_ssh, 0o755)
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "",
                        "-f", str(tmp / "id_ed25519")], check=True)
        state = tmp / "ssh-record.jsonl"
        rc, events, _, _ = run_helper(
            {"action": "probe", "host": "203.0.113.11", "port": 2222,
             "username": "deploy", "auth": "key",
             "key_path": str(tmp / "id_ed25519")},
            {"FAKE_SSH_UID": "1000", "FAKE_SSH_USER": "deploy",
             "FAKE_SSH_HAS_PRIMARY": "1"},
            fake_ssh, state)
        check(rc == 0 and events and events[-1].get("ok") is True and
              events[-1]["probe"]["os_id"] == "debian" and
              events[-1]["probe"]["has_primary"] is True and
              events[-1]["probe"]["arch"] == "x86_64",
              "key-auth probe inspects a VM without a package upload")

    # Worker deploy: local .deb uploaded, bootstrap script/token sent on stdin.
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        fake_ssh = tmp / "fake-ssh"
        fake_ssh.write_text(FAKE_SSH, encoding="utf-8")
        os.chmod(fake_ssh, 0o755)
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "",
                        "-f", str(tmp / "id_ed25519")], check=True)
        package = tmp / "peeria-node_0.1.0_amd64.deb"
        package.write_bytes(b"worker-deb")
        state = tmp / "ssh-record.jsonl"
        rc, events, stdout, stderr = run_helper(
            {"action": "deploy", "host": "203.0.113.12", "port": 22,
             "username": "deploy", "auth": "key",
             "key_path": str(tmp / "id_ed25519"), "role": "worker",
             "package_path": str(package), "name": "BYO Worker"},
            {"FAKE_SSH_UID": "1000", "FAKE_SSH_USER": "deploy",
             "FAKE_SSH_HAS_PRIMARY": "1"},
            fake_ssh, state)
        check(rc == 0 and events and events[-1].get("ok") is True,
              "worker deploy completes against an existing-primary host")
        result = events[-1]
        worker_token = result.get("worker_api_token", "")
        check(result.get("role") == "worker" and
              re.fullmatch(r"[0-9a-f]{64}", worker_token or "") is not None and
              result.get("http_url") == "http://203.0.113.12:18080" and
              result.get("endpoint") == "tcp://203.0.113.12:16881" and
              result.get("http_port") == 18080 and
              result.get("listen_port") == 16881 and
              result.get("dht_port") == 16882,
              "worker deploy picks free ports and returns registration details")
        check(worker_token not in "".join(
                  json.dumps(e) for e in events if e.get("event") == "progress"),
              "worker token is not present in progress events")
        records = [json.loads(l) for l in state.read_text().splitlines() if l.strip()]
        check(any("peeria-node.deb" in json.dumps(r.get("tar_files", []))
                  for r in records) and
              any(r["command"] in {"bash -s", "sudo -n bash -s"}
                  and r["stdin_len"] > 1000 for r in records) and
              all(worker_token not in " ".join(r["argv"]) for r in records),
              "worker package is uploaded and token/unit bootstrap goes over stdin, not argv")

    # Failure redaction: stderr containing the password must never leak.
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        fake_ssh = tmp / "fake-ssh"
        fake_ssh.write_text(FAKE_SSH, encoding="utf-8")
        os.chmod(fake_ssh, 0o755)
        secret = "DoNotLeak-This-Password-42"
        rc, events, stdout, stderr = run_helper(
            {"action": "probe", "host": "203.0.113.13", "port": 22,
             "username": "root", "auth": "password", "password": secret},
            {"FAKE_SSH_FAIL": "1"}, fake_ssh, tmp / "state.jsonl")
        combined = stdout + stderr
        check(rc != 0 and events and events[-1].get("ok") is False and
              secret not in combined and "[redacted]" in events[-1].get("error", ""),
              "helper redacts one-time passwords from SSH failure diagnostics")

    print("test_byo_vm_helper: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
