#include <QCoreApplication>
#include <QHash>
#include <QString>
#include <QVector>
#include <cstdio>

#include "torrent_model.h"
#include "contact_model.h"
#include "contact_share_model.h"
#include "feed_model.h"
#include "conversation_model.h"

static int g_failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    /* TorrentModel: downloads, progress, completion and seeding. */
    {
        TorrentModel t;
        const QString ih1 = QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        const QString ih2 = QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
        t.addTorrent(ih1, QStringLiteral("movie.mp4"), 1000);
        CHECK(t.count() == 1, "torrent added");
        CHECK(t.contains(ih1.toLower()), "contains is case-insensitive");
        CHECK(t.data(t.index(0, 0), TorrentModel::ProgressRole).toDouble() == 0.0,
              "initial progress is 0");
        CHECK(t.data(t.index(0, 0), TorrentModel::StatusKindRole).toString()
                  == QStringLiteral("downloading"),
              "status starts as downloading");

        t.updateProgress(ih1, 250, 1000);
        CHECK(t.data(t.index(0, 0), TorrentModel::ProgressPercentRole).toInt() == 25,
              "progress percent is 25");
        CHECK(t.data(t.index(0, 0), TorrentModel::SizeTextRole).toString()
                  == QStringLiteral("1000 B"),
              "size text for small files");

        t.updateProgress(ih1, 1000, 1000);
        CHECK(t.data(t.index(0, 0), TorrentModel::CompleteRole).toBool(), "complete after full progress");
        CHECK(t.data(t.index(0, 0), TorrentModel::SeedingRole).toBool(), "seeding after full progress");

        t.updateSeeding(ih2, QStringLiteral("seed.bin"), 2048, 512, 3);
        CHECK(t.count() == 2, "seeding torrent added");
        const QModelIndex seedIdx = t.index(1, 0);
        CHECK(t.data(seedIdx, TorrentModel::PeersRole).toInt() == 3, "peers updated");
        CHECK(t.data(seedIdx, TorrentModel::ProgressRole).toDouble() == 1.0,
              "seeding progress is 100%");
        CHECK(t.data(seedIdx, TorrentModel::StatusTextRole).toString()
                  == QStringLiteral("Seeding"),
              "seeding status text");
        CHECK(t.data(seedIdx, TorrentModel::NameRole).toString()
                  == QStringLiteral("seed.bin"),
              "seeding name");
        CHECK(t.data(seedIdx, TorrentModel::AvailabilityRole).toInt() == 4,
              "availability counts self seed + connected peers");
        t.updateAvailability(ih2, 7);
        CHECK(t.data(seedIdx, TorrentModel::AvailabilityRole).toInt() == 7,
              "availability updates");
        t.setPinned(ih2, true);
        CHECK(t.data(seedIdx, TorrentModel::PinnedRole).toBool(), "transfer pinned");
        const QVariantList found = t.search(QStringLiteral("seed"), 10);
        CHECK(found.size() == 1 &&
              found.at(0).toMap().value(QStringLiteral("kind")).toString()
                  == QStringLiteral("collection"),
              "collection search finds items");
        t.setPinned(ih2, false);
        CHECK(!t.data(seedIdx, TorrentModel::PinnedRole).toBool(), "transfer unpinned");

        t.removeTorrent(ih1);
        CHECK(t.count() == 1, "torrent removed");
        CHECK(!t.contains(ih1), "removed torrent no longer contained");
    }

    /* Catalog collections are surfaced through the Transfers model. */
    {
        TorrentModel t;
        const QString cid = QStringLiteral(
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        QVariantMap col;
        col.insert(QStringLiteral("id"), cid);
        col.insert(QStringLiteral("name"), QStringLiteral("Album"));
        col.insert(QStringLiteral("total"), QVariant::fromValue<qulonglong>(4096));
        col.insert(QStringLiteral("downloaded"), QVariant::fromValue<qulonglong>(4096));
        col.insert(QStringLiteral("complete"), true);
        col.insert(QStringLiteral("seeding"), true);
        col.insert(QStringLiteral("kind"), QStringLiteral("image"));
        col.insert(QStringLiteral("fileUrl"), QStringLiteral("file:///tmp/a.jpg"));
        col.insert(QStringLiteral("filePath"), QStringLiteral("/tmp/a.jpg"));
        col.insert(QStringLiteral("textPreview"), QString());
        col.insert(QStringLiteral("pinned"), false);
        col.insert(QStringLiteral("availability"), 1);
        t.replaceCatalogCollections({QVariant(col)});
        CHECK(t.count() == 1 && t.contains(cid), "catalog collection added to transfers");
        const QModelIndex ci = t.index(0, 0);
        CHECK(t.data(ci, TorrentModel::SeedingRole).toBool() &&
              t.data(ci, TorrentModel::ProgressPercentRole).toInt() == 100,
              "complete catalog collection shown as seeding");
        col.insert(QStringLiteral("pinned"), true);
        t.replaceCatalogCollections({QVariant(col)});
        CHECK(t.data(ci, TorrentModel::PinnedRole).toBool(),
              "catalog collection pin state synced");
        t.replaceCatalogCollections({});
        CHECK(t.count() == 0, "stale catalog collection removed from transfers");
    }

    /* ContactModel: contacts, display names, unread and preservation on refresh. */
    {
        ContactModel c;
        ContactEntry a;
        a.pk = QByteArray(32, '\xaa');
        a.name = QStringLiteral("Alice");
        a.autoDownload = true;
        ContactEntry b;
        b.pk = QByteArray(32, '\xbb');
        b.name = QString();
        b.autoDownload = false;
        QVector<ContactEntry> contacts{a, b};
        c.setContacts(contacts);
        CHECK(c.count() == 2, "contacts loaded");
        CHECK(c.data(c.index(0, 0), ContactModel::DisplayNameRole).toString()
                  == QStringLiteral("Alice"),
              "contact display name");
        CHECK(c.data(c.index(0, 0), ContactModel::InitialRole).toString()
                  == QStringLiteral("A"),
              "contact initial");
        CHECK(c.data(c.index(0, 0), ContactModel::AutoDownloadRole).toBool(),
              "auto-download flag");
        CHECK(c.data(c.index(1, 0), ContactModel::DisplayNameRole).toString()
                  == QStringLiteral("bbbbbbbb"),
              "unnamed contact falls back to short id");
        CHECK(c.data(c.index(1, 0), ContactModel::ShortIdRole).toString()
                  == QStringLiteral("bbbbbbbb"),
              "short id");

        const QString keyA = QString::fromLatin1(a.pk.toHex());
        const QString keyB = QString::fromLatin1(b.pk.toHex());
        c.setUnread(keyA, 2);
        c.setLastMessage(keyB, QStringLiteral("hello"));
        CHECK(c.data(c.index(0, 0), ContactModel::UnreadRole).toInt() == 2,
              "unread count set");

        c.setContacts(contacts);
        CHECK(c.data(c.index(0, 0), ContactModel::UnreadRole).toInt() == 2,
              "unread preserved on refresh");
        CHECK(c.data(c.index(1, 0), ContactModel::LastMessageRole).toString()
                  == QStringLiteral("hello"),
              "last message preserved on refresh");
        c.clearUnread(keyA);
        CHECK(c.data(c.index(0, 0), ContactModel::UnreadRole).toInt() == 0,
              "unread cleared");

        /* Conversation model can include non-contact message requests while
           preserving unread/last-message state across refreshes. */
        ContactEntry extra;
        extra.pk = QByteArray(32, '\xcc');
        extra.name = QStringLiteral("Carol");
        const QString keyC = QString::fromLatin1(extra.pk.toHex());
        c.setConversations(contacts, {extra});
        QSet<QString> requestSet;
        requestSet.insert(keyC);
        c.setRequestPeers(requestSet);
        CHECK(c.count() == 3, "conversation list includes contact and request");
        CHECK(c.data(c.index(0, 0), ContactModel::IsRequestRole).toBool(),
              "request role marks pending message request");
        requestSet.clear();
        c.setRequestPeers(requestSet);
        CHECK(!c.data(c.index(0, 0), ContactModel::IsRequestRole).toBool(),
              "allowed non-contact conversation is not a request");
        CHECK(!c.data(c.index(0, 0), ContactModel::IsContactRole).toBool(),
              "message request marked as non-contact");
        CHECK(c.data(c.index(0, 0), ContactModel::DisplayNameRole).toString()
                  == QStringLiteral("Carol"),
              "message request display name");
        c.setUnread(keyC, 3);
        c.setLastMessage(keyC, QStringLiteral("pending hello"));
        c.setEndorsement(keyC, 1, false, QString(), QStringLiteral("Alice"));
        c.setConversations(contacts, {extra});
        CHECK(c.data(c.index(0, 0), ContactModel::UnreadRole).toInt() == 3 &&
              c.data(c.index(0, 0), ContactModel::LastMessageRole).toString()
                  == QStringLiteral("pending hello"),
              "message request state preserved on refresh");
        CHECK(c.data(c.index(0, 0), ContactModel::EndorserNamesRole).toString()
                  == QStringLiteral("Alice"),
              "endorser names exposed by contact model");
        CHECK(c.data(c.index(1, 0), ContactModel::IsContactRole).toBool(),
              "contacts follow message requests in conversation list");
    }

    /* ContactShareModel: shared contact cards, provenance and profile status. */
    {
        ContactShareModel m;
        ContactShareEntry e;
        e.id = QStringLiteral("share-1");
        e.sharerPk = QString(64, QLatin1Char('a'));
        e.sharerName = QStringLiteral("Alice");
        e.subjectPk = QString(64, QLatin1Char('b'));
        e.subjectName = QStringLiteral("Bob Builder");
        e.profileName = QStringLiteral("Bob Builder");
        e.profileEntryId = QString(64, QLatin1Char('c'));
        e.note = QStringLiteral("met at the workshop");
        e.via = QString(64, QLatin1Char('d'));
        e.timestamp = 1234;
        e.fromContact = true;
        e.trusted = true;
        e.profileEntryKnown = true;
        e.deviceDirectoryKnown = true;
        e.deviceCount = 2;
        m.setShares({e});
        CHECK(m.count() == 1, "contact share added");
        const QModelIndex i = m.index(0, 0);
        CHECK(m.data(i, ContactShareModel::SubjectNameRole).toString()
                  == QStringLiteral("Bob Builder"),
              "contact share subject name");
        CHECK(m.data(i, ContactShareModel::InitialRole).toString()
                  == QStringLiteral("B"),
              "contact share initial");
        CHECK(m.data(i, ContactShareModel::TrustedRole).toBool() &&
              m.data(i, ContactShareModel::FromContactRole).toBool(),
              "contact share trusted provenance");
        CHECK(m.data(i, ContactShareModel::ProfileEntryKnownRole).toBool() &&
              m.data(i, ContactShareModel::ProfileEntryIdRole).toString()
                  == e.profileEntryId,
              "contact share signed profile entry");
        CHECK(m.data(i, ContactShareModel::DeviceDirectoryKnownRole).toBool() &&
              m.data(i, ContactShareModel::DeviceCountRole).toInt() == 2,
              "contact share signed device directory metadata");
        CHECK(m.data(i, ContactShareModel::NoteRole).toString() == e.note &&
              m.data(i, ContactShareModel::ViaRole).toString() == e.via,
              "contact share note and provenance");
        CHECK(m.hasSubject(e.subjectPk) &&
              !m.hasSubject(QString(64, QLatin1Char('e'))),
              "contact share subject lookup");
        m.setShares({});
        CHECK(m.count() == 0, "contact shares cleared");
    }

    /* FeedModel: posts with text and embedded media. */
    {
        FeedModel f;
        FeedPost post;
        post.id = QStringLiteral("post-1");
        post.descriptorInfohash = QStringLiteral("0123456789ABCDEF0123456789abcdef01234567");
        post.authorPk = QString(64, QLatin1Char('a'));
        post.authorName = QStringLiteral("Alice");
        post.self = false;
        post.timestamp = 1797559999;
        post.text = QStringLiteral("Look at this photo");
        QVariantMap media;
        media.insert(QStringLiteral("infohash"), QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
        media.insert(QStringLiteral("name"), QStringLiteral("Photo.JPG"));
        media.insert(QStringLiteral("kind"), QStringLiteral("image"));
        media.insert(QStringLiteral("available"), true);
        post.media.append(media);
        f.setPosts({post});
        CHECK(f.count() == 1, "feed post added");
        const QModelIndex idx = f.index(0, 0);
        CHECK(f.data(idx, FeedModel::TextRole).toString() == QStringLiteral("Look at this photo"),
              "post text");
        CHECK(f.data(idx, FeedModel::AuthorNameRole).toString() == QStringLiteral("Alice"),
              "post author");
        CHECK(!f.data(idx, FeedModel::SelfRole).toBool(), "post self flag");
        CHECK(f.data(idx, FeedModel::MediaRole).toList().size() == 1,
              "post media list");
        post.authorProfileKnown = true;
        post.authorInContacts = true;
        f.setPosts({post});
        CHECK(f.data(f.index(0, 0), FeedModel::AuthorProfileKnownRole).toBool() &&
              f.data(f.index(0, 0), FeedModel::AuthorInContactsRole).toBool(),
              "post author profile/contact relation roles");
        CHECK(f.data(idx, FeedModel::MediaRole).toList().at(0).toMap()
                  .value(QStringLiteral("kind")).toString() == QStringLiteral("image"),
              "post media kind");

        /* In-place update keeps delegates stable when only progress changes. */
        FeedPost updated = post;
        QVariantMap media2 = media;
        media2.insert(QStringLiteral("progress"), 0.5);
        updated.media = {media2};
        f.setPosts({updated});
        CHECK(f.count() == 1, "post count stable on update");
        CHECK(f.data(f.index(0, 0), FeedModel::MediaRole).toList().at(0).toMap()
                  .value(QStringLiteral("progress")).toDouble() == 0.5,
              "post media progress updated");

        FeedPost selfPost;
        selfPost.id = QStringLiteral("post-2");
        selfPost.descriptorInfohash = QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
        selfPost.authorPk = QString(64, QLatin1Char('b'));
        selfPost.authorName = QStringLiteral("You");
        selfPost.self = true;
        selfPost.timestamp = 1797560000;
        selfPost.text = QStringLiteral("Hello world");
        f.setPosts({selfPost, updated});
        CHECK(f.count() == 2, "new post list");
        CHECK(f.data(f.index(0, 0), FeedModel::SelfRole).toBool(), "self post flag");
        CHECK(f.data(f.index(0, 0), FeedModel::IdRole).toString() == QStringLiteral("post-2"),
              "new post ordered first");
    }

    /* ConversationModel: outgoing and incoming messages. */
    {
        ConversationModel conv;
        ChatMessage m1;
        m1.text = QStringLiteral("Hi");
        m1.timestamp = QStringLiteral("10:00");
        m1.outgoing = false;
        ChatMessage m2;
        m2.text = QStringLiteral("Hello");
        m2.timestamp = QStringLiteral("10:01");
        m2.outgoing = true;
        m2.status = QStringLiteral("sent");
        QVariantMap embedded;
        embedded.insert(QStringLiteral("infohash"), QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
        embedded.insert(QStringLiteral("name"), QStringLiteral("clip.mp4"));
        embedded.insert(QStringLiteral("kind"), QStringLiteral("video"));
        embedded.insert(QStringLiteral("available"), true);
        m2.media.append(embedded);
        CHECK(conv.setMessages({m1, m2}), "conversation changed on first set");
        CHECK(conv.count() == 2, "conversation messages");
        CHECK(conv.data(conv.index(0, 0), ConversationModel::TextRole).toString()
                  == QStringLiteral("Hi"),
              "incoming text");
        CHECK(!conv.data(conv.index(0, 0), ConversationModel::OutgoingRole).toBool(),
              "incoming flag");
        CHECK(conv.data(conv.index(1, 0), ConversationModel::OutgoingRole).toBool(),
              "outgoing flag");
        CHECK(conv.data(conv.index(1, 0), ConversationModel::TimestampRole).toString()
                  == QStringLiteral("10:01"),
              "message timestamp");
        CHECK(conv.data(conv.index(1, 0), ConversationModel::MediaRole).toList().size() == 1,
              "message embedded media");
        CHECK(conv.data(conv.index(1, 0), ConversationModel::StatusRole).toString()
                  == QStringLiteral("sent"),
              "outgoing delivery status role");
        CHECK(!conv.setMessages({m1, m2}), "unchanged conversation does not reset");
        CHECK(conv.setMessages({}), "conversation changed on clear");
        CHECK(conv.count() == 0, "conversation reset");
    }

    if (g_failures > 0) {
        std::fprintf(stderr, "test_peeria_models: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("test_peeria_models: all checks passed\n");
    return 0;
}
