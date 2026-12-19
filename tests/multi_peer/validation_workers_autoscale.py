#!/usr/bin/env python3
"""Redesign-only validation for worker-pool auto-scaling (scale-up path)."""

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
    args = parser.parse_args()

    cluster = Cluster(args.p2ppd)
    script_proc = None
    try:
        primary = cluster.add_node("Scale-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        collections = []

        def add_collection(idx):
            data = bytes((i * 5 + idx * 3) % 256 for i in range(300 * 1024))
            asset = cluster.root / f"scale-asset-{idx}.bin"
            asset.write_bytes(data)
            made = primary.post("/api/catalog/collections/local", {
                "title": f"Scale Collection {idx}",
                "files": [{
                    "path": str(asset),
                    "collection_path": f"media/scale-{idx}.bin",
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            if not made.get("ok"):
                raise PeerError(f"failed to create collection: {made}")
            primary.post("/api/catalog/posts", {
                "text": f"scale post {idx}",
                "media": [{
                    "collection": made["id"],
                    "path": f"media/scale-{idx}.bin",
                    "name": f"scale-{idx}.bin",
                    "size": len(data),
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            collections.append(made["id"])
            return made

        add_collection(0)
        ready_file = cluster.root / "autoscale-ready.json"
        log_path = cluster.root / "autoscale-pool.log"
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "1",
            "--min-workers", "1",
            "--max-workers", "3",
            "--auto-scale",
            "--collections-per-worker", "3",
            "--scale-interval", "0.3",
            "--workers-dir", str(cluster.root / "workers"),
            "--ready-file", str(ready_file),
        ], stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        log.close()

        def read_status():
            if script_proc.poll() is not None:
                tail = log_path.read_text(errors="replace")[-2000:]
                raise PeerError(f"worker pool exited early ({script_proc.returncode}):\n{tail}")
            if ready_file.exists():
                return json.loads(ready_file.read_text(encoding="utf-8"))
            return None

        initial = wait_until(read_status, timeout=60, description="initial ready")
        check(len(initial["workers"]) == 1 and len(initial["assignments"]) == 1,
              "auto-scaler starts with one worker for one collection")

        for idx in range(1, 9):
            add_collection(idx)

        def scaled():
            st = read_status()
            if st and len(st["workers"]) == 3 and len(st["assignments"]) == 9:
                return st
            return None

        final = wait_until(scaled, timeout=90, description="auto-scale to three workers")
        check(final["revision"] > initial["revision"],
              "scale-up published a new pool revision")
        check(len(final["assignments"]) == 9,
              "all nine collections assigned after scale-up")
        assigned_workers = {wid for wids in final["assignments"].values() for wid in wids}
        check(len(assigned_workers) >= 2,
              f"collections distributed across multiple auto-scaled workers: {sorted(assigned_workers)}")

        status = primary.get("/api/workers")
        check(len(status["workers"]) == 3,
              "primary directory contains three auto-scaled workers")
        plan = primary.get(
            "/api/workers/autoscale-plan?collections_per_worker=3&min_workers=1&max_workers=3")
        check(plan["ok"] and plan["collections"] == 9 and
              plan["desired_workers"] == 3 and plan["current_workers"] == 3 and
              plan["action"] == "none",
              "primary autoscale plan reflects collections and current workers")
        directory = primary.get("/api/workers/directory")["directory"]
        check(len(directory["workers"]) == 3,
              "signed directory advertises the scaled worker set")
        worker_urls = {w["id"]: w["http_url"] for w in final["workers"]}
        for cid, wids in final["assignments"].items():
            wid = wids[0]
            url = worker_urls[wid] + f"/api/catalog/collections/{cid}"
            d = json.loads(urllib.request.urlopen(url, timeout=5).read().decode("utf-8"))
            if not (d.get("blocks_known") and
                    d.get("blocks_present", 0) >= d.get("block_count", 1)):
                raise PeerError(f"worker {wid} has not fetched assigned collection {cid}")
        check(True, "all placement-assigned workers fetched their collections")

        print("validation_workers_autoscale: all checks passed", flush=True)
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
        print(f"validation_workers_autoscale error: {exc}", file=sys.stderr)
        sys.exit(1)
