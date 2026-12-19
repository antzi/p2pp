#!/usr/bin/env python3
"""Redesign-only validation for the external command provisioner protocol."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import Cluster, PeerError, wait_until  # noqa: E402


def check(condition, message):
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    parser.add_argument("--worker-pool-script", required=True)
    parser.add_argument("--mock-provisioner", required=True)
    args = parser.parse_args()

    cluster = Cluster(args.p2ppd)
    script_proc = None
    try:
        primary = cluster.add_node("Provider-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        asset = cluster.root / "provider-asset.bin"
        data = bytes((i * 17 + 9) % 256 for i in range(300 * 1024))
        asset.write_bytes(data)
        made = primary.post("/api/catalog/collections/local", {
            "title": "Provider Collection",
            "files": [{
                "path": str(asset),
                "collection_path": "media/provider.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(made["ok"], "primary created collection")
        primary.post("/api/catalog/posts", {
            "text": "provider collection post",
            "media": [{
                "collection": made["id"], "path": "media/provider.bin",
                "name": "provider.bin", "size": len(data),
                "mime": "application/octet-stream", "kind": "file",
            }],
        })

        ready_file = cluster.root / "provider-ready.json"
        log_path = cluster.root / "provider-pool.log"
        command = f"{sys.executable} {Path(args.mock_provisioner).resolve()}"
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "2",
            "--provisioner", "command",
            "--provisioner-command", command,
            "--workers-dir", str(cluster.root / "provider-workers"),
            "--ready-file", str(ready_file),
        ], stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        log.close()

        def ready():
            if script_proc.poll() is not None:
                tail = log_path.read_text(errors="replace")[-2000:]
                raise PeerError(f"worker pool exited early:\n{tail}")
            if ready_file.exists():
                return json.loads(ready_file.read_text(encoding="utf-8"))
            return None

        summary = wait_until(ready, timeout=60, description="provider pool ready")
        check(len(summary["workers"]) == 2 and
              all(w["endpoints"][0].startswith("tcp://") for w in summary["workers"]),
              "command provisioner spawned two enrolled workers")
        status = primary.get("/api/workers")
        check(len(status["workers"]) == 2,
              "provider workers registered in primary directory")
        for cid, wids in summary["assignments"].items():
            worker = next(w for w in summary["workers"] if w["id"] == wids[0])
            state = urllib.request.urlopen(
                worker["http_url"] + f"/api/catalog/collections/{cid}",
                timeout=5).read()
            coll = json.loads(state.decode("utf-8"))
            if not (coll.get("blocks_known") and
                    coll.get("blocks_present", 0) >= coll.get("block_count", 1)):
                raise PeerError("provisioned worker did not fetch assigned collection")
        check(True, "provisioned worker fetched placement-assigned collection")

        script_proc.terminate()
        script_proc.wait(timeout=20)
        script_proc = None
        time.sleep(0.5)
        for worker in summary["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("provisioned worker still running after supervisor stop")
            except Exception:
                pass
        check(True, "command provisioner destroyed workers on supervisor shutdown")

        print("validation_provider_command: all checks passed", flush=True)
        return 0
    finally:
        if script_proc is not None and script_proc.poll() is None:
            script_proc.terminate()
            try:
                script_proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                script_proc.kill()
                script_proc.wait(timeout=5)
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_provider_command error: {exc}", file=sys.stderr)
        sys.exit(1)
