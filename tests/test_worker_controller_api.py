#!/usr/bin/env python3
"""Integration checks for the primary node child-worker controller API."""

from __future__ import annotations

import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MOCK_PROVISIONER = ROOT / "tests" / "multi_peer" / "mock_local_provisioner.py"
SECRET = "top-secret-provider-token-value"


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


class Primary:
    def __init__(self, p2ppd: str, data_dir: str, extra_args: list[str]):
        self.p2ppd = p2ppd
        self.data_dir = data_dir
        self.http = free_port()
        self.tcp = free_port()
        self.udp = free_port(socket.SOCK_DGRAM)
        self.token = "controller-test-token"
        self.proc = None
        self.extra_args = extra_args

    def start(self):
        cmd = [
            self.p2ppd, "--data-dir", self.data_dir,
            "--http-bind", "127.0.0.1", "--http-port", str(self.http),
            "--listen-port", str(self.tcp), "--dht-port", str(self.udp),
            "--no-lan-discovery", "--no-upnp", "--log-level", "warn",
            "--token", self.token,
        ] + self.extra_args
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                                     stderr=subprocess.DEVNULL)
        self.base = f"http://127.0.0.1:{self.http}"
        deadline = time.time() + 25
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(self.base + "/api/health", timeout=1) as r:
                    if json.load(r).get("ok"):
                        return
            except Exception:
                pass
            time.sleep(0.1)
        raise RuntimeError("p2ppd primary did not become healthy")

    def stop(self):
        if self.proc is None:
            return
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        self.proc = None

    def req(self, path, body=None, method=None, token=True):
        data = json.dumps(body).encode() if body is not None else None
        headers = {"Content-Type": "application/json"} if data is not None else {}
        if token:
            headers["X-Peeria-Token"] = self.token
        req = urllib.request.Request(
            self.base + path, data=data,
            method=method or ("POST" if data is not None else "GET"),
            headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=20) as resp:
                return resp.status, json.loads(resp.read() or b"{}")
        except urllib.error.HTTPError as exc:
            return exc.code, json.loads(exc.read() or b"{}")

    def wait_job(self, job_id, timeout=60):
        deadline = time.time() + timeout
        job = {}
        while time.time() < deadline:
            status, data = self.req(f"/api/workers/jobs/{job_id}")
            if status == 200:
                job = data.get("job", data)
                if job.get("status") in ("completed", "failed"):
                    return job
            time.sleep(0.2)
        raise RuntimeError(f"job {job_id} did not finish: {job}")

    def cleanup_worker_pids(self):
        state_path = Path(self.data_dir) / "worker_controller.json"
        if state_path.exists():
            try:
                state = json.loads(state_path.read_text())
                for inst in state.get("instances", []):
                    pid = (inst.get("instance") or {}).get("pid")
                    if pid:
                        try:
                            os.kill(int(pid), signal.SIGTERM)
                        except OSError:
                            pass
            except Exception:
                pass


def make_provider_args(record_file: Path, env_file: Path):
    return [
        "--worker-provider",
        f"mock={sys.executable} {MOCK_PROVISIONER.resolve()} "
        f"--placement-provider testcloud --placement-host host-a "
        f"--placement-region reg1 --record-env PEERIA_PROVIDER_SECRET={record_file}",
        "--worker-provisioner-env-file", str(env_file),
        "--worker-primary-host", "127.0.0.1",
    ]


def main():
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-controller-test-"))
    record_file = root / "recorded-env.txt"
    env_file = root / "provider.env"
    env_file.write_text(f"PEERIA_PROVIDER_SECRET={SECRET}\n", encoding="utf-8")
    os.chmod(env_file, 0o600)
    primary = None
    budget_primary = None
    local_primary = None
    try:
        data1 = root / "primary1"
        os.makedirs(data1, exist_ok=True)
        primary = Primary(p2ppd, str(data1), make_provider_args(record_file, env_file))
        primary.start()

        status, _ = primary.req("/api/workers/instances", token=False)
        check(status == 401, "controller API requires the primary API token")
        status, providers = primary.req("/api/workers/providers")
        ids = [p["id"] for p in providers.get("providers", [])]
        check(status == 200 and "local" in ids and "mock" in ids and
              next(p for p in providers["providers"] if p["id"] == "mock")
              .get("credential_env_file_configured") is True,
              "controller lists built-in local and configured provider commands")
        check(SECRET not in json.dumps(providers),
              "provider credentials are not exposed by providers API")

        status, dry = primary.req("/api/workers/deploy", {
            "provider": "mock", "count": 2, "dry_run": True})
        check(status == 200 and dry.get("dry_run") is True and
              dry.get("would_deploy") == 2,
              "deploy dry-run returns a plan without provisioning")
        status, dry_job = primary.req(
            f"/api/workers/jobs/{dry['job']['id']}")
        check(status == 200 and dry_job["job"]["status"] == "completed",
              "dry-run job is recorded as completed")
        status, insts = primary.req("/api/workers/instances")
        check(insts.get("instances") == [],
              "dry-run does not create worker instances")

        status, bad = primary.req("/api/workers/deploy", {
            "provider": "does-not-exist", "count": 1})
        check(status == 400 and "provider" in bad.get("error", ""),
              "deploy rejects unknown providers")
        status, bad = primary.req("/api/workers/deploy", {
            "provider": "mock", "count": 99})
        check(status == 400, "deploy validates worker count")

        asset = root / "controller-asset.bin"
        asset.write_bytes(bytes((i * 23 + 9) % 256 for i in range(300 * 1024)))
        status, made = primary.req("/api/catalog/collections/local", {
            "title": "Controller Test Collection",
            "files": [{
                "path": str(asset),
                "collection_path": "media/controller-asset.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(status == 200 and made.get("ok"), "primary creates test collection")
        collection_id = made["id"]
        primary.req("/api/catalog/posts", {
            "text": "controller collection post",
            "media": [{
                "collection": collection_id,
                "path": "media/controller-asset.bin",
                "name": "controller-asset.bin",
                "size": asset.stat().st_size,
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })

        status, dep = primary.req("/api/workers/deploy", {
            "provider": "mock", "count": 1})
        check(status == 200 and dep["job"]["status"] == "queued",
              "deploy queues an asynchronous job")
        job = primary.wait_job(dep["job"]["id"])
        check(job["status"] == "completed" and job["completed"] == 1,
              "deploy job provisions, enrolls and connects worker")
        status, insts = primary.req("/api/workers/instances")
        check(len(insts["instances"]) == 1, "one managed instance is recorded")
        worker = insts["instances"][0]
        check(worker["id"] == "worker-1" and worker["state"] == "ready" and
              worker["provider"] == "mock" and
              worker["placement_provider"] == "testcloud" and
              worker["host"] == "host-a" and worker["region"] == "reg1",
              "instance records provider, placement failure domain and ready state")
        check(collection_id in worker.get("assigned_collections", []),
              "collection assignment is recorded for managed worker")
        deadline = time.time() + 30
        fetched = False
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(
                        worker["http_url"] + f"/api/catalog/collections/{collection_id}",
                        timeout=5) as resp:
                    info = json.load(resp)
                if (info.get("blocks_known") and
                        info.get("blocks_present", 0) >= info.get("block_count", 1)):
                    fetched = True
                    break
            except Exception:
                pass
            time.sleep(0.3)
        check(fetched, "managed child node syncs and fetches assigned collection")
        check(record_file.read_text().strip() == SECRET,
              "provider command receives credentials only through its env file")
        status, enrolled = primary.req("/api/workers")
        check(any(w["id"] == "worker-1" for w in enrolled.get("workers", [])),
              "worker is enrolled in the primary signed worker directory")
        status, audit = primary.req("/api/workers/audit?limit=100")
        audit_text = json.dumps(audit)
        check("provisioned" in audit_text and "enrolled" in audit_text and
              "connected" in audit_text and SECRET not in audit_text,
              "audit records deployment lifecycle without provider secrets")

        status, removed = primary.req(
            "/api/workers/instances/worker-1/remove", {})
        check(status == 200 and removed.get("ok") is True,
              "remove API destroys and unregisters managed worker")
        status, insts = primary.req("/api/workers/instances")
        check(insts["instances"] == [], "removed instance disappears")
        status, enrolled = primary.req("/api/workers")
        check(not any(w["id"] == "worker-1" for w in enrolled.get("workers", [])),
              "removed worker is dropped from signed worker directory")

        status, dep = primary.req("/api/workers/deploy", {
            "provider": "mock", "count": 1})
        job = primary.wait_job(dep["job"]["id"])
        check(job["status"] == "completed", "second deploy completed")
        status, insts = primary.req("/api/workers/instances")
        persisted_worker = insts["instances"][0]
        persisted_url = persisted_worker["http_url"]
        primary.stop()

        primary = Primary(p2ppd, str(data1), make_provider_args(record_file, env_file))
        primary.start()
        status, insts = primary.req("/api/workers/instances")
        check(len(insts["instances"]) == 1 and
              insts["instances"][0]["id"] == persisted_worker["id"] and
              insts["instances"][0]["state"] == "ready",
              "desired instances persist across primary restart")
        status, audit = primary.req("/api/workers/audit?limit=200")
        check(any(e.get("event") == "controller_stop" for e in audit["events"]),
              "audit log persists across restarts")
        status, removed = primary.req(
            f"/api/workers/instances/{persisted_worker['id']}/remove", {})
        check(status == 200,
              "persisted remote/local instance can be destroyed after restart")
        try:
            urllib.request.urlopen(persisted_url + "/api/health", timeout=1)
            still_up = True
        except Exception:
            still_up = False
        check(not still_up, "destroyed worker endpoint is no longer reachable")

        status, sc = primary.req("/api/workers/scale", {
            "provider": "mock", "count": 2})
        check(status == 200 and sc["job"]["action"] == "scale",
              "scale API queues a scale job")
        job = primary.wait_job(sc["job"]["id"])
        check(job["status"] == "completed" and
              len(primary.req("/api/workers/instances")[1]["instances"]) == 2,
              "scale-up creates requested managed workers")
        status, sc = primary.req("/api/workers/scale", {"count": 1})
        job = primary.wait_job(sc["job"]["id"])
        insts = primary.req("/api/workers/instances")[1]["instances"]
        check(job["status"] == "completed" and len(insts) == 1,
              "scale-down removes a managed worker")
        primary.req(f"/api/workers/instances/{insts[0]['id']}/drain", {})
        insts = primary.req("/api/workers/instances")[1]["instances"]
        check(insts[0]["state"] == "draining",
              "drain marks instance draining and removes assignments")
        primary.req(f"/api/workers/instances/{insts[0]['id']}/remove", {})
        primary.stop()
        primary = None

        # Daily provision budget across deploy and scale jobs.
        data2 = root / "primary2"
        os.makedirs(data2, exist_ok=True)
        budget_args = make_provider_args(root / "recorded2.txt", env_file) + [
            "--worker-daily-provision-limit", "1"]
        budget_primary = Primary(p2ppd, str(data2), budget_args)
        budget_primary.start()
        status, dep = budget_primary.req("/api/workers/deploy", {
            "provider": "mock", "count": 2})
        job = budget_primary.wait_job(dep["job"]["id"])
        insts = budget_primary.req("/api/workers/instances")[1]["instances"]
        check(job["status"] == "failed" and "budget" in job.get("error", "") and
              len(insts) == 1,
              "daily provision limit caps deploy job provisioning")
        status, sc = budget_primary.req("/api/workers/scale", {
            "provider": "mock", "count": 2})
        job = budget_primary.wait_job(sc["job"]["id"])
        check(job["status"] == "failed" and "budget" in job.get("error", ""),
              "daily provision limit also caps scale-up")
        budget_primary.req(
            f"/api/workers/instances/{insts[0]['id']}/remove", {})
        budget_primary.stop()
        budget_primary = None

        # Built-in local provider spawns a child p2ppd without external scripts.
        data3 = root / "primary3"
        os.makedirs(data3, exist_ok=True)
        local_primary = Primary(p2ppd, str(data3), [
            "--worker-primary-host", "127.0.0.1"])
        local_primary.start()
        status, dep = local_primary.req("/api/workers/deploy", {
            "provider": "local", "count": 2})
        job = local_primary.wait_job(dep["job"]["id"], timeout=90)
        check(job["status"] == "completed",
              "built-in local provider deploys child workers")
        insts = local_primary.req("/api/workers/instances")[1]["instances"]
        check(len(insts) == 2 and all(i["provider"] == "local" and
                                      i["state"] == "ready" for i in insts),
              "multiple local child workers are ready and managed")
        ports = {i["http_url"] for i in insts} | {i["endpoint"] for i in insts}
        check(len(ports) == 4 and
              all(str(local_primary.http) not in i["http_url"] for i in insts) and
              all(str(local_primary.tcp) not in i["endpoint"] for i in insts),
              "local child workers get unique ports that do not conflict with the primary")
        child_dirs = [Path(data3) / "worker-nodes" / i["id"] / "data" for i in insts]
        check(len(set(child_dirs)) == 2 and all(p.exists() for p in child_dirs),
              "local child workers use separate per-worker data directories")
        for inst in insts:
            local_primary.req(
                f"/api/workers/instances/{inst['id']}/remove", {})
        local_primary.stop()
        local_primary = None

        print("test_worker_controller_api: all checks passed")
    finally:
        for node in [primary, budget_primary, local_primary]:
            if node is not None:
                try:
                    node.cleanup_worker_pids()
                except Exception:
                    pass
                node.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"test_worker_controller_api error: {exc}", file=sys.stderr)
        sys.exit(1)
