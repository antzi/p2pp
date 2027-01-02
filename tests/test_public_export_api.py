#!/usr/bin/env python3
"""API/integration checks for explicit public collection BitTorrent/WebSeed export."""

from __future__ import annotations

import hashlib
import http.client
import json
import os
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path


def free_port() -> int:
    import socket
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def wait_until(predicate, timeout=30, description="condition"):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(0.15)
    raise RuntimeError(f"timed out waiting for {description}: {last}")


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
        return encode_bencode(value.encode())
    if isinstance(value, list):
        return b"l" + b"".join(encode_bencode(v) for v in value) + b"e"
    if isinstance(value, dict):
        items = []
        for key in sorted(value, key=lambda k: k.encode() if isinstance(k, str) else k):
            kb = key.encode() if isinstance(key, str) else key
            items.append(encode_bencode(kb) + encode_bencode(value[key]))
        return b"d" + b"".join(items) + b"e"
    raise TypeError(type(value))


class Node:
    def __init__(self, p2ppd: str, root: Path, token: str = "export-token",
                 public_url=True, trailing_slash=False):
        self.p2ppd = p2ppd
        self.dir = root / "data"
        self.dir.mkdir(parents=True, exist_ok=True)
        self.token = token
        self.http = free_port()
        self.tcp = free_port()
        self.udp = free_port()
        self.public_url = (f"http://127.0.0.1:{self.http}" +
                           ("/" if trailing_slash else "")) if public_url else ""
        self.proc = None

    @property
    def base(self):
        return f"http://127.0.0.1:{self.http}"

    def start(self, extra=None):
        cmd = [
            self.p2ppd, "--data-dir", str(self.dir),
            "--http-bind", "127.0.0.1", "--http-port", str(self.http),
            "--listen-port", str(self.tcp), "--dht-port", str(self.udp),
            "--no-lan-discovery", "--no-upnp", "--log-level", "warn",
            "--token", self.token,
        ]
        if self.public_url:
            cmd += ["--public-url", self.public_url]
        cmd += list(extra or [])
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                                     stderr=subprocess.DEVNULL)
        deadline = time.time() + 25
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError("p2ppd exited early")
            try:
                with urllib.request.urlopen(self.base + "/api/health", timeout=1) as r:
                    if json.load(r).get("ok"):
                        return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("node did not become healthy")

    def stop(self):
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait(timeout=5)
            self.proc = None

    def request(self, method, path, body=None, token=True, raw=None,
                headers=None, timeout=20):
        data = None
        hdrs = dict(headers or {})
        if raw is not None:
            data = raw
        elif body is not None:
            data = json.dumps(body).encode()
            hdrs["Content-Type"] = "application/json"
        if token:
            hdrs["X-Peeria-Token"] = self.token
        req = urllib.request.Request(self.base + path, data=data,
                                     method=method, headers=hdrs)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                payload = resp.read()
                ctype = resp.headers.get("Content-Type", "")
                if ctype.startswith("application/json"):
                    return resp.status, resp.headers, json.loads(payload or b"{}")
                return resp.status, resp.headers, payload
        except urllib.error.HTTPError as exc:
            payload = exc.read()
            try:
                parsed = json.loads(payload or b"{}")
            except Exception:
                parsed = {"error": payload.decode(errors="replace")}
            return exc.code, exc.headers, parsed

    def api(self, method, path, body=None, token=True):
        status, _headers, payload = self.request(method, path, body=body,
                                                 token=token)
        return status, payload

    def raw(self, method, path, headers=None, body=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.http, timeout=20)
        try:
            conn.request(method, path, body=body, headers=headers or {})
            resp = conn.getresponse()
            data = resp.read()
            return resp.status, dict(resp.getheaders()), data
        finally:
            conn.close()


def create_collection(node: Node, title: str, files: list[dict]) -> dict:
    status, res = node.api("POST", "/api/catalog/collections/local", {
        "title": title, "files": files})
    if status != 200 or not res.get("ok"):
        raise RuntimeError(f"collection create failed: {status} {res}")
    return res


def publish_post_and_wait(node: Node, body: dict) -> str:
    status, res = node.api("POST", "/api/catalog/posts", body)
    if status != 200 or not res.get("ok"):
        raise RuntimeError(f"post publish failed: {status} {res}")
    post_id = res["id"]
    wait_until(
        lambda: any(e.get("id") == post_id for e in
                    node.api("GET", "/api/catalog/feed?limit=50")[1].get("entries", [])),
        timeout=20, description="post sealed into feed")
    return post_id


def main() -> int:
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_public_export_api.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-public-export-"))
    node = Node(p2ppd, root / "node", trailing_slash=True)
    node_no_url = Node(p2ppd, root / "no-url", public_url=False)
    try:
        node.start()
        node_no_url.start()

        source = root / "source"
        (source / "dir").mkdir(parents=True)
        a_data = bytes((i * 13 + 5) % 256 for i in range(300 * 1024))
        b_data = bytes((i * 29 + 7) % 256 for i in range(300 * 1024))
        a_path = source / "dir" / "a.bin"
        b_path = source / "dir" / "b.bin"
        a_path.write_bytes(a_data)
        b_path.write_bytes(b_data)
        files = [
            {"path": str(a_path), "collection_path": "dir/a.bin",
             "name": "a.bin", "mime": "application/octet-stream", "kind": "file"},
            {"path": str(b_path), "collection_path": "dir/b.bin",
             "name": "b.bin", "mime": "application/octet-stream", "kind": "file"},
        ]
        public_col = create_collection(node, "Public export collection", files)
        cid = public_col["id"]
        check(len(cid) == 64 and public_col.get("block_count") == 3 and
              public_col.get("block_size") == 262144,
              "local multi-file collection has 3 x 256 KiB blocks")

        media_ref = {
            "collection": cid, "path": "dir/a.bin", "name": "a.bin",
            "size": len(a_data), "mime": "application/octet-stream",
            "kind": "file",
        }
        public_post = publish_post_and_wait(node, {
            "text": "public export test #public", "discoverable": True,
            "media": [media_ref],
        })

        # Non-discoverable post must not qualify.
        private_col = create_collection(node, "Non-discoverable collection", files)
        private_cid = private_col["id"]
        private_post = publish_post_and_wait(node, {
            "text": "not discoverable export",
            "discoverable": False,
            "media": [{
                "collection": private_cid, "path": "dir/a.bin", "name": "a.bin",
                "size": len(a_data), "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(private_post != public_post and private_cid != cid,
              "non-discoverable collection/post created separately")

        # Commenter-owned attachment collection (not feed post media) must not qualify.
        comment_col = create_collection(node, "Comment attachment collection", files)
        comment_cid = comment_col["id"]
        status, comment_res = node.api("POST", "/api/catalog/comments", {
            "post_id": public_post, "text": "comment with attachment",
            "media": [{
                "collection": comment_cid, "path": "dir/a.bin",
                "name": "a.bin", "size": len(a_data),
                "mime": "application/octet-stream", "kind": "file",
            }],
        })
        check(status == 200 and comment_res.get("ok"),
              "comment attachment collection published for test")

        status, res = node.api("GET", f"/api/catalog/collections/{cid}/public-export")
        check(status == 404 and "not publicly exported" in res.get("error", ""),
              "unexported collection has no public export metadata")
        status, _headers, _body = node.request(
            "GET", f"/public/collections/{cid}.torrent", token=False)
        check(status == 404, "unexported collection torrent route is 404")

        status, res = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export", {})
        check(status == 400 and "confirm_public" in res.get("error", ""),
              "public export requires explicit confirm_public=true")
        status, res = node.api(
            "POST", f"/api/catalog/collections/{private_cid}/public-export",
            {"confirm_public": True})
        check(status == 400 and "discoverable" in res.get("error", ""),
              "non-discoverable author post is rejected for public export")
        status, res = node.api(
            "POST", f"/api/catalog/collections/{comment_cid}/public-export",
            {"confirm_public": True})
        check(status == 400 and "discoverable" in res.get("error", ""),
              "comment attachment collection is rejected for public export")

        # Missing --public-url configuration guard.
        no_url_col = create_collection(node_no_url, "No URL collection", files[:1])
        no_url_cid = no_url_col["id"]
        publish_post_and_wait(node_no_url, {
            "text": "public no url #public", "discoverable": True,
            "media": [{
                "collection": no_url_cid, "path": "dir/a.bin", "name": "a.bin",
                "size": len(a_data), "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        status, res = node_no_url.api(
            "POST", f"/api/catalog/collections/{no_url_cid}/public-export",
            {"confirm_public": True})
        check(status == 400 and "public_url" in res.get("error", ""),
              "export requires configured public_url")

        # Create export.
        status, exp = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export",
            {"confirm_public": True})
        check(status == 200 and exp.get("ok") and exp.get("public_exported") and
              len(exp.get("infohash", "")) == 40 and
              exp.get("torrent_name") == "peeria-" + cid[:16] and
              exp.get("webseed_url") == f"{node.base}/webseed/{cid}/" and
              exp.get("torrent_url") == f"{node.base}/public/collections/{cid}.torrent" and
              exp.get("piece_length") == 262144 and exp.get("piece_count") == 3 and
              exp.get("total_size") == len(a_data) + len(b_data) and
              exp.get("manifest_infohash") == public_col.get("infohash") and
              "cannot recall" in exp.get("warning", ""),
              "public export created with deterministic mapping metadata")
        infohash = exp["infohash"]
        torrent_name = exp["torrent_name"]
        webseed_url = exp["webseed_url"]
        torrent_url = exp["torrent_url"]
        magnet = exp["magnet"]
        check(magnet.startswith("magnet:?xt=urn:btih:" + infohash) and
              "&dn=" + torrent_name in magnet and
              "&ws=" + urllib.parse.quote(webseed_url, safe="") in magnet,
              "magnet link includes infohash, name and WebSeed")

        status, coll = node.api("GET", f"/api/catalog/collections/{cid}")
        check(status == 200 and coll.get("public_exported") is True and
              coll.get("public_infohash") == infohash,
              "collection detail exposes public export status")
        status, colls = node.api("GET", "/api/catalog/collections?limit=50")
        listed = next((c for c in colls.get("collections", [])
                       if c.get("id") == cid), {})
        check(listed.get("public_exported") is True and
              listed.get("public_infohash") == infohash,
              "collection list exposes public export status")

        # Persisted cached torrent file.
        cache_path = node.dir / "public_exports" / (cid + ".torrent")
        check(cache_path.is_file() and
              stat.S_IMODE(cache_path.stat().st_mode) == 0o600,
              "public torrent cached mode 0600 under data dir")

        # Download .torrent without API token and verify canonical pieces/files.
        status, headers, torrent_bytes = node.request(
            "GET", f"/public/collections/{cid}.torrent", token=False)
        check(status == 200 and
              headers.get("Content-Type", "").startswith("application/x-bittorrent") and
              "attachment" in headers.get("Content-Disposition", ""),
              "public torrent download works without API token")
        torrent, consumed = decode_bencode(torrent_bytes)
        check(consumed == len(torrent_bytes) and isinstance(torrent, dict),
              "downloaded torrent is valid bencode")
        info = torrent[b"info"]
        all_data = a_data + b_data
        expected_pieces = b"".join(
            hashlib.sha1(all_data[i:i + 262144]).digest()
            for i in range(0, len(all_data), 262144)
        )
        check(info[b"name"] == torrent_name.encode() and
              info[b"piece length"] == 262144 and
              info[b"pieces"] == expected_pieces and
              len(info[b"pieces"]) == 3 * 20,
              "torrent info hashes collection blocks in path order")
        tfiles = info[b"files"]
        check(len(tfiles) == 2 and
              tfiles[0][b"length"] == len(a_data) and
              tfiles[0][b"path"] == [b"dir", b"a.bin"] and
              tfiles[1][b"length"] == len(b_data) and
              tfiles[1][b"path"] == [b"dir", b"b.bin"],
              "torrent file layout matches signed collection manifest")
        check(torrent[b"url-list"] == [webseed_url.encode()] and
              hashlib.sha1(encode_bencode(info)).hexdigest() == infohash,
              "torrent WebSeed and infohash verify independently")
        status, headers, body = node.request(
            "HEAD", f"/public/collections/{cid}.torrent", token=False)
        check(status == 200 and body == b"" and
              int(headers.get("Content-Length", "0")) == len(torrent_bytes),
              "public torrent HEAD works")
        status, _headers, _body = node.request(
            "POST", f"/public/collections/{cid}.torrent", token=False)
        check(status == 405, "public torrent route rejects POST")

        # Authentication still required for management API.
        status, _headers, _body = node.request(
            "GET", f"/api/catalog/collections/{cid}/public-export", token=False)
        check(status == 401, "public export management API still requires token")
        status, res = node.api(
            "GET", f"/api/catalog/collections/{cid}/public-export")
        check(status == 200 and res.get("infohash") == infohash,
              "public export metadata endpoint works")

        # WebSeed range serving without token.
        file_url = f"/webseed/{cid}/{torrent_name}/dir/a.bin"
        status, headers, body = node.request("GET", file_url, token=False)
        check(status == 200 and body == a_data and
              headers.get("Accept-Ranges") == "bytes" and
              "Content-Disposition" in headers,
              "WebSeed serves full collection file with download-only headers")
        status, headers, body = node.request("HEAD", file_url, token=False)
        check(status == 200 and body == b"" and
              int(headers.get("Content-Length", "0")) == len(a_data),
              "WebSeed HEAD works")
        status, headers, body = node.raw(
            "GET", file_url, headers={"Range": "bytes=0-15"})
        check(status == 206 and
              headers.get("Content-Range") == f"bytes 0-15/{len(a_data)}" and
              body == a_data[:16],
              "WebSeed byte range request returns 206 slice")
        status, headers, body = node.raw(
            "GET", file_url, headers={"Range": "bytes=-10"})
        check(status == 206 and body == a_data[-10:] and
              headers.get("Content-Range") == f"bytes {len(a_data)-10}-{len(a_data)-1}/{len(a_data)}",
              "WebSeed suffix range request works")
        status, _headers, res = node.request(
            "GET", file_url, token=False, headers={"Range": f"bytes={len(a_data)}-"})
        check(status == 416, "WebSeed out-of-range request returns 416")
        status, _headers, _body = node.request(
            "GET", f"/webseed/{cid}/wrong-name/dir/a.bin", token=False)
        check(status == 404, "WebSeed wrong torrent name is rejected")
        status, _headers, _body = node.request(
            "GET", f"/webseed/{cid}/{torrent_name}/%2E%2E%2Fsecret", token=False)
        check(status == 404, "WebSeed traversal path is rejected")
        status, _headers, _body = node.request(
            "POST", file_url, token=False)
        check(status == 405, "WebSeed route rejects POST")

        # Restart persistence + cached torrent regeneration.
        node.stop()
        cache_path.unlink()
        node.start()
        status, res = node.api(
            "GET", f"/api/catalog/collections/{cid}/public-export")
        check(status == 200 and res.get("infohash") == infohash,
              "public export metadata persists across restart")
        status, _headers, regenerated = node.request(
            "GET", f"/public/collections/{cid}.torrent", token=False)
        check(status == 200 and regenerated == torrent_bytes and cache_path.is_file(),
              "cached torrent regenerates deterministically after restart")
        status, _headers, body = node.request(
            "GET", f"/webseed/{cid}/{torrent_name}/dir/b.bin", token=False)
        check(status == 200 and body == b_data,
              "WebSeed still serves exported collection after restart")

        # Remove export stops serving immediately.
        # BEP-53 selected-file magnet for the exported v1 torrent.
        status, sel = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/magnet",
            {"files": ["dir/a.bin"]})
        check(status == 200 and sel.get("ok") and sel.get("format") == "v1" and
              sel.get("indices") == [0] and
              sel.get("magnet") == magnet + "&so=0",
              "selected-file magnet endpoint adds BEP-53 index for v1 export")
        status, sel = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/magnet",
            {"files": ["dir/a.bin", "dir/b.bin"]})
        check(status == 200 and sel.get("indices") == [0, 1] and
              sel.get("magnet") == magnet + "&so=0-1",
              "selected-file magnet endpoint supports index ranges")
        status, sel = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/magnet",
            {"files": ["missing.bin"]})
        check(status == 400, "selected-file magnet rejects unknown path")
        status, sel = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/magnet",
            {"files": []})
        check(status == 400, "selected-file magnet requires non-empty files")

        status, res = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/remove", {})
        check(status == 200 and res.get("removed") is True and
              "cannot be recalled" in res.get("warning", ""),
              "public export removal succeeds with permanence warning")
        status, res = node.api(
            "GET", f"/api/catalog/collections/{cid}/public-export")
        check(status == 404, "removed export metadata is 404")
        status, _headers, _body = node.request(
            "GET", f"/public/collections/{cid}.torrent", token=False)
        check(status == 404, "removed export torrent route is 404")
        status, _headers, _body = node.request("GET", file_url, token=False)
        check(status == 404, "removed export WebSeed route is 404")
        status, coll = node.api("GET", f"/api/catalog/collections/{cid}")
        check(status == 200 and coll.get("public_exported") is False,
              "collection detail reflects removed export")

        # Re-export as hybrid (BEP-52 v1+v2 with BEP-47 padding alignment).
        status, hyb = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export",
            {"confirm_public": True, "format": "hybrid"})
        check(status == 200 and hyb.get("ok") and
              hyb.get("format") == "hybrid" and
              len(hyb.get("infohash_v1", "")) == 40 and
              len(hyb.get("infohash_v2", "")) == 64 and
              hyb.get("infohash") == hyb.get("infohash_v1") and
              "xt=urn:btih:" + hyb["infohash_v1"] in hyb.get("magnet", "") and
              "xt=urn:btmh:1220" + hyb["infohash_v2"] in hyb.get("magnet", "") and
              hyb.get("piece_count") == 4 and
              hyb.get("selected_file_magnets_supported") is True,
              "hybrid public export returns v1+v2 hashes and aligned piece count")
        status, _headers, hyb_bytes = node.request(
            "GET", f"/public/collections/{cid}.torrent", token=False)
        hyb_torrent, hyb_consumed = decode_bencode(hyb_bytes)
        check(status == 200 and hyb_consumed == len(hyb_bytes) and
              isinstance(hyb_torrent, dict),
              "hybrid torrent downloads as valid bencode")
        hyb_info = hyb_torrent.get(b"info", {})
        hyb_files = hyb_info.get(b"files", [])
        check(hyb_info.get(b"meta version") == 2 and
              b"file tree" in hyb_info and b"pieces" in hyb_info and
              len(hyb_files) == 4 and
              hyb_files[1].get(b"attr") == b"p" and
              hyb_files[3].get(b"attr") == b"p" and
              len(hyb_torrent.get(b"piece layers", {})) == 2 and
              hashlib.sha1(encode_bencode(hyb_info)).hexdigest() ==
                  hyb["infohash_v1"] and
              hashlib.sha256(encode_bencode(hyb_info)).hexdigest() ==
                  hyb["infohash_v2"],
              "hybrid torrent embeds v2 file tree/piece layers and both infohashes")
        status, hyb_sel = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/magnet",
            {"files": ["dir/a.bin", "dir/b.bin"]})
        check(status == 200 and hyb_sel.get("indices") == [0, 2] and
              hyb_sel.get("magnet") == hyb["magnet"] + "&so=0,2",
              "hybrid selected-file magnet accounts for padding indices")

        # Re-export as v2-only (BEP-52 SHA-256 infohash and bt mh magnet).
        status, v2exp = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export",
            {"confirm_public": True, "format": "v2"})
        check(status == 200 and v2exp.get("ok") and
              v2exp.get("format") == "v2" and
              v2exp.get("infohash_v1") == "" and
              len(v2exp.get("infohash_v2", "")) == 64 and
              v2exp.get("infohash") == v2exp.get("infohash_v2") and
              "xt=urn:btmh:1220" + v2exp["infohash_v2"] in v2exp.get("magnet", "") and
              "urn:btih:" not in v2exp.get("magnet", "") and
              v2exp.get("selected_file_magnets_supported") is False,
              "v2-only public export exposes SHA-256 multihash magnet")
        status, _headers, v2_bytes = node.request(
            "GET", f"/public/collections/{cid}.torrent", token=False)
        v2_torrent, v2_consumed = decode_bencode(v2_bytes)
        v2_info = v2_torrent.get(b"info", {}) if isinstance(v2_torrent, dict) else {}
        check(status == 200 and v2_consumed == len(v2_bytes) and
              v2_info.get(b"meta version") == 2 and
              b"file tree" in v2_info and
              b"pieces" not in v2_info and b"files" not in v2_info and
              hashlib.sha256(encode_bencode(v2_info)).hexdigest() ==
                  v2exp["infohash_v2"],
              "v2-only torrent omits v1 fields and hashes info with SHA-256")
        status, sel = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/magnet",
            {"files": ["dir/a.bin"]})
        check(status == 400, "selected-file magnet rejected for v2-only export")
        status, res = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export/remove", {})
        check(status == 200 and res.get("removed") is True,
              "hybrid/v2 export removal succeeds")

        # Unsupported format rejected.
        status, res = node.api(
            "POST", f"/api/catalog/collections/{cid}/public-export",
            {"confirm_public": True, "format": "v9"})
        check(status == 400 and "format" in res.get("error", ""),
              "unknown public export format rejected")

        # Static Web UI wiring.
        web = (Path(__file__).resolve().parent.parent /
               "server/web/index.html").read_text(encoding="utf-8")
        check("catalog-collection-public-export" in web and
              "catalog-collection-public-export-remove" in web and
              "confirm_public: true" in web and
              "Public torrent" in web and
              "never export private or contact-scoped material" in web,
              "Node Web UI exposes explicit public export warning and controls")

        # Invalid public URL rejected at config load.
        bad = subprocess.run(
            [p2ppd, "--data-dir", str(root / "bad-url"),
             "--public-url", "ftp://example.com", "--version"],
            capture_output=True, text=True)
        check(bad.returncode != 0 and "public_url" in bad.stderr,
              "invalid public_url scheme is rejected")
    finally:
        node.stop()
        node_no_url.stop()
    print("test_public_export_api: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
