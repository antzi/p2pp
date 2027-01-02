#!/usr/bin/env python3
"""API/integration checks for opt-in BEP-29 uTP transport (shared and
dedicated UDP sockets, TCP fallback) and BEP-55 holepunch extension."""

from __future__ import annotations

import sys
import tempfile
import time
from pathlib import Path

from test_public_export_api import (
    Node,
    check,
    create_collection,
    publish_post_and_wait,
    wait_until,
)


def add_contact(node, pk, name="Peer"):
    status, res = node.api("POST", "/api/contacts", {"pk": pk, "name": name})
    if status != 200 or not res.get("ok"):
        raise RuntimeError(f"contact add failed: {status} {res}")


def node_log(node):
    return (node.dir / "peeria.log").read_text(encoding="utf-8",
                                               errors="replace")


def connect(a, b):
    a_pk = a.api("GET", "/api/state")[1]["identity_pk"]
    b_pk = b.api("GET", "/api/state")[1]["identity_pk"]
    add_contact(a, b_pk)
    add_contact(b, a_pk)
    status, res = a.api("POST", "/api/peers/connect", {
        "pk": b_pk, "host": "127.0.0.1", "port": b.tcp})
    check(status == 200 and res.get("ok"),
          "uTP peer connect request succeeds")
    return a_pk, b_pk


def peers(node):
    return int(node.api("GET", "/api/state")[1].get("network", {})
               .get("peers", 0))


def main() -> int:
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_utp_api.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-utp-"))

    # 1) Shared DHT/uTP UDP socket, uTP transport, bulk catalog transfer and
    #    extension advertisement only when uTP is enabled.
    a = Node(p2ppd, root / "utp-a", token="utp-a", public_url=False)
    b = Node(p2ppd, root / "utp-b", token="utp-b", public_url=False)
    a.udp = a.tcp
    b.udp = b.tcp
    try:
        a.start(["--utp", "--log-level", "debug"])
        b.start(["--utp", "--log-level", "debug"])
        wait_until(lambda: "uTP transport enabled on UDP port" in node_log(a)
                   and "(shared with DHT socket)" in node_log(a) and
                   "uTP transport enabled on UDP port" in node_log(b) and
                   "(shared with DHT socket)" in node_log(b),
                   timeout=15, description="uTP shared sockets enabled")
        check("DHT initialized" in node_log(a),
              "uTP shares the DHT UDP socket when ports match")
        status, diag = a.api("GET", "/api/network/diagnostics")
        check(status == 200 and diag.get("ok") and diag.get("utp_enabled") is True and
              diag.get("utp_shared_dht") is True and
              diag.get("listen_port") == a.tcp and
              diag.get("dht_port") == a.tcp and
              isinstance(diag.get("dht"), dict) and
              isinstance(diag.get("cache"), dict),
              "network diagnostics API reports shared uTP/DHT transport state")

        apk, bpk = connect(a, b)
        wait_until(lambda: peers(a) >= 1 and peers(b) >= 1,
                   timeout=20, description="uTP peers connected")
        wait_until(lambda: "uTP connected to 127.0.0.1:" in node_log(a) and
                   "accepted uTP peer from 127.0.0.1:" in node_log(b) and
                   "reported identity" in node_log(a) and
                   "reported identity" in node_log(b),
                   timeout=20, description="uTP handshake")
        check("falling back to TCP" not in node_log(a),
              "both uTP-capable peers stay on uTP")
        wait_until(lambda: "peer ext handshake:" in node_log(a) and
                   "holepunch=8" in node_log(a) and
                   "peer ext handshake:" in node_log(b) and
                   "holepunch=8" in node_log(b),
                   timeout=10, description="holepunch extension advertised")

        # Bulk signed collection transfer over the uTP bridge.
        source = root / "source"
        source.mkdir(parents=True)
        data = bytes((i * 37 + 11) % 256 for i in range(320 * 1024))
        asset = source / "utp-media.bin"
        asset.write_bytes(data)
        made = create_collection(a, "uTP transport collection", [{
            "path": str(asset), "collection_path": "media/utp-media.bin",
            "name": "utp-media.bin", "mime": "application/octet-stream",
            "kind": "file",
        }])
        cid = made["id"]
        post_id = publish_post_and_wait(a, {
            "text": "post over uTP", "discoverable": True,
            "media": [{
                "collection": cid, "path": "media/utp-media.bin",
                "name": "utp-media.bin", "size": len(data),
                "mime": "application/octet-stream", "kind": "file",
            }],
        })
        wait_until(lambda: any(
            e.get("id") == post_id for e in
            b.api("GET", "/api/catalog/feed?limit=50")[1].get("entries", [])),
            timeout=25, description="feed delivered over uTP")
        wait_until(lambda: b.api(
            "GET", f"/api/catalog/collections/{cid}")[1].get("blocks_known") is True,
            timeout=25, description="manifest delivered over uTP")
        status, _ = b.api("POST", f"/api/catalog/collections/{cid}/fetch", {})
        check(status == 200, "peer requests collection fetch over uTP")
        wait_until(lambda: b.api(
            "GET", f"/api/catalog/collections/{cid}")[1].get("blocks_present", 0)
            >= b.api("GET", f"/api/catalog/collections/{cid}")[1].get("block_count", 1),
            timeout=25, description="collection blocks fetched over uTP")
        status, _headers, body = b.request(
            "GET", f"/api/catalog/collections/{cid}/files/media/utp-media.bin")
        check(status == 200 and body == data,
              "catalog data transfers intact over shared-socket uTP transport")
        status, diag_a = a.api("GET", "/api/network/diagnostics")
        status2, diag_b = b.api("GET", "/api/network/diagnostics")
        check(status == 200 and status2 == 200 and
              int(diag_a.get("utp_connects", 0)) >= 1 and
              int(diag_b.get("utp_accepts", 0)) >= 1 and
              int(diag_a.get("utp_active_links", 0)) >= 1 and
              diag_a.get("stats_available") is True,
              "network diagnostics expose uTP connection counters")
    finally:
        a.stop()
        b.stop()

    # 2) TCP fallback when the remote peer does not enable uTP; extension is
    #    advertised only by the uTP-enabled side.
    c = Node(p2ppd, root / "utp-fallback", token="fb-c", public_url=False)
    d = Node(p2ppd, root / "tcp-only", token="fb-d", public_url=False)
    try:
        c.start(["--utp", "--log-level", "debug"])
        d.start(["--log-level", "debug"])
        wait_until(lambda: "uTP transport enabled on UDP port" in node_log(c)
                   and "uTP transport enabled" not in node_log(d),
                   timeout=15, description="uTP enabled only on initiator")
        cpk, dpk = connect(c, d)
        wait_until(lambda: "falling back to TCP" in node_log(c) and
                   peers(c) >= 1 and peers(d) >= 1 and
                   "accepted peer from 127.0.0.1:" in node_log(d) and
                   "reported identity" in node_log(c) and
                   "reported identity" in node_log(d),
                   timeout=25, description="uTP fallback to TCP")
        check("uTP connected to" not in node_log(c),
              "initiator falls back to TCP when remote uTP times out")
        status, fb_diag = c.api("GET", "/api/network/diagnostics")
        check(status == 200 and int(fb_diag.get("utp_fallbacks", 0)) >= 1 and
              fb_diag.get("utp_enabled") is True,
              "network diagnostics count TCP fallback attempts")
        wait_until(lambda: "peer ext handshake:" in node_log(c) and
                   "holepunch=0" in node_log(c),
                   timeout=10, description="remote omitted holepunch extension")
        wait_until(lambda: "peer ext handshake:" in node_log(d) and
                   "holepunch=8" in node_log(d),
                   timeout=10, description="uTP side advertised holepunch")
        status, res = d.api("POST", "/api/peers/holepunch", {
            "relay": cpk, "host": "127.0.0.1", "port": c.tcp})
        check(status == 400 and "relay" in res.get("error", ""),
              "holepunch API unavailable when uTP is disabled")
        status, res = c.api("POST", "/api/peers/holepunch", {
            "relay": "zz", "host": "127.0.0.1", "port": d.tcp})
        check(status == 400, "holepunch API validates relay identity")
    finally:
        c.stop()
        d.stop()

    # 3) BEP-55 holepunch through a connected relay over dedicated uTP sockets.
    h_a = Node(p2ppd, root / "hp-a", token="hp-a", public_url=False)
    h_b = Node(p2ppd, root / "hp-b", token="hp-b", public_url=False)
    h_c = Node(p2ppd, root / "hp-c", token="hp-c", public_url=False)
    try:
        for node in (h_a, h_b, h_c):
            node.start(["--utp", "--log-level", "debug"])
        apk = h_a.api("GET", "/api/state")[1]["identity_pk"]
        bpk = h_b.api("GET", "/api/state")[1]["identity_pk"]
        cpk = h_c.api("GET", "/api/state")[1]["identity_pk"]
        add_contact(h_a, bpk, "Relay")
        add_contact(h_c, bpk, "Relay")
        add_contact(h_b, apk, "Initiator")
        add_contact(h_b, cpk, "Target")

        status, res = h_a.api("POST", "/api/peers/connect", {
            "pk": bpk, "host": "127.0.0.1", "port": h_b.tcp})
        check(status == 200 and res.get("ok"),
              "initiator connects to relay over uTP")
        status, res = h_c.api("POST", "/api/peers/connect", {
            "pk": bpk, "host": "127.0.0.1", "port": h_b.tcp})
        check(status == 200 and res.get("ok"),
              "target connects to relay over uTP")
        wait_until(lambda: peers(h_b) >= 2 and peers(h_a) >= 1 and
                   peers(h_c) >= 1,
                   timeout=20, description="relay has both peers")
        wait_until(lambda: node_log(h_a).count("holepunch=8") >= 1 and
                   node_log(h_c).count("holepunch=8") >= 1 and
                   node_log(h_b).count("holepunch=8") >= 2,
                   timeout=10, description="holepunch extension handshake")
        check(peers(h_a) == 1 and peers(h_c) == 1,
              "initiator and target are not directly connected before holepunch")

        status, res = h_a.api("POST", "/api/peers/holepunch", {
            "relay": bpk, "host": "127.0.0.1", "port": h_c.tcp})
        check(status == 200 and res.get("ok"),
              "holepunch rendezvous request accepted by API")
        wait_until(lambda: peers(h_a) >= 2 and peers(h_c) >= 2,
                   timeout=20, description="holepunched peers connected")
        # Both sides receive BEP-55 connect messages, but one side may accept
        # the other side's simultaneous uTP SYN before processing its connect
        # message; it then silently ignores the redundant connect per BEP-55.
        wait_until(lambda: "holepunch rendezvous" in node_log(h_b) and
                   ("holepunch connect to" in node_log(h_a) or
                    "holepunch connect to" in node_log(h_c)),
                   timeout=10, description="holepunch connect messages")
        check(True, "BEP-55 holepunch creates a direct uTP connection via relay")
        status, relay_diag = h_b.api("GET", "/api/network/diagnostics")
        status_a, a_diag = h_a.api("GET", "/api/network/diagnostics")
        check(status == 200 and status_a == 200 and
              int(relay_diag.get("holepunch_rendezvous", 0)) >= 1 and
              int(a_diag.get("holepunch_connects", 0)) +
              int(a_diag.get("holepunch_errors", 0)) >= 1,
              "network diagnostics expose holepunch counters")

        status, res = h_a.api("POST", "/api/peers/holepunch", {
            "relay": "00" * 32, "host": "127.0.0.1", "port": h_c.tcp})
        check(status == 400 and "relay" in res.get("error", ""),
              "holepunch rejects unknown/unconnected relay identity")

        # A rendezvous targeting the relay itself must return a NoSelf error
        # and must not create a new peer slot.
        before = peers(h_a)
        status, res = h_a.api("POST", "/api/peers/holepunch", {
            "relay": bpk, "host": "127.0.0.1", "port": h_b.tcp})
        check(status == 200 and res.get("ok"),
              "holepunch API allows requesting a relay self endpoint")
        wait_until(lambda: "holepunch rendezvous error 4" in node_log(h_a),
                   timeout=10, description="holepunch NoSelf error")
        time.sleep(0.5)
        check(peers(h_a) == before,
              "holepunch NoSelf error does not add a peer connection")
    finally:
        h_a.stop()
        h_b.stop()
        h_c.stop()

    print("test_utp_api: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
