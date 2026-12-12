/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

#ifndef SOLVFX_THEME_H
#define SOLVFX_THEME_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QString>

#include "Gui/SolvfxThemeTokens.h"

NATRON_NAMESPACE_ENTER

// SOLVFX: parameter panel look. "Modern" (the default) uses the design tokens of SolvfxThemeTokens.h and the
// solvfx_modern_panels.qss stylesheet; "classic" keeps the panels exactly as they were before (rollback switch in
// Preferences > Appearance, read once at startup).
namespace SolvfxTheme {
bool modernPanels();

// fills the @name@ placeholders of a stylesheet with the token values
QString applyTokens(const QString& qss);

// the modern panel stylesheet with its tokens filled, or an empty string in classic mode
QString modernPanelsStyleSheet();

// modern mode: an application-wide filter that gives every text button and drop-down a wide, compact shape
// (text buttons at least kTextButtonMinW wide, drop-downs at least kMenuMinW), wherever they are created
void installGlobalShapeFilter();
}

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_THEME_H
