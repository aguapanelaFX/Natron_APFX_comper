/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "SolvfxTheme.h"

#include <QFile>
#include <QTextStream>
#include <QApplication>
#include <QEvent>
#include <QPushButton>
#include <QLineEdit>
#include <QTextEdit>
#include <QPlainTextEdit>

#include "Gui/ComboBox.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"

#include "Engine/AppManager.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace SolvfxTheme {
bool
modernPanels()
{
    // read once: switching needs a restart (widgets are sized when they are created)
    static int cached = -1;
    if (cached == -1) {
        SettingsPtr s = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
        if (!s) {
            return true;
        }
        cached = s->isSolvfxModernPanelsEnabled() ? 1 : 0;
    }

    return cached == 1;
}

QString
applyTokens(const QString& qssIn)
{
    QString qss = qssIn;
    int n = 0;
    const SolvfxTokens::Token* t = SolvfxTokens::tokens(&n);
    for (int i = 0; i < n; ++i) {
        const QString key = QLatin1Char('@') + QString::fromUtf8(t[i].name) + QLatin1Char('@');
        const QString value = (t[i].px >= 0) ? QString::number(t[i].px) + QString::fromUtf8("px") : QString::fromUtf8(t[i].text);
        qss.replace(key, value);
    }

    return qss;
}

QString
modernPanelsStyleSheet()
{
    if ( !modernPanels() ) {
        return QString();
    }
    QFile f( QString::fromUtf8(":/Resources/Stylesheets/solvfx_modern_panels.qss") );
    if ( !f.open(QIODevice::ReadOnly | QIODevice::Text) ) {
        return QString();
    }
    QTextStream in(&f);
    QString all = in.readAll();
    // the rest of the UI (menus, pane tabs, splitters, scrollbars, tables, dialogs)
    {
        QFile u( QString::fromUtf8(":/Resources/Stylesheets/solvfx_modern_ui.qss") );
        if ( u.open(QIODevice::ReadOnly | QIODevice::Text) ) {
            QTextStream uin(&u);
            all = uin.readAll() + QLatin1Char('\n') + all;  // panel rules after, so they win inside panels
        }
    }

    return applyTokens(all) +
           QString::fromUtf8("\nNatron--DockablePanel QWidget { font-size: %1pt; }\n"
                             "Natron--DockablePanel QTabBar::tab { font-size: %2pt; }\n").arg(SolvfxTokens::kFontPt).arg(SolvfxTokens::kTabFontPt);
}
namespace {
class SolvfxShapeFilter
    : public QObject
{
public:
    explicit SolvfxShapeFilter(QObject* parent) : QObject(parent) {}

protected:
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (e->type() == QEvent::Polish) {
            // text you can type in shows the text cursor (I-beam); everything else keeps the SOLVFX arrow
            if ( QLineEdit* le = qobject_cast<QLineEdit*>(o) ) {
                le->setCursor( le->isReadOnly() ? QCursor(Qt::ArrowCursor) : QCursor(Qt::IBeamCursor) );
            } else if ( QTextEdit* te = qobject_cast<QTextEdit*>(o) ) {
                te->viewport()->setCursor( te->isReadOnly() ? QCursor(Qt::ArrowCursor) : QCursor(Qt::IBeamCursor) );
            } else if ( QPlainTextEdit* pe = qobject_cast<QPlainTextEdit*>(o) ) {
                pe->viewport()->setCursor( pe->isReadOnly() ? QCursor(Qt::ArrowCursor) : QCursor(Qt::IBeamCursor) );
            }
            if ( QPushButton* b = qobject_cast<QPushButton*>(o) ) {
                // text buttons only (icon buttons keep their size); short texts ("4", "=") stay small
                if ( (b->text().size() > 2) && b->icon().isNull() && (b->minimumWidth() != b->maximumWidth()) ) {
                    const int w = b->fontMetrics().horizontalAdvance( b->text() ) + 2 * TO_DPIX(SolvfxTokens::kButtonPadX) + TO_DPIX(6);
                    b->setMinimumWidth( std::max( b->minimumWidth(), std::max( (int)TO_DPIX(SolvfxTokens::kTextButtonMinW), w ) ) );
                }
            } else if ( ComboBox* c = qobject_cast<ComboBox*>(o) ) {
                if ( (c->minimumWidth() != c->maximumWidth()) && ( c->minimumWidth() < TO_DPIX(SolvfxTokens::kMenuMinW) ) ) {
                    c->setMinimumWidth( std::min( c->maximumWidth(), (int)TO_DPIX(SolvfxTokens::kMenuMinW) ) );
                }
            }
        }

        return QObject::eventFilter(o, e);
    }
};
}

void
installGlobalShapeFilter()
{
    static bool installed = false;
    if ( installed || !modernPanels() || !qApp ) {
        return;
    }
    installed = true;
    qApp->installEventFilter( new SolvfxShapeFilter(qApp) );
}
} // namespace SolvfxTheme

NATRON_NAMESPACE_EXIT
