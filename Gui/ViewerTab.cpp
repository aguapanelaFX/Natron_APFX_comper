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

#include "ViewerTab.h"
#include "ViewerTabPrivate.h"

#include <cassert>
#include <stdexcept>

#include <QDebug>
#include <QTimer>
#include <QFile>
#include <QFileSystemWatcher>

#include <QAction>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QPalette>
#include <QPainter>
#include <QShortcut>
#include <QKeySequence>

#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/OutputSchedulerThread.h" // RenderEngine
#include "Engine/Project.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/Button.h"
#include "Gui/SolvfxTheme.h"
#include "Gui/ChannelsComboBox.h"
#include "Gui/ClickableLabel.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/InfoViewerWidget.h"
#include "Gui/Label.h"
#include "Gui/NodeGui.h"
#include "Gui/ScaleSliderQWidget.h"
#include "Gui/SpinBox.h"
#include "Gui/TimeLineGui.h"
#include "Gui/ViewerGL.h"
#include "Gui/Solv3D/Solv3DViewer.h"


NATRON_NAMESPACE_ENTER


static void
makeFullyQualifiedLabel(Node* node,
                        std::string* ret)
{
    NodeCollectionPtr parent = node->getGroup();
    NodeGroup* isParentGrp = dynamic_cast<NodeGroup*>( parent.get() );
    std::string toPreprend = node->getLabel();

    if (isParentGrp) {
        toPreprend.insert(0, "/");
    }
    ret->insert(0, toPreprend);
    if (isParentGrp) {
        makeFullyQualifiedLabel(isParentGrp->getNode().get(), ret);
    }
}

static void
addSpacer(QBoxLayout* layout)
{
    layout->addSpacing(5);
    QFrame* line = new QFrame( layout->parentWidget() );
    line->setFrameShape(QFrame::VLine);
    line->setFrameShadow(QFrame::Raised);
    //line->setObjectName("LayoutSeparator");
    QPalette palette;
    palette.setColor(QPalette::WindowText, Qt::black);
    line->setPalette(palette);
    layout->addWidget(line);
    layout->addSpacing(5);
}

ViewerTab::ViewerTab(const std::list<NodeGuiPtr> & existingNodesContext,
                     const std::list<NodeGuiPtr>& activePluginsContext,
                     Gui* gui,
                     ViewerInstance* node,
                     QWidget* parent)
    : QWidget(parent)
    , PanelWidget(this, gui)
    , _imp( new ViewerTabPrivate(this, node) )
{
    installEventFilter(this);

    std::string nodeName =  node->getNode()->getFullyQualifiedName();
    for (std::size_t i = 0; i < nodeName.size(); ++i) {
        if (nodeName[i] == '.') {
            nodeName[i] = '_';
        }
    }
    setScriptName(nodeName);
    std::string label;
    makeFullyQualifiedLabel(node->getNode().get(), &label);
    setLabel(label);

    NodePtr internalNode = node->getNode();
    QObject::connect( internalNode.get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onInternalNodeScriptNameChanged(QString)) );
    QObject::connect( internalNode.get(), SIGNAL(labelChanged(QString)), this, SLOT(onInternalNodeLabelChanged(QString)) );

    _imp->mainLayout = new QVBoxLayout(this);
    setLayout(_imp->mainLayout);
    _imp->mainLayout->setSpacing(0);
    _imp->mainLayout->setContentsMargins(0, 0, 0, 0);

    /*VIEWER SETTINGS*/

    /*1st row of buttons*/
    QFontMetrics fm(font(), 0);

    _imp->firstSettingsRow = new QWidget(this);
    _imp->firstRowLayout = new QHBoxLayout(_imp->firstSettingsRow);
    _imp->firstSettingsRow->setLayout(_imp->firstRowLayout);
    _imp->firstRowLayout->setContentsMargins(0, 0, 0, 0);
    _imp->firstRowLayout->setSpacing(0);
    if ( SolvfxTheme::modernPanels() ) {
        // SOLVFX modern: the viewer toolbar breathes (gaps between controls, margins) and has a soft shade
        _imp->firstRowLayout->setContentsMargins( TO_DPIX(6), TO_DPIY(3), TO_DPIX(6), TO_DPIY(2) );
        _imp->firstRowLayout->setSpacing( TO_DPIX(4) );
        _imp->firstSettingsRow->setObjectName( QString::fromUtf8("SolvfxViewerBar") );
        _imp->firstSettingsRow->setAttribute(Qt::WA_StyledBackground, true);
    }
    _imp->mainLayout->addWidget(_imp->firstSettingsRow);

    _imp->layerChoice = new ComboBox(_imp->firstSettingsRow);
    _imp->layerChoice->setToolTip( QString::fromUtf8("<p><b>") + tr("Layer:") + QString::fromUtf8("</b></p><p>")
                                   + tr("The layer that the Viewer node will fetch upstream in the tree. "
                                        "The channels of the layer will be mapped to the RGBA channels of the viewer according to "
                                        "its number of channels. (e.g: UV would be mapped to RG)") + QString::fromUtf8("</p>") );
    QObject::connect( _imp->layerChoice, SIGNAL(currentIndexChanged(int)), this, SLOT(onLayerComboChanged(int)) );
    _imp->layerChoice->setFixedWidth( fm.horizontalAdvance( QString::fromUtf8("Color.Toto.RGBA") ) + 3 * TO_DPIX(DROP_DOWN_ICON_SIZE) );
    _imp->layerChoice->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    _imp->firstRowLayout->addWidget(_imp->layerChoice);

    _imp->alphaChannelChoice = new ComboBox(_imp->firstSettingsRow);
    _imp->alphaChannelChoice->setToolTip( QString::fromUtf8("<p><b>") + tr("Alpha channel:") + QString::fromUtf8("</b></p><p>")
                                          + tr("Select here a channel of any layer that will be used when displaying the "
                                               "alpha channel with the <b>Channels</b> choice on the right.") + QString::fromUtf8("</p>") );
    _imp->alphaChannelChoice->setFixedWidth( fm.horizontalAdvance( QString::fromUtf8("Color.alpha") ) + 3 * TO_DPIX(DROP_DOWN_ICON_SIZE) );
    _imp->alphaChannelChoice->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    QObject::connect( _imp->alphaChannelChoice, SIGNAL(currentIndexChanged(int)), this, SLOT(onAlphaChannelComboChanged(int)) );
    _imp->firstRowLayout->addWidget(_imp->alphaChannelChoice);

    _imp->viewerChannels = new ChannelsComboBox(_imp->firstSettingsRow);
    _imp->viewerChannels->setToolTip( QString::fromUtf8("<p><b>") + tr("Display Channels:") + QString::fromUtf8("</b></p><p>")
                                      + tr("The channels to display on the viewer.") + QString::fromUtf8("</p>") );
    _imp->firstRowLayout->addWidget(_imp->viewerChannels);
    _imp->viewerChannels->setFixedWidth( fm.horizontalAdvance( QString::fromUtf8("Luminance") ) + 3 * TO_DPIX(DROP_DOWN_ICON_SIZE) );
    _imp->viewerChannels->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    addSpacer(_imp->firstRowLayout);

    QAction* lumiAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionLuminance, tr("Luminance").toStdString(), _imp->viewerChannels);
    QAction* rgbAction = new QAction(QIcon(), QString::fromUtf8("RGB"), _imp->viewerChannels);
    QAction* rAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionRed, "Red", _imp->viewerChannels);
    QAction* gAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionGreen, "Green", _imp->viewerChannels);
    QAction* bAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionBlue, "Blue", _imp->viewerChannels);
    QAction* aAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionAlpha, "Alpha", _imp->viewerChannels);
    QAction* matteAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionMatteOverlay, "Matte", _imp->viewerChannels);

    _imp->viewerChannels->addAction(lumiAction);
    _imp->viewerChannels->addAction(rgbAction);
    _imp->viewerChannels->addAction(rAction);
    _imp->viewerChannels->addAction(gAction);
    _imp->viewerChannels->addAction(bAction);
    _imp->viewerChannels->addAction(aAction);
    _imp->viewerChannels->addAction(matteAction);
    _imp->viewerChannels->setCurrentIndex(1);
    QObject::connect( _imp->viewerChannels, SIGNAL(currentIndexChanged(int)), this, SLOT(onViewerChannelsChanged(int)) );

    _imp->zoomCombobox = new ComboBox(_imp->firstSettingsRow);
    _imp->zoomCombobox->setToolTip( QString::fromUtf8("<p><b>") + tr("Zoom:") + QString::fromUtf8("</b></p>")
                                    + tr("The zoom applied to the image on the viewer.") + QString::fromUtf8("</p>") );


    // Keyboard shortcuts should be made visible to the user, not only in the shortcut editor, but also at logical places in the GUI.

    ActionWithShortcut* fitAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionFitViewer, "Fit", this);
    ActionWithShortcut* zoomInAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionZoomIn, "+", this);
    ActionWithShortcut* zoomOutAction = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionZoomOut, "-", this);
    ActionWithShortcut* level100Action = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionZoomLevel100, "100%", this);
    _imp->zoomCombobox->addAction(fitAction);
    _imp->zoomCombobox->addAction(zoomInAction);
    _imp->zoomCombobox->addAction(zoomOutAction);
    _imp->zoomCombobox->addSeparator();
    _imp->zoomCombobox->addItem( QString::fromUtf8("10%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("25%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("50%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("75%") );
    _imp->zoomCombobox->addAction(level100Action);
    _imp->zoomCombobox->addItem( QString::fromUtf8("125%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("150%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("200%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("400%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("800%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("1600%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("2400%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("3200%") );
    _imp->zoomCombobox->addItem( QString::fromUtf8("6400%") );
    _imp->zoomCombobox->setMaximumWidthFromText( QString::fromUtf8("100000%") );

    _imp->firstRowLayout->addWidget(_imp->zoomCombobox);

    const int pixmapIconSize = TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE);
    const QSize buttonSize( TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_SIZE) );
    const QSize buttonIconSize( TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_ICON_SIZE) );
    QPixmap lockEnabled, lockDisabled;
    appPTR->getIcon(NATRON_PIXMAP_LOCKED, pixmapIconSize, &lockEnabled);
    appPTR->getIcon(NATRON_PIXMAP_UNLOCKED, pixmapIconSize, &lockDisabled);

    QIcon lockIcon;
    lockIcon.addPixmap(lockEnabled, QIcon::Normal, QIcon::On);
    lockIcon.addPixmap(lockDisabled, QIcon::Normal, QIcon::Off);


    _imp->syncViewerButton = new Button(lockIcon, QString(), _imp->firstSettingsRow);
    _imp->syncViewerButton->setCheckable(true);
    _imp->syncViewerButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("When enabled, all viewers will be synchronized to the same portion of the image in the viewport."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->syncViewerButton->setFixedSize(buttonSize);
    _imp->syncViewerButton->setIconSize(buttonIconSize);
    _imp->syncViewerButton->setFocusPolicy(Qt::NoFocus);
    QObject::connect( _imp->syncViewerButton, SIGNAL(clicked(bool)), this, SLOT(onSyncViewersButtonPressed(bool)) );
    _imp->firstRowLayout->addWidget(_imp->syncViewerButton);


    _imp->centerViewerButton = new Button(_imp->firstSettingsRow);
    _imp->centerViewerButton->setFocusPolicy(Qt::NoFocus);
    _imp->centerViewerButton->setFixedSize(buttonSize);
    _imp->centerViewerButton->setIconSize(buttonIconSize);
    _imp->firstRowLayout->addWidget(_imp->centerViewerButton);

    addSpacer(_imp->firstRowLayout);


    _imp->clipToProjectFormatButton = new Button(_imp->firstSettingsRow);
    _imp->clipToProjectFormatButton->setFocusPolicy(Qt::NoFocus);
    _imp->clipToProjectFormatButton->setFixedSize(buttonSize);
    _imp->clipToProjectFormatButton->setIconSize(buttonIconSize);
    _imp->clipToProjectFormatButton->setCheckable(true);
    _imp->clipToProjectFormatButton->setChecked(true);
    _imp->clipToProjectFormatButton->setDown(true);
    _imp->firstRowLayout->addWidget(_imp->clipToProjectFormatButton);

    _imp->fullFrameProcessingButton = new Button(_imp->firstSettingsRow);
    _imp->fullFrameProcessingButton->setFocusPolicy(Qt::NoFocus);
    _imp->fullFrameProcessingButton->setFixedSize(buttonSize);
    _imp->fullFrameProcessingButton->setIconSize(buttonIconSize);
    _imp->fullFrameProcessingButton->setCheckable(true);
    _imp->fullFrameProcessingButton->setChecked(false);
    _imp->fullFrameProcessingButton->setDown(false);
    _imp->firstRowLayout->addWidget(_imp->fullFrameProcessingButton);

    _imp->enableViewerRoI = new Button(_imp->firstSettingsRow);
    _imp->enableViewerRoI->setFocusPolicy(Qt::NoFocus);
    _imp->enableViewerRoI->setFixedSize(buttonSize);
    _imp->enableViewerRoI->setIconSize(buttonIconSize);
    _imp->enableViewerRoI->setCheckable(true);
    _imp->enableViewerRoI->setChecked(false);
    _imp->enableViewerRoI->setDown(false);
    _imp->firstRowLayout->addWidget(_imp->enableViewerRoI);


    _imp->activateRenderScale = new Button(_imp->firstSettingsRow);
    _imp->activateRenderScale->setFocusPolicy(Qt::NoFocus);
    _imp->activateRenderScale->setFixedSize(buttonSize);
    _imp->activateRenderScale->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyEnabled,
                           "<p><b>" + tr("Proxy mode:").toStdString() + "</b></p><p>" +
                           tr("Activates the downscaling by the amount indicated by the value on the right. "
                              "The rendered images are degraded and as a result of this the whole rendering pipeline "
                              "is much faster.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->activateRenderScale);

    _imp->activateRenderScale->setCheckable(true);
    _imp->activateRenderScale->setChecked(false);
    _imp->activateRenderScale->setDown(false);
    _imp->firstRowLayout->addWidget(_imp->activateRenderScale);

    _imp->renderScaleCombo = new ComboBox(_imp->firstSettingsRow);
    _imp->renderScaleCombo->setFocusPolicy(Qt::NoFocus);
    _imp->renderScaleCombo->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("When proxy mode is activated, it scales down the rendered image by this factor "
                                                                          "to accelerate the rendering."), NATRON_NAMESPACE::WhiteSpaceNormal) );

    QAction* proxy2 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel2, "2", _imp->renderScaleCombo);
    QAction* proxy4 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel4, "4", _imp->renderScaleCombo);
    QAction* proxy8 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel8, "8", _imp->renderScaleCombo);
    QAction* proxy16 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel16, "16", _imp->renderScaleCombo);
    QAction* proxy32 = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDActionProxyLevel32, "32", _imp->renderScaleCombo);
    _imp->renderScaleCombo->addAction(proxy2);
    _imp->renderScaleCombo->addAction(proxy4);
    _imp->renderScaleCombo->addAction(proxy8);
    _imp->renderScaleCombo->addAction(proxy16);
    _imp->renderScaleCombo->addAction(proxy32);
    _imp->firstRowLayout->addWidget(_imp->renderScaleCombo);


    addSpacer(_imp->firstRowLayout);

    _imp->refreshButton = new Button(_imp->firstSettingsRow);
    _imp->refreshButton->setFocusPolicy(Qt::NoFocus);
    _imp->refreshButton->setFixedSize(buttonSize);
    _imp->refreshButton->setIconSize(buttonIconSize);
    {
        QKeySequence seq(Qt::CTRL + Qt::SHIFT);
        std::list<std::string> refreshActions;
        refreshActions.push_back(kShortcutIDActionRefresh);
        refreshActions.push_back(kShortcutIDActionRefreshWithStats);
        setToolTipWithShortcut2(kShortcutGroupViewer, refreshActions, "<p>" + tr("Forces a new render of the current frame.").toStdString() +
                                "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p><p>" +
                                tr("Press %2 to activate in-depth render statistics useful "
                                   "for debugging the composition.").toStdString() + "</p>", _imp->refreshButton);
    }
    _imp->firstRowLayout->addWidget(_imp->refreshButton);

    _imp->pauseButton = new Button(_imp->firstSettingsRow);
    _imp->pauseButton->setFocusPolicy(Qt::NoFocus);
    _imp->pauseButton->setFixedSize(buttonSize);
    _imp->pauseButton->setIconSize(buttonIconSize);
    _imp->pauseButton->setCheckable(true);
    _imp->pauseButton->setChecked(false);
    _imp->pauseButton->setDown(false);
    {
        QKeySequence seq(Qt::CTRL + Qt::SHIFT);
        std::list<std::string> actions;
        actions.push_back(kShortcutIDActionPauseViewerInputA);
        actions.push_back(kShortcutIDActionPauseViewer);
        setToolTipWithShortcut2(kShortcutGroupViewer, actions,
                                "<p><b>" + tr("Pause Updates:").toStdString() + "</b></p><p>" +
                                tr("When activated the viewer will not update after any change that would modify the image "
                                   "displayed in the viewport.").toStdString() + "</p>" +
                                "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>" +
                                tr("Use %2 to pause both input A and B").toStdString() + "</b></p>", _imp->pauseButton);
    }
    _imp->firstRowLayout->addWidget(_imp->pauseButton);


    addSpacer(_imp->firstRowLayout);

    _imp->firstInputLabel = new Label(QString::fromUtf8("A:"), _imp->firstSettingsRow);
    _imp->firstInputLabel->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Viewer input A."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->firstRowLayout->addWidget(_imp->firstInputLabel);

    _imp->firstInputImage = new ComboBox(_imp->firstSettingsRow);
    _imp->firstInputImage->setToolTip( _imp->firstInputLabel->toolTip() );
    _imp->firstInputImage->setFixedWidth(fm.horizontalAdvance( QString::fromUtf8("ColorCorrect1") ) + 3 * DROP_DOWN_ICON_SIZE);
    _imp->firstInputImage->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    _imp->firstInputImage->addItem( QString::fromUtf8(" - ") );
    QObject::connect( _imp->firstInputImage, SIGNAL(currentIndexChanged(QString)), this, SLOT(onFirstInputNameChanged(QString)) );
    _imp->firstRowLayout->addWidget(_imp->firstInputImage);

    QPixmap pixMerge;
    appPTR->getIcon(NATRON_PIXMAP_MERGE_GROUPING, pixmapIconSize, &pixMerge);
    _imp->compositingOperatorLabel = new Label(QString(), _imp->firstSettingsRow);
    _imp->compositingOperatorLabel->setPixmap(pixMerge);
    _imp->compositingOperatorLabel->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Operation applied between viewer inputs A and B. a and b are the alpha components of each input. d is the wipe dissolve factor, controlled by the arc handle."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->firstRowLayout->addWidget(_imp->compositingOperatorLabel);


    _imp->compositingOperator = new ComboBox(_imp->firstSettingsRow);
    QObject::connect( _imp->compositingOperator, SIGNAL(currentIndexChanged(int)), this, SLOT(onCompositingOperatorIndexChanged(int)) );
    _imp->compositingOperator->setFixedWidth(fm.horizontalAdvance( QString::fromUtf8("W-OnionSkin") ) + 3 * DROP_DOWN_ICON_SIZE);
    _imp->compositingOperator->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    _imp->compositingOperator->setToolTip( _imp->compositingOperatorLabel->toolTip() );
    _imp->compositingOperator->addItem( tr(" - "), QIcon(), QKeySequence(), tr("No wipe or composite: A") );
    ActionWithShortcut* actionWipe = new ActionWithShortcut(kShortcutGroupViewer, kShortcutIDToggleWipe, "W-Under", _imp->compositingOperator);
    actionWipe->setToolTip( tr("Wipe under: A(1 - d) + Bd") );
    _imp->compositingOperator->addAction(actionWipe);
    _imp->compositingOperator->addItem( tr("W-Over"), QIcon(), QKeySequence(), tr("Wipe over: A + B(1 - a)d") );
    _imp->compositingOperator->addItem( tr("W-Minus"), QIcon(), QKeySequence(), tr("Wipe minus: A - B") );
    _imp->compositingOperator->addItem( tr("W-OnionSkin"), QIcon(), QKeySequence(), tr("Wipe onion skin: A + B") );
    _imp->compositingOperator->addItem( tr("S-Under"), QIcon(), QKeySequence(), tr("Stack under: B") );
    _imp->compositingOperator->addItem( tr("S-Over"), QIcon(), QKeySequence(), tr("Stack over: A + B(1 - a)") );
    _imp->compositingOperator->addItem( tr("S-Minus"), QIcon(), QKeySequence(), tr("Stack minus: A - B") );
    _imp->compositingOperator->addItem( tr("S-OnionSkin"), QIcon(), QKeySequence(), tr("Stack onion skin: A + B") );

    _imp->firstRowLayout->addWidget(_imp->compositingOperator);

    _imp->secondInputLabel = new Label(QString::fromUtf8("B:"), _imp->firstSettingsRow);
    _imp->secondInputLabel->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Viewer input B."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->firstRowLayout->addWidget(_imp->secondInputLabel);

    _imp->secondInputImage = new ComboBox(_imp->firstSettingsRow);
    _imp->secondInputImage->setToolTip( _imp->secondInputLabel->toolTip() );
    _imp->secondInputImage->setFixedWidth(fm.horizontalAdvance( QString::fromUtf8("ColorCorrect1") )  + 3 * DROP_DOWN_ICON_SIZE);
    _imp->secondInputImage->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    _imp->secondInputImage->addItem( QString::fromUtf8(" - ") );
    QObject::connect( _imp->secondInputImage, SIGNAL(currentIndexChanged(QString)), this, SLOT(onSecondInputNameChanged(QString)) );
    _imp->firstRowLayout->addWidget(_imp->secondInputImage);

    _imp->firstRowLayout->addStretch();

    /*2nd row of buttons*/
    _imp->secondSettingsRow = new QWidget(this);
    _imp->secondRowLayout = new QHBoxLayout(_imp->secondSettingsRow);
    _imp->secondSettingsRow->setLayout(_imp->secondRowLayout);
    _imp->secondRowLayout->setSpacing(0);
    _imp->secondRowLayout->setContentsMargins( 0, TO_DPIY(4), 0, TO_DPIY(1) ); // SOLVFX: air between the colorspace row and the exposure / gamma / saturation row
    if ( SolvfxTheme::modernPanels() ) {
        _imp->secondRowLayout->setContentsMargins( TO_DPIX(6), TO_DPIY(2), TO_DPIX(6), TO_DPIY(3) );
        _imp->secondRowLayout->setSpacing( TO_DPIX(4) );
        _imp->secondSettingsRow->setObjectName( QString::fromUtf8("SolvfxViewerBar2") );
        _imp->secondSettingsRow->setAttribute(Qt::WA_StyledBackground, true);
    }
    _imp->mainLayout->addWidget(_imp->secondSettingsRow);

    QPixmap gainEnabled, gainDisabled;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_GAIN_ENABLED, pixmapIconSize, &gainEnabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_GAIN_DISABLED, pixmapIconSize, &gainDisabled);
    QIcon gainIc;
    gainIc.addPixmap(gainEnabled, QIcon::Normal, QIcon::On);
    gainIc.addPixmap(gainDisabled, QIcon::Normal, QIcon::Off);
    _imp->toggleGainButton = new Button(gainIc, QString(), _imp->secondSettingsRow);
    _imp->toggleGainButton->setCheckable(true);
    _imp->toggleGainButton->setChecked(false);
    _imp->toggleGainButton->setDown(false);
    _imp->toggleGainButton->setFocusPolicy(Qt::NoFocus);
    _imp->toggleGainButton->setFixedSize(buttonSize);
    _imp->toggleGainButton->setIconSize(buttonIconSize);
    _imp->toggleGainButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Switch between \"neutral\" 1.0 gain f-stop and the previous setting."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->secondRowLayout->addWidget(_imp->toggleGainButton);
    QObject::connect( _imp->toggleGainButton, SIGNAL(clicked(bool)), this, SLOT(onGainToggled(bool)) );

    _imp->gainBox = new SpinBox(_imp->secondSettingsRow, SpinBox::eSpinBoxTypeDouble);
    QString gainTt =  QString::fromUtf8("<p><b>") + tr("Gain:") + QString::fromUtf8("</b></p><p>") + tr("Gain is shown as f-stops. The image is multiplied by pow(2,value) before display.") + QString::fromUtf8("</p>");
    _imp->gainBox->setToolTip(gainTt);
    _imp->gainBox->setIncrement(0.1);
    _imp->gainBox->setMinimum(0.);
    _imp->gainBox->setValue(1.0); // SOLVFX: multiplier, like Nuke
    _imp->secondRowLayout->addWidget(_imp->gainBox);


    _imp->gainSlider = new ScaleSliderQWidget(-6, 6, 0.0, false, ScaleSliderQWidget::eDataTypeDouble, getGui(), eScaleTypeLinear, _imp->secondSettingsRow);
    QObject::connect( _imp->gainSlider, SIGNAL(editingFinished(bool)), this, SLOT(onGainSliderEditingFinished(bool)) );
    _imp->gainSlider->setToolTip(gainTt);
    _imp->secondRowLayout->addWidget(_imp->gainSlider);

    QString autoContrastToolTip( QString::fromUtf8("<p><b>") + tr("Auto-contrast:") + QString::fromUtf8("</b></p><p>") + tr(
                                     "Automatically adjusts the gain and the offset applied "
                                     "to the colors of the visible image portion on the viewer.") + QString::fromUtf8("</p>") );
    QPixmap acOn, acOff;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_AUTOCONTRAST_DISABLED, pixmapIconSize, &acOff);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_AUTOCONTRAST_ENABLED, pixmapIconSize, &acOn);
    QIcon acIc;
    acIc.addPixmap(acOn, QIcon::Normal, QIcon::On);
    acIc.addPixmap(acOff, QIcon::Normal, QIcon::Off);
    _imp->autoContrast = new Button(acIc, QString(), _imp->secondSettingsRow);
    _imp->autoContrast->setCheckable(true);
    _imp->autoContrast->setChecked(false);
    _imp->autoContrast->setDown(false);
    _imp->autoContrast->setIconSize(buttonIconSize);
    _imp->autoContrast->setFixedSize(buttonSize);
    _imp->autoContrast->setToolTip(autoContrastToolTip);
    _imp->secondRowLayout->addWidget(_imp->autoContrast);

    QPixmap gammaEnabled, gammaDisabled;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_GAMMA_ENABLED, &gammaEnabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_GAMMA_DISABLED, &gammaDisabled);
    QIcon gammaIc;
    gammaIc.addPixmap(gammaEnabled, QIcon::Normal, QIcon::On);
    gammaIc.addPixmap(gammaDisabled, QIcon::Normal, QIcon::Off);
    _imp->toggleGammaButton = new Button(gammaIc, QString(), _imp->secondSettingsRow);
    QObject::connect( _imp->toggleGammaButton, SIGNAL(clicked(bool)), this, SLOT(onGammaToggled(bool)) );
    _imp->toggleGammaButton->setCheckable(true);
    _imp->toggleGammaButton->setChecked(false);
    _imp->toggleGammaButton->setDown(false);
    _imp->toggleGammaButton->setFocusPolicy(Qt::NoFocus);
    _imp->toggleGammaButton->setFixedSize(buttonSize);
    _imp->toggleGammaButton->setIconSize(buttonIconSize);
    _imp->toggleGammaButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Viewer gamma correction: switch between gamma=1.0 and user setting."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->secondRowLayout->addWidget(_imp->toggleGammaButton);

    _imp->gammaBox = new SpinBox(_imp->secondSettingsRow, SpinBox::eSpinBoxTypeDouble);
    QString gammaTt = NATRON_NAMESPACE::convertFromPlainText(tr("Viewer gamma correction level (applied after gain and before colorspace correction)."), NATRON_NAMESPACE::WhiteSpaceNormal);
    _imp->gammaBox->setToolTip(gammaTt);
    QObject::connect( _imp->gammaBox, SIGNAL(valueChanged(double)), this, SLOT(onGammaSpinBoxValueChanged(double)) );
    _imp->gammaBox->setValue(1.0);
    _imp->secondRowLayout->addWidget(_imp->gammaBox);

    // SOLVFX: slider positions 0..2 map to gamma 0..1..4 with 1 in the center
    _imp->gammaSlider = new ScaleSliderQWidget(0, 2, 1.0, false, ScaleSliderQWidget::eDataTypeDouble, getGui(), eScaleTypeLinear, _imp->secondSettingsRow);
    QObject::connect( _imp->gammaSlider, SIGNAL(editingFinished(bool)), this, SLOT(onGammaSliderEditingFinished(bool)) );
    _imp->gammaSlider->setToolTip(gammaTt);
    QObject::connect( _imp->gammaSlider, SIGNAL(positionChanged(double)), this, SLOT(onGammaSliderValueChanged(double)) );
    _imp->secondRowLayout->addWidget(_imp->gammaSlider);

    _imp->viewerColorSpace = new ComboBox(_imp->secondSettingsRow);
    _imp->viewerColorSpace->setToolTip( QString::fromUtf8( "<p><b>") + tr("Viewer color process:") + QString::fromUtf8("</b></p><p>") + tr(
                                            "The operation applied to the image before it is displayed "
                                            "on screen. All the color pipeline "
                                            "is linear, thus the process converts from linear "
                                            "to your monitor's colorspace.") + QString::fromUtf8("</p>") );
    _imp->secondRowLayout->addWidget(_imp->viewerColorSpace);

    // SOLVFX: like Nuke, list the display/views of the OCIO config (e.g. "sRGB (ACES)").
    // Without a usable OCIO config, keep Natron's built-in display LUTs.
    {
        int defaultIndex = -1;
        if ( SolvfxOcioViewerShader::listDisplayViews(&_imp->ocioViews, &defaultIndex) ) {
            for (std::size_t i = 0; i < _imp->ocioViews.size(); ++i) {
                _imp->viewerColorSpace->addItem( QString::fromUtf8( _imp->ocioViews[i].label.c_str() ) );
            }
            _imp->viewerColorSpace->setCurrentIndex(defaultIndex);
        } else {
            _imp->viewerColorSpace->addItem( QString::fromUtf8("Linear(None)") );
            _imp->viewerColorSpace->addItem( QString::fromUtf8("sRGB") );
            _imp->viewerColorSpace->addItem( QString::fromUtf8("Rec.709") );
            _imp->viewerColorSpace->addItem( QString::fromUtf8("BT1886") );
            _imp->viewerColorSpace->setCurrentIndex(1);
        }
    }

    QPixmap pixCheckerboardEnabled, pixCheckerboardDisabld;
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_CHECKERBOARD_ENABLED, pixmapIconSize, &pixCheckerboardEnabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_CHECKERBOARD_DISABLED, pixmapIconSize, &pixCheckerboardDisabld);
    QIcon icCk;
    icCk.addPixmap(pixCheckerboardEnabled, QIcon::Normal, QIcon::On);
    icCk.addPixmap(pixCheckerboardDisabld, QIcon::Normal, QIcon::Off);
    _imp->checkerboardButton = new Button(icCk, QString(), _imp->secondSettingsRow);
    _imp->checkerboardButton->setFocusPolicy(Qt::NoFocus);
    _imp->checkerboardButton->setCheckable(true);
    _imp->checkerboardButton->setChecked(false);
    _imp->checkerboardButton->setDown(false);
    _imp->checkerboardButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("If checked, the viewer draws a checkerboard under input A instead of black (disabled under the wipe area and in stack modes)."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->checkerboardButton->setFixedSize(buttonSize);
    _imp->checkerboardButton->setIconSize(buttonIconSize);
    QObject::connect( _imp->checkerboardButton, SIGNAL(clicked(bool)), this, SLOT(onCheckerboardButtonClicked()) );
    _imp->secondRowLayout->addWidget(_imp->checkerboardButton);

    _imp->viewsComboBox = new ComboBox(_imp->secondSettingsRow);
    _imp->viewsComboBox->setToolTip( QString::fromUtf8("<p><b>") + tr("Active view:") + QString::fromUtf8("</b></p>") + tr(
                                         "Tells the viewer what view should be displayed.") );
    _imp->secondRowLayout->addWidget(_imp->viewsComboBox);
    _imp->viewsComboBox->hide();

    updateViewsMenu( gui->getApp()->getProject()->getProjectViewNames() );

    _imp->secondRowLayout->addStretch();

    QPixmap colorPickerpix;
    appPTR->getIcon(NATRON_PIXMAP_COLOR_PICKER, pixmapIconSize, &colorPickerpix);

    _imp->pickerButton = new Button(QIcon(colorPickerpix), QString(), _imp->secondSettingsRow);
    _imp->pickerButton->setFocusPolicy(Qt::NoFocus);
    _imp->pickerButton->setCheckable(true);
    _imp->pickerButton->setChecked(true);
    _imp->pickerButton->setDown(true);
    _imp->pickerButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Show/Hide information bar in the bottom of the viewer and if unchecked deactivate any active color picker."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->pickerButton->setFixedSize(buttonSize);
    _imp->pickerButton->setIconSize(buttonIconSize);
    QObject::connect( _imp->pickerButton, SIGNAL(clicked(bool)), this, SLOT(onPickerButtonClicked(bool)) );

    _imp->secondRowLayout->addWidget(_imp->pickerButton);

    // SOLVFX: Nuke-like exposure. Button shows the f-number (f/8 = gain 1),
    // slider in stops (log scale 1/64..64, 1 centered) with multiplier labels
    _imp->toggleGainButton->setIcon( QIcon() );
    _imp->toggleGainButton->setText( solvfxFStopLabel(0.) );
    _imp->toggleGainButton->setFixedSize( QSize( fm.horizontalAdvance( QString::fromUtf8("f/128") ) + TO_DPIX(10), buttonSize.height() ) );
    {
        std::vector<std::pair<double, QString> > ticks;
        const double gainTicks[] = { 1. / 64., 1. / 32., 1. / 16., 0.125, 0.25, 0.5, 1., 2., 4., 8., 16., 32., 64. };
        for (int i = 0; i < 13; ++i) {
            double v = gainTicks[i];
            QString label;
            if ( (v == 1. / 32.) || (v == 0.125) || (v == 1.) || (v == 2.) || (v == 8.) || (v == 64.) ) {
                label = QString::number(v);
            }
            ticks.push_back( std::make_pair(std::log(v) / M_LN2, label) );
        }
        _imp->gainSlider->setCustomTicks(ticks);
    }
    {
        std::vector<std::pair<double, QString> > ticks;
        const double gammaTicks[] = { 0., 0.1, 0.5, 1., 2., 3., 4. };
        for (int i = 0; i < 7; ++i) {
            ticks.push_back( std::make_pair( solvfxGammaToSliderPos(gammaTicks[i]), QString::number(gammaTicks[i]) ) );
        }
        _imp->gammaSlider->setCustomTicks(ticks);
    }

    // SOLVFX: f-stop step buttons around the gain field, like Nuke
    _imp->gainDownButton = new Button(QString::fromUtf8("\u25C0"), _imp->secondSettingsRow);
    _imp->gainDownButton->setFocusPolicy(Qt::NoFocus);
    _imp->gainDownButton->setFixedSize(buttonSize);
    _imp->gainDownButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Decrease the viewer gain by one f-stop."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    QObject::connect( _imp->gainDownButton, SIGNAL(clicked(bool)), this, SLOT(onGainStepDown()) );
    _imp->gainUpButton = new Button(QString::fromUtf8("\u25B6"), _imp->secondSettingsRow);
    _imp->gainUpButton->setFocusPolicy(Qt::NoFocus);
    _imp->gainUpButton->setFixedSize(buttonSize);
    _imp->gainUpButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Increase the viewer gain by one f-stop."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    QObject::connect( _imp->gainUpButton, SIGNAL(clicked(bool)), this, SLOT(onGainStepUp()) );

    // SOLVFX: viewer saturation (display only, never rendered)
    {
        QString satTt = NATRON_NAMESPACE::convertFromPlainText(tr("Viewer saturation: 0 is black and white, 1 is unchanged, 2 is double. "
                                                                   "Only affects the viewer display, never the render."), NATRON_NAMESPACE::WhiteSpaceNormal);
        // SOLVFX: "S" drawn as an icon (a text button gets clipped by the style padding)
        QIcon satIc;
        {
            const int px = TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE) * 2;
            for (int on = 0; on < 2; ++on) {
                QPixmap pm(px, px);
                pm.fill(Qt::transparent);
                QPainter p(&pm);
                p.setRenderHint(QPainter::Antialiasing, true);
                p.setRenderHint(QPainter::TextAntialiasing, true);
                QFont f = p.font();
                f.setBold(true);
                f.setPixelSize( (int)(px * 0.62) );
                p.setFont(f);
                p.setPen( on ? QColor(0xe0, 0x74, 0x3a) : QColor(0xc8, 0xc8, 0xc8) );
                p.drawText(QRect(0, 0, px, px), Qt::AlignCenter, QString::fromUtf8("S"));
                p.end();
                satIc.addPixmap(pm, QIcon::Normal, on ? QIcon::On : QIcon::Off);
            }
        }
        _imp->toggleSaturationButton = new Button(satIc, QString(), _imp->secondSettingsRow);
        _imp->toggleSaturationButton->setIconSize(buttonIconSize);
        _imp->toggleSaturationButton->setCheckable(true);
        _imp->toggleSaturationButton->setChecked(false);
        _imp->toggleSaturationButton->setDown(false);
        _imp->toggleSaturationButton->setFocusPolicy(Qt::NoFocus);
        _imp->toggleSaturationButton->setFixedSize(buttonSize);
        _imp->toggleSaturationButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Viewer saturation: switch between saturation=1.0 and user setting."), NATRON_NAMESPACE::WhiteSpaceNormal) );
        QObject::connect( _imp->toggleSaturationButton, SIGNAL(clicked(bool)), this, SLOT(onSaturationToggled(bool)) );

        _imp->saturationBox = new SpinBox(_imp->secondSettingsRow, SpinBox::eSpinBoxTypeDouble);
        _imp->saturationBox->setToolTip(satTt);
        _imp->saturationBox->setIncrement(0.1);
        _imp->saturationBox->setMinimum(0.);
        _imp->saturationBox->setValue(1.0);
        QObject::connect( _imp->saturationBox, SIGNAL(valueChanged(double)), this, SLOT(onSaturationSpinBoxValueChanged(double)) );

        _imp->saturationSlider = new ScaleSliderQWidget(0, 2, 1.0, false, ScaleSliderQWidget::eDataTypeDouble, getGui(), eScaleTypeLinear, _imp->secondSettingsRow);
        _imp->saturationSlider->setToolTip(satTt);
        QObject::connect( _imp->saturationSlider, SIGNAL(positionChanged(double)), this, SLOT(onSaturationSliderValueChanged(double)) );
    }

    // SOLVFX: Nuke-style layer/channel names (display only):
    // Color.RGBA -> rgba, depth.Z -> depth ; Color.A -> rgba.a, depth.Z -> depth.z
    _imp->layerChoice->setDisplayTextTransform([](const QString& t) -> QString {
        int dot = t.indexOf( QLatin1Char('.') );
        if (dot < 0) {
            return t;
        }
        QString plane = t.left(dot);
        QString chans = t.mid(dot + 1).toLower();
        if ( plane == QString::fromUtf8("Color") ) {
            if ( (chans == QString::fromUtf8("a")) || (chans == QString::fromUtf8("alpha")) ) {
                return QString::fromUtf8("alpha");
            }
            return chans; // rgba, rgb, xy
        }
        return plane.toLower();
    });
    _imp->alphaChannelChoice->setDisplayTextTransform([](const QString& t) -> QString {
        int dot = t.lastIndexOf( QLatin1Char('.') );
        if (dot < 0) {
            return t;
        }
        QString plane = t.left(dot);
        QString chan = t.mid(dot + 1).toLower();
        if ( plane == QString::fromUtf8("Color") ) {
            plane = QString::fromUtf8("rgba");
        }
        return plane.toLower() + QLatin1Char('.') + chan;
    });

    // SOLVFX: Nuke-style toolbar layout.
    // Row 1: channels | A, operation, B (centered) | zoom, center
    // Row 2: f-stop gain, gamma, saturation | render scale, RoI, lock, refresh, pause, LUT, checkerboard
    {
        QList<QWidget*> keep;
        keep << _imp->layerChoice << _imp->alphaChannelChoice << _imp->viewerChannels
             << _imp->zoomCombobox << _imp->syncViewerButton << _imp->centerViewerButton
             << _imp->clipToProjectFormatButton << _imp->fullFrameProcessingButton << _imp->enableViewerRoI
             << _imp->activateRenderScale << _imp->renderScaleCombo << _imp->refreshButton << _imp->pauseButton
             << _imp->firstInputLabel << _imp->firstInputImage << _imp->compositingOperatorLabel << _imp->compositingOperator
             << _imp->secondInputLabel << _imp->secondInputImage
             << _imp->toggleGainButton << _imp->gainBox << _imp->gainSlider << _imp->autoContrast
             << _imp->toggleGammaButton << _imp->gammaBox << _imp->gammaSlider
             << _imp->viewerColorSpace << _imp->checkerboardButton << _imp->viewsComboBox << _imp->pickerButton;
        QBoxLayout* rows[2] = { _imp->firstRowLayout, _imp->secondRowLayout };
        for (int r = 0; r < 2; ++r) {
            while ( QLayoutItem* item = rows[r]->takeAt(0) ) {
                QWidget* w = item->widget();
                if ( w && !keep.contains(w) ) {
                    w->deleteLater(); // old separators
                }
                delete item;
            }
        }

        QBoxLayout* l = _imp->firstRowLayout;
        l->addWidget(_imp->layerChoice);
        l->addWidget(_imp->alphaChannelChoice);
        l->addWidget(_imp->viewerChannels);
        l->addSpacing( TO_DPIX(6) );
        l->addWidget(_imp->viewerColorSpace); // SOLVFX: viewer process next to the channels, like Nuke
        l->addStretch();
        l->addWidget(_imp->firstInputLabel);
        l->addWidget(_imp->firstInputImage);
        l->addSpacing( TO_DPIX(4) );
        l->addWidget(_imp->compositingOperatorLabel);
        l->addWidget(_imp->compositingOperator);
        l->addSpacing( TO_DPIX(4) );
        l->addWidget(_imp->secondInputLabel);
        l->addWidget(_imp->secondInputImage);
        l->addStretch();
        l->addWidget(_imp->zoomCombobox);
        l->addWidget(_imp->centerViewerButton);
        // SOLVFX 3D: 2D / 3D switch (top right, like the view menu of other compositors); Tab toggles 2D / 3D
        _imp->solvViewMode = new ComboBox(_imp->firstSettingsRow);
        {
            const char* modes[8] = { "2D", "3D", "top", "bottom", "front", "back", "right", "left" };
            for (int i = 0; i < 8; ++i) {
                _imp->solvViewMode->addItem( QString::fromUtf8(modes[i]) );
            }
        }
        _imp->solvViewMode->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("2D image or 3D scene view (Tab toggles). In 3D: "
                                                                                  "X / Shift+X right / left, C / Shift+C top / bottom, "
                                                                                  "Z / Shift+Z front / back, V perspective, F frame, "
                                                                                  "H look through the selected camera."), NATRON_NAMESPACE::WhiteSpaceNormal) );
        _imp->solvViewMode->setFocusPolicy(Qt::NoFocus);
        QObject::connect( _imp->solvViewMode, SIGNAL(currentIndexChanged(int)), this, SLOT(onSolvViewModeChanged(int)) );
        l->addSpacing( TO_DPIX(4) );
        l->addWidget(_imp->solvViewMode);
        {
            QShortcut* tab = new QShortcut(QKeySequence(Qt::Key_Tab), this);
            tab->setContext(Qt::WidgetWithChildrenShortcut);
            QObject::connect( tab, SIGNAL(activated()), this, SLOT(toggleSolv3D()) );
        }

        // SOLVFX: the exposure / gamma / saturation sliders share all the free width
        // up to the right-side buttons (exposure gets the biggest share)
        {
            ScaleSliderQWidget* sliders[3] = { _imp->gainSlider, _imp->gammaSlider, _imp->saturationSlider };
            for (int i = 0; i < 3; ++i) {
                sliders[i]->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                sliders[i]->setMinimumWidth( TO_DPIX(70) );
            }
        }
        l = _imp->secondRowLayout;
        l->addWidget(_imp->toggleGainButton);
        l->addWidget(_imp->gainDownButton);
        l->addWidget(_imp->gainBox);
        l->addWidget(_imp->gainUpButton);
        l->addWidget(_imp->gainSlider, 4);
        l->addWidget(_imp->autoContrast);
        addSpacer(l);
        l->addWidget(_imp->toggleGammaButton);
        l->addWidget(_imp->gammaBox);
        l->addWidget(_imp->gammaSlider, 3);
        addSpacer(l);
        l->addWidget(_imp->toggleSaturationButton);
        l->addWidget(_imp->saturationBox);
        l->addWidget(_imp->saturationSlider, 3);
        l->addSpacing( TO_DPIX(10) );
        l->addWidget(_imp->activateRenderScale);
        l->addWidget(_imp->renderScaleCombo);
        l->addWidget(_imp->clipToProjectFormatButton);
        l->addWidget(_imp->fullFrameProcessingButton);
        l->addWidget(_imp->enableViewerRoI);
        l->addWidget(_imp->syncViewerButton);
        l->addWidget(_imp->refreshButton);
        l->addWidget(_imp->pauseButton);
        l->addSpacing( TO_DPIX(4) );
        l->addWidget(_imp->checkerboardButton);
        l->addWidget(_imp->viewsComboBox);
        l->addWidget(_imp->pickerButton);
    }
    /*=============================================*/

    /*OpenGL viewer*/
    _imp->viewerContainer = new QWidget(this);
    _imp->viewerLayout = new QHBoxLayout(_imp->viewerContainer);
    _imp->viewerLayout->setContentsMargins(0, 0, 0, 0);
    _imp->viewerLayout->setSpacing(0);

    _imp->viewerSubContainer = new QWidget(_imp->viewerContainer);
    //_imp->viewerSubContainer->setStyleSheet("background-color:black");
    _imp->viewerSubContainerLayout = new QVBoxLayout(_imp->viewerSubContainer);
    _imp->viewerSubContainerLayout->setContentsMargins(0, 0, 0, 0);
    _imp->viewerSubContainerLayout->setSpacing(1);


    // Info bars
    QString inputNames[2] = {
        QString::fromUtf8("A:"), QString::fromUtf8("B:")
    };
    for (int i = 0; i < 2; ++i) {
        _imp->infoWidget[i] = new InfoViewerWidget(inputNames[i], this);

    }

    // Viewer
    _imp->viewer = new ViewerGL(this);

    // Init viewer to project format
    {
        Format projectFormat;
        getGui()->getApp()->getProject()->getProjectDefaultFormat(&projectFormat);

        RectD canonicalFormat = projectFormat.toCanonicalFormat();
        for (int i = 0; i < 2; ++i) {
            _imp->viewer->setInfoViewer(_imp->infoWidget[i], i);
            _imp->viewer->setRegionOfDefinition(canonicalFormat, projectFormat.getPixelAspectRatio(), i);
            setInfoBarAndViewerResolution(projectFormat, canonicalFormat, projectFormat.getPixelAspectRatio(), i);
        }
        _imp->viewer->resetWipeControls();
    }

    _imp->viewerSubContainerLayout->addWidget(_imp->viewer);
    for (int i = 0; i < 2; ++i) {
        _imp->viewerSubContainerLayout->addWidget(_imp->infoWidget[i]);
        if (i == 1) {
            _imp->infoWidget[i]->hide();
        }
    }


    _imp->viewerLayout->addWidget(_imp->viewerSubContainer);

    _imp->mainLayout->addWidget(_imp->viewerContainer);
    /*=============================================*/

    /*=============================================*/

    /*Player buttons*/
    _imp->playerButtonsContainer = new QWidget(this);
    _imp->playerLayout = new QHBoxLayout(_imp->playerButtonsContainer);
    _imp->playerLayout->setSpacing(0);
    _imp->playerLayout->setContentsMargins(0, 0, 0, 0);
    if ( SolvfxTheme::modernPanels() ) {
        // SOLVFX modern: the transport row breathes and has the same soft shade as the toolbar
        _imp->playerLayout->setContentsMargins( TO_DPIX(6), TO_DPIY(3), TO_DPIX(6), TO_DPIY(3) );
        _imp->playerLayout->setSpacing( TO_DPIX(4) );
        _imp->playerButtonsContainer->setObjectName( QString::fromUtf8("SolvfxPlayerBar") );
        _imp->playerButtonsContainer->setAttribute(Qt::WA_StyledBackground, true);
    }
    _imp->playerButtonsContainer->setLayout(_imp->playerLayout);

    _imp->currentFrameBox = new SpinBox(_imp->playerButtonsContainer, SpinBox::eSpinBoxTypeInt);
    _imp->currentFrameBox->setValue(0);
    _imp->currentFrameBox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);
    _imp->currentFrameBox->setToolTip( QString::fromUtf8("<p><b>") + tr("Current frame number") + QString::fromUtf8("</b></p>") );

    _imp->firstFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->firstFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->firstFrame_Button->setFixedSize(buttonSize);
    _imp->firstFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerFirst, "<p>" + tr("First frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->firstFrame_Button);


    _imp->previousKeyFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->previousKeyFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->previousKeyFrame_Button->setFixedSize(buttonSize);
    _imp->previousKeyFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevKF, "<p>" + tr("Previous Keyframe").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->previousKeyFrame_Button);


    _imp->previousFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->previousFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->previousFrame_Button->setFixedSize(buttonSize);
    _imp->previousFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevious, "<p>" + tr("Previous frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->previousFrame_Button);


    _imp->play_Backward_Button = new Button(_imp->playerButtonsContainer);
    _imp->play_Backward_Button->setFocusPolicy(Qt::NoFocus);
    _imp->play_Backward_Button->setFixedSize(buttonSize);
    _imp->play_Backward_Button->setIconSize(buttonIconSize);
    {
        std::list<std::string> actions;
        actions.push_back(kShortcutIDActionPlayerBackward);
        actions.push_back(kShortcutIDActionPlayerStop);
        setToolTipWithShortcut2(kShortcutGroupPlayer, actions, "<p>" + tr("Play backward").toStdString() + "</p>" +
                                "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b> " +
                                tr("(%2 to stop)").toStdString() + "</p>", _imp->play_Backward_Button);
    }
    _imp->play_Backward_Button->setCheckable(true);
    _imp->play_Backward_Button->setDown(false);

    _imp->play_Forward_Button = new Button(_imp->playerButtonsContainer);
    _imp->play_Forward_Button->setFocusPolicy(Qt::NoFocus);
    _imp->play_Forward_Button->setFixedSize(buttonSize);
    _imp->play_Forward_Button->setIconSize(buttonIconSize);
    {
        std::list<std::string> actions;
        actions.push_back(kShortcutIDActionPlayerForward);
        actions.push_back(kShortcutIDActionPlayerStop);
        setToolTipWithShortcut2(kShortcutGroupPlayer, actions, "<p>" + tr("Play forward").toStdString() + "</p>" +
                                "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b> " +
                                tr("(%2 to stop)").toStdString() + "</p>", _imp->play_Forward_Button);
    }
    _imp->play_Forward_Button->setCheckable(true);
    _imp->play_Forward_Button->setDown(false);


    _imp->nextFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->nextFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->nextFrame_Button->setFixedSize(buttonSize);
    _imp->nextFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerNext, "<p>" + tr("Next frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->nextFrame_Button);


    _imp->nextKeyFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->nextKeyFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->nextKeyFrame_Button->setFixedSize(buttonSize);
    _imp->nextKeyFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerNextKF, "<p>" + tr("Next Keyframe").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->nextKeyFrame_Button);


    _imp->lastFrame_Button = new Button(_imp->playerButtonsContainer);
    _imp->lastFrame_Button->setFocusPolicy(Qt::NoFocus);
    _imp->lastFrame_Button->setFixedSize(buttonSize);
    _imp->lastFrame_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerLast, "<p>" + tr("Last Frame").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->lastFrame_Button);


    _imp->previousIncrement_Button = new Button(_imp->playerButtonsContainer);
    _imp->previousIncrement_Button->setFocusPolicy(Qt::NoFocus);
    _imp->previousIncrement_Button->setFixedSize(buttonSize);
    _imp->previousIncrement_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevIncr, "<p>" + tr("Previous Increment").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->previousIncrement_Button);


    _imp->incrementSpinBox = new SpinBox(_imp->playerButtonsContainer);
    _imp->incrementSpinBox->setValue(10);
    _imp->incrementSpinBox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);
    _imp->incrementSpinBox->setToolTip( QString::fromUtf8("<p><b>") + tr("Frame increment:") + QString::fromUtf8("</b></p>") + tr(
                                            "The previous/next increment buttons step"
                                            " with this increment.") );


    _imp->nextIncrement_Button = new Button(_imp->playerButtonsContainer);
    _imp->nextIncrement_Button->setFocusPolicy(Qt::NoFocus);
    _imp->nextIncrement_Button->setFixedSize(buttonSize);
    _imp->nextIncrement_Button->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerNextIncr, "<p>" + tr("Next Increment").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->nextIncrement_Button);

    _imp->playBackInputButton = new Button(_imp->playerButtonsContainer);
    _imp->playBackInputButton->setFocusPolicy(Qt::NoFocus);
    _imp->playBackInputButton->setFixedSize(buttonSize);
    _imp->playBackInputButton->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackIn, "<p>" + tr("Set the playback in point at the current frame.").toStdString() + "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->playBackInputButton);

    _imp->playBackOutputButton = new Button(_imp->playerButtonsContainer);
    _imp->playBackOutputButton->setFocusPolicy(Qt::NoFocus);
    _imp->playBackOutputButton->setFixedSize(buttonSize);
    _imp->playBackOutputButton->setIconSize(buttonIconSize);
    setToolTipWithShortcut(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackOut, "<p>" + tr("Set the playback out point at the current frame.").toStdString() + "</p>" + "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->playBackOutputButton);

    _imp->playBackInputSpinbox = new SpinBox(_imp->playerButtonsContainer);
    _imp->playBackInputSpinbox->setToolTip( tr("The playback in point") );
    _imp->playBackInputSpinbox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);

    _imp->playBackOutputSpinbox = new SpinBox(_imp->playerButtonsContainer);
    _imp->playBackOutputSpinbox->setToolTip( tr("The playback out point") );
    _imp->playBackOutputSpinbox->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);

    _imp->playbackMode_Button = new Button(_imp->playerButtonsContainer);
    _imp->playbackMode_Button->setFocusPolicy(Qt::NoFocus);
    _imp->playbackMode_Button->setFixedSize(buttonSize);
    _imp->playbackMode_Button->setIconSize(buttonIconSize);
    _imp->playbackMode_Button->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Behaviour to adopt when the playback hit the end of the range: loop,bounce or stop."), NATRON_NAMESPACE::WhiteSpaceNormal) );


    TimeLinePtr timeline = getGui()->getApp()->getTimeLine();
    QPixmap tripleSyncUnlockPix, tripleSyncLockedPix;
    appPTR->getIcon(NATRON_PIXMAP_UNLOCKED, pixmapIconSize, &tripleSyncUnlockPix);
    appPTR->getIcon(NATRON_PIXMAP_LOCKED, pixmapIconSize, &tripleSyncLockedPix);

    QIcon tripleSyncIc;
    tripleSyncIc.addPixmap(tripleSyncUnlockPix, QIcon::Normal, QIcon::Off);
    tripleSyncIc.addPixmap(tripleSyncLockedPix, QIcon::Normal, QIcon::On);
    _imp->tripleSyncButton = new Button(tripleSyncIc, QString(), _imp->playerButtonsContainer);
    _imp->tripleSyncButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("When activated, the timeline frame-range is synchronized with the Dope Sheet and the Curve Editor."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _imp->tripleSyncButton->setCheckable(true);
    _imp->tripleSyncButton->setChecked(false);
    _imp->tripleSyncButton->setFixedSize(buttonSize);
    _imp->tripleSyncButton->setIconSize(buttonIconSize);
    QObject:: connect( _imp->tripleSyncButton, SIGNAL(toggled(bool)),
                       this, SLOT(toggleTripleSync(bool)) );


    _imp->canEditFpsBox = new QCheckBox(_imp->playerButtonsContainer);

    QString canEditFpsBoxTT = NATRON_NAMESPACE::convertFromPlainText(tr("When unchecked, the playback frame rate is automatically set from "
                                                                " the Viewer A input.  "
                                                                "When checked, the user setting is used.")
                                                             , NATRON_NAMESPACE::WhiteSpaceNormal);

    _imp->canEditFpsBox->setFixedSize(buttonSize);
    //_imp->canEditFpsBox->setIconSize(buttonIconSize);
    _imp->canEditFpsBox->setToolTip(canEditFpsBoxTT);
    _imp->canEditFpsBox->setChecked(!_imp->fpsLocked);
    QObject::connect( _imp->canEditFpsBox, SIGNAL(clicked(bool)), this, SLOT(onCanSetFPSClicked(bool)) );

    _imp->canEditFpsLabel = new ClickableLabel(tr("fps:"), _imp->playerButtonsContainer);
    QObject::connect( _imp->canEditFpsLabel, SIGNAL(clicked(bool)), this, SLOT(onCanSetFPSLabelClicked(bool)) );
    _imp->canEditFpsLabel->setToolTip(canEditFpsBoxTT);
    //_imp->canEditFpsLabel->setFont(font);


    _imp->fpsBox = new SpinBox(_imp->playerButtonsContainer, SpinBox::eSpinBoxTypeDouble);
    _imp->fpsBox->setEnabled(!_imp->fpsLocked);
    _imp->fpsBox->decimals(1);
    _imp->userFps = 24.;
    _imp->fpsBox->setValue(_imp->userFps);
    _imp->fpsBox->setIncrement(0.1);
    _imp->fpsBox->setToolTip( QString::fromUtf8("<p><b>") + tr("fps:") + QString::fromUtf8("</b></p>") + tr(
                                  "Viewer playback framerate, in frames per second.") );

    _imp->timeFormat = new ComboBox(_imp->playerButtonsContainer);
    _imp->timeFormat->addItem(tr("TC"), QIcon(), QKeySequence(), tr("Timecode") );
    _imp->timeFormat->addItem(tr("TF"), QIcon(), QKeySequence(), tr("Timeline Frames") );
    _imp->timeFormat->setCurrentIndex_no_emit(1);
    _imp->timeFormat->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Set the time display format.")
                                                                         , NATRON_NAMESPACE::WhiteSpaceNormal));
    const QSize timeFormatSize( TO_DPIX(NATRON_LARGE_BUTTON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_SIZE) );
    _imp->timeFormat->setFixedSize(timeFormatSize);

    QPixmap pixFreezeEnabled, pixFreezeDisabled;
    appPTR->getIcon(NATRON_PIXMAP_FREEZE_ENABLED, &pixFreezeEnabled);
    appPTR->getIcon(NATRON_PIXMAP_FREEZE_DISABLED, &pixFreezeDisabled);
    QIcon icFreeze;
    icFreeze.addPixmap(pixFreezeEnabled, QIcon::Normal, QIcon::On);
    icFreeze.addPixmap(pixFreezeDisabled, QIcon::Normal, QIcon::Off);
    _imp->turboButton = new Button(icFreeze, QString(), _imp->playerButtonsContainer);
    _imp->turboButton->setCheckable(true);
    _imp->turboButton->setChecked(false);
    _imp->turboButton->setDown(false);
    _imp->turboButton->setFixedSize(buttonSize);
    _imp->turboButton->setIconSize(buttonIconSize);
    _imp->turboButton->setToolTip( QString::fromUtf8("<p><b>") + tr("Turbo mode:") + QString::fromUtf8("</p></b><p>") +
                                   tr("When checked, only the viewer is redrawn during playback, "
                                      "for maximum efficiency.") + QString::fromUtf8("</p>") );
    _imp->turboButton->setFocusPolicy(Qt::NoFocus);
    QObject::connect( _imp->turboButton, SIGNAL (clicked(bool)), getGui(), SLOT(onFreezeUIButtonClicked(bool)) );
    QPixmap pixFirst;
    QPixmap pixPrevKF;
    QPixmap pixRewindDisabled;
    QPixmap pixBack1;
    QPixmap pixStop;
    QPixmap pixForward1;
    QPixmap pixPlayDisabled;
    QPixmap pixNextKF;
    QPixmap pixLast;
    QPixmap pixPrevIncr;
    QPixmap pixNextIncr;
    QPixmap pixRefresh;
    QPixmap pixRefreshActive;
    QPixmap pixCenterViewer;
    QPixmap pixLoopMode;
    QPixmap pixClipToProjectEnabled;
    QPixmap pixClipToProjectDisabled;
    QPixmap pixViewerRoIEnabled;
    QPixmap pixViewerRoIDisabled;
    QPixmap pixViewerRs;
    QPixmap pixViewerRsChecked;
    QPixmap pixInpoint;
    QPixmap pixOutPoint;
    QPixmap pixPauseEnabled;
    QPixmap pixPauseDisabled;
    QPixmap pixFullFrameOn;
    QPixmap pixFullFrameOff;

    appPTR->getIcon(NATRON_PIXMAP_PLAYER_FIRST_FRAME, &pixFirst);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_PREVIOUS_KEY, &pixPrevKF);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_REWIND_DISABLED, &pixRewindDisabled);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_PREVIOUS, &pixBack1);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_STOP_ENABLED, &pixStop);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_NEXT, &pixForward1);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_PLAY_DISABLED, &pixPlayDisabled);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_NEXT_KEY, &pixNextKF);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_LAST_FRAME, &pixLast);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_PREVIOUS_INCR, &pixPrevIncr);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_NEXT_INCR, &pixNextIncr);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_REFRESH, &pixRefresh);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_REFRESH_ACTIVE, &pixRefreshActive);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_CENTER, &pixCenterViewer);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_LOOP_MODE, &pixLoopMode);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_CLIP_TO_PROJECT_ENABLED, &pixClipToProjectEnabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_CLIP_TO_PROJECT_DISABLED, &pixClipToProjectDisabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_ROI_ENABLED, &pixViewerRoIEnabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_ROI_DISABLED, &pixViewerRoIDisabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_RENDER_SCALE, &pixViewerRs);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_RENDER_SCALE_CHECKED, &pixViewerRsChecked);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_TIMELINE_IN, &pixInpoint);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_TIMELINE_OUT, &pixOutPoint);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_PAUSE_DISABLED, &pixPauseDisabled);
    appPTR->getIcon(NATRON_PIXMAP_PLAYER_PAUSE_ENABLED, &pixPauseEnabled);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_FULL_FRAME_OFF, &pixFullFrameOff);
    appPTR->getIcon(NATRON_PIXMAP_VIEWER_FULL_FRAME_ON, &pixFullFrameOn);

    _imp->firstFrame_Button->setIcon( QIcon(pixFirst) );
    _imp->previousKeyFrame_Button->setIcon( QIcon(pixPrevKF) );

    QIcon icRewind;
    icRewind.addPixmap(pixStop, QIcon::Normal, QIcon::On);
    icRewind.addPixmap(pixRewindDisabled, QIcon::Normal, QIcon::Off);
    _imp->play_Backward_Button->setIcon( icRewind );
    _imp->previousFrame_Button->setIcon( QIcon(pixBack1) );
    _imp->nextFrame_Button->setIcon( QIcon(pixForward1) );

    QIcon icPlay;
    icPlay.addPixmap(pixStop, QIcon::Normal, QIcon::On);
    icPlay.addPixmap(pixPlayDisabled, QIcon::Normal, QIcon::Off);
    _imp->play_Forward_Button->setIcon( icPlay );
    _imp->nextKeyFrame_Button->setIcon( QIcon(pixNextKF) );
    _imp->lastFrame_Button->setIcon( QIcon(pixLast) );
    _imp->previousIncrement_Button->setIcon( QIcon(pixPrevIncr) );
    _imp->nextIncrement_Button->setIcon( QIcon(pixNextIncr) );
    _imp->iconRefreshOff = QIcon(pixRefresh);
    _imp->iconRefreshOn = QIcon(pixRefreshActive);
    _imp->refreshButton->setIcon(_imp->iconRefreshOff);
    _imp->centerViewerButton->setIcon( QIcon(pixCenterViewer) );
    _imp->playbackMode_Button->setIcon( QIcon(pixLoopMode) );
    _imp->playBackInputButton->setIcon( QIcon(pixInpoint) );
    _imp->playBackOutputButton->setIcon( QIcon(pixOutPoint) );

    QIcon icClip;
    icClip.addPixmap(pixClipToProjectEnabled, QIcon::Normal, QIcon::On);
    icClip.addPixmap(pixClipToProjectDisabled, QIcon::Normal, QIcon::Off);
    _imp->clipToProjectFormatButton->setIcon(icClip);

    QIcon icfullFrame;
    icfullFrame.addPixmap(pixFullFrameOn, QIcon::Normal, QIcon::On);
    icfullFrame.addPixmap(pixFullFrameOff, QIcon::Normal, QIcon::Off);
    _imp->fullFrameProcessingButton->setIcon(icfullFrame);

    QIcon icRoI;
    icRoI.addPixmap(pixViewerRoIEnabled, QIcon::Normal, QIcon::On);
    icRoI.addPixmap(pixViewerRoIDisabled, QIcon::Normal, QIcon::Off);
    _imp->enableViewerRoI->setIcon(icRoI);

    QIcon icViewerRs;
    icViewerRs.addPixmap(pixViewerRs, QIcon::Normal, QIcon::Off);
    icViewerRs.addPixmap(pixViewerRsChecked, QIcon::Normal, QIcon::On);
    _imp->activateRenderScale->setIcon(icViewerRs);

    QIcon icPauseViewer;
    icPauseViewer.addPixmap(pixPauseDisabled, QIcon::Normal, QIcon::Off);
    icPauseViewer.addPixmap(pixPauseEnabled, QIcon::Normal, QIcon::On);
    _imp->pauseButton->setIcon(icPauseViewer);

    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionFitViewer, "<p>" +
                           tr("Scales the image so it doesn't exceed the size of the viewer and centers it.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->centerViewerButton);

    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionClipEnabled, "<p>" +
                           tr("Clips the portion of the image displayed "
                              "on the viewer to the input stream format.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->clipToProjectFormatButton);

    setToolTipWithShortcut(kShortcutGroupViewer, kShortcutIDActionFullFrameProc, "<p>" +
                           tr("When checked, the viewer will render the image in its entirety and not just the visible portion.").toStdString() + "</p>" +
                           "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>", _imp->fullFrameProcessingButton);


    std::list<std::string> roiActions;
    roiActions.push_back(kShortcutIDActionROIEnabled);
    roiActions.push_back(kShortcutIDActionNewROI);
    setToolTipWithShortcut2(kShortcutGroupViewer, roiActions, "<p>" +
                            tr("When active, enables the region of interest that limits"
                               " the portion of the viewer that is kept updated.").toStdString() + "</p>" +
                            "<p><b>" + tr("Keyboard shortcut: %1").toStdString() + "</b></p>" +
                            "<p>" + tr("Press %2 to activate and drag a new region.").toStdString() + "</p>", _imp->enableViewerRoI);


    _imp->playerLayout->addWidget(_imp->playBackInputButton);
    _imp->playerLayout->addWidget(_imp->playBackInputSpinbox);

    _imp->playerLayout->addStretch();

    _imp->playerLayout->addWidget(_imp->canEditFpsBox);
    _imp->playerLayout->addSpacing( TO_DPIX(5) );
    _imp->playerLayout->addWidget(_imp->canEditFpsLabel);
    _imp->playerLayout->addWidget(_imp->fpsBox);
    _imp->playerLayout->addWidget(_imp->timeFormat);
    _imp->playerLayout->addWidget(_imp->turboButton);
    _imp->playerLayout->addWidget(_imp->playbackMode_Button);
    _imp->playerLayout->addSpacing( TO_DPIX(10) );
    _imp->playerLayout->addWidget(_imp->tripleSyncButton);

    _imp->playerLayout->addStretch();

    _imp->playerLayout->addWidget(_imp->firstFrame_Button);
    _imp->playerLayout->addWidget(_imp->play_Backward_Button);
    _imp->playerLayout->addWidget(_imp->currentFrameBox);
    _imp->playerLayout->addWidget(_imp->play_Forward_Button);
    _imp->playerLayout->addWidget(_imp->lastFrame_Button);

    _imp->playerLayout->addSpacing( TO_DPIX(10) );

    _imp->playerLayout->addWidget(_imp->previousFrame_Button);
    _imp->playerLayout->addWidget(_imp->nextFrame_Button);

    _imp->playerLayout->addSpacing( TO_DPIX(10) );

    _imp->playerLayout->addWidget(_imp->previousKeyFrame_Button);
    _imp->playerLayout->addWidget(_imp->nextKeyFrame_Button);
    _imp->playerLayout->addSpacing( TO_DPIX(10) );

    _imp->playerLayout->addWidget(_imp->previousIncrement_Button);
    _imp->playerLayout->addWidget(_imp->incrementSpinBox);
    _imp->playerLayout->addWidget(_imp->nextIncrement_Button);
    _imp->playerLayout->addSpacing( TO_DPIX(10) );


    _imp->playerLayout->addStretch();
    _imp->playerLayout->addStretch();

    _imp->playerLayout->addWidget(_imp->playBackOutputSpinbox);
    _imp->playerLayout->addWidget(_imp->playBackOutputButton);


    /*=================================================*/

    /*frame seeker*/
    _imp->timeLineGui = new TimeLineGui(node, timeline, getGui(), this);
    QObject::connect( _imp->timeLineGui, SIGNAL(boundariesChanged(SequenceTime,SequenceTime)),
                      this, SLOT(onTimelineBoundariesChanged(SequenceTime,SequenceTime)) );
    QObject::connect( gui->getApp()->getProject().get(), SIGNAL(frameRangeChanged(int,int)), _imp->timeLineGui, SLOT(onProjectFrameRangeChanged(int,int)) );
    QObject::connect( _imp->timeFormat, SIGNAL(currentIndexChanged(int)), _imp->timeLineGui, SLOT(onTimeFormatChanged(int)) );
    _imp->timeLineGui->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    // SOLVFX 3.3: room above the playhead so the current frame number isn't clipped
    _imp->timeLineGui->setMinimumHeight( TO_DPIY(48) ); // SOLVFX: compact (was 58), room for the frame number
    _imp->timeLineGui->setMaximumHeight( TO_DPIY(50) );

    // SOLVFX: Nuke-style layout. Transport row on top, then the timeline row:
    // range dropdown | in point | timeline | out point
    {
        // rebuild the transport row
        QList<QWidget*> keep;
        keep << _imp->currentFrameBox << _imp->tripleSyncButton
             << _imp->firstFrame_Button << _imp->previousKeyFrame_Button << _imp->play_Backward_Button << _imp->previousFrame_Button
             << _imp->nextFrame_Button << _imp->play_Forward_Button << _imp->nextKeyFrame_Button << _imp->lastFrame_Button
             << _imp->previousIncrement_Button << _imp->incrementSpinBox << _imp->nextIncrement_Button
             << _imp->canEditFpsBox << _imp->canEditFpsLabel << _imp->fpsBox << _imp->timeFormat << _imp->playbackMode_Button
             << _imp->turboButton
             << _imp->playBackInputButton << _imp->playBackInputSpinbox << _imp->playBackOutputSpinbox << _imp->playBackOutputButton;
        while ( QLayoutItem* item = _imp->playerLayout->takeAt(0) ) {
            QWidget* w = item->widget();
            if ( w && !keep.contains(w) ) {
                w->deleteLater();
            }
            delete item;
        }
        QBoxLayout* l = _imp->playerLayout;
        l->setSpacing( TO_DPIX(4) ); // SOLVFX: gap between playback buttons
        {
            // SOLVFX 3.3: wider playback buttons and fields (were cramped)
            const QSize transportSize( TO_DPIX(36), TO_DPIY(28) ); // SOLVFX: +50% (was 24x19)
            QWidget* transport[] = {
                _imp->firstFrame_Button, _imp->previousKeyFrame_Button, _imp->play_Backward_Button, _imp->previousFrame_Button,
                _imp->nextFrame_Button, _imp->play_Forward_Button, _imp->nextKeyFrame_Button, _imp->lastFrame_Button,
                _imp->previousIncrement_Button, _imp->nextIncrement_Button, _imp->playbackMode_Button, _imp->turboButton,
                _imp->tripleSyncButton
            };
            for (QWidget* w : transport) {
                if (w) {
                    w->setFixedSize(transportSize);
                    if ( QAbstractButton* b = qobject_cast<QAbstractButton*>(w) ) {
                        b->setIconSize( QSize( TO_DPIX(20), TO_DPIY(20) ) ); // SOLVFX: +50%
                    }
                }
            }
            QWidget* fields[] = { _imp->currentFrameBox, _imp->incrementSpinBox, _imp->fpsBox };
            for (QWidget* w : fields) {
                if (w) {
                    w->setMinimumWidth( TO_DPIX(44) );
                    w->setFixedHeight( TO_DPIY(19) );
                }
            }
        }
        // SOLVFX: Nuke layout. Row 1 = timeline (in | ruler | out), row 2 = transport:
        // fps TF range loop | I |< <key << < [frame] > >> key> >| O | -inc+ | sync turbo
        _imp->timelineRow = new QWidget(this);
        QHBoxLayout* tl = new QHBoxLayout(_imp->timelineRow);
        tl->setContentsMargins(0, 0, 0, 0);
        tl->setSpacing(0);

        _imp->timelineRangeCombo = new ComboBox(_imp->playerButtonsContainer);
        _imp->timelineRangeCombo->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Frame range shown by the timeline: the project range (Global), "
                                                                                       "the range of the viewer input (Input), the in / out points (In/Out) or a range picked with middle-drag on the timeline (Visible, "
                                                                                       "middle click toggles it). I / O set the playback in / out points, "
                                                                                       "Alt+I / Alt+O / Alt+U clear them."), NATRON_NAMESPACE::WhiteSpaceNormal) );
        _imp->timelineRangeCombo->addItem( tr("Global") );
        _imp->timelineRangeCombo->addItem( tr("Input") );
        _imp->timelineRangeCombo->addItem( tr("In/Out") );
        _imp->timelineRangeCombo->addItem( tr("Visible") );
        _imp->timelineRangeCombo->setCurrentIndex_no_emit(0);
        QObject::connect( _imp->timelineRangeCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onTimelineRangeModeChanged(int)) );
        // SOLVFX: Input mode follows upstream changes (e.g. a FrameRange enabled / disabled)
        {
            QTimer* poll = new QTimer(this);
            poll->setInterval(400);
            QObject::connect( poll, SIGNAL(timeout()), this, SLOT(solvfxPollModeRange()) );
            poll->start();
        }

        tl->addWidget(_imp->playBackInputSpinbox, 0, Qt::AlignVCenter);
        tl->addSpacing( TO_DPIX(4) );
        tl->addWidget(_imp->timeLineGui, 1);
        tl->addSpacing( TO_DPIX(4) );
        tl->addWidget(_imp->playBackOutputSpinbox, 0, Qt::AlignVCenter);
        // clear in / out points (Alt+U)
        _imp->solvfxClearInOutButton = new Button( QString::fromUtf8("\u2715"), _imp->timelineRow );
        _imp->solvfxClearInOutButton->setFocusPolicy(Qt::NoFocus);
        _imp->solvfxClearInOutButton->setFixedSize( TO_DPIX(16), TO_DPIY(16) );
        _imp->solvfxClearInOutButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Clear the in / out points: playback uses the range the timeline shows (Alt+U)."), NATRON_NAMESPACE::WhiteSpaceNormal) );
        _imp->solvfxClearInOutButton->setEnabled(false);
        QObject::connect( _imp->solvfxClearInOutButton, SIGNAL(clicked()), this, SLOT(onSolvfxClearInOutClicked()) );
        tl->addWidget(_imp->solvfxClearInOutButton, 0, Qt::AlignVCenter);

        l->setContentsMargins( TO_DPIX(2), TO_DPIY(1), TO_DPIX(2), TO_DPIY(2) );
        l->addWidget(_imp->canEditFpsBox);
        l->addWidget(_imp->canEditFpsLabel);
        l->addWidget(_imp->fpsBox);
        l->addWidget(_imp->timeFormat);
        l->addWidget(_imp->timelineRangeCombo);
        l->addWidget(_imp->playbackMode_Button);
        l->addStretch();
        l->addWidget(_imp->playBackInputButton);
        l->addWidget(_imp->firstFrame_Button);
        l->addWidget(_imp->previousKeyFrame_Button);
        // SOLVFX: Nuke order, play buttons next to the frame, step buttons outside
        l->addWidget(_imp->previousFrame_Button);
        l->addWidget(_imp->play_Backward_Button);
        l->addWidget(_imp->currentFrameBox);
        l->addWidget(_imp->play_Forward_Button);
        l->addWidget(_imp->nextFrame_Button);
        l->addWidget(_imp->nextKeyFrame_Button);
        l->addWidget(_imp->lastFrame_Button);
        l->addWidget(_imp->playBackOutputButton);
        l->addSpacing( TO_DPIX(8) );
        l->addWidget(_imp->previousIncrement_Button);
        l->addWidget(_imp->incrementSpinBox);
        l->addWidget(_imp->nextIncrement_Button);
        l->addStretch();
        l->addWidget(_imp->tripleSyncButton);
        l->addWidget(_imp->turboButton);

        _imp->mainLayout->addSpacing( TO_DPIY(2) );
        _imp->mainLayout->addWidget(_imp->timelineRow);
        _imp->mainLayout->addWidget(_imp->playerButtonsContainer);
    }

    double leftBound, rightBound;
    gui->getApp()->getFrameRange(&leftBound, &rightBound);
    _imp->timeLineGui->setBoundaries(leftBound, rightBound);
    onTimelineBoundariesChanged(leftBound, rightBound);
    _imp->timeLineGui->setFrameRangeEdited(false);
    /*================================================*/


    /*slots & signals*/

    manageTimelineSlot(false, timeline);
    QObject::connect( _imp->nextKeyFrame_Button, SIGNAL(clicked(bool)), getGui()->getApp().get(), SLOT(goToNextKeyframe()) );
    QObject::connect( _imp->previousKeyFrame_Button, SIGNAL(clicked(bool)), getGui()->getApp().get(), SLOT(goToPreviousKeyframe()) );
    NodePtr wrapperNode = _imp->viewerNode->getNode();
    RenderEnginePtr engine = _imp->viewerNode->getRenderEngine();
    QObject::connect( _imp->viewerNode, SIGNAL(renderStatsAvailable(int,ViewIdx,double,RenderStatsMap)),
                      this, SLOT(onRenderStatsAvailable(int,ViewIdx,double,RenderStatsMap)) );
    QObject::connect( wrapperNode.get(), SIGNAL(inputChanged(int)), this, SLOT(onInputChanged(int)) );
    QObject::connect( wrapperNode.get(), SIGNAL(inputLabelChanged(int,QString)), this, SLOT(onInputNameChanged(int,QString)) );
    QObject::connect( _imp->viewerNode, SIGNAL(clipPreferencesChanged()), this, SLOT(onClipPreferencesChanged()) );
    QObject::connect( _imp->viewerNode, SIGNAL(availableComponentsChanged()), this, SLOT(onAvailableComponentsChanged()) );
    InspectorNode* isInspector = dynamic_cast<InspectorNode*>( wrapperNode.get() );
    if (isInspector) {
        QObject::connect( isInspector, SIGNAL(activeInputsChanged()), this, SLOT(onActiveInputsChanged()) );
    }
    QObject::connect( _imp->viewerColorSpace, SIGNAL(currentIndexChanged(int)), this,
                      SLOT(onColorSpaceComboBoxChanged(int)) );
    if ( !_imp->ocioViews.empty() ) {
        // apply the config's default view once everything is set up
        QTimer::singleShot( 0, this, SLOT(applyViewerColorSpace()) );

        // SOLVFX: when the OCIO config file changes, refresh the display / view list (no restart needed)
        const QString cfg = QString::fromLocal8Bit( qgetenv("OCIO") );
        if ( !cfg.isEmpty() && QFile::exists(cfg) ) {
            QFileSystemWatcher* watcher = new QFileSystemWatcher(QStringList() << cfg, this);
            QObject::connect( watcher, &QFileSystemWatcher::fileChanged, this, [this, watcher, cfg](const QString&) {
                // editors often replace the file: wait a bit, watch it again, then reload
                QTimer::singleShot( 500, this, [this, watcher, cfg]() {
                    if ( !watcher->files().contains(cfg) && QFile::exists(cfg) ) {
                        watcher->addPath(cfg);
                    }
                    std::vector<SolvfxOcioViewerShader::DisplayView> views;
                    int defIndex = -1;
                    if ( !SolvfxOcioViewerShader::listDisplayViews(&views, &defIndex) || views.empty() ) {
                        return;
                    }
                    const QString cur = _imp->viewerColorSpace->getCurrentIndexText();
                    _imp->viewerColorSpace->blockSignals(true);
                    _imp->viewerColorSpace->clear();
                    int index = (defIndex >= 0) ? defIndex : 0;
                    for (std::size_t i = 0; i < views.size(); ++i) {
                        const QString label = QString::fromUtf8( views[i].label.c_str() );
                        _imp->viewerColorSpace->addItem(label);
                        if (label == cur) {
                            index = (int)i;
                        }
                    }
                    _imp->ocioViews = views;
                    _imp->viewerColorSpace->setCurrentIndex_no_emit(index);
                    _imp->viewerColorSpace->blockSignals(false);
                    _imp->viewer->setOcioDisplayView( std::string(), std::string() ); // force a rebuild from the new config
                    onColorSpaceComboBoxChanged(index);
                } );
            } );
        }
    }
    QObject::connect( _imp->zoomCombobox, SIGNAL(currentIndexChanged(int)), this, SLOT(onZoomComboboxCurrentIndexChanged(int)) );
    QObject::connect( _imp->viewer, SIGNAL(zoomChanged(int)), this, SLOT(updateZoomComboBox(int)) );
    QObject::connect( _imp->gainBox, SIGNAL(valueChanged(double)), this, SLOT(onGainSpinBoxValueChanged(double)) );
    QObject::connect( _imp->gainSlider, SIGNAL(positionChanged(double)), this, SLOT(onGainSliderChanged(double)) );
    QObject::connect( _imp->currentFrameBox, SIGNAL(valueChanged(double)), this, SLOT(onCurrentTimeSpinBoxChanged(double)) );
    QObject::connect( _imp->play_Forward_Button, SIGNAL(clicked(bool)), this, SLOT(startPause(bool)) );
    QObject::connect( _imp->play_Backward_Button, SIGNAL(clicked(bool)), this, SLOT(startBackward(bool)) );
    QObject::connect( _imp->previousFrame_Button, SIGNAL(clicked()), this, SLOT(previousFrame()) );
    QObject::connect( _imp->nextFrame_Button, SIGNAL(clicked()), this, SLOT(nextFrame()) );
    QObject::connect( _imp->previousIncrement_Button, SIGNAL(clicked()), this, SLOT(previousIncrement()) );
    QObject::connect( _imp->nextIncrement_Button, SIGNAL(clicked()), this, SLOT(nextIncrement()) );
    QObject::connect( _imp->firstFrame_Button, SIGNAL(clicked()), this, SLOT(firstFrame()) );
    QObject::connect( _imp->lastFrame_Button, SIGNAL(clicked()), this, SLOT(lastFrame()) );
    QObject::connect( _imp->playbackMode_Button, SIGNAL(clicked(bool)), this, SLOT(togglePlaybackMode()) );
    QObject::connect( _imp->playBackInputButton, SIGNAL(clicked()), this, SLOT(onPlaybackInButtonClicked()) );
    QObject::connect( _imp->playBackOutputButton, SIGNAL(clicked()), this, SLOT(onPlaybackOutButtonClicked()) );
    QObject::connect( _imp->playBackInputSpinbox, SIGNAL(valueChanged(double)), this, SLOT(onPlaybackInSpinboxValueChanged(double)) );
    QObject::connect( _imp->playBackOutputSpinbox, SIGNAL(valueChanged(double)), this, SLOT(onPlaybackOutSpinboxValueChanged(double)) );
    QObject::connect( _imp->refreshButton, SIGNAL(clicked()), this, SLOT(refresh()) );
    QObject::connect( _imp->pauseButton, SIGNAL(clicked(bool)), this, SLOT(onPauseViewerButtonClicked(bool)) );
    QObject::connect( _imp->centerViewerButton, SIGNAL(clicked()), this, SLOT(centerViewer()) );
    QObject::connect( _imp->viewerNode, SIGNAL(viewerDisconnected()), this, SLOT(disconnectViewer()) );
    QObject::connect( _imp->fpsBox, SIGNAL(valueChanged(double)), this, SLOT(onSpinboxFpsChanged(double)) );
    QObject::connect( engine.get(), SIGNAL(renderFinished(int)), this, SLOT(onEngineStopped()) );
    QObject::connect( engine.get(), SIGNAL(renderStarted(bool)), this, SLOT(onEngineStarted(bool)) );

    _imp->mustSetUpPlaybackButtonsTimer.setSingleShot(true);
    QObject::connect( &_imp->mustSetUpPlaybackButtonsTimer, SIGNAL(timeout()), this, SLOT(onSetDownPlaybackButtonsTimeout()) );
    manageSlotsForInfoWidget(0, true);

    QObject::connect( _imp->clipToProjectFormatButton, SIGNAL(clicked(bool)), this, SLOT(onClipToProjectButtonToggle(bool)) );
    QObject::connect( _imp->fullFrameProcessingButton, SIGNAL(clicked(bool)), this, SLOT(onFullFrameButtonToggle(bool)) );
    QObject::connect( _imp->viewsComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(onViewsComboboxChanged(int)) );
    QObject::connect( _imp->enableViewerRoI, SIGNAL(clicked(bool)), this, SLOT(onEnableViewerRoIButtonToggle(bool)) );
    QObject::connect( _imp->autoContrast, SIGNAL(clicked(bool)), this, SLOT(onAutoContrastChanged(bool)) );
    QObject::connect( _imp->renderScaleCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onRenderScaleComboIndexChanged(int)) );
    QObject::connect( _imp->activateRenderScale, SIGNAL(toggled(bool)), this, SLOT(onRenderScaleButtonClicked(bool)) );

    connectToViewerCache();

    for (std::list<NodeGuiPtr>::const_iterator it = existingNodesContext.begin(); it != existingNodesContext.end(); ++it) {
        createNodeViewerInterface(*it);
    }
    for (std::list<NodeGuiPtr>::const_iterator it = activePluginsContext.begin(); it != activePluginsContext.end(); ++it) {
        setPluginViewerInterface(*it);
    }

    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    _imp->viewerNode->setUiContext( getViewer() );

    refreshLayerAndAlphaChannelComboBox();
    // SOLVFX: again once the window is up and after a project is loaded (never a blank "-")
    QTimer::singleShot( 0, this, SLOT(onAvailableComponentsChanged()) );
    QObject::connect( gui->getApp()->getProject().get(), SIGNAL(projectNameChanged(QString,bool)), this, SLOT(onAvailableComponentsChanged()) );

    QTimer::singleShot( 25, _imp->timeLineGui, SLOT(recenterOnBounds()) );


    //Refresh the viewport lock state
    const std::list<ViewerTab*>& viewers = getGui()->getViewersList();
    if ( !viewers.empty() ) {
        ViewerTab* other = viewers.front();
        if ( other->isViewersSynchroEnabled() ) {
            double left, bottom, factor, par;
            other->getViewer()->getProjection(&left, &bottom, &factor, &par);
            _imp->viewer->setProjection(left, bottom, factor, par);
            _imp->syncViewerButton->setDown(true);
            _imp->syncViewerButton->setChecked(true);
        }
    }
}

// SOLVFX 3D: the 3D view replaces the image in the same pane
void
ViewerTab::onSolvViewModeChanged(int index)
{
    if (index <= 0) {
        if (_imp->solv3D) {
            _imp->solv3D->hide();
        }
        _imp->viewerSubContainer->show();

        return;
    }
    if (!_imp->solv3D) {
        _imp->solv3D = new Solv3DView( this, getGui() );
        _imp->solv3D->onPresetChanged = [this](int p) {
            // keys in the 3D view changed the view: keep the menu in sync (3D = perspective)
            if (_imp->solvViewMode) {
                _imp->solvViewMode->setCurrentIndex_no_emit(p + 1);
            }
        };
        _imp->viewerLayout->addWidget(_imp->solv3D);
    }
    _imp->viewerSubContainer->hide();
    _imp->solv3D->show();
    _imp->solv3D->setPreset(index - 1);
}

void
ViewerTab::toggleSolv3D()
{
    if (!_imp->solvViewMode) {
        return;
    }
    const bool is3D = _imp->solvViewMode->activeIndex() > 0;
    _imp->solvViewMode->setCurrentIndex(is3D ? 0 : 1);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ViewerTab.cpp"
