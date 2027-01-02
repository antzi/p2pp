#!/usr/bin/env python3
"""API checks for opt-in public-only fallback block fetch from legacy WebSeed
swarms; every fetched block must verify against the signed collection manifest."""

from __future__ import annotations

import http.server
import sys
import tempfile
import threading
from pathlib import Path

from test_public_export_api import (
    Node,
    check,
    create_collection,
    publish_post_and_wait,
    wait_until,
)
from test_recovery_workflow import free_port


def connect_nodes(a, b):
    a_pk = a.api("GET", "/api/state")[1]["identity_pk"]
    b_pk = b.api("GET", "/api/state")[1]["identity_pk"]
    a.api("POST", "/api/contacts", {"pk": b_pk, "name": "Peer"})
    b.api("POST", "/api/contacts", {"pk": a_pk, "name": "Peer"})
    status, res = a.api("POST", "/api/peers/connect", {
        "pk": b_pk, "host": "127.0.0.1", "port": b.tcp})
    check(status == 200 and res.get("ok"), "initiator peer connect succeeds")
    status, res = b.api("POST", "/api/peers/connect", {
        "pk": a_pk, "host": "127.0.0.1", "port": a.tcp})
    check(status == 200 and res.get("ok"), "responder peer connect succeeds")
    wait_until(lambda: int(a.api("GET", "/api/state")[1].get("network", {})
                           .get("peers", 0)) >= 1 and
               int(b.api("GET", "/api/state")[1].get("network", {})
                   .get("peers", 0)) >= 1,
               timeout=20, description="nodes connected")


class TamperedHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        range_header = self.headers.get("Range", "")
        if not range_header.startswith("bytes=") or "-" not in range_header:
            self.send_response(400)
            self.end_headers()
            return
        start_s, end_s = range_header[6:].split("-", 1)
        start, end = int(start_s), int(end_s)
        size = max(1, end - start + 1)
        body = bytes([0xA5]) * size
        self.send_response(206)
        self.send_header("Content-Length", str(size))
        self.send_header("Content-Range",
                         f"bytes {start}-{end}/{max(end + 1, size)}")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        pass


def main() -> int:
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_public_fallback_api.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-public-fallback-"))
    author = Node(p2ppd, root / "author", token="author-token")
    follower = Node(p2ppd, root / "follower", token="follower-token")
    tampered = None
    try:
        author.start()
        follower.start(["--allow-private-relays"])
        connect_nodes(author, follower)

        source = root / "source"
        source.mkdir(parents=True)
        a_data = bytes((i * 17 + 3) % 256 for i in range(280 * 1024))
        b_data = bytes((i * 31 + 9) % 256 for i in range(280 * 1024))
        a_path = source / "a.bin"
        b_path = source / "b.bin"
        a_path.write_bytes(a_data)
        b_path.write_bytes(b_data)
        files = [
            {"path": str(a_path), "collection_path": "pub/a.bin",
             "name": "a.bin", "mime": "application/octet-stream", "kind": "file"},
            {"path": str(b_path), "collection_path": "pub/b.bin",
             "name": "b.bin", "mime": "application/octet-stream", "kind": "file"},
        ]
        public_col = create_collection(author, "Fallback collection", files)
        cid = public_col["id"]
        check(public_col.get("block_count") == 3 and
              public_col.get("block_size") == 262144,
              "author creates three-block public collection")
        post_id = publish_post_and_wait(author, {
            "text": "fallback public post #public", "discoverable": True,
            "media": [{"collection": cid, "path": "pub/a.bin",
                       "name": "a.bin", "size": len(a_data),
                       "mime": "application/octet-stream", "kind": "file"}],
        })
        wait_until(lambda: any(
            e.get("id") == post_id for e in
            follower.api("GET", "/api/catalog/feed?limit=50")[1].get("entries", [])),
            timeout=25, description="follower receives public post")
        wait_until(lambda: follower.api(
            "GET", f"/api/catalog/collections/{cid}")[1].get("blocks_known") is True,
            timeout=25, description="follower receives collection manifest")
        col_state = follower.api(
            "GET", f"/api/catalog/collections/{cid}")[1]
        check(col_state.get("blocks_present") == 0,
              "follower has signed manifest and block index without blocks")

        # Explicit public export on author makes WebSeed/torrent available.
        export_status, exp = author.api(
            "POST", f"/api/catalog/collections/{cid}/public-export",
            {"confirm_public": True})
        check(export_status == 200 and exp.get("ok"),
              "author explicitly exports public collection")
        webseed = author.base + f"/webseed/{cid}/"
        torrent_url = author.base + f"/public/collections/{cid}.torrent"

        # Public fallback cannot use loopback/private URLs without explicit
        # operator opt-in (author does not allow private relays).
        status, res = author.api(
            "POST", f"/api/catalog/collections/{cid}/public-fetch",
            {"webseed": webseed})
        check(status == 400 and
              ("private" in res.get("error", "").lower() or
               "local" in res.get("error", "").lower() or
               "blocked" in res.get("error", "").lower()),
              "public fallback blocks private/loopback WebSeed by default")

        # Non-discoverable collection is never eligible for public fallback.
        private_col = create_collection(author, "Private fallback", files)
        private_cid = private_col["id"]
        publish_post_and_wait(author, {
            "text": "not discoverable fallback", "discoverable": False,
            "media": [{"collection": private_cid, "path": "pub/a.bin",
                       "name": "a.bin", "size": len(a_data),
                       "mime": "application/octet-stream", "kind": "file"}],
        })
        status, res = author.api(
            "POST", f"/api/catalog/collections/{private_cid}/public-fetch",
            {"webseed": f"https://node.example/webseed/{private_cid}/"})
        check(status == 400 and "discoverable" in res.get("error", ""),
              "non-discoverable collection rejected for public fallback")

        # Tampered legacy WebSeed data fails signed-manifest verification and
        # is never stored.
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0),
                                                 TamperedHandler)
        tampered = server
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        bad_webseed = f"http://127.0.0.1:{server.server_address[1]}/"
        status, res = follower.api(
            "POST", f"/api/catalog/collections/{cid}/public-fetch",
            {"webseed": bad_webseed, "files": ["pub/a.bin"]})
        check(status == 400 and "verification" in res.get("error", ""),
              "tampered public fallback block rejected by manifest verification")
        after_bad = follower.api("GET", f"/api/catalog/collections/{cid}")[1]
        check(after_bad.get("blocks_present") == 0,
              "unverified fallback block was not stored")
        server.shutdown()
        server.server_close()
        tampered = None

        # Valid fallback through legacy torrent metadata -> WebSeed url-list.
        status, res = follower.api(
            "POST", f"/api/catalog/collections/{cid}/public-fetch",
            {"torrent_url": torrent_url, "files": ["pub/a.bin"]})
        check(status == 200 and res.get("ok") and
              res.get("verified") is True and
              res.get("requested_blocks") == 2 and
              res.get("fetched_blocks") == 2 and
              res.get("blocks_present") == 2 and
              res.get("webseed_url") == webseed and
              res.get("torrent_url") == torrent_url,
              "public fallback resolves torrent url-list and fetches file blocks")
        coll = follower.api("GET", f"/api/catalog/collections/{cid}")[1]
        check(coll.get("blocks_present") == 2,
              "follower persisted verified fallback blocks")
        status, _headers, body = follower.request(
            "GET", f"/api/catalog/collections/{cid}/files/pub/a.bin")
        check(status == 200 and body == a_data,
              "follower serves verified fallback file bytes")

        # Fetch remaining file blocks via explicit WebSeed, then verify full file.
        status, res = follower.api(
            "POST", f"/api/catalog/collections/{cid}/public-fetch",
            {"webseed": webseed, "files": ["pub/b.bin"]})
        check(status == 200 and res.get("ok") and
              res.get("requested_blocks") == 1 and
              res.get("fetched_blocks") == 1 and
              res.get("blocks_present") == 3,
              "public fallback explicit WebSeed fetches remaining boundary block")
        status, _headers, body_b = follower.request(
            "GET", f"/api/catalog/collections/{cid}/files/pub/b.bin")
        check(status == 200 and body_b == b_data,
              "follower serves second verified fallback file")
        # No more missing blocks: idempotent no-op.
        status, res = follower.api(
            "POST", f"/api/catalog/collections/{cid}/public-fetch",
            {"webseed": webseed})
        check(status == 200 and res.get("requested_blocks") == 0 and
              res.get("fetched_blocks") == 0,
              "public fallback is idempotent when collection complete")

        # Without explicit source, local public export can be used on exporter.
        # Author collection is already complete, so this is a valid no-op that
        # exercises the local-export fallback branch.
        author.stop()
        author.start(["--allow-private-relays"])
        status, res = author.api(
            "POST", f"/api/catalog/collections/{cid}/public-fetch", {})
        check(status == 200 and res.get("requested_blocks") == 0,
              "public fallback can resolve local public export source")
    finally:
        if tampered is not None:
            tampered.shutdown()
            tampered.server_close()
        author.stop()
        follower.stop()
    print("test_public_fallback_api: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
