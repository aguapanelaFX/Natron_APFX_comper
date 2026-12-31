/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// from <https://docs.python.org/3/c-api/intro.html#include-files>:
#include <Python.h>

#include "Solv3DNodes.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <functional>
#include <list>
#include <thread>
#include <sstream>
#include <cstring>
#include <cstdlib>


#include "Global/GLIncludes.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QDateTime>
#include <QtCore/QDebug>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/NodeGuiI.h"
#include "Engine/TimeLine.h"
#include "Engine/UndoCommand.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/GPUContextPool.h"
#include "Engine/OSGLContext.h"
#include "Engine/Settings.h"
#include "Engine/NoOpBase.h"
#include "Engine/OverlaySupport.h"
#include "Engine/Project.h"
#include "Engine/RenderScale.h"
#include "Engine/Solv3D/SolvAlembic.h"
#include "Engine/Solv3D/SolvEditGeo.h"
#include "Engine/Solv3D/SolvSplatOps.h"
#include "Engine/Solv3D/SolvGpuRaster.h"
#include "Engine/Solv3D/SolvScanline.h"
#include "Engine/Solv3D/SolvParticles.h"
#include "Engine/Solv3D/SolvSplats.h"
#include "Engine/Solv3D/SolvVanishingCamera.h"
#include "Engine/Solv3D/SolvCameraPresets.h"
#include "Engine/Solv3D/SolvLineAlign.h"
#include "Engine/Solv3D/SolvTexFile.h"
#include "Engine/Solv3D/SolvUsd.h"
#include "Engine/Solv3D/SolvFbx.h"
#include "Engine/Solv3D/Solv3DKnobHelpers.h"

NATRON_NAMESPACE_ENTER

using namespace Solv3D;
namespace P3 = APFXParticles;

// ============================================================================ helpers (Solv3DKnobHelpers.h)

static Vec3
getV3(const KnobDoubleWPtr& w, double t)
{
    KnobDoublePtr k = w.lock();
    if (!k) {
        return Vec3();
    }

    return Vec3( k->getValueAtTime(t, 0), k->getValueAtTime(t, 1), k->getValueAtTime(t, 2) );
}

static const char* kRotOrders[6] = { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" };
static const char* kXformOrders[6] = { "SRT", "STR", "RST", "RTS", "TSR", "TRS" };

// rotation applied in the order of the letters (XYZ = X first)
static Mat4
rotationInOrder(const Vec3& deg, int order)
{
    const char* o = kRotOrders[std::max( 0, std::min(5, order) )];
    Mat4 r;
    for (int i = 0; i < 3; ++i) {
        Vec3 v;
        switch (o[i]) {
        case 'X': v.x = deg.x; break;
        case 'Y': v.y = deg.y; break;
        default: v.z = deg.z; break;
        }
        r = Mat4::rotateXYZ(v) * r;
    }

    return r;
}

void
Solv3DXformKnobs::create(EffectInstance* fx, const KnobPagePtr& page, int defaultRotOrder, bool matrixGroup)
{
    {
        const char* sn[6] = { "snap...", "move to origin", "put on ground (y = 0)", "centre pivot on geometry", "pivot to origin", "reset transform" };
        snap = makeChoice(fx, page, "snap", "snap", std::vector<std::string>(sn, sn + 6), 0,
                          "One-shot moves: to the origin, onto the ground (lowest point at y = 0), pivot to the centre of the "
                          "geometry (it does not move), pivot back to the origin, or reset translate / rotate / scale.");
        KnobChoicePtr k = snap.lock();
        k->setIsPersistent(false);
        k->setEvaluateOnChange(false);
        k->setAnimationEnabled(false);
    }
    order = makeChoice(fx, page, "xform_order", "transform order", std::vector<std::string>(kXformOrders, kXformOrders + 6), 0,
                       "Order of scale (S), rotation (R) and translation (T): SRT = scale first, then rotate, then move.", false);
    rotOrder = makeChoice(fx, page, "rot_order", "rotation order", std::vector<std::string>(kRotOrders, kRotOrders + 6), defaultRotOrder,
                          "Order of the X / Y / Z rotations (ZXY = Z first).");
    translate = makeDouble(fx, page, "translate", "translate", 3, 0., -10., 10., "Position in the scene (1 unit = 1 cm, y is up).");
    rotate = makeDouble(fx, page, "rotate", "rotate", 3, 0., -180., 180., "Degrees.");
    scale = makeDouble(fx, page, "scaling", "scale", 3, 1., 0., 4., "Size along x, y and z.");
    uniform = makeDouble(fx, page, "uniform_scale", "uniform scale", 1, 1., 0., 10., "Size in all directions, times the scale.");
    skew = makeDouble(fx, page, "skew", "skew", 3, 0., -1., 1., "Shear: x along y, y along z, x along z.");
    pivot = makeDouble(fx, page, "pivot", "pivot translate", 3, 0., -10., 10., "Centre of rotation and scale.");
    pivotRotate = makeDouble(fx, page, "pivot_rotate", "pivot rotate", 3, 0., -180., 180., "Orientation of the rotation and scale axes.");
    if (matrixGroup) {
        KnobGroupPtr g = makeGroup(fx, page, "local_matrix", "Local Matrix", false);
        for (int r = 0; r < 4; ++r) {
            const std::string n = "local_matrix_" + std::to_string(r);
            KnobDoublePtr k = AppManager::createKnob<KnobDouble>( fx, std::string(""), 4 );
            k->setName(n);
            k->setAnimationEnabled(false);
            k->setEvaluateOnChange(false);
            k->setIsPersistent(false);
            k->setAllDimensionsEnabled(false);
            k->setHintToolTip( std::string("Local matrix (read only), row ") + std::to_string(r) + ".");
            for (int d = 0; d < 4; ++d) {
                k->setDefaultValue(r == d ? 1. : 0., d);
            }
            g->addKnob(k);
            matrixRows[r] = k;
        }
    }
    if ( Solv3DNode* n = dynamic_cast<Solv3DNode*>(fx) ) {
        n->registerXform(this);
    }
}

Mat4
Solv3DXformKnobs::matrix(double t) const
{
    const double u = uniform.lock() ? uniform.lock()->getValueAtTime(t) : 1.;
    const int ro = rotOrder.lock() ? rotOrder.lock()->getValueAtTime(t) : 0;
    const int xo = order.lock() ? order.lock()->getValueAtTime(t) : 0;
    const Vec3 pv = getV3(pivot, t);
    const Mat4 P = Mat4::translate(pv), Pi = Mat4::translate(pv * -1.);
    const Mat4 Pr = rotationInOrder(getV3(pivotRotate, t), ro), Pri = Pr.inverse();
    const Mat4 T = Mat4::translate( getV3(translate, t) );
    const Mat4 R = P * Pr * rotationInOrder(getV3(rotate, t), ro) * Pri * Pi;
    Mat4 K;
    const Vec3 sk = getV3(skew, t);
    K.m[0][1] = sk.x;
    K.m[1][2] = sk.y;
    K.m[0][2] = sk.z;
    const Mat4 S = P * Pr * Mat4::scale(getV3(scale, t) * u) * K * Pri * Pi;
    Mat4 m;
    const char* o = kXformOrders[std::max( 0, std::min(5, xo) )];
    for (int i = 0; i < 3; ++i) {
        m = (o[i] == 'S' ? S : (o[i] == 'R' ? R : T)) * m;
    }

    return m;
}

static void
setMatrixRows(const KnobDoubleWPtr rows[4], const Mat4& m)
{
    for (int r = 0; r < 4; ++r) {
        KnobDoublePtr k = rows[r].lock();
        if (!k) {
            continue;
        }
        k->beginChanges();
        for (int d = 0; d < 4; ++d) {
            if (k->getValue(d) != m.m[r][d]) {
                k->setValue(m.m[r][d], ViewSpec::all(), d);
            }
        }
        k->endChanges();
    }
}

void
Solv3DXformKnobs::refreshMatrix(double t) const
{
    setMatrixRows( matrixRows, matrix(t) );
}

static const char* kDisplayModes[6] = { "off", "wireframe", "solid", "solid+lines", "textured", "textured+lines" };

static Mat4 axisParent(EffectInstance* fx, int inputNb, double t);

// ---------------------------------------------------------------- constrain (look at)
void
Solv3DConstrainKnobs::create(EffectInstance* fx, const KnobPagePtr& page, int defaultAim)
{
    KnobGroupPtr g = makeGroup(fx, page, "constrain", "Constrain", false);
    enable = makeBool(fx, g, "look_enable", "look at", true,
                      "With something connected to the look input: turns to face it (the rotate values are replaced).");
    const char* ax[6] = { "-z", "+z", "-x", "+x", "-y", "+y" };
    aim = makeChoice(fx, g, "look_axis", "look axis", std::vector<std::string>(ax, ax + 6), defaultAim,
                     "Axis that points at the target (cameras and lights look down -z).");
    mix = makeDouble(fx, g, "look_mix", "look mix", 1, 1., 0., 1., "Blend between the own rotation (0) and looking at the target (1).");
}

Mat4
Solv3DConstrainKnobs::apply(EffectInstance* fx, int lookInput, double t, const Mat4& world) const
{
    if ( !enable.lock() || !enable.lock()->getValueAtTime(t) || !fx->getInput(lookInput) ) {
        return world;
    }
    const Mat4 tw = axisParent(fx, lookInput, t);
    const Vec3 target = tw.point( Vec3() );
    Vec3 pos, rot, scl;
    decompose(world, 0, Vec3(), &pos, &rot, &scl);
    Vec3 f = target - pos;
    if (dot(f, f) < 1e-12) {
        return world;
    }
    f = normalize(f);
    // basis with the aim axis on f and the other axes as close to world Y up as possible
    const int a = aim.lock()->getValueAtTime(t);
    const int axisIdx = (a / 2 == 0) ? 2 : (a / 2 == 1) ? 0 : 1;
    const double sign = (a % 2 == 0) ? -1. : 1.;
    const Vec3 d = f * sign;                      // direction of the chosen axis
    Vec3 up(0, 1, 0);
    if (std::fabs( dot(up, d) ) > 0.999) {
        up = Vec3(0, 0, 1);
    }
    Vec3 c[3]; // right-handed: x * y = z
    if (axisIdx == 2) {
        c[2] = d;
        c[0] = normalize( cross(up, c[2]) );
        c[1] = cross(c[2], c[0]);
    } else if (axisIdx == 0) {
        c[0] = d;
        c[2] = normalize( cross(c[0], up) );
        c[1] = cross(c[2], c[0]);
    } else {
        Vec3 fw(0, 0, 1);
        if (std::fabs( dot(fw, d) ) > 0.999) {
            fw = Vec3(1, 0, 0);
        }
        c[1] = d;
        c[0] = normalize( cross(c[1], fw) );
        c[2] = cross(c[0], c[1]);
    }
    Mat4 R;
    for (int k = 0; k < 3; ++k) {
        R.m[0][k] = c[k].x; R.m[1][k] = c[k].y; R.m[2][k] = c[k].z;
    }
    const double mx = mix.lock()->getValueAtTime(t);
    if (mx < 1.) {
        // blend the euler angles (simple, fine for small differences)
        const Vec3 e1 = matrixEuler(R, 0, rot);
        R = eulerMatrix( rot * (1. - mx) + e1 * mx, 0 );
    }

    return Mat4::translate(pos) * R * Mat4::scale(scl);
}

// ---------------------------------------------------------------- prim path / attributes
static const char* kKinds[5] = { "none", "component", "subcomponent", "assembly", "group" };
static const char* kPurposes[4] = { "default", "render", "proxy", "guide" };

void
Solv3DPrimKnobs::create(EffectInstance* fx, const KnobPagePtr& page, int defaultKind, bool attributes)
{
    KnobStringPtr ps = AppManager::createKnob<KnobString>( fx, std::string(attributes ? "path" : "output prim path") );
    ps->setName("path");
    ps->setDefaultValue("{nodename}");
    ps->setAnimationEnabled(false);
    ps->setHintToolTip( std::string("Path of the prim in the scene ('/' separates levels). {nodename} is the name of the node. "
                                    "Example: /world/{nodename}.") );
    page->addKnob(ps);
    path = ps;
    const char* pt[2] = { "Xform", "Scope" };
    parentType = makeChoice(fx, page, "create_parents_type", "create missing parents", std::vector<std::string>(pt, pt + 2), 0,
                            "Type of the parent prims made for a path with several levels (Xform can move, Scope only groups).");
    if (!attributes) {
        return;
    }
    KnobGroupPtr g = makeGroup(fx, page, "prim_attributes", "Primitive Attributes", true);
    kind = makeChoice(fx, g, "kind", "kind", std::vector<std::string>(kKinds, kKinds + 5), defaultKind,
                      "USD model kind, written to files (component = an asset, subcomponent = a part of one).");
    purpose = makeChoice(fx, g, "purpose", "purpose", std::vector<std::string>(kPurposes, kPurposes + 4), 0,
                         "default: everywhere. render: renders only. proxy: viewer stand-in, not rendered. guide: helper, not rendered.");
    const char* vis[2] = { "inherited", "invisible" };
    visibility = makeChoice(fx, g, "visibility", "visibility", std::vector<std::string>(vis, vis + 2), 0,
                            "invisible hides the prim and everything under it (viewer and render).");
}

void
Solv3DPrimKnobs::apply(Scene* scene, double t, const std::string& pp) const
{
    Prim* p = scene->find(pp);
    if (!p) {
        return;
    }
    if ( kind.lock() ) {
        const int k = kind.lock()->getValueAtTime(t);
        if (k > 0) {
            p->attributes["kind"] = kKinds[std::min(4, k)];
        }
        const int pu = purpose.lock()->getValueAtTime(t);
        p->attributes["purpose"] = kPurposes[std::max( 0, std::min(3, pu) )];
        if (visibility.lock()->getValueAtTime(t) == 1) {
            p->visible = false;
        }
    }
    const char* ptype = ( parentType.lock() && (parentType.lock()->getValueAtTime(t) == 1) ) ? "Scope" : "Xform";
    for (std::string par = parentPath(pp); !par.empty() && (par != "/"); par = parentPath(par)) {
        Prim* q = scene->find(par);
        if ( q && q->node.empty() && (q->type == PrimType::Xform) && !q->attributes.count("typeName") ) {
            q->attributes["typeName"] = ptype;
        }
    }
}

// ---------------------------------------------------------------- Display page
void
Solv3DDisplayKnobs::create(EffectInstance* fx, int defaultDisplay, bool icon, bool worldScaleKnob)
{
    KnobPagePtr page = makePage(fx, "Display");
    display = makeChoice(fx, page, "display", "display", std::vector<std::string>(kDisplayModes, kDisplayModes + 6), defaultDisplay,
                         "How it is drawn in the 3D viewer. off hides it.");
    selectable = makeBool(fx, page, "selectable", "selectable", true, "Can be picked with a click in the 3D viewer.");
    editable = makeBool(fx, page, "editable", "editable", true, "The 3D viewer handles can move it.");
    if (worldScaleKnob) {
        worldScale = makeBool(fx, page, "display_world_scale", "display at world scale", false,
                              "On: the icon has a size in the scene (gets small far away). Off: the same size on screen.");
    }
    if (icon) {
        iconSize = makeDouble(fx, page, "icon_size", "icon size", 1, 1., 0.1, 10., "Size of the icon in the 3D viewer (display only).");
    }
}

void
Solv3DDisplayKnobs::apply(Prim* p, double t) const
{
    if (!p) {
        return;
    }
    p->display = display.lock() ? display.lock()->getValueAtTime(t) : 1;
    p->selectable = selectable.lock() ? selectable.lock()->getValueAtTime(t) : true;
    p->editable = editable.lock() ? editable.lock()->getValueAtTime(t) : true;
}

// ---------------------------------------------------------------- geometry display / mesh attributes
void
Solv3DGeoKnobs::create(EffectInstance* fx, const KnobPagePtr& page)
{
    KnobGroupPtr g = makeGroup(fx, page, "mesh_attributes", "Mesh Attributes", false);
    castShadow = makeBool(fx, g, "cast_shadow", "cast shadow", true, "Blocks the light of lights with shadows on.", false);
    receiveShadow = makeBool(fx, g, "receive_shadow", "receive shadow", true, "Shadows fall on it.", false);
    shadowCatcher = makeBool(fx, g, "shadow_catcher", "shadow catcher", false,
                             "Only the shadows that fall on it are rendered: black, with the darkness in alpha. Put a card where the ground "
                             "of the plate or of the splats is and merge the render over. Needs a light with shadows on. "
                             "The opacity sets how dark it gets.");
    render = makeChoice(fx, g, "render_mode", "render", std::vector<std::string>(kDisplayModes, kDisplayModes + 6), 4,
                        "How ScanlineRender draws it: off, wireframe (edges in the colour), solid (colour, no texture / projections), "
                        "solid+lines, textured (everything), textured+lines (dark edges over the surface).");
}

void
Solv3DGeoKnobs::createDisplay(EffectInstance* fx)
{
    KnobPagePtr page = makePage(fx, "Display");
    display = makeChoice(fx, page, "display", "display", std::vector<std::string>(kDisplayModes, kDisplayModes + 6), 4,
                         "How it is drawn in the 3D viewer (does not change the render).");
    selectable = makeBool(fx, page, "selectable", "selectable", true, "Can be picked with a click in the 3D viewer.");
    editable = makeBool(fx, page, "editable", "editable", true, "The 3D viewer handles can move it.");
}

void
Solv3DGeoKnobs::apply(Scene* scene, double t, const std::string& node, const std::string& root) const
{
    const int d = display.lock() ? display.lock()->getValueAtTime(t) : 4;
    const int r = render.lock() ? render.lock()->getValueAtTime(t) : 4;
    const bool sel = selectable.lock() ? selectable.lock()->getValueAtTime(t) : true;
    const bool ed = editable.lock() ? editable.lock()->getValueAtTime(t) : true;
    const bool cs = castShadow.lock() ? castShadow.lock()->getValueAtTime(t) : true;
    const bool ct = shadowCatcher.lock() ? shadowCatcher.lock()->getValueAtTime(t) : false;
    const bool rs = receiveShadow.lock() ? receiveShadow.lock()->getValueAtTime(t) : true;
    for (auto& kv : scene->prims()) {
        const std::string& path = kv.first;
        if ( !root.empty() && (path != root) && (path.compare(0, root.size() + 1, root + "/") != 0) ) {
            continue;
        }
        kv.second.display = d;
        kv.second.render = r;
        kv.second.selectable = sel;
        kv.second.editable = ed;
        kv.second.castShadow = cs;
        kv.second.receiveShadow = rs;
        kv.second.shadowCatcher = ct;
        kv.second.node = node;
    }
}

// ============================================================================ Solv3DNode
Solv3DNode::Solv3DNode(NodePtr n)
    : EffectInstance(n)
{
}

// 3D menu sub-groups
static void
solv3DGrouping(const std::string& id,
               std::list<std::string>* grouping)
{
    grouping->push_back(PLUGIN_GROUP_3D);
    const char* sub = 0;
    if ( (id == PLUGINID_SOLV3D_CARD) || (id == PLUGINID_SOLV3D_CUBE) || (id == PLUGINID_SOLV3D_SPHERE) ||
         (id == PLUGINID_SOLV3D_CYLINDER) || (id == PLUGINID_SOLV3D_READGEO) || (id == PLUGINID_SOLV3D_WRITEGEO) ||
         (id == PLUGINID_SOLV3D_NORMALS) || (id == PLUGINID_SOLV3D_EDITGEO) ||
         (id == PLUGINID_SOLV3D_SPLATCROP) || (id == PLUGINID_SOLV3D_SPLATGRADE) || (id == PLUGINID_SOLV3D_PARTICLES) || (id == PLUGINID_SOLV3D_FOGBANK) || (id == "com.aguapanelafx.solv3d.PointCloud") ) {
        sub = "Geometry";
    } else if ( (id == PLUGINID_SOLV3D_TRANSFORMGEO) || (id == PLUGINID_SOLV3D_AXIS) ) {
        sub = "Transform";
    } else if ( (id == PLUGINID_SOLV3D_CAMERA) || (id == PLUGINID_SOLV3D_VANISHINGCAM) ||
                (id == "com.aguapanelafx.solv3d.CameraTracker") ) {
        sub = "Camera";
    } else if ( (id == PLUGINID_SOLV3D_POINTLIGHT) || (id == PLUGINID_SOLV3D_SPOTLIGHT) || (id == PLUGINID_SOLV3D_DIRLIGHT) ||
                (id == PLUGINID_SOLV3D_AMBIENTLIGHT) || (id == PLUGINID_SOLV3D_HDRILIGHT) ) {
        sub = "Lights";
    } else if ( (id == PLUGINID_SOLV3D_BASICMATERIAL) || (id == PLUGINID_SOLV3D_MATERIALX) || (id == PLUGINID_SOLV3D_ASSIGNMATERIAL) ||
                (id == PLUGINID_SOLV3D_MATERIAL) || (id == PLUGINID_SOLV3D_PROJECT3D) ) {
        sub = "Shading";
    } else if (id.compare(0, 29, "com.aguapanelafx.solv3d.Force") == 0) {
        sub = "Forces";
    } else if ( (id == PLUGINID_SOLV3D_SCENE) || (id == PLUGINID_SOLV3D_SCANLINE) ) {
        sub = "Render";
    }
    if (sub) {
        grouping->push_back(sub);
    }
}

std::string
Solv3DNode::getInputHint(int i) const
{
    const std::string l = getInputLabel(i), id = getPluginID();
    if (id == "com.aguapanelafx.solv3d.CameraTracker") {
        return l == "src" ? "The plate. Track it as it was shot: no reformat, no stabilising." :
               l == "mask" ? "White = nothing is tracked there: people, cars, water, sky." : "A model of the place, for the Survey tab.";
    }
    static const char* const t[][2] = {
        { "geo", "The geometry this node works on. Everything else in the scene goes through." },
        { "img", "The picture that is used: texture, environment or plate." },
        { "cam", "The camera of the shot (Camera, or the one made by CameraTracker)." },
        { "axis", "Parent: this node moves with it (Axis, Camera, another object)." },
        { "look", "Target to look at (look at)." },
        { "mat", "BasicMaterial or MaterialX." },
        { "scn", "The rest of the scene: it goes through." },
        { "obj/scn", "What is rendered: a Scene, or one piece of geometry." },
        { "bg", "Background: the render is put over it, and it sets the format." },
        { "forces", "The next force of the chain." },
        { "deep", "Deep pixels: DeepRead, another deep node or ScanlineRender." },
        { "color", "Flat picture whose colours go on the samples." },
        { "depth", "Depth of every pixel." },
        { "mask", "Limits the effect: white = full." },
        { "B", "The main deep picture." }
    };
    for (size_t k = 0; k < sizeof(t) / sizeof(t[0]); ++k) {
        if (l == t[k][0]) {
            return t[k][1];
        }
    }
    if ( !l.empty() && (l[0] == 'A') && (l.size() < 3) ) {
        return "Goes together with B, each sample at its depth (holdout: cuts B).";
    }
    if (id == PLUGINID_SOLV3D_SCENE) {
        return "Anything 3D: geometry, lights, cameras, particles, another Scene.";
    }

    return l.empty() ? std::string() : "Texture for " + l + ": multiplies its value.";
}

void
Solv3DNode::getPluginGrouping(std::list<std::string>* grouping) const
{
    solv3DGrouping(getPluginID(), grouping);
}

void
Solv3DNode::addAcceptedComponents(int /*inputNb*/, std::list<ImagePlaneDesc>* comps)
{
    comps->push_back( ImagePlaneDesc::getRGBAComponents() );
    comps->push_back( ImagePlaneDesc::getRGBComponents() );
    comps->push_back( ImagePlaneDesc::getAlphaComponents() );
}

void
Solv3DNode::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

bool
Solv3DNode::isHostChannelSelectorSupported(bool*, bool*, bool*, bool*) const
{
    return false;
}

void
Solv3DNode::projectFormat(RectD* rod) const
{
    Format f;
    getApp()->getProject()->getProjectDefaultFormat(&f);
    *rod = f.toCanonicalFormat();
}

StatusEnum
Solv3DNode::getRegionOfDefinition(U64 /*hash*/, double /*time*/, const RenderScale & /*scale*/, ViewIdx /*view*/, RectD* rod)
{
    projectFormat(rod);

    return eStatusOK;
}

void
Solv3DNode::getRegionsOfInterest(double, const RenderScale &, const RectD &, const RectD &, ViewIdx, RoIMap* ret)
{
    ret->clear(); // 3D inputs are read as scenes, never as images
}

StatusEnum
Solv3DNode::render(const RenderActionArgs& args)
{
    for (std::list<std::pair<ImagePlaneDesc, ImagePtr> >::const_iterator it = args.outputPlanes.begin(); it != args.outputPlanes.end(); ++it) {
        it->second->fillZero(args.roi);
    }

    return eStatusOK;
}

std::string
Solv3DNode::primPath() const
{
    const std::string name = makeValidName( getNode()->getScriptName_mt_safe() );
    KnobIPtr k = const_cast<Solv3DNode*>(this)->getKnobByName("path");
    KnobString* ks = dynamic_cast<KnobString*>( k.get() );
    std::string v = ks ? ks->getValue() : std::string();
    if ( v.empty() ) {
        return "/" + name;
    }
    for (size_t i = v.find("{nodename}"); i != std::string::npos; i = v.find("{nodename}")) {
        v.replace(i, 10, name);
    }
    std::string out;
    std::string part;
    for (size_t i = 0; i <= v.size(); ++i) {
        if ( (i == v.size()) || (v[i] == '/') ) {
            if ( !part.empty() ) {
                out += "/" + makeValidName(part);
            }
            part.clear();
        } else {
            part += v[i];
        }
    }

    return out.empty() ? "/" + name : out;
}

bool
Solv3DNode::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec, double, bool)
{
    const std::string& n = k->getName();
    if ( (n == "snap") && (reason == eValueChangedReasonUserEdited) ) {
        for (const Solv3DXformKnobs* x : _xforms) {
            KnobChoicePtr sk = x->snap.lock();
            if ( sk && (sk.get() == k) ) {
                const int item = sk->getValue();
                if (item > 0) {
                    runSnap(x, item);
                    sk->setValue(0);
                }
            }
        }

        return true;
    }
    if ( (n.compare(0, 12, "local_matrix") == 0) || (n.compare(0, 12, "world_matrix") == 0) ) {
        return false;
    }
    refreshMatrices();

    return false;
}

void
Solv3DNode::runSnap(const Solv3DXformKnobs* x, int item)
{
    const double t = getApp()->getTimeLine()->currentFrame();
    KnobDoublePtr tk = x->translate.lock(), rk = x->rotate.lock(), sk = x->scale.lock(), pk = x->pivot.lock();
    auto setV = [&](const KnobDoublePtr& k, const Vec3& v) {
        if (!k) {
            return;
        }
        const double vv[3] = { v.x, v.y, v.z };
        for (int d = 0; d < 3; ++d) {
            if ( k->isAnimated(d) ) {
                k->setValueAtTime(t, vv[d], ViewSpec::all(), d);
            } else {
                k->setValue(vv[d], ViewSpec::all(), d);
            }
        }
    };
    const Vec3 T0 = getV3(x->translate, t), P0 = getV3(x->pivot, t);
    // world bbox of this node's geometry, and the same points in its own (pre-transform) space
    Scene sc;
    buildScene(t, &sc);
    const std::string me = nodeName();
    const Mat4 local = x->matrix(t);
    const std::string pp = primPath();
    const Mat4 W = sc.find(pp) ? sc.worldMatrix(pp) : local;
    const Mat4 parent = W * local.inverse();
    Vec3 lo(1e30, 1e30, 1e30), hi(-1e30, -1e30, -1e30), llo = lo, lhi = hi;
    bool any = false;
    const Mat4 toOwn = W.inverse();
    for (const auto& kv : sc.prims()) {
        if ( !kv.second.mesh || (kv.second.node != me) ) {
            continue;
        }
        const Mat4 pw = sc.worldMatrix(kv.first);
        for (const Vec3& q : kv.second.mesh->points) {
            const Vec3 w = pw.point(q), l = toOwn.point(w);
            lo = Vec3( std::min(lo.x, w.x), std::min(lo.y, w.y), std::min(lo.z, w.z) );
            hi = Vec3( std::max(hi.x, w.x), std::max(hi.y, w.y), std::max(hi.z, w.z) );
            llo = Vec3( std::min(llo.x, l.x), std::min(llo.y, l.y), std::min(llo.z, l.z) );
            lhi = Vec3( std::max(lhi.x, l.x), std::max(lhi.y, l.y), std::max(lhi.z, l.z) );
            any = true;
        }
    }
    beginChanges();
    switch (item) {
    case 1: // origin: the pivot lands on the world origin
        setV( tk, T0 - parent.inverse().point( W.point(P0) ) + parent.inverse().point( Vec3() ) );
        break;
    case 2: // ground
        if (any) {
            setV( tk, T0 + parent.inverse().vector( Vec3(0, -lo.y, 0) ) );
        }
        break;
    case 3: // pivot to the geometry centre, object stays in place (SRT: t2 = t + (p - p2) + RS (p2 - p))
        if (any) {
            const Vec3 p2 = (llo + lhi) * 0.5;
            Mat4 RS = local;
            RS.m[0][3] = RS.m[1][3] = RS.m[2][3] = 0.;
            setV(pk, p2);
            setV( tk, T0 + (P0 - p2) + RS.vector(p2 - P0) );
        }
        break;
    case 4: { // pivot back to the origin, object stays
        Mat4 RS = local;
        RS.m[0][3] = RS.m[1][3] = RS.m[2][3] = 0.;
        setV( pk, Vec3() );
        setV( tk, T0 + P0 - RS.vector(P0) );
        break;
    }
    case 5:
        setV( tk, Vec3() );
        setV( rk, Vec3() );
        setV( sk, Vec3(1, 1, 1) );
        if ( x->uniform.lock() ) {
            x->uniform.lock()->setValue(1.);
        }
        break;
    default:
        break;
    }
    endChanges();
}

void
Solv3DNode::refreshMatrices()
{
    if ( !getApp() ) {
        return;
    }
    const double t = getApp()->getTimeLine()->currentFrame();
    for (const Solv3DXformKnobs* x : _xforms) {
        x->refreshMatrix(t);
    }
    if ( _worldRows[0].lock() ) {
        Scene s;
        buildScene(t, &s);
        const std::string pp = primPath();
        if ( s.find(pp) ) {
            setMatrixRows( _worldRows, s.worldMatrix(pp) );
        }
    }
}

std::string
Solv3DNode::nodeName() const
{
    return getNode()->getFullyQualifiedName();
}

Solv3DNode*
Solv3DNode::as3D(const EffectInstancePtr& e)
{
    Solv3DNode* n = dynamic_cast<Solv3DNode*>( e.get() );

    return (n && n->is3D()) ? n : 0;
}

bool
Solv3DNode::frameHoldTime(EffectInstance* e, double* time)
{
    if ( !e || (e->getPluginID() != "net.sf.openfx.FrameHold") ) {
        return false;
    }
    NodePtr node = e->getNode();
    if ( node && node->isNodeDisabled() ) {
        return true;
    }
    KnobInt* first = dynamic_cast<KnobInt*>( e->getKnobByName("firstFrame").get() );
    if (!first) {
        return true;
    }
    const double t = *time;
    const double f = first->getValueAtTime(t);
    KnobInt* inc = dynamic_cast<KnobInt*>( e->getKnobByName("increment").get() );
    const int step = inc ? inc->getValueAtTime(t) : 0;
    *time = (step > 0) ? f + step * std::floor( (t - f) / step ) : f;

    return true;
}

Solv3DNode*
Solv3DNode::upstream3D(const EffectInstancePtr& start, double* time)
{
    EffectInstancePtr in = start;
    // follow Dots / Stamps / Anchors (pass-through nodes) and FrameHolds (change the time)
    for (int guard = 0; in && guard < 64; ++guard) {
        if ( Solv3DNode* n = as3D(in) ) {
            return n;
        }
        if ( !frameHoldTime(in.get(), time) && !dynamic_cast<NoOpBase*>( in.get() ) ) {
            return 0;
        }
        in = in->getInput(0);
    }

    return 0;
}

bool
Solv3DNode::inputScene(EffectInstance* fx, int inputNb, double time, Scene* scene)
{
    Solv3DNode* n = upstream3D(fx->getInput(inputNb), &time);
    if (!n) {
        return false;
    }
    n->buildScene(time, scene);
    // the shape of a region is only for the viewer, on the node itself
    for (std::map<std::string, Prim>::iterator it = scene->prims().begin(); it != scene->prims().end(); ) {
        if (it->second.region) { it = scene->prims().erase(it); } else { ++it; }
    }

    return true;
}

// reader "frame hold": the node outputs this frame at every frame
static void
makeHoldKnobs(EffectInstance* fx, const KnobPagePtr& page, KnobBoolWPtr* on, KnobIntWPtr* frame)
{
    KnobBoolPtr b = AppManager::createKnob<KnobBool>( fx, std::string("frame hold") );
    b->setName("frame_hold");
    b->setDefaultValue(false);
    b->setAnimationEnabled(false);
    b->setHintToolTip( std::string("Reads only one frame of the file and outputs it at every frame.") );
    b->setAddNewLine(false);
    page->addKnob(b);
    *on = b;
    KnobIntPtr f = AppManager::createKnob<KnobInt>( fx, std::string("hold frame") );
    f->setName("hold_frame");
    f->setDefaultValue(1);
    f->disableSlider();
    f->setHintToolTip( std::string("Frame to hold (frame of this node, before the time offset / scale). "
                                   "Set to the current frame when frame hold is turned on.") );
    page->addKnob(f);
    *frame = f;
}

namespace {
struct FileAnimEntry
{
    long long stamp = -1;
    bool animated = false;
};
std::mutex gFileAnimMutex;
std::map<std::string, FileAnimEntry> gFileAnim;

long long
fileStamp(const std::string& file)
{
    QFileInfo fi( QString::fromUtf8( file.c_str() ) );
    if ( !fi.exists() ) {
        return -1;
    }

    return (long long)fi.lastModified().toMSecsSinceEpoch() ^ ( (long long)fi.size() << 20 );
}
} // anon

bool
Solv3DNode::fileIsAnimated(const std::string& file)
{
    if ( file.empty() ) {
        return false;
    }
    std::string lower = file;
    std::transform( lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
    const bool isUsd = lower.find(".usd") != std::string::npos;
    const bool isAbc = (lower.size() > 4) && (lower.compare(lower.size() - 4, 4, ".abc") == 0);
    const bool isFbx = isFbxName(file);
    if ( !isUsd && !isAbc && !isFbx ) {
        return false;
    }
    const long long stamp = fileStamp(file);
    {
        std::lock_guard<std::mutex> l(gFileAnimMutex);
        std::map<std::string, FileAnimEntry>::const_iterator it = gFileAnim.find(file);
        if ( (it != gFileAnim.end()) && (it->second.stamp == stamp) ) {
            return it->second.animated;
        }
    }
    double s0 = 0., s1 = 0., fps = 24.;
    bool ok = false;
    if (isUsd) {
        ok = usdTimeRange(file, &s0, &s1, &fps);
    } else if (isFbx) {
        // any of its takes
        FbxInfo in;
        std::string err;
        ok = fbxInfo(file, "", &in, &err);
        bool moving = in.animated;
        const std::vector<std::string> takes = in.takes;
        for (size_t i = 0; ok && !moving && i < takes.size(); ++i) {
            moving = fbxInfo(file, takes[i], &in, &err) && in.animated;
        }
        s1 = moving ? 1. : 0.;
    } else {
        ok = alembicTimeRange(file, &s0, &s1);
    }
    FileAnimEntry e;
    e.stamp = stamp;
    // unknown range: treat as animated, a wrong 'static' would freeze the render
    e.animated = !ok || (s1 > s0);
    std::lock_guard<std::mutex> l(gFileAnimMutex);
    gFileAnim[file] = e;

    return e.animated;
}

void
Solv3DNode::forgetFileAnimation(const std::string& file)
{
    std::lock_guard<std::mutex> l(gFileAnimMutex);
    gFileAnim.erase(file);
}

static double
holdTime(const KnobBoolWPtr& on, const KnobIntWPtr& frame, double t)
{
    KnobBoolPtr b = on.lock();
    KnobIntPtr f = frame.lock();

    return ( b && f && b->getValue() ) ? (double)f->getValueAtTime(t) : t;
}

static void
holdKnobChanged(EffectInstance* fx, KnobI* k, ValueChangedReasonEnum reason, const KnobBoolWPtr& on, const KnobIntWPtr& frame)
{
    KnobBoolPtr b = on.lock();
    if ( !b || (k != b.get()) || (reason != eValueChangedReasonUserEdited) || !b->getValue() ) {
        return;
    }
    KnobIntPtr f = frame.lock();
    if ( f && !f->isAnimated(0) ) {
        f->setValue( (int)fx->getApp()->getTimeLine()->currentFrame() );
    }
}

static std::shared_ptr<void>
texRef(const EffectInstancePtr& e)
{
    if (!e) {
        return std::shared_ptr<void>();
    }
    std::shared_ptr<Solv3DTexRef> r = std::make_shared<Solv3DTexRef>();
    r->effect = e;

    return r;
}

// world matrix of the node connected to an axis input (identity when nothing is connected)
static Mat4
axisParent(EffectInstance* fx, int inputNb, double t)
{
    Scene s;
    if ( !Solv3DNode::inputScene(fx, inputNb, t, &s) ) {
        return Mat4();
    }
    EffectInstancePtr in = fx->getInput(inputNb);
    for (int guard = 0; in && !Solv3DNode::as3D(in) && guard < 64; ++guard) {
        in = in->getInput(0);
    }
    Solv3DNode* n = in ? Solv3DNode::as3D(in) : 0;
    if ( n && s.find( n->primPath() ) ) {
        return s.worldMatrix( n->primPath() );
    }
    // otherwise the first top level prim
    for (const auto& kv : s.prims()) {
        if ( parentPath(kv.first).empty() || (parentPath(kv.first) == "/") ) {
            return s.worldMatrix(kv.first);
        }
    }

    return Mat4();
}

Mat4
Solv3DNode::parentAt(int inputNb, double time)
{
    return axisParent(this, inputNb, time);
}

// ============================================================================ primitives
std::string
Solv3DPrimitive::getPluginID() const
{
    switch (_kind) {
    case eCube: return PLUGINID_SOLV3D_CUBE;
    case eSphere: return PLUGINID_SOLV3D_SPHERE;
    case eCylinder: return PLUGINID_SOLV3D_CYLINDER;
    default: return PLUGINID_SOLV3D_CARD;
    }
}

std::string
Solv3DPrimitive::getPluginLabel() const
{
    switch (_kind) {
    case eCube: return "Cube";
    case eSphere: return "Sphere";
    case eCylinder: return "Cylinder";
    default: return "Card";
    }
}

std::string
Solv3DPrimitive::getPluginDescription() const
{
    switch (_kind) {
    case eCube: return "A cube. The img input is used as its texture on every face.";
    case eSphere: return "A sphere. The img input is wrapped around it (lat-long).";
    case eCylinder: return "A cylinder. The img input is wrapped around it.";
    default: return "A flat card. The img input is its texture; with 'image aspect' the card takes the image proportions (width 1).";
    }
}

void
Solv3DPrimitive::initializeKnobs()
{
    KnobPagePtr page = makePage( this, getPluginLabel().c_str() );
    _prim.create(this, page, 2 /* subcomponent */);
    makeDivider(this, page, "prim_divider");
    KnobGroupPtr topo = makeGroup(this, page, "mesh_topology", "Mesh Topology", true);
    if (_kind == eCard) {
        const char* orients[3] = { "XY", "YZ", "ZX" };
        _orientation = makeChoice(this, topo, "orientation", "orientation", std::vector<std::string>(orients, orients + 3), 0,
                                  "Plane of the card: XY faces +Z (default), YZ faces +X, ZX faces +Y (a floor).", false);
        _imageAspect = makeBool(this, topo, "image_aspect", "image aspect", true,
                                "Card height follows the img input proportions (width = size). Off: square.");
    }
    // Maya scale (1 unit = 1 cm): plane / cube 1, sphere radius 1, cylinder radius 1 height 2
    const double defSize = ( (_kind == eSphere) || (_kind == eCylinder) ) ? 2. : 1.;
    _size = makeDouble(this, topo, "size", "size", 1, defSize, 0., 10., "Overall size of the shape (width; sphere and cylinder: diameter).");
    if ( (_kind == eCard) || (_kind == eSphere) || (_kind == eCylinder) ) {
        KnobIntPtr r = AppManager::createKnob<KnobInt>( this, std::string("rows/columns") );
        r->setName("rows");
        r->setDefaultValue(_kind == eCard ? 1 : 24);
        r->setDisplayMinimum(1);
        r->setDisplayMaximum(64);
        r->setHintToolTip( std::string("Subdivisions (rows, then columns on the next field).") );
        r->setAddNewLine(false);
        topo->addKnob(r);
        _rows = r;
        KnobIntPtr c = AppManager::createKnob<KnobInt>( this, std::string("") );
        c->setName("columns");
        c->setHintToolTip( std::string("Subdivisions: columns.") );
        c->setDefaultValue(_kind == eCard ? 1 : 48);
        c->setDisplayMinimum(1);
        c->setDisplayMaximum(128);
        topo->addKnob(c);
        _cols = c;
    }
    if (_kind == eCard) {
        _z = makeDouble(this, topo, "z", "z", 1, 0., 0., 100.,
                        "Distance of the card in front of its origin (along -Z, like a camera looks). With the lens-in values the card "
                        "grows with the distance, so it keeps filling the view of a camera at the origin. 0 = off.");
        _lensFocal = makeDouble(this, topo, "lens_in_focal", "lens-in focal", 1, 1., 0.1, 100., "Focal length of the camera the card fits (with z).");
        _lensAperture = makeDouble(this, topo, "lens_in_haperture", "lens-in haperture", 1, 1., 0.1, 100., "Horizontal aperture of the camera the card fits (with z).");
    }
    _geo.create(this, page);
    KnobGroupPtr co = makeGroup(this, page, "color_opacity", "Color/Opacity", false);
    KnobColorPtr col = AppManager::createKnob<KnobColor>( this, std::string("color"), 3 );
    col->setName("color");
    for (int d = 0; d < 3; ++d) {
        col->setDefaultValue(1., d);
    }
    col->setHintToolTip( std::string("Multiplies the texture (the colour of the shape without texture).") );
    co->addKnob(col);
    _color = col;
    _opacity = makeDouble(this, co, "opacity", "opacity", 1, 1., 0., 1., "Multiplies the alpha.");
    _lit = makeBool(this, co, "lit", "lit", _kind != eCard,
                    "Off: the texture is shown as is (like a card). On: shaded by the lights.");
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page);
    if (_kind == eCard) {
        // Deform tab: corner pin in 3D and a bend (more rows / columns = smoother)
        KnobPagePtr dp = makePage(this, "Deform");
        const char* dt[3] = { "none", "corners", "corners + bend" };
        _deformType = makeChoice(this, dp, "deform_type", "type", std::vector<std::string>(dt, dt + 3), 0,
                                 "corners: moves each corner in 3D, the inside follows (bilinear). bend: curves the card like a "
                                 "cylinder. Raise rows / columns (Mesh Topology) for a smooth result.");
        const char* cn[4] = { "bottom_left", "bottom_right", "top_right", "top_left" };
        const char* cl[4] = { "bottom left", "bottom right", "top right", "top left" };
        for (int i = 0; i < 4; ++i) {
            _corner[i] = makeDouble(this, dp, cn[i], cl[i], 3, 0., -1., 1., "Offset of this corner (card units, before the orientation).");
        }
        _bend = makeDouble(this, dp, "bend", "bend", 1, 0., -180., 180.,
                           "Bends the card around its centre line (degrees across the whole card; 360 = a full tube).");
        const char* ba[2] = { "around vertical", "around horizontal" };
        _bendAxis = makeChoice(this, dp, "bend_axis", "bend axis", std::vector<std::string>(ba, ba + 2), 0,
                               "around vertical: the left and right edges curve back. around horizontal: the top and bottom edges.");
    }
    _geo.createDisplay(this);
}

void
Solv3DPrimitive::buildScene(double t, Scene* scene)
{
    const double size = _size.lock()->getValueAtTime(t);
    const int rows = _rows.lock() ? std::max( 1, _rows.lock()->getValueAtTime(t) ) : 1;
    const int cols = _cols.lock() ? std::max( 1, _cols.lock()->getValueAtTime(t) ) : 1;
    EffectInstancePtr img = getInput(0);
    std::shared_ptr<Mesh> m;
    Mat4 orient;
    switch (_kind) {
    case eCube: m = makeCube(size); break;
    case eSphere: m = makeSphere(size * 0.5, rows, cols); break;
    case eCylinder: m = makeCylinder(size * 0.5, size, cols, true); break;
    default: {
        double h = size;
        if ( img && _imageAspect.lock()->getValueAtTime(t) ) {
            RectD rod;
            bool isProjectFormat = false;
            if ( (img->getRegionOfDefinition_public(img->getRenderHash(), t, RenderScale(), ViewIdx(0), &rod, &isProjectFormat) != eStatusFailed) &&
                 (rod.width() > 0) ) {
                h = size * rod.height() / rod.width();
            }
        }
        m = makeCard(size, h, rows, cols);
        // Deform tab
        const int dtype = _deformType.lock() ? _deformType.lock()->getValueAtTime(t) : 0;
        if (dtype > 0) {
            Vec3 off[4];
            for (int i = 0; i < 4; ++i) {
                off[i] = getV3(_corner[i], t);
            }
            const double bend = (dtype == 2) ? _bend.lock()->getValueAtTime(t) * 3.14159265358979323846 / 180. : 0.;
            const bool aroundH = _bendAxis.lock()->getValueAtTime(t) == 1;
            for (Vec3& q : m->points) {
                const double u = q.x / size + 0.5, v = q.y / h + 0.5;
                q = q + off[0] * ( (1. - u) * (1. - v) ) + off[1] * ( u * (1. - v) ) + off[2] * (u * v) + off[3] * ( (1. - u) * v );
                if (std::fabs(bend) > 1e-6) {
                    // arc length kept: the coordinate across the bend becomes an angle on a cylinder
                    const double span = aroundH ? h : size;
                    const double R = span / bend;
                    const double a = (aroundH ? q.y : q.x) / R;
                    const double along = R * std::sin(a), back = R * (1. - std::cos(a));
                    if (aroundH) {
                        q.y = along;
                    } else {
                        q.x = along;
                    }
                    q.z -= back;
                }
            }
            m->computeFlatNormals();
        }
        // lens-in: pushed back along -Z and scaled to keep the same size in a camera at the origin
        const double z = _z.lock() ? _z.lock()->getValueAtTime(t) : 0.;
        Mat4 lens;
        if (z > 0.) {
            const double f = std::max(1e-6, _lensFocal.lock()->getValueAtTime(t) );
            const double k = z * _lensAperture.lock()->getValueAtTime(t) / f;
            lens = Mat4::translate( Vec3(0, 0, -z) ) * Mat4::scale( Vec3(k, k, k) );
        }
        const int o = _orientation.lock() ? _orientation.lock()->getValueAtTime(t) : 0;
        if (o == 1) {
            orient = Mat4::rotateXYZ( Vec3(0, 90, 0) );   // faces +X
        } else if (o == 2) {
            orient = Mat4::rotateXYZ( Vec3(-90, 0, 0) );  // faces +Y (floor)
        }
        orient = orient * lens;
        break;
    }
    }
    m->texture = texRef(img);
    KnobColorPtr c = _color.lock();
    m->material.baseColor = Vec3( c->getValueAtTime(t, 0), c->getValueAtTime(t, 1), c->getValueAtTime(t, 2) );
    m->material.opacity = _opacity.lock()->getValueAtTime(t);
    m->material.emission = _lit.lock()->getValueAtTime(t) ? 0. : 1.;
    const std::string pp = primPath();
    Prim& p = scene->define(pp, PrimType::Mesh);
    p.mesh = m;
    p.local = _xf.matrix(t) * orient;
    _geo.apply( scene, t, nodeName(), pp );
    _prim.apply(scene, t, pp);
}

// ============================================================================ Lights
std::string
Solv3DLight::getPluginID() const
{
    switch (_kind) {
    case eSpot: return PLUGINID_SOLV3D_SPOTLIGHT;
    case eDirectional: return PLUGINID_SOLV3D_DIRLIGHT;
    case eAmbient: return PLUGINID_SOLV3D_AMBIENTLIGHT;
    default: return PLUGINID_SOLV3D_POINTLIGHT;
    }
}

std::string
Solv3DLight::getPluginLabel() const
{
    switch (_kind) {
    case eSpot: return "Spotlight";
    case eDirectional: return "DirectLight";
    case eAmbient: return "AmbientLight";
    default: return "PointLight";
    }
}

std::string
Solv3DLight::getPluginDescription() const
{
    switch (_kind) {
    case eSpot:
        return "Spotlight: shines down its -Z axis in a cone (cone angle, soft edge = penumbra). Shadows are off by default; "
               "'softness' is the size of the light (bigger = softer shadows away from the contact).";
    case eDirectional:
        return "Directional light (sun): parallel light along its -Z axis, only the rotation matters. Shadows are off by default; "
               "'softness' is the angular size of the light in degrees (the sun is about 0.5).";
    case eAmbient:
        return "Ambient light: the same light everywhere, no direction and no shadows.";
    default:
        return "Point light: shines in all directions from its position. Shadows are off by default; 'softness' is the size "
               "of the light (bigger = softer shadows away from the contact).";
    }
}

void
Solv3DLight::initializeKnobs()
{
    KnobPagePtr page = makePage( this, getPluginLabel().c_str() );
    _prim.create(this, page, 0);
    makeDivider(this, page, "prim_divider");
    KnobColorPtr col = AppManager::createKnob<KnobColor>( this, std::string("color"), 3 );
    col->setName("color");
    for (int d = 0; d < 3; ++d) {
        col->setDefaultValue(1., d);
    }
    col->setHintToolTip( std::string("Colour of the light.") );
    page->addKnob(col);
    _color = col;
    _intensity = makeDouble(this, page, "intensity", "intensity", 1, 1., 0., 10., "Brightness: multiplies the colour. With falloff it has to be much higher.");
    if ( (_kind == ePoint) || (_kind == eSpot) ) {
        const char* fo[3] = { "none", "linear", "quadratic" };
        _falloff = makeChoice(this, page, "falloff_type", "falloff", std::vector<std::string>(fo, fo + 3), 0,
                              "How the light gets weaker with distance (quadratic = physical; raise the intensity).");
    }
    if (_kind == eSpot) {
        _cone = makeDouble(this, page, "cone_angle", "cone angle", 1, 30., 1., 170., "Full angle of the cone (degrees).");
        _penumbra = makeDouble(this, page, "cone_penumbra_angle", "cone penumbra", 1, 5., 0., 60., "Width of the soft edge of the cone (degrees).");
    }
    if (_kind != eAmbient) {
        KnobGroupPtr sh = makeGroup(this, page, "shadows", "Shadows", false);
        _castShadows = makeBool(this, sh, "cast_shadows", "cast shadows", false, "Off by default (faster). On: soft shadow maps.");
        _softness = makeDouble(this, sh, "shadow_softness", "softness", 1, _kind == eDirectional ? 0.5 : 0., 0., _kind == eDirectional ? 10. : 50.,
                               _kind == eDirectional ? "Angular size of the light (degrees): 0 = hard, the sun is about 0.5." :
                               "Size of the light (scene units, 1 = 1 cm): 0 = hard. Shadows stay sharp at the contact and soften with distance.");
        const char* q[4] = { "low (8)", "medium (16)", "high (32)", "very high (64)" };
        _shadowQuality = makeChoice(this, sh, "shadow_quality", "quality", std::vector<std::string>(q, q + 4), 1,
                                    "Filter samples per shading sample (anti-aliasing samples add more).");
        const char* r[4] = { "1024", "2048", "4096", "8192" };
        _shadowRes = makeChoice(this, sh, "shadow_resolution", "resolution", std::vector<std::string>(r, r + 4), 1,
                                "Shadow map size. Raise it for large scenes with small details.");
        _bias = makeDouble(this, sh, "shadow_bias", "bias", 1, 0.1, 0., 5., "Pushes the shadow away from the surface (fixes dark speckles on lit surfaces).");
    }
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page, 4);
    _look.create(this, page, 0);
    _disp.create(this, 1, false, false);
}

void
Solv3DLight::buildScene(double t, Scene* scene)
{
    std::shared_ptr<Light> L = std::make_shared<Light>();
    L->kind = (_kind == eSpot) ? "spot" : (_kind == eDirectional) ? "distant" : (_kind == eAmbient) ? "ambient" : "point";
    KnobColorPtr c = _color.lock();
    L->color = Vec3( c->getValueAtTime(t, 0), c->getValueAtTime(t, 1), c->getValueAtTime(t, 2) );
    L->intensity = _intensity.lock()->getValueAtTime(t);
    if ( _falloff.lock() ) {
        L->falloff = _falloff.lock()->getValueAtTime(t);
    }
    if ( _cone.lock() ) {
        L->coneAngle = _cone.lock()->getValueAtTime(t);
        L->conePenumbra = _penumbra.lock()->getValueAtTime(t);
    }
    if ( _castShadows.lock() ) {
        L->castShadows = _castShadows.lock()->getValueAtTime(t);
        L->shadowSoftness = _softness.lock()->getValueAtTime(t);
        L->shadowSamples = 8 << _shadowQuality.lock()->getValueAtTime(t);
        L->shadowResolution = 1024 << _shadowRes.lock()->getValueAtTime(t);
        L->shadowBias = _bias.lock()->getValueAtTime(t);
    }
    const std::string pp = primPath();
    Prim& p = scene->define(pp, PrimType::Light);
    p.light = L;
    p.local = _look.apply( this, 1, t, axisParent(this, 0, t) * _xf.matrix(t) );
    _disp.apply(&p, t);
    p.node = nodeName();
    _prim.apply(scene, t, pp);
}

// ============================================================================ Camera
struct Solv3DCamera::FileCache
{
    std::mutex m;
    std::string file, key;
    double time = -1e30;
    Scene scene;
    std::string error;
};

Solv3DCamera::Solv3DCamera(NodePtr n)
    : Solv3DNode(n)
    , _fcache( std::make_shared<FileCache>() )
{
}

std::string
Solv3DCamera::getPluginDescription() const
{
    return "3D camera. Focal length and film back (apertures) in mm, perspective or orthographic, clipping planes, "
           "window (shift / zoom / roll of the image), shutter and depth of field. It can read a camera from a USD, "
           "Alembic or FBX file (Import/Export tab): live, or copied into the parameters with 'snapshot'. Look through it in the "
           "3D viewer; ScanlineRender and Project3D use it through their cam input. The axis input parents it.";
}

void
Solv3DCamera::initializeKnobs()
{
    // ---- Camera
    KnobPagePtr page = makePage(this, "Camera");
    _liveRead = makeBool(this, page, "live_read", "live read", true,
                         "With 'import from file' on: reads the camera from the file at every frame. Off: uses the parameters "
                         "(fill them with 'snapshot').", false);
    {
        KnobButtonPtr b = AppManager::createKnob<KnobButton>( this, std::string("snapshot frame") );
        b->setName("snapshot_frame");
        b->setHintToolTip( std::string("Copies the file camera at the current frame into the parameters.") );
        b->setAddNewLine(false);
        page->addKnob(b);
        _snapFrame = b;
        KnobButtonPtr r = AppManager::createKnob<KnobButton>( this, std::string("snapshot range") );
        r->setName("snapshot_range");
        r->setHintToolTip( std::string("Keys the file camera into the parameters over the project frame range, then turns live read off.") );
        page->addKnob(r);
        _snapRange = r;
    }
    KnobStringPtr sp = AppManager::createKnob<KnobString>( this, std::string("source prim") );
    sp->setName("source_prim");
    sp->setAnimationEnabled(false);
    sp->setHintToolTip( std::string("Path of the camera in the file. Empty: the first camera. Pick one in the list next to it.") );
    sp->setAddNewLine(false);
    page->addKnob(sp);
    _sourcePrim = sp;
    {
        std::vector<std::string> none(1, "cameras in the file");
        _sourcePick = makeChoice(this, page, "source_pick", "", none, 0, "Cameras found in the import file.");
        _sourcePick.lock()->setIsPersistent(false);
        _sourcePick.lock()->setEvaluateOnChange(false);
    }
    makeDivider(this, page, "camera_divider");
    const char* pm[2] = { "perspective", "orthographic" };
    _projection = makeChoice(this, page, "projection", "projection", std::vector<std::string>(pm, pm + 2), 0,
                             "Orthographic: the horizontal aperture is the width of the view in tenths of a scene unit (USD).");
    _worldToMeters = makeDouble(this, page, "world_to_meters", "world to meters", 1, 1., 0.001, 100.,
                                "Imported file: meters per unit of the file (1 = the file is in meters). Used when 'use scene scale' is off.");
    _worldToMeters.lock()->setAddNewLine(false);
    _useSceneScale = makeBool(this, page, "use_scene_scale", "use scene scale", true,
                              "Imported file: use the units stored in the file (USD metersPerUnit) to convert to 1 unit = 1 cm.");
    _preset = makePresetChoice(this, page);
    KnobGroupPtr fr = makeGroup(this, page, "frustum", "Frustum", true);
    // defaults: 35 mm lens on a full frame film back (Maya default camera)
    _focal = makeDouble(this, fr, "focal", "focal length", 1, 35., 5., 200., "mm");
    _hAperture = makeDouble(this, fr, "haperture", "horiz aperture", 1, 36., 1., 70., "Film back width (mm). The image width fits it.");
    _vAperture = makeDouble(this, fr, "vaperture", "vert aperture", 1, 24., 1., 70., "Film back height (mm), kept for export: the image height follows the format.");
    _near = makeDouble(this, fr, "near", "clipping near", 1, 0.1, 0.001, 10., "Nothing closer than this is seen (scene units).");
    _far = makeDouble(this, fr, "far", "clipping far", 1, 10000., 10., 100000., "Nothing farther than this is seen (scene units).");
    KnobGroupPtr win = makeGroup(this, page, "window", "Window", true);
    _winTranslate = makeDouble(this, win, "win_translate", "translate", 2, 0., -1., 1., "Shifts the image (1 = half the frame).");
    _winScale = makeDouble(this, win, "win_scale", "scale", 2, 1., 0.1, 4., "Zooms the image (2 = shows twice the area).");
    _winRoll = makeDouble(this, win, "winroll", "roll", 1, 0., -45., 45., "Rolls the image (degrees).");
    KnobGroupPtr shg = makeGroup(this, page, "shutter_group", "Shutter", true);
    _shutter = makeDouble(this, shg, "shutter", "length", 1, 0.5, 0., 2., "Shutter length in frames (0.5 = 180 degrees). "
                          "ScanlineRender uses it when 'shutter from camera' is on.");
    const char* so[4] = { "centred", "start", "end", "custom" };
    _shutterOffset = makeChoice(this, shg, "shutter_offset", "offset", std::vector<std::string>(so, so + 4), 1,
                                "centred: around the frame. start: from the frame on. end: up to the frame. custom: starts at the value below.");
    _shutterCustom = makeDouble(this, shg, "shutter_custom_offset", "", 1, 0., -1., 1., "Custom shutter start (frames, relative to the frame).");
    _shutterBias = makeDouble(this, shg, "shutter_bias", "bias", 1, 0., -1., 1.,
                              "Weights the samples toward the start (negative) or the end (positive) of the shutter. Stored and exported.");
    KnobGroupPtr dof = makeGroup(this, page, "dof", "Depth of Field", true);
    _focusDist = makeDouble(this, dof, "focal_point", "focal distance", 1, 2., 0.1, 100., "Distance in focus (stored with the camera and exported).");
    _fStop = makeDouble(this, dof, "fstop", "f-stop", 1, 16., 0.7, 32., "Opening of the lens: lower = more blur in front of and behind the focal distance (ScanlineRender: depth of field, DeepDefocus: use camera).");
    KnobGroupPtr ld = makeGroup(this, page, "lens_distortion", "Lens Distortion", false);
    _distEnabled = makeBool(this, ld, "lens_distortion_enabled", "enable", false,
                            "Distorts the ScanlineRender output like a real lens (ScanlineRender 'apply lens distortion' on).");
    _distK1 = makeDouble(this, ld, "distortion1", "distortion 1", 1, 0., -0.5, 0.5,
                         "Radial distortion, r^2 term. Positive = barrel (edges pulled in), negative = pincushion.");
    _distK2 = makeDouble(this, ld, "distortion2", "distortion 2", 1, 0., -0.5, 0.5, "Radial distortion, r^4 term (affects the corners most).");
    _distCenter = makeDouble(this, ld, "distortion_center", "distortion center", 2, 0., -1., 1.,
                             "Offset of the distortion centre from the image centre (1 = half the image width).");

    // ---- Position
    KnobPagePtr pos = makePage(this, "Position");
    KnobGroupPtr par = makeGroup(this, pos, "parent_xform", "Local Parent Xform", true);
    _parentSync = makeBool(this, par, "parent_xform_sync", "parent xform sync", true,
                           "On: the parent transform below is applied above the local transform. Off: ignored.");
    _parentT = makeDouble(this, par, "parent_translate", "parent translate", 3, 0., -10., 10., "Position of the parent.");
    _parentR = makeDouble(this, par, "parent_rotate", "parent rotate", 3, 0., -180., 180., "Degrees, in the rotation order below.");
    _parentS = makeDouble(this, par, "parent_scale", "parent scale", 3, 1., 0., 4., "Size of the parent.");
    _look.create(this, pos, 0);
    makeDivider(this, pos, "xform_divider");
    _xf.create(this, pos, 4);
    {
        KnobGroupPtr g = makeGroup(this, pos, "world_matrix", "World Matrix", false);
        for (int r = 0; r < 4; ++r) {
            KnobDoublePtr k = AppManager::createKnob<KnobDouble>( this, std::string(""), 4 );
            k->setName( "world_matrix_" + std::to_string(r) );
            k->setAnimationEnabled(false);
            k->setEvaluateOnChange(false);
            k->setIsPersistent(false);
            k->setAllDimensionsEnabled(false);
            for (int d = 0; d < 4; ++d) {
                k->setDefaultValue(r == d ? 1. : 0., d);
            }
            g->addKnob(k);
            _worldRows[r] = k;
        }
    }

    // ---- Import/Export
    KnobPagePtr io = makePage(this, "Import/Export");
    _importFile = makeBool(this, io, "import_from_file", "import from file", false,
                           "Read the camera from a .usd / .usda / .usdc / .usdz, .abc or .fbx file.");
    KnobFilePtr f = AppManager::createKnob<KnobFile>( this, std::string("file path") );
    f->setName("import_file");
    f->setHintToolTip( std::string("The file with the camera.") );
    f->setAnimationEnabled(false);
    f->setAddNewLine(false);
    io->addKnob(f);
    _file = f;
    {
        KnobButtonPtr r = AppManager::createKnob<KnobButton>( this, std::string("reload") );
        r->setName("reload");
        r->setHintToolTip( std::string("Reads the file again (after it changed on disk).") );
        io->addKnob(r);
        _reload = r;
    }
    makeHoldKnobs(this, io, &_holdOn, &_holdFrame);
    _eulerFilter = makeBool(this, io, "euler_filter", "rotations euler filter", true,
                            "Snapshot range: keeps the rotations continuous (no 360 degree jumps between frames).");
    makeDivider(this, io, "export_divider");
    _prim.create(this, io, 0, false);

    // ---- Display
    _disp.create(this, 1, true, true);
}

bool
Solv3DCamera::fileCamera(double t, Mat4* world, Camera* cam, std::string* error)
{
    if ( !_importFile.lock()->getValueAtTime(t) ) {
        return false;
    }
    const std::string file = _file.lock()->getValue();
    if ( file.empty() ) {
        return false;
    }
    std::string lower = file;
    std::transform( lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
    const bool isUsd = lower.find(".usd") != std::string::npos;
    const bool isFbx = isFbxName(file);
    const bool sceneScale = _useSceneScale.lock()->getValueAtTime(t);
    const std::string key = file + (sceneScale ? "|s" : "|k");
    std::lock_guard<std::mutex> l(_fcache->m);
    if ( (_fcache->key != key) || (_fcache->time != t) ) {
        _fcache->scene = Scene();
        _fcache->error.clear();
        bool ok;
        if (isUsd) {
            ok = readUsd(file, t, "", &_fcache->scene, &_fcache->error, !sceneScale);
        } else if (isFbx) {
            ok = readFbx(file, t, "", "", &_fcache->scene, &_fcache->error, !sceneScale);
        } else {
            const double fps = std::max( 1., getApp()->getProjectFrameRate() );
            ok = readAlembic(file, t / fps, "", &_fcache->scene, &_fcache->error);
        }
        if ( !ok && _fcache->error.empty() ) {
            _fcache->error = "cannot read " + file;
        }
        _fcache->key = key;
        _fcache->time = t;
    }
    if ( !_fcache->error.empty() ) {
        *error = _fcache->error;

        return false;
    }
    std::string path = _sourcePrim.lock()->getValue();
    if ( path.empty() ) {
        path = _fcache->scene.firstCamera();
    }
    const Prim* p = _fcache->scene.find(path);
    if ( !p || !p->camera ) {
        *error = path.empty() ? "no camera in the file" : "no camera at " + path;

        return false;
    }
    *world = _fcache->scene.worldMatrix(path);
    *cam = *p->camera;
    if ( !sceneScale || ( !isUsd && !isFbx ) ) {
        // file units -> cm
        const double k = sceneScale ? 1. : _worldToMeters.lock()->getValueAtTime(t) * 100.;
        for (int r = 0; r < 3; ++r) {
            world->m[r][3] *= k;
        }
        cam->nearClip *= k;
        cam->farClip *= k;
        cam->focusDistance *= k;
    }

    return true;
}

void
Solv3DCamera::refreshSourcePrims()
{
    std::vector<std::string> names(1, "cameras in the file");
    if ( _importFile.lock()->getValue() && !_file.lock()->getValue().empty() ) {
        Mat4 w;
        Camera c;
        std::string err;
        const double t = getApp()->getTimeLine()->currentFrame();
        fileCamera(t, &w, &c, &err);
        std::lock_guard<std::mutex> l(_fcache->m);
        for (const std::string& cp : _fcache->scene.pathsOfType(PrimType::Camera)) {
            names.push_back(cp);
        }
        if ( !err.empty() ) {
            setPersistentMessage(eMessageTypeError, err);
        } else {
            clearPersistentMessage(false);
        }
    } else {
        clearPersistentMessage(false);
    }
    std::vector<ChoiceOption> o;
    for (const std::string& n : names) {
        o.push_back( ChoiceOption(n, n, "") );
    }
    _sourcePick.lock()->populateChoices(o);
}

void
Solv3DCamera::snapshot(bool range)
{
    double first = getApp()->getTimeLine()->currentFrame(), last = first;
    if (range) {
        getApp()->getProject()->getFrameRange(&first, &last);
    }
    const int ro = _xf.rotOrder.lock()->getValue();
    const bool filter = _eulerFilter.lock()->getValue();
    KnobDoublePtr tk = _xf.translate.lock(), rk = _xf.rotate.lock(), sk = _xf.scale.lock();
    Vec3 prevR;
    bool havePrev = false;
    std::string err;
    beginChanges();
    for (double f = first; f <= last + 1e-9; f += 1.) {
        Mat4 w;
        Camera c;
        if ( !fileCamera(f, &w, &c, &err) ) {
            continue;
        }
        Vec3 T, R, S;
        decompose(w, ro, (filter && havePrev) ? prevR : Vec3(), &T, &R, &S);
        prevR = R;
        havePrev = true;
        auto put = [&](const KnobDoublePtr& k, int d, double v) {
            if (range) {
                k->setValueAtTime(f, v, ViewSpec::all(), d);
            } else if ( k->isAnimated(d) ) {
                k->setValueAtTime(f, v, ViewSpec::all(), d);
            } else {
                k->setValue(v, ViewSpec::all(), d);
            }
        };
        const double tv[3] = { T.x, T.y, T.z }, rv[3] = { R.x, R.y, R.z }, sv[3] = { S.x, S.y, S.z };
        for (int d = 0; d < 3; ++d) {
            put(tk, d, tv[d]);
            put(rk, d, rv[d]);
            put(sk, d, sv[d]);
        }
        put(_focal.lock(), 0, c.focalLength);
        put(_hAperture.lock(), 0, c.horizontalAperture);
        put(_vAperture.lock(), 0, c.verticalAperture);
        put(_near.lock(), 0, c.nearClip);
        put(_far.lock(), 0, c.farClip);
        put(_focusDist.lock(), 0, c.focusDistance);
        put(_fStop.lock(), 0, c.fStop);
    }
    // the snapshot holds the whole transform: plain SRT, no pivot / parent
    _xf.order.lock()->setValue(0);
    for (int d = 0; d < 3; ++d) {
        _xf.pivot.lock()->setValue(0., ViewSpec::all(), d);
        _xf.pivotRotate.lock()->setValue(0., ViewSpec::all(), d);
        _xf.skew.lock()->setValue(0., ViewSpec::all(), d);
    }
    _xf.uniform.lock()->setValue(1.);
    _projection.lock()->setValue(0);
    if (range) {
        _liveRead.lock()->setValue(false);
    }
    endChanges();
    if ( !err.empty() && !havePrev ) {
        setPersistentMessage(eMessageTypeError, err);
    }
}

void
Solv3DCamera::buildScene(double t, Scene* scene)
{
    std::shared_ptr<Camera> c = std::make_shared<Camera>();
    c->projectionMode = _projection.lock()->getValueAtTime(t);
    c->focalLength = _focal.lock()->getValueAtTime(t);
    c->horizontalAperture = _hAperture.lock()->getValueAtTime(t);
    c->verticalAperture = _vAperture.lock()->getValueAtTime(t);
    c->nearClip = _near.lock()->getValueAtTime(t);
    c->farClip = _far.lock()->getValueAtTime(t);
    KnobDoublePtr wt = _winTranslate.lock(), ws = _winScale.lock();
    c->winTranslate[0] = wt->getValueAtTime(t, 0);
    c->winTranslate[1] = wt->getValueAtTime(t, 1);
    c->winScale[0] = ws->getValueAtTime(t, 0);
    c->winScale[1] = ws->getValueAtTime(t, 1);
    c->winRoll = _winRoll.lock()->getValueAtTime(t);
    c->focusDistance = _focusDist.lock()->getValueAtTime(t);
    c->fStop = _fStop.lock()->getValueAtTime(t);
    c->shutter = _shutter.lock()->getValueAtTime(t);
    c->shutterOffset = _shutterOffset.lock()->getValueAtTime(t);
    c->shutterCustom = _shutterCustom.lock()->getValueAtTime(t);
    c->iconScale = _disp.iconSize.lock()->getValueAtTime(t);
    c->iconWorldScale = _disp.worldScale.lock()->getValueAtTime(t);
    c->distortion = _distEnabled.lock()->getValueAtTime(t);
    c->distortK1 = _distK1.lock()->getValueAtTime(t);
    c->distortK2 = _distK2.lock()->getValueAtTime(t);
    c->distortCenter[0] = _distCenter.lock()->getValueAtTime(t, 0);
    c->distortCenter[1] = _distCenter.lock()->getValueAtTime(t, 1);
    Mat4 local = _xf.matrix(t);
    if ( _parentSync.lock()->getValueAtTime(t) ) {
        const int ro = _xf.rotOrder.lock()->getValueAtTime(t);
        local = Mat4::translate( getV3(_parentT, t) ) * rotationInOrder(getV3(_parentR, t), ro) * Mat4::scale( getV3(_parentS, t) ) * local;
    }
    if ( _liveRead.lock()->getValueAtTime(t) ) {
        Mat4 w;
        Camera fc;
        std::string err;
        if ( fileCamera(holdTime(_holdOn, _holdFrame, t), &w, &fc, &err) ) {
            local = w;
            c->projectionMode = fc.projectionMode;
            c->focalLength = fc.focalLength;
            c->horizontalAperture = fc.horizontalAperture;
            c->verticalAperture = fc.verticalAperture;
            c->horizontalApertureOffset = fc.horizontalApertureOffset;
            c->verticalApertureOffset = fc.verticalApertureOffset;
            c->nearClip = fc.nearClip;
            c->farClip = fc.farClip;
            c->focusDistance = fc.focusDistance;
            c->fStop = fc.fStop;
        }
    }
    const std::string pp = primPath();
    Prim& p = scene->define(pp, PrimType::Camera);
    p.camera = c;
    p.local = _look.apply( this, 1, t, axisParent(this, 0, t) * local );
    _disp.apply(&p, t);
    p.node = nodeName();
    _prim.apply(scene, t, pp);
}

bool
Solv3DCamera::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool mainThread)
{
    Solv3DNode::knobChanged(k, reason, view, time, mainThread);
    holdKnobChanged(this, k, reason, _holdOn, _holdFrame);
    if ( (k == _preset.lock().get()) && (reason != eValueChangedReasonTimeChanged) ) {
        const int i = _preset.lock()->getValue();
        if ( (i > 0) && (i < kCameraPresetCount) ) {
            const CameraPreset& p = kCameraPresets[i];
            _hAperture.lock()->setValue(p.width);
            _vAperture.lock()->setValue(p.height);
            if (p.focal > 0.) {
                _focal.lock()->setValue(p.focal);
            }
        }

        return true;
    }
    if ( ( k == _file.lock().get() ) || ( k == _importFile.lock().get() ) || ( k == _reload.lock().get() ) ||
         ( k == _useSceneScale.lock().get() ) ) {
        {
            std::lock_guard<std::mutex> l(_fcache->m);
            _fcache->key.clear();
        }
        refreshSourcePrims();

        return true;
    }
    if ( (k == _sourcePick.lock().get()) && (reason == eValueChangedReasonUserEdited) ) {
        const int i = _sourcePick.lock()->getValue();
        if (i > 0) {
            _sourcePrim.lock()->setValue( _sourcePick.lock()->getEntry(i).id );
        }

        return true;
    }
    if ( k == _snapFrame.lock().get() ) {
        snapshot(false);

        return true;
    }
    if ( k == _snapRange.lock().get() ) {
        snapshot(true);

        return true;
    }

    return false;
}

// ============================================================================ Axis
std::string
Solv3DAxis::getPluginDescription() const
{
    return "A transform without geometry (locator). Connect it to the axis input of a Camera, a light or another Axis: "
           "they follow it (parenting). Shown as three axes in the 3D viewer.";
}

void
Solv3DAxis::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "Axis");
    _prim.create(this, page, 0);
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page);
    _look.create(this, page, 1);
    _disp.create(this, 1, true, false);
}

void
Solv3DAxis::buildScene(double t, Scene* scene)
{
    const std::string pp = primPath();
    Prim& p = scene->define(pp, PrimType::Xform);
    p.local = _look.apply( this, 1, t, axisParent(this, 0, t) * _xf.matrix(t) );
    _disp.apply(&p, t);
    p.node = nodeName();
    p.axisSize = _disp.iconSize.lock()->getValueAtTime(t);
    _prim.apply(scene, t, pp);
}

// ============================================================================ VanishingCamera
static const char* kLineTypes[7] = { "parallel X", "parallel Y", "parallel Z", "on X axis", "on Y axis", "on Z axis", "off" };

std::string
Solv3DVanishingCamera::getPluginDescription() const
{
    return "Finds a camera from a still plate with lines. Ctrl+drag on the plate (or 'add line') draws a line; set its type: "
           "parallel to the X, Y or Z axis of the scene, or ON an axis (its arrow points to + and where the on-axis lines cross "
           "is the origin; a length on one of them sets the scale). Needs lines on two axes: known focal 3 lines, approximate "
           "focal 3, free focal 4 (two parallel on one axis). Y points up and X to the right automatically; flip Y / flip Z "
           "switch to the other orientations that fit the same lines. 'create' makes a Camera, linked or baked. "
           "The plate passes through unchanged.";
}

void
Solv3DVanishingCamera::initializeKnobs()
{
    KnobPagePtr vp = makePage(this, "VanishingCamera");
    _preset = makePresetChoice(this, vp);
    _filmBack = makeDouble(this, vp, "haperture", "film back width", 1, 36., 1., 70., "Horizontal aperture (mm) of the camera.");
    _filmBack.lock()->setEvaluateOnChange(false);
    const char* fm[4] = { "solve", "known", "approximate", "unknown lens" };
    _focalMode = makeChoice(this, vp, "focal_mode", "focal", std::vector<std::string>(fm, fm + 4), 3,
                            "unknown lens (default): solves the focal from the lines when there are enough (4+, two parallel on one "
                            "axis), else assumes a normal lens and lets it move widely. solve: from the lines only. known: locked to "
                            "'focal length'. approximate: stays near 'focal length' within 'tolerance'.", false);
    _focalMode.lock()->setEvaluateOnChange(false);
    _focal = makeDouble(this, vp, "focal_guess", "", 1, 35., 5., 200., "Focal length (mm) for known / approximate.");
    _focal.lock()->setAddNewLine(false);
    _focal.lock()->setEvaluateOnChange(false);
    _tolerance = makeDouble(this, vp, "focal_tolerance", "tolerance", 1, 10., 0.5, 50., "Approximate: how far (mm) the solve may move from the focal length.");
    _tolerance.lock()->setEvaluateOnChange(false);

    makeDivider(this, vp, "lines_divider");
    KnobButtonPtr add = AppManager::createKnob<KnobButton>( this, std::string("add line") );
    add->setName("add_line");
    add->setHintToolTip( std::string("Adds a line in the middle of the plate (or Ctrl+drag on the plate).") );
    add->setAddNewLine(false);
    vp->addKnob(add);
    _addLine = add;
    _drawMode = makeBool(this, vp, "draw_lines", "draw lines", false,
                         "On: click-drag on an empty part of the plate draws a new line (no Ctrl needed). Turn it off to "
                         "only move existing lines.", false);
    _drawMode.lock()->setEvaluateOnChange(false);
    KnobStringPtr hint = AppManager::createKnob<KnobString>( this, std::string("") );
    hint->setName("lines_hint");
    hint->setAsLabel();
    hint->setDefaultValue("Draw: 'draw lines' on, or Ctrl+drag. Red X, green Y, blue Z; arrows on on-axis lines.");
    hint->setIsPersistent(false);
    vp->addKnob(hint);
    for (int i = 0; i < kMaxLines; ++i) {
        const std::string n = std::to_string(i + 1);
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>( this, "line " + n + " points", 4 );
        k->setName("line" + n);
        k->setAnimationEnabled(false);
        k->setEvaluateOnChange(false);
        k->setSecretByDefault(true);
        vp->addKnob(k);
        _lines[i] = k;
        addOverlaySlaveParam(k);
        KnobBoolPtr on = AppManager::createKnob<KnobBool>( this, "line " + n + " on" );
        on->setName("line" + n + "_on");
        on->setEvaluateOnChange(false);
        on->setSecretByDefault(true);
        vp->addKnob(on);
        _lineOn[i] = on;
        KnobChoicePtr ty = makeChoice(this, vp, ("line" + n + "_type").c_str(), ("line " + n).c_str(),
                                      std::vector<std::string>(kLineTypes, kLineTypes + 7), i % 3,
                                      "parallel: the edge is parallel to that axis of the scene. on axis: the edge lies on it (arrow = +).", false);
        ty->setEvaluateOnChange(false);
        ty->setSecretByDefault(true);
        _lineType[i] = ty;
        addOverlaySlaveParam(ty);
        KnobButtonPtr sw = AppManager::createKnob<KnobButton>( this, std::string("<->") );
        sw->setName("line" + n + "_swap");
        sw->setHintToolTip( std::string("Swap the ends (arrow direction).") );
        sw->setAddNewLine(false);
        sw->setSecretByDefault(true);
        vp->addKnob(sw);
        _lineSwap[i] = sw;
        KnobDoublePtr len = AppManager::createKnob<KnobDouble>( this, std::string("length") );
        len->setName("line" + n + "_length");
        len->setDefaultValue(0.);
        len->setDisplayMinimum(0.);
        len->setDisplayMaximum(1000.);
        len->setAnimationEnabled(false);
        len->setEvaluateOnChange(false);
        len->setHintToolTip( std::string("Real length of this on-axis line in scene units (1 = 1 cm). Sets the scale. 0 = unknown.") );
        len->setSecretByDefault(true);
        len->setAddNewLine(false);
        vp->addKnob(len);
        _lineLen[i] = len;
        KnobButtonPtr del = AppManager::createKnob<KnobButton>( this, std::string("x") );
        del->setName("line" + n + "_delete");
        del->setHintToolTip( std::string("Delete the line.") );
        del->setSecretByDefault(true);
        vp->addKnob(del);
        _lineDel[i] = del;
    }

    makeDivider(this, vp, "origin_divider");
    _useOrigin = makeBool(this, vp, "use_origin", "origin point", false,
                          "Place the origin on this point of the plate (drag the cross). Off: where the on-axis lines cross, "
                          "else the start of the first line.", false);
    _useOrigin.lock()->setEvaluateOnChange(false);
    addOverlaySlaveParam( _useOrigin.lock() );
    KnobDoublePtr org = AppManager::createKnob<KnobDouble>( this, std::string(""), 2 );
    org->setName("origin");
    org->setAnimationEnabled(false);
    org->setEvaluateOnChange(false);
    vp->addKnob(org);
    _origin = org;
    addOverlaySlaveParam(org);
    _distance = makeDouble(this, vp, "distance", "distance", 1, 500., 1., 5000.,
                           "Distance from the camera to the origin when no line has a length (scene units, 1 = 1 cm).");
    _distance.lock()->setEvaluateOnChange(false);
    _flipY = makeBool(this, vp, "flip_y", "flip Y", false, "Upside down <-> upright (180 deg around the Z axis).", false);
    _flipZ = makeBool(this, vp, "flip_z", "flip Z", false, "Facing the scene <-> facing away (180 deg around the Y axis).");
    _flipY.lock()->setEvaluateOnChange(false);
    _flipZ.lock()->setEvaluateOnChange(false);
    _sceneScale = makeDouble(this, vp, "scene_scale", "scene scale", 1, 1., 0.01, 100.,
                             "Multiplies the solved camera distance (whole scene bigger / smaller). Applied after a line length.");
    _sceneScale.lock()->setEvaluateOnChange(false);
    KnobButtonPtr solve = AppManager::createKnob<KnobButton>( this, std::string("solve") );
    solve->setName("solve");
    solve->setHintToolTip( std::string("Compute focal length, rotation and position from the lines.") );
    vp->addKnob(solve);
    _solve = solve;
    KnobStringPtr st = AppManager::createKnob<KnobString>( this, std::string("status") );
    st->setName("status");
    st->setAsLabel();
    vp->addKnob(st);
    _status = st;

    KnobGroupPtr res = makeGroup(this, vp, "result", "Result", true);
    _rFocal = makeDouble(this, res, "focal", "focal length", 1, 35., 5., 200., "mm (solved)");
    _rVAperture = makeDouble(this, res, "vaperture", "vert aperture", 1, 24., 1., 70., "mm (film back width / plate aspect)");
    _rTranslate = makeDouble(this, res, "translate", "translate", 3, 0., -10., 10., "Position of the solved camera.");
    _rRotate = makeDouble(this, res, "rotate", "rotate", 3, 0., -180., 180., "Degrees, rotation order XYZ.");
    KnobDoublePtr rk[4] = { _rFocal.lock(), _rVAperture.lock(), _rTranslate.lock(), _rRotate.lock() };
    for (int i = 0; i < 4; ++i) {
        rk[i]->setEvaluateOnChange(false);
        rk[i]->setAnimationEnabled(false);
        rk[i]->setAllDimensionsEnabled(false);
    }

    makeDivider(this, vp, "preview_divider");
    _showTripod = makeBool(this, vp, "show_axes", "show axes", true,
                           "After a solve: draws the scene axes at the origin (+X red, +Y green, +Z blue) so the orientation can be checked.");
    _showTripod.lock()->setEvaluateOnChange(false);
    addOverlaySlaveParam( _showTripod.lock() );
    {
        const char* pl[4] = { "off", "ground (XZ)", "wall (XY)", "wall (ZY)" };
        _planeMode = makeChoice(this, vp, "preview_plane", "preview plane", std::vector<std::string>(pl, pl + 4), 0,
                                "Draws a grid plane through the solved camera to check the fit; 'create' also makes a Card for it.");
        _planeMode.lock()->setEvaluateOnChange(false);
        addOverlaySlaveParam( _planeMode.lock() );
        _planeTranslate = makeDouble(this, vp, "plane_translate", "plane translate", 3, 0., -500., 500., "Position of the preview plane (scene units).");
        _planeRotate = makeDouble(this, vp, "plane_rotate", "plane rotate", 1, 0., -180., 180., "Turns the plane around its normal (degrees).");
        _planeSize = makeDouble(this, vp, "plane_size", "plane size", 1, 200., 1., 2000., "Width of the preview plane (scene units).");
        KnobDoublePtr pk[3] = { _planeTranslate.lock(), _planeRotate.lock(), _planeSize.lock() };
        for (int i = 0; i < 3; ++i) {
            pk[i]->setEvaluateOnChange(false);
            pk[i]->setAnimationEnabled(false);
            addOverlaySlaveParam(pk[i]);
        }
        KnobButtonPtr us = AppManager::createKnob<KnobButton>( this, std::string("update solve") );
        us->setName("update_solve");
        us->setHintToolTip( std::string("Makes the preview plane the new ground / wall: the solved camera is moved so the plane sits at "
                                        "the origin, then the plane offsets go back to 0. A linked exported camera follows.") );
        vp->addKnob(us);
        _updateSolve = us;
    }
    KnobBoolPtr sv = AppManager::createKnob<KnobBool>( this, std::string("solved") );
    sv->setName("solved");
    sv->setDefaultValue(false);
    sv->setSecretByDefault(true);
    sv->setEvaluateOnChange(false);
    vp->addKnob(sv);
    _solved = sv;
    addOverlaySlaveParam(sv);

    makeDivider(this, vp, "export_divider");
    const char* em[2] = { "camera (linked)", "camera (baked)" };
    _exportMode = makeChoice(this, vp, "export_mode", "export", std::vector<std::string>(em, em + 2), 0,
                             "linked: the Camera follows this node (re-solving updates it). baked: a copy of the values.", false);
    _exportMode.lock()->setEvaluateOnChange(false);
    KnobButtonPtr ex = AppManager::createKnob<KnobButton>( this, std::string("create") );
    ex->setName("export_create");
    ex->setHintToolTip( std::string("Creates the Camera node next to this one.") );
    vp->addKnob(ex);
    _export = ex;
}

int
Solv3DVanishingCamera::activeLineCount() const
{
    int n = 0;
    for (int i = 0; i < kMaxLines; ++i) {
        if ( _lineOn[i].lock()->getValue() ) {
            ++n;
        }
    }

    return n;
}

void
Solv3DVanishingCamera::refreshLineRows()
{
    for (int i = 0; i < kMaxLines; ++i) {
        const bool on = _lineOn[i].lock()->getValue();
        _lineType[i].lock()->setSecret(!on);
        _lineSwap[i].lock()->setSecret(!on);
        _lineDel[i].lock()->setSecret(!on);
        const int ty = _lineType[i].lock()->getValue();
        _lineLen[i].lock()->setSecret( !on || (ty < 3) || (ty > 5) );
    }
}

void
Solv3DVanishingCamera::plateFormat(RectD* f)
{
    EffectInstancePtr in = getInput(0);
    if (in) {
        bool isProjectFormat = false;
        const double t = getApp() ? getApp()->getTimeLine()->currentFrame() : 0.;
        if ( (in->getRegionOfDefinition_public(in->getRenderHash(), t, RenderScale(), ViewIdx(0), f, &isProjectFormat) != eStatusFailed) &&
             (f->width() > 0) && (f->height() > 0) ) {
            return;
        }
    }
    projectFormat(f);
}

bool
Solv3DVanishingCamera::isIdentity(double time, const RenderScale &, const RectI &, ViewIdx view, double* inputTime, ViewIdx* inputView, int* inputNb)
{
    if ( !getInput(0) ) {
        return false;
    }
    *inputTime = time;
    *inputView = view;
    *inputNb = 0;

    return true;
}

StatusEnum
Solv3DVanishingCamera::getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod)
{
    EffectInstancePtr in = getInput(0);
    if (in) {
        bool isProjectFormat = false;

        return in->getRegionOfDefinition_public(in->getRenderHash(), time, scale, view, rod, &isProjectFormat);
    }

    return Solv3DNode::getRegionOfDefinition(hash, time, scale, view, rod);
}

void
Solv3DVanishingCamera::getRegionsOfInterest(double, const RenderScale &, const RectD &, const RectD & renderWindow, ViewIdx, RoIMap* ret)
{
    ret->clear();
    EffectInstancePtr in = getInput(0);
    if (in) {
        (*ret)[in] = renderWindow;
    }
}

void
Solv3DVanishingCamera::addLine(double x1, double y1, double x2, double y2)
{
    for (int i = 0; i < kMaxLines; ++i) {
        if ( _lineOn[i].lock()->getValue() ) {
            continue;
        }
        KnobDoublePtr k = _lines[i].lock();
        k->setValue(x1, ViewSpec::all(), 0);
        k->setValue(y1, ViewSpec::all(), 1);
        k->setValue(x2, ViewSpec::all(), 2);
        k->setValue(y2, ViewSpec::all(), 3);
        // cycle the default type through X, Z, Y so the first lines are usable at once
        const int order[3] = { 0, 2, 1 };
        _lineType[i].lock()->setValue( order[activeLineCount() % 3] );
        _lineLen[i].lock()->setValue(0.);
        _lineOn[i].lock()->setValue(true);
        _selLine = i;
        refreshLineRows();

        return;
    }
    _status.lock()->setValue("All 16 lines are used: delete one first.");
}

bool
Solv3DVanishingCamera::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec /*view*/, double /*time*/, bool /*mainThread*/)
{
    if ( k == _solve.lock().get() ) {
        solveFromLines();

        return true;
    }
    if ( (k == _flipY.lock().get()) || (k == _flipZ.lock().get()) ) {
        if (reason == eValueChangedReasonUserEdited) {
            solveFromLines();
        }

        return true;
    }
    if ( k == _addLine.lock().get() ) {
        RectD f;
        plateFormat(&f);
        addLine(f.x1 + f.width() * 0.35, f.y1 + f.height() * 0.5, f.x1 + f.width() * 0.65, f.y1 + f.height() * 0.5);

        return true;
    }
    if ( k == _updateSolve.lock().get() ) {
        rebaseOnPlane();

        return true;
    }
    if ( k == _export.lock().get() ) {
        exportCamera();
        if (_planeMode.lock()->getValue() > 0) {
            exportPlane();
        }

        return true;
    }
    if ( ( k == _sceneScale.lock().get() ) && (reason == eValueChangedReasonUserEdited) && _solved.lock()->getValue() ) {
        solveFromLines();

        return true;
    }
    if ( (k == _preset.lock().get()) && (reason != eValueChangedReasonTimeChanged) ) {
        const int i = _preset.lock()->getValue();
        if ( (i > 0) && (i < kCameraPresetCount) ) {
            _filmBack.lock()->setValue(kCameraPresets[i].width);
            if (kCameraPresets[i].focal > 0.) {
                _focal.lock()->setValue(kCameraPresets[i].focal);
                if (_focalMode.lock()->getValue() == 0) {
                    _focalMode.lock()->setValue(2); // phone lens known roughly: approximate
                }
            }
        }

        return true;
    }
    for (int i = 0; i < kMaxLines; ++i) {
        if ( k == _lineSwap[i].lock().get() ) {
            KnobDoublePtr l = _lines[i].lock();
            const double v[4] = { l->getValue(0), l->getValue(1), l->getValue(2), l->getValue(3) };
            l->setValue(v[2], ViewSpec::all(), 0);
            l->setValue(v[3], ViewSpec::all(), 1);
            l->setValue(v[0], ViewSpec::all(), 2);
            l->setValue(v[1], ViewSpec::all(), 3);

            return true;
        }
        if ( k == _lineDel[i].lock().get() ) {
            _lineOn[i].lock()->setValue(false);
            if (_selLine == i) {
                _selLine = -1;
            }
            refreshLineRows();

            return true;
        }
        if ( (k == _lineType[i].lock().get()) || (k == _lineOn[i].lock().get()) ) {
            refreshLineRows();

            return true;
        }
    }

    return false;
}

void
Solv3DVanishingCamera::solveFromLines()
{
    RectD f;
    plateFormat(&f);
    SolvAlign::Input in;
    for (int i = 0; i < kMaxLines; ++i) {
        if ( !_lineOn[i].lock()->getValue() ) {
            continue;
        }
        const int ty = _lineType[i].lock()->getValue();
        if (ty == 6) {
            continue; // off
        }
        KnobDoublePtr k = _lines[i].lock();
        SolvAlign::Line l;
        l.x1 = k->getValue(0); l.y1 = k->getValue(1); l.x2 = k->getValue(2); l.y2 = k->getValue(3);
        l.axis = ty % 3;
        l.onAxis = ty >= 3;
        l.length = l.onAxis ? _lineLen[i].lock()->getValue() : 0.;
        in.lines.push_back(l);
    }
    const double fb = std::max(0.01, _filmBack.lock()->getValue() );
    in.cx = (f.x1 + f.x2) * 0.5;
    in.cy = (f.y1 + f.y2) * 0.5;
    in.pxPerMM = f.width() / fb;
    in.focalMode = _focalMode.lock()->getValue();
    in.focalMM = _focal.lock()->getValue();
    in.tolMM = _tolerance.lock()->getValue();
    in.hasOrigin = _useOrigin.lock()->getValue();
    in.ox = _origin.lock()->getValue(0);
    in.oy = _origin.lock()->getValue(1);
    in.distance = _distance.lock()->getValue();
    in.flipY = _flipY.lock()->getValue();
    in.flipZ = _flipZ.lock()->getValue();
    SolvAlign::Output r;
    if (in.focalMode == 3) {
        // unknown lens: free focal when the lines allow it, else a normal lens (about 35 mm on full frame) with a wide range
        in.focalMode = 0;
        r = SolvAlign::solve(in);
        if (!r.ok) {
            in.focalMode = 2;
            in.focalMM = fb * 35. / 36.;
            in.tolMM = fb * 1.5;
            r = SolvAlign::solve(in);
        }
    } else {
        r = SolvAlign::solve(in);
    }
    if (!r.ok) {
        _status.lock()->setValue("Cannot solve: " + r.error);
        _solved.lock()->setValue(false);

        return;
    }
    {
        const double sc = std::max(1e-6, _sceneScale.lock()->getValue() );
        r.camPos = r.camPos * sc;
    }
    beginChanges();
    KnobDoublePtr t = _rTranslate.lock(), ro = _rRotate.lock();
    t->setValue(r.camPos.x, ViewSpec::all(), 0); t->setValue(r.camPos.y, ViewSpec::all(), 1); t->setValue(r.camPos.z, ViewSpec::all(), 2);
    ro->setValue(r.rotateXYZ.x, ViewSpec::all(), 0); ro->setValue(r.rotateXYZ.y, ViewSpec::all(), 1); ro->setValue(r.rotateXYZ.z, ViewSpec::all(), 2);
    _rFocal.lock()->setValue(r.focalMM);
    _rVAperture.lock()->setValue( fb * f.height() / std::max(1e-9, f.width()) );
    _solved.lock()->setValue(true);
    endChanges();
    const double toDeg = 180. / 3.14159265358979323846;
    std::stringstream ss;
    ss.precision(2);
    ss << std::fixed << "solved: focal " << r.focalMM << " mm, field of view " << 2. * std::atan( fb / (2. * r.focalMM) ) * toDeg
       << " deg, error " << r.rmsPx << " px" << (r.rmsPx > 3. ? " (high: check the lines and their types)" : "");
    _status.lock()->setValue( ss.str() );
}

void
Solv3DVanishingCamera::exportCamera()
{
    NodePtr thisNode = getNode();
    AppInstancePtr app = getApp();
    if (!thisNode || !app) {
        return;
    }
    CreateNodeArgs args( PLUGINID_SOLV3D_CAMERA, thisNode->getGroup() );
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    NodePtr cam = app->createNode(args);
    if (!cam) {
        return;
    }
    double pos[2], size[2];
    thisNode->getPosition(&pos[0], &pos[1]);
    thisNode->getSize(&size[0], &size[1]);
    cam->setPosition(pos[0] + size[0] * 1.6, pos[1]);
    const bool linked = _exportMode.lock()->getValue() == 0;
    // the solve uses rotation order XYZ and SRT
    KnobChoicePtr ro = std::dynamic_pointer_cast<KnobChoice>( cam->getKnobByName("rot_order") );
    if (ro) {
        ro->setValue(0);
    }
    KnobChoicePtr xo = std::dynamic_pointer_cast<KnobChoice>( cam->getKnobByName("xform_order") );
    if (xo) {
        xo->setValue(0);
    }
    struct Pair { const char* camKnob; KnobDoublePtr src; int dims; };
    const Pair pairs[5] = {
        { "translate", _rTranslate.lock(), 3 }, { "rotate", _rRotate.lock(), 3 }, { "focal", _rFocal.lock(), 1 },
        { "haperture", _filmBack.lock(), 1 }, { "vaperture", _rVAperture.lock(), 1 }
    };
    for (int i = 0; i < 5; ++i) {
        KnobDoublePtr dst = std::dynamic_pointer_cast<KnobDouble>( cam->getKnobByName(pairs[i].camKnob) );
        if ( !dst || !pairs[i].src ) {
            continue;
        }
        for (int d = 0; d < pairs[i].dims; ++d) {
            if (linked) {
                dst->slaveTo(d, pairs[i].src, d);
            } else {
                dst->setValue(pairs[i].src->getValue(d), ViewSpec::all(), d);
            }
        }
    }
}

bool
Solv3DVanishingCamera::solvedView(Mat4* viewProj, RectD* plate)
{
    if ( !_solved.lock()->getValue() ) {
        return false;
    }
    plateFormat(plate);
    KnobDoublePtr tr = _rTranslate.lock(), ro = _rRotate.lock();
    const Vec3 T( tr->getValue(0), tr->getValue(1), tr->getValue(2) );
    const Vec3 R( ro->getValue(0), ro->getValue(1), ro->getValue(2) );
    const Mat4 world = Mat4::translate(T) * rotationInOrder(R, 0);
    Camera c;
    c.focalLength = _rFocal.lock()->getValue();
    c.horizontalAperture = _filmBack.lock()->getValue();
    c.verticalAperture = _rVAperture.lock()->getValue();
    c.nearClip = 0.01;
    c.farClip = 1e7;
    *viewProj = c.projection( plate->width() / std::max(1e-9, plate->height()) ) * world.inverse();

    return true;
}

// plane prim matrix of the preview plane (Card orientation: 0 XY, 1 YZ, 2 ZX)
static Mat4
previewPlaneMatrix(int mode, const Vec3& t, double rotDeg)
{
    Vec3 r;
    if (mode == 1) {
        r.y = rotDeg;       // ground: around Y
    } else if (mode == 2) {
        r.z = rotDeg;       // XY wall: around Z
    } else {
        r.x = rotDeg;       // ZY wall: around X
    }

    return Mat4::translate(t) * Mat4::rotateXYZ(r);
}

void
Solv3DVanishingCamera::rebaseOnPlane()
{
    const int pm = _planeMode.lock()->getValue();
    if ( (pm <= 0) || !_solved.lock()->getValue() ) {
        _status.lock()->setValue("update solve: solve first and turn the preview plane on");

        return;
    }
    KnobDoublePtr tr = _rTranslate.lock(), ro = _rRotate.lock(), pt = _planeTranslate.lock();
    const Vec3 T( tr->getValue(0), tr->getValue(1), tr->getValue(2) );
    const Vec3 R( ro->getValue(0), ro->getValue(1), ro->getValue(2) );
    const Mat4 cam = Mat4::translate(T) * rotationInOrder(R, 0);
    const Mat4 M = previewPlaneMatrix( pm, Vec3( pt->getValue(0), pt->getValue(1), pt->getValue(2) ), _planeRotate.lock()->getValue() );
    Vec3 t2, r2, s2;
    decompose(M.inverse() * cam, 0, R, &t2, &r2, &s2);
    beginChanges();
    for (int d = 0; d < 3; ++d) {
        const double tv[3] = { t2.x, t2.y, t2.z }, rv[3] = { r2.x, r2.y, r2.z };
        tr->setValue(tv[d], ViewSpec::all(), d);
        ro->setValue(rv[d], ViewSpec::all(), d);
        pt->setValue(0., ViewSpec::all(), d);
    }
    _planeRotate.lock()->setValue(0.);
    endChanges();
    _status.lock()->setValue("solve updated: the preview plane is now at the origin");
}

void
Solv3DVanishingCamera::exportPlane()
{
    NodePtr thisNode = getNode();
    AppInstancePtr app = getApp();
    if (!thisNode || !app) {
        return;
    }
    CreateNodeArgs args( PLUGINID_SOLV3D_CARD, thisNode->getGroup() );
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    NodePtr card = app->createNode(args);
    if (!card) {
        return;
    }
    double pos[2], size[2];
    thisNode->getPosition(&pos[0], &pos[1]);
    thisNode->getSize(&size[0], &size[1]);
    card->setPosition(pos[0] + size[0] * 1.6, pos[1] + size[1] * 2.);
    const int mode = _planeMode.lock()->getValue();
    const int orient = (mode == 1) ? 2 : (mode == 2) ? 0 : 1;
    if ( KnobChoicePtr o = std::dynamic_pointer_cast<KnobChoice>( card->getKnobByName("orientation") ) ) {
        o->setValue(orient);
    }
    if ( KnobBoolPtr ia = std::dynamic_pointer_cast<KnobBool>( card->getKnobByName("image_aspect") ) ) {
        ia->setValue(false);
    }
    if ( KnobDoublePtr sz = std::dynamic_pointer_cast<KnobDouble>( card->getKnobByName("size") ) ) {
        sz->setValue( _planeSize.lock()->getValue() );
    }
    if ( KnobChoicePtr ro = std::dynamic_pointer_cast<KnobChoice>( card->getKnobByName("rot_order") ) ) {
        ro->setValue(0);
    }
    KnobDoublePtr pt = _planeTranslate.lock();
    if ( KnobDoublePtr t = std::dynamic_pointer_cast<KnobDouble>( card->getKnobByName("translate") ) ) {
        for (int d = 0; d < 3; ++d) {
            t->setValue(pt->getValue(d), ViewSpec::all(), d);
        }
    }
    if ( KnobDoublePtr r = std::dynamic_pointer_cast<KnobDouble>( card->getKnobByName("rotate") ) ) {
        const double a = _planeRotate.lock()->getValue();
        r->setValue( (mode == 3) ? a : 0., ViewSpec::all(), 0 );
        r->setValue( (mode == 1) ? a : 0., ViewSpec::all(), 1 );
        r->setValue( (mode == 2) ? a : 0., ViewSpec::all(), 2 );
    }
}

static const float kAxisCol[4][3] = { { 0.93f, 0.33f, 0.31f }, { 0.4f, 0.85f, 0.42f }, { 0.36f, 0.55f, 1.f }, { 0.6f, 0.6f, 0.6f } };

void
Solv3DVanishingCamera::drawOverlay(double /*time*/, const RenderScale & /*renderScale*/, ViewIdx /*view*/)
{
    double psx = 1., psy = 1.;
    OverlaySupport* ov = getCurrentViewportForOverlays();
    if (ov) {
        ov->getPixelScale(psx, psy);
    }
    GLProtectAttrib a(GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_POINT_BIT | GL_CURRENT_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_LINE_SMOOTH);
    glEnable(GL_POINT_SMOOTH);
    for (int i = 0; i < kMaxLines; ++i) {
        if ( !_lineOn[i].lock()->getValue() ) {
            continue;
        }
        const int ty = _lineType[i].lock()->getValue();
        const int axis = (ty == 6) ? 3 : ty % 3;
        const bool onAxis = (ty >= 3) && (ty <= 5);
        KnobDoublePtr k = _lines[i].lock();
        const float* c = kAxisCol[axis];
        const double x1 = k->getValue(0), y1 = k->getValue(1), x2 = k->getValue(2), y2 = k->getValue(3);
        const double dx = x2 - x1, dy = y2 - y1;
        // extended guide (dim) so the convergence is visible
        glLineWidth(1.f);
        glColor4f(c[0], c[1], c[2], 0.3f);
        glBegin(GL_LINES);
        glVertex2d(x1 - dx * 3., y1 - dy * 3.);
        glVertex2d(x2 + dx * 3., y2 + dy * 3.);
        glEnd();
        const bool sel = (i == _selLine);
        glLineWidth(onAxis ? 3.f : 2.f);
        glColor4f(c[0], c[1], c[2], 1.f);
        glBegin(GL_LINES);
        glVertex2d(x1, y1);
        glVertex2d(x2, y2);
        glEnd();
        if (onAxis) {
            // arrow head at the + end
            const double len = std::sqrt(dx * dx + dy * dy);
            if (len > 1e-9) {
                const double ux = dx / len, uy = dy / len, s = 12. * psx;
                glBegin(GL_TRIANGLES);
                glVertex2d(x2, y2);
                glVertex2d(x2 - ux * s - uy * s * 0.5, y2 - uy * s + ux * s * 0.5);
                glVertex2d(x2 - ux * s + uy * s * 0.5, y2 - uy * s - ux * s * 0.5);
                glEnd();
            }
        }
        glPointSize(sel ? 9.f : 7.f);
        glBegin(GL_POINTS);
        for (int e = 0; e < 2; ++e) {
            if ( (_drag == i * 2 + e) || sel ) {
                glColor4f(1.f, 0.82f, 0.34f, 1.f);
            } else {
                glColor4f(c[0], c[1], c[2], 1.f);
            }
            glVertex2d(e ? x2 : x1, e ? y2 : y1);
        }
        glEnd();
    }
    // solved camera checks: axes at the origin and the preview plane
    Mat4 VP;
    RectD plate;
    if ( solvedView(&VP, &plate) ) {
        auto proj = [&](const Vec3& w, double* x, double* y) -> bool {
            double c[4];
            for (int i = 0; i < 4; ++i) {
                c[i] = VP.m[i][0] * w.x + VP.m[i][1] * w.y + VP.m[i][2] * w.z + VP.m[i][3];
            }
            if (c[3] <= 1e-9) {
                return false;
            }
            *x = plate.x1 + (c[0] / c[3] * 0.5 + 0.5) * plate.width();
            *y = plate.y1 + (c[1] / c[3] * 0.5 + 0.5) * plate.height();

            return true;
        };
        const int pm = _planeMode.lock()->getValue();
        if (pm > 0) {
            KnobDoublePtr pt = _planeTranslate.lock();
            const Mat4 M = previewPlaneMatrix( pm, Vec3( pt->getValue(0), pt->getValue(1), pt->getValue(2) ), _planeRotate.lock()->getValue() );
            const double hs = _planeSize.lock()->getValue() * 0.5;
            const int N = 10;
            glLineWidth(1.f);
            for (int i = 0; i <= N; ++i) {
                const double u = -hs + 2. * hs * i / N;
                glColor4f(0.95f, 0.85f, 0.4f, (i == N / 2) ? 0.9f : 0.5f);
                for (int dir = 0; dir < 2; ++dir) {
                    glBegin(GL_LINE_STRIP);
                    for (int j = 0; j <= 20; ++j) {
                        const double v = -hs + 2. * hs * j / 20.;
                        const double a = dir ? v : u, b = dir ? u : v;
                        Vec3 lp = (pm == 1) ? Vec3(a, 0, b) : (pm == 2) ? Vec3(a, b, 0) : Vec3(0, b, a);
                        double x, y;
                        if ( proj(M.point(lp), &x, &y) ) {
                            glVertex2d(x, y);
                        }
                    }
                    glEnd();
                }
            }
        }
        if ( _showTripod.lock()->getValue() ) {
            KnobDoublePtr tr = _rTranslate.lock();
            const double dist = std::sqrt( tr->getValue(0) * tr->getValue(0) + tr->getValue(1) * tr->getValue(1) + tr->getValue(2) * tr->getValue(2) );
            const double L = std::max(1e-3, dist * 0.12);
            double ox, oy;
            if ( proj(Vec3(), &ox, &oy) ) {
                const char* names[3] = { "+X", "+Y", "+Z" };
                for (int ax = 0; ax < 3; ++ax) {
                    Vec3 e;
                    if (ax == 0) { e.x = L; } else if (ax == 1) { e.y = L; } else { e.z = L; }
                    double ex, ey, nx, ny;
                    if ( !proj(e, &ex, &ey) ) {
                        continue;
                    }
                    const float* c = kAxisCol[ax];
                    glLineWidth(3.f);
                    glColor4f(c[0], c[1], c[2], 1.f);
                    glBegin(GL_LINES);
                    glVertex2d(ox, oy);
                    glVertex2d(ex, ey);
                    glEnd();
                    // the - side, dim
                    if ( proj(e * -0.5, &nx, &ny) ) {
                        glLineWidth(1.5f);
                        glColor4f(c[0], c[1], c[2], 0.45f);
                        glBegin(GL_LINES);
                        glVertex2d(ox, oy);
                        glVertex2d(nx, ny);
                        glEnd();
                    }
                    if (ov) {
                        ov->renderText(ex + 6. * psx, ey + 6. * psy, names[ax], c[0], c[1], c[2]);
                        ov->renderText(nx + 6. * psx, ny + 6. * psy, std::string("-") + names[ax][1], c[0] * 0.6, c[1] * 0.6, c[2] * 0.6);
                    }
                }
                glPointSize(7.f);
                glColor4f(1.f, 0.82f, 0.34f, 1.f);
                glBegin(GL_POINTS);
                glVertex2d(ox, oy);
                glEnd();
            }
        }
    }
    if ( _useOrigin.lock()->getValue() ) {
        const double ox = _origin.lock()->getValue(0), oy = _origin.lock()->getValue(1), s = 10. * psx;
        glLineWidth(2.f);
        glColor4f(1.f, 0.82f, 0.34f, 1.f);
        glBegin(GL_LINES);
        glVertex2d(ox - s, oy); glVertex2d(ox + s, oy);
        glVertex2d(ox, oy - s); glVertex2d(ox, oy + s);
        glEnd();
    }
}

bool
Solv3DVanishingCamera::onOverlayPenDown(double, const RenderScale &, ViewIdx, const QPointF &, const QPointF & pos, double, double, PenType)
{
    double psx = 1., psy = 1.;
    OverlaySupport* ov = getCurrentViewportForOverlays();
    if (ov) {
        ov->getPixelScale(psx, psy);
    }
    const double tol = 10. * psx;
    _drag = -1;
    if ( _useOrigin.lock()->getValue() &&
         (std::hypot( pos.x() - _origin.lock()->getValue(0), pos.y() - _origin.lock()->getValue(1) ) < tol) ) {
        _drag = -2;

        return true;
    }
    double best = tol;
    for (int i = 0; i < kMaxLines; ++i) {
        if ( !_lineOn[i].lock()->getValue() ) {
            continue;
        }
        KnobDoublePtr k = _lines[i].lock();
        for (int e = 0; e < 2; ++e) {
            const double d = std::hypot( pos.x() - k->getValue(e * 2), pos.y() - k->getValue(e * 2 + 1) );
            if (d < best) {
                best = d;
                _drag = i * 2 + e;
            }
        }
    }
    if (_drag >= 0) {
        _selLine = _drag / 2;

        return true;
    }
    // draw mode, or Ctrl + drag on empty plate: new line
    if ( _drawMode.lock()->getValue() || _ctrl ) {
        addLine( pos.x(), pos.y(), pos.x(), pos.y() );
        if (_selLine >= 0) {
            _drag = _selLine * 2 + 1;
        }

        return true;
    }

    return false;
}

bool
Solv3DVanishingCamera::onOverlayPenMotion(double, const RenderScale &, ViewIdx, const QPointF &, const QPointF & pos, double, double)
{
    if (_drag == -2) {
        _origin.lock()->setValue(pos.x(), ViewSpec::all(), 0);
        _origin.lock()->setValue(pos.y(), ViewSpec::all(), 1);

        return true;
    }
    if (_drag < 0) {
        return false;
    }
    KnobDoublePtr k = _lines[_drag / 2].lock();
    const int e = _drag % 2;
    k->setValue(pos.x(), ViewSpec::all(), e * 2);
    k->setValue(pos.y(), ViewSpec::all(), e * 2 + 1);

    return true;
}

bool
Solv3DVanishingCamera::onOverlayPenUp(double, const RenderScale &, ViewIdx, const QPointF &, const QPointF &, double, double)
{
    if (_drag == -1) {
        return false;
    }
    _drag = -1;

    return true;
}

// ============================================================================ TransformGeo / Scene
void
Solv3DTransformGeo::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "TransformGeo");
    _xf.create(this, page);
}


void
Solv3DTransformGeo::buildScene(double t, Scene* scene)
{
    Scene in;
    inputScene(this, 0, t, &in);
    // one transform prim above the input (keeps the input paths, like a parent group)
    Scene r = in.reparented( primPath() );
    Prim* root = r.find( primPath() );
    if (root) {
        root->local = _xf.matrix(t);
        root->node = nodeName();
    }
    scene->merge(r);
}

void
Solv3DSceneNode::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "Scene");
    KnobStringPtr info = AppManager::createKnob<KnobString>( this, std::string("info") );
    info->setName("info");
    info->setAsLabel();
    info->setDefaultValue("Connect cards, geometry, cameras and lights; later inputs win on the same paths.");
    page->addKnob(info);
}

void
Solv3DSceneNode::buildScene(double t, Scene* scene)
{
    for (int i = 0; i < getNInputs(); ++i) {
        Scene s;
        if ( inputScene(this, i, t, &s) ) {
            scene->merge(s);
        }
    }
}

void
Solv3DSceneNode::refreshInputVisibility()
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    // connected inputs + the first free one stay visible
    int lastConnected = -1;
    for (int i = 0; i < getNInputs(); ++i) {
        if ( node->getInput(i) ) {
            lastConnected = i;
        }
    }
    bool freeShown = false;
    for (int i = 0; i < getNInputs(); ++i) {
        bool vis = true;
        if ( !node->getInput(i) ) {
            vis = !freeShown && (i > lastConnected || i == 0);
            if (vis) {
                freeShown = true;
            }
            // gaps below the last connected input stay hidden
        }
        try {
            if (node->isInputVisible(i) != vis) {
                node->setInputVisible(i, vis);
            }
        } catch (const std::exception&) {
        }
    }
}

void
Solv3DSceneNode::onInputChanged(int /*inputNo*/)
{
    refreshInputVisibility();
}

void
Solv3DSceneNode::onEffectCreated(bool /*mayCreateFileDialog*/, const CreateNodeArgs& /*args*/)
{
    refreshInputVisibility();
}

// ============================================================================ ReadGeo
namespace {
// splat files in memory, shared by all the nodes: the oldest ones go first
struct SplatStore
{
    struct Entry { std::string file; long long stamp; SplatsPtr splats; };
    std::mutex m, reading;
    std::vector<Entry> list;

    SplatsPtr find(const std::string& f, long long stamp)
    {
        std::lock_guard<std::mutex> l(m);
        for (size_t i = 0; i < list.size(); ++i) {
            if ( (list[i].file == f) && (list[i].stamp == stamp) ) {
                std::rotate(list.begin(), list.begin() + i, list.begin() + i + 1);

                return list[0].splats;
            }
        }

        return SplatsPtr();
    }

    SplatsPtr get(const std::string& f, std::string* error)
    {
        const long long stamp = fileStamp(f);
        if ( SplatsPtr s = find(f, stamp) ) {
            return s;
        }
        std::lock_guard<std::mutex> r(reading);     // the same file is not read twice
        if ( SplatsPtr s = find(f, stamp) ) {
            return s;
        }
        const SplatsPtr s = readSplats(f, error);
        if (s) {
            std::lock_guard<std::mutex> l(m);
            Entry e = { f, stamp, s };
            list.insert(list.begin(), e);
            size_t total = 0;
            for (size_t i = 0; i < list.size(); ++i) {
                total += list[i].splats->bytes();
                if ( i && (total > (size_t)3 << 30) ) {
                    list.resize(i);
                    break;
                }
            }
        }

        return s;
    }
};

SplatStore&
splatStore()
{
    static SplatStore s;

    return s;
}

// first and last number of the files of a sequence
bool
sequenceRange(const std::string& file, int* first, int* last)
{
    const std::string pat = sequencePattern(file);
    if ( pat.empty() ) {
        return false;
    }
    QFileInfo any( QString::fromUtf8( sequenceFile(pat, 0).c_str() ) );
    const QStringList names = any.dir().entryList(QDir::Files);
    bool found = false;
    for (const QString& n : names) {
        const std::string f = (any.path() + QLatin1Char('/') + n).toUtf8().constData();
        const std::string p = sequencePattern(f);
        if ( p.empty() ) {
            continue;
        }
        // the number of this file
        size_t e = f.find_last_of('.');
        e = f.find_last_of("0123456789", e == std::string::npos ? e : e - 1);
        size_t b = e;
        while ( (b > 0) && std::isdigit( (unsigned char)f[b - 1] ) ) { --b; }
        const int k = std::atoi( f.substr(b, e - b + 1).c_str() );
        if ( QFileInfo( QString::fromUtf8( sequenceFile(pat, k).c_str() ) ) != QFileInfo( QString::fromUtf8( f.c_str() ) ) ) {
            continue;
        }
        *first = found ? std::min(*first, k) : k;
        *last = found ? std::max(*last, k) : k;
        found = true;
    }

    return found;
}

// file of a frame; a missing one: the closest before it, then after it
std::string
frameFile(const std::string& file, double t)
{
    const std::string pat = sequencePattern(file);
    if ( pat.empty() ) {
        return file;
    }
    const int f = (int)std::floor(t + 1e-4);
    const auto there = [&](int k) { return QFileInfo( QString::fromUtf8( sequenceFile(pat, k).c_str() ) ).isFile(); };
    if ( there(f) ) {
        return sequenceFile(pat, f);
    }
    int a = 0, b = 0;
    if ( !sequenceRange(file, &a, &b) ) {
        return sequenceFile(pat, f);
    }
    if (f <= a) {
        return sequenceFile(pat, a);
    }
    for (int k = std::min(f, b); k >= a; --k) {
        if ( there(k) ) {
            return sequenceFile(pat, k);
        }
    }

    return sequenceFile(pat, b);
}

// glTF: the last files, read once for the picture, the status and the tree
bool
gltfScene(const std::string& file, const std::string& root, Scene* scene, std::string* error)
{
    struct Entry { std::string file; long long stamp; Scene scene; };
    static std::mutex m;
    static std::list<Entry> kept;
    const long long stamp = fileStamp(file);
    std::lock_guard<std::mutex> l(m);
    for (std::list<Entry>::iterator it = kept.begin(); it != kept.end(); ++it) {
        if ( (it->file == file) && (it->stamp == stamp) ) {
            kept.splice(kept.begin(), kept, it);
            break;
        }
    }
    if ( kept.empty() || (kept.front().file != file) || (kept.front().stamp != stamp) ) {
        Entry e;
        e.file = file;
        e.stamp = stamp;
        if ( !readGltfSplats(file, "", &e.scene, error) ) {
            return false;
        }
        kept.push_front(e);
        if (kept.size() > 2) {
            kept.pop_back();
        }
    }
    for (const auto& kv : kept.front().scene.prims()) {
        if (kv.second.mesh) {
            Prim& p = scene->define(root + kv.first, PrimType::Mesh);
            p.mesh = kv.second.mesh;
            p.local = kv.second.local;
        }
    }

    return true;
}

// .ply, .splat, .spz: one prim. upright: turns the usual y-down world of these files around
bool
readSplatScene(const std::string& file, const std::string& root, bool upright, Scene* scene, std::string* error)
{
    if ( isGltfName(file) ) {
        return gltfScene(file, root, scene, error);
    }
    std::shared_ptr<Mesh> m;
    Mat4 turn;
    if ( isSplatFile(file) ) {
        const SplatsPtr s = splatStore().get(file, error);
        if (!s) {
            return false;
        }
        m = makeSplatMesh(s);
        if (upright && s->yDown) {
            turn.m[1][1] = turn.m[2][2] = -1.;
        }
    } else {
        m = readPlyMesh(file, error);
        if (!m) {
            return false;
        }
    }
    Prim& p = scene->define(root + (m->splats ? "/splats" : "/mesh"), PrimType::Mesh);
    p.mesh = m;
    p.local = turn;

    return true;
}
} // anon

struct Solv3DReadGeo::Cache
{
    std::mutex m;
    std::string file;
    double time = -1e30;
    Scene scene;
    std::string error;
};

Solv3DReadGeo::Solv3DReadGeo(NodePtr n)
    : Solv3DNode(n)
    , _cache( std::make_shared<Cache>() )
{
}

std::string
Solv3DReadGeo::getPluginDescription() const
{
    return std::string("Reads geometry: OBJ (meshes with uv / normals), FBX (meshes, characters, geometry caches, cameras, lights, colour textures), Gaussian splats (.ply, .splat, .spz, .gltf, .glb, also numbered files), ") +
           ( alembicAvailable() ? "Alembic (.abc: animated meshes, xforms and cameras, read at the current frame)" : "Alembic (not in this build)" ) +
           ( usdAvailable() ? " and USD (.usd .usda .usdc .usdz: meshes, cameras, lights, animation, UsdPreviewSurface values, Gaussian splats; "
                              "converted to 1 unit = 1 cm, Y up)." : " and USD (bridge not installed)." ) +
           " The img input is used as the texture of all its meshes.";
}

void
Solv3DReadGeo::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "ReadGeo");
    KnobFilePtr f = AppManager::createKnob<KnobFile>( this, std::string("file") );
    f->setName("file");
    f->setHintToolTip( std::string(".obj, .fbx, .abc, .usd, .usda, .usdc, .usdz, or splats: .ply, .splat, .spz, .gltf, .glb") );
    f->setAnimationEnabled(false);
    page->addKnob(f);
    _file = f;
    KnobButtonPtr rl = AppManager::createKnob<KnobButton>( this, std::string("reload") );
    rl->setName("reload");
    rl->setHintToolTip( std::string("Reads the file again (after it changed on disk).") );
    page->addKnob(rl);
    _reload = rl;
    makeDivider(this, page, "file_divider");
    KnobIntPtr fr = AppManager::createKnob<KnobInt>( this, std::string("frame range"), 2 );
    fr->setName("frame_range");
    fr->setDefaultValue(1, 0);
    fr->setDefaultValue(100, 1);
    fr->setAnimationEnabled(false);
    fr->disableSlider();
    fr->setHintToolTip( std::string("Frames of the animation (filled from the file, after the time mapping). The timeline uses it.") );
    fr->setAddNewLine(false);
    page->addKnob(fr);
    _range = fr;
    KnobButtonPtr sr = AppManager::createKnob<KnobButton>( this, std::string("set project range") );
    sr->setName("set_project_range");
    sr->setHintToolTip( std::string("Sets the project frame range to this frame range.") );
    page->addKnob(sr);
    _setRange = sr;
    KnobIntPtr off = AppManager::createKnob<KnobInt>( this, std::string("time offset") );
    off->setName("frame_offset");
    off->setDefaultValue(0);
    off->setDisplayMinimum(-100);
    off->setDisplayMaximum(100);
    off->setHintToolTip( std::string("Frame of the file = frame * scale + offset.") );
    page->addKnob(off);
    _frameOffset = off;
    _timeScale = makeDouble(this, page, "time_scale", "time scale", 1, 1., 0., 4., "Frame of the file = frame * scale + offset (2 = twice as fast).");
    makeHoldKnobs(this, page, &_holdOn, &_holdFrame);
    {
        std::vector<std::string> u;
        u.push_back("convert");
        u.push_back("keep file units");
        _units = makeChoice(this, page, "units", "units", u, 0,
                            "USD and FBX files. convert: to 1 unit = 1 cm, Y up, from the units and up axis of the file. "
                            "keep file units: use the file values as they are.");
    }
    {
        KnobStringPtr tk = AppManager::createKnob<KnobString>( this, std::string("take") );
        tk->setName("take");
        tk->setAnimationEnabled(false);
        tk->setHintToolTip( std::string("FBX files with several animations: the one to play. Empty = the active one of the file.") );
        tk->setAddNewLine(false);
        page->addKnob(tk);
        _take = tk;
        _takePick = makeChoice(this, page, "take_pick", "", std::vector<std::string>(1, "takes in the file"), 0, "Animations found in the file.");
        _takePick.lock()->setIsPersistent(false);
        _takePick.lock()->setEvaluateOnChange(false);
    }
    KnobStringPtr info = AppManager::createKnob<KnobString>( this, std::string("status") );
    info->setName("status");
    info->setAsLabel();
    info->setIsPersistent(false);
    page->addKnob(info);
    _info = info;
    KnobGroupPtr sp = makeGroup(this, page, "splats_group", "Splats", true);
    _splatGroup = sp;
    _sequence = makeBool(this, sp, "sequence", "numbered files", false,
                         "One file per frame: the number in the file name follows the timeline (time offset and scale count too). "
                         "Turned on when the files next to it have numbers that follow each other.");
    _upright = makeBool(this, sp, "turn_upright", "turn upright", true,
                        "Splats in .ply and .splat files are usually upside down (Y down, like in the programs that train them): turns them "
                        "around. A set trained with the cameras of the CameraTracker (COLMAP export) lines up with it when this is on.");
    {
        std::vector<std::string> c;
        c.push_back("sRGB to linear");
        c.push_back("sRGB to ACEScg");
        c.push_back("as in the file");
        _splatColor = makeChoice(this, sp, "splat_colorspace", "colour", c, 0,
                                 "Splats are nearly always trained on sRGB pictures: the render is made linear. "
                                 "as in the file: for sets trained on linear pictures. Files that say they are linear are never changed.");
    }
    {
        std::vector<std::string> c;
        c.push_back("off");
        c.push_back("low");
        c.push_back("medium");
        c.push_back("full");
        _splatDegree = makeChoice(this, sp, "view_dependent", "shine", c, 3,
                                  "Colours that change with the direction they are seen from (reflections caught in the splats). "
                                  "Off: calmer when the camera leaves the places the pictures were taken from.");
    }
    _splatSize = makeDouble(this, sp, "splat_size", "splat size", 1, 1., 0., 2., "Size of every splat. Small: shows how the set is made.");
    _splatOpacity = makeDouble(this, sp, "splat_opacity", "opacity", 1, 1., 0., 1., "Strength of all the splats.");
    _splatShadow = makeDouble(this, sp, "splat_shadow", "shadows on them", 1, 0.5, 0., 1.,
                              "How dark the shadows of the other geometry get on the splats (a light with shadows on; receive shadow below "
                              "turns it off). They keep the light they were captured with everywhere else.");
    _splatCast = makeBool(this, sp, "splat_cast", "throw shadows", false,
                          "The splats throw shadows on the other geometry. Crop away a sky or walls around the scene first: they block every light.");
    _splatRelight = makeDouble(this, sp, "relight", "relight", 1, 0., 0., 1.,
                               "0 = the light they were captured with. 1 = their colours lit by the lights of the scene (add an AmbientLight or "
                               "HDRILight). The captured light and shadows stay in the colours, so it works best with soft ones.");
    _splatShape = makeDouble(this, sp, "relight_shape", "surface shape", 1, 0.5, 0., 1.,
                             "Relight: how much the direction of the surface counts. 0 = flat light. Lower it when the light looks grainy.");
    makeDivider(this, page, "geo_divider");
    KnobBoolPtr lit = AppManager::createKnob<KnobBool>( this, std::string("lit") );
    lit->setName("lit");
    lit->setDefaultValue(true);
    lit->setHintToolTip( std::string("Off: textures are shown as they are (no shading).") );
    page->addKnob(lit);
    _lit = lit;
    _geo.create(this, page);
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page);

    KnobPagePtr sg = makePage(this, "Scene Graph");
    KnobSceneGraphPtr g = AppManager::createKnob<KnobSceneGraph>( this, std::string("") );
    g->setName("scene_graph");
    g->setAnimationEnabled(false);
    g->setEvaluateOnChange(true);
    sg->addKnob(g);
    _graph = g;

    _geo.createDisplay(this);
}

double
Solv3DReadGeo::fileTime(double t) const
{
    return t * _timeScale.lock()->getValueAtTime(t) + _frameOffset.lock()->getValueAtTime(t);
}

std::string
Solv3DReadGeo::fileAt(double ft) const
{
    const std::string f = _file.lock()->getValue();

    return _sequence.lock()->getValue() ? frameFile(f, ft) : f;
}

void
Solv3DReadGeo::refreshSplatKnobs()
{
    KnobGroupPtr g = _splatGroup.lock();
    if (g) {
        const std::string f = _file.lock()->getValue();
        g->setSecret( !isSplatName(f) && (f.find(".usd") == std::string::npos) );
    }
    // takes: only when there is a choice
    std::vector<std::string> takes;
    const std::string file = _file.lock()->getValue();
    if ( isFbxName(file) ) {
        FbxInfo in;
        std::string err;
        if ( fbxInfo(file, "", &in, &err) ) {
            takes = in.takes;
        }
    }
    const bool some = (takes.size() > 1) || !_take.lock()->getValue().empty();
    _take.lock()->setSecret(!some);
    _takePick.lock()->setSecret(!some);
    std::vector<ChoiceOption> o( 1, ChoiceOption("takes in the file", "takes in the file", "") );
    for (const std::string& t : takes) {
        o.push_back( ChoiceOption(t, t, "") );
    }
    _takePick.lock()->populateChoices(o);
}

std::string
Solv3DReadGeo::edits() const
{
    KnobSceneGraphPtr g = _graph.lock();

    return g ? g->getValue() : std::string();
}

void
Solv3DReadGeo::refreshTree()
{
    KnobSceneGraphPtr g = _graph.lock();
    if (!g) {
        return;
    }
    const std::string file = _file.lock()->getValue();
    std::string tree, err;
    if ( !file.empty() && (file.find(".usd") != std::string::npos) ) {
        if ( !usdSceneTree(file, edits(), &tree, &err) ) {
            tree.clear();
        }
    } else if ( !file.empty() ) {
        // other formats: the prims as read
        Scene sc;
        const double t = getApp()->getTimeLine()->currentFrame();
        std::string lower = file;
        std::transform( lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
        const bool ok = isSplatName(lower) ? readSplatScene(fileAt( fileTime(t) ), "", true, &sc, &err) :
                        (lower.find(".abc") != std::string::npos) ?
                        readAlembic(file, t / std::max( 1., getApp()->getProjectFrameRate() ), "", &sc, &err) :
                        isFbxName(file) ? readFbx(file, fileTime(t), _take.lock()->getValue(), "", &sc, &err) :
                        readObj(file, "", &sc, &err);
        if (ok) {
            for (const auto& kv : sc.prims()) {
                const char* ty = kv.second.mesh ? (kv.second.mesh->splats ? "Splats" : "Mesh") : kv.second.camera ? "Camera" : kv.second.light ? "Light" : "Xform";
                tree += kv.first + "\t" + ty + "\t\t\tl\n";
            }
        }
    }
    g->setTree(tree, err);
}

bool
Solv3DReadGeo::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool mainThread)
{
    holdKnobChanged(this, k, reason, _holdOn, _holdFrame);
    Solv3DNode::knobChanged(k, reason, view, time, mainThread);
    if ( ( k == _file.lock().get() ) || ( k == _units.lock().get() ) || ( k == _reload.lock().get() ) ||
         ( k == _graph.lock().get() ) || ( k == _sequence.lock().get() ) || ( k == _upright.lock().get() ) || ( k == _take.lock().get() ) ) {
        {
            std::lock_guard<std::mutex> l(_cache->m);
            _cache->file.clear();
        }
        if ( ( k == _sequence.lock().get() ) || ( k == _take.lock().get() ) ) {
            double a, b;
            if ( (reason == eValueChangedReasonUserEdited) && fileRange(&a, &b) ) {
                _range.lock()->setValue( (int)std::floor(a), ViewSpec::all(), 0 );
                _range.lock()->setValue( (int)std::ceil(b), ViewSpec::all(), 1 );
            }
        }
        if ( k == _file.lock().get() ) {
            if ( (reason == eValueChangedReasonUserEdited) && !_take.lock()->getValue().empty() ) {
                _take.lock()->setValue( std::string() );
            }
            refreshSplatKnobs();
            if (reason == eValueChangedReasonUserEdited) {
                // numbers that follow each other: a sequence
                const std::string f = _file.lock()->getValue();
                int s0 = 0, s1 = 0;
                bool seq = isSplatName(f) && sequenceRange(f, &s0, &s1) && (s1 > s0);
                if (seq) {
                    const std::string p = sequencePattern(f);
                    seq = QFileInfo( QString::fromUtf8( sequenceFile(p, s0 + 1).c_str() ) ).isFile();
                }
                _sequence.lock()->setValue(seq);
            }
            double a, b;
            if ( fileRange(&a, &b) ) {
                _range.lock()->setValue( (int)std::floor(a), ViewSpec::all(), 0 );
                _range.lock()->setValue( (int)std::ceil(b), ViewSpec::all(), 1 );
            }
        }
        refreshTree();
        refreshStatus();

        return true;
    }
    if ( k == _takePick.lock().get() ) {
        const int i = _takePick.lock()->getValue();
        if ( (reason == eValueChangedReasonUserEdited) && (i > 0) ) {
            _take.lock()->setValue( _takePick.lock()->getEntry(i).id );
        }

        return true;
    }
    if ( ( k == _frameOffset.lock().get() ) || ( k == _timeScale.lock().get() ) ) {
        double a, b;
        if ( (reason == eValueChangedReasonUserEdited) && fileRange(&a, &b) ) {
            _range.lock()->setValue( (int)std::floor(a), ViewSpec::all(), 0 );
            _range.lock()->setValue( (int)std::ceil(b), ViewSpec::all(), 1 );
        }

        return true;
    }
    if ( k == _setRange.lock().get() ) {
        KnobIntPtr r = _range.lock();
        if ( r->getValue(1) >= r->getValue(0) ) {
            getApp()->getProject()->solvfxSetFrameRange( r->getValue(0), r->getValue(1) );
        }

        return true;
    }

    return false;
}

void
Solv3DReadGeo::onKnobsLoaded()
{
    refreshSplatKnobs();
    refreshTree();
    refreshStatus();
    refreshMatrices();
}

bool
Solv3DReadGeo::fileRange(double* first, double* last)
{
    const std::string file = _file.lock()->getValue();
    if ( file.empty() ) {
        return false;
    }
    std::string lower = file;
    std::transform( lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
    double s0 = 0, s1 = 0, fps = 24;
    bool ok = false;
    if ( isSplatName(lower) ) {
        int a = 0, b = 0;
        ok = _sequence.lock()->getValue() && sequenceRange(file, &a, &b);
        s0 = a;
        s1 = b;
    } else if ( lower.find(".usd") != std::string::npos ) {
        ok = usdTimeRange(file, &s0, &s1, &fps);
    } else if ( isFbxName(file) ) {
        FbxInfo in;
        std::string err;
        ok = fbxInfo(file, _take.lock()->getValue(), &in, &err) && in.animated;
        s0 = in.first;
        s1 = in.last;
    } else if ( (lower.size() > 4) && (lower.compare(lower.size() - 4, 4, ".abc") == 0) ) {
        ok = alembicTimeRange(file, &s0, &s1);
        const double pf = std::max( 1., getApp()->getProjectFrameRate() );
        s0 *= pf; s1 *= pf;
    }
    if ( !ok || (s1 <= s0) ) {
        return false;
    }
    // file frame = frame * scale + offset
    const double off = _frameOffset.lock()->getValue();
    const double sc = std::max(1e-6, _timeScale.lock()->getValue() );
    *first = (s0 - off) / sc;
    *last = (s1 - off) / sc;

    return true;
}

void
Solv3DReadGeo::getFrameRange(double* first, double* last)
{
    KnobIntPtr r = _range.lock();
    if ( r && ( r->getValue(1) > r->getValue(0) ) && !_file.lock()->getValue().empty() ) {
        *first = r->getValue(0);
        *last = r->getValue(1);

        return;
    }
    if ( !fileRange(first, last) ) {
        EffectInstance::getFrameRange(first, last);
    }
}

void
Solv3DReadGeo::refreshStatus()
{
    KnobStringPtr info = _info.lock();
    const std::string file = _file.lock()->getValue();
    if ( !info ) {
        return;
    }
    if ( file.empty() ) {
        info->setValue("");
        clearPersistentMessage(false);

        return;
    }
    Scene sc;
    std::string err;
    std::string lower = file;
    std::transform( lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
    const bool isUsd = lower.find(".usd") != std::string::npos;
    const bool isAbc = (lower.size() > 4) && (lower.compare(lower.size() - 4, 4, ".abc") == 0);
    const double t = getApp()->getTimeLine()->currentFrame();
    bool ok;
    if (isUsd) {
        ok = readUsd(file, t * _timeScale.lock()->getValue() + _frameOffset.lock()->getValue(), "", &sc, &err,
                     _units.lock()->getValue() == 1, edits() );
    } else if ( isSplatName(lower) ) {
        ok = readSplatScene(fileAt( fileTime(t) ), "", true, &sc, &err);
    } else if (isAbc) {
        ok = readAlembic(file, t / std::max( 1., getApp()->getProjectFrameRate() ), "", &sc, &err);
    } else if ( isFbxName(file) ) {
        ok = readFbx(file, fileTime(t), _take.lock()->getValue(), "", &sc, &err, _units.lock()->getValue() == 1);
    } else {
        ok = readObj(file, "", &sc, &err);
    }
    if (!ok) {
        if ( err.empty() ) {
            err = "cannot read " + file;
        }
        info->setValue("error: " + err);
        setPersistentMessage(eMessageTypeError, err);

        return;
    }
    clearPersistentMessage(false);
    int meshes = 0, cams = 0, lights = 0;
    for (const auto& kv : sc.prims()) {
        meshes += kv.second.mesh ? 1 : 0;
        cams += kv.second.camera ? 1 : 0;
        lights += kv.second.light ? 1 : 0;
    }
    size_t splats = 0, splatBytes = 0;
    for (const auto& kv : sc.prims()) {
        if (kv.second.mesh && kv.second.mesh->splats) {
            splats += kv.second.mesh->splats->count;
            splatBytes += kv.second.mesh->splats->bytes();
            --meshes;
        }
    }
    std::string s = std::to_string(meshes) + " meshes, " + std::to_string(cams) + " cameras, " + std::to_string(lights) + " lights";
    double a, b;
    if ( fileRange(&a, &b) ) {
        s += ", frames " + std::to_string( (int)std::floor(a) ) + "-" + std::to_string( (int)std::ceil(b) );
    }
    if (isUsd) {
        double mpu = 0.01;
        bool zUp = false;
        std::string e2;
        if ( usdStageUnits(file, &mpu, &zUp, &e2) ) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), ", %g m/unit, %s up", mpu, zUp ? "Z" : "Y");
            s += buf;
        }
    }
    if ( isFbxName(file) ) {
        FbxInfo in;
        std::string e2;
        if ( fbxInfo(file, _take.lock()->getValue(), &in, &e2) ) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), ", %g fps, %g m/unit, %c up", in.fps, in.metersPerUnit, in.up);
            s += buf;
            if ( !in.notes.empty() ) {
                s += " | " + in.notes;
            }
        }
    }
    std::string d = isUsd ? usdDiagnostics(file) : std::string();
    if ( !d.empty() ) {
        setPersistentMessage(eMessageTypeWarning, d);
        s += " | " + d.substr(0, d.find('\n'));
    } else if (splats) {
        s = std::to_string(splats) + " splats, " + std::to_string( (splatBytes + (1 << 19)) >> 20 ) + " MB in memory";
        if ( fileRange(&a, &b) ) {
            s += ", frames " + std::to_string( (int)std::floor(a) ) + "-" + std::to_string( (int)std::ceil(b) );
        }
    } else if (meshes + cams + lights == 0) {
        s += " (nothing found: check payloads / references next to the file)";
    }
    info->setValue(s);
}

void
Solv3DReadGeo::buildScene(double t, Scene* scene)
{
    const std::string file = _file.lock()->getValue();
    if ( file.empty() ) {
        return;
    }
    std::string lower = file;
    std::transform( lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
    const bool isAbc = lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".abc") == 0;
    const bool isUsd = (lower.find(".usd") != std::string::npos) && (lower.rfind(".usd") >= lower.size() - 5);
    const double ht = holdTime(_holdOn, _holdFrame, t);
    const double ft = fileTime(ht);
    const bool isSplat = isSplatName(lower), isFbx = isFbxName(file);
    const std::string ed = edits();
    const std::string from = isSplat ? fileAt(ft) : file;       // the file of this frame
    Scene loaded;
    {
        std::lock_guard<std::mutex> l(_cache->m);
        if ( (_cache->file != from) || ( (isAbc || isUsd || isFbx) && (_cache->time != ft) ) ) {
            _cache->scene = Scene();
            _cache->error.clear();
            bool ok;
            if (isSplat) {
                ok = readSplatScene(from, "/geo", _upright.lock()->getValue(), &_cache->scene, &_cache->error);
            } else if (isUsd) {
                ok = readUsd(file, ft, "/geo", &_cache->scene, &_cache->error, _units.lock()->getValue() == 1, ed);
            } else if (isAbc) {
                const double fps = std::max( 1., getApp()->getProjectFrameRate() );
                ok = readAlembic(file, ft / fps, "/geo", &_cache->scene, &_cache->error);
            } else if (isFbx) {
                ok = readFbx(file, ft, _take.lock()->getValue(), "/geo", &_cache->scene, &_cache->error, _units.lock()->getValue() == 1);
            } else {
                ok = readObj(file, "/geo", &_cache->scene, &_cache->error);
            }
            if (!ok && _cache->error.empty()) {
                _cache->error = "cannot read " + file;
            }
            _cache->file = from;
            _cache->time = ft;
        }
        loaded = _cache->scene;
    }
    EffectInstancePtr img = getInput(0);
    const bool lit = _lit.lock()->getValueAtTime(t);
    for (auto& kv : loaded.prims()) {
        if (kv.second.mesh) {
            std::shared_ptr<Mesh> m = std::make_shared<Mesh>(*kv.second.mesh); // keep the cache intact
            m->material.emission = lit ? 0. : 1.;
            if (m->splats) {
                m->splatSpace = m->splats->linear ? 2 : _splatColor.lock()->getValueAtTime(t);
                m->splatDegree = _splatDegree.lock()->getValueAtTime(t);
                m->splatSize = std::max( 0., _splatSize.lock()->getValueAtTime(t) );
                m->material.opacity = std::max( 0., std::min( 1., _splatOpacity.lock()->getValueAtTime(t) ) );
                m->splatShadow = _splatShadow.lock()->getValueAtTime(t);
                m->splatRelight = _splatRelight.lock()->getValueAtTime(t);
                m->splatShape = _splatShape.lock()->getValueAtTime(t);
                m->splatCast = _splatCast.lock()->getValueAtTime(t);
            } else if (img) {
                m->texture = texRef(img);
            } else if ( !m->textureFile.empty() ) {
                // texture of the file's material
                std::string terr;
                std::shared_ptr<TexImage> ti = loadTextureFile(m->textureFile, &terr);
                if (ti) {
                    std::shared_ptr<Solv3DTexRef> r = std::make_shared<Solv3DTexRef>();
                    r->image = ti;
                    m->texture = r;
                }
            }
            kv.second.mesh = m;
        }
    }
    Scene r = loaded.reparented( primPath() );
    Prim* root = r.find( primPath() );
    if (root) {
        root->local = _xf.matrix(t);
    }
    _geo.apply( &r, t, nodeName(), primPath() );
    scene->merge(r);
}

// ============================================================================ WriteGeo
std::string
Solv3DWriteGeo::getPluginDescription() const
{
    return "Writes the 3D input to a file: .usd / .usdc (binary USD), .usda (text USD), .usdz (packed USD) or .abc (Alembic, "
           "current frame). USD files can hold the animation of a frame range (meshes, cameras, lights, transforms, "
           "UsdPreviewSurface values), 1 unit = 1 cm, Y up. Gaussian splats: .ply, .splat or .spz, all the sets of the scene "
           "moved, scaled and put together in one file (numbered files for a frame range); USD keeps them as separate prims. Press 'write'.";
}

void
Solv3DWriteGeo::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "WriteGeo");
    KnobOutputFilePtr f = AppManager::createKnob<KnobOutputFile>( this, std::string("file") );
    f->setName("file");
    f->setHintToolTip( std::string(".usd, .usdc, .usda, .usdz, .abc, or splats: .ply (everything), .splat (no shine), .spz (small)") );
    f->setAnimationEnabled(false);
    page->addKnob(f);
    _file = f;
    const char* rg[3] = { "current frame", "project range", "custom" };
    _range = makeChoice(this, page, "frame_range", "frame range", std::vector<std::string>(rg, rg + 3), 0,
                        "USD: the frames written as animation. Splats: one numbered file per frame. Alembic always writes the current frame.");
    KnobIntPtr fi = AppManager::createKnob<KnobInt>( this, std::string("first") );
    fi->setName("first_frame");
    fi->setHintToolTip( std::string("First frame to write (custom range).") );
    fi->setDefaultValue(1);
    fi->disableSlider();
    fi->setAddNewLine(false);
    page->addKnob(fi);
    _first = fi;
    KnobIntPtr la = AppManager::createKnob<KnobInt>( this, std::string("last") );
    la->setName("last_frame");
    la->setHintToolTip( std::string("Last frame to write (custom range).") );
    la->setDefaultValue(100);
    la->disableSlider();
    page->addKnob(la);
    _last = la;
    KnobButtonPtr w = AppManager::createKnob<KnobButton>( this, std::string("write") );
    w->setName("write");
    w->setHintToolTip( std::string("Writes the file now. A file with this name is replaced.") );
    page->addKnob(w);
    _write = w;
}

void
Solv3DWriteGeo::buildScene(double t, Scene* scene)
{
    inputScene(this, 0, t, scene);
}

bool
Solv3DWriteGeo::knobChanged(KnobI* k, ValueChangedReasonEnum, ViewSpec, double time, bool)
{
    if ( k != _write.lock().get() ) {
        return false;
    }
    std::string file = _file.lock()->getValue();
    if ( file.empty() ) {
        setPersistentMessage(eMessageTypeError, "Set the output file first (.usd, .usdc, .usda, .usdz, .abc, .ply, .splat or .spz).");

        return true;
    }
    std::string lower = file;
    std::transform( lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
    auto ends = [&](const char* e) {
        const size_t n = std::strlen(e);

        return (lower.size() > n) && (lower.compare(lower.size() - n, n, e) == 0);
    };
    std::string err;
    bool ok, splats = false;
    // these files have no splats: their boxes must not become points
    const auto noSplats = [&splats](Scene* sc) {
        for (auto& kv : sc->prims()) {
            if (kv.second.mesh && kv.second.mesh->splats) {
                kv.second.mesh.reset();
                kv.second.type = PrimType::Xform;
                splats = true;
            }
        }
    };
    double first = time, last = time;
    const int rg = _range.lock()->getValue();
    if (rg == 1) {
        getApp()->getProject()->getFrameRange(&first, &last);
    } else if (rg == 2) {
        first = _first.lock()->getValue();
        last = std::max(first, (double)_last.lock()->getValue() );
    }
    if ( isGltfName(lower) ) {
        ok = false;
        err = "glTF files are only read. Use .ply, .splat, .spz or USD for splats.";
    } else if ( canWriteSplats(lower) ) {
        std::string pat = sequencePattern(file);
        if ( pat.empty() && (last > first) ) {
            const size_t dot = file.find_last_of('.');
            pat = file.substr(0, dot) + "_%04d" + file.substr(dot);
        }
        ok = true;
        for (double f = first; ok && f <= last + 1e-9; f += 1.) {
            Scene s;
            buildScene(f, &s);
            std::vector<SplatPart> parts;
            for (const auto& kv : s.prims()) {
                if (!kv.second.mesh || !kv.second.mesh->splats) {
                    continue;
                }
                bool seen = true;
                for (std::string q = kv.first; !q.empty() && (q != "/"); q = parentPath(q)) {
                    const Prim* p = s.find(q);
                    seen = seen && ( !p || p->visible );
                }
                if (seen) {
                    SplatPart p;
                    p.splats = kv.second.mesh->splats;
                    p.world = s.worldMatrix(kv.first);
                    p.size = kv.second.mesh->splatSize;
                    p.opacity = kv.second.mesh->material.opacity;
                    p.degree = kv.second.mesh->splatDegree;
                    parts.push_back(p);
                }
            }
            if ( parts.empty() ) {
                ok = false;
                err = "There are no splats in the scene. Use .usd or .abc for other geometry.";
            } else {
                ok = writeSplats( last > first ? sequenceFile(pat, (int)f) : file, *joinSplats(parts), &err );
            }
        }
    } else if ( ends(".abc") ) {
        Scene s;
        buildScene(time, &s);
        noSplats(&s);
        ok = writeAlembic(file, s, &err);
    } else if ( ends(".usda") && !usdAvailable() ) {
        // built-in text writer (current frame) when the bridge is not installed
        Scene s;
        buildScene(time, &s);
        noSplats(&s);
        std::ofstream o( file.c_str() );
        o << s.toUsda(0.01); // 1 unit = 1 cm
        ok = (bool)o;
        if (!ok) {
            err = "cannot write " + file;
        }
    } else {
        std::vector<Scene> scenes;
        for (double f = first; f <= last + 1e-9; f += 1.) {
            scenes.push_back( Scene() );
            buildScene(f, &scenes.back() );
            if ( !usdHasSplats() ) {
                noSplats( &scenes.back() );
            }
        }
        std::vector<std::pair<double, const Scene*> > frames;
        double f = first;
        for (const Scene& sc : scenes) {
            frames.push_back( std::make_pair(f, &sc) );
            f += 1.;
        }
        ok = writeUsd( file, frames, std::max( 1., getApp()->getProjectFrameRate() ), &err );
    }
    if (ok) {
        clearPersistentMessage(false);
        if (splats) {
            setPersistentMessage(eMessageTypeWarning, "WriteGeo: splats are not written in this kind of file, only the rest of the scene (use .ply, .splat or .spz for them)");
        }
    } else {
        setPersistentMessage(eMessageTypeError, err);
    }

    return true;
}

// ============================================================================ Project3D
std::string
Solv3DProject3D::getPluginDescription() const
{
    return "Projects the img input through the camera onto the geometry (camera projection). Several Project3D can be "
           "stacked: later ones go over earlier ones. 'frame hold' freezes the projection camera at one frame.";
}

void
Solv3DProject3D::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "Project3D");
    const char* po[3] = { "both", "front", "back" };
    _projectOn = makeChoice(this, page, "project_on", "project on", std::vector<std::string>(po, po + 3), 0,
                            "Which faces get the image, as seen from the projection camera: both, only the faces turned towards it, or only the ones turned away.");
    const char* oc[2] = { "none", "self" };
    _occlusion = makeChoice(this, page, "occlusion_mode", "occlusion mode", std::vector<std::string>(oc, oc + 2), 0,
                            "self: surfaces hidden from the projection camera by other geometry get nothing (no projection through objects).");
    KnobBoolPtr crop = AppManager::createKnob<KnobBool>( this, std::string("crop") );
    crop->setName("crop");
    crop->setDefaultValue(true);
    crop->setHintToolTip( std::string("Outside the camera frame the projection is transparent.") );
    page->addKnob(crop);
    _crop = crop;
    KnobBoolPtr uh = AppManager::createKnob<KnobBool>( this, std::string("frame hold") );
    uh->setName("use_frame_hold");
    uh->setHintToolTip( std::string("The projection camera stands still at the frame next to it: for a painting made on one frame.") );
    uh->setDefaultValue(false);
    uh->setAddNewLine(false);
    page->addKnob(uh);
    _useHold = uh;
    KnobIntPtr fh = AppManager::createKnob<KnobInt>( this, std::string("") );
    fh->setName("frame_hold");
    fh->setHintToolTip( std::string("Frame of the projection camera (frame hold).") );
    fh->setDefaultValue(1001);
    fh->disableSlider();
    page->addKnob(fh);
    _frameHold = fh;
}

void
Solv3DProject3D::buildScene(double t, Scene* scene)
{
    inputScene(this, 0, t, scene);
    EffectInstancePtr img = getInput(2);
    if (!img) {
        return;
    }
    const double ct = _useHold.lock()->getValueAtTime(t) ? (double)_frameHold.lock()->getValueAtTime(t) : t;
    Scene cs;
    if ( !inputScene(this, 1, ct, &cs) ) {
        return;
    }
    const std::string camPath = cs.firstCamera();
    const Prim* cp = cs.find(camPath);
    if ( !cp || !cp->camera ) {
        return;
    }
    RectD rod;
    bool isProjectFormat = false;
    double aspect = 16. / 9.;
    if ( (img->getRegionOfDefinition_public(img->getRenderHash(), t, RenderScale(), ViewIdx(0), &rod, &isProjectFormat) != eStatusFailed) &&
         (rod.height() > 0) ) {
        aspect = rod.width() / rod.height();
    }
    Projection pr;
    const Mat4 camWorld = cs.worldMatrix(camPath);
    pr.viewProj = cp->camera->projection(aspect) * camWorld.inverse();
    pr.texture = texRef(img);
    pr.crop = _crop.lock()->getValueAtTime(t);
    pr.projectOn = _projectOn.lock()->getValueAtTime(t);
    pr.occlusion = _occlusion.lock()->getValueAtTime(t) == 1;
    pr.origin = camWorld.point( Vec3() );
    pr.forward = normalize( camWorld.vector( Vec3(0, 0, -1) ) );
    pr.orthographic = cp->camera->projectionMode == 1;
    for (auto& kv : scene->prims()) {
        if (kv.second.mesh) {
            std::shared_ptr<Mesh> m = std::make_shared<Mesh>(*kv.second.mesh);
            m->projections.push_back(pr);
            kv.second.mesh = m;
        }
    }
}

// ============================================================================ Material
std::string
Solv3DMaterial::getPluginDescription() const
{
    return "Surface look of the geometry for ScanlineRender, laid out like a physically based shader: "
           "base (colour, metalness, unlit), specular (weight, colour, roughness, IOR), coat (a clear layer on top) "
           "and emission. Reflections come from the env input of ScanlineRender (any lat-long image); roughness "
           "blurs them. Each layer can be rendered as its own pass (ScanlineRender > AOVs).";
}

static KnobColorPtr
makeColor3(EffectInstance* fx, const KnobGroupPtr& parent, const char* name, const char* label, double def, const char* hint)
{
    KnobColorPtr c = AppManager::createKnob<KnobColor>( fx, std::string(label), 3 );
    c->setName(name);
    for (int d = 0; d < 3; ++d) {
        c->setDefaultValue(def, d);
    }
    c->setHintToolTip( std::string(hint) );
    parent->addKnob(c);

    return c;
}

void
Solv3DMaterial::initializeKnobs()
{
    // MaterialX / OpenPBR layout: base, specular, coat, emission
    KnobPagePtr page = makePage(this, "Material");
    KnobGroupPtr gb = makeGroup(this, page, "base_group", "base", true);
    _baseWeight = makeDouble(this, gb, "base_weight", "weight", 1, 1., 0., 1., "Amount of base colour (diffuse).");
    _base = makeColor3(this, gb, "base_color", "color", 1., "Base colour, multiplies the texture.");
    _metal = makeDouble(this, gb, "metalness", "metalness", 1, 0., 0., 1., "1 = metal: reflections and highlights tinted by the base colour.");
    _emission = makeDouble(this, gb, "emission", "unlit", 1, 1., 0., 1., "1 = unlit (the texture as is, for cards), 0 = shaded by the lights.");
    KnobGroupPtr gs = makeGroup(this, page, "specular_group", "specular", true);
    _spec = makeDouble(this, gs, "specular", "weight", 1, 0.5, 0., 1., "Highlight and reflection amount of non-metals (Fresnel from the IOR).");
    _specColor = makeColor3(this, gs, "specular_color", "color", 1., "Tints highlights and reflections of non-metals.");
    _rough = makeDouble(this, gs, "roughness", "roughness", 1, 0.2, 0., 1., "0 = mirror, 1 = very blurry reflections and wide highlights.");
    _ior = makeDouble(this, gs, "ior", "IOR", 1, 1.5, 1., 3., "Index of refraction (glass 1.5, water 1.33).");
    KnobGroupPtr gc = makeGroup(this, page, "coat_group", "coat", false);
    _coat = makeDouble(this, gc, "coat_weight", "weight", 1, 0., 0., 1., "Clear layer on top (varnish, car paint): its own highlights and reflection.");
    _coatRough = makeDouble(this, gc, "coat_roughness", "roughness", 1, 0.1, 0., 1., "Roughness of the coat.");
    KnobGroupPtr ge = makeGroup(this, page, "emission_group", "emission", false);
    _emWeight = makeDouble(this, ge, "emission_weight", "weight", 1, 0., 0., 10., "Light given off by the surface (added on top, not affected by lights).");
    _emColor = makeColor3(this, ge, "emission_color", "color", 1., "Colour of the emission.");
}

void
Solv3DMaterial::buildScene(double t, Scene* scene)
{
    inputScene(this, 0, t, scene);
    auto col = [t](const KnobColorWPtr& w) {
        KnobColorPtr k = w.lock();

        return Vec3( k->getValueAtTime(t, 0), k->getValueAtTime(t, 1), k->getValueAtTime(t, 2) );
    };
    Material mt;
    mt.baseColor = col(_base);
    mt.baseWeight = _baseWeight.lock()->getValueAtTime(t);
    mt.emission = _emission.lock()->getValueAtTime(t);
    mt.metalness = _metal.lock()->getValueAtTime(t);
    mt.specular = _spec.lock()->getValueAtTime(t);
    mt.specularColor = col(_specColor);
    mt.roughness = _rough.lock()->getValueAtTime(t);
    mt.ior = _ior.lock()->getValueAtTime(t);
    mt.coat = _coat.lock()->getValueAtTime(t);
    mt.coatRoughness = _coatRough.lock()->getValueAtTime(t);
    mt.emissionWeight = _emWeight.lock()->getValueAtTime(t);
    mt.emissionColor = col(_emColor);
    for (auto& kv : scene->prims()) {
        if (kv.second.mesh) {
            std::shared_ptr<Mesh> m = std::make_shared<Mesh>(*kv.second.mesh);
            const double op = m->material.opacity;   // the geometry keeps its opacity
            m->material = mt;
            m->material.opacity = op;
            kv.second.mesh = m;
        }
    }
}

// ============================================================================ material nodes
namespace {
struct MatChannelDef
{
    int ch;
    const char* name;      // knob name
    const char* label;     // MaterialX label
    const char* basic;     // BasicMaterial label (null: not on BasicMaterial)
    int type;              // 0 value, 1 colour, 2 normal (strength), 3 displacement (scale)
    double def, dmax;
    int map;               // Material::Map, -1 = base colour (mesh texture)
    bool colorData;        // texture file is a colour image (sRGB 8-bit files are linearised)
    const char* hint;
};

const MatChannelDef kMatChannels[Solv3DMaterialNode::eChCount] = {
    { Solv3DMaterialNode::eChBaseColor, "base_color", "base color", "diffuse", 1, 0.8, 1., -1, true,
      "Diffuse colour. A texture on its input multiplies it." },
    { Solv3DMaterialNode::eChBaseWeight, "base_weight", "base weight", 0, 0, 1., 1., Material::eMapBaseWeight, false,
      "Amount of diffuse colour." },
    { Solv3DMaterialNode::eChMetalness, "metalness", "metalness", 0, 0, 0., 1., Material::eMapMetalness, false,
      "1 = metal: reflections and highlights tinted by the base colour." },
    { Solv3DMaterialNode::eChSpecular, "specular_weight", "specular weight", "specular", 0, 0.5, 1., Material::eMapSpecular, false,
      "Highlights and reflections of non-metals (Fresnel from the IOR)." },
    { Solv3DMaterialNode::eChSpecularColor, "specular_color", "specular color", 0, 1, 1., 1., Material::eMapSpecularColor, true,
      "Tints highlights and reflections of non-metals." },
    { Solv3DMaterialNode::eChRoughness, "roughness", "roughness", "roughness", 0, 0.3, 1., Material::eMapRoughness, false,
      "0 = mirror, 1 = very blurry reflections and wide highlights." },
    { Solv3DMaterialNode::eChCoat, "coat_weight", "coat weight", 0, 0, 0., 1., Material::eMapCoat, false,
      "Clear layer on top (varnish, car paint)." },
    { Solv3DMaterialNode::eChCoatRoughness, "coat_roughness", "coat roughness", 0, 0, 0.1, 1., Material::eMapCoatRoughness, false,
      "Roughness of the coat." },
    { Solv3DMaterialNode::eChEmissionColor, "emission_color", "emission color", "emission", 1, 1., 1., Material::eMapEmissionColor, true,
      "Colour of the light given off by the surface (added on top, not affected by lights)." },
    { Solv3DMaterialNode::eChEmissionWeight, "emission_weight", "emission weight", 0, 0, 0., 10., Material::eMapEmissionWeight, false,
      "Amount of emission." },
    { Solv3DMaterialNode::eChOpacity, "opacity", "opacity", "opacity", 0, 1., 1., Material::eMapOpacity, false,
      "Multiplies the alpha (a texture on its input cuts holes)." },
    { Solv3DMaterialNode::eChNormal, "normal_strength", "normal", "normal", 2, 1., 2., Material::eMapNormal, false,
      "Tangent-space normal map (OpenGL convention, green up) on the input; the value is its strength." },
    { Solv3DMaterialNode::eChDisplacement, "displacement_scale", "displacement", 0, 3, 0., 1., Material::eMapDisplacement, false,
      "Displacement map (red channel, 0 = no move) and its scale in units of the geometry: moves the surface along its "
      "normal. ScanlineRender adds the triangles it needs; the 3D viewer shows the geometry without it." },
};

std::shared_ptr<void>
fileTexRef(const std::string& file, bool colorData)
{
    if ( file.empty() ) {
        return std::shared_ptr<void>();
    }
    std::string err;
    std::shared_ptr<TexImage> ti = loadTextureFile(file, &err, !colorData);
    if (!ti) {
        return std::shared_ptr<void>();
    }
    std::shared_ptr<Solv3DTexRef> r = std::make_shared<Solv3DTexRef>();
    r->image = ti;

    return r;
}

// ---------------------------------------------------------------- minimal MaterialX (XML) reader
struct XEl
{
    std::string tag;
    std::map<std::string, std::string> attr;
    int parent = -1;
    std::vector<int> kids;

    std::string a(const char* k) const
    {
        std::map<std::string, std::string>::const_iterator it = attr.find(k);

        return it == attr.end() ? std::string() : it->second;
    }
};

std::string
xmlDecode(const std::string& v)
{
    std::string o;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '&') {
            const size_t e = v.find(';', i);
            if (e != std::string::npos) {
                const std::string ent = v.substr(i + 1, e - i - 1);
                const char* rep = (ent == "amp") ? "&" : (ent == "lt") ? "<" : (ent == "gt") ? ">" : (ent == "quot") ? "\"" : (ent == "apos") ? "'" : 0;
                if (rep) {
                    o += rep;
                    i = e;
                    continue;
                }
            }
        }
        o += v[i];
    }

    return o;
}

bool
parseXml(const std::string& s, std::vector<XEl>* els)
{
    std::vector<int> stack;
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        const size_t lt = s.find('<', i);
        if (lt == std::string::npos) {
            break;
        }
        if (s.compare(lt, 4, "<!--") == 0) {
            const size_t e = s.find("-->", lt + 4);
            i = (e == std::string::npos) ? n : e + 3;
            continue;
        }
        if ( (lt + 1 < n) && ( (s[lt + 1] == '?') || (s[lt + 1] == '!') ) ) {
            const size_t e = s.find('>', lt);
            i = (e == std::string::npos) ? n : e + 1;
            continue;
        }
        if ( (lt + 1 < n) && (s[lt + 1] == '/') ) {
            const size_t e = s.find('>', lt);
            if ( !stack.empty() ) {
                stack.pop_back();
            }
            i = (e == std::string::npos) ? n : e + 1;
            continue;
        }
        size_t p = lt + 1;
        XEl el;
        while ( (p < n) && !std::isspace( (unsigned char)s[p] ) && (s[p] != '>') && (s[p] != '/') ) {
            el.tag += s[p++];
        }
        bool selfClose = false;
        while (p < n) {
            while ( (p < n) && std::isspace( (unsigned char)s[p] ) ) {
                ++p;
            }
            if (p >= n) {
                break;
            }
            if (s[p] == '>') {
                ++p;
                break;
            }
            if ( (s[p] == '/') && (p + 1 < n) && (s[p + 1] == '>') ) {
                selfClose = true;
                p += 2;
                break;
            }
            std::string key;
            while ( (p < n) && (s[p] != '=') && !std::isspace( (unsigned char)s[p] ) && (s[p] != '>') && (s[p] != '/') ) {
                key += s[p++];
            }
            while ( (p < n) && std::isspace( (unsigned char)s[p] ) ) {
                ++p;
            }
            if ( (p < n) && (s[p] == '=') ) {
                ++p;
                while ( (p < n) && std::isspace( (unsigned char)s[p] ) ) {
                    ++p;
                }
                if ( (p < n) && ( (s[p] == '"') || (s[p] == '\'') ) ) {
                    const char q = s[p++];
                    const size_t e = s.find(q, p);
                    if (e == std::string::npos) {
                        return false;
                    }
                    el.attr[key] = xmlDecode( s.substr(p, e - p) );
                    p = e + 1;
                }
            } else if ( key.empty() ) {
                ++p;
            }
        }
        el.parent = stack.empty() ? -1 : stack.back();
        const int idx = (int)els->size();
        els->push_back(el);
        if (el.parent >= 0) {
            (*els)[el.parent].kids.push_back(idx);
        }
        if (!selfClose) {
            stack.push_back(idx);
        }
        i = p;
    }

    return !els->empty();
}

struct MtlxMat
{
    std::string name;
    std::map<int, std::vector<double> > values; // channel -> value(s)
    std::map<int, std::string> files;           // channel -> texture file
    bool hasIor = false;
    double ior = 1.5;
};

int
mtlxChannel(const std::string& shader, const std::string& in, bool* isIor, bool* weightOne)
{
    typedef Solv3DMaterialNode N;
    *isIor = false;
    *weightOne = false;
    struct M { const char* a; int ch; };
    static const M stdS[] = {
        { "base", N::eChBaseWeight }, { "base_color", N::eChBaseColor }, { "metalness", N::eChMetalness },
        { "specular", N::eChSpecular }, { "specular_color", N::eChSpecularColor }, { "specular_roughness", N::eChRoughness },
        { "coat", N::eChCoat }, { "coat_roughness", N::eChCoatRoughness }, { "emission", N::eChEmissionWeight },
        { "emission_color", N::eChEmissionColor }, { "opacity", N::eChOpacity }, { "normal", N::eChNormal }, { 0, 0 }
    };
    static const M pbr[] = {
        { "base_weight", N::eChBaseWeight }, { "base_color", N::eChBaseColor }, { "base_metalness", N::eChMetalness },
        { "specular_weight", N::eChSpecular }, { "specular_color", N::eChSpecularColor }, { "specular_roughness", N::eChRoughness },
        { "coat_weight", N::eChCoat }, { "coat_roughness", N::eChCoatRoughness }, { "emission_luminance", N::eChEmissionWeight },
        { "emission_color", N::eChEmissionColor }, { "geometry_opacity", N::eChOpacity }, { "geometry_normal", N::eChNormal }, { 0, 0 }
    };
    static const M prev[] = {
        { "diffuseColor", N::eChBaseColor }, { "metallic", N::eChMetalness }, { "roughness", N::eChRoughness },
        { "clearcoat", N::eChCoat }, { "clearcoatRoughness", N::eChCoatRoughness }, { "emissiveColor", N::eChEmissionColor },
        { "opacity", N::eChOpacity }, { "normal", N::eChNormal }, { "specularColor", N::eChSpecularColor }, { 0, 0 }
    };
    static const M gltf[] = {
        { "base_color", N::eChBaseColor }, { "metallic", N::eChMetalness }, { "roughness", N::eChRoughness },
        { "clearcoat", N::eChCoat }, { "clearcoat_roughness", N::eChCoatRoughness }, { "emissive", N::eChEmissionColor },
        { "alpha", N::eChOpacity }, { "normal", N::eChNormal }, { 0, 0 }
    };
    if ( (in == "specular_IOR") || (in == "specular_ior") || (in == "ior") ) {
        *isIor = true;

        return -1;
    }
    const M* t = (shader == "open_pbr_surface") ? pbr : (shader == "UsdPreviewSurface") ? prev : (shader == "gltf_pbr") ? gltf : stdS;
    for (int i = 0; t[i].a; ++i) {
        if (in == t[i].a) {
            *weightOne = (t == prev || t == gltf) && (t[i].ch == N::eChEmissionColor);

            return t[i].ch;
        }
    }

    return -1;
}

bool
isShaderTag(const std::string& t)
{
    return (t == "standard_surface") || (t == "open_pbr_surface") || (t == "UsdPreviewSurface") || (t == "gltf_pbr");
}

class MtlxDoc
{
public:
    std::vector<XEl> els;
    std::string dir;

    bool load(const std::string& path, std::string* err)
    {
        std::ifstream f( path.c_str(), std::ios::binary );
        if (!f) {
            *err = "cannot open " + path;

            return false;
        }
        std::stringstream ss;
        ss << f.rdbuf();
        if ( !parseXml(ss.str(), &els) ) {
            *err = "not a MaterialX file: " + path;

            return false;
        }
        const size_t sl = path.find_last_of("/\\");
        dir = (sl == std::string::npos) ? std::string() : path.substr(0, sl + 1);

        return true;
    }

    // child of 'scope' (-1: the document root's children) named 'name'
    int find(int scope, const std::string& name) const
    {
        const int root = rootIndex();
        const std::vector<int>& kids = (scope >= 0) ? els[scope].kids : els[root].kids;
        for (int k : kids) {
            if (els[k].a("name") == name) {
                return k;
            }
        }
        if (scope >= 0) {
            return find(-1, name);
        }

        return -1;
    }

    int rootIndex() const
    {
        for (size_t i = 0; i < els.size(); ++i) {
            if (els[i].parent < 0) {
                return (int)i;
            }
        }

        return 0;
    }

    std::string prefixOf(int e) const
    {
        for (int p = e; p >= 0; p = els[p].parent) {
            const std::string fp = els[p].a("fileprefix");
            if ( !fp.empty() ) {
                return fp;
            }
        }

        return std::string();
    }

    std::string resolve(const std::string& f) const
    {
        if ( f.empty() ) {
            return f;
        }
        const bool abs = (f[0] == '/') || (f[0] == '\\') || ( (f.size() > 1) && (f[1] == ':') );

        return abs ? f : dir + f;
    }

    // node feeding an input (nodename / nodegraph + output), scope = the element holding the input
    int source(const XEl& input, int scope) const
    {
        const std::string nn = input.a("nodename"), ng = input.a("nodegraph");
        if ( !ng.empty() ) {
            const int g = find(-1, ng);
            if (g < 0) {
                return -1;
            }
            const std::string out = input.a("output");
            for (int k : els[g].kids) {
                if ( (els[k].tag == "output") && ( out.empty() || (els[k].a("name") == out) ) ) {
                    const std::string on = els[k].a("nodename");

                    return on.empty() ? -1 : find(g, on);
                }
            }

            return -1;
        }
        if ( nn.empty() ) {
            return -1;
        }

        return find(scope, nn);
    }

    // texture file behind a node (through normalmap / multiply / convert ... nodes)
    std::string textureOf(int node, int depth = 0) const
    {
        if ( (node < 0) || (depth > 12) ) {
            return std::string();
        }
        const XEl& e = els[node];
        const int scope = e.parent;
        const bool isImage = (e.tag == "image") || (e.tag == "tiledimage") || (e.tag == "UsdUVTexture") || (e.tag == "gltf_image");
        for (int k : e.kids) {
            const XEl& in = els[k];
            if (in.tag != "input") {
                continue;
            }
            if ( isImage && (in.a("name") == "file") ) {
                std::string v = in.a("value");
                const std::string pre = prefixOf(k);

                return v.empty() ? v : resolve(pre + v);
            }
        }
        for (int k : e.kids) {
            const XEl& in = els[k];
            if (in.tag != "input") {
                continue;
            }
            const std::string r = textureOf(source(in, scope), depth + 1);
            if ( !r.empty() ) {
                return r;
            }
        }

        return std::string();
    }

    void materials(std::vector<MtlxMat>* out) const
    {
        const int root = rootIndex();
        std::vector<std::pair<std::string, int> > shaders;   // material name, shader element
        for (int k : els[root].kids) {
            if (els[k].tag == "surfacematerial") {
                for (int c : els[k].kids) {
                    if ( (els[c].tag == "input") && (els[c].a("name") == "surfaceshader") ) {
                        const int sh = source(els[c], -1);
                        if (sh >= 0) {
                            shaders.push_back( std::make_pair(els[k].a("name"), sh) );
                        }
                    }
                }
            }
        }
        if ( shaders.empty() ) {
            for (size_t k = 0; k < els.size(); ++k) {
                if ( isShaderTag(els[k].tag) ) {
                    shaders.push_back( std::make_pair(els[k].a("name"), (int)k) );
                }
            }
        }
        for (const std::pair<std::string, int>& sp : shaders) {
            const XEl& sh = els[sp.second];
            MtlxMat m;
            m.name = sp.first.empty() ? sh.a("name") : sp.first;
            for (int c : sh.kids) {
                const XEl& in = els[c];
                if (in.tag != "input") {
                    continue;
                }
                bool isIor = false, weightOne = false;
                const int ch = mtlxChannel(sh.tag, in.a("name"), &isIor, &weightOne);
                const std::string v = in.a("value");
                std::vector<double> vals;
                {
                    std::string tok;
                    std::stringstream vs(v);
                    while ( std::getline(vs, tok, ',') ) {
                        vals.push_back( std::atof( tok.c_str() ) );
                    }
                }
                if (isIor) {
                    if ( !vals.empty() ) {
                        m.hasIor = true;
                        m.ior = vals[0];
                    }
                    continue;
                }
                if (ch < 0) {
                    continue;
                }
                if ( !vals.empty() ) {
                    m.values[ch] = vals;
                }
                const std::string tex = textureOf( source(in, sh.parent) );
                if ( !tex.empty() ) {
                    m.files[ch] = tex;
                    if ( vals.empty() ) {
                        m.values[ch] = std::vector<double>(1, 1.);   // the texture as is
                    }
                }
                if (weightOne) {
                    m.values[Solv3DMaterialNode::eChEmissionWeight] = std::vector<double>(1, 1.);
                }
            }
            out->push_back(m);
        }
    }
};
} // anon

Solv3DMaterialNode::Solv3DMaterialNode(NodePtr n,
                                       bool full)
    : Solv3DNode(n)
    , _full(full)
{
    for (int c = 0; c < eChCount; ++c) {
        if ( full || kMatChannels[c].basic ) {
            _inputs.push_back(c);
        }
    }
}

std::string
Solv3DMaterialNode::getInputLabel(int i) const
{
    if ( (i < 0) || ( i >= (int)_inputs.size() ) ) {
        return std::string();
    }
    const MatChannelDef& d = kMatChannels[_inputs[i]];

    return _full ? d.label : d.basic;
}

std::string
Solv3DBasicMaterial::getPluginDescription() const
{
    return "Simple surface: diffuse, specular, roughness, emission, opacity and a normal map. Every value has an image "
           "input: a texture there multiplies it (uv mapped). Connect it to the mat input of AssignMaterial to put it "
           "on geometry. 'unlit' shows the diffuse colour as is (no lighting).";
}

std::string
Solv3DMaterialX::getPluginDescription() const
{
    return "Physically based surface laid out like MaterialX OpenPBR / standard surface: base, metalness, specular, "
           "roughness, coat, emission, opacity, normal and displacement. Every channel has an image input (a texture "
           "there multiplies the value) and a texture file (Textures tab, used when the input is free). 'load' reads a "
           ".mtlx file (standard_surface, open_pbr_surface, UsdPreviewSurface or glTF PBR): values and texture files. "
           "Connect it to the mat input of AssignMaterial. Each layer is its own pass in ScanlineRender (AOVs).";
}

void
Solv3DMaterialNode::initializeKnobs()
{
    KnobPagePtr page = makePage( this, _full ? "MaterialX" : "BasicMaterial" );
    if (_full) {
        KnobGroupPtr gf = makeGroup(this, page, "mtlx_group", "MaterialX file", false);
        KnobFilePtr f = AppManager::createKnob<KnobFile>( this, std::string("file") );
        f->setName("mtlx_file");
        f->setAnimationEnabled(false);
        f->setHintToolTip( std::string("A .mtlx file. Pick the material below, then 'load' fills the values and texture files.") );
        gf->addKnob(f);
        _mtlxFile = f;
        _mtlxMaterial = makeChoice(this, gf, "mtlx_material", "material", std::vector<std::string>(1, "-"), 0,
                                   "Materials found in the file.", false);
        KnobButtonPtr b = AppManager::createKnob<KnobButton>( this, std::string("load") );
        b->setName("mtlx_load");
        b->setHintToolTip( std::string("Reads the material: sets every value and texture file.") );
        gf->addKnob(b);
        _mtlxLoad = b;
    }
    auto addChannel = [&](const KnobGroupPtr& g, int c) {
        const MatChannelDef& d = kMatChannels[c];
        const char* label = _full ? d.label : d.basic;
        if (d.type == 1) {
            KnobColorPtr k = AppManager::createKnob<KnobColor>( this, std::string(label), 3 );
            k->setName(d.name);
            const double def = (!_full && c == eChEmissionColor) ? 0. : d.def;
            for (int i = 0; i < 3; ++i) {
                k->setDefaultValue(def, i);
            }
            k->setHintToolTip( std::string(d.hint) );
            if (g) { g->addKnob(k); } else { page->addKnob(k); }
            _col[c] = k;
        } else {
            KnobDoublePtr k = g ? makeDouble(this, g, d.name, label, 1, d.def, 0., d.dmax, d.hint)
                                : makeDouble(this, page, d.name, label, 1, d.def, 0., d.dmax, d.hint);
            _dbl[c] = k;
        }
    };
    if (_full) {
        KnobGroupPtr gb = makeGroup(this, page, "base_group", "base", true);
        addChannel(gb, eChBaseWeight);
        addChannel(gb, eChBaseColor);
        addChannel(gb, eChMetalness);
        KnobGroupPtr gs = makeGroup(this, page, "specular_group", "specular", true);
        addChannel(gs, eChSpecular);
        addChannel(gs, eChSpecularColor);
        addChannel(gs, eChRoughness);
        _ior = makeDouble(this, gs, "ior", "IOR", 1, 1.5, 1., 3., "Index of refraction (glass 1.5, water 1.33).");
        KnobGroupPtr gc = makeGroup(this, page, "coat_group", "coat", false);
        addChannel(gc, eChCoat);
        addChannel(gc, eChCoatRoughness);
        KnobGroupPtr ge = makeGroup(this, page, "emission_group", "emission", false);
        addChannel(ge, eChEmissionWeight);
        addChannel(ge, eChEmissionColor);
        KnobGroupPtr gg = makeGroup(this, page, "geometry_group", "geometry", false);
        addChannel(gg, eChOpacity);
        addChannel(gg, eChNormal);
        addChannel(gg, eChDisplacement);
        _unlit = makeDouble(this, gg, "unlit", "unlit", 1, 0., 0., 1., "1 = the base colour as is, no lighting (cards, matte paintings).");
        // texture files (used when the channel's input is free)
        KnobPagePtr tp = makePage(this, "Textures");
        for (int c = 0; c < eChCount; ++c) {
            KnobFilePtr f = AppManager::createKnob<KnobFile>( this, std::string(kMatChannels[c].label) );
            f->setName( std::string(kMatChannels[c].name) + "_file" );
            f->setAnimationEnabled(false);
            f->setHintToolTip( std::string("Texture file of this channel, used when its input is not connected.") );
            tp->addKnob(f);
            _file[c] = f;
        }
    } else {
        for (int c : _inputs) {
            addChannel(KnobGroupPtr(), c);
        }
        _unlit = makeDouble(this, page, "unlit", "unlit", 1, 0., 0., 1., "1 = the diffuse colour as is, no lighting (cards, matte paintings).");
    }
}

bool
Solv3DMaterialNode::knobChanged(KnobI* k,
                                ValueChangedReasonEnum reason,
                                ViewSpec view,
                                double time,
                                bool originatedFromMainThread)
{
    if (_full && (reason != eValueChangedReasonRestoreDefault) ) {
        if ( k == _mtlxFile.lock().get() ) {
            refreshMtlxMaterials();
            if (reason == eValueChangedReasonUserEdited) {
                loadMtlx();
            }

            return true;
        }
        if ( k == _mtlxLoad.lock().get() ) {
            loadMtlx();

            return true;
        }
        if ( ( k == _mtlxMaterial.lock().get() ) && (reason == eValueChangedReasonUserEdited) ) {
            loadMtlx();

            return true;
        }
    }

    return Solv3DNode::knobChanged(k, reason, view, time, originatedFromMainThread);
}

void
Solv3DMaterialNode::refreshMtlxMaterials()
{
    KnobFilePtr f = _mtlxFile.lock();
    KnobChoicePtr c = _mtlxMaterial.lock();
    if (!f || !c) {
        return;
    }
    MtlxDoc doc;
    std::string err;
    std::vector<ChoiceOption> opts;
    if ( !f->getValue().empty() && doc.load(f->getValue(), &err) ) {
        std::vector<MtlxMat> mats;
        doc.materials(&mats);
        for (const MtlxMat& m : mats) {
            opts.push_back( ChoiceOption(m.name, m.name, "") );
        }
    }
    if ( opts.empty() ) {
        opts.push_back( ChoiceOption("-", "-", "") );
    }
    c->populateChoices(opts);
}

void
Solv3DMaterialNode::loadMtlx()
{
    KnobFilePtr f = _mtlxFile.lock();
    KnobChoicePtr c = _mtlxMaterial.lock();
    if ( !f || !c || f->getValue().empty() ) {
        return;
    }
    MtlxDoc doc;
    std::string err;
    if ( !doc.load(f->getValue(), &err) ) {
        setPersistentMessage( eMessageTypeError, err );

        return;
    }
    clearPersistentMessage(false);
    std::vector<MtlxMat> mats;
    doc.materials(&mats);
    const int idx = c->getValue();
    if ( (idx < 0) || ( idx >= (int)mats.size() ) ) {
        return;
    }
    const MtlxMat& m = mats[idx];
    beginChanges();
    for (int ch = 0; ch < eChCount; ++ch) {
        const MatChannelDef& d = kMatChannels[ch];
        // reset to the defaults first: the file only lists what differs
        std::map<int, std::vector<double> >::const_iterator it = m.values.find(ch);
        if (d.type == 1) {
            KnobColorPtr k = _col[ch].lock();
            if (k) {
                for (int i = 0; i < 3; ++i) {
                    double v = d.def;
                    if ( it != m.values.end() ) {
                        v = it->second[ std::min( (size_t)i, it->second.size() - 1 ) ];
                    }
                    k->setValue(v, ViewSpec::all(), i);
                }
            }
        } else {
            KnobDoublePtr k = _dbl[ch].lock();
            if (k) {
                double v = d.def;
                if ( it != m.values.end() ) {
                    v = it->second[0];
                }
                if ( (d.type == 2) && ( it == m.values.end() || (m.files.count(ch) != 0) ) ) {
                    v = 1.;   // normal: strength 1
                }
                k->setValue(v);
            }
        }
        KnobFilePtr tf = _file[ch].lock();
        if (tf) {
            std::map<int, std::string>::const_iterator ft = m.files.find(ch);
            tf->setValue( ft == m.files.end() ? std::string() : ft->second );
        }
    }
    if ( _ior.lock() ) {
        _ior.lock()->setValue(m.hasIor ? m.ior : 1.5);
    }
    endChanges();
}

void
Solv3DMaterialNode::buildScene(double t,
                               Scene* scene)
{
    std::shared_ptr<Material> mt = std::make_shared<Material>();
    auto dbl = [&](int c, double def) {
        KnobDoublePtr k = _dbl[c].lock();

        return k ? k->getValueAtTime(t) : def;
    };
    auto col = [&](int c, const Vec3& def) {
        KnobColorPtr k = _col[c].lock();

        return k ? Vec3( k->getValueAtTime(t, 0), k->getValueAtTime(t, 1), k->getValueAtTime(t, 2) ) : def;
    };
    mt->baseColor = col( eChBaseColor, Vec3(1, 1, 1) );
    mt->baseWeight = dbl(eChBaseWeight, 1.);
    mt->metalness = dbl(eChMetalness, 0.);
    mt->specular = dbl(eChSpecular, 0.5);
    mt->specularColor = col( eChSpecularColor, Vec3(1, 1, 1) );
    mt->roughness = dbl(eChRoughness, 0.3);
    mt->ior = _ior.lock() ? _ior.lock()->getValueAtTime(t) : 1.5;
    mt->coat = dbl(eChCoat, 0.);
    mt->coatRoughness = dbl(eChCoatRoughness, 0.1);
    mt->emissionColor = col( eChEmissionColor, Vec3(0, 0, 0) );
    mt->emissionWeight = dbl(eChEmissionWeight, 1.);
    mt->opacity = dbl(eChOpacity, 1.);
    mt->normalStrength = dbl(eChNormal, 1.);
    mt->displacementScale = dbl(eChDisplacement, 0.);
    mt->emission = _unlit.lock() ? _unlit.lock()->getValueAtTime(t) : 0.;
    for (size_t i = 0; i < _inputs.size(); ++i) {
        const int c = _inputs[i];
        const MatChannelDef& d = kMatChannels[c];
        std::shared_ptr<void> h;
        EffectInstancePtr in = getInput( (int)i );
        if (in) {
            h = texRef(in);
        } else if ( _file[c].lock() ) {
            h = fileTexRef(_file[c].lock()->getValue(), d.colorData);
        }
        if (!h) {
            continue;
        }
        if (d.map < 0) {
            mt->baseColorMap = h;
        } else {
            mt->maps[d.map] = h;
        }
    }
    const std::string pp = primPath();
    Prim& p = scene->define(pp, PrimType::Xform);
    p.material = mt;
    p.node = nodeName();
    p.selectable = false;
}

// ============================================================================ AssignMaterial
std::string
Solv3DAssignMaterial::getPluginDescription() const
{
    return "Puts the material connected to mat (BasicMaterial, MaterialX) on the geometry of geo: all of it, or only the "
           "prims whose path matches 'path' (wildcards * and ?, a parent path takes all its children; several patterns "
           "separated by spaces). The material's base colour texture replaces the geometry's texture; without one, "
           "'keep texture' keeps the geometry's own texture (card image, file texture).";
}

void
Solv3DAssignMaterial::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "AssignMaterial");
    KnobStringPtr ps = AppManager::createKnob<KnobString>( this, std::string("path") );
    ps->setName("path");
    ps->setAnimationEnabled(false);
    ps->setHintToolTip( std::string("Prims that get the material (empty: all the geometry). Wildcards * and ?, several patterns "
                                    "separated by spaces. Example: /ReadGeo1/geo/body* /ReadGeo1/geo/head") );
    page->addKnob(ps);
    _path = ps;
    _keepTexture = makeBool(this, page, "keep_texture", "keep texture", true,
                            "Without a base colour texture on the material, the geometry keeps its own texture (the image of a "
                            "card, the texture file of a model). Off: the material's colour only.");
}

static bool
globMatch(const char* p, const char* s)
{
    if (*p == 0) {
        return *s == 0;
    }
    if (*p == '*') {
        for (const char* q = s; ; ++q) {
            if ( globMatch(p + 1, q) ) {
                return true;
            }
            if (*q == 0) {
                return false;
            }
        }
    }
    if ( (*s != 0) && ( (*p == '?') || (*p == *s) ) ) {
        return globMatch(p + 1, s + 1);
    }

    return false;
}

// path (or one of its parents) matches one of the space separated patterns; empty = everything
static bool
pathMatches(const std::string& patterns, const std::string& path)
{
    std::stringstream ss(patterns);
    std::string pat;
    bool any = false;
    while (ss >> pat) {
        any = true;
        for (std::string q = path; !q.empty(); q = parentPath(q)) {
            if ( globMatch( pat.c_str(), q.c_str() ) ) {
                return true;
            }
            if (q == "/") {
                break;
            }
        }
    }

    return !any;
}

void
Solv3DAssignMaterial::buildScene(double t,
                                 Scene* scene)
{
    inputScene(this, 0, t, scene);
    Scene ms;
    if ( !inputScene(this, 1, t, &ms) ) {
        return;
    }
    std::shared_ptr<Material> mat;
    for (const auto& kv : ms.prims()) {
        if (kv.second.material) {
            mat = kv.second.material;
            break;
        }
    }
    if (!mat) {
        return;
    }
    const std::string pats = _path.lock()->getValue();
    const bool keep = _keepTexture.lock()->getValueAtTime(t);
    for (auto& kv : scene->prims()) {
        if ( !kv.second.mesh || !pathMatches(pats, kv.first) ) {
            continue;
        }
        std::shared_ptr<Mesh> m = std::make_shared<Mesh>(*kv.second.mesh);
        const double op = m->material.opacity;
        m->material = *mat;
        m->material.opacity = op * mat->opacity;
        if (mat->baseColorMap) {
            m->texture = mat->baseColorMap;
        } else if (!keep) {
            m->texture.reset();
        }
        kv.second.mesh = m;
    }
}

// ============================================================================ HDRILight
std::string
Solv3DHDRILight::getPluginDescription() const
{
    return "Lights the scene with an environment image (lat-long HDRI on the img input): diffuse light from every "
           "direction plus the reflections of metals, specular and coat (rougher = blurrier). Rotate it with the "
           "transform, axis parents it. exposure is in stops; saturation 0 makes the light grey. Connect it into a Scene "
           "node, or put the rest of the scene on scn (it passes through).";
}

void
Solv3DHDRILight::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "HDRILight");
    _prim.create(this, page, 0);
    makeDivider(this, page, "prim_divider");
    KnobColorPtr col = AppManager::createKnob<KnobColor>( this, std::string("color"), 3 );
    col->setName("color");
    for (int d = 0; d < 3; ++d) {
        col->setDefaultValue(1., d);
    }
    col->setHintToolTip( std::string("Tints the environment.") );
    page->addKnob(col);
    _color = col;
    _intensity = makeDouble(this, page, "intensity", "intensity", 1, 1., 0., 10., "Brightness: multiplies the environment.");
    _exposure = makeDouble(this, page, "exposure", "exposure", 1, 0., -5., 5., "Brightness in stops (+1 = twice as bright).");
    _saturation = makeDouble(this, page, "saturation", "saturation", 1, 1., 0., 2., "Colour of the light: 0 = grey, 1 = as in the image.");
    _diffuse = makeDouble(this, page, "diffuse", "diffuse", 1, 1., 0., 2., "Amount of diffuse (soft) light.");
    _specular = makeDouble(this, page, "specular", "specular", 1, 1., 0., 2., "Amount of reflection.");
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page, 4);
    _disp.create(this, 1, false, false);
}

void
Solv3DHDRILight::buildScene(double t,
                            Scene* scene)
{
    inputScene(this, 2, t, scene);
    std::shared_ptr<Light> L = std::make_shared<Light>();
    L->kind = "dome";
    KnobColorPtr c = _color.lock();
    L->color = Vec3( c->getValueAtTime(t, 0), c->getValueAtTime(t, 1), c->getValueAtTime(t, 2) );
    L->intensity = _intensity.lock()->getValueAtTime(t) * std::pow( 2., _exposure.lock()->getValueAtTime(t) );
    L->saturation = _saturation.lock()->getValueAtTime(t);
    L->diffuse = _diffuse.lock()->getValueAtTime(t);
    L->specular = _specular.lock()->getValueAtTime(t);
    L->texture = texRef( getInput(0) );
    const std::string pp = primPath();
    Prim& p = scene->define(pp, PrimType::Light);
    p.light = L;
    p.local = axisParent(this, 1, t) * _xf.matrix(t);
    _disp.apply(&p, t);
    p.node = nodeName();
    _prim.apply(scene, t, pp);
}

// ============================================================================ Normals
struct Solv3DNormals::Cache
{
    std::mutex m;
    struct Entry { unsigned long long key = 0; std::vector<Vec3> normals; };
    std::map<std::string, Entry> byPath;
};

Solv3DNormals::Solv3DNormals(NodePtr n)
    : Solv3DNode(n)
    , _cache( std::make_shared<Cache>() )
{
}

std::string
Solv3DNormals::getPluginDescription() const
{
    return "Recomputes the normals of the geometry. by angle: edges between faces flatter than the cusp angle are "
           "smoothed, sharper ones stay hard (60 degrees by default). all smooth / all hard ignore the angle; keep "
           "leaves the file's normals. weighting: how much each face counts in a smoothed normal (by angle is the "
           "usual choice, by area favours big faces). path limits it to some prims (wildcards, spaces between patterns).";
}

void
Solv3DNormals::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "Normals");
    const char* modes[4] = { "by angle", "all smooth", "all hard", "keep" };
    _mode = makeChoice(this, page, "mode", "mode", std::vector<std::string>(modes, modes + 4), 0, "How the normals are made.");
    _cusp = makeDouble(this, page, "cusp_angle", "cusp angle", 1, 60., 0., 180.,
                       "Edges whose faces meet at more than this angle stay hard; flatter ones are smoothed.");
    const char* w[2] = { "by angle", "by area" };
    _weighting = makeChoice(this, page, "weighting", "weighting", std::vector<std::string>(w, w + 2), 0,
                            "Weight of each face in a smoothed normal.");
    KnobStringPtr ps = AppManager::createKnob<KnobString>( this, std::string("path") );
    ps->setName("path");
    ps->setAnimationEnabled(false);
    ps->setHintToolTip( std::string("Prims to change (empty: all). Wildcards * and ?, several patterns separated by spaces.") );
    page->addKnob(ps);
    _path = ps;
}

// face-varying normals of a mesh (mode 0 angle, 1 smooth, 2 hard; weighting 0 angle, 1 area)
static void
computeMeshNormals(const Mesh& m,
                   int mode,
                   double cuspDeg,
                   int weighting,
                   std::vector<Vec3>* out)
{
    const size_t nfv = m.faceVertexIndices.size();
    const size_t nf = m.faceVertexCounts.size();
    std::vector<Vec3> fn(nf);
    std::vector<size_t> fstart(nf);
    // per face: normal (Newell, length = 2 x area)
    {
        size_t b = 0;
        for (size_t f = 0; f < nf; ++f) {
            fstart[f] = b;
            const int n = m.faceVertexCounts[f];
            Vec3 acc;
            for (int k = 0; k < n; ++k) {
                const Vec3& a = m.points[ m.faceVertexIndices[b + k] ];
                const Vec3& c = m.points[ m.faceVertexIndices[b + (k + 1) % n] ];
                acc.x += (a.y - c.y) * (a.z + c.z);
                acc.y += (a.z - c.z) * (a.x + c.x);
                acc.z += (a.x - c.x) * (a.y + c.y);
            }
            fn[f] = acc;
            b += n;
        }
    }
    // per face-vertex: weighted face normal (corner angle or area)
    std::vector<Vec3> fvN(nfv);
    std::vector<int> fvFace(nfv);
    {
        for (size_t f = 0; f < nf; ++f) {
            const int n = m.faceVertexCounts[f];
            const size_t b = fstart[f];
            const Vec3 unit = normalize(fn[f]);
            for (int k = 0; k < n; ++k) {
                fvFace[b + k] = (int)f;
                double w;
                if (weighting == 1) {
                    w = std::sqrt( dot(fn[f], fn[f]) ) * 0.5;
                } else {
                    const Vec3& p = m.points[ m.faceVertexIndices[b + k] ];
                    const Vec3 e1 = normalize(m.points[ m.faceVertexIndices[b + (k + 1) % n] ] - p);
                    const Vec3 e2 = normalize(m.points[ m.faceVertexIndices[b + (k + n - 1) % n] ] - p);
                    w = std::acos( std::max( -1., std::min( 1., dot(e1, e2) ) ) );
                }
                fvN[b + k] = unit * w;
            }
        }
    }
    out->assign( nfv, Vec3() );
    if (mode == 2) {
        for (size_t i = 0; i < nfv; ++i) {
            (*out)[i] = normalize(fn[fvFace[i]]);
        }

        return;
    }
    // face-vertices around each point
    std::vector<std::vector<int> > around( m.points.size() );
    for (size_t i = 0; i < nfv; ++i) {
        const int p = m.faceVertexIndices[i];
        if ( (p >= 0) && ( p < (int)m.points.size() ) ) {
            around[p].push_back( (int)i );
        }
    }
    const double cosCusp = std::cos( std::max( 0., std::min(180., cuspDeg) ) * 3.14159265358979323846 / 180. );
    for (size_t i = 0; i < nfv; ++i) {
        const int p = m.faceVertexIndices[i];
        const Vec3 ni = normalize(fn[fvFace[i]]);
        Vec3 acc;
        if ( (p >= 0) && ( p < (int)m.points.size() ) ) {
            for (int j : around[p]) {
                if ( (mode == 0) && (j != (int)i) ) {
                    const Vec3 nj = normalize(fn[fvFace[j]]);
                    if (dot(ni, nj) < cosCusp - 1e-9) {
                        continue;
                    }
                }
                acc = acc + fvN[j];
            }
        }
        const double l = std::sqrt( dot(acc, acc) );
        (*out)[i] = l > 1e-20 ? acc * (1. / l) : ni;
    }
}

void
Solv3DNormals::buildScene(double t,
                          Scene* scene)
{
    inputScene(this, 0, t, scene);
    const int mode = _mode.lock()->getValueAtTime(t);
    if (mode == 3) {
        return;
    }
    const double cusp = _cusp.lock()->getValueAtTime(t);
    const int weighting = _weighting.lock()->getValueAtTime(t);
    const std::string pats = _path.lock()->getValue();
    for (auto& kv : scene->prims()) {
        if ( !kv.second.mesh || !pathMatches(pats, kv.first) ) {
            continue;
        }
        const Mesh& src = *kv.second.mesh;
        if ( src.faceVertexIndices.empty() ) {
            continue;
        }
        // key: settings + the mesh data (FNV-1a over points and topology)
        unsigned long long h = 1469598103934665603ULL;
        auto mix = [&h](const void* d, size_t n) {
            const unsigned char* c = (const unsigned char*)d;
            for (size_t i = 0; i < n; ++i) {
                h = (h ^ c[i]) * 1099511628211ULL;
            }
        };
        mix( &mode, sizeof(mode) );
        mix( &cusp, sizeof(cusp) );
        mix( &weighting, sizeof(weighting) );
        mix( src.points.data(), src.points.size() * sizeof(Vec3) );
        mix( src.faceVertexCounts.data(), src.faceVertexCounts.size() * sizeof(int) );
        mix( src.faceVertexIndices.data(), src.faceVertexIndices.size() * sizeof(int) );
        std::shared_ptr<Mesh> m = std::make_shared<Mesh>(src);
        {
            std::lock_guard<std::mutex> l(_cache->m);
            Cache::Entry& e = _cache->byPath[kv.first];
            if ( (e.key != h) || ( e.normals.size() != src.faceVertexIndices.size() ) ) {
                computeMeshNormals(src, mode, cusp, weighting, &e.normals);
                e.key = h;
            }
            m->normals = e.normals;
        }
        kv.second.mesh = m;
    }
}

// ============================================================================ EditGeo
namespace {
class EditGeoUndo
    : public UndoCommand
{
public:
    EditGeoUndo(const KnobStringPtr& k, const std::string& before, const std::string& after, const std::string& what)
        : UndoCommand(what)
        , _k(k)
        , _before(before)
        , _after(after)
        , _first(true)
    {}

    virtual void redo() OVERRIDE FINAL
    {
        if (_first) { // already set
            _first = false;

            return;
        }
        set(_after);
    }

    virtual void undo() OVERRIDE FINAL { set(_before); }

private:
    void set(const std::string& v)
    {
        KnobStringPtr k = _k.lock();
        if (k) {
            k->setValue(v);
        }
    }

    KnobStringWPtr _k;
    std::string _before, _after;
    bool _first;
};
} // anon

std::string
Solv3DEditGeo::getPluginDescription() const
{
    return "Edits the incoming geometry in the 3D view. Select the node, click points, edges or faces in the bar of the 3D "
           "view, then click or drag a rectangle on the geometry (Shift adds, Ctrl removes) and use the move / rotate / "
           "scale handles. Faces can be extruded, subdivided and deleted with the buttons below. Every action is a step "
           "kept in the comp; the file is never changed. Animated geometry works when its points keep their numbers.";
}

void
Solv3DEditGeo::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "EditGeo");
    KnobStringPtr info = AppManager::createKnob<KnobString>( this, std::string("edit_info") );
    info->setName("edit_info");
    info->setAsLabel();
    info->setDefaultValue("Pick points, edges or faces in the 3D view.");
    info->setIsPersistent(false);
    info->setEvaluateOnChange(false);
    page->addKnob(info);
    _info = info;
    const auto button = [&](const char* name, const char* label, const char* hint, bool newLine) {
        KnobButtonPtr b = AppManager::createKnob<KnobButton>( this, std::string(label) );
        b->setName(name);
        b->setHintToolTip( std::string(hint) );
        b->setAddNewLine(newLine);
        page->addKnob(b);

        return b;
    };
    _extrude = button("extrude", "extrude", "The picked faces get new sides around them; then drag them out with the move handle.", false);
    _subdivide = button("subdivide", "subdivide", "Cuts every picked face in four (or one part per corner).", false);
    _delete = button("delete_faces", "delete", "Removes the picked faces.", true);
    _soft = makeDouble(this, page, "soft_radius", "soft radius", 1, 0., 0., 10.,
                       "Points around the picked ones follow, less and less up to this distance (units of the geometry). 0 = only the picked ones.");
    _soft.lock()->setEvaluateOnChange(false);
    _cusp = makeDouble(this, page, "cusp_angle", "cusp angle", 1, 60., 0., 180.,
                       "Edited geometry gets new normals: edges with a larger angle than this stay hard.");
    makeDivider(this, page, "steps_divider");
    _undoStep = button("remove_last", "remove last step", "Removes the last step of the list.", false);
    _clear = button("clear_steps", "clear all", "Removes all the steps: back to the incoming geometry.", true);
    KnobStringPtr e = AppManager::createKnob<KnobString>( this, std::string("steps") );
    e->setName("steps");
    e->setAsMultiLine();
    e->setAnimationEnabled(false);
    e->setSecretByDefault(true);
    e->setHintToolTip( std::string("The edits, one step per line.") );
    page->addKnob(e);
    _edits = e;
}

std::string
Solv3DEditGeo::edits() const
{
    KnobStringPtr k = _edits.lock();

    return k ? k->getValue() : std::string();
}

void
Solv3DEditGeo::setEdits(const std::string& text)
{
    KnobStringPtr k = _edits.lock();
    if (k) {
        k->setValue(text);
    }
}

void
Solv3DEditGeo::pushEditsUndo(const std::string& before,
                             const std::string& what)
{
    KnobStringPtr k = _edits.lock();
    NodeGuiIPtr gui = getNode()->getNodeGui();
    if ( k && gui && (k->getValue() != before) ) {
        gui->pushUndoCommand( UndoCommandPtr( new EditGeoUndo(k, before, k->getValue(), what) ) );
    }
}

double
Solv3DEditGeo::softRadius() const
{
    KnobDoublePtr k = _soft.lock();

    return k ? std::max( 0., k->getValue() ) : 0.;
}

void
Solv3DEditGeo::setSelectedFaces(const std::string& path,
                                const std::vector<int>& faces)
{
    _selPath = path;
    _selFaces = faces;
}

bool
Solv3DEditGeo::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec view,
                           double time,
                           bool mainThread)
{
    const bool ex = k == _extrude.lock().get(), sb = k == _subdivide.lock().get(), dl = k == _delete.lock().get();
    if (ex || sb || dl) {
        KnobStringPtr info = _info.lock();
        if ( _selFaces.empty() ) {
            info->setValue("Pick faces in the 3D view first (faces button of its bar).");

            return true;
        }
        GeoEdit e;
        e.kind = ex ? GeoEdit::eExtrude : (sb ? GeoEdit::eSubdivide : GeoEdit::eDelete);
        e.path = _selPath;
        e.ids = _selFaces;
        const std::string before = edits();
        if (sb) {
            // the new quads stay picked: they come after the faces of now
            Scene now;
            buildScene( getApp()->getTimeLine()->currentFrame(), &now );
            const Prim* p = now.find(_selPath);
            if (p && p->mesh) {
                const Mesh& m = *p->mesh;
                int next = (int)m.faceVertexCounts.size();
                std::vector<int> all;
                for (int f : _selFaces) {
                    if ( (f >= 0) && ( f < (int)m.faceVertexCounts.size() ) ) {
                        all.push_back(f);
                        for (int c = 1; c < m.faceVertexCounts[f]; ++c) {
                            all.push_back(next++);
                        }
                    }
                }
                std::sort( all.begin(), all.end() );
                _selFaces = all;
            }
        } else if (dl) {
            _selFaces.clear();
        }
        ++_selSerial;
        setEdits( before + (before.empty() || before[before.size() - 1] == '\n' ? "" : "\n") + editsToText( std::vector<GeoEdit>(1, e) ) );
        pushEditsUndo( before, ex ? "extrude faces" : (sb ? "subdivide faces" : "delete faces") );
        info->setValue(ex ? "Extruded: drag the faces out with the move handle (W) in the 3D view." : "Pick points, edges or faces in the 3D view.");

        return true;
    }
    if ( ( k == _undoStep.lock().get() ) || ( k == _clear.lock().get() ) ) {
        const std::string before = edits();
        std::vector<GeoEdit> l = editsFromText(before);
        if ( !l.empty() ) {
            if ( k == _clear.lock().get() ) {
                l.clear();
            } else {
                l.pop_back();
            }
            _selFaces.clear();
            ++_selSerial;
            setEdits( editsToText(l) );
            pushEditsUndo( before, l.empty() ? "clear geometry edits" : "remove geometry edit" );
        }

        return true;
    }

    return Solv3DNode::knobChanged(k, reason, view, time, mainThread);
}

void
Solv3DEditGeo::buildScene(double t,
                          Scene* scene)
{
    inputScene(this, 0, t, scene);
    const std::vector<GeoEdit> steps = editsFromText( edits() );
    if ( steps.empty() ) {
        return;
    }
    std::map<std::string, std::shared_ptr<Mesh> > changed; // copies: the incoming meshes are shared
    for (const GeoEdit& e : steps) {
        Prim* p = scene->find(e.path);
        if (!p || !p->mesh) {
            continue;
        }
        std::shared_ptr<Mesh>& m = changed[e.path];
        if (!m) {
            m = std::make_shared<Mesh>(*p->mesh);
        }
        applyEdit( e, m.get() );
    }
    const double cusp = _cusp.lock()->getValueAtTime(t);
    for (auto& kv : changed) {
        if ( !kv.second->faceVertexIndices.empty() ) {
            computeMeshNormals(*kv.second, 0, cusp, 0, &kv.second->normals);
        }
        scene->find(kv.first)->mesh = kv.second;
    }
}

// ============================================================================ SplatCrop / SplatGrade
namespace {
// results of the last changes, so that a set is not worked out again for every frame and view
struct SplatResults
{
    struct Entry { SplatsPtr from, to; std::string how; };
    std::mutex m, working;
    std::list<Entry> list;

    SplatsPtr find(const SplatsPtr& from, const std::string& how)
    {
        std::lock_guard<std::mutex> l(m);
        for (std::list<Entry>::iterator it = list.begin(); it != list.end(); ++it) {
            if ( (it->from == from) && (it->how == how) ) {
                list.splice(list.begin(), list, it);

                return list.front().to;
            }
        }

        return SplatsPtr();
    }

    SplatsPtr get(const SplatsPtr& from, const std::string& how, const std::function<SplatsPtr()>& work)
    {
        if ( SplatsPtr s = find(from, how) ) {
            return s;
        }
        std::lock_guard<std::mutex> w(working);
        if ( SplatsPtr s = find(from, how) ) {
            return s;
        }
        const SplatsPtr s = work();
        std::lock_guard<std::mutex> l(m);
        Entry e = { from, s, how };
        list.push_front(e);
        size_t total = 0, n = 0;
        for (std::list<Entry>::iterator it = list.begin(); it != list.end(); ++it, ++n) {
            total += it->to->bytes();
            if ( n && ( (n >= 24) || (total > (size_t)2 << 30) ) ) {
                list.erase( it, list.end() );
                break;
            }
        }

        return s;
    }
};

SplatResults&
splatResults()
{
    static SplatResults r;

    return r;
}

struct HowText
{
    std::ostringstream o;
    HowText(const char* what) { o.precision(12); o << what; }
    HowText& operator<<(double v) { o << ' ' << v; return *this; }
    HowText& operator<<(const Vec3& v) { return *this << v.x << v.y << v.z; }
    HowText& operator<<(const Mat4& m)
    {
        for (int i = 0; i < 16; ++i) { *this << m.m[i / 4][i % 4]; }

        return *this;
    }
    HowText& operator<<(const SplatRegion& r) { return *this << (double)r.shape << r.place << r.soft << (r.invert ? 1. : 0.); }
};

// new splats on a prim: the mesh around them is copied, the incoming one is shared
void
putSplats(Prim* p, const SplatsPtr& s)
{
    std::shared_ptr<Mesh> box = makeSplatMesh(s), m = std::make_shared<Mesh>(*p->mesh);
    m->splats = s;
    m->points = box->points;
    p->mesh = m;
}

// work of the EditGeo undo step on any text parameter
void
setTextWithUndo(EffectInstance* fx, const KnobStringPtr& k, const std::string& text, const std::string& what)
{
    const std::string before = k->getValue();
    if (before == text) {
        return;
    }
    k->setValue(text);
    NodeGuiIPtr gui = fx->getNode()->getNodeGui();
    if (gui) {
        gui->pushUndoCommand( UndoCommandPtr( new EditGeoUndo(k, before, text, what) ) );
    }
}
} // anon

void
Solv3DSplatOp::createShape(const KnobPagePtr& page)
{
    _soft = makeDouble(this, page, "soft_edge", "soft edge", 1, 0., 0., 1.,
                       "Inside of the shape: 0 = hard border, 1 = fades all the way to the middle.");
}

void
Solv3DSplatOp::createPlace(const KnobPagePtr& page)
{
    KnobButtonPtr b = AppManager::createKnob<KnobButton>( this, std::string("fit to the splats") );
    b->setName("fit");
    b->setHintToolTip( std::string("Puts the shape around the incoming splats (without the few that are far out).") );
    page->addKnob(b);
    _fit = b;
    _xf.create(this, page);
}

void
Solv3DSplatOp::showShape(double t, bool sphere, Scene* scene) const
{
    Prim& p = scene->define(primPath(), PrimType::Mesh);
    p.mesh = sphere ? makeSphere(0.5, 8, 16) : makeCube(1.);
    p.local = _xf.matrix(t);
    p.display = 1;
    p.render = 0;
    p.selectable = false;
    p.castShadow = p.receiveShadow = false;
    p.region = true;
    p.node = nodeName();
    p.attributes["purpose"] = "guide";
}

bool
Solv3DSplatOp::placeUntouched() const
{
    const KnobDoublePtr v[3] = { _xf.translate.lock(), _xf.rotate.lock(), _xf.scale.lock() };
    for (int i = 0; i < 3; ++i) {
        for (int d = 0; v[i] && d < 3; ++d) {
            if ( (v[i]->getValue(d) != (i == 2 ? 1. : 0.) ) || v[i]->isAnimated(d, ViewIdx(0)) ) {
                return false;
            }
        }
    }

    return true;
}

bool
Solv3DSplatOp::fitToSplats(double t, bool sphere)
{
    Scene in;
    inputScene(this, 0, t, &in);
    Vec3 lo(1e30, 1e30, 1e30), hi(-1e30, -1e30, -1e30);
    bool any = false;
    for (const auto& kv : in.prims()) {
        if (kv.second.mesh && kv.second.mesh->splats) {
            const Mat4 w = in.worldMatrix(kv.first);
            for (const Vec3& q : kv.second.mesh->points) {
                const Vec3 p = w.point(q);
                lo = Vec3( std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z) );
                hi = Vec3( std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z) );
                any = true;
            }
        }
    }
    if (!any) {
        return false;
    }
    const Vec3 c = (lo + hi) * 0.5, s = (hi - lo) * (sphere ? 1.7321 : 1.); // the sphere goes through the corners
    const double pos[3] = { c.x, c.y, c.z }, size[3] = { std::max(1e-4, s.x), std::max(1e-4, s.y), std::max(1e-4, s.z) };
    const KnobDoubleWPtr all[7] = { _xf.translate, _xf.scale, _xf.rotate, _xf.skew, _xf.pivot, _xf.pivotRotate, _xf.uniform };
    beginChanges();
    for (int i = 0; i < 7; ++i) {
        KnobDoublePtr k = all[i].lock();
        for (int d = 0; k && d < k->getDimension(); ++d) {
            k->setValue( i == 0 ? pos[d] : (i == 1 ? size[d] : (i == 6 ? 1. : 0.) ), ViewSpec::all(), d );
        }
    }
    endChanges();

    return true;
}

std::string
Solv3DSplatCrop::getPluginDescription() const
{
    return "Cuts Gaussian splats and cleans them up. A box or a sphere with a handle in the 3D view keeps or removes a part. "
           "With this node selected, the 'cut' button of the 3D view removes what is inside a rectangle you drag, from any side "
           "(Shift keeps only that, Ctrl brings it back). Clean up takes away loose bits, giant and nearly invisible splats. "
           "The file is never changed. Other geometry passes through.";
}

void
Solv3DSplatCrop::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "SplatCrop");
    const char* rg[3] = { "off", "keep inside", "remove inside" };
    _region = makeChoice(this, page, "region", "region", std::vector<std::string>(rg, rg + 3), 0,
                         "Keeps or removes what is inside the shape. Turned on for the first time, the shape goes around all the splats.", false);
    const char* sh[2] = { "box", "sphere" };
    _shape = makeChoice(this, page, "shape", "shape", std::vector<std::string>(sh, sh + 2), 0, "Shape of the region.");
    createShape(page);
    makeDivider(this, page, "cuts_divider");
    KnobStringPtr info = AppManager::createKnob<KnobString>( this, std::string("cuts_info") );
    info->setName("cuts_info");
    info->setAsLabel();
    info->setDefaultValue("Cuts by hand: 'cut' button in the bar of the 3D view.");
    info->setIsPersistent(false);
    info->setEvaluateOnChange(false);
    page->addKnob(info);
    const auto button = [&](const char* name, const char* label, const char* hint, bool newLine) {
        KnobButtonPtr b = AppManager::createKnob<KnobButton>( this, std::string(label) );
        b->setName(name);
        b->setHintToolTip( std::string(hint) );
        b->setAddNewLine(newLine);
        page->addKnob(b);

        return b;
    };
    _undoCut = button("remove_last", "remove last cut", "Takes back the last rectangle.", false);
    _clearCuts = button("clear_cuts", "clear cuts", "Takes back all the rectangles.", true);
    KnobStringPtr c = AppManager::createKnob<KnobString>( this, std::string("cuts") );
    c->setName("cuts");
    c->setAsMultiLine();
    c->setAnimationEnabled(false);
    c->setSecretByDefault(true);
    c->setHintToolTip( std::string("The rectangles drawn in the 3D view, one per line.") );
    page->addKnob(c);
    _cuts = c;
    KnobGroupPtr g = makeGroup(this, page, "clean_up", "Clean up", true);
    KnobIntPtr l = AppManager::createKnob<KnobInt>( this, std::string("loose bits") );
    l->setName("loose_bits");
    l->setDefaultValue(0);
    l->setMinimum(0);
    l->setDisplayMinimum(0);
    l->setDisplayMaximum(2000);
    l->setHintToolTip( std::string("Groups of fewer splats than this that touch nothing else go away (floating bits). 0 = off, try 200.") );
    g->addKnob(l);
    _loose = l;
    _largest = makeDouble(this, g, "largest", "largest size", 1, 0., 0., 10., "Splats larger than this go away (units of the scene). 0 = off.");
    _faintest = makeDouble(this, g, "faintest", "faintest", 1, 0., 0., 1., "Splats with less opacity than this go away. 0 = off.");
    makeDivider(this, page, "xform_divider");
    createPlace(page);
}

bool
Solv3DSplatCrop::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool mainThread)
{
    const KnobChoicePtr region = _region.lock();
    if ( ( k == _fit.lock().get() ) ||
         ( (k == region.get() ) && (reason == eValueChangedReasonUserEdited) && (region->getValue() != 0) && placeUntouched() ) ) {
        fitToSplats(time, _shape.lock()->getValue() == 1);

        return true;
    }
    if ( ( k == _undoCut.lock().get() ) || ( k == _clearCuts.lock().get() ) ) {
        std::vector<SplatCut> l = cutsFromText( _cuts.lock()->getValue() );
        if ( !l.empty() ) {
            const bool all = k == _clearCuts.lock().get();
            if (all) {
                l.clear();
            } else {
                l.pop_back();
            }
            changeCuts(cutsToText(l), all ? "clear cuts" : "remove last cut");
        }

        return true;
    }

    return Solv3DNode::knobChanged(k, reason, view, time, mainThread);
}

void
Solv3DSplatCrop::changeCuts(const std::string& text, const std::string& what)
{
    setTextWithUndo(this, _cuts.lock(), text, what);
}

void
Solv3DSplatCrop::addCut(int kind, const Mat4& clip, double x0, double y0, double x1, double y1)
{
    std::vector<SplatCut> l = cutsFromText( _cuts.lock()->getValue() );
    SplatCut c;
    c.kind = kind;
    c.clip = clip;
    c.x0 = std::min(x0, x1);
    c.x1 = std::max(x0, x1);
    c.y0 = std::min(y0, y1);
    c.y1 = std::max(y0, y1);
    l.push_back(c);
    changeCuts(cutsToText(l), kind == SplatCut::eKeep ? "keep splats" : (kind == SplatCut::eRestore ? "bring splats back" : "cut splats") );
}

void
Solv3DSplatCrop::buildScene(double t, Scene* scene)
{
    inputScene(this, 0, t, scene);
    SplatCrop clean, crop;
    clean.looseBelow = std::max( 0, _loose.lock()->getValueAtTime(t) );
    clean.largest = std::max( 0., _largest.lock()->getValueAtTime(t) );
    clean.faintest = std::max( 0., _faintest.lock()->getValueAtTime(t) );
    crop.region = _region.lock()->getValueAtTime(t);
    const bool sphere = _shape.lock()->getValueAtTime(t) == 1;
    crop.where.shape = sphere ? SplatRegion::eSphere : SplatRegion::eBox;
    crop.where.place = _xf.matrix(t);
    crop.where.soft = std::max( 0., std::min( 1., _soft.lock()->getValueAtTime(t) ) );
    const std::string cuts = _cuts.lock()->getValue();
    crop.cuts = cutsFromText(cuts);
    for (auto& kv : scene->prims()) {
        if (!kv.second.mesh || !kv.second.mesh->splats) {
            continue;
        }
        const Mat4 world = scene->worldMatrix(kv.first);
        const SplatsPtr in = kv.second.mesh->splats;
        SplatsPtr s = in;
        // clean up on its own: it takes the longest and does not change while the shape is moved
        if ( (clean.looseBelow > 0) || (clean.largest > 0.) || (clean.faintest > 0.) ) {
            HowText how("clean");
            how << (double)clean.looseBelow << clean.largest << clean.faintest;
            if (clean.largest > 0.) {
                how << world;
            }
            s = splatResults().get( s, how.o.str(), [&]() { return cropSplats(in, world, clean); } );
        }
        if ( crop.region || !crop.cuts.empty() ) {
            HowText how("crop");
            how << (double)crop.region << world;
            if (crop.region) {
                how << crop.where;
            }
            how.o << '\n' << cuts;
            const SplatsPtr from = s;
            s = splatResults().get( s, how.o.str(), [&]() { return cropSplats(from, world, crop); } );
        }
        if (s != in) {
            putSplats(&kv.second, s);
        }
    }
    if (crop.region) {
        showShape(t, sphere, scene);
    }
}

std::string
Solv3DSplatGrade::getPluginDescription() const
{
    return "Grades Gaussian splats: saturation, contrast, gain, offset, gamma, opacity, size and shine, on everything or only in a box or "
           "sphere with a soft edge (handle in the 3D view). The colours are graded in linear light. The file is never changed.";
}

void
Solv3DSplatGrade::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "SplatGrade");
    const auto colour = [&](const char* name, const char* label, double def, double lo, double hi, const char* hint) {
        KnobColorPtr c = AppManager::createKnob<KnobColor>( this, std::string(label), 3 );
        c->setName(name);
        c->setHintToolTip( std::string(hint) );
        for (int d = 0; d < 3; ++d) {
            c->setDefaultValue(def, d);
            c->setDisplayMinimum(lo, d);
            c->setDisplayMaximum(hi, d);
        }
        page->addKnob(c);

        return c;
    };
    _saturation = makeDouble(this, page, "saturation", "saturation", 1, 1., 0., 4., "0 = grey.");
    _contrast = makeDouble(this, page, "contrast", "contrast", 1, 1., 0., 4., "Around 18% grey.");
    _gamma = colour("gamma", "gamma", 1., 0.2, 5., "Higher = brighter middle tones.");
    _gain = colour("gain", "gain", 1., 0., 4., "Multiplies the colours.");
    _offset = colour("offset", "offset", 0., -1., 1., "Adds to the colours.");
    makeDivider(this, page, "splat_divider");
    _opacity = makeDouble(this, page, "opacity", "opacity", 1, 1., 0., 1., "Strength of the splats.");
    _size = makeDouble(this, page, "size", "splat size", 1, 1., 0., 2., "Size of every splat.");
    _shine = makeDouble(this, page, "shine", "shine", 1, 1., 0., 2., "Strength of the colours that change with the direction they are seen from.");
    makeDivider(this, page, "region_divider");
    const char* rg[3] = { "everything", "box", "sphere" };
    _region = makeChoice(this, page, "region", "region", std::vector<std::string>(rg, rg + 3), 0,
                         "Where the grade works. The shape has a handle in the 3D view; used for the first time, it goes around all the splats.", false);
    _invert = makeBool(this, page, "outside", "outside", false, "Works outside of the shape instead of inside.");
    createShape(page);
    makeDivider(this, page, "xform_divider");
    createPlace(page);
}

bool
Solv3DSplatGrade::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool mainThread)
{
    const KnobChoicePtr region = _region.lock();
    if ( ( k == _fit.lock().get() ) ||
         ( (k == region.get() ) && (reason == eValueChangedReasonUserEdited) && (region->getValue() != 0) && placeUntouched() ) ) {
        fitToSplats(time, region->getValue() == 2);

        return true;
    }

    return Solv3DNode::knobChanged(k, reason, view, time, mainThread);
}

void
Solv3DSplatGrade::buildScene(double t, Scene* scene)
{
    inputScene(this, 0, t, scene);
    const auto rgb = [&](const KnobColorWPtr& w) {
        KnobColorPtr k = w.lock();

        return Vec3( k->getValueAtTime(t, 0), k->getValueAtTime(t, 1), k->getValueAtTime(t, 2) );
    };
    SplatGrade g;
    const int region = _region.lock()->getValueAtTime(t);
    g.where.shape = region == 2 ? SplatRegion::eSphere : (region == 1 ? SplatRegion::eBox : SplatRegion::eAll);
    g.where.place = _xf.matrix(t);
    g.where.soft = std::max( 0., std::min( 1., _soft.lock()->getValueAtTime(t) ) );
    g.where.invert = region && _invert.lock()->getValueAtTime(t);
    g.saturation = _saturation.lock()->getValueAtTime(t);
    g.contrast = _contrast.lock()->getValueAtTime(t);
    g.gain = rgb(_gain);
    g.offset = rgb(_offset);
    g.gamma = rgb(_gamma);
    g.opacity = std::max( 0., _opacity.lock()->getValueAtTime(t) );
    g.size = std::max( 0., _size.lock()->getValueAtTime(t) );
    g.shine = std::max( 0., _shine.lock()->getValueAtTime(t) );
    HowText values("grade");
    values << g.saturation << g.contrast << g.gain << g.offset << g.gamma << g.opacity << g.size << g.shine;
    HowText none("grade");
    none << 1. << 1. << Vec3(1, 1, 1) << Vec3() << Vec3(1, 1, 1) << 1. << 1. << 1.;
    if ( values.o.str() != none.o.str() ) {
        for (auto& kv : scene->prims()) {
            if (!kv.second.mesh || !kv.second.mesh->splats) {
                continue;
            }
            const Mat4 world = scene->worldMatrix(kv.first);
            const SplatsPtr in = kv.second.mesh->splats;
            const bool linear = kv.second.mesh->splatSpace == 2;
            HowText how("");
            how.o << values.o.str();
            how << (linear ? 1. : 0.);
            if (region) {
                how << g.where << world;
            }
            putSplats( &kv.second, splatResults().get( in, how.o.str(), [&]() { return gradeSplats(in, world, g, linear); } ) );
        }
    }
    if (region) {
        showShape(t, region == 2, scene);
    }
}

// ============================================================================ Particles3D
double
Solv3DParticles::at(Number n, double t) const
{
    return _d[n].lock()->getValueAtTime(t);
}

std::string
Solv3DParticles::getInputLabel(int i) const
{
    const char* n[eImg] = { "geo", "cam", "collide", "forces" };

    return i < eImg ? std::string(n[std::max(0, i)]) : std::string("img") + (char)( '1' + std::min(P3::kSprites - 1, i - eImg) );
}

std::string
Solv3DParticles::getInputHint(int i) const
{
    const char* n[eImg] = { "Geometry that the particles come out of (emit from: geometry).",
                            "Camera of the shot: 'around the camera' fills the space in front of it.",
                            "Geometry that the particles hit (collide with). It can move and change its shape: it pushes them then. A simple stand-in is much faster than a heavy character.",
                            "Force nodes (ForceVortex, ForceAttract ...), chained one after the other. The particles are followed from their birth then: slower with many of them or a long life." };

    return i < eImg ? n[std::max(0, i)] : "Your own picture for the particles (shape: image). Every particle takes one of the connected ones.";
}

std::string
Solv3DParticles::getPluginDescription() const
{
    return "Dust, snow, rain, sparks, embers, ash, smoke puffs and debris in the 3D scene. Choose a preset, then change it. They fill the space "
           "in front of the camera, or come out of a point, a box, a sphere or geometry, and can hit the ground and geometry that moves: they bounce, slide, stick or splash. "
           "Nothing has to be calculated beforehand: every frame is made on its own. Connect it to a Scene with everything else: ScanlineRender "
           "puts them in front of and behind surfaces and splats, with motion blur, depth, motion vectors and deep; its AOVs page has passes for life, age, "
           "speed, id mattes and more. Values are: the value, times something random between two numbers, times a ramp over the life. "
           "For particles straight on a plate use Particles2D.";
}

void
Solv3DParticles::initializeKnobs()
{
    const P3::Preset& d = P3::preset(true, 0);
    KnobPagePtr page = makePage(this, "Particles3D");
    std::vector<std::string> names(1, "choose a preset");
    for (int i = 0; i < P3::kPresets; ++i) { names.push_back(P3::preset(true, i).name); }
    KnobChoicePtr preset = makeChoice(this, page, "preset", "preset", names, 0, "Sets everything below for this kind of particles. Change what you like afterwards. "
                                      "The sizes are for scenes in centimetres.");
    preset->setEvaluateOnChange(false);
    _preset = preset;
    const char* fr[5] = { "around the camera", "point", "box", "sphere", "geometry" };
    _from = makeChoice(this, page, "from", "emit from", std::vector<std::string>(fr, fr + 5), 0,
                       "around the camera: always there, everywhere in front of the camera input (dust, snow, rain); without a camera around the transform below. "
                       "point, box, sphere: the shape has a handle in the 3D view. geometry: the surface of the geo input.");
    const auto num = [&](Number n, const auto& parent, const char* name, const char* label, const char* hint, double def, double lo, double hi, bool least, bool animated = true) {
        KnobDoublePtr k = makeDouble(this, parent, name, label, 1, def, lo, hi, hint);
        if (least) { k->setMinimum(0.); }
        if (!animated) { k->setAnimationEnabled(false); }
        _d[n] = k;
    };
    num(eAmount, page, "amount", "amount", "How many are seen at the same time (about). Around the camera: in the whole area.", d.amount, 0., 20000., true);
    num(eArea, page, "area", "area size", "Around the camera: size of the space that is filled. Smaller = denser and closer.", 600., 10., 3000., true, false);
    num(eSize, page, "size", "size", "Radius (units of the scene).", d.size, 0., 10., true);
    const auto random = [&](Spans n, const auto& parent, const char* name, const char* label, const char* hint, double a, double b, double lo, double hi) {
        KnobDoublePtr k = makeDouble(this, parent, name, label, 2, 1., lo, hi, (std::string(hint) + " Every particle keeps its own.").c_str());
        k->setDefaultValue(a, 0);
        k->setDefaultValue(b, 1);
        k->setDimensionName(0, "min");
        k->setDimensionName(1, "max");
        _span[n] = k;

        return k;
    };
    const char* times = "Times something between these two.";
    random(eSizeSpan, page, "size_random", "size random", times, 1. - d.sizeVary, 1. + d.sizeVary, 0., 3.);
    num(eOpacity, page, "opacity", "opacity", "How much they cover. 0 = not seen.", d.opacity, 0., 1., true);
    random(eOpacitySpan, page, "opacity_random", "opacity random", times, 1., 1., 0., 1.);

    KnobGroupPtr g = makeGroup(this, page, "motion", "motion", true);
    const auto vec = [&](const char* name, const char* label, const char* hint, double x, double y, double z, double range) {
        KnobDoublePtr k = makeDouble(this, g, name, label, 3, 0., -range, range, hint);
        k->setDefaultValue(x, 0);
        k->setDefaultValue(y, 1);
        k->setDefaultValue(z, 2);

        return k;
    };
    _direction = vec("direction", "direction", "Where they fly to. It turns with the shape.", d.direction[0], d.direction[1], d.direction[2], 1.);
    _normal = makeBool(this, g, "away_from_surface", "away from the surface", true, "Geometry: they leave it straight out, instead of in the direction.");
    num(eSpread, g, "spread", "spread", "Degrees around the direction. 180 = everywhere.", d.spread, 0., 180., true);
    num(eSpeed, g, "speed", "speed", "Units per frame, when they come out. Around the camera: animate the wind instead.", d.speed, 0., 40., true);
    random(eSpeedSpan, g, "speed_random", "speed random", times, 1. - d.speedVary, 1. + d.speedVary, 0., 3.);
    num(eGravity, g, "gravity", "gravity", "Pulls them down (units per frame, more every frame). Real for 24 frames per second and centimetres: 1.7. Below 0: they rise.", d.gravity, -1., 2., false, false);
    num(eDrag, g, "air_drag", "air drag", "Slows them down. 0.03 = light, 0.2 = they stop soon.", d.drag, 0., 0.3, true, false);
    _wind = vec("wind", "wind", "Units per frame. Can be animated: gusts.", 0., 0., 0., 10.);
    num(eTurbulence, g, "turbulence", "turbulence", "How far the air pushes them around (units).", d.turbulence, 0., 100., true);
    random(eTurbulenceSpan, g, "turbulence_random", "turbulence random", times, 1., 1., 0., 3.);
    num(eTurbulenceSize, g, "turbulence_size", "turbulence size", "Size of the swirls (units).", d.turbulenceSize, 1., 500., true, false);
    num(eTurbulenceSpeed, g, "turbulence_speed", "turbulence speed", "How fast the swirls change.", d.turbulenceSpeed, 0., 0.1, true, false);
    num(eInherit, g, "inherit_motion", "inherit motion", "Part of the speed of the moving shape that they take along: sparks of something that drives by.", 0., 0., 1., false, false);

    g = makeGroup(this, page, "life_group", "life", false);
    num(eLife, g, "life", "life", "Frames that a particle lives.", d.life, 1., 200., true, false);
    random(eLifeSpan, g, "life_random", "life random", times, 1. - d.lifeVary, 1. + d.lifeVary, 0., 3.)->setAnimationEnabled(false);
    num(eStart, g, "first_frame", "first frame", "Frame of the first particle.", 1., 1., 200., false, false);
    _before = makeBool(this, g, "already_going", "already going", true, "They were there before the first frame.");
    _before.lock()->setAnimationEnabled(false);
    KnobIntPtr b = AppManager::createKnob<KnobInt>( this, std::string("burst") );
    b->setName("burst");
    b->setDefaultValue(0);
    b->setMinimum(0);
    b->setDisplayMinimum(0);
    b->setDisplayMaximum(2000);
    b->setAnimationEnabled(false);
    b->setHintToolTip( std::string("That many at once at the first frame: hits, explosions. Set the amount to 0 for only the burst.") );
    g->addKnob(b);
    _burst = b;
    g = makeGroup(this, page, "look", "look", true);
    const char* sh[7] = { "soft dot", "disc", "bokeh", "flake", "smoke", "debris", "image" };
    _shape = makeChoice(this, g, "shape", "shape", std::vector<std::string>(sh, sh + 7), 0, "They always face the camera. image: the img inputs. The 3D view shows soft dots.");
    const auto colour = [&](const char* name, const char* label, const char* hint) {
        KnobColorPtr c = AppManager::createKnob<KnobColor>( this, std::string(label), 3 );
        c->setName(name);
        c->setHintToolTip( std::string(hint) );
        for (int i = 0; i < 3; ++i) { c->setDefaultValue(d.colour[i], i); }
        g->addKnob(c);

        return c;
    };
    _colour = colour("colour", "colour", "Linear. Above 1 = bright enough to glow.");
    _colourEnd = colour("colour_end", "colour at the end", "It changes to this one along the life. The same as the colour: no change.");
    num(eHue, g, "hue", "hue", "Turns the colours, of images too (degrees).", 0., -180., 180., false);
    random(eHueSpan, g, "hue_random", "hue random", "Adds something between these two (degrees).", 0., 0., -180., 180.);
    num(eSaturation, g, "saturation", "saturation", "0 = grey.", 1., 0., 2., true);
    random(eSaturationSpan, g, "saturation_random", "saturation random", times, 1., 1., 0., 2.);
    num(eValue, g, "value", "value", "Brightness.", 1., 0., 2., true);
    random(eValueSpan, g, "value_random", "value random", times, 1. - d.colourVary, 1. + d.colourVary, 0., 2.);
    num(eGlow, g, "glow", "glow", "0 = they cover what is behind them (ash, snow). 1 = they only add light (sparks).", d.glow, 0., 1., true);
    num(eLit, g, "lit", "lit by the scene", "0 = the colours as they are. 1 = the colours times the lights of the scene, with their shadows.", 0., 0., 1., true);
    num(eFlicker, g, "flicker", "flicker", "How much their brightness goes up and down. 0 = steady.", d.flicker, 0., 1., true);
    num(eShutter, g, "motion_blur", "motion blur", "How long the shutter is open, in frames. When the motion blur of ScanlineRender is on, its own shutter is used instead.", 0.5, 0., 2., true);
    num(eStreak, g, "streak", "streak", "Makes them longer the way they fly (frames), without getting weaker: rain, sparks.", d.streak, 0., 2., true);
    KnobBoolPtr cast = makeBool(this, g, "cast_shadow", "cast shadow", false, "Thick clouds of them (smoke) throw shadows. Needs a light with shadows on.");
    _geo.castShadow = cast;

    g = makeGroup(this, page, "sprites", "sprites", false);
    for (int i = 0; i < P3::kSprites; ++i) {
        const std::string n(1, (char)('1' + i));
        KnobDoublePtr k = makeDouble(this, g, ("image_amount" + n).c_str(), ("img" + n + " amount").c_str(), 1, 1., 0., 5., "How many particles show this image, compared with the others. 0 = none.");
        k->setMinimum(0.);
        k->setSecretByDefault(true);    // shown when the input is connected (Node::onInputChanged)
        _weight[i] = k;
    }
    const char* pl[4] = { "timeline", "from birth", "from a random frame", "one random frame" };
    _play = makeChoice(this, g, "play", "play", std::vector<std::string>(pl, pl + 4), 0,
                       "For image sequences. timeline: all show the frame of the timeline. from birth: every particle plays it from its first frame. "
                       "from a random frame: every one begins somewhere else. one random frame: a still, another one for every particle. Long sequences need memory.");
    const auto whole = [&](const char* name, const char* label, int def) {
        KnobIntPtr k = AppManager::createKnob<KnobInt>( this, std::string(label) );
        k->setName(name);
        k->setDefaultValue(def);
        k->setDisplayMinimum(0);
        k->setDisplayMaximum(200);
        k->setAnimationEnabled(false);
        k->setHintToolTip( std::string("Frames of the sequences.") );
        g->addKnob(k);

        return k;
    };
    _firstImage = whole("first_image", "first image frame", 1);
    _lastImage = whole("last_image", "last image frame", 50);
    _loop = makeBool(this, g, "loop", "loop", true, "Begins again after the last frame. Off: it stays on it.");
    num(eWidth, g, "width", "width", "Times the size.", 1., 0., 3., true);
    random(eWidthSpan, g, "width_random", "width random", times, 1., 1., 0., 3.);
    num(eHeight, g, "height", "height", "Times the size.", 1., 0., 3., true);
    random(eHeightSpan, g, "height_random", "height random", times, 1., 1., 0., 3.);
    _flipH = makeBool(this, g, "random_flip", "random flip", false, "Mirrors half of them.");
    _flipV = makeBool(this, g, "random_flop", "random flop", false, "Turns half of them upside down.");
    num(eRotation, g, "rotation", "rotation", "Degrees.", 0., -180., 180., false);
    random(eRotationSpan, g, "rotation_random", "rotation random", "Adds something between these two (degrees).", 0., 360., -360., 360.);
    num(eSpin, g, "spin", "spin", "Degrees per frame.", d.spin, 0., 45., false, false);
    random(eSpinSpan, g, "spin_random", "spin random", times, -1., 1., -1., 1.);
    _align = makeBool(this, g, "align", "align with the motion", false, "The top of the picture points to where it flies. The rotation is added.");
    _pivot = makeDouble(this, g, "sprite_pivot", "sprite pivot", 2, 0., -1., 1.,
                        "Point of the picture that sits on the particle and that it turns around: 0, 0 = the middle, 0, -1 = the middle of its lower side.");
    _offset = vec("position", "position", "Moves the place where they are born (units).", 0., 0., 0., 100.);
    _offsetRandom = vec("position_random", "position random", "Up to this far away from there, to both sides (units).", 0., 0., 0., 100.);

    g = makeGroup(this, page, "ramps", "ramps", false);
    {
        std::vector<std::string> values, shapes;
        for (int i = 0; i < P3::eRamps; ++i) { values.push_back( P3::rampName(i) ); }
        for (int i = 0; i < P3::kReadyRamps; ++i) { shapes.push_back( P3::readyRampName(i) ); }
        KnobChoicePtr of = makeChoice(this, g, "ramp_of", "ready ramp for", values, 0, "Which value gets it.", false);
        KnobChoicePtr sh = makeChoice(this, g, "ramp_shape", "", shapes, 1, "The ramp.", false);
        of->setEvaluateOnChange(false);
        sh->setEvaluateOnChange(false);
        _rampOf = of;
        _rampShape = sh;
        KnobButtonPtr k = AppManager::createKnob<KnobButton>( this, std::string("set") );
        k->setName("ramp_set");
        k->setHintToolTip( std::string("Puts the ready ramp on the curve 'over life' of that value.") );
        g->addKnob(k);
        _rampSet = k;
    }
    static const double tones[P3::eRamps][3] = { { .9, .9, .9 }, { .9, .6, .3 }, { .9, .8, .3 }, { .6, .6, .6 }, { .3, .8, .9 }, { .5, .6, 1. }, { .4, .85, .5 }, { 1., .4, .8 }, { .8, .4, 1. }, { 1., 1., .6 } };
    for (int q = 0; q < 2; ++q) {
        if (q == 1) { num(eRampFrames, g, "ramp_frames", "age ramp length", "Frames from the left to the right side of the curve 'over age'.", 100., 1., 200., true, false); }
        KnobParametricPtr k = AppManager::createKnob<KnobParametric>( this, std::string(q ? "over age" : "over life"), (int)P3::eRamps );
        k->setName(q ? "ramp_age" : "ramp_life");
        k->setHintToolTip( std::string(q ? "The same, but over the frames since the birth: all particles change at the same age, however long they live."
                                         : "Left = birth, right = end of the life. Every value is multiplied by its curve; hue is added (1 = once around the colour wheel).")
                           + " Flat curves change nothing. Around the camera: with a ramp the particles live, fade out and come back somewhere else." );
        k->setParametricRange(0., 1.);
        for (int i = 0; i < P3::eRamps; ++i) {
            k->setDimensionName( i, P3::rampName(i) );
            k->setCurveColor(i, tones[i][0], tones[i][1], tones[i][2]);
            k->setMinimum(i == P3::eRampHue ? -1e6 : 0., i);
            k->setMaximum(1e6, i);
            k->setDisplayMinimum(i == P3::eRampHue ? -1. : 0., i);
            k->setDisplayMaximum(2., i);
        }
        g->addKnob(k);
        _ramps[q] = k;
        for (int i = 0; i < P3::eRamps; ++i) { setCurve(q, i, P3::Points()); }
        k->setDefaultCurvesFromCurves();
    }

    g = makeGroup(this, page, "collide_group", "collide", false);
    const char* co[4] = { "nothing", "ground", "collide input", "ground and collide input" };
    _collide = makeChoice(this, g, "collide", "collide with", std::vector<std::string>(co, co + 4), 0,
                          "The collide input can be animated and can change its shape: a character, a car. Around the camera nothing falls below a roof then.");
    const char* hi[4] = { "bounce", "slide", "stick", "disappear" };
    _hit = makeChoice(this, g, "on_hit", "on hit", std::vector<std::string>(hi, hi + 4), 0, "What they do. stick: they go along with what they lie on (snow). disappear: for rain, with a splash.");
    num(eGround, g, "ground_height", "ground height", "Height of the ground (y, scene units).", 0., -100., 100., false, false);
    num(eBounce, g, "bounce", "bounce", "Part of the speed that is left.", 0.4, 0., 1., true, false);
    num(eFriction, g, "friction", "friction", "How much the surface slows them down.", 0.3, 0., 1., true, false);
    num(eSplash, g, "splash", "splash", "How many drops fly off where a particle hits something for the first time. 0 = none. They look like the particle.", 0., 0., 20., true, false);
    num(eSplashSpeed, g, "splash_speed", "splash speed", "Units per frame.", 3., 0., 20., true, false);
    num(eSplashSize, g, "splash_size", "splash size", "Times the size of the particle.", 0.4, 0., 2., true, false);
    num(eSplashLife, g, "splash_life", "splash life", "Frames.", 8., 1., 50., true, false);
    num(eSplashGravity, g, "splash_gravity", "splash gravity", "Pulls the drops down.", 0.5, 0., 3., false, false);
    KnobIntPtr s = AppManager::createKnob<KnobInt>( this, std::string("seed") );
    s->setName("seed");
    s->setDefaultValue(1);
    s->setDisplayMinimum(0);
    s->setDisplayMaximum(100);
    s->setAnimationEnabled(false);
    s->setHintToolTip( std::string("Another number, other particles.") );
    page->addKnob(s);
    _seed = s;
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page);
    _geo.createDisplay(this);
    refresh();
}

bool
Solv3DParticles::images() const
{
    for (int i = 0; i < P3::kSprites; ++i) { if ( getInput(eImg + i) ) { return true; } }

    return false;
}

void
Solv3DParticles::setCurve(int which, int ramp, const std::vector<std::pair<double, double> >& points)
{
    const KnobParametricPtr k = _ramps[which].lock();
    const P3::Points p = points.empty() ? P3::readyRamp(0, ramp) : points;
    StatusEnum st = k->deleteAllControlPoints(eValueChangedReasonPluginEdited, ramp);
    for (const std::pair<double, double>& q : p) { st = k->addControlPoint(eValueChangedReasonPluginEdited, ramp, q.first, q.second); }
    (void)st;
}

void
Solv3DParticles::refresh()
{
    const int from = _from.lock()->getValue();
    const bool around = from == ParticleSettings::eAround;
    const Number born[3] = { eGravity, eDrag, eInherit };
    for (Number n : born) { _d[n].lock()->setAllDimensionsEnabled(!around); }
    _d[eArea].lock()->setAllDimensionsEnabled(around);
    _burst.lock()->setAllDimensionsEnabled(!around);
    _offset.lock()->setAllDimensionsEnabled(!around);
    _offsetRandom.lock()->setAllDimensionsEnabled(!around);
    const bool image = _shape.lock()->getValue() == P3::eImage, film = image && (_play.lock()->getValue() != P3::ePlayNow);
    for (int i = 0; i < P3::kSprites; ++i) { _weight[i].lock()->setAllDimensionsEnabled(image); }
    _play.lock()->setAllDimensionsEnabled(image);
    _firstImage.lock()->setAllDimensionsEnabled(film);
    _lastImage.lock()->setAllDimensionsEnabled(film);
    _loop.lock()->setAllDimensionsEnabled(film && (_play.lock()->getValue() != P3::ePlayStill));
    _normal.lock()->setAllDimensionsEnabled(from == ParticleSettings::eSurface);
    _direction.lock()->setAllDimensionsEnabled( (from != ParticleSettings::eSurface) || !_normal.lock()->getValue() );
    const int c = _collide.lock()->getValue();
    const int how = _hit.lock()->getValue();
    const bool hits = c != 0, splash = hits && (_d[eSplash].lock()->getValue() > 0.);
    _hit.lock()->setAllDimensionsEnabled(hits);
    _d[eGround].lock()->setAllDimensionsEnabled( hits && (c & 1) );
    _d[eBounce].lock()->setAllDimensionsEnabled( hits && (how == P3::eHitBounce) );
    _d[eFriction].lock()->setAllDimensionsEnabled( hits && ( (how == P3::eHitBounce) || (how == P3::eHitSlide) ) );
    _d[eSplash].lock()->setAllDimensionsEnabled(hits);
    const Number drops[4] = { eSplashSpeed, eSplashSize, eSplashLife, eSplashGravity };
    for (Number n : drops) { _d[n].lock()->setAllDimensionsEnabled(splash); }
}

void
Solv3DParticles::usePreset(int i)
{
    const P3::Preset& p = P3::preset(true, i);
    beginChanges();
    if (p.from == 0) {
        _from.lock()->setValue( (int)ParticleSettings::eAround );
    } else {
        if (_from.lock()->getValue() == ParticleSettings::eAround) {
            _from.lock()->setValue( getInput(eGeo) ? (int)ParticleSettings::eSurface : (int)ParticleSettings::eSphere );
        }
        _xf.uniform.lock()->setValue(p.area * 2.);
    }
    const std::pair<Number, double> v[] = { { eAmount, p.amount }, { eSize, p.size }, { eWidth, 1. }, { eHeight, 1. }, { eOpacity, p.opacity }, { eSpread, p.spread }, { eSpeed, p.speed },
                                            { eGravity, p.gravity }, { eDrag, p.drag }, { eTurbulence, p.turbulence }, { eTurbulenceSize, p.turbulenceSize }, { eTurbulenceSpeed, p.turbulenceSpeed },
                                            { eLife, p.life }, { eHue, 0. }, { eSaturation, 1. }, { eValue, 1. }, { eGlow, p.glow }, { eFlicker, p.flicker }, { eRotation, 0. }, { eSpin, p.spin },
                                            { eStreak, p.streak } };
    const std::pair<Spans, P3::Span> r[] = { { eSizeSpan, P3::Span(1. - p.sizeVary, 1. + p.sizeVary) }, { eWidthSpan, P3::Span() }, { eHeightSpan, P3::Span() }, { eOpacitySpan, P3::Span() },
                                             { eLifeSpan, P3::Span(1. - p.lifeVary, 1. + p.lifeVary) }, { eSpeedSpan, P3::Span(1. - p.speedVary, 1. + p.speedVary) }, { eTurbulenceSpan, P3::Span() },
                                             { eRotationSpan, P3::Span(0., 360.) }, { eSpinSpan, P3::Span(-1., 1.) }, { eHueSpan, P3::Span(0., 0.) }, { eSaturationSpan, P3::Span() },
                                             { eValueSpan, P3::Span(1. - p.colourVary, 1. + p.colourVary) } };
    for (const std::pair<Spans, P3::Span>& e : r) {
        _span[e.first].lock()->setValue(e.second.lo, ViewSpec::all(), 0);
        _span[e.first].lock()->setValue(e.second.hi, ViewSpec::all(), 1);
    }
    for (int k = 0; k < P3::eRamps; ++k) {
        setCurve( 0, k, P3::presetRamp(p, k) );
        setCurve( 1, k, P3::Points() );
    }
    for (const std::pair<Number, double>& e : v) { _d[e.first].lock()->setValue(e.second); }
    for (int k = 0; k < 3; ++k) {
        _direction.lock()->setValue(p.direction[k], ViewSpec::all(), k);
        _wind.lock()->setValue(0., ViewSpec::all(), k);
        _colour.lock()->setValue(p.colour[k], ViewSpec::all(), k);
        _colourEnd.lock()->setValue(p.colourEnd[k], ViewSpec::all(), k);
    }
    if ( !images() ) { _shape.lock()->setValue(p.shape); }
    // weather is there already, hits begin
    _before.lock()->setValue( (p.from == 0) || (p.gravity <= 0.) );
    endChanges();
    refresh();
}

bool
Solv3DParticles::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool mainThread)
{
    if ( k == _preset.lock().get() ) {
        if ( (reason == eValueChangedReasonUserEdited) && (_preset.lock()->getValue() > 0) ) {
            usePreset(_preset.lock()->getValue() - 1);
        }

        return true;
    }
    if ( k == _rampSet.lock().get() ) {
        const int ramp = _rampOf.lock()->getValue();
        setCurve( 0, ramp, P3::readyRamp(_rampShape.lock()->getValue(), ramp) );

        return true;
    }
    if ( ( k == _from.lock().get() ) && (reason == eValueChangedReasonUserEdited) && (_from.lock()->getValue() != ParticleSettings::eAround) ) {
        // they are born and die now: softly, when nothing else was set
        bool flat = true;
        for (int i = 0; i <= 8; ++i) {
            double y = 1.;
            if (_ramps[0].lock()->getValue(P3::eRampOpacity, i / 8., &y) == eStatusOK) { flat = flat && (y == 1.); }
        }
        if (flat) { setCurve( 0, P3::eRampOpacity, P3::readyRamp(4, P3::eRampOpacity) ); }
    }
    if ( ( k == _shape.lock().get() ) || ( k == _play.lock().get() ) || ( k == _from.lock().get() ) || ( k == _collide.lock().get() ) || ( k == _hit.lock().get() ) || ( k == _d[eSplash].lock().get() ) || ( k == _normal.lock().get() ) ) {
        refresh();

        return true;
    }

    return Solv3DNode::knobChanged(k, reason, view, time, mainThread);
}

// a new collide input is used right away. Not called while a project loads
void
Solv3DParticles::onInputChanged(int inputNo)
{
    if (inputNo == eCollide) {
        const KnobChoicePtr k = _collide.lock();
        const int now = k ? k->getValue() : 0, then = getInput(eCollide) ? now | 2 : now & 1;
        if (k && (then != now)) {
            k->setValue(then);
            refresh();
        }
    }
}

// surface of a 3D input at a frame, kept for a while. Inputs that do not move: once
ParticleSurfacePtr
Solv3DParticles::surfaceOf(int input, double frame, double first)
{
    const EffectInstancePtr in = getInput(input);
    if (!in) {
        return ParticleSurfacePtr();
    }
    Surface s;
    s.hash = in->getHash();
    s.input = input;
    s.frame = in->isFrameVaryingOrAnimated_Recursive() ? frame : first;
    std::lock_guard<std::mutex> l(_surfaceMutex);
    for (std::list<Surface>::iterator it = _surfaces.begin(); it != _surfaces.end(); ++it) {
        if ( (it->hash == s.hash) && (it->input == input) && (it->frame == s.frame) ) {
            _surfaces.splice(_surfaces.begin(), _surfaces, it);

            return _surfaces.front().surface;
        }
    }
    Scene scene;
    if ( inputScene(this, input, s.frame, &scene) ) {
        s.surface = ParticleSurface::make(scene, input == eCollide);
    }
    _surfaces.push_front(s);
    // by size: the newest ones, up to 6 million triangles
    size_t n = 0, count = 0;
    for (std::list<Surface>::iterator it = _surfaces.begin(); it != _surfaces.end(); ++it) {
        n += it->surface ? it->surface->tris.size() : 0;
        if ( (++count > 2) && ( (n > 6000000) || (count > 1000) ) ) {
            _surfaces.erase( it, _surfaces.end() );
            break;
        }
    }

    return s.surface;
}

// the collide input from one time to another
void
Solv3DParticles::wallsOf(double from, double to, ParticleWalls* walls)
{
    const EffectInstancePtr in = getInput(eCollide);
    if (!in) {
        return;
    }
    const U64 hash = in->getHash();
    std::vector<Piece> all;
    if ( !in->isFrameVaryingOrAnimated_Recursive() ) {
        Piece p = { hash, 0., 0., surfaceOf(eCollide, from, from), ParticleSurfacePtr(), MovingSurfacePtr() };
        p.b = p.a;
        all.push_back(p);
    } else {
        // every frame. Heavy ones: every second, third ... , straight between them
        const ParticleSurfacePtr one = surfaceOf(eCollide, std::floor(to), from);
        const double tris = one ? (double)one->tris.size() : 0.;
        const double step = std::max( 1., std::ceil( tris * (to - from) / 3e6 ) );
        walls->step = step;
        walls->first = std::floor(from / step) * step;
        ParticleSurfacePtr last;
        for (double f = walls->first;; f += step) {
            ParticleSurfacePtr now = surfaceOf(eCollide, f, from);
            // it stands still for a while
            if ( last && now && (last != now) && ( last->tris.size() == now->tris.size() ) ) {
                bool same = true;
                for (size_t i = 0; same && ( i < now->tris.size() ); ++i) { same = std::memcmp( now->tris[i].v, last->tris[i].v, sizeof(now->tris[i].v) ) == 0; }
                if (same) { now = last; }
            }
            if (f > walls->first) {
                Piece p = { hash, f - step, step, last, now, MovingSurfacePtr() };
                all.push_back(p);
            }
            last = now;
            if (f >= to) {
                break;
            }
        }
    }
    std::lock_guard<std::mutex> l(_pieceMutex);
    std::vector<size_t> todo;
    for (size_t i = 0; i < all.size(); ++i) {
        if (!all[i].a) {
            continue;
        }
        for (std::list<Piece>::iterator it = _pieces.begin(); it != _pieces.end(); ++it) {
            if ( (it->hash == hash) && (it->from == all[i].from) && (it->step == all[i].step) ) {
                all[i].piece = it->piece;
                _pieces.erase(it);
                break;
            }
        }
        if (!all[i].piece) { todo.push_back(i); }
    }
    std::atomic<size_t> next(0);
    const auto work = [&]() {
        for (size_t i = next++; i < todo.size(); i = next++) {
            Piece& p = all[todo[i]];
            p.piece = std::make_shared<MovingSurface>(p.a, p.b);
        }
    };
    std::vector<std::thread> threads;
    for (size_t i = 1; i < std::min( todo.size(), (size_t)std::max( 1u, std::thread::hardware_concurrency() ) ); ++i) { threads.push_back( std::thread(work) ); }
    work();
    for (std::thread& q : threads) { q.join(); }
    for (Piece& p : all) {
        walls->parts.push_back(p.piece);
        // the surfaces have their own list
        p.a.reset();
        p.b.reset();
        if (p.piece) { _pieces.push_front(p); }
    }
    size_t n = 0, count = 0;
    for (std::list<Piece>::iterator it = _pieces.begin(); it != _pieces.end(); ++it) {
        n += it->piece->count();
        if ( (++count > all.size() + 1) && (n > 6000000) ) {
            _pieces.erase( it, _pieces.end() );
            break;
        }
    }
}

void
Solv3DParticles::buildScene(double t, Scene* scene)
{
    ParticleSettings s;
    s.from = _from.lock()->getValueAtTime(t);
    const auto vec = [](const KnobDoublePtr& k, double f) { return Vec3( k->getValueAtTime(f, 0), k->getValueAtTime(f, 1), k->getValueAtTime(f, 2) ); };
    const Mat4 here = _xf.matrix(t);
    s.width = std::max( 1e-3, at(eArea, t) );
    s.centre = here.point( Vec3() );
    if (s.from == ParticleSettings::eAround) {
        Scene cs;
        if ( inputScene(this, eCam, t, &cs) ) {
            const std::string path = cs.firstCamera();
            if ( !path.empty() ) {
                const Mat4 w = cs.worldMatrix(path);
                s.eye = w.point( Vec3() );
                s.hasEye = true;
                s.centre = s.eye + normalize( w.vector( Vec3(0, 0, -1) ) ) * (s.width * 0.42);
            }
        }
    }
    s.place = [this](double f) { return _xf.matrix(f); };
    s.inherit = at(eInherit, t);
    s.fromSurface = _normal.lock()->getValueAtTime(t);
    const auto span = [&](Spans n, double f) { const KnobDoublePtr k = _span[n].lock(); return P3::Span( k->getValueAtTime(f, 0), k->getValueAtTime(f, 1) ); };
    s.leave = [&](double f) {
        ParticleSettings::Leave l;
        l.speed = at(eSpeed, f);
        l.speedRandom = span(eSpeedSpan, f);
        l.spread = at(eSpread, f);
        l.direction = vec(_direction.lock(), f);

        return l;
    };
    s.emission.amount = [this](double f) { return at(eAmount, f); };
    s.emission.life = std::max( 1., at(eLife, t) );
    s.emission.lifeRandom = span(eLifeSpan, t);
    s.emission.start = at(eStart, t);
    s.emission.before = _before.lock()->getValueAtTime(t);
    s.emission.burst = _burst.lock()->getValueAtTime(t);
    s.emission.seed = _seed.lock()->getValueAtTime(t);
    s.air.gravity = at(eGravity, t);
    s.air.drag = at(eDrag, t);
    s.air.turbulence = at(eTurbulence, t);
    s.air.turbulenceSize = at(eTurbulenceSize, t);
    s.air.turbulenceSpeed = at(eTurbulenceSpeed, t);
    P3::Look& l = s.look;
    l.shape = _shape.lock()->getValueAtTime(t);
    l.size = at(eSize, t);
    if ( (l.shape == P3::eImage) && !images() ) { l.shape = P3::eSoft; }
    l.sizeRandom = span(eSizeSpan, t);
    l.width = at(eWidth, t);
    l.height = at(eHeight, t);
    l.widthRandom = span(eWidthSpan, t);
    l.heightRandom = span(eHeightSpan, t);
    l.hue = at(eHue, t);
    l.hueRandom = span(eHueSpan, t);
    l.saturation = at(eSaturation, t);
    l.saturationRandom = span(eSaturationSpan, t);
    l.value = at(eValue, t);
    l.valueRandom = span(eValueSpan, t);
    l.rotation = at(eRotation, t);
    l.rotationRandom = span(eRotationSpan, t);
    l.spinRandom = span(eSpinSpan, t);
    l.opacityRandom = span(eOpacitySpan, t);
    l.flipH = _flipH.lock()->getValueAtTime(t);
    l.flipV = _flipV.lock()->getValueAtTime(t);
    for (int i = 0; i < P3::kSprites; ++i) { l.weight[i] = getInput(eImg + i) ? _weight[i].lock()->getValueAtTime(t) : 0.; }
    l.play = _play.lock()->getValueAtTime(t);
    l.first = _firstImage.lock()->getValueAtTime(t);
    l.last = _lastImage.lock()->getValueAtTime(t);
    l.loop = _loop.lock()->getValueAtTime(t);
    s.turbulenceRandom = span(eTurbulenceSpan, t);
    s.offset = vec(_offset.lock(), t);
    s.offsetRandom = vec(_offsetRandom.lock(), t);
    for (int k = 0; k < 2; ++k) { s.pivot[k] = _pivot.lock()->getValueAtTime(t, k); }
    s.align = _align.lock()->getValueAtTime(t);
    s.node = 14695981039346656037ULL;
    for (char c : nodeName()) { s.node = (s.node ^ (unsigned char)c) * 1099511628211ULL; }
    for (int k = 0; k < 3; ++k) {
        l.colour[k] = _colour.lock()->getValueAtTime(t, k);
        l.colourEnd[k] = _colourEnd.lock()->getValueAtTime(t, k);
    }
    l.opacity = at(eOpacity, t);
    l.flicker = at(eFlicker, t);
    l.spin = at(eSpin, t);
    l.glow = at(eGlow, t);
    s.streak = at(eStreak, t);
    s.shutter = at(eShutter, t);
    const int collide = _collide.lock()->getValueAtTime(t);
    s.hit = _hit.lock()->getValueAtTime(t);
    s.bounce = at(eBounce, t);
    s.friction = at(eFriction, t);
    if (collide) { s.splash.amount = at(eSplash, t); }
    s.splash.speed = at(eSplashSpeed, t);
    s.splash.size = at(eSplashSize, t);
    s.splash.life = at(eSplashLife, t);
    s.splash.gravity = at(eSplashGravity, t);

    SplatsPtr set;
    HowText how("");
    how << here << s.centre << s.eye << vec(_wind.lock(), t);
    for (int i = 0; i < eCount; ++i) { how << at( (Number)i, t ); }
    for (int i = 0; i < eSpans; ++i) { const P3::Span q = span( (Spans)i, t ); how << q.lo << q.hi; }
    for (int i = 0; i < P3::kSprites; ++i) { how << l.weight[i]; }
    how << s.offset << s.offsetRandom << s.pivot[0] << s.pivot[1];
    how << Vec3(l.colour[0], l.colour[1], l.colour[2]) << Vec3(l.colourEnd[0], l.colourEnd[1], l.colourEnd[2]);
    const U64 hash = getHash();
    {
        std::lock_guard<std::mutex> g(_keptMutex);
        for (const Kept& k : _kept) {
            if ( (k.hash == hash) && (k.time == t) && (k.how == how.o.str()) ) { set = k.splats; }
        }
    }
    if (!set) {
        for (int q = 0; q < 2; ++q) {
            const KnobParametricPtr k = _ramps[q].lock();
            for (int i = 0; i < P3::eRamps; ++i) {
                s.ramps.set(q == 1, i, [&](double x) {
                    double y = P3::rampRest(i);

                    return k->getValue(i, x, &y) == eStatusOK ? y : P3::rampRest(i);
                });
            }
        }
        s.ramps.ageSpan = std::max( 1., at(eRampFrames, t) );
        const double back = s.from == ParticleSettings::eAround ? s.emission.start : t - 2. * s.emission.life * std::max(s.emission.lifeRandom.lo, s.emission.lifeRandom.hi) - s.splash.longest() - 2.;
        s.air.wind.make( back, t, [&](double f, double* w) { const Vec3 v = vec(_wind.lock(), f); w[0] = v.x; w[1] = v.y; w[2] = v.z; } );
        const double first = s.emission.start;
        s.surface = [&](double f) { return surfaceOf(eGeo, f, first); };
        // forces of the input at a frame. Ones that do not change: read once
        ForceFields still;
        const EffectInstancePtr push = getInput(eForces);
        const bool moving = push && push->isFrameVaryingOrAnimated_Recursive();
        if (push) {
            s.forces = [&](double f) {
                if (still && !moving) {
                    return still;
                }
                std::shared_ptr<std::vector<ForceField> > r = std::make_shared<std::vector<ForceField> >();
                Scene fs;
                inputScene(this, eForces, f, &fs);
                for (const auto& kv : fs.prims()) {
                    if (kv.second.force) {
                        r->push_back(*kv.second.force);
                        r->back().setPlace( fs.worldMatrix(kv.first) );
                    }
                }
                still = r;

                return still;
            };
        }
        if (collide) {
            std::shared_ptr<ParticleWalls> w = std::make_shared<ParticleWalls>();
            w->ground = collide & 1;
            w->height = at(eGround, t);
            if (collide & 2) {
                double from = std::floor( t - s.emission.life * std::max(s.emission.lifeRandom.lo, s.emission.lifeRandom.hi) - s.splash.longest() ) - 1.;
                if ( (s.from != ParticleSettings::eAround) && !s.emission.before ) { from = std::max( from, std::min(t, first) ); }
                wallsOf( from, t + 1., w.get() );
            }
            if ( w->ground || !w->parts.empty() ) { s.walls = w; }
        }
        set = makeParticles(s, t);
        std::lock_guard<std::mutex> g(_keptMutex);
        Kept k = { hash, t, how.o.str(), set };
        _kept.push_front(k);
        if (_kept.size() > 12) { _kept.pop_back(); }
    }
    // the shape with its handle, the particles next to it (they do not move with it)
    const std::string path = primPath() + "_particles";
    Prim& p = scene->define(path, PrimType::Mesh);
    p.mesh = makeSplatMesh(set);
    p.mesh->splatSpace = 2;
    p.mesh->splatDegree = 0;
    p.mesh->splatRelight = std::max( 0., std::min( 1., at(eLit, t) ) );
    p.mesh->splatShape = 0.;
    p.mesh->splatShadow = 0.;
    p.mesh->splatCast = _geo.castShadow.lock()->getValueAtTime(t);
    for (const std::pair<int, int>& q : set->pictures) {
        const std::shared_ptr<void> h = texRef( getInput(eImg + q.first) );
        if ( h && (l.play != P3::ePlayNow) ) {
            Solv3DTexRef* ref = static_cast<Solv3DTexRef*>( h.get() );
            ref->fixedFrame = true;
            ref->frame = q.second;
        }
        p.mesh->pictures.push_back(h);
    }
    _geo.apply(scene, t, nodeName(), path);
    p.editable = false;
    if (s.from != ParticleSettings::eSurface) {
        Prim& g = scene->define(primPath(), PrimType::Mesh);
        g.mesh = s.from == ParticleSettings::eBox ? makeCube(1.) : makeSphere(0.5, 8, 16);
        g.local = here;
        if (s.from == ParticleSettings::ePoint) {
            // only a mark
            g.mesh = makeSphere(0.02, 6, 8);
        }
        g.display = (s.from == ParticleSettings::eAround) && s.hasEye ? 0 : 1;
        g.render = 0;
        g.selectable = false;
        g.castShadow = g.receiveShadow = false;
        g.region = true;
        g.node = nodeName();
        g.attributes["purpose"] = "guide";
    }
}

// ============================================================================ forces
std::string
Solv3DForce::getPluginID() const
{
    const char* id[ForceField::eKinds] = { PLUGINID_SOLV3D_FORCEATTRACT, PLUGINID_SOLV3D_FORCEVORTEX, PLUGINID_SOLV3D_FORCEWIND, PLUGINID_SOLV3D_FORCETURB, PLUGINID_SOLV3D_FORCEDRAG };

    return id[_kind];
}

std::string
Solv3DForce::getPluginLabel() const
{
    const char* n[ForceField::eKinds] = { "ForceAttract", "ForceVortex", "ForceWind", "ForceTurbulence", "ForceDrag" };

    return n[_kind];
}

std::string
Solv3DForce::getPluginDescription() const
{
    const char* n[ForceField::eKinds] = { "Pulls particles to a place, or pushes them away from it (strength below 0).",
                                          "Turns particles around an axis: tornado, swirl, drain.",
                                          "Wind in a part of the scene: a fan, something that drives by.",
                                          "Swirling air in a part of the scene.",
                                          "Slows particles down or stops them in a part of the scene." };

    return std::string(n[_kind]) + " Connect it to the forces input of Particles3D. Several forces: one after the other, each one into the forces input of the next. "
           "The same chain can go into several Particles3D nodes.";
}

void
Solv3DForce::initializeKnobs()
{
    KnobPagePtr page = makePage( this, getPluginLabel().c_str() );
    struct Of { double value, lo, hi; const char* hint; };
    static const Of of[ForceField::eKinds] = {
        { 0.3, -2., 2., "More speed towards the middle every frame (units per frame). Below 0: away from it." },
        { 8., -40., 40., "Speed around the axis (units per frame). The axis is the y axis of the shape. Below 0: the other way around." },
        { 10., 0., 60., "Speed of the wind (units per frame)." },
        { 0.4, 0., 3., "More speed every frame (units per frame), always in another direction. They get faster and faster: some air drag helps." },
        { 0.2, 0., 1., "0.03 = light, 0.2 = they slow down soon, 1 = they stop." } };
    _strength = makeDouble(this, page, "strength", "strength", 1, of[_kind].value, of[_kind].lo, of[_kind].hi, of[_kind].hint);
    _amount = makeDouble(this, page, "amount", "amount", 1, 1., 0., 1., "0 = off. Animate it to switch the force on and off softly.");
    if (_kind == ForceField::eVortex) {
        _pull = makeDouble(this, page, "pull", "pull", 1, 0., -10., 10., "Speed to the axis (units per frame). Below 0: away from it.");
        _lift = makeDouble(this, page, "lift", "lift", 1, 0., -20., 20., "Speed along the axis (units per frame). 0 = it leaves that alone.");
    }
    if (_kind == ForceField::eWind) {
        KnobDoublePtr k = makeDouble(this, page, "direction", "direction", 3, 0., -1., 1., "Where it blows to. It turns with the shape.");
        k->setDefaultValue(1., 0);
        _direction = k;
    }
    if ( (_kind == ForceField::eVortex) || (_kind == ForceField::eWind) ) {
        KnobDoublePtr k = makeDouble(this, page, "response", "response", 1, _kind == ForceField::eWind ? 0.1 : 0.15, 0., 1.,
                                     "How fast the particles take the speed. 0.05 = heavy ones, 0.5 = very light ones.");
        k->setMinimum(0.);
        _response = k;
    }
    if (_kind == ForceField::eTurbulence) {
        KnobDoublePtr k = makeDouble(this, page, "swirl_size", "swirl size", 1, 80., 1., 500., "Size of the swirls (units).");
        k->setMinimum(0.01);
        _swirlSize = k;
        _swirlSpeed = makeDouble(this, page, "swirl_speed", "swirl speed", 1, 0.02, 0., 0.1, "How fast the swirls change.");
        _swirlSpeed.lock()->setAnimationEnabled(false);
    }
    makeDivider(this, page, "area_divider");
    const char* ar[4] = { "point", "sphere", "box", "everywhere" };
    _area = makeChoice(this, page, "area", "area", std::vector<std::string>(ar, ar + 4), _kind == ForceField::eAttract ? 0 : 1,
                       "Where it works. point: everywhere, but weaker with the distance (half of it at the radius). sphere, box: only inside. everywhere: the same in the whole scene.");
    KnobDoublePtr k = makeDouble(this, page, "area_size", "area size", 1, 200., 1., 1000., "Size of the area (units). The scale below changes it too.");
    k->setMinimum(0.001);
    _size = k;
    _softness = makeDouble(this, page, "softness", "softness", 1, 0.5, 0., 1., "Fades from the border to the inside. 0 = hard border, 1 = only full in the middle.");
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page);
    refresh();
}

void
Solv3DForce::refresh()
{
    const int a = _area.lock()->getValue();
    _softness.lock()->setAllDimensionsEnabled( (a == ForceField::eSphere) || (a == ForceField::eBox) );
}

bool
Solv3DForce::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool mainThread)
{
    if ( k == _area.lock().get() ) {
        refresh();

        return true;
    }

    return Solv3DNode::knobChanged(k, reason, view, time, mainThread);
}

void
Solv3DForce::buildScene(double t, Scene* scene)
{
    inputScene(this, 0, t, scene);
    std::shared_ptr<ForceField> f = std::make_shared<ForceField>();
    const auto value = [t](const KnobDoubleWPtr& w, double other) { const KnobDoublePtr k = w.lock(); return k ? k->getValueAtTime(t) : other; };
    f->kind = _kind;
    f->area = _area.lock()->getValueAtTime(t);
    f->strength = value(_strength, 0.);
    f->amount = value(_amount, 1.);
    f->softness = value(_softness, 0.5);
    f->response = value(_response, 0.1);
    f->pull = value(_pull, 0.);
    f->lift = value(_lift, 0.);
    f->swirlSize = value(_swirlSize, 80.);
    f->swirlSpeed = value(_swirlSpeed, 0.02);
    if ( const KnobDoublePtr d = _direction.lock() ) { f->direction = Vec3( d->getValueAtTime(t, 0), d->getValueAtTime(t, 1), d->getValueAtTime(t, 2) ); }
    const double size = std::max( 1e-3, value(_size, 200.) );
    const Mat4 place = axisParent(this, 1, t) * _xf.matrix(t) * Mat4::scale( Vec3(size, size, size) );
    const std::string path = primPath();
    Prim& p = scene->define(path + "_force", PrimType::Xform);
    p.local = place;
    p.force = f;
    p.node = nodeName();
    p.selectable = p.editable = false;
    // the area, and where it blows or the axis: only for the 3D view of this node
    const auto guide = [&](const std::string& at, const std::shared_ptr<Mesh>& m, const Mat4& local) {
        Prim& g = scene->define(at, PrimType::Mesh);
        g.mesh = m;
        g.local = local;
        g.display = 1;
        g.render = 0;
        g.selectable = false;
        g.castShadow = g.receiveShadow = false;
        g.region = true;
        g.node = nodeName();
        g.attributes["purpose"] = "guide";
    };
    guide(path, f->area == ForceField::eBox ? makeCube(1.) : f->area == ForceField::eEverywhere ? makeSphere(0.02, 6, 8) : makeSphere(0.5, 8, 16), place);
    if ( (_kind == ForceField::eVortex) || (_kind == ForceField::eWind) ) {
        // y of the line turned to the direction
        const Vec3 y = _kind == ForceField::eVortex || (dot(f->direction, f->direction) < 1e-12) ? Vec3(0, 1, 0) : normalize(f->direction);
        const Vec3 x = normalize( cross( std::fabs(y.x) < 0.7 ? Vec3(1, 0, 0) : Vec3(0, 0, 1), y ) ), z = cross(x, y);
        Mat4 turn;
        const Vec3 c[3] = { x, y, z };
        for (int i = 0; i < 3; ++i) { turn.m[0][i] = c[i].x; turn.m[1][i] = c[i].y; turn.m[2][i] = c[i].z; }
        guide( path + "/line", makeCylinder(0.004, 1.2, 6, false), turn );
        guide( path + "/tip", makeCube(0.04), turn * Mat4::translate( Vec3(0, _kind == ForceField::eVortex && (f->lift < 0.) ? -0.6 : 0.6, 0) ) );
    }
}

// ============================================================================ ScanlineRender
namespace {
// The graphics card for ScanlineRender: one OpenGL context for all the renders. It is only taken for the time of a
// drawing, so frames rendered at the same time share it (each one sends its triangles again after another one).
struct SharedGpu
{
    std::mutex mutex;
    OSGLContextPtr context;
    GpuRaster raster;
    bool failed = false;
    const void* seeOwner = 0;
    const void* depthOwner = 0;

    static SharedGpu& instance()
    {
        static SharedGpu* g = new SharedGpu; // kept until the end: the context must not go after the application

        return *g;
    }
};

class NodeRaster
    : public RasterBackend
{
public:
    static bool usable()
    {
        SettingsPtr settings = appPTR->getCurrentSettings();

        return appPTR->isOpenGLLoaded() && settings && settings->isOpenGLRenderingEnabled() && !SharedGpu::instance().failed;
    }

    virtual bool visibility(const std::vector<float>& xyzw, bool upload, int w, int h, double ox, double oy, bool zTest,
                            std::vector<int>* triId, std::vector<float>* depth, std::vector<float>* bary) OVERRIDE FINAL
    {
        return draw([&](SharedGpu& g) {
            const bool send = upload || (g.seeOwner != this);
            g.seeOwner = this;

            return g.raster.visibility(xyzw, send, w, h, ox, oy, zTest, triId, depth, bary);
        });
    }

    virtual bool depthMap(const std::vector<float>& xyz, bool upload, const float* viewProj, int size, bool orthographic,
                          double n, double f, double farthest, std::vector<float>* z) OVERRIDE FINAL
    {
        return draw([&](SharedGpu& g) {
            const bool send = upload || (g.depthOwner != this);
            g.depthOwner = this;

            return g.raster.depthMap(xyz, send, viewProj, size, orthographic, n, f, farthest, z);
        });
    }

    virtual ~NodeRaster()
    {
        SharedGpu& g = SharedGpu::instance();
        std::lock_guard<std::mutex> l(g.mutex);
        if (g.seeOwner == this) { g.seeOwner = 0; }
        if (g.depthOwner == this) { g.depthOwner = 0; }
    }

private:
    template <typename F>
    bool draw(const F& f)
    {
        // never replace the context of someone else on this thread
        if ( OSGLContext::threadHasACurrentContext() ) {
            return false;
        }
        SharedGpu& g = SharedGpu::instance();
        std::lock_guard<std::mutex> l(g.mutex);
        if (g.failed) {
            return false;
        }
        bool ok = false;
        try {
            if (!g.context) {
                SettingsPtr settings = appPTR->getCurrentSettings();
                g.context = std::make_shared<OSGLContext>( FramebufferConfig(), (const OSGLContext*)NULL, GLVersion.major, GLVersion.minor,
                                                           settings ? settings->getActiveOpenGLRendererID() : GLRendererID() );
            }
            g.context->setContextCurrentNoRender();
            ok = f(g);
            OSGLContext::unsetCurrentContextNoRender();
        } catch (const std::exception& e) {
            g.failed = true;
            qDebug() << "[SOLVFX] ScanlineRender: no graphics card (" << e.what() << "), rendering on the processor";
        }

        return ok;
    }
};
} // anon

std::string
Solv3DScanline::getPluginDescription() const
{
    return "Renders the 3D scene (obj/scn) through the camera (cam input, or the first camera of the scene) over bg "
           "(which also sets the format). Environment lighting and reflections come from HDRILight nodes in the scene. "
           "Anti-aliasing: samples per pixel and a reconstruction filter (Blackman-Harris and Mitchell give the "
           "cleanest edges). Output: rgba, plus the layers checked on the AOVs page (depth, shadow, world position, "
           "world normal, uv, motion vectors, and the shading passes base / specular / reflection / coat / emission, "
           "which add up to the rgb, plus albedo and material data). "
           "Connect it to a deep node to get deep pixels of the scene (every surface with its depth, see-through ones too).";
}

std::string
Solv3DScanline::getInputLabel(int i) const
{
    switch (i) {
    case 0: return "obj/scn";
    case 1: return "cam";
    default: return "bg";
    }
}

void
Solv3DScanline::getPluginGrouping(std::list<std::string>* grouping) const
{
    solv3DGrouping(getPluginID(), grouping);
}

void
Solv3DScanline::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "ScanlineRender");
    _transparency = makeBool(this, page, "transparency", "transparency", true,
                             "Keep the alpha of the textures (holes in cards). Off: every surface is opaque.", false);
    _zBuffer = makeBool(this, page, "ztest_enabled", "Z-buffer", true,
                        "Hide what is behind other surfaces. Off: later objects draw over earlier ones.");
    const char* pm[5] = { "render camera", "perspective", "orthographic", "uv", "spherical" };
    _projMode = makeChoice(this, page, "projection_mode", "projection mode", std::vector<std::string>(pm, pm + 5), 0,
                           "render camera: as the camera is set. perspective / orthographic: forces it. uv: unwraps the geometry "
                           "(the 0..1 uv square fills the format, for baking projections into textures). spherical: lat-long "
                           "around the camera position (environment maps).");
    KnobIntPtr os = AppManager::createKnob<KnobInt>( this, std::string("overscan") );
    os->setName("overscan");
    os->setDefaultValue(0);
    os->setDisplayMinimum(0);
    os->setDisplayMaximum(500);
    os->setHintToolTip( std::string("Pixels rendered outside the format on every side (for distortion or blur later).") );
    page->addKnob(os);
    _overscan = os;
    _useGpu = makeBool(this, page, "use_gpu", "use graphics card", true,
                       "Heavy scenes (more than 30000 triangles): the graphics card finds what each pixel sees and draws the shadow "
                       "maps. The shading is the same with and without it. Falls back to the processor when it cannot be used "
                       "(OpenGL rendering off in the Preferences, no OpenGL 3).");
    _dispDetail = makeDouble(this, page, "displacement_detail", "displacement detail", 1, 3., 1., 20.,
                             "Materials with a displacement map: size in pixels of the triangles added to the surface. Smaller = finer and slower.");
    _ambient = makeDouble(this, page, "ambient", "ambient", 1, 0.15, 0., 1., "Minimum light on lit surfaces facing away from the camera.");

    KnobPagePtr ms = makePage(this, "MultiSample");
    const char* n[8] = { "1", "4", "9", "16", "25", "36", "49", "64" };
    _samples = makeChoice(this, ms, "samples", "samples", std::vector<std::string>(n, n + 8), 0,
                          "Samples per pixel (anti-aliasing). 1 = fastest (default, interactive). 16 for clean edges, "
                          "64 for final hard edges.");
    const char* fl[5] = { "box", "triangle", "gaussian", "Mitchell", "Blackman-Harris" };
    _filter = makeChoice(this, ms, "filter", "filter", std::vector<std::string>(fl, fl + 5), 4,
                         "box: sharpest, can alias. triangle: soft. gaussian: softest. Mitchell: sharp, slight ringing. "
                         "Blackman-Harris: clean smooth edges (default).");
    _filterWidth = makeDouble(this, ms, "filter_width", "filter width", 1, 2., 1., 4., "Filter diameter in pixels.");
    _texFilter = makeBool(this, ms, "texture_filtering", "texture filtering", true,
                          "Mip-mapped textures: no shimmering when textures are small on screen.");
    makeDivider(this, ms, "mb_divider");
    KnobIntPtr mbs = AppManager::createKnob<KnobInt>( this, std::string("motion blur samples") );
    mbs->setName("motion_blur_samples");
    mbs->setDefaultValue(1);
    mbs->setDisplayMinimum(1);
    mbs->setDisplayMaximum(64);
    mbs->setMinimum(1);
    mbs->setHintToolTip( std::string("Time samples across the shutter. 1 = no motion blur (default). 8-16 for most shots, "
                                     "32-64 for fast motion. Each sample is smeared along the motion over its slice of the shutter, so "
                                     "10-19 samples already give continuous streaks. The scene is evaluated at up to 9 times and "
                                     "interpolated in between; samples are shared with anti-aliasing (cost about "
                                     "max(samples, motion blur samples) passes).") );
    ms->addKnob(mbs);
    _mbSamples = mbs;
    _shutter = makeDouble(this, ms, "shutter", "shutter", 1, 0.5, 0., 2., "Shutter length in frames (0.5 = 180 degrees).");
    const char* so[4] = { "centred", "start", "end", "custom" };
    _shutterOffset = makeChoice(this, ms, "shutter_offset", "shutter offset", std::vector<std::string>(so, so + 4), 0,
                                "centred: around the frame. start: from the frame on. end: up to the frame. custom: starts at 'offset'.", false);
    _shutterCustom = makeDouble(this, ms, "shutter_custom_offset", "", 1, 0., -1., 1., "Custom shutter start (frames, relative to the frame).");
    _applyDistortion = makeBool(this, page, "apply_lens_distortion", "apply lens distortion", true,
                                "Distorts the render with the camera's lens distortion (Camera > Lens Distortion, when enabled).");
    _shutterFromCam = makeBool(this, ms, "shutter_from_camera", "shutter from camera", false,
                               "Use the shutter length / offset of the render camera (Camera > Shutter) instead of the values above.");

    _dof = makeBool(this, ms, "depth_of_field", "depth of field", false,
                    "Blurs what is out of focus, with the focus distance, f-stop and focal length of the camera (1 unit = 1 cm: lower the f-stop "
                    "in large scenes). Splats are smooth at any number of samples; surfaces need many (8x8 or more). Not in the deep output.");

    // rays
    KnobPagePtr rp = makePage(this, "Rays");
    _sceneRefl = makeBool(this, rp, "scene_reflections", "scene reflections", true,
                          "Reflective materials (specular, metalness, coat) show the objects of the scene, flat or curved. Where a ray meets "
                          "nothing: the environment of the HDRILight. Off: only the environment.");
    const auto count = [&](const char* name, const char* label, int def, int top, const char* hint) {
        KnobIntPtr k = AppManager::createKnob<KnobInt>( this, std::string(label) );
        k->setName(name);
        k->setDefaultValue(def);
        k->setMinimum(1);
        k->setDisplayMinimum(1);
        k->setDisplayMaximum(top);
        k->setHintToolTip( std::string(hint) );
        rp->addKnob(k);

        return k;
    };
    _reflBounces = count("reflection_bounces", "reflection bounces", 1, 4, "Reflections inside reflections: 1 = none, 2-3 for mirrors facing each other.");
    _reflSamples = count("reflection_samples", "reflection samples", 4, 64,
                         "Rays per pixel on rough surfaces (roughness above 0). Sharp mirrors use one. Shared with the anti-aliasing samples: "
                         "raise it only when rough reflections are grainy.");
    makeDivider(this, rp, "ao_divider");
    _aoSamples = count("ao_samples", "occlusion samples", 16, 128, "Ambient occlusion layer (AOVs page): rays per pixel. 16 to work, 64 for final.");
    _aoDistance = makeDouble(this, rp, "ao_distance", "occlusion distance", 1, 0., 0., 100.,
                             "Only surfaces nearer than this darken each other (scene units). 0 = a tenth of the size of the scene.");

    // AOVs
    KnobPagePtr aovp = makePage(this, "AOVs");
    KnobStringPtr ai = AppManager::createKnob<KnobString>( this, std::string("aov_info") );
    ai->setName("aov_info");
    ai->setAsLabel();
    ai->setDefaultValue("rgba is always rendered. Checked layers are added next to it (viewer layer menu, Shuffle). "
                        "Data layers hold the closest surface, without filtering.");
    ai->setIsPersistent(false);
    aovp->addKnob(ai);
    _aovDepth = makeBool(this, aovp, "aov_depth", "depth", true, "depth.Z: camera depth (see 'depth' below).");
    _aovShadow = makeBool(this, aovp, "aov_shadow", "shadow", false, "shadow.A: 0 lit .. 1 in shadow (lights with cast shadows on).");
    _aovAO = makeBool(this, aovp, "aov_ao", "ambient occlusion", false,
                      "ao.A: 1 open .. 0 closed in by other surfaces. Multiply it over the render (or its base pass). See the Rays page. "
                      "Holes in textures count as solid.");
    _aovPosition = makeBool(this, aovp, "aov_position", "position", false, "position.XYZ: world position.");
    _aovNormal = makeBool(this, aovp, "aov_normal", "normal", false, "normal.XYZ: world normal, facing the camera.");
    _aovUV = makeBool(this, aovp, "aov_uv", "uv", false, "uv.UV: texture coordinates.");
    _aovMotion = makeBool(this, aovp, "aov_motion", "motion vectors", false,
                          "motion.UV: screen motion in pixels from this frame to the next (for vector blur). "
                          "Renders the scene one frame later as well.");
    const char* dm[2] = { "1/z (far = 0)", "distance" };
    _depthMode = makeChoice(this, aovp, "depth_mode", "depth", std::vector<std::string>(dm, dm + 2), 0,
                            "1/z: 0 at infinity, the usual convention for defocus (ZDefocus math 'depth / far = 0'). "
                            "distance: along the camera axis, in scene units.");
    makeDivider(this, aovp, "passes_divider");
    static const char* const pn[7][2] = {
        { "aov_base", "base: diffuse light of the base layer (and the unlit part)" },
        { "aov_specular", "specular: highlights of the lights" },
        { "aov_reflection", "reflection: the scene and the environment seen in the surface" },
        { "aov_coat", "coat: highlights and reflection of the coat layer" },
        { "aov_emission", "emission: light given off by the surface" },
        { "aov_albedo", "albedo: base colour x texture, no light (not part of the sum)" },
        { "aov_material", "material.RGB: roughness, metalness, specular weight of the closest surface (data)" },
    };
    static const char* const pl[7] = { "base", "specular", "reflection", "coat", "emission", "albedo", "material" };
    for (int i = 0; i < 7; ++i) {
        _aovPass[i] = makeBool(this, aovp, pn[i][0], pl[i], false,
                               (std::string(pn[i][1]) + ". base + specular + reflection + coat + emission = rgb.").c_str(), i % 4 != 3);
    }
    KnobGroupPtr pg = makeGroup(this, aovp, "particle_passes", "particles", false);
    for (int i = 0; i < P3::ePasses; ++i) {
        const P3::PassKind& k = P3::passKind(i);
        if (i == P3::ePassMotion) {
            continue;   // in 'motion vectors'
        }
        _particlePass[i] = makeBool( this, pg, (std::string("particle_") + k.name).c_str(), k.label, false,
                                     (std::string(k.hint) + " Layer: " + k.plane + (k.parts ? "00 ..." : "") + ". Where particles overlap: the front one that is really seen.").c_str() );
    }
}

// layer of a pass of the particles
static ImagePlaneDesc
particlePlane(int pass, int part)
{
    const P3::PassKind& k = P3::passKind(pass);
    std::vector<std::string> ch;
    std::string all;
    for (int i = 0; i < k.channels; ++i) {
        ch.push_back(k.channel[i]);
        all += k.channel[i];
    }
    const std::string n = P3::passPlane(pass, part);

    return ImagePlaneDesc(n, n, all, ch);
}

const ImagePlaneDesc&
Solv3DScanline::passPlane(int i)
{
    static const char* rgb[3] = { "R", "G", "B" };
    static const ImagePlaneDesc p[7] = {
        ImagePlaneDesc("base", "base", "RGB", rgb, 3),
        ImagePlaneDesc("specular", "specular", "RGB", rgb, 3),
        ImagePlaneDesc("reflection", "reflection", "RGB", rgb, 3),
        ImagePlaneDesc("coat", "coat", "RGB", rgb, 3),
        ImagePlaneDesc("emission", "emission", "RGB", rgb, 3),
        ImagePlaneDesc("albedo", "albedo", "RGB", rgb, 3),
        ImagePlaneDesc("material", "material", "RGB", rgb, 3),
    };

    return p[std::max(0, std::min(6, i) )];
}

const ImagePlaneDesc&
Solv3DScanline::depthPlane()
{
    static const char* ch[1] = { "Z" };
    static const ImagePlaneDesc p("depth", "depth", "Z", ch, 1);

    return p;
}

const ImagePlaneDesc&
Solv3DScanline::shadowPlane()
{
    static const char* ch[1] = { "A" };
    static const ImagePlaneDesc p("shadow", "shadow", "A", ch, 1);

    return p;
}

const ImagePlaneDesc&
Solv3DScanline::aoPlane()
{
    static const char* ch[1] = { "A" };
    static const ImagePlaneDesc p("ao", "ao", "A", ch, 1);

    return p;
}

const ImagePlaneDesc&
Solv3DScanline::positionPlane()
{
    static const char* ch[3] = { "X", "Y", "Z" };
    static const ImagePlaneDesc p("position", "position", "XYZ", ch, 3);

    return p;
}

const ImagePlaneDesc&
Solv3DScanline::normalPlane()
{
    static const char* ch[3] = { "X", "Y", "Z" };
    static const ImagePlaneDesc p("normal", "normal", "XYZ", ch, 3);

    return p;
}

const ImagePlaneDesc&
Solv3DScanline::uvPlane()
{
    static const char* ch[2] = { "U", "V" };
    static const ImagePlaneDesc p("uv", "uv", "UV", ch, 2);

    return p;
}

const ImagePlaneDesc&
Solv3DScanline::motionPlane()
{
    static const char* ch[2] = { "U", "V" };
    static const ImagePlaneDesc p("motion", "motion", "UV", ch, 2);

    return p;
}

void
Solv3DScanline::getComponentsNeededAndProduced(double time, ViewIdx view, EffectInstance::ComponentsNeededMap* comps,
                                               double* passThroughTime, int* passThroughView, int* passThroughInput)
{
    *passThroughTime = time;
    *passThroughView = view;
    *passThroughInput = -1;
    std::list<ImagePlaneDesc>& outp = (*comps)[-1];
    outp.push_back( ImagePlaneDesc::getRGBAComponents() );
    if ( _aovDepth.lock()->getValue() ) { outp.push_back( depthPlane() ); }
    if ( _aovShadow.lock()->getValue() ) { outp.push_back( shadowPlane() ); }
    if ( _aovAO.lock()->getValue() ) { outp.push_back( aoPlane() ); }
    if ( _aovPosition.lock()->getValue() ) { outp.push_back( positionPlane() ); }
    if ( _aovNormal.lock()->getValue() ) { outp.push_back( normalPlane() ); }
    if ( _aovUV.lock()->getValue() ) { outp.push_back( uvPlane() ); }
    if ( _aovMotion.lock()->getValue() ) { outp.push_back( motionPlane() ); }
    for (int i = 0; i < 7; ++i) {
        if ( _aovPass[i].lock()->getValue() ) { outp.push_back( passPlane(i) ); }
    }
    for (int i = 0; i < P3::ePasses; ++i) {
        const KnobBoolPtr k = _particlePass[i].lock();
        for (int q = 0; k && k->getValue() && (q < P3::passParts(i)); ++q) { outp.push_back( particlePlane(i, q) ); }
    }
    (*comps)[2].push_back( ImagePlaneDesc::getRGBAComponents() );
    (*comps)[3].push_back( ImagePlaneDesc::getRGBAComponents() );
}

void
Solv3DScanline::buildScene(double t, Scene* scene)
{
    inputScene(this, 0, t, scene);
    inputScene(this, 1, t, scene);
}

StatusEnum
Solv3DScanline::getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod)
{
    EffectInstancePtr bg = getInput(2);
    StatusEnum st = eStatusOK;
    if (bg) {
        bool isProjectFormat = false;
        st = bg->getRegionOfDefinition_public(bg->getRenderHash(), time, scale, view, rod, &isProjectFormat);
    } else {
        st = Solv3DNode::getRegionOfDefinition(hash, time, scale, view, rod);
    }
    const int o = _overscan.lock() ? _overscan.lock()->getValueAtTime(time) : 0;
    if ( (st != eStatusFailed) && (o > 0) ) {
        rod->x1 -= o; rod->y1 -= o; rod->x2 += o; rod->y2 += o;
    }

    return st;
}

void
Solv3DScanline::getRegionsOfInterest(double time, const RenderScale & scale, const RectD &, const RectD & renderWindow, ViewIdx view, RoIMap* ret)
{
    ret->clear();
    EffectInstancePtr bg = getInput(2);
    if (bg) {
        (*ret)[bg] = renderWindow;
    }
}

// copies a fetched image into a TexImage (float rgba)
static bool
toTexImage(const ImagePtr& img, const RectD& rodCanonical, double sx, double sy, TexImage* out)
{
    if ( !img || (img->getBitDepth() != eImageBitDepthFloat) ) {
        return false;
    }
    const RectI b = img->getBounds();
    const int nc = (int)img->getComponentsCount();
    out->x1 = b.x1;
    out->y1 = b.y1;
    out->w = std::max(0, b.x2 - b.x1);
    out->h = std::max(0, b.y2 - b.y1);
    out->data.assign( (size_t)out->w * out->h * 4, 0.f );
    Image::ReadAccess acc( img.get() );
    for (int y = 0; y < out->h; ++y) {
        const float* p = (const float*)acc.pixelAt(b.x1, b.y1 + y);
        if (!p) {
            continue;
        }
        float* d = &out->data[(size_t)y * out->w * 4];
        for (int x = 0; x < out->w; ++x, p += nc, d += 4) {
            if (nc >= 4) {
                d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = p[3];
            } else if (nc == 3) {
                d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = 1.f;
            } else {
                d[0] = d[1] = d[2] = d[3] = p[0];
            }
        }
    }
    out->fx1 = rodCanonical.x1 * sx;
    out->fy1 = rodCanonical.y1 * sy;
    out->fx2 = rodCanonical.x2 * sx;
    out->fy2 = rodCanonical.y2 * sy;

    return true;
}

StatusEnum
Solv3DScanline::render(const RenderActionArgs& args)
{
    return renderScene(args, 0);
}

bool
Solv3DScanline::deepRegion(double t, ViewIdx view, RectI* region)
{
    RectD rod;
    if ( getRegionOfDefinition(0, t, RenderScale(), view, &rod) == eStatusFailed ) {
        return false;
    }
    region->x1 = (int)std::floor(rod.x1); region->y1 = (int)std::floor(rod.y1);
    region->x2 = (int)std::ceil(rod.x2); region->y2 = (int)std::ceil(rod.y2);

    return true;
}

SolvDeep::ImagePtr
Solv3DScanline::buildDeep(double t, ViewIdx view, std::string* error)
{
    RenderActionArgs args;
    args.time = t;
    args.view = view;
    if ( !deepRegion(t, view, &args.roi) ) {
        *error = "ScanlineRender: no format";

        return SolvDeep::ImagePtr();
    }
    SolvDeep::ImagePtr r;
    if ( (renderScene(args, &r) == eStatusFailed) && !aborted() ) {
        *error = "ScanlineRender: the render failed";
    }

    return r;
}

StatusEnum
Solv3DScanline::renderScene(const RenderActionArgs& args, SolvDeep::ImagePtr* deep)
{
    const double t = args.time;
    const double sx = args.originalScale.toOfxPointD().x, sy = args.originalScale.toOfxPointD().y;
    // scene at time tt (+ the cam input next to it, in its own namespace)
    auto sceneAt = [&](double tt, Scene* sc, std::string* cp) {
        Scene camScene;
        inputScene(this, 0, tt, sc);
        cp->clear();
        if ( inputScene(this, 1, tt, &camScene) ) {
            *cp = camScene.firstCamera();
            Scene ns = camScene.reparented("/__cam");
            sc->merge(ns);
            *cp = cp->empty() ? std::string() : "/__cam" + *cp;
        }
        if ( cp->empty() ) {
            *cp = sc->firstCamera();
        }
    };
    Scene scene;
    std::string camPath;
    sceneAt(t, &scene, &camPath);
    // motion blur: the scene at up to 9 times across the shutter (interpolated in between)
    const int mbSamples = std::max( 1, _mbSamples.lock()->getValueAtTime(t) );
    std::vector<Scene> mbScenes;
    if (mbSamples > 1) {
        double sh = _shutter.lock()->getValueAtTime(t);
        int om = _shutterOffset.lock()->getValueAtTime(t);
        double custom = _shutterCustom.lock()->getValueAtTime(t);
        if ( _shutterFromCam.lock()->getValueAtTime(t) ) {
            const Prim* cp = scene.find(camPath);
            if (cp && cp->camera) {
                sh = cp->camera->shutter;
                om = cp->camera->shutterOffset;
                custom = cp->camera->shutterCustom;
            }
        }
        const double start = (om == 0) ? -sh * 0.5 : (om == 1) ? 0. : (om == 2) ? -sh : custom;
        const int nSteps = std::min(mbSamples, 9);
        mbScenes.resize(nSteps);
        for (int i = 0; i < nSteps; ++i) {
            const double tt = t + start + sh * (nSteps > 1 ? (double)i / (nSteps - 1) : 0.5);
            std::string cp;
            sceneAt(tt, &mbScenes[i], &cp);
        }
    }
    // textures: fetch every referenced upstream image once
    typedef std::pair<const void*, double> TexKey;  // the image and its frame
    std::map<TexKey, std::shared_ptr<TexImage> > texCache;
    auto fetchTex = [&](const std::shared_ptr<void>& h) {
        Solv3DTexRef* ref = static_cast<Solv3DTexRef*>( h.get() );
        if (!ref) {
            return;
        }
        EffectInstancePtr e = ref->effect.lock();
        if ( !e && ref->image ) {
            // texture file of the geometry: already loaded
            texCache[ TexKey(ref->image.get(), 0.) ] = ref->image;

            return;
        }
        // keyed by the image node: every motion blur step makes its own handles
        const double when = ref->fixedFrame ? ref->frame : t;
        const TexKey key(e.get(), ref->fixedFrame ? ref->frame : 0.5);
        if ( !e || texCache.count(key) ) {
            return;
        }
        std::shared_ptr<TexImage> ti;
        if (e) {
            RectD rod;
            bool isProjectFormat = false;
            if (e->getRegionOfDefinition_public(e->getRenderHash(), when, args.originalScale, args.view, &rod, &isProjectFormat) != eStatusFailed) {
                const ImagePlaneDesc rgba = ImagePlaneDesc::getRGBAComponents();
                RectI roiPixel;
                EffectInstance::solvfxSetInputOverride(e);
                ImagePtr img = getImage(0, when, args.originalScale, args.view, &rod, &rgba, false, true, eStorageModeRAM, 0, &roiPixel);
                EffectInstance::solvfxSetInputOverride( EffectInstancePtr() );
                ti = std::make_shared<TexImage>();
                if ( toTexImage(img, rod, sx, sy, ti.get() ) ) {
                    if ( _texFilter.lock()->getValueAtTime(t) ) {
                        ti->buildMips();
                    }
                } else {
                    ti.reset();
                }
            }
        }
        texCache[key] = ti;
    };
    // particles: every step of the motion blur has its own list
    for (size_t i = 0; i <= mbScenes.size(); ++i) {
        for (const auto& kv : (i ? mbScenes[i - 1] : scene).prims()) {
            if (kv.second.mesh) { for (const std::shared_ptr<void>& h : kv.second.mesh->pictures) { fetchTex(h); } }
        }
    }
    for (const auto& kv : scene.prims()) {
        if (kv.second.mesh) {
            fetchTex(kv.second.mesh->texture);
            for (const Projection& pr : kv.second.mesh->projections) {
                fetchTex(pr.texture);
            }
            for (int mi = 0; mi < Material::eMapCount; ++mi) {
                fetchTex(kv.second.mesh->material.maps[mi]);
            }
        }
        if (kv.second.light) {
            fetchTex(kv.second.light->texture);   // HDRILight image
        }
    }
    // format (pixels at this scale)
    RectD fmt;
    {
        EffectInstancePtr bg = getInput(2);
        bool isProjectFormat = false;
        if ( !bg || (bg->getRegionOfDefinition_public(bg->getRenderHash(), t, args.originalScale, args.view, &fmt, &isProjectFormat) == eStatusFailed) ) {
            projectFormat(&fmt);
        }
    }
    ScanlineSettings st;
    st.originX = args.roi.x1;
    st.originY = args.roi.y1;
    st.width = args.roi.x2 - args.roi.x1;
    st.height = args.roi.y2 - args.roi.y1;
    st.formatX1 = fmt.x1 * sx; st.formatY1 = fmt.y1 * sy; st.formatX2 = fmt.x2 * sx; st.formatY2 = fmt.y2 * sy;
    {
        Format pf;
        getApp()->getProject()->getProjectDefaultFormat(&pf);
        st.pixelAspect = pf.getPixelAspectRatio();
    }
    const int smpIdx = _samples.lock()->getValueAtTime(t);
    st.samples = (smpIdx + 1) * (smpIdx + 1);
    st.filter = (ScanlineFilter)_filter.lock()->getValueAtTime(t);
    st.filterWidth = _filterWidth.lock()->getValueAtTime(t);
    st.textureFiltering = _texFilter.lock()->getValueAtTime(t);
    st.output = ScanlineOutput::RGBA;
    st.ambient = _ambient.lock()->getValueAtTime(t);
    st.transparency = _transparency.lock()->getValueAtTime(t);
    st.zBuffer = _zBuffer.lock()->getValueAtTime(t);
    st.projectionMode = _projMode.lock()->getValueAtTime(t);
    st.timeSamples = mbSamples;
    st.depthOfField = _dof.lock()->getValueAtTime(t);
    st.sceneReflections = _sceneRefl.lock()->getValueAtTime(t);
    st.reflectionBounces = std::max( 1, _reflBounces.lock()->getValueAtTime(t) );
    st.reflectionSamples = std::max( 1, _reflSamples.lock()->getValueAtTime(t) );
    st.aoSamples = std::max( 1, _aoSamples.lock()->getValueAtTime(t) );
    st.aoDistance = std::max( 0., _aoDistance.lock()->getValueAtTime(t) );
    st.displacementEdge = std::max( 0.5, _dispDetail.lock()->getValueAtTime(t) );
    NodeRaster gpu;
    if ( _useGpu.lock()->getValueAtTime(t) && NodeRaster::usable() ) {
        st.raster = &gpu;
    }
    // which planes are asked for
    bool wantDepth = false, wantShadow = false, wantAO = false, wantP = false, wantN = false, wantUV = false, wantMV = false;
    bool wantPass[7] = { false, false, false, false, false, false, false };
    for (std::list<std::pair<ImagePlaneDesc, ImagePtr> >::const_iterator it = args.outputPlanes.begin(); it != args.outputPlanes.end(); ++it) {
        const std::string id = it->first.getPlaneID();
        wantDepth = wantDepth || ( id == depthPlane().getPlaneID() );
        wantShadow = wantShadow || ( id == shadowPlane().getPlaneID() );
        wantAO = wantAO || ( id == aoPlane().getPlaneID() );
        wantP = wantP || ( id == positionPlane().getPlaneID() );
        wantN = wantN || ( id == normalPlane().getPlaneID() );
        wantUV = wantUV || ( id == uvPlane().getPlaneID() );
        wantMV = wantMV || ( id == motionPlane().getPlaneID() );
        for (int i = 0; i < 7; ++i) {
            wantPass[i] = wantPass[i] || ( id == passPlane(i).getPlaneID() );
        }
    }
    std::vector<float> passBuf[7];
    std::vector<float> buf, depthBuf, shadowBuf, aoBuf, posBuf, nrmBuf, uvBuf, mvBuf;
    ScanlineAOV aov;
    std::vector<std::vector<SolvDeep::Fragment> > fragments;
    aov.deep = deep ? &fragments : 0;
    SolvDeep::MutablePtr fogLayers;
    aov.fogDeep = deep ? &fogLayers : 0;
    aov.depth = wantDepth ? &depthBuf : 0;
    aov.depthInverse = _depthMode.lock()->getValueAtTime(t) == 0;
    aov.shadow = wantShadow ? &shadowBuf : 0;
    aov.ao = wantAO ? &aoBuf : 0;
    aov.position = wantP ? &posBuf : 0;
    aov.normal = wantN ? &nrmBuf : 0;
    aov.uv = wantUV ? &uvBuf : 0;
    aov.motion = wantMV ? &mvBuf : 0;
    for (int i = 0; i < eScanlinePassCount; ++i) {
        aov.pass[i] = wantPass[i] ? &passBuf[i] : 0;
    }
    aov.material = wantPass[6] ? &passBuf[6] : 0;
    P3::InfoImage particles;
    std::map<std::string, std::pair<int, int> > particlePlanes;
    for (int i = 0; i < P3::ePasses; ++i) {
        for (int q = 0; (i != P3::ePassMotion) && (q < P3::passParts(i)); ++q) { particlePlanes[particlePlane(i, q).getPlaneID()] = std::make_pair(i, q); }
    }
    for (std::list<std::pair<ImagePlaneDesc, ImagePtr> >::const_iterator it = args.outputPlanes.begin(); it != args.outputPlanes.end(); ++it) {
        if ( particlePlanes.count( it->first.getPlaneID() ) ) { aov.particles = &particles; }
    }
    Scene nextScene;
    if (wantMV) {
        std::string cp;
        sceneAt(t + 1., &nextScene, &cp);
        aov.motionNext = &nextScene;
    }
    // lens distortion: render the undistorted image over the area the distorted pixels look at, then resample
    double dK1 = 0., dK2 = 0., dCx = 0., dCy = 0.;
    bool distort = false;
    if ( _applyDistortion.lock()->getValueAtTime(t) ) {
        const Prim* cp = scene.find(camPath);
        if ( cp && cp->camera && cp->camera->distortion && ( (cp->camera->distortK1 != 0.) || (cp->camera->distortK2 != 0.) ) ) {
            distort = true;
            dK1 = cp->camera->distortK1;
            dK2 = cp->camera->distortK2;
            const double hw = (st.formatX2 - st.formatX1) * 0.5;
            dCx = (st.formatX1 + st.formatX2) * 0.5 + cp->camera->distortCenter[0] * hw;
            dCy = (st.formatY1 + st.formatY2) * 0.5 + cp->camera->distortCenter[1] * hw;
        }
    }
    const double distHalfW = std::max(1., (st.formatX2 - st.formatX1) * 0.5);
    auto undistort = [&](double x, double y, double* ux, double* uy) {
        const double dx = (x - dCx) / distHalfW, dy = (y - dCy) / distHalfW;
        const double r2 = dx * dx + dy * dy;
        const double f = 1. + dK1 * r2 + dK2 * r2 * r2;
        *ux = dCx + dx * f * distHalfW;
        *uy = dCy + dy * f * distHalfW;
    };
    const int outX = st.originX, outY = st.originY, outW = st.width, outH = st.height;
    if (distort) {
        // bounds of the source area along the ROI border (the mapping is monotonic per ray for small k)
        double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
        const int N = 64;
        for (int i = 0; i <= N; ++i) {
            const double a = outX + (double)outW * i / N, b = outY + (double)outH * i / N;
            const double pts[4][2] = { { a, (double)outY }, { a, (double)(outY + outH) }, { (double)outX, b }, { (double)(outX + outW), b } };
            for (int k = 0; k < 4; ++k) {
                double ux, uy;
                undistort(pts[k][0], pts[k][1], &ux, &uy);
                x0 = std::min(x0, ux); y0 = std::min(y0, uy); x1 = std::max(x1, ux); y1 = std::max(y1, uy);
            }
        }
        // never more than 3x the output each way
        const double maxW = outW * 3., maxH = outH * 3.;
        const double cx = (x0 + x1) * 0.5, cy = (y0 + y1) * 0.5;
        const double w = std::min(maxW, x1 - x0 + 4.), h = std::min(maxH, y1 - y0 + 4.);
        st.originX = (int)std::floor(cx - w * 0.5);
        st.originY = (int)std::floor(cy - h * 0.5);
        st.width = std::max(1, (int)std::ceil(w) );
        st.height = std::max(1, (int)std::ceil(h) );
    }
    std::vector<const Scene*> steps;
    if ( mbScenes.empty() ) {
        steps.push_back(&scene);
    } else {
        for (const Scene& sc : mbScenes) {
            steps.push_back(&sc);
        }
    }
    scanlineRenderSteps(steps, camPath, st,
                        [&](const std::shared_ptr<void>& h) -> const TexImage* {
                            Solv3DTexRef* ref = static_cast<Solv3DTexRef*>( h.get() );
                            EffectInstancePtr e = ref ? ref->effect.lock() : EffectInstancePtr();
                            const TexKey key = e ? TexKey(e.get(), ref->fixedFrame ? ref->frame : 0.5) : TexKey(ref ? (const void*)ref->image.get() : 0, 0.);
                            std::map<TexKey, std::shared_ptr<TexImage> >::const_iterator it = texCache.find(key);
                            return it == texCache.end() ? (const TexImage*)0 : it->second.get();
                        },
                        0, &buf, aov);
    if (deep) {
        SolvDeep::MutablePtr d = SolvDeep::fromFragments(&fragments, st.originX, st.originY, st.width, SolvDeep::threadedRows);
        if (fogLayers) {
            std::vector<SolvDeep::ImagePtr> both;
            both.push_back(d);
            both.push_back(fogLayers);
            d = SolvDeep::combine(both, SolvDeep::threadedRows);
        }
        if (distort) {
            // whole pixels: samples can not be blended
            const SolvDeep::Image& src = *d;
            d = SolvDeep::make(outX, outY, outX + outW, outY + outH, std::vector<std::string>(1, "id"),
                               [&](int x, int y, std::vector<SolvDeep::Sample>* s, std::vector<float>* e) {
                double ux, uy;
                undistort(x + 0.5, y + 0.5, &ux, &uy);
                const int px = (int)std::floor(ux), py = (int)std::floor(uy);
                if ( !src.inside(px, py) ) {
                    return;
                }
                const size_t k = src.index(px, py);
                for (size_t i = src.start[k]; i < src.start[k + 1]; ++i) {
                    s->push_back(src.samples[i]);
                    e->push_back(src.extras[0].v[i]);
                }
            }, SolvDeep::threadedRows);
        }
        *deep = d;

        return eStatusOK;
    }
    const int partOriginX = st.originX, partOriginY = st.originY;
    if (distort) {
        const int sX = st.originX, sY = st.originY, sW = st.width, sH = st.height;
        auto resample = [&](std::vector<float>* b, int nc, bool linear) {
            if ( !b || b->empty() ) {
                return;
            }
            std::vector<float> out( (size_t)outW * outH * nc, 0.f );
            for (int y = 0; y < outH; ++y) {
                for (int x = 0; x < outW; ++x) {
                    double ux, uy;
                    undistort(outX + x + 0.5, outY + y + 0.5, &ux, &uy);
                    const double fx = ux - 0.5 - sX, fy = uy - 0.5 - sY;
                    float* o = &out[( (size_t)y * outW + x ) * nc];
                    if (linear) {
                        const int ix = (int)std::floor(fx), iy = (int)std::floor(fy);
                        const float ax = (float)(fx - ix), ay = (float)(fy - iy);
                        for (int j = 0; j < 2; ++j) {
                            for (int i = 0; i < 2; ++i) {
                                const int px = ix + i, py = iy + j;
                                if ( (px < 0) || (py < 0) || (px >= sW) || (py >= sH) ) {
                                    continue;
                                }
                                const float w = (i ? ax : 1.f - ax) * (j ? ay : 1.f - ay);
                                const float* src = &(*b)[( (size_t)py * sW + px ) * nc];
                                for (int c = 0; c < nc; ++c) {
                                    o[c] += w * src[c];
                                }
                            }
                        }
                    } else {
                        const int px = (int)std::floor(fx + 0.5), py = (int)std::floor(fy + 0.5);
                        if ( (px >= 0) && (py >= 0) && (px < sW) && (py < sH) ) {
                            const float* src = &(*b)[( (size_t)py * sW + px ) * nc];
                            for (int c = 0; c < nc; ++c) {
                                o[c] = src[c];
                            }
                        }
                    }
                }
            }
            b->swap(out);
        };
        resample(&buf, 4, true);
        resample(&shadowBuf, 1, true);
        // (nothing there = open)
        for (float& v : aoBuf) { v = 1.f - v; }
        resample(&aoBuf, 1, true);
        for (float& v : aoBuf) { v = 1.f - v; }
        resample(&depthBuf, 1, false);
        resample(&posBuf, 3, false);
        resample(&nrmBuf, 3, false);
        resample(&uvBuf, 2, false);
        resample(&mvBuf, 2, false);
        for (int i = 0; i < 7; ++i) {
            resample(&passBuf[i], 3, i < 6);
        }
        st.originX = outX;
        st.originY = outY;
        st.width = outW;
        st.height = outH;
    }
    const int partX = distort ? partOriginX : outX, partY = distort ? partOriginY : outY;
    // over bg
    ImagePtr bgImg;
    if ( getInput(2) ) {
        RectI roiPixel;
        const ImagePlaneDesc rgba = ImagePlaneDesc::getRGBAComponents();
        bgImg = getImage(2, t, args.originalScale, args.view, NULL, &rgba, false, true, eStorageModeRAM, 0, &roiPixel);
    }
    for (std::list<std::pair<ImagePlaneDesc, ImagePtr> >::const_iterator it = args.outputPlanes.begin(); it != args.outputPlanes.end(); ++it) {
        const ImagePtr& dst = it->second;
        const int dnc = (int)dst->getComponentsCount();
        Image::WriteAccess wa( dst.get() );
        {
            const std::map<std::string, std::pair<int, int> >::const_iterator pp = particlePlanes.find( it->first.getPlaneID() );
            if ( pp != particlePlanes.end() ) {
                for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                    float* d = (float*)wa.pixelAt(args.roi.x1, y);
                    for (int x = args.roi.x1; d && (x < args.roi.x2); ++x, d += dnc) {
                        // whole pixels: these values can not be blended
                        double ux = x + 0.5, uy = y + 0.5;
                        if (distort) { undistort(x + 0.5, y + 0.5, &ux, &uy); }
                        float v[4];
                        P3::passValue(pp->second.first, pp->second.second, particles.at( (int)std::floor(ux) - partX, (int)std::floor(uy) - partY ), v);
                        for (int c = 0; c < dnc; ++c) { d[c] = c < 4 ? v[c] : 0.f; }
                    }
                }
                continue;
            }
        }
        const bool isDepth = it->first.getPlaneID() == depthPlane().getPlaneID();
        const bool isShadow = it->first.getPlaneID() == shadowPlane().getPlaneID();
        const bool isAO = it->first.getPlaneID() == aoPlane().getPlaneID();
        if (isDepth || isShadow || isAO) {
            const std::vector<float>& src = isDepth ? depthBuf : (isAO ? aoBuf : shadowBuf);
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                float* d = (float*)wa.pixelAt(args.roi.x1, y);
                if (!d) {
                    continue;
                }
                for (int x = args.roi.x1; x < args.roi.x2; ++x, d += dnc) {
                    const size_t k = (size_t)(y - args.roi.y1) * st.width + (x - args.roi.x1);
                    const float v = k < src.size() ? src[k] : 0.f;
                    for (int c = 0; c < dnc; ++c) {
                        d[c] = v;
                    }
                }
            }
            continue;
        }
        {
            const std::string id = it->first.getPlaneID();
            const std::vector<float>* src = 0;
            int sn = 0;
            if ( id == positionPlane().getPlaneID() ) { src = &posBuf; sn = 3; }
            else if ( id == normalPlane().getPlaneID() ) { src = &nrmBuf; sn = 3; }
            else if ( id == uvPlane().getPlaneID() ) { src = &uvBuf; sn = 2; }
            else if ( id == motionPlane().getPlaneID() ) { src = &mvBuf; sn = 2; }
            for (int i = 0; i < 7 && !src; ++i) {
                if ( id == passPlane(i).getPlaneID() ) { src = &passBuf[i]; sn = 3; }
            }
            if (src) {
                for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                    float* d = (float*)wa.pixelAt(args.roi.x1, y);
                    if (!d) {
                        continue;
                    }
                    for (int x = args.roi.x1; x < args.roi.x2; ++x, d += dnc) {
                        const size_t k = (size_t)(y - args.roi.y1) * st.width + (x - args.roi.x1);
                        for (int c = 0; c < dnc; ++c) {
                            d[c] = ( (c < sn) && ( (k + 1) * sn <= src->size() ) ) ? (*src)[k * sn + c] : 0.f;
                        }
                    }
                }
                continue;
            }
        }
        std::shared_ptr<Image::ReadAccess> ra;
        int bnc = 0;
        RectI bb;
        if (bgImg && (bgImg->getBitDepth() == eImageBitDepthFloat)) {
            ra = std::make_shared<Image::ReadAccess>( bgImg.get() );
            bnc = (int)bgImg->getComponentsCount();
            bb = bgImg->getBounds();
        }
        for (int y = args.roi.y1; y < args.roi.y2; ++y) {
            float* d = (float*)wa.pixelAt(args.roi.x1, y);
            if (!d) {
                continue;
            }
            for (int x = args.roi.x1; x < args.roi.x2; ++x, d += dnc) {
                const float* s = &buf[( (size_t)(y - args.roi.y1) * st.width + (x - args.roi.x1) ) * 4];
                float b[4] = { 0, 0, 0, 0 };
                if ( ra && (x >= bb.x1) && (x < bb.x2) && (y >= bb.y1) && (y < bb.y2) ) {
                    const float* p = (const float*)ra->pixelAt(x, y);
                    if (p) {
                        for (int c = 0; c < std::min(4, bnc); ++c) {
                            b[c] = p[c];
                        }
                        if (bnc == 3) {
                            b[3] = 1.f;
                        }
                    }
                }
                float o[4];
                for (int c = 0; c < 4; ++c) {
                    o[c] = s[c] + b[c] * (1.f - s[3]);
                }
                for (int c = 0; c < dnc; ++c) {
                    d[c] = dnc == 1 ? o[3] : o[c];
                }
            }
        }
    }

    return eStatusOK;
}


bool
Solv3DCamera::isContentTimeVarying() const
{
    KnobBoolPtr imp = _importFile.lock();
    KnobBoolPtr live = _liveRead.lock();
    KnobBoolPtr hold = _holdOn.lock();
    KnobFilePtr f = _file.lock();
    if ( !imp || !live || !f || !imp->getValue() || !live->getValue() || (hold && hold->getValue()) ) {
        return false;
    }

    return fileIsAnimated( f->getValue() );
}

bool
Solv3DReadGeo::isContentTimeVarying() const
{
    KnobBoolPtr hold = _holdOn.lock();
    KnobFilePtr f = _file.lock();
    if ( !f || (hold && hold->getValue()) ) {
        return false;
    }
    KnobBoolPtr seq = _sequence.lock();
    if ( seq && seq->getValue() && isSplatName( f->getValue() ) ) {
        return true;
    }

    return fileIsAnimated( f->getValue() );
}

NATRON_NAMESPACE_EXIT
