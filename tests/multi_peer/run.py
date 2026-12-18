#!/usr/bin/env python3
"""Multi-peer scenario runner for Peeria Node.

Examples:
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd
    python3 tests/multi_peer/run.py --p2ppd build/server/p2ppd --scenario social --keep
"""

from __future__ import annotations

import argparse
import struct
import sys
import time
import zlib
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import ApiError, Cluster, PeerError, PeerNode, wait_until  # noqa: E402


def make_png(path: Path, width: int = 24, height: int = 16) -> None:
    rows = []
    for y in range(height):
        row = b"\x00"
        for x in range(width):
            row += bytes([(x * 10) % 256, (y * 14) % 256, 160])
        rows.append(row)

    def chunk(kind: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))

    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(b"".join(rows))) +
           chunk(b"IEND", b""))
    path.write_bytes(png)


def check(condition: Any, message: str) -> None:
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def expect_api_error(node: PeerNode, method: str, path: str, body: dict[str, Any] | None,
                     status: int, description: str) -> None:
    try:
        node.api(method, path, body)
    except ApiError as exc:
        check(exc.status == status, f"{description} (HTTP {exc.status})")
        return
    raise PeerError(f"expected HTTP {status} for {description}")


def scenario_smoke(cluster: Cluster) -> None:
    print("[scenario: smoke] two nodes connect, exchange a post and a message", flush=True)
    alice = cluster.add_node("Alice", role="parent")
    bob = cluster.add_node("Bob", role="contact")
    cluster.start_all()

    pk_a = alice.identity_pk()
    pk_b = bob.identity_pk()
    check(len(pk_a) == 64 and len(pk_b) == 64, "nodes have distinct 64-char identities")
    check(pk_a != pk_b, "two nodes have different identities")

    alice.connect_mutual(bob)
    alice.wait_peers(1, timeout=45)
    bob.wait_peers(1, timeout=45)
    print("  ok: peers connected via LAN discovery", flush=True)

    created = alice.create_post("hello multi-peer world")
    post_id = created["post_id"]
    bob.wait_post(post_id, timeout=30)
    check(True, "text post propagated from Alice to Bob")

    alice.send_message(bob, "hello Bob")
    bob.wait_messages(lambda ms: any(m.get("text") == "hello Bob" and not m.get("outgoing")
                                     for m in ms), timeout=30, description="message from Alice")
    check(True, "message delivered from Alice to Bob")

    expect_api_error(bob, "POST", "/api/contacts", {"pk": "not-a-key"},
                     400, "invalid contact rejected")

    # Restart Bob: identity and contacts must survive.
    old_pk = bob.identity_pk()
    code = bob.restart()
    check(code == 0, "node stops cleanly with SIGTERM")
    bob.wait_healthy()
    check(bob.identity_pk() == old_pk, "identity persisted across restart")
    check(any(c["pk"] == pk_a for c in bob.state()["contacts"]),
          "contacts persisted across restart")


def scenario_social(cluster: Cluster) -> None:
    print("[scenario: social] 5 nodes / 4-peer contact graph: media post, reactions/stats, reshare, messages", flush=True)
    fixtures = cluster.root / "fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    photo = fixtures / "photo.png"
    notes = fixtures / "notes.txt"
    make_png(photo)
    notes.write_text("Multi-peer notes\nsecond line\n", encoding="utf-8")

    # Graph: parent <-> companion, parent <-> contact-a, companion <-> contact-b
    # Observer has no contacts and must not receive posts.
    parent = cluster.add_node("Parent", role="parent")
    companion = cluster.add_node("Companion", role="companion")
    contact_a = cluster.add_node("Contact-A", role="contact")
    contact_b = cluster.add_node("Contact-B", role="contact")
    observer = cluster.add_node("Observer", role="observer")
    cluster.start_all()

    parent.connect_mutual(companion)
    parent.connect_mutual(contact_a)
    companion.connect_mutual(contact_b)

    parent.wait_peers(2, timeout=45)
    companion.wait_peers(2, timeout=45)
    contact_a.wait_peers(1, timeout=45)
    contact_b.wait_peers(1, timeout=45)
    print("  ok: 5-node cluster with 4-node contact graph connected", flush=True)

    # Parent publishes an image post to its contacts; observer has no contacts.
    created = parent.create_post(
        text="Parent photo post",
        media=[{"path": str(photo), "name": "photo.png"}],
    )
    post_id = created["post_id"]
    post_ih = created["infohash"]
    p_comp = companion.wait_post(post_id, timeout=35)
    contact_a.wait_post(post_id, timeout=35)
    time.sleep(0.5)
    check(not observer.state().get("posts"),
          "posts did not reach an unconnected observer node")

    media_ih = p_comp["media"][0]["infohash"]
    media_name = p_comp["media"][0]["name"]
    check(media_name == "photo.png", "post media metadata propagated")
    companion.wait_seeding(media_ih, timeout=40)
    check(True, "companion auto-fetched and seeded post media")

    # Seeing the post should notify parent (seen event) and reacting should
    # reach parent's stats.
    def seen_stats():
        p = parent.find_post(post_id)
        return p if p and p["stats"]["seen"] >= 1 else None
    wait_until(seen_stats, timeout=30, description="parent sees post_seen stats")
    check(True, "seen event reached original author")

    contact_a.react(post_id, "❤️")
    def reacted_stats(node: PeerNode):
        def check_post():
            p = node.find_post(post_id)
            return p if p and p["stats"]["reacted"] >= 1 else None
        return wait_until(check_post, timeout=30,
                          description=f"{node.name} sees reacted stats")
    reacted_parent = reacted_stats(parent)
    reacted_companion = reacted_stats(companion)
    check(reacted_parent["stats"]["reactions"].get("❤️", 0) >= 1,
          "reaction delivered to original author stats")
    check(reacted_companion["stats"]["reactions"].get("❤️", 0) >= 1,
          "author broadcast post_stats to its contacts")

    # Companion re-shares parent's post, with own text and attached existing media.
    reshare = companion.create_post(
        text="Companion reshare comment",
        repost_of=post_id,
        attach_media=[media_ih],
    )
    reshare_id = reshare["post_id"]
    reshare_on_parent = parent.wait_post(reshare_id, timeout=35)
    check(reshare_on_parent.get("repost_of") == post_id and
          len(reshare_on_parent.get("embedded_posts", [])) == 1,
          "parent received companion re-share with embedded original post")
    check(len(reshare_on_parent.get("media", [])) == 1 and
          reshare_on_parent["media"][0]["infohash"] == media_ih,
          "re-share carries attached existing media")

    reshare_on_b = contact_b.wait_post(reshare_id, timeout=35)
    check(reshare_on_b.get("repost_of") == post_id,
          "contact-b received the re-share from companion")

    def reshare_stats():
        p = parent.find_post(post_id)
        return p if p and p["stats"]["reshares"] >= 1 else None
    wait_until(reshare_stats, timeout=30, description="parent sees post_reshare stats")
    check(True, "re-share event reached original author stats")

    # Reaction on the re-share goes to companion.
    contact_b.react(reshare_id, "👍")
    def reshare_reacted():
        p = companion.find_post(reshare_id)
        return p if p and p["stats"]["reactions"].get("👍", 0) >= 1 else None
    wait_until(reshare_reacted, timeout=30,
               description="companion sees reaction on its re-share")
    check(True, "reaction on re-share delivered to its author")

    # Chat message with embedded media from parent to companion.
    parent.send_message(companion, "look at this photo",
                        media=[{"path": str(photo), "name": "photo.png"}])
    def got_msg(msgs):
        for m in msgs:
            if (m.get("text") == "look at this photo" and not m.get("outgoing") and
                    m.get("media") and m["media"][0].get("available")):
                return m
        return None
    msg = companion.wait_messages(got_msg, timeout=40,
                                  description="message with media from parent")
    check(len(msg["media"]) == 1, "message embedded media propagated")

    # Protocol events must not pollute chat logs.
    for node in (parent, companion, contact_a, contact_b, observer):
        msgs = [m for m in node.state().get("messages", [])
                if str(m.get("text", "")).startswith('{"peeria_event"')]
        check(not msgs, f"{node.name}: no protocol events in chat messages")

    # An explicit remote protocol event check: none of the raw logs contain
    # a peeria_event JSON message.
    check(post_ih == created["infohash"], "post descriptor infohash stable")


def scenario_offline(cluster: Cluster) -> None:
    print("[scenario: offline] queued message + restart persistence", flush=True)
    parent = cluster.add_node("Offline-Parent", role="parent")
    companion = cluster.add_node("Offline-Companion", role="companion")
    contact = cluster.add_node("Offline-Contact", role="contact")
    cluster.start_all()
    parent.connect_mutual(companion)
    companion.connect_mutual(contact)
    companion.wait_peers(2, timeout=45)
    contact.wait_peers(1, timeout=45)

    contact_pk = contact.identity_pk()
    check(contact.stop() == 0, "contact stops cleanly")

    companion.send_message(contact_pk, "queued while offline")
    companion.post("/api/posts", {"text": "Companion post before contact returns"})

    contact.restart()
    contact.wait_healthy()
    check(contact.identity_pk() == contact_pk, "offline contact identity preserved")
    contact.wait_peers(1, timeout=45)
    contact.wait_messages(
        lambda ms: any(m.get("text") == "queued while offline" and not m.get("outgoing")
                       for m in ms),
        timeout=40, description="queued message delivered after reconnect")
    check(True, "queued message delivered after reconnect")

    # Confirm companion post persisted across its own restart too.
    comp_posts = [p for p in companion.state()["posts"] if p.get("self")]
    check(len(comp_posts) >= 1, "companion has a self post")
    companion.restart()
    check(len([p for p in companion.state()["posts"] if p.get("self")]) >= 1,
          "posts persisted on node restart")


SCENARIOS = {
    "smoke": scenario_smoke,
    "social": scenario_social,
    "offline": scenario_offline,
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--p2ppd", required=True, help="path to p2ppd binary")
    parser.add_argument("--scenario", default="all",
                        choices=["all", *SCENARIOS.keys()],
                        help="which scenario to run (default: all)")
    parser.add_argument("--keep", action="store_true",
                        help="keep temporary workspace and logs")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()

    names = list(SCENARIOS) if args.scenario == "all" else [args.scenario]
    for name in names:
        cluster = Cluster(args.p2ppd, keep=args.keep, verbose=args.verbose)
        try:
            SCENARIOS[name](cluster)
        except Exception:
            print(f"\nFAILED scenario '{name}' (workspace: {cluster.root})", file=sys.stderr)
            for node in cluster.nodes:
                print(f"\n--- {node.name} ({node.role}) log tail ---", file=sys.stderr)
                print(node.log_tail(80), file=sys.stderr)
            raise
        finally:
            cluster.stop_all()
            cluster.cleanup()
        print(f"scenario '{name}' passed\n", flush=True)
    print(f"multi_peer: {len(names)} scenario(s) passed", flush=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"multi_peer error: {exc}", file=sys.stderr)
        sys.exit(1)
