/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork) <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX cursor: a dark arrow with a thin white outline, used everywhere instead of the
// system arrow and instead of the cross (node graph, curve editor, dope sheet...).
// Resize / text / hand cursors stay the system ones (they are hints).

#ifndef Gui_SolvfxCursor_h
#define Gui_SolvfxCursor_h

#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QObject>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QScreen>
#include <QWidget>

namespace SolvfxCursor {

// arrow pixmap: fill + outline colours
inline QCursor
makeArrow(const QColor& fill, const QColor& outline, qreal outlineWidth)
{
    const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.;
    const qreal s = 0.9;
    const int w = (int)( 18 * s ), h = (int)( 26 * s );
    QPixmap pm( (int)(w * dpr), (int)(h * dpr) );
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale(s, s);
    p.translate(0.6, 0.6);
    QPainterPath path;
    path.moveTo(1, 1);
    path.lineTo(1, 18.5);
    path.lineTo(5.2, 14.6);
    path.lineTo(8.1, 21.2);
    path.lineTo(10.9, 20);
    path.lineTo(8.1, 13.6);
    path.lineTo(13.8, 13.6);
    path.closeSubpath();
    QPen pen(outline, outlineWidth);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(fill);
    p.drawPath(path);
    p.end();

    return QCursor( pm, (int)(1.6 * s), (int)(1.6 * s) );
}

// white arrow with a thin black outline: viewer overlays (roto / tracker points)
inline QCursor
arrowWhite()
{
    static QCursor* c = 0;
    if (!c) {
        c = new QCursor( makeArrow( QColor(245, 245, 245), QColor(0, 0, 0), 0.9 ) );
    }

    return *c;
}

inline QCursor
arrow()
{
    static QCursor* c = 0;
    if (!c) {
        const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.;
        const qreal s = 0.9; // arrow ~17 px tall (logical; was 1.25, then 1.0)
        const int w = (int)( 18 * s ), h = (int)( 26 * s );
        QPixmap pm( (int)(w * dpr), (int)(h * dpr) );
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.scale(s, s);
        p.translate(0.6, 0.6);
        QPainterPath path;
        path.moveTo(1, 1);
        path.lineTo(1, 18.5);
        path.lineTo(5.2, 14.6);
        path.lineTo(8.1, 21.2);
        path.lineTo(10.9, 20);
        path.lineTo(8.1, 13.6);
        path.lineTo(13.8, 13.6);
        path.closeSubpath();
        QPen pen(QColor(255, 255, 255), 0.9);
        pen.setJoinStyle(Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush( QColor(0x1b, 0x1b, 0x1b) );
        p.drawPath(path);
        p.end();
        c = new QCursor( pm, (int)(1.6 * s), (int)(1.6 * s) );
    }

    return *c;
}

// open hand for title bars (move the window): drawn like the arrow (dark fill, white outline), ~20% smaller
// than the system hand
inline QCursor
hand()
{
    static QCursor* c = 0;
    if (!c) {
        const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.;
        const qreal s = 0.8;
        const int w = (int)( 22 * s ) + 2, h = (int)( 24 * s ) + 2;
        QPixmap pm( (int)(w * dpr), (int)(h * dpr) );
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.scale(s, s);
        p.translate(1., 1.);
        // four fingers (rounded bars) + palm + thumb, merged into one outline
        QPainterPath path;
        const QRectF parts[] = { QRectF(4.5, 2.5, 3.2, 11), QRectF(7.9, 0.8, 3.2, 12.5), QRectF(11.3, 1.6, 3.2, 11.5),
                                 QRectF(14.7, 3.6, 3.0, 10), QRectF(4.5, 9.5, 13.2, 11.5) };
        for (int i = 0; i < 5; ++i) {
            QPainterPath r;
            r.addRoundedRect(parts[i], i == 4 ? 4.5 : 1.6, i == 4 ? 4.5 : 1.6);
            path = path.united(r);
        }
        QPainterPath thumb;
        thumb.moveTo(5.5, 14.5);
        thumb.lineTo(1.6, 10.8);
        thumb.cubicTo(0.4, 9.7, 1.9, 7.9, 3.2, 9.0);
        thumb.lineTo(6.5, 11.8);
        thumb.closeSubpath();
        path = path.united(thumb).simplified();
        QPen pen(QColor(255, 255, 255), 0.9 / s);
        pen.setJoinStyle(Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush( QColor(0x1b, 0x1b, 0x1b) );
        p.drawPath(path);
        p.end();
        c = new QCursor( pm, (int)(11 * s), (int)(10 * s) );
    }

    return *c;
}

// Gives every window the SOLVFX arrow (children inherit it unless they set their own)
class WindowFilter
    : public QObject
{
public:
    explicit WindowFilter(QObject* parent) : QObject(parent) {}

protected:
    virtual bool eventFilter(QObject* o, QEvent* e) override
    {
        if ( e->type() == QEvent::Show ) {
            QWidget* w = qobject_cast<QWidget*>(o);
            if ( w && w->isWindow() && !w->testAttribute(Qt::WA_SetCursor) ) {
                w->setCursor( arrow() );
            }
        }

        return false;
    }
};

inline void
install()
{
    if (qApp) {
        qApp->installEventFilter( new WindowFilter(qApp) );
    }
}
} // namespace SolvfxCursor

#endif // Gui_SolvfxCursor_h
