#ifndef PEERIA_FEED_MODEL_H
#define PEERIA_FEED_MODEL_H

#include <QAbstractListModel>
#include <QHash>
#include <QVector>
#include <QVariantMap>

/* Media announced by contacts (the social Feed). */
class FeedModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles {
        InfohashRole = Qt::UserRole + 1,
        NameRole,
        SizeRole,
        SizeTextRole,
        SenderPkHexRole,
        SenderNameRole,
        SenderInitialRole,
        SenderShortRole,
        ExtensionRole,
    };

    explicit FeedModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_entries.size(); }

    void upsert(const QString &senderPkHex, const QString &infohash,
                const QString &name, quint64 size);
    void updateSenderNames(const QHash<QString, QString> &names);
    Q_INVOKABLE QVariantMap item(const QString &infohash) const;

signals:
    void countChanged();

private:
    struct Entry {
        QString infohash;
        QString name;
        quint64 size = 0;
        QString senderPkHex;
        QString senderName;
        QString extension;
    };

    int rowFor(const QString &infohash) const;
    static QString displaySender(const Entry &e);

    QVector<Entry> m_entries;
};

#endif
