#!/usr/bin/env python3
"""Unit checks for preparatory VPS hardening cloud-init generation."""

from __future__ import annotations

import importlib.util
import json
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"
sys.path.insert(0, str(SCRIPTS))

import peeria_vps_hardening as hardening  # noqa: E402

KEY_A = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl peeria-a@example"
KEY_B = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl peeria-b@example"


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def load_script(name: str):
    path = SCRIPTS / name
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), path)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    check(hardening.validate_username("deploy") == "deploy",
          "valid deploy user accepted")
    for bad in ["root", "BadUser", "a b", "", "x" * 40]:
        try:
            hardening.validate_username(bad)
            raise SystemExit(f"FAIL: invalid user accepted: {bad!r}")
        except hardening.HardeningError:
            pass
    check(True, "invalid and reserved usernames rejected")

    try:
        hardening.validate_public_key("ssh-ed25519 not-base64\nPermitRootLogin yes")
        raise SystemExit("FAIL: multiline key accepted")
    except hardening.HardeningError:
        pass
    check(True, "invalid/multiline public keys rejected")

    with tempfile.TemporaryDirectory() as td:
        key_file = Path(td) / "id_ed25519.pub"
        key_file.write_text(f"# comment\n{KEY_A}\n", encoding="utf-8")
        loaded = hardening.load_public_key_files([str(key_file)])
        check(loaded == [KEY_A], "public key file loaded and comments skipped")
        merged = hardening.merge_public_keys([KEY_A, KEY_B], [KEY_A])
        check(merged == [KEY_A, KEY_B], "public keys de-duplicated preserving order")

    config = hardening.render_cloud_init_hardening("operator", [KEY_A])
    for needle in [
        "- name: \"operator\"",
        "groups: sudo",
        "lock_passwd: true",
        "ALL=(ALL) NOPASSWD:ALL",
        "ssh_pwauth: false",
        "disable_root: true",
        "00-peeria-hardening.conf",
        "PermitRootLogin no",
        "PasswordAuthentication no",
        "KbdInteractiveAuthentication no",
        "AllowUsers operator",
        json.dumps(KEY_A),
    ]:
        check(needle in config, f"hardening cloud-config contains {needle!r}")
    check("ssh_authorized_keys" in config,
          "hardened cloud-config authorizes supplied keys")

    try:
        import yaml  # type: ignore
    except Exception:
        yaml = None
    if yaml is not None:
        parsed = yaml.safe_load(config)
        check(parsed.get("ssh_pwauth") is False and
              parsed.get("disable_root") is True and
              parsed["users"][0]["name"] == "operator" and
              parsed["users"][0]["ssh_authorized_keys"] == [KEY_A],
              "hardening cloud-config is valid YAML")

    empty_config = hardening.render_cloud_init_hardening("deploy", [])
    check("ssh_authorized_keys" not in empty_config,
          "empty key list does not emit an authorized_keys section")
    check("AllowUsers deploy" in empty_config,
          "empty key list still restricts SSH login to deploy")

    # Verify both VPS providers embed the preparatory hardening step by default.
    worker_token = "0123456789abcdef" * 4
    for script_name in ["provisioner-hetzner.py", "provisioner-digitalocean.py"]:
        mod = load_script(script_name)
        args = SimpleNamespace(
            user_data_file="",
            node_deb_url="https://example.invalid/peeria-node.deb",
            remote_p2ppd="/usr/bin/p2ppd",
            no_hardening=False,
            deploy_user="deploy",
        )
        text = mod.render_user_data(
            args, {}, "w-1", 18081, 16881, 16882, "Test Worker", [KEY_A],
            worker_api_token=worker_token)
        check(text.startswith("#cloud-config\n"), f"{script_name} emits cloud-config")
        check("00-peeria-hardening.conf" in text and
              "PasswordAuthentication no" in text and
              "PermitRootLogin no" in text and
              "ssh_pwauth: false" in text and
              "AllowUsers deploy" in text and
              KEY_A in text,
              f"{script_name} injects key-only deploy-user SSH hardening")
        safe_id = "w-1"
        exec_line = next((line for line in text.splitlines()
                          if line.strip().startswith("ExecStart=")), "")
        check(f"unit=peeria-worker-{safe_id}" in text and
              f"data_dir=/var/lib/peeria-worker-{safe_id}" in text and
              "http_port=18081" in text and "listen_port=16881" in text and
              "dht_port=16882" in text and
              "--listen-port 16881" in exec_line and
              "--dht-port 16882" in exec_line and
              "--http-port 18081" in exec_line and
              "--name \"Test Worker\"" in exec_line and
              "ExecStart=/usr/bin/p2ppd" in exec_line and
              "Test Worker" in text,
              f"{script_name} runs p2ppd via persistent per-worker unit and data dir/ports")
        check(f"/etc/systemd/system/peeria-worker-{safe_id}.service" in text and
              f"StateDirectory=peeria-worker-{safe_id}" in text and
              "DynamicUser=yes" in text and
              "NoNewPrivileges=true" in text and
              "ProtectSystem=strict" in text and
              "ProtectHome=true" in text and
              "Restart=on-failure" in text and
              f"EnvironmentFile=/etc/peeria-worker-{safe_id}.env" in text and
              f"PEERIA_API_TOKEN={worker_token}" in text and
              "systemctl daemon-reload" in text and
              'systemctl enable --now "$unit.service"' in text and
              "systemd-run" not in text,
              f"{script_name} writes hardened persistent systemd unit with env-file token")
        check(worker_token not in exec_line and "--token" not in text,
              f"{script_name} passes worker token through EnvironmentFile, not argv")
        check("peeria worker preflight" in text and "check_port()" in text and
              "data dir already exists" in text and
              "systemctl list-unit-files" in text and
              "conflicts with an existing Peeria Node config" in text,
              f"{script_name} cloud-init preflights ports/data dir/unit against existing nodes")
        reload_present = '"sh -c' in text or "sshd -t" in text
        check(reload_present and "sshd -t" in text,
              f"{script_name} validates/reloads sshd after applying drop-in")
        if yaml is not None:
            parsed = yaml.safe_load(text)
            check(isinstance(parsed, dict) and
                  parsed.get("ssh_pwauth") is False and
                  parsed.get("disable_root") is True and
                  parsed.get("users", [{}])[0].get("name") == "deploy",
                  f"{script_name} generated cloud-config is valid YAML")
            runcmd = parsed.get("runcmd") if isinstance(parsed, dict) else None
            script = next((entry for entry in (runcmd or [])
                           if isinstance(entry, str) and "set -eu" in entry), "")
            bash_check = subprocess.run(
                ["bash", "-n"], input=script, text=True,
                capture_output=True)
            check(bool(script) and bash_check.returncode == 0,
                  f"{script_name} bootstrap shell script passes bash -n")
        args.no_hardening = True
        plain = mod.render_user_data(
            args, {}, "w-1", 18081, 16881, 16882, "Test Worker", [KEY_A],
            worker_api_token=worker_token)
        check("00-peeria-hardening.conf" not in plain and
              "ssh_pwauth" not in plain and
              "DynamicUser=yes" in plain and
              f"EnvironmentFile=/etc/peeria-worker-{safe_id}.env" in plain and
              "systemd-run" not in plain,
              f"{script_name} supports --no-hardening opt-out")
        with tempfile.TemporaryDirectory() as td:
            tpl = Path(td) / "user-data.tpl"
            tpl.write_text("#cloud-config\n# __WORKER_API_TOKEN__\n",
                           encoding="utf-8")
            custom_args = SimpleNamespace(
                user_data_file=str(tpl),
                node_deb_url="",
                no_hardening=True,
            )
            custom = mod.render_user_data(
                custom_args, {}, "w-1", 18081, 16881, 16882, "Test Worker",
                [KEY_A], worker_api_token=worker_token)
            check(custom == f"#cloud-config\n# {worker_token}\n",
                  f"{script_name} substitutes __WORKER_API_TOKEN__ in custom user-data")

    # Direct provisioner checks: generated per-worker tokens are returned and
    # never embedded in provider instance/destroy metadata.
    hetzner = load_script("provisioner-hetzner.py")
    hetzner_calls = []

    def hetzner_api(base, token, method, path, body=None):
        hetzner_calls.append((method, path, body))
        if method == "POST" and path == "/servers":
            return 201, {"server": {
                "id": 42, "status": "running",
                "public_net": {"ipv4": {"ip": "127.0.0.1"}},
                "datacenter": {"location": {"name": "fsn1"}},
            }}
        return 200, {}

    hetzner.api_call = hetzner_api
    hetzner_args = SimpleNamespace(
        api_base="http://mock", name_prefix="peeria-worker-",
        server_type="cx22", image="ubuntu-24.04", location="fsn1",
        ssh_keys="", no_hardening=True, user_data_file="",
        node_deb_url="https://example.invalid/peeria-node.deb",
        remote_p2ppd="/usr/bin/p2ppd", create_timeout=5.0,
        poll_interval=0.01, advertise_host="127.0.0.1",
        controller_http_host="127.0.0.1", deploy_user="deploy",
        deploy_public_key_file=[],
    )
    spec = {"worker_id": "w-1", "listen_port": 16881, "dht_port": 16882,
            "http_port": 18081, "name": "Test Worker"}
    hetzner_result = hetzner.provision(hetzner_args, spec, "provider-token")
    htoken = hetzner_result.get("worker_api_token", "")
    huser_data = next(body["user_data"] for method, path, body in hetzner_calls
                      if method == "POST")
    check(bool(re.fullmatch(r"[0-9a-f]{32,128}", htoken)) and
          f"PEERIA_API_TOKEN={htoken}" in huser_data and
          "DynamicUser=yes" in huser_data,
          "Hetzner provisioner generates/returns per-worker token injected into env file")
    hetzner_result2 = hetzner.provision(hetzner_args, spec, "provider-token")
    htoken2 = hetzner_result2.get("worker_api_token", "")
    huser_data2 = [body["user_data"] for method, path, body in hetzner_calls
                   if method == "POST"][-1]
    check(htoken2 != htoken and
          bool(re.fullmatch(r"[0-9a-f]{32,128}", htoken2)) and
          f"PEERIA_API_TOKEN={htoken2}" in huser_data2,
          "Hetzner provisioner generates a fresh token per worker")

    digitalocean = load_script("provisioner-digitalocean.py")
    do_calls = []

    def do_api(base, token, method, path, body=None):
        do_calls.append((method, path, body))
        if method == "POST" and path == "/droplets":
            return 202, {"droplet": {
                "id": 77, "status": "new", "region": {"slug": "nyc3"},
                "networks": {"v4": []},
            }}
        if method == "GET" and path == "/droplets/77":
            return 200, {"droplet": {
                "id": 77, "status": "active", "region": {"slug": "nyc3"},
                "networks": {"v4": [{"ip_address": "127.0.0.1",
                                     "type": "public"}]},
            }}
        if method == "DELETE":
            return 204, {}
        return 200, {}

    digitalocean.api_call = do_api
    do_args = SimpleNamespace(
        api_base="http://mock", name_prefix="peeria-worker-",
        region="nyc3", size="s-1vcpu-1gb", image="ubuntu-24-04-x64",
        ssh_keys="", no_hardening=True, user_data_file="", ipv6=False,
        monitoring=False, node_deb_url="https://example.invalid/peeria-node.deb",
        remote_p2ppd="/usr/bin/p2ppd", create_timeout=5.0,
        poll_interval=0.01, advertise_host="127.0.0.1",
        controller_http_host="127.0.0.1", deploy_user="deploy",
        deploy_public_key_file=[],
    )
    do_result = digitalocean.provision(do_args, spec, "provider-token")
    dotoken = do_result.get("worker_api_token", "")
    doud = next(body["user_data"] for method, path, body in do_calls
                if method == "POST")
    check(bool(re.fullmatch(r"[0-9a-f]{32,128}", dotoken)) and
          f"PEERIA_API_TOKEN={dotoken}" in doud and
          "DynamicUser=yes" in doud,
          "DigitalOcean provisioner generates/returns per-worker token injected into env file")
    do_destroy = digitalocean.destroy(
        do_args, do_result.get("instance", {}), "provider-token")
    check(dotoken not in json.dumps(do_result.get("instance", {})) and
          dotoken not in json.dumps(do_destroy) and
          do_destroy.get("ok") is True,
          "DigitalOcean destroy payload/result carries no worker token")
    hetzner_destroy = hetzner.destroy(
        hetzner_args, hetzner_result.get("instance", {}), "provider-token")
    check(htoken not in json.dumps(hetzner_result.get("instance", {})) and
          htoken not in json.dumps(hetzner_destroy) and
          hetzner_destroy.get("ok") is True,
          "Hetzner destroy payload/result carries no worker token")

    # Docker provider: token is generated, passed via process env + `-e VAR`
    # (never argv), returned in the result, and redacted from errors.
    docker_mod = load_script("provisioner-docker.py")
    docker_args = SimpleNamespace(
        docker="docker", image="peeria-worker:test", network="host",
        publish_host="127.0.0.1", http_publish_host="127.0.0.1",
        controller_http_host="127.0.0.1", advertise_host="127.0.0.1",
        placement_host="", placement_provider="docker", placement_region="",
        placement_asn="", name_prefix="peeria-worker-", log_level="info",
        memory="", cpus="",
    )
    docker_mod.check_conflicts = lambda *a, **k: None
    docker_calls = []

    def fake_docker(docker_bin, cmd, env=None):
        docker_calls.append((list(cmd), dict(env) if env else None))
        return subprocess.CompletedProcess(docker_bin + cmd, 0,
                                           "container-123\n", "")

    docker_mod.run_docker = fake_docker
    with tempfile.TemporaryDirectory() as td:
        docker_spec = dict(spec)
        docker_spec["data_dir"] = td
        dresult = docker_mod.provision(docker_args, docker_spec)
        dtoken = dresult.get("worker_api_token", "")
        run_cmd, run_env = next((cmd, env) for cmd, env in docker_calls
                                if cmd and cmd[0] == "run")
        check(bool(re.fullmatch(r"[0-9a-f]{32,128}", dtoken)) and
              dtoken == (run_env or {}).get("PEERIA_API_TOKEN") and
              "PEERIA_API_TOKEN" in run_cmd and
              dtoken not in " ".join(run_cmd) and
              dtoken not in json.dumps(dresult.get("instance", {})),
              "Docker provider passes/returns worker token via env, not argv")

        leaked = {}

        def failing_docker(docker_bin, cmd, env=None):
            token = (env or {}).get("PEERIA_API_TOKEN", "")
            leaked["token"] = token
            return subprocess.CompletedProcess(
                docker_bin + cmd, 1, "", f"docker failure token={token}")

        docker_mod.run_docker = failing_docker
        try:
            docker_mod.provision(docker_args, docker_spec)
            raise SystemExit("FAIL: docker failure was not raised")
        except RuntimeError as exc:
            check(bool(leaked.get("token")) and
                  leaked["token"] not in str(exc) and "[redacted]" in str(exc),
                  "Docker provider redacts token from failure errors")

    with tempfile.TemporaryDirectory() as td:
        key_path = Path(td) / "pub"
        key_path.write_text(KEY_A + "\n", encoding="utf-8")
        proc = subprocess.run(
            [sys.executable, str(SCRIPTS / "peeria_vps_hardening.py"),
             "--user", "deploy", "--ssh-key-file", str(key_path)],
            capture_output=True, text=True, check=True)
        check("AllowUsers deploy" in proc.stdout and KEY_A in proc.stdout,
              "hardening fragment CLI renders deploy user and key")
        bad = subprocess.run(
            [sys.executable, str(SCRIPTS / "peeria_vps_hardening.py"),
             "--user", "root"], capture_output=True, text=True)
        check(bad.returncode != 0, "hardening fragment CLI rejects reserved user")

    for script in ["harden-peeria-vps.sh", "install-peeria-node.sh",
                   "peeria-node-preflight.sh"]:
        subprocess.run(["bash", "-n", str(SCRIPTS / script)], check=True)
    installer = (SCRIPTS / "install-peeria-node.sh").read_text(encoding="utf-8")
    check("--harden-ssh" in installer and "--deploy-user" in installer and
          "--ssh-key-file" in installer and
          "harden-peeria-vps.sh" in installer and
          "PEERIA_HARDEN_SSH" in installer,
          "install-peeria-node.sh exposes preparatory hardening options")
    call_line = next((i for i, line in enumerate(installer.splitlines(), 1)
                      if line.strip() == "harden_vps_if_requested"), None)
    install_lines = [i for i, line in enumerate(installer.splitlines(), 1)
                     if line.strip() in ("install_native", "install_container")]
    deps_call_line = max(install_lines) if install_lines else None
    check(call_line is not None and deps_call_line is not None and
          call_line < deps_call_line,
          "installer runs preparatory hardening before installation")
    help_text = subprocess.run(
        [str(SCRIPTS / "install-peeria-node.sh"), "--help"],
        capture_output=True, text=True, check=True).stdout
    check("--harden-ssh" in help_text and "FIRST STEP" in help_text,
          "installer help documents hardening as the first step")

    standalone = (SCRIPTS / "harden-peeria-vps.sh").read_text(encoding="utf-8")
    check("00-peeria-hardening.conf" in standalone and
          "PermitRootLogin no" in standalone and
          "PasswordAuthentication no" in standalone and
          "AllowUsers" in standalone and
          "--inherit-authorized-keys" in standalone and
          "--inherit-authorized-keys /root/.ssh/authorized_keys" in installer,
          "standalone existing-VPS hardening script writes sshd drop-in and preserves root keys")

    # Exercise the real authorized_keys merge helpers (without touching system
    # state) with existing deploy-user keys, root-only operator keys with SSH
    # options, duplicates, comments and the new Peeria key.
    key_with_options = 'from="203.0.113.0/24",restrict ' + KEY_A
    root_with_options = 'command="/usr/bin/true" ' + KEY_B
    peeria_key = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl peeria-byo-vm"
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        target_home = tmp / "home" / "deploy" / ".ssh"
        root_home = tmp / "root" / ".ssh"
        target_home.mkdir(parents=True)
        root_home.mkdir(parents=True)
        target_file = target_home / "authorized_keys"
        root_file = root_home / "authorized_keys"
        new_key_file = tmp / "peeria.pub"
        missing_inherit = tmp / "missing-authorized_keys"
        empty_inherit = tmp / "empty-authorized_keys"
        empty_inherit.write_text("", encoding="utf-8")
        out_file = tmp / "merged-authorized_keys"
        target_file.write_text(
            "# existing deploy comment\n" + key_with_options + "\n"
            + KEY_A + "\n", encoding="utf-8")
        root_file.write_text(
            "# existing root comment\n" + root_with_options + "\n"
            + key_with_options + "\n", encoding="utf-8")
        new_key_file.write_text(KEY_A + "\n" + peeria_key + "\n",
                                encoding="utf-8")
        bash = f"""
set -euo pipefail
source {shlex.quote(str(SCRIPTS / 'harden-peeria-vps.sh'))}
INHERIT_AUTH_FILES=({shlex.quote(str(root_file))} {shlex.quote(str(missing_inherit))} {shlex.quote(str(empty_inherit))})
SSH_KEY_FILES=({shlex.quote(str(new_key_file))})
merge_authorized_keys {shlex.quote(str(out_file))} {shlex.quote(str(target_file))}
"""
        merged = subprocess.run(["bash", "-c", bash], capture_output=True,
                                text=True)
        lines = out_file.read_text(encoding="utf-8").splitlines() if out_file.exists() else []
        check(merged.returncode == 0 and lines == [
                  key_with_options, KEY_A, root_with_options, peeria_key],
              "authorized_keys merge preserves existing deploy/root keys and options plus Peeria key")
        check("# existing" not in out_file.read_text(encoding="utf-8"),
              "authorized_keys merge skips comments and de-duplicates key lines")
        check("If root only had a password" in standalone and
              "byo_vm_ed25519" in standalone and
              "nothing to migrate" in standalone,
              "hardening output explains deploy user + generated key for password-only root logins")

    print("test_vps_hardening: all checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except hardening.HardeningError as exc:
        print(f"test_vps_hardening error: {exc}", file=sys.stderr)
        sys.exit(1)
