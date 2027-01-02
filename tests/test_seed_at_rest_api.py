#!/usr/bin/env python3
"""Integration checks for optional Peeria Node seed-at-rest encryption."""

from __future__ import annotations

import json
import os
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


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


def write_private(path: Path, data: bytes):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    os.chmod(path, 0o600)


class TestNode:
    def __init__(self, root: Path, name: str, p2ppd: str, token: str):
        self.p2ppd = p2ppd
        self.data_dir = root / name
        self.token = token
        self.http = free_port()
        self.tcp = free_port()
        self.udp = free_port(socket.SOCK_DGRAM)
        self.proc = None
        self.log_path = root / f"{name}.log"
        self.log = None

    @property
    def base(self):
        return f"http://127.0.0.1:{self.http}"

    def command(self, extra=None):
        return [
            self.p2ppd, "--data-dir", str(self.data_dir),
            "--http-bind", "127.0.0.1", "--http-port", str(self.http),
            "--listen-port", str(self.tcp), "--dht-port", str(self.udp),
            "--no-lan-discovery", "--no-upnp", "--log-level", "warn",
            "--token", self.token,
        ] + list(extra or [])

    def start(self, extra=None, env=None, config_text=None):
        self.data_dir.mkdir(parents=True, exist_ok=True)
        args = list(extra or [])
        if config_text is not None:
            path = self.data_dir / "node.conf"
            path.write_text(config_text, encoding="utf-8")
            os.chmod(path, 0o600)
            args.extend(["--config", str(path)])
        proc_env = os.environ.copy()
        proc_env.update(env or {})
        self.log = open(self.log_path, "ab")
        self.proc = subprocess.Popen(self.command(args), env=proc_env,
                                     stdout=self.log, stderr=subprocess.STDOUT)
        deadline = time.time() + 25
        while time.time() < deadline:
            if self.proc.poll() is not None:
                self.log.flush()
                detail = self.log_path.read_text(errors="replace")[-800:]
                raise RuntimeError(f"node exited early ({self.proc.returncode}): {detail}")
            try:
                with urllib.request.urlopen(self.base + "/api/health",
                                            timeout=1) as resp:
                    if json.load(resp).get("ok"):
                        return self
            except Exception:
                pass
            time.sleep(0.1)
        raise RuntimeError("node did not become healthy")

    def stop(self):
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait(timeout=5)
            self.proc = None
        if self.log is not None:
            self.log.close()
            self.log = None

    def request(self, method, path, body=None, timeout=15):
        data = None
        headers = {"X-Peeria-Token": self.token}
        if body is not None:
            data = json.dumps(body).encode("utf-8")
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(self.base + path, data=data,
                                     method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw = resp.read()
                return resp.status, json.loads(raw or b"{}")
        except urllib.error.HTTPError as exc:
            raw = exc.read()
            try:
                parsed = json.loads(raw or b"{}")
            except Exception:
                parsed = {"error": raw.decode(errors="replace")}
            return exc.code, parsed

    def get(self, path):
        return self.request("GET", path)

    def post(self, path, body=None):
        return self.request("POST", path, body or {})

    def state(self):
        status, data = self.get("/api/state")
        if status != 200:
            raise RuntimeError(f"state failed: {data}")
        return data

    def expect_start_failure(self, extra=None, env=None, config_text=None,
                             timeout=15):
        self.data_dir.mkdir(parents=True, exist_ok=True)
        args = list(extra or [])
        if config_text is not None:
            path = self.data_dir / "node.conf"
            path.write_text(config_text, encoding="utf-8")
            args.extend(["--config", str(path)])
        proc_env = os.environ.copy()
        proc_env.update(env or {})
        try:
            proc = subprocess.run(self.command(args), env=proc_env, text=True,
                                  capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired as exc:
            raise RuntimeError("node unexpectedly kept running") from exc
        return proc.returncode, proc.stdout + proc.stderr


def has_private_mode(path: Path):
    return (os.stat(path).st_mode & 0o777) == 0o600


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_seed_at_rest_api.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-seed-rest-test-"))
    key_path = root / "seed.key"
    wrong_key_path = root / "wrong.key"
    write_private(key_path, secrets.token_bytes(32))
    write_private(wrong_key_path, secrets.token_bytes(32))

    node = TestNode(root, "node", p2ppd, "seed-token")
    migrated = TestNode(root, "migrated", p2ppd, "migrated-token")
    env_node = TestNode(root, "env-node", p2ppd, "env-token")
    bad_nodes = []
    try:
        help_proc = subprocess.run([p2ppd, "--help"], text=True,
                                   capture_output=True, timeout=15)
        check(help_proc.returncode == 0 and "--seed-key-file" in help_proc.stdout,
              "p2ppd help documents --seed-key-file")

        # CLI key file, encrypted seed files, recovery export, root rotation
        # and restart continuity.
        node.start(extra=["--seed-key-file", str(key_path)])
        initial = node.state()
        identity_pk = initial.get("identity_pk", "")
        old_root = initial.get("root_pk", "")
        check(initial.get("seed_at_rest") is True and len(identity_pk) == 64,
              "node reports seed-at-rest enabled with a root identity")
        for name in ("identity.seed.enc", "root.seed.enc"):
            enc = node.data_dir / name
            check(enc.is_file() and has_private_mode(enc) and
                  enc.stat().st_size == 76,
                  f"{name} stores encrypted seed mode 0600")
        check(not (node.data_dir / "identity.seed").exists() and
              not (node.data_dir / "root.seed").exists(),
              "plaintext identity/root seed files are removed after migration")

        status, exported = node.post("/api/identity/recovery/export",
                                     {"passphrase": "seed rest recovery pass"})
        check(status == 200 and exported.get("ok") and
              exported.get("bundle_format") == "peeria-recovery-bundle-v1" and
              exported.get("bundle", {}).get("recovery_token", "").startswith(
                  "peeria-identity-recovery-v1."),
              "recovery bundle export works while seeds are encrypted")
        check("seed rest recovery pass" not in json.dumps(exported),
              "recovery export never returns the passphrase")

        # The configured key file must not be importable through local file
        # sharing or message attachment endpoints.
        status, res = node.post("/api/catalog/collections/local", {
            "title": "seed key",
            "files": [{"path": str(key_path), "collection_path": "seed.key",
                       "mime": "application/octet-stream", "kind": "file"}],
        })
        check(status == 400 and "not allowed" in res.get("error", ""),
              "configured seed key file cannot be imported as a collection")
        status, res = node.post("/api/messages", {
            "peer": "ab" * 32, "text": "exfil",
            "media": [{"path": str(key_path)}],
        })
        check(status == 400 and "not allowed" in res.get("error", ""),
              "configured seed key file cannot be attached to a message")

        status, rotated = node.post("/api/identity/root/rotate",
                                    {"reason": "planned"})
        rotated_root = rotated.get("root_pk", "")
        check(status == 200 and rotated_root and rotated_root != old_root and
              (node.data_dir / "root.seed.enc").is_file() and
              not (node.data_dir / "root.seed").exists() and
              (node.data_dir / "identity.seed.enc").is_file() and
              not (node.data_dir / "identity.seed").exists(),
              "root rotation persists the new root seed encrypted")
        node.stop()

        node.start(extra=["--seed-key-file", str(key_path)])
        restarted = node.state()
        check(restarted.get("identity_pk") == identity_pk and
              restarted.get("root_pk") == rotated_root and
              len(restarted.get("root_chain", [])) >= 1 and
              not (node.data_dir / "identity.seed").exists() and
              not (node.data_dir / "root.seed").exists(),
              "node restarts with the same rotated identity from encrypted seeds")
        node.stop()

        # Wrong key, missing key, missing key file, and a key file stored
        # inside the data directory must all fail closed.
        enc_before = (node.data_dir / "identity.seed.enc").read_bytes()
        rc, output = node.expect_start_failure(
            extra=["--seed-key-file", str(wrong_key_path)])
        check(rc != 0 and "seed" in output.lower() and
              (node.data_dir / "identity.seed.enc").read_bytes() == enc_before and
              not (node.data_dir / "identity.seed").exists(),
              "wrong seed key fails closed without replacing encrypted seeds")

        rc, output = node.expect_start_failure()
        check(rc != 0 and "seed_key_file" in output and
              not (node.data_dir / "identity.seed").exists() and
              (node.data_dir / "identity.seed.enc").read_bytes() == enc_before,
              "encrypted seed without configured key fails closed")

        missing_node = TestNode(root, "missing-key", p2ppd, "missing-token")
        bad_nodes.append(missing_node)
        rc, output = missing_node.expect_start_failure(
            extra=["--seed-key-file", str(root / "does-not-exist.key")])
        check(rc != 0 and "seed key file invalid" in output and
              not (missing_node.data_dir / "identity.seed").exists() and
              not (missing_node.data_dir / "identity.seed.enc").exists(),
              "missing key file fails before generating any identity")

        inside_node = TestNode(root, "inside-key", p2ppd, "inside-token")
        bad_nodes.append(inside_node)
        inside_key = inside_node.data_dir / "inside.key"
        write_private(inside_key, key_path.read_bytes())
        rc, output = inside_node.expect_start_failure(
            extra=["--seed-key-file", str(inside_key)])
        check(rc != 0 and "outside the data directory" in output and
              not (inside_node.data_dir / "identity.seed").exists() and
              not (inside_node.data_dir / "identity.seed.enc").exists(),
              "key file inside the data directory is rejected")

        # Plaintext seed migration via node.conf key.
        migrated.start()
        plain_identity = migrated.state().get("identity_pk", "")
        check(migrated.state().get("seed_at_rest") is False and
              (migrated.data_dir / "identity.seed").is_file() and
              (migrated.data_dir / "root.seed").is_file(),
              "node without seed_key_file keeps the legacy plaintext seed layout")
        migrated.stop()
        migrated.start(config_text=f"seed_key_file={key_path}\n")
        check(migrated.state().get("seed_at_rest") is True and
              migrated.state().get("identity_pk") == plain_identity and
              (migrated.data_dir / "identity.seed.enc").is_file() and
              (migrated.data_dir / "root.seed.enc").is_file() and
              not (migrated.data_dir / "identity.seed").exists() and
              not (migrated.data_dir / "root.seed").exists(),
              "node.conf seed_key_file migrates existing plaintext seeds without identity change")
        migrated.stop()
        migrated.start(extra=["--seed-key-file", str(key_path)])
        check(migrated.state().get("identity_pk") == plain_identity,
              "migrated encrypted identity loads again after restart")
        migrated.stop()

        # Environment configuration.
        env_node.start(env={"PEERIA_SEED_KEY_FILE": str(key_path)})
        check(env_node.state().get("seed_at_rest") is True and
              (env_node.data_dir / "identity.seed.enc").is_file() and
              not (env_node.data_dir / "identity.seed").exists(),
              "PEERIA_SEED_KEY_FILE enables seed-at-rest encryption")
        env_node.stop()

        print("test_seed_at_rest_api: all checks passed")
        return 0
    finally:
        for item in (node, migrated, env_node, *bad_nodes):
            item.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
