#include "feed_model.h"

FeedModel::FeedModel(QObject *parent) : QAbstractListModel(parent) {}

int FeedModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return m_posts.size();
}

bool FeedModel::samePost(const FeedPost &a, const FeedPost &b)
{
    return a.id == b.id &&
           a.descriptorInfohash == b.descriptorInfohash &&
           a.authorPk == b.authorPk &&
           a.authorName == b.authorName &&
           a.self == b.self &&
           a.timestamp == b.timestamp &&
           a.text == b.text &&
           a.title == b.title &&
           a.repostOf == b.repostOf &&
           a.repostInfohash == b.repostInfohash &&
           a.media == b.media &&
           a.embedded == b.embedded &&
           a.stats == b.stats;
}

QVariant FeedModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_posts.size())
        return QVariant();
    const FeedPost &p = m_posts.at(index.row());
    switch (role) {
    case IdRole: return p.id;
    case InfohashRole: return p.descriptorInfohash;
    case AuthorPkRole: return p.authorPk;
    case AuthorNameRole: return p.authorName;
    case SelfRole: return p.self;
    case TimestampRole: return QVariant::fromValue<qlonglong>(p.timestamp);
    case TextRole: return p.text;
    case TitleRole: return p.title;
    case MediaRole: return p.media;
    case RepostOfRole: return p.repostOf;
    case RepostInfohashRole: return p.repostInfohash;
    case EmbeddedRole: return p.embedded;
    case StatsRole: return p.stats;
    default: return QVariant();
    }
}

QHash<int, QByteArray> FeedModel::roleNames() const
{
    return {
        {IdRole, "postId"},
        {InfohashRole, "infohash"},
        {AuthorPkRole, "authorPk"},
        {AuthorNameRole, "authorName"},
        {SelfRole, "selfPost"},
        {TimestampRole, "timestamp"},
        {TextRole, "text"},
        {TitleRole, "title"},
        {MediaRole, "media"},
        {RepostOfRole, "repostOf"},
        {RepostInfohashRole, "repostInfohash"},
        {EmbeddedRole, "embedded"},
        {StatsRole, "stats"},
    };
}

void FeedModel::setPosts(const QVector<FeedPost> &posts)
{
    bool sameIds = posts.size() == m_posts.size();
    if (sameIds) {
        for (int i = 0; i < posts.size(); ++i) {
            if (m_posts[i].id != posts[i].id) {
                sameIds = false;
                break;
            }
        }
    }
    if (!sameIds) {
        beginResetModel();
        m_posts = posts;
        endResetModel();
        emit countChanged();
        return;
    }
    for (int i = 0; i < posts.size(); ++i) {
        if (!samePost(m_posts[i], posts[i])) {
            m_posts[i] = posts[i];
            const QModelIndex idx = index(i, 0);
            emit dataChanged(idx, idx);
        }
    }
}

void FeedModel::updatePostStats(const QString &postId, const QVariantMap &stats)
{
    for (int i = 0; i < m_posts.size(); ++i) {
        if (m_posts[i].id == postId) {
            if (m_posts[i].stats == stats)
                return;
            m_posts[i].stats = stats;
            const QModelIndex idx = index(i, 0);
            emit dataChanged(idx, idx, {StatsRole});
            return;
        }
    }
}
