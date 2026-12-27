#!/usr/bin/env python3
"""Nomad command provisioner for scripts/peeria-worker-pool.py.

Implements the JSON stdin/stdout command provisioner protocol using the Nomad
HTTP API (one service job / Docker task per worker, host networking, a bind
mount for the worker data directory). Credentials are read from NOMAD_TOKEN
(never passed on the command line or logged); pass credentials through
`peeria-worker-pool.py --provisioner-env-file` in production.

Example:
  scripts/peeria-worker-pool.py --primary-url http://127.0.0.1:8787 \\
      --p2ppd build/server/p2ppd --provisioner command \\
      --provisioner-env-file ~/.peeria-nomad.env \\
      --provisioner-command "scripts/provisioner-nomad.py \\
          --api-base http://nomad.example:4646 --namespace peeria \\
          --image peeria-worker:latest \\
          --host-root /var/lib/peeria-workers"
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
from pathlib import Path


def query_path(path: str, params: dict) -> str:
    filtered = {k: str(v) for k, v in params.items()
                if v is not None and str(v) != ""}
    return path + ("?" + urllib.parse.urlencode(filtered) if filtered else "")


def api_call(base: str, token: str, method: str, path: str,
             body: dict | None = None) -> tuple[int, object]:
    data = None
    headers = {"Content-Type": "application/json"}
    if token:
        headers["X-Nomad-Token"] = token
    if body is not None:
        data = json.dumps(body).encode("utf-8")
    req = urllib.request.Request(base.rstrip("/") + path, data=data,
                                 method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            raw = resp.read()
            status = resp.status
    except urllib.error.HTTPError as exc:
        raw = exc.read()
        status = exc.code
    text = raw.decode("utf-8", errors="replace")
    try:
        parsed: object = json.loads(text) if text else {}
    except Exception:
        parsed = {"raw": text[:300]}
    if status >= 400:
        raise RuntimeError(f"Nomad API HTTP {status}: {str(parsed)[:300]}")
    return status, parsed


def build_job(args, spec: dict, job_id: str, worker_id: str, data_dir: str,
              listen_port: int, dht_port: int, http_port: int,
              worker_api_token: str) -> dict:
    container_args = [
        "--data-dir", "/data",
        "--listen-port", str(listen_port),
        "--dht-port", str(dht_port),
        "--http-bind", "0.0.0.0",
        "--http-port", str(http_port),
        "--name", str(spec.get("name", f"Peeria Worker {worker_id}")),
        "--log-level", args.log_level,
        "--no-upnp",
        "--no-lan-discovery",
    ]
    driver_config = {
        "image": args.image,
        "args": container_args,
        "mounts": [{
            "type": "bind",
            "source": data_dir,
            "target": "/data",
            "readonly": False,
        }],
    }
    if args.force_pull:
        driver_config["force_pull"] = True
    task = {
        "Name": "worker",
        "Driver": "docker",
        "Config": driver_config,
        "Env": {"PEERIA_WORKER_ID": worker_id,
                "PEERIA_API_TOKEN": worker_api_token},
        "Resources": {
            "CPU": max(1, args.cpu_mhz),
            "MemoryMB": max(1, args.memory_mb),
        },
    }
    group = {
        "Name": "worker",
        "Count": 1,
        "Networks": [{"Mode": "host"}],
        "Tasks": [task],
    }
    if args.node_class:
        group["Constraints"] = [{
            "LTarget": "${node.class}",
            "RTarget": args.node_class,
            "Operand": "=",
        }]
    job = {
        "ID": job_id,
        "Name": job_id,
        "Type": "service",
        "Datacenters": [args.datacenter],
        "Namespace": args.namespace,
        "Meta": {
            "peeria.worker": "true",
            "peeria.worker_id": worker_id,
            "peeria.http_port": str(http_port),
            "peeria.listen_port": str(listen_port),
            "peeria.dht_port": str(dht_port),
        },
        "TaskGroups": [group],
    }
    if args.region:
        job["Region"] = args.region
    return job


def node_address(base: str, token: str, node_id: str, args,
                 timeout: float = 15.0) -> str:
    deadline = time.time() + max(0.1, timeout)
    last_error = ""
    while time.time() < deadline:
        try:
            _, node = api_call(
                base, token, "GET",
                query_path(f"/v1/node/{urllib.parse.quote(node_id)}",
                           {"region": args.region}))
            if isinstance(node, dict):
                attrs = node.get("Attributes") or {}
                for key in ("unique.network.ip-address", "node.ip-address",
                            "unique.advertise.address"):
                    value = str(attrs.get(key, "")).strip()
                    if value:
                        return value
                last_error = "node has no known IP attribute"
            else:
                last_error = "unexpected node response"
        except Exception as exc:  # noqa: BLE001
            last_error = str(exc)
        time.sleep(max(0.05, args.poll_interval))
    raise RuntimeError(f"could not determine Nomad node address: {last_error}")


def provision(args, spec: dict, token: str) -> dict:
    worker_id = str(spec["worker_id"])
    listen_port = int(spec["listen_port"])
    dht_port = int(spec["dht_port"])
    http_port = int(spec["http_port"])
    job_id = args.name_prefix + worker_id + "-" + uuid.uuid4().hex[:8]
    data_dir = str(Path(args.host_root) / worker_id / "data")
    worker_api_token = secrets.token_hex(32)
    if args.prepare_host_dir:
        Path(data_dir).mkdir(parents=True, exist_ok=True)
    job = build_job(args, spec, job_id, worker_id, data_dir, listen_port,
                    dht_port, http_port, worker_api_token)
    api_call(
        args.api_base, token, "POST",
        query_path("/v1/jobs", {"namespace": args.namespace,
                                "region": args.region}),
        {"Job": job})
    deadline = time.time() + max(0.1, args.create_timeout)
    allocation = None
    last_status = "no allocations"
    while time.time() < deadline:
        _, allocs = api_call(
            args.api_base, token, "GET",
            query_path(f"/v1/job/{urllib.parse.quote(job_id)}/allocations",
                       {"namespace": args.namespace, "region": args.region}))
        if isinstance(allocs, list):
            running = [a for a in allocs
                       if isinstance(a, dict) and
                       a.get("ClientStatus") == "running"]
            if running:
                allocation = running[0]
                break
            last_status = ", ".join(
                f"{a.get('ID', '?')}:{a.get('ClientStatus', '?')}"
                for a in allocs if isinstance(a, dict)) or "no allocations"
        time.sleep(max(0.05, args.poll_interval))
    if allocation is None:
        raise RuntimeError(
            f"Nomad job {job_id} did not reach a running allocation in time "
            f"({last_status})")
    node_id = str(allocation.get("NodeID", ""))
    advertise_host = args.advertise_host
    controller_host = args.controller_http_host
    if (not advertise_host or not controller_host) and node_id:
        discovered = node_address(args.api_base, token, node_id, args)
        if not advertise_host:
            advertise_host = discovered
        if not controller_host:
            controller_host = discovered
    if not advertise_host or not controller_host:
        raise RuntimeError(
            "could not determine worker host; pass --advertise-host and "
            "--controller-http-host")
    return {
        "ok": True,
        "http_url": f"http://{controller_host}:{http_port}",
        "endpoint": f"tcp://{advertise_host}:{listen_port}",
        "worker_api_token": worker_api_token,
        "placement": {
            "host": node_id or args.datacenter,
            "provider": "nomad",
            "asn": "",
            "region": args.region or args.datacenter,
        },
        "instance": {
            "provider": "nomad",
            "job_id": job_id,
            "allocation_id": str(allocation.get("ID", "")),
            "node_id": node_id,
            "namespace": args.namespace,
            "region": args.region,
            "worker_id": worker_id,
            "host_data_dir": data_dir,
            "ports": {"http": http_port, "listen": listen_port, "dht": dht_port},
        },
    }


def destroy(args, instance: dict, token: str) -> dict:
    job_id = instance.get("job_id")
    if not job_id:
        return {"ok": True}
    namespace = instance.get("namespace") or args.namespace
    region = instance.get("region") if instance.get("region") is not None else args.region
    try:
        api_call(
            args.api_base, token, "DELETE",
            query_path(f"/v1/job/{urllib.parse.quote(str(job_id))}",
                       {"namespace": namespace, "region": region,
                        "purge": "true"}))
    except RuntimeError as exc:
        if "HTTP 404" not in str(exc):
            raise
    return {"ok": True}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--api-base", default=os.environ.get("NOMAD_ADDR",
                                                             "http://127.0.0.1:4646"))
    parser.add_argument("--token-env", default="NOMAD_TOKEN")
    parser.add_argument("--allow-anonymous", action="store_true",
                        help="allow requests without an ACL token (ACL-disabled clusters)")
    parser.add_argument("--namespace", default=os.environ.get("NOMAD_NAMESPACE", "default"))
    parser.add_argument("--region", default=os.environ.get("NOMAD_REGION", ""))
    parser.add_argument("--datacenter", default="dc1")
    parser.add_argument("--node-class", default="")
    parser.add_argument("--image", default=os.environ.get("PEERIA_WORKER_IMAGE",
                                                          "peeria-worker:latest"))
    parser.add_argument("--force-pull", action="store_true")
    parser.add_argument("--host-root", default=os.environ.get("PEERIA_NOMAD_HOST_ROOT",
                                                               "/var/lib/peeria-workers"))
    parser.add_argument("--prepare-host-dir", action="store_true",
                        help="create bind-mount dirs locally (single-node/local test only)")
    parser.add_argument("--name-prefix", default="peeria-worker-")
    parser.add_argument("--cpu-mhz", type=int, default=500)
    parser.add_argument("--memory-mb", type=int, default=512)
    parser.add_argument("--create-timeout", type=float, default=240.0)
    parser.add_argument("--poll-interval", type=float, default=2.0)
    parser.add_argument("--advertise-host", default="")
    parser.add_argument("--controller-http-host", default="")
    parser.add_argument("--log-level", default="info")
    args = parser.parse_args()
    token = os.environ.get(args.token_env, "")
    if not token and not args.allow_anonymous:
        print(json.dumps({"ok": False,
                          "error": f"missing API token environment variable {args.token_env}"}),
              flush=True)
        return 1
    try:
        payload = json.loads(sys.stdin.read())
        action = payload.get("action")
        if action == "provision":
            result = provision(args, payload.get("spec") or {}, token)
        elif action == "destroy":
            result = destroy(args, payload.get("instance") or {}, token)
        else:
            result = {"ok": False, "error": f"unknown action: {action}"}
        print(json.dumps(result), flush=True)
        return 0 if result.get("ok") else 1
    except Exception as exc:  # noqa: BLE001
        print(json.dumps({"ok": False, "error": str(exc)}), flush=True)
        print(f"provisioner-nomad error: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
