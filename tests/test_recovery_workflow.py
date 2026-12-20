#!/usr/bin/env python3
"""Integration checks for recovery bundles, trusted-peer backup sharing,
compromise alerts and emergency identity rotation."""

from __future__ import annotations

import importlib.util
import json
import os
import secrets
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RECOVERY_SCRIPT = ROOT / "scripts" / "peeria-recovery.py"

_spec = importlib.util.spec_from_file_location(
    "peeria_device_pair_helper", ROOT / "scripts" / "peeria-device-pair.py")
_pair_helper = importlib.util.module_from_spec(_spec)
assert _spec.loader is not None
_spec.loader.exec_module(_pair_helper)


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


class Node:
    def __init__(self, p2ppd, data_dir, token):
        self.p2ppd = p2ppd
        self.data_dir = Path(data_dir)
        self.token = token
        self.http = free_port()
        self.tcp = free_port()
        self.udp = free_port(socket.SOCK_DGRAM)
        self.proc = None

    @property
    def base(self):
        return f"http://127.0.0.1:{self.http}"

    def start(self, extra=None):
        cmd = [
            self.p2ppd, "--data-dir", str(self.data_dir),
            "--http-bind", "127.0.0.1", "--http-port", str(self.http),
            "--listen-port", str(self.tcp), "--dht-port", str(self.udp),
            "--no-lan-discovery", "--no-upnp", "--log-level", "warn",
            "--token", self.token,
        ] + (extra or [])
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                                     stderr=subprocess.DEVNULL)
        deadline = time.time() + 25
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(self.base + "/api/health", timeout=1) as r:
                    if json.load(r).get("ok"):
                        return self
            except Exception:
                pass
            time.sleep(0.1)
        raise RuntimeError("node did not become healthy")

    def stop(self):
        if self.proc is None:
            return
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        self.proc = None

    def req(self, method, path, body=None, raw=None, timeout=15):
        data = None
        headers = {}
        if raw is not None:
            data = raw.encode("utf-8") if isinstance(raw, str) else raw
            headers["Content-Type"] = "application/json"
        elif body is not None:
            data = json.dumps(body).encode("utf-8")
            headers["Content-Type"] = "application/json"
        if self.token:
            headers["X-Peeria-Token"] = self.token
        req = urllib.request.Request(self.base + path, data=data,
                                     method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw_resp = resp.read()
                return resp.status, json.loads(raw_resp or b"{}")
        except urllib.error.HTTPError as exc:
            raw_resp = exc.read()
            try:
                parsed = json.loads(raw_resp or b"{}")
            except Exception:
                parsed = {"error": raw_resp.decode(errors="replace")}
            return exc.code, parsed

    def get(self, path):
        return self.req("GET", path)

    def post(self, path, body=None):
        return self.req("POST", path, body=body)

    def state(self):
        status, data = self.get("/api/state")
        if status != 200:
            raise RuntimeError(f"state failed: {data}")
        return data


def wait_until(predicate, timeout=30, description="condition"):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(0.15)
    raise RuntimeError(f"timed out waiting for {description}: {last}")


def run_recovery(args, passphrase="", token=""):
    env = os.environ.copy()
    if passphrase:
        env["PEERIA_BACKUP_PASSPHRASE"] = passphrase
    if token:
        env["PEERIA_API_TOKEN"] = token
    proc = subprocess.run([sys.executable, str(RECOVERY_SCRIPT)] + args,
                          env=env, text=True, capture_output=True, timeout=60)
    return proc


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-recovery-test-"))
    owner = Node(p2ppd, root / "owner", "owner-token")
    peer = Node(p2ppd, root / "peer", "peer-token")
    restored = Node(p2ppd, root / "restored", "restored-token")
    restored2 = Node(p2ppd, root / "restored2", "restored2-token")
    restored_holder = Node(p2ppd, root / "restored-holder", "restored-holder-token")
    try:
        owner.start()
        peer.start()
        status, owner_state = owner.get("/api/state")
        status, peer_state = peer.get("/api/state")
        owner_pk = owner_state["identity_pk"]
        peer_pk = peer_state["identity_pk"]
        check(owner_pk != peer_pk, "owner and trusted peer are distinct identities")

        # Make each other trusted contacts and connect over P2P.
        check(owner.post("/api/contacts", {"pk": peer_pk, "name": "Trusted Peer"})[0] == 200,
              "owner adds trusted peer contact")
        check(peer.post("/api/contacts", {"pk": owner_pk, "name": "Owner"})[0] == 200,
              "peer adds owner contact")
        owner.post("/api/peers/connect", {"pk": peer_pk, "host": "127.0.0.1",
                                          "port": peer.tcp})
        peer.post("/api/peers/connect", {"pk": owner_pk, "host": "127.0.0.1",
                                         "port": owner.tcp})
        wait_until(lambda: int(owner.state().get("network", {}).get("peers", 0)) >= 1 and
                   int(peer.state().get("network", {}).get("peers", 0)) >= 1,
                   description="owner and peer connected")

        # Link a delegated device that will be simulated as lost/seized.
        status, pair = owner.post("/api/devices/pair/start", {})
        check(status == 200 and pair.get("code"), "owner creates device pairing session")
        device_pk, _enc_pk = _pair_helper.device_key_info(secrets.token_bytes(32))
        status, request = owner.post("/api/devices/pair/request", {
            "code": pair["code"], "device_pk": device_pk,
            "name": "Lost Phone", "kind": "mobile",
        })
        check(status == 200, "delegated device pairing request submitted")
        status, approved = owner.post("/api/devices/pair/approve", {
            "request_id": request["request_id"],
        })
        check(status == 200 and approved.get("device", {}).get("serial"),
              "owner approves delegated device")
        lost_serial = approved["device"]["serial"]
        old_root = owner.state()["root_pk"]
        status, dev_state = owner.get("/api/devices")
        old_revision = dev_state.get("devices", {}).get("directory_revision", 0)

        # Export and validate the versioned recovery bundle.
        passphrase = "correct horse recovery battery"
        status, exported = owner.post("/api/identity/recovery/export",
                                      {"passphrase": passphrase})
        check(status == 200 and exported.get("ok") and
              exported.get("bundle_format") == "peeria-recovery-bundle-v1",
              "owner exports versioned peeria-recovery-bundle-v1")
        bundle = exported.get("bundle", {})
        check(bundle.get("format") == "peeria-recovery-bundle-v1" and
              bundle.get("identity_id") == owner_pk and
              bundle.get("root_pk") == old_root and
              bundle.get("root_seq") == 0 and
              bundle.get("recovery_token", "").startswith(
                  "peeria-identity-recovery-v1.") and
              bundle.get("device_directory") and
              bundle.get("manifest_sig") and
              bundle.get("directory_sha256"),
              "recovery bundle contains encrypted seeds, chain, signed manifest and device directory")
        check(passphrase not in json.dumps(exported),
              "backup passphrase is never returned by the API")
        status, verify = owner.req("POST", "/api/identity/recovery/verify",
                                   raw=json.dumps(bundle))
        check(status == 200 and verify.get("valid") is True and
              verify.get("root_seq") == 0 and
              verify.get("identity_id") == owner_pk,
              "server verifies recovery bundle manifest, chain and device directory")
        tampered = dict(bundle)
        tampered["root_seq"] = 1
        status, bad_verify = owner.req("POST", "/api/identity/recovery/verify",
                                       raw=json.dumps(tampered))
        check(status == 400 and bad_verify.get("ok") is False,
              "tampered recovery bundle is rejected")

        bundle_path = root / "owner-recovery.json"
        bundle_path.write_text(json.dumps(bundle), encoding="utf-8")
        proc = run_recovery(["verify-bundle", "--bundle", str(bundle_path)],
                            passphrase=passphrase)
        check(proc.returncode == 0 and json.loads(proc.stdout).get("valid") is True,
              "standalone recovery script verifies bundle manifest and decrypts seeds")

        # Offline restore to a replacement primary data dir, then start it.
        proc = run_recovery(["restore-bundle", "--bundle", str(bundle_path),
                             "--data-dir", str(restored.data_dir)],
                            passphrase=passphrase)
        check(proc.returncode == 0 and json.loads(proc.stdout).get("restored") is True,
              "recovery script restores primary data directory from bundle")
        restored.start()
        check(restored.state()["identity_pk"] == owner_pk and
              restored.state()["root_pk"] == old_root,
              "restored primary keeps the same identity_id and root key")

        # Share encrypted backup with trusted peer.
        status, shared = owner.post("/api/identity/backup/share", {
            "peer": peer_pk, "passphrase": passphrase,
        })
        shared_bundle_id = shared.get("bundle_id", "")
        check(status == 200 and shared.get("ok") and
              shared.get("shared_with") == peer_pk and
              len(shared_bundle_id) == 64 and
              shared.get("encrypted") is True,
              "owner shares encrypted recovery bundle with trusted peer")
        check(passphrase not in json.dumps(shared),
              "share response does not contain passphrase")
        status, shares = owner.get("/api/identity/backup/shares")
        share_rows = shares.get("shares", [])
        check(any(r.get("peer_pk") == peer_pk and
                  r.get("bundle_id") == shared_bundle_id
                  for r in share_rows),
              "owner records trusted backup holder without encryption secrets")
        status, received = wait_until(
            lambda: (lambda r: r if r[1].get("backups") else None)(peer.get("/api/identity/backup/received")),
            description="trusted peer receives backup share")
        rows = received.get("backups", [])
        shared_row = next((r for r in rows
                           if r.get("bundle_id") == shared_bundle_id and
                           r.get("from_peer") == owner_pk and
                           r.get("bundle", {}).get("recovery_token", "").startswith(
                               "peeria-identity-recovery-v1.")), None)
        check(shared_row is not None,
              "trusted peer stores encrypted recovery bundle without decrypting it")
        check(passphrase not in json.dumps(received),
              "received backup share contains no plaintext passphrase")
        received_bundle_path = root / "received-share.json"
        received_bundle_path.write_text(json.dumps(shared_row["bundle"]),
                                        encoding="utf-8")
        proc = run_recovery(["verify-bundle", "--bundle", str(received_bundle_path)],
                            passphrase=passphrase)
        check(proc.returncode == 0 and json.loads(proc.stdout).get("valid") is True,
              "shared encrypted bundle can be verified/decrypted only with passphrase")
        fetched_bundle_path = root / "fetched-from-holder.json"
        proc = run_recovery(["fetch-shared", "--node-url", peer.base,
                             "--owner", owner_pk,
                             "--output", str(fetched_bundle_path)],
                            token=peer.token)
        check(proc.returncode == 0 and
              json.loads(proc.stdout).get("bundle_id") == shared_bundle_id,
              "owner can retrieve encrypted backup ciphertext from trusted holder")
        proc = run_recovery(["restore-bundle", "--bundle", str(fetched_bundle_path),
                             "--data-dir", str(restored_holder.data_dir)],
                            passphrase=passphrase)
        check(proc.returncode == 0, "fetched holder backup restores offline")
        restored_holder.start()
        check(restored_holder.state()["identity_pk"] == owner_pk and
              restored_holder.state()["root_pk"] == old_root,
              "restored primary from holder backup keeps owner identity and root")

        # Peer reports loss/compromise of its device; owner gets a signed alert.
        status, notified = peer.post("/api/identity/backup/notify-compromise", {
            "owner": owner_pk, "bundle_id": shared_bundle_id,
            "reason": "trusted-peer-device-seized",
        })
        check(status == 200 and notified.get("ok") and
              notified.get("notified") == owner_pk,
              "trusted peer sends signed backup-compromise notification")
        status, alerts = wait_until(
            lambda: (lambda r: r if r[1].get("alerts") else None)(owner.get("/api/identity/backup/alerts")),
            description="owner receives backup compromise alert")
        alert_rows = alerts.get("alerts", [])
        alert = next((a for a in alert_rows if a.get("peer_pk") == peer_pk), None)
        check(alert is not None and
              alert.get("bundle_id") == shared_bundle_id and
              alert.get("reason") == "trusted-peer-device-seized" and
              alert.get("acknowledged") is False and
              alerts.get("unacknowledged", 0) >= 1,
              "owner stores unacknowledged backup compromise alert from trusted peer")
        status, activity = owner.get("/api/activity")
        check(any("Backup compromise reported" in str(a.get("text", ""))
                  for a in activity.get("activity", [])),
              "owner activity log records backup compromise warning")

        # Owner initiates emergency revocation + immediate root rotation.
        status, rotated = owner.post("/api/devices/emergency-rotate", {
            "serial": lost_serial, "reason": "owner-device-lost",
        })
        check(status == 200 and rotated.get("ok") and
              rotated.get("emergency") is True and
              rotated.get("revoked") is True and
              rotated.get("lost_serial") == lost_serial and
              rotated.get("alerts_acknowledged", 0) >= 1,
              "owner completes emergency lose-device revocation and rotation")
        rotation = rotated.get("rotation", {})
        new_root = rotation.get("root_pk")
        new_chain = rotation.get("root_chain", [])
        check(new_root and new_root != old_root and len(new_chain) >= 1 and
              rotation.get("identity_pk") == owner_pk,
              "emergency rotation immediately advances the root key generation")
        status, root_status = owner.get("/api/identity/root")
        check(root_status.get("root_pk") == new_root and
              len(root_status.get("root_chain", [])) == len(new_chain),
              "persisted identity root status reflects emergency rotation")
        status, devs = owner.get("/api/devices")
        serials = [d.get("serial") for d in devs.get("devices", {}).get("devices", [])]
        check(lost_serial not in serials and
              devs.get("devices", {}).get("directory_revision", 0) > old_revision,
              "lost device is removed from active directory and revision advances")
        status, alerts_after = owner.get("/api/identity/backup/alerts")
        check(all(a.get("acknowledged") for a in alerts_after.get("alerts", [])),
              "emergency rotation acknowledges outstanding compromise alerts")

        # Fresh recovery bundle after rotation restores the rotated identity.
        status, exported2 = owner.post("/api/identity/recovery/export",
                                       {"passphrase": passphrase})
        bundle2 = exported2.get("bundle", {})
        check(status == 200 and bundle2.get("root_pk") == new_root and
              bundle2.get("root_seq") == len(new_chain),
              "new recovery bundle captures rotated root generation")
        bundle2_path = root / "owner-recovery-rotated.json"
        bundle2_path.write_text(json.dumps(bundle2), encoding="utf-8")
        proc = run_recovery(["restore-bundle", "--bundle", str(bundle2_path),
                             "--data-dir", str(restored2.data_dir)],
                            passphrase=passphrase)
        check(proc.returncode == 0, "rotated recovery bundle restores cleanly")
        restored2.start()
        check(restored2.state()["identity_pk"] == owner_pk and
              restored2.state()["root_pk"] == new_root and
              len(restored2.state().get("root_chain", [])) >= len(new_chain),
              "replacement primary after rotation restores same identity and new root")

        # Server-loss/compromise path: restore a primary from backup and rotate
        # the root generation without a lost delegated serial.
        status, server_rotated = restored.post("/api/devices/emergency-rotate", {
            "reason": "server-lost-or-compromised",
        })
        check(status == 200 and server_rotated.get("ok") and
              server_rotated.get("emergency") is True and
              server_rotated.get("revoked") is False and
              server_rotated.get("rotation", {}).get("root_pk") != old_root and
              server_rotated.get("rotation", {}).get("identity_pk") == owner_pk,
              "replacement server can immediately rotate root after server loss without a lost serial")
        status, server_root = restored.get("/api/identity/root")
        check(status == 200 and server_root.get("root_pk") ==
              server_rotated.get("rotation", {}).get("root_pk") and
              len(server_root.get("root_chain", [])) ==
              len(server_rotated.get("rotation", {}).get("root_chain", [])),
              "server-loss emergency rotation persists new root chain")

        # Bundle helper errors on wrong passphrase without echoing it.
        wrong = "wrong-passphrase-should-not-leak"
        proc = run_recovery(["verify-bundle", "--bundle", str(bundle_path)],
                            passphrase=wrong)
        check(proc.returncode != 0 and wrong not in proc.stdout + proc.stderr,
              "wrong backup passphrase is rejected without echoing the secret")

        print("test_recovery_workflow: all checks passed")
        return 0
    finally:
        for node in (restored_holder, restored2, restored, peer, owner):
            node.stop()


if __name__ == "__main__":
    sys.exit(main())
