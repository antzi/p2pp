"""Reusable multi-peer harness for Peeria Node (`p2ppd`).

Starts several isolated headless nodes on one machine and drives them through
the JSON HTTP API.  Each node has its own data directory, identities, TCP/DHT
ports and HTTP port, and finds contacts through LAN discovery / DHT just like
normal peers.

The harness is intentionally stdlib-only so it can be used in CI and in local
development without extra Python packages.
"""

from __future__ import annotations

import atexit
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any, Callable, Optional


class PeerError(RuntimeError):
    pass


class ApiError(PeerError):
    def __init__(self, status: int, body: str, path: str):
        super().__init__(f"HTTP {status} for {path}: {body[:400]}")
        self.status = status
        self.body = body
        self.path = path


def _free_port(sock_type: int) -> int:
    with socket.socket(socket.AF_INET, sock_type) as s:
        s.bind(("0.0.0.0", 0))
        return int(s.getsockname()[1])


def wait_until(predicate: Callable[[], Any], timeout: float = 30.0,
               interval: float = 0.25, description: str = "condition") -> Any:
    deadline = time.time() + timeout
    last_exc: Optional[BaseException] = None
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except (ApiError, urllib.error.URLError, ConnectionError, OSError, TimeoutError) as exc:
            last_exc = exc
        time.sleep(interval)
    suffix = f" (last error: {last_exc})" if last_exc else ""
    raise TimeoutError(f"timed out after {timeout:.1f}s waiting for {description}{suffix}")


class PeerNode:
    def __init__(self, cluster: "Cluster", name: str, role: str = "",
                 auto_share: Optional[str] = None,
                 extra_args: Optional[list[str]] = None,
                 env: Optional[dict[str, str]] = None):
        self.cluster = cluster
        self.name = name
        self.role = role or name
        self.slug = "".join(c if c.isalnum() or c in "-_" else "-" for c in name.lower())
        self.data_dir = cluster.root / self.slug / "data"
        self.log_path = cluster.root / self.slug / "p2ppd.log"
        self.auto_share = auto_share
        self.extra_args = list(extra_args or [])
        self.env = env
        self.http_port = cluster.alloc_tcp_port()
        self.listen_port = cluster.alloc_tcp_port()
        self.dht_port = cluster.alloc_udp_port()
        self.base_url = f"http://127.0.0.1:{self.http_port}"
        self.proc: Optional[subprocess.Popen] = None
        self.last_exit_code: Optional[int] = None

    def launch(self) -> "PeerNode":
        if self.proc is not None and self.proc.poll() is None:
            raise PeerError(f"{self.name}: already running")
        self.data_dir.mkdir(parents=True, exist_ok=True)
        cmd = [
            str(self.cluster.p2ppd),
            "--data-dir", str(self.data_dir),
            "--listen-port", str(self.listen_port),
            "--dht-port", str(self.dht_port),
            "--http-bind", "127.0.0.1",
            "--http-port", str(self.http_port),
            "--name", self.name,
            "--log-level", "info",
            "--no-upnp",
        ]
        if self.auto_share:
            Path(self.auto_share).mkdir(parents=True, exist_ok=True)
            cmd += ["--auto-share", self.auto_share]
        cmd += self.extra_args

        env = os.environ.copy()
        if self.env:
            env.update(self.env)
        log = open(self.log_path, "ab")
        try:
            self.proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                         stdin=subprocess.DEVNULL, env=env)
        finally:
            log.close()
        self.last_exit_code = None
        return self

    def start(self, timeout: float = 45.0) -> "PeerNode":
        self.launch()
        try:
            self.wait_healthy(timeout=timeout)
        except Exception:
            self.stop(quiet=True)
            raise
        return self

    def stop(self, timeout: float = 10.0, quiet: bool = False) -> Optional[int]:
        if self.proc is None:
            return self.last_exit_code
        proc = self.proc
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
                if not quiet:
                    raise PeerError(f"{self.name}: did not stop within {timeout}s")
        self.last_exit_code = proc.returncode
        self.proc = None
        return self.last_exit_code

    def restart(self, timeout: float = 45.0) -> Optional[int]:
        self.stop()
        code = self.last_exit_code
        self.start(timeout=timeout)
        return code

    def is_running(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def wait_healthy(self, timeout: float = 45.0) -> None:
        def check():
            if self.proc is not None and self.proc.poll() is not None:
                raise PeerError(
                    f"{self.name}: exited early with code {self.proc.returncode}\n"
                    f"{self.log_tail()}")
            try:
                data = self.api("GET", "/api/health", timeout=1.0)
                return bool(data.get("ok"))
            except Exception:
                return False

        deadline = time.time() + timeout
        while time.time() < deadline:
            if check():
                return
            time.sleep(0.2)
        raise PeerError(f"{self.name}: did not become healthy within {timeout}s\n{self.log_tail()}")

    def log_tail(self, lines: int = 60) -> str:
        try:
            text = self.log_path.read_text(errors="replace")
        except OSError:
            return "(no log)"
        return "\n".join(text.splitlines()[-lines:])

    def api(self, method: str, path: str, body: Optional[dict[str, Any]] = None,
            timeout: float = 8.0,
            headers: Optional[dict[str, str]] = None,
            base_url: Optional[str] = None) -> dict[str, Any]:
        url = (base_url or self.base_url) + path
        data = None
        hdrs = dict(headers or {})
        if body is not None:
            data = json.dumps(body).encode("utf-8")
            hdrs["Content-Type"] = "application/json"
        req = urllib.request.Request(url, data=data, method=method, headers=hdrs)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw = resp.read()
        except urllib.error.HTTPError as exc:
            body_text = exc.read().decode("utf-8", errors="replace")
            raise ApiError(exc.code, body_text, path) from None
        try:
            return json.loads(raw.decode("utf-8"))
        except json.JSONDecodeError as exc:
            raise PeerError(f"{self.name}: invalid JSON from {path}: {raw[:200]!r}") from exc

    def get(self, path: str) -> dict[str, Any]:
        return self.api("GET", path)

    def post(self, path: str, body: Optional[dict[str, Any]] = None) -> dict[str, Any]:
        return self.api("POST", path, body or {})

    def raw_post(self, path: str, data: bytes,
                 content_type: str = "application/octet-stream",
                 timeout: float = 30.0) -> dict[str, Any]:
        url = self.base_url + path
        req = urllib.request.Request(url, data=data, method="POST",
                                     headers={"Content-Type": content_type})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw = resp.read()
        except urllib.error.HTTPError as exc:
            raise ApiError(exc.code, exc.read().decode("utf-8", errors="replace"), path) from None
        return json.loads(raw.decode("utf-8"))

    def state(self) -> dict[str, Any]:
        return self.get("/api/state")

    def identity_pk(self) -> str:
        return self.state()["identity_pk"]

    def identity_seed(self) -> bytes:
        """Raw 32-byte Ed25519 seed generated by p2ppd for this peer."""
        return (self.data_dir / "identity.seed").read_bytes()

    def companion_status(self) -> dict[str, Any]:
        return self.get("/api/companion/status")["companion"]

    def connect_contact_addr(self, pk: str, host: str, port: int) -> dict[str, Any]:
        return self.post("/api/peers/connect", {
            "pk": pk,
            "host": host,
            "port": int(port),
        })

    def add_contact(self, other: "PeerNode" | str, name: Optional[str] = None,
                    auto_download: bool = False) -> None:
        pk = other.identity_pk() if isinstance(other, PeerNode) else other
        self.post("/api/contacts", {
            "pk": pk,
            "name": name or (other.name if isinstance(other, PeerNode) else ""),
            "auto_download": bool(auto_download),
        })

    def connect_mutual(self, other: "PeerNode", auto_download: bool = False) -> None:
        self.add_contact(other, auto_download=auto_download)
        other.add_contact(self, auto_download=auto_download)

    def wait_peers(self, minimum: int = 1, timeout: float = 45.0) -> int:
        def check():
            st = self.state()
            peers = int(st.get("network", {}).get("peers", 0))
            return peers if peers >= minimum else None
        return int(wait_until(check, timeout=timeout,
                              description=f"{self.name} has >= {minimum} peer(s)"))

    def create_post(self, text: str = "", media: Optional[list[dict[str, Any]]] = None,
                    attach_media: Optional[list[str]] = None,
                    attach_posts: Optional[list[str]] = None,
                    repost_of: str = "") -> dict[str, Any]:
        body: dict[str, Any] = {"text": text}
        if media:
            body["media"] = media
        if attach_media:
            body["attach_media"] = list(attach_media)
        if attach_posts:
            body["attach_posts"] = list(attach_posts)
        if repost_of:
            body["repost_of"] = repost_of
        return self.post("/api/posts", body)

    def react(self, post_id: str, reaction: str = "❤️", remove: bool = False,
              infohash: str = "") -> None:
        body: dict[str, Any] = {"post_id": post_id, "reaction": reaction, "remove": remove}
        if infohash:
            body["infohash"] = infohash
        self.post("/api/posts/react", body)

    def send_message(self, peer: "PeerNode" | str, text: str = "",
                     media: Optional[list[dict[str, Any]]] = None) -> dict[str, Any]:
        pk = peer.identity_pk() if isinstance(peer, PeerNode) else peer
        body: dict[str, Any] = {"peer": pk, "text": text}
        if media:
            body["media"] = media
        return self.post("/api/messages", body)

    def find_post(self, post_id: str, state: Optional[dict[str, Any]] = None) -> Optional[dict[str, Any]]:
        st = state if state is not None else self.state()
        for p in st.get("posts", []):
            if p.get("id") == post_id:
                return p
        return None

    def wait_post(self, post_id: str, timeout: float = 30.0,
                  predicate: Optional[Callable[[dict[str, Any]], Any]] = None) -> dict[str, Any]:
        def check():
            p = self.find_post(post_id)
            if not p:
                return None
            if predicate is None or predicate(p):
                return p
            return None
        return wait_until(check, timeout=timeout,
                          description=f"{self.name} has post {post_id}")

    def wait_messages(self, predicate: Callable[[list[dict[str, Any]]], Any],
                      timeout: float = 30.0, description: str = "messages"):
        def check():
            msgs = self.state().get("messages", [])
            value = predicate(msgs)
            return value if value else None
        return wait_until(check, timeout=timeout, description=f"{self.name}: {description}")

    def wait_seeding(self, infohash: str, timeout: float = 30.0) -> dict[str, Any]:
        def check():
            st = self.state()
            for t in st.get("torrents", []):
                if t.get("infohash") == infohash and t.get("is_seed"):
                    return t
            return None
        return wait_until(check, timeout=timeout,
                          description=f"{self.name} is seeding {infohash[:12]}…")


class Cluster:
    """Owns a temporary workspace and a group of isolated p2ppd peers."""

    def __init__(self, p2ppd: str | Path, keep: bool = False, verbose: bool = False):
        self.p2ppd = Path(p2ppd)
        if not self.p2ppd.is_file() or not os.access(self.p2ppd, os.X_OK):
            raise PeerError(f"p2ppd is not executable: {self.p2ppd}")
        self.keep = keep
        self.verbose = verbose
        self.root = Path(tempfile.mkdtemp(prefix="peeria-multi-peer-"))
        self.nodes: list[PeerNode] = []
        self._used_ports: set[int] = set()
        self._closed = False
        atexit.register(self.cleanup)

    def alloc_tcp_port(self) -> int:
        for _ in range(100):
            port = _free_port(socket.SOCK_STREAM)
            if port not in self._used_ports:
                self._used_ports.add(port)
                return port
        raise PeerError("could not allocate a free TCP port")

    def alloc_udp_port(self) -> int:
        for _ in range(100):
            port = _free_port(socket.SOCK_DGRAM)
            if port not in self._used_ports:
                self._used_ports.add(port)
                return port
        raise PeerError("could not allocate a free UDP port")

    def add_node(self, name: str, role: str = "", **kwargs: Any) -> PeerNode:
        node = PeerNode(self, name, role=role, **kwargs)
        self.nodes.append(node)
        return node

    def start_all(self, timeout: float = 45.0) -> list[PeerNode]:
        started: list[PeerNode] = []
        try:
            for node in self.nodes:
                node.launch()
                started.append(node)
            for node in started:
                node.wait_healthy(timeout=timeout)
        except Exception:
            for node in started:
                node.stop(quiet=True)
            raise
        return self.nodes

    def stop_all(self) -> None:
        for node in reversed(self.nodes):
            node.stop(quiet=True)

    def cleanup(self) -> None:
        if self._closed:
            return
        self._closed = True
        for node in self.nodes:
            try:
                node.stop(quiet=True)
            except Exception:
                pass
        if not self.keep:
            shutil.rmtree(self.root, ignore_errors=True)
        else:
            print(f"multi-peer workspace kept at {self.root}", file=sys.stderr)
