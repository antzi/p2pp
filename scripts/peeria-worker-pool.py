#!/usr/bin/env python3
"""Local Peeria worker-pool auto-deployer/supervisor.

Spawns independent peeria-node worker processes, enrolls their identities in the
primary's signed worker directory, connects them to the primary for catalog
sync, and asks placement-selected workers to fetch assigned collections. The
workers then act as independent content providers (discoverable via provider
PEX/worker directory) and can keep serving after the primary stops.

Usage:
  peeria-worker-pool.py --primary-url http://127.0.0.1:8787 \
      --p2ppd /path/to/p2ppd --count 2 --workers-dir /tmp/peeria-workers
"""

from __future__ import annotations

import argparse
import json
import os
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

STOP = False


def handle_signal(signum, frame):
    global STOP
    STOP = True


def http_json(url: str, method: str = "GET", body: dict | None = None,
              timeout: float = 8.0) -> dict:
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read()
    except urllib.error.HTTPError as exc:
        text = exc.read().decode("utf-8", errors="replace")
        raise RuntimeError(f"HTTP {exc.code} for {url}: {text[:300]}") from None
    return json.loads(raw.decode("utf-8"))


def wait_until(predicate, timeout: float = 30.0, interval: float = 0.2,
               description: str = "condition"):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(interval)
    raise RuntimeError(f"timed out waiting for {description}"
                       + (f" (last error: {last})" if last else ""))


def alloc_port(sock_type: int, used: set[int]) -> int:
    for _ in range(200):
        with socket.socket(socket.AF_INET, sock_type) as s:
            s.bind(("0.0.0.0", 0))
            port = int(s.getsockname()[1])
        if port not in used:
            used.add(port)
            return port
    raise RuntimeError("could not allocate port")


class Worker:
    def __init__(self, wid: str, data_dir: Path, log_path: Path, listen_port: int,
                 dht_port: int, http_port: int):
        self.id = wid
        self.data_dir = data_dir
        self.log_path = log_path
        self.listen_port = listen_port
        self.dht_port = dht_port
        self.http_port = http_port
        self.url = f"http://127.0.0.1:{http_port}"
        self.proc: subprocess.Popen | None = None
        self.identity_pk = ""
        self.device_pk = ""
        self.device_cert = ""

    def log_tail(self) -> str:
        try:
            return "\n".join(self.log_path.read_text(errors="replace").splitlines()[-30:])
        except OSError:
            return ""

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


def start_worker(args, wid: str, used_ports: set[int]) -> Worker:
    base = Path(args.workers_dir) / wid
    data_dir = base / "data"
    data_dir.mkdir(parents=True, exist_ok=True)
    listen_port = alloc_port(socket.SOCK_STREAM, used_ports)
    dht_port = alloc_port(socket.SOCK_DGRAM, used_ports)
    http_port = alloc_port(socket.SOCK_STREAM, used_ports)
    log_path = base / "p2ppd.log"
    worker = Worker(wid, data_dir, log_path, listen_port, dht_port, http_port)
    cmd = [
        str(Path(args.p2ppd).resolve()),
        "--data-dir", str(data_dir),
        "--listen-port", str(listen_port),
        "--dht-port", str(dht_port),
        "--http-bind", "127.0.0.1",
        "--http-port", str(http_port),
        "--name", f"Peeria Worker {wid}",
        "--log-level", "info",
        "--no-upnp",
        "--no-lan-discovery",
    ]
    log = open(log_path, "ab")
    try:
        worker.proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                       stdin=subprocess.DEVNULL)
    finally:
        log.close()

    def healthy():
        if worker.proc.poll() is not None:
            raise RuntimeError(f"{wid} exited early:\n{worker.log_tail()}")
        data = http_json(worker.url + "/api/health", timeout=1.0)
        return bool(data.get("ok"))

    wait_until(healthy, timeout=45, description=f"{wid} health")
    state = http_json(worker.url + "/api/state")
    worker.identity_pk = state["identity_pk"]
    worker.device_pk = state["device_pk"]
    worker.device_cert = state["device_cert"]
    return worker


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--primary-url", required=True)
    parser.add_argument("--p2ppd", required=True)
    parser.add_argument("--count", type=int, default=1)
    parser.add_argument("--workers-dir", default="")
    parser.add_argument("--replicas", type=int, default=1)
    parser.add_argument("--collections", default="",
                        help="comma-separated collection ids (default: from primary catalog feed)")
    parser.add_argument("--ready-file", default="")
    parser.add_argument("--max-collections", type=int, default=64)
    args = parser.parse_args()
    if args.count < 1:
        print("count must be >= 1", file=sys.stderr)
        return 2
    if not args.workers_dir:
        args.workers_dir = f"/tmp/peeria-workers-{os.getpid()}"
    Path(args.workers_dir).mkdir(parents=True, exist_ok=True)

    signal.signal(signal.SIGTERM, handle_signal)
    signal.signal(signal.SIGINT, handle_signal)
    workers: list[Worker] = []
    enrolled: list[str] = []
    primary_url = args.primary_url.rstrip("/")
    try:
        primary_state = http_json(primary_url + "/api/state")
        primary_pk = primary_state["identity_pk"]
        primary_port = int(primary_state["listen_port"])

        used_ports: set[int] = set()
        for i in range(args.count):
            wid = f"worker-{i + 1}"
            worker = start_worker(args, wid, used_ports)
            workers.append(worker)
            enroll = http_json(primary_url + "/api/workers", "POST", {
                "id": wid,
                "identity_pk": worker.identity_pk,
                "device_pk": worker.device_pk,
                "device_cert": worker.device_cert,
                "endpoints": [f"tcp://127.0.0.1:{worker.listen_port}"],
                "roles": "content",
                "host": f"local-{wid}",
                "provider": "local",
                "asn": "local",
                "region": f"local-{wid}",
                "weight": 1.0,
            })
            if not enroll.get("ok"):
                raise RuntimeError(f"failed to enroll {wid}: {enroll}")
            enrolled.append(wid)
            http_json(worker.url + "/api/contacts", "POST", {
                "pk": primary_pk, "name": "Primary", "auto_download": False,
            })
            http_json(primary_url + "/api/contacts", "POST", {
                "pk": worker.identity_pk, "name": wid, "auto_download": False,
            })
            http_json(worker.url + "/api/peers/connect", "POST", {
                "pk": primary_pk, "host": "127.0.0.1", "port": primary_port,
            })

        def worker_connected(worker: Worker):
            st = http_json(worker.url + "/api/state")
            return int(st.get("network", {}).get("peers", 0)) >= 1

        for worker in workers:
            wait_until(lambda w=worker: worker_connected(w), timeout=30,
                       description=f"{worker.id} connects to primary")

        if args.collections:
            collections = [c.strip() for c in args.collections.split(",") if c.strip()]
        else:
            feed = http_json(primary_url + "/api/catalog/feed?limit=200")
            collections = []
            for entry in feed.get("entries", []):
                for media in entry.get("media", []):
                    cid = str(media.get("collection", ""))
                    if len(cid) == 64 and cid not in collections:
                        collections.append(cid)
            collections = collections[:args.max_collections]

        primary_feed = http_json(primary_url + "/api/catalog/feed?limit=1")
        primary_seq = 0
        for head in primary_feed.get("heads", []):
            if head.get("author") == primary_pk:
                primary_seq = max(primary_seq, int(head.get("head_seq", 0)))

        for worker in workers:
            if primary_seq > 0:
                def synced(w=worker):
                    feed = http_json(w.url + "/api/catalog/feed?limit=1")
                    return any(h.get("author") == primary_pk and
                               int(h.get("head_seq", 0)) >= primary_seq
                               for h in feed.get("heads", []))
                wait_until(synced, timeout=30,
                           description=f"{worker.id} catalog sync")
            for cid in collections:
                def has_manifest(w=worker, c=cid):
                    try:
                        d = http_json(w.url + f"/api/catalog/collections/{c}")
                        return d.get("blocks_known")
                    except Exception:
                        return False
                wait_until(has_manifest, timeout=30,
                           description=f"{worker.id} collection metadata")

        workers_by_id = {w.id: w for w in workers}
        assignments: dict[str, list[str]] = {}
        for cid in collections:
            placement = http_json(
                primary_url + f"/api/catalog/collections/{cid}/placement?replicas={args.replicas}")
            selected = [r["worker"] for r in placement.get("replicas", [])]
            selected = [wid for wid in selected if wid in workers_by_id]
            if not selected:
                raise RuntimeError(f"placement for {cid} selected no managed workers")
            assignments[cid] = selected
            for wid in selected:
                worker = workers_by_id[wid]
                http_json(worker.url + f"/api/catalog/collections/{cid}/fetch",
                          "POST", {})
                def collection_fetched(w=worker, c=cid):
                    d = http_json(w.url + f"/api/catalog/collections/{c}")
                    return (d.get("blocks_known") and
                            d.get("blocks_present", 0) >= d.get("block_count", 1))
                wait_until(collection_fetched, timeout=45,
                           description=f"{wid} downloads {cid[:12]}")

        summary = {
            "event": "ready",
            "workers": [{
                "id": w.id,
                "identity_pk": w.identity_pk,
                "device_pk": w.device_pk,
                "http_url": w.url,
                "endpoints": [f"tcp://127.0.0.1:{w.listen_port}"],
                "listen_port": w.listen_port,
            } for w in workers],
            "assignments": assignments,
        }
        if args.ready_file:
            ready_path = Path(args.ready_file)
            tmp = ready_path.with_suffix(".tmp")
            tmp.write_text(json.dumps(summary, indent=2), encoding="utf-8")
            tmp.replace(ready_path)
        print("WORKER_POOL_READY " + json.dumps(summary), flush=True)

        while not STOP:
            for worker in workers:
                if worker.proc is not None and worker.proc.poll() is not None:
                    raise RuntimeError(f"{worker.id} exited unexpectedly:\n{worker.log_tail()}")
            time.sleep(0.2)
        return 0
    except Exception as exc:  # noqa: BLE001
        print(f"worker pool error: {exc}", file=sys.stderr, flush=True)
        return 1
    finally:
        for worker in workers:
            worker.stop()
        for wid in enrolled:
            try:
                http_json(primary_url + "/api/workers/remove", "POST", {"id": wid},
                          timeout=1.0)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
