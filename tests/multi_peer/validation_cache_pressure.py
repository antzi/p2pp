#!/usr/bin/env python3
"""Redesign-only validation: cache-quota pressure and authored collection safety."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import Cluster, PeerError, wait_until  # noqa: E402


def check(condition, message):
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    args = parser.parse_args()
    cluster = Cluster(args.p2ppd)
    try:
        author = cluster.add_node("Cache-Author", role="author",
                                  extra_args=["--no-lan-discovery"])
        collector = cluster.add_node("Cache-Collector", role="collector",
                                     extra_args=["--no-lan-discovery"])
        cluster.start_all()
        author_pk = author.identity_pk()
        collector_pk = collector.identity_pk()
        author.connect_mutual(collector)
        author.connect_contact_addr(collector_pk, "127.0.0.1",
                                    collector.listen_port)
        collector.connect_contact_addr(author_pk, "127.0.0.1",
                                       author.listen_port)
        author.wait_peers(1, timeout=30)
        collector.wait_peers(1, timeout=30)

        collections = []
        for idx in range(5):
            data = bytes((i * 31 + idx * 7) % 256 for i in range(300 * 1024))
            asset = cluster.root / f"cache-asset-{idx}.bin"
            asset.write_bytes(data)
            made = author.post("/api/catalog/collections/local", {
                "title": f"Cache Pressure Collection {idx}",
                "files": [{
                    "path": str(asset),
                    "collection_path": f"media/cache-{idx}.bin",
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            check(made.get("ok") and made.get("block_count", 0) >= 2,
                  f"author created collection {idx}")
            author.post("/api/catalog/posts", {
                "text": f"cache pressure post {idx}",
                "media": [{
                    "collection": made["id"],
                    "path": f"media/cache-{idx}.bin",
                    "name": f"cache-{idx}.bin",
                    "size": len(data),
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            collections.append({
                "id": made["id"],
                "path": f"media/cache-{idx}.bin",
                "data": data,
            })
        wait_until(
            lambda: (lambda f: any(h.get("author") == author_pk and
                                   h.get("head_seq", 0) >= 5
                                   for h in f.get("heads", [])))(
                author.get("/api/catalog/feed?limit=1")),
            timeout=20, description="author feed sealed")

        for col in collections:
            collector.wait_collection_known(col["id"], timeout=30)
            got = collector.fetch_collection(col["id"])
            check(got.get("ok"), f"collector requested {col['id'][:8]}")
            collector.wait_collection_complete(col["id"], timeout=35)
        total_bytes = 5 * 300 * 1024
        state = collector.state()
        check(state["cache"]["used_bytes"] >= total_bytes,
              "collector cache holds all five fetched collections")

        # Authored collections are protected even under a tiny cache quota.
        author.post("/api/settings", {"cache_quota_mb": 1})
        auth_prune = author.post("/api/cache/prune", {})
        check(auth_prune.get("ok") and auth_prune.get("removed") == 0,
              "cache prune never evicts locally authored collections")
        for col in collections:
            check(author.collection_file_bytes(col["id"], col["path"]) == col["data"],
                  "authored collection remains served after quota prune")

        # Collector: pin one collection, enforce 1 MiB quota, prune pressure.
        pinned = collections[2]
        pin = collector.post(f"/api/catalog/collections/{pinned['id']}/pin",
                             {"pinned": True})
        check(pin.get("ok") and pin.get("pinned") is True,
              "collector pins one collection before pressure prune")
        settings = collector.post("/api/settings", {"cache_quota_mb": 1})
        check(settings.get("ok") and settings.get("cache_pruned", 0) >= 1,
              "setting cache quota triggers prune of unpinned collections")
        prune = collector.post("/api/cache/prune", {})
        check(prune.get("ok"), "explicit cache prune succeeds under pressure")
        state = collector.state()
        check(state["cache"]["used_bytes"] <= 1024 * 1024,
              "cache usage returns under 1 MiB quota")
        check(state["cache"]["pinned_count"] >= 1,
              "pinned count reflects surviving pinned collection")
        pinned_status = collector.collection_status(pinned["id"])
        check(pinned_status.get("blocks_present") == pinned_status.get("block_count"),
              "pinned collection survives quota pruning intact")
        check(collector.collection_file_bytes(pinned["id"], pinned["path"]) ==
              pinned["data"],
              "pinned collection remains downloadable after prune")
        evicted = [c for c in collections
                   if c["id"] != pinned["id"] and
                   collector.collection_status(c["id"]).get("blocks_present") == 0]
        check(len(evicted) >= 1,
              "unpinned collections were evicted to satisfy quota")
        evicted_col = evicted[0]
        check(collector.collection_file_bytes(evicted_col["id"],
                                              evicted_col["path"]) is None,
              "evicted collection no longer served from cache")

        # Re-fetch an evicted collection to push usage above quota again, then
        # unpin the formerly pinned collection and prune under pressure.
        collector.fetch_collection(evicted_col["id"])
        collector.wait_collection_complete(evicted_col["id"], timeout=35)
        check(collector.state()["cache"]["used_bytes"] > 1024 * 1024,
              "refetching collection recreates quota pressure")
        collector.post(f"/api/catalog/collections/{pinned['id']}/pin",
                       {"pinned": False})
        prune2 = collector.post("/api/cache/prune", {})
        check(prune2.get("ok") and prune2.get("removed", 0) >= 1,
              "unpinned collection can then be pruned under quota pressure")
        state2 = collector.state()
        check(state2["cache"]["used_bytes"] <= 1024 * 1024 and
              state2["cache"]["pinned_count"] == 0,
              "quota prune evicts unpinned data and clears pinned count")
        remaining = [c for c in collections
                     if collector.collection_status(c["id"]).get("blocks_present", 0) > 0]
        check(len(remaining) <= 3,
              "quota pressure bounds remaining cached collection count")
        print("validation_cache_pressure: all checks passed", flush=True)
        return 0
    finally:
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_cache_pressure error: {exc}", file=sys.stderr)
        sys.exit(1)
