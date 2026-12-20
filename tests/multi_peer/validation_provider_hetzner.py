#!/usr/bin/env python3
"""Redesign-only validation for scripts/provisioner-hetzner.py with a mock API."""

from __future__ import annotations

import argparse
import json
import os
import re
import signal
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

try:
    import yaml  # type: ignore
except Exception:
    yaml = None

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import Cluster, PeerError, wait_until  # noqa: E402


TEST_SSH_PUBLIC_KEY = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl peeria-provider@example"


def check(condition, message):
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    parser.add_argument("--worker-pool-script", required=True)
    parser.add_argument("--hetzner-provisioner", required=True)
    args = parser.parse_args()

    cluster = Cluster(args.p2ppd)
    script_proc = None
    mock_server = None
    lock = threading.Lock()
    servers: dict[int, dict] = {}
    created_requests: list[dict] = []
    next_id = [100]
    state_dir = cluster.root / "hetzner-mock"

    def alive(pid):
        try:
            os.kill(pid, 0)
            return True
        except OSError:
            return False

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
            if self.headers.get("Authorization") != "Bearer test-token":
                self._json(401, {"error": {"message": "unauthorized"}})
                return False
            return True

        def do_POST(self):
            if not self._authorized():
                return
            length = int(self.headers.get("Content-Length", "0"))
            body = json.loads(self.rfile.read(length).decode("utf-8"))
            labels = body.get("labels") or {}
            ports = {
                "http": int(labels.get("peeria.http_port", "0")),
                "listen": int(labels.get("peeria.listen_port", "0")),
                "dht": int(labels.get("peeria.dht_port", "0")),
            }
            name = body.get("name", "mock-server")
            if not all(ports.values()) or "user_data" not in body:
                self._json(422, {"error": {"message": "bad payload"}})
                return
            wdir = state_dir / name
            data_dir = wdir / "data"
            data_dir.mkdir(parents=True, exist_ok=True)
            token_match = re.search(
                r"PEERIA_API_TOKEN=([0-9a-fA-F]+)", body.get("user_data", ""))
            worker_token = token_match.group(1) if token_match else ""
            cmd = [
                str(cluster.p2ppd),
                "--data-dir", str(data_dir),
                "--listen-port", str(ports["listen"]),
                "--dht-port", str(ports["dht"]),
                "--http-bind", "127.0.0.1",
                "--http-port", str(ports["http"]),
                "--name", f"Hetzer Mock {name}",
                "--log-level", "info",
                "--no-upnp",
                "--no-lan-discovery",
            ]
            env = os.environ.copy()
            if worker_token:
                env["PEERIA_API_TOKEN"] = worker_token
            log = open(wdir / "p2ppd.log", "ab")
            try:
                proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                        stdin=subprocess.DEVNULL, start_new_session=True,
                                        env=env)
            finally:
                log.close()
            with lock:
                sid = next_id[0]
                next_id[0] += 1
                servers[sid] = {
                    "id": sid,
                    "name": name,
                    "status": "running",
                    "pid": proc.pid,
                    "public_net": {"ipv4": {"ip": "127.0.0.1"}},
                    "labels": labels,
                    "worker_token": worker_token,
                }
                created_requests.append(body)
            self._json(201, {"server": {
                "id": sid, "name": name, "status": "running",
                "public_net": {"ipv4": {"ip": "127.0.0.1"}},
            }})

        def do_GET(self):
            if not self._authorized():
                return
            parts = self.path.split("?")[0].strip("/").split("/")
            if parts and parts[0] == "v1":
                parts = parts[1:]
            if parts == ["ssh_keys"]:
                self._json(200, {"ssh_keys": [{
                    "id": 7,
                    "name": "peeria-test",
                    "fingerprint": "aa:bb:cc",
                    "public_key": TEST_SSH_PUBLIC_KEY,
                }]})
                return
            if len(parts) == 2 and parts[0] == "ssh_keys" and parts[1].isdigit():
                if parts[1] == "7":
                    self._json(200, {"ssh_key": {
                        "id": 7,
                        "name": "peeria-test",
                        "fingerprint": "aa:bb:cc",
                        "public_key": TEST_SSH_PUBLIC_KEY,
                    }})
                else:
                    self._json(404, {"error": {"message": "not found"}})
                return
            if len(parts) == 2 and parts[0] == "servers" and parts[1].isdigit():
                sid = int(parts[1])
                with lock:
                    s = servers.get(sid)
                if not s:
                    self._json(404, {"error": {"message": "not found"}})
                    return
                self._json(200, {"server": {
                    "id": s["id"], "name": s["name"], "status": s["status"],
                    "public_net": s["public_net"],
                }})
                return
            self._json(404, {"error": {"message": "not found"}})

        def do_DELETE(self):
            if not self._authorized():
                return
            parts = self.path.split("?")[0].strip("/").split("/")
            if parts and parts[0] == "v1":
                parts = parts[1:]
            if len(parts) == 2 and parts[0] == "servers" and parts[1].isdigit():
                sid = int(parts[1])
                with lock:
                    s = servers.pop(sid, None)
                if not s:
                    self._json(404, {"error": {"message": "not found"}})
                    return
                pid = s["pid"]
                if alive(pid):
                    try:
                        os.kill(pid, signal.SIGTERM)
                    except OSError:
                        pass
                    deadline = time.time() + 10
                    while time.time() < deadline and alive(pid):
                        time.sleep(0.1)
                    if alive(pid):
                        try:
                            os.kill(pid, signal.SIGKILL)
                        except OSError:
                            pass
                self._json(200, {"action": {"status": "success"}})
                return
            self._json(404, {"error": {"message": "not found"}})

    try:
        mock_server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        api_port = mock_server.server_address[1]
        threading.Thread(target=mock_server.serve_forever, daemon=True).start()

        primary = cluster.add_node("Hetzner-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        primary.start()
        asset = cluster.root / "hetzner-asset.bin"
        data = bytes((i * 29 + 7) % 256 for i in range(300 * 1024))
        asset.write_bytes(data)
        made = primary.post("/api/catalog/collections/local", {
            "title": "Hetzner Provider Collection",
            "files": [{
                "path": str(asset),
                "collection_path": "media/hetzner.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(made["ok"], "primary created collection")
        primary.post("/api/catalog/posts", {
            "text": "hetzner provider collection post",
            "media": [{
                "collection": made["id"], "path": "media/hetzner.bin",
                "name": "hetzner.bin", "size": len(data),
                "mime": "application/octet-stream", "kind": "file",
            }],
        })

        ready_file = cluster.root / "hetzner-ready.json"
        log_path = cluster.root / "hetzner-pool.log"
        audit_path = cluster.root / "hetzner-audit.jsonl"
        provisioner = (
            f"{sys.executable} {Path(args.hetzner_provisioner).resolve()} "
            f"--api-base http://127.0.0.1:{api_port}/v1 "
            f"--server-type cx22 --image ubuntu-24.04 --location fsn1 "
            f"--ssh-keys 7 --deploy-user deploy "
            f"--node-deb-url http://example.invalid/peeria-node.deb "
            f"--poll-interval 0.05 --create-timeout 10 "
            f"--advertise-host 127.0.0.1 --controller-http-host 127.0.0.1")
        env = os.environ.copy()
        env["HCLOUD_TOKEN"] = "test-token"
        log = open(log_path, "wb")
        script_proc = subprocess.Popen([
            sys.executable, str(Path(args.worker_pool_script).resolve()),
            "--primary-url", primary.base_url,
            "--p2ppd", str(cluster.p2ppd),
            "--count", "2",
            "--provisioner", "command",
            "--provisioner-command", provisioner,
            "--audit-log", str(audit_path),
            "--workers-dir", str(cluster.root / "hetzner-workers"),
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

        summary = wait_until(ready, timeout=60, description="hetzner worker pool ready")
        check(len(summary["workers"]) == 2 and
              all(w["endpoints"][0].startswith("tcp://127.0.0.1:")
                  for w in summary["workers"]),
              "Hetzner provisioner created two mock servers")
        tokens = []
        with lock:
            check(len(servers) == 2 and len(created_requests) == 2,
                  "mock Hetzner API received two authenticated server creates")
            for req in created_requests:
                match = re.search(r"PEERIA_API_TOKEN=([0-9a-fA-F]+)",
                                  req.get("user_data", ""))
                tokens.append(match.group(1) if match else "")
            check(all("systemd-run" not in req.get("user_data", "") and
                      "/etc/systemd/system/peeria-worker-worker-" in req.get("user_data", "") and
                      "DynamicUser=yes" in req.get("user_data", "") and
                      "NoNewPrivileges=true" in req.get("user_data", "") and
                      "ProtectSystem=strict" in req.get("user_data", "") and
                      "ProtectHome=true" in req.get("user_data", "") and
                      "Restart=on-failure" in req.get("user_data", "") and
                      "EnvironmentFile=/etc/peeria-worker-worker-" in req.get("user_data", "") and
                      "ExecStart=/usr/bin/p2ppd" in req.get("user_data", "") and
                      "--token" not in req.get("user_data", "") and
                      "systemctl enable --now" in req.get("user_data", "") and
                      req.get("labels", {}).get("peeria.worker") == "true"
                      for req in created_requests),
                  "Hetzner provisioning uses hardened persistent systemd worker unit and labels")
            check(all(bool(re.fullmatch(r"[0-9a-f]{32,128}", token)) for token in tokens) and
                  len(set(tokens)) == len(tokens) and
                  all(f"PEERIA_API_TOKEN={token}" in req.get("user_data", "") and
                      token not in next((line for line in req.get("user_data", "").splitlines()
                                         if "ExecStart=" in line), "")
                      for token, req in zip(tokens, created_requests)),
                  "Hetzner cloud-init injects unique per-worker token in env file, not argv")
            check(all("00-peeria-hardening.conf" in req.get("user_data", "") and
                      "PermitRootLogin no" in req.get("user_data", "") and
                      "PasswordAuthentication no" in req.get("user_data", "") and
                      "ssh_pwauth: false" in req.get("user_data", "") and
                      "AllowUsers deploy" in req.get("user_data", "") and
                      TEST_SSH_PUBLIC_KEY in req.get("user_data", "") and
                      req.get("ssh_keys") == [7]
                      for req in created_requests),
                  "Hetzner provisioning injects key-only sudo-user SSH hardening and resolves provider SSH keys")
            check(all("peeria worker preflight" in req.get("user_data", "") and
                      "data_dir=/var/lib/peeria-worker-worker-" in req.get("user_data", "")
                      for req in created_requests),
                  "Hetzner cloud-init uses per-worker unit/data dir and fail-fast port preflight")
            if yaml is not None:
                parsed_docs = [yaml.safe_load(req.get("user_data", ""))
                               for req in created_requests]
                check(all(isinstance(doc, dict) and isinstance(doc.get("runcmd"), list)
                          and doc.get("ssh_pwauth") is False for doc in parsed_docs),
                      "Hetzner cloud-init is valid YAML with hardening and runcmd")
        log_text = log_path.read_text(errors="replace")
        audit_text = audit_path.read_text(errors="replace") if audit_path.exists() else ""
        check(all(token and token not in log_text and token not in audit_text
                  for token in tokens),
              "Hetzner worker tokens never appear in supervisor logs or audit")

        tokens_by_worker = {}
        with lock:
            for s in servers.values():
                wid = (s.get("labels") or {}).get("peeria.worker_id", "")
                tokens_by_worker[wid] = s.get("worker_token", "")
        unauthenticated_denied = True
        authenticated_ok = True
        for worker in summary["workers"]:
            token = tokens_by_worker.get(worker["id"], "")
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/state", timeout=3)
                unauthenticated_denied = False
            except urllib.error.HTTPError as exc:
                if exc.code != 401:
                    unauthenticated_denied = False
            except Exception:
                unauthenticated_denied = False
            req = urllib.request.Request(
                worker["http_url"] + "/api/state",
                headers={"X-Peeria-Token": token} if token else {})
            try:
                with urllib.request.urlopen(req, timeout=3) as resp:
                    if resp.status != 200:
                        authenticated_ok = False
            except Exception:
                authenticated_ok = False
        check(unauthenticated_denied and authenticated_ok,
              "Hetzner worker HTTP API rejects missing token and accepts per-worker token")
        status = primary.get("/api/workers")
        check(len(status["workers"]) == 2,
              "Hetzner workers enrolled in primary directory")
        directory = primary.get("/api/workers/directory")["directory"]
        dir_workers = directory["workers"]
        check(all(w.get("provider") == "hetzner" and w.get("region") == "fsn1" and
                  w.get("host") for w in dir_workers) and
              len({w.get("host") for w in dir_workers}) == 2 and
              all("provider=hetzner" in w.get("failure_domain", "") and
                  "region=fsn1" in w.get("failure_domain", "")
                  for w in status["workers"]),
              "signed worker directory records Hetzner provider, region, hosts and failure domains")
        for cid, wids in summary["assignments"].items():
            worker = next(w for w in summary["workers"] if w["id"] == wids[0])
            token = tokens_by_worker.get(worker["id"], "")
            req = urllib.request.Request(
                worker["http_url"] + f"/api/catalog/collections/{cid}",
                headers={"X-Peeria-Token": token} if token else {})
            coll = json.loads(urllib.request.urlopen(
                req, timeout=5).read().decode("utf-8"))
            if not (coll.get("blocks_known") and
                    coll.get("blocks_present", 0) >= coll.get("block_count", 1)):
                raise PeerError("Hetzner mock worker did not fetch collection")
        check(True, "Hetzner worker fetched placement-assigned collection")

        script_proc.terminate()
        script_proc.wait(timeout=25)
        script_proc = None
        time.sleep(0.5)
        with lock:
            check(not servers, "Hetzner provisioner deleted servers on shutdown")
        for worker in summary["workers"]:
            try:
                urllib.request.urlopen(worker["http_url"] + "/api/health", timeout=1)
                raise PeerError("mock Hetzner worker still reachable after shutdown")
            except PeerError:
                raise
            except Exception:
                pass
        print("validation_provider_hetzner: all checks passed", flush=True)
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
            for s in list(servers.values()):
                pid = s.get("pid")
                if pid and alive(pid):
                    try:
                        os.kill(pid, signal.SIGKILL)
                    except OSError:
                        pass
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_provider_hetzner error: {exc}", file=sys.stderr)
        sys.exit(1)
