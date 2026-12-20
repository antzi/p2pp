#!/usr/bin/env python3
"""Mock external provisioner for the worker-pool command protocol.

Starts/stops a local p2ppd process from the JSON provision spec so provider
integration can be validated without cloud credentials. Real Docker/SSH/VPS
provider commands implement the same stdin/stdout JSON protocol.
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import signal
import subprocess
import sys
import time
from pathlib import Path


def alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def provision(spec: dict, issue_token: bool = False) -> dict:
    wid = spec["worker_id"]
    data_dir = Path(spec["data_dir"])
    data_dir.mkdir(parents=True, exist_ok=True)
    log_path = Path(spec["log_path"])
    log_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        spec["p2ppd"],
        "--data-dir", str(data_dir),
        "--listen-port", str(spec["listen_port"]),
        "--dht-port", str(spec["dht_port"]),
        "--http-bind", "127.0.0.1",
        "--http-port", str(spec["http_port"]),
        "--name", spec.get("name", f"Peeria Worker {wid}"),
        "--log-level", "info",
        "--no-upnp",
        "--no-lan-discovery",
    ]
    token = secrets.token_hex(32) if issue_token else ""
    env = None
    if token:
        env = os.environ.copy()
        env["PEERIA_API_TOKEN"] = token
    log = open(log_path, "ab")
    try:
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL, start_new_session=True,
                                env=env)
    finally:
        log.close()
    result = {
        "ok": True,
        "http_url": f"http://127.0.0.1:{spec['http_port']}",
        "endpoint": f"tcp://127.0.0.1:{spec['listen_port']}",
        "instance": {"worker_id": wid, "pid": proc.pid},
    }
    if token:
        result["worker_api_token"] = token
    return result


def destroy(instance: dict) -> dict:
    pid = int(instance.get("pid", 0))
    if pid > 0 and alive(pid):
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
    return {"ok": True}


def main() -> int:
    expected = os.environ.get("PEERIA_MOCK_EXPECT_SECRET", "")
    if expected and os.environ.get("PEERIA_PROVIDER_SECRET", "") != expected:
        print(json.dumps({"ok": False,
                          "error": "required provider secret missing from environment"}))
        return 1
    forbidden = os.environ.get("PEERIA_MOCK_FORBID_ARGV", "")
    if forbidden and forbidden in " ".join(sys.argv):
        print(json.dumps({"ok": False,
                          "error": "secret leaked into provisioner argv"}))
        return 1
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--placement-provider", default="")
    parser.add_argument("--placement-host", default="")
    parser.add_argument("--placement-region", default="")
    parser.add_argument("--placement-asn", default="")
    parser.add_argument("--record-env", action="append", default=[],
                        metavar="KEY=FILE",
                        help="append the environment value for KEY to FILE on provision (test only)")
    parser.add_argument("--issue-token", action="store_true",
                        help="generate a per-worker API token, pass it via child env and return worker_api_token (test only)")
    args = parser.parse_args()
    payload = json.loads(sys.stdin.read())
    action = payload.get("action")
    if action == "provision":
        spec = payload.get("spec") or {}
        result = provision(spec, issue_token=args.issue_token)
        for item in args.record_env:
            if "=" not in item:
                continue
            key, path = item.split("=", 1)
            try:
                with open(path, "a", encoding="utf-8") as f:
                    f.write(os.environ.get(key, "") + "\n")
            except OSError:
                pass
        if args.placement_provider:
            wid = str(spec.get("worker_id", "worker"))
            result["placement"] = {
                "host": args.placement_host or
                        f"{args.placement_provider}-{wid}",
                "provider": args.placement_provider,
                "asn": args.placement_asn,
                "region": args.placement_region,
            }
    elif action == "destroy":
        result = destroy(payload.get("instance") or {})
    else:
        result = {"ok": False, "error": f"unknown action: {action}"}
    print(json.dumps(result))
    return 0 if result.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())
