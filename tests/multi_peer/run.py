#!/usr/bin/env python3
"""Multi-peer scenario runner for Peeria Node.

Examples:
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario social --keep
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario device
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario companion \
        --sshd-bin /usr/sbin/sshd
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario mirror \
        --sshd-bin /usr/sbin/sshd
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario mailbox \
        --sshd-bin /usr/sbin/sshd
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario hardening \
        --sshd-bin /usr/sbin/sshd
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
import signal
import socket
import struct
import subprocess
import sys
import time
import urllib.parse
import urllib.request
import zlib
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import ApiError, Cluster, PeerError, PeerNode, wait_until  # noqa: E402


def make_png(path: Path, width: int = 24, height: int = 16) -> None:
    rows = []
    for y in range(height):
        row = b"\x00"
        for x in range(width):
            row += bytes([(x * 10) % 256, (y * 14) % 256, 160])
        rows.append(row)

    def chunk(kind: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))

    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(b"".join(rows))) +
           chunk(b"IEND", b""))
    path.write_bytes(png)


def check(condition: Any, message: str) -> None:
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def entry_extra(entry: dict[str, Any]) -> dict[str, Any]:
    raw = entry.get("extra", "")
    if not raw:
        return {}
    try:
        value = json.loads(raw)
        return value if isinstance(value, dict) else {}
    except Exception:
        return {}


def wait_catalog_entry(node: PeerNode, predicate, timeout: float = 30.0,
                       description: str = "catalog entry") -> dict[str, Any]:
    def check():
        for e in node.catalog_feed():
            if predicate(e):
                return e
        return None
    return wait_until(check, timeout=timeout,
                      description=f"{node.name}: {description}")


def wait_post_activity(node: PeerNode, post_id: str, predicate,
                       timeout: float = 30.0,
                       description: str = "post activity") -> dict[str, Any]:
    def check():
        data = node.get("/api/catalog/activity?post_id=" + post_id)
        for record in data.get("records", []):
            if predicate(record):
                return record
        return None
    return wait_until(check, timeout=timeout,
                      description=f"{node.name}: {description}")


def expect_api_error(node: PeerNode, method: str, path: str, body: dict[str, Any] | None,
                     status: int, description: str) -> None:
    try:
        node.api(method, path, body)
    except ApiError as exc:
        check(exc.status == status, f"{description} (HTTP {exc.status})")
        return
    raise PeerError(f"expected HTTP {status} for {description}")


def find_executable(name: str, candidates: list[str]) -> str:
    found = shutil.which(name)
    if found:
        return found
    for c in candidates:
        if os.access(c, os.X_OK):
            return c
    return ""


def ed25519_seed_to_pem(seed: bytes) -> str:
    if len(seed) != 32:
        raise PeerError(f"expected 32-byte Ed25519 seed, got {len(seed)}")
    der = bytes.fromhex("302e020100300506032b657004220420") + seed
    b64 = base64.b64encode(der).decode("ascii")
    wrapped = "\n".join(b64[i:i + 64] for i in range(0, len(b64), 64))
    return f"-----BEGIN PRIVATE KEY-----\n{wrapped}\n-----END PRIVATE KEY-----\n"


def sign_grant_with_parent_seed(seed: bytes, message: str, workdir: Path) -> str:
    workdir.mkdir(parents=True, exist_ok=True)
    key_path = workdir / "parent-ed25519.pem"
    msg_path = workdir / "grant-message.bin"
    sig_path = workdir / "grant-signature.bin"
    key_path.write_text(ed25519_seed_to_pem(seed), encoding="ascii")
    msg_path.write_bytes(message.encode("utf-8"))
    openssl = find_executable("openssl", ["/usr/bin/openssl"])
    if not openssl:
        raise PeerError("openssl CLI is required to sign companion pairing grants")
    proc = subprocess.run(
        [openssl, "pkeyutl", "-sign", "-inkey", str(key_path),
         "-rawin", "-in", str(msg_path), "-out", str(sig_path)],
        capture_output=True, text=True, timeout=20)
    if proc.returncode != 0:
        raise PeerError(f"openssl signing failed: {proc.stderr.strip()}")
    return sig_path.read_bytes().hex()


_SODIUM = None


def sodium_lib() -> Any:
    global _SODIUM
    if _SODIUM is None:
        name = ctypes.util.find_library("sodium") or "libsodium.so.23"
        lib = ctypes.CDLL(name)
        lib.sodium_init()
        lib.crypto_sign_seed_keypair.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                                 ctypes.c_void_p]
        lib.crypto_sign_seed_keypair.restype = ctypes.c_int
        lib.crypto_sign_ed25519_pk_to_curve25519.argtypes = [ctypes.c_void_p,
                                                             ctypes.c_void_p]
        lib.crypto_sign_ed25519_pk_to_curve25519.restype = ctypes.c_int
        _SODIUM = lib
    return _SODIUM


def device_key_info(seed: bytes) -> tuple[str, str]:
    if len(seed) != 32:
        raise PeerError("device seed must be 32 bytes")
    lib = sodium_lib()
    pk = (ctypes.c_ubyte * 32)()
    sk = (ctypes.c_ubyte * 64)()
    seed_buf = (ctypes.c_ubyte * 32).from_buffer_copy(seed)
    if lib.crypto_sign_seed_keypair(pk, sk, seed_buf) != 0:
        raise PeerError("crypto_sign_seed_keypair failed")
    xpk = (ctypes.c_ubyte * 32)()
    if lib.crypto_sign_ed25519_pk_to_curve25519(xpk, pk) != 0:
        raise PeerError("Ed25519->X25519 conversion failed")
    return bytes(pk).hex(), bytes(xpk).hex()


def make_device_cert(workdir: Path, root_seed: bytes, root_pk: str,
                     device_seed: bytes, name: str, kind: str = "mobile",
                     capabilities: str = "control,message,post,profile,react",
                     lifetime_days: int = 540,
                     issued_at: int | None = None) -> tuple[str, dict[str, Any]]:
    device_pk, enc_pk = device_key_info(device_seed)
    caps = ",".join(sorted({c.strip() for c in capabilities.split(",") if c.strip()}))
    issued = int(time.time()) if issued_at is None else issued_at
    expires = issued + lifetime_days * 86400
    serial = secrets.token_hex(16)
    fields = [
        "ed25519", root_pk.lower(), "ed25519", device_pk, "x25519", enc_pk,
        name, kind, caps, str(issued), str(expires), serial,
    ]
    canonical = "peeria-device-cert-v1\n"
    for value in fields:
        data = value.encode("utf-8")
        canonical += f"{len(data)}:{value}\n"
    sig_hex = sign_grant_with_parent_seed(root_seed, canonical, workdir)
    token_bin = canonical.encode("utf-8") + bytes.fromhex(sig_hex)
    token = "peeria-device-cert-v1." + base64.urlsafe_b64encode(token_bin).decode().rstrip("=")
    meta = {
        "v": 1,
        "token": token,
        "root_pk": root_pk.lower(),
        "device_pk": device_pk,
        "kind": kind,
        "name": name,
        "capabilities": caps.split(","),
        "issued_at": issued,
        "expires_at": expires,
        "serial": serial,
    }
    return token, meta


def write_device_identity(node: PeerNode, device_seed: bytes, meta: dict[str, Any]) -> None:
    node.data_dir.mkdir(parents=True, exist_ok=True)
    (node.data_dir / "device.seed").write_bytes(device_seed)
    (node.data_dir / "device_cert.json").write_text(
        json.dumps(meta, indent=2) + "\n", encoding="utf-8")


def _sign_field(value: str) -> bytes:
    data = value.encode("utf-8")
    return str(len(data)).encode("ascii") + b":" + data + b"\n"


def _len_field(value: Any) -> bytes:
    data = value if isinstance(value, bytes) else str(value).encode("utf-8")
    return str(len(data)).encode("ascii") + b":" + data + b"\n"


def feed_entry_signing_bytes(entry: dict[str, Any]) -> bytes:
    """Canonical bytes signed by a catalog feed entry (peeria-feed-entry-v1)."""
    payload = bytearray(b"peeria-feed-entry-v1\n")
    payload += _len_field(entry.get("v", 1))
    payload += _len_field(entry.get("kind", ""))
    payload += _len_field(entry.get("author", ""))
    payload += _len_field(entry.get("seq", 0))
    payload += _len_field(entry.get("ts", 0))
    payload += _len_field(entry.get("text", ""))
    media = list(entry.get("media", []))
    payload += _len_field(len(media))
    for m in media:
        payload += _len_field(m.get("collection", ""))
        payload += _len_field(m.get("path", ""))
        payload += _len_field(m.get("name", ""))
        payload += _len_field(m.get("size", 0))
        payload += _len_field(m.get("mime", ""))
        payload += _len_field(m.get("kind", ""))
    payload += _len_field(entry.get("repost_of", ""))
    payload += _len_field(entry.get("extra", ""))
    out = bytearray(b"peeria-envelope-sign-v1\n")
    out += _len_field("peeria-feed-entry-v1")
    out += _len_field(entry.get("author", ""))
    out += _len_field(entry.get("root_pk", ""))
    out += _len_field(entry.get("device_cert", ""))
    out += _len_field(bytes(payload))
    return bytes(out)


def verify_ed25519_openssl(public_key_hex: str, message: bytes,
                           signature_hex: str, workdir: Path) -> bool:
    openssl = find_executable("openssl", ["/usr/bin/openssl"])
    if not openssl:
        raise PeerError("openssl CLI is required for canonical cross-check")
    workdir.mkdir(parents=True, exist_ok=True)
    der = bytes.fromhex("302a300506032b6570032100") + bytes.fromhex(public_key_hex)
    b64 = base64.b64encode(der).decode("ascii")
    wrapped = "\n".join(b64[i:i + 64] for i in range(0, len(b64), 64))
    pub = workdir / "device-ed25519.pem"
    pub.write_text(f"-----BEGIN PUBLIC KEY-----\n{wrapped}\n-----END PUBLIC KEY-----\n",
                   encoding="ascii")
    msg_path = workdir / "v4-message.bin"
    sig_path = workdir / "v4-signature.bin"
    msg_path.write_bytes(message)
    sig_path.write_bytes(bytes.fromhex(signature_hex))
    proc = subprocess.run(
        [openssl, "pkeyutl", "-verify", "-pubin", "-inkey", str(pub),
         "-rawin", "-in", str(msg_path), "-sigfile", str(sig_path)],
        capture_output=True, text=True, timeout=20)
    return proc.returncode == 0


def _decode_len_fields(buf: bytes, count: int) -> list[bytes]:
    pos = 0
    fields: list[bytes] = []
    for _ in range(count):
        colon = buf.find(b":", pos)
        if colon < 0:
            raise PeerError("invalid canonical field encoding")
        length = int(buf[pos:colon])
        start = colon + 1
        end = start + length
        if end + 1 > len(buf) or buf[end:end + 1] != b"\n":
            raise PeerError("invalid canonical field framing")
        fields.append(buf[start:end])
        pos = end + 1
    return fields


def make_rotation_witness(rotation_token: str, witness_identity_pk: str,
                          witness_seed: bytes, issued_at: int,
                          workdir: Path) -> str:
    prefix = "peeria-root-rotation-v1."
    if not rotation_token.startswith(prefix):
        raise PeerError("invalid rotation token prefix")
    b64 = rotation_token[len(prefix):]
    raw = base64.urlsafe_b64decode(b64 + "=" * (-len(b64) % 4))
    if len(raw) <= 128:
        raise PeerError("rotation token too short")
    signing = raw[:-128]
    header = b"peeria-root-rotation-v1\n"
    if not signing.startswith(header):
        raise PeerError("invalid rotation canonical header")
    fields = _decode_len_fields(signing[len(header):], 11)
    identity_hex = fields[0].decode()
    seq = fields[1].decode()
    prev_alg = fields[2].decode()
    prev_pk = fields[3].decode()
    new_alg = fields[4].decode()
    new_pk = fields[5].decode()
    chain_hash = hashlib.sha256(signing).hexdigest()
    witness_fields = [
        identity_hex, seq, prev_alg, prev_pk, new_alg, new_pk, chain_hash,
        witness_identity_pk.lower(), "ed25519", witness_identity_pk.lower(),
        str(int(issued_at)),
    ]
    canonical = "peeria-rotation-witness-v1\n" + "".join(
        f"{len(v.encode('utf-8'))}:{v}\n" for v in witness_fields)
    sig_hex = sign_grant_with_parent_seed(witness_seed, canonical, workdir)
    binary = canonical.encode("utf-8") + bytes.fromhex(sig_hex)
    return "peeria-rotation-witness-v1." + base64.urlsafe_b64encode(binary).decode().rstrip("=")


def generate_ssh_key(workdir: Path, name: str = "parent_ed25519") -> tuple[Path, str]:
    ssh_keygen = find_executable("ssh-keygen", ["/usr/bin/ssh-keygen"])
    if not ssh_keygen:
        raise PeerError("ssh-keygen is required for the companion SSH test")
    workdir.mkdir(parents=True, exist_ok=True)
    priv = workdir / name
    for p in (priv, Path(str(priv) + ".pub")):
        try:
            p.unlink()
        except FileNotFoundError:
            pass
    proc = subprocess.run(
        [ssh_keygen, "-q", "-t", "ed25519", "-N", "", "-C", "peeria-parent-test",
         "-f", str(priv)],
        capture_output=True, text=True, timeout=20)
    if proc.returncode != 0:
        raise PeerError(f"ssh-keygen failed: {proc.stderr.strip()}")
    parts = Path(str(priv) + ".pub").read_text().strip().split()
    if len(parts) < 2 or parts[0] != "ssh-ed25519":
        raise PeerError(f"unexpected ssh-keygen output: {parts}")
    return priv, f"{parts[0]} {parts[1]}"


def port_open(host: str, port: int) -> bool:
    try:
        with socket.create_connection((host, port), timeout=0.2):
            return True
    except OSError:
        return False


def wait_port_open(host: str, port: int, timeout: float = 15.0) -> None:
    wait_until(lambda: port_open(host, port), timeout=timeout, interval=0.1,
               description=f"TCP port {host}:{port} open")


class ParentSeal:
    """Decrypt libsodium crypto_box_seal envelopes using the parent seed."""

    def __init__(self, seed: bytes):
        name = ctypes.util.find_library("sodium") or "libsodium.so.23"
        try:
            self.lib = ctypes.CDLL(name)
        except OSError as exc:
            raise PeerError(f"libsodium runtime required for mailbox test: {exc}")
        self.lib.sodium_init()
        self.lib.crypto_sign_seed_keypair.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                                      ctypes.c_void_p]
        self.lib.crypto_sign_seed_keypair.restype = ctypes.c_int
        self.lib.crypto_sign_ed25519_sk_to_curve25519.argtypes = [ctypes.c_void_p,
                                                                  ctypes.c_void_p]
        self.lib.crypto_sign_ed25519_sk_to_curve25519.restype = ctypes.c_int
        self.lib.crypto_sign_ed25519_pk_to_curve25519.argtypes = [ctypes.c_void_p,
                                                                  ctypes.c_void_p]
        self.lib.crypto_sign_ed25519_pk_to_curve25519.restype = ctypes.c_int
        self.lib.crypto_box_seal_open.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                                  ctypes.c_ulonglong, ctypes.c_void_p,
                                                  ctypes.c_void_p]
        self.lib.crypto_box_seal_open.restype = ctypes.c_int
        pk = (ctypes.c_ubyte * 32)()
        sk = (ctypes.c_ubyte * 64)()
        seed_buf = (ctypes.c_ubyte * 32).from_buffer_copy(seed)
        if self.lib.crypto_sign_seed_keypair(pk, sk, seed_buf) != 0:
            raise PeerError("libsodium crypto_sign_seed_keypair failed")
        self.curve_pk = (ctypes.c_ubyte * 32)()
        self.curve_sk = (ctypes.c_ubyte * 32)()
        if self.lib.crypto_sign_ed25519_pk_to_curve25519(self.curve_pk, pk) != 0 or \
           self.lib.crypto_sign_ed25519_sk_to_curve25519(self.curve_sk, sk) != 0:
            raise PeerError("libsodium Ed25519->X25519 conversion failed")

    def open(self, payload_b64: str) -> bytes:
        cipher = base64.b64decode(payload_b64)
        if len(cipher) < 48:
            raise PeerError("sealed payload too short")
        c_buf = (ctypes.c_ubyte * len(cipher)).from_buffer_copy(cipher)
        m_buf = (ctypes.c_ubyte * len(cipher))()
        rc = self.lib.crypto_box_seal_open(m_buf, c_buf, len(cipher),
                                           self.curve_pk, self.curve_sk)
        if rc != 0:
            raise PeerError("crypto_box_seal_open failed for mailbox payload")
        return bytes(m_buf[:len(cipher) - 48])


def signed_control_request(cluster: Cluster, node: PeerNode, base_url: str,
                           parent: PeerNode, path: str, body: dict | None = None,
                           timestamp: int | None = None,
                           nonce: str | None = None,
                           signature_override: str | None = None,
                           seed: bytes | None = None
                           ) -> tuple[dict, dict[str, str], dict]:
    body = body if body is not None else {}
    raw_body = json.dumps(body).encode("utf-8")
    ts = timestamp if timestamp is not None else int(time.time())
    nonce = nonce or secrets.token_hex(16)
    digest = hashlib.sha256(raw_body).hexdigest()
    canonical = (
        "peeria-companion-control-v1\n"
        f"method=POST\n"
        f"path={path}\n"
        f"timestamp={ts}\n"
        f"nonce={nonce}\n"
        f"body_sha256={digest}\n"
    )
    if signature_override is not None:
        sig = signature_override
    else:
        sig = sign_grant_with_parent_seed(seed or parent.identity_seed(),
                                          canonical, cluster.root / "control-sign")
    headers = {
        "X-Peeria-Timestamp": str(ts),
        "X-Peeria-Nonce": nonce,
        "X-Peeria-Signature": sig,
    }
    return node.api("POST", path, body, headers=headers, base_url=base_url), headers, body


def signed_control_request_v2(cluster: Cluster, node: PeerNode, base_url: str,
                              device_seed: bytes, device_cert: str,
                              root_chain_csv: str, path: str,
                              body: dict | None = None
                              ) -> tuple[dict, dict[str, str], dict]:
    body = body if body is not None else {}
    raw_body = json.dumps(body).encode("utf-8")
    ts = int(time.time())
    nonce = secrets.token_hex(16)
    digest = hashlib.sha256(raw_body).hexdigest()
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
    sig = sign_grant_with_parent_seed(device_seed, canonical,
                                      cluster.root / "control-v2-sign")
    headers = {
        "X-Peeria-Timestamp": str(ts),
        "X-Peeria-Nonce": nonce,
        "X-Peeria-Signature": sig,
        "X-Peeria-Device-Cert": device_cert,
        "X-Peeria-Root-Chain": root_chain_csv,
    }
    return node.api("POST", path, body, headers=headers, base_url=base_url), headers, body


def ssh_base_args(privkey: Path, ssh_port: int, user: str, host: str) -> list[str]:
    ssh = find_executable("ssh", ["/usr/bin/ssh"])
    if not ssh:
        raise PeerError("ssh client is required for the companion SSH test")
    return [
        ssh, "-N", "-T", "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "GlobalKnownHostsFile=/dev/null",
        "-o", "LogLevel=ERROR",
        "-o", "ExitOnForwardFailure=yes",
        "-o", "IdentitiesOnly=yes",
        "-o", "ServerAliveInterval=5",
        "-o", "ServerAliveCountMax=3",
        "-i", str(privkey),
        "-p", str(ssh_port),
    ]


def scenario_companion(cluster: Cluster, sshd_bin: str) -> None:
    print("[scenario: companion] managed OpenSSH gateway, parent pairing, NAT tunnel", flush=True)
    sshd_bin = sshd_bin or find_executable("sshd", [
        "/usr/sbin/sshd", "/usr/local/sbin/sshd", "/sbin/sshd"])
    if not sshd_bin or not os.access(sshd_bin, os.X_OK):
        raise PeerError("sshd not found; install openssh-server or pass --sshd-bin")
    ssh_keygen = find_executable("ssh-keygen", ["/usr/bin/ssh-keygen"])
    ssh_client = find_executable("ssh", ["/usr/bin/ssh"])
    if not ssh_keygen or not ssh_client:
        raise PeerError("ssh client and ssh-keygen are required")

    fixtures = cluster.root / "fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    photo = fixtures / "tunnel-photo.png"
    make_png(photo)

    ssh_port = cluster.alloc_tcp_port()
    tunnel_port = cluster.alloc_tcp_port()
    companion = cluster.add_node(
        "Companion",
        role="companion",
        extra_args=[
            "--companion",
            "--ssh-bind", "127.0.0.1",
            "--ssh-port", str(ssh_port),
            "--public-host", "127.0.0.1",
            "--tunnel-port", str(tunnel_port),
            "--sshd-bin", sshd_bin,
        ],
    )
    parent = cluster.add_node(
        "Tunnel-Parent",
        role="parent",
        extra_args=[
            "--no-lan-discovery",
            "--advertise-addrs", f"127.0.0.1:{tunnel_port}",
            "--publish-profile",
            "--log-level", "debug",
        ],
    )
    contact = cluster.add_node(
        "Tunnel-Contact",
        role="contact",
        extra_args=["--no-lan-discovery"],
    )
    cluster.start_all(timeout=45)

    status = companion.companion_status()
    check(status["enabled"] and status["ssh"]["running"],
          "companion mode started managed sshd")
    check(not status["paired"], "new companion gateway starts unpaired")
    check(int(status["ssh"]["port"]) == ssh_port and
          int(status["tunnel"]["port"]) == tunnel_port,
          "status reports configured SSH and tunnel ports")
    check("permitlisten" in status["tunnel"] and
          str(tunnel_port) in status["tunnel"]["permitlisten"],
          "tunnel status exposes restricted permitlisten endpoint")

    # Parent advertises the tunnel endpoint in its BEP-46 identity record.
    parent_pk = parent.identity_pk()
    node_pk = companion.identity_pk()
    check(parent_pk != node_pk, "parent and companion have distinct identities")
    wait_until(lambda: parent.state()["profile_published"], timeout=20,
               description="parent profile published")
    wait_until(lambda: f"addrs=127.0.0.1:{tunnel_port}" in parent.log_path.read_text(errors="replace"),
               timeout=15, description="parent identity record advertises tunnel endpoint")
    check(True, "parent identity record advertises the companion tunnel endpoint")

    # Pair using the parent's real Peeria Ed25519 identity seed.
    privkey, ssh_pub = generate_ssh_key(cluster.root / "ssh")
    start_resp = companion.post("/api/companion/pair/start", {})["pairing"]
    check(start_resp["node_pk"] == node_pk, "pair/start binds nonce to node identity")
    check(start_resp["ssh"]["host"] == "127.0.0.1" and
          int(start_resp["ssh"]["port"]) == ssh_port,
          "pair/start returns SSH connection details")
    check(start_resp["capabilities"] == ["mailbox", "mirror", "tunnel"],
          "pair/start advertises mailbox, tunnel and mirror capabilities")

    nonce = start_resp["nonce"]
    issued_at = int(time.time())
    expires_at = issued_at + 3600
    caps = "mirror,tunnel"
    canonical = (
        "peeria-companion-grant-v1\n"
        f"parent_pk={parent_pk}\n"
        f"node_pk={node_pk}\n"
        f"capabilities={caps}\n"
        f"issued_at={issued_at}\n"
        f"expires_at={expires_at}\n"
        f"nonce={nonce}\n"
        f"ssh_public_key={ssh_pub}\n"
    )

    # Reject an invalid signature first (nonce stays usable).
    bad_sig = sign_grant_with_parent_seed(parent.identity_seed(),
                                          canonical + "tamper",
                                          cluster.root / "pair-bad")
    bad_body = {
        "parent_pk": parent_pk, "node_pk": node_pk,
        "capabilities": caps, "issued_at": issued_at,
        "expires_at": expires_at, "nonce": nonce,
        "ssh_public_key": ssh_pub, "signature": bad_sig,
    }
    try:
        companion.post("/api/companion/pair", bad_body)
        raise PeerError("tampered companion grant was accepted")
    except ApiError as exc:
        check(exc.status == 400, "tampered companion grant rejected")

    good_sig = sign_grant_with_parent_seed(parent.identity_seed(), canonical,
                                           cluster.root / "pair")
    pair_body = dict(bad_body)
    pair_body["signature"] = good_sig
    companion.post("/api/companion/pair", pair_body)

    paired = companion.companion_status()
    check(paired["paired"] and paired["parent_pk"] == parent_pk,
          "companion paired with the parent identity")
    check("tunnel" in paired["capabilities"] and "mirror" in paired["capabilities"],
          "grant capabilities persisted")
    authorized = (companion.data_dir / "companion" / "authorized_keys").read_text()
    check("restrict,port-forwarding,permitlisten=\"0.0.0.0:" +
          str(tunnel_port) + "\"" in authorized,
          "authorized_keys restricts key to one reverse-forward port")
    check("ssh-ed25519 " + ssh_pub.split()[1] in authorized,
          "authorized_keys contains the paired parent SSH key")

    # Replay of the consumed nonce must fail.
    try:
        companion.post("/api/companion/pair", pair_body)
        raise PeerError("replayed pairing nonce was accepted")
    except ApiError as exc:
        check(exc.status == 400, "replayed pairing grant rejected")

    # A second parent cannot take over an already paired node.
    other_pk = contact.identity_pk()
    other_start = companion.post("/api/companion/pair/start", {})["pairing"]
    other_canonical = (
        "peeria-companion-grant-v1\n"
        f"parent_pk={other_pk}\n"
        f"node_pk={node_pk}\n"
        f"capabilities={caps}\n"
        f"issued_at={issued_at}\n"
        f"expires_at={expires_at}\n"
        f"nonce={other_start['nonce']}\n"
        f"ssh_public_key={ssh_pub}\n"
    )
    other_sig = sign_grant_with_parent_seed(contact.identity_seed(),
                                            other_canonical, cluster.root / "pair-other")
    try:
        companion.post("/api/companion/pair", {
            "parent_pk": other_pk, "node_pk": node_pk,
            "capabilities": caps, "issued_at": issued_at,
            "expires_at": expires_at, "nonce": other_start["nonce"],
            "ssh_public_key": ssh_pub, "signature": other_sig,
        })
        raise PeerError("second parent overwrote existing pairing")
    except ApiError as exc:
        check(exc.status == 400, "second parent rejected while node is paired")

    # Open the parent reverse tunnel through the managed sshd.
    ssh_user = paired["ssh"]["user"]
    tunnel_cmd = ssh_base_args(privkey, ssh_port, ssh_user, "127.0.0.1") + [
        "-R", f"0.0.0.0:{tunnel_port}:127.0.0.1:{parent.listen_port}",
        f"{ssh_user}@127.0.0.1",
    ]
    tunnel_log = open(cluster.root / "ssh-tunnel.log", "wb")
    tunnel_proc = subprocess.Popen(tunnel_cmd, stdout=tunnel_log, stderr=tunnel_log)
    tunnel_log.close()
    try:
        wait_port_open("127.0.0.1", tunnel_port, timeout=15)
        check(tunnel_proc.poll() is None,
              "authorized parent opened reverse SSH tunnel")
        check(True, f"tunnel port {tunnel_port} listens on the companion node")

        # No open relay: rogue key, unauthorized port, and interactive shell fail.
        rogue_priv, _ = generate_ssh_key(cluster.root / "ssh-rogue", "rogue_ed25519")
        rogue_cmd = ssh_base_args(rogue_priv, ssh_port, ssh_user, "127.0.0.1") + [
            "-R", f"0.0.0.0:{tunnel_port}:127.0.0.1:{parent.listen_port}",
            f"{ssh_user}@127.0.0.1",
        ]
        rogue = subprocess.run(rogue_cmd, capture_output=True, text=True, timeout=10)
        check(rogue.returncode != 0, "SSH key not paired to parent is rejected")

        other_port = cluster.alloc_tcp_port()
        bad_port_cmd = ssh_base_args(privkey, ssh_port, ssh_user, "127.0.0.1") + [
            "-R", f"0.0.0.0:{other_port}:127.0.0.1:{parent.listen_port}",
            f"{ssh_user}@127.0.0.1",
        ]
        denied = subprocess.run(bad_port_cmd, capture_output=True, text=True, timeout=10)
        check(denied.returncode != 0 and not port_open("127.0.0.1", other_port),
              "parent key cannot bind an unauthorized reverse-forward port")

        shell_cmd = [
            ssh_client, "-T", "-o", "BatchMode=yes",
            "-o", "StrictHostKeyChecking=no",
            "-o", "UserKnownHostsFile=/dev/null",
            "-o", "GlobalKnownHostsFile=/dev/null",
            "-o", "LogLevel=ERROR",
            "-o", "IdentitiesOnly=yes",
            "-i", str(privkey), "-p", str(ssh_port),
            f"{ssh_user}@127.0.0.1", "true",
        ]
        shell = subprocess.run(shell_cmd, capture_output=True, text=True, timeout=10)
        check(shell.returncode != 0, "interactive shell/exec is denied by ForceCommand")

        # Contact discovers the tunnel endpoint (simulated via explicit connect)
        # and reaches the parent behind the "NAT" only through the tunnel.
        created = parent.create_post(
            text="Post served through SSH tunnel",
            media=[{"path": str(photo), "name": "tunnel-photo.png"}],
        )
        post_id = created["post_id"]
        media_ref = created["media"][0]
        collection_id = media_ref["collection"]
        contact_pk = contact.identity_pk()
        parent.add_contact(contact_pk, "Tunnel-Contact")
        contact.add_contact(parent_pk, "Tunnel-Parent")
        contact.connect_contact_addr(parent_pk, "127.0.0.1", tunnel_port)
        contact.wait_peers(1, timeout=25)
        parent.wait_peers(1, timeout=25)
        post_on_contact = contact.wait_post(post_id, timeout=35)
        check(post_on_contact["media"][0]["collection"] == collection_id,
              "contact synced parent catalog post through SSH tunnel")
        contact.wait_collection_known(collection_id, timeout=30)
        contact.fetch_collection(collection_id)
        contact.wait_collection_complete(collection_id, timeout=40)
        check(contact.collection_file_bytes(collection_id, media_ref["path"]) ==
              photo.read_bytes(),
              "contact fetched verified collection media through SSH tunnel")

        contact.react(post_id, "❤️")
        wait_post_activity(
            parent, post_id,
            lambda r: r.get("kind") == "reaction" and
            r.get("author") == contact_pk and
            entry_extra(r).get("reaction") == "❤️",
            timeout=30, description="reaction activity through SSH tunnel")
        check(True, "signed reaction activity travels back through the tunnel")

        # Optional node-assisted UDP/DHT reachability: the companion node
        # announces the parent's tunnel endpoint in the DHT on its behalf.
        wait_until(
            lambda: (lambda c: c.get("dht_assist", {}).get("last_announce_at", 0) > 0
                     and parent_pk in c.get("dht_assist", {}).get("targets", []))(
                companion.companion_status()),
            timeout=15, description="companion performs node-assisted DHT announce")
        assist = companion.companion_status()["dht_assist"]
        check(assist["enabled"] is True and assist["active"] is True and
              int(assist["port"]) == tunnel_port and
              parent_pk in assist["targets"] and assist["count"] >= 1,
              "companion DHT assist advertises parent identity/tunnel port")
        check(parent_pk in assist["targets"] and
              all(len(t) == 64 for t in assist["targets"]),
              "DHT assist targets are bounded to parent identity and active devices")

        # Optional mobile parent-app tunnel reuse: a delegated phone connects
        # to the primary through the parent's existing reverse tunnel instead
        # of opening a second SSH tunnel.
        phone_seed = secrets.token_bytes(32)
        phone_pk, _ = device_key_info(phone_seed)
        phone_pair = parent.post("/api/devices/pair/start", {})
        phone_req = parent.post("/api/devices/pair/request", {
            "code": phone_pair["code"],
            "device_pk": phone_pk,
            "name": "Tunnel Phone",
            "kind": "mobile",
        })
        phone_dev = parent.post("/api/devices/pair/approve", {
            "request_id": phone_req["request_id"],
        })["device"]
        phone_meta = {
            "v": 1, "token": phone_dev["cert"], "root_pk": parent_pk,
            "device_pk": phone_pk, "kind": phone_dev["kind"],
            "name": phone_dev["name"], "issued_at": phone_dev["issued_at"],
            "expires_at": phone_dev["expires_at"],
            "serial": phone_dev["serial"],
        }
        phone = cluster.add_node(
            "Tunnel-Phone", role="mobile",
            extra_args=["--no-lan-discovery",
                        "--parent-tunnel", f"127.0.0.1:{tunnel_port}"])
        write_device_identity(phone, phone_seed, phone_meta)
        (phone.data_dir / "root_chain.json").write_text("[]\n", encoding="utf-8")
        phone.start()
        wait_until(lambda: int(phone.state()["network"]["peers"]) >= 1,
                   timeout=30,
                   description="delegated phone reuses parent tunnel endpoint")
        check(True, "delegated phone auto-connects to primary through the reverse tunnel")
        phone_post = parent.create_post("Post synced through reused parent tunnel")
        phone.wait_post(phone_post["post_id"], timeout=35)
        check(True, "delegated phone syncs catalog feed over the reused parent tunnel")

        # Pairing revocation closes the tunnel and blocks new sessions.
        companion.post("/api/companion/unpair", {})
        unpaired = companion.companion_status()
        check(not unpaired["paired"] and
              (companion.data_dir / "companion" / "authorized_keys").read_text() == "",
              "unpair clears pairing and authorized_keys")
        wait_until(lambda: tunnel_proc.poll() is not None, timeout=10,
                   description="unpair terminates active tunnel session")
        check(True, "active parent tunnel terminated on unpair")
        again = subprocess.run(tunnel_cmd, capture_output=True, text=True, timeout=10)
        check(again.returncode != 0, "unpaired key can no longer open a tunnel")
    finally:
        if tunnel_proc.poll() is None:
            tunnel_proc.terminate()
            try:
                tunnel_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                tunnel_proc.kill()
                tunnel_proc.wait(timeout=5)


def scenario_smoke(cluster: Cluster) -> None:
    print("[scenario: smoke] two nodes connect, exchange a post and a message", flush=True)
    alice = cluster.add_node("Alice", role="parent")
    bob = cluster.add_node("Bob", role="contact")
    cluster.start_all()

    pk_a = alice.identity_pk()
    pk_b = bob.identity_pk()
    check(len(pk_a) == 64 and len(pk_b) == 64, "nodes have distinct 64-char identities")
    check(pk_a != pk_b, "two nodes have different identities")

    alice.connect_mutual(bob)
    alice.wait_peers(1, timeout=45)
    bob.wait_peers(1, timeout=45)
    print("  ok: peers connected via LAN discovery", flush=True)

    created = alice.create_post("hello multi-peer world")
    post_id = created["post_id"]
    bob_post = bob.wait_post(post_id, timeout=30)
    check(bob_post.get("kind") == "post" and
          bob_post.get("author") == pk_a and
          bob_post.get("text") == "hello multi-peer world",
          "signed catalog post propagated from Alice to Bob")

    alice.send_message(bob, "hello Bob")
    bob.wait_messages(lambda ms: any(m.get("text") == "hello Bob" and not m.get("outgoing")
                                     for m in ms), timeout=30, description="message from Alice")
    check(True, "message delivered from Alice to Bob")

    expect_api_error(bob, "POST", "/api/contacts", {"pk": "not-a-key"},
                     400, "invalid contact rejected")

    # Restart Bob: identity and contacts must survive.
    old_pk = bob.identity_pk()
    code = bob.restart()
    check(code == 0, "node stops cleanly with SIGTERM")
    bob.wait_healthy()
    check(bob.identity_pk() == old_pk, "identity persisted across restart")
    check(any(c["pk"] == pk_a for c in bob.state()["contacts"]),
          "contacts persisted across restart")


def scenario_social(cluster: Cluster) -> None:
    print("[scenario: social] 5 nodes / 4-peer contact graph: catalog media post, reactions, repost, messages", flush=True)
    fixtures = cluster.root / "fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    photo = fixtures / "photo.png"
    notes = fixtures / "notes.txt"
    make_png(photo)
    notes.write_text("Multi-peer notes\nsecond line\n", encoding="utf-8")
    photo_bytes = photo.read_bytes()

    # Graph: parent <-> companion, parent <-> contact-a, companion <-> contact-b
    # Observer has no contacts and must not receive catalog entries.
    parent = cluster.add_node("Parent", role="parent")
    companion = cluster.add_node("Companion", role="companion")
    contact_a = cluster.add_node("Contact-A", role="contact")
    contact_b = cluster.add_node("Contact-B", role="contact")
    observer = cluster.add_node("Observer", role="observer")
    cluster.start_all()

    parent.connect_mutual(companion)
    parent.connect_mutual(contact_a)
    companion.connect_mutual(contact_b)

    parent.wait_peers(2, timeout=45)
    companion.wait_peers(2, timeout=45)
    contact_a.wait_peers(1, timeout=45)
    contact_b.wait_peers(1, timeout=45)
    print("  ok: 5-node cluster with 4-node contact graph connected", flush=True)

    # Contact-A enables catalog backup-all mode: collections referenced by
    # parent feed entries are auto-fetched without an explicit /fetch call.
    contact_a.post("/api/settings", {"backup_all": True})

    # Parent publishes an image post to its contacts; observer has no contacts.
    created = parent.create_post(
        text="Parent photo post",
        media=[{"path": str(photo), "name": "photo.png"}],
    )
    post_id = created["post_id"]
    media_ref = created["media"][0]
    collection_id = media_ref["collection"]
    media_path = media_ref["path"]
    check(len(post_id) == 64 and len(collection_id) == 64 and
          media_ref["name"] == "photo.png",
          "catalog post created with signed media collection reference")

    p_comp = companion.wait_post(post_id, timeout=35)
    contact_a.wait_post(post_id, timeout=35)
    time.sleep(0.5)
    check(not observer.catalog_feed(),
          "catalog entries did not reach an unconnected observer node")
    check(p_comp["media"][0]["collection"] == collection_id and
          p_comp["media"][0]["path"] == media_path and
          p_comp["media"][0]["name"] == "photo.png",
          "post media metadata propagated from parent to companion")

    companion.wait_collection_known(collection_id, timeout=30)
    companion.fetch_collection(collection_id)
    companion.wait_collection_complete(collection_id, timeout=40)
    check(companion.collection_file_bytes(collection_id, media_path) == photo_bytes,
          "companion fetched verified collection blocks and serves post media")

    contact_a_state = contact_a.state()
    check(contact_a_state.get("backup_all") is True and
          any(c.get("pk") == parent.identity_pk() and c.get("auto_download")
              for c in contact_a_state.get("contacts", [])),
          "backup-all maps to per-contact catalog auto-fetch flags")
    contact_a.wait_collection_complete(collection_id, timeout=40)
    check(contact_a.collection_file_bytes(collection_id, media_path) == photo_bytes,
          "backup-all contact auto-fetched verified catalog collection")

    # Content reactions are post-swarm activity, not catalog feed entries.
    contact_a.react(post_id, "❤️")
    reaction = wait_post_activity(
        parent, post_id,
        lambda r: r.get("kind") == "reaction" and
        r.get("author") == contact_a.identity_pk() and
        entry_extra(r).get("reaction") == "❤️" and
        entry_extra(r).get("remove") is False,
        timeout=30, description="reaction activity from contact-a")
    check(reaction.get("kind") == "reaction" and
          all(e.get("kind") != "reaction" for e in parent.catalog_feed()),
          "signed catalog reaction delivered to the original author")

    # Companion reposts parent's post and attaches the existing media reference.
    reshare = companion.create_post(
        text="Companion repost comment",
        repost_of=post_id,
        media_refs=[media_ref],
    )
    reshare_id = reshare["post_id"]
    reshare_on_parent = parent.wait_post(reshare_id, timeout=35)
    check(reshare_on_parent.get("repost_of") == post_id and
          reshare_on_parent["media"][0]["collection"] == collection_id and
          reshare_on_parent["media"][0]["path"] == media_path,
          "parent received companion repost with original id and existing media reference")
    reshare_on_b = contact_b.wait_post(reshare_id, timeout=35)
    check(reshare_on_b.get("repost_of") == post_id,
          "contact-b received the repost from companion")

    # Contact-b learns the collection from the repost and downloads it from companion.
    contact_b.wait_collection_known(collection_id, timeout=30)
    contact_b.fetch_collection(collection_id)
    contact_b.wait_collection_complete(collection_id, timeout=40)
    check(contact_b.collection_file_bytes(collection_id, media_path) == photo_bytes,
          "contact-b fetched the shared collection from companion")

    # Reaction on the shared post travels as post-swarm activity to its author.
    contact_b.react(reshare_id, "👍")
    wait_post_activity(
        companion, reshare_id,
        lambda r: r.get("kind") == "reaction" and
        r.get("author") == contact_b.identity_pk() and
        entry_extra(r).get("reaction") == "👍",
        timeout=30, description="reaction on share from contact-b")
    check(True, "reaction on shared post delivered to its author as activity")

    # Chat message with embedded media from parent to companion.
    parent.send_message(companion, "look at this photo",
                        media=[{"path": str(photo), "name": "photo.png"}])
    def got_msg(msgs):
        for m in msgs:
            if (m.get("text") == "look at this photo" and not m.get("outgoing") and
                    m.get("media") and m["media"][0].get("available")):
                return m
        return None
    msg = companion.wait_messages(got_msg, timeout=40,
                                  description="message with media from parent")
    check(len(msg["media"]) == 1 and len(msg["media"][0].get("collection", "")) == 64,
          "message embedded catalog media propagated")

    # Protocol events must not pollute chat logs.
    for node in (parent, companion, contact_a, contact_b, observer):
        msgs = [m for m in node.state().get("messages", [])
                if str(m.get("text", "")).startswith('{"peeria_event"')]
        check(not msgs, f"{node.name}: no protocol events in chat messages")

    check(not parent.state().get("torrents"),
          "catalog posts create no legacy torrent slots")


def scenario_offline(cluster: Cluster) -> None:
    print("[scenario: offline] queued message + restart persistence", flush=True)
    parent = cluster.add_node("Offline-Parent", role="parent")
    companion = cluster.add_node("Offline-Companion", role="companion")
    contact = cluster.add_node("Offline-Contact", role="contact")
    cluster.start_all()
    parent.connect_mutual(companion)
    companion.connect_mutual(contact)
    companion.wait_peers(2, timeout=45)
    contact.wait_peers(1, timeout=45)

    contact_pk = contact.identity_pk()
    check(contact.stop() == 0, "contact stops cleanly")

    companion.send_message(contact_pk, "queued while offline")
    comp_post = companion.create_post("Companion post before contact returns")
    comp_post_id = comp_post["post_id"]
    companion.wait_post(comp_post_id, timeout=30)

    contact.restart()
    contact.wait_healthy()
    check(contact.identity_pk() == contact_pk, "offline contact identity preserved")
    contact.wait_peers(1, timeout=45)
    contact.wait_messages(
        lambda ms: any(m.get("text") == "queued while offline" and not m.get("outgoing")
                       for m in ms),
        timeout=40, description="queued message delivered after reconnect")
    contact.wait_post(comp_post_id, timeout=35)
    check(True, "queued message and catalog post delivered after reconnect")

    # Confirm companion post persisted across its own restart too.
    companion.restart()
    persisted = companion.wait_post(comp_post_id, timeout=30)
    check(persisted["author"] == companion.identity_pk() and
          persisted["text"] == "Companion post before contact returns",
          "signed catalog post persisted on node restart")


def scenario_mirror(cluster: Cluster, sshd_bin: str) -> None:
    print("[scenario: mirror] catalog parent-only mirroring, pin/unpin and directory/witness", flush=True)
    sshd_bin = sshd_bin or find_executable("sshd", [
        "/usr/sbin/sshd", "/usr/local/sbin/sshd", "/sbin/sshd"])
    if not sshd_bin or not os.access(sshd_bin, os.X_OK):
        raise PeerError("sshd not found; install openssh-server or pass --sshd-bin")

    fixtures = cluster.root / "fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    own_photo = fixtures / "own-photo.png"
    other_photo = fixtures / "other-photo.png"
    make_png(own_photo)
    make_png(other_photo, 32, 20)
    own_bytes = own_photo.read_bytes()
    other_bytes = other_photo.read_bytes()

    ssh_port = cluster.alloc_tcp_port()
    tunnel_port = cluster.alloc_tcp_port()
    companion = cluster.add_node(
        "Mirror-Companion",
        role="companion",
        extra_args=[
            "--companion",
            "--ssh-bind", "127.0.0.1",
            "--ssh-port", str(ssh_port),
            "--public-host", "127.0.0.1",
            "--tunnel-port", str(tunnel_port),
            "--sshd-bin", sshd_bin,
            "--no-lan-discovery",
        ],
    )
    parent = cluster.add_node(
        "Mirror-Parent", role="parent",
        extra_args=["--no-lan-discovery",
                    "--companion-url", f"http://127.0.0.1:{companion.http_port}"])
    other = cluster.add_node("Mirror-Other", role="other",
                             extra_args=["--no-lan-discovery"])
    cluster.start_all()

    # Companion mode rejects local publishing / legacy mirroring endpoints.
    expect_api_error(companion, "POST", "/api/posts", {"text": "should fail"},
                     404, "legacy /api/posts endpoint removed")
    expect_api_error(companion, "POST", "/api/settings", {"backup_all": True},
                     400, "companion rejects backup-all settings")
    expect_api_error(companion, "POST", "/api/share", {"path": str(own_photo)},
                     404, "legacy /api/share endpoint removed")
    expect_api_error(companion, "POST", "/api/companion/mirror/posts", {},
                     404, "legacy mirror descriptor upload endpoint removed")
    expect_api_error(
        companion, "POST",
        "/api/companion/mirror/media/" + ("0" * 40) + "?name=x.png", {},
        404, "legacy mirror media upload endpoint removed")

    # Pair the companion with the parent identity (mirror + tunnel capabilities).
    parent_pk = parent.identity_pk()
    companion_pk = companion.identity_pk()
    node_pk = companion_pk
    _, ssh_pub = generate_ssh_key(cluster.root / "mirror-ssh")
    start_resp = companion.post("/api/companion/pair/start", {})["pairing"]
    nonce = start_resp["nonce"]
    issued_at = int(time.time())
    expires_at = issued_at + 3600
    caps = "mirror,tunnel"
    canonical = (
        "peeria-companion-grant-v1\n"
        f"parent_pk={parent_pk}\n"
        f"node_pk={node_pk}\n"
        f"capabilities={caps}\n"
        f"issued_at={issued_at}\n"
        f"expires_at={expires_at}\n"
        f"nonce={nonce}\n"
        f"ssh_public_key={ssh_pub}\n"
    )
    sig = sign_grant_with_parent_seed(parent.identity_seed(), canonical,
                                      cluster.root / "mirror-pair")
    companion.post("/api/companion/pair", {
        "parent_pk": parent_pk, "node_pk": node_pk, "capabilities": caps,
        "issued_at": issued_at, "expires_at": expires_at, "nonce": nonce,
        "ssh_public_key": ssh_pub, "signature": sig,
    })
    paired = companion.companion_status()
    check(paired["paired"] and "mirror" in paired["capabilities"],
          "companion paired with mirror capability")
    mirror0 = companion.get("/api/companion/mirror")["mirror"]
    check(not mirror0["posts"] and not mirror0["media"] and
          not mirror0["collections"],
          "fresh companion catalog mirror is empty")

    other_pk = other.identity_pk()
    other_post = other.create_post(
        text="Other contact post",
        media=[{"path": str(other_photo), "name": "other-photo.png"}],
    )
    other_post_id = other_post["post_id"]
    other_media_ref = other_post["media"][0]
    other_collection_id = other_media_ref["collection"]
    other.wait_post(other_post_id, timeout=30)

    # Companion connects to the non-parent contact: it must not retain that
    # contact's catalog feed entries or collections.
    companion.connect_contact_addr(other_pk, "127.0.0.1", other.listen_port)
    companion.wait_peers(1, timeout=25)
    time.sleep(2.0)
    comp_cols = companion.get("/api/catalog/collections?limit=200")["collections"]
    check(companion.find_post(other_post_id) is None and
          not any(c["id"] == other_collection_id for c in comp_cols),
          "companion does not durably retain a non-parent post or collection")

    # Parent connects to companion and other, receives other's post and media.
    parent.add_contact(companion_pk, "Mirror-Companion")
    companion.add_contact(parent_pk, "Mirror-Parent")
    parent.connect_contact_addr(companion_pk, "127.0.0.1", companion.listen_port)
    parent.add_contact(other_pk, "Mirror-Other")
    parent.connect_contact_addr(other_pk, "127.0.0.1", other.listen_port)
    parent.wait_peers(2, timeout=25)
    companion.wait_peers(2, timeout=25)
    parent.wait_post(other_post_id, timeout=35)
    parent.wait_collection_known(other_collection_id, timeout=30)
    parent.fetch_collection(other_collection_id)
    parent.wait_collection_complete(other_collection_id, timeout=40)
    check(parent.collection_file_bytes(other_collection_id,
                                       other_media_ref["path"]) == other_bytes,
          "parent received other contact's post and fetched its collection")

    # Parent own media post and a parent repost attaching the other's media.
    parent_post = parent.create_post(
        text="Parent own photo post",
        media=[{"path": str(own_photo), "name": "own-photo.png"}],
    )
    parent_post_id = parent_post["post_id"]
    parent_media_ref = parent_post["media"][0]
    parent_collection_id = parent_media_ref["collection"]
    repost = parent.create_post(
        text="Parent repost of other contact",
        repost_of=other_post_id,
        media_refs=[other_media_ref],
    )
    repost_id = repost["post_id"]
    parent.wait_post(parent_post_id, timeout=30)
    parent.wait_post(repost_id, timeout=30)

    # Companion syncs only the parent feed, requests referenced manifests,
    # pins and auto-fetches the collections.
    def mirror_ready():
        m = companion.get("/api/companion/mirror")["mirror"]
        posts = {p["id"]: p for p in m.get("posts", [])}
        cols = {c["id"]: c for c in m.get("collections", [])}
        if (parent_post_id in posts and repost_id in posts and
                len(posts) == 2 and
                parent_collection_id in cols and other_collection_id in cols and
                all(cols[cid]["complete"] and cols[cid]["pinned"]
                    for cid in (parent_collection_id, other_collection_id)) and
                m.get("bytes_used", 0) > 0):
            return m
        return None

    mirror1 = wait_until(mirror_ready, timeout=50,
                         description="companion mirrors parent catalog and collections")
    check(all(p["author_pk"] == parent_pk for p in mirror1["posts"]),
          "mirror index contains only parent-authored feed entries")
    check(len(mirror1["media"]) == 2 and
          all(item["available"] for item in mirror1["media"]),
          "mirror index tracks parent post/repost media references")
    companion_feed = companion.catalog_feed()
    check(not any(e.get("author") == other_pk for e in companion_feed) and
          companion.find_post(other_post_id) is None,
          "other author's original feed entry is not separately mirrored")
    check(companion.collection_file_bytes(parent_collection_id,
                                          parent_media_ref["path"]) == own_bytes,
          "companion serves mirrored parent media")
    check(companion.collection_file_bytes(other_collection_id,
                                          other_media_ref["path"]) == other_bytes,
          "companion serves media referenced by a parent repost")

    # Tampered collection manifest rejected by the signed catalog import API.
    raw_manifest = json.loads(json.dumps(
        parent.collection_status(parent_collection_id)["collection"]))
    raw_manifest["sig"] = ("0" if raw_manifest["sig"][0] != "0" else "1") + \
        raw_manifest["sig"][1:]
    expect_api_error(
        companion, "POST", "/api/catalog/collections",
        raw_manifest, 400, "companion rejects a tampered collection manifest")

    # Restart companion: mirrored feed/collections persist and remain served.
    companion.restart()
    def mirror_persisted():
        m = companion.get("/api/companion/mirror")["mirror"]
        cols = {c["id"]: c for c in m.get("collections", [])}
        if (len(m.get("collections", [])) == 2 and
                all(cols[cid]["complete"] and cols[cid]["pinned"]
                    for cid in (parent_collection_id, other_collection_id)) and
                m.get("bytes_used", 0) > 0):
            return m
        return None
    mirror2 = wait_until(mirror_persisted, timeout=35,
                         description="mirror state persists across restart")
    check(companion.wait_post(parent_post_id, timeout=20)["author"] == parent_pk and
          companion.collection_file_bytes(parent_collection_id,
                                          parent_media_ref["path"]) == own_bytes,
          "mirrored parent post and collection remain available after restart")

    # Selective unpin: evicts only the post's collection while the repost
    # media collection stays pinned and served.
    companion.post("/api/companion/mirror/unpin", {"post_id": parent_post_id})
    mirror3 = companion.get("/api/companion/mirror")["mirror"]
    cols3 = {c["id"]: c for c in mirror3["collections"]}
    check(cols3[parent_collection_id]["blocks_present"] == 0 and
          not cols3[parent_collection_id]["pinned"] and
          cols3[other_collection_id]["complete"] and
          cols3[other_collection_id]["pinned"],
          "unpin evicts only the selected parent collection")
    check(companion.collection_file_bytes(parent_collection_id,
                                          parent_media_ref["path"]) is None and
          companion.collection_file_bytes(other_collection_id,
                                          other_media_ref["path"]) == other_bytes,
          "unpinned collection stops serving while repost media remains")
    time.sleep(2.0)
    cols_after = {c["id"]: c for c in
                  companion.get("/api/companion/mirror")["mirror"]["collections"]}
    check(cols_after[parent_collection_id]["blocks_present"] == 0 and
          not cols_after[parent_collection_id]["pinned"],
          "selectively unpinned collection is not automatically re-fetched")

    # Unpin all: mirrored collections are evicted and stay unmirrored.
    companion.post("/api/companion/mirror/unpin", {"all": True})
    mirror4 = companion.get("/api/companion/mirror")["mirror"]
    check(mirror4["bytes_used"] == 0 and
          all(c["blocks_present"] == 0 and not c["pinned"]
              for c in mirror4["collections"]),
          "unpin all clears mirrored collection data and pins")
    time.sleep(2.0)
    mirror5 = companion.get("/api/companion/mirror")["mirror"]
    check(mirror5["bytes_used"] == 0 and
          companion.collection_file_bytes(other_collection_id,
                                          other_media_ref["path"]) is None,
          "unpinned mirrored collections are not automatically re-fetched")

    # Phase 7.6 M2: parent device directory upload, revocation and rollback
    # protection on the companion node.
    phone_seed = secrets.token_bytes(32)
    phone_pk, _ = device_key_info(phone_seed)
    pair_start = parent.post("/api/devices/pair/start", {})
    pair_req = parent.post("/api/devices/pair/request", {
        "code": pair_start["code"],
        "device_pk": phone_pk,
        "name": "Mirror Phone",
        "kind": "mobile",
    })
    approved = parent.post("/api/devices/pair/approve", {
        "request_id": pair_req["request_id"],
    })
    dev = approved["device"]
    dir1 = parent.get("/api/devices/directory")
    check(dir1.get("revision", 0) >= 1 and
          dir1.get("identity_pk") == parent_pk and
          any(d.get("device_pk") == phone_pk for d in dir1.get("devices", [])),
          "parent device directory lists the linked phone certificate")
    dir_resp = companion.raw_post(
        "/api/companion/directory", json.dumps(dir1).encode("utf-8"),
        "application/json")
    check(dir_resp.get("ok") and
          dir_resp.get("revision") == dir1["revision"] and
          dir_resp.get("identity_pk") == parent_pk,
          "companion accepts root-signed parent device directory")
    comp_status = companion.get("/api/companion/status")
    check(comp_status["directory"]["loaded"] is True and
          comp_status["directory"]["revision"] == dir1["revision"] and
          comp_status["directory"]["devices"] == len(dir1["devices"]),
          "companion status reports loaded parent directory revision")

    phone_serial = dev["serial"]
    revoke_resp = parent.post("/api/devices/revoke", {"serial": phone_serial})
    check(revoke_resp["device"]["revoked"] is True,
          "parent revokes linked phone certificate")
    dir2 = parent.get("/api/devices/directory")
    check(dir2["revision"] > dir1["revision"] and
          phone_serial in dir2.get("revoked_serials", []),
          "updated directory increments revision and lists revoked serial")
    dir2_resp = companion.raw_post(
        "/api/companion/directory", json.dumps(dir2).encode("utf-8"),
        "application/json")
    check(dir2_resp.get("ok") and dir2_resp.get("revoked") >= 1 and
          dir2_resp.get("revision") == dir2["revision"],
          "companion accepts updated directory with revocation")
    try:
        companion.raw_post(
            "/api/companion/directory", json.dumps(dir1).encode("utf-8"),
            "application/json")
        raise PeerError("companion accepted a stale device directory rollback")
    except ApiError as exc:
        check(exc.status == 400, "companion rejects stale device directory rollback")

    # Phase 7.6 M3: parent automatically uploads directory updates to the
    # paired companion; companion auto-witnesses the parent root rotation and
    # the parent automatically collects that witness.
    comp_dir_before = companion.get("/api/companion/status")["directory"]
    check(comp_dir_before["loaded"] is True and
          comp_dir_before["revision"] == dir2["revision"],
          "companion directory was automatically updated by parent")
    rotation = parent.post("/api/identity/root/rotate", {"reason": "planned"})
    rotated_root = rotation["root_pk"]
    wait_until(lambda: companion.get("/api/companion/status")["directory"].get("revision", 0) >
               dir2["revision"], timeout=30,
               description="companion receives automatic rotated directory")
    comp_dir_after = companion.get("/api/companion/status")["directory"]
    check(comp_dir_after.get("root_pk") == rotated_root and
          str(comp_dir_after.get("witness", "")).startswith(
              "peeria-rotation-witness-v1."),
          "companion automatically witnesses parent root rotation")
    parent_root_state = wait_until(
        lambda: (lambda r: r if r.get("witnesses") else None)(
            parent.get("/api/identity/root")),
        timeout=30, description="parent collects companion rotation witness")
    check(any(w.startswith("peeria-rotation-witness-v1.")
              for w in parent_root_state["witnesses"]),
          "parent automatically stores companion witness for rotated root")


def scenario_mailbox(cluster: Cluster, sshd_bin: str) -> None:
    print("[scenario: mailbox] SSH control/presence, encrypted offline mailbox", flush=True)
    sshd_bin = sshd_bin or find_executable("sshd", [
        "/usr/sbin/sshd", "/usr/local/sbin/sshd", "/sbin/sshd"])
    if not sshd_bin or not os.access(sshd_bin, os.X_OK):
        raise PeerError("sshd not found; install openssh-server or pass --sshd-bin")
    ssh_user_tool = find_executable("ssh", ["/usr/bin/ssh"])
    if not ssh_user_tool:
        raise PeerError("ssh client is required")

    ssh_port = cluster.alloc_tcp_port()
    tunnel_port = cluster.alloc_tcp_port()
    companion = cluster.add_node(
        "Mailbox-Companion",
        role="companion",
        extra_args=[
            "--companion",
            "--ssh-bind", "127.0.0.1",
            "--ssh-port", str(ssh_port),
            "--public-host", "127.0.0.1",
            "--tunnel-port", str(tunnel_port),
            "--sshd-bin", sshd_bin,
            "--mailbox-max-items", "3",
            "--mailbox-ttl-hours", "24",
            "--no-lan-discovery",
        ],
    )
    parent = cluster.add_node("Mailbox-Parent", role="parent",
                              extra_args=["--no-lan-discovery"])
    contact = cluster.add_node("Mailbox-Contact", role="contact",
                               extra_args=["--no-lan-discovery"])
    cluster.start_all()

    parent_pk = parent.identity_pk()
    node_pk = companion.identity_pk()
    contact_pk = contact.identity_pk()
    privkey, ssh_pub = generate_ssh_key(cluster.root / "mailbox-ssh")
    start_resp = companion.post("/api/companion/pair/start", {})["pairing"]
    check(start_resp["capabilities"] == ["mailbox", "mirror", "tunnel"],
          "pair/start advertises mailbox, mirror and tunnel capabilities")
    caps = "mailbox,mirror,tunnel"
    issued_at = int(time.time())
    expires_at = issued_at + 3600
    canonical = (
        "peeria-companion-grant-v1\n"
        f"parent_pk={parent_pk}\n"
        f"node_pk={node_pk}\n"
        f"capabilities={caps}\n"
        f"issued_at={issued_at}\n"
        f"expires_at={expires_at}\n"
        f"nonce={start_resp['nonce']}\n"
        f"ssh_public_key={ssh_pub}\n"
    )
    sig = sign_grant_with_parent_seed(parent.identity_seed(), canonical,
                                      cluster.root / "mailbox-pair")
    companion.post("/api/companion/pair", {
        "parent_pk": parent_pk, "node_pk": node_pk, "capabilities": caps,
        "issued_at": issued_at, "expires_at": expires_at,
        "nonce": start_resp["nonce"], "ssh_public_key": ssh_pub,
        "signature": sig,
    })
    paired = companion.companion_status()
    check(paired["paired"] and set(paired["capabilities"]) >=
          {"mailbox", "mirror", "tunnel"},
          "companion paired with mailbox/mirror/tunnel capabilities")
    check(paired["control"]["protocol"] == "signed-v1" and
          int(paired["control"]["target_port"]) == companion.http_port,
          "status exposes signed control channel target")
    authorized = (companion.data_dir / "companion" / "authorized_keys").read_text()
    check(f'permitopen="127.0.0.1:{companion.http_port}"' in authorized,
          "authorized_keys restricts local control forward target")
    initial_status = companion.get("/api/companion/status")
    check(initial_status["presence"]["online"] is False,
          "parent presence starts offline before heartbeat")

    # Link a delegated parent device and upload the device directory so the
    # companion can seal per-device mailbox payloads and authorize device
    # control requests.
    phone_seed = secrets.token_bytes(32)
    phone_pk, _ = device_key_info(phone_seed)
    pair_start = parent.post("/api/devices/pair/start", {})
    pair_req = parent.post("/api/devices/pair/request", {
        "code": pair_start["code"],
        "device_pk": phone_pk,
        "name": "Mailbox Phone",
        "kind": "mobile",
    })
    phone_dev = parent.post("/api/devices/pair/approve", {
        "request_id": pair_req["request_id"],
    })["device"]
    phone_cert = phone_dev["cert"]
    phone_serial = phone_dev["serial"]
    dir1 = parent.get("/api/devices/directory")
    dir_resp = companion.raw_post(
        "/api/companion/directory", json.dumps(dir1).encode("utf-8"),
        "application/json")
    check(dir_resp.get("ok") and dir_resp.get("identity_pk") == parent_pk,
          "companion accepts parent device directory for mailbox/control")

    # Open SSH reverse tunnel + local forward to the node loopback control API.
    local_control_port = cluster.alloc_tcp_port()
    ssh_user = paired["ssh"]["user"]
    tunnel_cmd = ssh_base_args(privkey, ssh_port, ssh_user, "127.0.0.1") + [
        "-L", f"127.0.0.1:{local_control_port}:127.0.0.1:{companion.http_port}",
        "-R", f"0.0.0.0:{tunnel_port}:127.0.0.1:{parent.listen_port}",
        f"{ssh_user}@127.0.0.1",
    ]
    tunnel_log = open(cluster.root / "mailbox-ssh.log", "wb")
    tunnel_proc = subprocess.Popen(tunnel_cmd, stdout=tunnel_log, stderr=tunnel_log)
    tunnel_log.close()
    control_base = f"http://127.0.0.1:{local_control_port}"
    try:
        wait_port_open("127.0.0.1", local_control_port, timeout=15)
        wait_until(lambda: companion.api(
            "GET", "/api/health", base_url=control_base).get("ok"),
            timeout=10, description="control API reachable through SSH local forward")
        check(True, "SSH local forward exposes signed control endpoint")

        # Unsigned / replayed / stale / wrong-key control requests are rejected.
        try:
            companion.api("POST", "/api/companion/control/heartbeat", {},
                          base_url=control_base)
            raise PeerError("unsigned control request was accepted")
        except ApiError as exc:
            check(exc.status == 401, "unsigned control request rejected")

        hb_resp, hb_headers, hb_body = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/heartbeat", {"status": "online"})
        check(hb_resp.get("ok") and hb_resp["presence"]["online"] is True and
              hb_resp["presence"]["last_seen"] > 0,
              "signed heartbeat marks parent online through SSH control channel")
        status = companion.get("/api/companion/status")
        check(status["presence"]["online"] is True and
              status["mailbox"]["count"] == 0,
              "presence and mailbox status visible from node API")

        try:
            companion.api("POST", "/api/companion/control/heartbeat", hb_body,
                          headers=hb_headers, base_url=control_base)
            raise PeerError("replayed control nonce was accepted")
        except ApiError as exc:
            check(exc.status == 401, "replayed control request nonce rejected")

        try:
            signed_control_request(cluster, companion, control_base, parent,
                                   "/api/companion/control/heartbeat",
                                   {}, timestamp=int(time.time()) - 1000)
            raise PeerError("stale control timestamp was accepted")
        except ApiError as exc:
            check(exc.status == 401, "stale control timestamp rejected")

        try:
            signed_control_request(cluster, companion, control_base, parent,
                                   "/api/companion/control/heartbeat", {},
                                   seed=contact.identity_seed())
            raise PeerError("control request signed by non-parent was accepted")
        except ApiError as exc:
            check(exc.status == 401, "control request signed by another identity rejected")

        # Connect contact and deliver a message to the companion mailbox.
        companion.connect_contact_addr(contact_pk, "127.0.0.1", contact.listen_port)
        contact.wait_peers(1, timeout=25)
        companion.wait_peers(1, timeout=25)
        contact.send_message(companion, "secret offline message")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 1,
                   timeout=25, description="message enqueued in companion mailbox")
        poll_resp, _, _ = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/poll", {"limit": 50})
        items = poll_resp["mailbox"]["items"]
        check(len(items) == 1 and items[0]["kind"] == "message",
              "signed poll returns queued message envelope")
        check("secret offline message" not in json.dumps(poll_resp),
              "mailbox item payload is sealed (plaintext absent from node response)")
        seal = ParentSeal(parent.identity_seed())
        plain = json.loads(seal.open(items[0]["payload"]))
        check(plain.get("kind") == "message" and
              plain.get("sender_pk") == contact_pk and
              plain.get("text") == "secret offline message",
              "parent decrypts sealed mailbox message")
        dev_payloads = items[0].get("device_payloads", {})
        check(phone_pk in dev_payloads and parent_pk in dev_payloads,
              "mailbox item carries per-device sealed payloads from parent directory")
        phone_seal = ParentSeal(phone_seed)
        plain_phone = json.loads(phone_seal.open(dev_payloads[phone_pk]))
        check(plain_phone.get("kind") == "message" and
              plain_phone.get("text") == "secret offline message",
              "delegated phone decrypts per-device sealed mailbox payload")

        # Device-signed control request v2 through the SSH local forward.
        dev_hb, dev_headers, dev_body = signed_control_request_v2(
            cluster, companion, control_base, phone_seed, phone_cert, "",
            "/api/companion/control/heartbeat", {"device": "phone"})
        check(dev_hb.get("ok") is True and
              dev_hb["presence"]["online"] is True,
              "linked device cert signs control request v2 through SSH forward")
        try:
            companion.api("POST", "/api/companion/control/heartbeat", dev_body,
                          headers=dev_headers, base_url=control_base)
            raise PeerError("replayed device control nonce was accepted")
        except ApiError as exc:
            check(exc.status == 401, "replayed device control request rejected")
        ack_resp, _, _ = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/ack", {"ids": [items[0]["id"]]})
        check(ack_resp.get("acked") == 1 and ack_resp["mailbox"]["count"] == 0,
              "mailbox ack removes delivered item")

        # Contact endorsement relayed through the companion mailbox, sealed to
        # the parent (and its linked device) without exposing the token.
        contact_endorse = contact.post("/api/endorsements", {
            "subject": parent_pk,
            "claims": [{"type": "role", "value": "node-operator"}],
            "note": "relay test",
        })
        contact_endorsement_id = contact_endorse["endorsement"]["id"]
        contact_token = contact_endorse["token"]
        contact.send_message(companion.identity_pk(), contact_token)
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 1,
                   timeout=25, description="endorsement enqueued in companion mailbox")
        end_poll, _, _ = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/poll", {"limit": 50})
        end_items = end_poll["mailbox"]["items"]
        check(len(end_items) == 1 and end_items[0]["kind"] == "endorsement" and
              contact_token not in json.dumps(end_poll),
              "companion relays sealed endorsement mailbox item")
        end_plain = json.loads(seal.open(end_items[0]["payload"]))
        check(end_plain.get("kind") == "endorsement" and
              end_plain.get("token") == contact_token,
              "parent decrypts relayed endorsement token from mailbox")
        companion_end = companion.get(f"/api/endorsements?subject={parent_pk}")
        check(any(e.get("id") == contact_endorsement_id and
                  e.get("endorser_identity") == contact_pk
                  for e in companion_end["endorsements"]),
              "companion verifies and stores relayed endorsement")
        end_ack, _, _ = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/ack", {"ids": [end_items[0]["id"]]})
        check(end_ack.get("acked") == 1 and end_ack["mailbox"]["count"] == 0,
              "endorsement mailbox item acknowledged")

        # Quota: max_items=3; adding 3 messages evicts the oldest item.
        contact.send_message(companion, "quota message 2")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 1,
                   timeout=25, description="second mailbox message queued")
        contact.send_message(companion, "quota message 3")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 2,
                   timeout=25, description="third mailbox message queued")
        contact.send_message(companion, "quota message 4")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 3,
                   timeout=25, description="mailbox reaches quota of three items")

        def quota_poll():
            resp, _, _ = signed_control_request(
                cluster, companion, control_base, parent,
                "/api/companion/control/poll", {"limit": 50})
            items_q = resp["mailbox"]["items"]
            if len(items_q) != 3:
                return None
            texts = []
            for item in items_q:
                try:
                    p = json.loads(seal.open(item["payload"]))
                except Exception:
                    return None
                if item["kind"] != "message":
                    return None
                texts.append(p.get("text"))
            return resp if sorted(texts) == ["quota message 2", "quota message 3",
                                             "quota message 4"] else None
        quota_resp = wait_until(quota_poll, timeout=25,
                                description="mailbox quota keeps newest 3 items")
        qids = [i["id"] for i in quota_resp["mailbox"]["items"]]
        ack2, _, _ = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/ack", {"ids": qids[:2]})
        check(ack2.get("acked") == 2 and ack2["mailbox"]["count"] == 1,
              "partial mailbox ack updates remaining count")
        poll_last, _, _ = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/poll", {"limit": 50})
        check(len(poll_last["mailbox"]["items"]) == 1,
              "only acknowledged items were removed")
        signed_control_request(cluster, companion, control_base, parent,
                               "/api/companion/control/ack",
                               {"ids": [poll_last["mailbox"]["items"][0]["id"]]})

        # Restart companion: mailbox persists; presence resets and heartbeat works.
        contact.send_message(companion, "persist me")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] == 1,
                   timeout=25, description="mailbox message before restart")
        companion.restart()
        after_restart = companion.get("/api/companion/status")
        check(after_restart["presence"]["online"] is False and
              after_restart["mailbox"]["count"] == 1,
              "mailbox persists across restart while presence resets offline")
        direct_base = companion.base_url
        hb2, _, _ = signed_control_request(
            cluster, companion, direct_base, parent,
            "/api/companion/control/heartbeat", {})
        check(hb2["presence"]["online"] is True,
              "heartbeat works after companion restart")
        poll_restart, _, _ = signed_control_request(
            cluster, companion, direct_base, parent,
            "/api/companion/control/poll", {"limit": 50})
        restart_items = poll_restart["mailbox"]["items"]
        check(len(restart_items) == 1 and
              json.loads(seal.open(restart_items[0]["payload"])).get("text") == "persist me",
              "queued mailbox item decrypts after restart")
        signed_control_request(cluster, companion, direct_base, parent,
                               "/api/companion/control/ack",
                               {"ids": [restart_items[0]["id"]]})

        # Revoking the device in the parent directory rejects its control
        # requests and removes it from future per-device mailbox recipients.
        parent.post("/api/devices/revoke", {"serial": phone_serial})
        dir2 = parent.get("/api/devices/directory")
        check(dir2["revision"] > dir1["revision"] and
              phone_serial in dir2.get("revoked_serials", []),
              "parent directory marks linked phone certificate revoked")
        dir2_resp = companion.raw_post(
            "/api/companion/directory", json.dumps(dir2).encode("utf-8"),
            "application/json")
        check(dir2_resp.get("ok") and dir2_resp.get("revoked") >= 1,
              "companion accepts updated directory with revoked device")
        try:
            signed_control_request_v2(
                cluster, companion, direct_base, phone_seed, phone_cert, "",
                "/api/companion/control/heartbeat", {})
            raise PeerError("revoked device control request was accepted")
        except ApiError as exc:
            check(exc.status == 401, "revoked device control request rejected")

        # Unpair clears mailbox/presence and rejects further control requests.
        companion.connect_contact_addr(contact_pk, "127.0.0.1", contact.listen_port)
        contact.wait_peers(1, timeout=25)
        companion.wait_peers(1, timeout=25)
        contact.send_message(companion, "clear on unpair")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] == 1,
                   timeout=25, description="mailbox message before unpair")
        companion.post("/api/companion/unpair", {})
        unp = companion.get("/api/companion/status")
        check(unp["companion"]["paired"] is False and
              unp["mailbox"]["count"] == 0 and
              unp["presence"]["online"] is False,
              "unpair clears mailbox and presence")
        try:
            signed_control_request(cluster, companion, direct_base, parent,
                                   "/api/companion/control/heartbeat", {})
            raise PeerError("control request accepted after unpair")
        except ApiError as exc:
            check(exc.status == 401, "control requests rejected after unpair")
    finally:
        if tunnel_proc.poll() is None:
            tunnel_proc.terminate()
            try:
                tunnel_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                tunnel_proc.kill()
                tunnel_proc.wait(timeout=5)


def scenario_hardening(cluster: Cluster, sshd_bin: str) -> None:
    print("[scenario: hardening] multi-device keys, sshd limits, device revocation", flush=True)
    sshd_bin = sshd_bin or find_executable("sshd", [
        "/usr/sbin/sshd", "/usr/local/sbin/sshd", "/sbin/sshd"])
    if not sshd_bin or not os.access(sshd_bin, os.X_OK):
        raise PeerError("sshd not found; install openssh-server or pass --sshd-bin")

    ssh_port = cluster.alloc_tcp_port()
    tunnel_port = cluster.alloc_tcp_port()
    companion = cluster.add_node(
        "Hardening-Companion",
        role="companion",
        extra_args=[
            "--companion",
            "--ssh-bind", "127.0.0.1",
            "--ssh-port", str(ssh_port),
            "--public-host", "127.0.0.1",
            "--tunnel-port", str(tunnel_port),
            "--sshd-bin", sshd_bin,
            "--ssh-max-sessions", "2",
            "--ssh-idle-timeout", "30",
            "--no-lan-discovery",
        ],
    )
    parent = cluster.add_node("Hardening-Parent", role="parent",
                              extra_args=["--no-lan-discovery"])
    cluster.start_all()

    parent_pk = parent.identity_pk()
    node_pk = companion.identity_pk()
    key1_priv, key1_pub = generate_ssh_key(cluster.root / "dev1", "device1_ed25519")
    key2_priv, key2_pub = generate_ssh_key(cluster.root / "dev2", "device2_ed25519")
    caps = "mailbox,mirror,tunnel"
    ssh_user = ""

    def pair_with_key(ssh_pub: str):
        start = companion.post("/api/companion/pair/start", {})["pairing"]
        issued_at = int(time.time())
        expires_at = issued_at + 3600
        canonical = (
            "peeria-companion-grant-v1\n"
            f"parent_pk={parent_pk}\n"
            f"node_pk={node_pk}\n"
            f"capabilities={caps}\n"
            f"issued_at={issued_at}\n"
            f"expires_at={expires_at}\n"
            f"nonce={start['nonce']}\n"
            f"ssh_public_key={ssh_pub}\n"
        )
        sig = sign_grant_with_parent_seed(parent.identity_seed(), canonical,
                                          cluster.root / "hardening-pair")
        companion.post("/api/companion/pair", {
            "parent_pk": parent_pk, "node_pk": node_pk, "capabilities": caps,
            "issued_at": issued_at, "expires_at": expires_at,
            "nonce": start["nonce"], "ssh_public_key": ssh_pub, "signature": sig,
        })
        return start

    pair_with_key(key1_pub)
    ssh_user = companion.companion_status()["ssh"]["user"]
    pair_with_key(key2_pub)
    status = companion.companion_status()
    check(len(status["devices"]) == 2, "two parent device keys registered under one grant")
    check(status["limits"]["max_sessions"] == 2 and
          status["limits"]["idle_timeout_seconds"] == 30,
          "status exposes configured SSH limits")
    authorized = (companion.data_dir / "companion" / "authorized_keys").read_text()
    check(authorized.count("ssh-ed25519 ") == 2 and
          authorized.count("permitlisten=") == 2 and
          authorized.count("permitopen=") == 2,
          "authorized_keys contains both restricted device keys")
    sshd_cfg = (companion.data_dir / "companion" / "sshd_config").read_text()
    check("MaxSessions 2" in sshd_cfg and
          "ClientAliveInterval 10" in sshd_cfg and
          "ClientAliveCountMax 3" in sshd_cfg,
          "managed sshd_config applies session and idle limits")

    # Second device key can open the SSH-forwarded control channel.
    local_port = cluster.alloc_tcp_port()
    cmd2 = ssh_base_args(key2_priv, ssh_port, ssh_user, "127.0.0.1") + [
        "-L", f"127.0.0.1:{local_port}:127.0.0.1:{companion.http_port}",
        "-R", f"0.0.0.0:{tunnel_port}:127.0.0.1:{parent.listen_port}",
        f"{ssh_user}@127.0.0.1",
    ]
    log2 = open(cluster.root / "ssh-dev2.log", "wb")
    proc2 = subprocess.Popen(cmd2, stdout=log2, stderr=log2)
    log2.close()
    try:
        wait_port_open("127.0.0.1", local_port, timeout=15)
        control2 = f"http://127.0.0.1:{local_port}"
        wait_until(lambda: companion.api("GET", "/api/health", base_url=control2).get("ok"),
                   timeout=10, description="second device control forward")
        check(True, "second parent device key opens restricted tunnel/control forward")

        # Signed control status exposes devices/fingerprints and mailbox state.
        control_status, _, _ = signed_control_request(
            cluster, companion, companion.base_url, parent,
            "/api/companion/control/status", {})
        devices = control_status.get("companion", {}).get("devices", [])
        check(control_status.get("ok") and len(devices) == 2 and
              len(devices[0].get("fingerprint", "")) == 64 and
              devices[0]["fingerprint"] != devices[1]["fingerprint"] and
              "presence" in control_status and "mailbox" in control_status,
              "signed control status returns device fingerprints, presence and mailbox")
        fp1 = devices[0]["fingerprint"]

        # Parent revokes device 1 key via signed control request by fingerprint.
        revoke, _, _ = signed_control_request(
            cluster, companion, companion.base_url, parent,
            "/api/companion/control/revoke", {"fingerprint": fp1})
        check(revoke.get("ok") and revoke.get("removed") is True and
              len(revoke["companion"]["devices"]) == 1,
              "signed control request revokes one device key by fingerprint")
        authorized = (companion.data_dir / "companion" / "authorized_keys").read_text()
        check(authorized.count("ssh-ed25519 ") == 1 and key1_pub.split()[1] not in authorized,
              "revoked device key removed from authorized_keys")
        wait_until(lambda: proc2.poll() is not None, timeout=10,
                   description="device key revocation restarts sshd and drops sessions")
        check(True, "device revocation terminates active sshd sessions")
        denied_cmd = ssh_base_args(key1_priv, ssh_port, ssh_user, "127.0.0.1") + [
            "-L", f"127.0.0.1:{cluster.alloc_tcp_port()}:127.0.0.1:{companion.http_port}",
            f"{ssh_user}@127.0.0.1",
        ]
        denied = subprocess.run(denied_cmd, capture_output=True, text=True, timeout=10)
        check(denied.returncode != 0, "revoked device key can no longer authenticate")

        # Re-register device 1 and revoke it through the token-authenticated
        # node admin API used by the Web UI.
        pair_with_key(key1_pub)
        check(len(companion.companion_status()["devices"]) == 2,
              "revoked device can be paired again with a fresh grant")
        admin_revoke = companion.post("/api/companion/devices/revoke",
                                      {"fingerprint": fp1})
        check(admin_revoke.get("ok") and admin_revoke.get("removed") is True and
              len(admin_revoke["companion"]["devices"]) == 1,
              "node admin API revokes a device key by fingerprint")
        authorized = (companion.data_dir / "companion" / "authorized_keys").read_text()
        check(authorized.count("ssh-ed25519 ") == 1 and key1_pub.split()[1] not in authorized,
              "admin-revoked device key removed from authorized_keys")

        # Cannot revoke the last remaining device key; unpair instead.
        try:
            signed_control_request(cluster, companion, companion.base_url, parent,
                                   "/api/companion/control/revoke",
                                   {"ssh_public_key": key2_pub})
            raise PeerError("last device key revocation was accepted")
        except ApiError as exc:
            check(exc.status == 400, "revoking the last device key is rejected")
        try:
            signed_control_request(cluster, companion, companion.base_url, parent,
                                   "/api/companion/control/revoke",
                                   {"ssh_public_key": key1_pub})
            raise PeerError("unknown device key revocation was accepted")
        except ApiError as exc:
            check(exc.status == 400, "revoking an unknown device key is rejected")
        try:
            signed_control_request(cluster, companion, companion.base_url, parent,
                                   "/api/companion/control/revoke",
                                   {"fingerprint": "0" * 64})
            raise PeerError("unknown device fingerprint revocation was accepted")
        except ApiError as exc:
            check(exc.status == 400, "revoking an unknown device fingerprint is rejected")

        # Unpair revokes the remaining device key and clears pairing state.
        companion.post("/api/companion/unpair", {})
        unp = companion.get("/api/companion/status")
        check(unp["companion"]["paired"] is False and
              (companion.data_dir / "companion" / "authorized_keys").read_text() == "",
              "unpair clears all authorized device keys")
        denied2 = subprocess.run(
            ssh_base_args(key2_priv, ssh_port, ssh_user, "127.0.0.1") + [
                "-L", f"127.0.0.1:{cluster.alloc_tcp_port()}:127.0.0.1:{companion.http_port}",
                f"{ssh_user}@127.0.0.1",
            ], capture_output=True, text=True, timeout=10)
        check(denied2.returncode != 0, "remaining device key rejected after unpair")
    finally:
        if proc2.poll() is None:
            proc2.terminate()
            try:
                proc2.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc2.kill()
                proc2.wait(timeout=5)


def scenario_device(cluster: Cluster) -> None:
    print("[scenario: device] delegated device v4 content, envelopes, identity continuity",
          flush=True)
    fixtures = cluster.root / "fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    photo = fixtures / "phone-photo.png"
    make_png(photo)

    root = cluster.add_node("Device-Root", role="primary", extra_args=["--no-lan-discovery"])
    contact = cluster.add_node("Device-Contact", role="contact",
                               extra_args=["--no-lan-discovery"])
    root.start()
    contact.start()
    root_pk = root.identity_pk()
    contact_pk = contact.identity_pk()
    root_state = root.state()
    check(root_state.get("delegated_device") is False and
          root_state.get("device_pk") == root_pk and
          str(root_state.get("device_cert", "")).startswith("peeria-device-cert-v1."),
          "primary node exposes root==device and self-signed device certificate")

    root.connect_mutual(contact)
    root.connect_contact_addr(contact_pk, "127.0.0.1", contact.listen_port)
    root.wait_peers(1, timeout=25)
    contact.wait_peers(1, timeout=25)

    # Root-signed catalog entry from the primary root.
    root_post = root.create_post("root catalog post")
    root_post_id = root_post["post_id"]
    root_entry = contact.wait_post(
        root_post_id, timeout=30,
        predicate=lambda p: p.get("kind") == "post" and p.get("author") == root_pk)
    check(root_entry.get("device_pk") == root_pk and
          str(root_entry.get("device_cert", "")).startswith(
              "peeria-device-cert-v1."),
          "root primary publishes signed catalog feed entry")

    root_seed = root.identity_seed()
    root.stop()

    # Create a delegated device (simulated phone) under the root identity.
    device_seed = secrets.token_bytes(32)
    cert_work = cluster.root / "device-cert"
    token, meta = make_device_cert(cert_work, root_seed, root_pk, device_seed,
                                   "Alice's phone", "mobile",
                                   "message,post,profile,react", 540)
    phone = cluster.add_node("Device-Phone", role="device",
                             extra_args=["--no-lan-discovery"])
    write_device_identity(phone, device_seed, meta)
    phone.start()
    phone_state = phone.state()
    check(phone_state["identity_pk"] == root_pk and
          phone_state["root_pk"] == root_pk and
          phone_state["device_pk"] == meta["device_pk"] and
          phone_state["device_pk"] != root_pk and
          phone_state["delegated_device"] is True and
          phone_state["device_cert"] == token,
          "secondary device uses root identity_id with distinct device key/certificate")

    phone.add_contact(contact, "Device-Contact")
    phone.connect_contact_addr(contact_pk, "127.0.0.1", contact.listen_port)
    phone.wait_peers(1, timeout=25)
    contact.wait_peers(1, timeout=25)

    # Phone synchronizes the root feed first so it continues the same feed log.
    phone.catalog_entry(root_post_id, timeout=30)

    # Phone post is signed by the delegated device under the same root person.
    phone_post = phone.create_post("hello from the phone",
                                   media=[{"path": str(photo),
                                           "name": "phone-photo.png"}])
    phone_post_id = phone_post["post_id"]
    phone_media_ref = phone_post["media"][0]
    phone_collection_id = phone_media_ref["collection"]
    seen = contact.wait_post(phone_post_id, timeout=35)
    check(seen["author"] == root_pk and
          seen["device_pk"] == meta["device_pk"] and
          seen["media"][0]["collection"] == phone_collection_id,
          "contact verifies delegated catalog post under the root identity")
    contact.wait_collection_known(phone_collection_id, timeout=30)
    contact.fetch_collection(phone_collection_id)
    contact.wait_collection_complete(phone_collection_id, timeout=40)
    check(contact.collection_file_bytes(phone_collection_id,
                                        phone_media_ref["path"]) == photo.read_bytes(),
          "contact fetched verified media for the phone post")
    own_phone_post = phone.wait_post(phone_post_id)
    check(own_phone_post["author"] == root_pk and
          own_phone_post["device_pk"] == meta["device_pk"],
          "phone recognizes its delegated catalog post as its own root identity")

    # Independent canonical cross-check with OpenSSL for the catalog entry.
    phone_entry = phone.catalog_entry(phone_post_id)
    check(phone_entry.get("author") == root_pk and
          phone_entry.get("root_pk") == root_pk and
          phone_entry.get("device_pk") == meta["device_pk"] and
          str(phone_entry.get("device_cert", "")).startswith(
              "peeria-device-cert-v1.") and
          int(phone_entry.get("seq", 0)) == 2,
          "phone catalog entry carries root/device certificate fields")
    check(verify_ed25519_openssl(
        meta["device_pk"], feed_entry_signing_bytes(phone_entry),
        phone_entry["sig"], cluster.root / "v4-openssl-check"),
        "independent OpenSSL verification of catalog entry canonical bytes succeeds")

    # Contact posts; phone reacts with a signed post-activity record.
    contact_post = contact.create_post("contact post for phone reaction")
    contact_post_id = contact_post["post_id"]
    phone.wait_post(contact_post_id, timeout=30)
    phone.react(contact_post_id, "👍")
    reaction = wait_post_activity(
        contact, contact_post_id,
        lambda r: r.get("kind") == "reaction" and
        r.get("author") == root_pk and
        r.get("device_pk") == meta["device_pk"] and
        entry_extra(r).get("reaction") == "👍",
        timeout=30, description="delegated device reaction activity")
    check(reaction.get("author") == root_pk,
          "phone signed reaction accepted and attributed to root identity")

    # Signed message envelopes work both ways and store inner payloads.
    phone.send_message(contact_pk, "hello from the phone")
    contact.wait_messages(lambda msgs: any(
        m.get("peer") == root_pk and m.get("text") == "hello from the phone"
        for m in msgs), description="contact receives signed phone message")
    check(True, "signed phone message envelope verifies and unwraps on contact")
    contact.send_message(root_pk, "reply from contact")
    phone.wait_messages(lambda msgs: any(
        m.get("peer") == contact_pk and m.get("text") == "reply from contact"
        for m in msgs), description="phone receives reply from contact")
    check(True, "delegated device receives replies addressed to root identity")

    # Restart persistence for the secondary device identity.
    device_pk = meta["device_pk"]
    phone.restart()
    after = phone.state()
    check(after["identity_pk"] == root_pk and after["root_pk"] == root_pk and
          after["device_pk"] == device_pk and after["delegated_device"] is True,
          "delegated device identity persists across restart")

    # A tampered device certificate prevents startup.
    bad = cluster.add_node("Bad-Phone", role="device",
                           extra_args=["--no-lan-discovery"])
    bad_token = token[:-1] + ("A" if token[-1] != "A" else "B")
    bad_meta = dict(meta)
    bad_meta["token"] = bad_token
    write_device_identity(bad, secrets.token_bytes(32), bad_meta)
    bad.launch()
    deadline = time.time() + 8
    while time.time() < deadline and bad.proc and bad.proc.poll() is None:
        time.sleep(0.1)
    exited = bad.proc is not None and bad.proc.poll() is not None
    code = bad.proc.poll() if bad.proc else None
    check(exited and code not in (0, None),
          "tampered device certificate fails daemon startup")
    bad.stop(quiet=True)

    # ---- Phase 7.6 M2: pairing API, renewal/revocation, directory, backup,
    # root rotation, witness acceptance and rotated-root v4 content ----------
    phone.stop()
    root.start()
    root.connect_contact_addr(contact_pk, "127.0.0.1", contact.listen_port)
    root.wait_peers(1, timeout=25)
    contact.wait_peers(1, timeout=25)
    initial_devices = root.get("/api/devices")["devices"]
    check(initial_devices["can_manage"] is True and
          any(d.get("is_primary") and d.get("is_this_device")
              for d in initial_devices["devices"]),
          "primary device exposes management directory with itself as primary device")
    initial_root_state = root.state()

    pair_start = root.post("/api/devices/pair/start", {})
    check(len(pair_start.get("code", "")) == 8 and
          pair_start.get("pairing_uri", "").startswith("peeria-pair:") and
          pair_start.get("identity_pk") == root_pk,
          "pairing session returns one-time code and pairing URI")
    dev2_seed = secrets.token_bytes(32)
    dev2_pk, _ = device_key_info(dev2_seed)
    pair_req = root.post("/api/devices/pair/request", {
        "code": pair_start["code"],
        "device_pk": dev2_pk,
        "name": "Second Phone",
        "kind": "mobile",
    })
    req_id = pair_req["request_id"]
    check(pair_req["status"] == "pending", "pairing request awaits primary approval")
    pending = root.get("/api/devices")["devices"]["pending_requests"]
    check(any(r["id"] == req_id and r["device_pk"] == dev2_pk for r in pending),
          "pending pairing request visible to primary")
    approved = root.post("/api/devices/pair/approve", {"request_id": req_id})
    dev2_entry = approved["device"]
    check(approved["status"] == "approved" and
          dev2_entry["device_pk"] == dev2_pk and
          dev2_entry["cert"].startswith("peeria-device-cert-v1.") and
          dev2_entry["serial"],
          "primary approves pairing and issues root-signed device certificate")
    req_status = root.get(f"/api/devices/pair/requests/{req_id}")
    check(req_status["status"] == "approved" and
          req_status["device"]["cert"] == dev2_entry["cert"],
          "paired device can fetch approved certificate by request id")
    dev2_meta = {
        "v": 1,
        "token": dev2_entry["cert"],
        "root_pk": root_pk,
        "device_pk": dev2_pk,
        "kind": dev2_entry["kind"],
        "name": dev2_entry["name"],
        "issued_at": dev2_entry["issued_at"],
        "expires_at": dev2_entry["expires_at"],
        "serial": dev2_entry["serial"],
    }
    dev2 = cluster.add_node("Device-Two", role="device",
                            extra_args=["--no-lan-discovery"])
    write_device_identity(dev2, dev2_seed, dev2_meta)
    (dev2.data_dir / "root_chain.json").write_text("[]\n", encoding="utf-8")
    dev2.start()
    dev2_state = dev2.state()
    check(dev2_state["identity_pk"] == root_pk and
          dev2_state["device_pk"] == dev2_pk and
          dev2_state["delegated_device"] is True and
          dev2_state["device_cert"] == dev2_entry["cert"],
          "approved device starts as delegated node under the parent root")
    dev2.stop()

    renewed = root.post("/api/devices/renew", {
        "serial": dev2_entry["serial"], "expires_days": 30})
    renewed_dev = renewed["device"]
    check(renewed_dev["serial"] != dev2_entry["serial"] and
          renewed_dev["expiring_soon"] is True and
          renewed_dev["expires_at"] <= int(time.time()) + 31 * 86400,
          "device certificate renewal issues a short-lived expiring certificate")
    revised_serial = renewed_dev["serial"]
    revoked = root.post("/api/devices/revoke", {"serial": revised_serial})
    check(revoked["device"]["revoked"] is True and
          revoked["device"]["serial"] == revised_serial,
          "device revocation marks certificate revoked")
    directory = root.get("/api/devices/directory")
    check(directory.get("v") == 1 and directory.get("identity_pk") == root_pk and
          revised_serial in directory.get("revoked_serials", []) and
          directory.get("revision", 0) >= 2 and directory.get("sig"),
          "root-signed device directory includes revoked device serial and revision")
    expect_api_error(root, "POST", "/api/devices/renew",
                     {"serial": revised_serial}, 400,
                     "revoked device cannot be renewed")

    backup = root.post("/api/identity/backup", {"passphrase": "test backup passphrase"})
    check(backup["backup_token"].startswith("peeria-identity-backup-v1.") and
          backup["identity_pk"] == root_pk and backup["root_pk"] == root_pk and
          backup["root_chain"] == [],
          "primary exports passphrase-encrypted root recovery backup")

    rotation = root.post("/api/identity/root/rotate", {"reason": "planned"})
    new_root_pk = rotation["root_pk"]
    check(rotation["identity_pk"] == root_pk and
          new_root_pk != root_pk and
          new_root_pk != initial_root_state["root_pk"] and
          len(rotation["root_chain"]) == 1 and
          rotation["rotation"].startswith("peeria-root-rotation-v1.") and
          any(d.get("is_primary") for d in rotation["devices"]),
          "root rotation creates dual-signed rotation chain and reissues primary certificate")
    rotated_state = root.state()
    check(rotated_state["identity_pk"] == root_pk and
          rotated_state["root_pk"] == new_root_pk and
          len(rotated_state["root_chain"]) == 1 and
          rotated_state["device_cert"] != initial_root_state["device_cert"],
          "rotated root state exposes stable identity and new root/device certificate")

    witness = make_rotation_witness(
        rotation["rotation"], contact_pk, contact.identity_seed(),
        int(time.time()), cluster.root / "witness-sign")
    wres = root.post("/api/identity/root/witness", {"witness": witness})
    check(wres.get("accepted") is True and wres.get("witness_count") == 1 and
          wres.get("rotation_seq") == 1,
          "contact witness countersignature accepted for root rotation")
    bad_witness = witness[:-1] + ("A" if witness[-1] != "A" else "B")
    expect_api_error(root, "POST", "/api/identity/root/witness",
                     {"witness": bad_witness}, 400,
                     "tampered rotation witness rejected")

    root.restart()
    restarted = root.state()
    check(restarted["identity_pk"] == root_pk and
          restarted["root_pk"] == new_root_pk and
          restarted["root_chain"] == rotated_state["root_chain"],
          "rotated root chain and keys persist across primary restart")
    root.connect_contact_addr(contact_pk, "127.0.0.1", contact.listen_port)
    root.wait_peers(1, timeout=25)
    contact.wait_peers(1, timeout=25)
    check(True, "rotated primary reconnects using certificate-chain handshake")

    # Primary synchronizes the delegated device's feed entries from contact
    # before continuing the shared author feed log.
    root.catalog_entry(phone_post_id, timeout=30)
    rotated_post = root.create_post("post after root rotation")
    rp_id = rotated_post["post_id"]
    rp_info = contact.wait_post(rp_id, timeout=35)
    check(rp_info["author"] == root_pk and
          rp_info["root_pk"] == new_root_pk and
          rp_info["device_pk"] == restarted["device_pk"],
          "contact verifies post signed under rotated root chain as same identity")
    check(int(rp_info.get("seq", 0)) > int(phone_entry.get("seq", 0)),
          "primary continues the shared feed after syncing delegated entries")
    rp_entry = root.catalog_entry(rp_id)
    check(rp_entry.get("author") == root_pk and
          rp_entry.get("root_pk") == new_root_pk and
          rp_entry.get("device_pk") == restarted["device_pk"] and
          len(rp_entry.get("root_chain", [])) == 1 and
          rp_entry["root_chain"][0] == rotation["rotation"],
          "rotated-root catalog entry embeds root rotation chain proof")
    check(verify_ed25519_openssl(
        restarted["device_pk"], feed_entry_signing_bytes(rp_entry),
        rp_entry["sig"], cluster.root / "rotated-v4-openssl"),
        "OpenSSL verifies rotated-root catalog entry canonical bytes")


def scenario_sync(cluster: Cluster) -> None:
    print("[scenario: sync] directory/witness exchange, fan-out/dedupe, encrypted device sync",
          flush=True)
    primary = cluster.add_node("Sync-Primary", role="primary",
                               extra_args=["--no-lan-discovery"])
    contact = cluster.add_node("Sync-Contact", role="contact",
                               extra_args=["--no-lan-discovery"])
    primary.start()
    contact.start()
    primary_pk = primary.identity_pk()
    contact_pk = contact.identity_pk()

    # Pair and start a delegated phone under the primary identity.
    phone_seed = secrets.token_bytes(32)
    phone_pk, _ = device_key_info(phone_seed)
    pair_start = primary.post("/api/devices/pair/start", {})
    pair_req = primary.post("/api/devices/pair/request", {
        "code": pair_start["code"],
        "device_pk": phone_pk,
        "name": "Sync Phone",
        "kind": "mobile",
    })
    dev = primary.post("/api/devices/pair/approve", {
        "request_id": pair_req["request_id"],
    })["device"]
    phone_meta = {
        "v": 1, "token": dev["cert"], "root_pk": primary_pk,
        "device_pk": phone_pk, "kind": dev["kind"], "name": dev["name"],
        "issued_at": dev["issued_at"], "expires_at": dev["expires_at"],
        "serial": dev["serial"],
    }
    phone = cluster.add_node("Sync-Phone", role="device",
                             extra_args=["--no-lan-discovery"])
    write_device_identity(phone, phone_seed, phone_meta)
    (phone.data_dir / "root_chain.json").write_text("[]\n", encoding="utf-8")
    phone.start()
    phone_pk_state = phone.state()
    check(phone_pk_state["identity_pk"] == primary_pk and
          phone_pk_state["device_pk"] == phone_pk and
          phone_pk_state["delegated_device"] is True,
          "phone starts as delegated device under primary identity")

    primary.add_contact(contact_pk, "Sync Contact")
    primary.send_message(contact_pk, "hello from primary")
    primary.post("/api/messages/read", {"peer": contact_pk})
    phone.send_message(contact_pk, "queued from phone")

    # Rotate root before devices/contacts connect so directory exchange also
    # exercises automatic witness collection and root-chain verification.
    rotation = primary.post("/api/identity/root/rotate", {"reason": "planned"})
    new_root_pk = rotation["root_pk"]
    check(rotation["identity_pk"] == primary_pk and
          new_root_pk != primary_pk and len(rotation["root_chain"]) == 1,
          "primary rotated root before sync/directory exchange")

    # Own catalog post + own reaction before sync, to exercise catalog feed
    # replication between linked devices under the same identity.
    synced_post = primary.create_post("primary own synced post")
    synced_post_id = synced_post["post_id"]
    primary.react(synced_post_id, "🔥")

    # Connect phone to primary: encrypted own-device state sync flows both ways.
    phone.connect_contact_addr(primary_pk, "127.0.0.1", primary.listen_port)
    phone.wait_peers(1, timeout=30)
    wait_until(lambda: any(
        m.get("text") == "hello from primary"
        for m in phone.state().get("messages", [])),
        timeout=30, description="phone receives synced primary message")
    check(True, "phone receives encrypted state sync from primary")
    phone_state = phone.state()
    check(phone_state.get("profile_name") == "Sync-Primary",
          "delegated phone applies primary profile name via sync")
    synced_contacts = phone.get("/api/contacts")["contacts"]
    check(any(c["pk"] == contact_pk and c["name"] == "Sync Contact"
              for c in synced_contacts),
          "phone receives contacts through encrypted state sync")
    check(int(phone_state.get("read_state", {}).get(contact_pk, 0)) > 0,
          "conversation read state syncs to linked device")

    synced_on_phone = phone.wait_post(synced_post_id, timeout=30)
    phone_reaction = wait_post_activity(
        phone, synced_post_id,
        lambda r: r.get("kind") == "reaction" and
        r.get("author") == primary_pk and
        entry_extra(r).get("reaction") == "🔥",
        timeout=30, description="synced own reaction activity")
    check(synced_on_phone.get("author") == primary_pk and
          phone_reaction.get("author") == primary_pk,
          "own catalog post and post activity sync across devices")

    wait_until(lambda: any(
        m.get("text") == "queued from phone"
        for m in primary.state().get("messages", [])),
        timeout=30, description="primary receives synced phone message")
    check(True, "primary receives encrypted state sync back from phone")

    # Device-signed profile update from the delegated phone propagates via a
    # signed profile envelope to the primary device and contacts.
    profile_resp = phone.post("/api/profile", {
        "name": "Phone Set Name", "publish": True,
    })
    check(profile_resp.get("ok") is True and
          profile_resp.get("profile_name") == "Phone Set Name" and
          profile_resp.get("profile_published") is True,
          "delegated device publishes a device-signed profile update")
    wait_until(lambda: primary.state().get("profile_name") == "Phone Set Name",
               timeout=30, description="primary applies device-signed profile update")
    check(primary.state().get("profile_published") is True,
          "primary accepts delegated profile update and republishes profile record")

    # Directory exchange and automatic witness over P2P.
    contact.add_contact(primary_pk, "Sync Primary")
    contact.connect_contact_addr(primary_pk, "127.0.0.1", primary.listen_port)
    wait_until(lambda: any(
        c["pk"] == contact_pk and len(c.get("devices", [])) >= 1 and
        any(d["device_pk"] == contact_pk for d in c.get("devices", []))
        for c in primary.get("/api/contacts")["contacts"]),
        timeout=30, description="primary caches contact device directory")
    check(True, "primary automatically receives and caches contact devices")
    wait_until(lambda: any(
        c["pk"] == primary_pk and
        {d["device_pk"] for d in c.get("devices", [])} >= {primary_pk, phone_pk}
        for c in contact.get("/api/contacts")["contacts"]),
        timeout=30, description="contact caches primary + phone devices")
    check(True, "contact caches both devices from primary directory exchange")

    def witness_present():
        root_info = primary.get("/api/identity/root")
        return root_info if root_info.get("witnesses") else None
    witness_state = wait_until(
        witness_present, timeout=30,
        description="contact automatically witnesses primary root rotation")
    check(any(w.startswith("peeria-rotation-witness-v1.")
              for w in witness_state["witnesses"]),
          "root rotation witness collected automatically over P2P")

    # Fan-out to all connected devices of the same contact identity with
    # receiver-side message deduplication.
    phone.connect_contact_addr(contact_pk, "127.0.0.1", contact.listen_port)
    wait_until(lambda: int(contact.state()["network"]["peers"]) >= 2,
               timeout=30, description="contact connected to both primary and phone")
    wait_until(lambda: int(primary.state()["network"]["peers"]) >= 2 and
               int(phone.state()["network"]["peers"]) >= 2,
               timeout=30, description="both device nodes connected")
    wait_until(lambda: any(
        c["pk"] == primary_pk and c.get("profile_name") == "Phone Set Name"
        for c in contact.get("/api/contacts")["contacts"]),
        timeout=30, description="contact receives device-signed profile envelope")
    check(True, "contact applies profile update signed by delegated device")

    contact.send_message(primary_pk, "fanout to both devices")

    def message_count(node: PeerNode, text: str) -> int:
        return sum(1 for m in node.state().get("messages", [])
                   if m.get("text") == text)
    wait_until(lambda: message_count(primary, "fanout to both devices") >= 1 and
               message_count(phone, "fanout to both devices") >= 1,
               timeout=30, description="fan-out message reaches both devices")
    check(message_count(primary, "fanout to both devices") == 1 and
          message_count(phone, "fanout to both devices") == 1,
          "contact message fans out to both devices and is deduplicated per device")

    # Multi-endpoint connectivity: contact learns the phone endpoint from the
    # peer handshake; after the phone restarts, a directory update makes the
    # contact automatically reconnect to the second device of the identity.
    phone.stop()
    time.sleep(0.8)
    phone.restart()
    phone.wait_healthy()
    devices_now = primary.get("/api/devices")["devices"]["devices"]
    current_phone = next((d for d in devices_now
                          if d.get("device_pk") == phone_pk and not d.get("revoked")), None)
    check(current_phone is not None, "primary directory has current phone certificate")
    primary.post("/api/devices/renew", {
        "serial": current_phone["serial"], "expires_days": 120,
    })
    wait_until(lambda: int(phone.state()["network"]["peers"]) >= 1,
               timeout=30, description="restarted phone receives contact connection")
    check(True, "multi-endpoint contact connection resolved from cached endpoint + directory update")

    # Fork detection: two valid but diverging root rotation chains for the
    # same identity must be flagged and rejected after the first is cached.
    contact.stop()
    fork = cluster.add_node("Sync-Contact-Fork", role="fork",
                            extra_args=["--no-lan-discovery"])
    if fork.data_dir.exists():
        shutil.rmtree(fork.data_dir)
    shutil.copytree(contact.data_dir, fork.data_dir)
    fork.start()
    fork_rotation = fork.post("/api/identity/root/rotate", {"reason": "fork"})
    fork_root = fork_rotation["root_pk"]
    fork.connect_contact_addr(primary_pk, "127.0.0.1", primary.listen_port)
    wait_until(lambda: any(
        c["pk"] == contact_pk and c.get("root_pk") == fork_root
        for c in primary.get("/api/contacts")["contacts"]),
        timeout=30, description="primary caches forked chain as first rotation")
    check(True, "primary cached first valid root rotation for contact")

    fork.stop(quiet=True)
    contact.start()
    contact_rotation = contact.post("/api/identity/root/rotate", {"reason": "conflict"})
    contact_root = contact_rotation["root_pk"]
    check(contact_root != fork_root,
          "contact produces a conflicting rotation at the same root sequence")
    contact.connect_contact_addr(primary_pk, "127.0.0.1", primary.listen_port)
    def fork_warning_state():
        st = primary.state()
        if any(w.get("identity_pk") == contact_pk for w in st.get("fork_warnings", [])):
            return st
        return None
    warned = wait_until(fork_warning_state, timeout=30,
                        description="primary flags conflicting root chain fork")
    warning = next(w for w in warned["fork_warnings"] if w.get("identity_pk") == contact_pk)
    check("fork" in warning.get("message", "").lower() and
          warning.get("existing_root") == fork_root and
          warning.get("conflicting_root") == contact_root,
          "fork warning records existing and conflicting root keys")
    cached_contact = next(c for c in warned["contacts"] if c["pk"] == contact_pk)
    check(cached_contact.get("fork_warning") is True and
          cached_contact.get("root_pk") == fork_root,
          "conflicting directory rejected while previous verified directory is kept")
    ui_html = urllib.request.urlopen(primary.base_url + "/", timeout=5).read().decode("utf-8")
    check("fork-banner" in ui_html and "Fork warning" in ui_html,
          "Web UI exposes identity fork warning surface")

def scenario_endorse(cluster: Cluster) -> None:
    print("[scenario: endorse] signed endorsements, graph-relative trust, withdrawal, rotation, device-signed endorsements",
          flush=True)
    alice = cluster.add_node("Endorse-Alice", role="subject",
                             extra_args=["--no-lan-discovery"])
    bob = cluster.add_node("Endorse-Bob", role="endorser",
                           extra_args=["--no-lan-discovery"])
    carol = cluster.add_node("Endorse-Carol", role="viewer",
                             extra_args=["--no-lan-discovery"])
    mallory = cluster.add_node("Endorse-Mallory", role="other",
                               extra_args=["--no-lan-discovery"])
    for node in (alice, bob, carol, mallory):
        node.start()
    alice_pk = alice.identity_pk()
    bob_pk = bob.identity_pk()
    carol_pk = carol.identity_pk()
    mallory_pk = mallory.identity_pk()

    # Contacts and connections: Carol trusts Bob and Alice; Mallory is a
    # stranger whose endorsement reaches Carol only by forwarding through Alice.
    bob.add_contact(alice_pk, "Alice")
    bob.add_contact(carol_pk, "Carol")
    alice.add_contact(bob_pk, "Bob")
    alice.add_contact(carol_pk, "Carol")
    carol.add_contact(bob_pk, "Bob")
    carol.add_contact(alice_pk, "Alice")
    mallory.add_contact(alice_pk, "Alice")
    bob.connect_contact_addr(alice_pk, "127.0.0.1", alice.listen_port)
    bob.connect_contact_addr(carol_pk, "127.0.0.1", carol.listen_port)
    alice.connect_contact_addr(carol_pk, "127.0.0.1", carol.listen_port)
    mallory.connect_contact_addr(alice_pk, "127.0.0.1", alice.listen_port)
    bob.wait_peers(2, timeout=30)
    carol.wait_peers(2, timeout=30)
    alice.wait_peers(2, timeout=30)
    mallory.wait_peers(1, timeout=30)

    # Before endorsements Carol flags Alice as unendorsed.
    initial = carol.get(f"/api/endorsements?subject={alice_pk}")
    check(initial["summary"]["trusted_contacts"] == 0 and
          initial["summary"]["unendorsed"] is True,
          "viewer sees subject as unendorsed before any trusted endorsement")
    alice_contact = next(c for c in carol.get("/api/contacts")["contacts"]
                         if c["pk"] == alice_pk)
    check(alice_contact.get("unendorsed") is True and
          alice_contact.get("endorsement_count") == 0,
          "contact list exposes unendorsed warning state")

    # Bob signs a public endorsement with multiple claims.
    endorsed = bob.post("/api/endorsements", {
        "subject": alice_pk,
        "claims": [
            {"type": "identity_verified"},
            {"type": "name", "value": "Alice"},
            {"type": "role", "value": "moderator"},
            {"type": "custom.community", "value": "member"},
        ],
        "note": "Verified in person",
        "visibility": "public",
        "expires_days": 730,
    })
    endorsement_id = endorsed["endorsement"]["id"]
    check(endorsed["ok"] is True and len(endorsement_id) == 64 and
          endorsed["token"].startswith("peeria-endorsement-v1.") and
          len(endorsed["endorsement"]["claims"]) == 4,
          "endorser signs content-addressed endorsement with claims")

    def has_endorsement(node: PeerNode, eid: str):
        st = node.state()
        for e in st.get("endorsements", []):
            if e.get("id") == eid:
                return e
        return None
    sent_on_alice = wait_until(lambda: has_endorsement(alice, endorsement_id),
                               timeout=30, description="subject receives endorsement")
    check(sent_on_alice["withdrawn"] is False and
          sent_on_alice["verified"] is True and
          sent_on_alice["endorser_identity"] == bob_pk and
          sent_on_alice["subject_identity"] == alice_pk and
          any(c["type"] == "name" and c["value"] == "Alice"
              for c in sent_on_alice["claims"]),
          "subject receives verified endorsement with claims")
    wait_until(lambda: has_endorsement(carol, endorsement_id),
               timeout=30, description="contact receives forwarded endorsement")
    carol_view = carol.get(f"/api/endorsements?subject={alice_pk}")
    check(carol_view["summary"]["trusted_contacts"] == 1 and
          carol_view["summary"]["unendorsed"] is False and
          carol_view["summary"]["endorsers"] and
          carol_view["summary"]["endorsers"][0]["identity"] == bob_pk and
          carol_view["summary"]["endorsers"][0]["relation"] == "contact",
          "viewer shows endorsed by 1 of my contacts relative to trusted graph")
    alice_state = alice.state()
    check(alice_state["endorsement_summary"]["trusted_contacts"] == 1,
          "subject profile summary shows endorsement from a trusted contact")
    alice_contact = next(c for c in carol.get("/api/contacts")["contacts"]
                         if c["pk"] == alice_pk)
    check(alice_contact.get("endorsement_count") == 1 and
          alice_contact.get("unendorsed") is False,
          "contact list updates endorsement count and clears unendorsed state")

    # Root rotation preserves the endorsement and contacts co-sign the rotation.
    rotation = bob.post("/api/identity/root/rotate", {"reason": "planned"})
    bob_root = rotation["root_pk"]
    check(bob_root != bob_pk, "endorser rotates root key")
    wait_until(lambda: bob.get("/api/identity/root").get("witnesses"),
               timeout=30, description="contacts co-sign endorser root rotation")
    check(has_endorsement(carol, endorsement_id) is not None and
          has_endorsement(carol, endorsement_id)["withdrawn"] is False,
          "endorsement survives endorser root rotation on identity_id")

    # A non-contact / Sybil endorsement is forwarded and visible, but does not
    # increase the viewer's trusted-contact count.
    other = mallory.post("/api/endorsements", {
        "subject": alice_pk,
        "claims": [{"type": "role", "value": "unverified-peer"}],
        "note": "from an untrusted key",
    })
    other_id = other["endorsement"]["id"]
    def carol_has_other():
        for e in carol.state().get("endorsements", []):
            if e.get("id") == other_id:
                return e
        return None
    forwarded = wait_until(carol_has_other, timeout=30,
                           description="untrusted endorsement forwarded via contacts")
    check(forwarded["endorser_identity"] == mallory_pk and
          forwarded["from_contact"] is False and
          forwarded["trusted"] is False,
          "forwarded endorsement from non-contact is marked untrusted")
    carol_view = carol.get(f"/api/endorsements?subject={alice_pk}")
    check(carol_view["summary"]["trusted_contacts"] == 1,
          "untrusted/Sybil endorsements do not inflate trusted-contact count")

    expect_api_error(carol, "POST", "/api/endorsements/withdraw",
                     {"id": endorsement_id}, 400,
                     "non-endorser cannot withdraw another person's endorsement")

    # Bob withdraws after root rotation: withdrawal carries the new root chain.
    withdrawn = bob.post("/api/endorsements/withdraw", {
        "id": endorsement_id, "reason": "changed my mind",
    })
    check(withdrawn["ok"] is True and withdrawn["withdrawn"] is True and
          withdrawn["withdrawal_token"].startswith(
              "peeria-endorsement-withdrawal-v1."),
          "endorser signs withdrawal under rotated root chain")
    for node in (alice, carol):
        wait_until(lambda n=node: (lambda e: e and e.get("withdrawn"))(
            has_endorsement(n, endorsement_id)), timeout=30,
            description=f"{node.name} applies endorsement withdrawal")
    carol_view = carol.get(f"/api/endorsements?subject={alice_pk}")
    check(carol_view["summary"]["trusted_contacts"] == 0 and
          carol_view["summary"]["unendorsed"] is True,
          "withdrawn endorsement removes trusted-contact support and warns unendorsed")

    # Delegated device of Bob (post-rotation cert + chain) signs an endorsement
    # with its "endorse" capability; Alice verifies it under Bob's identity.
    phone_seed = secrets.token_bytes(32)
    phone_pk, _ = device_key_info(phone_seed)
    pair_start = bob.post("/api/devices/pair/start", {})
    pair_req = bob.post("/api/devices/pair/request", {
        "code": pair_start["code"],
        "device_pk": phone_pk,
        "name": "Bob Endorsement Phone",
        "kind": "mobile",
    })
    approved = bob.post("/api/devices/pair/approve", {
        "request_id": pair_req["request_id"],
    })
    dev = approved["device"]
    phone_meta = {
        "v": 1, "token": dev["cert"], "root_pk": approved.get("root_pk", bob_root),
        "device_pk": phone_pk, "kind": dev["kind"], "name": dev["name"],
        "issued_at": dev["issued_at"], "expires_at": dev["expires_at"],
        "serial": dev["serial"],
    }
    phone = cluster.add_node("Endorse-Phone", role="device",
                             extra_args=["--no-lan-discovery"])
    write_device_identity(phone, phone_seed, phone_meta)
    (phone.data_dir / "root_chain.json").write_text(
        json.dumps(approved.get("root_chain", [])) + "\n", encoding="utf-8")
    phone.start()
    phone_state = phone.state()
    check(phone_state["identity_pk"] == bob_pk and
          phone_state["delegated_device"] is True and
          phone_state["root_pk"] == bob_root,
          "delegated endorser device loads post-rotation certificate and chain")
    phone.connect_contact_addr(alice_pk, "127.0.0.1", alice.listen_port)
    phone.wait_peers(1, timeout=30)
    phone_endorsed = phone.post("/api/endorsements", {
        "subject": alice_pk,
        "claims": [{"type": "role", "value": "linked-device"}],
        "note": "signed on Bob's phone",
    })
    phone_endorsement_id = phone_endorsed["endorsement"]["id"]
    check(phone_endorsed["ok"] is True and
          phone_endorsement_id != endorsement_id,
          "delegated device creates device-signed endorsement")
    phone_token = phone_endorsed["token"]
    padded = phone_token.split(".", 1)[1]
    raw = base64.urlsafe_b64decode(padded + "=" * (-len(padded) % 4))
    check(b"peeria-device-cert-v1." in raw,
          "delegated endorsement token embeds device certificate proof")
    phone_on_alice = wait_until(
        lambda: has_endorsement(alice, phone_endorsement_id), timeout=30,
        description="subject verifies device-signed endorsement")
    check(phone_on_alice["endorser_identity"] == bob_pk and
          phone_on_alice["verified"] is True and
          phone_on_alice["withdrawn"] is False,
          "subject accepts device-signed endorsement under stable identity")
    alice_view = alice.get(f"/api/endorsements?subject={alice_pk}")
    check(alice_view["summary"]["trusted_contacts"] >= 1,
          "device-signed endorsement restores trusted support")

    # Re-signing from the same identity replaces the previous active claim
    # instead of counting twice; duplicates also never inflate contact counts.
    phone_endorsed2 = phone.post("/api/endorsements", {
        "subject": alice_pk,
        "claims": [{"type": "role", "value": "linked-device-v2"}],
        "note": "updated phone endorsement",
    })
    phone_endorsement_id2 = phone_endorsed2["endorsement"]["id"]
    check(phone_endorsement_id2 != phone_endorsement_id,
          "re-signing by same identity produces a fresh replacement endorsement")
    wait_until(lambda: (lambda e: e and e.get("withdrawn"))(
        has_endorsement(alice, phone_endorsement_id)), timeout=30,
        description="old endorsement replaced on subject")
    wait_until(lambda: (lambda e: e and not e.get("withdrawn"))(
        has_endorsement(alice, phone_endorsement_id2)), timeout=30,
        description="replacement endorsement reaches subject")
    wait_until(lambda: (lambda e: e and e.get("withdrawn"))(
        has_endorsement(carol, phone_endorsement_id)), timeout=30,
        description="old endorsement replacement reaches viewer")
    wait_until(lambda: (lambda e: e and not e.get("withdrawn"))(
        has_endorsement(carol, phone_endorsement_id2)), timeout=30,
        description="replacement endorsement reaches viewer")
    alice_view = alice.get(f"/api/endorsements?subject={alice_pk}")
    check(alice_view["summary"]["trusted_contacts"] == 1,
          "replacement endorsement counts unique endorser once, not twice")
    carol_view = carol.get(f"/api/endorsements?subject={alice_pk}")
    check(carol_view["summary"]["trusted_contacts"] == 1 and
          sum(1 for e in carol_view["summary"]["endorsers"]
              if e["identity"] == bob_pk) == 1,
          "viewer lists each endorser once and keeps trusted count at one")
    phone.post("/api/endorsements/withdraw", {
        "id": phone_endorsement_id2, "reason": "withdrawn after update",
    })
    wait_until(lambda: (lambda e: e and e.get("withdrawn"))(
        has_endorsement(alice, phone_endorsement_id2)), timeout=30,
        description="withdrawal reaches subject after replacement")
    wait_until(lambda: (lambda e: e and e.get("withdrawn"))(
        has_endorsement(carol, phone_endorsement_id2)), timeout=30,
        description="withdrawal reaches viewer after replacement")
    alice_view = alice.get(f"/api/endorsements?subject={alice_pk}")
    check(alice_view["summary"]["trusted_contacts"] == 0 and
          alice_view["summary"]["unendorsed"] is True,
          "withdrawing replacement removes trusted support completely")

    # A device certificate without the endorse capability cannot sign.
    no_end_seed = secrets.token_bytes(32)
    no_end_pk, _ = device_key_info(no_end_seed)
    no_end_token, no_end_meta = make_device_cert(
        cluster.root / "no-endorse-cert", bob.identity_seed(), bob_pk,
        no_end_seed, "Bob limited device", "desktop",
        "message,post,profile,react", 540)
    no_end = cluster.add_node("Endorse-NoCap", role="device",
                              extra_args=["--no-lan-discovery"])
    write_device_identity(no_end, no_end_seed, no_end_meta)
    (no_end.data_dir / "root_chain.json").write_text("[]\n", encoding="utf-8")
    no_end.start()
    expect_api_error(no_end, "POST", "/api/endorsements", {
        "subject": alice_pk,
        "claims": [{"type": "identity_verified"}],
    }, 400, "device certificate without endorse capability rejected")

    ui_html = urllib.request.urlopen(carol.base_url + "/", timeout=5).read().decode("utf-8")
    check("Endorsements (web of trust)" in ui_html and
          "Sign &amp; publish endorsement" in ui_html and
          "Unendorsed" in ui_html,
          "Web UI exposes endorsement signing, withdrawal and trust warnings")


def scenario_catalog_sync(cluster: Cluster) -> None:
    print("[scenario: catalog_sync] signed catalog feed sync without post torrents", flush=True)
    alice = cluster.add_node("Catalog-Alice", role="author",
                             extra_args=["--no-lan-discovery"])
    bob = cluster.add_node("Catalog-Bob", role="follower",
                           extra_args=["--no-lan-discovery"])
    carol = cluster.add_node("Catalog-Carol", role="follower",
                             extra_args=["--no-lan-discovery"])
    cluster.start_all()
    alice_pk = alice.identity_pk()
    bob_pk = bob.identity_pk()
    carol_pk = carol.identity_pk()
    alice.connect_mutual(bob)
    alice.connect_mutual(carol)
    bob.connect_mutual(carol)
    for node, other, other_pk in [
        (bob, alice, alice_pk), (alice, bob, bob_pk),
        (carol, alice, alice_pk), (alice, carol, carol_pk),
        (carol, bob, bob_pk), (bob, carol, carol_pk),
    ]:
        node.connect_contact_addr(other_pk, "127.0.0.1", other.listen_port)
    alice.wait_peers(2, timeout=30)
    bob.wait_peers(2, timeout=30)
    carol.wait_peers(2, timeout=30)

    first = alice.post("/api/catalog/posts", {"text": "catalog hello"})
    check(first["ok"] and first["seq"] == 1 and len(first["id"]) == 64 and
          first.get("pending") is True,
          "Alice queues signed catalog entry for batched sealing")
    check(first["entry"]["v"] == 1 and first["entry"]["type"] == "feed_entry" and
          first["entry"]["author"] == alice_pk and first["entry"]["sig"],
          "catalog entry carries canonical signature fields")
    wait_until(
        lambda: any(h.get("author") == alice_pk and h.get("head_seq", 0) >= 1
                    for h in alice.get("/api/catalog/feed?limit=1")["heads"]),
        timeout=10, description="catalog segment sealed")
    check(True, "batched catalog segment sealed and head available")

    def bob_catalog_texts():
        feed = bob.get("/api/catalog/feed")
        return [e.get("text") for e in feed.get("entries", [])]

    wait_until(lambda: "catalog hello" in bob_catalog_texts(), timeout=25,
               description="Bob syncs Alice's catalog segment")
    check(True, "catalog entry delivered over P2P without torrent descriptor")

    alice.post("/api/catalog/posts", {"text": "catalog second"})
    wait_until(lambda: "catalog second" in bob_catalog_texts(), timeout=25,
               description="Bob syncs second catalog entry")
    feed = bob.get("/api/catalog/feed")
    check(any(h.get("author") == alice_pk and h.get("head_seq") == 2
              for h in feed.get("heads", [])),
          "Bob catalog head advances to sequence 2")

    # Pagination across two entries.
    page1 = bob.get("/api/catalog/feed?limit=1")
    check(len(page1["entries"]) == 1 and page1["next"] is not None,
          "catalog feed first page has a cursor")
    cursor = page1["next"]
    page2 = bob.get(
        f"/api/catalog/feed?limit=1&before_ts={cursor['ts']}&before_id={cursor['id']}")
    check(len(page2["entries"]) == 1 and
          page2["entries"][0]["id"] != page1["entries"][0]["id"] and
          page2["next"] is None,
          "catalog feed cursor pagination returns the remaining entry")

    # Catalog survives restart.
    bob.restart()
    bob.wait_healthy()
    wait_until(lambda: len(bob_catalog_texts()) == 2, timeout=10,
               description="catalog entries persisted across restart")
    check(True, "catalog entries persisted in SQLite across restart")

    # Offline catch-up: stop Bob, publish on Alice, reconnect and sync.
    bob.stop()
    third = alice.post("/api/catalog/posts", {"text": "offline catalog post"})
    check(third["seq"] == 3, "Alice publishes while Bob is offline")
    bob.start()
    bob.wait_healthy()
    bob.connect_contact_addr(alice_pk, "127.0.0.1", alice.listen_port)
    alice.connect_contact_addr(bob_pk, "127.0.0.1", alice.listen_port)
    wait_until(lambda: "offline catalog post" in bob_catalog_texts(), timeout=30,
               description="Bob catches up after reconnect")
    check(True, "catalog sync catches up offline entries on reconnect")
    check(alice.get("/api/catalog/feed")["heads"][0]["head_seq"] == 3,
          "Alice catalog head is sequence 3")

    # Collection manifest + block index sync alongside a media-reference post.
    asset_a = cluster.root / "catalog-asset-a.bin"
    asset_b = cluster.root / "catalog-asset-b.bin"
    data_a = bytes((i * 7) % 256 for i in range(600 * 1024))
    data_b = bytes((i * 13 + 5) % 256 for i in range(900 * 1024))
    asset_a.write_bytes(data_a)
    asset_b.write_bytes(data_b)
    made = alice.post("/api/catalog/collections/local", {
        "title": "Catalog Asset Collection",
        "files": [
            {
                "path": str(asset_a),
                "collection_path": "assets/catalog-asset-a.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            },
            {
                "path": str(asset_b),
                "collection_path": "assets/catalog-asset-b.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            },
        ],
    })
    check(made["ok"] and len(made["id"]) == 64 and len(made["infohash"]) == 64 and
          made["block_count"] == 6 and made["files"] == 2,
          "Alice creates signed multi-file collection manifest and block index")
    media_post = alice.post("/api/catalog/posts", {
        "text": "catalog media post",
        "media": [{
            "collection": made["id"],
            "path": "assets/catalog-asset-b.bin",
            "name": "catalog-asset-b.bin",
            "size": len(data_b),
            "mime": "application/octet-stream",
            "kind": "file",
        }],
    })
    check(media_post["seq"] == 4 and
          media_post["entry"]["media"][0]["collection"] == made["id"],
          "catalog post references collection item")
    wait_until(lambda: "catalog media post" in bob_catalog_texts(), timeout=25,
               description="Bob syncs collection post")

    def bob_collection_ready():
        data = bob.get(f"/api/catalog/collections/{made['id']}")
        return data if data.get("blocks_known") and data.get("block_count") == 6 else None

    bob_coll = wait_until(bob_collection_ready, timeout=25,
                          description="Bob syncs collection manifest and block index")
    check(bob_coll["collection"]["title"] == "Catalog Asset Collection" and
          bob_coll["collection"]["author"] == alice_pk and
          bob_coll["collection"]["files"][0]["path"] == "assets/catalog-asset-a.bin",
          "Bob stored verified collection manifest")
    check(bob_coll["blocks_present"] == 0,
          "block index synced separately from content blocks")

    def carol_collection_ready():
        data = carol.get(f"/api/catalog/collections/{made['id']}")
        return data if data.get("blocks_known") and data.get("block_count") == 6 else None

    wait_until(carol_collection_ready, timeout=25,
               description="Carol syncs collection manifest and block index")

    # Fetch only file B (blocks 1..3; block 1 crosses the file boundary).
    fetch_b = bob.post(f"/api/catalog/collections/{made['id']}/fetch", {
        "files": ["assets/catalog-asset-b.bin"],
    })
    check(fetch_b["ok"] and fetch_b["requested_blocks"] == 4 and
          fetch_b["wanted_blocks"] == 4,
          "Bob requests only block range for selected file B")

    def fetch_file_bytes(node: PeerNode, coll_id: str, path: str):
        url = node.base_url + f"/api/catalog/collections/{coll_id}/files/{path}"
        try:
            with urllib.request.urlopen(url, timeout=5) as resp:
                return resp.read()
        except urllib.error.HTTPError:
            return None

    bob_b = wait_until(
        lambda: (lambda b: b if b == data_b else None)(
            fetch_file_bytes(bob, made["id"], "assets/catalog-asset-b.bin")),
        timeout=25, description="Bob downloads selected collection file B")
    check(True, "Bob downloaded and assembled file B via P2P block exchange")
    bob_coll = bob.get(f"/api/catalog/collections/{made['id']}")
    check(bob_coll["blocks_present"] == 4,
          "selective download persisted exactly four blocks")

    # Streaming requests can now pull blocks on demand, but the explicit fetch
    # API still reports and requests only the blocks missing for file A.
    fetch_a = bob.post(f"/api/catalog/collections/{made['id']}/fetch", {
        "files": ["assets/catalog-asset-a.bin"],
    })
    check(fetch_a["ok"] and fetch_a["requested_blocks"] == 2,
          "Bob fetches the remaining boundary blocks for file A")
    wait_until(
        lambda: fetch_file_bytes(bob, made["id"], "assets/catalog-asset-a.bin") == data_a,
        timeout=25, description="Bob downloads remaining block for file A")
    bob_coll = bob.get(f"/api/catalog/collections/{made['id']}")
    check(bob_coll["blocks_present"] == 6,
          "all collection blocks present after fetching file A")

    # Pin collection before restart; pins and content persist.
    pin_resp = bob.post(f"/api/catalog/collections/{made['id']}/pin",
                        {"pinned": True})
    check(pin_resp["ok"] and pin_resp["pinned"] is True,
          "Bob pins downloaded catalog collection")
    bob.restart()
    bob.wait_healthy()
    check(made["id"] in bob.get("/api/catalog/pins")["pins"],
          "catalog collection pin persists across restart")
    check(fetch_file_bytes(bob, made["id"], "assets/catalog-asset-b.bin") == data_b,
          "downloaded collection file persists across restart")

    # Pinned collection is protected from cache-quota pruning.
    bob.post("/api/settings", {"cache_quota_mb": 1})
    prune_pinned = bob.post("/api/cache/prune", {})
    st = bob.get("/api/state")
    check(prune_pinned["ok"] and prune_pinned["removed"] == 0 and
          prune_pinned["freed_bytes"] == 0,
          "cache prune preserves pinned collection over quota")
    check(st["cache"]["used_bytes"] >= 1500 * 1024 and
          st["cache"]["pinned_count"] >= 1,
          "cache stats include downloaded catalog collections")
    check(fetch_file_bytes(bob, made["id"], "assets/catalog-asset-b.bin") == data_b,
          "pinned collection content remains available after prune")
    carol.restart()
    carol.wait_healthy()
    carol.connect_contact_addr(bob_pk, "127.0.0.1", bob.listen_port)
    bob.connect_contact_addr(carol_pk, "127.0.0.1", carol.listen_port)
    bob.wait_peers(1, timeout=30)
    carol.wait_peers(1, timeout=30)

    # Malformed inputs are rejected.
    expect_api_error(bob, "POST", "/api/catalog/collections", {"bogus": True},
                     400, "invalid catalog collection manifest rejected")
    expect_api_error(alice, "POST", "/api/catalog/collections/local", {
        "title": "bad",
        "files": [{"path": str(asset_a), "collection_path": "../escape.bin"}],
    }, 400, "unsafe collection path rejected")

    # Independent peer seeding: stop the author; Carol fetches from Bob, who
    # previously downloaded and announced the blocks.
    alice.stop()
    fetch_carol = carol.post(f"/api/catalog/collections/{made['id']}/fetch", {
        "files": ["assets/catalog-asset-b.bin"],
    })
    check(fetch_carol["ok"] and fetch_carol["requested_blocks"] == 4 and
          bob_pk in fetch_carol["providers_used"] and
          alice_pk not in fetch_carol["providers_used"],
          "Carol fetches blocks from independent seed Bob while author is offline")
    wait_until(
        lambda: fetch_file_bytes(carol, made["id"], "assets/catalog-asset-b.bin") == data_b,
        timeout=25, description="Carol downloads file B from Bob")
    check(True, "independent peer reshared verified collection blocks")

    # Unpin + prune now evicts the unpinned cached collection content.
    # Remove Carol from Bob's contacts just before pruning so this eviction
    # notice is intentionally not delivered, leaving Carol with a stale
    # provider hint as if Bob had crashed or the notice were lost; re-add the
    # contact immediately afterwards.
    check(bob.post("/api/contacts/remove", {"pk": carol_pk}).get("ok") is True,
          "Bob temporarily drops Carol contact before prune")
    unpin_resp = bob.post(f"/api/catalog/collections/{made['id']}/pin",
                          {"pinned": False})
    check(unpin_resp["ok"] and unpin_resp["pinned"] is False,
          "Bob unpins cached collection")
    prune_resp = bob.post("/api/cache/prune", {})
    check(prune_resp["ok"] and prune_resp["removed"] >= 1 and
          prune_resp["freed_bytes"] >= 1500 * 1024,
          "cache prune evicts unpinned catalog collection")
    bob_coll = bob.get(f"/api/catalog/collections/{made['id']}")
    check(bob_coll["blocks_present"] == 0,
          "pruned collection content removed from cache")
    check(bob.post("/api/contacts", {"pk": carol_pk, "name": "Catalog-Carol"}).get("ok") is True,
          "Bob restores Carol contact after prune")
    bob.post("/api/settings", {"cache_quota_mb": 0})

    # Stale provider failover: Bob is still advertised in Carol's hints after
    # its content was pruned (the drop_blocks notice was missed while Bob did
    # not have Carol as a contact). Bring the author back; one requested block
    # is assigned to stale Bob, fails with block_unavailable, and Carol retries
    # the author.
    alice.start()
    alice.wait_healthy()
    carol.connect_contact_addr(alice_pk, "127.0.0.1", alice.listen_port)
    alice.connect_contact_addr(carol_pk, "127.0.0.1", carol.listen_port)
    alice.wait_peers(1, timeout=30)
    carol.wait_peers(1, timeout=30)
    time.sleep(1.0)
    fetch_a = carol.post(f"/api/catalog/collections/{made['id']}/fetch", {
        "files": ["assets/catalog-asset-a.bin"],
    })
    check(fetch_a["ok"] and fetch_a["requested_blocks"] == 2 and
          fetch_a["wanted_blocks"] == 3 and
          alice_pk in fetch_a["providers_used"] and
          bob_pk in fetch_a["providers_used"],
          "multi-source schedule assigns one block to stale provider Bob")
    wait_until(
        lambda: fetch_file_bytes(carol, made["id"], "assets/catalog-asset-a.bin") == data_a,
        timeout=25, description="Carol retries stale provider and finishes file A")
    check(True, "block_unavailable triggers failover to another provider")

    # Timeout-based retry: Bob's hints include Carol and Alice; suspend Carol so
    # her assigned block never replies, then Bob should retry Alice after ~5s.
    alice.connect_contact_addr(bob_pk, "127.0.0.1", bob.listen_port)
    bob.connect_contact_addr(alice_pk, "127.0.0.1", alice.listen_port)
    bob.wait_peers(2, timeout=30)
    time.sleep(1.0)
    bob_coll = bob.get(f"/api/catalog/collections/{made['id']}")
    check(bob_coll["blocks_present"] == 0, "Bob starts timeout test with no cached blocks")
    os.kill(carol.proc.pid, signal.SIGSTOP)
    try:
        fetch_timeout = bob.post(f"/api/catalog/collections/{made['id']}/fetch", {
            "files": ["assets/catalog-asset-a.bin"],
        })
        check(fetch_timeout["ok"] and fetch_timeout["requested_blocks"] == 3 and
              alice_pk in fetch_timeout["providers_used"] and
              carol_pk in fetch_timeout["providers_used"],
              "timeout schedule assigns a block to suspended provider Carol")
        wait_until(
            lambda: fetch_file_bytes(bob, made["id"], "assets/catalog-asset-a.bin") == data_a,
            timeout=30,
            description="Bob retries timed-out block from Alice")
        check(True, "silent provider timeout triggers background retry and completion")
        status = bob.get("/api/catalog/content/status")
        check(status["ok"] and status["pending_blocks"] == 0 and
              status["retries"] >= 1 and status["blocks_received"] >= 1 and
              status["provider_hints"] >= 1,
              "content diagnostics report retry and transfer counters")
    finally:
        os.kill(carol.proc.pid, signal.SIGCONT)

    # All three peers are connected again here; verify progressive streaming
    # of an incomplete catalog file over HTTP range requests, fetching only
    # the blocks needed for playback/seeking.
    bob.connect_contact_addr(alice_pk, "127.0.0.1", alice.listen_port)
    alice.connect_contact_addr(bob_pk, "127.0.0.1", bob.listen_port)
    bob.wait_peers(2, timeout=30)
    alice.wait_peers(2, timeout=30)

    # Progressive streaming: an incomplete catalog file is served over HTTP
    # range requests, fetching only the blocks needed for playback/seeking.
    stream_data = bytes((i * 29 + 11) % 256 for i in range(2 * 1024 * 1024))
    stream_asset = cluster.root / "stream-video.bin"
    stream_asset.write_bytes(stream_data)
    stream_col = alice.post("/api/catalog/collections/local", {
        "title": "Progressive Stream Collection",
        "files": [{
            "path": str(stream_asset),
            "collection_path": "media/stream-video.bin",
            "mime": "video/mp4",
            "kind": "video",
        }],
    })
    check(stream_col["ok"] and stream_col["block_count"] == 8,
          "Alice creates an 8-block streamable video collection")
    alice.post("/api/catalog/posts", {
        "text": "streamable video post",
        "media": [{
            "collection": stream_col["id"],
            "path": "media/stream-video.bin",
            "name": "stream-video.bin",
            "size": len(stream_data),
            "mime": "video/mp4",
            "kind": "video",
        }],
    })
    wait_until(lambda: any(e.get("text") == "streamable video post"
                           for e in bob.get("/api/catalog/feed")["entries"]),
               timeout=25, description="Bob syncs streamable video post")
    wait_until(
        lambda: (lambda d: d.get("blocks_known") and d.get("block_count") == 8)(
            bob.get(f"/api/catalog/collections/{stream_col['id']}")),
        timeout=25, description="Bob syncs streamable collection block index")
    check(bob.get(f"/api/catalog/collections/{stream_col['id']}")["blocks_present"] == 0,
          "streamable collection has no blocks before playback")

    def fetch_stream_range(node: PeerNode, coll_id: str, path: str, rng: str):
        url = node.base_url + f"/api/catalog/collections/{coll_id}/files/{path}"
        req = urllib.request.Request(url, headers={"Range": rng})
        with urllib.request.urlopen(req, timeout=25) as resp:
            return resp.status, dict(resp.headers), resp.read()

    st_status, st_headers, st_prefix = fetch_stream_range(
        bob, stream_col["id"], "media/stream-video.bin", "bytes=0-65535")
    check(st_status == 206 and len(st_prefix) == 65536 and
          st_prefix == stream_data[:65536] and
          st_headers.get("Content-Range") ==
          f"bytes 0-65535/{len(stream_data)}",
          "HTTP range streaming serves initial video bytes before full download")
    after_prefix = bob.get(f"/api/catalog/collections/{stream_col['id']}")
    check(0 < after_prefix["blocks_present"] < 8,
          "progressive playback fetched only the initial mirrored blocks")
    seek_start = 1900000
    st_status, st_headers, st_seek = fetch_stream_range(
        bob, stream_col["id"], "media/stream-video.bin",
        f"bytes={seek_start}-{seek_start + 4095}")
    check(st_status == 206 and st_seek ==
          stream_data[seek_start:seek_start + 4096] and
          st_headers.get("Content-Range") ==
          f"bytes {seek_start}-{seek_start + 4095}/{len(stream_data)}",
          "seeking requests and streams the target block range")
    after_seek = bob.get(f"/api/catalog/collections/{stream_col['id']}")
    check(after_seek["blocks_present"] > after_prefix["blocks_present"],
          "seek fetched the corresponding later block on demand")

    # Catalog profile remains a signed feed entry; reactions are post activity.
    profile = alice.post("/api/catalog/profile", {"name": "Alice Catalog"})
    check(profile["ok"] and profile["kind"] == "profile" and
          profile.get("pending") is True, "Alice queues signed catalog profile entry")
    reaction = bob.post("/api/catalog/reactions", {
        "post_id": media_post["id"], "reaction": "❤️", "remove": False,
    })
    check(reaction["ok"] and reaction["kind"] == "reaction" and
          not reaction.get("pending"), "Bob publishes a signed reaction activity")

    def catalog_has(node, kind, author, needle):
        feed = node.get("/api/catalog/feed?limit=100")
        for e in feed.get("entries", []):
            if e.get("kind") == kind and e.get("author") == author and                needle in str(e.get("extra", "")):
                return True
        return False

    wait_until(lambda: catalog_has(bob, "profile", alice_pk, "Alice Catalog"),
               timeout=15, description="Bob syncs catalog profile entry")
    wait_post_activity(alice, media_post["id"],
                       lambda r: r.get("kind") == "reaction" and
                       r.get("author") == bob_pk and
                       entry_extra(r).get("reaction") == "❤️",
                       timeout=15, description="Alice syncs Bob reaction activity")
    check(not catalog_has(alice, "reaction", bob_pk, media_post["id"]),
          "reaction is not synced as a catalog feed entry")
    check(True, "catalog profile entry and post-scoped reaction sync")


def scenario_worker_pool(cluster: Cluster) -> None:
    print("[scenario: worker_pool] signed worker directory, cert enrollment, placement", flush=True)
    node = cluster.add_node("Worker-Primary", role="primary",
                            extra_args=["--no-lan-discovery"])
    node.start()
    node_pk = node.identity_pk()
    pk1, _ = device_key_info(secrets.token_bytes(32))
    pk2, _ = device_key_info(secrets.token_bytes(32))

    empty_dir = node.get("/api/workers/directory")["directory"]
    check(empty_dir["type"] == "worker_directory" and
          empty_dir["identity"] == node_pk and
          empty_dir["workers"] == [] and len(empty_dir["sig"]) == 128,
          "primary serves signed empty worker directory")

    w1 = node.post("/api/workers", {
        "id": "worker-a",
        "device_pk": pk1,
        "endpoints": ["tcp://10.0.0.10:6881"],
        "roles": "content",
        "host": "host-a", "provider": "prov-a", "asn": "asn-a", "region": "eu",
        "weight": 2.0, "capacity_bytes": 1000000000,
    })
    check(w1["ok"] and w1["epoch"] == 2 and
          w1["worker"]["device_cert"].startswith("peeria-device-cert-v1.") and
          len(w1["directory_hash"]) == 64,
          "primary issues restricted content-worker certificate and signs directory")
    w2 = node.post("/api/workers", {
        "id": "worker-b",
        "device_pk": pk2,
        "endpoints": ["tcp://10.0.0.20:6881", "quic://10.0.0.20:6882"],
        "roles": "content,catalog",
        "host": "host-b", "provider": "prov-b", "asn": "asn-b", "region": "us",
        "weight": 1.0,
    })
    check(w2["ok"] and w2["epoch"] == 3,
          "second worker enrollment bumps directory epoch")

    status = node.get("/api/workers")
    check(len(status["workers"]) == 2 and status["epoch"] == 3 and
          len(status["directory_hash"]) == 64,
          "worker status lists enrolled workers and directory hash")
    directory = node.get("/api/workers/directory")["directory"]
    check(directory["epoch"] == 3 and len(directory["workers"]) == 2 and
          directory["hash"] == status["directory_hash"] and
          any(w["id"] == "worker-a" and w["status"] == "online"
              for w in directory["workers"]),
          "signed directory includes enrolled workers")

    collection = "ab" * 32
    placement = node.get(
        f"/api/catalog/collections/{collection}/placement?replicas=2")
    check(placement["ok"] and len(placement["replicas"]) == 2 and
          placement["replicas"][0]["failure_domain"] !=
          placement["replicas"][1]["failure_domain"],
          "placement selects replicas across distinct failure domains")
    check({r["worker"] for r in placement["replicas"]} == {"worker-a", "worker-b"},
          "placement uses both enrolled workers")

    # Persistence across restart.
    node.restart()
    node.wait_healthy()
    after = node.get("/api/workers")
    check(after["epoch"] == 3 and len(after["workers"]) == 2 and
          after["directory_hash"] == status["directory_hash"],
          "worker directory and epoch persist across restart")

    removed = node.post("/api/workers/remove", {"id": "worker-b"})
    check(removed["ok"] and removed["epoch"] == 4,
          "removing worker bumps directory epoch")
    status = node.get("/api/workers")
    check(len(status["workers"]) == 1 and
          status["workers"][0]["id"] == "worker-a",
          "removed worker absent from directory")
    placement = node.get(
        f"/api/catalog/collections/{collection}/placement?replicas=2")
    check(len(placement["replicas"]) == 1 and
          placement["replicas"][0]["worker"] == "worker-a",
          "placement shrinks to remaining workers")
    expect_api_error(node, "POST", "/api/workers/remove", {"id": "nope"},
                     404, "removing unknown worker rejected")
    plan = node.get(
        "/api/workers/autoscale-plan?collections_per_worker=2&min_workers=1&max_workers=4")
    check(plan["ok"] and plan["collections"] == 0 and
          plan["desired_workers"] == 1 and
          plan["current_workers"] == 1 and plan["action"] == "none",
          "autoscale plan computes desired workers from catalog collection count")
    expect_api_error(node, "GET",
                     "/api/workers/autoscale-plan?collections_per_worker=0",
                     None, 400, "invalid autoscale plan parameters rejected")


def scenario_catalog_pex(cluster: Cluster) -> None:
    print("[scenario: catalog_pex] provider relay and auto-connect through a hub", flush=True)
    alice = cluster.add_node("Pex-Alice", role="hub",
                             extra_args=["--no-lan-discovery"])
    bob = cluster.add_node("Pex-Bob", role="seed",
                           extra_args=["--no-lan-discovery"])
    carol = cluster.add_node("Pex-Carol", role="follower",
                             extra_args=["--no-lan-discovery"])
    cluster.start_all()
    alice_pk = alice.identity_pk()
    bob_pk = bob.identity_pk()
    carol_pk = carol.identity_pk()
    alice.connect_mutual(bob)
    alice.connect_mutual(carol)
    for node, other, other_pk in [
        (bob, alice, alice_pk), (alice, bob, bob_pk),
        (carol, alice, alice_pk), (alice, carol, carol_pk),
    ]:
        node.connect_contact_addr(other_pk, "127.0.0.1", other.listen_port)
    alice.wait_peers(2, timeout=30)
    bob.wait_peers(1, timeout=30)
    carol.wait_peers(1, timeout=30)

    asset = cluster.root / "pex-asset.bin"
    data = bytes((i * 11 + 3) % 256 for i in range(500 * 1024))
    asset.write_bytes(data)
    made = alice.post("/api/catalog/collections/local", {
        "title": "PEX Collection",
        "files": [{
            "path": str(asset),
            "collection_path": "media/pex-asset.bin",
            "mime": "application/octet-stream",
            "kind": "file",
        }],
    })
    check(made["ok"] and made["block_count"] == 2,
          "hub creates two-block collection")
    alice.post("/api/catalog/posts", {
        "text": "pex media post",
        "media": [{
            "collection": made["id"], "path": "media/pex-asset.bin",
            "name": "pex-asset.bin", "size": len(data),
            "mime": "application/octet-stream", "kind": "file",
        }],
    })

    def wait_collection(node):
        def ready():
            d = node.get(f"/api/catalog/collections/{made['id']}")
            return d if d.get("blocks_known") and d.get("block_count") == 2 else None
        return wait_until(ready, timeout=25, description="collection sync")

    wait_collection(bob)
    wait_collection(carol)

    bob_fetch = bob.post(f"/api/catalog/collections/{made['id']}/fetch", {})
    check(bob_fetch["ok"] and bob_fetch["requested_blocks"] == 2,
          "Bob fetches collection from hub")

    def get_file(node):
        url = node.base_url + f"/api/catalog/collections/{made['id']}/files/media/pex-asset.bin"
        try:
            with urllib.request.urlopen(url, timeout=5) as resp:
                return resp.read()
        except urllib.error.HTTPError:
            return None

    wait_until(lambda: get_file(bob) == data, timeout=25,
               description="Bob downloads collection")
    check(bob.get(f"/api/catalog/collections/{made['id']}")["blocks_present"] == 2,
          "Bob caches both blocks")

    # Bob's HaveBlocks reaches hub Alice, which relays provider hints (with
    # Bob's endpoint) to Carol. Bob and Carol are not contacts/connected.
    wait_until(lambda: carol.get("/api/catalog/content/status")["provider_hints"] >= 1,
               timeout=15, description="Carol receives relayed provider hints")
    check(carol.get("/api/catalog/content/status")["provider_hint_collections"] >= 1,
          "Carol stores relayed provider endpoint hint")

    alice.stop()
    carol_fetch = carol.post(f"/api/catalog/collections/{made['id']}/fetch", {})
    check(carol_fetch["ok"] and carol_fetch["requested_blocks"] == 2 and
          bob_pk in carol_fetch["providers_used"],
          f"Carol schedules relayed provider Bob and auto-connects: {carol_fetch}")
    wait_until(lambda: get_file(carol) == data, timeout=25,
               description="Carol downloads via relayed provider Bob")
    check(True, "provider PEX + auto-connect works after hub goes offline")
    check(bob.get("/api/catalog/content/status")["blocks_served"] >= 2,
          "Bob serves blocks to Carol over the new connection")


SCENARIOS = {
    "smoke": scenario_smoke,
    "social": scenario_social,
    "offline": scenario_offline,
    "device": scenario_device,
    "sync": scenario_sync,
    "endorse": scenario_endorse,
    "catalog_sync": scenario_catalog_sync,
    "worker_pool": scenario_worker_pool,
    "catalog_pex": scenario_catalog_pex,
    "companion": scenario_companion,
    "mirror": scenario_mirror,
    "mailbox": scenario_mailbox,
    "hardening": scenario_hardening,
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--p2ppd", required=True, help="path to p2ppd binary")
    parser.add_argument("--scenario", default="all",
                        choices=["all", *SCENARIOS.keys()],
                        help="which scenario to run (default: all)")
    parser.add_argument("--sshd-bin", default=os.environ.get("PEERIA_SSHD_BIN", ""),
                        help="sshd binary for the companion scenario")
    parser.add_argument("--keep", action="store_true",
                        help="keep temporary workspace and logs")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()

    sshd_bin = args.sshd_bin or find_executable("sshd", [
        "/usr/sbin/sshd", "/usr/local/sbin/sshd", "/sbin/sshd"])
    names = list(SCENARIOS) if args.scenario == "all" else [args.scenario]
    ssh_scenarios = ("companion", "mirror", "mailbox", "hardening")
    if args.scenario == "all":
        if sshd_bin:
            base = [n for n in names if n not in ssh_scenarios]
            names = base + list(ssh_scenarios)
        else:
            print("skipping companion/mirror/mailbox/hardening scenarios: sshd not found "
                  "(install openssh-server or pass --sshd-bin)", flush=True)
            names = [n for n in names if n not in ssh_scenarios]

    for name in names:
        if name in ssh_scenarios and not sshd_bin:
            raise PeerError("sshd not found; install openssh-server or pass --sshd-bin")
        cluster = Cluster(args.p2ppd, keep=args.keep, verbose=args.verbose)
        try:
            if name == "companion":
                scenario_companion(cluster, sshd_bin)
            elif name == "mirror":
                scenario_mirror(cluster, sshd_bin)
            elif name == "mailbox":
                scenario_mailbox(cluster, sshd_bin)
            elif name == "hardening":
                scenario_hardening(cluster, sshd_bin)
            else:
                SCENARIOS[name](cluster)
        except Exception:
            print(f"\nFAILED scenario '{name}' (workspace: {cluster.root})", file=sys.stderr)
            for node in cluster.nodes:
                print(f"\n--- {node.name} ({node.role}) log tail ---", file=sys.stderr)
                print(node.log_tail(80), file=sys.stderr)
            raise
        finally:
            cluster.stop_all()
            cluster.cleanup()
        print(f"scenario '{name}' passed\n", flush=True)
    print(f"multi_peer: {len(names)} scenario(s) passed", flush=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"multi_peer error: {exc}", file=sys.stderr)
        sys.exit(1)
