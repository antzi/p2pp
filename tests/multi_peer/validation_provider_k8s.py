#!/usr/bin/env python3
"""Redesign-only validation for scripts/provisioner-k8s.py using mock_kubectl."""

from __future__ import annotations

import argparse
import json
import os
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
    parser.add_argument("--k8s-provisioner", required=True)
    parser.add_argument("--mock-kubectl", required=True)
    args = parser.parse_args()

    cluster = Cluster(args.p2ppd)
    script_proc = None
    try:
        primary = cluster.add_node("K8s-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        asset = cluster.root / "k8s-asset.bin"
        data = bytes((i * 23 + 11) % 256 for i in range(300 * 1024))
        asset.write_bytes(data)
        made = primary.post("/api/catalog/collections/local", {
            "title": "K8s Provider Collection",
            "files": [{
                "path": str(asset),
                "collection_path": "media/k8s.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(made["ok"], "primary created collection")
        primary.post("/api/catalog/posts", {
            "text": "k8s provider collection post",
            "media": [{
                "collection": made["id"], "path": "media/k8s.bin",
                "name": "k8s.bin", "size": len(data),
                "mime": "application/octet-stream", "kind": "file",
            }],
        })

        ready_file = cluster.root / "k8s-ready.json"
        log_path = cluster.root / "k8s-pool.log"
        kubectl_state = cluster.root / "mock-kubectl-state"
        host_root = cluster.root / "k8s-host"
        mock_kubectl = f"{sys.executable} {Path(args.mock_kubectl).resolve()}"
        provisioner_cmd = (
            f"{sys.executable} {Path(args.k8s_provisioner).resolve()} "
            f"--kubectl {json.dumps(mock_kubectl)} "
            f"--image peeria-worker:validation "
            f"--host-root {host_root} --prepare-host-dir")
        env = os.environ.copy()
        env["PEERIA_MOCK_P2PPD"] = str(cluster.p2ppd)
        env["PEERIA_MOCK_KUBECTL_STATE"] = str(kubectl_state)
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "2",
            "--provisioner", "command",
            "--provisioner-command", provisioner_cmd,
            "--workers-dir", str(cluster.root / "k8s-workers"),
            "--ready-file", str(ready_file),
        ], stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, env=env)
        log.close()

        def ready():
            if script_proc.poll() is not None:
                tail = log_path.read_text(errors="replace")[-3000:]
                raise PeerError(f"worker pool exited early:\n{tail}")
            if ready_file.exists():
                return json.loads(ready_file.read_text(encoding="utf-8"))
            return None

        summary = wait_until(ready, timeout=60, description="k8s worker pool ready")
        check(len(summary["workers"]) == 2 and
              all(w["endpoints"][0].startswith("tcp://127.0.0.1:")
                  for w in summary["workers"]),
              "k8s provisioner applied two worker pods (mock kubectl)")
        status = primary.get("/api/workers")
        check(len(status["workers"]) == 2,
              "k8s workers enrolled in primary directory")
        directory = primary.get("/api/workers/directory")["directory"]
        check(all(w.get("provider") == "kubernetes" and w.get("host") == "kubernetes"
                  for w in directory["workers"]) and
              all("provider=kubernetes" in w.get("failure_domain", "")
                  for w in status["workers"]),
              "signed worker directory records Kubernetes provider and host failure domain")
        def worker_token(worker_id: str) -> str:
            for pf in kubectl_state.glob("*.pid"):
                if worker_id not in pf.name:
                    continue
                try:
                    pid = int(pf.read_text().strip())
                    raw = Path(f"/proc/{pid}/environ").read_bytes()
                except Exception:
                    continue
                for item in raw.split(b"\0"):
                    if item.startswith(b"PEERIA_API_TOKEN="):
                        return item.split(b"=", 1)[1].decode()
            return ""

        for cid, wids in summary["assignments"].items():
            worker = next(w for w in summary["workers"] if w["id"] == wids[0])
            token = worker_token(worker["id"])
            req = urllib.request.Request(
                worker["http_url"] + f"/api/catalog/collections/{cid}",
                headers={"X-Peeria-Token": token} if token else {})
            coll = json.loads(urllib.request.urlopen(req,
                                                     timeout=5).read().decode("utf-8"))
            if not (coll.get("blocks_known") and
                    coll.get("blocks_present", 0) >= coll.get("block_count", 1)):
                raise PeerError("k8s worker did not fetch assigned collection")
        check(True, "k8s worker fetched placement-assigned collection")
        pid_files = list(kubectl_state.glob("*.pid")) if kubectl_state.exists() else []
        check(len(pid_files) == 2, "mock kubectl launched two worker processes")

        script_proc.terminate()
        script_proc.wait(timeout=25)
        script_proc = None
        time.sleep(0.5)
        for worker in summary["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("k8s worker still reachable after supervisor stop")
            except PeerError:
                raise
            except Exception:
                pass
        remaining = list(kubectl_state.glob("*.pid")) if kubectl_state.exists() else []
        check(not remaining, "k8s provisioner deleted pods/processes on shutdown")
        print("validation_provider_k8s: all checks passed", flush=True)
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
        print(f"validation_provider_k8s error: {exc}", file=sys.stderr)
        sys.exit(1)
