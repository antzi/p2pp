#ifndef PEERIA_THEME_H
#define PEERIA_THEME_H

#include <QObject>
#include <QColor>

/* Dark-first design tokens exposed to QML as the `theme` context property. */
class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QColor bg READ bg CONSTANT)
    Q_PROPERTY(QColor surface READ surface CONSTANT)
    Q_PROPERTY(QColor surfaceAlt READ surfaceAlt CONSTANT)
    Q_PROPERTY(QColor surfaceHover READ surfaceHover CONSTANT)
    Q_PROPERTY(QColor border READ border CONSTANT)
    Q_PROPERTY(QColor text READ text CONSTANT)
    Q_PROPERTY(QColor textMuted READ textMuted CONSTANT)
    Q_PROPERTY(QColor accent READ accent CONSTANT)
    Q_PROPERTY(QColor accentHover READ accentHover CONSTANT)
    Q_PROPERTY(QColor accentSoft READ accentSoft CONSTANT)
    Q_PROPERTY(QColor onAccent READ onAccent CONSTANT)
    Q_PROPERTY(QColor green READ green CONSTANT)
    Q_PROPERTY(QColor blue READ blue CONSTANT)
    Q_PROPERTY(QColor amber READ amber CONSTANT)
    Q_PROPERTY(QColor red READ red CONSTANT)
    Q_PROPERTY(int radiusSmall READ radiusSmall CONSTANT)
    Q_PROPERTY(int radiusMedium READ radiusMedium CONSTANT)
    Q_PROPERTY(int radiusLarge READ radiusLarge CONSTANT)

public:
    explicit Theme(QObject *parent = nullptr) : QObject(parent) {}

    QColor bg() const { return QColor("#0D1117"); }
    QColor surface() const { return QColor("#151B23"); }
    QColor surfaceAlt() const { return QColor("#1C2430"); }
    QColor surfaceHover() const { return QColor("#202A38"); }
    QColor border() const { return QColor("#273140"); }
    QColor text() const { return QColor("#E6EDF3"); }
    QColor textMuted() const { return QColor("#8B98A9"); }
    QColor accent() const { return QColor("#2DD4BF"); }
    QColor accentHover() const { return QColor("#5EEAD4"); }
    QColor accentSoft() const { return QColor("#123A38"); }
    QColor onAccent() const { return QColor("#06201E"); }
    QColor green() const { return QColor("#3FB950"); }
    QColor blue() const { return QColor("#58A6FF"); }
    QColor amber() const { return QColor("#D29922"); }
    QColor red() const { return QColor("#F85149"); }

    int radiusSmall() const { return 6; }
    int radiusMedium() const { return 10; }
    int radiusLarge() const { return 14; }
};

#endif
