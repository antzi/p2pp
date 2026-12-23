#ifndef PEERIA_QR_SHARE_H
#define PEERIA_QR_SHARE_H

#include <QColor>
#include <QImage>
#include <QString>

namespace peeria_share {

/* Render a QR code for `text` as a square QImage with a quiet zone. */
QImage renderQr(const QString &text,
                int pixelSize,
                const QColor &foreground = QColor("#0D1117"),
                const QColor &background = QColor("#FFFFFF"),
                int quietZoneModules = 4,
                bool highErrorCorrection = false);

QString imageToDataUrl(const QImage &image, const char *format = "PNG");

/* Build the 1080x1350 PNG contact card used by desktop/Android. */
QImage renderContactCard(const QString &displayName,
                         const QString &identityPkHex);

bool saveQrSharePng(const QImage &image, const QString &path);

} // namespace peeria_share

#endif
