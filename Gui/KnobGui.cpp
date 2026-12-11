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


#include "KnobGui.h"

#include <QPainterPath>

#include <QPainter>

#include <cassert>
#include <stdexcept>

#include "Engine/KnobTypes.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/EffectInstance.h"
#include "Engine/ViewIdx.h"

#include "Gui/KnobGuiPrivate.h"
#include "Gui/GuiDefines.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/ClickableLabel.h"
#include "Gui/Button.h"
#include "Gui/Gui.h"
#include "Gui/Menu.h"
#include "Gui/SolvfxTheme.h"
#include "Gui/LineEdit.h"
#include "Gui/ComboBox.h"
#include "Gui/AnimatedCheckBox.h"
#include "Gui/ScaleSliderQWidget.h"
#include <QStyle>
#include <QToolButton>
#include <QPixmap>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QTextStream>

#include "Engine/Curve.h"
#include "Engine/Project.h"
#include "Engine/AppInstance.h"
#include "Gui/KnobUndoCommand.h"


NATRON_NAMESPACE_ENTER


/////////////// KnobGui
KnobGui::KnobGui(const KnobIPtr& /*knob*/,
                 KnobGuiContainerI* container)
    : QObject()
    , KnobGuiI()
    , std::enable_shared_from_this<KnobGui>()
    , _imp( new KnobGuiPrivate(container) )
{
}

KnobGui::~KnobGui()
{
}

void
KnobGui::initialize()
{
    KnobIPtr knob = getKnob();
    KnobGuiPtr thisShared = shared_from_this();

    assert(thisShared);
    if (!_imp->isInViewerUIKnob) {
        knob->setKnobGuiPointer(thisShared);
    }
    KnobHelper* helper = dynamic_cast<KnobHelper*>( knob.get() );
    assert(helper);
    if (helper) {
        KnobSignalSlotHandler* handler = helper->getSignalSlotHandler().get();
        QObject::connect( handler, SIGNAL(redrawGuiCurve(int,ViewSpec,int)), this, SLOT(onRedrawGuiCurve(int,ViewSpec,int)) );
        QObject::connect( handler, SIGNAL(valueChanged(ViewSpec,int,int)), this, SLOT(onInternalValueChanged(ViewSpec,int,int)) );
        QObject::connect( handler, SIGNAL(keyFrameSet(double,ViewSpec,int,int,bool)), this, SLOT(onInternalKeySet(double,ViewSpec,int,int,bool)) );
        QObject::connect( handler, SIGNAL(keyFrameRemoved(double,ViewSpec,int,int)), this, SLOT(onInternalKeyRemoved(double,ViewSpec,int,int)) );
        QObject::connect( handler, SIGNAL(keyFrameMoved(ViewSpec,int,double,double)), this, SLOT(onKeyFrameMoved(ViewSpec,int,double,double)) );
        QObject::connect( handler, SIGNAL(multipleKeyFramesSet(std::list<double>,ViewSpec,int,int)), this,
                          SLOT(onMultipleKeySet(std::list<double>,ViewSpec,int,int)) );
        QObject::connect( handler, SIGNAL(multipleKeyFramesRemoved(std::list<double>,ViewSpec,int,int)), this,
                          SLOT(onMultipleKeyRemoved(std::list<double>,ViewSpec,int,int)) );
        QObject::connect( handler, SIGNAL(secretChanged()), this, SLOT(setSecret()) );
        QObject::connect( handler, SIGNAL(enabledChanged()), this, SLOT(setEnabledSlot()) );
        QObject::connect( handler, SIGNAL(knobSlaved(int,bool)), this, SLOT(onKnobSlavedChanged(int,bool)) );
        QObject::connect( handler, SIGNAL(animationAboutToBeRemoved(ViewSpec,int)), this, SLOT(onInternalAnimationAboutToBeRemoved(ViewSpec,int)) );
        QObject::connect( handler, SIGNAL(animationRemoved(ViewSpec,int)), this, SLOT(onInternalAnimationRemoved()) );
        QObject::connect( handler, SIGNAL(setValueWithUndoStack(Variant,ViewSpec,int)), this, SLOT(onSetValueUsingUndoStack(Variant,ViewSpec,int)) );
        QObject::connect( handler, SIGNAL(dirty(bool)), this, SLOT(onSetDirty(bool)) );
        QObject::connect( handler, SIGNAL(animationLevelChanged(ViewSpec,int)), this, SLOT(onAnimationLevelChanged(ViewSpec,int)) );
        QObject::connect( handler, SIGNAL(appendParamEditChange(int,Variant,ViewSpec,int,double,bool,bool)), this,
                          SLOT(onAppendParamEditChanged(int,Variant,ViewSpec,int,double,bool,bool)) );
        QObject::connect( handler, SIGNAL(frozenChanged(bool)), this, SLOT(onFrozenChanged(bool)) );
        QObject::connect( handler, SIGNAL(helpChanged()), this, SLOT(onHelpChanged()) );
        QObject::connect( handler, SIGNAL(expressionChanged(int)), this, SLOT(onExprChanged(int)) );
        QObject::connect( handler, SIGNAL(hasModificationsChanged()), this, SLOT(onHasModificationsChanged()) );
        QObject::connect( handler, SIGNAL(labelChanged()), this, SLOT(onLabelChanged()) );
        QObject::connect( handler, SIGNAL(dimensionNameChanged(int)), this, SLOT(onDimensionNameChanged(int)) );
        QObject::connect( handler, SIGNAL(viewerContextSecretChanged()), this, SLOT(onViewerContextSecretChanged()) );
    }
    if (!_imp->isInViewerUIKnob) {
        _imp->guiCurves.resize( knob->getDimension() );
        if ( knob->canAnimate() ) {
            for (int i = 0; i < knob->getDimension(); ++i) {
                _imp->guiCurves[i].reset( new Curve( *( knob->getCurve(ViewIdx(0), i) ) ) );
            }
        }
    }
}

KnobGuiContainerI*
KnobGui::getContainer()
{
    return _imp->container;
}

void
KnobGui::removeGui()
{
    assert(!_imp->guiRemoved);
    for (std::vector<KnobIWPtr>::iterator it = _imp->knobsOnSameLine.begin(); it != _imp->knobsOnSameLine.end(); ++it) {
        KnobGuiPtr kg = _imp->container->getKnobGui( it->lock() );
        if (kg) {
            kg->_imp->removeFromKnobsOnSameLineVector( getKnob() );
        }
    }

    if ( _imp->knobsOnSameLine.empty() ) {
        if (_imp->isOnNewLine) {
            if (_imp->labelContainer) {
                _imp->labelContainer->deleteLater();
                _imp->labelContainer = 0;
            }
        }
        if (_imp->field) {
            _imp->field->deleteLater();
            _imp->field = 0;
        }
    } else {
        if (_imp->descriptionLabel) {
            _imp->descriptionLabel->deleteLater();
            _imp->descriptionLabel = 0;
        }
    }
    removeSpecificGui();
    _imp->guiRemoved = true;
}

void
KnobGui::setGuiRemoved()
{
    _imp->guiRemoved = true;
}

Gui*
KnobGui::getGui() const
{
    return _imp->container->getGui();
}

const QUndoCommand*
KnobGui::getLastUndoCommand() const
{
    return _imp->container->getLastUndoCommand();
}

void
KnobGui::pushUndoCommand(QUndoCommand* cmd)
{
    if ( getKnob()->getCanUndo() && getKnob()->getEvaluateOnChange() ) {
        _imp->container->pushUndoCommand(cmd);
    } else {
        cmd->redo();
        delete cmd;
    }
}

void
KnobGui::createGUI(QWidget* fieldContainer,
                   QWidget* labelContainer,
                   KnobClickableLabel* label,
                   Label* warningIndicator,
                   QHBoxLayout* layout,
                   bool isOnNewLine,
                   int lastKnobSpacing,
                   const std::vector<KnobIPtr> & knobsOnSameLine)
{
    _imp->guiRemoved = false;
    KnobIPtr knob = getKnob();

    _imp->fieldLayout = layout;
    for (std::vector<KnobIPtr>::const_iterator it = knobsOnSameLine.begin(); it != knobsOnSameLine.end(); ++it) {
        _imp->knobsOnSameLine.push_back(*it);
    }
    _imp->field = fieldContainer;
    _imp->labelContainer = labelContainer;
    _imp->descriptionLabel = label;
    _imp->warningIndicator = warningIndicator;
    _imp->isOnNewLine = isOnNewLine;
    // SOLVFX: checkboxes show their text after the box, like Nuke
    const bool solvfxLabelAfter = label && dynamic_cast<KnobBool*>( knob.get() ) && (!isOnNewLine || _imp->solvfxInlineLabel);
    if (!isOnNewLine) {
        //layout->addStretch();
        int spacing;
        bool isViewerParam = _imp->container->isInViewerUIKnob();
        if (isViewerParam) {
            spacing = _imp->container->getItemsSpacingOnSameLine();
        } else {
            spacing = lastKnobSpacing;//knob->getSpacingBetweenitems();
            // Default sapcing is 0 on knobs, but use the default for the widget container so the UI doesn't appear cluttered
            // The minimum allowed spacing should be 1px
            if (spacing == 0) {
                spacing = _imp->container->getItemsSpacingOnSameLine();;
            }
        }
        if (spacing > 0) {
            layout->addSpacing( TO_DPIX(spacing) );
        }
        if (label && !solvfxLabelAfter) {
            if (_imp->warningIndicator) {
                layout->addWidget(_imp->warningIndicator);
            }
            layout->addWidget(label);
        }
    }


    if (label) {
        label->setToolTip( toolTip() );
    }

    // Parmetric knobs use the customInteract to actually draw something on top of the background
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>( knob.get() );
    OfxParamOverlayInteractPtr customInteract = knob->getCustomInteract();
    if (customInteract && !isParametric) {
        _imp->customInteract = new CustomParamInteract(shared_from_this(), knob->getOfxParamHandle(), customInteract);
        layout->addWidget(_imp->customInteract);
    } else {
        createWidget(layout);
        if (solvfxLabelAfter) {
            if (_imp->warningIndicator) {
                layout->addWidget(_imp->warningIndicator);
            }
            layout->addSpacing( TO_DPIX(2) );
            layout->addWidget(label);
            // SOLVFX: never clip checkbox text ("rev", "bla") when the panel is narrow
            label->setMinimumWidth( label->sizeHint().width() );
        }
        onHasModificationsChanged();
        updateToolTip();

        // SOLVFX: Nuke-like animation button at the end of animatable knobs: opens the
        // knob animation menu (keys, curve editor, interpolation, expression, link, copy/paste)
        // (numeric knobs only, like Nuke; checkboxes and menus keep it on right-click)
        const bool animatableType = ( dynamic_cast<KnobDoubleBase*>( knob.get() ) || dynamic_cast<KnobIntBase*>( knob.get() ) ) &&
                                    !dynamic_cast<KnobChoice*>( knob.get() );
        if ( animatableType && knob->isAnimationEnabled() && !_imp->isInViewerUIKnob && knob->getHolder() && knob->getHolder()->getApp() ) {
            // SOLVFX (Nov 11): painted curve icon, Nuke-style
            QPixmap pix( TO_DPIX(28), TO_DPIY(28) );
            pix.fill(Qt::transparent);
            {
                QPainter cp(&pix);
                cp.setRenderHint(QPainter::Antialiasing, true);
                cp.setPen( QPen(QColor(0xd0, 0xd0, 0xd0), pix.width() / 11.) );
                QPainterPath cpath;
                const double W = pix.width();
                cpath.moveTo(W * 0.15, W * 0.82);
                cpath.cubicTo(W * 0.55, W * 0.82, W * 0.45, W * 0.18, W * 0.85, W * 0.18);
                cp.drawPath(cpath);
            }
            _imp->solvfxAnimButton = new Button( QIcon(pix), QString(), fieldContainer );
            _imp->solvfxAnimButton->setObjectName( QString::fromUtf8("SolvfxAnimButton") );
            _imp->solvfxAnimButton->setFixedSize( TO_DPIX(18), TO_DPIY(18) );
            _imp->solvfxAnimButton->setIconSize( QSize( TO_DPIX(14), TO_DPIY(14) ) );
            _imp->solvfxAnimButton->setFocusPolicy(Qt::NoFocus);
            _imp->solvfxAnimButton->setToolTip( tr("Animation menu: keys, curve editor, interpolation, expression, link, copy/paste.") );
            QObject::connect( _imp->solvfxAnimButton, SIGNAL(clicked()), this, SLOT(onSolvfxAnimButtonClicked()) );
            // SOLVFX: alone on its row -> the curve button sits at the right edge (Nuke column)
            bool solvfxRowStretches = false; // the slider row already takes the extra width
            for (int si = 0; si < layout->count(); ++si) {
                if (layout->stretch(si) > 0) {
                    solvfxRowStretches = true;
                    break;
                }
            }
            if ( isOnNewLine && knobsOnSameLine.empty() && !solvfxRowStretches ) {
                layout->addStretch(1);
            }
            layout->addSpacing( TO_DPIX(2) );
            layout->addWidget(_imp->solvfxAnimButton);
        }
    }


    _imp->widgetCreated = true;

    for (int i = 0; i < knob->getDimension(); ++i) {
        onExprChanged(i);
    }
    // SOLVFX: compact panels (rows ~25% shorter, 18 px fields, slightly smaller text)
    if (!_imp->isInViewerUIKnob) {
        solvfxCompact(fieldContainer, label);
    }
    for (int i = 0; i < 0; ++i) {
        /*updateGuiInternal(i);
           std::string exp = knob->getExpression(i);
           reflectExpressionState(i,!exp.empty());
           if (exp.empty()) {
            onAnimationLevelChanged(ViewSpec::all(), i);
           }*/
    }
    solvfxRefreshAnimButton();
} // KnobGui::createGUI

// SOLVFX: compact single-line widgets of a knob row (fields, menus, buttons, checkboxes,
// sliders) to 18 px and the text to ~92%; tall custom widgets (curves, text areas, the
// Shuffle panel...) are left alone
// SOLVFX modern panels: every widget of a row gets its size from the design tokens (SolvfxThemeTokens.h):
// fields / menus / text buttons = control height, icon buttons = square, checkboxes, sliders; text is not shrunk.
// Tall custom widgets (curves, text areas, tables) are left alone.
static void
solvfxApplyModernRowMetrics(QWidget* fieldContainer)
{
    if (!fieldContainer) {
        return;
    }
    const int controlH = TO_DPIY(SolvfxTokens::kControlH);
    const int iconB = TO_DPIY(SolvfxTokens::kIconButton);
    const int smallIconB = TO_DPIY(SolvfxTokens::kSmallIconButton);
    const int checkB = TO_DPIY(SolvfxTokens::kCheckBox);
    const int sliderH = TO_DPIY(SolvfxTokens::kSliderH);
    const QList<QWidget*> widgets = fieldContainer->findChildren<QWidget*>();
    for (QWidget* w : widgets) {
        if ( !w || w->isWindow() ) {
            continue;
        }
        bool insideTall = false;
        for (QWidget* p = w->parentWidget(); p && p != fieldContainer; p = p->parentWidget()) {
            if ( p->sizeHint().height() > TO_DPIY(40) ) {
                insideTall = true;
                break;
            }
        }
        if ( insideTall || ( w->sizeHint().height() > TO_DPIY(40) ) ) {
            continue;
        }
        if ( qobject_cast<AnimatedCheckBox*>(w) ) {
            w->setFixedSize(checkB, checkB);
        } else if ( QPushButton* b = qobject_cast<QPushButton*>(w) ) {
            if ( b->objectName() == QString::fromUtf8("SolvfxAnimButton") ) {
                b->setFixedSize(smallIconB, smallIconB);
                b->setProperty("solvfxIconButton", true);
            } else if ( b->text().isEmpty() ) {
                b->setFixedSize(iconB, iconB);
                b->setIconSize( QSize( iconB - TO_DPIX(6), iconB - TO_DPIY(6) ) );
                b->setProperty("solvfxIconButton", true);
            } else if ( b->text().size() <= 2 ) {
                // short text buttons ("4" = split the values) stay small squares
                b->setStyleSheet( QString() );
                b->setFixedSize(iconB, iconB);
                b->setProperty("solvfxSmallTextButton", true);
            } else {
                b->setStyleSheet( QString() ); // padding comes from the modern stylesheet
                b->setFixedHeight(controlH);
                // never cut the text ("normalize"): width from the text and the stylesheet padding
                b->setMinimumWidth( b->fontMetrics().horizontalAdvance( b->text() ) + 2 * TO_DPIX(SolvfxTokens::kButtonPadX) + TO_DPIX(6) );
            }
        } else if ( QToolButton* tb = qobject_cast<QToolButton*>(w) ) {
            // colour wheel and other tool buttons in a row
            tb->setFixedSize(iconB, iconB);
            tb->setIconSize( QSize( iconB - TO_DPIX(4), iconB - TO_DPIY(4) ) );
            tb->setProperty("solvfxIconButton", true);
        } else if ( qobject_cast<ScaleSliderQWidget*>(w) ) {
            w->setFixedHeight(sliderH);
            w->setMinimumWidth( TO_DPIX(SolvfxTokens::kSliderMinW) );
        } else if ( qobject_cast<QLineEdit*>(w) || qobject_cast<ComboBox*>(w) ) {
            w->setFixedHeight(controlH);
        } else if ( ( w->minimumWidth() == w->maximumWidth() ) && ( w->minimumHeight() == w->maximumHeight() ) &&
                    (w->minimumHeight() > 0) && (w->minimumHeight() <= TO_DPIY(30)) && qobject_cast<QFrame*>(w) ) {
            // fixed square swatches (colour) -> a bit smaller than the buttons, centred on the row
            w->setFixedSize( iconB - TO_DPIX(4), iconB - TO_DPIY(4) );
        }
    }
}

void
KnobGui::solvfxCompact(QWidget* fieldContainer,
                       QWidget* label)
{
    if ( SolvfxTheme::modernPanels() ) {
        (void)label;
        solvfxApplyModernRowMetrics(fieldContainer);

        return;
    }
    const int h = TO_DPIY(16); // SOLVFX: rows ~10% smaller (was 18)
    if (label) {
        QFont lf = label->font();
        lf.setPointSizeF( lf.pointSizeF() * 0.92 );
        label->setFont(lf);
    }
    if (!fieldContainer) {
        return;
    }
    const QList<QWidget*> widgets = fieldContainer->findChildren<QWidget*>();
    for (QWidget* w : widgets) {
        if ( !w || w->isWindow() ) {
            continue;
        }
        // skip anything inside a tall custom widget
        bool insideTall = false;
        for (QWidget* p = w->parentWidget(); p && p != fieldContainer; p = p->parentWidget()) {
            if ( p->sizeHint().height() > TO_DPIY(30) ) {
                insideTall = true;
                break;
            }
        }
        if ( insideTall || ( w->sizeHint().height() > TO_DPIY(30) ) ) {
            continue;
        }
        QFont f = w->font();
        f.setPointSizeF( f.pointSizeF() * 0.92 );
        w->setFont(f);
        const bool fixedSize = ( w->minimumWidth() == w->maximumWidth() ) && ( w->minimumHeight() == w->maximumHeight() ) && (w->minimumHeight() > 0);
        if (fixedSize) {
            if (w->minimumHeight() > h) {
                const int nw = std::max( h, (int)( (double)w->minimumWidth() * h / w->minimumHeight() + 0.5 ) );
                w->setFixedSize(nw, h);
            }
        } else if (w->maximumHeight() > h) {
            w->setMaximumHeight(h);
        }
    }
}

void
KnobGui::setSolvfxInlineLabel(bool inlineLabel)
{
    _imp->solvfxInlineLabel = inlineLabel;
}

void
KnobGui::onSolvfxAnimButtonClicked()
{
    KnobIPtr knob = getKnob();
    if ( !knob || knob->getIsSecret() || !_imp->solvfxAnimButton ) {
        return;
    }
    createSolvfxOptionsMenu(_imp->copyRightClickMenu, -1);
    _imp->copyRightClickMenu->exec( _imp->solvfxAnimButton->mapToGlobal( _imp->solvfxAnimButton->rect().bottomLeft() ) );
    solvfxRefreshAnimButton();
}

void
KnobGui::solvfxRefreshAnimButton()
{
    if (!_imp->solvfxAnimButton) {
        return;
    }
    KnobIPtr knob = getKnob();
    if (!knob) {
        return;
    }
    int state = 0;
    const int nDims = knob->getDimension();
    for (int i = 0; i < nDims; ++i) {
        int s = 0;
        if ( !knob->getExpression(i).empty() ) {
            s = 3;
        } else if ( knob->isSlave(i) ) {
            s = 4;
        } else {
            AnimationLevelEnum lvl = knob->getAnimationLevel(i);
            s = (lvl == eAnimationLevelOnKeyframe) ? 2 : (lvl == eAnimationLevelInterpolatedValue ? 1 : 0);
        }
        // priority: expression > linked > keyframe > animated
        static const int rank[5] = { 0, 1, 2, 4, 3 };
        if (rank[s] > rank[state]) {
            state = s;
        }
    }
    QVariant v(state);
    if (_imp->solvfxAnimButton->property("animState") != v) {
        _imp->solvfxAnimButton->setProperty("animState", v);
        _imp->solvfxAnimButton->style()->unpolish(_imp->solvfxAnimButton);
        _imp->solvfxAnimButton->style()->polish(_imp->solvfxAnimButton);
        _imp->solvfxAnimButton->update();
    }
}

void
KnobGui::updateGuiInternal(int dimension)
{
    if (!_imp->customInteract) {
        updateGUI(dimension);
    } else {
        _imp->customInteract->update();
    }
}

void
KnobGui::onRightClickClicked(const QPoint & pos)
{
    QWidget *widget = qobject_cast<QWidget *>( sender() );

    if (widget) {
        QString objName = widget->objectName();
        objName = objName.remove( QString::fromUtf8("dim-") );
        showRightClickMenuForDimension( pos, objName.toInt() );
    }
}

void
KnobGui::enableRightClickMenu(QWidget* widget,
                              int dimension)
{
    QString name = QString::fromUtf8("dim-");

    name.append( QString::number(dimension) );
    widget->setContextMenuPolicy(Qt::CustomContextMenu);
    widget->setObjectName(name);
    QObject::connect( widget, SIGNAL(customContextMenuRequested(QPoint)), this, SLOT(onRightClickClicked(QPoint)) );
}

bool
KnobGui::shouldCreateLabel() const
{
    return true;
}

bool
KnobGui::isLabelOnSameColumn() const
{
    return false;
}

bool
KnobGui::isLabelBold() const
{
    return false;
}

std::string
KnobGui::getDescriptionLabel() const
{
    return getKnob()->getLabel();
}

void
KnobGui::showRightClickMenuForDimension(const QPoint &,
                                        int dimension)
{
    KnobIPtr knob = getKnob();

    if ( knob->getIsSecret() ) {
        return;
    }

    createSolvfxOptionsMenu(_imp->copyRightClickMenu, dimension);
    _imp->copyRightClickMenu->exec( QCursor::pos() );
} // showRightClickMenuForDimension

void
KnobGui::createSolvfxOptionsMenu(QMenu* menu,
                                 int dimension)
{
    // SOLVFX: Nuke-like knob options menu (animation button and right-click):
    // Set key, Delete key, No animation, Set to default, Curve editor, Dope sheet,
    // Edit expressions (=), Interpolation, Copy, Paste, Link; Natron's full menu under "More".
    KnobIPtr knob = getKnob();
    const int nDims = knob->getDimension();
    if ( (nDims == 1) || ( (dimension == 0) && !getAllDimensionsVisible() ) ) {
        dimension = (nDims == 1) ? 0 : -1;
    }
    menu->clear();
    const bool isAppKnob = knob->getHolder() && knob->getHolder()->getApp();
    const bool animEnabled = knob->isAnimationEnabled() && isAppKnob;
    bool isEnabled = true, anyKeyHere = false, anyAnim = false, anyExpr = false, anySlaved = false;
    for (int i = 0; i < nDims; ++i) {
        if ( (dimension != -1) && (i != dimension) ) {
            continue;
        }
        if ( !knob->isEnabled(i) ) {
            isEnabled = false;
        }
        if (knob->getAnimationLevel(i) == eAnimationLevelOnKeyframe) {
            anyKeyHere = true;
        }
        if (knob->getKeyFramesCount(ViewIdx(0), i) > 0) {
            anyAnim = true;
        }
        if ( !knob->getExpression(i).empty() ) {
            anyExpr = true;
        }
        if ( knob->isSlave(i) ) {
            anySlaved = true;
        }
    }
    const QVariant dimData(dimension);
    auto add = [&](QMenu* m, const QString& text, const char* slot, bool enabled) -> QAction* {
        QAction* a = new QAction(text, m);
        a->setData(dimData);
        QObject::connect( a, SIGNAL(triggered()), this, slot );
        a->setEnabled(enabled);
        m->addAction(a);
        return a;
    };

    add( menu, tr("Set key"), SLOT(onSetKeyActionTriggered()), animEnabled && isEnabled && !anySlaved );
    add( menu, tr("Delete key"), SLOT(onRemoveKeyActionTriggered()), animEnabled && isEnabled && anyKeyHere );
    add( menu, tr("No animation"), SLOT(onRemoveAnimationActionTriggered()), animEnabled && isEnabled && anyAnim );
    add( menu, tr("Set to default"), SLOT(onResetDefaultValuesActionTriggered()), isEnabled && !anySlaved );
    add( menu, tr("Curve editor..."), SLOT(onShowInCurveEditorActionTriggered()), isAppKnob );
    add( menu, tr("Dope sheet..."), SLOT(onSolvfxShowDopeSheetTriggered()), isAppKnob );
    add( menu, tr("Edit expressions...") + QString::fromUtf8("\t="), SLOT(onSetExprActionTriggered()), isAppKnob && isEnabled && !anySlaved );
    if (anyExpr) {
        add( menu, tr("Clear expression"), SLOT(onClearExprActionTriggered()), isEnabled );
    }
    menu->addSeparator();
    if (animEnabled) {
        createInterpolationMenu(menu, dimension, isEnabled && anyAnim);
    }
    {
        Menu* copyMenu = new Menu(menu);
        copyMenu->setTitle( tr("Copy") );
        add( copyMenu, tr("Values"), SLOT(onCopyValuesActionTriggered()), true );
        add( copyMenu, tr("Animation"), SLOT(onCopyAnimationActionTriggered()), anyAnim );
        add( copyMenu, tr("Links"), SLOT(onCopyLinksActionTriggered()), isAppKnob );
        menu->addAction( copyMenu->menuAction() );
    }
    {
        Menu* pasteMenu = new Menu(menu);
        pasteMenu->setTitle( tr("Paste") );
        add( pasteMenu, tr("Paste"), SLOT(onPasteActionTriggered()), isEnabled );
        menu->addAction( pasteMenu->menuAction() );
    }
    if (isAppKnob) {
        menu->addSeparator();
        if (anySlaved) {
            add( menu, tr("Unlink"), SLOT(onUnlinkActionTriggered()), true );
        } else {
            add( menu, tr("Link to..."), SLOT(onLinkToActionTriggered()), isEnabled );
        }
    }
    // SOLVFX: Nuke's File / Edit / Predefined submenus (animation curves of the knob)
    if (animEnabled) {
        solvfxAddCurveMenus(menu, dimension, isEnabled && !anySlaved, anyAnim);
    }
    // Natron's complete menu (aliases, per-dimension actions, knob extras)
    {
        Menu* more = new Menu(menu);
        more->setTitle( tr("More") );
        createAnimationMenu(more, dimension == -1 ? 0 : dimension);
        addRightClickMenuEntries(more);
        if ( !more->isEmpty() ) {
            menu->addSeparator();
            menu->addAction( more->menuAction() );
        }
    }
} // createSolvfxOptionsMenu

// ---- SOLVFX: File / Edit / Predefined (Nuke) ----

namespace {
// keys of one dimension
static std::vector<KeyFrame>
solvfxKeys(const KnobIPtr& knob, int d)
{
    std::vector<KeyFrame> ret;
    CurvePtr c = knob->getCurve(ViewIdx(0), d);
    if (c) {
        const KeyFrameSet ks = c->getKeyFrames_mt_safe();
        ret.assign( ks.begin(), ks.end() );
    }

    return ret;
}

// replace the animation of one dimension by the given keys
static void
solvfxSetKeys(const KnobIPtr& knob, int d, const std::vector<KeyFrame>& keys)
{
    knob->removeAnimation(ViewSpec::all(), d);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        knob->setKeyFrame(keys[i], ViewSpec::all(), d, eValueChangedReasonNatronGuiEdited);
    }
}
} // anon

void
KnobGui::solvfxAddCurveMenus(QMenu* menu,
                             int dimension,
                             bool enabled,
                             bool anyAnim)
{
    KnobIPtr knob = getKnob();
    const int nDims = knob->getDimension();
    std::vector<int> dims;
    for (int i = 0; i < nDims; ++i) {
        if ( (dimension == -1) || (i == dimension) ) {
            dims.push_back(i);
        }
    }
    KnobGuiPtr self = shared_from_this();
    QWidget* parentW = getGui();
    double pFirst = 1., pLast = 100.;
    if ( knob->getHolder() && knob->getHolder()->getApp() ) {
        knob->getHolder()->getApp()->getProject()->getFrameRange(&pFirst, &pLast);
    }
    // first / last key over the edited dimensions
    double kFirst = 0., kLast = 0.;
    bool hasKeys = false;
    for (std::size_t i = 0; i < dims.size(); ++i) {
        std::vector<KeyFrame> k = solvfxKeys(knob, dims[i]);
        if ( !k.empty() ) {
            kFirst = hasKeys ? std::min( kFirst, k.front().getTime() ) : k.front().getTime();
            kLast = hasKeys ? std::max( kLast, k.back().getTime() ) : k.back().getTime();
            hasKeys = true;
        }
    }
    auto act = [&](QMenu* m, const QString& text, bool on, std::function<void()> f) {
        QAction* a = new QAction(text, m);
        a->setEnabled(on);
        QObject::connect( a, &QAction::triggered, this, f );
        m->addAction(a);
    };

    // File
    {
        Menu* m = new Menu(menu);
        m->setTitle( tr("File") );
        act( m, tr("Import ascii..."), enabled, [knob, dims, parentW, pFirst]() {
            const QString fn = QFileDialog::getOpenFileName( parentW, tr("Import ascii"), QString(), QString::fromUtf8("Text (*.txt *.chan *.ascii);;All (*)") );
            if ( fn.isEmpty() ) {
                return;
            }
            QFile f(fn);
            if ( !f.open(QIODevice::ReadOnly | QIODevice::Text) ) {
                return;
            }
            // one line per frame: "frame v1 v2 ..." (or only values: frames start at the comp's first frame)
            std::vector<std::vector<KeyFrame> > keys( dims.size() );
            QTextStream in(&f);
            double frame = pFirst;
            while ( !in.atEnd() ) {
                const QStringList cols = in.readLine().simplified().split( QLatin1Char(' '), Qt::SkipEmptyParts );
                if ( cols.isEmpty() || cols[0].startsWith( QLatin1Char('#') ) ) {
                    continue;
                }
                int c0 = 0;
                if ( cols.size() > (int)dims.size() ) {
                    frame = cols[0].toDouble();
                    c0 = 1;
                }
                for (std::size_t i = 0; i < dims.size() && (c0 + (int)i) < cols.size(); ++i) {
                    keys[i].push_back( KeyFrame( frame, cols[c0 + (int)i].toDouble(), 0., 0., eKeyframeTypeLinear ) );
                }
                frame += 1.;
            }
            knob->beginChanges();
            for (std::size_t i = 0; i < dims.size(); ++i) {
                if ( !keys[i].empty() ) {
                    solvfxSetKeys(knob, dims[i], keys[i]);
                }
            }
            knob->endChanges();
        } );
        act( m, tr("Export ascii..."), true, [knob, dims, parentW, pFirst, pLast, hasKeys, kFirst, kLast]() {
            const QString fn = QFileDialog::getSaveFileName( parentW, tr("Export ascii"), QString(), QString::fromUtf8("Text (*.txt)") );
            if ( fn.isEmpty() ) {
                return;
            }
            QFile f(fn);
            if ( !f.open(QIODevice::WriteOnly | QIODevice::Text) ) {
                return;
            }
            QTextStream out(&f);
            const int a = (int)std::floor(hasKeys ? kFirst : pFirst), b = (int)std::ceil(hasKeys ? kLast : pLast);
            for (int fr = a; fr <= b; ++fr) {
                out << fr;
                for (std::size_t i = 0; i < dims.size(); ++i) {
                    CurvePtr c = knob->getCurve(ViewIdx(0), dims[i]);
                    double v = 0.;
                    if ( c && (c->getKeyFramesCount() > 0) ) {
                        v = c->getValueAt(fr);
                    } else {
                        KnobDoubleBasePtr dk = std::dynamic_pointer_cast<KnobDoubleBase>(knob);
                        KnobIntBasePtr ik = std::dynamic_pointer_cast<KnobIntBase>(knob);
                        v = dk ? dk->getValue(dims[i]) : ( ik ? ik->getValue(dims[i]) : 0. );
                    }
                    out << ' ' << v;
                }
                out << '\n';
            }
        } );
        menu->addAction( m->menuAction() );
    }

    // Edit
    {
        Menu* m = new Menu(menu);
        m->setTitle( tr("Edit") );
        act( m, tr("Generate keys..."), enabled, [knob, dims, parentW, pFirst, pLast]() {
            bool ok = false;
            const QString r = QInputDialog::getText( parentW, tr("Generate keys"), tr("Frames (first-last, or first-last x step):"),
                                                     QLineEdit::Normal, QString::fromUtf8("%1-%2").arg(pFirst).arg(pLast), &ok );
            if ( !ok || r.trimmed().isEmpty() ) {
                return;
            }
            QString t = r.trimmed();
            double step = 1.;
            const int xi = t.indexOf( QLatin1Char('x') );
            if (xi > 0) {
                step = std::max( 1e-3, t.mid(xi + 1).toDouble() );
                t = t.left(xi);
            }
            const QStringList ab = t.split( QLatin1Char('-'), Qt::SkipEmptyParts );
            const double a = ab.size() > 0 ? ab[0].toDouble() : pFirst;
            const double b = ab.size() > 1 ? ab[1].toDouble() : a;
            knob->beginChanges();
            for (std::size_t i = 0; i < dims.size(); ++i) {
                std::vector<KeyFrame> keys = solvfxKeys(knob, dims[i]);
                CurvePtr c = knob->getCurve(ViewIdx(0), dims[i]);
                KnobDoubleBasePtr dk = std::dynamic_pointer_cast<KnobDoubleBase>(knob);
                KnobIntBasePtr ik = std::dynamic_pointer_cast<KnobIntBase>(knob);
                const double cur = dk ? dk->getValue(dims[i]) : ( ik ? ik->getValue(dims[i]) : 0. );
                std::vector<KeyFrame> out;
                for (double fr = a; fr <= b + 1e-9; fr += step) {
                    const double v = ( c && !keys.empty() ) ? c->getValueAt(fr) : cur;
                    out.push_back( KeyFrame(fr, v, 0., 0., eKeyframeTypeSmooth) );
                }
                solvfxSetKeys(knob, dims[i], out);
            }
            knob->endChanges();
        } );
        act( m, tr("Move..."), enabled && anyAnim, [knob, dims, parentW]() {
            bool ok = false;
            const double off = QInputDialog::getDouble( parentW, tr("Move keys"), tr("Frames to move by:"), 0., -100000., 100000., 2, &ok );
            if ( !ok || (off == 0.) ) {
                return;
            }
            knob->beginChanges();
            for (std::size_t i = 0; i < dims.size(); ++i) {
                std::vector<KeyFrame> keys = solvfxKeys(knob, dims[i]);
                for (std::size_t k = 0; k < keys.size(); ++k) {
                    keys[k].setTime(keys[k].getTime() + off);
                }
                solvfxSetKeys(knob, dims[i], keys);
            }
            knob->endChanges();
        } );
        act( m, tr("Reverse"), enabled && anyAnim, [knob, dims, kFirst, kLast]() {
            knob->beginChanges();
            for (std::size_t i = 0; i < dims.size(); ++i) {
                const std::vector<KeyFrame> keys = solvfxKeys(knob, dims[i]);
                std::vector<KeyFrame> out;
                for (std::size_t k = 0; k < keys.size(); ++k) {
                    const KeyFrame& kf = keys[k];
                    out.push_back( KeyFrame( kFirst + kLast - kf.getTime(), kf.getValue(), -kf.getRightDerivative(), -kf.getLeftDerivative(), kf.getInterpolation() ) );
                }
                solvfxSetKeys(knob, dims[i], out);
            }
            knob->endChanges();
        } );
        act( m, tr("Negate"), enabled && anyAnim, [knob, dims]() {
            knob->beginChanges();
            for (std::size_t i = 0; i < dims.size(); ++i) {
                const std::vector<KeyFrame> keys = solvfxKeys(knob, dims[i]);
                std::vector<KeyFrame> out;
                for (std::size_t k = 0; k < keys.size(); ++k) {
                    const KeyFrame& kf = keys[k];
                    out.push_back( KeyFrame( kf.getTime(), -kf.getValue(), -kf.getLeftDerivative(), -kf.getRightDerivative(), kf.getInterpolation() ) );
                }
                solvfxSetKeys(knob, dims[i], out);
            }
            knob->endChanges();
        } );
        menu->addAction( m->menuAction() );
    }

    // Predefined (expressions on top of the animation curve, Python)
    {
        Menu* m = new Menu(menu);
        m->setTitle( tr("Predefined") );
        const bool range = hasKeys && (kLast > kFirst);
        const QString F = QString::number(kFirst, 'g', 12), L = QString::number(kLast - kFirst, 'g', 12), E = QString::number(kLast, 'g', 12);
        auto pre = [&](const QString& text, bool on, const QString& expr) {
            act( m, text, enabled && on, [self, knob, dims, expr]() {
                for (std::size_t i = 0; i < dims.size(); ++i) {
                    self->pushUndoCommand( new SetExpressionCommand(knob, false, dims[i], expr.toStdString()) );
                }
            } );
        };
        pre( tr("Loop"), range, QString::fromUtf8("thisParam.curve(%1 + ((frame - %1) % %2), dimension)").arg(F, L) );
        pre( tr("Ping-pong"), range, QString::fromUtf8("thisParam.curve(%1 + (%2 - abs(((frame - %1) % (2 * %2)) - %2)), dimension)").arg(F, L) );
        pre( tr("Reverse"), range, QString::fromUtf8("thisParam.curve(%1 + %2 - frame, dimension)").arg(F, E) );
        pre( tr("Hold first / last"), range, QString::fromUtf8("thisParam.curve(min(max(frame, %1), %2), dimension)").arg(F, E) );
        pre( tr("Random"), true, QString::fromUtf8("thisParam.random()") );
        menu->addAction( m->menuAction() );
    }
} // solvfxAddCurveMenus

void
KnobGui::onSolvfxShowDopeSheetTriggered()
{
    if ( getGui() ) {
        getGui()->setDopeSheetOnTop();
    }
}

Menu*
KnobGui::createInterpolationMenu(QMenu* menu,
                                 int dimension,
                                 bool isEnabled)
{
    Menu* interpolationMenu = new Menu(menu);
    QString title;

    if (dimension == -1) {
        title = tr("Interpolation (all dimensions)");
    } else {
        title = tr("Interpolation");
    }
    interpolationMenu->setTitle(title);
    if (!isEnabled) {
        interpolationMenu->menuAction()->setEnabled(false);
    }

    QAction* constantInterpAction = new QAction(tr("Constant"), interpolationMenu);
    constantInterpAction->setData( QVariant(dimension) );
    QObject::connect( constantInterpAction, SIGNAL(triggered()), this, SLOT(onConstantInterpActionTriggered()) );
    interpolationMenu->addAction(constantInterpAction);

    QAction* linearInterpAction = new QAction(tr("Linear"), interpolationMenu);
    linearInterpAction->setData( QVariant(dimension) );
    QObject::connect( linearInterpAction, SIGNAL(triggered()), this, SLOT(onLinearInterpActionTriggered()) );
    interpolationMenu->addAction(linearInterpAction);

    QAction* smoothInterpAction = new QAction(tr("Smooth"), interpolationMenu);
    smoothInterpAction->setData( QVariant(dimension) );
    QObject::connect( smoothInterpAction, SIGNAL(triggered()), this, SLOT(onSmoothInterpActionTriggered()) );
    interpolationMenu->addAction(smoothInterpAction);

    QAction* catmullRomInterpAction = new QAction(tr("Catmull-Rom"), interpolationMenu);
    catmullRomInterpAction->setData( QVariant(dimension) );
    QObject::connect( catmullRomInterpAction, SIGNAL(triggered()), this, SLOT(onCatmullromInterpActionTriggered()) );
    interpolationMenu->addAction(catmullRomInterpAction);

    QAction* cubicInterpAction = new QAction(tr("Cubic"), interpolationMenu);
    cubicInterpAction->setData( QVariant(dimension) );
    QObject::connect( cubicInterpAction, SIGNAL(triggered()), this, SLOT(onCubicInterpActionTriggered()) );
    interpolationMenu->addAction(cubicInterpAction);

    QAction* horizInterpAction = new QAction(tr("Horizontal"), interpolationMenu);
    horizInterpAction->setData( QVariant(dimension) );
    QObject::connect( horizInterpAction, SIGNAL(triggered()), this, SLOT(onHorizontalInterpActionTriggered()) );
    interpolationMenu->addAction(horizInterpAction);

    menu->addAction( interpolationMenu->menuAction() );

    return interpolationMenu;
}

void
KnobGui::createAnimationMenu(QMenu* menu,
                             int dimension)
{
    if ( (dimension == 0) && !getAllDimensionsVisible() ) {
        dimension = -1;
    }

    KnobIPtr knob = getKnob();
    assert( dimension >= -1 && dimension < knob->getDimension() );
    menu->clear();
    bool dimensionHasKeyframeAtTime = false;
    bool hasAllKeyframesAtTime = true;
    int nDims = knob->getDimension();


    if (dimension == -1 && nDims == 1) {
        dimension = 0;
    }


    for (int i = 0; i < nDims; ++i) {
        AnimationLevelEnum lvl = knob->getAnimationLevel(i);
        if (lvl != eAnimationLevelOnKeyframe) {
            hasAllKeyframesAtTime = false;
        } else if ( dimension == i && (lvl == eAnimationLevelOnKeyframe) ) {
            dimensionHasKeyframeAtTime = true;
        }
    }

    bool hasDimensionSlaved = false;
    bool hasAnimation = false;
    bool dimensionHasAnimation = false;
    bool isEnabled = true;
    bool dimensionIsSlaved = false;

    for (int i = 0; i < nDims; ++i) {
        if ( knob->isSlave(i) ) {
            hasDimensionSlaved = true;

            if (i == dimension) {
                dimensionIsSlaved = true;
            }
        }
        if (knob->getKeyFramesCount(ViewIdx(0), i) > 0) {
            hasAnimation = true;
            if (dimension == i) {
                dimensionHasAnimation = true;
            }
        }

        if (hasDimensionSlaved && hasAnimation) {
            break;
        }
        if ( !knob->isEnabled(i) ) {
            isEnabled = false;
        }
    }

    bool isAppKnob = knob->getHolder() && knob->getHolder()->getApp();

    if ( (knob->getDimension() > 1) && knob->isAnimationEnabled() && !hasDimensionSlaved && isAppKnob ) {
        ///Multi-dim actions
        if (!hasAllKeyframesAtTime) {
            QAction* setKeyAction = new QAction(tr("Set Key") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            setKeyAction->setData(-1);
            QObject::connect( setKeyAction, SIGNAL(triggered()), this, SLOT(onSetKeyActionTriggered()) );
            menu->addAction(setKeyAction);
            if (!isEnabled) {
                setKeyAction->setEnabled(false);
            }
        } else {
            QAction* removeKeyAction = new QAction(tr("Remove Key") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            removeKeyAction->setData(-1);
            QObject::connect( removeKeyAction, SIGNAL(triggered()), this, SLOT(onRemoveKeyActionTriggered()) );
            menu->addAction(removeKeyAction);
            if (!isEnabled) {
                removeKeyAction->setEnabled(false);
            }
        }

        if (hasAnimation) {
            QAction* removeAnyAnimationAction = new QAction(tr("Remove animation") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            removeAnyAnimationAction->setData(-1);
            QObject::connect( removeAnyAnimationAction, SIGNAL(triggered()), this, SLOT(onRemoveAnimationActionTriggered()) );
            if (!isEnabled) {
                removeAnyAnimationAction->setEnabled(false);
            }
            menu->addAction(removeAnyAnimationAction);
        }
    }
    if ( ( (dimension != -1) || (knob->getDimension() == 1) ) && knob->isAnimationEnabled() && !dimensionIsSlaved && isAppKnob ) {
        if ( !menu->isEmpty() ) {
            menu->addSeparator();
        }
        {
            ///Single dim action
            if (!dimensionHasKeyframeAtTime) {
                QAction* setKeyAction = new QAction(tr("Set Key"), menu);
                setKeyAction->setData(dimension);
                QObject::connect( setKeyAction, SIGNAL(triggered()), this, SLOT(onSetKeyActionTriggered()) );
                menu->addAction(setKeyAction);
                if (!isEnabled) {
                    setKeyAction->setEnabled(false);
                }
            } else {
                QAction* removeKeyAction = new QAction(tr("Remove Key"), menu);
                removeKeyAction->setData(dimension);
                QObject::connect( removeKeyAction, SIGNAL(triggered()), this, SLOT(onRemoveKeyActionTriggered()) );
                menu->addAction(removeKeyAction);
                if (!isEnabled) {
                    removeKeyAction->setEnabled(false);
                }
            }

            if (dimensionHasAnimation) {
                QAction* removeAnyAnimationAction = new QAction(tr("Remove animation"), menu);
                removeAnyAnimationAction->setData(dimension);
                QObject::connect( removeAnyAnimationAction, SIGNAL(triggered()), this, SLOT(onRemoveAnimationActionTriggered()) );
                menu->addAction(removeAnyAnimationAction);
                if (!isEnabled) {
                    removeAnyAnimationAction->setEnabled(false);
                }
            }
        }
    }
    if ( !menu->isEmpty() ) {
        menu->addSeparator();
    }

    if (hasAnimation && isAppKnob) {
        QAction* showInCurveEditorAction = new QAction(tr("Show in curve editor"), menu);
        QObject::connect( showInCurveEditorAction, SIGNAL(triggered()), this, SLOT(onShowInCurveEditorActionTriggered()) );
        menu->addAction(showInCurveEditorAction);
        if (!isEnabled) {
            showInCurveEditorAction->setEnabled(false);
        }

        if ( (knob->getDimension() > 1) && !hasDimensionSlaved ) {
            Menu* interpMenu = createInterpolationMenu(menu, -1, isEnabled);
            Q_UNUSED(interpMenu);
        }
        if (dimensionHasAnimation && !dimensionIsSlaved) {
            if ( (dimension != -1) || (knob->getDimension() == 1) ) {
                Menu* interpMenu = createInterpolationMenu(menu, dimension != -1 ? dimension : 0, isEnabled);
                Q_UNUSED(interpMenu);
            }
        }
    }


    {
        Menu* copyMenu = new Menu(menu);
        copyMenu->setTitle( tr("Copy") );

        if (dimension != -1 || nDims == 1) {
            if (hasAnimation && isAppKnob) {
                QAction* copyAnimationAction = new QAction(tr("Copy Animation"), copyMenu);
                copyAnimationAction->setData(dimension);
                QObject::connect( copyAnimationAction, SIGNAL(triggered()), this, SLOT(onCopyAnimationActionTriggered()) );
                copyMenu->addAction(copyAnimationAction);
            }


            QAction* copyValuesAction = new QAction(tr("Copy Value"), copyMenu);
            copyValuesAction->setData( QVariant(dimension) );
            copyMenu->addAction(copyValuesAction);
            QObject::connect( copyValuesAction, SIGNAL(triggered()), this, SLOT(onCopyValuesActionTriggered()) );


            if (isAppKnob) {
                QAction* copyLinkAction = new QAction(tr("Copy Link"), copyMenu);
                copyLinkAction->setData( QVariant(dimension) );
                copyMenu->addAction(copyLinkAction);
                QObject::connect( copyLinkAction, SIGNAL(triggered()), this, SLOT(onCopyLinksActionTriggered()) );
            }
        }

        if (knob->getDimension() > 1) {
            if (hasAnimation && isAppKnob) {
                QString title = tr("Copy Animation");
                title += QLatin1Char(' ');
                title += tr("(all dimensions)");
                QAction* copyAnimationAction = new QAction(title, copyMenu);
                copyAnimationAction->setData(-1);
                QObject::connect( copyAnimationAction, SIGNAL(triggered()), this, SLOT(onCopyAnimationActionTriggered()) );
                copyMenu->addAction(copyAnimationAction);
            }
            {
                QString title = tr("Copy Values");
                title += QLatin1Char(' ');
                title += tr("(all dimensions)");
                QAction* copyValuesAction = new QAction(title, copyMenu);
                copyValuesAction->setData(-1);
                copyMenu->addAction(copyValuesAction);
                QObject::connect( copyValuesAction, SIGNAL(triggered()), this, SLOT(onCopyValuesActionTriggered()) );
            }

            if (isAppKnob) {
                QString title = tr("Copy Link");
                title += QLatin1Char(' ');
                title += tr("(all dimensions)");
                QAction* copyLinkAction = new QAction(title, copyMenu);
                copyLinkAction->setData(-1);
                copyMenu->addAction(copyLinkAction);
                QObject::connect( copyLinkAction, SIGNAL(triggered()), this, SLOT(onCopyLinksActionTriggered()) );
            }

        }

        menu->addAction( copyMenu->menuAction() );
    }

    ///If the clipboard is either empty or has no animation, disable the Paste animation action.
    KnobIPtr fromKnob;
    KnobClipBoardType type;

    //cbDim is ignored for now
    int cbDim;
    appPTR->getKnobClipBoard(&type, &fromKnob, &cbDim);


    if (fromKnob && (fromKnob != knob) && isAppKnob) {
        if ( fromKnob->typeName() == knob->typeName() ) {
            QString titlebase;
            if (type == eKnobClipBoardTypeCopyValue) {
                titlebase = tr("Paste Value");
            } else if (type == eKnobClipBoardTypeCopyAnim) {
                titlebase = tr("Paste Animation");
            } else if (type == eKnobClipBoardTypeCopyLink) {
                titlebase = tr("Paste Link");
            }

            bool ignorePaste = (!knob->isAnimationEnabled() && type == eKnobClipBoardTypeCopyAnim) ||
                               ( (dimension == -1 || cbDim == -1) && knob->getDimension() != fromKnob->getDimension() );
            if (!ignorePaste) {
                if ( (cbDim == -1) && ( fromKnob->getDimension() == knob->getDimension() ) && !hasDimensionSlaved ) {
                    QString title = titlebase;
                    if (knob->getDimension() > 1) {
                        title += QLatin1Char(' ');
                        title += tr("(all dimensions)");
                    }
                    QAction* pasteAction = new QAction(title, menu);
                    pasteAction->setData(-1);
                    QObject::connect( pasteAction, SIGNAL(triggered()), this, SLOT(onPasteActionTriggered()) );
                    menu->addAction(pasteAction);
                    if (!isEnabled) {
                        pasteAction->setEnabled(false);
                    }
                }

                if ( ( (dimension != -1) || (knob->getDimension() == 1) ) && !dimensionIsSlaved ) {
                    QAction* pasteAction = new QAction(titlebase, menu);
                    pasteAction->setData(dimension != -1 ? dimension : 0);
                    QObject::connect( pasteAction, SIGNAL(triggered()), this, SLOT(onPasteActionTriggered()) );
                    menu->addAction(pasteAction);
                    if (!isEnabled) {
                        pasteAction->setEnabled(false);
                    }
                }
            }
        }
    }

    if ( (knob->getDimension() > 1) && !hasDimensionSlaved ) {
        QAction* resetDefaultAction = new QAction(tr("Reset to default") + QLatin1Char(' ') + tr("(all dimensions)"), _imp->copyRightClickMenu);
        resetDefaultAction->setData( QVariant(-1) );
        QObject::connect( resetDefaultAction, SIGNAL(triggered()), this, SLOT(onResetDefaultValuesActionTriggered()) );
        menu->addAction(resetDefaultAction);
        if (!isEnabled) {
            resetDefaultAction->setEnabled(false);
        }
    }
    if ( ( (dimension != -1) || (knob->getDimension() == 1) ) && !dimensionIsSlaved ) {
        QAction* resetDefaultAction = new QAction(tr("Reset to default"), _imp->copyRightClickMenu);
        resetDefaultAction->setData( QVariant(dimension) );
        QObject::connect( resetDefaultAction, SIGNAL(triggered()), this, SLOT(onResetDefaultValuesActionTriggered()) );
        menu->addAction(resetDefaultAction);
        if (!isEnabled) {
            resetDefaultAction->setEnabled(false);
        }
    }

    if ( !menu->isEmpty() ) {
        menu->addSeparator();
    }


    bool dimensionHasExpression = false;
    bool hasExpression = false;
    for (int i = 0; i < knob->getDimension(); ++i) {
        std::string dimExpr = knob->getExpression(i);
        if (i == dimension) {
            dimensionHasExpression = !dimExpr.empty();
        }
        hasExpression |= !dimExpr.empty();
    }
    if ( (knob->getDimension() > 1) && !hasDimensionSlaved && isAppKnob ) {
        QAction* setExprsAction = new QAction( ( hasExpression ? tr("Edit expression") :
                                                 tr("Set expression") ) + QLatin1Char(' ') + tr("(all dimensions)"), menu );
        setExprsAction->setData(-1);
        QObject::connect( setExprsAction, SIGNAL(triggered()), this, SLOT(onSetExprActionTriggered()) );
        if (!isEnabled) {
            setExprsAction->setEnabled(false);
        }
        menu->addAction(setExprsAction);

        if (hasExpression) {
            QAction* clearExprAction = new QAction(tr("Clear expression") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            QObject::connect( clearExprAction, SIGNAL(triggered()), this, SLOT(onClearExprActionTriggered()) );
            clearExprAction->setData(-1);
            if (!isEnabled) {
                clearExprAction->setEnabled(false);
            }
            menu->addAction(clearExprAction);
        }
    }
    if ( ( (dimension != -1) || (knob->getDimension() == 1) ) && !dimensionIsSlaved && isAppKnob ) {
        QAction* setExprAction = new QAction(dimensionHasExpression ? tr("Edit expression...") : tr("Set expression..."), menu);
        QObject::connect( setExprAction, SIGNAL(triggered()), this, SLOT(onSetExprActionTriggered()) );
        setExprAction->setData(dimension);
        if (!isEnabled) {
            setExprAction->setEnabled(false);
        }
        menu->addAction(setExprAction);

        if (dimensionHasExpression) {
            QAction* clearExprAction = new QAction(tr("Clear expression"), menu);
            QObject::connect( clearExprAction, SIGNAL(triggered()), this, SLOT(onClearExprActionTriggered()) );
            clearExprAction->setData(dimension);
            if (!isEnabled) {
                clearExprAction->setEnabled(false);
            }
            menu->addAction(clearExprAction);
        }
    }


    ///find-out to which node that master knob belongs to
    KnobHolder* holder = knob->getHolder();
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(holder);
    NodeCollectionPtr collec;
    NodeGroup* isCollecGroup = 0;
    if (isEffect) {
        collec = isEffect->getNode()->getGroup();
        isCollecGroup = dynamic_cast<NodeGroup*>( collec.get() );
    }


    if ( isAppKnob && ( ( hasDimensionSlaved && (dimension == -1) ) || dimensionIsSlaved ) ) {
        menu->addSeparator();

        KnobIPtr aliasMaster = knob->getAliasMaster();
        std::string knobName;
        if ( aliasMaster || ((dimension != -1 || knob->getDimension() == 1) && dimensionIsSlaved) ) {

            KnobIPtr masterKnob;
            std::pair<int, KnobIPtr> master;
            if (aliasMaster) {
                masterKnob = aliasMaster;
            } else {
                master = knob->getMaster(dimension);
                masterKnob = master.second;
            }

            KnobHolder* masterHolder = masterKnob->getHolder();
            if (masterHolder) {
                TrackMarker* isTrackMarker = dynamic_cast<TrackMarker*>(masterHolder);
                EffectInstance* isEffect = dynamic_cast<EffectInstance*>(masterHolder);
                if (isTrackMarker) {
                    knobName.append( isTrackMarker->getContext()->getNode()->getScriptName() );
                    knobName += '.';
                    knobName += isTrackMarker->getScriptName_mt_safe();
                } else if (isEffect) {
                    knobName += isEffect->getScriptName_mt_safe();
                }

            }


            knobName.append(".");
            knobName.append( masterKnob->getName() );
            if ( !aliasMaster && (masterKnob->getDimension() > 1) ) {
                knobName.append(".");
                knobName.append( masterKnob->getDimensionName(master.first) );
            }
        }
        QString actionText;
        if (aliasMaster) {
            actionText.append( tr("Remove Alias link") );
        } else {
            actionText.append( tr("Unlink") );
        }
        if ( !knobName.empty() ) {
            actionText.append( QString::fromUtf8(" from ") );
            actionText.append( QString::fromUtf8( knobName.c_str() ) );
        }
        QAction* unlinkAction = new QAction(actionText, menu);
        unlinkAction->setData( QVariant(dimension) );
        QObject::connect( unlinkAction, SIGNAL(triggered()), this, SLOT(onUnlinkActionTriggered()) );
        menu->addAction(unlinkAction);
    }
    KnobI::ListenerDimsMap listeners;
    knob->getListeners(listeners);
    if ( !listeners.empty() ) {
        KnobIPtr listener = listeners.begin()->first.lock();
        if ( listener && (listener->getAliasMaster() == knob) ) {
            QAction* removeAliasLink = new QAction(tr("Remove alias link"), menu);
            QObject::connect( removeAliasLink, SIGNAL(triggered()), this, SLOT(onRemoveAliasLinkActionTriggered()) );
            menu->addAction(removeAliasLink);
        }
    }
    if ( isCollecGroup && !knob->getAliasMaster() ) {
        QAction* createMasterOnGroup = new QAction(tr("Create alias on group"), menu);
        QObject::connect( createMasterOnGroup, SIGNAL(triggered()), this, SLOT(onCreateAliasOnGroupActionTriggered()) );
        menu->addAction(createMasterOnGroup);
    }
} // createAnimationMenu

KnobIPtr
KnobGui::createDuplicateOnNode(EffectInstance* effect,
                               bool makeAlias,
                               const KnobPagePtr& page,
                               const KnobGroupPtr& group,
                               int indexInParent)
{
    ///find-out to which node that master knob belongs to
    assert( getKnob()->getHolder()->getApp() );
    KnobIPtr knob = getKnob();

    if (!makeAlias) {
        for (int i = 0; i < knob->getDimension(); ++i) {
            std::string expr = knob->getExpression(i);
            if ( !expr.empty() ) {
                StandardButtonEnum rep = Dialogs::questionDialog( tr("Expression").toStdString(), tr("This operation will create "
                                                                                                     "an expression link between this parameter and the new parameter on the group"
                                                                                                     " which will wipe the current expression(s).\n"
                                                                                                     "Continue anyway?").toStdString(), false,
                                                                  StandardButtons(eStandardButtonOk | eStandardButtonCancel) );
                if (rep != eStandardButtonYes) {
                    return KnobIPtr();
                }
            }
        }
    }

    EffectInstance* isEffect = dynamic_cast<EffectInstance*>( knob->getHolder() );
    if (!isEffect) {
        return KnobIPtr();
    }
    const std::string& nodeScriptName = isEffect->getNode()->getScriptName();
    std::string newKnobName = nodeScriptName +  knob->getName();
    KnobIPtr ret;
    try {
        ret = knob->createDuplicateOnHolder(effect,
                                            page,
                                            group,
                                            indexInParent,
                                            makeAlias,
                                            newKnobName,
                                            knob->getLabel(),
                                            knob->getHintToolTip(),
                                            true,
                                            true);
    } catch (const std::exception& e) {
        Dialogs::errorDialog( tr("Error while creating parameter").toStdString(), e.what() );

        return KnobIPtr();
    }

    if (ret) {
        NodeGuiIPtr groupNodeGuiI = effect->getNode()->getNodeGui();
        NodeGui* groupNodeGui = dynamic_cast<NodeGui*>( groupNodeGuiI.get() );
        assert(groupNodeGui);
        if (groupNodeGui) {
            groupNodeGui->ensurePanelCreated();
        }
    }
    effect->getApp()->triggerAutoSave();

    return ret;
} // KnobGui::createDuplicateOnNode

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KnobGui.cpp"
