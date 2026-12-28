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
import stat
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


def run_ai_sync(p2ppd, desktop, root):
    server = Node(p2ppd, root / "primary-ai", "desktop-sync-ai-token")
    home_a = root / "home-ai-a"
    data_a = home_a / ".peeria"
    data_a.mkdir(parents=True)
    home_b = root / "home-ai-b"
    data_b = home_b / ".peeria"
    data_b.mkdir(parents=True)
    proc_a = None
    log_a = None
    proc_b = None
    log_b = None
    try:
        server.start()
        status, res = server.post("/api/ai/config", {
            "enabled": True,
            "allow_remote": False,
            "sync_enabled": True,
            "endpoint": "http://127.0.0.1:11434/v1",
            "model": "primary-model",
            "api_key": "sk-primary-secret",
            "timeout_ms": 30000,
            "max_output_tokens": 512,
            "max_context_chars": 12000,
            "max_requests_per_minute": 20,
        })
        check(status == 200 and res.get("ai", {}).get("sync_enabled") is True,
              "primary enables opt-in encrypted AI sync config")
        pair_desktop(p2ppd, server, data_a)
        future = int(time.time()) + 1000
        post_id = secrets.token_hex(32)
        (data_a / "ai_config.json").write_text(json.dumps({
            "v": 1,
            "enabled": True,
            "allow_remote": False,
            "sync_enabled": True,
            "endpoint": "http://127.0.0.1:11434/v1",
            "model": "desktop-model",
            "api_key": "sk-desktop-a-secret",
            "temperature": 0.55,
            "top_p": 0.85,
            "system_prompt": "DESKTOP_SYNC_INSTRUCTIONS",
            "timeout_ms": 15000,
            "max_context_chars": 6000,
            "max_history_messages": 20,
            "max_output_tokens": 128,
            "max_requests_per_minute": 10,
        }), encoding="utf-8")
        os.chmod(data_a / "ai_config.json", 0o600)
        (data_a / "ai_sync_meta.json").write_text(json.dumps({
            "v": 1,
            "config_updated_at": future,
            "chat_updated_at": future,
            "thread_updated_at": {post_id: future},
        }), encoding="utf-8")
        os.chmod(data_a / "ai_sync_meta.json", 0o600)
        (data_a / "ai_chat_history.json").write_text(json.dumps([
            {"role": "user", "content": "desktop synced chat"},
            {"role": "assistant", "content": "desktop synced answer"},
        ]), encoding="utf-8")
        os.chmod(data_a / "ai_chat_history.json", 0o600)
        (data_a / "ai_thread_history.json").write_text(json.dumps({
            "v": 1,
            "posts": {
                post_id: {
                    "updated_at": future,
                    "messages": [
                        {"role": "user", "content": "desktop synced thread"},
                    ],
                },
            },
        }), encoding="utf-8")
        os.chmod(data_a / "ai_thread_history.json", 0o600)
        proc_a, log_a = launch_desktop(desktop, home_a, root / "desktop-ai-a.log")

        server_ai_state = server.data_dir / "ai_sync_state.json"

        def primary_has_ai_sync():
            if not server_ai_state.is_file():
                return None
            text = server_ai_state.read_text(encoding="utf-8")
            if ("desktop synced chat" in text and
                    "desktop synced thread" in text and
                    "desktop-model" in text and
                    "DESKTOP_SYNC_INSTRUCTIONS" in text):
                return text
            return None

        state_text = wait_until(
            primary_has_ai_sync, timeout=45,
            description="primary receives encrypted desktop AI sync state",
            log_path=root / "desktop-ai-a.log")
        mode = stat.S_IMODE(server_ai_state.stat().st_mode)
        check(mode == 0o600 and
              "sk-desktop-a-secret" not in state_text and
              "sk-primary-secret" not in state_text and
              "api_key" not in state_text,
              "primary AI sync state is mode 0600 and never stores API keys")
        status, cfg = server.get("/api/ai/config")
        check(status == 200 and
              cfg.get("ai", {}).get("model") == "desktop-model" and
              cfg.get("ai", {}).get("temperature") == 0.55 and
              cfg.get("ai", {}).get("top_p") == 0.85 and
              cfg.get("ai", {}).get("system_prompt") ==
                  "DESKTOP_SYNC_INSTRUCTIONS" and
              cfg.get("ai", {}).get("max_requests_per_minute") == 10 and
              cfg.get("ai", {}).get("has_api_key") is True and
              cfg.get("ai", {}).get("sync_enabled") is True,
              "primary applies synced non-secret AI config/options while preserving its local key")
        primary_cfg_file = server.data_dir / "ai_config.json"
        check("sk-primary-secret" in primary_cfg_file.read_text(encoding="utf-8") and
              "sk-desktop-a-secret" not in primary_cfg_file.read_text(encoding="utf-8"),
              "synced AI config never overwrites primary local API key")

        pair_desktop(p2ppd, server, data_b)
        (data_b / "ai_config.json").write_text(json.dumps({
            "v": 1,
            "enabled": True,
            "allow_remote": False,
            "sync_enabled": True,
            "endpoint": "http://127.0.0.1:11434/v1",
            "model": "second-device-model",
            "api_key": "sk-desktop-b-secret",
            "timeout_ms": 30000,
            "max_context_chars": 12000,
            "max_history_messages": 20,
            "max_output_tokens": 512,
            "max_requests_per_minute": 20,
        }), encoding="utf-8")
        os.chmod(data_b / "ai_config.json", 0o600)
        proc_b, log_b = launch_desktop(desktop, home_b, root / "desktop-ai-b.log")

        def second_desktop_got_ai_sync():
            chat = data_b / "ai_chat_history.json"
            threads = data_b / "ai_thread_history.json"
            cfg_file = data_b / "ai_config.json"
            if not (chat.is_file() and threads.is_file() and cfg_file.is_file()):
                return None
            chat_text = chat.read_text(encoding="utf-8")
            thread_text = threads.read_text(encoding="utf-8")
            cfg_text = cfg_file.read_text(encoding="utf-8")
            if ("desktop synced chat" in chat_text and
                    "desktop synced thread" in thread_text and
                    "desktop-model" in cfg_text and
                    "DESKTOP_SYNC_INSTRUCTIONS" in cfg_text):
                return cfg_text
            return None

        second_cfg = wait_until(
            second_desktop_got_ai_sync, timeout=45,
            description="second desktop receives synced AI config/history from primary",
            log_path=root / "desktop-ai-b.log")
        check("sk-desktop-b-secret" in second_cfg and
              "sk-primary-secret" not in second_cfg and
              "sk-desktop-a-secret" not in second_cfg,
              "second desktop applies synced AI config/history and keeps its own API key local")
        check(stat.S_IMODE((data_b / "ai_chat_history.json").stat().st_mode) == 0o600 and
              stat.S_IMODE((data_b / "ai_thread_history.json").stat().st_mode) == 0o600 and
              stat.S_IMODE((data_b / "ai_config.json").stat().st_mode) == 0o600,
              "synced AI files remain mode 0600 on the second desktop")
    finally:
        stop_desktop(proc_a, log_a)
        stop_desktop(proc_b, log_b)
        server.stop()


def main() -> int:
    p2ppd = sys.argv[1]
    desktop = sys.argv[2]
    root = Path(tempfile.mkdtemp(prefix="peeria-desktop-sync-test-"))
    try:
        run_primary_to_desktop(p2ppd, desktop, root)
        run_desktop_to_primary(p2ppd, desktop, root)
        run_ai_sync(p2ppd, desktop, root)
        print("test_desktop_sync: all checks passed")
        return 0
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
