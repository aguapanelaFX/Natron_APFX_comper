/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

#ifndef SOLVFX_WRAPROWLAYOUT_H
#define SOLVFX_WRAPROWLAYOUT_H

// SOLVFX: a row layout for rows made only of checkboxes ("[ ] reverse  [ ] black clamp  [ ] white clamp").
// It is a QHBoxLayout (the panel code adds widgets to rows as QHBoxLayout), but when the panel is too narrow the
// checkboxes continue on a second line instead of being cut or making the panel scroll. A checkbox and the text
// after it always stay together. Spacers (stretch) are ignored. Shared by the app and the preview tool.

#include <QHBoxLayout>
#include <QLabel>
#include <QWidget>

#include <algorithm>
#include <vector>

class SolvfxWrapRowLayout
    : public QHBoxLayout
{
public:
    explicit SolvfxWrapRowLayout(QWidget* parent = 0) : QHBoxLayout(parent) {}

    bool hasHeightForWidth() const override { return true; }

    int heightForWidth(int w) const override { return layoutUnits(QRect(0, 0, w, 0), true); }

    QSize minimumSize() const override
    {
        // the widest unit (a checkbox with its text), never the whole row
        int w = 0, h = 0;
        std::vector<Unit> u = units();
        for (std::size_t i = 0; i < u.size(); ++i) {
            w = std::max(w, u[i].w);
            h = std::max(h, u[i].h);
        }
        const QMargins m = contentsMargins();

        return QSize( w + m.left() + m.right(), h + m.top() + m.bottom() );
    }

    QSize sizeHint() const override
    {
        int w = 0, h = 0;
        std::vector<Unit> u = units();
        for (std::size_t i = 0; i < u.size(); ++i) {
            w += u[i].w + (i ? spacing() : 0);
            h = std::max(h, u[i].h);
        }
        const QMargins m = contentsMargins();

        return QSize( w + m.left() + m.right(), h + m.top() + m.bottom() );
    }

    Qt::Orientations expandingDirections() const override { return Qt::Orientations(); }

    void setGeometry(const QRect& r) override
    {
        QLayout::setGeometry(r);
        layoutUnits(r, false);
    }

private:
    struct Unit
    {
        std::vector<QLayoutItem*> items;
        int w = 0;
        int h = 0;
    };

    // a unit starts at every widget that is not a text label (a checkbox, a button); labels and small fixed
    // spacings stay with the widget before them
    std::vector<Unit> units() const
    {
        std::vector<Unit> ret;
        for (int i = 0; i < count(); ++i) {
            QLayoutItem* it = itemAt(i);
            if (!it) {
                continue;
            }
            QWidget* w = it->widget();
            if ( w && w->isHidden() ) {
                continue;
            }
            if ( it->spacerItem() && (it->spacerItem()->sizePolicy().horizontalPolicy() & QSizePolicy::ExpandFlag) ) {
                continue; // stretch
            }
            const bool startsUnit = w && !qobject_cast<QLabel*>(w);
            if ( ret.empty() || (startsUnit && !ret.back().items.empty()) ) {
                ret.push_back( Unit() );
            }
            Unit& u = ret.back();
            const QSize s = it->sizeHint();
            u.w += s.width() + ( u.items.empty() ? 0 : ( it->spacerItem() ? 0 : spacing() ) );
            u.h = std::max(u.h, s.height());
            u.items.push_back(it);
        }

        return ret;
    }

    int layoutUnits(const QRect& rect, bool testOnly) const
    {
        const QMargins m = contentsMargins();
        const QRect r = rect.adjusted( m.left(), m.top(), -m.right(), -m.bottom() );
        std::vector<Unit> u = units();
        int x = r.x(), y = r.y(), lineH = 0;
        const int gap = spacing() + 4;
        for (std::size_t i = 0; i < u.size(); ++i) {
            if ( (x > r.x()) && (x + u[i].w > r.right() + 1) ) {
                x = r.x();
                y += lineH + 2;
                lineH = 0;
            }
            if (!testOnly) {
                int ix = x;
                for (std::size_t j = 0; j < u[i].items.size(); ++j) {
                    QLayoutItem* it = u[i].items[j];
                    const QSize s = it->sizeHint();
                    if (j > 0 && !it->spacerItem() && !u[i].items[j - 1]->spacerItem()) {
                        ix += spacing();
                    }
                    it->setGeometry( QRect( QPoint( ix, y + (u[i].h - s.height()) / 2 ), s ) );
                    ix += s.width();
                }
            }
            x += u[i].w + gap;
            lineH = std::max(lineH, u[i].h);
        }

        return y + lineH - rect.y() + m.bottom();
    }
};

#endif // SOLVFX_WRAPROWLAYOUT_H
