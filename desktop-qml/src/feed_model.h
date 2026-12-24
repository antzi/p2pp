#ifndef PEERIA_FEED_MODEL_H
#define PEERIA_FEED_MODEL_H

#include <QAbstractListModel>
#include <QVariantList>
#include <QVector>
#include <QString>

/* One feed post: text and/or media shared by a contact (or by us). */
struct FeedPost {
    QString id;
    QString descriptorInfohash;
    QString authorPk;
    QString authorName;
    bool self = false;
    bool authorProfileKnown = false;
    bool authorInContacts = false;
    qint64 timestamp = 0;
    QString text;
    QString title;
    QString repostOf;
    QString repostInfohash;
    QVariantList media;    /* maps: infohash,name,mime,kind,size,available,progress,fileUrl,textPreview */
    QVariantList embedded; /* maps: id,infohash,authorPk,authorName,timestamp,text,media */
    QVariantList links;    /* maps: url + link preview fields */
    QVariantList comments; /* maps: id,parentId,authorPk,authorName,self,timestamp,text,media */
    QVariantMap stats;     /* seen,reacted,reshares,reactions,myReaction,resharedByMe */
};

class FeedModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles {
        IdRole = Qt::UserRole + 1,
        InfohashRole,
        AuthorPkRole,
        AuthorNameRole,
        SelfRole,
        AuthorProfileKnownRole,
        AuthorInContactsRole,
        TimestampRole,
        TextRole,
        TitleRole,
        MediaRole,
        RepostOfRole,
        RepostInfohashRole,
        EmbeddedRole,
        StatsRole,
        LinksRole,
        CommentsRole,
    };

    explicit FeedModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_posts.size(); }
    const QVector<FeedPost> &posts() const { return m_posts; }

    void setPosts(const QVector<FeedPost> &posts);
    void updatePostStats(const QString &postId, const QVariantMap &stats);
    void updateLinkPreview(const QString &url, const QVariantMap &preview);

signals:
    void countChanged();

private:
    static bool samePost(const FeedPost &a, const FeedPost &b);
    QVector<FeedPost> m_posts;
};

#endif
