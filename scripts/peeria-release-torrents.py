#!/usr/bin/env python3
"""Generate deterministic BitTorrent/WebSeed metadata for Peeria releases.

Every release artifact gets a trackerless standard BitTorrent v1 single-file
.torrent with a BEP-19 WebSeed ``url-list`` pointing at its exact GitHub
Release download URL. A JSON manifest lists infohashes, magnet links and
WebSeed URLs for the download page and mirrors.

This script only handles already-public release artifacts; Peeria's social and
catalog protocol data stays out of standard BitTorrent (see
LEGACY_BITTORRENT.md).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import tempfile
import urllib.parse
from pathlib import Path

DEFAULT_BASE_URL = "https://github.com/antzi/p2pp/releases/download/{tag}"
CHUNK = 1024 * 1024


def bencode_int(value: int) -> bytes:
    return b"i" + str(int(value)).encode("ascii") + b"e"


def bencode_bytes(value: bytes) -> bytes:
    return str(len(value)).encode("ascii") + b":" + value


def bencode_str(value: str) -> bytes:
    return bencode_bytes(value.encode("utf-8"))


def bencode_list(items: list[bytes]) -> bytes:
    return b"l" + b"".join(items) + b"e"


def bencode_dict(items: list[tuple[str, bytes]]) -> bytes:
    # Bencode dictionaries must have byte-sorted keys.
    ordered = sorted(items, key=lambda kv: kv[0].encode("utf-8"))
    return b"d" + b"".join(bencode_str(k) + v for k, v in ordered) + b"e"


def choose_piece_length(size: int) -> int:
    if size <= 64 * 1024 * 1024:
        return 256 * 1024
    if size <= 256 * 1024 * 1024:
        return 512 * 1024
    if size <= 1024 * 1024 * 1024:
        return 1024 * 1024
    return 2 * 1024 * 1024


def hash_file(path: Path, piece_length: int) -> tuple[int, bytes, str]:
    size = path.stat().st_size
    if size <= 0:
        raise ValueError(f"empty release artifact: {path.name}")
    piece_hashes = bytearray()
    piece = bytearray()
    sha256 = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(CHUNK)
            if not chunk:
                break
            sha256.update(chunk)
            offset = 0
            while offset < len(chunk):
                take = min(piece_length - len(piece), len(chunk) - offset)
                piece.extend(chunk[offset:offset + take])
                offset += take
                if len(piece) == piece_length:
                    piece_hashes.extend(hashlib.sha1(piece).digest())
                    piece.clear()
    if piece:
        piece_hashes.extend(hashlib.sha1(piece).digest())
    return size, bytes(piece_hashes), sha256.hexdigest()


def torrent_bytes(name: str, size: int, piece_length: int,
                  pieces: bytes, webseed: str) -> tuple[bytes, str]:
    if not name or "/" in name or "\\" in name or name in (".", ".."):
        raise ValueError(f"unsafe artifact name: {name!r}")
    if len(name.encode("utf-8")) > 255:
        raise ValueError(f"artifact name too long: {name!r}")
    info = bencode_dict([
        ("length", bencode_int(size)),
        ("name", bencode_str(name)),
        ("piece length", bencode_int(piece_length)),
        ("pieces", bencode_bytes(pieces)),
    ])
    info_hash = hashlib.sha1(info).hexdigest()
    torrent = bencode_dict([
        ("comment", bencode_str(
            "Peeria release artifact; verify SHA256SUMS; WebSeed included.")),
        ("created by", bencode_str("Peeria release torrents")),
        ("info", info),
        ("url-list", bencode_list([bencode_str(webseed)])),
    ])
    return torrent, info_hash


def magnet_link(info_hash: str, name: str, webseed: str) -> str:
    dn = urllib.parse.quote(name, safe="")
    ws = urllib.parse.quote(webseed, safe="")
    return f"magnet:?xt=urn:btih:{info_hash}&dn={dn}&ws={ws}"


def write_atomic(path: Path, data: bytes, mode: int = 0o644) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".tmp-", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
        os.chmod(tmp, mode)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            try:
                os.unlink(tmp)
            except OSError:
                pass


def is_release_artifact(path: Path) -> bool:
    if not path.is_file() or path.is_symlink():
        return False
    name = path.name
    if name.startswith("."):
        return False
    if name == "SHA256SUMS":
        return False
    if name.endswith(".torrent"):
        return False
    if name.endswith("-release-torrents.json"):
        return False
    if name.endswith(".json") and "release-torrents" in name:
        return False
    return True


def generate(dist: Path, version: str, tag: str, base_url: str) -> dict:
    if not dist.is_dir():
        raise ValueError(f"dist directory does not exist: {dist}")
    tag = tag.strip()
    version = version.strip()
    if not version or not tag:
        raise ValueError("version and tag are required")
    if base_url.startswith("file://"):
        raise ValueError("WebSeed base URL must be http(s)")
    parsed = urllib.parse.urlparse(base_url)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise ValueError("WebSeed base URL must be http(s)")
    base = base_url.rstrip("/")

    artifacts = sorted(
        (p for p in dist.iterdir() if is_release_artifact(p)),
        key=lambda p: p.name,
    )
    if not artifacts:
        raise ValueError(f"no release artifacts found in {dist}")

    manifest_entries = []
    for path in artifacts:
        size = path.stat().st_size
        piece_length = choose_piece_length(size)
        actual_size, pieces, sha256 = hash_file(path, piece_length)
        if actual_size != size:
            raise ValueError(f"artifact changed while reading: {path.name}")
        webseed = f"{base}/{urllib.parse.quote(path.name, safe='')}"
        torrent, info_hash = torrent_bytes(
            path.name, size, piece_length, pieces, webseed)
        torrent_name = path.name + ".torrent"
        write_atomic(dist / torrent_name, torrent)
        manifest_entries.append({
            "name": path.name,
            "size": size,
            "sha256": sha256,
            "torrent": torrent_name,
            "torrent_sha256": hashlib.sha256(torrent).hexdigest(),
            "torrent_size": len(torrent),
            "info_hash": info_hash,
            "magnet": magnet_link(info_hash, path.name, webseed),
            "webseed": webseed,
            "piece_length": piece_length,
            "piece_count": len(pieces) // 20,
        })

    manifest = {
        "v": 1,
        "type": "peeria-release-torrents",
        "version": version,
        "tag": tag,
        "artifacts": manifest_entries,
    }
    manifest_name = f"peeria-{version}-release-torrents.json"
    write_atomic(
        dist / manifest_name,
        (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode("utf-8"),
    )
    return manifest


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", required=True,
                        help="directory containing release artifacts")
    parser.add_argument("--version", required=True,
                        help="release version without leading v")
    parser.add_argument("--tag", required=True,
                        help="release tag, e.g. v0.13.0")
    parser.add_argument("--base-url", default="",
                        help="WebSeed base URL "
                             "(default: GitHub release asset download URL)")
    args = parser.parse_args(argv)
    base_url = args.base_url or DEFAULT_BASE_URL.format(tag=args.tag)
    try:
        manifest = generate(Path(args.dist), args.version, args.tag, base_url)
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    for item in manifest["artifacts"]:
        print(f"{item['name']}: {item['info_hash']} "
              f"({item['piece_count']} pieces, {len(item['torrent'])} byte torrent)")
    print(f"release torrent manifest: peeria-{args.version}-release-torrents.json")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
