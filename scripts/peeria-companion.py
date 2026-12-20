#!/usr/bin/env python3
"""Pair a parent Peeria identity with a Companion Node and open its SSH tunnel.

Examples:
    peeria-companion.py pair --node-url http://vm.example:8787 --token "$TOKEN"
    peeria-companion.py status --node-url http://vm.example:8787 --token "$TOKEN"
    peeria-companion.py tunnel --local-port 6881 --control-port 18787
    peeria-companion.py tunnel --reuse --local-port 6881 --control-port 18787
    peeria-companion.py heartbeat --node-url http://127.0.0.1:18787
    peeria-companion.py mailbox --node-url http://127.0.0.1:18787 --ack
    peeria-companion.py devices --node-url http://127.0.0.1:18787
    peeria-companion.py revoke-device --node-url http://127.0.0.1:18787 --fingerprint HEX
    peeria-companion.py mailbox --node-url http://127.0.0.1:18787 \
        --device-dir ~/.peeria-device --ack

Requires Python stdlib + openssl/ssh-keygen/ssh CLI; mailbox decryption uses the
system libsodium runtime via ctypes.
"""

from __future__ import annotations

import argparse
import base64
import ctypes
import ctypes.util
import hashlib
import json
import os
import secrets
import shutil
import socket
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


def default_tunnel_state_path() -> Path:
    return home_dir() / ".peeria" / "companion-tunnel.json"


def port_open(host: str, port: int) -> bool:
    try:
        with socket.create_connection((host, int(port)), timeout=0.5):
            return True
    except OSError:
        return False


def read_tunnel_state(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        return {}


def write_tunnel_state(path: Path, state: dict) -> None:
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp = path.with_suffix(path.suffix + f".tmp.{os.getpid()}")
        tmp.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp, path)
        try:
            os.chmod(path, 0o600)
        except OSError:
            pass
    except OSError:
        pass


def remove_tunnel_state(path: Path, pid: int) -> None:
    state = read_tunnel_state(path)
    if state.get("pid") == pid:
        try:
            path.unlink()
        except OSError:
            pass


def api_call(base_url: str, token: str, method: str, path: str,
             body: dict | None = None,
             headers: dict | None = None) -> dict:
    url = base_url.rstrip("/") + path
    data = None
    hdrs = dict(headers or {})
    if token:
        hdrs["X-Peeria-Token"] = token
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        hdrs["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, method=method, headers=hdrs)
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


class ParentSeal:
    """Open libsodium crypto_box_seal payloads with the parent identity seed."""

    def __init__(self, seed: bytes):
        if len(seed) != 32:
            die("identity.seed must be 32 bytes")
        name = ctypes.util.find_library("sodium") or "libsodium.so.23"
        try:
            lib = ctypes.CDLL(name)
        except OSError as exc:
            die(f"libsodium runtime required for mailbox decryption: {exc}")
        lib.sodium_init()
        lib.crypto_sign_seed_keypair.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                                 ctypes.c_void_p]
        lib.crypto_sign_seed_keypair.restype = ctypes.c_int
        lib.crypto_sign_ed25519_sk_to_curve25519.argtypes = [ctypes.c_void_p,
                                                             ctypes.c_void_p]
        lib.crypto_sign_ed25519_sk_to_curve25519.restype = ctypes.c_int
        lib.crypto_sign_ed25519_pk_to_curve25519.argtypes = [ctypes.c_void_p,
                                                             ctypes.c_void_p]
        lib.crypto_sign_ed25519_pk_to_curve25519.restype = ctypes.c_int
        lib.crypto_box_seal_open.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                             ctypes.c_ulonglong, ctypes.c_void_p,
                                             ctypes.c_void_p]
        lib.crypto_box_seal_open.restype = ctypes.c_int
        pk = (ctypes.c_ubyte * 32)()
        sk = (ctypes.c_ubyte * 64)()
        seed_buf = (ctypes.c_ubyte * 32).from_buffer_copy(seed)
        if lib.crypto_sign_seed_keypair(pk, sk, seed_buf) != 0:
            die("libsodium crypto_sign_seed_keypair failed")
        self.curve_pk = (ctypes.c_ubyte * 32)()
        self.curve_sk = (ctypes.c_ubyte * 32)()
        if lib.crypto_sign_ed25519_pk_to_curve25519(self.curve_pk, pk) != 0 or \
           lib.crypto_sign_ed25519_sk_to_curve25519(self.curve_sk, sk) != 0:
            die("libsodium Ed25519->X25519 conversion failed")
        self.lib = lib

    def open(self, payload_b64: str) -> bytes:
        cipher = base64.b64decode(payload_b64)
        if len(cipher) < 48:
            die("mailbox payload too short")
        c_buf = (ctypes.c_ubyte * len(cipher)).from_buffer_copy(cipher)
        m_buf = (ctypes.c_ubyte * len(cipher))()
        if self.lib.crypto_box_seal_open(m_buf, c_buf, len(cipher),
                                         self.curve_pk, self.curve_sk) != 0:
            die("cannot decrypt mailbox payload with this parent identity")
        return bytes(m_buf[:len(cipher) - 48])


def load_device_credentials(device_dir: Path) -> tuple[bytes, str, str, str]:
    try:
        seed = (device_dir / "device.seed").read_bytes()
    except OSError as exc:
        die(f"cannot read {device_dir / 'device.seed'}: {exc}")
    if len(seed) != 32:
        die(f"{device_dir / 'device.seed'} is not a 32-byte device seed")
    try:
        meta = json.loads((device_dir / "device_cert.json").read_text(encoding="utf-8"))
        token = meta.get("token", "")
        device_pk = meta.get("device_pk", "")
    except (OSError, json.JSONDecodeError) as exc:
        die(f"cannot read {device_dir / 'device_cert.json'}: {exc}")
    if not token:
        die(f"{device_dir / 'device_cert.json'} has no device certificate token")
    chain: list[str] = []
    chain_path = device_dir / "root_chain.json"
    if chain_path.exists():
        try:
            loaded = json.loads(chain_path.read_text(encoding="utf-8"))
            if isinstance(loaded, list):
                chain = [str(v).strip() for v in loaded if str(v).strip()]
        except json.JSONDecodeError as exc:
            die(f"invalid {chain_path}: {exc}")
    return seed[:32], token, ",".join(chain), device_pk


def resolve_device_dir(args: argparse.Namespace, profile: dict) -> Path | None:
    raw = getattr(args, "device_dir", "") or profile.get("device_dir", "")
    return Path(raw).expanduser() if raw else None


def control_request(base_url: str, identity_path: Path, path: str,
                    body: dict | None = None,
                    device_dir: Path | None = None) -> dict:
    body = body if body is not None else {}
    raw_body = json.dumps(body).encode("utf-8")
    ts = int(time.time())
    nonce = secrets.token_hex(16)
    digest = hashlib.sha256(raw_body).hexdigest()
    headers = {}
    if device_dir is not None:
        seed, device_cert, root_chain_csv, _ = load_device_credentials(device_dir)
        canonical = (
            "peeria-companion-control-v2\n"
            "method=POST\n"
            f"path={path}\n"
            f"timestamp={ts}\n"
            f"nonce={nonce}\n"
            f"body_sha256={digest}\n"
            f"device_cert={device_cert.strip()}\n"
            f"root_chain={root_chain_csv.strip()}\n"
        )
        headers["X-Peeria-Device-Cert"] = device_cert
        headers["X-Peeria-Root-Chain"] = root_chain_csv
    else:
        try:
            seed = identity_path.read_bytes()[:32]
        except OSError as exc:
            die(f"cannot read parent identity seed {identity_path}: {exc}")
        if len(seed) != 32:
            die(f"{identity_path} is not a 32-byte identity.seed")
        canonical = (
            "peeria-companion-control-v1\n"
            "method=POST\n"
            f"path={path}\n"
            f"timestamp={ts}\n"
            f"nonce={nonce}\n"
            f"body_sha256={digest}\n"
        )
    with tempfile.TemporaryDirectory(prefix="peeria-control-") as td:
        pem_path = Path(td) / "signer-ed25519.pem"
        pem_path.write_text(seed_to_pem(seed), encoding="ascii")
        try:
            os.chmod(pem_path, 0o600)
        except OSError:
            pass
        sig = sign_with_pem(pem_path, canonical.encode("utf-8"))
    headers.update({
        "X-Peeria-Timestamp": str(ts),
        "X-Peeria-Nonce": nonce,
        "X-Peeria-Signature": sig,
    })
    return api_call(base_url, "", "POST", path, body, headers=headers)


def resolve_identity(args: argparse.Namespace, profile: dict) -> Path:
    if getattr(args, "identity", ""):
        return Path(args.identity).expanduser()
    if profile.get("identity"):
        return Path(profile["identity"]).expanduser()
    return home_dir() / ".peeria" / "identity.seed"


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
    control = status.get("control", {})
    profile = {
        "node_url": args.node_url.rstrip("/"),
        "identity": str(seed_path),
        "parent_pk": parent_pk,
        "node_pk": node_pk,
        "ssh_key": str(ssh_key_path),
        "ssh_host": ssh_info.get("host", ""),
        "ssh_port": ssh_info.get("port", 0),
        "ssh_user": ssh_info.get("user", ""),
        "tunnel_host": tun.get("host", ""),
        "tunnel_port": tun.get("port", 0),
        "control_target_host": control.get("target_host", "127.0.0.1"),
        "control_target_port": control.get("target_port", 0),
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
    print("Reuse it from another tunnel helper call without a second SSH session:")
    print(f"  {Path(sys.argv[0]).name} tunnel --reuse --profile {profile_path} --local-port 6881")
    print("Reuse the parent tunnel endpoint from a delegated/mobile node:")
    print(f"  p2ppd --data-dir ~/.peeria-device --parent-tunnel "
          f"{profile['tunnel_host']}:{profile['tunnel_port']}")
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
    print(json.dumps(data, indent=2))
    return 0


def cmd_heartbeat(args: argparse.Namespace) -> int:
    profile = {}
    profile_path = Path(args.profile).expanduser()
    if profile_path.exists():
        profile = load_profile(profile_path)
    node_url = args.node_url or profile.get("node_url", "")
    if not node_url:
        die("--node-url is required when no companion profile exists")
    identity = resolve_identity(args, profile)
    device_dir = resolve_device_dir(args, profile)
    data = control_request(node_url, identity, "/api/companion/control/heartbeat", {},
                           device_dir=device_dir)
    print(json.dumps(data, indent=2))
    return 0


def cmd_mailbox(args: argparse.Namespace) -> int:
    profile = {}
    profile_path = Path(args.profile).expanduser()
    if profile_path.exists():
        profile = load_profile(profile_path)
    node_url = args.node_url or profile.get("node_url", "")
    if not node_url:
        die("--node-url is required when no companion profile exists")
    identity = resolve_identity(args, profile)
    device_dir = resolve_device_dir(args, profile)
    device_pk = ""
    if device_dir is not None:
        seed, _token, _chain, device_pk = load_device_credentials(device_dir)
    else:
        try:
            seed = identity.read_bytes()[:32]
        except OSError as exc:
            die(f"cannot read parent identity seed {identity}: {exc}")
        if len(seed) != 32:
            die(f"{identity} is not a 32-byte identity.seed")
    seal = ParentSeal(seed)
    data = control_request(node_url, identity, "/api/companion/control/poll",
                           {"limit": args.limit}, device_dir=device_dir)
    mailbox = data.get("mailbox", {})
    items = mailbox.get("items", [])
    output = []
    ids = []
    for item in items:
        payload_b64 = item.get("payload", "")
        if device_pk:
            dev_payloads = item.get("device_payloads") or {}
            if device_pk in dev_payloads:
                payload_b64 = dev_payloads[device_pk]
        try:
            payload = json.loads(seal.open(payload_b64).decode("utf-8"))
        except Exception as exc:
            payload = {"error": f"decrypt failed: {exc}"}
        out_item = {
            "id": item.get("id"),
            "kind": item.get("kind"),
            "created_at": item.get("created_at"),
            "expires_at": item.get("expires_at"),
            "payload": payload,
        }
        output.append(out_item)
        if item.get("id"):
            ids.append(item["id"])
    print(json.dumps({
        "presence": data.get("presence", {}),
        "count": len(output),
        "total": mailbox.get("total", len(output)),
        "items": output,
    }, indent=2))
    if args.ack and ids:
        ack = control_request(node_url, identity,
                              "/api/companion/control/ack", {"ids": ids},
                              device_dir=device_dir)
        print(f"Acknowledged {ack.get('acked', 0)} item(s); "
              f"remaining {ack.get('mailbox', {}).get('count', 0)}.",
              file=sys.stderr)
    return 0


def cmd_devices(args: argparse.Namespace) -> int:
    profile = {}
    profile_path = Path(args.profile).expanduser()
    if profile_path.exists():
        profile = load_profile(profile_path)
    node_url = args.node_url or profile.get("node_url", "")
    if not node_url:
        die("--node-url is required when no companion profile exists")
    identity = resolve_identity(args, profile)
    device_dir = resolve_device_dir(args, profile)
    data = control_request(node_url, identity, "/api/companion/control/status", {},
                           device_dir=device_dir)
    companion = data.get("companion", {})
    print(json.dumps({
        "paired": companion.get("paired", False),
        "parent_pk": companion.get("parent_pk", ""),
        "capabilities": companion.get("capabilities", []),
        "devices": companion.get("devices", []),
        "limits": companion.get("limits", {}),
        "presence": data.get("presence", {}),
        "mailbox": data.get("mailbox", {}),
    }, indent=2))
    return 0


def read_ssh_public_key(path: Path) -> str:
    pub_path = path if str(path).endswith(".pub") else Path(str(path) + ".pub")
    try:
        text = pub_path.read_text(encoding="utf-8").strip().splitlines()[0]
    except (OSError, IndexError) as exc:
        die(f"cannot read SSH public key {pub_path}: {exc}")
    parts = text.split()
    if len(parts) < 2 or parts[0] != "ssh-ed25519":
        die(f"unexpected SSH public key format in {pub_path}")
    return f"{parts[0]} {parts[1]}"


def cmd_revoke_device(args: argparse.Namespace) -> int:
    profile = {}
    profile_path = Path(args.profile).expanduser()
    if profile_path.exists():
        profile = load_profile(profile_path)
    node_url = args.node_url or profile.get("node_url", "")
    if not node_url:
        die("--node-url is required when no companion profile exists")
    identity = resolve_identity(args, profile)
    if args.fingerprint:
        body = {"fingerprint": args.fingerprint.strip().lower()}
    elif args.ssh_public_key:
        body = {"ssh_public_key": args.ssh_public_key.strip()}
    elif args.key:
        body = {"ssh_public_key": read_ssh_public_key(Path(args.key).expanduser())}
    else:
        die("provide --fingerprint, --key or --ssh-public-key")
    device_dir = resolve_device_dir(args, profile)
    data = control_request(node_url, identity, "/api/companion/control/revoke", body,
                           device_dir=device_dir)
    print(json.dumps(data, indent=2))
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
    tunnel_host = args.tunnel_host or profile.get("tunnel_host", host)
    state_path = Path(args.state_file).expanduser()
    state_key = f"{user}@{host}:{ssh_port}|{tunnel_host}:{tunnel_port}|{args.local_port}|{args.control_port}"
    if args.reuse:
        existing = read_tunnel_state(state_path)
        pid = int(existing.get("pid") or 0)
        alive = False
        if pid > 0:
            try:
                os.kill(pid, 0)
                alive = True
            except OSError:
                alive = False
        if existing.get("state_key") == state_key and alive:
            print(f"Reusing active companion tunnel (pid {pid}) for {tunnel_host}:{tunnel_port}")
            return 0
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
    ]
    if args.control_port:
        control_target_port = (args.control_target_port or
                               profile.get("control_target_port", 0))
        if not control_target_port:
            die("--control-port requires the node HTTP control port "
                "(pair again or pass --control-target-port)")
        control_host = (args.control_target_host or
                        profile.get("control_target_host", "127.0.0.1"))
        cmd += ["-L",
                f"127.0.0.1:{args.control_port}:{control_host}:{control_target_port}"]
    cmd += [f"{user}@{host}"]
    print("Running:", " ".join(cmd[:-1] + [cmd[-1]]))
    sys.stdout.flush()
    proc = None
    try:
        proc = subprocess.Popen(cmd)
        write_tunnel_state(state_path, {
            "pid": proc.pid,
            "state_key": state_key,
            "tunnel_host": tunnel_host,
            "tunnel_port": tunnel_port,
            "local_port": args.local_port,
            "control_port": args.control_port,
            "started_at": int(time.time()),
        })
        return proc.wait()
    except KeyboardInterrupt:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        return 130
    finally:
        if proc is not None:
            remove_tunnel_state(state_path, proc.pid)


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
    common.add_argument("--device-dir", default="",
                        help="use a delegated device directory (device.seed, "
                             "device_cert.json, root_chain.json) for signed "
                             "control requests and per-device mailbox decryption")

    p = sub.add_parser("pair", parents=[common], help="pair this parent identity with a node")
    p.add_argument("--identity", default=str(home_dir() / ".peeria" / "identity.seed"),
                   help="parent Peeria identity.seed (default: ~/.peeria/identity.seed)")
    p.add_argument("--ssh-key", default=str(home_dir() / ".peeria" / "companion_ed25519"),
                   help="dedicated parent SSH Ed25519 key path")
    p.add_argument("--capabilities", default="mailbox,mirror,tunnel",
                   help="comma-separated grant capabilities (default: mailbox,mirror,tunnel)")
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
    t.add_argument("--control-port", type=int, default=0,
                   help="also open a local SSH forward for the signed control API")
    t.add_argument("--control-target-port", type=int, default=0)
    t.add_argument("--control-target-host", default="")
    t.add_argument("--tunnel-host", default="",
                   help="public tunnel host from pairing profile (for reuse checks)")
    t.add_argument("--reuse", action="store_true",
                   help="reuse an already running tunnel for the same profile/ports")
    t.add_argument("--state-file", default=str(default_tunnel_state_path()),
                   help="tunnel state file used by --reuse")
    t.set_defaults(func=cmd_tunnel)

    h = sub.add_parser("heartbeat", parents=[common],
                       help="send a signed presence heartbeat")
    h.add_argument("--identity", default="",
                   help="parent identity.seed (default from profile or ~/.peeria)")
    h.set_defaults(func=cmd_heartbeat)

    m = sub.add_parser("mailbox", parents=[common],
                       help="poll, decrypt and optionally acknowledge offline mailbox")
    m.add_argument("--identity", default="",
                   help="parent identity.seed (default from profile or ~/.peeria)")
    m.add_argument("--limit", type=int, default=100)
    m.add_argument("--ack", action="store_true",
                   help="acknowledge/remove decrypted items after printing")
    m.set_defaults(func=cmd_mailbox)

    d = sub.add_parser("devices", parents=[common],
                       help="list authorized parent SSH devices via signed control API")
    d.add_argument("--identity", default="",
                   help="parent identity.seed (default from profile or ~/.peeria)")
    d.set_defaults(func=cmd_devices)

    r = sub.add_parser("revoke-device", parents=[common],
                       help="revoke a parent device SSH key via signed control API")
    r.add_argument("--identity", default="",
                   help="parent identity.seed (default from profile or ~/.peeria)")
    rgroup = r.add_mutually_exclusive_group(required=True)
    rgroup.add_argument("--fingerprint", default="",
                        help="device SHA-256 fingerprint from 'devices'")
    rgroup.add_argument("--key", default="",
                        help="path to another device's SSH private/public key")
    rgroup.add_argument("--ssh-public-key", default="",
                        help="full ssh-ed25519 public key line to revoke")
    r.set_defaults(func=cmd_revoke_device)

    args = parser.parse_args()
    if args.command == "pair" and not args.node_url:
        args.node_url = "http://127.0.0.1:8787"
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
