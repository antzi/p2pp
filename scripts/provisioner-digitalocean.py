#!/usr/bin/env python3
"""DigitalOcean Cloud command provisioner for scripts/peeria-worker-pool.py.

Implements the JSON stdin/stdout command provisioner protocol using the
DigitalOcean API v2. Credentials are read from DIGITALOCEAN_TOKEN (never passed
on the command line or logged); pass credentials through
`peeria-worker-pool.py --provisioner-env-file` in production. By default
cloud-init performs preparatory VPS hardening (regular key-only sudo deploy
user, no root/password SSH; opt out with --no-hardening), installs a Peeria Node
.deb from --node-deb-url and starts a worker service; use --user-data-file for
custom bootstrap (placeholders __WORKER_ID__, __HTTP_PORT__, __LISTEN_PORT__,
__DHT_PORT__, __NAME__ are substituted; custom user-data is passed through
verbatim, so include hardening there yourself when needed).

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
import re
import shlex
import sys
import time
import urllib.error
import urllib.request
import uuid

from peeria_vps_hardening import (
    SSHD_RELOAD_COMMAND,
    load_public_key_files,
    merge_public_keys,
    render_cloud_init_hardening,
)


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


def fetch_provider_public_keys(args, token: str) -> list[str]:
    refs = [x.strip() for x in args.ssh_keys.split(",") if x.strip()]
    if not refs:
        return []
    _, data = api_call(args.api_base, token, "GET", "/account/keys?per_page=200")
    keys = data.get("ssh_keys") if isinstance(data, dict) else []
    by_id: dict[str, dict] = {}
    by_fingerprint: dict[str, dict] = {}
    by_name: dict[str, dict] = {}
    for item in keys or []:
        if not isinstance(item, dict):
            continue
        if item.get("id") is not None:
            by_id[str(item.get("id"))] = item
        if item.get("fingerprint"):
            by_fingerprint[str(item.get("fingerprint"))] = item
        if item.get("name"):
            by_name[str(item.get("name"))] = item
    result: list[str] = []
    for ref in refs:
        key = by_id.get(ref) or by_fingerprint.get(ref) or by_name.get(ref)
        if not key:
            raise RuntimeError(f"DigitalOcean SSH key not found: {ref}")
        pub = str(key.get("public_key") or "").strip()
        if not pub:
            raise RuntimeError(f"DigitalOcean SSH key has no public_key: {ref}")
        result.append(pub)
    return merge_public_keys(result)


def render_user_data(args, spec: dict, worker_id: str, http_port: int,
                     listen_port: int, dht_port: int, name: str,
                     public_keys: list[str] | None = None) -> str:
    user_data_file = getattr(args, "user_data_file", "")
    if user_data_file:
        with open(user_data_file, encoding="utf-8") as f:
            text = f.read()
    elif args.node_deb_url:
        harden = not getattr(args, "no_hardening", False)
        parts = ["#cloud-config\n"]
        if harden:
            parts.append(render_cloud_init_hardening(
                getattr(args, "deploy_user", "deploy"), public_keys or []))
        parts.append("package_update: true\nruncmd:\n")
        safe_id = re.sub(r"[^A-Za-z0-9_.-]", "-", worker_id)[:48] or "worker"
        unit = f"peeria-worker-{safe_id}"
        data_dir = f"/var/lib/peeria-worker-{safe_id}"
        if harden:
            parts.append("  - " + json.dumps(SSHD_RELOAD_COMMAND) + "\n")
        parts.append(
            "  - |\n"
            "    set -eu\n"
            f"    unit={shlex.quote(unit)}\n"
            f"    data_dir={shlex.quote(data_dir)}\n"
            f"    http_port={http_port}\n"
            f"    listen_port={listen_port}\n"
            f"    dht_port={dht_port}\n"
            "    if [ -e \"$data_dir\" ]; then\n"
            "      echo \"peeria worker preflight: data dir already exists: $data_dir\" >&2\n"
            "      exit 1\n"
            "    fi\n"
            "    if systemctl list-unit-files \"$unit.service\" 2>/dev/null | grep -q \"$unit\"; then\n"
            "      echo \"peeria worker preflight: systemd unit already exists: $unit\" >&2\n"
            "      exit 1\n"
            "    fi\n"
            "    check_port() {\n"
            "      proto=\"$1\"; port=\"$2\"\n"
            "      if command -v ss >/dev/null 2>&1; then\n"
            "        if [ \"$proto\" = udp ]; then flag=-lun; else flag=-ltn; fi\n"
            "        if ss -H \"$flag\" 2>/dev/null | awk -v p=\"$port\" '{ n=split($4,a,\":\"); if (a[n]==p) f=1 } END { exit(f ? 0 : 1) }'; then\n"
            "          return 1\n"
            "        fi\n"
            "        return 0\n"
            "      fi\n"
            "      hex=$(printf '%04X' \"$port\")\n"
            "      files=\"/proc/net/tcp /proc/net/tcp6\"\n"
            "      [ \"$proto\" = udp ] && files=\"/proc/net/udp /proc/net/udp6\"\n"
            "      for f in $files; do\n"
            "        [ -r \"$f\" ] || continue\n"
            "        if awk -v h=\"$hex\" -v proto=\"$proto\" 'NR>1 { split($2,a,\":\"); if (a[2]==h && (proto==\"udp\" || $4==\"0A\")) f=1 } END { exit(f ? 0 : 1) }' \"$f\"; then\n"
            "          return 1\n"
            "        fi\n"
            "      done\n"
            "      return 0\n"
            "    }\n"
            "    check_port tcp \"$http_port\" || { echo \"peeria worker preflight: HTTP port $http_port is busy\" >&2; exit 1; }\n"
            "    check_port tcp \"$listen_port\" || { echo \"peeria worker preflight: listen port $listen_port is busy\" >&2; exit 1; }\n"
            "    check_port udp \"$dht_port\" || { echo \"peeria worker preflight: DHT port $dht_port is busy\" >&2; exit 1; }\n"
            "    conf_ports=$(grep -hE '^(http_port|listen_port|dht_port)=' /etc/peeria-node/node.conf /etc/peeria-node-*/node.conf 2>/dev/null | cut -d= -f2 || true)\n"
            "    env_ports=$(grep -hE '^PEERIA_(HTTP|LISTEN|DHT)_PORT=' /opt/peeria-node*/.env 2>/dev/null | cut -d= -f2 || true)\n"
            "    for used in $conf_ports $env_ports; do\n"
            "      if [ \"$used\" = \"$http_port\" ] || [ \"$used\" = \"$listen_port\" ] || [ \"$used\" = \"$dht_port\" ]; then\n"
            "        echo \"peeria worker preflight: requested port $used conflicts with an existing Peeria Node config\" >&2\n"
            "        exit 1\n"
            "      fi\n"
            "    done\n"
            f"    curl -fsSL -o /tmp/peeria-node.deb {shlex.quote(args.node_deb_url)}\n"
            "    apt-get install -y /tmp/peeria-node.deb || (apt-get update && apt-get install -y /tmp/peeria-node.deb)\n"
            "    install -d -m 0755 \"$data_dir\"\n"
            f"    systemd-run --unit=\"$unit\" --collect {shlex.quote(args.remote_p2ppd)} --data-dir \"$data_dir\" --listen-port \"$listen_port\" --dht-port \"$dht_port\" --http-bind 0.0.0.0 --http-port \"$http_port\" --name {shlex.quote(name)} --log-level info --no-upnp --no-lan-discovery\n"
        )
        text = "".join(parts)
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
    public_keys: list[str] = []
    ssh_keys = []
    for item in [x.strip() for x in args.ssh_keys.split(",") if x.strip()]:
        ssh_keys.append(int(item) if item.isdigit() else item)
    if not getattr(args, "no_hardening", False) and not getattr(args, "user_data_file", ""):
        provider_keys = fetch_provider_public_keys(args, token)
        repo_keys = load_public_key_files(getattr(args, "deploy_public_key_file", []))
        public_keys = merge_public_keys(provider_keys, repo_keys)
    user_data = render_user_data(args, spec, worker_id, http_port,
                                 listen_port, dht_port, name, public_keys)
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
                        help="comma-separated DigitalOcean SSH key ids/fingerprints/names "
                             "(their public keys are resolved for the hardened deploy user)")
    parser.add_argument("--deploy-user", default="deploy",
                        help="regular sudo user created by preparatory hardening (default: deploy)")
    parser.add_argument("--deploy-public-key-file", action="append", default=[],
                        help="local SSH public key file to authorize for the deploy user (repeatable)")
    parser.add_argument("--no-hardening", action="store_true",
                        help="do not inject the preparatory user/SSH hardening cloud-config")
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
