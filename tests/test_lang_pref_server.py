#!/usr/bin/env python3
"""Tests for the anonymous language-preference collector."""

from __future__ import annotations

import importlib.util
import json
import tempfile
import threading
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "website" / "lang-pref-server.py"


def load_module():
    spec = importlib.util.spec_from_file_location("lang_pref_server", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def request(base: str, path: str, data: dict | None = None):
    raw = json.dumps(data).encode("utf-8") if data is not None else None
    req = urllib.request.Request(base + path, data=raw,
                                 method="POST" if data is not None else "GET")
    if data is not None:
        req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        return exc.code, json.loads(exc.read().decode("utf-8"))


def main() -> int:
    mod = load_module()
    with tempfile.TemporaryDirectory() as td:
        state_file = Path(td) / "state" / "preferences.json"
        httpd = ThreadingHTTPServer(("127.0.0.1", 0), mod.Handler)
        httpd.state_file = str(state_file)
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        base = f"http://127.0.0.1:{httpd.server_address[1]}"
        try:
            status, body = request(base, "/health")
            check(status == 200 and body.get("ok") is True,
                  "collector health endpoint responds")
            status, _ = request(base, "/api/lang/pref", {
                "browser": "bg-BG", "selected": "bg", "source": "browser"})
            check(status == 200, "collector accepts a browser-detected Bulgarian preference")
            status, _ = request(base, "/api/lang/pref", {
                "browser": "de-DE", "selected": "en", "source": "manual"})
            check(status == 200, "collector accepts an unsupported browser language with manual selection")
            status, _ = request(base, "/api/lang/pref", {
                "browser": "en-US", "selected": "en", "source": "browser"})
            check(status == 200, "collector accepts English browser preference")
            status, stats = request(base, "/api/lang/stats")
            check(status == 200 and stats.get("anonymous") is True and
                  stats.get("total_reports") == 3 and
                  stats.get("browser_languages") == {"bg": 1, "de": 1, "en": 1} and
                  stats.get("selected_languages") == {"bg": 1, "en": 2} and
                  stats.get("sources") == {"browser": 2, "manual": 1} and
                  stats.get("updated_at"),
                  "collector stores aggregate counts by browser, selected language and source")
            check("no IP addresses" in stats.get("note", "") and
                  "cookies" in stats.get("note", ""),
                  "stats response documents anonymous aggregate-only storage")
            saved = state_file.read_text(encoding="utf-8")
            saved_json = json.loads(saved)
            check("127.0.0.1" not in saved and "user-agent" not in saved.lower() and
                  "primary" not in saved_json and "cookie" not in saved_json,
                  "state file contains no IPs, cookies, user agents or per-user records")
            status, _ = request(base, "/api/lang/pref", {
                "browser": "bg", "selected": "xx", "source": "browser"})
            check(status == 400, "collector rejects an unsupported selected language")
            status, _ = request(base, "/api/lang/pref", {
                "browser": "bg", "selected": "bg", "source": "script"})
            check(status == 400, "collector rejects an invalid source")
            status, _ = request(base, "/api/lang/pref", {
                "browser": "bg", "selected": "bg", "source": "browser", "extra": "x" * 2000})
            check(status in (400, 413), "collector rejects oversized payloads")
        finally:
            httpd.shutdown()
            httpd.server_close()
    print("test_lang_pref_server: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
