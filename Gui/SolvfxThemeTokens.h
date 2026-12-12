/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

#ifndef SOLVFX_THEME_TOKENS_H
#define SOLVFX_THEME_TOKENS_H

// SOLVFX design tokens for the parameter panels ("modern" look).
//
// This header has no Natron dependency on purpose: the app (Gui/SolvfxTheme.cpp) and the stand-alone preview
// tool (tools/panelpreview) both read these values, so a preview made from them matches the app.
// All sizes are logical pixels (the app scales them for the screen DPI).
// The same values fill the @name@ placeholders of Resources/Stylesheets/solvfx_modern_panels.qss.

namespace SolvfxTokens {

// ---- metrics
const int kControlH = 19;          // number / text fields, menus, buttons
const int kIconButton = 19;        // square icon buttons in a row (file browse, reload, colour picker)
const int kSmallIconButton = 18;
const int kPanelW = 620;           // floating properties window width when it opens
const int kBottomButtonH = 22;      // Revert / Cancel / Close at the bottom of floating panels
const int kBottomButtonW = 76;
const int kUiFontPt = 10;          // whole UI text size (pt): the font size preference default
const int kNodeFontPt = 11;        // node names in the graph (pt), independent of the UI text
const int kPaneTabH = 22;          // pane tabs (Viewer / Node Graph / Properties ...)
const int kFontPt = 10;            // panel text size (pt); the app font size preference default   // the animation (curve) button at the end of a row
const int kCheckBox = 16;          // checkbox widget (the box is 2 px smaller)
const int kSliderH = 19;           // slider with its tick numbers
const int kRowGap = 3;             // vertical gap between two rows
const int kWidgetGap = 6;          // gap between widgets on a row
const int kLabelGap = 10;          // gap between the label column and the fields
const int kLabelColMin = 110;      // label column, min / max width (longer labels are elided with a tooltip)
const int kLabelColMax = 170;
const int kMarginL = 12;           // panel page margins
const int kMarginT = 10;
const int kMarginR = 14;
const int kMarginB = 12;
const int kSectionTop = 12;        // room above / below a section divider
const int kSectionBottom = 4;
const int kFieldRadius = 3;
const int kButtonRadius = 4;
const int kTextButtonMinW = 72;    // any text button: wide and compact, never a square block
const int kButtonPadX = 10;        // text button side padding
const int kFieldPadX = 5;          // text inside fields
const int kNumberMinW = 44;        // a number field never gets narrower than this
const int kNumberMaxW = 72;        // a single number field next to a slider
const int kMenuMinW = 90;          // a drop-down never gets narrower than this
const int kLayerMenuW = 165;       // channel / layer menus ("channels  rgb", "A channels")
const int kMaskMenuMinW = 150;     // mask / (un)premult menus fill the rest of their row
const int kTabPadX = 12;           // page tabs (Controls / Node / Info)
const int kTabH = 24;
const int kSliderMinW = 100;       // a slider never gets narrower than this
const int kTabFontPt = 10;         // page tab text (pt, like the app font)

// ---- colours (from the SOLVFX UI guidelines)
const char* const kText = "#c8c8c8";
const char* const kLabelText = "#b4b4b4";
const char* const kTextDim = "#6b6b6b";
const char* const kSectionText = "#dcdcdc";
const char* const kPanelBg = "#2f2f2f";
const char* const kFieldBg = "#262626";
const char* const kFieldBorder = "#141414";
const char* const kFieldBorderHover = "#3c3c3c";
const char* const kFocus = "#e0743a";
const char* const kButtonBg = "#444444";
const char* const kButtonHover = "#4e4e4e";
const char* const kButtonPressed = "#383838";
const char* const kMenuBg = "#4a4a4a";        // drop-downs: brighter than fields, soft shade so they stand out
const char* const kMenuTop = "#555555";
const char* const kMenuBottom = "#444444";
const char* const kMenuHover = "#5c5c5c";
const char* const kDivider = "#4a4a4a";
const char* const kTabBg = "#2a2a2a";
const char* const kTabActiveBg = "#2f2f2f";
const char* const kTabText = "#8c8c8c";
const char* const kTabActiveText = "#dcdcdc";
const char* const kAccent = "#e0743a";
// panel header and tabs: a soft top-to-bottom shade for depth
const char* const kHeaderTop = "#4c4c4c";
const char* const kHeaderBottom = "#333333";
const char* const kHeaderLine = "#1a1a1a";
const char* const kButtonTop = "#505050";      // bottom bar buttons: soft shade like the header
const char* const kButtonBottom = "#3c3c3c";
const char* const kBarTop = "#3a3a3a";         // menu bar, toolbars, timeline bar: soft shade
const char* const kBarBottom = "#2c2c2c";
const char* const kPaneTabActiveText = "#f0a050"; // active pane tab name (warm orange)
const char* const kTabTop = "#3a3a3a";
const char* const kTabBottom = "#2c2c2c";
const char* const kTabActiveTop = "#474747";
const char* const kTabActiveBottom = "#2f2f2f";
const char* const kSliderNumbers = "#6b6b6b";   // slider tick numbers (dark, barely above the panel)
const char* const kSliderTicks = "#7a7a7a";
const char* const kChR = "#b03636";   // split colour fields underline (muted channel colours)
const char* const kChG = "#2f8f48";
const char* const kChB = "#4a66d9";
const char* const kChA = "#c8c8c8";
const char* const kNumberAlign = "AlignLeft";   // text alignment inside number fields (AlignLeft / AlignRight)

// field states (animated / keyframe / expression / linked)
const char* const kAnimBg = "#6b4a2a";
const char* const kAnimFg = "#f3b483";
const char* const kKeyBg = "#e0743a";
const char* const kKeyFg = "#141414";
const char* const kExprBg = "#24524a";
const char* const kExprFg = "#5fd3bc";
const char* const kLinkBg = "#3f3358";
const char* const kLinkFg = "#b9a2f0";

// the @name@ table used to fill the stylesheet (name, value)
struct Token
{
    const char* name;
    int px;              // >= 0: a pixel value written as "<px>px"
    const char* text;    // otherwise this text (colours)
};

inline const Token*
tokens(int* count)
{
    static const Token t[] = {
        {"control-h", kControlH, 0}, {"icon-button", kIconButton, 0}, {"small-icon-button", kSmallIconButton, 0},
        {"checkbox", kCheckBox, 0}, {"row-gap", kRowGap, 0}, {"widget-gap", kWidgetGap, 0},
        {"field-radius", kFieldRadius, 0}, {"button-radius", kButtonRadius, 0}, {"button-pad-x", kButtonPadX, 0},
        {"field-pad-x", kFieldPadX, 0}, {"tab-pad-x", kTabPadX, 0}, {"tab-h", kTabH, 0},
        {"number-align", -1, kNumberAlign},
        {"header-top", -1, kHeaderTop}, {"header-bottom", -1, kHeaderBottom}, {"header-line", -1, kHeaderLine},
        {"button-top", -1, kButtonTop}, {"button-bottom", -1, kButtonBottom},
        {"bar-top", -1, kBarTop}, {"bar-bottom", -1, kBarBottom}, {"pane-tab-active-text", -1, kPaneTabActiveText},
        {"pane-tab-h", kPaneTabH, 0},
        {"tab-top", -1, kTabTop}, {"tab-bottom", -1, kTabBottom}, {"tab-active-top", -1, kTabActiveTop},
        {"tab-active-bottom", -1, kTabActiveBottom},
        {"ch-r", -1, kChR}, {"ch-g", -1, kChG}, {"ch-b", -1, kChB}, {"ch-a", -1, kChA},
        {"text", -1, kText}, {"label-text", -1, kLabelText}, {"text-dim", -1, kTextDim}, {"section-text", -1, kSectionText},
        {"panel-bg", -1, kPanelBg}, {"field-bg", -1, kFieldBg}, {"field-border", -1, kFieldBorder},
        {"field-border-hover", -1, kFieldBorderHover}, {"focus", -1, kFocus}, {"button-bg", -1, kButtonBg},
        {"button-hover", -1, kButtonHover}, {"button-pressed", -1, kButtonPressed}, {"menu-bg", -1, kMenuBg},
        {"menu-hover", -1, kMenuHover}, {"divider", -1, kDivider}, {"tab-bg", -1, kTabBg},
        {"tab-active-bg", -1, kTabActiveBg}, {"tab-text", -1, kTabText}, {"tab-active-text", -1, kTabActiveText},
        {"accent", -1, kAccent}, {"anim-bg", -1, kAnimBg}, {"anim-fg", -1, kAnimFg}, {"key-bg", -1, kKeyBg},
        {"key-fg", -1, kKeyFg}, {"expr-bg", -1, kExprBg}, {"expr-fg", -1, kExprFg}, {"link-bg", -1, kLinkBg},
        {"link-fg", -1, kLinkFg},
    };
    *count = (int)( sizeof(t) / sizeof(t[0]) );

    return t;
}
} // namespace SolvfxTokens

#endif // SOLVFX_THEME_TOKENS_H
