/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D nodes (built-in effects). A 3D node does not make an image: it describes a scene
// (buildScene). Nodes read the scenes of their 3D inputs and add / change prims. ScanlineRender turns
// a scene into an image; the 3D Viewer draws it. Textures are references to upstream image nodes
// (Solv3DTexRef), fetched by ScanlineRender at render time.

#ifndef SOLVFX_SOLV3DNODES_H
#define SOLVFX_SOLV3DNODES_H

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EffectInstance.h"
#include "Engine/EngineFwd.h"
#include "Engine/Solv3D/SolvScene.h"
#include "Engine/Solv3D/SolvScanline.h"

#define PLUGINID_SOLV3D_CARD           "com.aguapanelafx.solv3d.Card"
#define PLUGINID_SOLV3D_CUBE           "com.aguapanelafx.solv3d.Cube"
#define PLUGINID_SOLV3D_SPHERE         "com.aguapanelafx.solv3d.Sphere"
#define PLUGINID_SOLV3D_CYLINDER       "com.aguapanelafx.solv3d.Cylinder"
#define PLUGINID_SOLV3D_CAMERA         "com.aguapanelafx.solv3d.Camera"
#define PLUGINID_SOLV3D_TRANSFORMGEO   "com.aguapanelafx.solv3d.TransformGeo"
#define PLUGINID_SOLV3D_SCENE          "com.aguapanelafx.solv3d.Scene"
#define PLUGINID_SOLV3D_READGEO        "com.aguapanelafx.solv3d.ReadGeo"
#define PLUGINID_SOLV3D_WRITEGEO       "com.aguapanelafx.solv3d.WriteGeo"
#define PLUGINID_SOLV3D_PROJECT3D      "com.aguapanelafx.solv3d.Project3D"
#define PLUGINID_SOLV3D_MATERIAL       "com.aguapanelafx.solv3d.Material"
#define PLUGINID_SOLV3D_SCANLINE       "com.aguapanelafx.solv3d.ScanlineRender"
#define PLUGINID_SOLV3D_VANISHINGCAM   "com.aguapanelafx.solv3d.VanishingCamera"
#define PLUGINID_SOLV3D_POINTLIGHT     "com.aguapanelafx.solv3d.PointLight"
#define PLUGINID_SOLV3D_SPOTLIGHT      "com.aguapanelafx.solv3d.SpotLight"
#define PLUGINID_SOLV3D_DIRLIGHT       "com.aguapanelafx.solv3d.DirectLight"
#define PLUGINID_SOLV3D_AMBIENTLIGHT   "com.aguapanelafx.solv3d.AmbientLight"
#define PLUGINID_SOLV3D_AXIS           "com.aguapanelafx.solv3d.Axis"
#define PLUGINID_SOLV3D_BASICMATERIAL  "com.aguapanelafx.solv3d.BasicMaterial"
#define PLUGINID_SOLV3D_MATERIALX      "com.aguapanelafx.solv3d.MaterialX"
#define PLUGINID_SOLV3D_ASSIGNMATERIAL "com.aguapanelafx.solv3d.AssignMaterial"
#define PLUGINID_SOLV3D_HDRILIGHT      "com.aguapanelafx.solv3d.HDRILight"
#define PLUGINID_SOLV3D_NORMALS        "com.aguapanelafx.solv3d.Normals"
#define PLUGINID_SOLV3D_EDITGEO        "com.aguapanelafx.solv3d.EditGeo"
#define PLUGINID_SOLV3D_SPLATCROP      "com.aguapanelafx.solv3d.SplatCrop"
#define PLUGINID_SOLV3D_SPLATGRADE     "com.aguapanelafx.solv3d.SplatGrade"
#define PLUGINID_SOLV3D_FOGBANK        "com.aguapanelafx.solv3d.FogBank"
#define PLUGINID_SOLV3D_PARTICLES      "com.aguapanelafx.solv3d.Particles"
#define PLUGINID_SOLV3D_FORCEATTRACT   "com.aguapanelafx.solv3d.ForceAttract"
#define PLUGINID_SOLV3D_FORCEVORTEX    "com.aguapanelafx.solv3d.ForceVortex"
#define PLUGINID_SOLV3D_FORCEWIND      "com.aguapanelafx.solv3d.ForceWind"
#define PLUGINID_SOLV3D_FORCETURB      "com.aguapanelafx.solv3d.ForceTurbulence"
#define PLUGINID_SOLV3D_FORCEDRAG      "com.aguapanelafx.solv3d.ForceDrag"

namespace Solv3D { struct ParticleSurface; class MovingSurface; struct ParticleWalls; struct ForceField; }

NATRON_NAMESPACE_ENTER

// texture handle stored in Solv3D::Mesh::texture / Projection::texture
struct Solv3DTexRef
{
    EffectInstanceWPtr effect;
    std::shared_ptr<Solv3D::TexImage> image; // texture file of the geometry (no node), used when effect is empty
    bool fixedFrame = false;    // the image at 'frame', whatever the time is (sequences on particles)
    double frame = 0.;
};

// transform knobs shared by the 3D nodes: transform order, rotation order, translate / rotate / scale /
// uniform scale / skew / pivot translate / pivot rotate, and the read-only local matrix
struct Solv3DXformKnobs
{
    KnobChoiceWPtr snap, order, rotOrder;
    KnobDoubleWPtr translate, rotate, scale, uniform, skew, pivot, pivotRotate;
    KnobDoubleWPtr matrixRows[4];

    void create(EffectInstance* fx, const KnobPagePtr& page, int defaultRotOrder = 4 /* ZXY */, bool matrixGroup = true);
    Solv3D::Mat4 matrix(double time) const;
    void refreshMatrix(double time) const;
};

// Constrain: aim at the node connected to the look input
struct Solv3DConstrainKnobs
{
    KnobBoolWPtr enable;
    KnobChoiceWPtr aim;
    KnobDoubleWPtr mix;

    void create(EffectInstance* fx, const KnobPagePtr& page, int defaultAim);
    // world -> world aimed at the look input (unchanged when nothing is connected / off)
    Solv3D::Mat4 apply(EffectInstance* fx, int lookInput, double time, const Solv3D::Mat4& world) const;
};

// path of the prim and USD prim attributes (top of the main page)
struct Solv3DPrimKnobs
{
    KnobStringWPtr path;
    KnobChoiceWPtr parentType, kind, purpose, visibility;

    void create(EffectInstance* fx, const KnobPagePtr& page, int defaultKind, bool attributes = true);
    // kind / purpose / visibility on the node's prim, type of the parents it creates
    void apply(Solv3D::Scene* scene, double time, const std::string& primPath) const;
};

// Display page of the cameras, lights and axes
struct Solv3DDisplayKnobs
{
    KnobChoiceWPtr display;
    KnobBoolWPtr selectable, editable, worldScale;
    KnobDoubleWPtr iconSize;

    void create(EffectInstance* fx, int defaultDisplay, bool icon, bool worldScaleKnob);
    void apply(Solv3D::Prim* p, double time) const;
};

// display (Display page) and mesh attributes (render / shadows, main page) of the geometry nodes
struct Solv3DGeoKnobs
{
    KnobChoiceWPtr display, render;
    KnobBoolWPtr selectable, editable, castShadow, receiveShadow, shadowCatcher;

    void create(EffectInstance* fx, const KnobPagePtr& page); // mesh attributes group on 'page'
    void createDisplay(EffectInstance* fx);                   // the Display page
    // stamps the settings and the owner node on every prim of the scene under 'root' ("" = all)
    void apply(Solv3D::Scene* scene, double time, const std::string& nodeName, const std::string& root) const;
};

// a node that has deep pixels to give (deep nodes, ScanlineRender). Read them with SolvDeepNode::deepOf(), which keeps them.
class SolvDeepSource
{
public:
    virtual ~SolvDeepSource() {}

    // full resolution, always. Null: *error says why (empty = stopped)
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) = 0;
    // pixels of the picture (its format). False when nothing is known
    virtual bool deepRegion(double time, ViewIdx view, RectI* region) = 0;
    virtual bool givesDeep() const { return true; }
};

class Solv3DNode
    : public EffectInstance
{
public:
    explicit Solv3DNode(NodePtr n);
    virtual ~Solv3DNode() {}

    // the scene this node outputs at 'time'
    virtual void buildScene(double time, Solv3D::Scene* scene) = 0;
    // false for image nodes that share the 3D helpers (VanishingCamera)
    virtual bool is3D() const { return true; }

    // scene of input 'inputNb' (walks through Dots / Stamps); false when not a 3D input
    static bool inputScene(EffectInstance* fx, int inputNb, double time, Solv3D::Scene* scene);
    static Solv3DNode* as3D(const EffectInstancePtr& e);
    // FrameHold: true when 'e' is a FrameHold; *time becomes its held frame (unchanged when the node is disabled)
    static bool frameHoldTime(EffectInstance* e, double* time);
    // first 3D node upstream of 'in' through Dots / Stamps / FrameHolds; *time follows the FrameHolds met on the way
    static Solv3DNode* upstream3D(const EffectInstancePtr& in, double* time);
    // true when the USD / Alembic file has more than one time sample (cached per file and modification time)
    static bool fileIsAnimated(const std::string& file);
    static void forgetFileAnimation(const std::string& file);

    // prim path of this node: the 'path' parameter ({nodename} = the script name), else "/<script name>"
    std::string primPath() const;
    std::string nodeName() const;
    // world matrix of what is connected to an axis input
    Solv3D::Mat4 parentAt(int inputNb, double time);

    // read-only matrix groups follow the transform
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE;
    void registerXform(const Solv3DXformKnobs* x) { _xforms.push_back(x); }
    void refreshMatrices();
    void runSnap(const Solv3DXformKnobs* x, int item); // Snap menu actions

    // ---- EffectInstance boilerplate
    virtual int getMajorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual int getMinorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 0; }
    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE;
    virtual std::string getInputHint(int i) const OVERRIDE WARN_UNUSED_RETURN;
    virtual void addAcceptedComponents(int inputNb, std::list<ImagePlaneDesc>* comps) OVERRIDE;
    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;
    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE WARN_UNUSED_RETURN { return eRenderSafetyFullySafeFrame; }
    virtual bool supportsTiles() const OVERRIDE WARN_UNUSED_RETURN { return false; }
    virtual bool supportsMultiResolution() const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual bool getCreateChannelSelectorKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual bool isHostChannelSelectorSupported(bool* r, bool* g, bool* b, bool* a) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod) OVERRIDE WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time, const RenderScale & scale, const RectD & outputRoD, const RectD & renderWindow, ViewIdx view, RoIMap* ret) OVERRIDE;
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE WARN_UNUSED_RETURN; // transparent black

protected:
    void projectFormat(RectD* rod) const;
    std::vector<const Solv3DXformKnobs*> _xforms;
    KnobDoubleWPtr _worldRows[4];   // optional read-only world matrix (cameras)
};

// Card / Cube / Sphere / Cylinder (one class, the shape is fixed per plugin)
class Solv3DPrimitive
    : public Solv3DNode
{
public:
    enum Kind { eCard = 0, eCube, eSphere, eCylinder };

    Solv3DPrimitive(NodePtr n, Kind k) : Solv3DNode(n), _kind(k) {}

    static EffectInstance* BuildCard(NodePtr n) { return new Solv3DPrimitive(n, eCard); }
    static EffectInstance* BuildCube(NodePtr n) { return new Solv3DPrimitive(n, eCube); }
    static EffectInstance* BuildSphere(NodePtr n) { return new Solv3DPrimitive(n, eSphere); }
    static EffectInstance* BuildCylinder(NodePtr n) { return new Solv3DPrimitive(n, eCylinder); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "img"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    Kind _kind;
    Solv3DPrimKnobs _prim;
    Solv3DXformKnobs _xf;
    Solv3DGeoKnobs _geo;
    KnobChoiceWPtr _orientation;
    KnobBoolWPtr _imageAspect;
    KnobDoubleWPtr _size, _z, _lensFocal, _lensAperture, _opacity;
    KnobChoiceWPtr _deformType, _bendAxis;
    KnobDoubleWPtr _corner[4], _bend;
    KnobIntWPtr _rows, _cols;
    KnobColorWPtr _color;
    KnobBoolWPtr _lit;
};

#define SOLV3D_PRIMITIVE_CLASS(NAME, KIND) \
    class NAME : public Solv3DPrimitive \
    { \
public: \
        explicit NAME(NodePtr n) : Solv3DPrimitive(n, KIND) {} \
        static EffectInstance* BuildEffect(NodePtr n) { return new NAME(n); } \
    };
SOLV3D_PRIMITIVE_CLASS(Solv3DCard, Solv3DPrimitive::eCard)
SOLV3D_PRIMITIVE_CLASS(Solv3DCube, Solv3DPrimitive::eCube)
SOLV3D_PRIMITIVE_CLASS(Solv3DSphere, Solv3DPrimitive::eSphere)
SOLV3D_PRIMITIVE_CLASS(Solv3DCylinder, Solv3DPrimitive::eCylinder)

class Solv3DLight
    : public Solv3DNode
{
public:
    enum Kind { ePoint = 0, eSpot, eDirectional, eAmbient };

    Solv3DLight(NodePtr n, Kind k) : Solv3DNode(n), _kind(k) {}

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 1 ? "look" : "axis"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    Kind _kind;
    Solv3DPrimKnobs _prim;
    Solv3DDisplayKnobs _disp;
    Solv3DXformKnobs _xf;
    Solv3DConstrainKnobs _look;
    KnobChoiceWPtr _falloff, _shadowQuality, _shadowRes;
    KnobColorWPtr _color;
    KnobDoubleWPtr _intensity, _cone, _penumbra, _softness, _bias;
    KnobBoolWPtr _castShadows;
};

#define SOLV3D_LIGHT_CLASS(NAME, KIND) \
    class NAME : public Solv3DLight \
    { \
public: \
        explicit NAME(NodePtr n) : Solv3DLight(n, KIND) {} \
        static EffectInstance* BuildEffect(NodePtr n) { return new NAME(n); } \
    };
SOLV3D_LIGHT_CLASS(Solv3DPointLight, Solv3DLight::ePoint)
SOLV3D_LIGHT_CLASS(Solv3DSpotLight, Solv3DLight::eSpot)
SOLV3D_LIGHT_CLASS(Solv3DDirectLight, Solv3DLight::eDirectional)
SOLV3D_LIGHT_CLASS(Solv3DAmbientLight, Solv3DLight::eAmbient)

class Solv3DCamera
    : public Solv3DNode
{
public:
    explicit Solv3DCamera(NodePtr n);

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DCamera(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_CAMERA; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Camera"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 1 ? "look" : "axis"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    virtual bool isContentTimeVarying() const OVERRIDE FINAL; // animated camera read from the file

private:
    // camera of the import file at 'time' (world matrix + values); false when not importing / not found
    bool fileCamera(double time, Solv3D::Mat4* world, Solv3D::Camera* cam, std::string* error);
    void snapshot(bool range);
    void refreshSourcePrims();

    Solv3DPrimKnobs _prim;
    Solv3DDisplayKnobs _disp;
    Solv3DXformKnobs _xf;
    Solv3DConstrainKnobs _look;
    KnobDoubleWPtr _parentT, _parentR, _parentS;
    KnobBoolWPtr _parentSync;
    KnobChoiceWPtr _projection, _preset, _shutterOffset, _sourcePick;
    KnobDoubleWPtr _focal, _hAperture, _vAperture, _near, _far;
    KnobDoubleWPtr _winTranslate, _winScale, _winRoll, _focusDist, _fStop;
    KnobDoubleWPtr _worldToMeters, _shutter, _shutterCustom, _shutterBias;
    KnobBoolWPtr _distEnabled;
    KnobDoubleWPtr _distK1, _distK2, _distCenter;
    KnobBoolWPtr _liveRead, _useSceneScale, _importFile, _eulerFilter, _holdOn;
    KnobIntWPtr _holdFrame;
    KnobButtonWPtr _snapFrame, _snapRange, _reload;
    KnobStringWPtr _sourcePrim;
    KnobFileWPtr _file;
    struct FileCache;
    std::shared_ptr<FileCache> _fcache;
};

// null transform (locator): parent of cameras, lights and other axes through their axis input
class Solv3DAxis
    : public Solv3DNode
{
public:
    explicit Solv3DAxis(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DAxis(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_AXIS; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Axis"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 1 ? "look" : "axis"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    Solv3DPrimKnobs _prim;
    Solv3DDisplayKnobs _disp;
    Solv3DXformKnobs _xf;
    Solv3DConstrainKnobs _look;
};

// 2D node: solves a camera from vanishing lines drawn on the plate; "export" creates a Camera
class Solv3DVanishingCamera
    : public Solv3DNode
{
public:
    explicit Solv3DVanishingCamera(NodePtr n) : Solv3DNode(n), _drag(-1), _selLine(-1), _ctrl(false) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DVanishingCamera(n); }

    virtual bool is3D() const OVERRIDE FINAL { return false; }
    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_VANISHINGCAM; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "VanishingCamera"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "img"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double, Solv3D::Scene*) OVERRIDE FINAL {}
    virtual bool isIdentity(double time, const RenderScale & scale, const RectI & roi, ViewIdx view, double* inputTime, ViewIdx* inputView, int* inputNb) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time, const RenderScale & scale, const RectD & outputRoD, const RectD & renderWindow, ViewIdx view, RoIMap* ret) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;

    virtual bool hasOverlay() const OVERRIDE FINAL { return true; }
    virtual void onKnobsLoaded() OVERRIDE FINAL { refreshLineRows(); }
    virtual void drawOverlay(double time, const RenderScale & renderScale, ViewIdx view) OVERRIDE FINAL;
    virtual bool onOverlayPenDown(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp, PenType pen) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenMotion(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenUp(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;

    static const int kMaxLines = 16;

private:
    void plateFormat(RectD* f);
    void solveFromLines();
    void addLine(double x1, double y1, double x2, double y2);
    void refreshLineRows();
    void exportCamera();
    int activeLineCount() const;

    KnobChoiceWPtr _preset, _focalMode;
    KnobDoubleWPtr _filmBack, _focal, _tolerance, _distance;
    KnobButtonWPtr _addLine, _solve;
    // per line: end points (hidden), on (hidden), type, swap, delete, length
    KnobDoubleWPtr _lines[kMaxLines];
    KnobBoolWPtr _lineOn[kMaxLines];
    KnobChoiceWPtr _lineType[kMaxLines];
    KnobButtonWPtr _lineSwap[kMaxLines], _lineDel[kMaxLines];
    KnobDoubleWPtr _lineLen[kMaxLines];
    KnobBoolWPtr _useOrigin, _flipY, _flipZ, _drawMode;
    KnobDoubleWPtr _origin;
    KnobDoubleWPtr _rFocal, _rVAperture, _rTranslate, _rRotate; // results
    KnobStringWPtr _status;
    KnobChoiceWPtr _exportMode;
    KnobButtonWPtr _export;
    KnobDoubleWPtr _sceneScale;
    KnobBoolWPtr _solved, _showTripod;
    KnobChoiceWPtr _planeMode;
    KnobDoubleWPtr _planeTranslate, _planeRotate, _planeSize;
    KnobButtonWPtr _updateSolve;
    void rebaseOnPlane();
    bool solvedView(Solv3D::Mat4* viewProj, RectD* plate); // camera of the last solve (overlay)
    void exportPlane();
    int _drag;                  // line * 2 + end, -2 = origin, -3 = drawing a new line
    int _selLine;
    bool _ctrl;
};

class Solv3DTransformGeo
    : public Solv3DNode
{
public:
    explicit Solv3DTransformGeo(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DTransformGeo(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_TRANSFORMGEO; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "TransformGeo"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Moves, rotates and scales everything in its 3D input."; }
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "geo"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    Solv3DXformKnobs _xf;
};

class Solv3DSceneNode
    : public Solv3DNode
{
public:
    explicit Solv3DSceneNode(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DSceneNode(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_SCENE; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Scene"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Merges 3D inputs into one scene. Only the connected inputs and one free input arrow are shown: connect it and the next one appears (up to 32)."; }
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 32; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return std::to_string(i + 1); }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog, const CreateNodeArgs& args) OVERRIDE FINAL;

private:
    void refreshInputVisibility();
};

class Solv3DReadGeo
    : public Solv3DNode
{
public:
    explicit Solv3DReadGeo(NodePtr n);

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DReadGeo(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_READGEO; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "ReadGeo"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "img"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void getFrameRange(double* first, double* last) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool isContentTimeVarying() const OVERRIDE FINAL; // animated USD / Alembic

private:
    void refreshStatus();
    bool fileRange(double* first, double* last);
    double fileTime(double t) const;            // frame of the file at a frame of the timeline
    std::string fileAt(double fileFrame) const; // numbered files: the one of this frame
    KnobStringWPtr _take;                       // FBX: animation of the file
    KnobChoiceWPtr _takePick;
    void refreshSplatKnobs();
    KnobGroupWPtr _splatGroup;
    KnobBoolWPtr _sequence, _upright;
    KnobChoiceWPtr _splatColor, _splatDegree;
    KnobDoubleWPtr _splatSize, _splatOpacity, _splatShadow, _splatRelight, _splatShape;
    KnobBoolWPtr _splatCast;

    struct Cache;
    std::shared_ptr<Cache> _cache;
    void refreshTree();
    std::string edits() const;

    Solv3DXformKnobs _xf;
    Solv3DGeoKnobs _geo;
    KnobChoiceWPtr _units;
    KnobButtonWPtr _setRange, _reload;
    KnobIntWPtr _range;
    KnobDoubleWPtr _timeScale;
    KnobSceneGraphWPtr _graph;
    KnobFileWPtr _file;
    KnobIntWPtr _frameOffset;
    KnobBoolWPtr _holdOn;
    KnobIntWPtr _holdFrame;
    KnobBoolWPtr _lit;
    KnobStringWPtr _info;
};

class Solv3DWriteGeo
    : public Solv3DNode
{
public:
    explicit Solv3DWriteGeo(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DWriteGeo(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_WRITEGEO; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "WriteGeo"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "geo"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;

private:
    KnobOutputFileWPtr _file;
    KnobButtonWPtr _write;
    KnobChoiceWPtr _range;
    KnobIntWPtr _first, _last;
};

class Solv3DProject3D
    : public Solv3DNode
{
public:
    explicit Solv3DProject3D(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DProject3D(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_PROJECT3D; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Project3D"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 3; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 0 ? "geo" : (i == 1 ? "cam" : "img"); }
    virtual bool isInputOptional(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i != 0; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    KnobChoiceWPtr _projectOn, _occlusion;
    KnobBoolWPtr _crop;
    KnobIntWPtr _frameHold;
    KnobBoolWPtr _useHold;
};

class Solv3DMaterial
    : public Solv3DNode
{
public:
    explicit Solv3DMaterial(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DMaterial(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_MATERIAL; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Material"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "geo"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    KnobColorWPtr _base, _specColor, _emColor;
    KnobDoubleWPtr _emission, _metal, _spec, _rough, _ior, _baseWeight, _coat, _coatRough, _emWeight;
};

// material nodes (BasicMaterial, MaterialX): output a material (a prim carrying it), AssignMaterial puts it on
// geometry. Every channel has a value and an image input (texture, multiplies the value).
class Solv3DMaterialNode
    : public Solv3DNode
{
public:
    enum Channel
    {
        eChBaseColor = 0, eChBaseWeight, eChMetalness, eChSpecular, eChSpecularColor, eChRoughness, eChCoat,
        eChCoatRoughness, eChEmissionColor, eChEmissionWeight, eChOpacity, eChNormal, eChDisplacement, eChCount
    };

    Solv3DMaterialNode(NodePtr n, bool full);

    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return (int)_inputs.size(); }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL { refreshMtlxMaterials(); }

private:
    void refreshMtlxMaterials();
    void loadMtlx();

    bool _full;                       // MaterialX (all channels, .mtlx files) or BasicMaterial
    std::vector<int> _inputs;         // channel of each input
    KnobColorWPtr _col[eChCount];     // value of each colour channel
    KnobDoubleWPtr _dbl[eChCount];    // value of each single value channel (normal: strength, displacement: scale)
    KnobFileWPtr _file[eChCount];     // MaterialX: texture file of each channel (used when its input is free)
    KnobDoubleWPtr _ior, _unlit;
    KnobFileWPtr _mtlxFile;
    KnobChoiceWPtr _mtlxMaterial;
    KnobButtonWPtr _mtlxLoad;
};

class Solv3DBasicMaterial
    : public Solv3DMaterialNode
{
public:
    explicit Solv3DBasicMaterial(NodePtr n) : Solv3DMaterialNode(n, false) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DBasicMaterial(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_BASICMATERIAL; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "BasicMaterial"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
};

class Solv3DMaterialX
    : public Solv3DMaterialNode
{
public:
    explicit Solv3DMaterialX(NodePtr n) : Solv3DMaterialNode(n, true) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DMaterialX(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_MATERIALX; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "MaterialX"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
};

// puts the material of the mat input on the geometry of the geo input (all of it, or the prims matching 'path')
class Solv3DAssignMaterial
    : public Solv3DNode
{
public:
    explicit Solv3DAssignMaterial(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DAssignMaterial(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_ASSIGNMATERIAL; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "AssignMaterial"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 0 ? "geo" : "mat"; }
    virtual bool isInputOptional(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i != 0; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    KnobStringWPtr _path;
    KnobBoolWPtr _keepTexture;
};

// environment light from a lat-long image: diffuse light + reflections (rotate it with the transform)
class Solv3DHDRILight
    : public Solv3DNode
{
public:
    explicit Solv3DHDRILight(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DHDRILight(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_HDRILIGHT; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "HDRILight"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 3; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 0 ? "img" : (i == 1 ? "axis" : "scn"); }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    Solv3DPrimKnobs _prim;
    Solv3DDisplayKnobs _disp;
    Solv3DXformKnobs _xf;
    KnobColorWPtr _color;
    KnobDoubleWPtr _intensity, _exposure, _saturation, _diffuse, _specular;
};

// recomputes the normals of the geometry: smooth across edges flatter than the cusp angle, hard otherwise
class Solv3DNormals
    : public Solv3DNode
{
public:
    explicit Solv3DNormals(NodePtr n);

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DNormals(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_NORMALS; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Normals"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "geo"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    struct Cache;
    std::shared_ptr<Cache> _cache;
    KnobChoiceWPtr _mode, _weighting;
    KnobDoubleWPtr _cusp;
    KnobStringWPtr _path;
};

// moves points, edges and faces of the incoming meshes, extrudes, subdivides and deletes faces. The 3D view edits
// it (point / edge / face buttons); every action is a step in a list kept in the comp (SolvEditGeo.h).
class Solv3DEditGeo
    : public Solv3DNode
{
public:
    explicit Solv3DEditGeo(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DEditGeo(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_EDITGEO; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "EditGeo"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "geo"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

    // for the 3D view (main thread)
    std::string edits() const;
    void setEdits(const std::string& text);                                          // during a drag
    void pushEditsUndo(const std::string& before, const std::string& what);          // the current edits, as one undo step
    double softRadius() const;
    // what the buttons work on: faces of a prim. Called back after a button changed them.
    void setSelectedFaces(const std::string& path, const std::vector<int>& faces);
    const std::string& selectedPath() const { return _selPath; }
    const std::vector<int>& selectedFaces() const { return _selFaces; }
    int selectionSerial() const { return _selSerial; } // changes when a button changed the selection

private:
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;

    KnobStringWPtr _edits, _info;
    KnobButtonWPtr _extrude, _subdivide, _delete, _undoStep, _clear;
    KnobDoubleWPtr _soft, _cusp;
    std::string _selPath;
    std::vector<int> _selFaces;
    int _selSerial = 0;
};

// what the nodes that work on a part of Gaussian splats share
class Solv3DSplatOp
    : public Solv3DNode
{
public:
    explicit Solv3DSplatOp(NodePtr n) : Solv3DNode(n) {}

    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual std::string getInputLabel(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return "geo"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }

protected:
    // the shape with its handle in the viewer
    void createShape(const KnobPagePtr& page);
    void createPlace(const KnobPagePtr& page);
    void showShape(double time, bool sphere, Solv3D::Scene* scene) const;
    bool fitToSplats(double time, bool sphere);
    bool placeUntouched() const;

    Solv3DXformKnobs _xf;
    KnobDoubleWPtr _soft;
    KnobButtonWPtr _fit;
};

// Particles3D: dust, snow, rain, sparks ... in the scene (SolvParticles.h)
class Solv3DParticles
    : public Solv3DNode
{
public:
    explicit Solv3DParticles(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DParticles(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_PARTICLES; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "Particles3D"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    enum Input { eGeo = 0, eCam, eCollide, eForces, eImg, eInputs = eImg + 8 };
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return eInputs; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInputHint(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual bool isContentTimeVarying() const OVERRIDE FINAL { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL { refresh(); }

private:
    enum Number { eAmount = 0, eSize, eWidth, eHeight, eOpacity, eArea, eSpread, eSpeed, eGravity, eDrag, eTurbulence, eTurbulenceSize, eTurbulenceSpeed, eInherit, eLife, eStart, eHue, eSaturation, eValue,
                  eGlow, eFlicker, eRotation, eSpin, eShutter, eStreak, eLit, eGround, eBounce, eFriction, eSplash, eSplashSpeed, eSplashSize, eSplashLife, eSplashGravity, eRampFrames, eCount };
    enum Spans { eSizeSpan = 0, eWidthSpan, eHeightSpan, eOpacitySpan, eLifeSpan, eSpeedSpan, eTurbulenceSpan, eRotationSpan, eSpinSpan, eHueSpan, eSaturationSpan, eValueSpan, eSpans };

    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    double at(Number n, double t) const;
    void usePreset(int i);
    void refresh();

    KnobChoiceWPtr _preset, _from, _shape, _collide, _hit;
    bool images() const;
    void setCurve(int which, int ramp, const std::vector<std::pair<double, double> >& points);

    KnobChoiceWPtr _play, _rampOf, _rampShape;
    KnobDoubleWPtr _d[eCount], _span[eSpans], _weight[8], _direction, _wind, _offset, _offsetRandom, _pivot;
    KnobBoolWPtr _normal, _before, _align, _flipH, _flipV, _loop;
    KnobIntWPtr _seed, _burst, _firstImage, _lastImage;
    KnobColorWPtr _colour, _colourEnd;
    KnobButtonWPtr _rampSet;
    std::weak_ptr<KnobParametric> _ramps[2];   // over the life, over the age
    Solv3DXformKnobs _xf;
    Solv3DGeoKnobs _geo;

    // the last results: motion blur, viewer and render ask for the same times again
    struct Kept { U64 hash; double time; std::string how; std::shared_ptr<const Solv3D::Splats> splats; };
    std::mutex _keptMutex;
    std::list<Kept> _kept;
    struct Surface { U64 hash; int input; double frame; std::shared_ptr<const Solv3D::ParticleSurface> surface; };
    std::shared_ptr<const Solv3D::ParticleSurface> surfaceOf(int input, double frame, double first);
    std::mutex _surfaceMutex;
    std::list<Surface> _surfaces;
    // what they bounce on from one time to another, piece by piece
    struct Piece { U64 hash; double from, step; std::shared_ptr<const Solv3D::ParticleSurface> a, b; std::shared_ptr<const Solv3D::MovingSurface> piece; };
    void wallsOf(double from, double to, Solv3D::ParticleWalls* walls);
    std::mutex _pieceMutex;
    std::list<Piece> _pieces;
};

// forces for Particles3D: chained one after the other into its 'forces' input
class Solv3DForce
    : public Solv3DNode
{
public:
    // kind: Solv3D::ForceField::Kind
    Solv3DForce(NodePtr n, int kind) : Solv3DNode(n), _kind(kind) {}

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 2; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i == 1 ? "axis" : "forces"; }
    virtual bool isInputOptional(int) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL { refresh(); }

private:
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    void refresh();

    int _kind;
    KnobChoiceWPtr _area;
    KnobDoubleWPtr _strength, _amount, _size, _softness, _response, _pull, _lift, _direction, _swirlSize, _swirlSpeed;
    Solv3DXformKnobs _xf;
};

#define SOLV3D_FORCE_CLASS(NAME, KIND) \
    class NAME : public Solv3DForce \
    { \
public: \
        explicit NAME(NodePtr n) : Solv3DForce(n, KIND) {} \
        static EffectInstance* BuildEffect(NodePtr n) { return new NAME(n); } \
    };
SOLV3D_FORCE_CLASS(Solv3DForceAttract, 0)
SOLV3D_FORCE_CLASS(Solv3DForceVortex, 1)
SOLV3D_FORCE_CLASS(Solv3DForceWind, 2)
SOLV3D_FORCE_CLASS(Solv3DForceTurbulence, 3)
SOLV3D_FORCE_CLASS(Solv3DForceDrag, 4)

// SplatCrop: keeps or removes a part of Gaussian splats, and cleans them up
class Solv3DSplatCrop
    : public Solv3DSplatOp
{
public:
    explicit Solv3DSplatCrop(NodePtr n) : Solv3DSplatOp(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DSplatCrop(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_SPLATCROP; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "SplatCrop"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

    // from the 3D view (main thread): a rectangle was drawn. kind: Solv3D::SplatCut::Kind, clip: this node's world -> view
    void addCut(int kind, const Solv3D::Mat4& clip, double x0, double y0, double x1, double y1);

private:
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;
    void changeCuts(const std::string& text, const std::string& what);

    KnobChoiceWPtr _region, _shape;
    KnobIntWPtr _loose;
    KnobDoubleWPtr _largest, _faintest;
    KnobStringWPtr _cuts;
    KnobButtonWPtr _undoCut, _clearCuts;
};

// SplatGrade: colours, strength and size of Gaussian splats, everywhere or in a region
class Solv3DSplatGrade
    : public Solv3DSplatOp
{
public:
    explicit Solv3DSplatGrade(NodePtr n) : Solv3DSplatOp(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DSplatGrade(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_SPLATGRADE; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "SplatGrade"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL;

private:
    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;

    KnobChoiceWPtr _region;
    KnobBoolWPtr _invert;
    KnobDoubleWPtr _saturation, _contrast, _opacity, _size, _shine;
    KnobColorWPtr _gain, _offset, _gamma;
};

class Solv3DScanline
    : public Solv3DNode
    , public SolvDeepSource
{
public:
    explicit Solv3DScanline(NodePtr n) : Solv3DNode(n) {}

    static EffectInstance* BuildEffect(NodePtr n) { return new Solv3DScanline(n); }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN { return PLUGINID_SOLV3D_SCANLINE; }
    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN { return "ScanlineRender"; }
    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 3; }
    virtual std::string getInputLabel(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputOptional(int i) const OVERRIDE FINAL WARN_UNUSED_RETURN { return i != 0; }
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void buildScene(double time, Solv3D::Scene* scene) OVERRIDE FINAL; // = its obj input (3D viewer)
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time, const RenderScale & scale, const RectD & outputRoD, const RectD & renderWindow, ViewIdx view, RoIMap* ret) OVERRIDE FINAL;
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;
    // AOVs: rgba + depth + shadow planes
    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }
    virtual EffectInstance::PassThroughEnum isPassThroughForNonRenderedPlanes() const OVERRIDE FINAL WARN_UNUSED_RETURN { return EffectInstance::ePassThroughBlockNonRenderedPlanes; }
    virtual void getComponentsNeededAndProduced(double time, ViewIdx view, EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime, int* passThroughView, int* passThroughInput) OVERRIDE FINAL;
    static const ImagePlaneDesc& depthPlane();
    static const ImagePlaneDesc& shadowPlane();
    static const ImagePlaneDesc& aoPlane();
    static const ImagePlaneDesc& positionPlane();
    static const ImagePlaneDesc& normalPlane();
    static const ImagePlaneDesc& uvPlane();
    static const ImagePlaneDesc& motionPlane();
    static const ImagePlaneDesc& passPlane(int i); // ScanlinePass order, 6 = material (data)

    // deep: the 3D scene alone, without bg. Extra channel "id" = number of the object
    virtual SolvDeep::ImagePtr buildDeep(double time, ViewIdx view, std::string* error) OVERRIDE FINAL;
    virtual bool deepRegion(double time, ViewIdx view, RectI* region) OVERRIDE FINAL;

private:
    // deep: null = renders the planes, else only this
    StatusEnum renderScene(const RenderActionArgs& args, SolvDeep::ImagePtr* deep);

    KnobChoiceWPtr _samples, _filter, _projMode, _shutterOffset, _depthMode;
    KnobBoolWPtr _useGpu, _sceneRefl, _aovAO;
    KnobIntWPtr _reflBounces, _reflSamples, _aoSamples;
    KnobDoubleWPtr _aoDistance, _dispDetail;
    KnobBoolWPtr _aovDepth, _aovShadow, _aovPosition, _aovNormal, _aovUV, _aovMotion;
    KnobBoolWPtr _aovPass[7]; // base, specular, reflection, coat, emission, albedo, material
    KnobBoolWPtr _particlePass[16]; // see APFXParticles::Pass
    KnobDoubleWPtr _filterWidth, _ambient, _shutter, _shutterCustom;
    KnobIntWPtr _overscan, _mbSamples;
    KnobBoolWPtr _texFilter, _transparency, _zBuffer, _shutterFromCam, _applyDistortion, _dof;
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_SOLV3DNODES_H
