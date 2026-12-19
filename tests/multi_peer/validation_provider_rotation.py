#!/usr/bin/env python3
"""Redesign-only validation for live provider credential rotation via env file."""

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
        primary = cluster.add_node("Rotation-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        collections = {}

        def publish(idx: int):
            asset = cluster.root / f"rotation-asset-{idx}.bin"
            data = bytes((i * 43 + idx * 11) % 256 for i in range(300 * 1024))
            asset.write_bytes(data)
            made = primary.post("/api/catalog/collections/local", {
                "title": f"Rotation Collection {idx}",
                "files": [{
                    "path": str(asset),
                    "collection_path": f"media/rotation-{idx}.bin",
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            check(made["ok"], f"primary created collection {idx}")
            primary.post("/api/catalog/posts", {
                "text": f"rotation collection post {idx}",
                "media": [{
                    "collection": made["id"],
                    "path": f"media/rotation-{idx}.bin",
                    "name": f"rotation-{idx}.bin",
                    "size": len(data),
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            collections[made["id"]] = f"media/rotation-{idx}.bin"

        def feed_has(wanted: int):
            feed = primary.get("/api/catalog/feed?limit=200")
            found = set()
            for entry in feed.get("entries", []):
                for media in entry.get("media", []):
                    cid = media.get("collection", "")
                    if cid in collections:
                        found.add(cid)
            return len(found) >= wanted

        publish(0)
        wait_until(lambda: feed_has(1), timeout=15,
                   description="first catalog post sealed into feed")
        check(True, "first collection sealed before initial provisioning")

        env_path = cluster.root / "rotation.env"
        env_path.write_text("PEERIA_PROVIDER_SECRET=token-alpha\n", encoding="utf-8")
        token_log = cluster.root / "rotation-tokens.log"
        audit_path = cluster.root / "rotation-audit.jsonl"
        ready_file = cluster.root / "rotation-ready.json"
        log_path = cluster.root / "rotation-pool.log"
        mock = str(Path(args.mock_provisioner).resolve())
        command = (
            f"{sys.executable} {mock} "
            f"--placement-provider cloud-rot --placement-region eu-central "
            f"--record-env PEERIA_PROVIDER_SECRET={token_log}")
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "1",
            "--min-workers", "1",
            "--max-workers", "2",
            "--auto-scale",
            "--collections-per-worker", "1",
            "--scale-interval", "0.3",
            "--provisioner", "command",
            "--provisioner-command", command,
            "--provisioner-env-file", str(env_path),
            "--audit-log", str(audit_path),
            "--workers-dir", str(cluster.root / "rotation-workers"),
            "--ready-file", str(ready_file),
        ], stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        log.close()

        def summary_now():
            if script_proc.poll() is not None:
                tail = log_path.read_text(errors="replace")[-3000:]
                raise PeerError(f"worker pool exited early:\n{tail}")
            if ready_file.exists():
                return json.loads(ready_file.read_text(encoding="utf-8"))
            return None

        summary = wait_until(summary_now, timeout=60,
                             description="rotation pool ready")
        check(len(summary["workers"]) == 1 and
              token_log.read_text(encoding="utf-8").splitlines() == ["token-alpha"],
              "initial worker provisioned with original env-file credential")

        # Rotate the credential file atomically while the supervisor keeps running.
        tmp_env = env_path.with_suffix(".tmp")
        tmp_env.write_text("PEERIA_PROVIDER_SECRET=token-beta\n", encoding="utf-8")
        tmp_env.replace(env_path)

        publish(1)
        wait_until(lambda: feed_has(2), timeout=15,
                   description="second catalog post sealed into feed")

        def scaled():
            data = summary_now()
            if not data:
                return None
            if len(data.get("workers", [])) >= 2 and \
               len(data.get("assignments", {})) >= 2:
                return data
            return None

        summary2 = wait_until(scaled, timeout=60,
                              description="rotation pool scales to second worker")
        check(len(summary2["workers"]) == 2,
              "supervisor auto-scaled to two workers without restarting")
        tokens = token_log.read_text(encoding="utf-8").splitlines()
        check(tokens == ["token-alpha", "token-beta"],
              "new worker used rotated credential from env file")
        audit_text = audit_path.read_text(encoding="utf-8")
        events = [json.loads(line) for line in audit_text.splitlines() if line.strip()]
        reloads = [e for e in events if e.get("event") == "credentials_reloaded"]
        check(len(reloads) == 1 and
              reloads[0].get("keys") == ["PEERIA_PROVIDER_SECRET"],
              "audit log records credential reload with changed key names")
        check("token-alpha" not in audit_text and "token-beta" not in audit_text,
              "audit log never records credential values")

        directory = primary.get("/api/workers/directory")["directory"]
        check(len(directory["workers"]) == 2 and
              {w.get("provider") for w in directory["workers"]} == {"cloud-rot"},
              "both workers enrolled with provisioner placement metadata")
        for cid, path in collections.items():
            placement = primary.get(
                f"/api/catalog/collections/{cid}/placement?replicas=1")
            if not placement.get("replicas"):
                raise PeerError(f"collection {cid[:8]} has no placement")
            wid = placement["replicas"][0]["worker"]
            worker = next(w for w in summary2["workers"] if w["id"] == wid)
            coll = json.loads(urllib.request.urlopen(
                worker["http_url"] + f"/api/catalog/collections/{cid}",
                timeout=5).read().decode("utf-8"))
            if not (coll.get("blocks_known") and
                    coll.get("blocks_present", 0) >= coll.get("block_count", 1)):
                raise PeerError(f"worker {wid} did not fetch collection {cid[:8]}")
        check(True, "workers fetched assigned collections after credential rotation")

        script_proc.terminate()
        script_proc.wait(timeout=25)
        script_proc = None
        time.sleep(0.5)
        for worker in summary2["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("rotation worker still reachable after shutdown")
            except PeerError:
                raise
            except Exception:
                pass
        audit_text = audit_path.read_text(encoding="utf-8")
        events = [json.loads(line) for line in audit_text.splitlines() if line.strip()]
        check(sum(1 for e in events if e.get("event") == "worker_destroyed") == 2,
              "both rotated-credential workers were destroyed on shutdown")
        print("validation_provider_rotation: all checks passed", flush=True)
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
        print(f"validation_provider_rotation error: {exc}", file=sys.stderr)
        sys.exit(1)
