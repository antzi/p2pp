#!/usr/bin/env python3
"""Integration checks for Node operational-file at-rest encryption."""

from __future__ import annotations

import json
import os
import stat
import sys
import tempfile
import shutil
from pathlib import Path

from test_seed_at_rest_api import TestNode, check, write_private

PEER = "cd" * 32
AI_SECRET = "sk-at-rest-node-secret"
AI_PROMPT = "NODE_AT_REST_PROMPT"
VAULT_TOKEN = "vault-at-rest-secret-token"
MESSAGE = "message-at-rest-secret"


def encrypted_mode(path: Path):
    if not path.is_file():
        return False
    raw = path.read_bytes()
    return (stat.S_IMODE(path.stat().st_mode) == 0o600 and
            raw.startswith(b"PEF1") and not raw.startswith(b"{"))


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_node_file_at_rest_api.py /path/to/p2ppd")
    p2ppd = sys.argv[1]
    root = Path(tempfile.mkdtemp(prefix="peeria-node-file-rest-test-"))
    key_path = root / "node-file.key"
    write_private(key_path, os.urandom(32))
    node = TestNode(root, "node", p2ppd, "atrest-token")
    migrated = TestNode(root, "migrated", p2ppd, "atrest-migrated-token")
    try:
        node.start(extra=["--seed-key-file", str(key_path)],
                   env={"PEERIA_MESSAGE_LOG_MAX_BYTES": "1024"})

        status, res = node.post("/api/ai/config", {
            "enabled": True,
            "endpoint": "http://127.0.0.1:11434/v1",
            "model": "at-rest-model",
            "api_key": AI_SECRET,
            "sync_enabled": True,
            "temperature": 0.35,
            "system_prompt": AI_PROMPT,
        })
        check(status == 200 and res.get("ai", {}).get("has_api_key") is True and
              res.get("ai", {}).get("sync_enabled") is True and
              AI_SECRET not in json.dumps(res),
              "AI config API works while its file is encrypted at rest")
        ai_path = node.data_dir / "ai_config.json"
        sync_path = node.data_dir / "ai_sync_state.json"
        check(encrypted_mode(ai_path) and AI_SECRET.encode() not in ai_path.read_bytes() and
              AI_PROMPT.encode() not in ai_path.read_bytes(),
              "ai_config.json is encrypted mode 0600 without API key plaintext")
        check(encrypted_mode(sync_path) and AI_PROMPT.encode() not in sync_path.read_bytes(),
              "ai_sync_state.json is encrypted mode 0600 without prompt plaintext")

        status, res = node.post("/api/identity/backup/replicas/targets", {
            "url": "http://127.0.0.1:19999",
            "label": "At Rest Vault",
            "token": VAULT_TOKEN,
        })
        check(status == 200 and res.get("ok") and
              VAULT_TOKEN not in json.dumps(res),
              "backup vault target can be added without echoing its token")
        replicas_path = node.data_dir / "backup_replica_targets.json"
        check(encrypted_mode(replicas_path) and
              VAULT_TOKEN.encode() not in replicas_path.read_bytes() and
              b"At Rest Vault" not in replicas_path.read_bytes(),
              "backup_replica_targets.json is encrypted mode 0600 without token plaintext")

        for i in range(4):
            status, _ = node.post("/api/messages", {
                "peer": PEER,
                "text": MESSAGE if i == 0 else f"rotation-{i}-" + "x" * 300,
            })
            if status != 200:
                break
        check(status == 200, "node stores chat messages through rotation")
        msg_path = node.data_dir / "messages.log"
        rotated_path = node.data_dir / "messages.log.1"
        check(encrypted_mode(msg_path) and encrypted_mode(rotated_path) and
              MESSAGE.encode().hex().encode() not in msg_path.read_bytes() and
              MESSAGE.encode().hex().encode() not in rotated_path.read_bytes() and
              PEER.encode() not in msg_path.read_bytes(),
              "messages.log and rotated log are encrypted mode 0600 without chat plaintext")

        wc_path = node.data_dir / "worker_controller.json"
        check(encrypted_mode(wc_path) and
              b'"instances"' not in wc_path.read_bytes(),
              "worker_controller.json is encrypted mode 0600")

        node.stop()
        node.start(extra=["--seed-key-file", str(key_path)])
        status, ai = node.get("/api/ai/config")
        check(status == 200 and ai.get("ai", {}).get("model") == "at-rest-model" and
              ai.get("ai", {}).get("system_prompt") == AI_PROMPT and
              ai.get("ai", {}).get("has_api_key") is True and
              ai.get("ai", {}).get("sync_enabled") is True,
              "encrypted AI config survives restart")
        status, replicas = node.get("/api/identity/backup/replicas")
        check(status == 200 and any(
            t.get("label") == "At Rest Vault" and
            t.get("url") == "http://127.0.0.1:19999" and "token" not in t
            for t in replicas.get("targets", [])),
              "encrypted backup vault targets survive restart without token exposure")
        status, msgs = node.get("/api/messages?peer=" + PEER)
        texts = {m.get("text") for m in msgs.get("messages", [])}
        check(status == 200 and MESSAGE in texts and
              any(str(t).startswith("rotation-3-") for t in texts),
              "encrypted messages log and rotated log survive restart")
        status, workers = node.get("/api/workers/instances")
        check(status == 200, "encrypted worker controller state loads after restart")
        node.stop()

        # Legacy plaintext files migrate transparently when a key is enabled.
        migrated.start()
        status, _ = migrated.post("/api/ai/config", {
            "enabled": True,
            "endpoint": "http://127.0.0.1:11434/v1",
            "model": "legacy-model",
            "api_key": "legacy-ai-secret",
            "sync_enabled": True,
            "system_prompt": "LEGACY_PROMPT",
        })
        check(status == 200, "legacy node stores plaintext AI config")
        status, _ = migrated.post("/api/identity/backup/replicas/targets", {
            "url": "http://127.0.0.1:19998",
            "label": "Legacy Vault",
            "token": "legacy-vault-token",
        })
        check(status == 200, "legacy node stores plaintext vault target")
        status, _ = migrated.post("/api/messages", {
            "peer": PEER, "text": "legacy-message-secret",
        })
        check(status == 200, "legacy node stores plaintext message")
        migrated.stop()
        legacy_ai = migrated.data_dir / "ai_config.json"
        legacy_msg = migrated.data_dir / "messages.log"
        legacy_rep = migrated.data_dir / "backup_replica_targets.json"
        legacy_wc = migrated.data_dir / "worker_controller.json"
        check("legacy-ai-secret" in legacy_ai.read_text() and
              "legacy-message-secret".encode().hex() in legacy_msg.read_text() and
              "legacy-vault-token" in legacy_rep.read_text() and
              legacy_wc.is_file() and b'"instances"' in legacy_wc.read_bytes(),
              "keyless node keeps legacy plaintext files readable on disk")

        migrated.start(extra=["--seed-key-file", str(key_path)])
        status, ai = migrated.get("/api/ai/config")
        check(status == 200 and ai.get("ai", {}).get("model") == "legacy-model" and
              ai.get("ai", {}).get("system_prompt") == "LEGACY_PROMPT",
              "migrated node loads legacy AI config after enabling key")
        status, replicas = migrated.get("/api/identity/backup/replicas")
        check(status == 200 and any(
            t.get("label") == "Legacy Vault"
            for t in replicas.get("targets", [])),
              "migrated node loads legacy vault targets after enabling key")
        status, msgs = migrated.get("/api/messages?peer=" + PEER)
        check(status == 200 and any(
            m.get("text") == "legacy-message-secret"
            for m in msgs.get("messages", [])),
              "migrated node loads legacy messages after enabling key")
        status, workers = migrated.get("/api/workers/instances")
        check(status == 200 and encrypted_mode(legacy_ai) and
              encrypted_mode(legacy_msg) and encrypted_mode(legacy_rep) and
              encrypted_mode(legacy_wc),
              "legacy plaintext operational files migrate to PEF1 on load")
        migrated.stop()

        print("test_node_file_at_rest_api: all checks passed")
        return 0
    finally:
        node.stop()
        migrated.stop()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
