#!/usr/bin/env python3
"""API integration checks for BEP-32/45/46 connectivity: dual-stack node
sockets, IPv6 peer transport, multi-address bracketed IPv6 BEP-46 identity
record advertising, and endpoints/API validation."""

from __future__ import annotations

import socket
import sys
import tempfile
from pathlib import Path

from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def ipv6_loopback_available() -> bool:
    if not socket.has_ipv6:
        return False
    try:
        s = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
        s.bind(("::1", 0))
        s.close()
        return True
    except OSError:
        return False


def main() -> int:
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_bep_connectivity_api.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    has_v6 = ipv6_loopback_available()
    root = Path(tempfile.mkdtemp(prefix="peeria-bep-connectivity-"))
    advertise = "[2001:db8::1]:38881,[2001:db8::2]:38882"
    author = Node(p2ppd, root / "author", "author-token")
    node = Node(p2ppd, root / "node", "node-token")
    try:
        author.start([
            "--log-level", "debug",
            "--advertise-addrs", advertise,
        ])
        node.start(["--log-level", "debug"])

        author_log = lambda: (author.data_dir / "peeria.log").read_text(
            encoding="utf-8", errors="replace")
        node_log = lambda: (node.data_dir / "peeria.log").read_text(
            encoding="utf-8", errors="replace")

        wait_until(lambda: "bep46: publishing identity record addrs=" in author_log(),
                   timeout=15, description="BEP-46 identity record published")
        alog = author_log()
        check(advertise.split(",")[0] in alog and advertise.split(",")[1] in alog,
              "BEP-46 identity record advertises multiple bracketed IPv6 addresses")
        if has_v6:
            check("IPv6 DHT socket enabled on UDP port" in alog and
                  "IPv6 TCP listener enabled on port" in alog and
                  "DHT initialized" in alog and "(dual-stack)" in alog,
                  "Node starts dual-stack IPv4+IPv6 DHT and TCP sockets")
        else:
            check("IPv6 DHT unavailable" in alog and
                  "IPv6 TCP listener unavailable" in alog and
                  "DHT initialized" in alog and "(IPv4-only)" in alog,
                  "Node degrades cleanly to IPv4-only when IPv6 is unavailable")
            print("test_bep_connectivity_api: all checks passed (IPv6 unavailable)")
            return 0

        apk = author.state()["identity_pk"]
        bpk = node.state()["identity_pk"]
        author.post("/api/contacts", {"pk": bpk, "name": "Node"})
        node.post("/api/contacts", {"pk": apk, "name": "Author"})

        status, res = author.post("/api/peers/connect", {
            "pk": bpk, "addr": f"[::1]:{node.tcp}",
        })
        check(status == 200 and res.get("ok") is True,
              "Node API accepts bracketed IPv6 addr for peer connect")
        status, res = node.post("/api/peers/connect", {
            "pk": apk, "host": "::1", "port": author.tcp,
        })
        check(status == 200 and res.get("ok") is True,
              "Node API accepts IPv6 literal host for peer connect")
        status, _ = author.post("/api/peers/connect", {
            "pk": bpk, "addr": f"::1:{node.tcp}",
        })
        check(status == 400,
              "Node API rejects ambiguous unbracketed IPv6 endpoint")

        wait_until(lambda: int(author.state().get("network", {}).get("peers", 0)) >= 1 and
                   int(node.state().get("network", {}).get("peers", 0)) >= 1,
                   timeout=20, description="IPv6 peers connected")
        wait_until(lambda: "accepted peer from [::1]:" in author_log() and
                   "connecting to [::1]:" in node_log() and
                   "reported identity" in author_log() and
                   "reported identity" in node_log(),
                   timeout=20, description="IPv6 TCP listener/connect and handshake")
        check(True, "Peers connect and authenticate over IPv6 loopback transport")

        # Verify catalog announcement and content block exchange work over the
        # IPv6 peer connection.
        asset = root / "ipv6-media.bin"
        asset.write_bytes(bytes((i * 13 + 7) % 256 for i in range(300 * 1024)))
        status, made = author.post("/api/catalog/collections/local", {
            "title": "IPv6 transport collection",
            "files": [{
                "path": str(asset), "collection_path": "media/ipv6-media.bin",
                "name": "ipv6-media.bin", "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        cid = made.get("id", "")
        status, post = author.post("/api/catalog/posts", {
            "text": "post over IPv6",
            "media": [{
                "collection": cid, "path": "media/ipv6-media.bin",
                "name": "ipv6-media.bin", "size": asset.stat().st_size,
                "mime": "application/octet-stream", "kind": "file",
            }],
        })
        post_id = post.get("id", "")
        check(status == 200 and len(cid) == 64 and len(post_id) == 64,
              "Author publishes catalog collection and post")
        wait_until(lambda: any(
            e.get("id") == post_id
            for e in node.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=25, description="post delivered over IPv6")
        wait_until(lambda: node.get(
            "/api/catalog/collections/" + cid)[1].get("blocks_known") is True,
            timeout=25, description="collection manifest delivered over IPv6")
        status, _ = node.post(
            "/api/catalog/collections/" + cid + "/fetch", {})
        check(status == 200, "Node requests collection fetch over IPv6")
        col_info = lambda: node.get("/api/catalog/collections/" + cid)[1]
        wait_until(lambda: col_info().get("blocks_present", 0) >=
                   col_info().get("block_count", 1),
                   timeout=25, description="collection blocks fetched over IPv6")
        check(True, "Catalog/feed and content blocks flow over IPv6 peer transport")
    finally:
        author.stop()
        node.stop()
    print("test_bep_connectivity_api: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
