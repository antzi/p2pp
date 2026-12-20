#!/usr/bin/env python3
"""Tests for host preflight inventory and installer conflict/deployment policy."""

from __future__ import annotations

import os
import socket
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"
PREFLIGHT = SCRIPTS / "peeria-node-preflight.sh"
INSTALLER = SCRIPTS / "install-peeria-node.sh"


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def base_env(tmp: Path) -> dict[str, str]:
    env = os.environ.copy()
    env.update({
        "PEERIA_PREFLIGHT_ETC_ROOT": str(tmp / "etc"),
        "PEERIA_PREFLIGHT_VAR_ROOT": str(tmp / "var"),
        "PEERIA_PREFLIGHT_INSTALL_ROOT": str(tmp / "opt"),
        "PEERIA_PREFLIGHT_SYSTEMD_ROOTS": str(tmp / "units"),
        "PEERIA_PREFLIGHT_DOCKER_BIN": "/nonexistent/docker",
        "PEERIA_PREFLIGHT_SS_BIN": "/nonexistent/ss",
        "PEERIA_PREFLIGHT_PROC_ROOT": str(tmp / "proc"),
    })
    (tmp / "etc").mkdir(parents=True, exist_ok=True)
    (tmp / "var").mkdir(parents=True, exist_ok=True)
    (tmp / "opt").mkdir(parents=True, exist_ok=True)
    (tmp / "units").mkdir(parents=True, exist_ok=True)
    return env


def run_script(script: Path, args: list[str], env: dict[str, str]):
    return subprocess.run(["bash", str(script)] + args, env=env,
                          capture_output=True, text=True)


def install_plan(env: dict[str, str], *args: str):
    proc = run_script(INSTALLER, ["--preflight"] + list(args), env)
    if proc.returncode != 0:
        raise AssertionError(f"installer preflight failed: {proc.stderr}\n{proc.stdout}")
    plan = {}
    for line in proc.stdout.splitlines():
        if " : " in line:
            key, value = line.split(" : ", 1)
            plan[key.strip()] = value.strip()
    return proc.stdout, plan


def test_empty_host_installs_native_first_primary() -> None:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        env = base_env(tmp)
        inv = run_script(PREFLIGHT, ["inventory"], env)
        check(inv.returncode == 0 and inv.stdout.strip() == "",
              "preflight inventory is empty on a fresh host")
        check(run_script(PREFLIGHT, ["has-primary"], env).returncode != 0,
              "fresh host has no existing primary")
        out, plan = install_plan(env)
        check(plan.get("deployment mode") == "native" and
              plan.get("action") == "install" and
              plan.get("instance") == "peeria-node" and
              "http=8787" in plan.get("ports", "") and
              "listen=6881/tcp" in plan.get("ports", "") and
              "dht=6881/udp" in plan.get("ports", ""),
              "first primary on fresh host auto-selects native systemd deployment")
        check(plan.get("systemd service") == "peeria-node.service" and
              plan.get("config dir") == "/etc/peeria-node" and
              plan.get("data dir") == "/var/lib/peeria-node",
              "native plan uses dedicated systemd config/data paths")


def test_existing_primary_prompts_update_or_new_container() -> None:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        env = base_env(tmp)
        etc = tmp / "etc" / "peeria-node"
        etc.mkdir(parents=True)
        (etc / "node.conf").write_text(
            f"data_dir={tmp}/var/peeria-node\n"
            "http_port=8787\nlisten_port=6881\ndht_port=6881\n"
            "name=Existing Primary\n", encoding="utf-8")
        inv = run_script(PREFLIGHT, ["inventory"], env)
        check("NATIVE\tpeeria-node\t" in inv.stdout and
              "8787\t6881\t6881" in inv.stdout,
              "preflight detects existing native config and ports")
        check(run_script(PREFLIGHT, ["has-primary"], env).returncode == 0,
              "preflight reports existing primary")
        check(run_script(PREFLIGHT, ["name-exists", "peeria-node"], env).returncode == 0,
              "name-exists detects native instance name")
        out, plan = install_plan(env)
        check(plan.get("action") == "install" and
              plan.get("deployment mode") == "container" and
              plan.get("instance") == "peeria-node-2",
              "non-interactive new install next to existing primary is container with unique instance")
        check(plan.get("container") == "peeria-node-2" and
              plan.get("volume") == "peeria-node-2-data" and
              plan.get("install dir") == "/opt/peeria-node-2",
              "secondary container gets unique container, volume and install dir")
        check("http=8788" in plan.get("ports", "") and
              "listen=6882/tcp" in plan.get("ports", "") and
              "dht=6882/udp" in plan.get("ports", ""),
              "secondary container auto-selects ports avoiding existing native config")
        check("8787" not in plan.get("ports", "").replace("8788", ""),
              "secondary plan does not reuse existing HTTP port")
        check(plan.get("ports", "").count("8787") == 0,
              "existing HTTP port is reserved even when no listener is running")

        out, plan = install_plan(env, "--update")
        check(plan.get("action") == "update" and
              plan.get("deployment mode") == "native" and
              plan.get("instance") == "peeria-node" and
              plan.get("ports") == "http=8787 listen=6881/tcp dht=6881/udp",
              "--update preserves existing native instance mode and ports")
        check(plan.get("data dir") == f"{tmp}/var/peeria-node" and
              plan.get("node name") == "Existing Primary",
              "native update plan reads existing config values")

        proc = run_script(INSTALLER, ["--preflight", "--instance", "peeria-node"], env)
        check(proc.returncode != 0 and "already exists" in proc.stderr,
              "explicit conflicting instance name is rejected")

        proc = run_script(INSTALLER, ["--preflight", "--mode", "container",
                                      "--instance", "peeria-node-2"], env)
        check(proc.returncode == 0 and "deployment mode           : container" in proc.stdout,
              "explicit container mode is honored for a new instance")


def test_existing_container_install_update_and_new() -> None:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        env = base_env(tmp)
        inst = tmp / "opt" / "peeria-node"
        inst.mkdir(parents=True)
        (inst / ".env").write_text(
            "PEERIA_INSTANCE=peeria-node\n"
            "PEERIA_CONTAINER_NAME=peeria-node\n"
            "PEERIA_VOLUME_NAME=peeria-node-data\n"
            "PEERIA_IMAGE=antzi/peeria-node:latest\n"
            "PEERIA_NAME=Container Primary\n"
            "PEERIA_HTTP_PORT=8790\n"
            "PEERIA_HTTP_BIND=0.0.0.0\n"
            "PEERIA_LISTEN_PORT=6890\n"
            "PEERIA_DHT_PORT=6890\n"
            "PEERIA_BACKUP_ALL=1\nPEERIA_AUTO_SHARE=/shared\n"
            "PEERIA_AUTO_SHARE_RECURSIVE=1\nPEERIA_API_TOKEN=tok123\n"
            "PEERIA_COMPANION=0\nPEERIA_PUBLIC_HOST=\n"
            "PEERIA_SSH_PORT=2222\nPEERIA_TUNNEL_PORT=16881\n",
            encoding="utf-8")
        inv = run_script(PREFLIGHT, ["inventory"], env)
        check("CONTAINER_INSTALL\tpeeria-node\tpeeria-node\tpeeria-node-data" in inv.stdout and
              "8790\t6890\t6890" in inv.stdout,
              "preflight detects existing container installation and .env ports")
        out, plan = install_plan(env)
        check(plan.get("action") == "install" and
              plan.get("deployment mode") == "container" and
              plan.get("instance") == "peeria-node-2",
              "new install next to existing container primary is secondary container")
        out, plan = install_plan(env, "--update")
        check(plan.get("action") == "update" and
              plan.get("deployment mode") == "container" and
              plan.get("instance") == "peeria-node" and
              plan.get("container") == "peeria-node" and
              plan.get("volume") == "peeria-node-data" and
              plan.get("ports") == "http=8790 listen=6890/tcp dht=6890/udp" and
              plan.get("install dir") == str(inst),
              "--update preserves existing container names, volume, directory and ports")

        # Companion requests on an empty host are container-first in auto mode.
        with tempfile.TemporaryDirectory() as td2:
            tmp2 = Path(td2)
            env2 = base_env(tmp2)
            out, plan = install_plan(env2, "--companion", "--public-host", "node.example.com")
            check(plan.get("deployment mode") == "container" and
                  "companion                 : yes" in out,
                  "companion gateway request auto-selects container mode on first primary")
            proc = run_script(INSTALLER, ["--preflight", "--mode", "native",
                                          "--companion", "--public-host", "node.example.com"], env2)
            check(proc.returncode != 0 and "container mode" in proc.stderr,
                  "native mode rejects managed companion sshd")


def test_preflight_port_probe() -> None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.bind(("127.0.0.1", 0))
    sock.listen(1)
    port = sock.getsockname()[1]
    try:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            env = base_env(tmp)
            # Use the real host probe for this check.
            env.pop("PEERIA_PREFLIGHT_SS_BIN", None)
            env["PEERIA_PREFLIGHT_PROC_ROOT"] = "/proc"
            check(run_script(PREFLIGHT, ["port-free", "tcp", str(port)], env).returncode != 0,
                  "port-free reports an occupied TCP port")
            proc = run_script(INSTALLER, ["--preflight", "--mode", "container",
                                          "--http-port", str(port)], env)
            check(proc.returncode != 0 and "HTTP port" in proc.stderr,
                  "installer rejects an explicit busy HTTP port")
    finally:
        sock.close()
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        env = base_env(tmp)
        env.pop("PEERIA_PREFLIGHT_SS_BIN", None)
        env["PEERIA_PREFLIGHT_PROC_ROOT"] = "/proc"
        check(run_script(PREFLIGHT, ["port-free", "tcp", str(port)], env).returncode == 0,
              "port-free reports TCP port free after listener closes")


def test_docker_inventory_mock() -> None:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        env = base_env(tmp)
        mock = tmp / "mock-docker"
        mock.write_text(
            "#!/bin/sh\n"
            "case \"$1\" in\n"
            "  info) exit 0 ;;\n"
            "  ps) printf 'peeria-node|primary|peeria-node|\\npeeria-worker-1|worker||worker-1\\n' ;;\n"
            "  volume) printf 'peeria-node-data\\npeeria-node-2-data\\nother\\n' ;;\n"
            "  *) exit 1 ;;\n"
            "esac\n", encoding="utf-8")
        os.chmod(mock, 0o755)
        env["PEERIA_PREFLIGHT_DOCKER_BIN"] = str(mock)
        inv = run_script(PREFLIGHT, ["inventory"], env)
        check("DOCKER_PRIMARY\tpeeria-node\tpeeria-node\tprimary" in inv.stdout and
              "DOCKER_WORKER\tpeeria-worker-1\tworker-1" in inv.stdout and
              "DOCKER_VOLUME\tpeeria-node-data" in inv.stdout,
              "preflight parses Docker primary/worker labels and volumes")
        check(run_script(PREFLIGHT, ["name-exists", "peeria-node-2-data"], env).returncode == 0 and
              run_script(PREFLIGHT, ["name-exists", "peeria-worker-1"], env).returncode == 0,
              "name-exists detects Docker volumes and worker containers")


def test_script_static_policy_checks() -> None:
    text = INSTALLER.read_text(encoding="utf-8")
    for needle in ["--mode", "--instance", "--update", "--preflight",
                   "--native-binary", "--native-deb", "--package-url",
                   "peeria-node-preflight.sh", "DEPLOY_MODE", "container-first",
                   "deployment mode           : $DEPLOY_MODE"]:
        check(needle in text, f"installer includes policy/preflight support: {needle!r}")
    harden = (SCRIPTS / "harden-peeria-vps.sh").read_text(encoding="utf-8")
    check("AUTH_EXISTING" in harden and "Preserve existing" in harden and
          "ALLOW_USERS" in harden and "DROPIN_BACKUP" in harden,
          "hardening merges keys and preserves existing AllowUsers with drop-in backup")
    help_text = subprocess.run([str(INSTALLER), "--help"],
                               capture_output=True, text=True, check=True).stdout
    check("--mode MODE" in help_text and "--preflight" in help_text and
          "First primary" in help_text and "container" in help_text,
          "installer help documents native/container policy and preflight mode")


def main() -> int:
    test_empty_host_installs_native_first_primary()
    test_existing_primary_prompts_update_or_new_container()
    test_existing_container_install_update_and_new()
    test_preflight_port_probe()
    test_docker_inventory_mock()
    test_script_static_policy_checks()
    print("test_install_preflight: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
