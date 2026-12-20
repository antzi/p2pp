#!/usr/bin/env python3
"""Link a new Peeria device to a primary device using a pairing code.

Example on the primary device Web UI / API:
    POST /api/devices/pair/start  -> {"code":"1a2b3c4d", ...}

Then on the new device:
    peeria-device-pair.py request --node-url http://primary:8787 \
        --code 1a2b3c4d --data-dir ~/.peeria-device --name "Alice's phone" \
        --kind mobile

Approve the pending request in the primary Web UI (or pass --approve with an
API token). Once approved, the script writes device.seed, device_cert.json and
root_chain.json into the data directory; start p2ppd with that --data-dir.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.util
import json
import os
import secrets
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path


def die(msg: str, code: int = 1) -> None:
    print(f"peeria-device-pair: {msg}", file=sys.stderr)
    raise SystemExit(code)


def api_call(base_url: str, token: str, method: str, path: str,
             body: dict | None = None) -> dict:
    url = base_url.rstrip("/") + path
    data = None
    headers = {}
    if token:
        headers["X-Peeria-Token"] = token
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        detail = exc.read().decode("utf-8", errors="replace")
        try:
            detail = json.loads(detail).get("error", detail)
        except Exception:
            pass
        die(f"HTTP {exc.code} from {path}: {detail}")
    except urllib.error.URLError as exc:
        die(f"cannot reach {url}: {exc.reason}")
    raise AssertionError("unreachable")


def device_key_info(seed: bytes) -> tuple[str, str]:
    if len(seed) != 32:
        die("device seed must be 32 bytes")
    name = ctypes.util.find_library("sodium") or "libsodium.so.23"
    try:
        lib = ctypes.CDLL(name)
    except OSError as exc:
        die(f"libsodium runtime required: {exc}")
    lib.sodium_init()
    lib.crypto_sign_seed_keypair.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                             ctypes.c_void_p]
    lib.crypto_sign_seed_keypair.restype = ctypes.c_int
    lib.crypto_sign_ed25519_pk_to_curve25519.argtypes = [ctypes.c_void_p,
                                                         ctypes.c_void_p]
    lib.crypto_sign_ed25519_pk_to_curve25519.restype = ctypes.c_int
    pk = (ctypes.c_ubyte * 32)()
    sk = (ctypes.c_ubyte * 64)()
    seed_buf = (ctypes.c_ubyte * 32).from_buffer_copy(seed)
    if lib.crypto_sign_seed_keypair(pk, sk, seed_buf) != 0:
        die("crypto_sign_seed_keypair failed")
    xpk = (ctypes.c_ubyte * 32)()
    if lib.crypto_sign_ed25519_pk_to_curve25519(xpk, pk) != 0:
        die("Ed25519->X25519 conversion failed")
    return bytes(pk).hex(), bytes(xpk).hex()


def cmd_request(args: argparse.Namespace) -> int:
    data_dir = Path(args.data_dir).expanduser()
    data_dir.mkdir(parents=True, exist_ok=True)
    seed_path = data_dir / "device.seed"
    if seed_path.exists():
        seed = seed_path.read_bytes()
        if len(seed) != 32:
            die(f"{seed_path} is not a 32-byte device seed")
    else:
        seed = secrets.token_bytes(32)
    device_pk, enc_pk = device_key_info(seed)
    body = {
        "code": args.code.strip().lower(),
        "device_pk": device_pk,
        "name": args.name,
        "kind": args.kind,
    }
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    req = api_call(args.node_url, token, "POST", "/api/devices/pair/request", body)
    request_id = req.get("request_id", "")
    if not request_id:
        die("primary did not return a request_id")
    print(f"Pairing request {request_id} submitted for device {device_pk[:12]}…")
    print("Approve it on the primary device (Web UI → Settings → Devices & identity).")
    if args.approve:
        if not token:
            die("--approve requires --token or PEERIA_API_TOKEN")
        api_call(args.node_url, token, "POST", "/api/devices/pair/approve",
                 {"request_id": request_id})
        print("Request approved on behalf of the primary device.")

    deadline = time.time() + args.wait_timeout
    status = None
    while time.time() < deadline:
        status = api_call(args.node_url, token, "GET",
                          f"/api/devices/pair/requests/{request_id}")
        if status.get("status") == "approved":
            break
        if status.get("status") == "rejected":
            die("pairing request was rejected by the primary device")
        time.sleep(args.poll_interval)
    if not status or status.get("status") != "approved":
        die(f"timed out waiting for approval (request_id={request_id})")
    dev = status.get("device") or {}
    cert_token = dev.get("cert", "")
    if not cert_token:
        die("approved request did not include a device certificate")
    seed_path.write_bytes(seed)
    try:
        os.chmod(seed_path, 0o600)
    except OSError:
        pass
    meta = {
        "v": 1,
        "token": cert_token,
        "identity_pk": status.get("identity_pk", ""),
        "root_pk": dev.get("root_pk", status.get("root_pk", "")),
        "device_pk": device_pk,
        "enc_pk": enc_pk,
        "kind": dev.get("kind", args.kind),
        "name": dev.get("name", args.name),
        "issued_at": dev.get("issued_at", 0),
        "expires_at": dev.get("expires_at", 0),
        "serial": dev.get("serial", ""),
    }
    cert_path = data_dir / "device_cert.json"
    cert_path.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    try:
        os.chmod(cert_path, 0o600)
    except OSError:
        pass
    (data_dir / "root_chain.json").write_text(
        json.dumps(status.get("root_chain") or []) + "\n", encoding="utf-8")
    print(f"Paired device {device_pk[:12]}… with identity {meta['identity_pk'][:12]}…")
    print(f"Wrote {seed_path}, {cert_path} and root_chain.json")
    print(f"Start p2ppd with --data-dir {data_dir}")
    return 0


def cmd_pair(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    if not token:
        die("automatic pairing requires --token or PEERIA_API_TOKEN")
    start = api_call(args.node_url, token, "POST", "/api/devices/pair/start", {})
    code = str(start.get("code", "")).strip()
    if not code:
        die("primary did not return a pairing code")
    args.code = code
    args.token = token
    args.approve = True
    return cmd_request(args)


def cmd_show(args: argparse.Namespace) -> int:
    data_dir = Path(args.data_dir).expanduser()
    seed_path = data_dir / "device.seed"
    cert_path = data_dir / "device_cert.json"
    if not seed_path.exists() or not cert_path.exists():
        die(f"no device identity found in {data_dir}")
    try:
        meta = json.loads(cert_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        die(f"cannot read {cert_path}: {exc}")
    chain_path = data_dir / "root_chain.json"
    try:
        chain = json.loads(chain_path.read_text(encoding="utf-8"))
    except Exception:
        chain = []
    out = {
        "data_dir": str(data_dir),
        "identity_pk": meta.get("identity_pk", ""),
        "root_pk": meta.get("root_pk", ""),
        "device_pk": meta.get("device_pk", ""),
        "name": meta.get("name", ""),
        "kind": meta.get("kind", ""),
        "serial": meta.get("serial", ""),
        "issued_at": meta.get("issued_at", 0),
        "expires_at": meta.get("expires_at", 0),
        "root_chain_count": len(chain),
    }
    print(json.dumps(out, indent=2))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    req = sub.add_parser("request", help="request and save a delegated device identity")
    req.add_argument("--node-url", required=True,
                     help="primary Peeria Node/Web UI base URL")
    req.add_argument("--token", default="",
                     help="primary API token (or PEERIA_API_TOKEN)")
    req.add_argument("--code", required=True,
                     help="one-time pairing code from POST /api/devices/pair/start")
    req.add_argument("--data-dir", required=True,
                     help="data directory for the new device")
    req.add_argument("--name", default="Peeria device")
    req.add_argument("--kind", default="desktop",
                     help="desktop | mobile | tablet | server")
    req.add_argument("--approve", action="store_true",
                     help="also call /api/devices/pair/approve with the API token")
    req.add_argument("--wait-timeout", type=int, default=600)
    req.add_argument("--poll-interval", type=float, default=1.5)
    req.set_defaults(func=cmd_request)

    pair = sub.add_parser(
        "pair", help="start pairing code, request, approve and save a delegated identity")
    pair.add_argument("--node-url", required=True)
    pair.add_argument("--token", default="",
                      help="server API token (or PEERIA_API_TOKEN; never pass in argv if avoidable)")
    pair.add_argument("--data-dir", required=True)
    pair.add_argument("--name", default="Peeria device")
    pair.add_argument("--kind", default="desktop",
                      help="desktop | mobile | tablet | server")
    pair.add_argument("--wait-timeout", type=int, default=120)
    pair.add_argument("--poll-interval", type=float, default=0.5)
    pair.set_defaults(func=cmd_pair)

    show = sub.add_parser("show", help="show local device identity metadata")
    show.add_argument("--data-dir", required=True)
    show.set_defaults(func=cmd_show)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
