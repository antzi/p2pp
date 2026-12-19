#!/usr/bin/env python3
"""Redesign-only validation for the external command provisioner protocol."""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
import urllib.request
from datetime import datetime, timezone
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
        audit_path = cluster.root / "provider-audit.jsonl"
        budget_path = cluster.root / "provider-budget.json"
        env_path = cluster.root / "provider.env"
        secret = "provider-secret-7f3a9c"
        env_path.write_text(
            "# provider credentials (passed only to provider command)\n"
            f"export PEERIA_PROVIDER_SECRET='{secret}'\n", encoding="utf-8")
        command = f"{sys.executable} {Path(args.mock_provisioner).resolve()}"
        prov_env = os.environ.copy()
        prov_env["PEERIA_MOCK_EXPECT_SECRET"] = secret
        prov_env["PEERIA_MOCK_FORBID_ARGV"] = secret

        def start_pool(ready: Path, log_file: Path, count: int,
                       workers_dir: Path, extra: list[str]) -> subprocess.Popen:
            log = open(log_file, "wb")
            proc = subprocess.Popen([
                sys.executable, str(Path(args.worker_pool_script).resolve()),
                "--primary-url", primary.base_url,
                "--p2ppd", str(cluster.p2ppd),
                "--count", str(count),
                "--provisioner", "command",
                "--provisioner-command", command,
                "--provisioner-env-file", str(env_path),
                "--audit-log", str(audit_path),
                "--daily-provision-limit", "2",
                "--budget-file", str(budget_path),
                "--workers-dir", str(workers_dir),
                "--ready-file", str(ready),
            ] + extra, stdout=log, stderr=subprocess.STDOUT,
                stdin=subprocess.DEVNULL, env=prov_env)
            log.close()
            return proc

        script_proc = start_pool(ready_file, log_path, 3,
                                 cluster.root / "provider-workers", [])

        def wait_ready(proc: subprocess.Popen, ready: Path, log_file: Path):
            def poll():
                if proc.poll() is not None:
                    tail = log_file.read_text(errors="replace")[-2000:]
                    raise PeerError(f"worker pool exited early:\n{tail}")
                if ready.exists():
                    return json.loads(ready.read_text(encoding="utf-8"))
                return None
            return wait_until(poll, timeout=60, description="provider pool ready")

        summary = wait_ready(script_proc, ready_file, log_path)
        check(len(summary["workers"]) == 2 and
              all(w["endpoints"][0].startswith("tcp://") for w in summary["workers"]),
              "command provisioner loaded env-file credentials and budget capped 3 -> 2 workers")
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
            except PeerError:
                raise
            except Exception:
                pass
        check(True, "command provisioner destroyed workers on supervisor shutdown")

        audit_text = audit_path.read_text(encoding="utf-8")
        events = [json.loads(line) for line in audit_text.splitlines() if line.strip()]
        event_names = [e.get("event") for e in events]
        check(all(name in event_names for name in [
            "supervisor_start", "provisioned", "enrolled", "connected",
            "assigned", "pool_ready", "worker_destroyed", "budget_blocked",
            "supervisor_stop",
        ]), "audit log records provisioning, budget block and cleanup events")
        check(event_names.count("provisioned") == 2 and
              event_names.count("worker_destroyed") == 2,
              "audit log counts provisions and worker destruction")
        check(secret not in audit_text,
              "audit log does not contain provider env-file secrets")
        budget = json.loads(budget_path.read_text(encoding="utf-8"))
        today = datetime.now(timezone.utc).date().isoformat()
        check(budget.get("day") == today and budget.get("provisions") == 2,
              "daily provision budget persisted with UTC day and count")

        # Second run with the same budget file cannot provision more today.
        ready2 = cluster.root / "provider-ready-2.json"
        log2 = cluster.root / "provider-pool-2.log"
        script_proc = start_pool(ready2, log2, 1,
                                 cluster.root / "provider-workers-2",
                                 ["--max-collections", "0"])
        summary2 = wait_ready(script_proc, ready2, log2)
        check(summary2["workers"] == [],
              "persisted daily budget blocks provisioning across supervisor restarts")
        script_proc.terminate()
        script_proc.wait(timeout=20)
        script_proc = None

        # A new UTC day resets the persisted budget counter.
        budget_path.write_text(json.dumps({
            "day": "2000-01-01", "provisions": 2,
        }), encoding="utf-8")
        ready3 = cluster.root / "provider-ready-3.json"
        log3 = cluster.root / "provider-pool-3.log"
        script_proc = start_pool(ready3, log3, 1,
                                 cluster.root / "provider-workers-3",
                                 ["--max-collections", "0"])
        summary3 = wait_ready(script_proc, ready3, log3)
        check(len(summary3["workers"]) == 1,
              "daily budget resets for a new UTC day")
        script_proc.terminate()
        script_proc.wait(timeout=20)
        script_proc = None
        time.sleep(0.5)
        for worker in summary3["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("reset-day worker still running after supervisor stop")
            except PeerError:
                raise
            except Exception:
                pass
        budget = json.loads(budget_path.read_text(encoding="utf-8"))
        check(budget.get("day") == today and budget.get("provisions") == 1,
              "budget file records new-day provision count")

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
