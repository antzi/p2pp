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
import secrets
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

    def req(self, method, path, body=None):
        data = json.dumps(body).encode("utf-8") if body is not None else None
        headers = {"X-Peeria-Token": self.token}
        if data is not None:
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(self.base + path, data=data,
                                     method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, json.loads(r.read().decode() or "{}")
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read().decode() or "{}")

    def get(self, path):
        return self.req("GET", path)

    def post(self, path, body=None):
        return self.req("POST", path, body if body is not None else {})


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

        # Create state on the primary before the new device connects: contact,
        # message/read state and a pinned collection must be restored to the
        # newly paired device via encrypted own-device sync.
        peer_pk = secrets.token_hex(32)
        status, _ = server.post("/api/contacts",
                                {"pk": peer_pk, "name": "Restored Contact"})
        check(status == 200, "primary stores contact for device restore")
        status, _ = server.post("/api/messages",
                                {"peer": peer_pk, "text": "restored history message"})
        check(status == 200, "primary stores message history for device restore")
        status, _ = server.post("/api/messages/read", {"peer": peer_pk})
        check(status == 200, "primary stores conversation read state")
        status, _ = server.post("/api/profile", {
            "name": "Restored Profile", "publish": False,
        })
        check(status == 200, "primary sets profile name for device restore")
        status, post = server.post("/api/catalog/posts", {
            "text": "remote primary feed post",
        })
        check(status == 200 and post.get("ok"),
              "primary publishes catalog feed post for repository sync")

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
        # Connect the new device to the primary (same identity) and verify the
        # encrypted state restore arrives.
        status, _ = delegated.post("/api/peers/connect", {
            "pk": server_state.get("identity_pk"),
            "host": "127.0.0.1", "port": server.tcp,
        })
        deadline = time.time() + 30
        restored = False
        last_debug = None
        while time.time() < deadline:
            _, st = delegated.get("/api/state")
            _, contacts = delegated.get("/api/contacts")
            _, pstate = server.get("/api/state")
            _, feed = delegated.get("/api/catalog/feed?limit=20")
            feed_texts = [e.get("text") for e in feed.get("entries", [])]
            last_debug = {"d_peers": st.get("network", {}).get("peers"),
                          "p_peers": pstate.get("network", {}).get("peers"),
                          "messages": [m.get("text") for m in st.get("messages",[])],
                          "contacts": contacts.get("contacts", []),
                          "read_state": st.get("read_state", {}),
                          "profile_name": st.get("profile_name"),
                          "feed": feed_texts}
            if (int(st.get("network", {}).get("peers", 0)) >= 1 and
                    any(m.get("text") == "restored history message"
                        for m in st.get("messages", [])) and
                    any(c.get("pk") == peer_pk and c.get("name") == "Restored Contact"
                        for c in contacts.get("contacts", [])) and
                    int(st.get("read_state", {}).get(peer_pk, 0)) > 0 and
                    st.get("profile_name") == "Restored Profile" and
                    "remote primary feed post" in feed_texts):
                restored = True
                break
            time.sleep(0.2)
        check(restored,
              "new delegated device restores profile, contacts, messages, read state and feed "
              + ("" if restored else str(last_debug)))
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
