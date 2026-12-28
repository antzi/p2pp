#!/usr/bin/env python3
"""Security regression checks for the Peeria Node HTTP API and peer protocol."""

from __future__ import annotations

import http.client
import http.server
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def check(cond, message):
    if not cond:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


class Node:
    def __init__(self, p2ppd: str, root: Path, extra_env=None):
        self.dir = root / "data"
        self.dir.mkdir(parents=True, exist_ok=True)
        self.http = free_port()
        self.tcp = free_port()
        self.udp = free_port(socket.SOCK_DGRAM)
        self.base = f"http://127.0.0.1:{self.http}"
        env = os.environ.copy()
        env.update(extra_env or {})
        self.proc = subprocess.Popen(
            [p2ppd, "--data-dir", str(self.dir), "--http-bind", "127.0.0.1",
             "--http-port", str(self.http), "--listen-port", str(self.tcp),
             "--dht-port", str(self.udp), "--no-lan-discovery", "--no-upnp",
             "--log-level", "warn"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
        deadline = time.time() + 25
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError("p2ppd exited early")
            try:
                with urllib.request.urlopen(self.base + "/api/health", timeout=1) as r:
                    if json.load(r).get("ok"):
                        return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("p2ppd did not become healthy")

    def request_raw(self, method, path, body=None, headers=None, host=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.http, timeout=5)
        conn.putrequest(method, path, skip_host=True, skip_accept_encoding=True)
        conn.putheader("Host", host or f"127.0.0.1:{self.http}")
        for k, v in (headers or {}).items():
            conn.putheader(k, v)
        if body is not None:
            if isinstance(body, str):
                body = body.encode()
            conn.putheader("Content-Length", str(len(body)))
        conn.endheaders(body)
        resp = conn.getresponse()
        data = resp.read()
        out_headers = {k.lower(): v for k, v in resp.getheaders()}
        status = resp.status
        conn.close()
        return status, out_headers, data

    def api(self, method, path, body=None, headers=None):
        data = None
        hdrs = dict(headers or {})
        if body is not None:
            data = json.dumps(body).encode()
            hdrs.setdefault("Content-Type", "application/json")
        req = urllib.request.Request(self.base + path, data=data,
                                     method=method, headers=hdrs)
        try:
            with urllib.request.urlopen(req, timeout=10) as resp:
                return resp.status, json.loads(resp.read() or b"{}")
        except urllib.error.HTTPError as exc:
            raw = exc.read()
            try:
                parsed = json.loads(raw or b"{}")
            except Exception:
                parsed = {"raw": raw.decode(errors="replace")}
            return exc.code, parsed

    def get(self, path):
        return self.api("GET", path)[1]

    def post(self, path, body=None):
        return self.api("POST", path, body or {})

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)


def bencode(obj):
    if isinstance(obj, bytes):
        return str(len(obj)).encode() + b":" + obj
    if isinstance(obj, str):
        return bencode(obj.encode())
    if isinstance(obj, int):
        return b"i" + str(obj).encode() + b"e"
    if isinstance(obj, dict):
        return (b"d" + b"".join(bencode(k) + bencode(obj[k])
                                for k in sorted(obj)) + b"e")
    raise TypeError(type(obj))


def bt_handshake(infohash=b"\0" * 20):
    return (b"\x13BitTorrent protocol" + bytes([0, 0, 0, 0, 0, 0x10, 0, 0]) +
            infohash + b"-PC0001-" + b"x" * 12)


def send_ext(sock, ext_id, data):
    payload = bytes([20, ext_id]) + data
    sock.sendall(struct.pack(">I", len(payload)) + payload)


def drain(sock, seconds=0.3):
    sock.settimeout(seconds)
    data = b""
    try:
        while True:
            chunk = sock.recv(65536)
            if not chunk:
                break
            data += chunk
    except Exception:
        pass
    return data


def wait_closed(sock, timeout):
    deadline = time.time() + timeout
    sock.settimeout(0.1)
    while time.time() < deadline:
        try:
            chunk = sock.recv(4096)
            if chunk == b"":
                return True
        except socket.timeout:
            continue
        except (ConnectionResetError, OSError):
            return True
    return False


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_security_hardening.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-sec-test-"))
    node = None
    relay_server = None
    try:
        node = Node(p2ppd, root, extra_env={
            "PEERIA_HTTP_HEADER_TIMEOUT_MS": "600",
            "PEERIA_HTTP_REQUEST_TIMEOUT_MS": "2000",
            "PEERIA_MESSAGE_LOG_MAX_BYTES": "1024",
            "P2PP_PEER_HANDSHAKE_TIMEOUT_S": "2",
            "P2PP_PEER_IDLE_TIMEOUT_S": "3",
            "P2PP_MAX_PEERS_PER_IP": "4",
        })
        victim = bytes.fromhex("ab" * 32)
        victim_hex = victim.hex()

        # Host header validation (DNS rebinding defense).
        status, _, _ = node.request_raw("GET", "/api/health", host="evil.example")
        check(status == 403, "disallowed Host header is rejected")
        status, _, _ = node.request_raw(
            "GET", "/api/health", host=f"127.0.0.1:{node.http}")
        check(status == 200, "loopback Host header is accepted")
        status, _, _ = node.request_raw(
            "GET", "/api/health", host="127.evil.example")
        check(status == 403, "127-prefixed DNS names are not treated as loopback")

        # Cross-site simple POST (CSRF) and same-origin POST.
        body = json.dumps({"pk": victim_hex, "name": "csrf"}).encode()
        status, _, _ = node.request_raw(
            "POST", "/api/contacts", body=body,
            headers={"Content-Type": "text/plain",
                     "Origin": "http://evil.example"})
        check(status == 403, "cross-origin POST is rejected")
        check(node.get("/api/contacts").get("contacts") == [],
              "rejected CSRF request did not mutate state")
        status, _, _ = node.request_raw(
            "POST", "/api/contacts", body=body,
            headers={"Content-Type": "text/plain",
                     "Origin": "http://127.evil.example"})
        check(status == 403, "127-prefixed origin is rejected")
        status, _, _ = node.request_raw(
            "POST", "/api/contacts", body=body,
            headers={"Content-Type": "text/plain",
                     "Origin": f"http://127.0.0.1:{node.http}"})
        check(status == 200, "same-origin POST still works")

        # Local path import restrictions.
        seed = node.dir / "root.seed"
        html_file = root / "evil.html"
        html_file.write_text("<html><script>alert(1)</script></html>")
        status, res = node.post("/api/catalog/collections/local", {
            "title": "seed", "files": [{
                "path": str(seed), "collection_path": "root.seed"}]})
        check(status == 400 and "not allowed" in res.get("error", ""),
              "node data-directory seed files cannot be imported")
        status, res = node.post("/api/messages", {
            "peer": victim_hex, "text": "x",
            "media": [{"path": str(seed)}]})
        check(status == 400 and "not allowed" in res.get("error", ""),
              "seed files cannot be attached through message media paths")
        status, res = node.post("/api/catalog/collections/folder", {
            "folder": "/proc", "title": "proc"})
        check(status == 400, "pseudo-filesystem folders cannot be shared")
        status, res = node.post("/api/catalog/collections/local", {
            "title": "html", "files": [{
                "path": str(html_file), "collection_path": "evil.html",
                "name": "evil.html", "mime": "text/html", "kind": "file"}]})
        check(status == 200 and res.get("id"), "HTML collection publishes")
        cid = res["id"]
        status, headers, data = node.request_raw(
            "GET", f"/api/catalog/collections/{cid}/files/evil.html")
        check(status == 200 and headers.get("content-type") == "application/octet-stream" and
              "attachment" in headers.get("content-disposition", "") and
              "sandbox" in headers.get("content-security-policy", ""),
              "active HTML collection content is served as a sandboxed download")
        check(data == html_file.read_bytes(), "download body remains intact")

        # SSE streams must not starve the HTTP API worker pool.
        streams = []
        try:
            for _ in range(10):
                s = socket.create_connection(("127.0.0.1", node.http), timeout=3)
                s.sendall(
                    f"GET /api/events HTTP/1.1\r\nHost: 127.0.0.1:{node.http}\r\n\r\n"
                    .encode())
                streams.append(s)
            time.sleep(0.3)
            status, _, _ = node.request_raw("GET", "/api/health")
            check(status == 200, "API remains responsive with 10 open SSE streams")
        finally:
            for s in streams:
                s.close()

        # Channel relay SSRF guard rejects loopback/private relays by default.
        class Fixture(http.server.BaseHTTPRequestHandler):
            hits = 0

            def do_GET(self):
                type(self).hits += 1
                self.send_response(404)
                self.end_headers()

            def log_message(self, *args):
                pass

        relay_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture)
        threading.Thread(target=relay_server.serve_forever, daemon=True).start()
        relay_url = f"http://127.0.0.1:{relay_server.server_port}"
        status, res = node.post("/api/channels/fetch-relay", {
            "url": relay_url, "tag": "testtag", "token": "tok"})
        check(status == 400 and Fixture.hits == 0,
              "loopback channel relay URL is rejected without fetching")

        # Legacy unauthenticated peer identity spoofing and unsigned chat spoofing.
        s = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
        s.sendall(bt_handshake())
        time.sleep(0.25)
        drain(s, 0.2)
        chat = bencode({b"type": b"msg", b"from": victim, b"to": b"\0" * 32,
                        b"mid": b"M" * 16, b"text": b"SPOOFED-MESSAGE"})
        send_ext(s, 3, chat)
        time.sleep(0.4)
        s.close()
        msgs = node.get("/api/messages").get("messages", [])
        check(not any(m.get("text") == "SPOOFED-MESSAGE" for m in msgs),
              "unauthenticated chat message spoofing is rejected")

        status, _ = node.post("/api/messages", {
            "peer": victim_hex, "text": "QUEUED-SECRET"})
        check(status == 200, "offline signed message queues")
        s = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
        s.sendall(bt_handshake())
        time.sleep(0.25)
        drain(s, 0.2)
        ext_hs = bencode({
            b"m": {b"ut_metadata": 1, b"torrents": 4, b"outbox": 5,
                   b"catalog": 6, b"content": 7},
            b"p2pp_pk": victim, b"p2pp_conn": 2, b"p2pp_port": 1})
        send_ext(s, 0, ext_hs)
        got = drain(s, 0.8)
        s.close()
        check(b"QUEUED-SECRET" not in got,
              "legacy p2pp_pk spoof cannot claim a contact identity or read queued messages")

        # Bencode nesting DoS regression: oversized nested frame must not crash.
        s = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
        s.sendall(bt_handshake())
        time.sleep(0.2)
        drain(s, 0.2)
        deep = b"l" * 100000
        send_ext(s, 0, deep)
        time.sleep(0.4)
        s.close()
        time.sleep(0.2)
        check(node.proc.poll() is None and node.get("/api/health").get("ok") is True,
              "deeply nested bencode frame does not crash the node")

        # HTTP slowloris: incomplete headers are closed at the header deadline.
        s = socket.create_connection(("127.0.0.1", node.http), timeout=3)
        s.sendall(
            f"GET /api/health HTTP/1.1\r\nHost: 127.0.0.1:{node.http}\r\n"
            .encode())
        check(wait_closed(s, 2.5),
              "slowloris connection is closed by the header deadline")
        s.close()
        # Trickled body bytes cannot extend the absolute request deadline.
        s = socket.create_connection(("127.0.0.1", node.http), timeout=3)
        s.sendall(
            (f"POST /api/contacts HTTP/1.1\r\nHost: 127.0.0.1:{node.http}\r\n"
             "Content-Type: application/json\r\nContent-Length: 1000\r\n\r\n")
            .encode() + b"{")
        for _ in range(6):
            time.sleep(0.25)
            try:
                s.sendall(b"x")
            except OSError:
                break
        check(wait_closed(s, 1.5),
              "trickled request body is closed by the total request deadline")
        s.close()
        # Oversized declared body is rejected before reading the body.
        s = socket.create_connection(("127.0.0.1", node.http), timeout=3)
        s.sendall(
            (f"POST /api/contacts HTTP/1.1\r\nHost: 127.0.0.1:{node.http}\r\n"
             "Content-Type: application/json\r\nContent-Length: 100000000\r\n\r\n")
            .encode())
        s.settimeout(2)
        try:
            reply = s.recv(4096)
        except Exception:
            reply = b""
        s.close()
        check(b" 413 " in reply,
              "oversized Content-Length is rejected before body upload")
        check(node.get("/api/health").get("ok") is True,
              "HTTP API remains healthy after slow/oversized requests")

        # Peer idle/handshake timeout and per-IP connection cap.
        s = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
        check(wait_closed(s, 4.5),
              "silent handshake connection is closed by the peer timeout")
        s.close()
        peers = []
        try:
            for _ in range(4):
                p = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
                p.sendall(bt_handshake())
                peers.append(p)
            time.sleep(0.3)
            extra = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
            extra.sendall(bt_handshake())
            check(wait_closed(extra, 1.5),
                  "excess peer connections from one IP are rejected")
            extra.close()
        finally:
            for p in peers:
                p.close()
        time.sleep(0.3)

        # Outbox forwarding must not amplify unsigned payloads.
        sock_a = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
        sock_b = socket.create_connection(("127.0.0.1", node.tcp), timeout=3)
        try:
            for sock in (sock_a, sock_b):
                sock.sendall(bt_handshake())
                time.sleep(0.15)
                drain(sock, 0.15)
                send_ext(sock, 0, bencode({
                    b"m": {b"outbox": 5}, b"p2pp_conn": 2, b"p2pp_port": 1}))
            time.sleep(0.2)
            drain(sock_a, 0.15)
            drain(sock_b, 0.15)
            from_pk = b"\x11" * 32
            to_pk = b"\x22" * 32
            unsigned = bencode({
                b"from": from_pk, b"to": to_pk, b"id": b"U" * 16,
                b"ttl": 4, b"type": b"msg",
                b"text": b"UNSIGNED-OUTBOX-SPAM"})
            send_ext(sock_a, 5, unsigned)
            time.sleep(0.3)
            got_b = drain(sock_b, 0.3)
            check(b"UNSIGNED-OUTBOX-SPAM" not in got_b,
                  "unsigned outbox payload is not forwarded")
            signed = bencode({
                b"from": from_pk, b"to": to_pk, b"id": b"S" * 16,
                b"ttl": 4, b"type": b"msg",
                b"text": b'{"peeria_envelope":"test"}'})
            send_ext(sock_a, 5, signed)
            time.sleep(0.3)
            got_b = drain(sock_b, 0.5)
            check(b"peeria_envelope" in got_b,
                  "signed-envelope outbox payload still forwards")
        finally:
            sock_a.close()
            sock_b.close()

        # Message log rotation keeps on-disk chat history bounded.
        for i in range(6):
            status, _ = node.post("/api/messages", {
                "peer": victim_hex, "text": f"rotation-{i}-" + "x" * 300})
            if status != 200:
                break
        rotated = node.dir / "messages.log.1"
        active = node.dir / "messages.log"
        check(status == 200 and rotated.is_file() and
              0 < rotated.stat().st_size <= 4096 and
              active.is_file() and 0 < active.stat().st_size <= 4096,
              "messages.log rotates and stays bounded")

        # Non-loopback binds require an explicit API token.
        bad_dir = root / "badtoken"
        env = os.environ.copy()
        proc = subprocess.run(
            [p2ppd, "--data-dir", str(bad_dir), "--http-bind", "0.0.0.0",
             "--http-port", str(free_port()), "--listen-port", str(free_port()),
             "--dht-port", str(free_port(socket.SOCK_DGRAM)),
             "--no-lan-discovery", "--no-upnp"],
            env=env, text=True, capture_output=True, timeout=10)
        check(proc.returncode != 0 and "API token is required" in proc.stderr,
              "non-loopback HTTP bind without an API token is refused")

        print("test_security_hardening: all checks passed")
    finally:
        if relay_server:
            relay_server.shutdown()
            relay_server.server_close()
        if node:
            node.stop()
        shutil.rmtree(root, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
