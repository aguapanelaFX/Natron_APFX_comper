/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

#ifndef SOLVFX_WINDOWFRAME_H
#define SOLVFX_WINDOWFRAME_H

// SOLVFX: our own window frame for small tool windows (floating Properties, colour picker): a shaded title bar
// with the name centred and a close button, on every platform. The window stays resizable from every edge and
// corner and movable by its title bar through the system (QWindow::startSystemResize / startSystemMove), so
// snapping and multi-screen moves behave like normal windows.

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QObject>
#include <QPoint>

class QLabel;
class QWidget;
class QBoxLayout;

NATRON_NAMESPACE_ENTER

class SolvfxWindowFrame
    : public QObject
{
public:
    // Makes 'window' frameless, inserts the title bar at the top of 'layout' (the window's main layout) and
    // keeps a thin border around the contents for resizing. The title follows window->windowTitle().
    static SolvfxWindowFrame* install(QWidget* window, QBoxLayout* layout);

    QWidget* titleBar() const { return _bar; }

protected:
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    SolvfxWindowFrame(QWidget* window, QBoxLayout* layout);

    Qt::Edges edgesAt(const QPoint& p) const;
    void updateCursor(const QPoint& p);

    QWidget* _window;
    QWidget* _bar;
    QLabel* _title;
    bool _cursorSet;
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_WINDOWFRAME_H
