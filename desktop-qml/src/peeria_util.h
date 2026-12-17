#ifndef PEERIA_UTIL_H
#define PEERIA_UTIL_H

#include <QString>
#include <QtGlobal>

inline QString peeriaFormatSize(quint64 bytes)
{
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double s = static_cast<double>(bytes);
    int u = 0;
    while (s >= 1024.0 && u < 4) {
        s /= 1024.0;
        ++u;
    }
    if (u == 0)
        return QString::number(bytes) + QStringLiteral(" B");
    return QString::number(s, 'f', 1) + QLatin1Char(' ') + QString::fromLatin1(units[u]);
}

inline QString peeriaExtension(const QString &name)
{
    int dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot < 0 || dot == name.size() - 1)
        return QString();
    QString ext = name.mid(dot + 1);
    if (ext.size() > 4)
        ext = ext.left(4);
    return ext.toUpper();
}

#endif
