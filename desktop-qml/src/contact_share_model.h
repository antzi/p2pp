#ifndef PEERIA_CONTACT_SHARE_MODEL_H
#define PEERIA_CONTACT_SHARE_MODEL_H

#include <QAbstractListModel>
#include <QHash>
#include <QString>
#include <QVector>

struct ContactShareEntry {
    QString id;
    QString sharerPk;
    QString sharerName;
    QString subjectPk;
    QString subjectName;
    QString profileName;
    QString profileEntryId;
    QString note;
    QString via;
    qint64 timestamp = 0;
    bool self = false;
    bool fromContact = false;
    bool trusted = false;
    bool subjectIsContact = false;
    bool subjectForkWarning = false;
    bool profileEntryKnown = false;
    bool deviceDirectoryKnown = false;
    int deviceCount = 0;
};

/* Contact profiles shared by contacts (catalog contact_share entries). */
class ContactShareModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles {
        IdRole = Qt::UserRole + 1,
        SharerPkRole,
        SharerNameRole,
        SubjectPkRole,
        SubjectNameRole,
        ProfileNameRole,
        ProfileEntryIdRole,
        NoteRole,
        ViaRole,
        TimestampRole,
        SelfRole,
        FromContactRole,
        TrustedRole,
        SubjectIsContactRole,
        SubjectForkWarningRole,
        ProfileEntryKnownRole,
        DeviceDirectoryKnownRole,
        DeviceCountRole,
        InitialRole,
    };

    explicit ContactShareModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_entries.size(); }
    void setShares(const QVector<ContactShareEntry> &shares);
    bool hasSubject(const QString &pkHex) const;

signals:
    void countChanged();

private:
    QVector<ContactShareEntry> m_entries;
};

#endif
