#!/usr/bin/env python3
"""Redesign-only validation: companion mirror quota and revoked-device catalog sync.

Requires OpenSSH sshd (for --companion mode). Set PEERIA_SSHD_BIN or pass
--sshd-bin; if unavailable the script prints a skip notice and exits 0.
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import Cluster, PeerError, wait_until  # noqa: E402
from run import (device_key_info, find_executable, generate_ssh_key,  # noqa: E402
                 sign_grant_with_parent_seed, write_device_identity)


def check(condition, message):
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    parser.add_argument("--sshd-bin", default=os.environ.get("PEERIA_SSHD_BIN", ""))
    args = parser.parse_args()
    sshd_bin = args.sshd_bin or find_executable("sshd", [
        "/usr/sbin/sshd", "/usr/local/sbin/sshd", "/sbin/sshd"])
    if not sshd_bin or not os.access(sshd_bin, os.X_OK):
        print("validation_companion_limits: skipped (sshd not found; set PEERIA_SSHD_BIN)",
              flush=True)
        return 0

    cluster = Cluster(args.p2ppd)
    try:
        ssh_port = cluster.alloc_tcp_port()
        tunnel_port = cluster.alloc_tcp_port()
        companion = cluster.add_node(
            "Limits-Companion", role="companion",
            extra_args=[
                "--companion", "--ssh-bind", "127.0.0.1",
                "--ssh-port", str(ssh_port), "--public-host", "127.0.0.1",
                "--tunnel-port", str(tunnel_port), "--sshd-bin", sshd_bin,
                "--mirror-quota-mb", "1", "--no-lan-discovery",
            ],
        )
        parent = cluster.add_node("Limits-Parent", role="parent",
                                  extra_args=["--no-lan-discovery"])
        cluster.start_all()
        parent_pk = parent.identity_pk()
        companion_pk = companion.identity_pk()
        _, ssh_pub = generate_ssh_key(cluster.root / "limits-ssh")
        start = companion.post("/api/companion/pair/start", {})["pairing"]
        issued_at = int(time.time())
        expires_at = issued_at + 3600
        caps = "mirror,tunnel"
        canonical = (
            "peeria-companion-grant-v1\n"
            f"parent_pk={parent_pk}\n"
            f"node_pk={companion_pk}\n"
            f"capabilities={caps}\n"
            f"issued_at={issued_at}\n"
            f"expires_at={expires_at}\n"
            f"nonce={start['nonce']}\n"
            f"ssh_public_key={ssh_pub}\n"
        )
        sig = sign_grant_with_parent_seed(parent.identity_seed(), canonical,
                                          cluster.root / "limits-pair")
        companion.post("/api/companion/pair", {
            "parent_pk": parent_pk, "node_pk": companion_pk,
            "capabilities": caps, "issued_at": issued_at,
            "expires_at": expires_at, "nonce": start["nonce"],
            "ssh_public_key": ssh_pub, "signature": sig,
        })
        parent.add_contact(companion_pk, "Companion")
        companion.add_contact(parent_pk, "Parent")
        parent.connect_contact_addr(companion_pk, "127.0.0.1",
                                    companion.listen_port)
        companion.connect_contact_addr(parent_pk, "127.0.0.1",
                                       parent.listen_port)
        parent.wait_peers(1, timeout=30)
        companion.wait_peers(1, timeout=30)

        def publish(title, path_suffix, size):
            asset = cluster.root / f"limits-{path_suffix}.bin"
            data = bytes((i * 37 + len(path_suffix)) % 256 for i in range(size))
            asset.write_bytes(data)
            made = parent.post("/api/catalog/collections/local", {
                "title": title,
                "files": [{
                    "path": str(asset),
                    "collection_path": f"media/{path_suffix}",
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            check(made.get("ok"), f"parent published {title}")
            parent.post("/api/catalog/posts", {
                "text": f"{title} post",
                "media": [{
                    "collection": made["id"],
                    "path": f"media/{path_suffix}",
                    "name": path_suffix, "size": size,
                    "mime": "application/octet-stream", "kind": "file",
                }],
            })
            return {"id": made["id"], "path": f"media/{path_suffix}",
                    "data": data}

        def mirror():
            return companion.get("/api/companion/mirror")["mirror"]

        def collection_view(cid):
            return next((c for c in mirror().get("collections", [])
                         if c["id"] == cid), None)

        # First collection (~700 KiB) fits within the 1 MiB mirror quota.
        col_a = publish("Quota A", "quota-a.bin", 700 * 1024)
        wait_until(
            lambda: (lambda c: c and c["complete"] and c["pinned"] and
                     companion.collection_file_bytes(col_a["id"], col_a["path"]) ==
                     col_a["data"])(collection_view(col_a["id"])),
            timeout=45, description="companion mirrors first collection within quota")
        m1 = mirror()
        check(m1["bytes_used"] <= 1024 * 1024 and m1["bytes_used"] >= 700 * 1024,
              "mirror status reports bytes used within 1 MiB quota")

        # Second collection (~800 KiB) cannot fit while the first is mirrored.
        col_b = publish("Quota B", "quota-b.bin", 800 * 1024)
        wait_until(lambda: collection_view(col_b["id"]) is not None,
                   timeout=30, description="companion syncs second collection manifest")
        time.sleep(2.5)
        view_b = collection_view(col_b["id"])
        m2 = mirror()
        check(view_b and view_b["blocks_present"] == 0 and not view_b["pinned"],
              "over-quota collection is not fetched or pinned while quota is full")
        check(m2["bytes_used"] <= 1024 * 1024 and
              companion.collection_file_bytes(col_b["id"], col_b["path"]) is None,
              "over-quota collection remains unavailable and bytes stay bounded")
        view_a = collection_view(col_a["id"])
        check(view_a and view_a["complete"] and view_a["pinned"],
              "first collection remains mirrored while second is skipped")

        # Evicting/unpinning the first collection releases quota and lets the
        # pending second collection auto-fetch on the next maintenance tick.
        companion.post("/api/companion/mirror/unpin", {"collection": col_a["id"]})
        wait_until(
            lambda: (lambda c: c and c["complete"] and c["pinned"] and
                     companion.collection_file_bytes(col_b["id"], col_b["path"]) ==
                     col_b["data"])(collection_view(col_b["id"])),
            timeout=45, description="companion auto-fetches second collection after quota release")
        m3 = mirror()
        check(m3["bytes_used"] <= 1024 * 1024 and m3["bytes_used"] >= 800 * 1024 and
              collection_view(col_a["id"])["blocks_present"] == 0,
              "quota released by unpin and reused by next collection")

        # Revoked-device catalog sync rejection.
        phone_seed = secrets.token_bytes(32)
        phone_pk, _ = device_key_info(phone_seed)
        pair_start = parent.post("/api/devices/pair/start", {})
        pair_req = parent.post("/api/devices/pair/request", {
            "code": pair_start["code"], "device_pk": phone_pk,
            "name": "Revoked Phone", "kind": "mobile",
        })
        dev = parent.post("/api/devices/pair/approve", {
            "request_id": pair_req["request_id"],
        })["device"]
        phone_meta = {
            "v": 1, "token": dev["cert"], "root_pk": parent_pk,
            "device_pk": phone_pk, "kind": dev["kind"], "name": dev["name"],
            "issued_at": dev["issued_at"], "expires_at": dev["expires_at"],
            "serial": dev["serial"],
        }
        phone = cluster.add_node("Limits-Phone", role="device",
                                 extra_args=["--no-lan-discovery"])
        write_device_identity(phone, phone_seed, phone_meta)
        (phone.data_dir / "root_chain.json").write_text("[]\n", encoding="utf-8")
        phone.start()
        check(phone.state()["identity_pk"] == parent_pk and
              phone.state()["delegated_device"] is True,
              "delegated phone started under parent identity")

        # Phone syncs parent feed (head seq 2), publishes seq 3 signed by its
        # linked device certificate.
        phone.add_contact(parent_pk, "Parent")
        phone.connect_contact_addr(parent_pk, "127.0.0.1", parent.listen_port)
        phone.wait_peers(1, timeout=30)
        wait_until(
            lambda: any(h.get("author") == parent_pk and h.get("head_seq", 0) >= 2
                        for h in phone.get("/api/catalog/feed?limit=1")["heads"]),
            timeout=30, description="phone syncs parent feed before posting")
        phone_post = phone.create_post("revoked device post")
        phone_post_id = phone_post["post_id"]
        phone.wait_post(phone_post_id, timeout=30)
        check(phone.get("/api/catalog/feed?limit=1")["heads"][0]["head_seq"] == 3,
              "delegated phone sealed signed catalog post at sequence 3")

        # Parent revokes phone and pushes the updated directory to companion.
        parent.post("/api/devices/revoke", {"serial": dev["serial"]})
        directory = parent.get("/api/devices/directory")
        check(dev["serial"] in directory.get("revoked_serials", []),
              "parent directory records revoked phone serial")
        upload = companion.raw_post(
            "/api/companion/directory", json.dumps(directory).encode(),
            "application/json")
        check(upload.get("ok") and upload.get("revoked", 0) >= 1,
              "companion loaded updated directory with revocation")

        # Phone connects directly to companion; companion must drop its revoked
        # seq-3 segment instead of advancing the mirrored parent feed.
        phone.add_contact(companion_pk, "Companion")
        phone.connect_contact_addr(companion_pk, "127.0.0.1",
                                   companion.listen_port)
        phone.wait_peers(2, timeout=30)
        time.sleep(3.0)
        comp_feed = companion.get("/api/catalog/feed?limit=100")
        parent_head = next((h for h in comp_feed.get("heads", [])
                            if h.get("author") == parent_pk), None)
        check(parent_head and parent_head.get("head_seq") == 2,
              "companion feed head does not advance with revoked-device segment")
        check(not any(e.get("id") == phone_post_id for e in comp_feed.get("entries", [])),
              "revoked-device catalog entry rejected by companion mirror filter")
        print("validation_companion_limits: all checks passed", flush=True)
        return 0
    finally:
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_companion_limits error: {exc}", file=sys.stderr)
        sys.exit(1)
