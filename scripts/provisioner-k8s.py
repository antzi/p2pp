#!/usr/bin/env python3
"""Kubernetes command provisioner for scripts/peeria-worker-pool.py.

Implements the JSON stdin/stdout command provisioner protocol using `kubectl`
(Pod-per-worker, hostNetwork + hostPath data directory for simple clusters /
k3s single-node deployments). For production clusters, adapt the manifest to
use a PVC/CSI volume and Service/NodePort or hostNetwork node placement.

Example:
  scripts/peeria-worker-pool.py --primary-url http://127.0.0.1:8787 \
      --p2ppd build/server/p2ppd --provisioner command \
      --provisioner-command "scripts/provisioner-k8s.py --namespace peeria \
          --image peeria-worker:latest --host-root /var/lib/peeria-workers"
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import shlex
import subprocess
import sys
import uuid
from pathlib import Path


def run_kubectl(kubectl_bin: list[str], args: list[str], stdin: str | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(kubectl_bin + args, input=stdin, capture_output=True,
                          text=True, timeout=120)


def provision(args, spec: dict) -> dict:
    worker_id = str(spec["worker_id"])
    listen_port = int(spec["listen_port"])
    dht_port = int(spec["dht_port"])
    http_port = int(spec["http_port"])
    pod_name = args.name_prefix + worker_id + "-" + uuid.uuid4().hex[:8]
    data_dir = str(Path(args.host_root) / worker_id / "data")
    worker_api_token = secrets.token_hex(32)
    if args.prepare_host_dir:
        Path(data_dir).mkdir(parents=True, exist_ok=True)
    container_args = [
        "--data-dir", "/data",
        "--listen-port", str(listen_port),
        "--dht-port", str(dht_port),
        "--http-bind", "0.0.0.0",
        "--http-port", str(http_port),
        "--name", str(spec.get("name", f"Peeria Worker {worker_id}")),
        "--log-level", args.log_level,
        "--no-upnp",
        "--no-lan-discovery",
    ]
    container = {
        "name": "worker",
        "image": args.image,
        "imagePullPolicy": args.image_pull_policy,
        "args": container_args,
        "ports": [
            {"name": "http", "containerPort": http_port, "protocol": "TCP"},
            {"name": "p2p", "containerPort": listen_port, "protocol": "TCP"},
            {"name": "dht", "containerPort": dht_port, "protocol": "UDP"},
        ],
        "volumeMounts": [{"name": "data", "mountPath": "/data"}],
        "env": [{"name": "PEERIA_API_TOKEN", "value": worker_api_token}],
        "securityContext": {
            "runAsUser": args.uid,
            "runAsGroup": args.gid,
        },
    }
    limits = {}
    if args.memory:
        limits["memory"] = args.memory
    if args.cpu:
        limits["cpu"] = args.cpu
    if limits:
        container["resources"] = {"limits": limits}
    pod = {
        "apiVersion": "v1",
        "kind": "Pod",
        "metadata": {
            "name": pod_name,
            "labels": {
                "app": "peeria-worker",
                "peeria.worker": "true",
                "peeria.worker_id": worker_id,
            },
        },
        "spec": {
            "restartPolicy": "Never",
            "hostNetwork": True,
            "dnsPolicy": "ClusterFirstWithHostNet",
            "containers": [container],
            "volumes": [{
                "name": "data",
                "hostPath": {"path": data_dir, "type": "DirectoryOrCreate"},
            }],
        },
    }
    if args.node_name:
        pod["spec"]["nodeName"] = args.node_name
    if args.service_account:
        pod["spec"]["serviceAccountName"] = args.service_account
    kubectl_bin = shlex.split(args.kubectl)
    proc = run_kubectl(kubectl_bin, ["apply", "-n", args.namespace, "-f", "-"],
                       stdin=json.dumps(pod))
    if proc.returncode != 0:
        raise RuntimeError("kubectl apply failed: " +
                           (proc.stderr or proc.stdout).strip()[:500])
    return {
        "ok": True,
        "http_url": f"http://{args.controller_http_host}:{http_port}",
        "endpoint": f"tcp://{args.advertise_host}:{listen_port}",
        "worker_api_token": worker_api_token,
        "placement": {
            "host": args.node_name or args.cluster_name,
            "provider": "kubernetes",
            "asn": "",
            "region": args.region,
        },
        "instance": {
            "provider": "kubernetes",
            "namespace": args.namespace,
            "pod_name": pod_name,
            "worker_id": worker_id,
            "host_data_dir": data_dir,
            "ports": {"http": http_port, "listen": listen_port, "dht": dht_port},
        },
    }


def destroy(args, instance: dict) -> dict:
    pod_name = instance.get("pod_name") or instance.get("name")
    namespace = instance.get("namespace") or args.namespace
    if not pod_name:
        return {"ok": True}
    kubectl_bin = shlex.split(args.kubectl)
    proc = run_kubectl(kubectl_bin, ["delete", "pod", str(pod_name),
                                     "-n", str(namespace), "--ignore-not-found=true",
                                     "--wait=true"])
    if proc.returncode != 0:
        raise RuntimeError("kubectl delete failed: " +
                           (proc.stderr or proc.stdout).strip()[:400])
    return {"ok": True}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kubectl", default=os.environ.get("PEERIA_KUBECTL_BIN", "kubectl"))
    parser.add_argument("--namespace", default=os.environ.get("PEERIA_K8S_NAMESPACE", "default"))
    parser.add_argument("--image", default=os.environ.get("PEERIA_WORKER_IMAGE",
                                                          "peeria-worker:latest"))
    parser.add_argument("--image-pull-policy", default="IfNotPresent",
                        choices=["Always", "IfNotPresent", "Never"])
    parser.add_argument("--host-root", default=os.environ.get("PEERIA_K8S_HOST_ROOT",
                                                               "/var/lib/peeria-workers"))
    parser.add_argument("--prepare-host-dir", action="store_true",
                        help="create hostPath dirs locally (single-node/local test only)")
    parser.add_argument("--name-prefix", default="peeria-worker-")
    parser.add_argument("--node-name", default="")
    parser.add_argument("--cluster-name", default="kubernetes",
                        help="failure-domain host label when --node-name is unset")
    parser.add_argument("--region", default="", help="optional failure-domain region label")
    parser.add_argument("--service-account", default="")
    parser.add_argument("--controller-http-host", default="127.0.0.1")
    parser.add_argument("--advertise-host", default="127.0.0.1")
    parser.add_argument("--uid", type=int, default=os.getuid())
    parser.add_argument("--gid", type=int, default=os.getgid())
    parser.add_argument("--log-level", default="info")
    parser.add_argument("--memory", default="")
    parser.add_argument("--cpu", default="")
    args = parser.parse_args()

    try:
        payload = json.loads(sys.stdin.read())
        action = payload.get("action")
        if action == "provision":
            result = provision(args, payload.get("spec") or {})
        elif action == "destroy":
            result = destroy(args, payload.get("instance") or {})
        else:
            result = {"ok": False, "error": f"unknown action: {action}"}
        print(json.dumps(result), flush=True)
        return 0 if result.get("ok") else 1
    except Exception as exc:  # noqa: BLE001
        print(json.dumps({"ok": False, "error": str(exc)}), flush=True)
        print(f"provisioner-k8s error: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
