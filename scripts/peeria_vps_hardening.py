#!/usr/bin/env python3
"""Shared VPS preparatory hardening helpers for Peeria auto-deployment.

The Hetzner and DigitalOcean provisioners generate cloud-init user data.  When
enabled, this module injects a preparatory bootstrap that creates a regular
sudo user, installs the supplied SSH public keys, and restricts OpenSSH to
key-only login for that user (no root login, no password authentication).

The same cloud-config fragment can be rendered from the command line for use
with custom --user-data-file templates:

  python3 scripts/peeria_vps_hardening.py --user deploy \
      --ssh-key-file ~/.ssh/peeria_vps.pub

Only the Python standard library is used because the provisioners run as
standalone scripts on the controller.
"""

from __future__ import annotations

import argparse
import json
import re
import shlex
import sys
from pathlib import Path
from typing import Iterable

HARDENING_DROPIN_PATH = "/etc/ssh/sshd_config.d/00-peeria-hardening.conf"
HARDENING_DROPIN_NAME = "00-peeria-hardening.conf"
SSHD_RELOAD_COMMAND = (
    "sh -c \"sshd -t && "
    "(systemctl reload ssh 2>/dev/null || "
    "systemctl reload sshd 2>/dev/null || true)\""
)

_USERNAME_RE = re.compile(r"^[a-z_][a-z0-9_-]{0,31}$")
_KEY_TYPE_RE = re.compile(
    r"^(?:ssh-ed25519|ssh-rsa|ecdsa-sha2-nistp(?:256|384|521)|"
    r"sk-ssh-ed25519@openssh\.com|sk-ecdsa-sha2-nistp256@openssh\.com)$"
)
_BASE64_RE = re.compile(r"^[A-Za-z0-9+/]+={0,2}$")
_WORKER_TOKEN_RE = re.compile(r"^[A-Za-z0-9._-]{1,256}$")
_RESERVED_USERS = {"root", "daemon", "bin", "sys", "sync", "games", "man", "lp", "mail", "news", "uucp", "proxy", "www-data", "backup", "list", "irc", "nobody"}


class HardeningError(ValueError):
    """Invalid hardening configuration."""


def validate_username(user: str) -> str:
    if not isinstance(user, str) or not _USERNAME_RE.match(user):
        raise HardeningError(
            "deploy user must be a valid lowercase Linux user name "
            "(1-32 chars: a-z, 0-9, _, -)")
    if user in _RESERVED_USERS:
        raise HardeningError(f"refusing reserved system user name: {user}")
    return user


def validate_public_key(line: str) -> str:
    key = str(line or "").strip()
    if not key or "\n" in key or "\r" in key or "\x00" in key:
        raise HardeningError("SSH public key must be a single non-empty line")
    parts = key.split()
    if len(parts) < 2 or not _KEY_TYPE_RE.match(parts[0]):
        raise HardeningError(f"unsupported or invalid SSH public key: {key[:80]}")
    if not _BASE64_RE.match(parts[1]) or len(parts[1]) < 16:
        raise HardeningError("SSH public key has an invalid base64 blob")
    return key


def merge_public_keys(*groups: Iterable[str]) -> list[str]:
    """Validate and de-duplicate public keys while preserving order."""
    result: list[str] = []
    seen: set[str] = set()
    for group in groups:
        for raw in group or []:
            key = validate_public_key(raw)
            if key not in seen:
                seen.add(key)
                result.append(key)
    return result


def load_public_key_files(paths: Iterable[str]) -> list[str]:
    keys: list[str] = []
    for raw_path in paths or []:
        path = Path(raw_path).expanduser()
        try:
            text = path.read_text(encoding="utf-8")
        except OSError as exc:
            raise HardeningError(f"cannot read SSH public key file {path}: {exc}") from exc
        found = False
        for line in text.splitlines():
            stripped = line.strip()
            if not stripped or stripped.startswith("#"):
                continue
            keys.append(validate_public_key(stripped))
            found = True
        if not found:
            raise HardeningError(f"SSH public key file {path} contains no keys")
    return merge_public_keys(keys)


def sshd_config_text(user: str) -> str:
    user = validate_username(user)
    return "\n".join([
        "# Managed by Peeria VPS preparatory hardening.",
        "PermitRootLogin no",
        "PasswordAuthentication no",
        "KbdInteractiveAuthentication no",
        "PermitEmptyPasswords no",
        "PubkeyAuthentication yes",
        "UsePAM yes",
        f"AllowUsers {user}",
        "",
    ])


def validate_worker_token(token: str) -> str:
    value = str(token or "")
    if not _WORKER_TOKEN_RE.match(value):
        raise HardeningError(
            "worker API token must be a non-empty single-line token "
            "without whitespace (1-256 chars)")
    return value


def render_worker_env_file(token: str) -> str:
    return f"PEERIA_API_TOKEN={validate_worker_token(token)}\n"


def _systemd_quote(value: str) -> str:
    escaped = (str(value).replace("%", "%%")
               .replace("\\", "\\\\").replace('"', '\\"'))
    return f'"{escaped}"'


def render_worker_unit(unit: str, state_directory: str, data_dir: str,
                       env_file: str, p2ppd: str, http_port: int,
                       listen_port: int, dht_port: int, name: str) -> str:
    """Render a persistent hardened systemd unit for one child worker."""
    lines = [
        "[Unit]",
        f"Description=Peeria Worker {unit}",
        "After=network-online.target",
        "Wants=network-online.target",
        "",
        "[Service]",
        "Type=simple",
        "DynamicUser=yes",
        f"StateDirectory={state_directory}",
        "StateDirectoryMode=0700",
        "NoNewPrivileges=true",
        "ProtectSystem=strict",
        "ProtectHome=true",
        "PrivateTmp=true",
        "Restart=on-failure",
        "RestartSec=5",
        f"EnvironmentFile={env_file}",
        (f"ExecStart={p2ppd} --data-dir {data_dir} "
         f"--listen-port {int(listen_port)} --dht-port {int(dht_port)} "
         f"--http-bind 0.0.0.0 --http-port {int(http_port)} "
         f"--name {_systemd_quote(name)} --log-level info --no-upnp "
         "--no-lan-discovery"),
        "",
        "[Install]",
        "WantedBy=multi-user.target",
        "",
    ]
    return "\n".join(lines)


def render_worker_bootstrap_script(worker_id: str, *, node_deb_url: str = "",
                                   remote_p2ppd: str = "/usr/bin/p2ppd",
                                   http_port: int, listen_port: int,
                                   dht_port: int, name: str,
                                   worker_api_token: str,
                                   node_deb_path: str = "") -> str:
    """Render the cloud-init/SSH runcmd shell script installing a worker.

    Supply either ``node_deb_url`` (downloaded with curl) or ``node_deb_path``
    (an already-uploaded local .deb path on the target host). The per-worker
    API token is written only to the root-owned mode-0600 systemd
    EnvironmentFile; the unit's ExecStart never receives --token.
    """
    if not node_deb_url and not node_deb_path:
        raise HardeningError("worker bootstrap requires node_deb_url or node_deb_path")
    safe_id = re.sub(r"[^A-Za-z0-9_.-]", "-", worker_id)[:48] or "worker"
    unit = f"peeria-worker-{safe_id}"
    state_directory = f"peeria-worker-{safe_id}"
    data_dir = f"/var/lib/{state_directory}"
    env_file = f"/etc/{unit}.env"
    unit_path = f"/etc/systemd/system/{unit}.service"
    token = validate_worker_token(worker_api_token)
    unit_text = render_worker_unit(
        unit, state_directory, data_dir, env_file, remote_p2ppd,
        http_port, listen_port, dht_port, name)
    lines = [
        "set -eu",
        f"unit={shlex.quote(unit)}",
        f"data_dir={shlex.quote(data_dir)}",
        f"env_file={shlex.quote(env_file)}",
        f"unit_path={shlex.quote(unit_path)}",
        f"http_port={int(http_port)}",
        f"listen_port={int(listen_port)}",
        f"dht_port={int(dht_port)}",
        "if [ -e \"$data_dir\" ]; then",
        "  echo \"peeria worker preflight: data dir already exists: $data_dir\" >&2",
        "  exit 1",
        "fi",
        "if systemctl list-unit-files \"$unit.service\" 2>/dev/null | grep -q \"$unit\"; then",
        "  echo \"peeria worker preflight: systemd unit already exists: $unit\" >&2",
        "  exit 1",
        "fi",
        "check_port() {",
        "  proto=\"$1\"; port=\"$2\"",
        "  if command -v ss >/dev/null 2>&1; then",
        "    if [ \"$proto\" = udp ]; then flag=-lun; else flag=-ltn; fi",
        "    if ss -H \"$flag\" 2>/dev/null | awk -v p=\"$port\" '{ n=split($4,a,\":\"); if (a[n]==p) f=1 } END { exit(f ? 0 : 1) }'; then",
        "      return 1",
        "    fi",
        "    return 0",
        "  fi",
        "  hex=$(printf '%04X' \"$port\")",
        "  files=\"/proc/net/tcp /proc/net/tcp6\"",
        "  [ \"$proto\" = udp ] && files=\"/proc/net/udp /proc/net/udp6\"",
        "  for f in $files; do",
        "    [ -r \"$f\" ] || continue",
        "    if awk -v h=\"$hex\" -v proto=\"$proto\" 'NR>1 { split($2,a,\":\"); if (a[2]==h && (proto==\"udp\" || $4==\"0A\")) f=1 } END { exit(f ? 0 : 1) }' \"$f\"; then",
        "      return 1",
        "    fi",
        "  done",
        "  return 0",
        "}",
        "check_port tcp \"$http_port\" || { echo \"peeria worker preflight: HTTP port $http_port is busy\" >&2; exit 1; }",
        "check_port tcp \"$listen_port\" || { echo \"peeria worker preflight: listen port $listen_port is busy\" >&2; exit 1; }",
        "check_port udp \"$dht_port\" || { echo \"peeria worker preflight: DHT port $dht_port is busy\" >&2; exit 1; }",
        "conf_ports=$(grep -hE '^(http_port|listen_port|dht_port)=' /etc/peeria-node/node.conf /etc/peeria-node-*/node.conf 2>/dev/null | cut -d= -f2 || true)",
        "env_ports=$(grep -hE '^PEERIA_(HTTP|LISTEN|DHT)_PORT=' /opt/peeria-node*/.env 2>/dev/null | cut -d= -f2 || true)",
        "for used in $conf_ports $env_ports; do",
        "  if [ \"$used\" = \"$http_port\" ] || [ \"$used\" = \"$listen_port\" ] || [ \"$used\" = \"$dht_port\" ]; then",
        "    echo \"peeria worker preflight: requested port $used conflicts with an existing Peeria Node config\" >&2",
        "    exit 1",
        "  fi",
        "done",
    ]
    if node_deb_path:
        lines += [
            f"deb_path={shlex.quote(node_deb_path)}",
            "if [ ! -r \"$deb_path\" ]; then",
            "  echo \"peeria worker preflight: node package not readable: $deb_path\" >&2",
            "  exit 1",
            "fi",
            "apt-get install -y \"$deb_path\" || (apt-get update && apt-get install -y \"$deb_path\")",
        ]
    else:
        lines += [
            f"curl -fsSL -o /tmp/peeria-node.deb {shlex.quote(node_deb_url)}",
            "apt-get install -y /tmp/peeria-node.deb || (apt-get update && apt-get install -y /tmp/peeria-node.deb)",
        ]
    lines += [
        "umask 077",
        "cat > \"$env_file\" <<'PEERIA_WORKER_ENV_EOF'",
        render_worker_env_file(token).rstrip("\n"),
        "PEERIA_WORKER_ENV_EOF",
        "chmod 0600 \"$env_file\"",
        "cat > \"$unit_path\" <<'PEERIA_WORKER_UNIT_EOF'",
        *unit_text.rstrip("\n").splitlines(),
        "PEERIA_WORKER_UNIT_EOF",
        "chmod 0644 \"$unit_path\"",
        "systemctl daemon-reload",
        "systemctl enable --now \"$unit.service\"",
    ]
    return "\n".join(lines) + "\n"


def render_cloud_init_hardening(user: str, public_keys: Iterable[str] = ()) -> str:
    """Render top-level cloud-config hardening keys (without #cloud-config).

    The caller supplies the leading ``#cloud-config`` marker and the worker's
    ``package_update``/``runcmd`` sections.  Use :data:`SSHD_RELOAD_COMMAND` as
    the first runcmd entry so the new sshd drop-in is validated and applied.
    """
    user = validate_username(user)
    keys = merge_public_keys(public_keys)
    lines = [
        "users:",
        f"  - name: {json.dumps(user)}",
        "    gecos: \"Peeria deployment user\"",
        "    groups: sudo",
        "    shell: \"/bin/bash\"",
        "    lock_passwd: true",
        "    sudo: \"ALL=(ALL) NOPASSWD:ALL\"",
    ]
    if keys:
        lines.append("    ssh_authorized_keys:")
        for key in keys:
            lines.append(f"      - {json.dumps(key)}")
    lines += [
        "ssh_pwauth: false",
        "disable_root: true",
        "write_files:",
        f"  - path: {HARDENING_DROPIN_PATH}",
        "    owner: \"root:root\"",
        "    permissions: \"0644\"",
        "    content: |",
    ]
    for config_line in sshd_config_text(user).splitlines():
        lines.append(f"      {config_line}" if config_line else "")
    lines.append("")
    return "\n".join(lines)


def _read_keys(paths: list[str], inline: list[str]) -> list[str]:
    keys: list[str] = []
    if paths:
        keys.extend(load_public_key_files(paths))
    for item in inline or []:
        for part in str(item).splitlines():
            stripped = part.strip()
            if stripped:
                keys.append(validate_public_key(stripped))
    return merge_public_keys(keys)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Render the Peeria VPS hardening cloud-config fragment "
                    "or print the effective sshd drop-in for review.")
    parser.add_argument("--user", default="deploy",
                        help="regular sudo user to create/allow (default: deploy)")
    parser.add_argument("--ssh-key-file", action="append", default=[],
                        help="SSH public key file to authorize (repeatable)")
    parser.add_argument("--ssh-key", action="append", default=[],
                        help="inline SSH public key (repeatable)")
    parser.add_argument("--sshd-config", action="store_true",
                        help="print only the sshd hardening drop-in content")
    args = parser.parse_args()
    try:
        if args.sshd_config:
            print(sshd_config_text(args.user), end="")
        else:
            keys = _read_keys(args.ssh_key_file, args.ssh_key)
            print(render_cloud_init_hardening(args.user, keys), end="")
    except HardeningError as exc:
        print(f"peeria_vps_hardening: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
