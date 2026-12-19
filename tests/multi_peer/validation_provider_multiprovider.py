#!/usr/bin/env python3
"""Redesign-only validation for multi-provider worker pools and placement."""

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
        primary = cluster.add_node("Multi-Provider-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        collections = {}
        for idx in range(2):
            asset = cluster.root / f"multi-asset-{idx}.bin"
            data = bytes((i * 41 + idx * 17) % 256 for i in range(300 * 1024))
            asset.write_bytes(data)
            made = primary.post("/api/catalog/collections/local", {
                "title": f"Multi Provider Collection {idx}",
                "files": [{
                    "path": str(asset),
                    "collection_path": f"media/multi-{idx}.bin",
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            check(made["ok"], f"primary created collection {idx}")
            primary.post("/api/catalog/posts", {
                "text": f"multi provider collection post {idx}",
                "media": [{
                    "collection": made["id"],
                    "path": f"media/multi-{idx}.bin",
                    "name": f"multi-{idx}.bin",
                    "size": len(data),
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            collections[made["id"]] = True

        def feed_ready():
            feed = primary.get("/api/catalog/feed?limit=200")
            found = set()
            for entry in feed.get("entries", []):
                for media in entry.get("media", []):
                    cid = media.get("collection", "")
                    if cid in collections:
                        found.add(cid)
            return found == set(collections.keys())

        wait_until(feed_ready, timeout=15,
                   description="catalog posts sealed into feed")
        check(True, "catalog feed exposes both collections before provisioning")

        mock = str(Path(args.mock_provisioner).resolve())
        cmd_a = (f"{sys.executable} {mock} --placement-provider cloud-a "
                 f"--placement-region us-east --placement-host cloud-a-node")
        cmd_b = (f"{sys.executable} {mock} --placement-provider cloud-b "
                 f"--placement-region eu-west --placement-host cloud-b-node")
        ready_file = cluster.root / "multi-ready.json"
        log_path = cluster.root / "multi-pool.log"
        audit_path = cluster.root / "multi-audit.jsonl"
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "2",
            "--replicas", "2",
            "--provisioner", "command",
            "--provisioner-command", cmd_a,
            "--provisioner-command", cmd_b,
            "--audit-log", str(audit_path),
            "--workers-dir", str(cluster.root / "multi-workers"),
            "--ready-file", str(ready_file),
        ], stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        log.close()

        def ready():
            if script_proc.poll() is not None:
                tail = log_path.read_text(errors="replace")[-3000:]
                raise PeerError(f"worker pool exited early:\n{tail}")
            if ready_file.exists():
                return json.loads(ready_file.read_text(encoding="utf-8"))
            return None

        summary = wait_until(ready, timeout=60, description="multi-provider pool ready")
        check(len(summary["workers"]) == 2 and
              all(len(wids) == 2 and len(set(wids)) == 2
                  for wids in summary["assignments"].values()) and
              len(summary["assignments"]) == 2,
              "worker pool round-robined providers and assigned two replicas per collection")
        directory = primary.get("/api/workers/directory")["directory"]
        dir_workers = directory["workers"]
        check({w.get("provider") for w in dir_workers} == {"cloud-a", "cloud-b"} and
              {w.get("region") for w in dir_workers} == {"us-east", "eu-west"} and
              {w.get("host") for w in dir_workers} == {"cloud-a-node", "cloud-b-node"},
              "signed worker directory records both providers, regions and hosts")
        status = primary.get("/api/workers")
        failure_domains = {w.get("failure_domain", "") for w in status["workers"]}
        check(len(failure_domains) == 2 and
              any("provider=cloud-a" in fd and "region=us-east" in fd
                  for fd in failure_domains) and
              any("provider=cloud-b" in fd and "region=eu-west" in fd
                  for fd in failure_domains),
              "multi-provider workers expose distinct provider/region failure domains")
        for cid in collections:
            placement = primary.get(
                f"/api/catalog/collections/{cid}/placement?replicas=2")
            check(placement["ok"] and len(placement["replicas"]) == 2 and
                  placement["replicas"][0]["failure_domain"] !=
                  placement["replicas"][1]["failure_domain"],
                  f"placement spreads collection {cid[:8]} across provider domains")
        for worker in summary["workers"]:
            for cid in collections:
                coll = json.loads(urllib.request.urlopen(
                    worker["http_url"] + f"/api/catalog/collections/{cid}",
                    timeout=5).read().decode("utf-8"))
                if not (coll.get("blocks_known") and
                        coll.get("blocks_present", 0) >= coll.get("block_count", 1)):
                    raise PeerError(
                        f"worker {worker['id']} did not fetch collection {cid[:8]}")
        check(True, "both provider workers fetched all placement-assigned collections")

        script_proc.terminate()
        script_proc.wait(timeout=25)
        script_proc = None
        time.sleep(0.5)
        for worker in summary["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("multi-provider worker still reachable after shutdown")
            except PeerError:
                raise
            except Exception:
                pass
        check(True, "multi-provider provisioners destroyed their workers on shutdown")
        audit = audit_path.read_text(encoding="utf-8")
        check('"event": "provisioned"' in audit and
              '"event": "worker_destroyed"' in audit,
              "multi-provider lifecycle events are audited")
        print("validation_provider_multiprovider: all checks passed", flush=True)
        return 0
    finally:
        if script_proc is not None and script_proc.poll() is None:
            script_proc.terminate()
            try:
                script_proc.wait(timeout=25)
            except subprocess.TimeoutExpired:
                script_proc.kill()
                script_proc.wait(timeout=5)
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_provider_multiprovider error: {exc}", file=sys.stderr)
        sys.exit(1)
