/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "SolvfxWindowFrame.h"

#include <QApplication>
#include <QBoxLayout>
#include <QEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QWidget>
#include <QWindow>

#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/SolvfxTheme.h"
#include "Gui/SolvfxCursor.h"

NATRON_NAMESPACE_ENTER

static const int kBorder = 5;   // grab zone for resizing (logical px), also the contents margin

SolvfxWindowFrame*
SolvfxWindowFrame::install(QWidget* window,
                           QBoxLayout* layout)
{
    if (!window || !layout) {
        return 0;
    }

    return new SolvfxWindowFrame(window, layout);
}

SolvfxWindowFrame::SolvfxWindowFrame(QWidget* window,
                                     QBoxLayout* layout)
    : QObject(window)
    , _window(window)
    , _bar(0)
    , _title(0)
    , _cursorSet(false)
{
    const bool visible = window->isVisible();
    window->setWindowFlags( (window->windowFlags() & ~Qt::WindowType_Mask) | Qt::Tool | Qt::FramelessWindowHint );
    window->setObjectName( window->objectName().isEmpty() ? QString::fromUtf8("SolvfxFramedWindow") : window->objectName() );
    window->setAttribute(Qt::WA_StyledBackground, true);
    window->setMouseTracking(true);
    window->setStyleSheet( window->styleSheet() + SolvfxTheme::applyTokens( QString::fromUtf8(
        "QWidget#%1 { border: 1px solid #0e0e0e; }"
        "QWidget#SolvfxWindowTitle { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @header-top@, stop:1 @header-bottom@);"
        "  border-bottom: 1px solid @header-line@; }"
        "QWidget#SolvfxWindowTitle QLabel { color: @section-text@; font-weight: bold; background: transparent; }"
        "QWidget#SolvfxWindowTitle QPushButton { background: transparent; border: none; color: @label-text@; padding: 0px; }"
        "QWidget#SolvfxWindowTitle QPushButton:hover { color: #ffffff; }" ).arg( window->objectName() ) ) );
    layout->setContentsMargins( TO_DPIX(kBorder), TO_DPIY(kBorder), TO_DPIX(kBorder), TO_DPIY(kBorder) );

    _bar = new QWidget(window);
    _bar->setObjectName( QString::fromUtf8("SolvfxWindowTitle") );
    _bar->setAttribute(Qt::WA_StyledBackground, true);
    _bar->setFixedHeight( TO_DPIY(24) );
    QHBoxLayout* tl = new QHBoxLayout(_bar);
    tl->setContentsMargins( TO_DPIX(8), 0, TO_DPIX(4), 0 );
    tl->setSpacing(0);
    tl->addSpacing( TO_DPIX(20) ); // balances the close button: the name is truly centred
    _title = new QLabel( window->windowTitle(), _bar );
    _title->setAlignment(Qt::AlignCenter);
    _title->setAttribute(Qt::WA_TransparentForMouseEvents, true); // the bar moves the window
    tl->addWidget(_title, 1);
    QPushButton* x = new QPushButton(QString::fromUtf8("✕"), _bar);
    x->setFixedSize( TO_DPIX(20), TO_DPIY(20) );
    x->setFocusPolicy(Qt::NoFocus);
    x->setCursor( SolvfxCursor::arrow() ); // buttons: the arrow
    QObject::connect( x, &QPushButton::clicked, window, &QWidget::close );
    _bar->setCursor( SolvfxCursor::hand() ); // the title bar moves the window: a hand (SOLVFX style, smaller)
    tl->addWidget(x);
    layout->insertWidget(0, _bar);

    window->installEventFilter(this);
    _bar->installEventFilter(this);
    // mouse moves over the contents too: the edge cursor must go away as soon as the mouse leaves the border
    // (moving from the border into a child sends no Leave to the window)
    qApp->installEventFilter(this);
    if (visible) {
        window->show();
    }
}

Qt::Edges
SolvfxWindowFrame::edgesAt(const QPoint& p) const
{
    Qt::Edges e;
    if ( _window->isMaximized() ) {
        return e;
    }
    const int b = TO_DPIX(kBorder), c = TO_DPIX(kBorder * 3);
    const int w = _window->width(), h = _window->height();
    const bool l = p.x() < b, r = p.x() >= w - b, t = p.y() < b, bt = p.y() >= h - b;
    // corners have a bigger grab zone
    if ( (l || t) && (p.x() < c) && (p.y() < c) ) { return Qt::LeftEdge | Qt::TopEdge; }
    if ( (r || t) && (p.x() >= w - c) && (p.y() < c) ) { return Qt::RightEdge | Qt::TopEdge; }
    if ( (l || bt) && (p.x() < c) && (p.y() >= h - c) ) { return Qt::LeftEdge | Qt::BottomEdge; }
    if ( (r || bt) && (p.x() >= w - c) && (p.y() >= h - c) ) { return Qt::RightEdge | Qt::BottomEdge; }
    if (l) { e |= Qt::LeftEdge; }
    if (r) { e |= Qt::RightEdge; }
    if (t) { e |= Qt::TopEdge; }
    if (bt) { e |= Qt::BottomEdge; }

    return e;
}

void
SolvfxWindowFrame::updateCursor(const QPoint& p)
{
    const Qt::Edges e = edgesAt(p);
    Qt::CursorShape shape = Qt::ArrowCursor;
    if ( (e == (Qt::LeftEdge | Qt::TopEdge)) || (e == (Qt::RightEdge | Qt::BottomEdge)) ) {
        shape = Qt::SizeFDiagCursor;
    } else if ( (e == (Qt::RightEdge | Qt::TopEdge)) || (e == (Qt::LeftEdge | Qt::BottomEdge)) ) {
        shape = Qt::SizeBDiagCursor;
    } else if ( e & (Qt::LeftEdge | Qt::RightEdge) ) {
        shape = Qt::SizeHorCursor;
    } else if ( e & (Qt::TopEdge | Qt::BottomEdge) ) {
        shape = Qt::SizeVerCursor;
    }
    if (shape != Qt::ArrowCursor) {
        _window->setCursor(shape);
        _cursorSet = true;
    } else if (_cursorSet) {
        _window->setCursor( SolvfxCursor::arrow() ); // back to the SOLVFX arrow
        _cursorSet = false;
    }
}

bool
SolvfxWindowFrame::eventFilter(QObject* o,
                               QEvent* e)
{
    if ( (o != _window) && (e->type() == QEvent::MouseMove) && _cursorSet ) {
        QWidget* w = qobject_cast<QWidget*>(o);
        if ( w && (w->window() == _window) ) {
            updateCursor( _window->mapFromGlobal( static_cast<QMouseEvent*>(e)->globalPos() ) );
        }

        return false;
    }
    if (o == _window) {
        switch ( e->type() ) {
        case QEvent::WindowTitleChange:
            if (_title) {
                _title->setText( _window->windowTitle() );
            }
            break;
        case QEvent::MouseMove:
            updateCursor( static_cast<QMouseEvent*>(e)->pos() );
            break;
        case QEvent::Resize:
        case QEvent::WindowActivate:
        case QEvent::Leave:
            if (_cursorSet) {
                _window->setCursor( SolvfxCursor::arrow() ); // back to the SOLVFX arrow
                _cursorSet = false;
            }
            break;
        case QEvent::MouseButtonPress: {
            QMouseEvent* me = static_cast<QMouseEvent*>(e);
            const Qt::Edges edges = edgesAt( me->pos() );
            if ( (me->button() == Qt::LeftButton) && edges && _window->windowHandle() ) {
                _window->windowHandle()->startSystemResize(edges);
                // the system shows its own cursor while resizing; do not keep ours afterwards
                _window->setCursor( SolvfxCursor::arrow() ); // back to the SOLVFX arrow
                _cursorSet = false;

                return true;
            }
            break;
        }
        default:
            break;
        }
    } else if (o == _bar) {
        if (e->type() == QEvent::MouseButtonPress) {
            QMouseEvent* me = static_cast<QMouseEvent*>(e);
            QWidget* child = _bar->childAt( me->pos() );
            if ( (me->button() == Qt::LeftButton) && !qobject_cast<QPushButton*>(child) && _window->windowHandle() ) {
                _window->windowHandle()->startSystemMove();

                return true;
            }
        } else if (e->type() == QEvent::MouseButtonDblClick) {
            return true; // no maximise on a tool window
        }
    }

    return QObject::eventFilter(o, e);
}

NATRON_NAMESPACE_EXIT
