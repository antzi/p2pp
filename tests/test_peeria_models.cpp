#include <QCoreApplication>
#include <QHash>
#include <QString>
#include <QVector>
#include <cstdio>

#include "torrent_model.h"
#include "contact_model.h"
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

        t.removeTorrent(ih1);
        CHECK(t.count() == 1, "torrent removed");
        CHECK(!t.contains(ih1), "removed torrent no longer contained");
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
    }

    /* FeedModel: announcements, sender names and metadata. */
    {
        FeedModel f;
        const QString sender = QString(64, QLatin1Char('a'));
        const QString ih = QStringLiteral("0123456789ABCDEF0123456789abcdef01234567");
        f.upsert(sender, ih, QStringLiteral("Photo.JPG"), 4200000);
        CHECK(f.count() == 1, "feed item added");
        const QModelIndex idx = f.index(0, 0);
        CHECK(f.data(idx, FeedModel::ExtensionRole).toString() == QStringLiteral("JPG"),
              "extension extracted");
        CHECK(f.data(idx, FeedModel::SizeTextRole).toString() == QStringLiteral("4.0 MiB"),
              "size formatted");
        CHECK(f.data(idx, FeedModel::SenderNameRole).toString() == QStringLiteral("aaaaaaaa"),
              "sender falls back to short key");

        QHash<QString, QString> names;
        names.insert(sender, QStringLiteral("Alice"));
        f.updateSenderNames(names);
        CHECK(f.data(idx, FeedModel::SenderNameRole).toString() == QStringLiteral("Alice"),
              "sender name resolved");
        CHECK(f.data(idx, FeedModel::SenderInitialRole).toString() == QStringLiteral("A"),
              "sender initial");

        const QVariantMap item = f.item(ih.toLower());
        CHECK(item.value(QStringLiteral("name")).toString() == QStringLiteral("Photo.JPG"),
              "feed item lookup");
        CHECK(item.value(QStringLiteral("senderName")).toString() == QStringLiteral("Alice"),
              "feed item sender name");

        f.upsert(sender, ih, QStringLiteral("Photo.JPG"), 4200000);
        CHECK(f.count() == 1, "feed upsert deduplicates by infohash");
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
        conv.setMessages({m1, m2});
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
        conv.setMessages({});
        CHECK(conv.count() == 0, "conversation reset");
    }

    if (g_failures > 0) {
        std::fprintf(stderr, "test_peeria_models: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("test_peeria_models: all checks passed\n");
    return 0;
}
