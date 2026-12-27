#!/usr/bin/env python3
"""Benchmark XChaCha20-Poly1305 sealing of live-event 64 KiB chunks.

Uses libsodium via ctypes so the same script can run on desktop Linux, a
Peeria Node VPS, or an Android device with a Python + libsodium environment
(e.g. Termux). Chunk encryption remains disabled in Peeria until representative
Android/low-end, desktop and VPS results are recorded in
LIVE_ENCRYPTION_BENCHMARKS.md and reviewed.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.util
import json
import os
import platform
import time


def load_sodium():
    candidates = [
        ctypes.util.find_library("sodium"),
        "libsodium.so.23",
        "libsodium.so.26",
        "libsodium.dylib",
    ]
    last_error = None
    for name in candidates:
        if not name:
            continue
        try:
            lib = ctypes.CDLL(name)
            if lib.sodium_init() < 0:
                raise RuntimeError("sodium_init failed")
            return lib
        except Exception as exc:  # noqa: BLE001
            last_error = exc
    raise SystemExit(f"libsodium not found: {last_error}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--chunk-kib", type=int, default=64,
                        help="chunk size in KiB (default 64, live max)")
    parser.add_argument("--iterations", type=int, default=200,
                        help="number of encrypt+decrypt iterations")
    parser.add_argument("--label", default="",
                        help="device/run label for the JSON output")
    args = parser.parse_args()

    if args.chunk_kib <= 0 or args.iterations <= 0:
        raise SystemExit("chunk-kib and iterations must be positive")

    lib = load_sodium()
    chunk_size = args.chunk_kib * 1024
    key_bytes = 32
    nonce_bytes = 24
    abytes = 16
    # crypto_aead_xchacha20poly1305_ietf_ABYTES == 16

    lib.crypto_aead_xchacha20poly1305_ietf_encrypt.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulonglong),
        ctypes.c_char_p, ctypes.c_ulonglong,
        ctypes.c_char_p, ctypes.c_ulonglong,
        ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
    ]
    lib.crypto_aead_xchacha20poly1305_ietf_encrypt.restype = ctypes.c_int
    lib.crypto_aead_xchacha20poly1305_ietf_decrypt.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulonglong),
        ctypes.c_void_p,
        ctypes.c_char_p, ctypes.c_ulonglong,
        ctypes.c_char_p, ctypes.c_ulonglong,
        ctypes.c_char_p, ctypes.c_char_p,
    ]
    lib.crypto_aead_xchacha20poly1305_ietf_decrypt.restype = ctypes.c_int
    lib.crypto_aead_xchacha20poly1305_ietf_keybytes.restype = ctypes.c_size_t
    lib.crypto_aead_xchacha20poly1305_ietf_npubbytes.restype = ctypes.c_size_t
    lib.crypto_aead_xchacha20poly1305_ietf_abytes.restype = ctypes.c_size_t
    key_bytes = int(lib.crypto_aead_xchacha20poly1305_ietf_keybytes())
    nonce_bytes = int(lib.crypto_aead_xchacha20poly1305_ietf_npubbytes())
    abytes = int(lib.crypto_aead_xchacha20poly1305_ietf_abytes())

    key = os.urandom(key_bytes)
    nonce = os.urandom(nonce_bytes)
    ad = os.urandom(40)
    payload = os.urandom(chunk_size)
    ciphertext = ctypes.create_string_buffer(chunk_size + abytes)
    plaintext = ctypes.create_string_buffer(chunk_size)
    clen = ctypes.c_ulonglong(0)
    mlen = ctypes.c_ulonglong(0)

    def encrypt_once():
        if lib.crypto_aead_xchacha20poly1305_ietf_encrypt(
                ciphertext, ctypes.byref(clen), payload,
                ctypes.c_ulonglong(len(payload)), ad,
                ctypes.c_ulonglong(len(ad)), None, nonce, key) != 0:
            raise RuntimeError("encrypt failed")
        return clen.value

    def decrypt_once(length):
        if lib.crypto_aead_xchacha20poly1305_ietf_decrypt(
                plaintext, ctypes.byref(mlen), None,
                ciphertext, ctypes.c_ulonglong(length), ad,
                ctypes.c_ulonglong(len(ad)), nonce, key) != 0:
            raise RuntimeError("decrypt failed")
        return mlen.value

    for _ in range(10):
        decrypt_once(encrypt_once())

    enc_start = time.perf_counter()
    encrypted_len = 0
    for _ in range(args.iterations):
        encrypted_len = encrypt_once()
    enc_elapsed = time.perf_counter() - enc_start

    dec_start = time.perf_counter()
    for _ in range(args.iterations):
        decrypted_len = decrypt_once(encrypted_len)
    dec_elapsed = time.perf_counter() - dec_start
    if decrypted_len != chunk_size:
        raise SystemExit("decrypt length mismatch")

    total_bytes = chunk_size * args.iterations
    enc_bytes = encrypted_len * args.iterations
    result = {
        "label": args.label or platform.node(),
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python": platform.python_version(),
        "chunk_bytes": chunk_size,
        "iterations": args.iterations,
        "encrypt_mb_per_s": round(total_bytes / enc_elapsed / (1024 * 1024), 2),
        "decrypt_mb_per_s": round(total_bytes / dec_elapsed / (1024 * 1024), 2),
        "encrypt_ms_per_chunk": round(enc_elapsed * 1000 / args.iterations, 4),
        "decrypt_ms_per_chunk": round(dec_elapsed * 1000 / args.iterations, 4),
        "overhead_ms_per_chunk_at_2000ms_interval": round(
            (enc_elapsed + dec_elapsed) * 1000 / args.iterations, 4),
        "overhead_percent_at_2000ms_interval": round(
            100.0 * (enc_elapsed + dec_elapsed) / (args.iterations * 2.0), 6),
        "wire_bytes_total": enc_bytes,
    }
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
