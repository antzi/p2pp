#!/usr/bin/env python3
"""Local Peeria worker-pool auto-deployer/supervisor.

Spawns independent peeria-node worker processes, enrolls their identities in the
primary's signed worker directory, connects them to the primary for catalog
sync, and asks placement-selected workers to fetch assigned collections. The
workers then act as independent content providers (discoverable via provider
PEX/worker directory) and can keep serving after the primary stops.

Optional auto-scaling: with --auto-scale --collections-per-worker N, the
supervisor keeps ceil(collections / N) workers between --min-workers and
--max-workers, spawning new workers and redistributing collections on scale-up,
or removing least-loaded workers (after redirection/re-fetch) on scale-down.
Provider credentials can be supplied via --provisioner-env-file, lifecycle
events logged with --audit-log (JSONL), and new provisions capped per UTC day
with --daily-provision-limit (state in --budget-file). Passing
--provisioner-command multiple times round-robins new workers across provider
commands (with destroy routed back to the originating provider).

Usage:
  peeria-worker-pool.py --primary-url http://127.0.0.1:8787 \
      --p2ppd /path/to/p2ppd --count 2 --workers-dir /tmp/peeria-workers
"""

from __future__ import annotations

import argparse
import json
import math
from datetime import datetime, timezone
import os
import re
import shlex
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

STOP = False


def redact_worker_tokens(text: str) -> str:
    return re.sub(r'("worker_api_token"\s*:\s*")[^"]*(")',
                  r'\1[redacted]\2', text)


def handle_signal(signum, frame):
    global STOP
    STOP = True


def http_json(url: str, method: str = "GET", body: dict | None = None,
              timeout: float = 8.0, token: str = "") -> dict:
    data = None
    headers = {}
    if token:
        headers["X-Peeria-Token"] = token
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
        self.endpoint = f"tcp://127.0.0.1:{listen_port}"
        self.instance: dict = {}
        self.proc: subprocess.Popen | None = None
        self.identity_pk = ""
        self.device_pk = ""
        self.device_cert = ""
        self.host = ""
        self.provider = ""
        self.asn = ""
        self.region = ""
        self.api_token = ""  # per-worker token; never logged or included in summaries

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


class BudgetBlocked(RuntimeError):
    pass


class AuditLog:
    def __init__(self, path: str):
        self.path = Path(path) if path else None
        if self.path is not None:
            self.path.parent.mkdir(parents=True, exist_ok=True)

    def write(self, event: str, **fields):
        if self.path is None:
            return
        record = {
            "ts": datetime.now(timezone.utc).isoformat(),
            "event": event,
        }
        record.update(fields)
        try:
            with open(self.path, "a", encoding="utf-8") as f:
                f.write(json.dumps(record, sort_keys=True) + "\n")
        except OSError:
            pass


class EnvFileTracker:
    """Loads a KEY=VALUE provider env file on every call and audits rotation.

    Values are never logged; only changed key names are recorded when the
    file content changes (e.g. an operator atomically replaces tokens).
    """

    def __init__(self, path: str, audit: AuditLog | None = None):
        self.path = Path(path) if path else None
        self.audit = audit
        self.last: dict[str, str] | None = None

    def load(self) -> dict[str, str]:
        if self.path is None:
            return {}
        if not self.path.exists():
            raise RuntimeError(f"provisioner env file not found: {self.path}")
        values: dict[str, str] = {}
        for line in self.path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            if line.startswith("export "):
                line = line[7:].strip()
            key, value = line.split("=", 1)
            key = key.strip()
            value = value.strip()
            if len(value) >= 2 and value[0] == value[-1] and value[0] in ("'", '"'):
                value = value[1:-1]
            if key:
                values[key] = value
        if self.last is not None and values != self.last:
            changed = sorted(
                k for k in set(self.last) | set(values)
                if self.last.get(k) != values.get(k))
            if self.audit is not None:
                self.audit.write("credentials_reloaded",
                                 env_file=str(self.path), keys=changed)
        self.last = values
        return values


class DailyProvisionBudget:
    """UTC-day provision counter persisted to a small JSON state file.

    limit == 0 means unlimited. A new UTC day resets the counter (including
    for a supervisor that stays running across midnight), and restarts read
    the current day's count so the cap cannot be bypassed by restarting.
    """

    def __init__(self, path: str, limit: int):
        self.path = Path(path) if path else None
        self.limit = max(0, limit)
        self.day = datetime.now(timezone.utc).date().isoformat()
        self.count = 0
        if self.path is not None and self.path.exists():
            try:
                data = json.loads(self.path.read_text(encoding="utf-8"))
                if data.get("day") == self.day:
                    self.count = max(0, int(data.get("provisions", 0)))
            except Exception:
                pass

    def _roll_day(self):
        today = datetime.now(timezone.utc).date().isoformat()
        if today != self.day:
            self.day = today
            self.count = 0

    def allow(self) -> bool:
        self._roll_day()
        return self.limit == 0 or self.count < self.limit

    def record(self):
        self._roll_day()
        self.count += 1
        if self.path is not None:
            try:
                self.path.parent.mkdir(parents=True, exist_ok=True)
                tmp = self.path.with_suffix(".tmp")
                tmp.write_text(json.dumps({
                    "day": self.day,
                    "provisions": self.count,
                }), encoding="utf-8")
                tmp.replace(self.path)
            except OSError:
                pass

    def remaining(self) -> int:
        self._roll_day()
        if self.limit == 0:
            return -1
        return max(0, self.limit - self.count)


class CommandProvisioner:
    """External provisioner protocol: JSON on stdin, JSON on stdout.

    provision spec -> {"http_url", "endpoint", "instance": {...},
                       "placement": {"host", "provider", "asn", "region"}}
    destroy payload -> {"ok": true}

    `placement` is optional failure-domain metadata; when absent the
    supervisor falls back to fields from `instance` or generic labels.
    """

    def __init__(self, command: str, env_file: str = "",
                 audit: AuditLog | None = None,
                 tracker: EnvFileTracker | None = None):
        self.argv = shlex.split(command)
        if not self.argv:
            raise RuntimeError("empty provisioner command")
        self.env_file = env_file
        self.env_tracker = tracker or EnvFileTracker(env_file, audit)

    def _environment(self) -> dict:
        env = os.environ.copy()
        env.update(self.env_tracker.load())
        return env

    def _call(self, payload: dict) -> dict:
        proc = subprocess.run(self.argv, input=json.dumps(payload).encode("utf-8"),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=120, env=self._environment())
        if proc.returncode != 0:
            err = redact_worker_tokens(
                proc.stderr.decode("utf-8", errors="replace").strip())
            raise RuntimeError(f"provisioner command failed ({proc.returncode}): {err[:400]}")
        try:
            result = json.loads(proc.stdout.decode("utf-8"))
        except Exception as exc:  # noqa: BLE001
            preview = redact_worker_tokens(
                proc.stdout[:300].decode("utf-8", errors="replace"))
            raise RuntimeError(f"provisioner returned invalid JSON: {preview!r}") from exc
        if not isinstance(result, dict):
            raise RuntimeError("provisioner response must be a JSON object")
        return result

    def provision(self, spec: dict) -> dict:
        return self._call({"action": "provision", "spec": spec})

    def destroy(self, instance: dict) -> dict:
        return self._call({"action": "destroy", "instance": instance})


class MultiCommandProvisioner:
    """Round-robin over multiple provider commands for failure-domain diversity.

    Each provision records the chosen provider slot in the opaque instance
    metadata so destroy is routed back to the provider that created it.
    """

    def __init__(self, commands: list[str], env_file: str = "",
                 audit: AuditLog | None = None):
        tracker = EnvFileTracker(env_file, audit)
        self.provisioners = [
            CommandProvisioner(command, env_file, audit, tracker)
            for command in commands
        ]
        if not self.provisioners:
            raise RuntimeError("empty provisioner command list")
        self.next_index = 0

    def provision(self, spec: dict) -> dict:
        idx = self.next_index % len(self.provisioners)
        self.next_index += 1
        result = self.provisioners[idx].provision(spec)
        instance = result.get("instance")
        if not isinstance(instance, dict):
            instance = {}
        instance["_provisioner_index"] = idx
        result["instance"] = instance
        return result

    def destroy(self, instance: dict) -> dict:
        try:
            idx = int(instance.get("_provisioner_index", 0))
        except (TypeError, ValueError):
            idx = 0
        if idx < 0 or idx >= len(self.provisioners):
            idx = 0
        return self.provisioners[idx].destroy(instance)


def start_worker_process(args, wid: str, used_ports: set[int],
                         provisioner: CommandProvisioner | None = None) -> Worker:
    base = Path(args.workers_dir) / wid
    data_dir = base / "data"
    data_dir.mkdir(parents=True, exist_ok=True)
    listen_port = alloc_port(socket.SOCK_STREAM, used_ports)
    dht_port = alloc_port(socket.SOCK_DGRAM, used_ports)
    http_port = alloc_port(socket.SOCK_STREAM, used_ports)
    log_path = base / "p2ppd.log"
    worker = Worker(wid, data_dir, log_path, listen_port, dht_port, http_port)
    if provisioner is None:
        worker.provider = "local"
        worker.host = socket.gethostname() or "local"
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
    else:
        spec = {
            "worker_id": wid,
            "p2ppd": str(Path(args.p2ppd).resolve()),
            "data_dir": str(data_dir),
            "log_path": str(log_path),
            "listen_port": listen_port,
            "dht_port": dht_port,
            "http_port": http_port,
            "name": f"Peeria Worker {wid}",
        }
        result = provisioner.provision(spec)
        if result.get("ok") is False:
            raise RuntimeError(f"provisioner failed for {wid}: {result}")
        if result.get("http_url"):
            worker.url = str(result["http_url"]).rstrip("/")
        if result.get("endpoint"):
            worker.endpoint = str(result["endpoint"])
        elif result.get("listen_port"):
            worker.listen_port = int(result["listen_port"])
            worker.endpoint = f"tcp://127.0.0.1:{worker.listen_port}"
        worker.instance = result.get("instance") or {}
        worker.api_token = str(result.get("worker_api_token") or "")
        placement = result.get("placement") or {}
        instance = worker.instance
        worker.provider = str(
            placement.get("provider") or instance.get("provider") or "command")
        worker.host = str(
            placement.get("host") or instance.get("host") or
            instance.get("name") or f"{worker.provider}-{wid}")
        worker.asn = str(
            placement.get("asn") or instance.get("asn") or "")
        worker.region = str(
            placement.get("region") or instance.get("region") or
            instance.get("location") or "")

    def healthy():
        if worker.proc is not None and worker.proc.poll() is not None:
            raise RuntimeError(f"{wid} exited early:\n{worker.log_tail()}")
        data = http_json(worker.url + "/api/health", timeout=1.0,
                         token=worker.api_token)
        return bool(data.get("ok"))

    wait_until(healthy, timeout=45, description=f"{wid} health")
    state = http_json(worker.url + "/api/state", token=worker.api_token)
    worker.identity_pk = state["identity_pk"]
    worker.device_pk = state["device_pk"]
    worker.device_cert = state["device_cert"]
    return worker


class WorkerPool:
    def __init__(self, args, primary_url: str, primary_pk: str, primary_port: int,
                 provisioner: CommandProvisioner | None = None,
                 audit: AuditLog | None = None,
                 budget: DailyProvisionBudget | None = None):
        self.args = args
        self.provisioner = provisioner
        self.audit = audit or AuditLog("")
        self.budget = budget or DailyProvisionBudget("", 0)
        self.last_budget_blocked_target = 0
        self.primary_url = primary_url
        self.primary_pk = primary_pk
        self.primary_port = primary_port
        self.workers: dict[str, Worker] = {}
        self.assignments: dict[str, list[str]] = {}
        self.ensured: set[tuple[str, str]] = set()
        self.enrolled: list[str] = []
        self.next_index = 1
        self.used_ports: set[int] = set()
        self.revision = 0
        self.status_write_lock = False

    def current_collections(self) -> list[str]:
        if self.args.collections:
            return [c.strip() for c in self.args.collections.split(",") if c.strip()]
        feed = http_json(self.primary_url + "/api/catalog/feed?limit=200")
        collections: list[str] = []
        for entry in feed.get("entries", []):
            for media in entry.get("media", []):
                cid = str(media.get("collection", ""))
                if len(cid) == 64 and cid not in collections:
                    collections.append(cid)
        return collections[:self.args.max_collections]

    def primary_head_seq(self) -> int:
        feed = http_json(self.primary_url + "/api/catalog/feed?limit=1")
        seq = 0
        for head in feed.get("heads", []):
            if head.get("author") == self.primary_pk:
                seq = max(seq, int(head.get("head_seq", 0)))
        return seq

    def plan_desired_workers(self, collections: list[str],
                             collections_per_worker: int) -> int:
        if not self.args.collections:
            try:
                plan = http_json(
                    self.primary_url +
                    f"/api/workers/autoscale-plan?collections_per_worker={collections_per_worker}" +
                    f"&min_workers={self.args.min_workers}" +
                    f"&max_workers={self.args.max_workers}")
                if plan.get("ok"):
                    return int(plan["desired_workers"])
            except Exception:
                pass
        cpw = collections_per_worker if collections_per_worker > 0 else 1
        desired = int(math.ceil(len(collections) / cpw)) if collections else self.args.min_workers
        return max(self.args.min_workers, min(self.args.max_workers, desired))

    def spawn_worker(self) -> Worker:
        wid = f"worker-{self.next_index}"
        if not self.budget.allow():
            raise BudgetBlocked("daily provision budget exhausted")
        self.next_index += 1
        try:
            worker = start_worker_process(self.args, wid, self.used_ports,
                                          self.provisioner)
        except Exception as exc:
            self.audit.write("provision_failed", worker_id=wid,
                             provider=self.args.provisioner,
                             error=str(exc)[:300])
            raise
        self.budget.record()
        self.last_budget_blocked_target = 0
        self.audit.write("provisioned", worker_id=wid,
                         provider=self.args.provisioner,
                         endpoint=worker.endpoint, http_url=worker.url)
        enroll = http_json(self.primary_url + "/api/workers", "POST", {
            "id": wid,
            "identity_pk": worker.identity_pk,
            "device_pk": worker.device_pk,
            "device_cert": worker.device_cert,
            "endpoints": [worker.endpoint],
            "roles": "content",
            "host": worker.host,
            "provider": worker.provider,
            "asn": worker.asn,
            "region": worker.region,
            "weight": 1.0,
        })
        if not enroll.get("ok"):
            self.audit.write("enroll_failed", worker_id=wid,
                             error=str(enroll)[:300])
            self.destroy_worker(worker)
            raise RuntimeError(f"failed to enroll {wid}: {enroll}")
        self.enrolled.append(wid)
        self.audit.write("enrolled", worker_id=wid,
                         identity_pk=worker.identity_pk,
                         epoch=enroll.get("epoch", 0))
        try:
            http_json(worker.url + "/api/contacts", "POST", {
                "pk": self.primary_pk, "name": "Primary", "auto_download": False,
            }, token=worker.api_token)
            http_json(self.primary_url + "/api/contacts", "POST", {
                "pk": worker.identity_pk, "name": wid, "auto_download": False,
            })
            http_json(worker.url + "/api/peers/connect", "POST", {
                "pk": self.primary_pk, "host": "127.0.0.1",
                "port": self.primary_port,
            }, token=worker.api_token)

            def connected():
                st = http_json(worker.url + "/api/state", token=worker.api_token)
                return int(st.get("network", {}).get("peers", 0)) >= 1

            wait_until(connected, timeout=30, description=f"{wid} connects to primary")
        except Exception as exc:
            self.audit.write("enroll_failed", worker_id=wid, error=str(exc)[:300])
            self.destroy_worker(worker)
            raise
        self.audit.write("connected", worker_id=wid)
        self.workers[wid] = worker
        return worker

    def destroy_worker(self, worker: Worker):
        if worker.proc is not None:
            worker.stop()
        elif self.provisioner is not None:
            try:
                self.provisioner.destroy(worker.instance)
            except Exception:
                pass
        self.audit.write("worker_destroyed", worker_id=worker.id,
                         provider=self.args.provisioner)

    def sync_catalog(self, worker: Worker, seq: int):
        if seq <= 0:
            return

        def synced():
            feed = http_json(worker.url + "/api/catalog/feed?limit=1",
                             token=worker.api_token)
            return any(h.get("author") == self.primary_pk and
                       int(h.get("head_seq", 0)) >= seq
                       for h in feed.get("heads", []))

        wait_until(synced, timeout=30, description=f"{worker.id} catalog sync")

    def ensure_collection(self, wid: str, cid: str):
        if (wid, cid) in self.ensured:
            return
        worker = self.workers[wid]

        def has_manifest():
            try:
                d = http_json(worker.url + f"/api/catalog/collections/{cid}",
                              token=worker.api_token)
                return d.get("blocks_known")
            except Exception:
                return False

        wait_until(has_manifest, timeout=30,
                   description=f"{wid} collection metadata")
        http_json(worker.url + f"/api/catalog/collections/{cid}/fetch", "POST", {},
                  token=worker.api_token)

        def fetched():
            d = http_json(worker.url + f"/api/catalog/collections/{cid}",
                          token=worker.api_token)
            return (d.get("blocks_known") and
                    d.get("blocks_present", 0) >= d.get("block_count", 1))

        wait_until(fetched, timeout=45, description=f"{wid} downloads {cid[:12]}")
        self.ensured.add((wid, cid))

    def refresh_assignments(self, recompute: bool, collections: list[str] | None = None) -> bool:
        cols = collections if collections is not None else self.current_collections()
        new_assign: dict[str, list[str]] = {}
        changed = False
        for cid in cols:
            if not recompute and cid in self.assignments:
                new_assign[cid] = self.assignments[cid]
                continue
            placement = http_json(
                self.primary_url +
                f"/api/catalog/collections/{cid}/placement?replicas={self.args.replicas}")
            selected = [r["worker"] for r in placement.get("replicas", [])]
            selected = [wid for wid in selected if wid in self.workers]
            if not selected:
                raise RuntimeError(f"placement for {cid} selected no managed workers")
            new_assign[cid] = selected
            if self.assignments.get(cid) != selected:
                changed = True
                self.audit.write("assigned", collection=cid, workers=selected)
            for wid in selected:
                self.ensure_collection(wid, cid)
        if set(new_assign.keys()) != set(self.assignments.keys()):
            changed = True
        self.assignments = new_assign
        return changed

    def summary(self) -> dict:
        return {
            "event": "ready" if self.revision == 0 else "update",
            "revision": self.revision,
            "workers": [{
                "id": w.id,
                "identity_pk": w.identity_pk,
                "device_pk": w.device_pk,
                "http_url": w.url,
                "endpoints": [w.endpoint],
                "listen_port": w.listen_port,
            } for w in self.workers.values()],
            "assignments": self.assignments,
        }

    def publish_status(self):
        self.revision += 1
        summary = self.summary()
        if self.args.ready_file:
            ready_path = Path(self.args.ready_file)
            tmp = ready_path.with_suffix(".tmp")
            tmp.write_text(json.dumps(summary, indent=2), encoding="utf-8")
            tmp.replace(ready_path)
        self.audit.write("pool_ready" if self.revision == 1 else "pool_update",
                         revision=self.revision,
                         workers=[w["id"] for w in summary["workers"]],
                         assignments=len(summary["assignments"]))
        if self.revision == 1:
            print("WORKER_POOL_READY " + json.dumps(summary), flush=True)
        else:
            print("WORKER_POOL_UPDATE " + json.dumps(summary), flush=True)

    def scale_up(self, target: int):
        added = []
        blocked = False
        while len(self.workers) < target:
            try:
                worker = self.spawn_worker()
            except BudgetBlocked:
                blocked = True
                break
            added.append(worker.id)
        seq = self.primary_head_seq()
        for wid in added:
            self.sync_catalog(self.workers[wid], seq)
        if added:
            self.audit.write("scale_up", target=target, added=added,
                             workers=len(self.workers))
        if blocked and self.last_budget_blocked_target != target:
            self.audit.write("budget_blocked", target=target,
                             workers=len(self.workers),
                             daily_limit=self.budget.limit,
                             provisions_today=self.budget.count,
                             remaining=self.budget.remaining())
            self.last_budget_blocked_target = target
        return added

    def scale_down(self, target: int):
        removed = []
        while len(self.workers) > target:
            counts = {wid: 0 for wid in self.workers}
            for wids in self.assignments.values():
                for wid in wids:
                    if wid in counts:
                        counts[wid] += 1
            victim = min(self.workers, key=lambda wid: (counts.get(wid, 0), wid))
            try:
                http_json(self.primary_url + "/api/workers/remove", "POST",
                          {"id": victim})
            except Exception:
                pass
            victim_worker = self.workers.pop(victim)
            for key in [k for k in self.ensured if k[0] == victim]:
                self.ensured.discard(key)
            self.refresh_assignments(True)
            self.destroy_worker(victim_worker)
            removed.append(victim)
        if removed:
            self.audit.write("scale_down", target=target, removed=removed,
                             workers=len(self.workers))
        return removed


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--primary-url", required=True)
    parser.add_argument("--p2ppd", required=True)
    parser.add_argument("--count", type=int, default=1)
    parser.add_argument("--min-workers", type=int, default=0)
    parser.add_argument("--max-workers", type=int, default=0)
    parser.add_argument("--auto-scale", action="store_true")
    parser.add_argument("--collections-per-worker", type=int, default=0)
    parser.add_argument("--scale-interval", type=float, default=2.0)
    parser.add_argument("--provisioner", choices=["local", "command"], default="local")
    parser.add_argument("--provisioner-command", action="append", default=[],
                        help="provider command; repeat to round-robin across multiple providers")
    parser.add_argument("--provisioner-env-file", default="",
                        help="KEY=VALUE env vars (e.g. cloud tokens) passed only to provider commands")
    parser.add_argument("--audit-log", default="", help="JSON-lines audit log path")
    parser.add_argument("--daily-provision-limit", type=int, default=0,
                        help="max new worker provisions per UTC day (0 = unlimited)")
    parser.add_argument("--budget-file", default="",
                        help="daily budget state file (default: <workers-dir>/provision-budget.json)")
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
    if args.min_workers <= 0:
        args.min_workers = args.count
    if args.max_workers <= 0:
        args.max_workers = max(args.min_workers, args.count)
    if args.collections_per_worker > 0 and args.max_workers > args.min_workers:
        args.auto_scale = True
    if not args.workers_dir:
        args.workers_dir = f"/tmp/peeria-workers-{os.getpid()}"
    Path(args.workers_dir).mkdir(parents=True, exist_ok=True)

    signal.signal(signal.SIGTERM, handle_signal)
    signal.signal(signal.SIGINT, handle_signal)
    pool: WorkerPool | None = None
    primary_url = args.primary_url.rstrip("/")
    try:
        primary_state = http_json(primary_url + "/api/state")
        primary_pk = primary_state["identity_pk"]
        primary_port = int(primary_state["listen_port"])
        audit = AuditLog(args.audit_log)
        command_provisioner = None
        if args.provisioner == "command":
            commands = [c for c in args.provisioner_command if c.strip()]
            if not commands:
                raise RuntimeError("--provisioner command requires --provisioner-command")
            if len(commands) == 1:
                command_provisioner = CommandProvisioner(
                    commands[0], args.provisioner_env_file, audit)
            else:
                command_provisioner = MultiCommandProvisioner(
                    commands, args.provisioner_env_file, audit)
        budget_file = args.budget_file or str(
            Path(args.workers_dir) / "provision-budget.json")
        budget = DailyProvisionBudget(budget_file, args.daily_provision_limit)
        pool = WorkerPool(args, primary_url, primary_pk, primary_port,
                          command_provisioner, audit, budget)
        audit.write("supervisor_start", primary_url=primary_url,
                    initial_workers=args.count, min_workers=args.min_workers,
                    max_workers=args.max_workers,
                    daily_provision_limit=args.daily_provision_limit)
        pool.scale_up(args.count)
        seq = pool.primary_head_seq()
        for worker in pool.workers.values():
            pool.sync_catalog(worker, seq)
        pool.refresh_assignments(True)
        pool.publish_status()

        next_scale = time.time() + max(0.1, args.scale_interval)
        while not STOP:
            for worker in pool.workers.values():
                if worker.proc is not None and worker.proc.poll() is not None:
                    raise RuntimeError(f"{worker.id} exited unexpectedly:\n{worker.log_tail()}")
            if args.auto_scale and time.time() >= next_scale:
                next_scale = time.time() + max(0.1, args.scale_interval)
                collections = pool.current_collections()
                cpw = args.collections_per_worker if args.collections_per_worker > 0 else 1
                desired = pool.plan_desired_workers(collections, cpw)
                changed = False
                if desired > len(pool.workers):
                    pool.scale_up(desired)
                    changed = True
                elif desired < len(pool.workers):
                    pool.scale_down(desired)
                    changed = True
                if pool.refresh_assignments(changed, collections):
                    changed = True
                if changed:
                    pool.publish_status()
            time.sleep(0.2)
        return 0
    except Exception as exc:  # noqa: BLE001
        print(f"worker pool error: {exc}", file=sys.stderr, flush=True)
        return 1
    finally:
        if pool is not None:
            for worker in pool.workers.values():
                pool.destroy_worker(worker)
            pool.audit.write("supervisor_stop")
            for wid in pool.enrolled:
                try:
                    http_json(primary_url + "/api/workers/remove", "POST",
                              {"id": wid}, timeout=1.0)
                except Exception:
                    pass


if __name__ == "__main__":
    sys.exit(main())
