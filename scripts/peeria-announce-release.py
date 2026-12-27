#!/usr/bin/env python3
"""Publish a signed Peeria catalog post when a new GitHub release is available.

Intended to run on the Peeria Node host (via systemd timer) using the node's
own identity/API token, so release announcements are authored by the system
(Peeria) identity without storing credentials in GitHub Actions.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

DEFAULT_RELEASE_URL = "https://api.github.com/repos/antzi/p2pp/releases/latest"
DEFAULT_API_URL = "http://127.0.0.1:8787"
DEFAULT_ENV_FILE = "/etc/peeria-node/peeria-node.env"
DEFAULT_STATE_FILE = "/var/lib/peeria-release-announcer/state.json"
DEFAULT_DOWNLOAD_URL = "https://peeria.social/download"
DEFAULT_RELEASE_PAGE = "https://github.com/antzi/p2pp/releases/tag/"


def load_token(token: str, env_file: str) -> str:
    if token:
        return token.strip()
    env_token = os.environ.get("PEERIA_API_TOKEN", "").strip()
    if env_token:
        return env_token
    if env_file:
        try:
            for line in Path(env_file).read_text(encoding="utf-8").splitlines():
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                key, value = line.split("=", 1)
                if key.strip() == "PEERIA_API_TOKEN":
                    value = value.strip().strip('"').strip("'")
                    if value:
                        return value
        except OSError as exc:
            raise RuntimeError(f"cannot read env file {env_file}: {exc}") from exc
    raise RuntimeError("Peeria API token is missing (use --token or PEERIA_API_TOKEN)")


def load_state(path: str) -> dict:
    if not path:
        return {"announced": {}}
    p = Path(path)
    if not p.exists():
        return {"announced": {}}
    try:
        data = json.loads(p.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise RuntimeError(f"cannot read announcer state {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise RuntimeError("announcer state must be a JSON object")
    if not isinstance(data.get("announced"), dict):
        data["announced"] = {}
    return data


def save_state(path: str, state: dict) -> None:
    if not path:
        return
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    try:
        os.chmod(p.parent, 0o700)
    except OSError:
        pass
    fd, tmp = tempfile.mkstemp(prefix=".state-", dir=str(p.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump(state, f, indent=2, sort_keys=True)
            f.write("\n")
        os.chmod(tmp, 0o600)
        os.replace(tmp, p)
    finally:
        if os.path.exists(tmp):
            try:
                os.unlink(tmp)
            except OSError:
                pass


def fetch_latest_release(url: str, timeout: int = 20) -> dict:
    req = urllib.request.Request(
        url,
        headers={
            "Accept": "application/vnd.github+json",
            "User-Agent": "Peeria-Release-Announcer/1.0",
        },
        method="GET",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
    except urllib.error.HTTPError as exc:
        raise RuntimeError(f"GitHub release request failed: HTTP {exc.code}") from exc
    except Exception as exc:  # noqa: BLE001
        raise RuntimeError(f"GitHub release request failed: {exc}") from exc
    try:
        release = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise RuntimeError(f"GitHub returned invalid JSON: {exc}") from exc
    if not isinstance(release, dict):
        raise RuntimeError("GitHub returned a non-object release payload")
    return release


def valid_release(release: dict) -> tuple[bool, str]:
    if release.get("draft") is True:
        return False, "draft release is not announced"
    if release.get("prerelease") is True:
        return False, "prerelease is not announced"
    tag = str(release.get("tag_name") or "").strip()
    if not re.fullmatch(r"v?\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?", tag):
        return False, f"invalid release tag: {tag!r}"
    assets = release.get("assets")
    if not isinstance(assets, list) or not assets:
        return False, "release has no downloadable assets yet"
    return True, tag


def version_from_tag(tag: str) -> str:
    return tag[1:] if tag.lower().startswith("v") else tag


def build_announcement_text(release: dict, download_url: str = DEFAULT_DOWNLOAD_URL) -> str:
    tag = str(release.get("tag_name") or "").strip()
    version = version_from_tag(tag)
    notes_url = str(release.get("html_url") or (DEFAULT_RELEASE_PAGE + tag)).strip()
    body = str(release.get("body") or "").strip()
    if len(body) > 1800:
        body = body[:1800].rsplit("\n", 1)[0].rstrip() + "\n..."
    lines = [f"Peeria {version} is available."]
    if body:
        lines += ["", body]
    lines += ["", f"Download: {download_url}",
              f"Release notes: {notes_url}", "", "#Peeria #Release"]
    return "\n".join(lines)


def post_announcement(api_url: str, token: str, text: str, timeout: int = 20) -> str:
    body = json.dumps({
        "text": text,
        "discoverable": True,
        "comment_policy": "anyone",
    }).encode("utf-8")
    req = urllib.request.Request(
        api_url.rstrip("/") + "/api/catalog/posts",
        data=body,
        method="POST",
        headers={
            "Content-Type": "application/json",
            "X-Peeria-Token": token,
            "User-Agent": "Peeria-Release-Announcer/1.0",
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            status = resp.status
            raw = resp.read().decode("utf-8", errors="replace")
    except urllib.error.HTTPError as exc:
        detail = exc.read().decode("utf-8", errors="replace")[:300]
        raise RuntimeError(f"Peeria Node publish failed: HTTP {exc.code}: {detail}") from exc
    except Exception as exc:  # noqa: BLE001
        raise RuntimeError(f"Peeria Node publish failed: {exc}") from exc
    if status != 200:
        raise RuntimeError(f"Peeria Node publish failed: HTTP {status}")
    try:
        result = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise RuntimeError(f"Peeria Node returned invalid JSON: {exc}") from exc
    post_id = str(result.get("id") or "")
    if not re.fullmatch(r"[0-9a-fA-F]{64}", post_id):
        raise RuntimeError("Peeria Node did not return a valid post id")
    return post_id.lower()


def run(args: argparse.Namespace) -> int:
    release = fetch_latest_release(args.release_url)
    ok, info = valid_release(release)
    if not ok:
        print(f"skip: {info}")
        return 0
    tag = info
    state = load_state(args.state)
    if tag in state["announced"] and not args.force:
        print(f"skip: {tag} already announced")
        return 0
    text = build_announcement_text(release, args.download_url)
    if args.dry_run:
        print(text)
        return 0
    token = load_token(args.token, args.env_file)
    post_id = post_announcement(args.api_url, token, text)
    state["announced"][tag] = {
        "post_id": post_id,
        "announced_at": int(time.time()),
        "download_url": args.download_url,
    }
    state["last_tag"] = tag
    save_state(args.state, state)
    print(f"announced {tag} as catalog post {post_id}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--release-url", default=os.environ.get("PEERIA_RELEASE_API_URL", DEFAULT_RELEASE_URL))
    parser.add_argument("--api-url", default=os.environ.get("PEERIA_NODE_API_URL", DEFAULT_API_URL))
    parser.add_argument("--token", default="")
    parser.add_argument("--env-file", default=DEFAULT_ENV_FILE)
    parser.add_argument("--state", default=DEFAULT_STATE_FILE)
    parser.add_argument("--download-url", default=DEFAULT_DOWNLOAD_URL)
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args(argv)
    try:
        return run(args)
    except RuntimeError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
