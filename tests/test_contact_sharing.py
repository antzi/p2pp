#!/usr/bin/env python3
"""Integration checks for contact/profile sharing and re-sharing."""

from __future__ import annotations

import json
import shutil
import sys
import tempfile
import time
from pathlib import Path

from test_recovery_workflow import Node, wait_until


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def connect_pair(a, b):
    a_pk = a.state()["identity_pk"]
    b_pk = b.state()["identity_pk"]
    a.post("/api/peers/connect", {"pk": b_pk, "host": "127.0.0.1", "port": b.tcp})
    b.post("/api/peers/connect", {"pk": a_pk, "host": "127.0.0.1", "port": a.tcp})


def shares_for(node, subject):
    status, data = node.get("/api/contacts/shares")
    if status != 200:
        return []
    return [s for s in data.get("contact_shares", [])
            if s.get("subject") == subject]


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-contact-share-"))
    bob = Node(p2ppd, root / "bob", "bob-token")
    alice = Node(p2ppd, root / "alice", "alice-token")
    carol = Node(p2ppd, root / "carol", "carol-token")
    dave = Node(p2ppd, root / "dave", "dave-token")
    try:
        for node in (bob, alice, carol, dave):
            node.start()
        bob_pk = bob.state()["identity_pk"]
        alice_pk = alice.state()["identity_pk"]
        carol_pk = carol.state()["identity_pk"]
        dave_pk = dave.state()["identity_pk"]

        # Bob publishes a signed catalog profile entry.
        status, profile = bob.post("/api/catalog/profile", {"name": "Bob Builder"})
        check(status == 200 and len(profile.get("id", "")) == 64,
              "Bob queues a signed catalog profile entry")
        profile_entry_id = profile["id"]
        wait_until(lambda: any(
            e.get("id") == profile_entry_id
            for e in bob.get("/api/catalog/feed?limit=50")[1].get("entries", [])),
            timeout=15, description="Bob profile entry sealed in feed")

        # Contact graph: Bob -- Alice -- Carol -- Dave.
        for node, pk, name in [
            (alice, bob_pk, "Bobby Local"),
            (bob, alice_pk, "Alice"),
            (alice, carol_pk, "Carol"),
            (carol, alice_pk, "Alice"),
            (carol, dave_pk, "Dave"),
            (dave, carol_pk, "Carol"),
        ]:
            status, _ = node.post("/api/contacts", {"pk": pk, "name": name})
            check(status == 200, f"contact {name} added")
        alice.post("/api/contacts/auto-download", {"pk": bob_pk, "enabled": True})

        connect_pair(alice, bob)
        connect_pair(alice, carol)
        connect_pair(carol, dave)
        wait_until(lambda: any(
            e.get("id") == profile_entry_id
            for e in alice.get(
                f"/api/catalog/feed?limit=100&authors={bob_pk}")[1].get("entries", [])),
            timeout=35, description="Alice resolves Bob's signed profile entry")
        wait_until(lambda: next((
            c for c in alice.get("/api/contacts")[1].get("contacts", [])
            if c.get("pk") == bob_pk and c.get("devices")), None),
            timeout=35, description="Alice caches Bob's root-signed device directory")

        # Invalid share requests are rejected.
        status, err = alice.post("/api/contacts/share", {
            "subject": "f" * 64, "note": "unknown"})
        check(status == 400 and "contact" in err.get("error", "").lower(),
              "sharing an unknown contact without a profile is rejected")
        status, err = alice.post("/api/contacts/share", {
            "subject": alice_pk})
        check(status == 400 and "your own" in err.get("error", "").lower(),
              "sharing yourself as a contact is rejected")
        status, err = alice.post("/api/contacts/share", {
            "subject": bob_pk, "profile_entry_id": "e" * 64})
        check(status == 400, "bogus profile_entry_id is rejected")
        status, err = alice.post("/api/contacts/share", {
            "subject": bob_pk, "note": "x" * 600})
        check(status == 400 and "note" in err.get("error", "").lower(),
              "oversized contact-share note is rejected")

        # Alice shares Bob with her contacts.
        status, shared = alice.post("/api/contacts/share", {
            "subject": bob_pk,
            "note": "Bob from the workshop",
        })
        alice_share_id = shared.get("id", "")
        check(status == 200 and len(alice_share_id) == 64,
              "Alice publishes a signed contact_share entry")
        wait_until(lambda: any(
            e.get("id") == alice_share_id
            for e in alice.get("/api/catalog/feed?limit=100")[1].get("entries", [])),
            timeout=15, description="Alice contact share sealed in feed")
        share_entry = [e for e in alice.get(
            "/api/catalog/feed?limit=100")[1].get("entries", [])
            if e.get("id") == alice_share_id][0]
        share_extra = json.loads(share_entry.get("extra", "{}"))
        check(share_entry.get("kind") == "contact_share" and
              share_extra.get("subject") == bob_pk and
              share_extra.get("referenced_author") == bob_pk and
              share_extra.get("profile_entry_id") == profile_entry_id and
              json.loads(share_extra.get("device_directory", "{}")).get(
                  "identity_pk") == bob_pk and
              share_extra.get("note") == "Bob from the workshop" and
              "Bobby Local" not in share_entry.get("extra", ""),
              "contact share carries Bob's signed profile/directory and omits local labels")

        # Carol receives the share and resolves Bob's signed profile via Alice.
        def carol_received_share():
            rows = shares_for(carol, bob_pk)
            return rows[0] if rows and rows[0].get("profile_entry_known") and \
                rows[0].get("device_directory_known") else None

        carol_share = wait_until(
            carol_received_share, timeout=35,
            description="Carol receives Alice's contact share and Bob's profile")
        check(carol_share.get("id") == alice_share_id and
              carol_share.get("sharer") == alice_pk and
              carol_share.get("sharer_name") == "Alice" and
              carol_share.get("subject_name") == "Bob Builder" and
              carol_share.get("profile_name") == "Bob Builder" and
              carol_share.get("profile_entry_id") == profile_entry_id and
              carol_share.get("from_contact") is True and
              carol_share.get("trusted") is True and
              carol_share.get("subject_is_contact") is False and
              carol_share.get("device_directory_known") is True and
              carol_share.get("device_count", 0) >= 1 and
              carol_share.get("note") == "Bob from the workshop",
              "Carol sees verified share provenance, Bob's signed name and device directory")
        carol_contacts = carol.get("/api/contacts")[1].get("contacts", [])
        check(all(c.get("pk") != bob_pk for c in carol_contacts),
              "receiving a contact share does not auto-add the contact")

        # Bob's profile entry was resolved and cached from Alice's feed.
        wait_until(lambda: any(
            e.get("id") == profile_entry_id
            for e in carol.get(
                f"/api/catalog/feed?limit=100&authors={bob_pk}")[1].get("entries", [])),
            timeout=15, description="Carol caches Bob's signed profile entry")

        # Selective direct share: only the selected contact receives it.
        status, err = alice.post("/api/contacts/share", {
            "subject": bob_pk,
            "recipients": [dave_pk],
            "note": "not a contact of Alice",
        })
        check(status == 400 and "contacts" in err.get("error", "").lower(),
              "direct contact share requires recipient contacts")
        status, err = alice.post("/api/contacts/share", {
            "subject": bob_pk,
            "recipients": ["not-hex"],
        })
        check(status == 400, "direct contact share rejects invalid recipients")
        time.sleep(1.1)
        status, direct = alice.post("/api/contacts/share", {
            "subject": bob_pk,
            "recipients": [carol_pk],
            "via": alice_share_id,
            "note": "For Carol only",
        })
        check(status == 200 and direct.get("direct") is True and
              direct.get("recipients") == [carol_pk],
              "Alice sends a private signed contact share to Carol only")

        def carol_received_direct_share():
            rows = shares_for(carol, bob_pk)
            return rows[0] if rows and rows[0].get("direct") and \
                rows[0].get("device_directory_known") and \
                rows[0].get("note") == "For Carol only" else None

        carol_direct = wait_until(
            carol_received_direct_share, timeout=25,
            description="Carol receives Alice's private contact share")
        check(carol_direct.get("sharer") == alice_pk and
              carol_direct.get("profile_name") == "Bob Builder" and
              carol_direct.get("profile_entry_known") is True and
              carol_direct.get("via") == alice_share_id and
              carol_direct.get("device_directory_known") is True and
              carol_direct.get("device_count", 0) >= 1 and
              carol_direct.get("trusted") is True and
              carol_direct.get("id") != alice_share_id,
              "private contact share verifies profile, directory, provenance and trust")
        dave_rows = dave.get("/api/contacts/shares")[1].get("contact_shares", [])
        check(all(s.get("sharer") != alice_pk for s in dave_rows),
              "private contact share is not broadcast to other contacts")
        bob_rows = bob.get("/api/contacts/shares")[1].get("contact_shares", [])
        check(all(s.get("id") != carol_direct.get("id") for s in bob_rows),
              "private contact share is delivered only to its recipients")

        # Bob goes offline before Carol explicitly re-shares to Dave.
        bob.stop()

        status, reshared = carol.post("/api/contacts/share", {
            "subject": bob_pk,
            "profile_entry_id": profile_entry_id,
            "via": alice_share_id,
            "note": "Carol passes Bob along",
        })
        carol_share_id = reshared.get("id", "")
        check(status == 200 and len(carol_share_id) == 64 and
              carol_share_id != alice_share_id,
              "Carol re-shares Bob's contact profile")

        def dave_received_reshare():
            rows = shares_for(dave, bob_pk)
            return rows[0] if rows and rows[0].get("profile_entry_known") else None

        dave_share = wait_until(
            dave_received_reshare, timeout=35,
            description="Dave resolves Bob's profile from Carol's re-share")
        check(dave_share.get("id") == carol_share_id and
              dave_share.get("sharer") == carol_pk and
              dave_share.get("sharer_name") == "Carol" and
              dave_share.get("subject_name") == "Bob Builder" and
              dave_share.get("profile_entry_id") == profile_entry_id and
              dave_share.get("via") == alice_share_id and
              dave_share.get("from_contact") is True and
              dave_share.get("trusted") is True and
              dave_share.get("subject_is_contact") is False and
              dave_share.get("note") == "Carol passes Bob along",
              "re-share preserves Bob's profile, provenance and direct-sharer trust")
        dave_contacts = dave.get("/api/contacts")[1].get("contacts", [])
        check(all(c.get("pk") != bob_pk for c in dave_contacts),
              "re-sharing does not auto-add Bob on the recipient")
        endorsements = dave.get("/api/endorsements")[1].get("endorsements", [])
        check(endorsements == [],
              "contact share and re-share are not recorded as endorsements")

        # Dave explicitly adds Bob and sees the verified profile name.
        status, _ = dave.post("/api/contacts", {
            "pk": bob_pk, "name": "Bob", "auto_download": False})
        check(status == 200, "Dave can explicitly add the shared contact")
        contact = [c for c in dave.get("/api/contacts")[1].get("contacts", [])
                   if c.get("pk") == bob_pk]
        check(len(contact) == 1 and contact[0].get("profile_name") == "Bob Builder",
              "catalog profile entry populates the added contact's profile name")

        # /api/state and /api/contacts expose the same share list.
        state_shares = dave.state().get("contact_shares", [])
        check(any(s.get("id") == carol_share_id for s in state_shares),
              "/api/state exposes contact shares")
        contacts_shares = dave.get("/api/contacts")[1].get("contact_shares", [])
        check(any(s.get("id") == carol_share_id for s in contacts_shares),
              "/api/contacts exposes contact shares")

        # Recipient dismissal hides a share and persists across restart.
        status, _ = dave.post("/api/contacts/shares/dismiss", {"id": "not-hex"})
        check(status == 400, "dismiss rejects an invalid share id")
        status, dismissed = dave.post("/api/contacts/shares/dismiss", {
            "id": carol_share_id})
        check(status == 200 and dismissed.get("dismissed") == carol_share_id,
              "recipient hides a shared contact")
        remaining = dave.get("/api/contacts/shares")[1].get("contact_shares", [])
        check(all(s.get("id") != carol_share_id for s in remaining),
              "dismissed contact share is omitted from the API")
        check(all(s.get("id") != carol_share_id
                  for s in dave.state().get("contact_shares", [])),
              "dismissed contact share is omitted from /api/state")
        dave.stop()
        dave.start()
        remaining = dave.get("/api/contacts/shares")[1].get("contact_shares", [])
        check(all(s.get("id") != carol_share_id for s in remaining),
              "dismissed contact share stays hidden after restart")

        # Sharer can remove their own feed contact share from the shared list.
        alice_shares = alice.get("/api/contacts/shares")[1].get("contact_shares", [])
        check(any(s.get("id") == alice_share_id and s.get("self") is True
                  for s in alice_shares),
              "own feed contact share appears in shared contacts")
        status, removed = alice.post("/api/contacts/shares/dismiss", {
            "id": alice_share_id})
        check(status == 200 and removed.get("dismissed") == alice_share_id,
              "sharer removes own contact share")
        alice_shares = alice.get("/api/contacts/shares")[1].get("contact_shares", [])
        check(all(s.get("id") != alice_share_id for s in alice_shares),
              "removed own contact share omitted from shared contacts")

        print("test_contact_sharing: all checks passed")
        return 0
    finally:
        for node in (dave, carol, alice, bob):
            node.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
