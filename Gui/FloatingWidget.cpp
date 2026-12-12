/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "FloatingWidget.h"

#include <cassert>
#include <algorithm> // min, max
#include <stdexcept>

#include <QSize>
#include <QHBoxLayout>
#include <QApplication> // qApp

#include <QScreen>

#include <QScrollArea>
#include <QKeyEvent>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#endif
#include "Engine/Project.h"
#include "Gui/DockablePanel.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/Splitter.h"
#include "Gui/TabWidget.h"
#include "Gui/SolvfxTheme.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"

#include <QLabel>
#include <QPushButton>

NATRON_NAMESPACE_ENTER

FloatingWidget::FloatingWidget(Gui* gui,
                               QWidget* parent)
    : QWidget(parent, Qt::Tool) // use Qt::Tool instead of Qt::Window to get a minimal titlebar
    , SerializableWindow()
    , _embeddedWidget(0)
    , _scrollArea(0)
    , _layout(0)
    , _gui(gui)
{
    setAttribute(Qt::WA_DeleteOnClose, true);
    if (gui) {
        ProjectPtr project = gui->getApp()->getProject();
        QObject::connect( project.get(), SIGNAL(projectNameChanged(QString,bool)), this, SLOT(onProjectNameChanged(QString,bool)) );
        onProjectNameChanged(project->getProjectPath(), false);
    }
    _layout = new QVBoxLayout(this);
    _layout->setContentsMargins(0, 0, 0, 0);
    _scrollArea = new QScrollArea(this);
    _layout->addWidget(_scrollArea);
    _scrollArea->setWidgetResizable(true);
}

void
FloatingWidget::onProjectNameChanged(const QString& filePath,
                                     bool modified)
{
    if ( dynamic_cast<DockablePanel*>(_embeddedWidget) ) {
        // SOLVFX: floating properties panels keep the "Properties" title
        return;
    }
    // handles window title and appearance formatting
    // http://doc.qt.io/qt-4.8/qwidget.html#windowModified-prop
    setWindowModified(modified);
    // http://doc.qt.io/qt-4.8/qwidget.html#windowFilePath-prop
    setWindowFilePath(filePath);
}

static void
closeWidgetRecursively(QWidget* w)
{
    Splitter* isSplitter = dynamic_cast<Splitter*>(w);
    TabWidget* isTab = dynamic_cast<TabWidget*>(w);

    if (!isSplitter && !isTab) {
        return;
    }

    if (isTab) {
        isTab->closePane();
    } else {
        assert(isSplitter);
        for (int i = 0; i < isSplitter->count(); ++i) {
            closeWidgetRecursively( isSplitter->widget(i) );
        }
    }
}

FloatingWidget::~FloatingWidget()
{
    if (_embeddedWidget) {
        closeWidgetRecursively(_embeddedWidget);
    }
}

void
FloatingWidget::setWidget(QWidget* w)
{
    QSize widgetSize = w->size();

    assert(w);
    if (_embeddedWidget) {
        return;
    }
    _embeddedWidget = w;
    if ( dynamic_cast<DockablePanel*>(w) ) {
        // SOLVFX: floating properties panels are titled "Properties", like Nuke
        setWindowFilePath( QString() );
        setWindowModified(false);
        setWindowTitle( tr("Properties") );
#ifdef Q_OS_WIN
        // SOLVFX: rounded window corners (Windows 11 DWM; ignored on older Windows). Loaded at run time: no link change.
        {
            typedef HRESULT (WINAPI *DwmSetWindowAttributeFn)(HWND, DWORD, LPCVOID, DWORD);
            HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
            if (dwm) {
                DwmSetWindowAttributeFn fn = (DwmSetWindowAttributeFn)(void*)GetProcAddress(dwm, "DwmSetWindowAttribute");
                if (fn) {
                    const DWORD kCornerPreference = 33; // DWMWA_WINDOW_CORNER_PREFERENCE
                    const int kRound = 2; // DWMWCP_ROUND
                    fn( (HWND)winId(), kCornerPreference, &kRound, sizeof(kRound) );
                }
                FreeLibrary(dwm);
            }
        }
        // SOLVFX modern: our own title bar ("Properties" centred, close button); nativeEvent removes the
        // system caption but keeps the resizable frame
        if ( SolvfxTheme::modernPanels() && !_solvfxTitleBar ) {
            _solvfxTitleBar = new QWidget(this);
            _solvfxTitleBar->setObjectName( QString::fromUtf8("SolvfxFloatTitle") );
            _solvfxTitleBar->setAttribute(Qt::WA_StyledBackground, true);
            _solvfxTitleBar->setFixedHeight( TO_DPIY(26) );
            _solvfxTitleBar->setStyleSheet( SolvfxTheme::applyTokens( QString::fromUtf8(
                "QWidget#SolvfxFloatTitle { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @header-top@, stop:1 @header-bottom@);"
                "  border-bottom: 1px solid @header-line@; }"
                "QWidget#SolvfxFloatTitle QLabel { color: @section-text@; font-weight: bold; background: transparent; }"
                "QWidget#SolvfxFloatTitle QPushButton { background: transparent; border: none; color: @label-text@; padding: 0px; }"
                "QWidget#SolvfxFloatTitle QPushButton:hover { color: #ffffff; }" ) ) );
            QHBoxLayout* tl = new QHBoxLayout(_solvfxTitleBar);
            tl->setContentsMargins( TO_DPIX(8), 0, TO_DPIX(6), 0 );
            tl->setSpacing(0);
            tl->addSpacing( TO_DPIX(20) ); // balances the close button: the name is truly centred
            QLabel* title = new QLabel( windowTitle(), _solvfxTitleBar );
            title->setAlignment(Qt::AlignCenter);
            title->setAttribute(Qt::WA_TransparentForMouseEvents, true); // the bar drags the window
            tl->addWidget(title, 1);
            QPushButton* x = new QPushButton(QString::fromUtf8("\u2715"), _solvfxTitleBar);
            x->setObjectName( QString::fromUtf8("SolvfxFloatClose") );
            x->setFixedSize( TO_DPIX(20), TO_DPIY(20) );
            x->setFocusPolicy(Qt::NoFocus);
            QObject::connect( x, &QPushButton::clicked, this, &QWidget::close );
            tl->addWidget(x);
            _layout->insertWidget(0, _solvfxTitleBar);
            _solvfxCustomFrame = true;
            // apply the frame change (WM_NCCALCSIZE below)
            SetWindowPos( (HWND)winId(), 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED );
        }
#endif
    }
    _scrollArea->setWidget(w);
    w->setVisible(true);
    w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    QScreen* desktop = QGuiApplication::primaryScreen();
    assert(desktop != nullptr);
    QRect geom = desktop->availableGeometry();

    widgetSize.setWidth( std::min( widgetSize.width(), geom.width() ) );
    widgetSize.setHeight( std::min( widgetSize.height(), geom.height() ) );
    resize(widgetSize);
    show();
}

void
FloatingWidget::removeEmbeddedWidget()
{
    if (!_embeddedWidget) {
        return;
    }
    _scrollArea->takeWidget();
    _embeddedWidget = 0;
    // _embeddedWidget->setVisible(false);
    hide();
}

void
FloatingWidget::moveEvent(QMoveEvent* e)
{
    QWidget::moveEvent(e);
    QPoint p = pos();

    setMtSafePosition( p.x(), p.y() );
}

void
FloatingWidget::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);

    setMtSafeWindowSize( width(), height() );
}

void
FloatingWidget::closeEvent(QCloseEvent* e)
{
    Q_EMIT closed();

    closeWidgetRecursively(_embeddedWidget);
    removeEmbeddedWidget();
    _gui->unregisterFloatingWindow(this);
    QWidget::closeEvent(e);
}

void
FloatingWidget::keyPressEvent(QKeyEvent* e)
{
    // SOLVFX: Esc closes a floating properties panel, like in Nuke
    if ( (e->key() == Qt::Key_Escape) && (e->modifiers() == Qt::NoModifier) &&
         dynamic_cast<DockablePanel*>(_embeddedWidget) ) {
        e->accept();
        close();

        return;
    }
    QWidget::keyPressEvent(e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#ifdef Q_OS_WIN
bool
FloatingWidget::nativeEvent(const QByteArray& eventType,
                            void* message,
                            long* result)
{
    MSG* msg = static_cast<MSG*>(message);
    if ( msg && _solvfxCustomFrame ) {
        // SOLVFX modern: no system caption (our title bar replaces it), resizable from every edge
        if ( (msg->message == WM_NCCALCSIZE) && msg->wParam ) {
            *result = 0; // the client area covers the whole window

            return true;
        }
        if (msg->message == WM_NCHITTEST) {
            RECT r;
            GetWindowRect(msg->hwnd, &r);
            const int x = GET_X_LPARAM(msg->lParam), y = GET_Y_LPARAM(msg->lParam);
            const qreal dpr = devicePixelRatioF();
            const int edge = (int)(6 * dpr), corner = (int)(16 * dpr);
            const bool left = x < r.left + edge, right = x >= r.right - edge;
            const bool top = y < r.top + edge, bottom = y >= r.bottom - edge;
            const bool cl = x < r.left + corner, cr = x >= r.right - corner;
            const bool ct = y < r.top + corner, cb = y >= r.bottom - corner;
            if ( !isMaximized() ) {
                if ( (top && cl) || (left && ct) ) { *result = HTTOPLEFT; return true; }
                if ( (top && cr) || (right && ct) ) { *result = HTTOPRIGHT; return true; }
                if ( (bottom && cl) || (left && cb) ) { *result = HTBOTTOMLEFT; return true; }
                if ( (bottom && cr) || (right && cb) ) { *result = HTBOTTOMRIGHT; return true; }
                if (left) { *result = HTLEFT; return true; }
                if (right) { *result = HTRIGHT; return true; }
                if (top) { *result = HTTOP; return true; }
                if (bottom) { *result = HTBOTTOM; return true; }
            }
            // the title bar moves the window (except over its close button)
            if (_solvfxTitleBar) {
                const QPoint local = _solvfxTitleBar->mapFromGlobal( QPoint( (int)(x / dpr), (int)(y / dpr) ) );
                if ( _solvfxTitleBar->rect().contains(local) ) {
                    QWidget* child = _solvfxTitleBar->childAt(local);
                    if ( !child || !qobject_cast<QPushButton*>(child) ) {
                        *result = HTCAPTION;

                        return true;
                    }
                }
            }
            *result = HTCLIENT;

            return true;
        }
    }
    if ( msg && (msg->message == WM_NCHITTEST) && !isMaximized() ) {
        // let Windows answer first (title bar, its own thin borders)
        const LRESULT def = DefWindowProcW(msg->hwnd, msg->message, msg->wParam, msg->lParam);
        if (def != HTCLIENT) {
            *result = (long)def;

            return true;
        }
        RECT r;
        GetWindowRect(msg->hwnd, &r);
        const int x = GET_X_LPARAM(msg->lParam), y = GET_Y_LPARAM(msg->lParam);
        const qreal dpr = devicePixelRatioF();
        const int corner = (int)(18 * dpr), edge = (int)(6 * dpr);
        const bool left = x < r.left + corner, right = x >= r.right - corner;
        const bool bottom = y >= r.bottom - corner;
        if (bottom && right) {
            *result = HTBOTTOMRIGHT;

            return true;
        }
        if (bottom && left) {
            *result = HTBOTTOMLEFT;

            return true;
        }
        if (y >= r.bottom - edge) {
            *result = HTBOTTOM;

            return true;
        }
    }

    return QWidget::nativeEvent(eventType, message, result);
}
#endif

#include "moc_FloatingWidget.cpp"
