#!/usr/bin/env python3
"""Tests for server link-preview endpoints, safety guards and stream resolver."""

from __future__ import annotations

import http.server
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

PNG = bytes.fromhex(
    "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4"
    "890000000d49444154789c6360f8cf00000006000557bfabd40000000049454e44ae426082")


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    requests = 0

    def log_message(self, *args):
        pass

    def do_GET(self):
        type(self).requests += 1
        if self.path == "/img.png":
            body = PNG
            ctype = "image/png"
        elif self.path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "/page")
            self.end_headers()
            return
        elif self.path == "/page2":
            body = b"<html><head><meta property='og:title' content='Page Two'></head></html>"
            ctype = "text/html"
        else:
            body = (
                "<html><head><title>Fallback</title>"
                "<meta property='og:title' content='Fixture &amp; Page'>"
                "<meta property='og:description' content='Local test description'>"
                "<meta property='og:site_name' content='Fixture Site'>"
                "<meta property='og:image' content='/img.png'>"
                "</head></html>"
            ).encode()
            ctype = "text/html"
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Node:
    def __init__(self, p2ppd: str, env_extra=None):
        self.dir = tempfile.mkdtemp(prefix="peeria-lp-node-")
        self.http = free_port()
        self.tcp = free_port()
        self.udp = free_port(socket.SOCK_DGRAM)
        env = os.environ.copy()
        if env_extra:
            env.update(env_extra)
        self.proc = subprocess.Popen(
            [p2ppd, "--data-dir", self.dir, "--http-bind", "127.0.0.1",
             "--http-port", str(self.http), "--listen-port", str(self.tcp),
             "--dht-port", str(self.udp), "--no-lan-discovery", "--no-upnp",
             "--log-level", "warn"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
        self.base = f"http://127.0.0.1:{self.http}"
        deadline = time.time() + 25
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(self.base + "/api/health", timeout=1) as r:
                    if json.load(r).get("ok"):
                        return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("p2ppd did not become healthy")

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=15) as r:
            return json.load(r)

    def get_raw(self, path):
        with urllib.request.urlopen(self.base + path, timeout=15) as r:
            return r.status, r.read()

    def get_with_headers(self, path):
        with urllib.request.urlopen(self.base + path, timeout=15) as r:
            return r.status, r.headers, r.read()

    def post(self, path, body):
        data = json.dumps(body).encode()
        req = urllib.request.Request(self.base + path, data=data, method="POST",
                                     headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=15) as r:
                return r.status, json.loads(r.read() or b"{}")
        except urllib.error.HTTPError as exc:
            return exc.code, json.loads(exc.read() or b"{}")

    def stop(self):
        self.proc.terminate()
        try:
            self.proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=5)
        shutil.rmtree(self.dir, ignore_errors=True)


def check(cond, message):
    if not cond:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def main():
    p2ppd = sys.argv[1]
    fixture = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    fixture_port = fixture.server_address[1]
    threading.Thread(target=fixture.serve_forever, daemon=True).start()
    page = f"http://127.0.0.1:{fixture_port}/page"
    node = None
    strict = None
    try:
        env = {"PEERIA_ALLOW_PRIVATE_PREVIEWS": "1"}
        node = Node(p2ppd, env)
        q = urllib.parse.quote
        resp = node.get("/api/link-preview?url=" + q(page, safe=""))
        preview = resp["preview"]
        check(preview["state"] == "ready" and preview["title"] == "Fixture & Page" and
              preview["description"] == "Local test description" and
              preview["site_name"] == "Fixture Site" and
              preview.get("social") is False and "author_name" in preview and
              "cache_age" in preview,
              "OpenGraph page preview fetched and parsed with social metadata fields")
        img_ep = preview["image_url"]
        check(img_ep.startswith("/api/link-preview/image/"), "preview exposes cached image endpoint")
        status, img = node.get_raw(img_ep)
        check(status == 200 and img == PNG and preview["image_mime"] == "image/png",
              "cached thumbnail served with image MIME")
        before = FixtureHandler.requests
        resp2 = node.get("/api/link-preview?url=" + q(page, safe=""))
        check(resp2["preview"]["title"] == "Fixture & Page" and
              FixtureHandler.requests == before,
              "second preview request served from cache")
        redir = node.get("/api/link-preview?url=" + q(
            f"http://127.0.0.1:{fixture_port}/redirect", safe=""))
        check(redir["preview"]["state"] == "ready" and
              redir["preview"]["title"] == "Fixture & Page",
              "safe redirect followed and metadata parsed")

        status, res = node.post("/api/link-preview/resolve",
                                {"url": "https://cdn.example/clip.mp4"})
        check(status == 200 and res["stream_url"] == "https://cdn.example/clip.mp4" and
              res["media_kind"] == "video", "direct media link resolves without yt-dlp")
        status, res = node.post("/api/link-preview/resolve",
                                {"url": "https://youtu.be/dQw4w9WgXcQ"})
        check(status == 400 and "yt-dlp" in res.get("error", "").lower(),
              "missing yt-dlp returns clear fallback error")
        state = node.get("/api/state")
        check(state.get("link_previews_enabled") is True, "state exposes link preview setting")

        status, _ = node.post("/api/settings", {"link_previews": False})
        check(status == 200, "link preview setting can be disabled")
        check(node.get("/api/state").get("link_previews_enabled") is False,
              "disabled setting persisted in state")
        before = FixtureHandler.requests
        page2 = f"http://127.0.0.1:{fixture_port}/page2"
        disabled = node.get("/api/link-preview?url=" + q(page2, safe=""))
        check(disabled["preview"]["state"] == "disabled" and
              FixtureHandler.requests == before,
              "disabled auto previews do not contact remote page")
        forced = node.get("/api/link-preview?force=1&url=" + q(page2, safe=""))
        check(forced["preview"]["state"] == "ready" and
              forced["preview"]["title"] == "Page Two",
              "explicit load preview works even when auto previews are disabled")

        strict = Node(p2ppd)
        try:
            strict.get("/api/link-preview?url=" + q(page, safe=""))
            raise SystemExit("expected SSRF error")
        except urllib.error.HTTPError as exc:
            check(exc.code == 400, "localhost URL rejected by default safety guard")
        try:
            strict.get("/api/link-preview?url=" + q(
                "https://cdn.example/clip.mp4", safe=""))
            # direct media doesn't fetch anything, so it is allowed
            check(True, "direct media link allowed without network fetch")
        except urllib.error.HTTPError as exc:
            raise SystemExit(f"direct media preview failed: {exc.code}")

        root_status, root_headers, root_body = strict.get_with_headers("/")
        html = root_body.decode("utf-8", errors="replace")
        csp = root_headers.get("Content-Security-Policy", "")
        frame_src = csp.split("frame-src", 1)[1].split(";", 1)[0] if "frame-src" in csp else ""
        frame_tokens = frame_src.split()
        check(root_status == 200 and len(frame_tokens) >= 10 and
              all(t.startswith("https://") for t in frame_tokens) and
              "https://www.youtube-nocookie.com" in frame_tokens and
              "https://platform.twitter.com" in frame_tokens and
              "https://www.tiktok.com" in frame_tokens and
              "https://www.instagram.com" in frame_tokens and
              "https://www.facebook.com" in frame_tokens and
              "*" not in frame_src and "http://" not in frame_src,
              "embedded Web UI CSP restricts frame-src to approved embed origins")
        check("link-preview-card" in html and "linkifyText" in html and
              "play-link-media" in html,
              "embedded Web UI includes link preview, linkify and video playback JS/CSS")
        check("safeEmbedUrlFor" in html and "LINK_EMBED_ALLOWED_HOSTS" in html and
              "load-link-embed" in html and "Load embed" in html and
              "unload-link-embed" in html and
              "linkPreviewEmbedLoaded" in html and
              'sandbox="allow-scripts allow-same-origin allow-presentation allow-popups"' in html and
              'referrerpolicy="no-referrer"' in html,
              "Web UI offers explicit click-to-load sandboxed no-referrer provider embeds")
        check("link_previews_enabled" in html and "save-link-previews" in html,
              "embedded Web UI exposes link preview opt-out setting")
        print("test_link_preview_api: all checks passed")
    finally:
        if strict:
            strict.stop()
        if node:
            node.stop()
        fixture.shutdown()
        fixture.server_close()


if __name__ == "__main__":
    main()
