/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

#ifndef SOLVFX_PAINT_H
#define SOLVFX_PAINT_H

// SOLVFX: painting of the self-drawn panel widgets in the "modern" look, shared by the app and the stand-alone
// preview tool (tools/panelpreview) so the preview draws exactly what the app draws. Plain Qt, no Natron code.

#include <QBrush>
#include <QColor>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QRectF>
#include <QString>

#include <algorithm>

#include "SolvfxThemeTokens.h"

namespace SolvfxPaint {

// background of a field in a given state: 0 none, 1 animated, 2 keyframe, 3 expression, 4 linked
inline QColor
stateFill(int animation,
          const QColor& normal)
{
    switch (animation) {
    case 1: return QColor(QString::fromUtf8(SolvfxTokens::kAnimBg));
    case 2: return QColor(QString::fromUtf8(SolvfxTokens::kKeyBg));
    case 3: return QColor(QString::fromUtf8(SolvfxTokens::kExprBg));
    case 4: return QColor(QString::fromUtf8(SolvfxTokens::kLinkBg));
    default: return normal;
    }
}

// drop-down: a flat field, 1 px dark border, small corners, a thin chevron on the right.
// Returns the rect left for the text.
inline QRectF
paintMenuField(QPainter& p,
               const QRectF& rect,
               int animation,
               bool focus,
               bool hovered,
               bool pressedOrDirty,
               double dpi)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    QBrush bg;
    if (pressedOrDirty) {
        bg = QColor( QString::fromUtf8(SolvfxTokens::kButtonPressed) );
    } else if (animation != 0) {
        bg = stateFill( animation, QColor() );
    } else {
        QLinearGradient g( rect.topLeft(), rect.bottomLeft() );
        g.setColorAt( 0., QColor( QString::fromUtf8(hovered ? SolvfxTokens::kMenuHover : SolvfxTokens::kMenuTop) ) );
        g.setColorAt( 1., QColor( QString::fromUtf8(SolvfxTokens::kMenuBottom) ) );
        bg = g;
    }
    QColor border( QString::fromUtf8(focus ? SolvfxTokens::kFocus : SolvfxTokens::kFieldBorder) );
    const QRectF r = rect.adjusted(0.5, 0.5, -0.5, -0.5);
    const double rad = SolvfxTokens::kFieldRadius * dpi;
    QPainterPath path;
    path.addRoundedRect(r, rad, rad);
    p.fillPath(path, bg);
    p.setPen( QPen(border, 1.) );
    p.drawPath(path);

    // chevron
    const double cw = 7. * dpi;            // chevron width
    const double ch = 3.5 * dpi;           // chevron height
    const double cx = r.right() - 6. * dpi - cw / 2.;
    const double cy = r.center().y();
    QColor arrow( QString::fromUtf8(animation == 2 ? SolvfxTokens::kKeyFg : SolvfxTokens::kText) );
    QPen ap(arrow, 1.4 * dpi);
    ap.setCapStyle(Qt::RoundCap);
    ap.setJoinStyle(Qt::RoundJoin);
    p.setPen(ap);
    QPainterPath chev;
    chev.moveTo(cx - cw / 2., cy - ch / 2.);
    chev.lineTo(cx, cy + ch / 2.);
    chev.lineTo(cx + cw / 2., cy - ch / 2.);
    p.drawPath(chev);
    p.restore();

    return QRectF( r.left() + SolvfxTokens::kFieldPadX * dpi + 1., r.top(),
                   r.width() - (SolvfxTokens::kFieldPadX * dpi + 1.) - (cw + 12. * dpi), r.height() );
}

// width a drop-down needs around its text
inline double
menuFieldExtraWidth(double dpi)
{
    return (SolvfxTokens::kFieldPadX + 1.) * dpi + 7. * dpi + 12. * dpi;
}

// checkbox: rounded square, channel tint when given (tint invalid = none), check mark when checked.
// animation: 0 none, 1 animated, 2 keyframe, 3 expression
inline void
paintCheckBox(QPainter& p,
              const QRectF& widgetRect,
              bool checked,
              int animation,
              QColor tint,
              bool readOnly,
              bool dirty,
              bool focus)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    const double side = std::min( widgetRect.width(), widgetRect.height() ) - 2.;
    const QRectF box( widgetRect.left() + (widgetRect.width() - side) / 2., widgetRect.top() + (widgetRect.height() - side) / 2., side, side );

    if ( tint.isValid() ) {
        const int h = tint.hsvHue();
        if ( (tint.hsvSaturation() < 40) || (h < 0) ) {
            tint = QColor(0x8c, 0x8c, 0x8c);            // alpha / neutral
        } else if ( (h < 30) || (h >= 330) ) {
            tint = QColor(0x86, 0x40, 0x3d);            // red
        } else if ( (h >= 75) && (h < 170) ) {
            tint = QColor(0x3f, 0x6e, 0x48);            // green
        } else if ( (h >= 190) && (h < 270) ) {
            tint = QColor(0x48, 0x59, 0x8b);            // blue
        } else {
            tint = QColor::fromHsv( h, std::min(tint.hsvSaturation(), 110), std::min(tint.value(), 140) );
        }
    }
    QColor onColor = tint.isValid() ? tint : QColor(0x91, 0x5f, 0x3f);
    QColor fill( QString::fromUtf8(SolvfxTokens::kFieldBg) );
    QColor border( QString::fromUtf8(SolvfxTokens::kFieldBorder) );
    if (animation == 1) {
        fill = QColor( QString::fromUtf8(SolvfxTokens::kAnimBg) );
        onColor = QColor( QString::fromUtf8(SolvfxTokens::kAccent) );
    } else if (animation == 2) {
        fill = QColor( QString::fromUtf8(SolvfxTokens::kKeyBg) );
        onColor = fill;
    } else if (animation == 3) {
        fill = QColor( QString::fromUtf8(SolvfxTokens::kExprBg) );
        onColor = QColor( QString::fromUtf8(SolvfxTokens::kExprFg) );
    }
    if (readOnly) {
        onColor = onColor.darker(160);
    }
    if (checked) {
        fill = onColor;
    }
    if (dirty) {
        fill = Qt::black;
    }
    p.setPen( QPen(border, 1.) );
    p.setBrush(fill);
    const double rad = std::max(1.5, side / 6.);
    p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), rad, rad);
    if (checked) {
        QPen check( QColor(0xe6, 0xe6, 0xe6) );
        check.setWidthF( std::max(1.5, side / 7.5) );
        check.setCapStyle(Qt::RoundCap);
        check.setJoinStyle(Qt::RoundJoin);
        p.setPen(check);
        p.setBrush(Qt::NoBrush);
        QPainterPath path;
        path.moveTo( box.left() + side * 0.24, box.top() + side * 0.52 );
        path.lineTo( box.left() + side * 0.43, box.top() + side * 0.70 );
        path.lineTo( box.left() + side * 0.77, box.top() + side * 0.31 );
        p.drawPath(path);
    }
    if (focus) {
        p.setPen( QPen(QColor( QString::fromUtf8(SolvfxTokens::kFocus) ), 1.) );
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(box.adjusted(-1., -1., 1., 1.), rad + 1., rad + 1.);
    }
    p.restore();
}
// group header arrow: a small filled triangle, right (folded) or down (unfolded)
inline void
paintDisclosure(QPainter& p,
                const QRectF& r,
                bool open,
                double dpi)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush( QColor( QString::fromUtf8(SolvfxTokens::kText) ) );
    const double s = 4.5 * dpi;
    const QPointF c = r.center();
    QPolygonF t;
    if (open) {
        t << QPointF(c.x() - s, c.y() - s * 0.55) << QPointF(c.x() + s, c.y() - s * 0.55) << QPointF(c.x(), c.y() + s * 0.65);
    } else {
        t << QPointF(c.x() - s * 0.55, c.y() - s) << QPointF(c.x() - s * 0.55, c.y() + s) << QPointF(c.x() + s * 0.65, c.y());
    }
    p.drawPolygon(t);
    p.restore();
}
} // namespace SolvfxPaint


#endif // SOLVFX_PAINT_H
