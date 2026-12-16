/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// knob helpers shared by the SOLVFX 3D nodes (include inside NATRON_NAMESPACE)

#ifndef SOLVFX_SOLV3DKNOBHELPERS_H
#define SOLVFX_SOLV3DKNOBHELPERS_H

#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Global/Macros.h"
#include "Engine/KnobTypes.h"
#include "Engine/Solv3D/SolvCameraPresets.h"

NATRON_NAMESPACE_ENTER

// knobs go on a page or into a group (both have addKnob)
template <class C>
static inline KnobDoublePtr
makeDouble(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label, int dims,
           double def, double dmin, double dmax, const char* hint = "")
{
    KnobDoublePtr k = AppManager::createKnob<KnobDouble>( fx, std::string(label), dims );
    k->setName(name);
    for (int d = 0; d < dims; ++d) {
        k->setDefaultValue(def, d);
        k->setDisplayMinimum(dmin, d);
        k->setDisplayMaximum(dmax, d);
    }
    if (hint && *hint) {
        k->setHintToolTip( std::string(hint) );
    }
    parent->addKnob(k);

    return k;
}

template <class C>
static inline KnobChoicePtr
makeChoice(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label,
           const std::vector<std::string>& options, int def, const char* hint = "", bool newLine = true)
{
    KnobChoicePtr k = AppManager::createKnob<KnobChoice>( fx, std::string(label) );
    k->setName(name);
    std::vector<ChoiceOption> o;
    for (const std::string& s : options) {
        o.push_back( ChoiceOption(s, s, "") );
    }
    k->populateChoices(o);
    k->setDefaultValue(def);
    k->setAnimationEnabled(false);
    if (hint && *hint) {
        k->setHintToolTip( std::string(hint) );
    }
    k->setAddNewLine(newLine);
    parent->addKnob(k);

    return k;
}

template <class C>
static inline KnobBoolPtr
makeBool(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label, bool def,
         const char* hint = "", bool newLine = true)
{
    KnobBoolPtr k = AppManager::createKnob<KnobBool>( fx, std::string(label) );
    k->setName(name);
    k->setDefaultValue(def);
    if (hint && *hint) {
        k->setHintToolTip( std::string(hint) );
    }
    k->setAddNewLine(newLine);
    parent->addKnob(k);

    return k;
}

static inline KnobGroupPtr
makeGroup(EffectInstance* fx, const KnobPagePtr& page, const char* name, const char* label, bool open)
{
    KnobGroupPtr g = AppManager::createKnob<KnobGroup>( fx, std::string(label) );
    g->setName(name);
    g->setDefaultValue(open);
    page->addKnob(g);

    return g;
}

// film back presets (cascading menu: maker / camera mode)
static inline KnobChoicePtr
makePresetChoice(EffectInstance* fx, const KnobPagePtr& page)
{
    std::vector<std::string> names;
    for (int i = 0; i < Solv3D::kCameraPresetCount; ++i) {
        names.push_back(Solv3D::kCameraPresets[i].name);
    }
    KnobChoicePtr k = makeChoice(fx, page, "film_back_preset", "film back preset", names, 0,
                                 "Sets the film back (sensor area of the recording mode) of known cameras. Phones: 35 mm-equivalent "
                                 "film back + the lens' equivalent focal length (video is cropped a little by stabilisation: approximate).");
    k->setCascading(true);
    k->setEvaluateOnChange(false);

    return k;
}

static inline void
makeDivider(EffectInstance* fx, const KnobPagePtr& page, const char* name)
{
    KnobSeparatorPtr sep = AppManager::createKnob<KnobSeparator>( fx, std::string() );
    sep->setName(name);
    page->addKnob(sep);
}

static inline KnobPagePtr
makePage(EffectInstance* fx, const char* label)
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>( fx, std::string(label) );

    return page;
}

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_SOLV3DKNOBHELPERS_H
