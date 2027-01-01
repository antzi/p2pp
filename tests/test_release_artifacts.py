#!/usr/bin/env python3
"""Tests for release artifact .torrent/WebSeed generation and download page wiring."""

from __future__ import annotations

import hashlib
import importlib.util
import json
import subprocess
import sys
import tempfile
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "peeria-release-torrents.py"


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def load_module():
    spec = importlib.util.spec_from_file_location("peeria_release_torrents", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def decode_bencode(data: bytes, pos: int = 0):
    c = data[pos:pos + 1]
    if c == b"i":
        end = data.index(b"e", pos)
        return int(data[pos + 1:end]), end + 1
    if c == b"l":
        pos += 1
        items = []
        while data[pos:pos + 1] != b"e":
            item, pos = decode_bencode(data, pos)
            items.append(item)
        return items, pos + 1
    if c == b"d":
        pos += 1
        out = {}
        while data[pos:pos + 1] != b"e":
            key, pos = decode_bencode(data, pos)
            value, pos = decode_bencode(data, pos)
            assert isinstance(key, bytes)
            out[key] = value
        return out, pos + 1
    colon = data.index(b":", pos)
    length = int(data[pos:colon])
    start = colon + 1
    return data[start:start + length], start + length


def encode_bencode(value) -> bytes:
    if isinstance(value, int):
        return b"i" + str(value).encode() + b"e"
    if isinstance(value, bytes):
        return str(len(value)).encode() + b":" + value
    if isinstance(value, str):
        return encode_bencode(value.encode("utf-8"))
    if isinstance(value, list):
        return b"l" + b"".join(encode_bencode(v) for v in value) + b"e"
    if isinstance(value, dict):
        items = []
        for key in sorted(value, key=lambda k: k.encode() if isinstance(k, str) else k):
            kb = key.encode() if isinstance(key, str) else key
            items.append(encode_bencode(kb) + encode_bencode(value[key]))
        return b"d" + b"".join(items) + b"e"
    raise TypeError(type(value))


def main() -> int:
    mod = load_module()
    read = lambda rel: (ROOT / rel).read_text(encoding="utf-8")

    with tempfile.TemporaryDirectory() as td:
        dist = Path(td)
        # Cross-piece and non-piece-aligned artifacts.
        big = dist / "peeria_1.2.3_amd64.deb"
        big.write_bytes(bytes((i * 17 + 3) % 256 for i in range(300 * 1024 + 77)))
        small = dist / "peeria-1.2.3-android-arm64.apk"
        small.write_bytes(bytes((i * 31 + 9) % 256 for i in range(6000)))
        (dist / "SHA256SUMS").write_text("placeholder\n", encoding="utf-8")

        manifest = mod.generate(dist, "1.2.3", "v1.2.3",
                                "https://github.com/antzi/p2pp/releases/download/v1.2.3")
        artifacts = {a["name"]: a for a in manifest["artifacts"]}
        check(set(artifacts) == {big.name, small.name},
              "manifest covers exactly the release artifacts (skips SHA256SUMS)")
        check((dist / "peeria-1.2.3-release-torrents.json").is_file(),
              "release torrent manifest is written")

        for path in (big, small):
            item = artifacts[path.name]
            raw_torrent = (dist / item["torrent"]).read_bytes()
            torrent, consumed = decode_bencode(raw_torrent)
            check(consumed == len(raw_torrent), f"{path.name}: torrent is valid bencode")
            check(isinstance(torrent, dict) and
                  set(torrent) == {b"comment", b"created by", b"info", b"url-list"},
                  f"{path.name}: torrent outer dictionary has expected keys")
            info = torrent[b"info"]
            data = path.read_bytes()
            piece_length = mod.choose_piece_length(path.stat().st_size)
            expected_pieces = b"".join(
                hashlib.sha1(data[i:i + piece_length]).digest()
                for i in range(0, len(data), piece_length)
            )
            check(info[b"length"] == len(data) and
                  info[b"name"] == path.name.encode() and
                  info[b"piece length"] == piece_length and
                  info[b"pieces"] == expected_pieces,
                  f"{path.name}: info dictionary hashes exact file pieces")
            encoded_info = encode_bencode(info)
            expected_hash = hashlib.sha1(encoded_info).hexdigest()
            check(item["info_hash"] == expected_hash and len(expected_hash) == 40,
                  f"{path.name}: infohash is SHA-1 of canonical info dict")
            expected_webseed = (
                "https://github.com/antzi/p2pp/releases/download/v1.2.3/" +
                urllib.parse.quote(path.name, safe=""))
            check(torrent[b"url-list"] == [expected_webseed.encode()] and
                  item["webseed"] == expected_webseed,
                  f"{path.name}: BEP-19 WebSeed points at the exact release asset")
            magnet = item["magnet"]
            check(magnet.startswith("magnet:?xt=urn:btih:" + expected_hash) and
                  "&dn=" + urllib.parse.quote(path.name, safe="") in magnet and
                  "&ws=" + urllib.parse.quote(expected_webseed, safe="") in magnet,
                  f"{path.name}: magnet link includes infohash, name and WebSeed")
            check(item["sha256"] == hashlib.sha256(data).hexdigest() and
                  item["torrent_sha256"] == hashlib.sha256(raw_torrent).hexdigest() and
                  item["torrent_size"] == len(raw_torrent),
                  f"{path.name}: manifest records artifact and torrent hashes")

        first_bytes = (dist / "peeria-1.2.3-release-torrents.json").read_bytes()
        first_torrents = {a["torrent"]: (dist / a["torrent"]).read_bytes()
                          for a in manifest["artifacts"]}
        manifest2 = mod.generate(dist, "1.2.3", "v1.2.3",
                                 "https://github.com/antzi/p2pp/releases/download/v1.2.3")
        check(len(manifest2["artifacts"]) == 2 and
              (dist / "peeria-1.2.3-release-torrents.json").read_bytes() == first_bytes,
              "rerun ignores generated torrents/manifest and is deterministic")
        for name, raw in first_torrents.items():
            check((dist / name).read_bytes() == raw,
                  f"rerun reproduces {name} byte-for-byte")

        empty = dist / "empty.bin"
        empty.write_bytes(b"")
        try:
            mod.generate(dist, "1.2.3", "v1.2.3",
                         "https://github.com/antzi/p2pp/releases/download/v1.2.3")
            check(False, "empty release artifact is rejected")
        except ValueError:
            check(True, "empty release artifact is rejected")
        empty.unlink()

        proc = subprocess.run(
            [sys.executable, str(SCRIPT), "--dist", str(dist),
             "--version", "1.2.3", "--tag", "v1.2.3"],
            capture_output=True, text=True)
        check(proc.returncode == 0 and "release torrent manifest" in proc.stdout,
              "CLI generates torrents and manifest")

    release = read(".github/workflows/release.yml")
    check("peeria-release-torrents.py" in release and
          "Generate release torrents and WebSeed metadata" in release and
          release.index("Generate release torrents and WebSeed metadata") <
          release.index("sha256sum * > SHA256SUMS"),
          "release workflow generates torrents before SHA256SUMS and uploads them")

    for page in ["website/peeria.social/download.html",
                 "website/peeria.social/bg/download.html"]:
        text = read(page)
        check("data-release-torrent" in text and
              "release-bittorrent-list" in text and
              "peeria-.*-release-torrents\\.json" in text and
              "WebSeed" in text and "SHA256SUMS" in text,
              f"{page}: download page exposes torrent/WebSeed links and manifest")
    app_js = read("website/peeria.social/assets/app.js")
    check("renderTorrentManifest" in app_js and
          "data-release-torrent" in app_js and
          "release-bittorrent-list" in app_js and
          "release-torrents" in app_js and
          "navigator.share" not in app_js,
          "download page script resolves torrent assets and renders magnet/WebSeed manifest")
    print("test_release_artifacts: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
