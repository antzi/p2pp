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
import threading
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

    def api(self, method, path, body=None, raw=None, headers=None):
        data = None
        hdrs = dict(headers or {})
        if raw is not None:
            data = raw
        elif body is not None:
            data = json.dumps(body).encode()
            hdrs["Content-Type"] = "application/json"
        req = urllib.request.Request(self.base + path, data=data,
                                     method=method, headers=hdrs)
        try:
            with urllib.request.urlopen(req, timeout=15) as resp:
                payload = resp.read()
                if (resp.headers.get("Content-Type") or "").startswith(
                        "application/json"):
                    return resp.status, json.loads(payload or b"{}")
                return resp.status, payload
        except urllib.error.HTTPError as exc:
            raw_body = exc.read()
            try:
                parsed = json.loads(raw_body or b"{}")
            except Exception:
                parsed = {"raw": raw_body.decode(errors="replace")}
            return exc.code, parsed

    def raw_get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=10) as resp:
            return resp.status, resp.headers, resp.read()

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

        # Node live ingest/recording: create a signed announcement, accept
        # externally encoded chunks, stream them, finalize replay and purge.
        status, res = node.api("POST", "/api/live/events", {
            "text": "Node live recording test",
            "media": "video",
            "audience": "anyone",
        })
        check(status == 200 and res.get("ok") is True and
              len(res.get("event", {}).get("id", "")) == 64 and
              res["event"]["live"]["state"] == "live" and
              res["event"]["self"] is True,
              "Node creates a signed live announcement/state")
        event_id = res["event"]["id"]
        status, res = node.api("GET", f"/api/live/events/{event_id}")
        check(status == 200 and res["event"]["id"] == event_id,
              "created live event is queryable")
        status, res = node.api("POST", f"/api/live/events/{event_id}/chunks",
                               raw=b"", headers={"Content-Type": "video/webm"})
        check(status == 400, "empty live chunk is rejected")
        status, res = node.api("POST", f"/api/live/events/{event_id}/chunks",
                               raw=b"x" * (64 * 1024 + 1),
                               headers={"Content-Type": "video/webm"})
        check(status == 413, "oversized live chunk is rejected")
        status, res = node.api("POST", f"/api/live/events/{event_id}/chunks",
                               raw=b"chunk-one-",
                               headers={"Content-Type": "video/webm"})
        check(status == 200 and res.get("seq") == 1 and
              res.get("final") is False and len(res.get("hash", "")) == 64,
              "first Node-ingested live chunk is signed and hash-chained")
        first_hash = res["hash"]
        status, res = node.api("POST",
                               f"/api/live/events/{event_id}/chunks?final=1",
                               raw=b"chunk-two",
                               headers={"Content-Type": "video/webm"})
        check(status == 200 and res.get("seq") == 2 and
              res.get("final") is True and res.get("hash") != first_hash,
              "second final live chunk is signed")
        status, res = node.api("GET", f"/api/live/events/{event_id}")
        check(status == 200 and res["event"]["chunk_count"] == 2 and
              res["event"]["seeded_bytes"] == 19,
              "live event reports seeded chunk count and bytes")
        status, headers, body = node.raw_get(
            f"/api/live/events/{event_id}/stream")
        check(status == 200 and
              headers.get("Content-Type", "").startswith("video/webm") and
              body == b"chunk-one-chunk-two",
              "Node live stream endpoint serves sequential chunks")
        status, res = node.api("HEAD", f"/api/live/events/{event_id}/stream")
        check(status == 200, "Node live stream HEAD request is accepted")
        status, res = node.api("POST", f"/api/live/events/{event_id}/end", {})
        check(status == 200 and res["event"]["live"]["state"] == "ended" and
              res["event"]["live"]["replay"]["collection"] and
              res["event"]["live"]["replay"]["size"] == 19,
              "ending Node live event publishes signed replay collection")
        replay_collection = res["event"]["live"]["replay"]["collection"]
        status, body = node.api(
            "GET", f"/api/catalog/collections/{replay_collection}/files/replay.webm")
        check(status == 200 and body == b"chunk-one-chunk-two",
              "Node replay collection serves the assembled recording")
        status, headers, body = node.raw_get(
            f"/api/live/events/{event_id}/stream")
        check(status == 200 and body == b"chunk-one-chunk-two",
              "ended event stored chunks remain streamable")
        status, res = node.api(
            "POST", f"/api/live/events/{event_id}/replay/remove", {})
        check(status == 200 and
              res["event"]["live"]["state"] == "replay_removed" and
              res["event"]["live"]["replay_removed"] is True and
              res["event"]["chunk_count"] == 0 and
              res["event"]["seeded_bytes"] == 0,
              "signed replay removal tombstone purges Node chunks")
        status, res = node.api("GET", f"/api/live/events/{event_id}/stream")
        check(status == 404, "removed live replay stream is rejected")
        status, res = node.api(
            "GET", f"/api/catalog/collections/{replay_collection}/files/replay.webm")
        check(status == 404, "removed replay collection file is purged")

        # Live stream waits for chunks published while it is open and ends once
        # the signed lifecycle transitions to ended.
        status, res = node.api("POST", "/api/live/events", {
            "text": "Waiting live stream",
            "media": "audio",
            "audience": "anyone",
        })
        check(status == 200, "Node creates an active live event for streaming")
        active_id = res["event"]["id"]
        status, res = node.api("POST", f"/api/live/events/{active_id}/chunks",
                               raw=b"alpha-",
                               headers={"Content-Type": "audio/webm"})
        check(status == 200 and res.get("seq") == 1,
              "first active live chunk ingested")
        stream_result = {}

        def read_live_stream():
            try:
                with urllib.request.urlopen(
                        node.base + f"/api/live/events/{active_id}/stream",
                        timeout=15) as resp:
                    stream_result["status"] = resp.status
                    stream_result["body"] = resp.read()
            except Exception as exc:  # pragma: no cover - diagnostic path
                stream_result["error"] = str(exc)

        thread = threading.Thread(target=read_live_stream, daemon=True)
        thread.start()
        time.sleep(0.4)
        status, res = node.api("POST", f"/api/live/events/{active_id}/chunks",
                               raw=b"beta",
                               headers={"Content-Type": "audio/webm"})
        check(status == 200 and res.get("seq") == 2,
              "second chunk ingested while stream is open")
        time.sleep(0.3)
        status, res = node.api("POST", f"/api/live/events/{active_id}/end", {})
        check(status == 200 and res["event"]["live"]["state"] == "ended",
              "active live event ended after streaming")
        thread.join(timeout=8)
        check(not thread.is_alive() and stream_result.get("status") == 200 and
              stream_result.get("body") == b"alpha-beta",
              "live stream waits for new chunks and closes on ended state")

        status, res = node.api("POST", "/api/live/events", {
            "text": "Scheduled Node live",
            "scheduled_at": int(time.time()) + 3600,
        })
        check(status == 200 and
              res["event"]["live"]["state"] == "scheduled",
              "scheduled Node live event starts in scheduled state")
        scheduled_id = res["event"]["id"]
        status, res = node.api("GET",
                               f"/api/live/events/{scheduled_id}/stream")
        check(status == 409, "scheduled live stream is not ready yet")
        status, res = node.api("POST",
                               f"/api/live/events/{scheduled_id}/chunks",
                               raw=b"not-yet",
                               headers={"Content-Type": "video/webm"})
        check(status == 409, "chunk ingest is rejected before scheduled live starts")
        status, res = node.api(
            "POST", f"/api/live/events/{scheduled_id}/start", {})
        check(status == 200 and res["event"]["live"]["state"] == "live",
              "scheduled Node live event can be started")
        status, res = node.api(
            "POST", f"/api/live/events/{scheduled_id}/cancel", {})
        check(status == 200 and
              res["event"]["live"]["state"] == "cancelled",
              "Node live event can be cancelled")
        status, res = node.api("GET",
                               f"/api/live/events/{scheduled_id}/stream")
        check(status == 410, "cancelled live stream is rejected")

        status, res = node.api("POST", "/api/live/events", {
            "text": "Bad audience",
            "audience": "not-a-real-audience",
        })
        check(status == 400, "invalid live audience is rejected")

        repo = Path(__file__).resolve().parent.parent
        html = (repo / "server/web/index.html").read_text(encoding="utf-8")
        check('data-tab="live"' in html and "renderLiveEvents" in html and
              "refreshLiveEvents" in html and "liveStreamUrl" in html and
              "save-live-seed" in html and "Live broadcasts" in html and
              "if (replay.collection)" in html,
              "Web UI includes live playback and seeding-limit controls")
        check("hideGalleryTooltip" not in html,
              "Web UI has no stale undefined gallery tooltip handler")
        status, headers, root_html = node.raw_get("/")
        check(status == 200 and b'data-tab="live"' in root_html and
              b"renderLiveEvents" in root_html,
              "embedded Node Web UI serves the live playback page")
        print("test_live_events_api: all checks passed")
    finally:
        node.stop()
        shutil.rmtree(root, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
