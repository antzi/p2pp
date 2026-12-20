#!/usr/bin/env python3
"""Hetzner Cloud command provisioner for scripts/peeria-worker-pool.py.

Implements the JSON stdin/stdout command provisioner protocol using the Hetzner
Cloud API. Credentials are read from HCLOUD_TOKEN (never passed on the command
line or logged). By default cloud-init performs preparatory VPS hardening
(regular key-only sudo deploy user, no root/password SSH; opt out with
--no-hardening), installs a Peeria Node .deb from --node-deb-url and starts a
worker service; use --user-data-file for a custom bootstrap (placeholders
__WORKER_ID__, __HTTP_PORT__, __LISTEN_PORT__, __DHT_PORT__, __NAME__ are
substituted; custom user-data is passed through verbatim, so include hardening
there yourself when needed).

Example:
  HCLOUD_TOKEN=... scripts/peeria-worker-pool.py \
      --primary-url http://127.0.0.1:8787 --p2ppd build/server/p2ppd \
      --provisioner command \
      --provisioner-command "scripts/provisioner-hetzner.py \
          --server-type cx22 --image ubuntu-24.04 --location fsn1 \
          --node-deb-url https://example.invalid/peeria-node.deb"
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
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
    render_worker_bootstrap_script,
)


def api_call(base: str, token: str, method: str, path: str,
             body: dict | None = None) -> tuple[int, dict]:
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
        parsed = json.loads(text) if text else {}
    except Exception:
        parsed = {"message": text[:300]}
    if status >= 400:
        raise RuntimeError(f"Hetzner API HTTP {status}: {str(parsed)[:300]}")
    return status, parsed


def fetch_provider_public_keys(args, token: str) -> list[str]:
    refs = [x.strip() for x in args.ssh_keys.split(",") if x.strip()]
    if not refs:
        return []
    _, data = api_call(args.api_base, token, "GET", "/ssh_keys?per_page=50")
    keys = data.get("ssh_keys") if isinstance(data, dict) else []
    by_id: dict[str, dict] = {}
    by_name: dict[str, dict] = {}
    for item in keys or []:
        if not isinstance(item, dict):
            continue
        if item.get("id") is not None:
            by_id[str(item.get("id"))] = item
        if item.get("name"):
            by_name[str(item.get("name"))] = item
    result: list[str] = []
    for ref in refs:
        key = by_id.get(ref) or by_name.get(ref)
        if key is None and ref.isdigit():
            try:
                _, one = api_call(args.api_base, token, "GET", f"/ssh_keys/{ref}")
                key = one.get("ssh_key") if isinstance(one, dict) else None
            except RuntimeError:
                key = None
        if not key:
            raise RuntimeError(f"Hetzner SSH key not found: {ref}")
        pub = str(key.get("public_key") or "").strip()
        if not pub:
            raise RuntimeError(f"Hetzner SSH key has no public_key: {ref}")
        result.append(pub)
    return merge_public_keys(result)


def render_user_data(args, spec: dict, worker_id: str, http_port: int,
                     listen_port: int, dht_port: int, name: str,
                     public_keys: list[str] | None = None,
                     worker_api_token: str = "") -> str:
    if not worker_api_token:
        worker_api_token = secrets.token_hex(32)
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
        if harden:
            parts.append("  - " + json.dumps(SSHD_RELOAD_COMMAND) + "\n")
        script = render_worker_bootstrap_script(
            worker_id,
            node_deb_url=args.node_deb_url,
            remote_p2ppd=args.remote_p2ppd,
            http_port=http_port,
            listen_port=listen_port,
            dht_port=dht_port,
            name=name,
            worker_api_token=worker_api_token,
        )
        parts.append("  - |\n")
        for line in script.rstrip("\n").splitlines():
            parts.append("    " + line + "\n")
        text = "".join(parts)
    else:
        raise RuntimeError("provide --node-deb-url or --user-data-file")
    replacements = {
        "__WORKER_ID__": worker_id,
        "__HTTP_PORT__": str(http_port),
        "__LISTEN_PORT__": str(listen_port),
        "__DHT_PORT__": str(dht_port),
        "__NAME__": name,
        "__WORKER_API_TOKEN__": worker_api_token,
    }
    for key, value in replacements.items():
        text = text.replace(key, value)
    return text


def provision(args, spec: dict, token: str) -> dict:
    worker_id = str(spec["worker_id"])
    listen_port = int(spec["listen_port"])
    dht_port = int(spec["dht_port"])
    http_port = int(spec["http_port"])
    name = str(spec.get("name", f"Peeria Worker {worker_id}"))
    server_name = args.name_prefix + worker_id + "-" + uuid.uuid4().hex[:8]
    public_keys: list[str] = []
    ssh_keys = []
    for item in [x.strip() for x in args.ssh_keys.split(",") if x.strip()]:
        ssh_keys.append(int(item) if item.isdigit() else item)
    if not getattr(args, "no_hardening", False) and not getattr(args, "user_data_file", ""):
        provider_keys = fetch_provider_public_keys(args, token)
        repo_keys = load_public_key_files(getattr(args, "deploy_public_key_file", []))
        public_keys = merge_public_keys(provider_keys, repo_keys)
    worker_api_token = secrets.token_hex(32)
    user_data = render_user_data(args, spec, worker_id, http_port,
                                 listen_port, dht_port, name, public_keys,
                                 worker_api_token=worker_api_token)
    payload = {
        "name": server_name,
        "server_type": args.server_type,
        "image": args.image,
        "start_after_create": True,
        "user_data": user_data,
        "labels": {
            "peeria.worker": "true",
            "peeria.worker_id": worker_id,
            "peeria.http_port": str(http_port),
            "peeria.listen_port": str(listen_port),
            "peeria.dht_port": str(dht_port),
        },
    }
    if args.location:
        payload["location"] = args.location
    if ssh_keys:
        payload["ssh_keys"] = ssh_keys
    _, created = api_call(args.api_base, token, "POST", "/servers", payload)
    server = created.get("server") or {}
    server_id = server.get("id")
    if not server_id:
        raise RuntimeError("Hetzner API response missing server id")
    deadline = time.time() + max(1.0, args.create_timeout)
    ip = None
    while time.time() < deadline:
        if not server:
            _, data = api_call(args.api_base, token, "GET",
                               f"/servers/{server_id}")
            server = data.get("server") or {}
        ip = str(((server.get("public_net") or {}).get("ipv4") or {}).get("ip") or "")
        if server.get("status") == "running" and ip:
            break
        time.sleep(max(0.05, args.poll_interval))
        server = {}
    if server.get("status") != "running" or not ip:
        raise RuntimeError("Hetzner server did not become running with IPv4 in time")
    advertise_host = args.advertise_host or ip
    controller_host = args.controller_http_host or ip
    location = args.location or str(
        server.get("datacenter", {}).get("location", {}).get("name", ""))
    return {
        "ok": True,
        "http_url": f"http://{controller_host}:{http_port}",
        "endpoint": f"tcp://{advertise_host}:{listen_port}",
        "worker_api_token": worker_api_token,
        "placement": {
            "host": str(server_id),
            "provider": "hetzner",
            "asn": "",
            "region": location,
        },
        "instance": {
            "provider": "hetzner",
            "server_id": server_id,
            "name": server_name,
            "location": location,
            "worker_id": worker_id,
            "ports": {"http": http_port, "listen": listen_port, "dht": dht_port},
        },
    }


def destroy(args, instance: dict, token: str) -> dict:
    server_id = instance.get("server_id")
    if not server_id:
        return {"ok": True}
    try:
        api_call(args.api_base, token, "DELETE", f"/servers/{server_id}")
    except RuntimeError as exc:
        if "HTTP 404" not in str(exc):
            raise
    return {"ok": True}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--api-base", default=os.environ.get("HCLOUD_API_BASE",
                                                             "https://api.hetzner.cloud/v1"))
    parser.add_argument("--token-env", default="HCLOUD_TOKEN")
    parser.add_argument("--server-type", default="cx22")
    parser.add_argument("--image", default="ubuntu-24.04")
    parser.add_argument("--location", default="")
    parser.add_argument("--ssh-keys", default="",
                        help="comma-separated Hetzner SSH key ids/names (their "
                             "public keys are resolved for the hardened deploy user)")
    parser.add_argument("--deploy-user", default="deploy",
                        help="regular sudo user created by preparatory hardening (default: deploy)")
    parser.add_argument("--deploy-public-key-file", action="append", default=[],
                        help="local SSH public key file to authorize for the deploy user (repeatable)")
    parser.add_argument("--no-hardening", action="store_true",
                        help="do not inject the preparatory user/SSH hardening cloud-config")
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
        print(f"provisioner-hetzner error: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
