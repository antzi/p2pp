#!/usr/bin/env python3
"""Anonymous aggregate language-preference collector for Peeria websites.

Stores only aggregate counters by browser language, selected site language and
selection source. No IP addresses, cookies, user agents, page URLs or other
visitor identifiers are stored or logged. Intended to run on localhost behind
Caddy at /api/lang/*.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

PRIMARY_LANG_RE = re.compile(r"^[a-z]{2,3}$")
SUPPORTED_SELECTED = {"en", "bg"}
SOURCES = {"browser", "manual"}
MAX_BODY = 1024
STATE_LOCK = threading.Lock()


def normalize_language(value: object) -> str | None:
    if not isinstance(value, str):
        return None
    tag = value.strip().lower()
    if not tag or len(tag) > 32:
        return None
    primary = tag.split("-", 1)[0].split("_", 1)[0]
    return primary if PRIMARY_LANG_RE.fullmatch(primary) else None


def empty_state() -> dict:
    return {
        "updated_at": None,
        "total_reports": 0,
        "browser_languages": {},
        "selected_languages": {},
        "sources": {},
    }


def load_state(path: Path) -> dict:
    state = empty_state()
    try:
        if not path.exists():
            return state
        data = json.loads(path.read_text(encoding="utf-8"))
        if not isinstance(data, dict):
            return state
        state["updated_at"] = data.get("updated_at")
        state["total_reports"] = int(data.get("total_reports", 0) or 0)
        for key in ("browser_languages", "selected_languages", "sources"):
            raw = data.get(key, {})
            if isinstance(raw, dict):
                state[key] = {
                    str(k): int(v)
                    for k, v in raw.items()
                    if isinstance(k, str) and isinstance(v, int) and v >= 0
                }
    except (OSError, ValueError, TypeError, json.JSONDecodeError):
        return empty_state()
    return state


def save_state(path: Path, state: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    try:
        os.chmod(path.parent, 0o755)
    except OSError:
        pass
    fd, tmp = tempfile.mkstemp(prefix=".lang-pref-", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as handle:
            json.dump(state, handle, indent=2, sort_keys=True)
            handle.write("\n")
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            try:
                os.unlink(tmp)
            except OSError:
                pass


def record_preference(state: dict, browser: str, selected: str, source: str, now: str) -> dict:
    state["total_reports"] = int(state.get("total_reports", 0)) + 1
    for bucket, key in (
        ("browser_languages", browser),
        ("selected_languages", selected),
        ("sources", source),
    ):
        mapping = state.setdefault(bucket, {})
        mapping[key] = int(mapping.get(key, 0)) + 1
    state["updated_at"] = now
    return state


def stats_payload(state: dict) -> dict:
    out = dict(state)
    out["anonymous"] = True
    out["note"] = (
        "Aggregate anonymous language preference counts only; no IP addresses, "
        "cookies, user agents, page URLs or visitor identifiers are stored."
    )
    return out


class Handler(BaseHTTPRequestHandler):
    server_version = "PeeriaLangPref/1.0"

    def log_message(self, fmt, *args):  # noqa: A003 - silence request logs (no IPs)
        return

    def send_json(self, status: int, payload: dict) -> None:
        body = json.dumps(payload, sort_keys=True).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:  # noqa: N802
        path = urlsplit(self.path).path.rstrip("/") or "/"
        if path == "/health":
            self.send_json(200, {"ok": True, "service": "peeria-lang-pref"})
            return
        if path == "/api/lang/stats":
            with STATE_LOCK:
                state = load_state(Path(self.server.state_file))
            self.send_json(200, stats_payload(state))
            return
        self.send_json(404, {"ok": False, "error": "not found"})

    def do_POST(self) -> None:  # noqa: N802
        path = urlsplit(self.path).path.rstrip("/")
        if path != "/api/lang/pref":
            self.send_json(404, {"ok": False, "error": "not found"})
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = -1
        if length <= 0 or length > MAX_BODY:
            self.send_json(413 if length > MAX_BODY else 400,
                           {"ok": False, "error": "invalid body size"})
            return
        raw = self.rfile.read(length)
        try:
            data = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            self.send_json(400, {"ok": False, "error": "invalid JSON"})
            return
        if not isinstance(data, dict):
            self.send_json(400, {"ok": False, "error": "JSON object required"})
            return
        browser = normalize_language(data.get("browser")) or "unknown"
        selected = data.get("selected")
        source = data.get("source")
        if normalize_language(selected) not in SUPPORTED_SELECTED:
            self.send_json(400, {"ok": False, "error": "unsupported selected language"})
            return
        if source not in SOURCES:
            self.send_json(400, {"ok": False, "error": "invalid source"})
            return
        now = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        path_obj = Path(self.server.state_file)
        with STATE_LOCK:
            state = load_state(path_obj)
            record_preference(state, browser, selected, source, now)
            save_state(path_obj, state)
        self.send_json(200, {"ok": True})


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8790)
    parser.add_argument("--state-file",
                        default="/var/lib/peeria-site-lang/preferences.json")
    args = parser.parse_args(argv)
    httpd = ThreadingHTTPServer((args.host, args.port), Handler)
    httpd.state_file = args.state_file
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
