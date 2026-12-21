#!/usr/bin/env python3
"""Identity recovery, backup sharing and emergency rotation helper.

Examples:
    PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py export-bundle \
        --node-url http://127.0.0.1:8787 --output backup.json
    PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py share-backup \
        --node-url http://127.0.0.1:8787 --peer <trusted-contact-hex64>
    peeria-recovery.py fetch-shared --node-url http://backup-holder:8787 \
        --owner <owner-hex64> --output recovered-bundle.json
    peeria-recovery.py notify-compromise --node-url http://127.0.0.1:8787 \
        --owner <owner-hex64> --bundle-id <id> --reason peer-device-lost
    peeria-recovery.py emergency-rotate --node-url http://127.0.0.1:8787 \
        --serial <lost-device-serial> --reason device-seized
    PEERIA_BACKUP_PASSPHRASE=... peeria-recovery.py restore-bundle \
        --bundle backup.json --data-dir /srv/peeria-node

The API token is read from --token or PEERIA_API_TOKEN. The backup passphrase is
read from PEERIA_BACKUP_PASSPHRASE (or prompted interactively) and never placed
in argv or printed. Recovery bundles contain only passphrase-encrypted root
material; sharing stores ciphertext and peers cannot decrypt it.
"""

from __future__ import annotations

import argparse
import base64
import ctypes
import ctypes.util
import getpass
import hashlib
import json
import os
import secrets
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

SODIUM_OPSLIMIT_INTERACTIVE = 2
SODIUM_MEMLIMIT_INTERACTIVE = 67108864
SODIUM_ALG_ARGON2ID13 = 2


def die(message: str, code: int = 1) -> None:
    print(f"peeria-recovery: {message}", file=sys.stderr)
    raise SystemExit(code)


def load_sodium():
    name = ctypes.util.find_library("sodium") or "libsodium.so.23"
    try:
        lib = ctypes.CDLL(name)
    except OSError as exc:
        die(f"libsodium runtime required: {exc}")
    lib.sodium_init()
    lib.crypto_pwhash.argtypes = [
        ctypes.c_void_p, ctypes.c_ulonglong, ctypes.c_char_p, ctypes.c_ulonglong,
        ctypes.c_void_p, ctypes.c_ulonglong, ctypes.c_size_t, ctypes.c_int,
    ]
    lib.crypto_pwhash.restype = ctypes.c_int
    lib.crypto_secretbox_open_easy.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulonglong,
        ctypes.c_void_p, ctypes.c_void_p,
    ]
    lib.crypto_secretbox_open_easy.restype = ctypes.c_int
    lib.crypto_secretbox_easy.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulonglong,
        ctypes.c_void_p, ctypes.c_void_p,
    ]
    lib.crypto_secretbox_easy.restype = ctypes.c_int
    lib.crypto_sign_seed_keypair.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
    ]
    lib.crypto_sign_seed_keypair.restype = ctypes.c_int
    lib.crypto_sign_verify_detached.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulonglong, ctypes.c_void_p,
    ]
    lib.crypto_sign_verify_detached.restype = ctypes.c_int
    lib.crypto_sign_detached.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
        ctypes.c_ulonglong, ctypes.c_void_p,
    ]
    lib.crypto_sign_detached.restype = ctypes.c_int
    lib.crypto_sign_ed25519_sk_to_curve25519.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p,
    ]
    lib.crypto_sign_ed25519_sk_to_curve25519.restype = ctypes.c_int
    lib.crypto_scalarmult_curve25519_base.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p,
    ]
    lib.crypto_scalarmult_curve25519_base.restype = ctypes.c_int
    lib.crypto_box_seal_open.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulonglong,
        ctypes.c_void_p, ctypes.c_void_p,
    ]
    lib.crypto_box_seal_open.restype = ctypes.c_int
    return lib


def b64url_decode(text: str) -> bytes:
    padding = "=" * (-len(text) % 4)
    return base64.urlsafe_b64decode(text + padding)


def b64url_encode(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def public_key_from_seed(lib, seed: bytes) -> bytes:
    pk = (ctypes.c_ubyte * 32)()
    sk = (ctypes.c_ubyte * 64)()
    seed_buf = (ctypes.c_ubyte * 32).from_buffer_copy(seed)
    if lib.crypto_sign_seed_keypair(pk, sk, seed_buf) != 0:
        die("failed to derive Ed25519 public key")
    return bytes(pk)


def decrypt_recovery_token(lib, token: str, passphrase: str) -> tuple[bytes, bytes]:
    prefix = "peeria-identity-recovery-v1."
    if not token.startswith(prefix):
        die("unsupported recovery token format")
    try:
        blob = b64url_decode(token[len(prefix):])
    except Exception as exc:
        die(f"invalid recovery token encoding: {exc}")
    expected = 16 + 24 + 64 + 16
    if len(blob) != expected:
        die("recovery token has unexpected length")
    salt = blob[:16]
    nonce = blob[16:40]
    ciphertext = blob[40:]
    key = (ctypes.c_ubyte * 32)()
    pass_buf = passphrase.encode("utf-8")
    if lib.crypto_pwhash(
            key, 32, pass_buf, len(pass_buf), salt,
            SODIUM_OPSLIMIT_INTERACTIVE, SODIUM_MEMLIMIT_INTERACTIVE,
            SODIUM_ALG_ARGON2ID13) != 0:
        die("failed to derive recovery key")
    plain = (ctypes.c_ubyte * 64)()
    c_buf = (ctypes.c_ubyte * len(ciphertext)).from_buffer_copy(ciphertext)
    if lib.crypto_secretbox_open_easy(
            plain, c_buf, len(ciphertext), nonce, key) != 0:
        die("wrong backup passphrase or tampered recovery token")
    raw = bytes(plain)
    return raw[:32], raw[32:64]


def encrypt_recovery_token(lib, identity_seed: bytes, root_seed: bytes,
                           passphrase: str) -> str:
    salt = os.urandom(16)
    nonce = os.urandom(24)
    key = (ctypes.c_ubyte * 32)()
    pass_buf = passphrase.encode("utf-8")
    if lib.crypto_pwhash(
            key, 32, pass_buf, len(pass_buf), salt,
            SODIUM_OPSLIMIT_INTERACTIVE, SODIUM_MEMLIMIT_INTERACTIVE,
            SODIUM_ALG_ARGON2ID13) != 0:
        die("failed to derive recovery key")
    plaintext = identity_seed + root_seed
    ciphertext = (ctypes.c_ubyte * (len(plaintext) + 16))()
    plain_buf = (ctypes.c_ubyte * len(plaintext)).from_buffer_copy(plaintext)
    nonce_buf = (ctypes.c_ubyte * len(nonce)).from_buffer_copy(nonce)
    if lib.crypto_secretbox_easy(ciphertext, plain_buf, len(plaintext),
                                 nonce_buf, key) != 0:
        die("failed to encrypt recovery token")
    blob = salt + nonce + bytes(ciphertext)
    return "peeria-identity-recovery-v1." + b64url_encode(blob)


def sign_with_seed(lib, message: bytes, seed: bytes) -> bytes:
    if len(seed) != 32:
        die("root seed must be 32 bytes")
    pk = (ctypes.c_ubyte * 32)()
    sk = (ctypes.c_ubyte * 64)()
    seed_buf = (ctypes.c_ubyte * 32).from_buffer_copy(seed)
    if lib.crypto_sign_seed_keypair(pk, sk, seed_buf) != 0:
        die("failed to derive signing key")
    sig = (ctypes.c_ubyte * 64)()
    msg_buf = (ctypes.c_ubyte * len(message)).from_buffer_copy(message)
    if lib.crypto_sign_detached(sig, None, msg_buf, len(message), sk) != 0:
        die("failed to sign migration manifest")
    return bytes(sig)


def dir_signing_field(value: str) -> bytes:
    raw = value.encode("utf-8")
    return str(len(raw)).encode("ascii") + b":" + raw + b"\n"


def build_local_device_directory(lib, data_dir: Path, identity_pk: str,
                                 root_pk: str, chain: list,
                                 root_seed: bytes) -> tuple[str, int]:
    existing = data_dir / "devices.json"
    if existing.is_file():
        raw = existing.read_text(encoding="utf-8").strip()
        try:
            parsed = json.loads(raw)
        except json.JSONDecodeError as exc:
            die(f"invalid existing devices.json: {exc}")
        if not isinstance(parsed, dict):
            die("existing devices.json is not an object")
        if str(parsed.get("identity_pk", "")).lower() != identity_pk:
            die("existing devices.json belongs to a different identity")
        return raw, int(parsed.get("revision", 0))
    cert_path = data_dir / "device_cert.json"
    if not cert_path.is_file():
        die("device_cert.json is required to build the local device directory")
    try:
        meta = json.loads(cert_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        die(f"cannot read device_cert.json: {exc}")
    token = str(meta.get("token", ""))
    if not token:
        die("device_cert.json has no certificate token")
    now = int(time.time())
    device_pk = str(meta.get("device_pk", identity_pk)).lower()
    issued_at = int(meta.get("issued_at", now))
    expires_at = int(meta.get("expires_at", now + 540 * 86400))
    device_entry = {
        "cert": token,
        "name": str(meta.get("name", "Primary device")),
        "kind": str(meta.get("kind", "primary")),
        "device_pk": device_pk,
        "serial": str(meta.get("serial", "")).lower(),
        "issued_at": issued_at,
        "expires_at": expires_at,
        "revoked": False,
        "revoked_at": 0,
    }
    revision = 1
    issued_directory_at = now
    certs = sorted([token])
    signing = b"peeria-device-directory-v1\n"
    signing += dir_signing_field(identity_pk)
    signing += dir_signing_field(root_pk)
    signing += dir_signing_field(str(revision))
    signing += dir_signing_field(str(issued_directory_at))
    signing += dir_signing_field(str(len(chain)))
    for tok in chain:
        signing += dir_signing_field(str(tok))
    signing += dir_signing_field(str(len(certs)))
    for tok in certs:
        signing += dir_signing_field(tok)
    signing += dir_signing_field("0")
    sig_hex = sign_with_seed(lib, signing, root_seed).hex()
    directory = {
        "v": 1,
        "identity_pk": identity_pk,
        "root_pk": root_pk,
        "revision": revision,
        "issued_at": issued_directory_at,
        "root_chain": chain,
        "devices": [device_entry],
        "revoked_serials": [],
        "sig_alg": "ed25519",
        "sig": sig_hex,
    }
    return json.dumps(directory, separators=(",", ":")), revision


def verify_bundle(bundle: dict, passphrase: str) -> tuple[bytes, bytes]:
    if not isinstance(bundle, dict):
        die("recovery bundle must be a JSON object")
    if bundle.get("format") != "peeria-recovery-bundle-v1" or bundle.get("v") != 1:
        die("unsupported recovery bundle format")
    identity_id = str(bundle.get("identity_id", "")).lower()
    root_pk = str(bundle.get("root_pk", "")).lower()
    if len(identity_id) != 64 or len(root_pk) != 64:
        die("recovery bundle has invalid identity/root fields")
    directory_raw = bundle.get("device_directory", "")
    if not isinstance(directory_raw, str) or not directory_raw:
        die("recovery bundle has no device directory")
    directory_sha = hashlib.sha256(directory_raw.encode("utf-8")).hexdigest()
    if directory_sha != str(bundle.get("directory_sha256", "")).lower():
        die("recovery bundle device directory hash mismatch")
    token = str(bundle.get("recovery_token", ""))
    lib = load_sodium()
    identity_seed, root_seed = decrypt_recovery_token(lib, token, passphrase)
    if public_key_from_seed(lib, identity_seed).hex() != identity_id:
        die("recovered identity seed does not match bundle identity_id")
    if public_key_from_seed(lib, root_seed).hex() != root_pk:
        die("recovered root seed does not match bundle root_pk")
    # Verify root-signed manifest signature.
    manifest = (
        "peeria-recovery-manifest-v1\n"
        f"bundle_id={str(bundle.get('bundle_id', '')).lower()}\n"
        f"identity_id={identity_id}\n"
        f"root_pk={root_pk}\n"
        f"root_seq={int(bundle.get('root_seq', 0))}\n"
        f"issued_at={int(bundle.get('issued_at', 0))}\n"
        f"directory_revision={int(bundle.get('device_directory_revision', 0))}\n"
        f"recovery_token={token}\n"
        f"directory_sha256={directory_sha}\n"
    ).encode("utf-8")
    try:
        sig = bytes.fromhex(str(bundle.get("manifest_sig", "")).lower())
    except ValueError:
        die("invalid manifest signature encoding")
    if len(sig) != 64:
        die("invalid manifest signature length")
    root_pk_bytes = bytes.fromhex(root_pk)
    sig_buf = (ctypes.c_ubyte * 64).from_buffer_copy(sig)
    msg_buf = (ctypes.c_ubyte * len(manifest)).from_buffer_copy(manifest)
    pk_buf = (ctypes.c_ubyte * 32).from_buffer_copy(root_pk_bytes)
    if lib.crypto_sign_verify_detached(sig_buf, msg_buf, len(manifest),
                                       pk_buf) != 0:
        die("recovery bundle manifest signature invalid")
    return identity_seed, root_seed




def verify_signature(lib, manifest: str, sig_hex: str, root_pk_hex: str) -> None:
    try:
        sig = bytes.fromhex(sig_hex.lower())
    except ValueError:
        die("invalid signature encoding")
    if len(sig) != 64:
        die("invalid signature length")
    sig_buf = (ctypes.c_ubyte * 64).from_buffer_copy(sig)
    msg = manifest.encode("utf-8")
    msg_buf = (ctypes.c_ubyte * len(msg)).from_buffer_copy(msg)
    pk_bytes = bytes.fromhex(root_pk_hex)
    pk_buf = (ctypes.c_ubyte * 32).from_buffer_copy(pk_bytes)
    if lib.crypto_sign_verify_detached(sig_buf, msg_buf, len(msg), pk_buf) != 0:
        die("signature verification failed")


def own_device_share_manifest(share: dict) -> str:
    return (
        "peeria-own-device-share-manifest-v1\n"
        f"share_id={str(share.get('share_id', '')).lower()}\n"
        f"identity_id={str(share.get('identity_id', '')).lower()}\n"
        f"root_pk={str(share.get('root_pk', '')).lower()}\n"
        f"root_seq={int(share.get('root_seq', 0))}\n"
        f"issued_at={int(share.get('issued_at', 0))}\n"
        f"recipient_device_pk={str(share.get('recipient_device_pk', '')).lower()}\n"
        f"recipient_enc_pk={str(share.get('recipient_enc_pk', '')).lower()}\n"
        f"directory_sha256={str(share.get('directory_sha256', '')).lower()}\n"
        f"recovery_sha256={str(share.get('recovery_sha256', '')).lower()}\n"
    )


def open_own_device_share(lib, share: dict, device_seed: bytes) -> tuple[bytes, bytes, dict, list[str]]:
    if not isinstance(share, dict):
        die("own-device share must be a JSON object")
    if share.get("format") != "peeria-own-device-share-v1" or share.get("v") != 1:
        die("unsupported own-device share format")
    identity_id = str(share.get("identity_id", "")).lower()
    root_pk = str(share.get("root_pk", "")).lower()
    recipient_device_pk = str(share.get("recipient_device_pk", "")).lower()
    recipient_enc_pk = str(share.get("recipient_enc_pk", "")).lower()
    if (len(identity_id) != 64 or len(root_pk) != 64 or
            len(recipient_device_pk) != 64 or len(recipient_enc_pk) != 64):
        die("own-device share has invalid identifier/key fields")
    if len(device_seed) != 32:
        die("device.seed is not a 32-byte Ed25519 seed")
    directory_raw = share.get("device_directory", "")
    if not isinstance(directory_raw, str) or not directory_raw:
        die("own-device share has no device directory")
    if hashlib.sha256(directory_raw.encode("utf-8")).hexdigest() != str(
            share.get("directory_sha256", "")).lower():
        die("own-device share device directory hash mismatch")
    try:
        directory_obj = json.loads(directory_raw)
    except json.JSONDecodeError as exc:
        die(f"invalid device directory in own-device share: {exc}")
    if not isinstance(directory_obj, dict):
        die("own-device share device directory is invalid")
    if (str(directory_obj.get("identity_pk", "")).lower() != identity_id or
            str(directory_obj.get("root_pk", "")).lower() != root_pk or
            int(directory_obj.get("revision", -1)) !=
            int(share.get("device_directory_revision", -2))):
        die("own-device share directory metadata mismatch")
    chain = share.get("root_chain", [])
    if not isinstance(chain, list) or len(chain) != int(share.get("root_seq", -1)):
        die("own-device share root chain mismatch")
    dir_chain = directory_obj.get("root_chain", [])
    if not isinstance(dir_chain, list) or dir_chain != chain:
        die("own-device share directory root chain differs")
    try:
        cipher = bytes.fromhex(str(share.get("recovery_ciphertext", "")).lower())
    except ValueError:
        die("own-device share ciphertext encoding invalid")
    if len(cipher) != 64 + 48:
        die("own-device share ciphertext has unexpected length")
    if hashlib.sha256(cipher).hexdigest() != str(
            share.get("recovery_sha256", "")).lower():
        die("own-device share ciphertext hash mismatch")
    if str(share.get("sig_alg", "")).lower() != "ed25519":
        die("unsupported own-device share signature algorithm")
    verify_signature(lib, own_device_share_manifest(share),
                     str(share.get("sig", "")), root_pk)

    device_pk = (ctypes.c_ubyte * 32)()
    device_sk = (ctypes.c_ubyte * 64)()
    seed_buf = (ctypes.c_ubyte * 32).from_buffer_copy(device_seed)
    if lib.crypto_sign_seed_keypair(device_pk, device_sk, seed_buf) != 0:
        die("failed to derive local device key")
    if bytes(device_pk).hex() != recipient_device_pk:
        die("own-device share is addressed to a different device")
    curve_sk = (ctypes.c_ubyte * 32)()
    curve_pk = (ctypes.c_ubyte * 32)()
    if lib.crypto_sign_ed25519_sk_to_curve25519(curve_sk, device_sk) != 0:
        die("failed to derive device encryption secret key")
    if lib.crypto_scalarmult_curve25519_base(curve_pk, curve_sk) != 0:
        die("failed to derive device encryption public key")
    if bytes(curve_pk).hex() != recipient_enc_pk:
        die("own-device share recipient encryption key mismatch")
    plain = (ctypes.c_ubyte * 64)()
    cipher_buf = (ctypes.c_ubyte * len(cipher)).from_buffer_copy(cipher)
    if lib.crypto_box_seal_open(plain, cipher_buf, len(cipher),
                                curve_pk, curve_sk) != 0:
        die("cannot decrypt own-device recovery share with this device key")
    raw = bytes(plain)
    identity_seed = raw[:32]
    root_seed = raw[32:64]
    if public_key_from_seed(lib, identity_seed).hex() != identity_id:
        die("recovered identity seed does not match own-device share identity")
    if public_key_from_seed(lib, root_seed).hex() != root_pk:
        die("recovered root seed does not match own-device share root_pk")
    return identity_seed, root_seed, directory_obj, chain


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
        with urllib.request.urlopen(req, timeout=20) as resp:
            return json.loads(resp.read().decode("utf-8") or "{}")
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


def api_call_raw(base_url: str, token: str, method: str, path: str,
                 raw: bytes) -> dict:
    url = base_url.rstrip("/") + path
    headers = {"Content-Type": "application/json"}
    if token:
        headers["X-Peeria-Token"] = token
    req = urllib.request.Request(url, data=raw, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=20) as resp:
            return json.loads(resp.read().decode("utf-8") or "{}")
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


def get_passphrase() -> str:
    value = os.environ.get("PEERIA_BACKUP_PASSPHRASE", "")
    if value:
        return value
    if not sys.stdin.isatty():
        die("set PEERIA_BACKUP_PASSPHRASE for non-interactive backup operations")
    first = getpass.getpass("Backup passphrase: ")
    if not first:
        die("backup passphrase is required")
    return first


def load_bundle_file(path: str) -> dict:
    try:
        raw = Path(path).expanduser().read_text(encoding="utf-8")
    except OSError as exc:
        die(f"cannot read bundle {path}: {exc}")
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as exc:
        die(f"invalid bundle JSON: {exc}")
    if isinstance(data, dict) and isinstance(data.get("bundle"), dict):
        return data["bundle"]
    return data


def cmd_export_bundle(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    passphrase = get_passphrase()
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/recovery/export", {"passphrase": passphrase})
    bundle = res.get("bundle", {})
    if not isinstance(bundle, dict) or not bundle:
        die("server did not return a recovery bundle")
    if args.output == "-":
        print(json.dumps(bundle, indent=2))
    else:
        out = Path(args.output).expanduser()
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(bundle, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(out, 0o600)
        except OSError:
            pass
        print(json.dumps({
            "ok": True,
            "bundle_format": bundle.get("format"),
            "bundle_id": bundle.get("bundle_id"),
            "identity_id": bundle.get("identity_id"),
            "root_seq": bundle.get("root_seq"),
            "output": str(out),
        }))
    return 0


def cmd_verify_bundle(args: argparse.Namespace) -> int:
    bundle = load_bundle_file(args.bundle)
    passphrase = get_passphrase()
    identity_seed, root_seed = verify_bundle(bundle, passphrase)
    print(json.dumps({
        "ok": True,
        "valid": True,
        "bundle_format": bundle.get("format"),
        "bundle_id": bundle.get("bundle_id"),
        "identity_id": bundle.get("identity_id"),
        "root_seq": bundle.get("root_seq"),
        "identity_seed_len": len(identity_seed),
        "root_seed_len": len(root_seed),
    }))
    return 0


def cmd_export_local_bundle(args: argparse.Namespace) -> int:
    data_dir = Path(args.data_dir).expanduser()
    if not (data_dir / "identity.seed").is_file():
        die("export-local-bundle requires a device-held primary data-dir with identity.seed")
    passphrase = get_passphrase()
    lib = load_sodium()
    identity_seed = (data_dir / "identity.seed").read_bytes()
    if len(identity_seed) != 32:
        die("identity.seed is not a 32-byte seed")
    root_seed_path = data_dir / "root.seed"
    root_seed = (root_seed_path.read_bytes() if root_seed_path.is_file()
                 else identity_seed)
    if len(root_seed) != 32:
        die("root.seed is not a 32-byte seed")
    identity_pk = public_key_from_seed(lib, identity_seed).hex()
    root_pk = public_key_from_seed(lib, root_seed).hex()
    chain_path = data_dir / "root_chain.json"
    chain: list = []
    if chain_path.is_file():
        try:
            loaded = json.loads(chain_path.read_text(encoding="utf-8"))
        except json.JSONDecodeError as exc:
            die(f"invalid root_chain.json: {exc}")
        if isinstance(loaded, list):
            chain = [str(t) for t in loaded if isinstance(t, str) and t]
    if not chain and root_pk != identity_pk:
        die("root_chain.json is required for a rotated root key")
    directory_raw, directory_revision = build_local_device_directory(
        lib, data_dir, identity_pk, root_pk, chain, root_seed)
    token = encrypt_recovery_token(lib, identity_seed, root_seed, passphrase)
    bundle_id = secrets.token_hex(32)
    issued_at = int(time.time())
    directory_sha = hashlib.sha256(directory_raw.encode("utf-8")).hexdigest()
    manifest = (
        "peeria-recovery-manifest-v1\n"
        f"bundle_id={bundle_id}\n"
        f"identity_id={identity_pk}\n"
        f"root_pk={root_pk}\n"
        f"root_seq={len(chain)}\n"
        f"issued_at={issued_at}\n"
        f"directory_revision={directory_revision}\n"
        f"recovery_token={token}\n"
        f"directory_sha256={directory_sha}\n"
    )
    sig_hex = sign_with_seed(lib, manifest.encode("utf-8"), root_seed).hex()
    bundle = {
        "v": 1,
        "format": "peeria-recovery-bundle-v1",
        "bundle_id": bundle_id,
        "identity_id": identity_pk,
        "root_pk": root_pk,
        "root_seq": len(chain),
        "issued_at": issued_at,
        "expires_at": 0,
        "key_hierarchy": {
            "version": 1,
            "root_backup": "peeria-identity-recovery-v1 (Argon2id + XSalsa20-Poly1305; genesis identity seed + current root seed)",
            "device_certs": "peeria-device-cert-v1 root-signed; root chain verified",
            "manifest_signature": "Ed25519 by current root",
        },
        "recovery_token": token,
        "root_chain": chain,
        "device_directory_revision": directory_revision,
        "device_directory": directory_raw,
        "directory_sha256": directory_sha,
        "manifest_sig_alg": "ed25519",
        "manifest_sig": sig_hex,
    }
    if args.output == "-":
        print(json.dumps(bundle, indent=2))
    else:
        out = Path(args.output).expanduser()
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(bundle, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(out, 0o600)
        except OSError:
            pass
        print(json.dumps({
            "ok": True,
            "bundle_format": "peeria-recovery-bundle-v1",
            "bundle_id": bundle_id,
            "identity_id": identity_pk,
            "root_pk": root_pk,
            "root_seq": len(chain),
            "output": str(out),
        }))
    return 0


def cmd_restore_bundle(args: argparse.Namespace) -> int:
    bundle = load_bundle_file(args.bundle)
    passphrase = get_passphrase()
    identity_seed, root_seed = verify_bundle(bundle, passphrase)
    data_dir = Path(args.data_dir).expanduser()
    has_primary = (data_dir / "identity.seed").exists()
    has_delegated = (data_dir / "device.seed").exists()
    if (has_primary or has_delegated) and not args.force:
        die(f"{data_dir} already contains a primary/delegated identity; "
            "pass --force to replace (files are backed up as .pre-restore.bak)")
    data_dir.mkdir(parents=True, exist_ok=True)
    try:
        os.chmod(data_dir, 0o700)
    except OSError:
        pass

    backed_up = []
    for old_name in ("identity.seed", "root.seed", "device_cert.json",
                     "device.seed", "devices.json", "root_chain.json"):
        old = data_dir / old_name
        if old.exists():
            bak = data_dir / (old_name + ".pre-restore.bak")
            os.replace(old, bak)
            try:
                os.chmod(bak, 0o600)
            except OSError:
                pass
            backed_up.append(str(bak))

    def write_private(name: str, data: bytes) -> None:
        path = data_dir / name
        tmp = data_dir / (name + ".tmp")
        tmp.write_bytes(data)
        try:
            os.chmod(tmp, 0o600)
        except OSError:
            pass
        os.replace(tmp, path)

    write_private("identity.seed", identity_seed)
    write_private("root.seed", root_seed)
    chain = bundle.get("root_chain", [])
    if not isinstance(chain, list):
        die("bundle root_chain must be a list")
    write_private("root_chain.json",
                  (json.dumps(chain, indent=2) + "\n").encode("utf-8"))
    directory_raw = bundle.get("device_directory", "")
    try:
        directory_obj = json.loads(directory_raw)
    except json.JSONDecodeError as exc:
        die(f"invalid device directory in bundle: {exc}")
    write_private("devices.json",
                  (directory_raw if directory_raw.endswith("\n")
                   else directory_raw + "\n").encode("utf-8"))
    identity_hex = str(bundle.get("identity_id", "")).lower()
    primary_token = ""
    for dev in directory_obj.get("devices", []) or []:
        if (isinstance(dev, dict) and not dev.get("revoked") and
                str(dev.get("device_pk", "")).lower() == identity_hex and
                dev.get("cert")):
            primary_token = str(dev["cert"])
            break
    if primary_token:
        write_private("device_cert.json",
                      json.dumps({"v": 1, "token": primary_token}).encode("utf-8"))
    updated_prefs = []
    for pref_name, key in (("onboarding.json", "anchor"),
                           ("app_preferences.json", "identity_anchor")):
        pref_path = data_dir / pref_name
        if not pref_path.is_file():
            continue
        try:
            pref = json.loads(pref_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            continue
        if not isinstance(pref, dict):
            continue
        pref[key] = "devices"
        pref_path.write_text(json.dumps(pref, separators=(",", ":")),
                             encoding="utf-8")
        try:
            os.chmod(pref_path, 0o600)
        except OSError:
            pass
        updated_prefs.append(pref_name)
    print(json.dumps({
        "ok": True,
        "restored": True,
        "data_dir": str(data_dir),
        "identity_id": identity_hex,
        "root_pk": bundle.get("root_pk"),
        "root_seq": bundle.get("root_seq"),
        "device_directory_revision": bundle.get("device_directory_revision"),
        "has_device_certificate": bool(primary_token),
        "backed_up_files": backed_up,
        "updated_preferences": updated_prefs,
    }))
    return 0


def cmd_migrate_to_device(args: argparse.Namespace) -> int:
    args.force = True
    return cmd_restore_bundle(args)




def cmd_export_device_share(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/recovery/device-share",
                   {"device_pk": args.device_pk})
    share = res.get("share", {})
    if not isinstance(share, dict) or not share:
        die("server did not return an own-device recovery share")
    if args.output == "-":
        print(json.dumps(share, indent=2))
    else:
        out = Path(args.output).expanduser()
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(share, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(out, 0o600)
        except OSError:
            pass
        print(json.dumps({
            "ok": True,
            "share_format": share.get("format"),
            "share_id": share.get("share_id"),
            "identity_id": share.get("identity_id"),
            "root_seq": share.get("root_seq"),
            "recipient_device_pk": share.get("recipient_device_pk"),
            "output": str(out),
        }))
    return 0


def cmd_promote_device(args: argparse.Namespace) -> int:
    data_dir = Path(args.data_dir).expanduser()
    share_path = (Path(args.share).expanduser() if args.share
                  else data_dir / "own_recovery_share.json")
    if not share_path.is_file():
        die(f"own-device recovery share not found: {share_path}")
    try:
        share = json.loads(share_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        die(f"cannot read own-device recovery share: {exc}")
    device_seed_path = data_dir / "device.seed"
    if not device_seed_path.is_file():
        die("device.seed not found; promote-device needs a linked delegated device")
    device_seed = device_seed_path.read_bytes()
    if (data_dir / "identity.seed").exists() and not args.force:
        die(f"{data_dir} already contains identity.seed; pass --force to replace")
    lib = load_sodium()
    identity_seed, root_seed, directory_obj, chain = open_own_device_share(
        lib, share, device_seed)
    existing_chain: list = []
    chain_path = data_dir / "root_chain.json"
    if chain_path.is_file():
        try:
            loaded_chain = json.loads(chain_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            die(f"invalid local root_chain.json: {exc}")
        if isinstance(loaded_chain, list):
            existing_chain = loaded_chain
    if existing_chain:
        if len(existing_chain) > len(chain) or list(chain[:len(existing_chain)]) != existing_chain:
            die("own-device share root chain does not extend the local root chain")

    data_dir.mkdir(parents=True, exist_ok=True)
    try:
        os.chmod(data_dir, 0o700)
    except OSError:
        pass

    def write_private(name: str, data: bytes) -> None:
        path = data_dir / name
        tmp = data_dir / (name + ".tmp")
        tmp.write_bytes(data)
        try:
            os.chmod(tmp, 0o600)
        except OSError:
            pass
        os.replace(tmp, path)

    backed_up = []
    for name in ("identity.seed", "root.seed", "device_cert.json", "device.seed"):
        src = data_dir / name
        if src.exists():
            bak = data_dir / (name + ".pre-promote.bak")
            os.replace(src, bak)
            try:
                os.chmod(bak, 0o600)
            except OSError:
                pass
            backed_up.append(str(bak))
    write_private("identity.seed", identity_seed)
    write_private("root.seed", root_seed)
    write_private("root_chain.json",
                  (json.dumps(chain, indent=2) + "\n").encode("utf-8"))
    directory_text = share.get("device_directory", "")
    if not directory_text.endswith("\n"):
        directory_text += "\n"
    write_private("devices.json", directory_text.encode("utf-8"))

    # Keep the desktop anchor/onboarding preference consistent with the new
    # device-held primary role when these app preference files exist.
    updated_prefs = []
    for pref_name, key in (("onboarding.json", "anchor"),
                           ("app_preferences.json", "identity_anchor")):
        pref_path = data_dir / pref_name
        if not pref_path.is_file():
            continue
        try:
            pref = json.loads(pref_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            continue
        if not isinstance(pref, dict):
            continue
        pref[key] = "devices"
        pref_path.write_text(json.dumps(pref, separators=(",", ":")),
                             encoding="utf-8")
        try:
            os.chmod(pref_path, 0o600)
        except OSError:
            pass
        updated_prefs.append(pref_name)

    print(json.dumps({
        "ok": True,
        "promoted": True,
        "data_dir": str(data_dir),
        "identity_id": str(share.get("identity_id", "")).lower(),
        "root_pk": str(share.get("root_pk", "")).lower(),
        "root_seq": int(share.get("root_seq", 0)),
        "device_directory_revision": int(share.get("device_directory_revision", 0)),
        "share_path": str(share_path),
        "backed_up_files": backed_up,
        "updated_preferences": updated_prefs,
        "next_step": "start the node as device-held primary and run emergency-rotate to retire the old root",
    }))
    return 0


def cmd_export_state(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    passphrase = get_passphrase()
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/state/export", {"passphrase": passphrase})
    snapshot = res.get("snapshot", {})
    if not isinstance(snapshot, dict) or not snapshot:
        die("server did not return a state snapshot")
    if args.output == "-":
        print(json.dumps(snapshot, indent=2))
    else:
        out = Path(args.output).expanduser()
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(snapshot, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(out, 0o600)
        except OSError:
            pass
        print(json.dumps({
            "ok": True,
            "snapshot_format": snapshot.get("format"),
            "snapshot_id": snapshot.get("snapshot_id"),
            "identity_id": snapshot.get("identity_id"),
            "root_seq": snapshot.get("root_seq"),
            "output": str(out),
        }))
    return 0


def cmd_verify_state(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    raw = Path(args.snapshot).expanduser().read_text(encoding="utf-8")
    res = api_call_raw(args.node_url, token, "POST",
                       "/api/identity/state/verify", raw.encode("utf-8"))
    print(json.dumps(res))
    return 0


def cmd_import_state(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    passphrase = get_passphrase()
    raw = Path(args.snapshot).expanduser().read_text(encoding="utf-8")
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/state/import",
                   {"snapshot": raw, "passphrase": passphrase})
    print(json.dumps(res))
    return 0


def cmd_fetch_vault_state(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    query = []
    if args.owner:
        query.append(("owner", args.owner.strip().lower()))
    if args.snapshot_id:
        query.append(("snapshot_id", args.snapshot_id.strip().lower()))
    path = "/api/backup/vault/states"
    if query:
        path += "?" + urllib.parse.urlencode(query)
    res = api_call(args.node_url, token, "GET", path)
    rows = [r for r in res.get("snapshots", [])
            if isinstance(r, dict) and isinstance(r.get("snapshot"), dict)]
    if not rows:
        die("no matching encrypted state snapshot found on this backup vault")
    rows.sort(key=lambda r: (int(r.get("snapshot", {}).get("root_seq", 0)),
                             int(r.get("received_at", 0))), reverse=True)
    row = rows[0]
    snapshot = row["snapshot"]
    if args.output == "-":
        print(json.dumps(snapshot, indent=2))
    else:
        out = Path(args.output).expanduser()
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(snapshot, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(out, 0o600)
        except OSError:
            pass
        print(json.dumps({
            "ok": True,
            "snapshot_id": snapshot.get("snapshot_id"),
            "owner_identity": row.get("owner_identity"),
            "root_seq": snapshot.get("root_seq"),
            "received_at": row.get("received_at"),
            "output": str(out),
        }))
    return 0


def cmd_share_backup(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    passphrase = get_passphrase()
    res = api_call(args.node_url, token, "POST", "/api/identity/backup/share",
                   {"peer": args.peer, "passphrase": passphrase})
    print(json.dumps(res))
    return 0


def cmd_fetch_shared(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    res = api_call(args.node_url, token, "GET", "/api/identity/backup/received")
    backups = res.get("backups", [])
    owner = str(args.owner or "").lower()
    bundle_id = str(args.bundle_id or "").lower()
    matches = []
    for row in backups:
        if not isinstance(row, dict):
            continue
        if owner and str(row.get("owner_identity", "")).lower() != owner:
            continue
        if bundle_id and str(row.get("bundle_id", "")).lower() != bundle_id:
            continue
        bundle = row.get("bundle")
        if isinstance(bundle, dict) and bundle:
            matches.append((int(row.get("received_at", 0)), row, bundle))
    if not matches:
        die("no matching encrypted recovery backup found on this holder")
    matches.sort(key=lambda item: item[0], reverse=True)
    _, row, bundle = matches[0]
    if args.output == "-":
        print(json.dumps(bundle, indent=2))
    else:
        out = Path(args.output).expanduser()
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(bundle, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(out, 0o600)
        except OSError:
            pass
        print(json.dumps({
            "ok": True,
            "bundle_id": bundle.get("bundle_id"),
            "owner_identity": row.get("owner_identity"),
            "from_peer": row.get("from_peer"),
            "root_seq": bundle.get("root_seq"),
            "output": str(out),
        }))
    return 0


def cmd_fetch_vault(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    query = []
    if args.owner:
        query.append(("owner", args.owner.strip().lower()))
    if args.bundle_id:
        query.append(("bundle_id", args.bundle_id.strip().lower()))
    path = "/api/backup/vault/backups"
    if query:
        path += "?" + urllib.parse.urlencode(query)
    res = api_call(args.node_url, token, "GET", path)
    rows = res.get("backups", [])
    matches = []
    for row in rows:
        if not isinstance(row, dict):
            continue
        bundle = row.get("bundle")
        if isinstance(bundle, dict) and bundle:
            matches.append(row)
    if not matches:
        die("no matching encrypted recovery backup found on this backup vault")
    matches.sort(
        key=lambda r: (int(r.get("bundle", {}).get("root_seq", 0)),
                       int(r.get("received_at", 0))),
        reverse=True)
    row = matches[0]
    bundle = row["bundle"]
    if args.output == "-":
        print(json.dumps(bundle, indent=2))
    else:
        out = Path(args.output).expanduser()
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(bundle, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(out, 0o600)
        except OSError:
            pass
        print(json.dumps({
            "ok": True,
            "bundle_id": bundle.get("bundle_id"),
            "owner_identity": row.get("owner_identity"),
            "root_seq": bundle.get("root_seq"),
            "received_at": row.get("received_at"),
            "output": str(out),
        }))
    return 0


def cmd_add_replica(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    vault_token = os.environ.get("PEERIA_BACKUP_VAULT_TOKEN", "")
    if not vault_token:
        die("set PEERIA_BACKUP_VAULT_TOKEN for the offsite backup vault token")
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/backup/replicas/targets",
                   {"url": args.backup_url, "token": vault_token,
                    "label": args.label or "Offsite backup vault"})
    print(json.dumps(res))
    return 0


def cmd_list_replicas(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    res = api_call(args.node_url, token, "GET",
                   "/api/identity/backup/replicas")
    print(json.dumps(res))
    return 0


def cmd_push_replica(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    body = {"id": args.id or "", "force": bool(args.force)}
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/backup/replicas/push", body)
    print(json.dumps(res))
    return 0


def cmd_remove_replica(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/backup/replicas/targets/remove",
                   {"id": args.id})
    print(json.dumps(res))
    return 0


def cmd_notify_compromise(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    body = {"owner": args.owner, "reason": args.reason}
    if args.bundle_id:
        body["bundle_id"] = args.bundle_id
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/backup/notify-compromise", body)
    print(json.dumps(res))
    return 0


def cmd_emergency_rotate(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    body = {"serial": args.serial, "reason": args.reason}
    res = api_call(args.node_url, token, "POST", "/api/devices/emergency-rotate",
                   body)
    print(json.dumps(res))
    return 0


def cmd_ack_alert(args: argparse.Namespace) -> int:
    token = args.token or os.environ.get("PEERIA_API_TOKEN", "")
    body = {"all": True} if args.all else {"id": args.alert_id}
    res = api_call(args.node_url, token, "POST",
                   "/api/identity/backup/alerts/ack", body)
    print(json.dumps(res))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--node-url", default="http://127.0.0.1:8787")
    common.add_argument("--token", default="")

    p = sub.add_parser("export-bundle", parents=[common])
    p.add_argument("--output", default="-")
    p.set_defaults(func=cmd_export_bundle)

    p = sub.add_parser("verify-bundle")
    p.add_argument("--bundle", required=True)
    p.set_defaults(func=cmd_verify_bundle)

    p = sub.add_parser("export-local-bundle")
    p.add_argument("--data-dir", required=True)
    p.add_argument("--output", default="-")
    p.set_defaults(func=cmd_export_local_bundle)

    p = sub.add_parser("restore-bundle")
    p.add_argument("--bundle", required=True)
    p.add_argument("--data-dir", required=True)
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_restore_bundle)

    p = sub.add_parser(
        "migrate-to-device",
        help="explicit server-held -> device-held migration onto a data-dir "
             "(backs up existing delegated credentials and switches anchor to devices)")
    p.add_argument("--bundle", required=True)
    p.add_argument("--data-dir", required=True)
    p.set_defaults(func=cmd_migrate_to_device)


    p = sub.add_parser("export-device-share", parents=[common])
    p.add_argument("--device-pk", required=True)
    p.add_argument("--output", default="-")
    p.set_defaults(func=cmd_export_device_share)

    p = sub.add_parser("promote-device")
    p.add_argument("--data-dir", required=True)
    p.add_argument("--share", default="",
                   help="own-device recovery share file (default: <data-dir>/own_recovery_share.json)")
    p.add_argument("--force", action="store_true",
                   help="replace existing primary seed files (backed up as .pre-promote.bak)")
    p.set_defaults(func=cmd_promote_device)

    p = sub.add_parser("export-state", parents=[common])
    p.add_argument("--output", default="-")
    p.set_defaults(func=cmd_export_state)

    p = sub.add_parser("verify-state", parents=[common])
    p.add_argument("--snapshot", required=True)
    p.set_defaults(func=cmd_verify_state)

    p = sub.add_parser("import-state", parents=[common])
    p.add_argument("--snapshot", required=True)
    p.set_defaults(func=cmd_import_state)

    p = sub.add_parser("fetch-vault-state", parents=[common])
    p.add_argument("--owner", default="")
    p.add_argument("--snapshot-id", default="")
    p.add_argument("--output", default="-")
    p.set_defaults(func=cmd_fetch_vault_state)

    p = sub.add_parser("share-backup", parents=[common])
    p.add_argument("--peer", required=True)
    p.set_defaults(func=cmd_share_backup)

    p = sub.add_parser("fetch-shared", parents=[common])
    p.add_argument("--owner", default="",
                   help="owner identity id to select (optional if bundle id given)")
    p.add_argument("--bundle-id", default="")
    p.add_argument("--output", default="-")
    p.set_defaults(func=cmd_fetch_shared)

    p = sub.add_parser("fetch-vault", parents=[common])
    p.add_argument("--owner", default="")
    p.add_argument("--bundle-id", default="")
    p.add_argument("--output", default="-")
    p.set_defaults(func=cmd_fetch_vault)

    p = sub.add_parser("add-replica", parents=[common])
    p.add_argument("--backup-url", required=True)
    p.add_argument("--label", default="Offsite backup vault")
    p.set_defaults(func=cmd_add_replica)

    p = sub.add_parser("list-replicas", parents=[common])
    p.set_defaults(func=cmd_list_replicas)

    p = sub.add_parser("push-replica", parents=[common])
    p.add_argument("--id", default="")
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_push_replica)

    p = sub.add_parser("remove-replica", parents=[common])
    p.add_argument("--id", required=True)
    p.set_defaults(func=cmd_remove_replica)

    p = sub.add_parser("notify-compromise", parents=[common])
    p.add_argument("--owner", required=True)
    p.add_argument("--bundle-id", default="")
    p.add_argument("--reason", default="backup-holder-device-lost")
    p.set_defaults(func=cmd_notify_compromise)

    p = sub.add_parser("emergency-rotate", parents=[common])
    p.add_argument("--serial", default="",
                   help="lost device serial; omit when rotating a restored server "
                        "after server/backup compromise")
    p.add_argument("--reason", default="device-lost")
    p.set_defaults(func=cmd_emergency_rotate)

    p = sub.add_parser("ack-alert", parents=[common])
    p.add_argument("--alert-id", default="")
    p.add_argument("--all", action="store_true")
    p.set_defaults(func=cmd_ack_alert)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
