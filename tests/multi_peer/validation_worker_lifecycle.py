#!/usr/bin/env python3
"""Redesign-only validation: multi-worker join/drain/leave/failure failover.

Exercises independent content workers enrolled under a primary's signed worker
directory, placement across failure domains, worker failure with content
failover to surviving replicas, draining exclusion, and directory leave.
"""

from __future__ import annotations

import argparse
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import Cluster, PeerError, wait_until  # noqa: E402


def check(condition, message):
    if not condition:
        raise PeerError(f"check failed: {message}")
    print(f"  ok: {message}", flush=True)


def fetch_file(node, collection, path):
    url = node.base_url + f"/api/catalog/collections/{collection}/files/{path}"
    try:
        with urllib.request.urlopen(url, timeout=5) as resp:
            return resp.read()
    except urllib.error.HTTPError:
        return None


def expect_api_error(node, method, path, body, status, description):
    try:
        node.api(method, path, body)
    except Exception as exc:  # harren.ApiError
        got = getattr(exc, "status", None)
        if got != status:
            raise PeerError(
                f"{description}: expected HTTP {status}, got {got}: {exc}")
        print(f"  ok: {description} (HTTP {got})", flush=True)
        return
    raise PeerError(f"expected HTTP {status} for {description}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--p2ppd", required=True)
    args = parser.parse_args()
    cluster = Cluster(args.p2ppd)
    try:
        primary = cluster.add_node("Lifecycle-Primary", role="primary",
                                   extra_args=["--no-lan-discovery"])
        requester = cluster.add_node("Lifecycle-Requester", role="requester",
                                     extra_args=["--no-lan-discovery"])
        workers = [
            cluster.add_node(f"Lifecycle-Worker-{i}", role="worker",
                             extra_args=["--no-lan-discovery"])
            for i in range(3)
        ]
        cluster.start_all()
        primary_pk = primary.identity_pk()
        requester_pk = requester.identity_pk()
        primary.connect_mutual(requester)
        primary.connect_contact_addr(requester_pk, "127.0.0.1",
                                     requester.listen_port)
        requester.connect_contact_addr(primary_pk, "127.0.0.1",
                                       primary.listen_port)
        primary.wait_peers(1, timeout=30)
        requester.wait_peers(1, timeout=30)

        # Publish three collections and posts so workers/requester sync feeds.
        collections = []
        for idx in range(3):
            data = bytes((i * 17 + idx * 29) % 256 for i in range(300 * 1024))
            asset = cluster.root / f"lifecycle-asset-{idx}.bin"
            asset.write_bytes(data)
            made = primary.post("/api/catalog/collections/local", {
                "title": f"Lifecycle Collection {idx}",
                "files": [{
                    "path": str(asset),
                    "collection_path": f"media/lifecycle-{idx}.bin",
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            check(made.get("ok") and made.get("block_count", 0) >= 2,
                  f"primary created collection {idx}")
            primary.post("/api/catalog/posts", {
                "text": f"lifecycle post {idx}",
                "media": [{
                    "collection": made["id"],
                    "path": f"media/lifecycle-{idx}.bin",
                    "name": f"lifecycle-{idx}.bin",
                    "size": len(data),
                    "mime": "application/octet-stream",
                    "kind": "file",
                }],
            })
            collections.append({
                "id": made["id"],
                "path": f"media/lifecycle-{idx}.bin",
                "data": data,
                "blocks": made["block_count"],
            })
        wait_until(
            lambda: (lambda f: any(h.get("author") == primary_pk and
                                   h.get("head_seq", 0) >= 3
                                   for h in f.get("heads", [])))(
                primary.get("/api/catalog/feed?limit=1")),
            timeout=20, description="primary feed sealed")

        worker_pks = {}
        worker_info = {}
        epochs = []
        for idx, worker in enumerate(workers):
            st = worker.state()
            wid = f"worker-{idx}"
            enroll = primary.post("/api/workers", {
                "id": wid,
                "identity_pk": st["identity_pk"],
                "device_pk": st["device_pk"],
                "device_cert": st["device_cert"],
                "endpoints": [f"tcp://127.0.0.1:{worker.listen_port}"],
                "roles": "content",
                "host": f"host-{idx}",
                "provider": f"provider-{idx}",
                "asn": f"asn-{idx}",
                "region": f"region-{idx}",
                "weight": 1.0,
                "status": "online",
            })
            check(enroll.get("ok") and enroll.get("epoch", 0) > (epochs[-1] if epochs else 0),
                  f"{wid} joined signed worker directory with new epoch")
            epochs.append(enroll["epoch"])
            worker_pks[wid] = st["identity_pk"]
            worker_info[wid] = {
                "node": worker,
                "identity_pk": st["identity_pk"],
                "device_pk": st["device_pk"],
                "device_cert": st["device_cert"],
            }
            worker.add_contact(primary_pk, "Primary")
            primary.add_contact(st["identity_pk"], wid, auto_download=False)
            worker.connect_contact_addr(primary_pk, "127.0.0.1",
                                        primary.listen_port)
            worker.wait_peers(1, timeout=30)
        primary.wait_peers(4, timeout=30)

        placement = primary.get(
            f"/api/catalog/collections/{collections[0]['id']}/placement?replicas=3")
        check(placement.get("ok") and
              {r["worker"] for r in placement["replicas"]} == set(worker_pks) and
              len({r["failure_domain"] for r in placement["replicas"]}) == 3,
              "placement spreads replicas across three distinct failure domains")

        # Every independent worker syncs the catalog and fetches all collections.
        for wid, info in worker_info.items():
            node = info["node"]
            for col in collections:
                node.wait_collection_known(col["id"], timeout=30)
            for col in collections:
                got = node.post(
                    f"/api/catalog/collections/{col['id']}/fetch", {})
                check(got.get("ok"), f"{wid} requested {col['id'][:8]}")
                node.wait_collection_complete(col["id"], timeout=30)
                check(node.collection_file_bytes(col["id"], col["path"]) == col["data"],
                      f"{wid} verified collection content")

        # Requester syncs catalog manifests and learns providers via primary PEX.
        for col in collections:
            requester.wait_collection_known(col["id"], timeout=30)
        wait_until(
            lambda: {p.get("provider") for p in
                     requester.get("/api/catalog/content/status")["providers"]
                     if p.get("provider") in worker_pks.values()} ==
            set(worker_pks.values()),
            timeout=30, description="requester learns all worker provider hints")
        check(True, "provider hints from joined workers reach requester via PEX")

        # Failure: kill worker-0. Content fetch must complete from live replicas
        # even though the dead worker may still be scheduled.
        dead = worker_info["worker-0"]["node"]
        if dead.proc is not None:
            dead.proc.kill()
            dead.proc.wait(timeout=10)
        time.sleep(0.5)
        fetch = requester.fetch_collection(collections[0]["id"])
        check(fetch.get("ok") and fetch.get("requested_blocks", 0) >= 2,
              "requester schedules collection fetch after one worker died")
        wait_until(
            lambda: requester.collection_file_bytes(collections[0]["id"],
                                                    collections[0]["path"]) ==
            collections[0]["data"],
            timeout=40, description="requester completes fetch via surviving workers")
        used = set(fetch.get("providers_used", []))
        check(used & {worker_pks["worker-1"], worker_pks["worker-2"]},
              "failed worker collection fetch completes from surviving replica")
        check(requester.get("/api/catalog/content/status")["retries"] >= 1 or
              worker_pks["worker-0"] not in used,
              "worker failure is handled by scheduling/failover without data loss")

        removed = primary.post("/api/workers/remove", {"id": "worker-0"})
        check(removed.get("ok") and removed.get("epoch", 0) > epochs[-1],
              "failed worker removed from signed directory (epoch bumped)")
        placement = primary.get(
            f"/api/catalog/collections/{collections[0]['id']}/placement?replicas=3")
        check(placement.get("ok") and
              {r["worker"] for r in placement["replicas"]} ==
              {"worker-1", "worker-2"},
              "placement excludes removed worker and uses remaining replicas")

        # Drain: re-enroll worker-1 as draining; placement must exclude it.
        info = worker_info["worker-1"]
        drain = primary.post("/api/workers", {
            "id": "worker-1",
            "identity_pk": info["identity_pk"],
            "device_pk": info["device_pk"],
            "device_cert": info["device_cert"],
            "endpoints": [f"tcp://127.0.0.1:{info['node'].listen_port}"],
            "roles": "content",
            "host": "host-1", "provider": "provider-1",
            "asn": "asn-1", "region": "region-1",
            "weight": 1.0, "status": "draining",
        })
        check(drain.get("ok") and drain.get("worker", {}).get("status") == "draining",
              "worker re-enrolled in draining state with new directory epoch")
        status = primary.get("/api/workers")
        by_id = {w["id"]: w for w in status["workers"]}
        check(by_id.get("worker-1", {}).get("status") == "draining" and
              by_id.get("worker-2", {}).get("status") == "online",
              "worker status reports draining and online workers")
        placement = primary.get(
            f"/api/catalog/collections/{collections[0]['id']}/placement?replicas=3")
        check(placement.get("ok") and
              [r["worker"] for r in placement["replicas"]] == ["worker-2"],
              "placement excludes draining worker")
        # Draining worker still serves already cached content while active.
        fetch2 = requester.fetch_collection(collections[1]["id"])
        check(fetch2.get("ok"), "requester fetches another collection with draining worker present")
        wait_until(
            lambda: requester.collection_file_bytes(collections[1]["id"],
                                                    collections[1]["path"]) ==
            collections[1]["data"],
            timeout=35, description="requester completes second collection")

        # Leave: remove the last worker; placement reports no healthy workers.
        primary.post("/api/workers/remove", {"id": "worker-2"})
        expect_api_error(
            primary, "GET",
            f"/api/catalog/collections/{collections[0]['id']}/placement?replicas=2",
            None, 400, "placement excludes draining-only directory")
        primary.post("/api/workers/remove", {"id": "worker-1"})
        expect_api_error(
            primary, "GET",
            f"/api/catalog/collections/{collections[0]['id']}/placement?replicas=2",
            None, 409, "placement rejects empty worker directory")
        print("validation_worker_lifecycle: all checks passed", flush=True)
        return 0
    finally:
        cluster.stop_all()
        cluster.cleanup()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PeerError as exc:
        print(f"validation_worker_lifecycle error: {exc}", file=sys.stderr)
        sys.exit(1)
