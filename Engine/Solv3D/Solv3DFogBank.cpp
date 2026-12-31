/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/Solv3D/Solv3DFogBank.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <list>
#include <sstream>

#include <QtCore/QCoreApplication>
#include <QtCore/QThread>

#include "Engine/AppInstance.h"
#include "Engine/Format.h"
#include "Engine/Project.h"
#include "Engine/Solv3D/Solv3DKnobHelpers.h"
#include "Engine/Solv3D/SolvFog.h"
#include "Engine/Solv3D/SolvSplats.h"

NATRON_NAMESPACE_ENTER

using namespace Solv3D;

namespace {
template <class C>
KnobIntPtr
makeWhole(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label, int def, int lo, int hi, const char* hint)
{
    KnobIntPtr k = AppManager::createKnob<KnobInt>( fx, std::string(label) );
    k->setName(name);
    k->setDefaultValue(def);
    k->setMinimum(lo);
    k->setDisplayMinimum(lo);
    k->setDisplayMaximum(hi);
    k->setHintToolTip( std::string(hint) );
    parent->addKnob(k);

    return k;
}

KnobColorPtr
makeRgb(EffectInstance* fx, const KnobPagePtr& page, const char* name, const char* label, double r, double g, double b, const char* hint)
{
    KnobColorPtr k = AppManager::createKnob<KnobColor>( fx, std::string(label), 3 );
    k->setName(name);
    k->setDefaultValue(r, 0);
    k->setDefaultValue(g, 1);
    k->setDefaultValue(b, 2);
    k->setHintToolTip( std::string(hint) );
    page->addKnob(k);

    return k;
}

KnobDoublePtr
makePair(EffectInstance* fx, const KnobPagePtr& page, const char* name, const char* label, const char* a, const char* b, double va, double vb, double lo, double hi, const char* hint)
{
    KnobDoublePtr k = makeDouble(fx, page, name, label, 2, va, lo, hi, hint);
    k->setDefaultValue(vb, 1);
    k->setDimensionName(0, a);
    k->setDimensionName(1, b);

    return k;
}

void
least(const KnobDoublePtr& k, double v)
{
    for (int d = 0; d < k->getDimension(); ++d) { k->setMinimum(v, d); }
}

struct NoisePreset { double amount; int look; double size[3], coverage, softness, wind[3], evolve; };
struct FogPreset
{
    const char* name;
    int shape;
    double size[3], density, most;
    double from, to, in, out, fade;
    double sides[3][2];
    double nearColor[3], farColor[3], colorTo;
    NoisePreset tear, noise[3];
};

// centimetres. The first one is what a new node has
const FogPreset kFogPresets[] = {
    { "ground fog", 0, { 6000, 200, 6000 }, 1.2, 0.95, 100, 5000, 500, 0, 400, { { 0.2, 0.2 }, { 0, 0.8 }, { 0.2, 0.2 } }, { 0.5, 0.53, 0.57 }, { 0.56, 0.59, 0.63 }, 6000,
      { 0.6, 0, { 250, 120, 250 }, 0.55, 0.7, { 1, 0, 0.4 }, 0.004 },
      { { 0.8, 0, { 600, 120, 600 }, 0.55, 0.7, { 1, 0, 0.4 }, 0.004 }, { 0, 0, { 200, 80, 200 }, 0.5, 0.6, { 1.4, 0, 0.6 }, 0.006 }, { 0, 2, { 300, 100, 300 }, 0.4, 0.6, { 2, 0, 0.8 }, 0.006 } } },
    { "fog bank", 0, { 8000, 1000, 3000 }, 1., 1., 100, 5000, 500, 0, 800, { { 0.3, 0.3 }, { 0, 0.6 }, { 0.35, 0.35 } }, { 0.52, 0.55, 0.58 }, { 0.58, 0.6, 0.63 }, 8000,
      { 0.75, 1, { 700, 450, 700 }, 0.6, 0.6, { 0.8, 0, 0.3 }, 0.003 },
      { { 0.6, 0, { 1200, 600, 1200 }, 0.6, 0.7, { 0.8, 0, 0.3 }, 0.003 }, { 0.5, 1, { 350, 220, 350 }, 0.6, 0.7, { 1.1, 0.1, 0.4 }, 0.005 }, { 0, 2, { 300, 100, 300 }, 0.4, 0.6, { 2, 0, 0.8 }, 0.006 } } },
    { "distance haze", 2, { 6000, 200, 6000 }, 0.1, 0.9, 500, 40000, 6000, 0, 0, { { 0.2, 0.2 }, { 0, 0.8 }, { 0.2, 0.2 } }, { 0.42, 0.5, 0.6 }, { 0.55, 0.62, 0.7 }, 40000,
      { 0, 0, { 250, 120, 250 }, 0.55, 0.7, { 1, 0, 0.4 }, 0.004 },
      { { 0.3, 0, { 6000, 1500, 6000 }, 0.6, 0.9, { 3, 0, 1 }, 0.002 }, { 0, 0, { 200, 80, 200 }, 0.5, 0.6, { 1.4, 0, 0.6 }, 0.006 }, { 0, 2, { 300, 100, 300 }, 0.4, 0.6, { 2, 0, 0.8 }, 0.006 } } },
    { "mist wisps", 0, { 3000, 350, 3000 }, 1.8, 0.8, 100, 5000, 500, 0, 300, { { 0.3, 0.3 }, { 0.15, 0.6 }, { 0.3, 0.3 } }, { 0.5, 0.53, 0.57 }, { 0.55, 0.58, 0.62 }, 5000,
      { 0.5, 0, { 250, 120, 250 }, 0.5, 0.7, { 1, 0, 0.4 }, 0.004 },
      { { 1, 2, { 500, 130, 500 }, 0.35, 0.35, { 1.2, 0, 0.5 }, 0.006 }, { 0.9, 0, { 900, 300, 900 }, 0.4, 0.4, { 0.8, 0, 0.3 }, 0.004 }, { 0, 2, { 300, 100, 300 }, 0.4, 0.6, { 2, 0, 0.8 }, 0.006 } } } };
const int kFogPresetCount = (int)( sizeof(kFogPresets) / sizeof(kFogPresets[0]) );

void
setAll(const KnobDoubleWPtr& w, const double* v)
{
    const KnobDoublePtr k = w.lock();
    for (int d = 0; d < k->getDimension(); ++d) { k->setValue(v[d], ViewSpec::all(), d); }
}

void
startNoise(const SolvDeepNoiseKnobs& k, const NoisePreset& p, bool asDefault)
{
    const auto put = [&](const KnobDoubleWPtr& w, const double* v) {
        const KnobDoublePtr q = w.lock();
        for (int d = 0; asDefault && (d < q->getDimension()); ++d) { q->setDefaultValue(v[d], d); }
        if (!asDefault) { setAll(w, v); }
    };
    put(k.amount, &p.amount);
    put(k.size, p.size);
    put(k.coverage, &p.coverage);
    put(k.softness, &p.softness);
    put(k.wind, p.wind);
    put(k.evolve, &p.evolve);
    if (asDefault) { k.look.lock()->setDefaultValue(p.look); } else { k.look.lock()->setValue(p.look); }
}

// the fog of the 3D view: the last few are kept, so an unchanged one is not made (and sent to the graphics card) again
std::shared_ptr<Mesh>
previewOf(const Fog& f, const Mat4& world)
{
    struct Kept { std::string key; std::shared_ptr<Mesh> mesh; };
    static std::list<Kept> kept;    // main thread only
    std::ostringstream o;
    o.precision(10);
    const auto add = [&o](const double* v, int n) { for (int i = 0; i < n; ++i) { o << v[i] << ' '; } };
    const auto noise = [&](const SolvDeep::Noise& n) {
        o << n.look << ' ' << n.detail << ' ' << n.roughness << ' ' << n.coverage << ' ' << n.softness << ' ' << n.evolution << ' ' << n.amount << ' ';
        add(n.size, 3);
        add(n.offset, 3);
    };
    o << f.shape << ' ' << f.density << ' ' << f.featherCurve << ' ' << f.from << ' ' << f.to << ' ' << f.in << ' ' << f.out << ' ' << f.clear << ' ' << f.fade << ' ' << f.tear << ' '
      << f.rampInScene << ' ' << f.rampCurve << ' ' << f.noiseMoves << ' ' << f.locked << ' ';
    add(f.feather, 6);
    add(f.frame, 4);
    noise(f.tearNoise);
    for (const Fog::Ramp& r : f.ramp) { o << r.on << ' ' << r.v0 << ' ' << r.v1 << ' ' << r.p0 << ' ' << r.p1 << ' '; }
    for (const Fog::Layer& l : f.layer) { o << l.mix << ' ' << l.amount << ' '; noise(l.noise); }
    add(&f.nearColor.x, 1); add(&f.nearColor.y, 1); add(&f.nearColor.z, 1);
    add(&f.farColor.x, 1); add(&f.farColor.y, 1); add(&f.farColor.z, 1);
    add(&world.m[0][0], 16);
    if (f.shape == Fog::eCamera) { add(&f.lockClip.m[0][0], 16); }
    const std::string key = o.str();
    for (std::list<Kept>::iterator it = kept.begin(); it != kept.end(); ++it) {
        if (it->key == key) {
            kept.splice(kept.begin(), kept, it);

            return kept.front().mesh;
        }
    }
    const std::vector<FogDot> dots = fogDots(f, world, 24);
    std::shared_ptr<Mesh> m;
    if ( !dots.empty() ) {
        std::shared_ptr<Splats> s = std::make_shared<Splats>();
        s->resize(dots.size(), 0);
        s->linear = true;
        // the way the sheets of the shape are turned
        const Mat4 turn = f.shape == Fog::eCamera ? f.lockView.inverse() : world;
        Vec3 c[3];
        for (int i = 0; i < 3; ++i) { c[i] = normalize( Vec3(turn.m[0][i], turn.m[1][i], turn.m[2][i]) ); }
        c[2] = cross(c[0], c[1]);
        const double w4 = 1. + c[0].x + c[1].y + c[2].z;
        double q[4] = { 1, 0, 0, 0 };
        if (w4 > 1e-4) {
            const double r = 0.5 / std::sqrt(w4);
            q[0] = 0.25 / r; q[1] = (c[1].z - c[2].y) * r; q[2] = (c[2].x - c[0].z) * r; q[3] = (c[0].y - c[1].x) * r;
        } else {
            // half a turn around the axis that stays
            const double v[3] = { std::sqrt( std::max(0., (c[0].x + 1.) * 0.5) ), std::sqrt( std::max(0., (c[1].y + 1.) * 0.5) ), std::sqrt( std::max(0., (c[2].z + 1.) * 0.5) ) };
            const int b = v[0] > v[1] ? (v[0] > v[2] ? 0 : 2) : (v[1] > v[2] ? 1 : 2);
            q[0] = 0.;
            for (int i = 0; i < 3; ++i) { q[i + 1] = v[i] * ( (i == b) || ( (b == 0 ? (i == 1 ? c[0].y : c[0].z) : b == 1 ? (i == 0 ? c[1].x : c[1].z) : (i == 0 ? c[2].x : c[2].y) ) >= 0. ) ? 1. : -1. ); }
        }
        for (size_t i = 0; i < dots.size(); ++i) {
            const FogDot& d = dots[i];
            const double at[3] = { d.at.x, d.at.y, d.at.z };
            for (int k = 0; k < 3; ++k) {
                s->pos[i * 3 + k] = (float)at[k];
                s->scale[i * 3 + k] = (float)(d.size[k] * 0.55);
                s->color[i * 3 + k] = d.rgb[k];
            }
            for (int k = 0; k < 4; ++k) { s->rot[i * 4 + k] = (float)q[k]; }
            s->alpha[i] = std::min(0.95f, d.alpha * 0.55f);  // they reach over each other
        }
        s->finish();
        m = makeSplatMesh(s);
        m->splatSpace = 2;
        m->splatDegree = 0;
        m->splatRelight = m->splatShadow = m->splatShape = 0.;
    }
    kept.push_front( Kept{ key, m } );
    if (kept.size() > 12) { kept.pop_back(); }

    return m;
}
} // namespace

std::string
Solv3DFogBank::getPluginDescription() const
{
    return "Fog in the 3D scene: ground fog, banks, haze that adds depth, wisps. It is a stack of soft sheets across the view, with noise that stays in its place when the "
           "camera moves. Objects stand in it softly, without hard lines. Connect it to a Scene and render it with ScanlineRender.\n"
           "The shape is a box, a ball or the view of the camera between two distances. The sides fade out on their own, by the shape or by the edges of the picture, "
           "and noise can eat into them. Three layers of noise and ramps along x, y and z change the density inside.\n"
           "The deep nodes get every sheet as a sample with a thickness, so holdouts and DeepMerge work with it.";
}

std::string
Solv3DFogBank::getInputHint(int i) const
{
    return i == 1 ? "Camera for the shape 'camera view', for the edges of the picture and for the fade at the lens. Without it: the camera that renders. Connect it to see the fog of "
           "the camera view in the 3D view." : "Parent: the shape moves with it (Axis, Camera, another object).";
}

bool
Solv3DFogBank::isContentTimeVarying() const
{
    return _tear.moves() || _noise[0].moves() || _noise[1].moves() || _noise[2].moves();
}

void
Solv3DFogBank::initializeKnobs()
{
    const FogPreset& d = kFogPresets[0];
    KnobPagePtr page = makePage(this, "FogBank");
    std::vector<std::string> names(1, "choose a preset");
    for (int i = 0; i < kFogPresetCount; ++i) { names.push_back(kFogPresets[i].name); }
    KnobChoicePtr pr = makeChoice(this, page, "preset", "preset", names, 0, "Sets the shape, the density, the soft sides, the colours and the noise. The position, the ramps and the light stay. "
                                  "The sizes are for scenes in centimetres: see scene scale.");
    pr->setEvaluateOnChange(false);
    _preset = pr;
    KnobDoublePtr k = makeDouble(this, page, "scene_scale", "scene scale", 1, 1., 0.01, 10., "Scene units for 1 cm. All sizes and distances of this node are multiplied with it. "
                                 "0.01 = the scene is in metres. A tracked camera with a free scale: change it until the fog has the right size.");
    least(k, 1e-6);
    k->setAnimationEnabled(false);
    _unit = k;
    const char* sh[3] = { "box", "ball", "camera view" };
    _shape = makeChoice(this, page, "shape", "shape", std::vector<std::string>(sh, sh + 3), d.shape,
                        "box: stands on its position, handle in the 3D view. ball: around its position. camera view: everything the camera sees between two distances, for haze and depth.");
    k = makeDouble(this, page, "size", "size", 3, 200., 10., 10000., "Width, height and depth of the box or ball. The scale of the transform works too.");
    for (int i = 0; i < 3; ++i) { k->setDefaultValue(d.size[i], i); }
    least(k, 1e-3);
    _size = k;
    k = makeDouble(this, page, "density", "density", 1, d.density, 0., 5., "1 hides about two thirds of what is 10 m behind the front of the fog. Haze: 0.05.");
    least(k, 0.);
    _density = k;
    k = makeDouble(this, page, "limit", "limit", 1, d.most, 0., 1., "The fog never hides more than this, however deep it is. 1 = it can become solid.");
    least(k, 0.);
    _most = k;
    makeDivider(this, page, "color_divider");
    _nearColor = makeRgb(this, page, "near_color", "near color", d.nearColor[0], d.nearColor[1], d.nearColor[2], "Colour of the fog close to the camera. With lights: how much it gives back.");
    _farColor = makeRgb(this, page, "far_color", "far color", d.farColor[0], d.farColor[1], d.farColor[2], "Colour of the fog far away. Pick it from the plate, near the horizon.");
    _colorDist = makePair(this, page, "color_distance", "color distance", "near", "far", 0., d.colorTo, 0., 20000., "Distance from the camera of the near and of the far colour.");
    makeDivider(this, page, "lens_divider");
    k = makeDouble(this, page, "lens_clear", "clear at the lens", 1, 0., 0., 1000., "No fog up to this distance from the camera.");
    least(k, 0.);
    _clear = k;
    k = makeDouble(this, page, "lens_fade", "fade at the lens", 1, d.fade, 0., 2000., "The sheets fade in over this distance. The camera can fly through the fog without anything popping.");
    least(k, 0.);
    _fade = k;
    makeDivider(this, page, "camera_divider");
    k = makeDouble(this, page, "camera_from", "from", 1, d.from, 0., 10000., "camera view: distance where the fog starts.");
    least(k, 0.);
    _from = k;
    k = makeDouble(this, page, "camera_to", "to", 1, d.to, 0., 50000., "camera view: distance where the fog ends. What is farther away is seen through all of it.");
    least(k, 0.);
    _to = k;
    k = makeDouble(this, page, "camera_in", "soft start", 1, d.in, 0., 10000., "camera view: distance the fog needs to get to its density.");
    least(k, 0.);
    _in = k;
    k = makeDouble(this, page, "camera_out", "soft end", 1, d.out, 0., 10000., "camera view: distance over which it goes away again before the end.");
    least(k, 0.);
    _out = k;
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page);

    page = makePage(this, "Feather");
    const char* cv[4] = { "linear", "smooth", "slow", "fast" };
    const std::vector<std::string> curves(cv, cv + 4);
    _curve = makeChoice(this, page, "feather_curve", "falloff", curves, 1, "How the sides fade. slow: thin for a long way, then dense. fast: dense soon.");
    const char* fn[3] = { "feather_x", "feather_y", "feather_z" };
    const char* fl[3] = { "feather x", "feather y", "feather z" };
    const char* fa[3][2] = { { "left", "right" }, { "bottom", "top" }, { "back", "front" } };
    for (int i = 0; i < 3; ++i) {
        k = makePair(this, page, fn[i], fl[i], fa[i][0], fa[i][1], d.sides[i][0], d.sides[i][1], 0., 1.,
                     "box: soft part of the two sides, as a part of the size. 0 = hard, 0.5 = up to the middle, 1 = up to the other side.");
        least(k, 0.);
        _feather[i] = k;
    }
    k = makeDouble(this, page, "feather_ball", "feather", 1, 0.6, 0., 1., "ball: soft part, from the border to the middle. 1 = only the middle is full.");
    least(k, 0.);
    _ball = k;
    makeDivider(this, page, "frame_divider");
    k = makePair(this, page, "frame_x", "frame x", "left", "right", 0., 0., 0., 1., "Fades to the left and right edge of the picture, as a part of its width. Works for every shape.");
    least(k, 0.);
    _frame[0] = k;
    k = makePair(this, page, "frame_y", "frame y", "bottom", "top", 0., 0., 0., 1., "Fades to the bottom and top edge of the picture, as a part of its height. Works for every shape.");
    least(k, 0.);
    _frame[1] = k;
    makeDivider(this, page, "tear_divider");
    _tear.create(this, page, d.tear.amount, "tear");
    _tear.amount.lock()->setLabel( std::string("break up") );
    _tear.amount.lock()->setHintToolTip( std::string("Noise that eats into the soft sides, so they do not look like a gradient. It needs a feather to work on.") );
    startNoise(_tear, d.tear, true);

    page = makePage(this, "Noise");
    _moves = makeBool(this, page, "noise_moves", "noise moves with the shape", false, "Off: the noise stays in the scene and the shape cuts a piece out of it. On: it is carried along with the shape.");
    const char* mx[4] = { "multiply", "add", "subtract", "max" };
    for (int i = 0; i < 3; ++i) {
        const std::string n = std::to_string(i + 1), id = "noise" + n;
        makeDivider( this, page, (id + "_top").c_str() );
        _mix[i] = makeChoice( this, page, (id + "_mix").c_str(), ("noise " + n).c_str(), std::vector<std::string>(mx, mx + 4), 0,
                              i ? "How it goes together with the noise above. multiply: holes in it. add: more fog. subtract: takes fog away. max: the denser one." :
                              "How it goes together with the even fog. multiply: holes in it. add: more fog. subtract: takes fog away." );
        _noise[i].create(this, page, 0., id);
        startNoise(_noise[i], d.noise[i], true);
    }

    page = makePage(this, "Ramps");
    const char* rs[2] = { "shape", "scene" };
    _rampSpace = makeChoice(this, page, "ramp_space", "places in", std::vector<std::string>(rs, rs + 2), 0,
                            "shape: 0 is one side of the shape and 1 is the other one (camera view: the edges of the picture, z = start to end). scene: positions in the scene.");
    _rampCurve = makeChoice(this, page, "ramp_curve", "falloff", curves, 0, "How it goes from the first value to the second one.");
    const char* ax[3] = { "x", "y", "z" };
    for (int i = 0; i < 3; ++i) {
        const std::string a(ax[i]);
        makeDivider( this, page, ("ramp_" + a + "_top").c_str() );
        _rampOn[i] = makeBool( this, page, ("ramp_" + a).c_str(), ("ramp " + a).c_str(), false, "Changes the density along this axis." );
        k = makePair(this, page, ("ramp_" + a + "_value").c_str(), "density", "from", "to", 1., 0., 0., 2., "Density at the first and at the second place, times the density of the fog. Swap them to turn it around.");
        least(k, 0.);
        _rampValue[i] = k;
        _rampPlace[i] = makePair(this, page, ("ramp_" + a + "_place").c_str(), "place", "from", "to", 0., 1., 0., 1., "Where it starts and ends. Before and after it the value stays the same.");
    }

    page = makePage(this, "Light");
    _lights = makeBool(this, page, "use_lights", "use the lights", false, "Off: the fog has its colours. On: the lights of the scene light it, with beams and with the shadows of the objects in it. Slower.");
    k = makeDouble(this, page, "light_amount", "amount", 1, 1., 0., 1., "0 = the colours as they are, 1 = only what the lights give.");
    least(k, 0.);
    _light = k;
    k = makeDouble(this, page, "light_forward", "glow towards the light", 1, 0.4, 0., 0.9, "The fog is brighter when the camera looks towards a light, as real fog is.");
    least(k, 0.);
    k->setMaximum(0.95);
    _forward = k;
    _shadows = makeBool(this, page, "light_shadows", "shadows in the fog", true, "Objects throw shadows into the fog. Off: faster.");

    page = makePage(this, "Quality");
    const char* me[2] = { "cards (fast)", "volume (fine)" };
    _method = makeChoice(this, page, "method", "method", std::vector<std::string>(me, me + 2), 0,
                         "cards: one look into the noise for every sheet. Quick, a little crisper. volume: several looks for every sheet, smooth in the depth, slower. Both are placed the same way.");
    _sheets = makeWhole(this, page, "sheets", "sheets", 16, 1, 64, "How many sheets stand in the depth. More: finer in the depth, slower, more deep samples. 8 for haze, 16 to 24 for banks, 48 for lights with sharp shadows.");
    _looks = makeWhole(this, page, "looks", "looks per sheet", 3, 1, 8, "volume: how often the noise and the light are looked at inside of every sheet. More for thin beams.");
    const char* re[3] = { "full", "half", "quarter" };
    _resolution = makeChoice(this, page, "resolution", "resolution", std::vector<std::string>(re, re + 3), 1,
                             "The fog is worked out for every, every second or every fourth pixel. The borders of objects in it are always sharp.");
    makeDivider(this, page, "view_divider");
    _preview = makeBool(this, page, "preview", "show in the 3D view", true, "A rough picture of the fog in the 3D view. It is not rendered.");
    refresh();
}

void
Solv3DFogBank::refresh()
{
    const int s = _shape.lock()->getValue();
    const bool cam = s == Fog::eCamera;
    _size.lock()->setAllDimensionsEnabled(!cam);
    for (const KnobDoubleWPtr& k : { _from, _to, _in, _out }) { k.lock()->setAllDimensionsEnabled(cam); }
    for (const KnobDoubleWPtr& k : _feather) { k.lock()->setAllDimensionsEnabled(s == Fog::eBox); }
    _ball.lock()->setAllDimensionsEnabled(s == Fog::eBall);
    for (int i = 0; i < 3; ++i) {
        const bool on = _rampOn[i].lock()->getValue();
        _rampValue[i].lock()->setAllDimensionsEnabled(on);
        _rampPlace[i].lock()->setAllDimensionsEnabled(on);
    }
    const bool lit = _lights.lock()->getValue();
    _light.lock()->setAllDimensionsEnabled(lit);
    _forward.lock()->setAllDimensionsEnabled(lit);
    _shadows.lock()->setAllDimensionsEnabled(lit);
    _looks.lock()->setAllDimensionsEnabled(_method.lock()->getValue() == 1);
}

void
Solv3DFogBank::usePreset(int i)
{
    const FogPreset& p = kFogPresets[i];
    beginChanges();
    _shape.lock()->setValue(p.shape);
    setAll(_size, p.size);
    setAll(_density, &p.density);
    setAll(_most, &p.most);
    setAll(_from, &p.from);
    setAll(_to, &p.to);
    setAll(_in, &p.in);
    setAll(_out, &p.out);
    setAll(_fade, &p.fade);
    for (int a = 0; a < 3; ++a) {
        setAll(_feather[a], p.sides[a]);
        _nearColor.lock()->setValue(p.nearColor[a], ViewSpec::all(), a);
        _farColor.lock()->setValue(p.farColor[a], ViewSpec::all(), a);
        _mix[a].lock()->setValue(0);
        startNoise(_noise[a], p.noise[a], false);
    }
    const double dist[2] = { 0., p.colorTo };
    setAll(_colorDist, dist);
    startNoise(_tear, p.tear, false);
    endChanges();
    refresh();
}

bool
Solv3DFogBank::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool mainThread)
{
    if ( k == _preset.lock().get() ) {
        if ( (reason == eValueChangedReasonUserEdited) && (_preset.lock()->getValue() > 0) ) {
            usePreset(_preset.lock()->getValue() - 1);
        }

        return true;
    }
    if ( ( k == _shape.lock().get() ) || ( k == _method.lock().get() ) || ( k == _lights.lock().get() ) ||
         ( k == _rampOn[0].lock().get() ) || ( k == _rampOn[1].lock().get() ) || ( k == _rampOn[2].lock().get() ) ) {
        refresh();

        return true;
    }

    return Solv3DNode::knobChanged(k, reason, view, time, mainThread);
}

void
Solv3DFogBank::buildScene(double t, Scene* scene)
{
    std::shared_ptr<Fog> f = std::make_shared<Fog>();
    const double unit = std::max( 1e-6, _unit.lock()->getValueAtTime(t) );
    const auto at = [t](const KnobDoubleWPtr& k, int d = 0) { return k.lock()->getValueAtTime(t, d); };
    const auto noise = [&](const SolvDeepNoiseKnobs& k) {
        SolvDeep::Noise n = k.at(t);
        for (int i = 0; i < 3; ++i) {
            n.size[i] *= unit;
            n.offset[i] *= unit;
        }

        return n;
    };
    f->shape = _shape.lock()->getValueAtTime(t);
    f->density = std::max( 0., at(_density) ) / unit;
    f->most = std::max( 0., std::min( 1., at(_most) ) );
    f->nearColor = Vec3( _nearColor.lock()->getValueAtTime(t, 0), _nearColor.lock()->getValueAtTime(t, 1), _nearColor.lock()->getValueAtTime(t, 2) );
    f->farColor = Vec3( _farColor.lock()->getValueAtTime(t, 0), _farColor.lock()->getValueAtTime(t, 1), _farColor.lock()->getValueAtTime(t, 2) );
    f->colorFrom = at(_colorDist, 0) * unit;
    f->colorTo = at(_colorDist, 1) * unit;
    f->clear = at(_clear) * unit;
    f->fade = at(_fade) * unit;
    f->from = at(_from) * unit;
    f->to = at(_to) * unit;
    f->in = at(_in) * unit;
    f->out = at(_out) * unit;
    f->featherCurve = _curve.lock()->getValueAtTime(t);
    for (int i = 0; i < 6; ++i) { f->feather[i] = f->shape == Fog::eBall ? at(_ball) : at(_feather[i / 2], i % 2); }
    for (int i = 0; i < 4; ++i) { f->frame[i] = at(_frame[i / 2], i % 2); }
    f->tearNoise = noise(_tear);
    f->tear = f->tearNoise.amount;
    f->tearNoise.amount = 1.;
    f->noiseMoves = _moves.lock()->getValueAtTime(t);
    f->rampInScene = _rampSpace.lock()->getValueAtTime(t) == 1;
    f->rampCurve = _rampCurve.lock()->getValueAtTime(t);
    for (int i = 0; i < 3; ++i) {
        Fog::Layer& l = f->layer[i];
        l.mix = _mix[i].lock()->getValueAtTime(t);
        l.noise = noise(_noise[i]);
        l.amount = l.noise.amount;
        l.noise.amount = 1.;
        Fog::Ramp& r = f->ramp[i];
        r.on = _rampOn[i].lock()->getValueAtTime(t);
        r.v0 = at(_rampValue[i], 0);
        r.v1 = at(_rampValue[i], 1);
        r.p0 = at(_rampPlace[i], 0);
        r.p1 = at(_rampPlace[i], 1);
    }
    f->light = _lights.lock()->getValueAtTime(t) ? std::max( 0., std::min( 1., at(_light) ) ) : 0.;
    f->forward = std::max( 0., std::min( 0.95, at(_forward) ) );
    f->shadows = _shadows.lock()->getValueAtTime(t);
    const bool fine = _method.lock()->getValueAtTime(t) == 1;
    f->sheets = std::max( 1, std::min( 256, _sheets.lock()->getValueAtTime(t) ) );
    f->looks = fine ? std::max( 1, std::min( 16, _looks.lock()->getValueAtTime(t) ) ) : 1;
    f->coarse = 1 << std::max( 0, std::min( 2, _resolution.lock()->getValueAtTime(t) ) );
    Scene cs;
    if ( inputScene(this, 1, t, &cs) ) {
        const std::string path = cs.firstCamera();
        const Prim* c = path.empty() ? 0 : cs.find(path);
        if (c && c->camera) {
            Format pf;
            getApp()->getProject()->getProjectDefaultFormat(&pf);
            f->locked = true;
            f->lockView = cs.worldMatrix(path).inverse();
            f->lockClip = c->camera->projection( pf.width() * pf.getPixelAspectRatio() / std::max(1., (double)pf.height()) ) * f->lockView;
        }
    }
    const bool cam = f->shape == Fog::eCamera;
    Mat4 place;
    if (!cam) {
        const Vec3 size( std::max( 1e-6, at(_size, 0) * unit ), std::max( 1e-6, at(_size, 1) * unit ), std::max( 1e-6, at(_size, 2) * unit ) );
        // a box stands on its position
        place = parentAt(0, t) * _xf.matrix(t) * Mat4::translate( Vec3(0., f->shape == Fog::eBox ? size.y * 0.5 : 0., 0.) ) * Mat4::scale(size);
    }
    // no owner on the fog and its picture: the 3D view adds the outline (with the handle) when the node is selected and nothing in the scene is its own
    Prim& p = scene->define(primPath() + "_fog", PrimType::Xform);
    p.fog = f;
    p.local = place;
    p.selectable = p.editable = false;
    const auto guide = [&](const std::string& path, const std::shared_ptr<Mesh>& m, const Mat4& local) -> Prim& {
        Prim& g = scene->define(path, PrimType::Mesh);
        g.mesh = m;
        g.local = local;
        g.render = 0;
        g.selectable = g.editable = false;
        g.castShadow = g.receiveShadow = false;
        g.attributes["purpose"] = "guide";

        return g;
    };
    // renders do not need the picture
    if ( _preview.lock()->getValueAtTime(t) && qApp && ( QThread::currentThread() == qApp->thread() ) ) {
        if ( const std::shared_ptr<Mesh> m = previewOf(*f, place) ) { guide(primPath() + "_preview", m, Mat4()); }
    }
    std::shared_ptr<Mesh> line;
    if (!cam) {
        line = f->shape == Fog::eBox ? makeCube(1.) : makeSphere(0.5, 8, 16);
    } else if ( f->locked && (f->to > f->from) ) {
        // the view between the two distances
        line = makeCube(1.);
        const Mat4 back = f->lockClip.inverse(), world = f->lockView.inverse();
        for (Vec3& q : line->points) {
            const double x = q.x > 0. ? 1. : -1., y = q.y > 0. ? 1. : -1.;
            const Vec3 a = f->lockView.point( back.point( Vec3(x, y, -1.) ) ), b = f->lockView.point( back.point( Vec3(x, y, 0.) ) );
            const Vec3 dir = (b - a) * ( 1. / std::max(1e-12, a.z - b.z) );
            q = world.point( a + dir * ( (q.z > 0. ? f->from : f->to) + a.z ) );
        }
    }
    if (line) {
        Prim& g = guide(primPath(), line, place);
        g.display = 1;
        g.editable = !cam;
        g.region = true;
        g.node = nodeName();
    }
}

NATRON_NAMESPACE_EXIT
