#!/usr/bin/env python3
"""API checks for Peeria Node live-event discovery and seeding limits."""

from __future__ import annotations

import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def check(cond, message):
    if not cond:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


class Node:
    def __init__(self, p2ppd: str, root: Path):
        self.dir = root / "data"
        self.dir.mkdir(parents=True, exist_ok=True)
        self.http = free_port()
        self.tcp = free_port()
        self.udp = free_port(socket.SOCK_DGRAM)
        self.base = f"http://127.0.0.1:{self.http}"
        self.proc = subprocess.Popen(
            [p2ppd, "--data-dir", str(self.dir), "--http-bind", "127.0.0.1",
             "--http-port", str(self.http), "--listen-port", str(self.tcp),
             "--dht-port", str(self.udp), "--no-lan-discovery", "--no-upnp",
             "--log-level", "warn"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        deadline = time.time() + 25
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError("p2ppd exited early")
            try:
                with urllib.request.urlopen(self.base + "/api/health", timeout=1) as r:
                    if json.load(r).get("ok"):
                        return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("p2ppd did not become healthy")

    def api(self, method, path, body=None):
        data = None
        headers = {}
        if body is not None:
            data = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(self.base + path, data=data,
                                     method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=10) as resp:
                return resp.status, json.loads(resp.read() or b"{}")
        except urllib.error.HTTPError as exc:
            raw = exc.read()
            try:
                parsed = json.loads(raw or b"{}")
            except Exception:
                parsed = {"raw": raw.decode(errors="replace")}
            return exc.code, parsed

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)


def main() -> int:
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_live_events_api.py /path/to/p2ppd")
    root = Path(tempfile.mkdtemp(prefix="peeria-live-api-"))
    node = Node(sys.argv[1], root)
    try:
        status, res = node.api("GET", "/api/live/events")
        check(status == 200 and res.get("ok") is True and res.get("events") == [],
              "empty live events list is served")
        check(res.get("seed_settings", {}).get("enabled") is True and
              res["seed_settings"].get("max_storage_mb") == 512 and
              res["seed_settings"].get("max_events") == 16 and
              res["seed_settings"].get("max_chunks_per_relay") == 4,
              "default live seeding settings expose global storage/event limits")

        status, res = node.api("GET", "/api/live/seed-settings")
        check(status == 200 and res.get("seed_settings", {}).get("enabled") is True,
              "live seed settings endpoint works")

        status, res = node.api("POST", "/api/live/seed-settings", {
            "enabled": False,
            "max_storage_mb": 64,
            "max_events": 2,
            "max_chunks_per_relay": 3,
        })
        check(status == 200 and res.get("seed_settings", {}).get("enabled") is False and
              res["seed_settings"].get("max_storage_mb") == 64 and
              res["seed_settings"].get("max_events") == 2 and
              res["seed_settings"].get("max_chunks_per_relay") == 3,
              "live seed settings update applies and returns new values")
        status, res = node.api("GET", "/api/live/events")
        check(status == 200 and res["seed_settings"].get("max_storage_mb") == 64,
              "live events listing reflects persisted seed settings")
        persisted = json.loads((node.dir / "live_seed.json").read_text())
        check(persisted.get("enabled") is False and
              persisted.get("max_storage_mb") == 64 and
              persisted.get("max_events") == 2,
              "live seed settings persisted to live_seed.json")

        status, res = node.api("POST", "/api/live/seed-settings", {
            "max_events": -1,
        })
        check(status == 400, "invalid live seed limit rejected")
        status, res = node.api("POST", "/api/live/seed-settings", {
            "max_chunks_per_relay": 99,
        })
        check(status == 400, "invalid live relay chunk limit rejected")
        status, res = node.api("GET", "/api/live/events/" + "0" * 64)
        check(status in (400, 404), "unknown live event id is rejected")
        status, res = node.api("GET", "/api/live/events/not-a-hex-id")
        check(status == 400, "malformed live event id is rejected")
        print("test_live_events_api: all checks passed")
    finally:
        node.stop()
        shutil.rmtree(root, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
