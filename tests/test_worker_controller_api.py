#!/usr/bin/env python3
"""Integration checks for the primary node child-worker controller API."""

from __future__ import annotations

import json
import os
import re
import shutil
import signal
import socket
import stat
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


def make_provider_args(record_file: Path, env_file: Path, issue_token: bool = True):
    command = (
        f"{sys.executable} {MOCK_PROVISIONER.resolve()} "
        f"--placement-provider testcloud --placement-host host-a "
        f"--placement-region reg1 --record-env PEERIA_PROVIDER_SECRET={record_file}")
    if issue_token:
        command += " --issue-token"
    return [
        "--worker-provider", f"mock={command}",
        "--worker-provisioner-env-file", str(env_file),
        "--worker-primary-host", "127.0.0.1",
    ]


def state_file(data_dir) -> Path:
    return Path(data_dir) / "worker_controller.json"


def read_state(data_dir):
    path = state_file(data_dir)
    return json.loads(path.read_text(encoding="utf-8"))


def instance_tokens(data_dir):
    state = read_state(data_dir)
    return {inst.get("id", ""): inst.get("worker_api_token", "")
            for inst in state.get("instances", [])}


def state_permissions(data_dir) -> int:
    return stat.S_IMODE(state_file(data_dir).stat().st_mode)


def worker_http_status(url: str, token: str = "") -> tuple[int, dict]:
    headers = {"X-Peeria-Token": token} if token else {}
    req = urllib.request.Request(url, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            raw = resp.read()
            return resp.status, json.loads(raw or b"{}")
    except urllib.error.HTTPError as exc:
        raw = exc.read()
        try:
            body = json.loads(raw or b"{}")
        except Exception:
            body = {}
        return exc.code, body


def pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def wait_pid_dead(pid: int, timeout: float = 10.0) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if not pid_alive(pid):
            return True
        time.sleep(0.1)
    return not pid_alive(pid)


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
    health_primary = None
    extra_pids: list[int] = []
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
        tokens = instance_tokens(data1)
        worker_token = tokens.get("worker-1", "")
        check(state_permissions(data1) == 0o600,
              "controller state file containing worker tokens is mode 0600")
        check(bool(re.fullmatch(r"[0-9a-f]{32,128}", worker_token)) and
              worker_token not in json.dumps(insts) and
              worker_token not in json.dumps(job) and
              worker_token not in json.dumps(providers),
              "per-worker token is stored internally and not exposed by APIs")
        state_code, _ = worker_http_status(worker["http_url"] + "/api/state")
        auth_code, _ = worker_http_status(
            worker["http_url"] + "/api/state", worker_token)
        health_code, _ = worker_http_status(worker["http_url"] + "/api/health")
        check(state_code == 401 and auth_code == 200 and health_code == 200,
              "controller calls worker APIs with per-worker token; health is exempt")
        deadline = time.time() + 30
        fetched = False
        while time.time() < deadline:
            try:
                req = urllib.request.Request(
                    worker["http_url"] +
                    f"/api/catalog/collections/{collection_id}",
                    headers={"X-Peeria-Token": worker_token})
                with urllib.request.urlopen(req, timeout=5) as resp:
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
              "connected" in audit_text and SECRET not in audit_text and
              worker_token not in audit_text,
              "audit records deployment lifecycle without provider or worker secrets")

        status, removed = primary.req(
            "/api/workers/instances/worker-1/remove", {})
        check(status == 200 and removed.get("ok") is True,
              "remove API destroys and unregisters managed worker")
        status, insts = primary.req("/api/workers/instances")
        check(insts["instances"] == [], "removed instance disappears")
        check("worker-1" not in instance_tokens(data1) and
              worker_token not in state_file(data1).read_text(encoding="utf-8"),
              "removed worker token is dropped from controller state")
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
        persisted_token = instance_tokens(data1).get(
            persisted_worker["id"], "")
        primary.stop()

        primary = Primary(p2ppd, str(data1), make_provider_args(record_file, env_file))
        primary.start()
        status, insts = primary.req("/api/workers/instances")
        check(len(insts["instances"]) == 1 and
              insts["instances"][0]["id"] == persisted_worker["id"] and
              insts["instances"][0]["state"] == "ready",
              "desired instances persist across primary restart")
        check(state_permissions(data1) == 0o600 and
              instance_tokens(data1).get(persisted_worker["id"]) == persisted_token and
              persisted_token not in json.dumps(insts),
              "persisted worker token survives restart in mode-0600 state, hidden from API")
        auth_code, _ = worker_http_status(
            persisted_worker["http_url"] + "/api/state", persisted_token)
        check(auth_code == 200,
              "persisted worker token still authenticates after primary restart")
        status, audit = primary.req("/api/workers/audit?limit=200")
        check(any(e.get("event") == "controller_stop" for e in audit["events"]) and
              persisted_token not in json.dumps(audit),
              "audit log persists across restarts without worker token")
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

        # Daily provision budget across deploy and scale jobs. This provider
        # result intentionally carries no worker token (backward compatibility).
        data2 = root / "primary2"
        os.makedirs(data2, exist_ok=True)
        budget_args = make_provider_args(
            root / "recorded2.txt", env_file, issue_token=False) + [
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
        check(not instance_tokens(data2).get(insts[0]["id"]) and
              state_permissions(data2) == 0o600,
              "backward-compatible provider result without token still works")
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
        local_tokens = instance_tokens(data3)
        local_state = read_state(data3)
        local_token_ok = True
        local_env_only = True
        local_pids = {}
        for inst in insts:
            token = local_tokens.get(inst["id"], "")
            if not re.fullmatch(r"[0-9a-f]{32,128}", token):
                local_token_ok = False
            if token in json.dumps(insts):
                local_token_ok = False
            code, _ = worker_http_status(inst["http_url"] + "/api/state")
            auth_code, _ = worker_http_status(
                inst["http_url"] + "/api/state", token)
            if code != 401 or auth_code != 200:
                local_token_ok = False
            entry = next((e for e in local_state.get("instances", [])
                          if e.get("id") == inst["id"]), {})
            pid = int(entry.get("pid") or
                      (entry.get("instance") or {}).get("pid", 0))
            local_pids[inst["id"]] = pid
            if pid <= 0:
                local_env_only = False
                continue
            try:
                cmdline = Path(f"/proc/{pid}/cmdline").read_bytes().split(b"\0")
                child_env = Path(f"/proc/{pid}/environ").read_bytes().split(b"\0")
                cmd_text = " ".join(part.decode(errors="replace")
                                    for part in cmdline if part)
                if token in cmd_text:
                    local_env_only = False
                if f"PEERIA_API_TOKEN={token}".encode() not in child_env:
                    local_env_only = False
            except OSError:
                local_env_only = False
        check(state_permissions(data3) == 0o600 and local_token_ok,
              "local provider generates per-worker tokens, hidden from API and mode-0600 state")
        check(local_env_only,
              "local provider passes per-worker token via child env, not argv")
        for inst in insts:
            local_primary.req(
                f"/api/workers/instances/{inst['id']}/remove", {})
        check(all(not pid_alive(local_pids.get(inst["id"], 0))
                  for inst in insts),
              "removed local child workers are terminated")
        local_primary.stop()
        local_primary = None

        # Health reconciliation: a stopped worker becomes unreachable (without
        # being auto-destroyed) and returns to ready when healthy again.
        data4 = root / "primary4"
        os.makedirs(data4, exist_ok=True)
        health_primary = Primary(
            p2ppd, str(data4),
            make_provider_args(root / "recorded4.txt", env_file))
        health_primary.start()
        status, dep = health_primary.req("/api/workers/deploy", {
            "provider": "mock", "count": 1})
        job = health_primary.wait_job(dep["job"]["id"])
        check(job["status"] == "completed", "health-test worker deployed")
        health_insts = health_primary.req(
            "/api/workers/instances")[1]["instances"]
        hworker = health_insts[0]
        htoken = instance_tokens(data4).get(hworker["id"], "")
        hstate = read_state(data4)
        hentry = next(e for e in hstate["instances"]
                      if e.get("id") == hworker["id"])
        hpid = int(hentry.get("pid") or
                   (hentry.get("instance") or {}).get("pid", 0))
        hcmd_parts = Path(f"/proc/{hpid}/cmdline").read_bytes().split(b"\0")
        hcmd = [p.decode() for p in hcmd_parts if p]
        henv = Path(f"/proc/{hpid}/environ").read_bytes().split(b"\0")
        check(hpid > 0 and htoken not in " ".join(hcmd) and
              f"PEERIA_API_TOKEN={htoken}".encode() in henv,
              "mock provider worker token is passed via env, not argv")
        os.kill(hpid, signal.SIGTERM)
        check(wait_pid_dead(hpid), "stop worker process for health transition")
        deadline = time.time() + 25
        became_unreachable = False
        while time.time() < deadline:
            status, cur = health_primary.req("/api/workers/instances")
            items = cur.get("instances", [])
            if len(items) == 1 and items[0].get("state") == "unreachable":
                became_unreachable = True
                break
            time.sleep(0.3)
        status, cur = health_primary.req("/api/workers/instances")
        check(became_unreachable and len(cur.get("instances", [])) == 1,
              "stopped worker is marked unreachable and not auto-destroyed")
        replacement = subprocess.Popen(
            hcmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            stdin=subprocess.DEVNULL,
            env={**os.environ, "PEERIA_API_TOKEN": htoken},
            start_new_session=True)
        extra_pids.append(replacement.pid)
        deadline = time.time() + 25
        recovered = False
        while time.time() < deadline:
            status, cur = health_primary.req("/api/workers/instances")
            items = cur.get("instances", [])
            if len(items) == 1 and items[0].get("state") == "ready":
                recovered = True
                break
            time.sleep(0.3)
        check(recovered,
              "healthy worker recovers from unreachable to ready after restart")
        status, removed = health_primary.req(
            f"/api/workers/instances/{hworker['id']}/remove", {})
        check(status == 200, "recovered worker can still be removed")
        if replacement.poll() is None:
            replacement.terminate()
            try:
                replacement.wait(timeout=10)
            except subprocess.TimeoutExpired:
                replacement.kill()
                replacement.wait(timeout=5)
        health_primary.stop()
        health_primary = None

        print("test_worker_controller_api: all checks passed")
    finally:
        for pid in extra_pids:
            if pid_alive(pid):
                try:
                    os.kill(pid, signal.SIGTERM)
                except OSError:
                    pass
                wait_pid_dead(pid, timeout=5)
            if pid_alive(pid):
                try:
                    os.kill(pid, signal.SIGKILL)
                except OSError:
                    pass
        for node in [primary, budget_primary, local_primary, health_primary]:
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
