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
