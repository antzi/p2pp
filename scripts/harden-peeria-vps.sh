#!/usr/bin/env bash
#
# One-time preparatory hardening for an already-running Linux VPS (Ubuntu/Debian).
#
# Creates a regular sudo user, authorizes SSH public keys for it, and restricts
# sshd to key-only login for that user (no root login, no password login).
# Run as root (or with sudo) from your existing session, then verify the new
# login in a second terminal BEFORE closing that session.
#
# Usage (run directly as root, or prefix with sudo if already a sudo user):
#   ./scripts/harden-peeria-vps.sh --user deploy \
#       --ssh-key-file /root/your_key.pub \
#       --inherit-authorized-keys /root/.ssh/authorized_keys
#
# Existing target-user keys are always preserved. If --ssh-key-file is omitted,
# /root/.ssh/authorized_keys is inherited when it exists. Deployments switching
# from root to a deploy user pass --inherit-authorized-keys
# /root/.ssh/authorized_keys so previous operator keys keep working.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DROPIN="/etc/ssh/sshd_config.d/00-peeria-hardening.conf"
DEPLOY_USER=""
SSH_KEY_FILES=()
INHERIT_AUTH_FILES=()

# Merge raw key lines (including options such as restrict/from/command) from an
# existing authorized_keys source without validating or rewriting them.
merge_raw_authorized_keys() {
    local source_file="$1"
    local destination="$2"
    local line
    [ -e "$source_file" ] || return 0
    if [ ! -r "$source_file" ]; then
        echo "Error: cannot read authorized_keys source: $source_file" >&2
        return 2
    fi
    while IFS= read -r line || [ -n "$line" ]; do
        line="${line#"${line%%[![:space:]]*}"}"
        line="${line%"${line##*[![:space:]]}"}"
        [ -n "$line" ] || continue
        case "$line" in \#*) continue ;; esac
        grep -Fqx -- "$line" "$destination" || printf '%s\n' "$line" >> "$destination"
    done < "$source_file"
}

merge_new_public_key_file() {
    local key_file="$1"
    local destination="$2"
    local line
    if [ ! -r "$key_file" ]; then
        echo "Error: cannot read SSH public key file: $key_file" >&2
        return 2
    fi
    while IFS= read -r line || [ -n "$line" ]; do
        line="${line#"${line%%[![:space:]]*}"}"
        line="${line%"${line##*[![:space:]]}"}"
        [ -n "$line" ] || continue
        case "$line" in \#*) continue ;; esac
        case "$line" in
            ssh-ed25519\ *|ssh-rsa\ *|ecdsa-sha2-nistp256\ *|ecdsa-sha2-nistp384\ *|ecdsa-sha2-nistp521\ *|sk-ssh-ed25519@openssh.com\ *|sk-ecdsa-sha2-nistp256@openssh.com\ *)
                grep -Fqx -- "$line" "$destination" || printf '%s\n' "$line" >> "$destination" ;;
            *) echo "Error: unsupported SSH public key line in $key_file" >&2; return 2 ;;
        esac
    done < "$key_file"
}

merge_authorized_keys() {
    local destination="$1"
    local existing_target="$2"
    local source_file key_file
    : > "$destination"
    merge_raw_authorized_keys "$existing_target" "$destination" || return $?
    for source_file in "${INHERIT_AUTH_FILES[@]}"; do
        merge_raw_authorized_keys "$source_file" "$destination" || return $?
    done
    for key_file in "${SSH_KEY_FILES[@]}"; do
        merge_new_public_key_file "$key_file" "$destination" || return $?
    done
}

# Allow tests to source the merge helpers without touching system state.
if [ "${BASH_SOURCE[0]}" != "$0" ]; then
    return 0
fi

usage() {
    cat <<'EOF'
Peeria VPS preparatory hardening

Usage:
  ./scripts/harden-peeria-vps.sh --user NAME --ssh-key-file PATH [--ssh-key-file PATH ...]
  (if you are not already root, prefix the command with sudo)

Run this as root (for example when your initial VPS login is root over SSH)
or via sudo from an existing admin account. Do not prefix with sudo when you
are already root; sudo is not required or invoked internally.

Options:
  --user NAME                  Regular sudo user to create/allow (default: deploy)
  --ssh-key-file PATH          SSH public key file to authorize for that user
                               (repeatable; default: /root/.ssh/authorized_keys
                               when present)
  --inherit-authorized-keys PATH
                               Merge raw existing key lines (including options)
                               from PATH into the target user's authorized_keys.
                               Missing PATH is ignored. Repeatable. Deployments
                               switching from root pass /root/.ssh/authorized_keys.
  -h, --help                   Show this help

This script never terminates your current session. Verify key login and sudo
in another terminal before closing it. Existing sshd drop-ins are not edited;
this writes /etc/ssh/sshd_config.d/00-peeria-hardening.conf so its settings
take precedence over Ubuntu cloud-init drop-ins.
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --user) DEPLOY_USER="${2:?--user requires a value}"; shift 2 ;;
        --user=*) DEPLOY_USER="${1#*=}"; shift ;;
        --ssh-key-file) SSH_KEY_FILES+=("${2:?--ssh-key-file requires a value}"); shift 2 ;;
        --ssh-key-file=*) SSH_KEY_FILES+=("${1#*=}"); shift ;;
        --inherit-authorized-keys) INHERIT_AUTH_FILES+=("${2:?--inherit-authorized-keys requires a value}"); shift 2 ;;
        --inherit-authorized-keys=*) INHERIT_AUTH_FILES+=("${1#*=}"); shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [ -z "$DEPLOY_USER" ]; then
    DEPLOY_USER="deploy"
fi

[ "$(id -u)" -eq 0 ] || { echo "Error: run as root (or with sudo)." >&2; exit 1; }

if ! [[ "$DEPLOY_USER" =~ ^[a-z_][a-z0-9_-]{0,31}$ ]]; then
    echo "Error: invalid deploy user name: $DEPLOY_USER" >&2
    exit 2
fi
case "$DEPLOY_USER" in
    root|daemon|bin|sys|sync|games|man|lp|mail|news|uucp|proxy|www-data|backup|list|irc|nobody)
        echo "Error: refusing reserved system user name: $DEPLOY_USER" >&2
        exit 2 ;;
esac

if [ "${#SSH_KEY_FILES[@]}" -eq 0 ] && [ "${#INHERIT_AUTH_FILES[@]}" -eq 0 ] && [ -s /root/.ssh/authorized_keys ]; then
    INHERIT_AUTH_FILES=("/root/.ssh/authorized_keys")
fi
if [ "${#SSH_KEY_FILES[@]}" -eq 0 ] && [ "${#INHERIT_AUTH_FILES[@]}" -eq 0 ]; then
    echo "Error: no SSH public key supplied. Pass --ssh-key-file PATH (for example your local ~/.ssh/peeria_vps.pub)." >&2
    exit 2
fi

SUDO_GROUP="sudo"
if ! getent group sudo >/dev/null 2>&1; then
    if getent group wheel >/dev/null 2>&1; then
        SUDO_GROUP="wheel"
    else
        groupadd "$SUDO_GROUP"
    fi
fi

if ! id "$DEPLOY_USER" >/dev/null 2>&1; then
    useradd --create-home --shell /bin/bash --groups "$SUDO_GROUP" "$DEPLOY_USER"
else
    usermod -aG "$SUDO_GROUP" "$DEPLOY_USER"
fi
DEPLOY_HOME="$(getent passwd "$DEPLOY_USER" | cut -d: -f6)"
install -d -m 700 -o "$DEPLOY_USER" -g "$DEPLOY_USER" "$DEPLOY_HOME/.ssh"
AUTH_TMP="$(mktemp)"
trap 'rm -f "$AUTH_TMP" "${DROPIN_TMP:-}"' EXIT
# Preserve existing target-user keys (and explicitly inherited raw key lines,
# including options) before appending the new Peeria key(s).
AUTH_EXISTING="$DEPLOY_HOME/.ssh/authorized_keys"
merge_authorized_keys "$AUTH_TMP" "$AUTH_EXISTING"
if [ ! -s "$AUTH_TMP" ]; then
    echo "Error: no usable SSH public keys found." >&2
    exit 2
fi
install -m 600 -o "$DEPLOY_USER" -g "$DEPLOY_USER" "$AUTH_TMP" "$DEPLOY_HOME/.ssh/authorized_keys"

# Key-only login means the user has no password; grant sudo non-interactively
# (the SSH key is the authentication factor). Allow operators to tighten this
# later by adding a password and removing this drop-in.
SUDOERS_DROPIN="/etc/sudoers.d/90-peeria-${DEPLOY_USER}"
printf '%s ALL=(ALL) NOPASSWD:ALL\n' "$DEPLOY_USER" > "$SUDOERS_DROPIN"
chmod 440 "$SUDOERS_DROPIN"
if command -v visudo >/dev/null 2>&1; then
    visudo -cf "$SUDOERS_DROPIN" >/dev/null
fi

install -d -m 755 /etc/ssh/sshd_config.d

# Preserve existing AllowUsers entries from other sshd files so hardening a
# server that already has admin users does not lock them out. OpenSSH uses the
# first obtained value, and this drop-in sorts first (00-*).
ALLOW_USERS=("$DEPLOY_USER")
add_allow_user() {
    local candidate="$1" existing
    [ -n "$candidate" ] || return 0
    for existing in "${ALLOW_USERS[@]}"; do
        [ "$existing" = "$candidate" ] && return 0
    done
    ALLOW_USERS+=("$candidate")
}
for ssh_cfg in /etc/ssh/sshd_config /etc/ssh/sshd_config.d/*.conf; do
    [ -f "$ssh_cfg" ] || continue
    [ "$ssh_cfg" = "$DROPIN" ] && continue
    while IFS= read -r cfg_line || [ -n "$cfg_line" ]; do
        cfg_line="${cfg_line#"${cfg_line%%[![:space:]]*}"}"
        cfg_line="${cfg_line%"${cfg_line##*[![:space:]]}"}"
        case "${cfg_line,,}" in
            allowusers\ *)
                rest="${cfg_line#* }"
                for tok in $rest; do add_allow_user "$tok"; done
                ;;
        esac
    done < "$ssh_cfg"
done

DROPIN_TMP="$(mktemp)"
{
    echo "# Managed by Peeria VPS preparatory hardening."
    echo "PermitRootLogin no"
    echo "PasswordAuthentication no"
    echo "KbdInteractiveAuthentication no"
    echo "PermitEmptyPasswords no"
    echo "PubkeyAuthentication yes"
    echo "UsePAM yes"
    echo "AllowUsers ${ALLOW_USERS[*]}"
} > "$DROPIN_TMP"

DROPIN_BACKUP=""
if [ -f "$DROPIN" ] && ! cmp -s "$DROPIN" "$DROPIN_TMP"; then
    DROPIN_BACKUP="${DROPIN}.bak.$(date +%s)"
    cp -a "$DROPIN" "$DROPIN_BACKUP" || true
fi
install -m 644 -o root -g root "$DROPIN_TMP" "$DROPIN"
if command -v sshd >/dev/null 2>&1; then
    if ! sshd -t; then
        echo "Error: sshd configuration test failed; restoring previous drop-in." >&2
        if [ -n "$DROPIN_BACKUP" ] && [ -f "$DROPIN_BACKUP" ]; then
            cp -a "$DROPIN_BACKUP" "$DROPIN"
        else
            rm -f "$DROPIN"
        fi
        exit 1
    fi
    EFFECTIVE="$(sshd -T 2>/dev/null || true)"
    if ! printf '%s\n' "$EFFECTIVE" | grep -qi '^permitrootlogin no$' || \
       ! printf '%s\n' "$EFFECTIVE" | grep -qi '^passwordauthentication no$' || \
       ! printf '%s\n' "$EFFECTIVE" | grep -qi "^allowusers .*${DEPLOY_USER}"; then
        echo "Error: sshd does not include /etc/ssh/sshd_config.d/*.conf or another config overrides hardening; refusing to claim hardening." >&2
        echo "Add 'Include /etc/ssh/sshd_config.d/*.conf' at the top of /etc/ssh/sshd_config and re-run." >&2
        if [ -n "$DROPIN_BACKUP" ] && [ -f "$DROPIN_BACKUP" ]; then
            cp -a "$DROPIN_BACKUP" "$DROPIN"
        else
            rm -f "$DROPIN"
        fi
        exit 1
    fi
fi
if command -v systemctl >/dev/null 2>&1; then
    systemctl reload ssh 2>/dev/null || systemctl reload sshd 2>/dev/null || true
fi

echo "Hardened SSH for user '${DEPLOY_USER}'."
echo "  authorized_keys: ${DEPLOY_HOME}/.ssh/authorized_keys"
echo "  sshd drop-in  : ${DROPIN}"
echo "Verify in a NEW terminal before closing this session:"
echo "  ssh -i <your-private-key> ${DEPLOY_USER}@<vps-ip>"
echo "  sudo whoami"
echo "If root only had a password and no previous authorized_keys entries, there"
echo "was nothing to migrate: reconnect as user '${DEPLOY_USER}' with the newly"
echo "authorized key. Peeria desktop BYO deployments store that generated key at"
echo "~/.peeria/byo_vm_ed25519 (Android: byo_vm_ed25519 in the app data directory)."
echo "Then confirm root/password login is refused:"
echo "  ssh root@<vps-ip>"
echo "  ssh -o PubkeyAuthentication=no -o PreferredAuthentications=password ${DEPLOY_USER}@<vps-ip>"
