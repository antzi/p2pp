#!/usr/bin/env python3
"""Version check tests for the Node API and desktop app.

Uses a local mock HTTP server via PEERIA_VERSION_CHECK_URL so no external
network is required.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from test_recovery_workflow import Node, wait_until

ROOT = Path(__file__).resolve().parent.parent


def check(condition, message):
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def repo_version():
    version = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    import re
    m = re.search(r"project\(p2pp VERSION ([0-9]+(?:\.[0-9]+)+)", cmake)
    return version, (m.group(1) if m else "")


class VersionServer:
    def __init__(self):
        self.payload = b"0.0.1\n"
        self.status = 200
        self.content_type = "text/plain"
        outer = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):  # noqa: N802
                body = outer.payload
                self.send_response(outer.status)
                self.send_header("Content-Type", outer.content_type)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, fmt, *args):
                pass

        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    @property
    def url(self):
        return f"http://127.0.0.1:{self.port}/VERSION"

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def main() -> int:
    p2ppd = sys.argv[1]
    desktop = sys.argv[2]
    version, cmake_version = repo_version()
    check(version and version == cmake_version and version != "0.1.0",
          "VERSION and CMake project version agree and were bumped for functionality")

    mock = VersionServer()
    root = Path(tempfile.mkdtemp(prefix="peeria-version-test-"))
    server = Node(p2ppd, root / "node", "version-node-token")
    proc = None
    log = None
    old_env = os.environ.copy()
    try:
        os.environ["PEERIA_VERSION_CHECK_URL"] = mock.url
        os.environ["PEERIA_UPDATE_URL"] = "https://example.invalid/peeria/releases"
        server.start()
        status, ver = server.get("/api/version")
        check(status == 200 and ver.get("version") == version,
              "Node /api/version reports application version")

        mock.payload = b"9.9.9\n"
        status, checked = server.get("/api/version/check?force=1")
        check(status == 200 and
              checked.get("current_version") == version and
              checked.get("latest_version") == "9.9.9" and
              checked.get("update_available") is True and
              "Update available" in checked.get("status", "") and
              checked.get("update_url") == "https://example.invalid/peeria/releases" and
              checked.get("source_url") == mock.url,
              "Node version check recommends upgrade when a newer version exists")

        mock.payload = (version + "\n").encode()
        status, checked2 = server.get("/api/version/check?force=1")
        check(status == 200 and
              checked2.get("update_available") is False and
              "latest version" in checked2.get("status", ""),
              "Node version check reports up-to-date for current version")

        mock.content_type = "application/json"
        mock.payload = json.dumps({
            "tag_name": "v9.9.9",
            "draft": False,
            "prerelease": False,
            "assets": [{"name": "SHA256SUMS"},
                       {"name": "peeria_9.9.9_amd64.deb"}],
        }).encode()
        status, checked3 = server.get("/api/version/check?force=1")
        check(status == 200 and checked3.get("latest_version") == "9.9.9" and
              checked3.get("update_available") is True,
              "Node version check accepts published GitHub release JSON with assets")

        mock.payload = json.dumps({
            "tag_name": "v9.9.9",
            "draft": False,
            "prerelease": False,
            "assets": [],
        }).encode()
        status, unchecked = server.get("/api/version/check?force=1")
        check(status == 200 and unchecked.get("update_available") is False and
              unchecked.get("latest_version") == "" and
              "not available for download yet" in unchecked.get("status", ""),
              "Node version check does not advertise an assetless release")

        # The unavailable result must not be cached: the next check (without
        # force) sees the release once its assets are present.
        mock.payload = json.dumps({
            "tag_name": "v9.9.9",
            "draft": False,
            "prerelease": False,
            "assets": [{"name": "SHA256SUMS"}],
        }).encode()
        status, available = server.get("/api/version/check")
        check(status == 200 and available.get("update_available") is True and
              available.get("latest_version") == "9.9.9",
              "Node version check retries after release assets become available")

        for label, payload in [
            ("draft", {"tag_name": "v9.9.9", "draft": True,
                       "prerelease": False,
                       "assets": [{"name": "SHA256SUMS"}]}),
            ("prerelease", {"tag_name": "v9.9.9", "draft": False,
                            "prerelease": True,
                            "assets": [{"name": "SHA256SUMS"}]}),
        ]:
            mock.payload = json.dumps(payload).encode()
            status, hidden = server.get("/api/version/check?force=1")
            check(status == 200 and hidden.get("update_available") is False and
                  hidden.get("latest_version") == "" and
                  "not available for download yet" in hidden.get("status", ""),
                  f"Node version check does not advertise a {label} release")
        server.stop()

        # Desktop app check against the same mock endpoint.
        home = root / "home"
        data = home / ".peeria"
        data.mkdir(parents=True)
        (data / "identity.seed").write_bytes(os.urandom(32))
        os.chmod(data / "identity.seed", 0o600)
        mock.payload = json.dumps({
            "tag_name": "v9.9.9",
            "draft": False,
            "prerelease": False,
            "assets": [{"name": "SHA256SUMS"},
                       {"name": "peeria_9.9.9_amd64.deb"}],
        }).encode()
        env = old_env.copy()
        env.update({
            "HOME": str(home),
            "QT_QPA_PLATFORM": "offscreen",
            "QT_QUICK_BACKEND": "software",
            "PEERIA_VERSION_CHECK_URL": mock.url,
            "PEERIA_UPDATE_URL": "https://example.invalid/peeria/releases",
        })
        log = open(root / "desktop.log", "wb")
        proc = subprocess.Popen([desktop], env=env, stdout=log,
                                stderr=subprocess.STDOUT)
        result_path = data / "version_check.json"
        wait_until(lambda: result_path.is_file() and
                   json.loads(result_path.read_text(encoding="utf-8")).get("latest_version") == "9.9.9",
                   timeout=25, description="desktop writes version check result")
        result = json.loads(result_path.read_text(encoding="utf-8"))
        check(result.get("current_version") == version and
              result.get("update_available") is True and
              result.get("update_url") == "https://example.invalid/peeria/releases" and
              result.get("source_url") == mock.url and
              "Update available" in result.get("status", "") and
              (os.stat(result_path).st_mode & 0o777) == 0o600,
              "desktop app checks published GitHub release JSON and records upgrade recommendation mode 0600")

        # A release without downloadable assets must not be advertised.
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
        proc = None
        log.close()
        log = None
        result_path.unlink()
        mock.payload = json.dumps({
            "tag_name": "v9.9.9",
            "draft": False,
            "prerelease": False,
            "assets": [],
        }).encode()
        log = open(root / "desktop-not-available.log", "wb")
        proc = subprocess.Popen([desktop], env=env, stdout=log,
                                stderr=subprocess.STDOUT)
        wait_until(lambda: result_path.is_file() and
                   json.loads(result_path.read_text(encoding="utf-8")).get(
                       "status", "") == "Latest release is not available for download yet",
                   timeout=25, description="desktop records unavailable release")
        result = json.loads(result_path.read_text(encoding="utf-8"))
        check(result.get("update_available") is False and
              result.get("latest_version") == "" and
              result.get("status") == "Latest release is not available for download yet",
              "desktop app does not advertise a release before its assets are available")
        print("test_version_check: all checks passed")
        return 0
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3)
        if log is not None:
            log.close()
        server.stop()
        mock.close()
        os.environ.clear()
        os.environ.update(old_env)
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
