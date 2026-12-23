#include "qr_share.h"

#include "qr_payload.h"

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSaveFile>
#include <cmath>

#include "qrcodegen.hpp"

namespace peeria_share {

QImage renderQr(const QString &text,
                int pixelSize,
                const QColor &foreground,
                const QColor &background,
                int quietZoneModules,
                bool highErrorCorrection)
{
    if (text.isEmpty() || pixelSize <= 0 || quietZoneModules < 0)
        return QImage();
    try {
        const QByteArray utf8 = text.toUtf8();
        const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(
            utf8.constData(),
            highErrorCorrection ? qrcodegen::QrCode::Ecc::QUARTILE
                                : qrcodegen::QrCode::Ecc::MEDIUM);
        const int modules = qr.getSize();
        const int totalModules = modules + quietZoneModules * 2;
        if (totalModules <= 0)
            return QImage();
        const int scale = qMax(1, pixelSize / totalModules);
        const int imageSize = totalModules * scale;
        QImage image(imageSize, imageSize, QImage::Format_ARGB32);
        image.fill(background);
        QPainter painter(&image);
        painter.setPen(Qt::NoPen);
        painter.setBrush(foreground);
        for (int y = 0; y < modules; ++y) {
            for (int x = 0; x < modules; ++x) {
                if (!qr.getModule(x, y))
                    continue;
                const int px = (x + quietZoneModules) * scale;
                const int py = (y + quietZoneModules) * scale;
                painter.drawRect(px, py, scale, scale);
            }
        }
        painter.end();
        return image;
    } catch (...) {
        return QImage();
    }
}

QString imageToDataUrl(const QImage &image, const char *format)
{
    if (image.isNull())
        return QString();
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) ||
        !image.save(&buffer, format))
        return QString();
    return QStringLiteral("data:image/") +
        QString::fromLatin1(format).toLower() +
        QStringLiteral(";base64,") + QString::fromLatin1(bytes.toBase64());
}

static void drawQrModules(QPainter &painter,
                          const QRectF &target,
                          const QString &text,
                          bool highErrorCorrection,
                          const QColor &fg,
                          const QColor &bg)
{
    const QImage qr = renderQr(text, qRound(target.height()), fg, bg, 4,
                               highErrorCorrection);
    if (qr.isNull())
        return;
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    const QPointF origin(target.center().x() - qr.width() / 2.0,
                         target.center().y() - qr.height() / 2.0);
    painter.drawImage(origin, qr);
    painter.restore();
}

static QString groupedIdentityId(const QString &pk)
{
    QString out;
    const QString clean = pk.trimmed().toLower();
    for (int i = 0; i < clean.size(); i += 4) {
        if (!out.isEmpty())
            out += QLatin1Char(' ');
        out += clean.mid(i, 4);
    }
    return out;
}

QImage renderContactCard(const QString &displayName,
                         const QString &identityPkHex)
{
    const int W = 1080;
    const int H = 1350;
    const QString cleanPk = identityPkHex.trimmed().toLower();
    if (cleanPk.size() != 64)
        return QImage();

    QImage card(W, H, QImage::Format_ARGB32);
    QPainter p(&card);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    QLinearGradient gradient(0, 0, 0, H);
    gradient.setColorAt(0.0, QColor("#0D1117"));
    gradient.setColorAt(0.35, QColor("#101C22"));
    gradient.setColorAt(1.0, QColor("#0B1116"));
    p.fillRect(0, 0, W, H, gradient);

    /* Soft decorative corner glows. */
    QRadialGradient glowTop(W - 40, 60, 520);
    glowTop.setColorAt(0.0, QColor(45, 212, 191, 46));
    glowTop.setColorAt(1.0, QColor(45, 212, 191, 0));
    p.fillRect(0, 0, W, 700, glowTop);
    QRadialGradient glowBottom(40, H - 40, 560);
    glowBottom.setColorAt(0.0, QColor(88, 166, 255, 24));
    glowBottom.setColorAt(1.0, QColor(88, 166, 255, 0));
    p.fillRect(0, H - 700, W, 700, glowBottom);

    const QColor text("#E6EDF3");
    const QColor muted("#8B98A9");
    const QColor accent("#2DD4BF");

    /* Brand mark. */
    QFont brandFont = p.font();
    brandFont.setPixelSize(34);
    brandFont.setWeight(QFont::Bold);
    brandFont.setLetterSpacing(QFont::AbsoluteSpacing, 3.0);
    p.setFont(brandFont);
    p.setPen(accent);
    p.drawText(QRectF(150, 66, 400, 50), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("PEERIA"));

    const QPointF logoCenter(104, 92);
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawEllipse(logoCenter, 27, 27);
    p.setBrush(QColor("#06201E"));
    p.drawEllipse(logoCenter, 8, 8);
    p.setPen(QPen(QColor("#06201E"), 5, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(104, 62), QPointF(104, 72));
    p.drawLine(QPointF(104, 112), QPointF(104, 122));
    p.drawLine(QPointF(74, 92), QPointF(84, 92));
    p.drawLine(QPointF(124, 92), QPointF(134, 92));

    /* Display name. */
    const QString name = displayName.trimmed().isEmpty()
        ? QStringLiteral("Peeria user") : displayName.trimmed();
    QFont nameFont = p.font();
    int nameSize = 68;
    nameFont.setPixelSize(nameSize);
    nameFont.setWeight(QFont::Bold);
    p.setFont(nameFont);
    while (nameSize > 38 &&
           QFontMetrics(nameFont).horizontalAdvance(name) > 900) {
        nameSize -= 4;
        nameFont.setPixelSize(nameSize);
        p.setFont(nameFont);
    }
    QFontMetrics nameMetrics(nameFont);
    const QString shownName = nameMetrics.elidedText(name, Qt::ElideRight, 900);
    p.setPen(text);
    p.drawText(QRectF(90, 170, 900, nameSize + 30),
               Qt::AlignLeft | Qt::AlignVCenter, shownName);

    QFont subFont = p.font();
    subFont.setPixelSize(27);
    subFont.setWeight(QFont::Normal);
    p.setFont(subFont);
    p.setPen(muted);
    p.drawText(QRectF(92, 255, 900, 40), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("Contact card · Scan to connect on Peeria"));

    /* Thick card-style separator. */
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawRoundedRect(QRectF(92, 312, 118, 8), 4, 4);

    /* QR panel. */
    const QRectF panel(180, 350, 720, 720);
    QPainterPath panelPath;
    panelPath.addRoundedRect(panel, 44, 44);
    p.fillPath(panelPath, QColor("#FFFFFF"));
    drawQrModules(p, QRectF(222, 392, 636, 636),
                  QString::fromStdString(peeria::qr::makeContactUri(
                      cleanPk.toStdString())),
                  true, QColor("#0D1117"), QColor("#FFFFFF"));

    /* Identity ID in readable groups. */
    QFont labelFont = p.font();
    labelFont.setPixelSize(24);
    labelFont.setWeight(QFont::DemiBold);
    labelFont.setLetterSpacing(QFont::AbsoluteSpacing, 2.0);
    p.setFont(labelFont);
    p.setPen(muted);
    p.drawText(QRectF(90, 1090, 900, 34),
               Qt::AlignHCenter | Qt::AlignVCenter,
               QStringLiteral("IDENTITY ID"));

    QFont idFont(QStringLiteral("monospace"));
    idFont.setStyleHint(QFont::Monospace);
    idFont.setPixelSize(25);
    idFont.setWeight(QFont::Medium);
    p.setFont(idFont);
    const QString grouped = groupedIdentityId(cleanPk);
    const QStringList words = grouped.split(QLatin1Char(' '));
    QString line1 = words.mid(0, 8).join(QLatin1Char(' '));
    QString line2 = words.mid(8, 8).join(QLatin1Char(' '));
    p.setPen(text);
    p.drawText(QRectF(60, 1128, 960, 34),
               Qt::AlignHCenter | Qt::AlignVCenter, line1);
    p.drawText(QRectF(60, 1164, 960, 34),
               Qt::AlignHCenter | Qt::AlignVCenter, line2);

    p.setFont(subFont);
    p.setPen(muted);
    p.drawText(QRectF(70, 1244, 940, 40),
               Qt::AlignHCenter | Qt::AlignVCenter,
               QStringLiteral("Open Peeria and scan this code to add my contact"));

    /* Subtle footer mark. */
    QFont footFont = p.font();
    footFont.setPixelSize(20);
    p.setFont(footFont);
    p.setPen(QColor("#526171"));
    p.drawText(QRectF(60, 1294, 960, 30),
               Qt::AlignHCenter | Qt::AlignVCenter,
               QStringLiteral("No account · peer-to-peer"));

    p.end();
    return card;
}

bool saveQrSharePng(const QImage &image, const QString &path)
{
    if (image.isNull() || path.isEmpty())
        return false;
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    if (!image.save(&file, "PNG"))
        return false;
    return file.commit();
}

} // namespace peeria_share
