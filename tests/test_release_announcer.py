#!/usr/bin/env python3
"""Tests for the Peeria system-identity release announcer."""

from __future__ import annotations

import importlib.util
import json
import os
import stat
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "peeria-announce-release.py"
POST_ID = "a" * 64


def load_module():
    spec = importlib.util.spec_from_file_location("peeria_announce_release", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


class Servers:
    def __init__(self):
        self.release = {
            "tag_name": "v9.9.9",
            "name": "Peeria 9.9.9",
            "html_url": "https://github.com/antzi/p2pp/releases/tag/v9.9.9",
            "body": "Highlights:\n- Social previews\n- Share-To",
            "draft": False,
            "prerelease": False,
            "assets": [{"name": "SHA256SUMS"}],
        }
        self.posts = []
        outer = self

        class GH(BaseHTTPRequestHandler):
            def do_GET(self):
                body = json.dumps(outer.release).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args):
                pass

        class Node(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length)
                outer.posts.append({
                    "path": self.path,
                    "token": self.headers.get("X-Peeria-Token", ""),
                    "body": json.loads(raw.decode()),
                })
                body = json.dumps({"ok": True, "id": POST_ID, "pending": True}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args):
                pass

        self.gh = ThreadingHTTPServer(("127.0.0.1", 0), GH)
        self.node = ThreadingHTTPServer(("127.0.0.1", 0), Node)
        threading.Thread(target=self.gh.serve_forever, daemon=True).start()
        threading.Thread(target=self.node.serve_forever, daemon=True).start()

    @property
    def release_url(self):
        return f"http://127.0.0.1:{self.gh.server_address[1]}/releases/latest"

    @property
    def api_url(self):
        return f"http://127.0.0.1:{self.node.server_address[1]}"

    def close(self):
        self.gh.shutdown(); self.gh.server_close()
        self.node.shutdown(); self.node.server_close()


def main() -> int:
    mod = load_module()
    servers = Servers()
    try:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            env_file = tmp / "node.env"
            env_file.write_text("PEERIA_API_TOKEN=secret-token\n", encoding="utf-8")
            os.chmod(env_file, 0o600)
            state = tmp / "state" / "announcer.json"
            args = [
                "--release-url", servers.release_url,
                "--api-url", servers.api_url,
                "--env-file", str(env_file),
                "--state", str(state),
            ]
            check(mod.main(args) == 0, "announcer publishes first release")
            check(len(servers.posts) == 1, "announcer makes one catalog post")
            post = servers.posts[0]
            text = post["body"]["text"]
            check(post["path"] == "/api/catalog/posts" and
                  post["token"] == "secret-token" and
                  post["body"].get("discoverable") is True and
                  post["body"].get("comment_policy") == "anyone",
                  "announcement uses Node API token and public discoverable post options")
            check("Peeria 9.9.9 is available." in text and
                  "Social previews" in text and
                  "Download: https://peeria.social/download" in text and
                  "Release notes: https://github.com/antzi/p2pp/releases/tag/v9.9.9" in text and
                  "#Peeria #Release" in text,
                  "announcement text contains release highlights, download and release links")
            saved = json.loads(state.read_text(encoding="utf-8"))
            check(saved["last_tag"] == "v9.9.9" and
                  saved["announced"]["v9.9.9"]["post_id"] == POST_ID and
                  (os.stat(state).st_mode & 0o777) == 0o600,
                  "announcement state is persisted mode 0600")
            check(mod.main(args) == 0 and len(servers.posts) == 1,
                  "same release tag is not announced twice")

            servers.release["tag_name"] = "v9.9.10"
            servers.release["html_url"] = "https://github.com/antzi/p2pp/releases/tag/v9.9.10"
            servers.release["assets"] = []
            check(mod.main(args) == 0 and len(servers.posts) == 1,
                  "assetless release is not announced")
            servers.release["assets"] = [{"name": "SHA256SUMS"}]
            servers.release["draft"] = True
            check(mod.main(args) == 0 and len(servers.posts) == 1,
                  "draft release is not announced")
            servers.release["draft"] = False
            servers.release["prerelease"] = True
            check(mod.main(args) == 0 and len(servers.posts) == 1,
                  "prerelease is not announced")
            servers.release["prerelease"] = False
            check(mod.main(args + ["--dry-run"]) == 0 and len(servers.posts) == 1,
                  "dry-run prints announcement without posting")
    finally:
        servers.close()
    print("test_release_announcer: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
