#!/usr/bin/env python3
"""Docker/Podman command provisioner for scripts/peeria-worker-pool.py.

Implements the JSON stdin/stdout command provisioner protocol using the Docker
CLI (compatible with Podman's docker-compatible CLI). Each worker is a
detached container from a Peeria worker image, with a host data directory
mounted at /data and dedicated HTTP/TCP/UDP ports.

Example:
  scripts/peeria-worker-pool.py --primary-url http://127.0.0.1:8787 \
      --p2ppd build/server/p2ppd --provisioner command \
      --provisioner-command "scripts/provisioner-docker.py --image peeria-worker:latest"
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import shlex
import glob
import socket
import subprocess
import sys
import uuid


def run_docker(docker_bin: list[str], args: list[str],
               env: dict[str, str] | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(docker_bin + args, capture_output=True, text=True,
                          timeout=120, env=env)


def _port_available(proto: str, host: str, port: int) -> bool:
    family = socket.AF_INET6 if ":" in host else socket.AF_INET
    sock_type = socket.SOCK_DGRAM if proto == "udp" else socket.SOCK_STREAM
    sock = socket.socket(family, sock_type)
    try:
        if proto == "tcp":
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind((host or "0.0.0.0", port))
        return True
    except OSError:
        return False
    finally:
        sock.close()


def _host_config_ports() -> dict[str, list[int]]:
    used: dict[str, list[int]] = {"tcp": [], "udp": []}
    for path in glob.glob("/etc/peeria-node*/node.conf"):
        try:
            for line in open(path, encoding="utf-8"):
                line = line.strip()
                if line.startswith("http_port=") or line.startswith("listen_port="):
                    used["tcp"].append(int(line.split("=", 1)[1]))
                elif line.startswith("dht_port="):
                    used["udp"].append(int(line.split("=", 1)[1]))
        except (OSError, ValueError):
            pass
    for path in glob.glob("/opt/peeria-node*/.env"):
        try:
            for line in open(path, encoding="utf-8"):
                line = line.strip()
                if line.startswith(("PEERIA_HTTP_PORT=", "PEERIA_LISTEN_PORT=")):
                    used["tcp"].append(int(line.split("=", 1)[1]))
                elif line.startswith("PEERIA_DHT_PORT="):
                    used["udp"].append(int(line.split("=", 1)[1]))
        except (OSError, ValueError):
            pass
    return used


def check_conflicts(args, name: str, http_port: int, listen_port: int,
                    dht_port: int) -> None:
    docker_bin = shlex.split(args.docker)
    names = run_docker(docker_bin, ["ps", "-a", "--format", "{{.Names}}"])
    if names.returncode == 0 and name in names.stdout.splitlines():
        raise RuntimeError(f"docker container name already exists: {name}")
    host_network = args.network == "host"
    checks = [
        ("tcp", "127.0.0.1" if host_network else args.http_publish_host,
         http_port),
        ("tcp", "0.0.0.0" if host_network else args.publish_host,
         listen_port),
        ("udp", "0.0.0.0" if host_network else args.publish_host,
         dht_port),
    ]
    for proto, host, port in checks:
        if not _port_available(proto, host, port):
            raise RuntimeError(
                f"worker preflight: {proto} port {host}:{port} is already in use")
    used = _host_config_ports()
    for port in (http_port, listen_port):
        if port in used["tcp"]:
            raise RuntimeError(
                f"worker preflight: TCP port {port} conflicts with an existing "
                "Peeria Node config")
    if dht_port in used["udp"]:
        raise RuntimeError(
            f"worker preflight: UDP port {dht_port} conflicts with an existing "
            "Peeria Node config")


def provision(args, spec: dict) -> dict:
    worker_id = str(spec["worker_id"])
    data_dir = os.path.abspath(str(spec["data_dir"]))
    os.makedirs(data_dir, exist_ok=True)
    listen_port = int(spec["listen_port"])
    dht_port = int(spec["dht_port"])
    http_port = int(spec["http_port"])
    name = args.name_prefix + worker_id + "-" + uuid.uuid4().hex[:8]

    check_conflicts(args, name, http_port, listen_port, dht_port)
    publish_host = args.publish_host
    http_bind_host = args.http_publish_host
    host_network = args.network == "host"
    worker_api_token = secrets.token_hex(32)
    cmd = [
        "run", "-d",
        "--name", name,
        "--network", args.network,
        "--label", "peeria.worker=true",
        "--label", f"peeria.worker_id={worker_id}",
        "--user", f"{os.getuid()}:{os.getgid()}",
        "-v", f"{data_dir}:/data",
        "-e", "PEERIA_API_TOKEN",
    ]
    if not host_network:
        cmd += [
            "-p", f"{http_bind_host}:{http_port}:{http_port}",
            "-p", f"{publish_host}:{listen_port}:{listen_port}",
            "-p", f"{publish_host}:{dht_port}:{dht_port}/udp",
        ]
    cmd += [
        args.image,
        "--data-dir", "/data",
        "--listen-port", str(listen_port),
        "--dht-port", str(dht_port),
        "--http-bind", "127.0.0.1" if host_network else "0.0.0.0",
        "--http-port", str(http_port),
        "--name", str(spec.get("name", f"Peeria Worker {worker_id}")),
        "--log-level", args.log_level,
        "--no-upnp",
        "--no-lan-discovery",
    ]
    if args.memory:
        cmd[1:1] = ["--memory", args.memory]
    if args.cpus:
        cmd[1:1] = ["--cpus", args.cpus]
    docker_bin = shlex.split(args.docker)
    run_env = os.environ.copy()
    run_env["PEERIA_API_TOKEN"] = worker_api_token
    proc = run_docker(docker_bin, cmd, env=run_env)
    if proc.returncode != 0:
        err = (proc.stderr or proc.stdout).strip().replace(
            worker_api_token, "[redacted]")
        raise RuntimeError("docker run failed: " + err[:500])
    container_id = proc.stdout.strip().splitlines()[-1].strip()
    return {
        "ok": True,
        "http_url": f"http://{args.controller_http_host}:{http_port}",
        "endpoint": f"tcp://{args.advertise_host}:{listen_port}",
        "worker_api_token": worker_api_token,
        "placement": {
            "host": args.placement_host or socket.gethostname() or "docker",
            "provider": args.placement_provider,
            "asn": args.placement_asn,
            "region": args.placement_region,
        },
        "instance": {
            "provider": "docker",
            "container_id": container_id,
            "name": name,
            "worker_id": worker_id,
            "ports": {
                "http": http_port,
                "listen": listen_port,
                "dht": dht_port,
            },
        },
    }


def destroy(args, instance: dict) -> dict:
    target = instance.get("container_id") or instance.get("name")
    if not target:
        return {"ok": True}
    docker_bin = shlex.split(args.docker)
    proc = run_docker(docker_bin, ["rm", "-f", str(target)])
    if proc.returncode != 0:
        text = (proc.stderr or proc.stdout).strip()
        if "No such container" in text or "no such container" in text.lower():
            return {"ok": True}
        raise RuntimeError("docker rm failed: " + text[:400])
    return {"ok": True}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--docker", default=os.environ.get("PEERIA_DOCKER_BIN", "docker"))
    parser.add_argument("--image", default=os.environ.get("PEERIA_WORKER_IMAGE",
                                                          "peeria-worker:latest"))
    parser.add_argument("--network", default="host",
                        help="docker network mode; host is simplest for P2P worker ports")
    parser.add_argument("--publish-host", default="127.0.0.1",
                        help="host bind address for P2P TCP/UDP port mappings")
    parser.add_argument("--http-publish-host", default="127.0.0.1",
                        help="host bind address for the worker HTTP API")
    parser.add_argument("--controller-http-host", default="127.0.0.1",
                        help="host used in the returned http_url")
    parser.add_argument("--advertise-host", default="127.0.0.1",
                        help="host advertised in returned P2P endpoint")
    parser.add_argument("--placement-host", default="",
                        help="failure-domain host label (default: local hostname)")
    parser.add_argument("--placement-provider", default="docker")
    parser.add_argument("--placement-region", default="")
    parser.add_argument("--placement-asn", default="")
    parser.add_argument("--name-prefix", default="peeria-worker-")
    parser.add_argument("--log-level", default="info")
    parser.add_argument("--memory", default="", help="optional docker --memory limit")
    parser.add_argument("--cpus", default="", help="optional docker --cpus limit")
    args = parser.parse_args()

    try:
        payload = json.loads(sys.stdin.read())
        action = payload.get("action")
        if action == "provision":
            result = provision(args, payload.get("spec") or {})
        elif action == "destroy":
            result = destroy(args, payload.get("instance") or {})
        else:
            result = {"ok": False, "error": f"unknown action: {action}"}
        print(json.dumps(result), flush=True)
        return 0 if result.get("ok") else 1
    except Exception as exc:  # noqa: BLE001
        print(json.dumps({"ok": False, "error": str(exc)}), flush=True)
        print(f"provisioner-docker error: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
