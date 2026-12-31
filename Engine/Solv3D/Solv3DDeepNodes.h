/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX deep nodes. Deep pixels go from node to node next to the images (like the scenes of the 3D nodes): the node that
// is viewed asks its input for them. The image of every deep node is the flat picture of its samples, so the viewer
// and all the 2D nodes can be connected anywhere. Depth = distance along the camera axis, in the units of the file.

#ifndef SOLVFX_SOLV3DDEEPNODES_H
#define SOLVFX_SOLV3DDEEPNODES_H

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/Solv3D/Deep/SolvDeepExr.h"
#include "Engine/Solv3D/Deep/SolvDeepOps.h"
#include "Engine/Solv3D/Solv3DNodes.h"

#define PLUGINID_SOLVDEEP_READ      "com.aguapanelafx.deep.DeepRead"
#define PLUGINID_SOLVDEEP_WRITE     "com.aguapanelafx.deep.DeepWrite"
#define PLUGINID_SOLVDEEP_MERGE     "com.aguapanelafx.deep.DeepMerge"
#define PLUGINID_SOLVDEEP_TOIMAGE   "com.aguapanelafx.deep.DeepToImage"
#define PLUGINID_SOLVDEEP_FROMIMAGE "com.aguapanelafx.deep.DeepFromImage"
#define PLUGINID_SOLVDEEP_RECOLOR   "com.aguapanelafx.deep.DeepRecolor"
#define PLUGINID_SOLVDEEP_TRANSFORM "com.aguapanelafx.deep.DeepTransform"
#define PLUGINID_SOLVDEEP_REFORMAT  "com.aguapanelafx.deep.DeepReformat"
#define PLUGINID_SOLVDEEP_CROP      "com.aguapanelafx.deep.DeepCrop"
#define PLUGINID_SOLVDEEP_SIMPLIFY  "com.aguapanelafx.deep.DeepSimplify"
#define PLUGINID_SOLVDEEP_GRADE     "com.aguapanelafx.deep.DeepGrade"
#define PLUGINID_SOLVDEEP_MATTE     "com.aguapanelafx.deep.DeepMatte"
#define PLUGINID_SOLVDEEP_FOG       "com.aguapanelafx.deep.DeepFog"
#define PLUGINID_SOLVDEEP_DEFOCUS   "com.aguapanelafx.deep.DeepDefocus"
#define PLUGINID_SOLVDEEP_SAMPLE    "com.aguapanelafx.deep.DeepSample"
#define PLUGINID_SOLVDEEP_NOISE     "com.aguapanelafx.deep.DeepNoise"
#define PLUGINID_SOLVDEEP_KEYMIX    "com.aguapanelafx.deep.DeepKeymix"
#define PLUGINID_SOLVDEEP_TOPOINTS  "com.aguapanelafx.deep.DeepToPoints"

NATRON_NAMESPACE_ENTER

class SolvDeepNode
    : public Solv3DNode
    , public SolvDeepSource
{
public:
    struct Input
    {
        const char* label;
        bool optional;
        bool deep;
    };
    struct Info
    {
        const char* id;
        const char* label;
        const char* help;
        std::vector<Input> inputs;
    };

    SolvDeepNode(NodePtr n, const Info& info) : Solv3DNode(n), _deepInfo(info), _failed(false) {}

    // ---- deep pixels
    // the source connected to 'in', through Dots / Stamps / FrameHolds and disabled nodes; *time follows the FrameHolds
    static SolvDeepSource* findSource(const EffectInstancePtr& in, double* time, EffectInstancePtr* owner);
    // deep pixels of the input (kept in memory until the node or something above it changes)
    static SolvDeep::ImagePtr deepOf(const EffectInstancePtr& in, double time, ViewIdx view, std::string* error, bool onlyIfReady = false);
    static bool regionOf(const EffectInstancePtr& in, double time, ViewIdx view, RectI* region);
    static void forgetAll();

    virtual bool deepRegion(double time, ViewIdx view, RectI* region) OVERRIDE; // = all the inputs together

    // ---- EffectInstance
    virtual bool is3D() const OVERRIDE { return false; }
    virtual void buildScene(double, Solv3D::Scene*) OVERRIDE {}
    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return _deepInfo.id; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return _deepInfo.label; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN { return _deepInfo.help; }
    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL { grouping->push_back(PLUGIN_GROUP_DEEP); }
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return (int)_deepInfo.inputs.size(); }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return _deepInfo.inputs[i].label; }
    virtual bool isInputOptional(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return _deepInfo.inputs[i].optional; }
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    // deep pixels of input i. Null and an error when it is not connected (unless 'mayBeEmpty') or not deep
    SolvDeep::ImagePtr deepInput(int i, double time, ViewIdx view, std::string* error, bool mayBeEmpty = false);
    // image of input i at full resolution, rgba. plane: "" = rgba, "depth" = the first layer called like that.
    // False: not connected, or no such layer
    bool imageInput(int i, double time, ViewIdx view, const std::string& plane, SolvDeep::Flat* out);
    // the picture and depth that the node shows (full resolution, region of *rgba)
    virtual bool makePicture(double time, ViewIdx view, SolvDeep::Flat* rgba, std::vector<float>* depth, std::string* error);
    void projectPixels(RectI* r) const;
    // rays through the pixels for the camera of input i (false: no camera there)
    bool cameraRays(int i, double time, const RectI& format, SolvDeep::RayFn* rays);

    const Info& _deepInfo;

private:
    bool _failed;   // an error is shown on the node
};

class SolvDeepRead
    : public SolvDeepNode
{
public:
    explicit SolvDeepRead(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepRead(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL { refreshFile(false); }
    virtual bool isContentTimeVarying() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getFrameRange(double* first, double* last) OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;
    virtual bool deepRegion(double time, ViewIdx view, RectI* region) OVERRIDE FINAL;

private:
    std::string fileAt(double time, ViewIdx view) const;
    void refreshFile(bool changed);

    KnobFileWPtr _file;
    KnobButtonWPtr _reload;
    KnobChoiceWPtr _layer, _missing;
    KnobStringWPtr _extras, _status;
    KnobBoolWPtr _premultiplied;
    KnobIntWPtr _range, _offset;
};

class SolvDeepWrite
    : public SolvDeepNode
{
public:
    explicit SolvDeepWrite(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepWrite(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL { return deepInput(0, time, view, error); }

private:
    KnobOutputFileWPtr _file;
    KnobChoiceWPtr _range, _precision;
    KnobIntWPtr _first, _last;
    KnobButtonWPtr _write;
};

class SolvDeepMerge
    : public SolvDeepNode
{
public:
    explicit SolvDeepMerge(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepMerge(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _operation;
    KnobDoubleWPtr _soften;
};

class SolvDeepToImage
    : public SolvDeepNode
{
public:
    explicit SolvDeepToImage(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepToImage(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool givesDeep() const OVERRIDE FINAL { return false; }
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL { return deepInput(0, time, view, error); }
    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual EffectInstance::PassThroughEnum isPassThroughForNonRenderedPlanes() const OVERRIDE FINAL WARN_UNUSED_RETURN { return EffectInstance::ePassThroughBlockNonRenderedPlanes; }
    virtual void getComponentsNeededAndProduced(double time, ViewIdx view, EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime, int* passThroughView, int* passThroughInput) OVERRIDE FINAL;

protected:
    virtual bool makePicture(double time, ViewIdx view, SolvDeep::Flat* rgba, std::vector<float>* depth, std::string* error) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _which, _units;
};

class SolvDeepFromImage
    : public SolvDeepNode
{
public:
    explicit SolvDeepFromImage(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepFromImage(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _from, _units;
    KnobDoubleWPtr _distance, _scale, _offset, _thickness;
};

class SolvDeepRecolor
    : public SolvDeepNode
{
public:
    explicit SolvDeepRecolor(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepRecolor(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _mode;
    KnobBoolWPtr _alpha;
};

class SolvDeepTransform
    : public SolvDeepNode
{
public:
    explicit SolvDeepTransform(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepTransform(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobIntWPtr _translate;
    KnobDoubleWPtr _zScale, _zOffset;
};

class SolvDeepReformat
    : public SolvDeepNode
{
public:
    explicit SolvDeepReformat(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepReformat(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;
    virtual bool deepRegion(double time, ViewIdx view, RectI* region) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _format, _resize;
    KnobIntWPtr _size;
    KnobBoolWPtr _centre, _flip, _flop;
};

class SolvDeepCrop
    : public SolvDeepNode
{
public:
    explicit SolvDeepCrop(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepCrop(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobBoolWPtr _useBox, _useFront, _useBack, _outside;
    KnobIntWPtr _box;
    KnobDoubleWPtr _front, _back, _soft;
};

class SolvDeepSimplify
    : public SolvDeepNode
{
public:
    explicit SolvDeepSimplify(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepSimplify(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobDoubleWPtr _distance;
    KnobIntWPtr _most;
};

class SolvDeepGrade
    : public SolvDeepNode
{
public:
    explicit SolvDeepGrade(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepGrade(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobColorWPtr _gain, _gamma, _offset;
    KnobDoubleWPtr _saturation, _mix;
    KnobBoolWPtr _useMatte;
    KnobStringWPtr _matte;
    KnobChoiceWPtr _maskChannel;
};

class SolvDeepMatte
    : public SolvDeepNode
{
public:
    explicit SolvDeepMatte(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepMatte(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

protected:
    virtual bool makePicture(double time, ViewIdx view, SolvDeep::Flat* rgba, std::vector<float>* depth, std::string* error) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _shape, _with;
    KnobStringWPtr _name, _ids, _idChannel;
    KnobDoubleWPtr _falloff, _near, _far;
    KnobBoolWPtr _invert, _show;
    Solv3DXformKnobs _xf;
};

// the noise in 3D space of DeepFog, DeepNoise and FogBank
struct SolvDeepNoiseKnobs
{
    KnobChoiceWPtr look;
    KnobDoubleWPtr amount, size, roughness, coverage, softness, offset, wind, evolution, evolve;
    KnobIntWPtr detail;

    void create(EffectInstance* fx, const KnobPagePtr& page, double startAmount, const std::string& prefix = "noise");
    SolvDeep::Noise at(double time) const;
    bool moves() const; // by itself, without keys
};

class SolvDeepFog
    : public SolvDeepNode
{
public:
    explicit SolvDeepFog(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepFog(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool isContentTimeVarying() const OVERRIDE FINAL WARN_UNUSED_RETURN { return _noise.moves(); }
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    SolvDeepNoiseKnobs _noise;
    KnobIntWPtr _slices;
    KnobColorWPtr _color;
    KnobDoubleWPtr _near, _far, _opacity, _ramp;
    KnobChoiceWPtr _maskChannel;
};

class SolvDeepNoise
    : public SolvDeepNode
{
public:
    explicit SolvDeepNoise(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepNoise(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool isContentTimeVarying() const OVERRIDE FINAL WARN_UNUSED_RETURN { return _noise.moves(); }
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    SolvDeepNoiseKnobs _noise;
    KnobChoiceWPtr _mode, _with;
    KnobStringWPtr _name, _matte;
    KnobBoolWPtr _useMatte;
};

class SolvDeepKeymix
    : public SolvDeepNode
{
public:
    explicit SolvDeepKeymix(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepKeymix(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _maskChannel;
    KnobBoolWPtr _invert;
    KnobDoubleWPtr _mix;
};

class SolvDeepDefocus
    : public SolvDeepNode
{
public:
    explicit SolvDeepDefocus(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepDefocus(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool givesDeep() const OVERRIDE FINAL { return false; }
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL { return deepInput(0, time, view, error); }

protected:
    virtual bool makePicture(double time, ViewIdx view, SolvDeep::Flat* rgba, std::vector<float>* depth, std::string* error) OVERRIDE FINAL;

private:
    KnobBoolWPtr _useCamera, _fill;
    KnobDoubleWPtr _focus, _size, _most, _multiply, _unit, _aspect, _rotation, _roundness, _quality;
    KnobIntWPtr _blades;
};

class SolvDeepSample
    : public SolvDeepNode
{
public:
    explicit SolvDeepSample(NodePtr n);
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepSample(n); }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL { return deepInput(0, time, view, error); }
    virtual bool hasOverlay() const OVERRIDE FINAL { return true; }
    // nothing to draw: the values follow what the viewer shows
    virtual void drawOverlay(double time, const RenderScale & renderScale, ViewIdx view) OVERRIDE FINAL;

private:
    void refreshValues(double time, ViewIdx view, bool onlyIfReady);

    KnobDoubleWPtr _position;
    KnobButtonWPtr _update;
    KnobStringWPtr _values;
    std::weak_ptr<const SolvDeep::Image> _shown;
    double _shownX, _shownY;
};

// deep pixels -> points in the 3D scene
class SolvDeepToPoints
    : public Solv3DNode
{
public:
    explicit SolvDeepToPoints(NodePtr n) : Solv3DNode(n) {}
    static EffectInstance* BuildEffect(NodePtr n) { return new SolvDeepToPoints(n); }
    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLVDEEP_TOPOINTS; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "DeepToPoints"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL { grouping->push_back(PLUGIN_GROUP_DEEP); }
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 0 ? "deep" : "cam"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    Solv3DPrimKnobs _prim;
    Solv3DXformKnobs _xf;
    Solv3DGeoKnobs _geo;
    KnobDoubleWPtr _pointSize, _minAlpha;
    KnobIntWPtr _detail, _most;
    KnobBoolWPtr _firstOnly;
    std::mutex _keptLock;
    std::string _keptKey;
    std::weak_ptr<const SolvDeep::Image> _keptFrom;
    std::shared_ptr<Solv3D::Mesh> _kept;
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_SOLV3DDEEPNODES_H
