#!/usr/bin/env python3
"""Redesign-only validation for scripts/provisioner-nomad.py with a mock API."""

from __future__ import annotations

import argparse
import json
import os
import signal
import subprocess
import sys
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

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
    parser.add_argument("--nomad-provisioner", required=True)
    args = parser.parse_args()

    cluster = Cluster(args.p2ppd)
    script_proc = None
    mock_server = None
    lock = threading.Lock()
    jobs: dict[str, dict] = {}
    allocations: dict[str, dict] = {}
    submitted_jobs: list[dict] = []

    def alive(pid):
        try:
            os.kill(pid, 0)
            return True
        except OSError:
            return False

    def stop_pid(pid: int):
        if not pid or not alive(pid):
            return
        try:
            os.kill(pid, signal.SIGTERM)
        except OSError:
            return
        deadline = time.time() + 10
        while time.time() < deadline and alive(pid):
            time.sleep(0.1)
        if alive(pid):
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _json(self, status, body):
            raw = json.dumps(body).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def _authorized(self):
            if self.headers.get("X-Nomad-Token") != "test-nomad-token":
                self._json(403, {"errors": ["Permission denied"]})
                return False
            return True

        def do_POST(self):
            if not self._authorized():
                return
            parsed = urlparse(self.path)
            if parsed.path != "/v1/jobs":
                self._json(404, {"errors": ["not found"]})
                return
            qs = parse_qs(parsed.query)
            length = int(self.headers.get("Content-Length", "0"))
            body = json.loads(self.rfile.read(length).decode("utf-8"))
            job = body.get("Job") or {}
            job_id = str(job.get("ID") or "")
            groups = job.get("TaskGroups") or []
            if not job_id or not groups:
                self._json(400, {"errors": ["missing job id or task groups"]})
                return
            task = (groups[0].get("Tasks") or [{}])[0]
            config = task.get("Config") or {}
            cargs = list(config.get("args") or [])
            if task.get("Driver") != "docker" or not config.get("image"):
                self._json(400, {"errors": ["expected docker task config"]})
                return
            mounts = config.get("mounts") or []
            data_mount = next((m for m in mounts
                               if isinstance(m, dict) and
                               m.get("target") == "/data"), None)
            if not data_mount:
                self._json(400, {"errors": ["missing /data bind mount"]})
                return
            data_dir = Path(str(data_mount.get("source") or ""))
            data_dir.mkdir(parents=True, exist_ok=True)
            def arg_value(flag: str) -> str:
                try:
                    return cargs[cargs.index(flag) + 1]
                except (ValueError, IndexError):
                    return ""
            ports = {
                "http": int(arg_value("--http-port") or
                            (job.get("Meta") or {}).get("peeria.http_port", "0")),
                "listen": int(arg_value("--listen-port") or
                              (job.get("Meta") or {}).get("peeria.listen_port", "0")),
                "dht": int(arg_value("--dht-port") or
                           (job.get("Meta") or {}).get("peeria.dht_port", "0")),
            }
            if not all(ports.values()):
                self._json(400, {"errors": ["missing worker ports"]})
                return
            cmd = [str(cluster.p2ppd)]
            i = 0
            while i < len(cargs):
                if cargs[i] == "--data-dir" and i + 1 < len(cargs):
                    cmd += ["--data-dir", str(data_dir)]
                    i += 2
                    continue
                cmd.append(cargs[i])
                i += 1
            env = os.environ.copy()
            for key, value in (task.get("Env") or {}).items():
                env[str(key)] = str(value)
            log = open(data_dir.parent / "p2ppd.log", "ab")
            try:
                proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                        stdin=subprocess.DEVNULL, start_new_session=True,
                                        env=env)
            finally:
                log.close()
            alloc_id = f"alloc-{job_id}-{len(submitted_jobs) + 1}"
            node_id = "mock-node-1"
            allocation = {
                "ID": alloc_id,
                "JobID": job_id,
                "NodeID": node_id,
                "ClientStatus": "running",
                "DesiredStatus": "run",
                "Namespace": qs.get("namespace", [job.get("Namespace", "default")])[0],
                "TaskStates": {"worker": {"State": "running"}},
            }
            with lock:
                if job_id in jobs:
                    stop_pid(proc.pid)
                    self._json(400, {"errors": ["job already exists"]})
                    return
                jobs[job_id] = {
                    "job": job,
                    "pid": proc.pid,
                    "allocation": allocation,
                    "ports": ports,
                    "data_dir": str(data_dir),
                    "post_query": qs,
                }
                allocations[alloc_id] = allocation
                submitted_jobs.append(job)
            self._json(200, {"EvalID": f"eval-{job_id}",
                             "EvalCreateIndex": 1, "JobModifyIndex": 1})

        def do_GET(self):
            if not self._authorized():
                return
            path = urlparse(self.path).path
            if path.startswith("/v1/job/") and path.endswith("/allocations"):
                job_id = path[len("/v1/job/"):-len("/allocations")]
                with lock:
                    record = jobs.get(job_id)
                if not record:
                    self._json(404, {"errors": ["job not found"]})
                    return
                self._json(200, [record["allocation"]])
                return
            if path.startswith("/v1/allocation/"):
                alloc_id = path[len("/v1/allocation/"):]
                with lock:
                    alloc = allocations.get(alloc_id)
                if not alloc:
                    self._json(404, {"errors": ["allocation not found"]})
                    return
                self._json(200, alloc)
                return
            if path.startswith("/v1/node/"):
                node_id = path[len("/v1/node/"):]
                if node_id != "mock-node-1":
                    self._json(404, {"errors": ["node not found"]})
                    return
                self._json(200, {
                    "ID": node_id,
                    "Name": "mock-nomad-node",
                    "Status": "ready",
                    "Attributes": {
                        "unique.network.ip-address": "127.0.0.1",
                        "node.class": "peeria-workers",
                    },
                })
                return
            self._json(404, {"errors": ["not found"]})

        def do_DELETE(self):
            if not self._authorized():
                return
            parsed = urlparse(self.path)
            path = parsed.path
            if not path.startswith("/v1/job/"):
                self._json(404, {"errors": ["not found"]})
                return
            job_id = path[len("/v1/job/"):]
            qs = parse_qs(parsed.query)
            with lock:
                record = jobs.pop(job_id, None)
                if record:
                    allocations.pop(record["allocation"]["ID"], None)
            if not record:
                self._json(404, {"errors": ["job not found"]})
                return
            if qs.get("purge") != ["true"]:
                self._json(400, {"errors": ["expected purge=true"]})
                return
            stop_pid(record["pid"])
            self._json(200, True)

    try:
        mock_server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        api_port = mock_server.server_address[1]
        threading.Thread(target=mock_server.serve_forever, daemon=True).start()

        primary = cluster.add_node("Nomad-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        asset = cluster.root / "nomad-asset.bin"
        data = bytes((i * 31 + 5) % 256 for i in range(300 * 1024))
        asset.write_bytes(data)
        made = primary.post("/api/catalog/collections/local", {
            "title": "Nomad Provider Collection",
            "files": [{
                "path": str(asset),
                "collection_path": "media/nomad.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(made["ok"], "primary created collection")
        primary.post("/api/catalog/posts", {
            "text": "nomad provider collection post",
            "media": [{
                "collection": made["id"], "path": "media/nomad.bin",
                "name": "nomad.bin", "size": len(data),
                "mime": "application/octet-stream", "kind": "file",
            }],
        })

        env_path = cluster.root / "nomad.env"
        env_path.write_text("export NOMAD_TOKEN='test-nomad-token'\n",
                            encoding="utf-8")
        audit_path = cluster.root / "nomad-audit.jsonl"
        ready_file = cluster.root / "nomad-ready.json"
        log_path = cluster.root / "nomad-pool.log"
        host_root = cluster.root / "nomad-host"
        provisioner = (
            f"{sys.executable} {Path(args.nomad_provisioner).resolve()} "
            f"--api-base http://127.0.0.1:{api_port} "
            f"--namespace peeria --region eu --datacenter dc1 "
            f"--image peeria-worker:validation "
            f"--host-root {host_root} --prepare-host-dir "
            f"--poll-interval 0.05 --create-timeout 10 "
            f"--cpu-mhz 250 --memory-mb 256")
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "2",
            "--provisioner", "command",
            "--provisioner-command", provisioner,
            "--provisioner-env-file", str(env_path),
            "--audit-log", str(audit_path),
            "--workers-dir", str(cluster.root / "nomad-workers"),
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

        summary = wait_until(ready, timeout=60, description="nomad worker pool ready")
        check(len(summary["workers"]) == 2 and
              all(w["endpoints"][0].startswith("tcp://127.0.0.1:")
                  for w in summary["workers"]),
              "Nomad provisioner registered two mock jobs with node-address discovery")
        with lock:
            check(len(jobs) == 2 and len(submitted_jobs) == 2,
                  "mock Nomad API received two authenticated job submissions")
            for job in submitted_jobs:
                group = (job.get("TaskGroups") or [{}])[0]
                task = (group.get("Tasks") or [{}])[0]
                config = task.get("Config") or {}
                mounts = config.get("mounts") or []
                meta = job.get("Meta") or {}
                if not (job.get("ID", "").startswith("peeria-worker-") and
                        job.get("Namespace") == "peeria" and
                        job.get("Region") == "eu" and
                        job.get("Datacenters") == ["dc1"] and
                        group.get("Networks") == [{"Mode": "host"}] and
                        task.get("Driver") == "docker" and
                        config.get("image") == "peeria-worker:validation" and
                        task.get("Resources") == {"CPU": 250, "MemoryMB": 256} and
                        mounts and mounts[0].get("target") == "/data" and
                        mounts[0].get("type") == "bind" and
                        meta.get("peeria.worker") == "true" and
                        meta.get("peeria.worker_id")):
                    raise PeerError("Nomad job spec missing expected worker configuration")
                rec = jobs[job["ID"]]
                if rec["post_query"].get("namespace") != ["peeria"]:
                    raise PeerError("Nomad job submission missing namespace query")
        check(True, "Nomad job specs include host networking, mount, resources, labels and namespace")
        status = primary.get("/api/workers")
        check(len(status["workers"]) == 2,
              "Nomad workers enrolled in primary directory")
        directory = primary.get("/api/workers/directory")["directory"]
        check(all(w.get("provider") == "nomad" and w.get("host") == "mock-node-1" and
                  w.get("region") == "eu" for w in directory["workers"]) and
              all("provider=nomad" in w.get("failure_domain", "") and
                  "region=eu" in w.get("failure_domain", "")
                  for w in status["workers"]),
              "signed worker directory records Nomad provider, node host and region")
        def worker_token(worker_id: str) -> str:
            with lock:
                records = list(jobs.items())
            for job_id, rec in records:
                if worker_id not in job_id:
                    continue
                try:
                    raw = Path(f"/proc/{rec['pid']}/environ").read_bytes()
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
                raise PeerError("Nomad mock worker did not fetch collection")
        check(True, "Nomad worker fetched placement-assigned collection")
        with lock:
            alive_jobs = [j for j in jobs.values() if alive(j["pid"])]
        check(len(alive_jobs) == 2, "mock Nomad jobs launched two worker processes")

        script_proc.terminate()
        script_proc.wait(timeout=25)
        script_proc = None
        time.sleep(0.5)
        with lock:
            check(not jobs, "Nomad provisioner purged jobs on shutdown")
        for worker in summary["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("Nomad worker still reachable after supervisor stop")
            except PeerError:
                raise
            except Exception:
                pass
        audit_text = audit_path.read_text(encoding="utf-8")
        check("test-nomad-token" not in audit_text and
              '"event": "worker_destroyed"' in audit_text,
              "Nomad token stays out of audit log and shutdown is audited")
        print("validation_provider_nomad: all checks passed", flush=True)
        return 0
    finally:
        if script_proc is not None and script_proc.poll() is None:
            script_proc.terminate()
            try:
                script_proc.wait(timeout=25)
            except subprocess.TimeoutExpired:
                script_proc.kill()
                script_proc.wait(timeout=5)
        if mock_server is not None:
            mock_server.shutdown()
            mock_server.server_close()
        with lock:
            for rec in list(jobs.values()):
                stop_pid(rec.get("pid", 0))
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_provider_nomad error: {exc}", file=sys.stderr)
        sys.exit(1)
