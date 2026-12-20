#!/usr/bin/env python3
"""Unit checks for preparatory VPS hardening cloud-init generation."""

from __future__ import annotations

import importlib.util
import json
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
            args, {}, "w-1", 18081, 16881, 16882, "Test Worker", [KEY_A])
        check(text.startswith("#cloud-config\n"), f"{script_name} emits cloud-config")
        check("00-peeria-hardening.conf" in text and
              "PasswordAuthentication no" in text and
              "PermitRootLogin no" in text and
              "ssh_pwauth: false" in text and
              "AllowUsers deploy" in text and
              KEY_A in text,
              f"{script_name} injects key-only deploy-user SSH hardening")
        safe_id = "w-1"
        check(f"unit=peeria-worker-{safe_id}" in text and
              f"data_dir=/var/lib/peeria-worker-{safe_id}" in text and
              "http_port=18081" in text and "listen_port=16881" in text and
              "dht_port=16882" in text and
              'systemd-run --unit="$unit"' in text and
              "--listen-port \"$listen_port\"" in text and
              "--dht-port \"$dht_port\"" in text and
              "--http-port \"$http_port\"" in text and
              "Test Worker" in text,
              f"{script_name} preserves worker bootstrap with per-worker unit/data dir and ports")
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
        args.no_hardening = True
        plain = mod.render_user_data(
            args, {}, "w-1", 18081, 16881, 16882, "Test Worker", [KEY_A])
        check("00-peeria-hardening.conf" not in plain and
              "ssh_pwauth" not in plain and
              'systemd-run --unit="$unit"' in plain,
              f"{script_name} supports --no-hardening opt-out")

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
          "AllowUsers" in standalone,
          "standalone existing-VPS hardening script writes sshd drop-in")

    print("test_vps_hardening: all checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except hardening.HardeningError as exc:
        print(f"test_vps_hardening error: {exc}", file=sys.stderr)
        sys.exit(1)
