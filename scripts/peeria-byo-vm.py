#!/usr/bin/env python3
"""Parent-app BYO-VM orchestration over SSH.

The desktop/mobile app invokes this helper with a JSON request on stdin and
consumes JSON-lines progress/result events on stdout.  It asks only for the VM
address, SSH username and access method (existing SSH key or a one-time
password bootstrap), then:

* verifies OS/architecture, sudo and existing Peeria instances/ports;
* for password access (or explicit hardening), installs a dedicated app key,
  runs the preparatory hardening helper FIRST and verifies key-only login;
* uploads the local Node package/scripts (never any credentials) and installs
  either a primary Peeria Node or a hardened child worker;
* heals the new service and returns the installed endpoints.  Passwords are
  used transiently through SSH_ASKPASS (or sudo -S when bootstrapping a
  non-root user), are never written to disk, argv, output or logs, and are
  redacted from all diagnostics.

The worker registration with the primary node controller is performed by the
app backend after this helper returns the installed worker details.
"""

from __future__ import annotations

import io
import json
import os
import re
import secrets
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPTS_DIR))

_SECRETS: list[str] = []


def redact(text: object) -> str:
    value = str(text)
    for secret in _SECRETS:
        if secret:
            value = value.replace(secret, "[redacted]")
    value = re.sub(r"(?im)^(\s*API token\s*:\s*).*$", r"\1[redacted]", value)
    value = re.sub(r"PEERIA_API_TOKEN=\S+", "PEERIA_API_TOKEN=[redacted]", value)
    value = re.sub(r'("(?:worker_api_token|api_token)"\s*:\s*")[^"]*(")',
                   r"\1[redacted]\2", value)
    return value


def emit(payload: dict) -> None:
    print(json.dumps(payload, separators=(",", ":")), flush=True)


def progress(step: str, message: str = "", **extra) -> None:
    item = {"event": "progress", "step": step, "message": message or step}
    item.update(extra)
    emit(item)


def fail(message: str, code: int = 1, **extra) -> int:
    out = {"event": "result", "ok": False, "error": redact(message)}
    out.update(extra)
    emit(out)
    return code


class HelperError(RuntimeError):
    pass


def validate_host(host: str) -> str:
    host = str(host or "").strip()
    if not host or len(host) > 255 or host.startswith("-"):
        raise HelperError("VM address / hostname is required")
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._:-]{0,254}", host):
        raise HelperError("VM address / hostname contains invalid characters")
    return host


def validate_username(user: str, label: str = "SSH username") -> str:
    user = str(user or "").strip()
    if not re.fullmatch(r"[a-z_][a-z0-9_-]{0,31}", user):
        raise HelperError(f"{label} must be a valid lowercase Linux user name")
    if user in {"daemon", "bin", "sys", "sync", "games", "man", "lp", "mail",
                "news", "uucp", "proxy", "www-data", "backup", "list", "irc",
                "nobody"}:
        raise HelperError(f"{label} is reserved: {user}")
    return user


def validate_port(value: object, label: str, default: int) -> int:
    if value is None or value == "":
        return default
    try:
        port = int(value)
    except (TypeError, ValueError):
        raise HelperError(f"{label} must be a number") from None
    if port < 1 or port > 65535:
        raise HelperError(f"{label} must be between 1 and 65535")
    return port


def expand_path(raw: str) -> Path:
    return Path(str(raw)).expanduser()


def ssh_bin() -> str:
    return os.environ.get("PEERIA_BYO_SSH_BIN", "ssh")


def keygen_bin() -> str:
    return os.environ.get("PEERIA_BYO_KEYGEN_BIN", "ssh-keygen")


def ensure_key_pair(key_path: Path, comment: str = "peeria-byo-vm") -> tuple[Path, str]:
    key_path = key_path.expanduser()
    pub_path = Path(str(key_path) + ".pub")
    if not key_path.exists() or not pub_path.exists():
        ssh_keygen = shutil.which(keygen_bin()) or (
            keygen_bin() if Path(keygen_bin()).exists() else None)
        if not ssh_keygen:
            raise HelperError("ssh-keygen not found; install OpenSSH client")
        key_path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        try:
            os.chmod(key_path.parent, 0o700)
        except OSError:
            pass
        proc = subprocess.run(
            [ssh_keygen, "-q", "-t", "ed25519", "-N", "", "-C", comment,
             "-f", str(key_path)],
            capture_output=True, text=True, timeout=30)
        if proc.returncode != 0:
            raise HelperError(redact(proc.stderr.strip() or "ssh-keygen failed"))
        try:
            os.chmod(key_path, 0o600)
        except OSError:
            pass
    try:
        public = pub_path.read_text(encoding="utf-8").strip().splitlines()[0].strip()
    except (OSError, IndexError):
        raise HelperError(f"cannot read SSH public key: {pub_path}") from None
    parts = public.split()
    if len(parts) < 2 or parts[0] not in {
        "ssh-ed25519", "ssh-rsa", "ecdsa-sha2-nistp256",
        "ecdsa-sha2-nistp384", "ecdsa-sha2-nistp521"
    }:
        raise HelperError(f"unsupported SSH public key format: {pub_path}")
    return key_path, " ".join(parts[:2])


def resolve_existing_key(raw_path: str) -> Path:
    if not raw_path:
        for candidate in [".ssh/id_ed25519", ".ssh/id_ecdsa", ".ssh/id_rsa"]:
            path = Path.home() / candidate
            if path.exists():
                return path
        raise HelperError("No SSH private key found; choose a key file or use password access")
    path = expand_path(raw_path)
    if str(path).endswith(".pub"):
        private = Path(str(path)[:-4])
        if private.exists():
            path = private
    if not path.exists():
        raise HelperError(f"SSH private key not found: {path}")
    return path


def public_key_for_existing_key(key_path: Path) -> str:
    pub = Path(str(key_path) + ".pub")
    if pub.exists():
        try:
            line = pub.read_text(encoding="utf-8").strip().splitlines()[0].strip()
            parts = line.split()
            if len(parts) >= 2:
                return " ".join(parts[:2])
        except (OSError, IndexError):
            pass
    ssh_keygen = shutil.which(keygen_bin()) or keygen_bin()
    try:
        proc = subprocess.run([ssh_keygen, "-y", "-f", str(key_path)],
                              capture_output=True, text=True, timeout=15)
    except OSError:
        proc = None
    if proc is None or proc.returncode != 0 or not proc.stdout.strip():
        raise HelperError("cannot derive SSH public key from the selected private key")
    parts = proc.stdout.strip().splitlines()[0].split()
    if len(parts) < 2:
        raise HelperError("unexpected derived SSH public key")
    return " ".join(parts[:2])


class SSHSession:
    """Run OpenSSH commands without putting passwords in argv or logs."""

    def __init__(self, host: str, port: int, *, password: str = ""):
        self.host = host
        self.port = port
        self._password = password
        self._askpass_dir: Path | None = None
        self._askpass_script: Path | None = None
        if password:
            self._askpass_dir = Path(tempfile.mkdtemp(prefix="peeria-byo-askpass-"))
            try:
                os.chmod(self._askpass_dir, 0o700)
            except OSError:
                pass
            script = self._askpass_dir / "askpass.sh"
            script.write_text(
                '#!/bin/sh\nprintf "%s\\n" "$PEERIA_BYO_SSH_PASSWORD"\n',
                encoding="utf-8")
            os.chmod(script, 0o700)
            self._askpass_script = script

    def close(self) -> None:
        if self._askpass_dir:
            shutil.rmtree(self._askpass_dir, ignore_errors=True)
            self._askpass_dir = None
            self._askpass_script = None
        self._password = ""

    def _env(self, auth: str) -> dict[str, str]:
        env = os.environ.copy()
        if auth == "password":
            if not self._askpass_script:
                raise HelperError("password bootstrap environment is unavailable")
            env["SSH_ASKPASS"] = str(self._askpass_script)
            env["SSH_ASKPASS_REQUIRE"] = "force"
            env["DISPLAY"] = "peeria-byo"
            env["PEERIA_BYO_SSH_PASSWORD"] = self._password
        else:
            for key in ("SSH_ASKPASS", "SSH_ASKPASS_REQUIRE", "DISPLAY",
                        "PEERIA_BYO_SSH_PASSWORD"):
                env.pop(key, None)
        return env

    def argv(self, user: str, auth: str, key_path: Path | None,
             command: str) -> list[str]:
        args = [
            ssh_bin(), "-p", str(self.port),
            "-o", "ConnectTimeout=10",
            "-o", "StrictHostKeyChecking=accept-new",
            "-o", "LogLevel=ERROR",
            "-o", "ServerAliveInterval=15",
            "-o", "ServerAliveCountMax=3",
        ]
        known_hosts = os.environ.get("PEERIA_BYO_KNOWN_HOSTS", "")
        if known_hosts:
            args += ["-o", f"UserKnownHostsFile={known_hosts}"]
        if auth == "key":
            if key_path is None:
                raise HelperError("SSH key path is required for key authentication")
            args += [
                "-o", "BatchMode=yes",
                "-o", "IdentitiesOnly=yes",
                "-i", str(key_path),
                "-o", "PreferredAuthentications=publickey",
            ]
        else:
            args += [
                "-o", "BatchMode=no",
                "-o", "PubkeyAuthentication=no",
                "-o", "PreferredAuthentications=password,keyboard-interactive",
                "-o", "NumberOfPasswordPrompts=1",
            ]
        args += [f"{user}@{self.host}", command]
        return args

    def run(self, command: str, *, user: str, auth: str,
            key_path: Path | None = None, input_data: bytes | None = None,
            timeout: int = 120) -> subprocess.CompletedProcess:
        args = self.argv(user, auth, key_path, command)
        env = self._env(auth)
        try:
            if input_data is None:
                proc = subprocess.run(
                    args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    stdin=subprocess.DEVNULL, env=env, timeout=timeout)
            else:
                proc = subprocess.run(
                    args, input=input_data, stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE, env=env, timeout=timeout)
        except subprocess.TimeoutExpired:
            raise HelperError(f"SSH command timed out after {timeout}s") from None
        except OSError as exc:
            raise HelperError(f"cannot start SSH client: {exc}") from None
        return proc


def out_text(proc: subprocess.CompletedProcess) -> str:
    return (proc.stdout or b"").decode("utf-8", errors="replace")


def err_text(proc: subprocess.CompletedProcess) -> str:
    return (proc.stderr or b"").decode("utf-8", errors="replace")


def check_proc(proc: subprocess.CompletedProcess, what: str) -> str:
    if proc.returncode != 0:
        detail = (err_text(proc).strip() or out_text(proc).strip() or
                  f"exit code {proc.returncode}")
        raise HelperError(f"{what} failed: {redact(detail[-1200:])}")
    return out_text(proc)


PROBE_SCRIPT = r'''set -u
printf 'OS_ID\t%s\n' "$( . /etc/os-release 2>/dev/null; printf '%s' "${ID:-}" )"
printf 'OS_NAME\t%s\n' "$( . /etc/os-release 2>/dev/null; printf '%s' "${PRETTY_NAME:-${NAME:-}}" )"
printf 'OS_VERSION\t%s\n' "$( . /etc/os-release 2>/dev/null; printf '%s' "${VERSION_ID:-}" )"
printf 'ARCH\t%s\n' "$(uname -m 2>/dev/null || true)"
printf 'KERNEL\t%s\n' "$(uname -r 2>/dev/null || true)"
printf 'UID\t%s\n' "$(id -u 2>/dev/null || true)"
printf 'USER\t%s\n' "$(id -un 2>/dev/null || true)"
printf 'SYSTEMD\t%s\n' "$(command -v systemctl >/dev/null 2>&1 && printf 1 || printf 0)"
printf 'DOCKER\t%s\n' "$(command -v docker >/dev/null 2>&1 && printf 1 || printf 0)"
if [ "$(id -u 2>/dev/null || printf 1)" -eq 0 ]; then
  SUDO=1
elif command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then
  SUDO=1
else
  SUDO=0
fi
printf 'SUDO_NOPASSWD\t%s\n' "$SUDO"
conf_value() {
  local file="$1" key="$2" default="${3:-}" val=""
  if [ -r "$file" ]; then
    val="$(awk -v key="$key" '
      /^[[:space:]]*#/ { next }
      {
        line=$0
        sub(/^[[:space:]]+/, "", line)
        if (index(line, key "=") == 1) {
          v=substr(line, length(key) + 2)
          sub(/[[:space:]]+$/, "", v)
          print v
          exit
        }
      }' "$file" 2>/dev/null || true)"
  fi
  printf '%s' "${val:-$default}"
}
for f in /etc/peeria-node/node.conf /etc/peeria-node-*/node.conf; do
  [ -f "$f" ] || continue
  inst="$(basename "$(dirname "$f")")"
  http="$(conf_value "$f" http_port 8787)"
  listen="$(conf_value "$f" listen_port 6881)"
  dht="$(conf_value "$f" dht_port 6881)"
  printf 'INSTANCE\t%s\tnative\t%s\t%s\t%s\n' "$inst" "$http" "$listen" "$dht"
done
for f in /opt/peeria-node*/.env; do
  [ -f "$f" ] || continue
  dir="$(dirname "$f")"
  inst="$(conf_value "$f" PEERIA_INSTANCE "$(basename "$dir")")"
  http="$(conf_value "$f" PEERIA_HTTP_PORT 8787)"
  listen="$(conf_value "$f" PEERIA_LISTEN_PORT 6881)"
  dht="$(conf_value "$f" PEERIA_DHT_PORT 6881)"
  printf 'INSTANCE\t%s\tcontainer\t%s\t%s\t%s\n' "$inst" "$http" "$listen" "$dht"
done
if command -v ss >/dev/null 2>&1; then
  ss -H -ltn 2>/dev/null | awk 'NF>=4 {print "LISTEN_TCP\t"$4}'
  ss -H -lun 2>/dev/null | awk 'NF>=4 {print "LISTEN_UDP\t"$4}'
fi
'''


def parse_probe_output(text: str) -> dict:
    meta: dict[str, str] = {}
    instances: list[dict] = []
    listen_tcp: set[int] = set()
    listen_udp: set[int] = set()

    def port_of(addr: str) -> int:
        try:
            return int(addr.rsplit(":", 1)[1])
        except (ValueError, IndexError):
            return 0

    for raw in text.splitlines():
        parts = raw.rstrip("\r").split("\t")
        if len(parts) < 2:
            continue
        key = parts[0]
        if key == "INSTANCE" and len(parts) >= 6:
            try:
                instances.append({
                    "instance": parts[1],
                    "kind": parts[2],
                    "http_port": int(parts[3]),
                    "listen_port": int(parts[4]),
                    "dht_port": int(parts[5]),
                })
            except ValueError:
                pass
        elif key == "LISTEN_TCP" and len(parts) >= 2:
            p = port_of(parts[1])
            if p:
                listen_tcp.add(p)
        elif key == "LISTEN_UDP" and len(parts) >= 2:
            p = port_of(parts[1])
            if p:
                listen_udp.add(p)
        elif key in {
            "OS_ID", "OS_NAME", "OS_VERSION", "ARCH", "KERNEL",
            "UID", "USER", "SYSTEMD", "DOCKER", "SUDO_NOPASSWD",
        }:
            meta[key] = parts[1]
    try:
        uid = int(meta.get("UID", "1"))
    except ValueError:
        uid = 1
    has_primary = any(i.get("kind") in ("native", "container") for i in instances)
    return {
        "os_id": meta.get("OS_ID", ""),
        "os_name": meta.get("OS_NAME", "") or meta.get("OS_ID", "") or "Linux",
        "os_version": meta.get("OS_VERSION", ""),
        "arch": meta.get("ARCH", ""),
        "kernel": meta.get("KERNEL", ""),
        "uid": uid,
        "user": meta.get("USER", ""),
        "has_systemd": meta.get("SYSTEMD", "0") == "1",
        "has_docker": meta.get("DOCKER", "0") == "1",
        "sudo_nopasswd": meta.get("SUDO_NOPASSWD", "0") == "1",
        "instances": instances,
        "has_primary": has_primary,
        "listening_tcp": sorted(listen_tcp),
        "listening_udp": sorted(listen_udp),
    }


def probe_remote(session: SSHSession, user: str, auth: str,
                 key_path: Path | None) -> dict:
    proc = session.run("sh -s", user=user, auth=auth, key_path=key_path,
                       input_data=PROBE_SCRIPT.encode("utf-8"), timeout=45)
    output = check_proc(proc, "VM inspection")
    return parse_probe_output(output)


def upload_tar(session: SSHSession, user: str, auth: str,
               key_path: Path | None, remote_dir: str,
               files: list[tuple[str, Path | bytes]],
               source_dir: Path | None = None) -> None:
    with tempfile.NamedTemporaryFile(prefix="peeria-byo-upload-", suffix=".tar.gz",
                                     delete=False) as tmp:
        tmp_path = Path(tmp.name)
    try:
        with tarfile.open(tmp_path, "w:gz", compresslevel=6) as tar:
            for arcname, content in files:
                if isinstance(content, (bytes, bytearray)):
                    data = bytes(content)
                    info = tarfile.TarInfo(arcname)
                    info.size = len(data)
                    info.mode = 0o600
                    info.mtime = int(time.time())
                    tar.addfile(info, io.BytesIO(data))
                else:
                    path = Path(content)
                    if not path.exists():
                        raise HelperError(f"local file not found: {path}")
                    info = tar.gettarinfo(str(path), arcname=arcname)
                    info.mode = 0o755 if arcname.endswith(".sh") or arcname.endswith(".py") else 0o600
                    info.uid = info.gid = 0
                    info.uname = info.gname = "root"
                    with open(path, "rb") as fh:
                        tar.addfile(info, fh)
            if source_dir is not None:
                # Keep tests/ and cmake/ because the root CMakeLists always
                # configures them; skip only desktop/docs/build artifacts.
                skip_names = {".git", "build", "dist", "qml", "desktop-qml",
                              "packaging", "docs"}
                for root, dirs, names in os.walk(source_dir):
                    dirs[:] = sorted(d for d in dirs if d not in skip_names)
                    for name in sorted(names):
                        full = Path(root) / name
                        rel = full.relative_to(source_dir).as_posix()
                        try:
                            tar.add(str(full), arcname="source/" + rel,
                                    recursive=False)
                        except OSError:
                            pass
        data = tmp_path.read_bytes()
        command = (
            "umask 077 && mkdir -p " + shlex.quote(remote_dir) +
            " && tar -xzf - -C " + shlex.quote(remote_dir))
        proc = session.run(command, user=user, auth=auth, key_path=key_path,
                           input_data=data, timeout=180)
        check_proc(proc, "uploading installation files")
    finally:
        try:
            tmp_path.unlink()
        except OSError:
            pass


def run_as_root(session: SSHSession, user: str, auth: str,
                key_path: Path | None, command: str,
                input_data: bytes | None = None, timeout: int = 300,
                sudo_password: str = "") -> subprocess.CompletedProcess:
    if user == "root":
        return session.run(command, user=user, auth=auth, key_path=key_path,
                           input_data=input_data, timeout=timeout)
    if sudo_password:
        # `sudo -S` reads the password from stdin; the remote operation body
        # is base64-encoded into the command so stdin is available for sudo.
        encoded = __import__("base64").b64encode(
            (input_data or b"").decode("utf-8").encode("utf-8")).decode("ascii")
        if input_data is None:
            inner = command
        else:
            inner = f"printf '%s' {shlex.quote(encoded)} | base64 -d | bash -s"
        proc = session.run(
            f"sudo -S -p '' bash -c {shlex.quote(inner)}", user=user,
            auth=auth, key_path=key_path,
            input_data=(sudo_password + "\n").encode("utf-8"), timeout=timeout)
        return proc
    return session.run(f"sudo -n {command}", user=user, auth=auth,
                       key_path=key_path, input_data=input_data,
                       timeout=timeout)


def resolve_package(request: dict) -> tuple[Path | None, str]:
    local = str(request.get("package_path") or "").strip()
    if not local:
        local = os.environ.get("PEERIA_NODE_DEB", "").strip()
    package_url = str(request.get("package_url") or "").strip() or \
        os.environ.get("PEERIA_NODE_DEB_URL", "").strip()
    if local:
        path = expand_path(local)
        if not path.is_file():
            raise HelperError(f"Node package not found: {path}")
        return path, ""
    candidates: list[Path] = []
    repo = SCRIPTS_DIR.parent
    for directory in (repo / "dist", repo / "build"):
        if directory.is_dir():
            candidates.extend(sorted(directory.glob("peeria-node_*.deb")))
    for installed in (SCRIPTS_DIR.parent / "peeria-node.deb",
                      Path("/usr/share/peeria/peeria-node.deb"),
                      Path("/usr/lib/peeria/peeria-node.deb")):
        if installed.is_file():
            candidates.append(installed)
    if candidates:
        return candidates[-1], ""
    if package_url:
        return None, package_url
    raise HelperError(
        "Peeria Node .deb package not found; place dist/peeria-node_*.deb "
        "next to the app, set PEERIA_NODE_DEB, or provide a package URL in "
        "Expert mode")


def local_source_available(request: dict) -> Path | None:
    if request.get("no_local_build"):
        return None
    repo = SCRIPTS_DIR.parent
    if (repo / "Dockerfile").is_file() and (repo / "CMakeLists.txt").is_file():
        return repo
    return None


def choose_worker_ports(probe: dict, request: dict) -> tuple[int, int, int]:
    used_tcp = set(probe.get("listening_tcp", []))
    used_udp = set(probe.get("listening_udp", []))
    for inst in probe.get("instances", []):
        used_tcp.add(int(inst.get("http_port", 0)))
        used_tcp.add(int(inst.get("listen_port", 0)))
        used_udp.add(int(inst.get("dht_port", 0)))

    def pick(start: int, used: set[int], avoid: set[int] | None = None) -> int:
        port = start
        avoid = avoid or set()
        while port in used or port in avoid:
            port += 1
            if port > 65535:
                raise HelperError("no free ports available on the VM")
        used.add(port)
        avoid.add(port)
        return port

    http_explicit = request.get("http_port")
    listen_explicit = request.get("listen_port")
    dht_explicit = request.get("dht_port")
    if http_explicit not in (None, ""):
        http_port = validate_port(http_explicit, "worker HTTP port", 18080)
    else:
        http_port = pick(18080, used_tcp)
    if listen_explicit not in (None, ""):
        listen_port = validate_port(listen_explicit, "worker listen port", 16881)
    else:
        listen_port = pick(16881, used_tcp, {http_port})
    if dht_explicit not in (None, ""):
        dht_port = validate_port(dht_explicit, "worker DHT port", 16882)
    else:
        dht_port = pick(16882, used_udp)
    if listen_port == http_port:
        raise HelperError("worker HTTP and listen ports must differ")
    return http_port, listen_port, dht_port


def parse_installer_result(output: str) -> dict:
    fields: dict[str, str] = {}
    for line in output.splitlines():
        if " : " in line:
            key, value = line.split(" : ", 1)
            fields[key.strip()] = value.strip()

    def number(value: str, default: int) -> int:
        matches = re.findall(r"\d+", str(value or ""))
        return int(matches[-1]) if matches else default

    token = fields.get("API token", "").strip()
    if not token:
        raise HelperError("installer did not report an API token")
    _SECRETS.append(token)
    deployment = fields.get("deployment", "")
    if "native" in deployment:
        mode = "native"
    elif "container" in deployment:
        mode = "container"
    else:
        mode = deployment or "unknown"
    return {
        "api_token": token,
        "instance": fields.get("instance", ""),
        "deployment": mode,
        "deployment_label": deployment,
        "http_port": number(fields.get("Web UI", ""), 8787),
        "listen_port": number(fields.get("peer port", ""), 6881),
        "dht_port": number(fields.get("DHT port", ""), 6881),
        "identity_pk": "",
        "name": fields.get("name", ""),
    }


def wait_http_health(session: SSHSession | None, user: str, auth: str,
                     key_path: Path | None, host: str, port: int,
                     timeout: float = 25.0) -> bool:
    deadline = time.time() + timeout
    url = f"http://{host}:{port}/api/health"
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=3) as resp:
                if resp.status == 200:
                    data = json.loads(resp.read().decode("utf-8") or "{}")
                    if data.get("ok"):
                        return True
        except Exception:
            pass
        if session is not None:
            proc = session.run(
                f"curl -fsS --max-time 2 http://127.0.0.1:{port}/api/health || true",
                user=user, auth=auth, key_path=key_path, timeout=10)
            if proc.returncode == 0 and '"ok":true' in out_text(proc).replace(" ", ""):
                return True
        time.sleep(0.7)
    return False


def cleanup_remote(session: SSHSession | None, user: str, auth: str,
                   key_path: Path | None, remote_dir: str) -> None:
    if not session or not remote_dir:
        return
    try:
        session.run("rm -rf -- " + shlex.quote(remote_dir), user=user,
                    auth=auth, key_path=key_path, timeout=15)
    except Exception:
        pass


def cleanup_remote_privileged(session: SSHSession | None, user: str,
                              auth: str, key_path: Path | None,
                              remote_dir: str) -> None:
    """Best-effort cleanup of a directory created by the bootstrap account.

    After hardening, root/password SSH is disabled, so cleanup must run with
    the new key login (root directly or deploy via NOPASSWD sudo).
    """
    if not session or not remote_dir:
        return
    command = "rm -rf -- " + shlex.quote(remote_dir)
    try:
        if user == "root":
            session.run(command, user=user, auth=auth, key_path=key_path,
                        timeout=15)
        else:
            session.run("sudo -n " + command, user=user, auth=auth,
                        key_path=key_path, timeout=15)
    except Exception:
        pass


def build_harden_command(script: str, target_user: str, pub_file: str,
                         login_user: str) -> str:
    args = ["bash", script, "--user", target_user,
            "--ssh-key-file", pub_file]
    if login_user == "root" and target_user != "root":
        # Preserve keys that previously authorized root before root login is
        # disabled and access moves to the regular deploy user.
        args += ["--inherit-authorized-keys", "/root/.ssh/authorized_keys"]
    return " ".join(shlex.quote(a) for a in args)


def bootstrap_password_access(session: SSHSession, request: dict,
                              probe: dict, remote_dir: str,
                              username: str, password: str,
                              app_key_path: Path,
                              app_pubkey: str) -> tuple[str, Path, bool]:
    deploy_user = validate_username(
        str(request.get("deploy_user") or "deploy").strip() or "deploy",
        "deploy user")
    harden_req = request.get("harden")
    harden = True if harden_req is None else bool(harden_req)
    target_user = (deploy_user if username == "root" else username) if harden \
        else username
    # Upload scripts/key without writing the password anywhere.
    files = [
        ("scripts/harden-peeria-vps.sh", SCRIPTS_DIR / "harden-peeria-vps.sh"),
        ("app_key.pub", (app_pubkey + "\n").encode("utf-8")),
    ]
    upload_tar(session, username, "password", None, remote_dir, files)
    script = f"{remote_dir}/scripts/harden-peeria-vps.sh"
    pub = f"{remote_dir}/app_key.pub"
    if harden:
        progress("hardening", "Hardening SSH and adding the Peeria access key")
        command = build_harden_command(script, target_user, pub, username)
        if probe.get("uid", 1) == 0:
            proc = session.run(command, user=username, auth="password", timeout=120)
        else:
            proc = session.run(
                "sudo -S -p '' bash -c " + shlex.quote(command),
                user=username, auth="password",
                input_data=(password + "\n").encode("utf-8"), timeout=120)
        detail = check_proc(proc, "SSH preparatory hardening")
        if "Hardened SSH" not in detail:
            raise HelperError("SSH hardening did not report success")
    else:
        progress("bootstrapping", "Installing the Peeria access key")
        pub_line = app_pubkey.strip()
        cmd = (
            "umask 077; mkdir -p \"$HOME/.ssh\"; touch \"$HOME/.ssh/authorized_keys\"; "
            "chmod 600 \"$HOME/.ssh/authorized_keys\"; "
            "key=" + shlex.quote(pub_line) + "; "
            "grep -Fqx -- \"$key\" \"$HOME/.ssh/authorized_keys\" || "
            "printf '%s\\n' \"$key\" >> \"$HOME/.ssh/authorized_keys\""
        )
        proc = session.run(cmd, user=username, auth="password", timeout=45)
        check_proc(proc, "authorizing Peeria access key")
    # Verify key login before relying on it.
    verify = SSHSession(session.host, session.port)
    try:
        if target_user == "root":
            proc = verify.run("true", user=target_user, auth="key",
                              key_path=app_key_path, timeout=30)
        else:
            proc = verify.run("sudo -n true", user=target_user, auth="key",
                              key_path=app_key_path, timeout=30)
        check_proc(proc, "verifying key-only login")
        # Remove bootstrap files uploaded with the initial credentials using
        # the newly verified key login (root/password SSH may now be disabled).
        cleanup_remote_privileged(verify, target_user, "key", app_key_path,
                                  remote_dir)
    finally:
        verify.close()
    if harden:
        progress("hardening",
                 f"SSH hardened; for future manual logins use user "
                 f"'{target_user}' with key {app_key_path}")
    return target_user, app_key_path, harden


def bootstrap_key_access(session: SSHSession, request: dict, probe: dict,
                         remote_dir: str, username: str,
                         key_path: Path) -> tuple[str, Path, bool]:
    harden_req = request.get("harden")
    harden = False if harden_req is None else bool(harden_req)
    if probe.get("uid", 1) != 0 and not probe.get("sudo_nopasswd"):
        raise HelperError(
            "SSH user needs passwordless sudo for installation; use password "
            "access to bootstrap/harden the VM or grant sudo first")
    if not harden:
        return username, key_path, False
    deploy_user = validate_username(
        str(request.get("deploy_user") or "deploy").strip() or "deploy",
        "deploy user")
    target_user = deploy_user if username == "root" else username
    pubkey = public_key_for_existing_key(key_path)
    files = [
        ("scripts/harden-peeria-vps.sh", SCRIPTS_DIR / "harden-peeria-vps.sh"),
        ("app_key.pub", (pubkey + "\n").encode("utf-8")),
    ]
    upload_tar(session, username, "key", key_path, remote_dir, files)
    progress("hardening", "Hardening SSH and verifying the admin key")
    command = build_harden_command(
        remote_dir + "/scripts/harden-peeria-vps.sh", target_user,
        remote_dir + "/app_key.pub", username)
    if probe.get("uid", 1) == 0:
        proc = session.run(command, user=username, auth="key", key_path=key_path,
                           timeout=120)
    else:
        proc = session.run("sudo -n bash -c " + shlex.quote(command),
                           user=username, auth="key", key_path=key_path,
                           timeout=120)
    detail = check_proc(proc, "SSH preparatory hardening")
    if "Hardened SSH" not in detail:
        raise HelperError("SSH hardening did not report success")
    verify = SSHSession(session.host, session.port)
    try:
        if target_user == "root":
            proc = verify.run("true", user=target_user, auth="key",
                              key_path=key_path, timeout=30)
        else:
            proc = verify.run("sudo -n true", user=target_user, auth="key",
                              key_path=key_path, timeout=30)
        check_proc(proc, "verifying hardened key login")
        cleanup_remote_privileged(verify, target_user, "key", key_path,
                                  remote_dir)
    finally:
        verify.close()
    progress("hardening",
             f"SSH hardened; for future manual logins use user "
             f"'{target_user}' with key {key_path}")
    return target_user, key_path, True


def deploy_primary(session: SSHSession, user: str, auth: str,
                   key_path: Path | None, request: dict, probe: dict,
                   remote_dir: str, package_local: Path | None,
                   package_url: str, source_dir: Path | None) -> dict:
    host = validate_host(request.get("host", ""))
    public_host = str(request.get("public_host") or host).strip() or host
    name = str(request.get("name") or "").strip()
    instance = str(request.get("instance") or "").strip()
    requested_mode = str(request.get("mode") or "auto").strip().lower()
    if requested_mode not in {"auto", "native", "container"}:
        raise HelperError("deployment mode must be auto, native or container")
    mode = requested_mode
    progress("planning", "Selecting native/container deployment mode")
    if mode == "auto":
        if not probe.get("has_primary"):
            mode = "native"
        elif source_dir is not None or request.get("image"):
            mode = "container"
        else:
            mode = "native"
            progress("planning", "Host already has a primary; using native fallback (no local container source)")
    files: list[tuple[str, Path | bytes]] = [
        ("scripts/install-peeria-node.sh", SCRIPTS_DIR / "install-peeria-node.sh"),
        ("scripts/peeria-node-preflight.sh", SCRIPTS_DIR / "peeria-node-preflight.sh"),
        ("scripts/harden-peeria-vps.sh", SCRIPTS_DIR / "harden-peeria-vps.sh"),
    ]
    if mode == "container":
        image = str(request.get("image") or "").strip()
        if source_dir is None and not image:
            raise HelperError(
                "Container deployment needs local repository source or an explicit image")
        if image:
            pass
        else:
            progress("uploading", "Uploading Peeria source for container build")
    args = ["bash", f"{remote_dir}/scripts/install-peeria-node.sh",
            "--mode", mode]
    if instance:
        args += ["--instance", instance]
    if name:
        args += ["--name", name]
    if mode == "native":
        if package_local:
            files.append(("peeria-node.deb", package_local))
            args += ["--native-deb", f"{remote_dir}/peeria-node.deb"]
        elif package_url:
            args += ["--package-url", package_url]
        else:
            raise HelperError("Native deployment requires a local .deb or package URL")
    else:
        if request.get("image"):
            args += ["--image", str(request["image"]).strip(), "--pull"]
        else:
            args += ["--source", f"{remote_dir}/source"]
    for key, opt in (("http_port", "--http-port"),
                     ("listen_port", "--listen-port"),
                     ("dht_port", "--dht-port")):
        if request.get(key) not in (None, ""):
            args += [opt, str(validate_port(request.get(key), key, 0))]
    upload_tar(session, user, auth, key_path, remote_dir, files,
               source_dir=source_dir if mode == "container" and not request.get("image") else None)
    progress("installing", "Installing Peeria Node and waiting for health")
    command = " ".join(shlex.quote(a) for a in args)
    proc = run_as_root(session, user, auth, key_path, command, timeout=600)
    output = check_proc(proc, "Peeria Node installation")
    parsed = parse_installer_result(output)
    http_port = parsed["http_port"]
    if not wait_http_health(session, user, auth, key_path, host, http_port):
        raise HelperError("installed Node did not pass its health check")
    result = {
        "event": "result",
        "ok": True,
        "role": "primary",
        "host": host,
        "public_host": public_host,
        "deployment": parsed["deployment"],
        "deployment_label": parsed["deployment_label"],
        "instance": parsed["instance"],
        "http_url": f"http://{public_host}:{http_port}",
        "http_port": http_port,
        "listen_port": parsed["listen_port"],
        "dht_port": parsed["dht_port"],
        "api_token": parsed["api_token"],
        "name": parsed["name"] or name,
        "identity_pk": parsed.get("identity_pk", ""),
        "ssh_user": user,
        "ssh_key_path": str(key_path) if key_path else "",
        "hardened": bool(request.get("_hardened", False)),
        "mode": mode,
    }
    return result


def deploy_worker(session: SSHSession, user: str, auth: str,
                  key_path: Path | None, request: dict, probe: dict,
                  remote_dir: str, package_local: Path | None,
                  package_url: str) -> dict:
    host = validate_host(request.get("host", ""))
    public_host = str(request.get("public_host") or host).strip() or host
    import peeria_vps_hardening as hv

    worker_token = secrets.token_hex(32)
    _SECRETS.append(worker_token)
    worker_id = "byo-" + secrets.token_hex(6)
    name = str(request.get("name") or f"Peeria Worker ({host})").strip() or \
        f"Peeria Worker ({host})"
    http_port, listen_port, dht_port = choose_worker_ports(probe, request)
    if package_local:
        files = [("peeria-node.deb", package_local)]
        upload_tar(session, user, auth, key_path, remote_dir, files)
        deb_path = f"{remote_dir}/peeria-node.deb"
        bootstrap = hv.render_worker_bootstrap_script(
            worker_id, node_deb_path=deb_path,
            http_port=http_port, listen_port=listen_port, dht_port=dht_port,
            name=name, worker_api_token=worker_token)
    elif package_url:
        bootstrap = hv.render_worker_bootstrap_script(
            worker_id, node_deb_url=package_url,
            http_port=http_port, listen_port=listen_port, dht_port=dht_port,
            name=name, worker_api_token=worker_token)
    else:
        raise HelperError("Worker deployment requires a local .deb or package URL")
    progress("installing", "Installing hardened child worker and starting its systemd unit")
    proc = run_as_root(session, user, auth, key_path, "bash -s",
                       input_data=bootstrap.encode("utf-8"), timeout=600)
    check_proc(proc, "child worker installation")
    if not wait_http_health(session, user, auth, key_path, host, http_port):
        raise HelperError("installed child worker did not pass its health check")
    return {
        "event": "result",
        "ok": True,
        "role": "worker",
        "host": host,
        "public_host": public_host,
        "http_url": f"http://{public_host}:{http_port}",
        "endpoint": f"tcp://{public_host}:{listen_port}",
        "http_port": http_port,
        "listen_port": listen_port,
        "dht_port": dht_port,
        "worker_api_token": worker_token,
        "worker_unit": f"peeria-worker-{worker_id}",
        "name": name,
        "ssh_user": user,
        "ssh_key_path": str(key_path) if key_path else "",
        "hardened": bool(request.get("_hardened", False)),
        "deployment": "native",
    }


def validate_request(request: dict) -> dict:
    if not isinstance(request, dict):
        raise HelperError("request JSON must be an object")
    host = validate_host(request.get("host", ""))
    port = validate_port(request.get("port"), "SSH port", 22)
    username = validate_username(request.get("username", ""))
    auth = str(request.get("auth") or "key").strip().lower()
    if auth not in {"key", "password"}:
        raise HelperError("access method must be key or password")
    password = str(request.get("password") or "")
    if auth == "password" and not password:
        raise HelperError("SSH password is required for password access")
    key_path: Path | None = None
    if auth == "key":
        key_path = resolve_existing_key(str(request.get("key_path") or ""))
    role = str(request.get("role") or "primary").strip().lower()
    if role not in {"primary", "worker"}:
        raise HelperError("role must be primary or worker")
    return {
        "host": host, "port": port, "username": username, "auth": auth,
        "password": password, "key_path": key_path, "role": role,
    }


def main() -> int:
    try:
        raw = sys.stdin.read()
        if not raw.strip():
            raise HelperError("empty BYO-VM request")
        request = json.loads(raw)
        if not isinstance(request, dict):
            raise HelperError("request JSON must be an object")
        action = str(request.get("action") or "probe").strip().lower()
        password = str(request.get("password") or "")
        if password:
            _SECRETS.append(password)
        ctx = validate_request(request)
        host = ctx["host"]
        port = ctx["port"]
        username = ctx["username"]
        auth = ctx["auth"]
        password = ctx["password"]
        key_path = ctx["key_path"]
        role = ctx["role"]
        source_dir = local_source_available(request)
        package_local: Path | None = None
        package_url = ""
        if action == "deploy":
            package_local, package_url = resolve_package(request)

        if action == "plan":
            try:
                plan_local, plan_url = resolve_package(request)
                plan_package = str(plan_local) if plan_local else plan_url
            except HelperError:
                plan_package = ""
            emit({
                "event": "result", "ok": True,
                "plan": {
                    "host": host, "port": port, "username": username,
                    "auth": auth, "role": role,
                    "package": plan_package,
                    "source_available": source_dir is not None,
                    "password_will_be_persisted": False,
                    "steps": [
                        "verify VM OS/architecture, sudo and existing Peeria resources",
                        "preparatory SSH hardening / access-key bootstrap first",
                        "upload package and install selected role",
                        "verify health",
                    ],
                },
            })
            return 0

        progress("connecting", f"Connecting to {username}@{host}:{port}")
        session = SSHSession(host, port, password=password if auth == "password" else "")
        token = secrets.token_hex(6)
        # Bootstrap runs with the initial account (possibly root/password) and
        # is removed via the new key login. Deployment uses a separate temp dir
        # owned by the final admin key user, avoiding leftover root-owned dirs
        # after SSH hardening disables the initial login.
        bootstrap_dir = f"/tmp/peeria-byo-bootstrap-{token}"
        remote_dir = f"/tmp/peeria-byo-deploy-{token}"
        cleanup_session = session
        cleanup_user = username
        cleanup_auth = auth
        cleanup_key = key_path
        target_ready = False
        remote_uploaded = False
        try:
            if auth == "password":
                probe = probe_remote(session, username, "password", None)
            else:
                probe = probe_remote(session, username, "key", key_path)
            if action == "probe":
                result = {
                    "event": "result", "ok": True,
                    "probe": {
                        **probe,
                        "host": host,
                        "recommended_role": "primary",
                        "recommended_mode": ("native" if not probe.get("has_primary")
                                             else ("container" if source_dir else "native")),
                    },
                }
                emit(result)
                return 0
            if action != "deploy":
                raise HelperError("action must be probe, plan or deploy")

            progress("inspecting", "Checking VM OS, architecture and existing Peeria nodes")
            # Bootstrap key/hardening before ANY package installation.
            if auth == "password":
                app_key = request.get("app_key_path") or str(
                    Path.home() / ".peeria" / "byo_vm_ed25519")
                app_key_path, app_pubkey = ensure_key_pair(expand_path(app_key))
                target_user, target_key, hardened = bootstrap_password_access(
                    session, request, probe, bootstrap_dir, username, password,
                    app_key_path, app_pubkey)
                remote_uploaded = True
            else:
                target_user, target_key, hardened = bootstrap_key_access(
                    session, request, probe, bootstrap_dir, username, key_path)
                if target_user != username or target_key != key_path or hardened:
                    remote_uploaded = True
            target_auth = "key"
            deploy_session = SSHSession(host, port)
            cleanup_session = deploy_session
            cleanup_user = target_user
            cleanup_auth = target_auth
            cleanup_key = target_key
            target_ready = True
            request = dict(request)
            request["_hardened"] = hardened
            if remote_uploaded:
                # The bootstrap temp dir was created with the initial session.
                # Best-effort cleanup with the target key login.
                cleanup_remote_privileged(deploy_session, target_user,
                                          target_auth, target_key,
                                          bootstrap_dir)
            if role == "primary":
                result = deploy_primary(
                    deploy_session, target_user, target_auth, target_key,
                    request, probe, remote_dir, package_local, package_url,
                    source_dir)
            else:
                result = deploy_worker(
                    deploy_session, target_user, target_auth, target_key,
                    request, probe, remote_dir, package_local, package_url)
            progress("done", "Server deployment complete")
            emit(result)
            return 0
        finally:
            cleanup_remote(cleanup_session, cleanup_user, cleanup_auth,
                           cleanup_key, remote_dir)
            if target_ready:
                cleanup_remote_privileged(cleanup_session, cleanup_user,
                                          cleanup_auth, cleanup_key,
                                          bootstrap_dir)
            else:
                cleanup_remote(cleanup_session, cleanup_user, cleanup_auth,
                               cleanup_key, bootstrap_dir)
            if cleanup_session is not session:
                cleanup_session.close()
            session.close()
    except HelperError as exc:
        return fail(str(exc))
    except json.JSONDecodeError as exc:
        return fail(f"invalid request JSON: {exc}")
    except Exception as exc:  # noqa: BLE001
        return fail(f"unexpected BYO-VM helper error: {exc}")


if __name__ == "__main__":
    sys.exit(main())
