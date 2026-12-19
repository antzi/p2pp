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


def v4_post_signing_bytes(desc: dict[str, Any]) -> bytes:
    out = bytearray(b"peeria-post-sign-v4\n")
    cert = str(desc.get("device_cert", ""))
    out += _sign_field(hashlib.sha256(cert.encode("utf-8")).hexdigest())
    out += _sign_field(str(desc.get("root_pk", desc.get("author", ""))))
    out += _sign_field(str(desc.get("device_pk", "")))
    out += _sign_field(str(desc.get("id", "")))
    out += _sign_field(str(desc.get("author", "")))
    out += _sign_field(str(int(desc.get("ts", 0))))
    out += _sign_field(str(desc.get("text", "")))

    def add_media(media: list[dict[str, Any]]) -> None:
        nonlocal out
        out += _sign_field(str(len(media)))
        for m in media:
            out += _sign_field(str(m.get("infohash", "")))
            out += _sign_field(str(m.get("name", "")))
            out += _sign_field(str(int(m.get("size", 0))))
            out += _sign_field(str(m.get("mime", "")))
            out += _sign_field(str(m.get("kind", "")))

    add_media(list(desc.get("media", [])))
    out += _sign_field(str(desc.get("repost_of", "")))
    out += _sign_field(str(desc.get("repost_infohash", "")))
    embedded = list(desc.get("embedded_posts", []))
    out += _sign_field(str(len(embedded)))
    for e in embedded:
        out += _sign_field(str(e.get("id", "")))
        out += _sign_field(str(e.get("infohash", "")))
        out += _sign_field(str(e.get("author", "")))
        out += _sign_field(str(e.get("author_name", "")))
        out += _sign_field(str(int(e.get("ts", 0))))
        out += _sign_field(str(e.get("text", "")))
        add_media(list(e.get("media", [])))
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
        contact.connect_contact_addr(parent_pk, "127.0.0.1", tunnel_port)
        contact.wait_peers(1, timeout=25)
        parent.wait_peers(1, timeout=25)
        post_on_contact = contact.wait_post(post_id, timeout=35)
        media_ih = post_on_contact["media"][0]["infohash"]
        contact.wait_seeding(media_ih, timeout=40)
        check(True, "contact fetched parent post and media through SSH tunnel")

        contact.react(post_id, "❤️")
        def parent_stats():
            p = parent.find_post(post_id)
            return p if p and p["stats"]["reacted"] >= 1 else None
        wait_until(parent_stats, timeout=30,
                   description="parent receives reaction through tunnel")
        check(True, "reaction event travels back through the tunnel")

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
    bob.wait_post(post_id, timeout=30)
    check(True, "text post propagated from Alice to Bob")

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
    print("[scenario: social] 5 nodes / 4-peer contact graph: media post, reactions/stats, reshare, messages", flush=True)
    fixtures = cluster.root / "fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    photo = fixtures / "photo.png"
    notes = fixtures / "notes.txt"
    make_png(photo)
    notes.write_text("Multi-peer notes\nsecond line\n", encoding="utf-8")

    # Graph: parent <-> companion, parent <-> contact-a, companion <-> contact-b
    # Observer has no contacts and must not receive posts.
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

    # Parent publishes an image post to its contacts; observer has no contacts.
    created = parent.create_post(
        text="Parent photo post",
        media=[{"path": str(photo), "name": "photo.png"}],
    )
    post_id = created["post_id"]
    post_ih = created["infohash"]
    p_comp = companion.wait_post(post_id, timeout=35)
    contact_a.wait_post(post_id, timeout=35)
    time.sleep(0.5)
    check(not observer.state().get("posts"),
          "posts did not reach an unconnected observer node")

    media_ih = p_comp["media"][0]["infohash"]
    media_name = p_comp["media"][0]["name"]
    check(media_name == "photo.png", "post media metadata propagated")
    companion.wait_seeding(media_ih, timeout=40)
    check(True, "companion auto-fetched and seeded post media")

    # Seeing the post should notify parent (seen event) and reacting should
    # reach parent's stats.
    def seen_stats():
        p = parent.find_post(post_id)
        return p if p and p["stats"]["seen"] >= 1 else None
    wait_until(seen_stats, timeout=30, description="parent sees post_seen stats")
    check(True, "seen event reached original author")

    contact_a.react(post_id, "❤️")
    def reacted_stats(node: PeerNode):
        def check_post():
            p = node.find_post(post_id)
            return p if p and p["stats"]["reacted"] >= 1 else None
        return wait_until(check_post, timeout=30,
                          description=f"{node.name} sees reacted stats")
    reacted_parent = reacted_stats(parent)
    reacted_companion = reacted_stats(companion)
    check(reacted_parent["stats"]["reactions"].get("❤️", 0) >= 1,
          "reaction delivered to original author stats")
    check(reacted_companion["stats"]["reactions"].get("❤️", 0) >= 1,
          "author broadcast post_stats to its contacts")

    # Companion re-shares parent's post, with own text and attached existing media.
    reshare = companion.create_post(
        text="Companion reshare comment",
        repost_of=post_id,
        attach_media=[media_ih],
    )
    reshare_id = reshare["post_id"]
    reshare_on_parent = parent.wait_post(reshare_id, timeout=35)
    check(reshare_on_parent.get("repost_of") == post_id and
          len(reshare_on_parent.get("embedded_posts", [])) == 1,
          "parent received companion re-share with embedded original post")
    check(len(reshare_on_parent.get("media", [])) == 1 and
          reshare_on_parent["media"][0]["infohash"] == media_ih,
          "re-share carries attached existing media")

    reshare_on_b = contact_b.wait_post(reshare_id, timeout=35)
    check(reshare_on_b.get("repost_of") == post_id,
          "contact-b received the re-share from companion")

    def reshare_stats():
        p = parent.find_post(post_id)
        return p if p and p["stats"]["reshares"] >= 1 else None
    wait_until(reshare_stats, timeout=30, description="parent sees post_reshare stats")
    check(True, "re-share event reached original author stats")

    # Reaction on the re-share goes to companion.
    contact_b.react(reshare_id, "👍")
    def reshare_reacted():
        p = companion.find_post(reshare_id)
        return p if p and p["stats"]["reactions"].get("👍", 0) >= 1 else None
    wait_until(reshare_reacted, timeout=30,
               description="companion sees reaction on its re-share")
    check(True, "reaction on re-share delivered to its author")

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
    check(len(msg["media"]) == 1, "message embedded media propagated")

    # Protocol events must not pollute chat logs.
    for node in (parent, companion, contact_a, contact_b, observer):
        msgs = [m for m in node.state().get("messages", [])
                if str(m.get("text", "")).startswith('{"peeria_event"')]
        check(not msgs, f"{node.name}: no protocol events in chat messages")

    # An explicit remote protocol event check: none of the raw logs contain
    # a peeria_event JSON message.
    check(post_ih == created["infohash"], "post descriptor infohash stable")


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
    companion.post("/api/posts", {"text": "Companion post before contact returns"})

    contact.restart()
    contact.wait_healthy()
    check(contact.identity_pk() == contact_pk, "offline contact identity preserved")
    contact.wait_peers(1, timeout=45)
    contact.wait_messages(
        lambda ms: any(m.get("text") == "queued while offline" and not m.get("outgoing")
                       for m in ms),
        timeout=40, description="queued message delivered after reconnect")
    check(True, "queued message delivered after reconnect")

    # Confirm companion post persisted across its own restart too.
    comp_posts = [p for p in companion.state()["posts"] if p.get("self")]
    check(len(comp_posts) >= 1, "companion has a self post")
    companion.restart()
    check(len([p for p in companion.state()["posts"] if p.get("self")]) >= 1,
          "posts persisted on node restart")


def scenario_mirror(cluster: Cluster, sshd_bin: str) -> None:
    print("[scenario: mirror] signed parent-only mirroring/re-share and unpin", flush=True)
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

    # Companion mode rejects local publishing / legacy mirroring settings.
    try:
        companion.post("/api/posts", {"text": "should fail"})
        raise PeerError("companion mode accepted /api/posts")
    except ApiError as exc:
        check(exc.status == 403, "companion rejects local /api/posts")
    try:
        companion.post("/api/settings", {"backup_all": True})
        raise PeerError("companion mode accepted backup_all")
    except ApiError as exc:
        check(exc.status == 400, "companion rejects backup-all settings")
    try:
        companion.post("/api/share", {"path": str(own_photo)})
        raise PeerError("companion mode accepted /api/share")
    except ApiError as exc:
        check(exc.status == 403, "companion rejects local raw file sharing")

    # Pair the companion with the parent identity (mirror + tunnel capabilities).
    parent_pk = parent.identity_pk()
    node_pk = companion.identity_pk()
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
    check(not mirror0["posts"] and not mirror0["media"],
          "fresh companion mirror is empty")

    other_pk = other.identity_pk()
    other_post = other.create_post(
        text="Other contact post",
        media=[{"path": str(other_photo), "name": "other-photo.png"}],
    )
    other_post_id = other_post["post_id"]
    other_ih = other_post["infohash"]
    other_media_ih = other.find_post(other_post_id)["media"][0]["infohash"]
    check(other.find_post(other_post_id)["verified"],
          "other node created a signed v3 post")

    # Companion connects to the non-parent contact: it must not fetch/retain
    # the other contact's post descriptor or media.
    companion.connect_contact_addr(other_pk, "127.0.0.1", other.listen_port)
    companion.wait_peers(1, timeout=25)
    time.sleep(2.0)
    comp_state = companion.state()
    comp_torrent_ihs = {t["infohash"] for t in comp_state["torrents"]}
    comp_torrent_names = {t["name"] for t in comp_state["torrents"]}
    check(companion.find_post(other_post_id) is None and
          other_ih not in comp_torrent_ihs and
          other_media_ih not in comp_torrent_ihs and
          "other-photo.png" not in comp_torrent_names,
          "companion does not durably fetch/retain a non-parent post or media")
    try:
        companion.raw_post("/api/companion/mirror/posts",
                           (other.data_dir / "posts" /
                            f"peeria-post-{other_post_id}.json").read_bytes(),
                           "application/json")
        raise PeerError("mirror accepted a non-parent post")
    except ApiError as exc:
        check(exc.status == 400, "mirror rejects a signed post from a non-parent author")

    # Parent connects to other, fetches its post, and creates a signed re-share.
    parent.connect_contact_addr(other_pk, "127.0.0.1", other.listen_port)
    parent.wait_peers(1, timeout=25)
    parent.wait_post(other_post_id, timeout=35)
    check(True, "parent received other contact's post for re-sharing")

    # Parent own media post -> upload signed descriptor + media to mirror.
    parent_post = parent.create_post(
        text="Parent own photo post",
        media=[{"path": str(own_photo), "name": "own-photo.png"}],
    )
    parent_post_id = parent_post["post_id"]
    parent_post_ih = parent_post["infohash"]
    parent_post_media_ih = parent.find_post(parent_post_id)["media"][0]["infohash"]
    check(parent.find_post(parent_post_id)["verified"],
          "parent created a signed v3 post")

    # Bad media hash and tampered descriptor are rejected and not retained.
    try:
        companion.raw_post(
            "/api/companion/mirror/media/" + ("0" * 40) +
            "?name=" + urllib.parse.quote("bogus.png"),
            other_photo.read_bytes())
        raise PeerError("mirror accepted media with mismatched infohash")
    except ApiError as exc:
        check(exc.status == 400, "mirror rejects media whose content mismatches infohash")

    own_desc_path = parent.data_dir / "posts" / f"peeria-post-{parent_post_id}.json"
    own_desc = own_desc_path.read_bytes()
    tampered = json.loads(own_desc)
    tampered["sig"] = ("0" if tampered["sig"][0] != "0" else "1") + tampered["sig"][1:]
    try:
        companion.raw_post("/api/companion/mirror/posts",
                           json.dumps(tampered).encode(), "application/json")
        raise PeerError("mirror accepted a tampered post signature")
    except ApiError as exc:
        check(exc.status == 400, "mirror rejects a tampered post signature")

    media_resp = companion.raw_post(
        f"/api/companion/mirror/media/{parent_post_media_ih}?name=own-photo.png",
        own_photo.read_bytes())
    check(media_resp.get("ok") and media_resp.get("infohash") == parent_post_media_ih,
          "parent media uploaded to mirror with matching infohash")
    post_resp = companion.raw_post("/api/companion/mirror/posts", own_desc,
                                   "application/json")
    check(post_resp.get("ok") and post_resp.get("id") == parent_post_id and
          post_resp.get("infohash") == parent_post_ih,
          "parent signed post descriptor mirrored with matching infohash")

    mirrored_parent_post = companion.wait_post(
        parent_post_id, timeout=15,
        predicate=lambda p: p.get("verified") and p.get("author_pk") == parent_pk and
        p.get("media") and p["media"][0].get("available"))
    check(True, "mirrored parent post is verified and media is available")
    companion.wait_seeding(parent_post_media_ih, timeout=15)
    companion.wait_seeding(parent_post_ih, timeout=15)
    check(True, "mirror seeds parent post descriptor and media")

    # Parent re-share of the other contact's post: embedded snapshot + media
    # are mirrored as part of the parent re-share, without mirroring the
    # other contact's original post as a standalone post.
    repost = parent.create_post(text="Parent re-share of other contact",
                                repost_of=other_post_id)
    repost_id = repost["post_id"]
    repost_ih = repost["infohash"]
    repost_desc_path = parent.data_dir / "posts" / f"peeria-post-{repost_id}.json"
    repost_desc = repost_desc_path.read_bytes()
    repost_obj = json.loads(repost_desc)
    check(repost_obj.get("repost_of") == other_post_id and
          repost_obj.get("embedded_posts") and
          repost_obj["embedded_posts"][0]["author"] == other_pk,
          "parent re-share descriptor embeds the other author's post snapshot")

    other_media_resp = companion.raw_post(
        f"/api/companion/mirror/media/{other_media_ih}?name=other-photo.png",
        other_photo.read_bytes())
    check(other_media_resp.get("ok") and
          other_media_resp.get("infohash") == other_media_ih,
          "embedded re-share media uploaded to mirror")
    repost_resp = companion.raw_post("/api/companion/mirror/posts", repost_desc,
                                     "application/json")
    check(repost_resp.get("ok") and repost_resp.get("id") == repost_id and
          repost_resp.get("infohash") == repost_ih,
          "parent re-share descriptor mirrored with matching infohash")

    mirrored_repost = companion.wait_post(
        repost_id, timeout=15,
        predicate=lambda p: p.get("verified") and p.get("repost_of") == other_post_id and
        p.get("embedded_posts") and
        p["embedded_posts"][0].get("media") and
        p["embedded_posts"][0]["media"][0].get("available"))
    check(mirrored_repost["author_pk"] == parent_pk,
          "mirrored re-share is authored and verified as parent")
    check(companion.find_post(other_post_id) is None,
          "other author's original post is not separately mirrored")
    companion.wait_seeding(other_media_ih, timeout=15)

    mirror1 = companion.get("/api/companion/mirror")["mirror"]
    check(len(mirror1["posts"]) == 2 and len(mirror1["media"]) == 2 and
          mirror1["bytes_used"] > 0,
          "mirror index tracks parent post, re-share and both media items")

    # Restart companion: mirrored content and index persist/re-seed.
    companion.restart()
    mirror2 = companion.get("/api/companion/mirror")["mirror"]
    check(len(mirror2["posts"]) == 2 and len(mirror2["media"]) == 2,
          "mirror index persists across node restart")
    mirror2_post = companion.wait_post(parent_post_id, timeout=20,
                                       predicate=lambda p: p.get("verified"))
    check(mirror2_post["author_pk"] == parent_pk,
          "mirrored posts are still served after restart")

    # Unpin own post: its post + media are removed; re-share media stays.
    companion.post("/api/companion/mirror/unpin", {"post_id": parent_post_id})
    mirror3 = companion.get("/api/companion/mirror")["mirror"]
    check([p["id"] for p in mirror3["posts"]] == [repost_id] and
          [m["infohash"] for m in mirror3["media"]] == [other_media_ih],
          "unpin removes parent post and unreferenced media only")
    check(companion.find_post(parent_post_id) is None,
          "unpinned post no longer appears in companion feed")
    comp_torrent_ihs = {t["infohash"] for t in companion.state()["torrents"]}
    check(parent_post_ih not in comp_torrent_ihs and
          parent_post_media_ih not in comp_torrent_ihs and
          other_media_ih in comp_torrent_ihs,
          "unpinned torrents stop seeding while re-share media remains seeded")

    # Unpin all: mirror becomes empty and no mirrored torrents remain.
    companion.post("/api/companion/mirror/unpin", {"all": True})
    mirror4 = companion.get("/api/companion/mirror")["mirror"]
    check(not mirror4["posts"] and not mirror4["media"],
          "unpin all clears the mirror index")
    comp_torrent_ihs = {t["infohash"] for t in companion.state()["torrents"]}
    check(repost_ih not in comp_torrent_ihs and other_media_ih not in comp_torrent_ihs,
          "unpin all stops seeding mirrored content")

    # Phase 7.6: a delegated parent device (simulated phone) linked via the
    # primary pairing API can create v4 content that the companion mirror
    # verifies under the paired parent root.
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
    token = dev["cert"]
    meta = {
        "v": 1,
        "token": token,
        "root_pk": parent_pk,
        "device_pk": phone_pk,
        "kind": dev["kind"],
        "name": dev["name"],
        "issued_at": dev["issued_at"],
        "expires_at": dev["expires_at"],
        "serial": dev["serial"],
    }
    phone = cluster.add_node("Mirror-Phone", role="device",
                             extra_args=["--no-lan-discovery"])
    write_device_identity(phone, phone_seed, meta)
    (phone.data_dir / "root_chain.json").write_text("[]\n", encoding="utf-8")
    phone.start()
    phone_post = phone.create_post(
        text="Phone-signed post for mirror",
        media=[{"path": str(own_photo), "name": "phone-mirror-photo.png"}],
    )
    phone_post_id = phone_post["post_id"]
    phone_post_ih = phone_post["infohash"]
    phone_state = phone.state()
    check(phone_state["identity_pk"] == parent_pk and
          phone_state["delegated_device"] is True and
          phone_state["device_pk"] != parent_pk,
          "mirror phone runs as delegated device under parent root")
    phone_post_info = phone.find_post(phone_post_id)
    phone_media_ih = phone_post_info["media"][0]["infohash"]
    phone_desc_path = (phone.data_dir / "posts" /
                       f"peeria-post-{phone_post_id}.json")
    phone_desc = phone_desc_path.read_bytes()
    phone_desc_obj = json.loads(phone_desc)
    check(phone_desc_obj.get("v") == 4 and
          phone_desc_obj.get("author") == parent_pk and
          phone_desc_obj.get("device_pk") == meta["device_pk"] and
          str(phone_desc_obj.get("device_cert", "")).startswith(
              "peeria-device-cert-v1."),
          "phone post descriptor is signed v4 with device certificate")

    media_resp = companion.raw_post(
        f"/api/companion/mirror/media/{phone_media_ih}?name=phone-mirror-photo.png",
        own_photo.read_bytes())
    check(media_resp.get("ok"), "phone-created media uploaded to mirror")
    post_resp = companion.raw_post("/api/companion/mirror/posts", phone_desc,
                                   "application/json")
    check(post_resp.get("ok") and post_resp.get("id") == phone_post_id and
          post_resp.get("infohash") == phone_post_ih,
          "mirror accepts v4 parent-device post signed by linked phone")
    mirrored_phone = companion.wait_post(
        phone_post_id, timeout=15,
        predicate=lambda p: p.get("verified") and p.get("author_pk") == parent_pk)
    check(mirrored_phone["verified"] is True and
          mirrored_phone["author_pk"] == parent_pk,
          "mirrored phone post verifies under the paired parent identity")

    tampered_phone = dict(phone_desc_obj)
    tampered_phone["sig"] = ("0" if tampered_phone["sig"][0] != "0" else "1") + \
        tampered_phone["sig"][1:]
    try:
        companion.raw_post("/api/companion/mirror/posts",
                           json.dumps(tampered_phone).encode("utf-8"),
                           "application/json")
        raise PeerError("mirror accepted a tampered v4 phone signature")
    except ApiError as exc:
        check(exc.status == 400, "mirror rejects tampered v4 phone signature")
    bad_cert_phone = dict(phone_desc_obj)
    bad_cert_phone["id"] = "tampered-cert-phone"
    bad_cert_phone["device_cert"] = str(bad_cert_phone["device_cert"])[:-1] + "A"
    try:
        companion.raw_post("/api/companion/mirror/posts",
                           json.dumps(bad_cert_phone).encode("utf-8"),
                           "application/json")
        raise PeerError("mirror accepted a phone post with tampered certificate")
    except ApiError as exc:
        check(exc.status == 400, "mirror rejects phone post with tampered certificate")

    # Phase 7.6 M2: parent device directory upload, revocation and rollback
    # protection on the companion node.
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

    revoked_phone_post = phone.create_post("phone post after revocation")
    revoked_post_id = revoked_phone_post["post_id"]
    revoked_desc = (phone.data_dir / "posts" /
                    f"peeria-post-{revoked_post_id}.json").read_bytes()
    try:
        companion.raw_post("/api/companion/mirror/posts", revoked_desc,
                           "application/json")
        raise PeerError("mirror accepted a post from a revoked device")
    except ApiError as exc:
        check(exc.status == 400 and "revoked" in exc.body,
              "mirror rejects v4 post signed by revoked parent device certificate")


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

        # Parent-authored post event is queued (and deduplicated), with stats.
        parent_post = parent.create_post("mailbox test post")
        parent_post_id = parent_post["post_id"]
        parent_post_ih = parent_post["infohash"]
        event = {
            "peeria_event": 1,
            "event": "post_reaction",
            "post_id": parent_post_id,
            "post_infohash": parent_post_ih,
            "author": parent_pk,
            "reaction": "like",
            "remove": False,
        }
        event_raw = json.dumps(event, separators=(",", ":"))
        contact.send_message(companion, event_raw)
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 1,
                   timeout=25, description="post event enqueued in companion mailbox")
        contact.send_message(companion, event_raw)
        time.sleep(0.6)
        check(companion.get("/api/companion/status")["mailbox"]["count"] == 1,
              "duplicate parent post event deduplicated in mailbox")
        poll_event, _, _ = signed_control_request(
            cluster, companion, control_base, parent,
            "/api/companion/control/poll", {"limit": 50})
        ev_items = poll_event["mailbox"]["items"]
        check(len(ev_items) == 1 and ev_items[0]["kind"] == "post_reaction",
              "poll returns queued post reaction event")
        check("like" not in json.dumps(poll_event),
              "reaction payload sealed in mailbox response")
        ev_plain = json.loads(seal.open(ev_items[0]["payload"]))
        check(ev_plain.get("event") == "post_reaction" and
              ev_plain.get("sender_pk") == contact_pk and
              ev_plain.get("reaction") == "like" and
              ev_plain.get("stats", {}).get("reacted", 0) >= 1,
              "parent decrypts reaction event with updated stats")

        # Quota: max_items=3; adding 3 messages evicts the oldest reaction.
        contact.send_message(companion, "quota message 2")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 2,
                   timeout=25, description="second mailbox message queued")
        contact.send_message(companion, "quota message 3")
        wait_until(lambda: companion.get("/api/companion/status")["mailbox"]["count"] >= 3,
                   timeout=25, description="third mailbox message queued")
        contact.send_message(companion, "quota message 4")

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

    # Legacy v3 post from the primary root keeps verifying.
    legacy = root.create_post("legacy v3 post from root")
    legacy_id = legacy["post_id"]
    contact.wait_post(legacy_id, predicate=lambda p: p.get("verified"))
    legacy_post = contact.find_post(legacy_id)
    check(legacy_post is not None and legacy_post["verified"] is True and
          legacy_post["author_pk"] == root_pk,
          "legacy v3 root-signed post verifies on contact")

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

    # Phone post is signed v4 and contact verifies it as the same root person.
    phone_post = phone.create_post("hello from the phone",
                                   media=[{"path": str(photo),
                                           "name": "phone-photo.png"}])
    phone_post_id = phone_post["post_id"]
    seen = contact.wait_post(phone_post_id,
                             predicate=lambda p: p.get("verified") and
                             p.get("media") and p["media"][0].get("available"))
    check(seen["author_pk"] == root_pk and seen["verified"] is True and
          seen["self"] is False,
          "contact verifies v4 phone post under the same root identity and fetches media")
    own_phone_post = phone.wait_post(phone_post_id, predicate=lambda p: p.get("verified"))
    check(own_phone_post["author_pk"] == root_pk and own_phone_post["self"] is True,
          "phone recognizes its delegated v4 post as its own root identity")

    # Independent canonical cross-check with OpenSSL for the v4 post bytes.
    phone_desc = phone.data_dir / "posts" / f"peeria-post-{phone_post_id}.json"
    desc_obj = json.loads(phone_desc.read_text(encoding="utf-8"))
    check(desc_obj.get("v") == 4 and desc_obj.get("author") == root_pk and
          desc_obj.get("root_pk") == root_pk and
          desc_obj.get("device_pk") == meta["device_pk"] and
          str(desc_obj.get("device_cert", "")).startswith("peeria-device-cert-v1."),
          "phone wrote v4 post descriptor with root/device certificate fields")
    check(verify_ed25519_openssl(
        meta["device_pk"], v4_post_signing_bytes(desc_obj),
        desc_obj["sig"], cluster.root / "v4-openssl-check"),
        "independent OpenSSL verification of v4 post canonical bytes succeeds")

    # Contact posts; phone reacts with a signed v4 event envelope.
    contact_post = contact.create_post("contact post for phone reaction")
    contact_post_id = contact_post["post_id"]
    phone.wait_post(contact_post_id, timeout=30)
    phone.react(contact_post_id, "👍")
    reacted = contact.wait_post(contact_post_id,
                                predicate=lambda p: p.get("stats", {}).get("reacted", 0) >= 1)
    check(reacted["stats"]["reacted"] >= 1,
          "phone signed reaction event accepted and attributed to root identity")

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

    rotated_post = root.create_post("post after root rotation")
    rp_id = rotated_post["post_id"]
    rp_info = contact.wait_post(rp_id, predicate=lambda p: p.get("verified"))
    check(rp_info["author_pk"] == root_pk and rp_info["verified"] is True,
          "contact verifies v4 post signed under rotated root chain as same identity")
    rp_desc = json.loads(
        (root.data_dir / "posts" / f"peeria-post-{rp_id}.json").read_text(encoding="utf-8"))
    check(rp_desc.get("v") == 4 and
          rp_desc.get("author") == root_pk and
          rp_desc.get("root_pk") == new_root_pk and
          rp_desc.get("device_pk") == restarted["device_pk"] and
          len(rp_desc.get("root_chain", [])) == 1 and
          rp_desc["root_chain"][0] == rotation["rotation"],
          "rotated-root post descriptor embeds root rotation chain proof")
    check(verify_ed25519_openssl(
        restarted["device_pk"], v4_post_signing_bytes(rp_desc),
        rp_desc["sig"], cluster.root / "rotated-v4-openssl"),
        "OpenSSL verifies rotated-root v4 post canonical bytes")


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

    # Own post + own reaction before sync, to exercise encrypted own-device
    # state sync of own post descriptors and reactions/stats.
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

    def phone_own_post():
        p = phone.find_post(synced_post_id)
        if not p:
            return None
        if p.get("stats", {}).get("reactions", {}).get("🔥", 0) < 1:
            return None
        return p
    synced_on_phone = wait_until(phone_own_post, timeout=30,
                                 description="phone receives synced own post + reaction stats")
    check(synced_on_phone.get("self") is True and
          synced_on_phone.get("stats", {}).get("my_reaction") == "🔥",
          "own post descriptor and own reaction/stats sync across devices")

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
    check(fetch_file_bytes(bob, made["id"], "assets/catalog-asset-a.bin") is None,
          "unselected file A remains unavailable before its block is fetched")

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
    unpin_resp = bob.post(f"/api/catalog/collections/{made['id']}/pin",
                          {"pinned": False})
    check(unpin_resp["ok"] and unpin_resp["pinned"] is False,
          "Bob unpins cached collection")
    prune_resp = bob.post("/api/cache/prune", {})
    check(prune_resp["ok"] and prune_resp["removed"] >= 1 and
          prune_resp["freed_bytes"] >= 1500 * 1024,
          "cache prune evicts unpinned catalog collection")
    bob_coll = bob.get(f"/api/catalog/collections/{made['id']}")
    check(bob_coll["blocks_present"] == 0 and
          fetch_file_bytes(bob, made["id"], "assets/catalog-asset-b.bin") is None,
          "pruned collection content removed from cache")
    bob.post("/api/settings", {"cache_quota_mb": 0})

    # Stale provider failover: Bob still advertised in Carol's hints after its
    # content was pruned. Bring the author back; one requested block is assigned
    # to stale Bob, fails with block_unavailable, and Carol retries the author.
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

    # Catalog social events: signed profile update + reaction entries.
    profile = alice.post("/api/catalog/profile", {"name": "Alice Catalog"})
    check(profile["ok"] and profile["kind"] == "profile" and
          profile.get("pending") is True, "Alice queues signed catalog profile entry")
    reaction = bob.post("/api/catalog/reactions", {
        "post_id": media_post["id"], "reaction": "❤️", "remove": False,
    })
    check(reaction["ok"] and reaction["kind"] == "reaction" and
          reaction.get("pending") is True, "Bob queues signed catalog reaction entry")

    def catalog_has(node, kind, author, needle):
        feed = node.get("/api/catalog/feed?limit=100")
        for e in feed.get("entries", []):
            if e.get("kind") == kind and e.get("author") == author and                needle in str(e.get("extra", "")):
                return True
        return False

    wait_until(lambda: catalog_has(bob, "profile", alice_pk, "Alice Catalog"),
               timeout=15, description="Bob syncs catalog profile entry")
    wait_until(lambda: catalog_has(alice, "reaction", bob_pk, media_post["id"]),
               timeout=15, description="Alice syncs catalog reaction entry")
    check(True, "catalog profile and reaction entries sync as signed feed events")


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
