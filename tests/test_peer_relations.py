#!/usr/bin/env python3
"""Static checks for one-sided peer relations, message requests and endorsements."""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def main() -> int:
    contact_h = read("desktop-qml/src/contact_model.h")
    contact_cpp = read("desktop-qml/src/contact_model.cpp")
    feed_h = read("desktop-qml/src/feed_model.h")
    feed_cpp = read("desktop-qml/src/feed_model.cpp")
    app_h = read("desktop-qml/src/app_controller.h")
    app_cpp = read("desktop-qml/src/app_controller.cpp")
    feed_qml = read("qml/pages/FeedPage.qml")
    messages_qml = read("qml/pages/MessagesPage.qml")
    people_qml = read("qml/pages/PeoplePage.qml")
    profile_qml = read("qml/pages/ProfilePage.qml")
    html = read("server/web/index.html")

    check("IsContactRole" in contact_h and "EndorserNamesRole" in contact_h and
          "setConversations" in contact_h and
          "void ContactModel::setConversations" in contact_cpp and
          "e.isContact = isContact" in contact_cpp and
          "e.endorserNames = endorserNames" in contact_cpp,
          "conversation model distinguishes contacts from message-request peers and exposes endorsers")

    check("authorProfileKnown" in feed_h and "authorInContacts" in feed_h and
          "AuthorInContactsRole" in feed_cpp and
          'authorInContactsRole' not in feed_cpp and
          'AuthorInContactsRole, "authorInContacts"' in feed_cpp,
          "feed model exposes post author profile/contact relation")

    check("m_conversations(new ContactModel(this))" in app_cpp and
          "ContactModel *conversations() const" in app_h and
          "rebuildConversationList()" in app_h and
          "void AppController::rebuildConversationList" in app_cpp and
          "peerDisplayName(const QString &pkHex)" in app_h and
          "currentPeerIsContact" in app_h and
          "setConversations(contacts, extras)" in app_cpp and
          "emit notificationRequested(notifyName" in app_cpp and
          "m_conversations->setUnread(peer, unread)" in app_cpp and
          "m_conversations->clearUnread(key)" in app_cpp,
          "AppController exposes non-contact message requests and unread state in Messages")

    check("model: conversations" in messages_qml and
          "Not in contacts" in messages_qml and
          "Add contact" in messages_qml and
          "messageContactDialog" in messages_qml,
          "Messages page lists non-contact requests and offers Add contact")

    check('objectName: "peerProfileDialog"' in feed_qml and
          "openPeerProfile" in feed_qml and
          "authorInContacts" in feed_qml and
          "Add person" in feed_qml and
          "feedContactDialog" in feed_qml and
          "not in contacts" in feed_qml and
          "openAddContact" in feed_qml,
          "Feed post author row opens profile info and can add the author as a contact")

    check("ownEndorsers" in app_h and "ownEndorsers" in app_cpp and
          "Q_PROPERTY(QVariantList ownEndorsers" in app_h and
          'm_ownEndorsers != ownList' in app_cpp and
          'emit endorsementsChanged();' in app_cpp and
          'text: "From: " + root.ownEndorserNames()' in profile_qml and
          "ownEndorserNames()" in profile_qml,
          "Profile refreshes own endorsement summary and lists endorsers")

    check("subjectEndorsers[subject].insert(endorser)" in app_cpp and
          "endorsers.size()" in app_cpp and
          "withdrawEndorsementWithReason(oldId" in app_cpp and
          'QStringLiteral("superseded")' in app_cpp and
          "endorserNames" in people_qml and
          'text: "Endorsed by " + model.endorserNames' in people_qml and
          'm_contactNames.contains(endorser)' in app_cpp,
          "Desktop endorsements count unique contacts, replace old claims and show endorser names")

    server_endorse = read("server/src/endorsements.cpp")
    api = read("server/src/api.cpp")
    check("std::set<std::string> trusted_endorsers" in api and
          "listed_endorsers.insert" in api and
          "trusted_endorsers.size()" in api and
          "entry.first.insert(v.endorser_identity)" in server_endorse and
          "it->second.first.size()" in server_endorse and
          "superseded" in server_endorse and
          "withdrawEndorsement(oldId" in server_endorse and
          "activeTrustedEndorserNames" in html and
          "Endorsed by: " in html and
          "ownNames.join" in html and
          "message-add-contact" in html and
          "catalog-add-contact" in html,
          "Node/Web UI deduplicate endorsers, replace old claims and show who endorsed")

    print("test_peer_relations: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
