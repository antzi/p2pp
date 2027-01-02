#!/usr/bin/env python3
"""Encrypted own-device sync of retention policy and overrides."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent
PAIR_SCRIPT = ROOT / "scripts" / "peeria-device-pair.py"


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def main() -> int:
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-retention-sync-"))
    primary = Node(p2ppd, root / "primary", "retention-sync-primary")
    device = Node(p2ppd, root / "device", "retention-sync-device")
    try:
        primary.start()
        env = os.environ.copy()
        env["PEERIA_API_TOKEN"] = primary.token
        proc = subprocess.run([
            sys.executable, str(PAIR_SCRIPT), "pair",
            "--node-url", primary.base, "--data-dir", str(device.data_dir),
            "--name", "Retention Device", "--kind", "desktop",
            "--wait-timeout", "30", "--poll-interval", "0.1",
        ], env=env, text=True, capture_output=True, timeout=60)
        check(proc.returncode == 0, "delegated device pairs for retention sync")
        device.start()
        primary_pk = primary.state()["identity_pk"]
        device.post("/api/peers/connect", {
            "pk": primary_pk, "host": "127.0.0.1", "port": primary.tcp})
        wait_until(lambda: device.state().get("network", {}).get("peers", 0) >= 1,
                   timeout=25, description="delegated device connects to primary")
        time.sleep(1.0)

        status, _ = primary.post("/api/retention/policy", {
            "auto_fetch_on_share": False,
            "tiers": {"regular_contact": {"ttl_seconds": 4321}},
        })
        check(status == 200, "primary updates retention policy")

        def device_has_policy():
            data = device.get("/api/retention")[1]
            return data if data.get("policy", {}).get("auto_fetch_on_share") is False and \
                data.get("policy", {}).get("tiers", {}).get("regular_contact", {}).get("ttl_seconds") == 4321 else None

        wait_until(device_has_policy, timeout=35,
                   description="retention policy syncs to delegated device")
        check(True, "primary retention policy reaches delegated device")

        override_post = "c" * 64
        status, _ = device.post("/api/retention/override", {
            "scope": "post", "id": override_post, "pin": True})
        check(status == 200, "delegated device sets a post override")

        def primary_has_override():
            data = primary.get("/api/retention")[1]
            return data if data.get("post_overrides", {}).get(override_post, {}).get("pin") is True else None

        wait_until(primary_has_override, timeout=35,
                   description="device retention override syncs back to primary")
        check(True, "delegated device override syncs back to primary")

        status, _ = device.post("/api/retention/policy", {
            "tiers": {"unknown": {"ttl_seconds": 987}}})
        check(status == 200, "delegated device updates retention policy")

        def primary_has_device_policy():
            data = primary.get("/api/retention")[1]
            return data if data.get("policy", {}).get("tiers", {}).get("unknown", {}).get("ttl_seconds") == 987 and \
                data.get("post_overrides", {}).get(override_post, {}).get("pin") is True else None

        wait_until(primary_has_device_policy, timeout=35,
                   description="device retention policy syncs to primary")
        check(True, "device retention policy updates primary cumulatively")

        status, _ = primary.post("/api/retention/override", {
            "scope": "post", "id": override_post, "clear": True})
        check(status == 200, "primary clears the synced override")

        def device_cleared():
            data = device.get("/api/retention")[1]
            return override_post not in data.get("post_overrides", {})

        wait_until(device_cleared, timeout=35,
                   description="override clear syncs to delegated device")
        check(True, "retention override clear propagates across linked devices")

        status, inv = primary.get("/api/retention/inventory")
        check(status == 200 and inv.get("local", {}).get("role") == "archive" and
              inv.get("aggregate", {}).get("device_count", 0) >= 1,
              "retention inventory reports local archive role and aggregate")
        status, bad_role = primary.post("/api/retention/node", {"role": "bogus"})
        check(status == 400, "retention node role validation rejects unknown role")

        device_pk = device.state()["device_pk"]
        status, device_node = device.post("/api/retention/node", {
            "role": "opportunistic"})
        check(status == 200 and
              device_node.get("local", {}).get("role") == "opportunistic" and
              device_node.get("local", {}).get("device_pk") == device_pk,
              "delegated device updates its retention node role")

        def primary_sees_device_inventory():
            data = primary.get("/api/retention/inventory")[1]
            for dev in data.get("devices", []):
                if dev.get("device_pk") == device_pk and \
                        dev.get("role") == "opportunistic":
                    return data
            return None

        inv = wait_until(primary_sees_device_inventory, timeout=35,
                         description="device retention inventory syncs to primary")
        check(inv.get("aggregate", {}).get("device_count", 0) >= 2 and
              "quota_bytes" in inv.get("aggregate", {}) and
              "comment_only_collections" in inv.get("local", {}) and
              "comment_only_collection_ids" in inv.get("local", {}) and
              "unique_comment_only_collections" in inv.get("aggregate", {}),
              "retention inventory aggregates owned device capacity/roles and comment-only availability")

        # Concurrent offline overrides on both sides produce a visible conflict
        # with local/remote values, newest value kept, propagated and dismissible.
        conflict_post = "e" * 64
        device.stop()
        status, _ = primary.post("/api/retention/override", {
            "scope": "post", "id": conflict_post, "pin": True})
        check(status == 200,
              "primary sets override while delegated device is offline")
        time.sleep(1.1)
        device.start()
        status, _ = device.post("/api/retention/override", {
            "scope": "post", "id": conflict_post, "stop_seeding": True})
        check(status == 200,
              "delegated device sets conflicting override while offline")
        primary_pk = primary.state()["identity_pk"]
        device.post("/api/peers/connect", {
            "pk": primary_pk, "host": "127.0.0.1", "port": primary.tcp})

        def primary_conflict():
            data = primary.get("/api/retention")[1]
            for c in data.get("conflicts", []):
                if c.get("scope") == "post" and c.get("id") == conflict_post:
                    return data
            return None

        conflicted = wait_until(
            primary_conflict, timeout=40,
            description="cross-device retention override conflict recorded")
        conflict = next(c for c in conflicted.get("conflicts", [])
                        if c.get("scope") == "post" and
                        c.get("id") == conflict_post)
        check('"pin":true' in conflict.get("local_value", "") and
              '"stop_seeding":true' in conflict.get("remote_value", "") and
              conflict.get("kept_remote") is True and
              conflicted.get("post_overrides", {}).get(
                  conflict_post, {}).get("stop_seeding") is True,
              "conflict records both override values and keeps newer remote value")

        def device_conflict():
            data = device.get("/api/retention")[1]
            return data if any(
                c.get("scope") == "post" and c.get("id") == conflict_post
                for c in data.get("conflicts", [])) else None

        wait_until(device_conflict, timeout=40,
                   description="retention override conflict propagates to device")
        check(True, "retention override conflict is visible on linked device")

        status, cleared = primary.post("/api/retention/conflicts/clear", {})
        check(status == 200 and
              not any(c.get("id") == conflict_post
                      for c in cleared.get("conflicts", [])),
              "primary dismisses retention override conflicts")

        def device_conflict_cleared():
            data = device.get("/api/retention")[1]
            return not any(c.get("id") == conflict_post
                           for c in data.get("conflicts", []))

        wait_until(device_conflict_cleared, timeout=40,
                   description="conflict dismissal syncs to delegated device")
        check(True, "retention override conflict dismissal propagates")

        print("test_retention_sync: all checks passed")
        return 0
    finally:
        device.stop()
        primary.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
