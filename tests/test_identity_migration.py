#!/usr/bin/env python3
"""Integration checks for explicit standalone <-> dedicated-server identity migration.

Flow 1 (device-held -> server-held):
  offline export-local-bundle from a device-held primary -> restore-bundle on
  the dedicated server data dir -> migrate-to-server converts the original
  device into a delegated device of the same identity and syncs local state.

Flow 2 (server-held -> device-held):
  export recovery bundle from the server -> migrate-to-device on the delegated
  device (backs up delegated credentials, switches anchor to devices) -> start
  as primary -> serial-less emergency rotation retires the old server root.
"""

from __future__ import annotations

import json
import os
import secrets
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_recovery_workflow import Node, run_recovery, wait_until

ROOT = Path(__file__).resolve().parent.parent
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def run_pair(args, token):
    env = os.environ.copy()
    env["PEERIA_API_TOKEN"] = token
    return subprocess.run([sys.executable, str(PAIR_SCRIPT)] + args,
                          env=env, text=True, capture_output=True, timeout=90)


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-migration-test-"))
    device = Node(p2ppd, root / "device", "device-token")
    server = Node(p2ppd, root / "server", "server-token")
    try:
        # --- Device-held primary with local state -------------------------
        device.start()
        device_state = device.state()
        device_id = device_state["identity_pk"]
        device_root = device_state["root_pk"]
        peer_pk = secrets.token_hex(32)
        check(device.post("/api/contacts", {
            "pk": peer_pk, "name": "Migrated Contact"})[0] == 200,
            "device-held primary stores contact before migration")
        check(device.post("/api/messages", {
            "peer": peer_pk, "text": "migrated history message"})[0] == 200,
            "device-held primary stores message before migration")
        check(device.post("/api/profile", {
            "name": "Migrated Profile", "publish": False})[0] == 200,
            "device-held primary stores profile name before migration")
        device.stop()
        prefs = device.data_dir / "app_preferences.json"
        prefs.write_text(json.dumps({"identity_anchor": "devices",
                                     "expert_mode": False}), encoding="utf-8")
        onboarding = device.data_dir / "onboarding.json"
        onboarding.write_text(json.dumps({"anchor": "devices"}), encoding="utf-8")
        # Exercise the desktop-like case where no devices.json directory file
        # exists yet; export-local-bundle must build and root-sign it locally.
        dir_file = device.data_dir / "devices.json"
        if dir_file.exists():
            dir_file.unlink()

        passphrase = "migration passphrase test"
        bundle_path = root / "device-migration.json"
        proc = run_recovery(["export-local-bundle", "--data-dir",
                             str(device.data_dir), "--output", str(bundle_path)],
                            passphrase=passphrase)
        out = json.loads(proc.stdout) if proc.returncode == 0 else {}
        check(proc.returncode == 0 and out.get("identity_id") == device_id and
              out.get("root_pk") == device_root and bundle_path.is_file() and
              (os.stat(bundle_path).st_mode & 0o777) == 0o600,
              "offline export-local-bundle creates mode-0600 signed bundle with same identity")
        proc = run_recovery(["verify-bundle", "--bundle", str(bundle_path)],
                            passphrase=passphrase)
        check(proc.returncode == 0 and
              json.loads(proc.stdout).get("valid") is True,
              "offline local bundle verifies with passphrase")

        # --- Replace fresh server identity with the device identity -------
        server.start()
        old_server_id = server.state()["identity_pk"]
        check(old_server_id != device_id,
              "fresh dedicated server initially has its own identity")
        server.stop()
        proc = run_recovery(["restore-bundle", "--bundle", str(bundle_path),
                             "--data-dir", str(server.data_dir), "--force"],
                            passphrase=passphrase)
        restored_out = json.loads(proc.stdout) if proc.returncode == 0 else {}
        check(proc.returncode == 0 and restored_out.get("restored") is True and
              restored_out.get("identity_id") == device_id and
              any(str(p).endswith("identity.seed.pre-restore.bak")
                  for p in restored_out.get("backed_up_files", [])),
              "dedicated server data dir restores migrated identity with old identity backed up")
        server.start()
        server_state = server.state()
        check(server_state["delegated_device"] is False and
              server_state["identity_pk"] == device_id and
              server_state["root_pk"] == device_root and
              server.get("/api/devices")[1].get("devices", {}).get("can_manage") is True,
              "migrated server holds the same identity/root as primary")

        # --- Convert original device into delegated device ----------------
        proc = run_pair([
            "migrate-to-server", "--node-url", server.base,
            "--data-dir", str(device.data_dir), "--name", "Migrated Laptop",
            "--kind", "desktop", "--wait-timeout", "30", "--poll-interval", "0.1",
        ], token=server.token)
        mig_out = json.loads(proc.stdout) if proc.returncode == 0 else {}
        check(proc.returncode == 0 and
              mig_out.get("migrated") == "device-to-server" and
              mig_out.get("identity_id") == device_id and
              mig_out.get("profile_updated") is True and
              mig_out.get("device_pk") and
              any(str(p).endswith("identity.seed.pre-migration.bak")
                  for p in mig_out.get("backed_up_files", [])),
              "migrate-to-server converts original primary into delegated device of same identity")
        check((device.data_dir / "device.seed").is_file() and
              not (device.data_dir / "identity.seed").exists() and
              (os.stat(device.data_dir / "device.seed").st_mode & 0o777) == 0o600 and
              (os.stat(device.data_dir / "controller.json").st_mode & 0o777) == 0o600,
              "migrated device stores delegated credentials and controller config mode 0600")
        check(json.loads(prefs.read_text(encoding="utf-8")).get("identity_anchor") == "server" and
              json.loads(onboarding.read_text(encoding="utf-8")).get("anchor") == "server",
              "migrated device prefs switch identity anchor to dedicated server")
        check(server.state().get("profile_name") == "Migrated Profile",
              "migration transfers profile name to the server primary")
        status, devs = server.get("/api/devices")
        active_devices = [d for d in devs.get("devices", {}).get("devices", [])
                          if not d.get("revoked")]
        check(status == 200 and any(
            d.get("name") == "Migrated Laptop" and
            d.get("device_pk") == mig_out.get("device_pk") and
            d.get("is_primary") is False for d in active_devices),
              "migrated server directory records the re-enrolled delegated device")

        # Start the now-delegated device and verify contact/message state
        # transfers to the server primary over encrypted own-device sync.
        device.start()
        dev_state = device.state()
        check(dev_state.get("delegated_device") is True and
              dev_state.get("identity_pk") == device_id and
              dev_state.get("device_pk") == mig_out.get("device_pk") and
              dev_state.get("device_pk") != device_id,
              "original device starts as delegated device under the same identity")
        device.post("/api/peers/connect", {
            "pk": device_id, "host": "127.0.0.1", "port": server.tcp})
        wait_until(lambda: any(
            c.get("pk") == peer_pk and c.get("name") == "Migrated Contact"
            for c in server.get("/api/contacts")[1].get("contacts", [])) and
            any(m.get("text") == "migrated history message" and m.get("peer") == peer_pk
                for m in server.get("/api/state")[1].get("messages", [])),
            timeout=35, description="device state syncs to migrated server primary")
        check(True,
              "contacts and message history transfer to the migrated server via encrypted sync")

        # --- Reverse migration: server-held -> device-held -----------------
        proc = run_recovery(["export-bundle", "--node-url", server.base,
                             "--output", str(root / "server-migration.json")],
                            passphrase=passphrase, token=server.token)
        check(proc.returncode == 0,
              "server-held primary exports bundle for reverse migration")
        device.stop()
        server.stop()
        proc = run_recovery(["migrate-to-device", "--bundle",
                             str(root / "server-migration.json"),
                             "--data-dir", str(device.data_dir)],
                            passphrase=passphrase)
        rev_out = json.loads(proc.stdout) if proc.returncode == 0 else {}
        check(proc.returncode == 0 and rev_out.get("restored") is True and
              rev_out.get("identity_id") == device_id and
              any(str(p).endswith("device.seed.pre-restore.bak")
                  for p in rev_out.get("backed_up_files", [])) and
              (device.data_dir / "identity.seed").is_file() and
              not (device.data_dir / "device.seed").exists(),
              "migrate-to-device restores device-held primary and backs up delegated credentials")
        check(json.loads(prefs.read_text(encoding="utf-8")).get("identity_anchor") == "devices" and
              json.loads(onboarding.read_text(encoding="utf-8")).get("anchor") == "devices",
              "reverse migration switches desktop identity anchor back to devices")
        device.start()
        dev_state = device.state()
        check(dev_state.get("delegated_device") is False and
              dev_state.get("identity_pk") == device_id and
              dev_state.get("root_pk") == device_root and
              dev_state.get("device_pk") == device_id and
              dev_state.get("profile_name") == "Migrated Profile",
              "migrated device continues as device-held primary with same identity/root/profile")
        status, rotated = device.post("/api/devices/emergency-rotate", {
            "reason": "server-to-device-migration-retire-server-root",
        })
        new_root = rotated.get("rotation", {}).get("root_pk")
        check(status == 200 and rotated.get("ok") and
              rotated.get("revoked") is False and
              new_root and new_root != device_root and
              rotated.get("rotation", {}).get("identity_pk") == device_id and
              device.state().get("root_pk") == new_root,
              "device-held migration rotates root immediately to retire old server root")

        print("test_identity_migration: all checks passed")
        return 0
    finally:
        device.stop()
        server.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
