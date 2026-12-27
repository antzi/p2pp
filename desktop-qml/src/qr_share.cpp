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

static QString fitPostText(const QFont &font, const QString &text,
                           int maxWidth, int maxHeight)
{
    QFontMetrics fm(font);
    const QString clean = text.trimmed();
    if (clean.isEmpty())
        return QString();
    if (fm.boundingRect(QRect(0, 0, maxWidth, 100000),
                        Qt::TextWordWrap, clean).height() <= maxHeight)
        return clean;
    QString out = clean;
    while (!out.isEmpty()) {
        out.chop(1);
        const QString candidate = out.trimmed() + QStringLiteral("…");
        if (fm.boundingRect(QRect(0, 0, maxWidth, 100000),
                            Qt::TextWordWrap, candidate).height() <= maxHeight)
            return candidate;
    }
    return QString();
}

static QImage coverImage(const QImage &source, int width, int height)
{
    if (source.isNull() || width <= 0 || height <= 0)
        return QImage();
    const QImage scaled = source.scaled(width, height, Qt::KeepAspectRatioByExpanding,
                                        Qt::SmoothTransformation);
    const int x = (scaled.width() - width) / 2;
    const int y = (scaled.height() - height) / 2;
    return scaled.copy(qMax(0, x), qMax(0, y), width, height);
}

QImage renderPostCard(const QString &authorName,
                      const QString &authorPkHex,
                      const QString &postText,
                      const QString &timestampText,
                      const QString &postUri,
                      const QString &downloadUrl,
                      const QImage &previewImage)
{
    const int W = 1080;
    const int H = 1350;
    const QString cleanPk = authorPkHex.trimmed().toLower();
    if (postUri.trimmed().isEmpty())
        return QImage();

    QImage card(W, H, QImage::Format_ARGB32);
    QPainter p(&card);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    QLinearGradient gradient(0, 0, 0, H);
    gradient.setColorAt(0.0, QColor("#0D1117"));
    gradient.setColorAt(0.35, QColor("#101C22"));
    gradient.setColorAt(1.0, QColor("#0B1116"));
    p.fillRect(0, 0, W, H, gradient);
    QRadialGradient glowTop(W - 40, 60, 520);
    glowTop.setColorAt(0.0, QColor(45, 212, 191, 46));
    glowTop.setColorAt(1.0, QColor(45, 212, 191, 0));
    p.fillRect(0, 0, W, 700, glowTop);

    const QColor text("#E6EDF3");
    const QColor muted("#8B98A9");
    const QColor accent("#2DD4BF");

    QFont brandFont = p.font();
    brandFont.setPixelSize(32);
    brandFont.setWeight(QFont::Bold);
    brandFont.setLetterSpacing(QFont::AbsoluteSpacing, 3.0);
    p.setFont(brandFont);
    p.setPen(accent);
    p.drawText(QRectF(150, 56, 400, 50), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("PEERIA"));
    const QPointF logoCenter(104, 82);
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawEllipse(logoCenter, 26, 26);
    p.setBrush(QColor("#06201E"));
    p.drawEllipse(logoCenter, 8, 8);
    p.setPen(QPen(QColor("#06201E"), 5, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(104, 53), QPointF(104, 63));
    p.drawLine(QPointF(104, 101), QPointF(104, 111));
    p.drawLine(QPointF(75, 82), QPointF(85, 82));
    p.drawLine(QPointF(123, 82), QPointF(133, 82));

    QFont badgeFont = p.font();
    badgeFont.setPixelSize(22);
    badgeFont.setWeight(QFont::DemiBold);
    badgeFont.setLetterSpacing(QFont::AbsoluteSpacing, 1.0);
    p.setFont(badgeFont);
    p.setPen(accent);
    p.drawText(QRectF(780, 64, 220, 36), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("SHARED POST"));

    const QString name = authorName.trimmed().isEmpty()
        ? (cleanPk.isEmpty() ? QStringLiteral("Peeria user")
                             : cleanPk.left(12) + QStringLiteral("…"))
        : authorName.trimmed();
    QFont nameFont = p.font();
    int nameSize = 58;
    nameFont.setPixelSize(nameSize);
    nameFont.setWeight(QFont::Bold);
    p.setFont(nameFont);
    while (nameSize > 34 &&
           QFontMetrics(nameFont).horizontalAdvance(name) > 920) {
        nameSize -= 4;
        nameFont.setPixelSize(nameSize);
        p.setFont(nameFont);
    }
    p.setPen(text);
    p.drawText(QRectF(80, 156, 920, nameSize + 30),
               Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetrics(nameFont).elidedText(name, Qt::ElideRight, 920));
    QFont subFont = p.font();
    subFont.setPixelSize(24);
    subFont.setWeight(QFont::Normal);
    p.setFont(subFont);
    p.setPen(muted);
    QString sub = cleanPk.isEmpty() ? QString() : cleanPk.left(16) + QStringLiteral("…");
    if (!timestampText.trimmed().isEmpty()) {
        if (!sub.isEmpty()) sub += QStringLiteral(" · ");
        sub += timestampText.trimmed();
    }
    if (!sub.isEmpty())
        p.drawText(QRectF(82, 226, 920, 34), Qt::AlignLeft | Qt::AlignVCenter, sub);

    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawRoundedRect(QRectF(82, 278, 118, 8), 4, 4);

    const bool hasPreview = !previewImage.isNull();
    QFont bodyFont = p.font();
    bodyFont.setPixelSize(38);
    bodyFont.setWeight(QFont::Normal);
    p.setFont(bodyFont);
    p.setPen(text);
    const int textTop = 316;
    const int previewHeight = hasPreview ? 310 : 0;
    const int textMaxHeight = hasPreview ? 238 : 520;
    const QString fitted = fitPostText(bodyFont, postText, 920, textMaxHeight);
    if (!fitted.isEmpty()) {
        p.drawText(QRectF(80, textTop, 920, textMaxHeight),
                   Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, fitted);
    } else {
        p.setPen(muted);
        p.drawText(QRectF(80, textTop, 920, 100),
                   Qt::AlignLeft | Qt::AlignTop,
                   QStringLiteral("Open this post in Peeria to view its content."));
    }

    int previewTop = textTop + textMaxHeight + 24;
    if (hasPreview) {
        const QRect previewRect(80, previewTop, 920, previewHeight);
        QPainterPath clip;
        clip.addRoundedRect(previewRect, 24, 24);
        p.save();
        p.setClipPath(clip);
        p.drawImage(previewRect, coverImage(previewImage, previewRect.width(),
                                            previewRect.height()));
        p.restore();
        p.setPen(QPen(QColor(255, 255, 255, 28), 2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(previewRect, 24, 24);
        previewTop += previewHeight;
    }

    const int footerTop = 1000;
    p.setPen(QPen(QColor(255, 255, 255, 22), 1));
    p.drawLine(QPointF(80, footerTop - 20), QPointF(1000, footerTop - 20));

    const QRectF qrPanel(800, footerTop, 200, 200);
    QPainterPath qrPath;
    qrPath.addRoundedRect(qrPanel, 22, 22);
    p.fillPath(qrPath, QColor("#FFFFFF"));
    drawQrModules(p, QRectF(816, footerTop + 16, 168, 168),
                  postUri.trimmed(), true, QColor("#0D1117"), QColor("#FFFFFF"));

    QFont footLabel = p.font();
    footLabel.setPixelSize(22);
    footLabel.setWeight(QFont::DemiBold);
    p.setFont(footLabel);
    p.setPen(muted);
    p.drawText(QRectF(80, footerTop, 690, 30),
               Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("OPEN IN PEERIA"));
    QFont footSmall = p.font();
    footSmall.setPixelSize(23);
    footSmall.setWeight(QFont::Normal);
    p.setFont(footSmall);
    p.setPen(text);
    p.drawText(QRectF(80, footerTop + 38, 690, 76),
               Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
               QStringLiteral("Scan with the Peeria app or use the post link in shared text."));
    p.setPen(muted);
    p.drawText(QRectF(80, footerTop + 128, 690, 30),
               Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("DOWNLOAD PEERIA"));
    p.setPen(accent);
    p.drawText(QRectF(80, footerTop + 162, 690, 38),
               Qt::AlignLeft | Qt::AlignVCenter,
               downloadUrl.trimmed().isEmpty()
                   ? QStringLiteral("https://peeria.social/download")
                   : downloadUrl.trimmed());

    QFont footNote = p.font();
    footNote.setPixelSize(20);
    p.setFont(footNote);
    p.setPen(QColor("#526171"));
    p.drawText(QRectF(60, 1260, 960, 34),
               Qt::AlignHCenter | Qt::AlignVCenter,
               QStringLiteral("Shared preview · No account required · peer-to-peer"));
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
