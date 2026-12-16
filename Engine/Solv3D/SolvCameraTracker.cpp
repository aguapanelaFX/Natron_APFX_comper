/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// from <https://docs.python.org/3/c-api/intro.html#include-files>:
#include <Python.h>

#include "SolvCameraTracker.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <sstream>

#include <QtCore/QMetaObject>
#include <QtCore/QString>

#include "Global/GLIncludes.h"
#include "Global/KeySymbols.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/OverlaySupport.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/Solv3D/Solv3DKnobHelpers.h"

NATRON_NAMESPACE_ENTER

using SolvTrack::Marker;
using SolvTrack::Track;
using SolvTrack::TrackSet;
using SolvTrack::TrackSettings;

// ============================================================================ helpers

template <class C>
static KnobIntPtr
makeInt(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label,
        int def, int dmin, int dmax, const char* hint, bool newLine = true)
{
    KnobIntPtr k = AppManager::createKnob<KnobInt>( fx, std::string(label) );
    k->setName(name);
    k->setDefaultValue(def);
    k->setDisplayMinimum(dmin);
    k->setDisplayMaximum(dmax);
    k->setMinimum(dmin);
    k->setAnimationEnabled(false);
    k->setEvaluateOnChange(false);
    k->setHintToolTip( std::string(hint) );
    k->setAddNewLine(newLine);
    parent->addKnob(k);

    return k;
}

template <class C>
static KnobDoublePtr
makeParam(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label,
          double def, double dmin, double dmax, const char* hint)
{
    KnobDoublePtr k = makeDouble(fx, parent, name, label, 1, def, dmin, dmax, hint);
    k->setAnimationEnabled(false);
    k->setEvaluateOnChange(false);

    return k;
}

static KnobButtonPtr
makeButton(EffectInstance* fx, const KnobPagePtr& page, const char* name, const char* label, const char* hint, bool newLine = true)
{
    KnobButtonPtr b = AppManager::createKnob<KnobButton>( fx, std::string(label) );
    b->setName(name);
    b->setHintToolTip( std::string(hint) );
    b->setAddNewLine(newLine);
    b->setEvaluateOnChange(false);
    page->addKnob(b);

    return b;
}

static KnobStringPtr
makeLabel(EffectInstance* fx, const KnobPagePtr& page, const char* name, const char* label)
{
    KnobStringPtr s = AppManager::createKnob<KnobString>( fx, std::string(label) );
    s->setName(name);
    s->setAsLabel();
    s->setIsPersistent(false);
    s->setEvaluateOnChange(false);
    page->addKnob(s);

    return s;
}

// channel of an input at full resolution, row 0 = top of `roi`.
// mode 0: luminance of RGB, 1: alpha
static bool
renderChannel(const NodePtr& self,
              int inputNb,
              int frame,
              const RectI& roi,
              const RectD& rod,
              int mode,
              SolvTrack::Image* out)
{
    NodePtr input = self->getInput(inputNb);
    if (!input) {
        return false;
    }
    EffectInstancePtr effect = input->getEffectInstance();
    if (!effect) {
        return false;
    }
    std::list<ImagePlaneDesc> comps;
    comps.push_back( ImagePlaneDesc::getRGBAComponents() );
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
    ParallelRenderArgsSetter setter( frame, ViewIdx(0), true, false, abortInfo, self, 0,
                                     self->getApp()->getTimeLine().get(), NodePtr(), true, false, RenderStatsPtr() );
    EffectInstance::RenderRoIArgs args( frame, RenderScale::identity, 0, ViewIdx(0), false, roi, rod, comps, eImageBitDepthFloat, true,
                                        self->getEffectInstance().get(), eStorageModeRAM, frame );
    std::map<ImagePlaneDesc, ImagePtr> planes;
    if ( (effect->renderRoI(args, &planes) != EffectInstance::eRenderRoIRetCodeOk) || planes.empty() ) {
        return false;
    }
    const ImagePtr& img = planes.begin()->second;
    const int w = roi.width(), h = roi.height();
    *out = SolvTrack::Image(w, h);
    const RectI b = roi.intersect( img->getBounds() );
    if ( b.isNull() ) {
        return true;
    }
    Image::ReadAccess racc( img.get() );
    const int nc = (int)img->getComponentsCount();
    for (int y = b.y1; y < b.y2; ++y) {
        const float* src = (const float*)racc.pixelAt(b.x1, y);
        if (!src) {
            continue;
        }
        float* dst = &out->px[(size_t)(roi.y2 - 1 - y) * w + (b.x1 - roi.x1)];
        for (int x = b.x1; x < b.x2; ++x, src += nc, ++dst) {
            if (mode == 1) {
                *dst = nc == 4 ? src[3] : (nc == 1 ? src[0] : 1.f);
            } else {
                *dst = nc >= 3 ? (0.2126f * src[0] + 0.7152f * src[1] + 0.0722f * src[2]) : src[0];
            }
        }
    }

    return true;
}

// ============================================================================ node

Solv3DCameraTracker::Solv3DCameraTracker(NodePtr n)
    : Solv3DNode(n)
    , _abort(false)
    , _running(false)
    , _selTrack(0)
    , _dragTrack(0)
    , _ctrl(false)
    , _alt(false)
    , _saving(false)
    , _lineOpen(false)
{
}

Solv3DCameraTracker::~Solv3DCameraTracker()
{
    _abort = true;
    if ( _worker.joinable() ) {
        _worker.join();
    }
}

std::string
Solv3DCameraTracker::getPluginDescription() const
{
    return "Tracks the camera of a plate, one step at a time. "
           "1. Track: finds and follows features over the range (Settings tab: how many, how strict). Mask out moving things "
           "with the mask input or the source alpha. Look at the tracks, change the settings and track again if needed. "
           "2. User tracks (optional): Ctrl+Alt+click on the plate adds one; track it forward / backward. Click selects a track, "
           "Delete removes it. "
           "3. Solve, refine with the error tools, re-solve and create the camera / scene. "
           "Works without camera information or survey: focal length and lens are estimated. "
           "The plate passes through unchanged.";
}

void
Solv3DCameraTracker::initializeKnobs()
{
    // ---------------------------------------------------------------- main page
    KnobPagePtr pg = makePage(this, "CameraTracker");
    {
        const char* rm[3] = { "input", "project", "custom" };
        _rangeMode = makeChoice(this, pg, "range", "range", std::vector<std::string>(rm, rm + 3), 0,
                                "Frames to track. input: the frame range of the source. project: the project range. custom: first / last.");
        _rangeMode.lock()->setEvaluateOnChange(false);
        _first = makeInt(this, pg, "first_frame", "first", 1, -100000, 100000, "First frame (custom range).", false);
        _last = makeInt(this, pg, "last_frame", "last", 100, -100000, 100000, "Last frame (custom range).");
        const char* mm[7] = { "none", "source alpha", "source alpha inverted", "mask luminance", "mask luminance inverted",
                              "mask alpha", "mask alpha inverted" };
        _maskMode = makeChoice(this, pg, "mask", "mask", std::vector<std::string>(mm, mm + 7), 0,
                               "Areas to ignore (people, cars, water, sky, burn-ins): white = no features there. "
                               "Use the mask input (a Roto) or the source alpha.");
        _maskMode.lock()->setEvaluateOnChange(false);
    }
    makeDivider(this, pg, "track_divider");
    _track = makeButton(this, pg, "track", "track", "Automatic tracking over the range with the Settings tab. Replaces the previous "
                        "automatic tracks (user tracks are kept).", false);
    _stop = makeButton(this, pg, "stop", "stop", "Stops tracking (the frames done so far are kept).", false);
    _clear = makeButton(this, pg, "clear_tracks", "clear", "Deletes all automatic tracks.");
    _status = makeLabel(this, pg, "status", "status");
    _info = makeLabel(this, pg, "track_info", "tracks");

    makeDivider(this, pg, "user_divider");
    {
        const char* um[3] = { "pattern", "bright marker", "dark marker" };
        _userMode = makeChoice(this, pg, "user_track_mode", "user track", std::vector<std::string>(um, um + 3), 0,
                               "New user tracks (Ctrl+Alt+click on the plate). pattern: corners / texture. bright / dark marker: "
                               "round markers, locked on their centre.", false);
        _userMode.lock()->setEvaluateOnChange(false);
    }
    _trackBack = makeButton(this, pg, "track_user_backward", "< track", "Tracks the selected user track (or all user tracks on this frame) "
                            "backward from the current frame.", false);
    _trackFwd = makeButton(this, pg, "track_user_forward", "track >", "Tracks the selected user track (or all user tracks on this frame) "
                           "forward from the current frame.", false);
    _deleteTrack = makeButton(this, pg, "delete_track", "delete track", "Deletes the selected track (or press Delete in the viewer).");

    // ---------------------------------------------------------------- solve
    makeDivider(this, pg, "solve_divider");
    {
        const char* mo[2] = { "free move", "rotation only (tripod)" };
        _motion = makeChoice(this, pg, "camera_motion", "camera motion", std::vector<std::string>(mo, mo + 2), 0,
                             "free move: the camera travels (dolly, crane, handheld). rotation only: the camera only pans / tilts "
                             "on a tripod (no parallax). A free solve with almost no parallax switches to rotation only by itself.");
        _motion.lock()->setEvaluateOnChange(false);
        _preset = makePresetChoice(this, pg);
        _filmBack = makeParam(this, pg, "haperture", "film back width", 36., 1., 70.,
                              "Horizontal film back (mm) of the camera / recording mode. Only turns the focal length into mm: "
                              "the solve itself does not need it.");
        const char* fm[4] = { "unknown", "unknown zoom", "approximate", "known" };
        _focalMode = makeChoice(this, pg, "focal_mode", "focal length", std::vector<std::string>(fm, fm + 4), 0,
                                "unknown: one focal length, found by the solve (default, no camera info needed). unknown zoom: the "
                                "focal changes during the shot. approximate: stays near 'focal' within 'tolerance'. known: locked.", false);
        _focalMode.lock()->setEvaluateOnChange(false);
        _focalMm = makeParam(this, pg, "focal_guess", "", 35., 5., 200., "Focal length (mm) for approximate / known.");
        _focalMm.lock()->setAddNewLine(false);
        _focalTol = makeParam(this, pg, "focal_tolerance", "tolerance", 5., 0.5, 50., "Approximate: how far (mm) the solve may move.");
        const char* lm[3] = { "none", "solve", "known" };
        _lensMode = makeChoice(this, pg, "lens_mode", "lens distortion", std::vector<std::string>(lm, lm + 3), 1,
                               "solve (default): the radial lens distortion is found with the camera. none: a perfect lens. "
                               "known: use k1 / k2.", false);
        _lensMode.lock()->setEvaluateOnChange(false);
        _k1 = makeParam(this, pg, "lens_k1", "k1", 0., -0.5, 0.5, "Known lens: radial distortion (radius = 1 at the plate edge).");
        _k1.lock()->setAddNewLine(false);
        _k2 = makeParam(this, pg, "lens_k2", "k2", 0., -0.5, 0.5, "Known lens: radial distortion 4th order.");
        _k2.lock()->setAddNewLine(false);
        _lensCenter = makeDouble(this, pg, "lens_center", "centre", 2, 0., -0.15, 0.15,
                                 "Known lens: offset of the distortion centre from the plate centre (units of half the plate width).");
        _lensCenter.lock()->setAnimationEnabled(false);
        _lensCenter.lock()->setEvaluateOnChange(false);
        _solveCenter = makeBool(this, pg, "solve_lens_center", "solve centre", false,
                                "Lens solve: also find the distortion centre (decentred lenses). Needs many good tracks near the edges.");
        _solveCenter.lock()->setEvaluateOnChange(false);
    }
    _solveBtn = makeButton(this, pg, "solve", "solve", "Solves the camera (path, focal length, lens) and a 3D point for each track.", false);
    _refineBtn = makeButton(this, pg, "refine_solve", "refine", "Solves again starting from the current solve: use it after deleting "
                            "bad tracks or adding user tracks.", false);
    _clearSolveBtn = makeButton(this, pg, "clear_solve", "clear solve", "Forgets the solve (tracks are kept).");

    makeDivider(this, pg, "display_divider");
    {
        const char* dm[3] = { "off", "points", "points and tails" };
        _display = makeChoice(this, pg, "display", "display", std::vector<std::string>(dm, dm + 3), 2,
                              "What the viewer shows: the tracks on the current frame, with their recent path.", false);
        _display.lock()->setEvaluateOnChange(false);
        addOverlaySlaveParam( _display.lock() );
        _tail = makeInt(this, pg, "tail_length", "tail", 10, 1, 50, "Frames of path drawn behind each point.");
        addOverlaySlaveParam( _tail.lock() );
    }

    // ---------------------------------------------------------------- settings page
    KnobPagePtr sp = makePage(this, "Settings");
    TrackSettings d;
    _numFeatures = makeInt(this, sp, "num_features", "number of features", d.numFeatures, 10, 1000,
                           "How many tracks to keep alive on every frame. More = slower but steadier solves.");
    _detThreshold = makeParam(this, sp, "detection_threshold", "detection threshold", d.detectionThreshold, 0., 1.,
                              "How strong a corner must be to start a track (relative to the best corner of the frame). "
                              "Lower finds more features on soft or flat plates.");
    _minSeparation = makeParam(this, sp, "feature_separation", "feature separation", d.minSeparation, 0.001, 0.1,
                               "Minimum distance between features (fraction of the plate width). Higher spreads them more.");
    _gridCells = makeInt(this, sp, "spread_cells", "spread", d.gridCells, 1, 32,
                         "Features are spread over this many cells across the plate so the whole frame is covered.");
    makeDivider(this, sp, "tracking_divider");
    _patternSize = makeInt(this, sp, "pattern_size", "pattern size", d.patternSize, 7, 101,
                           "Size of the pattern followed by each track (pixels). Bigger = steadier on grain / soft plates, "
                           "smaller = more precise on fine detail.");
    _searchSize = makeInt(this, sp, "search_size", "search size", d.searchSize, 11, 401,
                          "How far a feature may move between two frames (pixels). Raise it for fast camera moves.");
    _trackThreshold = makeParam(this, sp, "track_threshold", "track threshold", d.trackThreshold, 0., 1.,
                                "Minimum match with the pattern (0..1) to keep tracking. Higher = stricter, shorter tracks.");
    _rekeyThreshold = makeParam(this, sp, "rekey_threshold", "key threshold", d.rekeyThreshold, 0., 1.,
                                "Below this match the pattern is taken again from the current frame (follows slow changes of "
                                "perspective / light without drifting).");
    _fbThreshold = makeParam(this, sp, "fb_threshold", "back check", d.fbThreshold, 0., 5.,
                             "Each step is tracked back one frame: a track that does not land within this many pixels of where it "
                             "started is cut. 0 = off.");
    _affine = makeBool(this, sp, "affine", "rotate / scale", d.affine,
                       "The pattern may rotate, scale and shear (zooms, rolls, perspective).", false);
    _affine.lock()->setEvaluateOnChange(false);
    _gain = makeBool(this, sp, "gain", "light changes", d.gain, "Compensates brightness / contrast changes (flicker, exposure).");
    _gain.lock()->setEvaluateOnChange(false);
    _minLength = makeInt(this, sp, "min_length", "min length", d.minLength, 2, 200,
                         "Automatic tracks shorter than this (frames) are deleted after tracking.");

    // ---------------------------------------------------------------- lens page (straight lines)
    KnobPagePtr lp = makePage(this, "Lens");
    {
        KnobStringPtr hint = makeLabel(this, lp, "lens_lines_hint", "");
        hint->setDefaultValue("Lens from straight lines: turn on 'draw lines', click points along an edge that is straight in the "
                              "real world (3 or more per line, far apart, near the plate edges), 'new line' for the next one. "
                              "2 lines minimum, 6+ is better. Then 'calculate lens'.");
        _drawLensLines = makeBool(this, lp, "draw_lens_lines", "draw lines", false,
                                  "On: a click on the plate adds a point to the current line (the tracks are not selected).", false);
        _drawLensLines.lock()->setEvaluateOnChange(false);
        _newLensLine = makeButton(this, lp, "new_lens_line", "new line", "Starts the next line.", false);
        _clearLensLines = makeButton(this, lp, "clear_lens_lines", "clear lines", "Deletes all lines.");
        _calcLens = makeButton(this, lp, "calculate_lens", "calculate lens", "Finds k1 (k2 with 4+ lines, centre with 6+ lines and "
                               "'solve centre') so the lines become straight, and sets 'lens distortion' to known with these values.");
        KnobStringPtr ld = AppManager::createKnob<KnobString>( this, std::string("lens lines") );
        ld->setName("lens_lines_data");
        ld->setSecretByDefault(true);
        ld->setEvaluateOnChange(false);
        ld->setAnimationEnabled(false);
        lp->addKnob(ld);
        _lensLinesData = ld;
    }

    // ---------------------------------------------------------------- refine page
    KnobPagePtr rp = makePage(this, "Refine");
    _solveError = makeParam(this, rp, "solve_error", "solve error", 0., 0., 5., "Average distance (pixels) between the tracks and their "
                            "solved 3D points. Under 1 px is a good solve, under 0.5 px very good.");
    _solveError.lock()->setAllDimensionsEnabled(false);
    _maxTrackError = makeParam(this, rp, "max_track_error", "max track error", 2., 0.1, 10.,
                               "Tracks with a bigger error (pixels) are rejected: red in the viewer (yellow above half of it, green "
                               "below).");
    addOverlaySlaveParam( _maxTrackError.lock() );
    _refineMinLength = makeInt(this, rp, "refine_min_length", "min length", 10, 2, 200,
                               "Automatic tracks shorter than this (frames) are rejected too.");
    _deleteRejectedBtn = makeButton(this, rp, "delete_rejected", "delete rejected", "Deletes the automatic tracks over 'max track error' or "
                                    "shorter than 'min length', and the ones without a 3D point. Then press refine.", false);
    _deleteUnsolvedBtn = makeButton(this, rp, "delete_unsolved", "delete unsolved", "Deletes the automatic tracks without a 3D point.");
    _showSolved = makeBool(this, rp, "show_solved", "show solved points", true,
                           "Draws each solved 3D point on the plate (circle) next to its track (cross): the closer, the better.");
    _showSolved.lock()->setEvaluateOnChange(false);
    addOverlaySlaveParam( _showSolved.lock() );
    makeDivider(this, rp, "curves_divider");
    _errorCurve = makeParam(this, rp, "error_per_frame", "error per frame", 0., 0., 5.,
                            "Solve error of every frame (pixels): open the curve editor to find the bad parts of the shot.");
    _errorCurve.lock()->setAllDimensionsEnabled(false);
    _countCurve = makeParam(this, rp, "tracks_per_frame", "tracks per frame", 0., 0., 300.,
                            "Solved tracks on every frame (curve editor). Under ~20 the camera gets unstable.");
    _countCurve.lock()->setAllDimensionsEnabled(false);

    // ---------------------------------------------------------------- output page
    KnobPagePtr op = makePage(this, "Output");
    _sceneScale = makeParam(this, op, "scene_scale", "scene scale", 1., 0.01, 100.,
                            "Multiplies the whole solved scene (camera path and points). The solve puts the middle of the points 5 m "
                            "(500 units) from the camera.");
    _oTranslate = makeDouble(this, op, "out_translate", "translate", 3, 0., -1000., 1000.);
    _oRotate = makeDouble(this, op, "out_rotate", "rotate", 3, 0., -180., 180., "Degrees, rotation order XYZ.");
    _oFocal = makeDouble(this, op, "out_focal", "focal length", 1, 35., 5., 200., "mm");
    _oHAperture = makeDouble(this, op, "out_haperture", "horiz aperture", 1, 36., 1., 70., "mm");
    _oVAperture = makeDouble(this, op, "out_vaperture", "vert aperture", 1, 24., 1., 70., "mm");
    _oK1 = makeDouble(this, op, "out_k1", "lens k1", 1, 0., -0.5, 0.5);
    _oK2 = makeDouble(this, op, "out_k2", "lens k2", 1, 0., -0.5, 0.5);
    _oCenter = makeDouble(this, op, "out_lens_center", "lens centre", 2, 0., -0.15, 0.15);
    {
        KnobDoublePtr ok[8] = { _oTranslate.lock(), _oRotate.lock(), _oFocal.lock(), _oHAperture.lock(), _oVAperture.lock(), _oK1.lock(), _oK2.lock(),
                                _oCenter.lock() };
        for (int i = 0; i < 8; ++i) {
            ok[i]->setEvaluateOnChange(false);
            ok[i]->setAllDimensionsEnabled(false);
        }
    }
    makeDivider(this, op, "export_divider");
    {
        const char* em[4] = { "camera (linked)", "camera (baked)", "lens undistort", "lens redistort" };
        _exportMode = makeChoice(this, op, "export_mode", "export", std::vector<std::string>(em, em + 4), 0,
                                 "camera linked: the Camera follows this node (refining updates it). baked: a copy of the animation. "
                                 "lens undistort / redistort: a LensDistortion node with the solved lens (linked), to remove it "
                                 "from the plate or put it back on renders (its output mode can also make an STMap).", false);
        _exportMode.lock()->setEvaluateOnChange(false);
    }
    _createBtn = makeButton(this, op, "export_create", "create", "Creates the solved Camera next to this node.");

    // ---------------------------------------------------------------- data (hidden)
    {
        KnobStringPtr sd = AppManager::createKnob<KnobString>( this, std::string("solve data") );
        sd->setName("solve_data");
        sd->setSecretByDefault(true);
        sd->setEvaluateOnChange(false);
        sd->setAnimationEnabled(false);
        op->addKnob(sd);
        _solveData = sd;
    }
    KnobStringPtr data = AppManager::createKnob<KnobString>( this, std::string("track data") );
    data->setName("track_data");
    data->setSecretByDefault(true);
    data->setEvaluateOnChange(false);
    data->setAnimationEnabled(false);
    pg->addKnob(data);
    _data = data;
}

// ---------------------------------------------------------------------------- pass through

bool
Solv3DCameraTracker::isIdentity(double time, const RenderScale &, const RectI &, ViewIdx view, double* inputTime, ViewIdx* inputView, int* inputNb)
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
Solv3DCameraTracker::getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod)
{
    EffectInstancePtr in = getInput(0);
    if (in) {
        bool isProjectFormat = false;

        return in->getRegionOfDefinition_public(in->getRenderHash(), time, scale, view, rod, &isProjectFormat);
    }

    return Solv3DNode::getRegionOfDefinition(hash, time, scale, view, rod);
}

void
Solv3DCameraTracker::getRegionsOfInterest(double, const RenderScale &, const RectD &, const RectD & renderWindow, ViewIdx, RoIMap* ret)
{
    ret->clear();
    EffectInstancePtr in = getInput(0);
    if (in) {
        (*ret)[in] = renderWindow;
    }
}

// ---------------------------------------------------------------------------- data

void
Solv3DCameraTracker::onKnobsLoaded()
{
    loadData();
    loadSolve();
    loadLensLines();
}

void
Solv3DCameraTracker::loadData()
{
    TrackSet s;
    if ( !s.deserialize( _data.lock()->getValue() ) ) {
        s = TrackSet();
    }
    {
        std::lock_guard<std::mutex> g(_setLock);
        _set = s;
    }
    refreshInfo();
}

void
Solv3DCameraTracker::saveData()
{
    std::string s;
    {
        std::lock_guard<std::mutex> g(_setLock);
        s = _set.serialize();
    }
    _saving = true;
    _data.lock()->setValue(s);
    _saving = false;
    refreshInfo();
}

void
Solv3DCameraTracker::refreshInfo()
{
    int nAuto = 0, nUser = 0;
    double len = 0;
    {
        std::lock_guard<std::mutex> g(_setLock);
        for (const Track& t : _set.tracks) {
            (t.type == SolvTrack::eTrackUser ? nUser : nAuto)++;
            len += t.length();
        }
    }
    std::stringstream ss;
    const int n = nAuto + nUser;
    if (n == 0) {
        ss << "no tracks yet";
    } else {
        ss << nAuto << " automatic, " << nUser << " user, average length " << (int)std::floor(len / n + 0.5) << " frames";
    }
    if ( KnobStringPtr k = _info.lock() ) {
        k->setValue( ss.str() );
    }
}

void
Solv3DCameraTracker::setStatus(const std::string& s)
{
    if ( KnobStringPtr k = _status.lock() ) {
        k->setValue(s);
    }
}

void
Solv3DCameraTracker::toCanon(double x, double y, double* cx, double* cy) const
{
    *cx = _set.originX + x;
    *cy = _set.originY - y;
}

void
Solv3DCameraTracker::fromCanon(double cx, double cy, double* x, double* y) const
{
    *x = cx - _set.originX;
    *y = _set.originY - cy;
}

// ---------------------------------------------------------------------------- settings / range

TrackSettings
Solv3DCameraTracker::readSettings() const
{
    TrackSettings s;
    s.numFeatures = _numFeatures.lock()->getValue();
    s.detectionThreshold = (float)_detThreshold.lock()->getValue();
    s.minSeparation = (float)_minSeparation.lock()->getValue();
    s.gridCells = _gridCells.lock()->getValue();
    s.patternSize = _patternSize.lock()->getValue();
    s.searchSize = _searchSize.lock()->getValue();
    s.trackThreshold = (float)_trackThreshold.lock()->getValue();
    s.rekeyThreshold = (float)_rekeyThreshold.lock()->getValue();
    s.fbThreshold = (float)_fbThreshold.lock()->getValue();
    s.affine = _affine.lock()->getValue();
    s.gain = _gain.lock()->getValue();
    s.minLength = _minLength.lock()->getValue();

    return s;
}

void
Solv3DCameraTracker::frameRange(int* first, int* last)
{
    double f = 1, l = 1;
    const int mode = _rangeMode.lock()->getValue();
    EffectInstancePtr in = getInput(0);
    if ( (mode == 0) && in ) {
        in->getFrameRange_public(in->getRenderHash(), &f, &l);
    } else if (mode == 2) {
        f = _first.lock()->getValue();
        l = _last.lock()->getValue();
    } else {
        getApp()->getProject()->getFrameRange(&f, &l);
    }
    *first = (int)std::floor(f + 0.5);
    *last = (int)std::floor(l + 0.5);
}

void
Solv3DCameraTracker::plateRect(RectD* r)
{
    EffectInstancePtr in = getInput(0);
    if (in) {
        bool isProjectFormat = false;
        const double t = getApp() ? getApp()->getTimeLine()->currentFrame() : 0.;
        if ( (in->getRegionOfDefinition_public(in->getRenderHash(), t, RenderScale::identity, ViewIdx(0), r, &isProjectFormat) != eStatusFailed) &&
             (r->width() > 0) && (r->height() > 0) ) {
            return;
        }
    }
    projectFormat(r);
}

// ---------------------------------------------------------------------------- jobs

void
Solv3DCameraTracker::startJob(JobKind kind)
{
    if (_running) {
        return;
    }
    if ( (kind == eJobSolve) || (kind == eJobRefine) ) {
        if ( _worker.joinable() ) {
            _worker.join();
        }
        TrackSet work;
        {
            std::lock_guard<std::mutex> g(_setLock);
            work = _set;
        }
        if ( work.tracks.empty() ) {
            setStatus("no tracks: press track first");

            return;
        }
        if ( (kind == eJobRefine) && !_solve.ok ) {
            setStatus("nothing to refine: press solve first");

            return;
        }
        int first = 0, last = 0;
        frameRange(&first, &last);
        if (last < first) {
            std::swap(first, last);
        }
        const SolvTrack::SolveSettings ss = solveSettings();
        const SolvTrack::SolveResult cur = _solve;
        _abort = false;
        _running = true;
        setStatus(kind == eJobSolve ? "solving..." : "refining...");
        Solv3DCameraTracker* me = this;
        _worker = std::thread([me, kind, work, cur, ss, first, last]() mutable {
            int lastReported = -1;
            SolvTrack::ProgressFn progress = [&](double p, const std::string& what) -> bool {
                const int pct = (int)std::floor(p * 100.);
                if (pct != lastReported) {
                    lastReported = pct;
                    const QString msg = QString::fromUtf8("%1... %2%").arg( QString::fromUtf8( what.c_str() ) ).arg(pct);
                    QMetaObject::invokeMethod(me, [me, msg]() { me->setStatus( msg.toStdString() ); }, Qt::QueuedConnection);
                }

                return !me->_abort;
            };
            SolvTrack::SolveResult r = cur;
            const bool ok = (kind == eJobSolve) ? SolvTrack::solveCamera(work, first, last, ss, &r, progress)
                                                : SolvTrack::refineSolve(work, ss, &r, progress);
            const QString msg = QString::fromUtf8( r.message.c_str() );
            if (ok) {
                QMetaObject::invokeMethod(me, [me, work, r, msg]() { me->onSolveDone(work, r, msg); }, Qt::QueuedConnection);
            } else {
                QMetaObject::invokeMethod(me, [me, msg]() {
                    if ( me->_worker.joinable() ) {
                        me->_worker.join();
                    }
                    me->_running = false;
                    me->setStatus( "solve failed: " + msg.toStdString() );
                }, Qt::QueuedConnection);
            }
        });

        return;
    }
    if ( !getInput(0) ) {
        setStatus("connect a source plate first");

        return;
    }
    if ( _worker.joinable() ) {
        _worker.join();
    }
    int first = 0, last = 0;
    frameRange(&first, &last);
    if (last < first) {
        std::swap(first, last);
    }
    RectD rod;
    plateRect(&rod);
    const RectI roi = rod.toPixelEnclosing(0, 1.);
    if ( roi.isNull() ) {
        setStatus("the source has no image");

        return;
    }
    const int current = (int)std::floor(getApp()->getTimeLine()->currentFrame() + 0.5);
    TrackSet work;
    {
        std::lock_guard<std::mutex> g(_setLock);
        work = _set;
    }
    if ( (work.width != roi.width()) || (work.height != roi.height()) ) {
        if ( !work.tracks.empty() && (work.width > 0) ) {
            // plate size changed: old tracks do not fit any more
            work.tracks.clear();
        }
    }
    work.width = roi.width();
    work.height = roi.height();
    work.originX = roi.x1;
    work.originY = roi.y2;

    std::vector<int> userIds;
    int from = current, to = current;
    if (kind != eJobAuto) {
        bool selUser = false;
        for (const Track& t : work.tracks) {
            if ( (t.id == _selTrack) && (t.type == SolvTrack::eTrackUser) && t.at(current) ) {
                selUser = true;
            }
        }
        for (Track& t : work.tracks) {
            if ( (t.type != SolvTrack::eTrackUser) || !t.enabled || !t.at(current) ) {
                continue;
            }
            if ( selUser && (t.id != _selTrack) ) {
                continue;
            }
            userIds.push_back(t.id);
            // re-tracking replaces what was there in that direction
            for (std::map<int, Marker>::iterator it = t.markers.begin(); it != t.markers.end(); ) {
                const bool drop = (kind == eJobUserForward) ? (it->first > current) : (it->first < current);
                if (drop) {
                    it = t.markers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if ( userIds.empty() ) {
            setStatus("no user track on this frame (Ctrl+Alt+click on the plate adds one)");

            return;
        }
        to = (kind == eJobUserForward) ? last : first;
        if (to == from) {
            setStatus("already at the end of the range");

            return;
        }
    }

    const TrackSettings settings = readSettings();
    const int maskMode = _maskMode.lock()->getValue();
    if ( (maskMode >= 3) && !getInput(1) ) {
        setStatus("the mask input is not connected (or set mask to none / source alpha)");

        return;
    }
    if ( (kind == eJobAuto) && _solve.ok ) {
        clearSolve();   // new automatic tracks: the old solve does not fit them
    }
    _abort = false;
    _running = true;
    setStatus("tracking...");
    NodePtr self = getNode();
    Solv3DCameraTracker* me = this;
    _worker = std::thread([me, self, kind, work, settings, maskMode, roi, rod, first, last, from, to, userIds]() mutable {
        SolvTrack::Tracker2D tracker(settings);
        std::mutex maskLock;
        std::map<int, SolvTrack::Image> masks;
        SolvTrack::FrameFn frames = [&](int f, SolvTrack::Image* grey) -> bool {
            if ( !renderChannel(self, 0, f, roi, rod, 0, grey) ) {
                return false;
            }
            if ( (kind == eJobAuto) && (maskMode > 0) ) {
                SolvTrack::Image m;
                const int input = maskMode >= 3 ? 1 : 0;
                const int ch = (maskMode == 3 || maskMode == 4) ? 0 : 1;
                if ( renderChannel(self, input, f, roi, rod, ch, &m) ) {
                    std::lock_guard<std::mutex> g(maskLock);
                    masks[f] = std::move(m);
                    while (masks.size() > 3) {
                        masks.erase( masks.begin() );
                    }
                }
            }

            return true;
        };
        SolvTrack::MaskFn mask;
        if ( (kind == eJobAuto) && (maskMode > 0) ) {
            const bool invert = (maskMode == 2) || (maskMode == 4) || (maskMode == 6);
            mask = [&, invert](int f, double x, double y) -> bool {
                std::lock_guard<std::mutex> g(maskLock);
                std::map<int, SolvTrack::Image>::const_iterator it = masks.find(f);
                if ( (it == masks.end()) || it->second.empty() ) {
                    return false;
                }
                const SolvTrack::Image& m = it->second;
                const int ix = std::min(std::max( (int)x, 0 ), m.w - 1), iy = std::min(std::max( (int)y, 0 ), m.h - 1);
                const float v = m.at(ix, iy);

                return invert ? (v < 0.5f) : (v >= 0.5f);
            };
        }
        int lastReported = -1;
        SolvTrack::ProgressFn progress = [&](double p, const std::string&) -> bool {
            const int pct = (int)std::floor(p * 100.);
            if (pct != lastReported) {
                lastReported = pct;
                const QString msg = QString::fromUtf8("tracking... %1%").arg(pct);
                QMetaObject::invokeMethod(me, [me, msg]() { me->setStatus( msg.toStdString() ); }, Qt::QueuedConnection);
            }

            return !me->_abort;
        };
        bool ok;
        if (kind == eJobAuto) {
            ok = tracker.autoTrack(work, first, last, frames, mask, progress);
            if (!ok) {
                work.removeShort(settings.minLength);   // stopped: keep what was tracked
            }
        } else {
            ok = tracker.trackUser(work, userIds, from, to, frames, progress);
        }
        QString message;
        if (me->_abort) {
            message = QString::fromUtf8("stopped");
        } else if (kind == eJobAuto) {
            const int n = (int)work.tracks.size();
            message = QString::fromUtf8("tracked frames %1-%2: %3 tracks").arg(first).arg(last).arg(n);
        } else {
            message = QString::fromUtf8("user tracks done");
        }
        QMetaObject::invokeMethod(me, [me, work, message]() { me->onJobDone(work, message); }, Qt::QueuedConnection);
    });
}

void
Solv3DCameraTracker::stopJob()
{
    _abort = true;
}

void
Solv3DCameraTracker::onJobDone(TrackSet result, QString message)
{
    if ( _worker.joinable() ) {
        _worker.join();
    }
    _running = false;
    {
        std::lock_guard<std::mutex> g(_setLock);
        _set = result;
    }
    saveData();
    setStatus( message.toStdString() );
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::clearTracks()
{
    {
        std::lock_guard<std::mutex> g(_setLock);
        _set.tracks.erase(std::remove_if(_set.tracks.begin(), _set.tracks.end(), [](const Track& t) {
            return t.type == SolvTrack::eTrackAuto;
        }), _set.tracks.end());
    }
    _selTrack = 0;
    saveData();
    setStatus("automatic tracks cleared");
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::deleteSelected()
{
    if (!_selTrack) {
        return;
    }
    {
        std::lock_guard<std::mutex> g(_setLock);
        _set.tracks.erase(std::remove_if(_set.tracks.begin(), _set.tracks.end(), [this](const Track& t) {
            return t.id == _selTrack;
        }), _set.tracks.end());
    }
    _selTrack = 0;
    saveData();
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::addUserTrack(double canonX, double canonY, int frame)
{
    std::lock_guard<std::mutex> g(_setLock);
    if (_set.width == 0) {
        RectD rod;
        plateRect(&rod);
        const RectI roi = rod.toPixelEnclosing(0, 1.);
        _set.width = roi.width();
        _set.height = roi.height();
        _set.originX = roi.x1;
        _set.originY = roi.y2;
    }
    Track& t = _set.add(SolvTrack::eTrackUser);
    t.mode = (SolvTrack::TrackMode)_userMode.lock()->getValue();
    t.name = "user" + std::to_string(t.id);
    Marker m;
    fromCanon(canonX, canonY, &m.x, &m.y);
    m.score = 1.f;
    m.key = true;
    t.markers[frame] = m;
    _selTrack = t.id;
    _dragTrack = t.id;
}

// ---------------------------------------------------------------------------- solve

double
Solv3DCameraTracker::pxPerMm() const
{
    const double fb = std::max( 0.01, _filmBack.lock()->getValue() );
    const int w = _set.width > 0 ? _set.width : _solve.width;

    return std::max(1, w) / fb;
}

SolvTrack::SolveSettings
Solv3DCameraTracker::solveSettings() const
{
    SolvTrack::SolveSettings ss;
    const double ppm = pxPerMm();
    ss.motion = _motion.lock()->getValue() == 1 ? SolvTrack::eMotionTripod : SolvTrack::eMotionFree;
    switch ( _focalMode.lock()->getValue() ) {
    case 1: ss.focalMode = SolvTrack::eFocalUnknownVarying; break;
    case 2: ss.focalMode = SolvTrack::eFocalApproximate; break;
    case 3: ss.focalMode = SolvTrack::eFocalKnown; break;
    default: ss.focalMode = SolvTrack::eFocalUnknownConstant; break;
    }
    ss.focalPx = _focalMm.lock()->getValue() * ppm;
    ss.focalTolPx = _focalTol.lock()->getValue() * ppm;
    switch ( _lensMode.lock()->getValue() ) {
    case 0: ss.lens = SolvTrack::eLensNone; break;
    case 2: ss.lens = SolvTrack::eLensKnown; break;
    default: ss.lens = SolvTrack::eLensSolve; break;
    }
    ss.k1 = _k1.lock()->getValue();
    ss.k2 = _k2.lock()->getValue();
    ss.lensCx = _lensCenter.lock()->getValue(0);
    ss.lensCy = -_lensCenter.lock()->getValue(1);   // host y up -> solver y down
    ss.solveCenter = _solveCenter.lock()->getValue();

    return ss;
}

void
Solv3DCameraTracker::onSolveDone(TrackSet tracks, SolvTrack::SolveResult result, QString message)
{
    if ( _worker.joinable() ) {
        _worker.join();
    }
    _running = false;
    {
        std::lock_guard<std::mutex> g(_setLock);
        _set = tracks;
    }
    _solve = result;
    saveData();
    saveSolve();
    writeOutputs();
    setStatus( message.toStdString() );
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::loadSolve()
{
    SolvTrack::SolveResult r;
    if ( !r.deserialize( _solveData.lock()->getValue() ) ) {
        r = SolvTrack::SolveResult();
    }
    _solve = r;
}

void
Solv3DCameraTracker::saveSolve()
{
    _saving = true;
    _solveData.lock()->setValue( _solve.serialize() );
    _saving = false;
}

void
Solv3DCameraTracker::clearSolve()
{
    _solve = SolvTrack::SolveResult();
    {
        std::lock_guard<std::mutex> g(_setLock);
        for (Track& t : _set.tracks) {
            t.solved = false;
            t.rmsError = 0;
        }
    }
    saveSolve();
    saveData();
    writeOutputs();
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::writeOutputs()
{
    KnobDoublePtr tr = _oTranslate.lock(), ro = _oRotate.lock(), fo = _oFocal.lock();
    KnobDoublePtr ec = _errorCurve.lock(), cc = _countCurve.lock();
    beginChanges();
    for (int d = 0; d < 3; ++d) {
        tr->removeAnimation(ViewSpec::all(), d);
        ro->removeAnimation(ViewSpec::all(), d);
        tr->setValue(0., ViewSpec::all(), d);
        ro->setValue(0., ViewSpec::all(), d);
    }
    fo->removeAnimation(ViewSpec::all(), 0);
    ec->removeAnimation(ViewSpec::all(), 0);
    cc->removeAnimation(ViewSpec::all(), 0);
    ec->setValue(0.);
    cc->setValue(0.);
    _solveError.lock()->setValue(_solve.ok ? _solve.rms : 0.);
    const double fb = std::max( 0.01, _filmBack.lock()->getValue() );
    _oHAperture.lock()->setValue(fb);
    const int w = std::max(1, _solve.width), h = std::max(1, _solve.height);
    _oVAperture.lock()->setValue(fb * h / w);
    _oK1.lock()->setValue(_solve.ok ? _solve.k1 : 0.);
    _oK2.lock()->setValue(_solve.ok ? _solve.k2 : 0.);
    _oCenter.lock()->setValue(_solve.ok ? _solve.lensCx : 0., ViewSpec::all(), 0);
    _oCenter.lock()->setValue(_solve.ok ? -_solve.lensCy : 0., ViewSpec::all(), 1);
    if ( !_solve.ok || _solve.cams.empty() ) {
        fo->setValue(35.);
        endChanges();

        return;
    }
    const double ppm = std::max(1, _solve.width) / fb;
    const double sc = std::max( 1e-6, _sceneScale.lock()->getValue() );
    bool zoom = false;
    const double f0 = _solve.cams.begin()->second.f;
    for (const auto& kv : _solve.cams) {
        if (std::fabs(kv.second.f - f0) > 1e-6 * f0) {
            zoom = true;
        }
    }
    double prev[3] = { 0, 0, 0 };
    bool havePrev = false;
    for (const auto& kv : _solve.cams) {
        const double t = kv.first;
        double pos[3], rot[3];
        SolvTrack::hostCamera(kv.second, pos, rot);
        for (int d = 0; d < 3; ++d) {
            // keep the rotation continuous (no 360 degree jumps)
            if (havePrev) {
                while (rot[d] - prev[d] > 180.) {
                    rot[d] -= 360.;
                }
                while (rot[d] - prev[d] < -180.) {
                    rot[d] += 360.;
                }
            }
            prev[d] = rot[d];
            tr->setValueAtTime(t, pos[d] * sc, ViewSpec::all(), d);
            ro->setValueAtTime(t, rot[d], ViewSpec::all(), d);
        }
        havePrev = true;
        if (zoom) {
            fo->setValueAtTime(t, kv.second.f / ppm, ViewSpec::all(), 0);
        }
        ec->setValueAtTime(t, kv.second.rms, ViewSpec::all(), 0);
        cc->setValueAtTime(t, (double)kv.second.n, ViewSpec::all(), 0);
    }
    if (!zoom) {
        fo->setValue(f0 / ppm);
    }
    endChanges();
}

void
Solv3DCameraTracker::deleteRejected(bool unsolvedOnly)
{
    if (!_solve.ok) {
        setStatus("solve first: rejected tracks come from the solve");

        return;
    }
    const double maxErr = _maxTrackError.lock()->getValue();
    const int minLen = _refineMinLength.lock()->getValue();
    int n = 0;
    {
        std::lock_guard<std::mutex> g(_setLock);
        const size_t before = _set.tracks.size();
        _set.tracks.erase(std::remove_if(_set.tracks.begin(), _set.tracks.end(), [&](const Track& t) {
            if (t.type != SolvTrack::eTrackAuto) {
                return false;   // user tracks are never deleted automatically
            }
            if (!t.solved) {
                return true;
            }

            return !unsolvedOnly && ( (t.rmsError > maxErr) || (t.length() < minLen) );
        }), _set.tracks.end());
        n = (int)(before - _set.tracks.size());
        SolvTrack::computeErrors(_set, &_solve);
    }
    _selTrack = 0;
    saveData();
    saveSolve();
    std::stringstream ss;
    ss << "deleted " << n << " tracks: press refine to update the solve";
    setStatus( ss.str() );
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::exportCamera()
{
    if (!_solve.ok) {
        setStatus("solve first");

        return;
    }
    if (_exportMode.lock()->getValue() >= 2) {
        exportLens(_exportMode.lock()->getValue() == 2);

        return;
    }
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
    KnobChoicePtr rord = std::dynamic_pointer_cast<KnobChoice>( cam->getKnobByName("rot_order") );
    if (rord) {
        rord->setValue(0);
    }
    KnobChoicePtr xord = std::dynamic_pointer_cast<KnobChoice>( cam->getKnobByName("xform_order") );
    if (xord) {
        xord->setValue(0);
    }
    struct Pair { const char* camKnob; KnobDoublePtr src; int dims; };
    const Pair pairs[5] = {
        { "translate", _oTranslate.lock(), 3 }, { "rotate", _oRotate.lock(), 3 }, { "focal", _oFocal.lock(), 1 },
        { "haperture", _oHAperture.lock(), 1 }, { "vaperture", _oVAperture.lock(), 1 }
    };
    for (int i = 0; i < 5; ++i) {
        KnobDoublePtr dst = std::dynamic_pointer_cast<KnobDouble>( cam->getKnobByName(pairs[i].camKnob) );
        if ( !dst || !pairs[i].src ) {
            continue;
        }
        for (int d = 0; d < pairs[i].dims; ++d) {
            if (linked) {
                dst->slaveTo(d, pairs[i].src, d);
                continue;
            }
            if (pairs[i].src->isAnimated(d, ViewSpec::current())) {
                for (const auto& kv : _solve.cams) {
                    dst->setValueAtTime(kv.first, pairs[i].src->getValueAtTime(kv.first, d), ViewSpec::all(), d);
                }
            } else {
                dst->setValue(pairs[i].src->getValue(d), ViewSpec::all(), d);
            }
        }
    }
    setStatus(linked ? "camera created (linked: refining updates it)" : "camera created (baked)");
}

// ---------------------------------------------------------------------------- lens

void
Solv3DCameraTracker::exportLens(bool undistort)
{
    NodePtr thisNode = getNode();
    AppInstancePtr app = getApp();
    if (!thisNode || !app) {
        return;
    }
    CreateNodeArgs args( "net.sf.openfx.LensDistortion", thisNode->getGroup() );
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    NodePtr ld = app->createNode(args);
    if (!ld) {
        setStatus("could not create a LensDistortion node");

        return;
    }
    double pos[2], size[2];
    thisNode->getPosition(&pos[0], &pos[1]);
    thisNode->getSize(&size[0], &size[1]);
    ld->setPosition(pos[0], pos[1] + size[1] * 2.);
    KnobChoicePtr model = std::dynamic_pointer_cast<KnobChoice>( ld->getKnobByName("model") );
    if (model) {
        model->setValue(0);     // the division model the solve uses
    }
    KnobChoicePtr dir = std::dynamic_pointer_cast<KnobChoice>( ld->getKnobByName("direction") );
    if (dir) {
        dir->setValue(undistort ? 1 : 0);
    }
    struct Pair { const char* name; KnobDoublePtr src; int dims; };
    const Pair pairs[3] = { { "k1", _oK1.lock(), 1 }, { "k2", _oK2.lock(), 1 }, { "center", _oCenter.lock(), 2 } };
    for (int i = 0; i < 3; ++i) {
        KnobDoublePtr dst = std::dynamic_pointer_cast<KnobDouble>( ld->getKnobByName(pairs[i].name) );
        if (!dst) {
            continue;
        }
        for (int d = 0; d < pairs[i].dims; ++d) {
            dst->slaveTo(d, pairs[i].src, d);
        }
    }
    if ( EffectInstancePtr src = getInput(0) ) {
        if (undistort) {
            ld->connectInput(src->getNode(), 0);
        }
    }
    setStatus(undistort ? "LensDistortion (undistort) created" : "LensDistortion (redistort) created");
}

void
Solv3DCameraTracker::loadLensLines()
{
    _lensLines.clear();
    std::istringstream in( _lensLinesData.lock()->getValue() );
    int n = 0;
    if ( !(in >> n) ) {
        return;
    }
    for (int i = 0; i < n; ++i) {
        LensLine l;
        int np = 0;
        in >> l.frame >> np;
        for (int j = 0; j < np; ++j) {
            double x, y;
            in >> x >> y;
            l.pts.push_back( std::make_pair(x, y) );
        }
        if (!in) {
            break;
        }
        _lensLines.push_back(l);
    }
    _lineOpen = false;
}

void
Solv3DCameraTracker::saveLensLines()
{
    std::ostringstream o;
    o.precision(10);
    o << _lensLines.size() << "\n";
    for (const LensLine& l : _lensLines) {
        o << l.frame << " " << l.pts.size();
        for (const auto& p : l.pts) {
            o << " " << p.first << " " << p.second;
        }
        o << "\n";
    }
    _saving = true;
    _lensLinesData.lock()->setValue( o.str() );
    _saving = false;
}

void
Solv3DCameraTracker::calculateLensFromLines()
{
    int w = _set.width, h = _set.height;
    if ( (w <= 0) || (h <= 0) ) {
        RectD rod;
        plateRect(&rod);
        const RectI roi = rod.toPixelEnclosing(0, 1.);
        w = roi.width();
        h = roi.height();
    }
    std::vector<std::vector<std::pair<double, double> > > lines;
    for (const LensLine& l : _lensLines) {
        lines.push_back(l.pts);
    }
    SolvTrack::LensLinesResult r;
    if ( !SolvTrack::lensFromLines(lines, w, h, true, _solveCenter.lock()->getValue(), &r) ) {
        setStatus(r.message);

        return;
    }
    _k1.lock()->setValue(r.k1);
    _k2.lock()->setValue(r.k2);
    _lensCenter.lock()->setValue(r.cx, ViewSpec::all(), 0);
    _lensCenter.lock()->setValue(-r.cy, ViewSpec::all(), 1);
    _lensMode.lock()->setValue(2);   // known: the solve uses these values
    setStatus(r.message + " - lens distortion set to known");
}

// ---------------------------------------------------------------------------- knobs

bool
Solv3DCameraTracker::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread)
{
    if (!k) {
        return false;
    }
    if ( k == _track.lock().get() ) {
        startJob(eJobAuto);
    } else if ( k == _stop.lock().get() ) {
        stopJob();
    } else if ( k == _clear.lock().get() ) {
        if (!_running) {
            clearTracks();
        }
    } else if ( k == _trackFwd.lock().get() ) {
        startJob(eJobUserForward);
    } else if ( k == _trackBack.lock().get() ) {
        startJob(eJobUserBackward);
    } else if ( k == _solveBtn.lock().get() ) {
        startJob(eJobSolve);
    } else if ( k == _refineBtn.lock().get() ) {
        startJob(eJobRefine);
    } else if ( k == _clearSolveBtn.lock().get() ) {
        if (!_running) {
            clearSolve();
            setStatus("solve cleared");
        }
    } else if ( k == _deleteRejectedBtn.lock().get() ) {
        if (!_running) {
            deleteRejected(false);
        }
    } else if ( k == _deleteUnsolvedBtn.lock().get() ) {
        if (!_running) {
            deleteRejected(true);
        }
    } else if ( k == _newLensLine.lock().get() ) {
        _lineOpen = false;
        setStatus("next click starts a new line");
    } else if ( k == _clearLensLines.lock().get() ) {
        _lensLines.clear();
        _lineOpen = false;
        saveLensLines();
        redrawOverlayInteract();
    } else if ( k == _calcLens.lock().get() ) {
        calculateLensFromLines();
    } else if ( k == _lensLinesData.lock().get() ) {
        if (!_saving) {
            loadLensLines();
            redrawOverlayInteract();
        }
    } else if ( k == _createBtn.lock().get() ) {
        exportCamera();
    } else if ( (k == _preset.lock().get()) && (reason != eValueChangedReasonTimeChanged) ) {
        const int i = _preset.lock()->getValue();
        if ( (i > 0) && (i < Solv3D::kCameraPresetCount) ) {
            _filmBack.lock()->setValue(Solv3D::kCameraPresets[i].width);
            if (Solv3D::kCameraPresets[i].focal > 0.) {
                _focalMm.lock()->setValue(Solv3D::kCameraPresets[i].focal);
                if (_focalMode.lock()->getValue() == 0) {
                    _focalMode.lock()->setValue(2);   // phone lens known roughly: approximate
                }
            }
        }
    } else if ( ( (k == _filmBack.lock().get()) || (k == _sceneScale.lock().get()) ) && (reason != eValueChangedReasonTimeChanged) ) {
        if (_solve.ok) {
            writeOutputs();
        }
    } else if ( k == _solveData.lock().get() ) {
        if (!_saving) {
            loadSolve();
            redrawOverlayInteract();
        }
    } else if ( k == _deleteTrack.lock().get() ) {
        if (!_running) {
            deleteSelected();
        }
    } else if ( k == _data.lock().get() ) {
        if (_saving) {
            return true;
        }
        // undo / paste / script: reload the tracks
        loadData();
        redrawOverlayInteract();
    } else {
        return Solv3DNode::knobChanged(k, reason, view, time, originatedFromMainThread);
    }

    return true;
}

// ---------------------------------------------------------------------------- overlay

void
Solv3DCameraTracker::drawOverlay(double time, const RenderScale & /*renderScale*/, ViewIdx /*view*/)
{
    const int display = _display.lock()->getValue();
    if (display == 0) {
        return;
    }
    double psx = 1., psy = 1.;
    OverlaySupport* ov = getCurrentViewportForOverlays();
    if (ov) {
        ov->getPixelScale(psx, psy);
    }
    const int frame = (int)std::floor(time + 0.5);
    // lens lines (cyan) on the frame they were drawn
    if ( !_lensLines.empty() ) {
        GLProtectAttrib la(GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_POINT_BIT | GL_CURRENT_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_LINE_SMOOTH);
        glLineWidth(1.5f);
        glPointSize(6.f);
        for (size_t i = 0; i < _lensLines.size(); ++i) {
            const LensLine& l = _lensLines[i];
            if (l.frame != frame) {
                continue;
            }
            const bool open = _lineOpen && (i + 1 == _lensLines.size());
            glColor4f(0.35f, 0.9f, 0.95f, open ? 1.f : 0.8f);
            glBegin(GL_LINE_STRIP);
            for (const auto& p : l.pts) {
                double x, y;
                toCanon(p.first, p.second, &x, &y);
                glVertex2d(x, y);
            }
            glEnd();
            glBegin(GL_POINTS);
            for (const auto& p : l.pts) {
                double x, y;
                toCanon(p.first, p.second, &x, &y);
                glVertex2d(x, y);
            }
            glEnd();
        }
    }
    std::lock_guard<std::mutex> g(_setLock);
    if ( _set.tracks.empty() ) {
        return;
    }
    const int tail = _tail.lock()->getValue();
    const double s = 3.5 * psx;
    const double half = std::max(3, _patternSize.lock()->getValue() / 2);
    GLProtectAttrib a(GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_POINT_BIT | GL_CURRENT_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_LINE_SMOOTH);

    // tails
    if (display == 2) {
        glLineWidth(1.f);
        for (const Track& t : _set.tracks) {
            if ( !t.enabled || !t.at(frame) ) {
                continue;
            }
            const bool user = (t.type == SolvTrack::eTrackUser);
            glColor4f(user ? 0.40f : 0.95f, user ? 0.75f : 0.55f, user ? 1.0f : 0.15f, 0.45f);
            glBegin(GL_LINE_STRIP);
            for (int f = frame; f >= frame - tail; --f) {
                const Marker* m = t.at(f);
                if (!m) {
                    break;
                }
                double x, y;
                toCanon(m->x, m->y, &x, &y);
                glVertex2d(x, y);
            }
            glEnd();
        }
    }
    // points: before a solve auto = orange, user = blue; after a solve by error (green / amber / red,
    // grey = no 3D point); selected = yellow with its pattern box. Solved 3D point = circle.
    const bool solved = _solve.ok;
    const double thr = _maxTrackError.lock()->getValue();
    const bool showSolved = _showSolved.lock()->getValue();
    std::map<int, SolvTrack::SolvedCamera>::const_iterator camIt = _solve.cams.find(frame);
    const SolvTrack::SolvedCamera* cam = (solved && camIt != _solve.cams.end()) ? &camIt->second : nullptr;
    glLineWidth(1.5f);
    for (const Track& t : _set.tracks) {
        const Marker* m = t.at(frame);
        if ( !t.enabled || !m ) {
            continue;
        }
        const bool user = (t.type == SolvTrack::eTrackUser);
        const bool sel = (t.id == _selTrack);
        double x, y;
        toCanon(m->x, m->y, &x, &y);
        float c[3];
        if (sel) {
            c[0] = 1.f; c[1] = 0.82f; c[2] = 0.34f;
        } else if (solved && t.solved) {
            if (t.rmsError <= thr * 0.5) {
                c[0] = 0.30f; c[1] = 0.85f; c[2] = 0.35f;
            } else if (t.rmsError <= thr) {
                c[0] = 1.0f; c[1] = 0.62f; c[2] = 0.10f;
            } else {
                c[0] = 0.95f; c[1] = 0.22f; c[2] = 0.20f;
            }
        } else if (solved) {
            c[0] = 0.55f; c[1] = 0.55f; c[2] = 0.55f;
        } else if (user) {
            c[0] = 0.40f; c[1] = 0.75f; c[2] = 1.0f;
        } else {
            c[0] = 0.95f; c[1] = 0.55f; c[2] = 0.15f;
        }
        glColor4f(c[0], c[1], c[2], 1.f);
        glBegin(GL_LINES);
        glVertex2d(x - s, y);
        glVertex2d(x + s, y);
        glVertex2d(x, y - s);
        glVertex2d(x, y + s);
        glEnd();
        if (user || sel) {
            glBegin(GL_LINE_LOOP);
            glVertex2d(x - half, y - half);
            glVertex2d(x + half, y - half);
            glVertex2d(x + half, y + half);
            glVertex2d(x - half, y + half);
            glEnd();
        }
        if (cam && showSolved && t.solved) {
            double u, v;
            if ( SolvTrack::projectPoint(_solve, *cam, t.X, t.Y, t.Z, &u, &v) ) {
                double px, py;
                toCanon(u, v, &px, &py);
                const double r = 3.5 * psx;
                glBegin(GL_LINE_LOOP);
                for (int i = 0; i < 12; ++i) {
                    const double a = i * 3.14159265358979323846 / 6.;
                    glVertex2d(px + r * std::cos(a), py + r * std::sin(a) * psy / psx);
                }
                glEnd();
            }
        }
    }
}

bool
Solv3DCameraTracker::onOverlayPenDown(double time, const RenderScale &, ViewIdx, const QPointF &, const QPointF & pos, double, double, PenType)
{
    if (_running) {
        return false;
    }
    double psx = 1., psy = 1.;
    OverlaySupport* ov = getCurrentViewportForOverlays();
    if (ov) {
        ov->getPixelScale(psx, psy);
    }
    const int frame = (int)std::floor(time + 0.5);
    if ( _drawLensLines.lock()->getValue() ) {
        {
            std::lock_guard<std::mutex> g(_setLock);
            if (_set.width == 0) {
                RectD rod;
                plateRect(&rod);
                const RectI roi = rod.toPixelEnclosing(0, 1.);
                _set.width = roi.width();
                _set.height = roi.height();
                _set.originX = roi.x1;
                _set.originY = roi.y2;
            }
        }
        if ( !_lineOpen || _lensLines.empty() || (_lensLines.back().frame != frame) ) {
            LensLine l;
            l.frame = frame;
            _lensLines.push_back(l);
            _lineOpen = true;
        }
        double x, y;
        fromCanon(pos.x(), pos.y(), &x, &y);
        _lensLines.back().pts.push_back( std::make_pair(x, y) );
        saveLensLines();
        std::stringstream ss;
        ss << "line " << _lensLines.size() << ": " << _lensLines.back().pts.size() << " points";
        setStatus( ss.str() );
        redrawOverlayInteract();

        return true;
    }
    const double tol = 8. * psx;
    int best = 0;
    bool bestUser = false;
    {
        std::lock_guard<std::mutex> g(_setLock);
        double bd = tol;
        for (const Track& t : _set.tracks) {
            const Marker* m = t.at(frame);
            if ( !t.enabled || !m ) {
                continue;
            }
            double x, y;
            toCanon(m->x, m->y, &x, &y);
            const double d = std::hypot( pos.x() - x, pos.y() - y );
            if (d < bd) {
                bd = d;
                best = t.id;
                bestUser = (t.type == SolvTrack::eTrackUser);
            }
        }
    }
    if (best) {
        _selTrack = best;
        _dragTrack = bestUser ? best : 0;
        {
            std::lock_guard<std::mutex> g(_setLock);
            for (const Track& t : _set.tracks) {
                if (t.id != best) {
                    continue;
                }
                std::stringstream ss;
                ss.precision(2);
                ss << std::fixed << (t.type == SolvTrack::eTrackUser ? "user track " : "track ") << t.id << ": frames " << t.firstFrame()
                   << "-" << t.lastFrame() << " (" << t.length() << ")";
                if (_solve.ok) {
                    if (t.solved) {
                        ss << ", error " << t.rmsError << " px";
                    } else {
                        ss << ", no 3D point";
                    }
                }
                setStatus( ss.str() );
            }
        }
        redrawOverlayInteract();

        return true;
    }
    if (_ctrl && _alt) {
        addUserTrack(pos.x(), pos.y(), frame);
        redrawOverlayInteract();

        return true;
    }
    if (_selTrack) {
        _selTrack = 0;
        redrawOverlayInteract();

        return true;
    }

    return false;
}

bool
Solv3DCameraTracker::onOverlayPenMotion(double time, const RenderScale &, ViewIdx, const QPointF &, const QPointF & pos, double, double)
{
    if (!_dragTrack) {
        return false;
    }
    const int frame = (int)std::floor(time + 0.5);
    std::lock_guard<std::mutex> g(_setLock);
    for (Track& t : _set.tracks) {
        if (t.id != _dragTrack) {
            continue;
        }
        Marker& m = t.markers[frame];
        fromCanon(pos.x(), pos.y(), &m.x, &m.y);
        m.key = true;
        m.score = 1.f;
        break;
    }
    redrawOverlayInteract();

    return true;
}

bool
Solv3DCameraTracker::onOverlayPenUp(double, const RenderScale &, ViewIdx, const QPointF &, const QPointF &, double, double)
{
    if (!_dragTrack) {
        return false;
    }
    _dragTrack = 0;
    saveData();

    return true;
}

bool
Solv3DCameraTracker::onOverlayKeyDown(double, const RenderScale &, ViewIdx, Key key, KeyboardModifiers)
{
    if ( (key == Key_Control_L) || (key == Key_Control_R) ) {
        _ctrl = true;
    } else if ( (key == Key_Alt_L) || (key == Key_Alt_R) ) {
        _alt = true;
    } else if ( ( (key == Key_Delete) || (key == Key_BackSpace) ) && _selTrack && !_running ) {
        deleteSelected();

        return true;
    }

    return false;
}

bool
Solv3DCameraTracker::onOverlayKeyUp(double, const RenderScale &, ViewIdx, Key key, KeyboardModifiers)
{
    if ( (key == Key_Control_L) || (key == Key_Control_R) ) {
        _ctrl = false;
    } else if ( (key == Key_Alt_L) || (key == Key_Alt_R) ) {
        _alt = false;
    }

    return false;
}

bool
Solv3DCameraTracker::onOverlayFocusLost(double, const RenderScale &, ViewIdx)
{
    _ctrl = false;
    _alt = false;

    return false;
}

NATRON_NAMESPACE_EXIT
