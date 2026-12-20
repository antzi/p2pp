#ifndef P2PP_CONTACT_ENTRY_H
#define P2PP_CONTACT_ENTRY_H

#include <QByteArray>
#include <QString>
#include <QMetaType>
#include <QVector>

struct ContactEntry {
    QByteArray pk;
    QString name;
    bool autoDownload = false;
};

Q_DECLARE_METATYPE(ContactEntry)
Q_DECLARE_METATYPE(QVector<ContactEntry>)

#endif
