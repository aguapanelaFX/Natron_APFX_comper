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

#include "Gui.h"
#include "GuiPrivate.h"

#include <cassert>
#include <fstream>
#include <algorithm> // min, max
#include <stdexcept>

#include <QApplication>
#include <QVBoxLayout>
#include <QScrollBar>
#include <QScrollArea>
#include <QAction>
#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QFile>
#include <QDebug>
#include <sstream>

#include "Global/FStreamsSupport.h"

#include "Engine/Settings.h"
#include "Engine/ViewIdx.h"

#include "Gui/SolvfxTheme.h"
#include "Gui/DockablePanel.h"
#include "Gui/FloatingWidget.h"
#include "Gui/PropertiesBinWrapper.h"
#include "Gui/Menu.h"
#include "Gui/ProjectGui.h"
#include "Gui/ProjectGuiSerialization.h" // PaneLayout, GuiLayoutSerialization
#include "Gui/SequenceFileDialog.h"


NATRON_NAMESPACE_ENTER


void
Gui::importLayout()
{
    std::vector<std::string> filters;

    filters.push_back(NATRON_LAYOUT_FILE_EXT);
    SequenceFileDialog dialog( this, filters, false, SequenceFileDialog::eFileDialogModeOpen, _imp->_lastLoadProjectOpenedDir.toStdString(), this, false );
    if ( dialog.exec() ) {
        std::string filename = dialog.selectedFiles();
        FStreamsSupport::ifstream ifile;
        FStreamsSupport::open(&ifile, filename);
        if (!ifile) {
            Dialogs::errorDialog( tr("Error").toStdString(), tr("Failed to open file: ").toStdString() + filename, false );

            return;
        }

        try {
            boost::archive::xml_iarchive iArchive(ifile);
            GuiLayoutSerialization s;
            iArchive >> boost::serialization::make_nvp("Layout", s);
            restoreLayout(true, false, s);
        } catch (const boost::archive::archive_exception & e) {
            QString err = QString::fromUtf8("Exception occurred when opening file %1: %2").arg( QString::fromUtf8( filename.c_str() ) ).arg( QString::fromUtf8( e.what() ) );
            Dialogs::errorDialog( tr("Error").toStdString(), tr( err.toStdString().c_str() ).toStdString(), false );

            return;
        } catch (const std::exception & e) {
            QString err = QString::fromUtf8("Exception occurred when opening file %1: %2").arg( QString::fromUtf8( filename.c_str() ) ).arg( QString::fromUtf8( e.what() ) );
            Dialogs::errorDialog( tr("Error").toStdString(), tr( err.toStdString().c_str() ).toStdString(), false );

            return;
        }
    }
}

void
Gui::createDefaultLayoutInternal(bool wipePrevious)
{
    if (wipePrevious) {
        wipeLayout();
    }

    std::string fileLayout = appPTR->getCurrentSettings()->getDefaultLayoutFile();
    if ( fileLayout.empty() ) {
        // SOLVFX: built-in default layout (Viewer left; Node Graph over Progress /
        // Curve Editor / Dope Sheet on the right). Falls back to Natron's layout on error.
        QFile res( QString::fromUtf8(":/Resources/Layout/SOLVFXDefault.nl") );
        if ( res.open(QIODevice::ReadOnly) ) {
            std::istringstream iss( res.readAll().toStdString() );
            res.close();
            try {
                boost::archive::xml_iarchive iArchive(iss);
                GuiLayoutSerialization s;
                iArchive >> boost::serialization::make_nvp("Layout", s);
                // keep the main window where / as big as it is: only the panes come from the file
                const Qt::WindowStates winState = windowState();
                const QRect winGeom = geometry();
                restoreLayout(false, false, s);
                if ( winState & (Qt::WindowMaximized | Qt::WindowFullScreen) ) {
                    setWindowState(winState);
                } else {
                    setGeometry(winGeom);
                }

                return;
            } catch (const std::exception & e) {
                qDebug() << "SOLVFX default layout could not be loaded:" << e.what();
                wipeLayout();
            }
        }
    }
    if ( !fileLayout.empty() ) {
        std::ifstream ifile;
        ifile.open( fileLayout.c_str() );
        if ( !ifile.is_open() ) {
            createDefaultLayout1();
        } else {
            try {
                boost::archive::xml_iarchive iArchive(ifile);
                GuiLayoutSerialization s;
                iArchive >> boost::serialization::make_nvp("Layout", s);
                restoreLayout(false, false, s);
            } catch (const boost::archive::archive_exception & e) {
                ifile.close();
                QString err = QString::fromUtf8("Exception occurred when opening file %1: %2").arg( QString::fromUtf8( fileLayout.c_str() ) ).arg( QString::fromUtf8( e.what() ) );
                Dialogs::errorDialog( tr("Error").toStdString(), tr( err.toStdString().c_str() ).toStdString(), false );

                return;
            } catch (const std::exception & e) {
                ifile.close();
                QString err = QString::fromUtf8("Exception occurred when opening file %1: %2").arg( QString::fromUtf8( fileLayout.c_str() ) ).arg( QString::fromUtf8( e.what() ) );
                Dialogs::errorDialog( tr("Error").toStdString(), tr( err.toStdString().c_str() ).toStdString(), false );

                return;
            }

            ifile.close();
        }
    } else {
        createDefaultLayout1();
    }
}

void
Gui::restoreDefaultLayout()
{
    createDefaultLayoutInternal(true);
}

void
Gui::initProjectGuiKnobs()
{
    assert(_imp->_projectGui);
    _imp->_projectGui->initializeKnobsGui();
}

QKeySequence
Gui::keySequenceForView(ViewIdx v)
{
    switch ( static_cast<int>(v) ) {
    case 0:

        return QKeySequence(Qt::CTRL + Qt::ALT +  Qt::Key_1);
        break;
    case 1:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_2);
        break;
    case 2:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_3);
        break;
    case 3:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_4);
        break;
    case 4:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_5);
        break;
    case 5:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_6);
        break;
    case 6:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_7);
        break;
    case 7:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_8);
        break;
    case 8:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_9);
        break;
    case 9:

        return QKeySequence(Qt::CTRL + Qt::ALT + Qt::Key_0);
        break;
    default:

        return QKeySequence();
    }
}

static const char*
slotForView(int view)
{
    switch (view) {
    case 0:

        return SLOT(showView0());
        break;
    case 1:

        return SLOT(showView1());
        break;
    case 2:

        return SLOT(showView2());
        break;
    case 3:

        return SLOT(showView3());
        break;
    case 4:

        return SLOT(showView4());
        break;
    case 5:

        return SLOT(showView5());
        break;
    case 6:

        return SLOT(showView6());
        break;
    case 7:

        return SLOT(showView7());
        break;
    case 8:

        return SLOT(showView7());
        break;
    case 9:

        return SLOT(showView8());
        break;
    default:

        return NULL;
    }
}

void
Gui::updateViewsActions(int viewsCount)
{
    _imp->viewersViewMenu->clear();
    //if viewsCount == 1 we don't add a menu entry
    _imp->viewersMenu->removeAction( _imp->viewersViewMenu->menuAction() );
    if (viewsCount == 2) {
        QAction* left = new QAction(this);
        left->setCheckable(false);
        left->setShortcut( QKeySequence(Qt::CTRL + Qt::Key_1) );
        _imp->viewersViewMenu->addAction(left);
        left->setText( tr("Display Left View") );
        QObject::connect( left, SIGNAL(triggered()), this, SLOT(showView0()) );
        QAction* right = new QAction(this);
        right->setCheckable(false);
        right->setShortcut( QKeySequence(Qt::CTRL + Qt::Key_2) );
        _imp->viewersViewMenu->addAction(right);
        right->setText( tr("Display Right View") );
        QObject::connect( right, SIGNAL(triggered()), this, SLOT(showView1()) );

        _imp->viewersMenu->addAction( _imp->viewersViewMenu->menuAction() );
    } else if (viewsCount > 2) {
        for (int i = 0; i < viewsCount; ++i) {
            if (i > 9) {
                break;
            }
            QAction* viewI = new QAction(this);
            viewI->setCheckable(false);
            QKeySequence seq = keySequenceForView( ViewIdx(i) );
            if ( !seq.isEmpty() ) {
                viewI->setShortcut(seq);
            }
            _imp->viewersViewMenu->addAction(viewI);
            const char* slot = slotForView(i);
            viewI->setText( QString( tr("Display View ") ) + QString::number(i + 1) );
            if (slot) {
                QObject::connect(viewI, SIGNAL(triggered()), this, slot);
            }
        }

        _imp->viewersMenu->addAction( _imp->viewersViewMenu->menuAction() );
    }
}

void
Gui::putSettingsPanelFirst(DockablePanel* panel)
{
    if (!panel) {
        return;
    }
    {
        QMutexLocker k(&_imp->openedPanelsMutex);
        std::list<DockablePanel*>::iterator it = std::find(_imp->openedPanels.begin(), _imp->openedPanels.end(), panel);
        if ( it != _imp->openedPanels.end() ) {
            if ( !(*it)->isFloating() ) {
                _imp->openedPanels.erase(it);
                _imp->openedPanels.push_front(panel);

                panel->setParent( _imp->_layoutPropertiesBin->parentWidget() );
                _imp->_layoutPropertiesBin->removeWidget(panel);
                _imp->_layoutPropertiesBin->insertWidget(0, panel);
                _imp->_propertiesScrollArea->verticalScrollBar()->setValue(0);
                if ( !panel->isVisible() ) {
                    panel->setVisible(true);
                }
                buildTabFocusOrderPropertiesBin();
            } else {
                (*it)->activateWindow();
            }
        } else {
            return;
        }
    }
}

void
Gui::addVisibleDockablePanel(DockablePanel* panel)
{
    DockablePanel* found = 0;
    int nbDockedPanels = 0;
    {
        QMutexLocker k(&_imp->openedPanelsMutex);

        for (std::list<DockablePanel*>::iterator it = _imp->openedPanels.begin(); it != _imp->openedPanels.end(); ++it) {
            if (*it == panel) {
                found = *it;
            }
            if ( !(*it)->isFloating() ) {
                ++nbDockedPanels;
            }
        }
    }

    assert(panel);
    int maxPanels = appPTR->getCurrentSettings()->getMaxPanelsOpened();
    while ( (nbDockedPanels >= maxPanels) && (maxPanels != 0) ) {
        DockablePanel* first = 0;
        {
            QMutexLocker k(&_imp->openedPanelsMutex);
            for (std::list<DockablePanel*>::reverse_iterator it = _imp->openedPanels.rbegin(); it != _imp->openedPanels.rend(); ++it) {
                if ( !(*it)->isFloating() ) {
                    if ( !first && (*it != panel) ) {
                        first = *it;
                        break;
                    }
                }
            }
        }
        if (first) {
            first->closePanel();
        } else {
            break;
        }

        nbDockedPanels = 0;

        {
            QMutexLocker k(&_imp->openedPanelsMutex);
            for (std::list<DockablePanel*>::reverse_iterator it = _imp->openedPanels.rbegin(); it != _imp->openedPanels.rend(); ++it) {
                if ( !(*it)->isFloating() ) {
                    ++nbDockedPanels;
                }
            }
        }
    }


    if (found) {
        putSettingsPanelFirst(panel);
    } else {
        if (!panel->isFloating()) {
            panel->setParent( _imp->_layoutPropertiesBin->parentWidget() );
            _imp->_layoutPropertiesBin->insertWidget(0, panel);
            _imp->_propertiesScrollArea->verticalScrollBar()->setValue(0);
        }
        if ( !panel->isVisible() ) {
            panel->setVisible(true);
        }

        QMutexLocker k(&_imp->openedPanelsMutex);
        _imp->openedPanels.push_front(panel);
    }
} // Gui::addVisibleDockablePanel

void
Gui::removeVisibleDockablePanel(DockablePanel* panel)
{
    QMutexLocker k(&_imp->openedPanelsMutex);
    std::list<DockablePanel*>::iterator it = std::find(_imp->openedPanels.begin(), _imp->openedPanels.end(), panel);

    if ( it != _imp->openedPanels.end() ) {
        _imp->openedPanels.erase(it);
    }
}

const std::list<DockablePanel*>&
Gui::getVisiblePanels() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->openedPanels;
}

std::list<DockablePanel*>
Gui::getVisiblePanels_mt_safe() const
{
    QMutexLocker k(&_imp->openedPanelsMutex);

    return _imp->openedPanels;
}

void
Gui::buildTabFocusOrderPropertiesBin()
{
    int next = 1;

    for (int i = 0; i < _imp->_layoutPropertiesBin->count(); ++i, ++next) {
        QLayoutItem* item = _imp->_layoutPropertiesBin->itemAt(i);
        QWidget* w = item->widget();
        QWidget* nextWidget = _imp->_layoutPropertiesBin->itemAt(next < _imp->_layoutPropertiesBin->count() ? next : 0)->widget();

        if (w && nextWidget) {
            setTabOrder(w, nextWidget);
        }
    }
}

bool
Gui::isPropertiesBinVisible() const
{
    return _imp->_propertiesBin && _imp->_propertiesBin->isVisible();
}

void
Gui::openPanelFloating(DockablePanel* panel)
{
    if (!panel) {
        return;
    }
    if ( !panel->isFloating() ) {
        if ( panel->isClosed() ) {
            panel->setClosed(false);
        }
        panel->floatPanel();
        FloatingWidget* window = panel->getFloatingWindow();
        if (window) {
            // Nuke-like title
            window->setWindowFilePath( QString() );
            window->setWindowModified(false);
            window->setWindowTitle( tr("Properties") );

            // size to fit the content, capped to the screen
            QScreen* screen = QGuiApplication::screenAt( QCursor::pos() );
            if (!screen) {
                screen = QGuiApplication::primaryScreen();
            }
            QRect avail = screen ? screen->availableGeometry() : QRect(0, 0, 1920, 1080);
            panel->adjustSize();
            QSize hint = panel->sizeHint().expandedTo( panel->minimumSizeHint() );
            const int minW = SolvfxTheme::modernPanels() ? TO_DPIX(SolvfxTokens::kPanelW) : TO_DPIX(530); // SOLVFX: roomy, Nuke-like
            int w = std::max( hint.width() + TO_DPIX(30), minW );
            w = std::min( w, (int)(avail.width() * 0.6) );
            int h;
            if ( SolvfxTheme::modernPanels() ) {
                // SOLVFX: measure the height at the final width (rows that wrap at a narrow width made the
                // first estimate too tall, leaving empty space at the bottom)
                panel->resize( w, panel->height() );
                if ( panel->layout() ) {
                    panel->layout()->activate();
                }
                const int hfw = panel->hasHeightForWidth() ? panel->heightForWidth(w) : -1;
                const int contentH = (hfw > 0) ? hfw : panel->sizeHint().height();
                // + the window frame (title bar, border) and the Revert / Cancel / Close bar shown below
                int extra = TO_DPIY(24) + 2 * TO_DPIY(5) + TO_DPIY(2);                       // SolvfxWindowFrame
                extra += TO_DPIY(SolvfxTokens::kBottomButtonH) + TO_DPIY(14) + TO_DPIY(1);   // bottom bar
                h = std::max( contentH + extra + TO_DPIY(6), TO_DPIY(200) );
            } else {
                h = std::max( hint.height() + TO_DPIY(30), TO_DPIY(200) );
            }
            h = std::min( h, (int)(avail.height() * 0.85) );
            window->resize(w, h);

            // open next to the mouse, kept inside the screen
            QPoint pos = QCursor::pos() + QPoint(16, 16);
            pos.setX( std::max( avail.left(), std::min(pos.x(), avail.right() - w) ) );
            pos.setY( std::max( avail.top(), std::min(pos.y(), avail.bottom() - h) ) );
            window->move(pos);
        }
    }
    FloatingWidget* window = panel->getFloatingWindow();
    if (window) {
        if ( !window->isVisible() ) {
            panel->solvfxShowBottomBar(true); // new revert point
        }
        window->show();
        window->raise();
        window->activateWindow();
    }
}

void
Gui::setVisibleProjectSettingsPanel(bool minimized)
{
    // SOLVFX: with the Properties bin closed, project settings open floating
    if ( !isPropertiesBinVisible() ) {
        openPanelFloating( _imp->_projectGui->getPanel() );

        return;
    }
    if ( _imp->_projectGui->getPanel()->isClosed() ) {
        _imp->_projectGui->getPanel()->setClosed(false);
    } else {
        addVisibleDockablePanel( _imp->_projectGui->getPanel() );
    }
    if (minimized) {
        _imp->_projectGui->getPanel()->restoreMinimizedState(true);
    }
    if ( !_imp->_projectGui->isVisible() ) {
        _imp->_projectGui->setVisible(true);
    }
}

NATRON_NAMESPACE_EXIT
