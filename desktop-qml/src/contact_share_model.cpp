#include "contact_share_model.h"

ContactShareModel::ContactShareModel(QObject *parent) : QAbstractListModel(parent) {}

int ContactShareModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return m_entries.size();
}

QVariant ContactShareModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_entries.size())
        return QVariant();
    const ContactShareEntry &e = m_entries.at(index.row());
    switch (role) {
    case IdRole: return e.id;
    case SharerPkRole: return e.sharerPk;
    case SharerNameRole: return e.sharerName;
    case SubjectPkRole: return e.subjectPk;
    case SubjectNameRole: return e.subjectName;
    case ProfileNameRole: return e.profileName;
    case ProfileEntryIdRole: return e.profileEntryId;
    case NoteRole: return e.note;
    case ViaRole: return e.via;
    case TimestampRole: return e.timestamp;
    case SelfRole: return e.self;
    case FromContactRole: return e.fromContact;
    case TrustedRole: return e.trusted;
    case SubjectIsContactRole: return e.subjectIsContact;
    case SubjectForkWarningRole: return e.subjectForkWarning;
    case ProfileEntryKnownRole: return e.profileEntryKnown;
    case DeviceDirectoryKnownRole: return e.deviceDirectoryKnown;
    case DeviceCountRole: return e.deviceCount;
    case InitialRole: {
        const QString name = e.subjectName.trimmed().isEmpty()
            ? e.subjectPk.left(8) : e.subjectName.trimmed();
        return name.left(1).toUpper();
    }
    default: return QVariant();
    }
}

QHash<int, QByteArray> ContactShareModel::roleNames() const
{
    return {
        {IdRole, "shareId"},
        {SharerPkRole, "sharerPk"},
        {SharerNameRole, "sharerName"},
        {SubjectPkRole, "subjectPk"},
        {SubjectNameRole, "subjectName"},
        {ProfileNameRole, "profileName"},
        {ProfileEntryIdRole, "profileEntryId"},
        {NoteRole, "note"},
        {ViaRole, "via"},
        {TimestampRole, "timestamp"},
        {SelfRole, "isSelf"},
        {FromContactRole, "fromContact"},
        {TrustedRole, "trusted"},
        {SubjectIsContactRole, "subjectIsContact"},
        {SubjectForkWarningRole, "subjectForkWarning"},
        {ProfileEntryKnownRole, "profileEntryKnown"},
        {DeviceDirectoryKnownRole, "deviceDirectoryKnown"},
        {DeviceCountRole, "deviceCount"},
        {InitialRole, "initial"},
    };
}

void ContactShareModel::setShares(const QVector<ContactShareEntry> &shares)
{
    beginResetModel();
    m_entries = shares;
    endResetModel();
    emit countChanged();
}

bool ContactShareModel::hasSubject(const QString &pkHex) const
{
    const QString key = pkHex.trimmed().toLower();
    for (const ContactShareEntry &e : m_entries) {
        if (e.subjectPk == key)
            return true;
    }
    return false;
}
