# Live chunk encryption benchmarks (pre-enablement gate)

Status: **benchmark harness added; encryption remains disabled** (`encryption:"none"` only) until Android/low-end, desktop and VPS results are reviewed against the release criteria below.

## Why this gate exists

Live events in 0.8.0 are signed and hash-chained, with signed audience access control, but live chunks are not payload-encrypted yet. Before enabling per-chunk AEAD (planned XChaCha20-Poly1305 via libsodium) and key wrapping (per-device X25519 wrapped event keys), we must verify that sealing/opening bounded 64 KiB chunks is negligible on the slowest target devices and does not hurt battery/thermal behavior or live-edge latency. The accepted design intentionally defers encryption until these benchmarks validate performance.

## Harness

`scripts/benchmark-live-encryption.py` seals and opens 64 KiB chunks with `crypto_aead_xchacha20poly1305_ietf_encrypt` / `decrypt` through libsodium ctypes, reports JSON throughput/latency, and can run on:

- desktop Linux (native Python + libsodium),
- an Android device via Termux or an equivalent Python + libsodium environment (record CPU/SoC, Android version and thermal state),
- a Peeria Node VPS / headless server.

```sh
python3 scripts/benchmark-live-encryption.py --label "device description" --iterations 400
```

Use at least 400 iterations (25 MiB) after a short warm-up; run on both idle and warm/thermal-throttled states for mobile devices. Record the JSON output and device details below.

## Release criteria (recommended)

Before switching the default to encrypted chunks:

- Combined encrypt+decrypt overhead per 64 KiB chunk should stay well below 1% of the default 2000 ms chunk interval (target < 5 ms/chunk even on low-end Android; desktop/VPS should be sub-millisecond).
- Sustained mobile throughput should be at least 5× the typical live bitrate (e.g. ≥ 5 MB/s for a 1 Mbps stream) with no sustained thermal throttling or unacceptable battery drain during a 30-minute test.
- VPS Node should handle concurrent relay/seeding of at least 16 live events while remaining below 50% of one core at encryption/decryption peaks.
- Key wrapping/distribution for restricted audiences and own devices must be tested end-to-end before encrypted chunks are enabled by default.

## Recorded results

### 2026-12-27 — Debian 12 container x86_64 (desktop-class baseline)

- Label: `Debian 12 container x86_64` (Linux 7.0.0-56-generic x86_64, glibc 2.36, Python 3.11.2)
- Chunk: 65536 bytes, 400 iterations
- Encrypt: 1835.55 MB/s (0.0340 ms/chunk)
- Decrypt: 1835.07 MB/s (0.0341 ms/chunk)
- Combined overhead at 2000 ms interval: 0.0681 ms/chunk (0.0034%)

### 2026-12-27 — Contabo VPS `185.239.208.220` (Peeria Node)

- Label: `Contabo VPS 185.239.208.220` (Linux 6.12.122+deb13-cloud-amd64 x86_64, glibc 2.41, Python 3.13.5)
- Chunk: 65536 bytes, 400 iterations
- Encrypt: 1110.26 MB/s (0.0563 ms/chunk)
- Decrypt: 1098.31 MB/s (0.0569 ms/chunk)
- Combined overhead at 2000 ms interval: 0.1132 ms/chunk (0.0057%)

### Android / low-end devices — pending

Run `scripts/benchmark-live-encryption.py` on representative arm64 devices (low-end and mid-range) and record SoC, Android version, idle/thermal-throttled results and 30-minute stream battery/thermal observations here before enabling encrypted chunks by default.
