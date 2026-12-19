#!/usr/bin/env python3
"""Redesign-only validation for local auto-deployed worker nodes.

Spins up primary + follower, publishes catalog collections, launches
scripts/peeria-worker-pool.py to spawn/enroll/assign two independent worker
processes, then stops the primary and verifies the follower fetches the
collection from an auto-deployed worker via relayed provider hints.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import Cluster, PeerError, wait_until  # noqa: E402


def check(condition, message):
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def fetch_file(node, collection, path):
    url = node.base_url + f"/api/catalog/collections/{collection}/files/{path}"
    try:
        with urllib.request.urlopen(url, timeout=5) as resp:
            return resp.read()
    except urllib.error.HTTPError:
        return None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    parser.add_argument("--worker-pool-script", required=True)
    args = parser.parse_args()

    cluster = Cluster(args.p2ppd)
    script_proc = None
    try:
        primary = cluster.add_node("Auto-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        follower = cluster.add_node("Auto-Follower", role="follower",
                                    extra_args=["--no-lan-discovery"])
        cluster.start_all()
        primary_pk = primary.identity_pk()
        follower_pk = follower.identity_pk()
        primary.connect_mutual(follower)
        primary.connect_contact_addr(follower_pk, "127.0.0.1",
                                     follower.listen_port)
        follower.connect_contact_addr(primary_pk, "127.0.0.1",
                                      primary.listen_port)
        primary.wait_peers(1, timeout=30)
        follower.wait_peers(1, timeout=30)

        collections = {}
        for idx in range(2):
            data = bytes((i * 13 + idx * 7) % 256 for i in range(400 * 1024))
            asset = cluster.root / f"worker-asset-{idx}.bin"
            asset.write_bytes(data)
            made = primary.post("/api/catalog/collections/local", {
                "title": f"Worker Collection {idx}",
                "files": [{
                    "path": str(asset),
                    "collection_path": f"media/asset-{idx}.bin",
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            check(made["ok"] and made["block_count"] == 2,
                  f"primary created collection {idx}")
            primary.post("/api/catalog/posts", {
                "text": f"worker collection post {idx}",
                "media": [{
                    "collection": made["id"],
                    "path": f"media/asset-{idx}.bin",
                    "name": f"asset-{idx}.bin",
                    "size": len(data),
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            collections[made["id"]] = (data, f"media/asset-{idx}.bin")

        ready_file = cluster.root / "workers-ready.json"
        worker_log = cluster.root / "worker-pool.log"
        log = open(worker_log, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "2",
            "--workers-dir", str(cluster.root / "workers"),
            "--replicas", "1",
            "--ready-file", str(ready_file),
        ], stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        log.close()

        def ready():
            if script_proc.poll() is not None:
                tail = worker_log.read_text(errors="replace")[-2000:]
                raise PeerError(f"worker pool exited early ({script_proc.returncode}):\n{tail}")
            if ready_file.exists():
                return json.loads(ready_file.read_text(encoding="utf-8"))
            return None

        summary = wait_until(ready, timeout=60, description="worker pool ready")
        check(len(summary["workers"]) == 2 and
              all(w.get("identity_pk") and w.get("device_pk")
                  for w in summary["workers"]),
              "supervisor spawned and enrolled two independent worker nodes")
        assigned_ids = {wid for wids in summary["assignments"].values() for wid in wids}
        check(len(summary["assignments"]) == len(collections) and
              len(assigned_ids) >= 1,
              "supervisor assigned collections through placement")
        worker_pk_by_id = {w["id"]: w["identity_pk"] for w in summary["workers"]}
        worker_pks = set(worker_pk_by_id.values())

        workers_status = primary.get("/api/workers")
        check(len(workers_status["workers"]) == 2 and
              {w.get("identity_pk") for w in workers_status["workers"]} == worker_pks,
              "primary worker directory contains both auto-deployed workers")
        directory = primary.get("/api/workers/directory")["directory"]
        check(len(directory["workers"]) == 2 and
              all(w.get("identity_pk") in worker_pks for w in directory["workers"]),
              "signed worker directory advertises independent worker identities")

        # Wait for worker provider hints to be relayed to the follower and for
        # the follower's catalog manifest/block index.
        wait_until(
            lambda: any(p.get("provider") in worker_pks
                        for p in follower.get("/api/catalog/content/status")["providers"]),
            timeout=30, description="follower learns worker providers via PEX")
        check(True, "follower receives relayed provider hints for auto workers")

        cid = next(c for c in summary["assignments"]
                   if any(w in assigned_ids for w in summary["assignments"][c]))
        data, path = collections[cid]
        wait_until(
            lambda: (lambda d: d.get("blocks_known") and d.get("block_count") == 2)(
                follower.get(f"/api/catalog/collections/{cid}")),
            timeout=30, description="follower syncs collection manifest")
        assigned_pks = {worker_pk_by_id[wid]
                        for wid in summary["assignments"][cid]
                        if wid in worker_pk_by_id}
        check(bool(assigned_pks), "collection has an assigned worker")

        # Stop the primary; the follower must reach the auto-deployed worker.
        primary.stop()
        fetch = follower.post(f"/api/catalog/collections/{cid}/fetch", {})
        check(fetch["ok"] and fetch["requested_blocks"] == 2 and
              any(p in assigned_pks for p in fetch["providers_used"]),
              f"follower schedules an auto worker and auto-connects: {fetch}")
        wait_until(lambda: fetch_file(follower, cid, path) == data, timeout=30,
                   description="follower downloads from auto worker")
        check(True, "follower downloads collection from auto-deployed worker after primary stops")

        worker_info = next(w for w in summary["workers"]
                           if w["id"] in summary["assignments"][cid])
        status = urllib.request.urlopen(
            worker_info["http_url"] + "/api/catalog/content/status", timeout=5).read()
        wstat = json.loads(status.decode("utf-8"))
        check(wstat["blocks_served"] >= 1,
              "auto-deployed worker served blocks to the follower")

        print("validation_workers: all checks passed", flush=True)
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
        print(f"validation_workers error: {exc}", file=sys.stderr)
        sys.exit(1)
