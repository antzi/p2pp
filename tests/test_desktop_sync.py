#!/usr/bin/env python3
"""Integration checks for desktop app encrypted own-device sync.

Uses a real p2ppd primary + headless offscreen peeria_desktop process:
1. Primary -> desktop: profile/contact/message/read state/directory sync is
   decrypted and persisted locally.
2. Desktop -> primary: local contacts/messages are encrypted to own-device
   keys and pushed back to the primary after the signed directory arrives.
"""

from __future__ import annotations

import json
import os
import secrets
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_onboarding_pairing import Node

ROOT = Path(__file__).resolve().parent.parent
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def wait_until(predicate, timeout=45, description="condition", log_path=None):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(0.25)
    detail = f"timed out waiting for {description}: {last}"
    if log_path is not None:
        try:
            tail = Path(log_path).read_text(encoding="utf-8", errors="replace")[-2000:]
            if tail.strip():
                detail += "\ndesktop log tail:\n" + tail
        except OSError:
            pass
    raise RuntimeError(detail)


def pair_desktop(p2ppd, server, data_dir):
    env = os.environ.copy()
    env["PEERIA_API_TOKEN"] = server.token
    proc = subprocess.run([
        sys.executable, str(PAIR_SCRIPT), "pair",
        "--node-url", server.base, "--data-dir", str(data_dir),
        "--name", "Sync Desktop", "--kind", "desktop",
        "--wait-timeout", "30", "--poll-interval", "0.1",
    ], env=env, text=True, capture_output=True, timeout=60)
    if proc.returncode != 0:
        raise RuntimeError(f"device pairing failed: {proc.stderr[-500:]}")
    (data_dir / "controller.json").write_text(json.dumps({
        "url": server.base, "token": server.token}))
    os.chmod(data_dir / "controller.json", 0o600)
    (data_dir / "app_preferences.json").write_text(json.dumps({
        "identity_anchor": "server", "expert_mode": False}))
    os.chmod(data_dir / "app_preferences.json", 0o600)


def launch_desktop(desktop, home, log_path):
    env = os.environ.copy()
    env.update({
        "HOME": str(home),
        "QT_QPA_PLATFORM": "offscreen",
        "QT_QUICK_BACKEND": "software",
        "PEERIA_SKIP_UPNP": "1",
        "PEERIA_DISABLE_UPDATE_CHECK": "1",
    })
    log = open(log_path, "wb")
    return subprocess.Popen([desktop], env=env, stdout=log,
                            stderr=subprocess.STDOUT), log


def stop_desktop(proc, log):
    if proc is not None and proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
    if log is not None:
        log.close()


def run_primary_to_desktop(p2ppd, desktop, root):
    server = Node(p2ppd, root / "primary", "desktop-sync-primary-token")
    home = root / "home-primary-to-desktop"
    data = home / ".peeria"
    data.mkdir(parents=True)
    proc = None
    log = None
    try:
        server.start()
        peer_pk = secrets.token_hex(32)
        status, _ = server.post("/api/contacts", {
            "pk": peer_pk, "name": "Synced Contact"})
        check(status == 200, "primary stores contact for desktop sync")
        status, _ = server.post("/api/messages", {
            "peer": peer_pk, "text": "synced hello from primary"})
        check(status == 200, "primary stores message for desktop sync")
        status, _ = server.post("/api/messages/read", {"peer": peer_pk})
        check(status == 200, "primary stores read state for desktop sync")
        status, _ = server.post("/api/profile", {
            "name": "Primary Profile", "publish": False})
        check(status == 200, "primary sets profile name for desktop sync")
        pair_desktop(p2ppd, server, data)
        (data / "retention_node.json").write_text(json.dumps({
            "role": "opportunistic"}))
        os.chmod(data / "retention_node.json", 0o600)
        proc, log = launch_desktop(desktop, home, root / "desktop-primary.log")
        wait_until(lambda: (data / "devices.json").is_file() and
                   (data / "messages.json").is_file() and
                   (data / "read_state.json").is_file(),
                   description="desktop stores directory, messages and read state",
                   log_path=root / "desktop-primary.log")
        wait_until(lambda: (data / "retention_inventories.json").is_file() and
                   "archive" in (data / "retention_inventories.json").read_text(
                       encoding="utf-8"),
                   description="desktop stores synced primary retention inventory",
                   log_path=root / "desktop-primary.log")
        check(True, "desktop receives and stores synced primary retention inventory")

        def primary_sees_desktop_retention():
            status, inv = server.get("/api/retention/inventory")
            if status != 200:
                return None
            for dev in inv.get("devices", []):
                if dev.get("role") == "opportunistic":
                    return inv
            return None

        retention_inv = wait_until(
            primary_sees_desktop_retention, timeout=45,
            description="primary receives desktop retention role/inventory",
            log_path=root / "desktop-primary.log")
        check(retention_inv.get("aggregate", {}).get("device_count", 0) >= 2,
              "primary inventory aggregates desktop opportunistic role and inventory")
        messages = json.loads((data / "messages.json").read_text(encoding="utf-8"))
        check(any(m.get("peer") == peer_pk and
                  m.get("text") == "synced hello from primary"
                  for m in messages),
              "desktop decrypts and persists synced message from primary")
        read_state = json.loads((data / "read_state.json").read_text(encoding="utf-8"))
        check(int(read_state.get(peer_pk, 0)) > 0,
              "desktop merges and persists synced read state")
        directory = json.loads((data / "devices.json").read_text(encoding="utf-8"))
        identity_pk = server.get("/api/state")[1]["identity_pk"]
        check(directory.get("identity_pk") == identity_pk and
              len(directory.get("devices", [])) >= 2,
              "desktop verifies and persists signed own-device directory")
        con = sqlite3.connect(str(data / "state.db"))
        try:
            rows = con.execute("select lower(hex(pk)), name from contacts").fetchall()
        finally:
            con.close()
        check(any(pk == peer_pk and name == "Synced Contact"
                  for pk, name in rows),
              "desktop applies synced contact to its core store")
        proc_state = None
        deadline = time.time() + 10
        while time.time() < deadline:
            proc_state = server.get("/api/state")[1]
            if proc_state.get("network", {}).get("peers", 0) >= 1:
                break
            time.sleep(0.2)
        check(proc_state is not None and
              proc_state.get("network", {}).get("peers", 0) >= 1,
              "desktop maintains the authenticated primary P2P link")
    finally:
        stop_desktop(proc, log)
        server.stop()


def run_desktop_to_primary(p2ppd, desktop, root):
    server = Node(p2ppd, root / "primary-2", "desktop-sync-primary-token-2")
    home = root / "home-desktop-to-primary"
    data = home / ".peeria"
    data.mkdir(parents=True)
    proc = None
    log = None
    tempnode = None
    try:
        server.start()
        pair_desktop(p2ppd, server, data)
        local_peer = secrets.token_hex(32)
        # Seed the desktop core contact store with a temporary delegated p2ppd
        # sharing the same paired identity directory.
        tempnode = Node(p2ppd, data, "desktop-seed-token")
        tempnode.start()
        status, _ = tempnode.post("/api/contacts", {
            "pk": local_peer, "name": "Desktop Local Contact"})
        check(status == 200, "desktop local contact seeded before launch")
        tempnode.stop()
        tempnode = None
        now = int(time.time())
        (data / "messages.json").write_text(json.dumps([{
            "peer": local_peer,
            "text": "desktop local pending message",
            "ts": now,
            "outgoing": True,
            "status": "sent",
            "timestamp": "00:00",
        }]), encoding="utf-8")
        os.chmod(data / "messages.json", 0o600)
        proc, log = launch_desktop(desktop, home, root / "desktop-push.log")

        def primary_has_desktop_state():
            _, contacts = server.get("/api/contacts")
            _, state = server.get("/api/state")
            has_contact = any(
                c.get("pk") == local_peer and
                c.get("name") == "Desktop Local Contact"
                for c in contacts.get("contacts", []))
            has_message = any(
                m.get("peer") == local_peer and
                m.get("text") == "desktop local pending message"
                for m in state.get("messages", []))
            return has_contact and has_message

        wait_until(primary_has_desktop_state,
                   description="primary receives desktop encrypted sync state")
        check(True,
              "desktop seals local contact/message state to own devices and pushes to primary")
        # The primary's state sync should echo the message back without
        # duplicating it on the desktop.
        time.sleep(2.0)
        messages = json.loads((data / "messages.json").read_text(encoding="utf-8"))
        matching = [m for m in messages
                    if m.get("peer") == local_peer and
                    m.get("text") == "desktop local pending message"]
        check(len(matching) == 1,
              "desktop deduplicates own sync echo from primary")

        stop_desktop(proc, log)
        proc, log = None, None
        (data / "removed_contacts.json").write_text(
            json.dumps([local_peer]), encoding="utf-8")
        os.chmod(data / "removed_contacts.json", 0o600)
        proc, log = launch_desktop(desktop, home, root / "desktop-push-remove.log")
        wait_until(lambda: not any(
            c.get("pk") == local_peer
            for c in server.get("/api/contacts")[1].get("contacts", [])),
            description="primary applies desktop contact-removal tombstone")
        check(True, "desktop contact-removal tombstone syncs to primary")
    finally:
        if tempnode is not None:
            tempnode.stop()
        stop_desktop(proc, log)
        server.stop()


def main() -> int:
    p2ppd = sys.argv[1]
    desktop = sys.argv[2]
    root = Path(tempfile.mkdtemp(prefix="peeria-desktop-sync-test-"))
    try:
        run_primary_to_desktop(p2ppd, desktop, root)
        run_desktop_to_primary(p2ppd, desktop, root)
        print("test_desktop_sync: all checks passed")
        return 0
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
