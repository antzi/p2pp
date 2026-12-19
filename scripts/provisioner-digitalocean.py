#!/usr/bin/env python3
"""DigitalOcean Cloud command provisioner for scripts/peeria-worker-pool.py.

Implements the JSON stdin/stdout command provisioner protocol using the
DigitalOcean API v2. Credentials are read from DIGITALOCEAN_TOKEN (never passed
on the command line or logged); pass credentials through
`peeria-worker-pool.py --provisioner-env-file` in production. By default
cloud-init installs a Peeria Node .deb from --node-deb-url and starts a worker
service; use --user-data-file for custom bootstrap (placeholders __WORKER_ID__,
__HTTP_PORT__, __LISTEN_PORT__, __DHT_PORT__, __NAME__ are substituted).

Example:
  scripts/peeria-worker-pool.py --primary-url http://127.0.0.1:8787 \\
      --p2ppd build/server/p2ppd --provisioner command \\
      --provisioner-env-file ~/.peeria-do.env \\
      --provisioner-command "scripts/provisioner-digitalocean.py \\
          --region nyc3 --size s-1vcpu-1gb --image ubuntu-24-04-x64 \\
          --node-deb-url https://example.invalid/peeria-node.deb"
"""

from __future__ import annotations

import argparse
import json
import os
import shlex
import sys
import time
import urllib.error
import urllib.request
import uuid


def api_call(base: str, token: str, method: str, path: str,
             body: dict | None = None) -> tuple[int, object]:
    data = None
    headers = {"Authorization": f"Bearer {token}",
               "Content-Type": "application/json"}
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
        parsed = {"message": text[:300]}
    if status >= 400:
        raise RuntimeError(f"DigitalOcean API HTTP {status}: {str(parsed)[:300]}")
    return status, parsed


def render_user_data(args, spec: dict, worker_id: str, http_port: int,
                     listen_port: int, dht_port: int, name: str) -> str:
    if args.user_data_file:
        with open(args.user_data_file, encoding="utf-8") as f:
            text = f.read()
    elif args.node_deb_url:
        text = f"""#cloud-config
package_update: true
runcmd:
  - curl -fsSL -o /tmp/peeria-node.deb {shlex.quote(args.node_deb_url)}
  - apt-get install -y /tmp/peeria-node.deb || (apt-get update && apt-get install -y /tmp/peeria-node.deb)
  - systemd-run --unit=peeria-worker --collect {shlex.quote(args.remote_p2ppd)} --data-dir /var/lib/peeria-worker --listen-port {listen_port} --dht-port {dht_port} --http-bind 0.0.0.0 --http-port {http_port} --name {shlex.quote(name)} --log-level info --no-upnp --no-lan-discovery
"""
    else:
        raise RuntimeError("provide --node-deb-url or --user-data-file")
    replacements = {
        "__WORKER_ID__": worker_id,
        "__HTTP_PORT__": str(http_port),
        "__LISTEN_PORT__": str(listen_port),
        "__DHT_PORT__": str(dht_port),
        "__NAME__": name,
    }
    for key, value in replacements.items():
        text = text.replace(key, value)
    return text


def droplet_public_ipv4(droplet: dict) -> str:
    networks = droplet.get("networks") or {}
    for entry in networks.get("v4") or []:
        if not isinstance(entry, dict):
            continue
        if entry.get("type", "public") != "public":
            continue
        ip = str(entry.get("ip_address") or entry.get("ip") or "").strip()
        if ip:
            return ip
    return ""


def droplet_region_slug(droplet: dict, fallback: str) -> str:
    region = droplet.get("region")
    if isinstance(region, dict):
        return str(region.get("slug") or fallback)
    if isinstance(region, str) and region:
        return region
    return fallback


def provision(args, spec: dict, token: str) -> dict:
    worker_id = str(spec["worker_id"])
    listen_port = int(spec["listen_port"])
    dht_port = int(spec["dht_port"])
    http_port = int(spec["http_port"])
    name = str(spec.get("name", f"Peeria Worker {worker_id}"))
    droplet_name = args.name_prefix + worker_id + "-" + uuid.uuid4().hex[:8]
    user_data = render_user_data(args, spec, worker_id, http_port,
                                 listen_port, dht_port, name)
    ssh_keys = []
    for item in [x.strip() for x in args.ssh_keys.split(",") if x.strip()]:
        ssh_keys.append(int(item) if item.isdigit() else item)
    payload = {
        "name": droplet_name,
        "region": args.region,
        "size": args.size,
        "image": args.image,
        "backups": False,
        "ipv6": bool(args.ipv6),
        "monitoring": bool(args.monitoring),
        "tags": [
            "peeria-worker",
            f"peeria-worker-id-{worker_id}",
            f"peeria-http-{http_port}",
            f"peeria-listen-{listen_port}",
            f"peeria-dht-{dht_port}",
        ],
        "user_data": user_data,
    }
    if ssh_keys:
        payload["ssh_keys"] = ssh_keys
    _, created = api_call(args.api_base, token, "POST", "/droplets", payload)
    droplet = (created or {}).get("droplet") if isinstance(created, dict) else {}
    droplet = droplet or {}
    droplet_id = droplet.get("id")
    if not droplet_id:
        raise RuntimeError("DigitalOcean API response missing droplet id")
    deadline = time.time() + max(1.0, args.create_timeout)
    ip = ""
    while time.time() < deadline:
        if not droplet or droplet.get("status") != "active" or not ip:
            _, data = api_call(args.api_base, token, "GET",
                               f"/droplets/{droplet_id}")
            droplet = (data or {}).get("droplet") if isinstance(data, dict) else {}
            droplet = droplet or {}
        ip = droplet_public_ipv4(droplet)
        if droplet.get("status") == "active" and ip:
            break
        time.sleep(max(0.05, args.poll_interval))
    if droplet.get("status") != "active" or not ip:
        raise RuntimeError(
            "DigitalOcean droplet did not become active with public IPv4 in time")
    advertise_host = args.advertise_host or ip
    controller_host = args.controller_http_host or ip
    region_slug = droplet_region_slug(droplet, args.region)
    return {
        "ok": True,
        "http_url": f"http://{controller_host}:{http_port}",
        "endpoint": f"tcp://{advertise_host}:{listen_port}",
        "placement": {
            "host": str(droplet_id),
            "provider": "digitalocean",
            "asn": "",
            "region": region_slug,
        },
        "instance": {
            "provider": "digitalocean",
            "droplet_id": droplet_id,
            "name": droplet_name,
            "region": region_slug,
            "worker_id": worker_id,
            "ports": {"http": http_port, "listen": listen_port, "dht": dht_port},
        },
    }


def destroy(args, instance: dict, token: str) -> dict:
    droplet_id = instance.get("droplet_id")
    if not droplet_id:
        return {"ok": True}
    try:
        api_call(args.api_base, token, "DELETE", f"/droplets/{droplet_id}")
    except RuntimeError as exc:
        if "HTTP 404" not in str(exc):
            raise
    return {"ok": True}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--api-base", default=os.environ.get(
        "DIGITALOCEAN_API_BASE", "https://api.digitalocean.com/v2"))
    parser.add_argument("--token-env", default="DIGITALOCEAN_TOKEN")
    parser.add_argument("--region", default="nyc3")
    parser.add_argument("--size", default="s-1vcpu-1gb")
    parser.add_argument("--image", default="ubuntu-24-04-x64")
    parser.add_argument("--ssh-keys", default="",
                        help="comma-separated DigitalOcean SSH key ids/fingerprints")
    parser.add_argument("--ipv6", action="store_true")
    parser.add_argument("--monitoring", action="store_true")
    parser.add_argument("--node-deb-url", default="")
    parser.add_argument("--remote-p2ppd", default="/usr/bin/p2ppd")
    parser.add_argument("--user-data-file", default="")
    parser.add_argument("--name-prefix", default="peeria-worker-")
    parser.add_argument("--create-timeout", type=float, default=240.0)
    parser.add_argument("--poll-interval", type=float, default=2.0)
    parser.add_argument("--advertise-host", default="")
    parser.add_argument("--controller-http-host", default="")
    args = parser.parse_args()
    token = os.environ.get(args.token_env, "")
    if not token:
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
        print(f"provisioner-digitalocean error: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
