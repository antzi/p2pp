#!/usr/bin/env python3
"""Signed moderation/delegation/ban API and static checks."""

from __future__ import annotations

import shutil
import sys
import tempfile
import time
from pathlib import Path

from test_onboarding_pairing import Node, check

ROOT = Path(__file__).resolve().parent.parent


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def static_checks() -> None:
    moderation = read("common/moderation.h") + read("common/moderation.cpp")
    store = read("common/catalog_store.cpp")
    sync_h = read("common/catalog_sync.h")
    sync = read("common/catalog_sync.cpp")
    client = read("common/catalog_client.cpp")
    node = read("server/src/moderation.cpp")
    api = read("server/src/api.cpp")
    web = read("server/web/index.html")
    app = read("desktop-qml/src/app_controller.cpp")
    qml = read("qml/dialogs/PostDetailDialog.qml")
    settings = read("qml/pages/SettingsPage.qml")
    check("ModerationGrant" in moderation and "ModerationAction" in moderation and
          "verifyModerationActionEnvelope" in moderation and
          "verifyModerationGrantEnvelope" in moderation and
          "peeria-moderation-action-v1" in moderation and
          "peeria-moderation-grant-v1" in moderation,
          "signed moderation grant/action records and verification exist")
    check("moderation_actions" in store and "moderation_grants" in store and
          "moderation_revokes" in store and
          "applyModerationRecordEnvelope" in store and
          "moderationAllowsCommentLocked" in store and
          "hide_comment" in store and "ban_author" in store,
          "catalog store persists moderation overlays and filters comments")
    check("WantModeration" in sync and "CatalogSyncType::Moderation" in sync and
          "requestModeration" in client and "broadcastModerationRecord" in client,
          "catalog sync exchanges signed moderation records")
    check("createModerationGrant" in node and "createModerationAction" in node and
          "revokeModerationGrant" in node and "broadcastModerationRecord" in node and
          "/api/moderation/action" in api and "/api/moderation/grant" in api and
          "/api/moderation/revoke" in api and "/api/moderation" in api,
          "Node exposes moderation grant/revoke/action and record query APIs")
    check("moderateComment" in app and "banPostCommentAuthor" in app and
          "delegatePostModerator" in app and "revokePostModerator" in app and
          "moderationGrants" in app and "listModerationGrantsForPost" in store and
          "getModerationGrant" in store and
          "app.moderateComment" in qml and
          "Restore comment" in qml and "Delegate 7d" in qml and
          "Revoke" in qml and "moderationGrants" in qml and
          "web-mod-hide" in web and "web-mod-ban" in web and
          "UserBanRecord" in moderation and "kUserBanEnvelopeKind" in moderation and
          "kUserBanEnvelopeKind" in app and "users_bans" not in store and
          "user_bans" in store and "moderationBanRecordsJson" in node and
          "recordSignedUserBan" in app and "WantUserBans" in sync_h and
          "want_user_bans" in sync and "broadcastUserBanRecord" in client and
          "listModerationAudit" in store and "moderationAuditJson" in node and
          "/api/moderation/audit" in api and "moderationAudit" in app and
          "Moderation audit" in settings and "Moderation audit" in web and
          "renderModerationAudit" in web,
          "desktop/Web UI moderation history, delegation and signed user-ban hooks wired")


def api_checks(p2ppd: str) -> None:
    root = Path(tempfile.mkdtemp(prefix="peeria-moderation-api-"))
    node = Node(p2ppd, root / "node", "moderation-token")
    try:
        node.start()
        status, post = node.post("/api/catalog/posts",
                                 {"text": "Moderation target post"})
        post_id = post.get("id", "")
        check(status == 200 and len(post_id) == 64,
              "moderation target post published")
        status, comment = node.post("/api/catalog/comments", {
            "post_id": post_id, "text": "comment to moderate"})
        comment_id = comment.get("id", "")
        check(status == 200 and len(comment_id) == 64,
              "comment published for moderation")
        status, data = node.get("/api/catalog/comments?post_id=" + post_id)
        check(status == 200 and len(data.get("comments", [])) == 1,
              "comment visible before moderation")

        status, hidden = node.post("/api/moderation/action", {
            "action": "hide_comment", "post_id": post_id,
            "activity_id": comment_id})
        check(status == 200 and hidden.get("id") and hidden.get("raw"),
              "hide_comment returns signed moderation action")
        status, data = node.get("/api/catalog/comments?post_id=" + post_id)
        check(status == 200 and data.get("comments", []) == [],
              "hidden comment excluded from comments API")
        status, records = node.get("/api/moderation?post_id=" + post_id)
        check(status == 200 and len(records.get("records", [])) >= 1,
              "moderation records listed for post")
        status, shown = node.post("/api/moderation/action", {
            "action": "unhide_comment", "post_id": post_id,
            "activity_id": comment_id})
        check(status == 200, "unhide_comment accepted")
        time.sleep(0.1)
        status, data = node.get("/api/catalog/comments?post_id=" + post_id)
        check(status == 200 and len(data.get("comments", [])) == 1,
              "unhidden comment visible again")

        target = "5" * 64
        status, banned = node.post("/api/moderation/action", {
            "action": "ban_author", "post_id": post_id,
            "target_author": target})
        check(status == 200, "ban_author accepted")
        status, unbanned = node.post("/api/moderation/action", {
            "action": "unban_author", "post_id": post_id,
            "target_author": target})
        check(status == 200, "unban_author accepted")

        moderator = "6" * 64
        status, grant = node.post("/api/moderation/grant", {
            "moderator": moderator, "scope": "post", "post_id": post_id,
            "expires_at": int(time.time()) + 3600})
        grant_id = grant.get("grant_id", "")
        check(status == 200 and len(grant_id) == 64 and grant.get("raw"),
              "signed post-scoped moderation grant created")
        status, records = node.get("/api/moderation?post_id=" + post_id)
        check(status == 200 and any(
                  isinstance(r, dict) and
                  r.get("kind") == "peeria-moderation-grant-v1"
                  for r in records.get("records", [])),
              "moderation records include signed grant for sync")
        status, revoked = node.post("/api/moderation/revoke",
                                    {"grant_id": grant_id})
        check(status == 200 and revoked.get("raw"),
              "moderation grant revoked")
        status, records = node.get("/api/moderation?post_id=" + post_id)
        check(status == 200 and any(
                  isinstance(r, dict) and
                  r.get("kind") == "peeria-moderation-revoke-v1"
                  for r in records.get("records", [])),
              "moderation records include signed revoke for sync")
        status, bad = node.post("/api/moderation/action", {
            "action": "hide_comment", "post_id": post_id,
            "activity_id": comment_id, "author": "7" * 64})
        check(status == 400, "delegated action without grant proof rejected")
        status, bad = node.get("/api/moderation?post_id=bad")
        check(status == 400, "moderation query validates post id")
        status, bad = node.get("/api/moderation/bans?owner=bad")
        check(status == 400, "user ban query validates owner")

        blocked_peer = "8" * 64
        status, _ = node.post("/api/messages/block", {"peer": blocked_peer})
        check(status == 200, "block creates signed user ban record")
        status, bans = node.get("/api/moderation/bans")
        check(status == 200 and len(bans.get("records", [])) >= 1,
              "signed user ban records queryable")
        status, _ = node.post("/api/messages/unblock", {"peer": blocked_peer})
        check(status == 200, "unblock creates signed user unban record")
        status, bans = node.get("/api/moderation/bans")
        check(status == 200 and len(bans.get("records", [])) >= 2,
              "signed user unban record stored")
        status, audit = node.get("/api/moderation/audit?limit=100")
        kinds = {e.get("kind") for e in audit.get("entries", [])}
        check(status == 200 and
              {"action", "grant", "revoke", "user_ban"}.issubset(kinds),
              "moderation audit combines action/grant/revoke/user-ban records")
        status, audit = node.get("/api/moderation/audit?action=hide_comment")
        check(status == 200 and audit.get("entries") and
              all(e.get("action") == "hide_comment"
                  for e in audit.get("entries", [])),
              "moderation audit action filter works")
        status, audit = node.get("/api/moderation/audit?post_id=" + post_id)
        check(status == 200 and audit.get("entries") and
              all(e.get("post_id") == post_id
                  for e in audit.get("entries", [])),
              "moderation audit post filter works")
        status, bad = node.get("/api/moderation/audit?post_id=bad")
        check(status == 400, "moderation audit validates post filter")
    finally:
        node.stop()
        shutil.rmtree(root, ignore_errors=True)


def main() -> int:
    static_checks()
    if len(sys.argv) > 1:
        api_checks(sys.argv[1])
    else:
        check(True, "API checks skipped without p2ppd path")
    print("test_moderation_api: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
