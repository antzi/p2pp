#!/usr/bin/env python3
"""Pair a parent Peeria identity with a Companion Node and open its SSH tunnel.

Examples:
    peeria-companion.py pair --node-url http://vm.example:8787 --token "$TOKEN"
    peeria-companion.py status --node-url http://vm.example:8787 --token "$TOKEN"
    peeria-companion.py tunnel --local-port 6881

Only Python stdlib + openssl/ssh-keygen/ssh CLI are required.
"""

from __future__ import annotations

import argparse
import base64
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


def die(msg: str, code: int = 1) -> None:
    print(f"peeria-companion: {msg}", file=sys.stderr)
    raise SystemExit(code)


def home_dir() -> Path:
    return Path(os.environ.get("HOME", str(Path.home())))


def default_profile_path() -> Path:
    return home_dir() / ".peeria" / "companion.json"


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


def require_tool(name: str) -> str:
    path = shutil.which(name)
    if not path:
        die(f"required tool not found in PATH: {name}")
        raise AssertionError("unreachable")
    return path


def seed_to_pem(seed: bytes) -> str:
    if len(seed) != 32:
        die(f"identity seed must be 32 bytes, got {len(seed)}")
    der = bytes.fromhex("302e020100300506032b657004220420") + seed
    b64 = base64.b64encode(der).decode("ascii")
    wrapped = "\n".join(b64[i:i + 64] for i in range(0, len(b64), 64))
    return f"-----BEGIN PRIVATE KEY-----\n{wrapped}\n-----END PRIVATE KEY-----\n"


def identity_pk_from_pem(pem_path: Path) -> str:
    openssl = require_tool("openssl")
    proc = subprocess.run(
        [openssl, "pkey", "-in", str(pem_path), "-pubout", "-outform", "DER"],
        capture_output=True, timeout=20)
    if proc.returncode != 0:
        die(f"openssl could not derive public key: {proc.stderr.decode(errors='replace').strip()}")
    der = proc.stdout
    if len(der) < 32:
        die("unexpected Ed25519 public key encoding")
    return der[-32:].hex()


def sign_with_pem(pem_path: Path, message: bytes) -> str:
    openssl = require_tool("openssl")
    with tempfile.TemporaryDirectory(prefix="peeria-sign-") as td:
        msg_path = Path(td) / "grant.bin"
        sig_path = Path(td) / "grant.sig"
        msg_path.write_bytes(message)
        proc = subprocess.run(
            [openssl, "pkeyutl", "-sign", "-inkey", str(pem_path),
             "-rawin", "-in", str(msg_path), "-out", str(sig_path)],
            capture_output=True, text=True, timeout=20)
        if proc.returncode != 0:
            die(f"openssl signing failed: {proc.stderr.strip()}")
        return sig_path.read_bytes().hex()


def ensure_ssh_key(key_path: Path) -> str:
    pub_path = Path(str(key_path) + ".pub")
    if not key_path.exists() or not pub_path.exists():
        ssh_keygen = require_tool("ssh-keygen")
        key_path.parent.mkdir(parents=True, exist_ok=True)
        proc = subprocess.run(
            [ssh_keygen, "-q", "-t", "ed25519", "-N", "",
             "-C", "peeria-parent", "-f", str(key_path)],
            capture_output=True, text=True, timeout=20)
        if proc.returncode != 0:
            die(f"ssh-keygen failed: {proc.stderr.strip()}")
    try:
        os.chmod(key_path, 0o600)
    except OSError:
        pass
    parts = pub_path.read_text(encoding="utf-8").strip().split()
    if len(parts) < 2 or parts[0] != "ssh-ed25519":
        die(f"unexpected SSH public key format in {pub_path}")
    return f"{parts[0]} {parts[1]}"


def load_profile(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        die(f"companion profile not found: {path} (run 'pair' first)")
    except json.JSONDecodeError as exc:
        die(f"invalid companion profile {path}: {exc}")
    raise AssertionError("unreachable")


def normalize_capabilities(raw: str) -> str:
    allowed = {"tunnel", "mailbox", "mirror", "seed", "events"}
    caps = sorted({c.strip() for c in raw.split(",") if c.strip()})
    bad = [c for c in caps if c not in allowed]
    if bad:
        die(f"unknown capabilities: {', '.join(bad)}")
    if "tunnel" not in caps:
        die("capabilities must include 'tunnel'")
    return ",".join(caps)


def cmd_pair(args: argparse.Namespace) -> int:
    seed_path = Path(args.identity).expanduser()
    try:
        seed = seed_path.read_bytes()
    except OSError as exc:
        die(f"cannot read parent identity seed {seed_path}: {exc}")
    if len(seed) != 32:
        die(f"{seed_path} is not a 32-byte identity.seed")
    seed = seed[:32]
    ssh_key_path = Path(args.ssh_key).expanduser()
    ssh_pub = ensure_ssh_key(ssh_key_path)

    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    start = api_call(args.node_url, token, "POST", "/api/companion/pair/start", {})
    pairing = start.get("pairing", {})
    node_pk = pairing.get("node_pk", "")
    nonce = pairing.get("nonce", "")
    if not node_pk or not nonce:
        die("node did not return pairing node_pk/nonce")

    with tempfile.TemporaryDirectory(prefix="peeria-pair-") as td:
        pem_path = Path(td) / "parent-ed25519.pem"
        pem_path.write_text(seed_to_pem(seed), encoding="ascii")
        try:
            os.chmod(pem_path, 0o600)
        except OSError:
            pass
        parent_pk = identity_pk_from_pem(pem_path)
        issued_at = int(time.time())
        expires_at = issued_at + int(args.expires_days) * 86400
        capabilities = normalize_capabilities(args.capabilities)
        canonical = (
            "peeria-companion-grant-v1\n"
            f"parent_pk={parent_pk}\n"
            f"node_pk={node_pk}\n"
            f"capabilities={capabilities}\n"
            f"issued_at={issued_at}\n"
            f"expires_at={expires_at}\n"
            f"nonce={nonce}\n"
            f"ssh_public_key={ssh_pub}\n"
        )
        signature = sign_with_pem(pem_path, canonical.encode("utf-8"))

    body = {
        "parent_pk": parent_pk,
        "node_pk": node_pk,
        "capabilities": capabilities,
        "issued_at": issued_at,
        "expires_at": expires_at,
        "nonce": nonce,
        "ssh_public_key": ssh_pub,
        "signature": signature,
    }
    api_call(args.node_url, token, "POST", "/api/companion/pair", body)
    status = api_call(args.node_url, token, "GET", "/api/companion/status")["companion"]
    ssh_info = status.get("ssh", {})
    tun = status.get("tunnel", {})
    profile = {
        "node_url": args.node_url.rstrip("/"),
        "parent_pk": parent_pk,
        "node_pk": node_pk,
        "ssh_key": str(ssh_key_path),
        "ssh_host": ssh_info.get("host", ""),
        "ssh_port": ssh_info.get("port", 0),
        "ssh_user": ssh_info.get("user", ""),
        "tunnel_host": tun.get("host", ""),
        "tunnel_port": tun.get("port", 0),
        "paired_at": issued_at,
        "expires_at": expires_at,
        "capabilities": capabilities.split(","),
    }
    profile_path = Path(args.profile).expanduser()
    profile_path.parent.mkdir(parents=True, exist_ok=True)
    profile_path.write_text(json.dumps(profile, indent=2) + "\n", encoding="utf-8")
    try:
        os.chmod(profile_path, 0o600)
    except OSError:
        pass
    print(f"Paired parent {parent_pk[:12]}… with companion node {node_pk[:12]}…")
    print(f"Profile saved to {profile_path}")
    print(f"  SSH     : {profile['ssh_user']}@{profile['ssh_host']}:{profile['ssh_port']}")
    print(f"  Tunnel  : {profile['tunnel_host']}:{profile['tunnel_port']} -> local P2P port")
    print("Open the tunnel with:")
    print(f"  {Path(sys.argv[0]).name} tunnel --profile {profile_path} --local-port 6881")
    return 0


def cmd_status(args: argparse.Namespace) -> int:
    profile = {}
    profile_path = Path(args.profile).expanduser()
    if profile_path.exists():
        profile = load_profile(profile_path)
    node_url = args.node_url or profile.get("node_url", "")
    if not node_url:
        die("--node-url is required when no companion profile exists")
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    data = api_call(node_url, token, "GET", "/api/companion/status")
    print(json.dumps(data.get("companion", data), indent=2))
    return 0


def cmd_tunnel(args: argparse.Namespace) -> int:
    profile = {}
    if not args.host:
        profile = load_profile(Path(args.profile).expanduser())
    host = args.host or profile.get("ssh_host", "")
    ssh_port = args.ssh_port or profile.get("ssh_port", 0)
    user = args.user or profile.get("ssh_user", "")
    tunnel_port = args.tunnel_port or profile.get("tunnel_port", 0)
    key = args.key or profile.get("ssh_key", "")
    if not (host and ssh_port and user and tunnel_port and key):
        die("missing tunnel connection details; run 'pair' or pass host/port/user/tunnel-port/key")
    key_path = Path(key).expanduser()
    if not key_path.exists():
        die(f"SSH private key not found: {key_path}")
    ssh = require_tool("ssh")
    cmd = [
        ssh, "-N", "-T",
        "-o", "ExitOnForwardFailure=yes",
        "-o", "ServerAliveInterval=15",
        "-o", "ServerAliveCountMax=3",
        "-o", "IdentitiesOnly=yes",
        "-i", str(key_path),
        "-p", str(ssh_port),
        "-R", f"0.0.0.0:{tunnel_port}:127.0.0.1:{args.local_port}",
        f"{user}@{host}",
    ]
    print("Running:", " ".join(cmd[:-1] + [cmd[-1]]))
    sys.stdout.flush()
    try:
        return subprocess.call(cmd)
    except KeyboardInterrupt:
        return 130


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--node-url", default="",
                        help="Peeria Node base URL (default: http://127.0.0.1:8787)")
    common.add_argument("--token", default="",
                        help="API token (or PEERIA_API_TOKEN env)")
    common.add_argument("--profile", default=str(default_profile_path()),
                        help="companion profile JSON path")

    p = sub.add_parser("pair", parents=[common], help="pair this parent identity with a node")
    p.add_argument("--identity", default=str(home_dir() / ".peeria" / "identity.seed"),
                   help="parent Peeria identity.seed (default: ~/.peeria/identity.seed)")
    p.add_argument("--ssh-key", default=str(home_dir() / ".peeria" / "companion_ed25519"),
                   help="dedicated parent SSH Ed25519 key path")
    p.add_argument("--capabilities", default="mirror,tunnel",
                   help="comma-separated grant capabilities (default: mirror,tunnel)")
    p.add_argument("--expires-days", type=int, default=365)
    p.set_defaults(func=cmd_pair)

    s = sub.add_parser("status", parents=[common], help="show companion status")
    s.set_defaults(func=cmd_status)

    t = sub.add_parser("tunnel", parents=[common], help="open the parent reverse SSH tunnel")
    t.add_argument("--host", default="")
    t.add_argument("--ssh-port", type=int, default=0)
    t.add_argument("--user", default="")
    t.add_argument("--tunnel-port", type=int, default=0)
    t.add_argument("--key", default="")
    t.add_argument("--local-port", type=int, default=6881,
                   help="parent local P2P listen port (default: 6881)")
    t.set_defaults(func=cmd_tunnel)

    args = parser.parse_args()
    if args.command == "pair" and not args.node_url:
        args.node_url = "http://127.0.0.1:8787"
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
