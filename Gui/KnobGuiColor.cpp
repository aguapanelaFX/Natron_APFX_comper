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

#include "KnobGuiColor.h"
#include "Gui/SolvfxTheme.h"

#include <QConicalGradient>

#include <QPainter>

#include <cfloat>
#include <algorithm> // min, max
#include <stdexcept>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QImage>
#include <cstdio>
#include <QPushButton>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QStyle>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QHeaderView>
#include <QApplication>
#include <QScrollArea>
#include <QWidgetAction>
#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QKeyEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
#include <QDebug>
#include <QFontComboBox>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Lut.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewIdx.h"

#include "Gui/Button.h"
#include "Gui/ClickableLabel.h"
#include "Gui/ComboBox.h"
#include "Gui/CurveGui.h"
#include "Gui/DockablePanel.h"
#include "Gui/GroupBoxLabel.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/GuiMacros.h"
#include "Gui/KnobUndoCommand.h"
#include "Gui/Label.h"
#include "Gui/NewLayerDialog.h"
#include "Gui/ProjectGui.h"
#include "Gui/ScaleSliderQWidget.h"
#include "Gui/SpinBox.h"
#include "Gui/SpinBoxValidator.h"
#include "Gui/TabGroup.h"

#include <ofxNatron.h>


NATRON_NAMESPACE_ENTER


ColorPickerLabel::ColorPickerLabel(KnobGuiColor* knob,
                                   QWidget* parent)
    : Label(parent)
    , _pickingEnabled(false)
    , _knob(knob)
{
    setMouseTracking(true);
}

void
ColorPickerLabel::mousePressEvent(QMouseEvent*)
{
    if (!_knob) {
        return;
    }
    _pickingEnabled = !_pickingEnabled;
    Q_EMIT pickingEnabled(_pickingEnabled);
    setColor(_currentColor); //< refresh the icon
}

void
ColorPickerLabel::enterEvent(QtCompat::QEnterEvent*)
{
    QToolTip::showText( QCursor::pos(), toolTip() );
}

void
ColorPickerLabel::leaveEvent(QEvent*)
{
    QToolTip::hideText();
}

void
ColorPickerLabel::setPickingEnabled(bool enabled)
{
    if ( !isEnabled() ) {
        return;
    }
    _pickingEnabled = enabled;
    setColor(_currentColor);
}

void
ColorPickerLabel::setEnabledMode(bool enabled)
{
    setEnabled(enabled);
    if (!enabled && _pickingEnabled) {
        _pickingEnabled = false;
        setColor(_currentColor);
        if (_knob) {
            _knob->getGui()->removeColorPicker( std::dynamic_pointer_cast<KnobColor>( _knob->getKnob() ) );
        }
    }
}

void
ColorPickerLabel::setColor(const QColor & color)
{
    _currentColor = color;

    if (_pickingEnabled && _knob) {
        //draw the picker on top of the label
        QPixmap pickerIcon;
        appPTR->getIcon(NATRON_PIXMAP_COLOR_PICKER, &pickerIcon);
        QImage pickerImg = pickerIcon.toImage();
        QImage img(pickerIcon.width(), pickerIcon.height(), QImage::Format_ARGB32);
        img.fill( color.rgb() );


        int h = pickerIcon.height();
        int w = pickerIcon.width();
        for (int i = 0; i < h; ++i) {
            const QRgb* data = (QRgb*)pickerImg.scanLine(i);
            if ( (i == 0) || (i == h - 1) ) {
                for (int j = 0; j < w; ++j) {
                    img.setPixel( j, i, qRgb(0, 0, 0) );
                }
            } else {
                for (int j = 0; j < w; ++j) {
                    if ( (j == 0) || (j == w - 1) ) {
                        img.setPixel( j, i, qRgb(0, 0, 0) );
                    } else {
                        int alpha = qAlpha(data[j]);
                        if (alpha > 0) {
                            img.setPixel(j, i, data[j]);
                        }
                    }
                }
            }
        }
        QPixmap pix = QPixmap::fromImage(img); //.scaled(20, 20);
        setPixmap(pix);
    } else {
        QImage img(NATRON_MEDIUM_BUTTON_SIZE, NATRON_MEDIUM_BUTTON_SIZE, QImage::Format_ARGB32);
        int h = img.height();
        int w = img.width();
        QRgb c = color.rgb();
        for (int i = 0; i < h; ++i) {
            if ( (i == 0) || (i == h - 1) ) {
                for (int j = 0; j < w; ++j) {
                    img.setPixel( j, i, qRgb(0, 0, 0) );
                }
            } else {
                for (int j = 0; j < w; ++j) {
                    if ( (j == 0) || (j == w - 1) ) {
                        img.setPixel( j, i, qRgb(0, 0, 0) );
                    } else {
                        img.setPixel(j, i, c);
                    }
                }
            }
        }
        QPixmap pix = QPixmap::fromImage(img);
        setPixmap(pix);
    }
} // ColorPickerLabel::setColor

KnobGuiColor::KnobGuiColor(KnobIPtr knob,
                           KnobGuiContainerI *container)
    : KnobGuiValue(knob, container)
    , _knob( std::dynamic_pointer_cast<KnobColor>(knob) )
    , _colorLabel(0)
    , _colorSelector(0)
    , _colorSelectorButton(0)
    , _lastColor()
    , _useSimplifiedUI(true)
    , _solvfxColorEdited(false)
{
    KnobColorPtr k = _knob.lock();
    assert(k);
    if (!k) {
        throw std::logic_error(__func__);
    }
    int nDims = k->getDimension();

    assert(nDims == 1 || nDims == 3 || nDims == 4);
    if (nDims != 1 && nDims != 3 && nDims != 4) {
        throw std::logic_error("A color Knob can only have dimension 1, 3 or 4");
    }

    _lastColor.resize(nDims);
    _useSimplifiedUI = isViewerUIKnob() || ( k && k->isSimplified() );
}

void
KnobGuiColor::connectKnobSignalSlots()
{
    KnobColorPtr knob = _knob.lock();
    QObject::connect( this, SIGNAL(dimensionSwitchToggled(bool)), knob.get(), SLOT(onDimensionSwitchToggled(bool)) );
    QObject::connect( knob.get(), SIGNAL(mustActivateAllDimensions()), this, SLOT(onMustShowAllDimension()) );
    QObject::connect( knob.get(), SIGNAL(pickingEnabled(bool)), this, SLOT(setPickingEnabled(bool)) );
}

void
KnobGuiColor::getIncrements(std::vector<double>* increments) const
{
    KnobColorPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    int nDims = knob->getDimension();

    assert(nDims == 1 || nDims == 3 || nDims == 4);
    if (nDims != 1 && nDims != 3 && nDims != 4) {
        throw std::logic_error("A color Knob can only have dimension 1, 3 or 4");
    }

    increments->resize(nDims);
    for (int i = 0; i < nDims; ++i) {
        (*increments)[i] = 0.001;
    }
}

void
KnobGuiColor::getDecimals(std::vector<int>* decimals) const
{
    KnobColorPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    int nDims = knob->getDimension();

    assert(nDims == 1 || nDims == 3 || nDims == 4);
    if (nDims != 1 && nDims != 3 && nDims != 4) {
        throw std::logic_error("A color Knob can only have dimension 1, 3 or 4");
    }

    decimals->resize(nDims);
    for (int i = 0; i < nDims; ++i) {
        (*decimals)[i] = 6;
    }
}

void
KnobGuiColor::addExtraWidgets(QHBoxLayout* containerLayout)
{
    containerLayout->addSpacing( TO_DPIX(6) );
    KnobColorPtr knob = _knob.lock();
    _colorLabel = new ColorPickerLabel( _useSimplifiedUI ? NULL : this, containerLayout->widget() );
    if (!_useSimplifiedUI) {
        _colorLabel->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("To pick a color on a viewer, click this and then press control + left click on any viewer.\n"
                                                                   "You can also pick the average color of a given rectangle by holding control + shift + left click\n. "
                                                                   "To deselect the picker left click anywhere."
                                                                   "Note that by default %1 converts to linear the color picked\n"
                                                                   "because all the processing pipeline is linear, but you can turn this off in the\n"
                                                                   "preferences panel.").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ), NATRON_NAMESPACE::WhiteSpaceNormal) );
    }

    QSize medSize( TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_SIZE) );
    QSize medIconSize( TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_ICON_SIZE) );

    _colorLabel->setFixedSize(medSize);
    QObject::connect( _colorLabel, SIGNAL(pickingEnabled(bool)), this, SLOT(onPickingEnabled(bool)) );
    containerLayout->addWidget(_colorLabel);
    containerLayout->addSpacing( TO_DPIX(2) );

    if (_useSimplifiedUI) {
        containerLayout->addSpacing( TO_DPIX(5) );
    }

    // add color selector popup
    // SOLVFX (Nov 11): painted colour wheel, saturation -30% (not "radioactive")
    QPixmap colorSelectorPix;
    {
        const int sz = TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE) * 2;
        QImage img(sz, sz, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter wp(&img);
        wp.setRenderHint(QPainter::Antialiasing, true);
        QConicalGradient cg(sz / 2., sz / 2., 0.);
        for (int i = 0; i <= 6; ++i) {
            cg.setColorAt( i / 6., QColor::fromHsvF( (i % 6) / 6., 0.81 * 0.7, 0.9 ) );
        }
        const double m = sz * 0.12;
        wp.setPen( QPen(QColor(0x1a, 0x1a, 0x1a), sz / 18.) );
        wp.setBrush(cg);
        wp.drawEllipse( QRectF(m, m, sz - 2 * m, sz - 2 * m) );
        wp.setPen(Qt::NoPen);
        wp.setBrush( QColor(255, 255, 255, 120) );
        const double c = sz * 0.2;
        wp.drawEllipse( QRectF(sz / 2. - c, sz / 2. - c, 2 * c, 2 * c) );
        wp.end();
        colorSelectorPix = QPixmap::fromImage(img);
    }

    _colorSelectorButton = new QToolButton( containerLayout->widget() );
    _colorSelectorButton->setObjectName( QString::fromUtf8("ColorSelectorButton") );
    _colorSelectorButton->setIcon( QIcon(colorSelectorPix) );
    _colorSelectorButton->setFixedSize(medSize);
    _colorSelectorButton->setIconSize(medIconSize);
    _colorSelectorButton->setPopupMode(QToolButton::DelayedPopup); // SOLVFX: no popup, opens a window
    _colorSelectorButton->setArrowType(Qt::NoArrow);
    _colorSelectorButton->setAutoRaise(false);
    _colorSelectorButton->setCheckable(false);
    _colorSelectorButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Open Color Selector"), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _colorSelectorButton->setFocusPolicy(Qt::NoFocus);

    // SOLVFX: the Nuke-style color panel opens in its own movable window
    QObject::connect( _colorSelectorButton, SIGNAL(clicked()), this, SLOT(onColorSelectorButtonClicked()) );
    containerLayout->addWidget(_colorSelectorButton);

    if (_useSimplifiedUI) {
        KnobGuiValue::_hide();
        enableRightClickMenu(_colorLabel, -1);
    }
}

KnobGuiColor::~KnobGuiColor()
{
    if (_colorWindow) {
        delete _colorWindow.data();
    }
    _colorSelector = 0;
}

void
KnobGuiColor::onColorSelectorButtonClicked()
{
    KnobColorPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    if (!_colorWindow) {
        SolvfxColorWindow* window = new SolvfxColorWindow( getGui() );
        _colorSelector = new SolvfxColorPanel(knob->getDimension() == 4, window);
        window->layout()->addWidget(_colorSelector);
        // SOLVFX: explicit "Accept & close" (closing the window also keeps the color)
        {
            QWidget* bar = new QWidget(window);
            QHBoxLayout* bl = new QHBoxLayout(bar);
            bl->setContentsMargins( TO_DPIX(6), TO_DPIY(2), TO_DPIX(6), TO_DPIY(6) );
            bl->addStretch();
            QPushButton* accept = new QPushButton( tr("Accept && close"), bar );
            accept->setFocusPolicy(Qt::NoFocus);
            if ( SolvfxTheme::modernPanels() ) {
                bl->setContentsMargins( TO_DPIX(10), TO_DPIY(4), TO_DPIX(10), TO_DPIY(8) );
                accept->setFixedHeight( TO_DPIY(SolvfxTokens::kBottomButtonH) );
                accept->setMinimumWidth( TO_DPIX(SolvfxTokens::kBottomButtonW + 30) );
                accept->setStyleSheet( SolvfxTheme::applyTokens( QString::fromUtf8(
                    "QPushButton { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @button-top@, stop:1 @button-bottom@);"
                    " border: 1px solid @field-border@; border-radius: @button-radius@; padding: 0px @button-pad-x@; }"
                    "QPushButton:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #5a5a5a, stop:1 #444444); }" ) ) );
            }
            QObject::connect( accept, &QPushButton::clicked, window, &QWidget::close );
            bl->addWidget(accept);
            window->layout()->addWidget(bar);
        }
        QObject::connect( _colorSelector, SIGNAL( colorChanged(float, float, float, float) ),
                          this, SLOT( onColorSelectorChanged(float, float, float, float) ) );
        QObject::connect( _colorSelector, SIGNAL( updateColor() ),
                          this, SLOT( updateColorSelector() ) );
        _colorWindow = window;
        window->installEventFilter(this); // commit the color when the window closes

        // open next to the mouse, inside the screen (at the size it had last time, if any)
        window->adjustSize();
        if ( window->property("solvfxRestoredSize").isValid() ) {
            window->resize( window->property("solvfxRestoredSize").toSize().expandedTo( window->minimumSize() ) );
        }
        QPoint pos = QCursor::pos() + QPoint(16, 16);
        QScreen* screen = QGuiApplication::screenAt( QCursor::pos() );
        if (screen) {
            QRect avail = screen->availableGeometry();
            pos.setX( std::max( avail.left(), std::min( pos.x(), avail.right() - window->width() ) ) );
            pos.setY( std::max( avail.top(), std::min( pos.y(), avail.bottom() - window->height() - 30 ) ) );
        }
        window->move(pos);
    }
    // title like Nuke: "Grade1.white"
    QString title = QString::fromUtf8( knob->getName().c_str() );
    EffectInstance* effect = dynamic_cast<EffectInstance*>( knob->getHolder() );
    if ( effect && effect->getNode() ) {
        title = QString::fromUtf8( effect->getNode()->getScriptName_mt_safe().c_str() ) + QLatin1Char('.') + title;
    }
    _colorWindow->setWindowTitle(title);
    // SOLVFX: no field of the panel keeps the keyboard focus behind the window (a stale
    // value field getting the focus back when the window closes could write its old value)
    if ( QApplication::focusWidget() ) {
        QApplication::focusWidget()->clearFocus();
    }
    _solvfxColorEdited = false;
    _colorWindow->show();
    _colorWindow->raise();
    _colorWindow->activateWindow();
}

void
KnobGuiColor::onMustShowAllDimension()
{
    onDimensionSwitchClicked(true);
}

void
KnobGuiColor::onColorSelectorChanged(float r,
                                     float g,
                                     float b,
                                     float a)
{
    KnobColorPtr knob = _knob.lock();
    int nDims = knob->getDimension();

    assert(nDims == 1 || nDims == 3 || nDims == 4);
    if (nDims != 1 && nDims != 3 && nDims != 4) {
        throw std::logic_error("A color Knob can only have dimension 1, 3 or 4");
    }

    if (nDims == 1) {
        knob->setValue(r, ViewSpec::all(), 0);
    } else if (nDims == 3) {
        knob->setValues(r, g, b,
                        ViewSpec::all(),
                        eValueChangedReasonNatronInternalEdited);
    } else if (nDims == 4) {
        knob->setValues(r, g, b, a,
                        ViewSpec::all(),
                        eValueChangedReasonNatronInternalEdited);
    }
    if ( getGui() ) {
        getGui()->setDraftRenderEnabled(true);
    }
    _solvfxColorEdited = true;
}

bool
KnobGuiColor::eventFilter(QObject* o,
                          QEvent* e)
{
    if ( _colorWindow && (o == _colorWindow.data()) && (e->type() == QEvent::Hide) ) {
        solvfxCommitColorWindow();
    }

    return KnobGuiValue::eventFilter(o, e);
}

// SOLVFX: closing the color window keeps its color: the values the window set while
// dragging are committed as a user edit (plug-in notified, full-quality render, panel
// fields refreshed)
void
KnobGuiColor::solvfxCommitColorWindow()
{
    if (!_solvfxColorEdited) {
        return;
    }
    _solvfxColorEdited = false;
    KnobColorPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    if ( getGui() ) {
        getGui()->setDraftRenderEnabled(false);
    }
    const int nDims = knob->getDimension();
    const double r = knob->getValue(0);
    const double g = (nDims > 1) ? knob->getValue(1) : r;
    const double b = (nDims > 2) ? knob->getValue(2) : r;
    const double a = (nDims > 3) ? knob->getValue(3) : 1.;
    if (nDims == 1) {
        knob->setValue(r, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    } else if (nDims == 3) {
        knob->setValues(r, g, b, ViewSpec::all(), eValueChangedReasonUserEdited);
    } else if (nDims == 4) {
        knob->setValues(r, g, b, a, ViewSpec::all(), eValueChangedReasonUserEdited);
    }
    for (int i = 0; i < nDims; ++i) {
        onInternalValueChanged(ViewSpec::all(), i, (int)eValueChangedReasonNatronInternalEdited); // refresh the fields
    }
    if ( getGui() ) {
        getGui()->renderAllViewers(true);
    }
}

void
KnobGuiColor::updateLabel(double r,
                          double g,
                          double b,
                          double a)
{
    QColor color;
    KnobColorPtr knob = _knob.lock();
    bool simple = _useSimplifiedUI;

    color.setRgbF( Image::clamp<qreal>(simple ? r : Color::to_func_srgb(r), 0., 1.),
                   Image::clamp<qreal>(simple ? g : Color::to_func_srgb(g), 0., 1.),
                   Image::clamp<qreal>(simple ? b : Color::to_func_srgb(b), 0., 1.),
                   Image::clamp<qreal>(a, 0., 1.) );
    _colorLabel->setColor(color);
}

void
KnobGuiColor::setPickingEnabled(bool enabled)
{
    if (!_colorLabel) {
        return;
    }
    if (_colorLabel->isPickingEnabled() == enabled) {
        return;
    }
    _colorLabel->setPickingEnabled(enabled);
    onPickingEnabled(enabled);
}

void
KnobGuiColor::onPickingEnabled(bool enabled)
{
    if ( getKnob()->getHolder()->getApp() ) {
        if (enabled) {
            getGui()->registerNewColorPicker( _knob.lock() );
        } else {
            getGui()->removeColorPicker( _knob.lock() );
        }
    }
}

void
KnobGuiColor::_hide()
{
    if (!_useSimplifiedUI) {
        KnobGuiValue::_hide();
    }
    _colorLabel->hide();
    _colorSelectorButton->hide();
}

void
KnobGuiColor::_show()
{
    if (!_useSimplifiedUI) {
        KnobGuiValue::_show();
    }
    _colorLabel->show();
    _colorSelectorButton->show();
}

void
KnobGuiColor::updateExtraGui(const std::vector<double>& values)
{
    assert(values.size() > 0);
    double r = values[0];
    double g = r;
    double b = r;
    double a = r;
    if (values.size() > 1) {
        g = values[1];
    }
    if (values.size() > 2) {
        b = values[2];
    }
    if (values.size() > 3) {
        a = values[3];
    }
    updateLabel(r, g, b, a);
}

void
KnobGuiColor::onDimensionsFolded()
{
    KnobColorPtr knob = _knob.lock();
    int nDims = knob->getDimension();

    assert(nDims == 1 || nDims == 3 || nDims == 4);
    if (nDims != 1 && nDims != 3 && nDims != 4) {
        throw std::logic_error("A color Knob can only have dimension 1, 3 or 4");
    }

    for (int i = 0; i < nDims; ++i) {
        SpinBox* sb = 0;
        getSpinBox(i, &sb);
        assert(sb);
        sb->setUseLineColor(false, Qt::red);
    }
    Q_EMIT dimensionSwitchToggled(false);
}

void
KnobGuiColor::onDimensionsExpanded()
{
    QColor colors[4];

    colors[0] = QColor(0xd3, 0x3a, 0x3a);
    colors[1] = QColor(0x2f, 0xa8, 0x4f);
    colors[2] = QColor(0x55, 0x77, 0xff);
    colors[3] = QColor(0xc8, 0xc8, 0xc8);

    KnobColorPtr knob = _knob.lock();
    int nDims = knob->getDimension();

    assert(nDims == 1 || nDims == 3 || nDims == 4);
    if (nDims != 1 && nDims != 3 && nDims != 4) {
        throw std::logic_error("A color Knob can only have dimension 1, 3 or 4");
    }

    for (int i = 0; i < nDims; ++i) {
        SpinBox* sb = 0;
        Label* label = 0;
        getSpinBox(i, &sb, &label);
        assert(sb);
        sb->setUseLineColor(true, colors[i]);
        if (label) {
            label->hide(); // SOLVFX: colour underline instead of r/g/b/a letters
        }
    }
    std::fprintf( stderr, "[SOLVFX] colour underlines on %s (%d fields)\n", knob->getName().c_str(), nDims );
    Q_EMIT dimensionSwitchToggled(true);
}

void
KnobGuiColor::setEnabledExtraGui(bool enabled)
{
    _colorLabel->setEnabledMode(enabled);
    _colorSelectorButton->setEnabled(enabled);
}

void
KnobGuiColor::updateColorSelector()
{
    if (!_colorSelector) {
        return;
    }
    KnobColorPtr knob = _knob.lock();
    const int nDims = knob->getDimension();
    double curR = knob->getValue(0);

    assert(nDims == 1 || nDims == 3 || nDims == 4);
    if (nDims != 1 && nDims != 3 && nDims != 4) {
        throw std::logic_error("A color Knob can only have dimension 1, 3 or 4");
    }

    double curG = curR;
    double curB = curR;
    double curA = 1.;
    if (nDims > 1) {
        curG = knob->getValue(1);
        curB = knob->getValue(2);
    }
    if (nDims > 3) {
        curA = knob->getValue(3);
    }

    // SOLVFX: the Nuke-style panel handles HDR and negative values
    _colorSelector->setColor(curR, curG, curB, curA);
}

bool
KnobGuiColor::isAutoFoldDimensionsEnabled() const
{
    // [FD] I think all color parameters should be folded automatically:
    // Grade and ColorCorrect are some of the most used nodes,
    // and they have "A" channel uncked by default, so we don't care if colors
    // are folded.
    // The only case where this could matter are the "Draw" nodes (Rectangle, Constant, etc.),
    // but these are rarely used compared to "Color" nodes.
    return true;
    //KnobColorPtr knob = _knob.lock();
    //if (!knob) {
    //    return false;
    //}
    //return knob->getDimension() == 3;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KnobGuiColor.cpp"
