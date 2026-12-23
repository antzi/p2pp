#!/usr/bin/env python3
"""QR contact/pairing feature integration checks.

Starts p2ppd and verifies:
- the Web UI serves the offline QR library and embeds QR/contact-card controls;
- pairing sessions return a versioned URI with a 128-bit pairing secret;
- a new device can submit/check a pairing request using only the QR
  code+secret (no admin API token), while wrong/missing secrets are rejected;
- the approved status includes the certificate, identity and P2P listen port.
"""

from __future__ import annotations

import ctypes
import ctypes.util
import json
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def device_key_info(seed: bytes) -> tuple[str, str]:
    if len(seed) != 32:
        raise SystemExit("device seed must be 32 bytes")
    name = ctypes.util.find_library("sodium") or "libsodium.so.23"
    lib = ctypes.CDLL(name)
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
        raise RuntimeError("crypto_sign_seed_keypair failed")
    xpk = (ctypes.c_ubyte * 32)()
    if lib.crypto_sign_ed25519_pk_to_curve25519(xpk, pk) != 0:
        raise RuntimeError("Ed25519->X25519 conversion failed")
    return bytes(pk).hex(), bytes(xpk).hex()


def parse_pair_uri(uri):
    assert uri.startswith("peeria-pair:")
    rest = uri[len("peeria-pair:"):]
    code, query = rest.split("?", 1)
    params = urllib.parse.parse_qs(query)
    return code, {k: v[0] for k, v in params.items()}


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-qr-test-"))
    token = "qr-pairing-test-token"
    http_port = free_port()
    tcp_port = free_port()
    udp_port = free_port(socket.SOCK_DGRAM)
    base = f"http://127.0.0.1:{http_port}"
    proc = subprocess.Popen([
        p2ppd, "--data-dir", str(root / "server"),
        "--http-bind", "127.0.0.1", "--http-port", str(http_port),
        "--listen-port", str(tcp_port), "--dht-port", str(udp_port),
        "--no-lan-discovery", "--no-upnp", "--log-level", "warn",
        "--token", token,
    ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def req(method, path, body=None, auth=True):
        data = json.dumps(body).encode("utf-8") if body is not None else None
        headers = {}
        if auth:
            headers["X-Peeria-Token"] = token
        if data is not None:
            headers["Content-Type"] = "application/json"
        request = urllib.request.Request(base + path, data=data,
                                         method=method, headers=headers)
        try:
            with urllib.request.urlopen(request, timeout=10) as response:
                raw = response.read().decode("utf-8", errors="replace")
                try:
                    parsed = json.loads(raw)
                except json.JSONDecodeError:
                    parsed = raw
                return response.status, parsed
        except urllib.error.HTTPError as exc:
            raw = exc.read().decode("utf-8", errors="replace")
            try:
                parsed = json.loads(raw)
            except json.JSONDecodeError:
                parsed = raw
            return exc.code, parsed

    try:
        deadline = time.time() + 25
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(base + "/api/health", timeout=1) as r:
                    if json.load(r).get("ok"):
                        break
            except Exception:
                time.sleep(0.1)
        else:
            raise RuntimeError("node did not become healthy")

        status, html = req("GET", "/", auth=False)
        check(status == 200 and isinstance(html, str) and
              "identity-qr" in html and
              "contact-card-modal" in html and
              "pairing-qr-modal" in html and
              'data-action="share-contact-card"' in html and
              'src="qrcode.js"' in html and
              "renderContactCardCanvas" in html and
              "openPairingQrModal" in html and
              "pairing_uri" in html and
              "peeria://contact/v1/" in html,
              "Web UI includes contact QR, contact card, pairing QR and offline QR library")
        status, js = req("GET", "/qrcode.js", auth=False)
        check(status == 200 and isinstance(js, str) and
              "QR Code Generator for JavaScript" in js and
              "getModuleCount" in js,
              "node serves the vendored offline QR generator")

        status, started = req("POST", "/api/devices/pair/start", {})
        check(status == 200 and started.get("ok") and
              len(started.get("code", "")) == 8 and
              started.get("identity_pk") and
              started.get("pairing_uri", "").startswith("peeria-pair:"),
              "pairing session returns one-time code, identity and pairing URI")
        code, params = parse_pair_uri(started["pairing_uri"])
        secret = params.get("secret", "")
        check(code == started["code"] and len(secret) == 32 and
              params.get("identity") == started["identity_pk"],
              "pairing URI embeds the pairing secret and identity for QR scanning")

        device_pk, _ = device_key_info(secrets.token_bytes(32))
        request_body = {
            "code": code,
            "secret": secret,
            "device_pk": device_pk,
            "name": "QR Phone",
            "kind": "mobile",
        }
        status, _ = req("POST", "/api/devices/pair/request",
                        {k: v for k, v in request_body.items() if k != "secret"},
                        auth=False)
        check(status == 401,
              "tokenless pairing request without the QR secret is rejected")
        status, _ = req("POST", "/api/devices/pair/request",
                        {**request_body, "secret": "00" * 16}, auth=False)
        check(status == 400,
              "tokenless pairing request with a wrong QR secret is rejected")
        status, submitted = req("POST", "/api/devices/pair/request",
                                request_body, auth=False)
        request_id = submitted.get("request_id", "")
        check(status == 200 and submitted.get("status") == "pending" and
              request_id and submitted.get("identity_pk") == started["identity_pk"],
              "tokenless pairing request succeeds with only the QR code and secret")

        status, _ = req("GET", f"/api/devices/pair/requests/{request_id}",
                        auth=False)
        check(status == 401, "tokenless status poll requires the QR secret")
        status, _ = req("GET",
                        f"/api/devices/pair/requests/{request_id}?secret={'00' * 16}",
                        auth=False)
        check(status == 404, "tokenless status poll rejects a wrong QR secret")
        status, pending = req(
            "GET", f"/api/devices/pair/requests/{request_id}?secret={secret}",
            auth=False)
        check(status == 200 and pending.get("status") == "pending" and
              pending.get("identity_pk") == started["identity_pk"],
              "new device can poll pending request using the QR secret")

        status, approved = req("POST", "/api/devices/pair/approve",
                               {"request_id": request_id})
        check(status == 200 and approved.get("status") == "approved" and
              approved.get("device", {}).get("cert", "").startswith(
                  "peeria-device-cert-v1.") and
              approved.get("listen_port") == tcp_port,
              "primary approval issues device certificate and advertises P2P port")

        status, done = req(
            "GET", f"/api/devices/pair/requests/{request_id}?secret={secret}",
            auth=False)
        check(status == 200 and done.get("status") == "approved" and
              done.get("identity_pk") == started["identity_pk"] and
              done.get("root_pk") == approved.get("root_pk") and
              done.get("listen_port") == tcp_port and
              done.get("device", {}).get("cert") ==
              approved.get("device", {}).get("cert") and
              isinstance(done.get("root_chain"), list),
              "approved device retrieves certificate, root chain, identity and port without admin token")

        print("test_qr_pairing_contacts: all checks passed")
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


if __name__ == "__main__":
    sys.exit(main())
