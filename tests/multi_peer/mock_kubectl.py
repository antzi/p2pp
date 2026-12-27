#!/usr/bin/env python3
"""Minimal kubectl emulator for validating scripts/provisioner-k8s.py.

Handles `apply -f -` (Pod JSON) by launching the local p2ppd binary given in
PEERIA_MOCK_P2PPD using the Pod container args/volume hostPath, and
`delete pod NAME` by terminating that process. Not a real Kubernetes client.
"""

from __future__ import annotations

import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path


def pid_path(state_dir: Path, name: str) -> Path:
    return state_dir / (name.replace("/", "_") + ".pid")


def alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def do_apply(args: list[str]) -> int:
    if "-f" not in args:
        print("mock kubectl: apply requires -f -", file=sys.stderr)
        return 1
    manifest = json.loads(sys.stdin.read())
    name = manifest["metadata"]["name"]
    pod_spec = manifest["spec"]
    container = pod_spec["containers"][0]
    data_dir = pod_spec["volumes"][0]["hostPath"]["path"]
    Path(data_dir).mkdir(parents=True, exist_ok=True)
    p2ppd = os.environ.get("PEERIA_MOCK_P2PPD", "")
    state_dir = Path(os.environ.get("PEERIA_MOCK_KUBECTL_STATE",
                                    "/tmp/peeria-mock-kubectl"))
    state_dir.mkdir(parents=True, exist_ok=True)
    if not p2ppd:
        print("mock kubectl: PEERIA_MOCK_P2PPD is required", file=sys.stderr)
        return 1
    cmd = [p2ppd]
    cargs = list(container.get("args", []))
    i = 0
    while i < len(cargs):
        if cargs[i] == "--data-dir" and i + 1 < len(cargs):
            cmd += ["--data-dir", data_dir]
            i += 2
            continue
        cmd.append(cargs[i])
        i += 1
    env = os.environ.copy()
    for item in container.get("env", []) or []:
        if isinstance(item, dict) and item.get("name"):
            env[str(item["name"])] = str(item.get("value", ""))
    log_path = Path(data_dir).parent / "p2ppd.log"
    log = open(log_path, "ab")
    try:
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL, start_new_session=True,
                                env=env)
    finally:
        log.close()
    pid_path(state_dir, name).write_text(str(proc.pid), encoding="utf-8")
    print(f"pod/{name} created")
    return 0


def do_delete(args: list[str]) -> int:
    # kubectl delete pod NAME -n NS --ignore-not-found=true --wait=true
    if len(args) < 3 or args[0] != "pod":
        print("mock kubectl: delete expects pod NAME", file=sys.stderr)
        return 1
    name = args[1]
    state_dir = Path(os.environ.get("PEERIA_MOCK_KUBECTL_STATE",
                                    "/tmp/peeria-mock-kubectl"))
    pf = pid_path(state_dir, name)
    if pf.exists():
        try:
            pid = int(pf.read_text().strip())
            if alive(pid):
                os.kill(pid, signal.SIGTERM)
                deadline = time.time() + 10
                while time.time() < deadline and alive(pid):
                    time.sleep(0.1)
                if alive(pid):
                    os.kill(pid, signal.SIGKILL)
        except Exception:
            pass
        try:
            pf.unlink()
        except OSError:
            pass
    print(f'pod "{name}" deleted')
    return 0


def main() -> int:
    args = sys.argv[1:]
    if args and args[0] == "apply":
        return do_apply(args[1:])
    if args and args[0] == "delete":
        return do_delete(args[1:])
    print(f"mock kubectl: unsupported arguments: {args}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
