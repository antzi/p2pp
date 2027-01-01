#!/usr/bin/env python3
"""API integration checks for BEP hardening: Node prune DropBlocks broadcast and
BEP-43 read-only startup flag."""

from __future__ import annotations

import sys
import tempfile
import time
from pathlib import Path

from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def connect_pair(a, b):
    a_pk = a.state()["identity_pk"]
    b_pk = b.state()["identity_pk"]
    a.post("/api/peers/connect", {"pk": b_pk, "host": "127.0.0.1", "port": b.tcp})
    b.post("/api/peers/connect", {"pk": a_pk, "host": "127.0.0.1", "port": a.tcp})


def providers_for(node, collection):
    status, data = node.get("/api/catalog/content/status")
    if status != 200:
        return []
    return [p for p in data.get("providers", [])
            if p.get("collection") == collection]


def main() -> int:
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_bep_hardening_api.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-bep-hardening-"))
    author = Node(p2ppd, root / "author", "author-token")
    node = Node(p2ppd, root / "node", "node-token")
    readonly = Node(p2ppd, root / "readonly", "readonly-token")
    try:
        author.start()
        node.start()
        readonly.start(extra=["--dht-read-only", "--log-level", "info"])
        status, data = readonly.get("/api/health")
        check(status == 200 and data.get("ok") is True,
              "Node starts with --dht-read-only flag")
        log_text = (readonly.data_dir / "peeria.log").read_text(
            encoding="utf-8", errors="replace")
        check("DHT initialized" in log_text and "(read-only)" in log_text,
              "Node config applies BEP-43 read-only mode to the core DHT")

        author_pk = author.state()["identity_pk"]
        node_pk = node.state()["identity_pk"]
        author.post("/api/contacts", {"pk": node_pk, "name": "Node"})
        node.post("/api/contacts", {"pk": author_pk, "name": "Author"})
        connect_pair(author, node)
        wait_until(lambda: int(author.state().get("network", {}).get("peers", 0)) >= 1 and
                   int(node.state().get("network", {}).get("peers", 0)) >= 1,
                   timeout=20, description="author/node connected")

        asset = root / "big-retention.bin"
        asset.write_bytes(bytes((i * 7 + 1) % 256 for i in range(1500 * 1024)))
        status, made = author.post("/api/catalog/collections/local", {
            "title": "DropBlocks source",
            "files": [{
                "path": str(asset), "collection_path": "media/big-retention.bin",
                "name": "big-retention.bin", "mime": "application/octet-stream",
                "kind": "file",
            }],
        })
        cid = made.get("id", "")
        status, post = author.post("/api/catalog/posts", {
            "text": "drop blocks post",
            "media": [{
                "collection": cid, "path": "media/big-retention.bin",
                "name": "big-retention.bin", "size": asset.stat().st_size,
                "mime": "application/octet-stream", "kind": "file",
            }],
        })
        post_id = post.get("id", "")
        check(status == 200 and len(cid) == 64 and len(post_id) == 64,
              "author publishes large collection and post")
        wait_until(lambda: any(
            e.get("id") == post_id
            for e in node.get("/api/catalog/feed?limit=20")[1].get("entries", [])),
            timeout=25, description="node receives post")
        wait_until(lambda: node.get(
            "/api/catalog/collections/" + cid)[1].get("blocks_known") is True,
            timeout=25, description="node receives collection manifest")
        status, _ = node.post(
            "/api/catalog/collections/" + cid + "/fetch", {})
        check(status == 200, "node requests full collection fetch")
        col_info = lambda: node.get("/api/catalog/collections/" + cid)[1]
        wait_until(lambda: col_info().get("blocks_present", 0) >=
                   col_info().get("block_count", 1),
                   timeout=25, description="node downloads collection blocks")
        wait_until(lambda: any(
            p.get("provider") == node_pk
            for p in providers_for(author, cid)),
            timeout=20, description="author learns node as block provider")

        status, _ = node.post("/api/retention/override", {
            "scope": "post", "id": post_id, "stop_seeding": True,
            "auto_fetch": False})
        check(status == 200, "node marks downloaded collection evictable")
        status, res = node.post("/api/settings", {"cache_quota_mb": 1})
        check(status == 200 and res.get("cache_pruned", 0) >= 1,
              "lowering cache quota prunes downloaded collection")
        wait_until(lambda: not any(
            p.get("provider") == node_pk
            for p in providers_for(author, cid)),
            timeout=20, description="drop_blocks eviction notice removes stale provider hint")
        check(not providers_for(author, cid),
              "author no longer schedules blocks from the evicted provider")
    finally:
        author.stop()
        node.stop()
        readonly.stop()
    print("test_bep_hardening_api: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
