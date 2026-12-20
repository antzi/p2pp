#!/usr/bin/env python3
"""Integration checks for same-identity delegated device pairing.

Exercises the server-held onboarding path used by the desktop first-run
'Link this device to server' flow: the pairing helper starts a pairing session,
submits+approves its own delegated device request using the server API token
from the environment, and writes device.seed/device_cert.json/root_chain.json.
A delegated p2ppd started on that directory keeps the server's identity_id.
"""

from __future__ import annotations

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"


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

    def start(self):
        self.proc = subprocess.Popen([
            self.p2ppd, "--data-dir", str(self.data_dir),
            "--http-bind", "127.0.0.1", "--http-port", str(self.http),
            "--listen-port", str(self.tcp), "--dht-port", str(self.udp),
            "--no-lan-discovery", "--no-upnp", "--log-level", "warn",
            "--token", self.token,
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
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

    def get(self, path):
        req = urllib.request.Request(self.base + path,
                                     headers={"X-Peeria-Token": self.token})
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, json.loads(r.read().decode() or "{}")
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read().decode() or "{}")


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-onboarding-test-"))
    server = Node(p2ppd, root / "server", "server-onboarding-token")
    device_dir = root / "device"
    delegated = None
    try:
        server.start()
        status, server_state = server.get("/api/state")
        check(status == 200 and server_state.get("delegated_device") is False,
              "primary server starts as the root-holding identity")

        env = os.environ.copy()
        env["PEERIA_API_TOKEN"] = server.token
        proc = subprocess.run([
            sys.executable, str(PAIR_SCRIPT), "pair",
            "--node-url", server.base,
            "--data-dir", str(device_dir),
            "--name", "Onboarding Desktop",
            "--kind", "desktop",
            "--wait-timeout", "30",
            "--poll-interval", "0.1",
        ], env=env, text=True, capture_output=True, timeout=60)
        check(proc.returncode == 0,
              "device pairing helper completes automatic server-held pairing"
              + ("" if proc.returncode == 0 else f": {proc.stderr[-400:]}"))
        check((device_dir / "device.seed").exists() and
              (device_dir / "device_cert.json").exists() and
              (device_dir / "root_chain.json").exists(),
              "pairing writes delegated seed, certificate and root chain")
        check(not (device_dir / "identity.seed").exists(),
              "server-held onboarding does not create a local root identity seed")
        check(server.token not in proc.stdout and server.token not in proc.stderr,
              "pairing helper never prints the server API token")

        status, devices = server.get("/api/devices")
        entries = devices.get("devices", {}).get("devices", [])
        linked = next((d for d in entries
                       if d.get("name") == "Onboarding Desktop" and not d.get("revoked")), None)
        check(linked is not None and linked.get("kind") == "desktop" and
              linked.get("is_primary") is False,
              "server directory records the newly linked delegated device")

        delegated = Node(p2ppd, device_dir, "delegated-device-token")
        delegated.start()
        status, delegated_state = delegated.get("/api/state")
        check(status == 200 and
              delegated_state.get("delegated_device") is True and
              delegated_state.get("identity_pk") == server_state.get("identity_pk") and
              delegated_state.get("root_pk") == server_state.get("root_pk") and
              delegated_state.get("device_pk") != delegated_state.get("identity_pk") and
              delegated_state.get("device_cert"),
              "delegated app device shares the server's identity with its own device key/cert")
        status, server_after = server.get("/api/devices")
        check(server_after.get("devices", {}).get("can_manage") is True and
              server_after.get("devices", {}).get("identity_pk") ==
              delegated_state.get("identity_pk"),
              "linked device belongs to the same stable identity")

        print("test_onboarding_pairing: all checks passed")
        return 0
    finally:
        if delegated is not None:
            delegated.stop()
        server.stop()


if __name__ == "__main__":
    sys.exit(main())
