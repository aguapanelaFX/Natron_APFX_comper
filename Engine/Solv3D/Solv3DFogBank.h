/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// FogBank: fog in the 3D scene, as a stack of soft sheets (SolvFog.h does the work, ScanlineRender draws it)
#ifndef SOLVFX_SOLV3DFOGBANK_H
#define SOLVFX_SOLV3DFOGBANK_H

#include "Engine/Solv3D/Solv3DDeepNodes.h"

NATRON_NAMESPACE_ENTER

class Solv3DFogBank
    : public Solv3DNode
{
public:
    explicit Solv3DFogBank(NodePtr n) : Solv3DNode(n) {}
    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DFogBank(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_FOGBANK; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "FogBank"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 1 ? "cam" : "axis"; }
    virtual std::string getInputHint(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual bool isContentTimeVarying() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL { refresh(); }
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    void refresh();
    void usePreset(int i);

    KnobChoiceWPtr _preset, _shape, _curve, _rampSpace, _rampCurve, _mix[3], _method, _resolution;
    KnobDoubleWPtr _size, _density, _most, _unit, _from, _to, _in, _out, _clear, _fade, _colorDist, _feather[3], _ball, _frame[2], _rampValue[3], _rampPlace[3], _light, _forward;
    KnobColorWPtr _nearColor, _farColor;
    KnobBoolWPtr _rampOn[3], _moves, _lights, _shadows, _preview;
    KnobIntWPtr _sheets, _looks;
    SolvDeepNoiseKnobs _tear, _noise[3];
    Solv3DXformKnobs _xf;
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_SOLV3DFOGBANK_H
