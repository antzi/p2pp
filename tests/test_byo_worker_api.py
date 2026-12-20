#!/usr/bin/env python3
"""Integration checks for adopting an app-installed BYO-VM child worker."""

from __future__ import annotations

import json
import os
import socket
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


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


def request(base, method, path, body=None, token=""):
    data = json.dumps(body).encode("utf-8") if body is not None else None
    headers = {}
    if data is not None:
        headers["Content-Type"] = "application/json"
    if token:
        headers["X-Peeria-Token"] = token
    req = urllib.request.Request(base + path, data=data, method=method,
                                 headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            raw = resp.read()
            return resp.status, json.loads(raw or b"{}")
    except urllib.error.HTTPError as exc:
        raw = exc.read()
        try:
            body = json.loads(raw or b"{}")
        except Exception:
            body = {}
        return exc.code, body


def start_node(p2ppd, data_dir, args, token, env_extra=None):
    proc = subprocess.Popen(
        [p2ppd, "--data-dir", str(data_dir),
         "--http-bind", "127.0.0.1",
         "--no-lan-discovery", "--no-upnp", "--log-level", "warn"] + args,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        env=env_extra)
    return proc


def wait_health(base, timeout=25):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(base + "/api/health", timeout=1) as resp:
                if json.load(resp).get("ok"):
                    return
        except Exception:
            pass
        time.sleep(0.1)
    raise RuntimeError("node did not become healthy")


def wait_job(primary_base, token, job_id, timeout=60):
    deadline = time.time() + timeout
    while time.time() < deadline:
        status, data = request(primary_base, "GET",
                               f"/api/workers/jobs/{job_id}", token=token)
        if status == 200:
            job = data.get("job", data)
            if job.get("status") in ("completed", "failed"):
                return job
        time.sleep(0.15)
    raise RuntimeError(f"job {job_id} did not finish")


def stop_proc(proc):
    if proc is None:
        return
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-byo-api-"))
    primary_proc = worker_proc = None
    try:
        p_http, p_tcp, p_udp = free_port(), free_port(), free_port(socket.SOCK_DGRAM)
        primary_token = "primary-byo-test-token"
        primary_base = f"http://127.0.0.1:{p_http}"
        primary_proc = start_node(
            p2ppd, root / "primary",
            ["--http-port", str(p_http), "--listen-port", str(p_tcp),
             "--dht-port", str(p_udp), "--token", primary_token],
            primary_token)
        wait_health(primary_base)

        w_http, w_tcp, w_udp = free_port(), free_port(), free_port(socket.SOCK_DGRAM)
        worker_token = "w" * 64
        worker_base = f"http://127.0.0.1:{w_http}"
        worker_env = os.environ.copy()
        worker_env["PEERIA_API_TOKEN"] = worker_token
        worker_proc = start_node(
            p2ppd, root / "worker",
            ["--http-port", str(w_http), "--listen-port", str(w_tcp),
             "--dht-port", str(w_udp), "--name", "BYO Test Worker"],
            worker_token, env_extra=worker_env)
        wait_health(worker_base)
        status, worker_state = request(worker_base, "GET", "/api/state",
                                       token=worker_token)
        check(status == 200, "standalone BYO worker has its own API token")
        status, _ = request(worker_base, "GET", "/api/state")
        check(status == 401, "worker API rejects unauthenticated state reads")
        worker_pk = worker_state["identity_pk"]
        status, primary_state = request(primary_base, "GET", "/api/state",
                                        token=primary_token)
        check(status == 200, "primary is ready")
        primary_pk = primary_state["identity_pk"]

        body = {
            "worker_id": "byo-vm-test",
            "host": "203.0.113.50",
            "endpoint": f"tcp://203.0.113.50:{w_tcp}",
            "http_url": worker_base,
            "worker_api_token": worker_token,
            "placement": {"provider": "byo-vm", "region": "test-region"},
        }
        status, registered = request(primary_base, "POST", "/api/workers/byo",
                                     body, token=primary_token)
        check(status == 200 and registered.get("ok") is True and
              registered["job"]["action"] == "byo" and
              registered["job"]["provider"] == "byo-vm" and
              registered["worker_id"] == "byo-vm-test",
              "BYO worker registration queues a byo-vm adoption job")
        job = wait_job(primary_base, primary_token, registered["job"]["id"])
        check(job["status"] == "completed" and
              job.get("worker_ids") == ["byo-vm-test"],
              "BYO worker job completes")

        status, instances = request(primary_base, "GET", "/api/workers/instances",
                                    token=primary_token)
        inst = next((i for i in instances.get("instances", [])
                     if i.get("id") == "byo-vm-test"), None)
        check(inst is not None and inst["provider"] == "byo-vm" and
              inst["state"] == "ready" and inst["host"] == "203.0.113.50" and
              inst["identity_pk"] == worker_pk and
              inst["http_url"] == worker_base,
              "adopted instance is listed ready with placement and identity")
        check(worker_token not in json.dumps(instances) and
              worker_token not in json.dumps(job),
              "instances/job APIs never expose the worker API token")

        status, directory = request(primary_base, "GET", "/api/workers",
                                    token=primary_token)
        enrolled = next((w for w in directory.get("workers", [])
                         if w.get("id") == "byo-vm-test"), None)
        check(enrolled is not None and enrolled.get("identity_pk") == worker_pk and
              any("203.0.113.50" in ep for ep in enrolled.get("endpoints", [])),
              "BYO worker is enrolled in the signed worker directory")
        status, contacts = request(primary_base, "GET", "/api/contacts",
                                   token=primary_token)
        check(any(c.get("pk") == worker_pk for c in contacts.get("contacts", [])),
              "primary adds the BYO worker as a contact")
        status, wstate = request(worker_base, "GET", "/api/state",
                                 token=worker_token)
        check(status == 200 and
              any(c.get("pk") == primary_pk for c in wstate.get("contacts", [])) and
              int(wstate.get("network", {}).get("peers", 0)) >= 1,
              "worker knows the primary and is connected as a peer")
        status, paudit = request(primary_base, "GET",
                                 "/api/workers/audit?limit=200",
                                 token=primary_token)
        events = paudit.get("events", [])
        check(any(e.get("event") == "byo_register_requested" for e in events) and
              any(e.get("event") == "job_completed" for e in events) and
              worker_token not in json.dumps(paudit),
              "audit records BYO registration without exposing worker token")
        state_path = root / "primary" / "worker_controller.json"
        check(stat.S_IMODE(state_path.stat().st_mode) == 0o600 and
              worker_token in state_path.read_text(encoding="utf-8"),
              "worker token is stored internally in mode-0600 controller state")

        status, duplicate = request(
            primary_base, "POST", "/api/workers/byo",
            dict(body, worker_id="byo-vm-test-2",
                 endpoint=f"tcp://203.0.113.50:{w_tcp + 1}"),
            token=primary_token)
        check(status == 400 and "registered" in duplicate.get("error", ""),
              "duplicate BYO host registration is rejected")

        # Removing a BYO-VM worker detaches/unregisters it; the VM service stays up.
        status, removed = request(
            primary_base, "POST", "/api/workers/instances/byo-vm-test/remove",
            {}, token=primary_token)
        check(status == 200 and removed.get("ok") is True,
              "BYO worker remove succeeds")
        status, instances = request(primary_base, "GET", "/api/workers/instances",
                                    token=primary_token)
        check(instances.get("instances") == [],
              "removed BYO instance disappears from controller state")
        status, directory = request(primary_base, "GET", "/api/workers",
                                    token=primary_token)
        check(not any(w.get("id") == "byo-vm-test"
                      for w in directory.get("workers", [])),
              "removed BYO worker is unregistered from worker directory")
        check(worker_token not in state_path.read_text(encoding="utf-8"),
              "removed BYO worker token is dropped from controller state")
        status, wh = request(worker_base, "GET", "/api/health")
        check(status == 200 and wh.get("ok") is True,
              "BYO VM worker service is left running after detach/remove")
        status, paudit = request(primary_base, "GET",
                                 "/api/workers/audit?limit=200",
                                 token=primary_token)
        check(any(e.get("event") == "byo_vm_detached" for e in paudit.get("events", [])),
              "audit records BYO VM detach without claiming VM destruction")

        # Wrong worker token fails adoption cleanly and drops the bad token.
        wrong_token = "x" * 64
        bad_body = {
            "worker_id": "byo-bad-token",
            "host": "203.0.113.51",
            "endpoint": f"tcp://203.0.113.51:{w_tcp}",
            "http_url": worker_base,
            "worker_api_token": wrong_token,
        }
        status, bad = request(primary_base, "POST", "/api/workers/byo",
                              bad_body, token=primary_token)
        check(status == 200, "registration queues job for health/token validation")
        bjob = wait_job(primary_base, primary_token, bad["job"]["id"], timeout=30)
        check(bjob["status"] == "failed" and
              ("state" in bjob.get("error", "") or "token" in bjob.get("error", "")),
              "wrong worker token fails BYO adoption")
        status, instances = request(primary_base, "GET", "/api/workers/instances",
                                    token=primary_token)
        check(instances.get("instances") == [],
              "failed BYO adoption leaves no phantom instance")
        check(wrong_token not in state_path.read_text(encoding="utf-8"),
              "failed BYO adoption drops invalid worker token from state")
        print("test_byo_worker_api: all checks passed")
        return 0
    finally:
        stop_proc(worker_proc)
        stop_proc(primary_proc)


if __name__ == "__main__":
    sys.exit(main())
