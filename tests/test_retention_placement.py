#!/usr/bin/env python3
"""Owned-device retention placement: archive nodes anchor protected copies."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-retention-placement-"))
    primary = Node(p2ppd, root / "primary", "placement-primary")
    device = Node(p2ppd, root / "device", "placement-device")
    try:
        primary.start()
        asset = root / "placement-media.bin"
        asset.write_bytes(bytes((i * 19 + 11) % 256 for i in range(200 * 1024)))
        status, made = primary.post("/api/catalog/collections/local", {
            "title": "Archive anchored media",
            "files": [{
                "path": str(asset),
                "collection_path": "media/placement-media.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        collection_id = made.get("id", "")
        status, post = primary.post("/api/catalog/posts", {
            "text": "archive anchored post",
            "media": [{
                "collection": collection_id,
                "path": "media/placement-media.bin",
                "name": "placement-media.bin",
                "size": asset.stat().st_size,
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        post_id = post.get("id", "")
        check(status == 200 and len(collection_id) == 64 and len(post_id) == 64,
              "archive primary publishes protected media post")
        wait_until(lambda: any(
            e.get("id") == post_id
            for e in primary.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=20, description="primary post flush")

        env = os.environ.copy()
        env["PEERIA_API_TOKEN"] = primary.token
        proc = subprocess.run([
            sys.executable, str(PAIR_SCRIPT), "pair",
            "--node-url", primary.base, "--data-dir", str(device.data_dir),
            "--name", "Placement Device", "--kind", "desktop",
            "--wait-timeout", "30", "--poll-interval", "0.1",
        ], env=env, text=True, capture_output=True, timeout=60)
        check(proc.returncode == 0, "delegated device pairs")
        device.start()
        primary_pk = primary.state()["identity_pk"]
        primary_device_pk = primary.state()["device_pk"]
        device.post("/api/peers/connect", {
            "pk": primary_pk, "host": "127.0.0.1", "port": primary.tcp})
        wait_until(lambda: device.state().get("network", {}).get("peers", 0) >= 1,
                   timeout=25, description="device connects to primary")
        wait_until(lambda: any(
            e.get("id") == post_id
            for e in device.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=35, description="device receives post via own-device catalog sync")
        wait_until(lambda: device.get(
            "/api/catalog/collections/" + collection_id)[1].get("blocks_known") is True,
            timeout=35, description="device receives collection metadata")

        def device_knows_primary_inventory():
            inv = device.get("/api/retention/inventory")[1]
            for dev in inv.get("devices", []):
                if dev.get("device_pk") == primary_device_pk and \
                        dev.get("role") == "archive" and \
                        collection_id in dev.get("complete_collection_ids", []):
                    return True
            return False

        wait_until(device_knows_primary_inventory, timeout=35,
                   description="device receives archive inventory with complete copy")
        check(True, "owned archive device inventory advertises complete collection")

        status, node = device.post("/api/retention/node", {
            "role": "opportunistic"})
        check(status == 200 and node.get("local", {}).get("role") == "opportunistic",
              "device becomes opportunistic")
        status, _ = device.post("/api/catalog/comments", {
            "post_id": post_id,
            "text": "opportunistic comment skips duplicate protected fetch"})
        check(status == 200, "opportunistic device comments on protected post")
        time.sleep(1.5)
        info = device.get("/api/catalog/collections/" + collection_id)[1]
        check(info.get("blocks_present", 1) == 0,
              "opportunistic node leaves protected copy to archive owner")

        status, node = device.post("/api/retention/node", {"role": "archive"})
        check(status == 200 and node.get("local", {}).get("role") == "archive",
              "device can be promoted to archive role")
        status, _ = device.post("/api/catalog/comments", {
            "post_id": post_id,
            "text": "archive comment fetches protected copy"})
        check(status == 200, "archive device comments on protected post")

        def device_complete():
            data = device.get("/api/catalog/collections/" + collection_id)[1]
            return data if data.get("blocks_known") and \
                data.get("blocks_present", 0) >= data.get("block_count", 1) else None

        wait_until(device_complete, timeout=35,
                   description="archive device fetches protected media")
        check(True, "archive node retains a complete protected copy")

        print("test_retention_placement: all checks passed")
        return 0
    finally:
        device.stop()
        primary.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
