#!/usr/bin/env python3
"""Redesign-only validation: burst catalog publishing and pagination scale.

This is intentionally not part of routine CTest. Run it during protocol or
infrastructure redesign validation via scripts/validate-redesign.sh.
"""

from __future__ import annotations

import argparse
import sys
import time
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
    parser.add_argument("--posts", type=int, default=150)
    args = parser.parse_args()
    count = max(1, args.posts)
    cluster = Cluster(args.p2ppd)
    try:
        node = cluster.add_node("Burst-Node", role="author",
                                extra_args=["--no-lan-discovery"])
        node.start()
        started = time.time()
        for i in range(count):
            node.post("/api/catalog/posts", {"text": f"burst catalog post {i}"})
        elapsed = time.time() - started
        rate = count / max(elapsed, 0.001)
        print(f"  published {count} catalog posts in {elapsed:.2f}s ({rate:.1f}/s)",
              flush=True)
        check(rate >= 10.0, "catalog publishing keeps up with burst rate")
        wait_until(
            lambda: (lambda f: f["heads"] and f["heads"][0]["head_seq"] == count)(
                node.get("/api/catalog/feed?limit=1")),
            timeout=15, description="batched catalog segment sealing")
        check(True, "burst posts sealed into batched catalog segments")

        entries = []
        cursor = None
        pages = 0
        while True:
            path = "/api/catalog/feed?limit=50"
            if cursor:
                path += f"&before_ts={cursor['ts']}&before_id={cursor['id']}"
            page = node.get(path)
            pages += 1
            entries.extend(page.get("entries", []))
            cursor = page.get("next")
            if not cursor:
                break
            if pages > count + 5:
                raise PeerError("pagination did not terminate")
        check(len(entries) == count, f"pagination returned all {count} entries")
        check(len({e.get("id") for e in entries}) == count,
              "paginated catalog entries have unique content ids")
        feed = node.get("/api/catalog/feed?limit=1")
        check(feed["heads"] and feed["heads"][0]["head_seq"] == count,
              "catalog head advances to expected sequence")
        state = node.state()
        check(len(state.get("torrents", [])) == 0,
              "burst catalog posts created no torrent slots")

        node.restart()
        node.wait_healthy()
        feed_after = node.get("/api/catalog/feed?limit=1")
        check(feed_after["heads"] and feed_after["heads"][0]["head_seq"] == count,
              "catalog head and segments persist across restart")
        state = node.state()
        check(len(state.get("torrents", [])) == 0,
              "restart preserves zero torrent slots for catalog posts")
        print("validation_burst: all checks passed", flush=True)
        return 0
    finally:
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_burst error: {exc}", file=sys.stderr)
        sys.exit(1)
