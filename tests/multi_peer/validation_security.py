#!/usr/bin/env python3
"""Redesign-only validation: API input validation and traversal/security checks."""

from __future__ import annotations

import argparse
import json
import sys
import urllib.error
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import Cluster, PeerError  # noqa: E402


def check(condition, message):
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def expect_status(node, method, path, body, status, description):
    try:
        if isinstance(body, (bytes, bytearray)):
            node.raw_post(path, bytes(body), "application/json")
        elif body is not None:
            node.api(method, path, body)
        else:
            node.api(method, path)
    except Exception as exc:  # ApiError
        got = getattr(exc, "status", None)
        if got != status:
            raise PeerError(
                f"{description}: expected HTTP {status}, got {got}: {exc}") from None
        print(f"  ok: {description} (HTTP {got})", flush=True)
        return
    raise PeerError(f"expected HTTP {status} for {description}")


def raw_http_status(url, headers=None):
    req = urllib.request.Request(url, headers=headers or {})
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    args = parser.parse_args()
    cluster = Cluster(args.p2ppd)
    try:
        node = cluster.add_node("Security-Node", role="author",
                                extra_args=["--no-lan-discovery"])
        node.start()
        asset = cluster.root / "security-asset.bin"
        data = bytes((i * 23 + 5) % 256 for i in range(300 * 1024))
        asset.write_bytes(data)
        empty = cluster.root / "empty.bin"
        empty.write_bytes(b"")
        made = node.post("/api/catalog/collections/local", {
            "title": "Security Collection",
            "files": [{
                "path": str(asset),
                "collection_path": "media/asset.bin",
                "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        check(made.get("ok") and made.get("block_count", 0) >= 2,
              "valid collection created for security checks")
        cid = made["id"]
        base = node.base_url

        # Path traversal / encoding probes on the file serving route.
        for probe in [
            f"/api/catalog/collections/{cid}/files/..%2F..%2Fetc%2Fpasswd",
            f"/api/catalog/collections/{cid}/files/%2e%2e%2fsecret",
            f"/api/catalog/collections/{cid}/files/media/%2e%2e/%2e%2e/etc/passwd",
            f"/api/catalog/collections/{cid}/files/..%5C..%5Cetc%5Cpasswd",
            f"/api/catalog/collections/{cid}/files/%00",
        ]:
            status, _ = raw_http_status(base + probe)
            check(status in (400, 404), f"file traversal probe rejected ({status})")
        status, body = raw_http_status(
            base + f"/api/catalog/collections/{cid}/files/media/asset.bin")
        check(status == 200 and body == data,
              "legitimate collection file download still works")

        # HTTP Range validation.
        status, body = raw_http_status(
            base + f"/api/catalog/collections/{cid}/files/media/asset.bin",
            {"Range": "bytes=0-5"})
        check(status == 206 and body == data[:6], "valid range returns partial content")
        status, body = raw_http_status(
            base + f"/api/catalog/collections/{cid}/files/media/asset.bin",
            {"Range": "bytes=-5"})
        check(status == 206 and body == data[-5:], "suffix range returns tail bytes")
        status, _ = raw_http_status(
            base + f"/api/catalog/collections/{cid}/files/media/asset.bin",
            {"Range": "bytes=999999999-"})
        check(status == 416, "out-of-bounds range rejected with 416")

        # Collection creation rejects unsafe paths, duplicates, empty files and
        # oversized metadata.
        for i, bad_path in enumerate([
            "../escape.bin", "/absolute.bin", "a/../b.bin", "a\\b.bin", "dup.bin",
        ]):
            files = [{
                "path": str(asset),
                "collection_path": bad_path,
                "mime": "application/octet-stream",
                "kind": "file",
            }]
            if bad_path == "dup.bin":
                files.append(dict(files[0]))
            expect_status(node, "POST", "/api/catalog/collections/local",
                          {"title": f"bad-{i}", "files": files}, 400,
                          f"unsafe/duplicate collection path rejected ({bad_path})")
        expect_status(node, "POST", "/api/catalog/collections/local", {
            "title": "empty-file",
            "files": [{
                "path": str(empty),
                "collection_path": "media/empty.bin",
                "kind": "file",
            }],
        }, 400, "empty collection source file rejected")
        expect_status(node, "POST", "/api/catalog/collections/local", {
            "title": "T" * 2048,
            "files": [{
                "path": str(asset),
                "collection_path": "media/asset.bin",
                "kind": "file",
            }],
        }, 400, "oversized collection title rejected")

        # Tampered / malformed collection manifest import.
        manifest = node.collection_status(cid)["collection"]
        tampered = json.loads(json.dumps(manifest))
        tampered["sig"] = ("0" if tampered["sig"][0] != "0" else "1") + \
            tampered["sig"][1:]
        expect_status(node, "POST", "/api/catalog/collections",
                      json.dumps(tampered).encode(), 400,
                      "tampered collection manifest signature rejected")
        bad_json = json.loads(json.dumps(manifest))
        bad_json["files"][0]["path"] = "../escape.bin"
        bad_json["id"] = "0" * 64
        expect_status(node, "POST", "/api/catalog/collections",
                      json.dumps(bad_json).encode(), 400,
                      "malformed collection manifest rejected")
        expect_status(node, "POST", "/api/catalog/collections",
                      b"{not-json", 400, "malformed collection JSON rejected")

        # Catalog feed entry input validation.
        expect_status(node, "POST", "/api/catalog/posts",
                      {"text": "x" * (300 * 1024)}, 400,
                      "oversized feed post text rejected")
        expect_status(node, "POST", "/api/catalog/posts", {
            "text": "bad media",
            "media": [{"collection": "short", "path": "media/a", "name": "a"}],
        }, 400, "invalid feed media collection id rejected")
        expect_status(node, "POST", "/api/catalog/posts", {
            "text": "bad media path",
            "media": [{
                "collection": cid, "path": "../escape.bin", "name": "a",
                "size": 1, "mime": "application/octet-stream", "kind": "file",
            }],
        }, 400, "unsafe feed media path rejected")
        expect_status(node, "POST", "/api/catalog/reactions",
                      {"post_id": "not-a-post", "reaction": "❤️"}, 400,
                      "invalid reaction post id rejected")
        expect_status(node, "POST", "/api/catalog/reactions",
                      {"post_id": "a" * 64, "reaction": "x" * 65}, 400,
                      "oversized reaction rejected")
        expect_status(node, "POST", "/api/catalog/profile",
                      {"name": ""}, 400, "empty profile name rejected")
        expect_status(node, "POST", "/api/catalog/profile",
                      {"name": "p" * 129}, 400, "oversized profile name rejected")

        # Worker enrollment validation: roles and independent cert requirements.
        fake_device = "ab" * 32
        expect_status(node, "POST", "/api/workers", {
            "id": "bad-role", "device_pk": fake_device,
            "endpoints": ["tcp://127.0.0.1:6881"], "roles": "control",
        }, 400, "worker enrollment rejects privileged/non-serve role")
        expect_status(node, "POST", "/api/workers", {
            "id": "no-cert", "identity_pk": "cd" * 32,
            "device_pk": fake_device,
            "endpoints": ["tcp://127.0.0.1:6881"], "roles": "content",
        }, 400, "independent worker without certificate rejected")
        expect_status(node, "POST", "/api/workers", {
            "id": "bad-cert", "identity_pk": "cd" * 32,
            "device_pk": fake_device,
            "device_cert": "peeria-device-cert-v1.tampered",
            "endpoints": ["tcp://127.0.0.1:6881"], "roles": "content",
        }, 400, "independent worker with invalid certificate rejected")

        # Node remains healthy after all rejected requests.
        check(node.get("/api/health")["ok"] and
              node.collection_file_bytes(cid, "media/asset.bin") == data,
              "node remains healthy with intact collection after invalid input")
        print("validation_security: all checks passed", flush=True)
        return 0
    finally:
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_security error: {exc}", file=sys.stderr)
        sys.exit(1)
