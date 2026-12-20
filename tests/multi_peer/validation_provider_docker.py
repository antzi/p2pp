#!/usr/bin/env python3
"""Redesign-only validation for scripts/provisioner-docker.py (requires Docker)."""

from __future__ import annotations

import argparse
import json
import os
import shlex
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


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    parser.add_argument("--worker-pool-script", required=True)
    parser.add_argument("--docker-provisioner", required=True)
    parser.add_argument("--image", default="peeria-worker:validation")
    args = parser.parse_args()

    cluster = Cluster(args.p2ppd)
    script_proc = None
    try:
        primary = cluster.add_node("Docker-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        asset = cluster.root / "docker-asset.bin"
        data = bytes((i * 19 + 1) % 256 for i in range(300 * 1024))
        asset.write_bytes(data)
        made = primary.post("/api/catalog/collections/local", {
            "title": "Docker Provider Collection",
            "files": [{
                "path": str(asset),
                "collection_path": "media/docker.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(made["ok"], "primary created collection")
        primary.post("/api/catalog/posts", {
            "text": "docker provider collection post",
            "media": [{
                "collection": made["id"], "path": "media/docker.bin",
                "name": "docker.bin", "size": len(data),
                "mime": "application/octet-stream", "kind": "file",
            }],
        })

        ready_file = cluster.root / "docker-ready.json"
        log_path = cluster.root / "docker-pool.log"
        provisioner = (f"{sys.executable} {Path(args.docker_provisioner).resolve()} "
                       f"--image {args.image}")
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "2",
            "--provisioner", "command",
            "--provisioner-command", provisioner,
            "--workers-dir", str(cluster.root / "docker-workers"),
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

        summary = wait_until(ready, timeout=90, description="docker worker pool ready")
        check(len(summary["workers"]) == 2 and
              all(w["endpoints"][0].startswith("tcp://127.0.0.1:")
                  for w in summary["workers"]),
              "docker provisioner started two worker containers")
        docker_bin = shlex.split(os.environ.get("PEERIA_DOCKER_BIN", "docker"))
        tokens_by_worker = {}
        args_by_worker = {}
        for worker in summary["workers"]:
            ps = subprocess.run(
                docker_bin + ["ps", "-q", "--filter",
                              f"label=peeria.worker_id={worker['id']}"],
                capture_output=True, text=True, timeout=30)
            cid = next((line.strip() for line in ps.stdout.splitlines()
                        if line.strip()), "")
            token = ""
            args_json = ""
            if cid:
                inspect = subprocess.run(
                    docker_bin + ["inspect", "--format",
                                  "{{json .Config.Env}}", cid],
                    capture_output=True, text=True, timeout=30)
                try:
                    for entry in json.loads(inspect.stdout or "[]"):
                        if isinstance(entry, str) and entry.startswith("PEERIA_API_TOKEN="):
                            token = entry.split("=", 1)[1]
                except Exception:
                    token = ""
                args_proc = subprocess.run(
                    docker_bin + ["inspect", "--format", "{{json .Args}}", cid],
                    capture_output=True, text=True, timeout=30)
                args_json = args_proc.stdout
            tokens_by_worker[worker["id"]] = token
            args_by_worker[worker["id"]] = args_json
        check(all(bool(tokens_by_worker.get(w["id"])) and
                  tokens_by_worker[w["id"]] not in args_by_worker.get(w["id"], "")
                  for w in summary["workers"]),
              "docker worker containers receive per-worker token via env, not argv")
        unauth_denied = True
        auth_ok = True
        for worker in summary["workers"]:
            token = tokens_by_worker.get(worker["id"], "")
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/state", timeout=3)
                unauth_denied = False
            except urllib.error.HTTPError as exc:
                if exc.code != 401:
                    unauth_denied = False
            except Exception:
                unauth_denied = False
            req = urllib.request.Request(
                worker["http_url"] + "/api/state",
                headers={"X-Peeria-Token": token} if token else {})
            try:
                with urllib.request.urlopen(req, timeout=3) as resp:
                    if resp.status != 200:
                        auth_ok = False
            except Exception:
                auth_ok = False
        check(unauth_denied and auth_ok,
              "docker worker HTTP API rejects missing token and accepts per-worker token")
        status = primary.get("/api/workers")
        check(len(status["workers"]) == 2,
              "docker workers enrolled in primary directory")
        directory = primary.get("/api/workers/directory")["directory"]
        check(all(w.get("provider") == "docker" and w.get("host")
                  for w in directory["workers"]) and
              all("provider=docker" in w.get("failure_domain", "")
                  for w in status["workers"]),
              "signed worker directory records Docker provider and host failure domain")
        for cid, wids in summary["assignments"].items():
            worker = next(w for w in summary["workers"] if w["id"] == wids[0])
            token = tokens_by_worker.get(worker["id"], "")
            req = urllib.request.Request(
                worker["http_url"] + f"/api/catalog/collections/{cid}",
                headers={"X-Peeria-Token": token} if token else {})
            body = urllib.request.urlopen(req, timeout=5).read()
            coll = json.loads(body.decode("utf-8"))
            if not (coll.get("blocks_known") and
                    coll.get("blocks_present", 0) >= coll.get("block_count", 1)):
                raise PeerError("docker worker did not fetch assigned collection")
        check(True, "docker worker fetched placement-assigned collection")

        script_proc.terminate()
        script_proc.wait(timeout=25)
        script_proc = None
        time.sleep(0.5)
        for worker in summary["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("docker worker still reachable after supervisor stop")
            except PeerError:
                raise
            except Exception:
                pass
        check(True, "docker provisioner removed worker containers on shutdown")
        print("validation_provider_docker: all checks passed", flush=True)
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
        print(f"validation_provider_docker error: {exc}", file=sys.stderr)
        sys.exit(1)
