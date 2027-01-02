#!/usr/bin/env python3
"""Integration checks for recovery bundles, trusted-peer backup sharing,
compromise alerts and emergency identity rotation."""

from __future__ import annotations

import importlib.util
import json
import os
import secrets
import shutil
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
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"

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


def run_recovery(args, passphrase="", token="", extra_env=None):
    env = os.environ.copy()
    if passphrase:
        env["PEERIA_BACKUP_PASSPHRASE"] = passphrase
    if token:
        env["PEERIA_API_TOKEN"] = token
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run([sys.executable, str(RECOVERY_SCRIPT)] + args,
                          env=env, text=True, capture_output=True, timeout=60)
    return proc


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-recovery-test-"))
    owner = Node(p2ppd, root / "owner", "owner-token")
    owner_seed_key = root / "owner-seed.key"
    owner_seed_key.write_bytes(secrets.token_bytes(32))
    os.chmod(owner_seed_key, 0o600)
    peer = Node(p2ppd, root / "peer", "peer-token")
    restored = Node(p2ppd, root / "restored", "restored-token")
    restored2 = Node(p2ppd, root / "restored2", "restored2-token")
    restored_holder = Node(p2ppd, root / "restored-holder", "restored-holder-token")
    fallback = Node(p2ppd, root / "fallback-device", "fallback-token")
    promoted = Node(p2ppd, root / "promoted-device", "promoted-token")
    vault = Node(p2ppd, root / "vault", "vault-token")
    latevault = Node(p2ppd, root / "latevault", "latevault-token")
    vault_restored = Node(p2ppd, root / "vault-restored", "vault-restored-token")
    state_restored = Node(p2ppd, root / "state-restored", "state-restored-token")
    auto_owner = Node(p2ppd, root / "auto-owner", "auto-owner-token")
    auto_holder = Node(p2ppd, root / "auto-holder", "auto-holder-token")
    try:
        owner.start(extra=["--seed-key-file", str(owner_seed_key)])
        peer.start()
        status, owner_state = owner.get("/api/state")
        status, peer_state = peer.get("/api/state")
        owner_pk = owner_state["identity_pk"]
        peer_pk = peer_state["identity_pk"]
        check(owner_pk != peer_pk, "owner and trusted peer are distinct identities")
        check(owner_state.get("seed_at_rest") is True and
              (owner.data_dir / "identity.seed.enc").is_file() and
              (owner.data_dir / "root.seed.enc").is_file() and
              not (owner.data_dir / "identity.seed").exists() and
              not (owner.data_dir / "root.seed").exists() and
              (os.stat(owner.data_dir / "identity.seed.enc").st_mode & 0o777) == 0o600,
              "owner node keeps identity/root seeds encrypted at rest during recovery workflows")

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

        # Offsite backup vault in a separate threat domain: configure replica
        # targets via the helper (vault tokens stay in env/storage only), let
        # the primary automatically replicate the encrypted bundle, and fetch
        # it back for offline restore. A second vault is initially down to
        # exercise scheduled retry after connectivity returns.
        vault.start()
        proc = run_recovery([
            "add-replica", "--node-url", owner.base,
            "--backup-url", vault.base, "--label", "Offsite Vault",
        ], token=owner.token, extra_env={"PEERIA_BACKUP_VAULT_TOKEN": vault.token})
        check(proc.returncode == 0 and
              json.loads(proc.stdout).get("target", {}).get("url") == vault.base and
              vault.token not in proc.stdout + proc.stderr,
              "owner configures offsite backup vault target without echoing vault token")
        proc = run_recovery([
            "add-replica", "--node-url", owner.base,
            "--backup-url", latevault.base, "--label", "Late Vault",
        ], token=owner.token, extra_env={"PEERIA_BACKUP_VAULT_TOKEN": latevault.token})
        check(proc.returncode == 0, "owner configures second vault target")
        proc = run_recovery(["list-replicas", "--node-url", owner.base],
                            token=owner.token)
        replicas = json.loads(proc.stdout) if proc.returncode == 0 else {}
        replica_rows = replicas.get("targets", [])
        latest_replica_bundle_id = replicas.get("latest_bundle_id", "")
        check(proc.returncode == 0 and len(replica_rows) == 2 and
              all("token" not in r for r in replica_rows) and
              vault.token not in proc.stdout and latevault.token not in proc.stdout and
              len(latest_replica_bundle_id) == 64,
              "replica target listing reports state without secret tokens")
        status, target_state = owner.get("/api/identity/backup/replicas")
        check(status == 200 and
              all("token" not in r for r in target_state.get("targets", [])),
              "replica API never exposes vault tokens")
        status, vault_rx = wait_until(
            lambda: (lambda r: r if any(
                b.get("bundle_id") == latest_replica_bundle_id
                for b in r[1].get("backups", [])) else None)(
                    vault.get(f"/api/backup/vault/backups?owner={owner_pk}")),
            timeout=30, description="primary replicates encrypted bundle to backup vault")
        vault_row = next(b for b in vault_rx["backups"]
                         if b.get("bundle_id") == latest_replica_bundle_id)
        check(vault_row.get("owner_identity") == owner_pk and
              vault_row.get("bundle", {}).get("format") == "peeria-recovery-bundle-v1" and
              vault_row.get("bundle", {}).get("recovery_token", "").startswith(
                  "peeria-identity-recovery-v1.") and
              passphrase not in json.dumps(vault_rx),
              "offsite vault stores encrypted bundle ciphertext only")
        status, activity = owner.get("/api/activity")
        check(any("Replicated encrypted recovery bundle to backup server" in
                  str(a.get("text", "")) for a in activity.get("activity", [])) and
              vault.token not in json.dumps(activity) and
              latevault.token not in json.dumps(activity),
              "owner activity records replication without vault tokens")
        fetched_vault_path = root / "fetched-from-vault.json"
        proc = run_recovery(["fetch-vault", "--node-url", vault.base,
                             "--owner", owner_pk,
                             "--output", str(fetched_vault_path)],
                            token=vault.token)
        check(proc.returncode == 0 and
              json.loads(proc.stdout).get("bundle_id") == latest_replica_bundle_id,
              "owner can fetch encrypted recovery bundle from offsite vault")
        proc = run_recovery(["restore-bundle", "--bundle", str(fetched_vault_path),
                             "--data-dir", str(vault_restored.data_dir)],
                            passphrase=passphrase)
        check(proc.returncode == 0, "fetched offsite vault backup restores offline")
        vault_restored.start()
        check(vault_restored.state()["identity_pk"] == owner_pk and
              vault_restored.state()["root_pk"] == old_root,
              "offsite-vault restore keeps owner identity and root key")
        vault_restored.stop()

        # The second vault was down: the target records an error and retries
        # automatically once the vault comes online.
        wait_until(lambda: any(
            t.get("label") == "Late Vault" and t.get("last_error") and
            not t.get("last_bundle_id")
            for t in owner.get("/api/identity/backup/replicas")[1].get("targets", [])),
            timeout=20, description="failed replication attempt recorded")
        latevault.start()
        wait_until(lambda: any(
            b.get("bundle_id") == latest_replica_bundle_id
            for b in latevault.get(f"/api/backup/vault/backups?owner={owner_pk}")[1].get("backups", [])),
            timeout=30, description="scheduled replication retry reaches late vault")
        check(True, "scheduled replication retries after backup vault recovers")

        # Operational state snapshot: contacts/profile/messages/read state and
        # catalog feed/collections/pins are encrypted with the user passphrase,
        # cached and automatically replicated to offsite vaults, then imported
        # into a replacement primary restored from the identity bundle.
        check(owner.post("/api/profile", {
            "name": "Vault State Profile", "publish": False})[0] == 200,
            "owner sets profile name for state snapshot")
        check(owner.post("/api/messages", {
            "peer": peer_pk, "text": "vault state message"})[0] == 200,
            "owner stores message for state snapshot")
        check(owner.post("/api/messages/read", {"peer": peer_pk})[0] == 200,
            "owner stores read state for state snapshot")
        asset = root / "vault-state-asset.bin"
        asset.write_bytes(bytes((i * 29 + 7) % 256 for i in range(120 * 1024)))
        status, state_collection = owner.post("/api/catalog/collections/local", {
            "title": "Vault State Collection",
            "files": [{"path": str(asset),
                       "collection_path": "media/vault-state-asset.bin",
                       "mime": "application/octet-stream", "kind": "file"}],
        })
        state_collection_id = state_collection.get("id", "")
        check(status == 200 and state_collection_id,
              "owner creates catalog collection for state snapshot")
        check(owner.post(f"/api/catalog/collections/{state_collection_id}/pin",
                         {"pinned": True})[0] == 200,
              "owner pins collection for state snapshot")
        check(owner.post("/api/catalog/posts", {
            "text": "vault state catalog post"})[0] == 200,
            "owner publishes catalog post for state snapshot")
        state_snapshot_path = root / "state-snapshot.json"
        proc = run_recovery(["export-state", "--node-url", owner.base,
                             "--output", str(state_snapshot_path)],
                            passphrase=passphrase, token=owner.token)
        state_export = json.loads(proc.stdout) if proc.returncode == 0 else {}
        state_snapshot_id = state_export.get("snapshot_id", "")
        check(proc.returncode == 0 and len(state_snapshot_id) == 64 and
              state_snapshot_path.is_file() and
              (os.stat(state_snapshot_path).st_mode & 0o777) == 0o600 and
              passphrase not in proc.stdout + proc.stderr,
              "owner exports encrypted operational state snapshot mode 0600")
        proc = run_recovery(["verify-state", "--node-url", owner.base,
                             "--snapshot", str(state_snapshot_path)],
                            token=owner.token)
        check(proc.returncode == 0 and
              json.loads(proc.stdout).get("valid") is True and
              json.loads(proc.stdout).get("identity_id") == owner_pk,
              "server verifies state snapshot manifest, directory and root chain")
        status, vault_states = wait_until(
            lambda: (lambda r: r if any(
                row.get("snapshot_id") == state_snapshot_id
                for row in r[1].get("snapshots", [])) else None)(
                    vault.get(f"/api/backup/vault/states?owner={owner_pk}")),
            timeout=30, description="primary replicates encrypted state snapshot to vault")
        state_rows = vault_states.get("snapshots", [])
        state_row = next(r for r in state_rows
                         if r.get("snapshot_id") == state_snapshot_id)
        state_vault_dump = json.dumps(vault_states)
        check(state_row.get("snapshot", {}).get("format") ==
              "peeria-state-snapshot-v1" and
              state_row.get("snapshot", {}).get("ciphertext_token", "").startswith(
                  "peeria-state-snapshot-v1.") and
              passphrase not in state_vault_dump and
              "Vault State Profile" not in state_vault_dump and
              "Trusted Peer" not in state_vault_dump and
              "vault state message" not in state_vault_dump,
              "backup vault stores state snapshot ciphertext without plaintext secrets")
        status, replica_state = owner.get("/api/identity/backup/replicas")
        check(any(t.get("label") == "Offsite Vault" and
                  t.get("last_snapshot_id") == state_snapshot_id and
                  not t.get("last_state_error")
                  for t in replica_state.get("targets", [])) and
              replica_state.get("latest_state_snapshot_id") == state_snapshot_id,
              "replica target records replicated state snapshot metadata")
        fetched_state_path = root / "fetched-vault-state.json"
        proc = run_recovery(["fetch-vault-state", "--node-url", vault.base,
                             "--owner", owner_pk,
                             "--output", str(fetched_state_path)],
                            token=vault.token)
        check(proc.returncode == 0 and
              json.loads(proc.stdout).get("snapshot_id") == state_snapshot_id,
              "owner fetches encrypted state snapshot from offsite vault")
        proc = run_recovery(["restore-bundle", "--bundle", str(bundle_path),
                             "--data-dir", str(state_restored.data_dir)],
                            passphrase=passphrase)
        check(proc.returncode == 0,
              "replacement primary identity restored from identity bundle")
        state_restored.start()
        proc = run_recovery(["import-state", "--node-url", state_restored.base,
                             "--snapshot", str(fetched_state_path)],
                            passphrase=passphrase, token=state_restored.token)
        imported = json.loads(proc.stdout) if proc.returncode == 0 else {}
        check(proc.returncode == 0 and imported.get("imported") is True and
              imported.get("identity_id") == owner_pk and
              imported.get("contacts", 0) >= 1 and
              imported.get("messages", 0) >= 1 and
              (imported.get("catalog_segments", 0) +
               imported.get("catalog_pending", 0)) >= 1 and
              imported.get("catalog_collections", 0) >= 1,
              "state snapshot imports contacts, messages and catalog metadata")
        def restored_feed_ready():
            _, feed = state_restored.get("/api/catalog/feed?limit=20")
            return feed if any(e.get("text") == "vault state catalog post"
                               for e in feed.get("entries", [])) else None
        try:
            restored_feed = wait_until(restored_feed_ready, timeout=15,
                                       description="restored catalog feed entry flushes")
        except RuntimeError:
            restored_feed = state_restored.get("/api/catalog/feed?limit=20")[1]
        restored_state = state_restored.state()
        _, restored_contacts = state_restored.get("/api/contacts")
        _, restored_pins = state_restored.get("/api/catalog/pins")
        check(restored_state.get("profile_name") == "Vault State Profile" and
              any(c.get("pk") == peer_pk and c.get("name") == "Trusted Peer"
                  for c in restored_contacts.get("contacts", [])) and
              any(m.get("text") == "vault state message" and m.get("peer") == peer_pk
                  for m in restored_state.get("messages", [])) and
              int(restored_state.get("read_state", {}).get(peer_pk, 0)) > 0 and
              any(e.get("text") == "vault state catalog post"
                  for e in restored_feed.get("entries", [])) and
              state_collection_id in (restored_pins.get("pins") or []),
              "replacement primary restores profile/contact/message/read state and catalog feed/pins")
        wrong_state_pass = "wrong-state-passphrase-do-not-leak"
        proc = run_recovery(["import-state", "--node-url", state_restored.base,
                             "--snapshot", str(fetched_state_path)],
                            passphrase=wrong_state_pass, token=state_restored.token)
        check(proc.returncode != 0 and
              wrong_state_pass not in proc.stdout + proc.stderr,
              "wrong state snapshot passphrase is rejected without echoing it")
        state_restored.stop()

        # Own-device recovery share: pair a real delegated device, let it
        # connect, and verify the primary automatically delivers an encrypted
        # share sealed to that device; then promote it offline to device-held
        # primary (server-loss fallback) under the same identity.
        env = os.environ.copy()
        env["PEERIA_API_TOKEN"] = owner.token
        pair_proc = subprocess.run([
            sys.executable, str(PAIR_SCRIPT), "pair",
            "--node-url", owner.base, "--data-dir", str(fallback.data_dir),
            "--name", "Fallback Laptop", "--kind", "desktop",
            "--wait-timeout", "30", "--poll-interval", "0.05",
        ], env=env, text=True, capture_output=True, timeout=60)
        check(pair_proc.returncode == 0 and
              (fallback.data_dir / "device.seed").is_file() and
              not (fallback.data_dir / "identity.seed").exists(),
              "fallback test device pairs as a delegated same-identity device")
        fallback_meta = json.loads(
            (fallback.data_dir / "device_cert.json").read_text(encoding="utf-8"))
        fallback_device_pk = fallback_meta.get("device_pk", "")
        status, exported_share = owner.post(
            "/api/identity/recovery/device-share",
            {"device_pk": fallback_device_pk})
        check(status == 200 and exported_share.get("ok") and
              exported_share.get("share", {}).get("format") ==
              "peeria-own-device-share-v1" and
              exported_share.get("share", {}).get("recipient_device_pk") ==
              fallback_device_pk,
              "primary exports an own-device recovery share sealed to a linked device")
        share_path = root / "exported-own-share.json"
        proc = run_recovery(["export-device-share", "--node-url", owner.base,
                             "--device-pk", fallback_device_pk,
                             "--output", str(share_path)],
                            token=owner.token)
        check(proc.returncode == 0 and share_path.is_file() and
              json.loads(proc.stdout).get("recipient_device_pk") == fallback_device_pk,
              "recovery helper exports own-device share over the API")
        fallback.start()
        status, _ = fallback.post("/api/peers/connect", {
            "pk": owner_pk, "host": "127.0.0.1", "port": owner.tcp})
        check(status == 200, "delegated fallback device connects to primary")
        share_file = fallback.data_dir / "own_recovery_share.json"
        wait_until(lambda: share_file.is_file() and
                   json.loads(share_file.read_text(encoding="utf-8")).get("format") ==
                   "peeria-own-device-share-v1",
                   description="delegated device receives own recovery share over P2P")
        received_share = json.loads(share_file.read_text(encoding="utf-8"))
        check(received_share.get("recipient_device_pk") == fallback_device_pk and
              received_share.get("identity_id") == owner_pk and
              received_share.get("recovery_ciphertext") and
              (os.stat(share_file).st_mode & 0o777) == 0o600,
              "delegated device stores its own recovery share ciphertext mode 0600")
        fallback.stop()

        # Simulate restoring the device-held primary on a copy of the linked
        # device's state after the dedicated server is lost.
        shutil.copytree(fallback.data_dir, promoted.data_dir)
        proc = run_recovery(["promote-device", "--data-dir", str(promoted.data_dir)])
        promoted_out = json.loads(proc.stdout) if proc.returncode == 0 else {}
        check(proc.returncode == 0 and promoted_out.get("promoted") is True and
              promoted_out.get("identity_id") == owner_pk and
              promoted_out.get("root_pk") == old_root and
              (promoted.data_dir / "identity.seed").is_file() and
              (promoted.data_dir / "root.seed").is_file() and
              not (promoted.data_dir / "device.seed").exists() and
              (promoted.data_dir / "device.seed.pre-promote.bak").is_file() and
              (os.stat(promoted.data_dir / "identity.seed").st_mode & 0o777) == 0o600,
              "own-device share promotes a delegated device to device-held primary with same identity")
        promoted.start()
        promoted_state = promoted.state()
        check(promoted_state.get("delegated_device") is False and
              promoted_state.get("identity_pk") == owner_pk and
              promoted_state.get("root_pk") == old_root and
              promoted_state.get("device_pk") == owner_pk and
              promoted.get("/api/devices")[1].get("devices", {}).get("can_manage") is True,
              "promoted device continues as primary holding the same identity/root")
        status, fallback_rotated = promoted.post("/api/devices/emergency-rotate", {
            "reason": "server-lost-device-held-fallback",
        })
        fallback_root = fallback_rotated.get("rotation", {}).get("root_pk")
        check(status == 200 and fallback_rotated.get("ok") and
              fallback_rotated.get("emergency") is True and
              fallback_rotated.get("revoked") is False and
              fallback_root and fallback_root != old_root and
              fallback_rotated.get("rotation", {}).get("identity_pk") == owner_pk and
              promoted.state().get("root_pk") == fallback_root,
              "promoted fallback primary immediately rotates root to retire lost server root")
        promoted.stop()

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
        wait_until(lambda: any(
            b.get("bundle_id") == bundle2.get("bundle_id")
            for b in vault.get(f"/api/backup/vault/backups?owner={owner_pk}")[1].get("backups", [])),
            timeout=30, description="rotated bundle replicates to backup vault")
        fetched_rotated = root / "fetched-rotated-vault.json"
        proc = run_recovery(["fetch-vault", "--node-url", vault.base,
                             "--owner", owner_pk,
                             "--output", str(fetched_rotated)],
                            token=vault.token)
        fetched_rotated_obj = (json.loads(fetched_rotated.read_text(encoding="utf-8"))
                               if fetched_rotated.is_file() else {})
        check(proc.returncode == 0 and
              fetched_rotated_obj.get("bundle_id") == bundle2.get("bundle_id") and
              fetched_rotated_obj.get("root_pk") == new_root and
              fetched_rotated_obj.get("root_seq") == len(new_chain),
              "fetch-vault selects the newest rotated root generation")
        wait_until(lambda: any(
            b.get("bundle_id") == bundle2.get("bundle_id")
            for b in latevault.get(f"/api/backup/vault/backups?owner={owner_pk}")[1].get("backups", [])),
            timeout=30, description="rotated bundle replicates to late vault")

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

        # Automatic emergency rotation: opt-in setting triggers immediate
        # root rotation when a trusted backup holder reports compromise.
        auto_owner.start()
        auto_holder.start()
        auto_owner_pk = auto_owner.state()["identity_pk"]
        auto_holder_pk = auto_holder.state()["identity_pk"]
        auto_old_root = auto_owner.state()["root_pk"]
        check(auto_owner.state().get("auto_rotate_on_compromise") is False,
              "automatic rotation on compromise is off by default")
        status, _ = auto_owner.post("/api/settings", {
            "auto_rotate_on_compromise": True,
        })
        check(status == 200 and
              auto_owner.state().get("auto_rotate_on_compromise") is True,
              "owner enables automatic emergency rotation on compromise")
        auto_owner.post("/api/contacts", {"pk": auto_holder_pk, "name": "Auto Holder"})
        auto_holder.post("/api/contacts", {"pk": auto_owner_pk, "name": "Auto Owner"})
        auto_owner.post("/api/peers/connect", {"pk": auto_holder_pk,
                                              "host": "127.0.0.1", "port": auto_holder.tcp})
        auto_holder.post("/api/peers/connect", {"pk": auto_owner_pk,
                                               "host": "127.0.0.1", "port": auto_owner.tcp})
        wait_until(lambda: int(auto_owner.state().get("network", {}).get("peers", 0)) >= 1 and
                   int(auto_holder.state().get("network", {}).get("peers", 0)) >= 1,
                   description="auto-rotation test peers connected")
        status, auto_shared = auto_owner.post("/api/identity/backup/share", {
            "peer": auto_holder_pk, "passphrase": passphrase,
        })
        auto_bundle_id = auto_shared.get("bundle_id", "")
        wait_until(lambda: any(
            r.get("bundle_id") == auto_bundle_id
            for r in auto_holder.get("/api/identity/backup/received")[1].get("backups", [])),
            description="auto-rotation holder receives backup share")
        status, notified = auto_holder.post("/api/identity/backup/notify-compromise", {
            "owner": auto_owner_pk, "bundle_id": auto_bundle_id,
            "reason": "holder-device-seized-auto-rotate",
        })
        check(status == 200 and notified.get("ok"),
              "holder sends signed compromise notification for auto-rotation")
        wait_until(lambda: auto_owner.state().get("root_pk") != auto_old_root,
                   timeout=20, description="automatic emergency root rotation")
        auto_state = auto_owner.state()
        status, auto_root = auto_owner.get("/api/identity/root")
        check(auto_state["root_pk"] != auto_old_root and
              auto_root.get("root_pk") == auto_state["root_pk"] and
              len(auto_state.get("root_chain", [])) >= 1 and
              auto_state["identity_pk"] == auto_owner_pk,
              "signed compromise alert automatically rotates root under the same identity")
        status, auto_alerts = auto_owner.get("/api/identity/backup/alerts")
        check(all(a.get("acknowledged") for a in auto_alerts.get("alerts", [])) and
              auto_alerts.get("alerts"),
              "automatic rotation acknowledges the compromise alert")
        status, auto_activity = auto_owner.get("/api/activity")
        check(any("Automatic emergency rotation completed" in str(a.get("text", ""))
                  for a in auto_activity.get("activity", [])),
              "owner activity records automatic emergency rotation")
        auto_holder.stop()
        auto_owner.stop()

        # Bundle helper errors on wrong passphrase without echoing it.
        wrong = "wrong-passphrase-should-not-leak"
        proc = run_recovery(["verify-bundle", "--bundle", str(bundle_path)],
                            passphrase=wrong)
        check(proc.returncode != 0 and wrong not in proc.stdout + proc.stderr,
              "wrong backup passphrase is rejected without echoing the secret")

        print("test_recovery_workflow: all checks passed")
        return 0
    finally:
        for node in (state_restored, auto_holder, auto_owner, vault_restored,
                     latevault, vault, promoted, fallback, restored_holder,
                     restored2, restored, peer, owner):
            node.stop()


if __name__ == "__main__":
    sys.exit(main())
