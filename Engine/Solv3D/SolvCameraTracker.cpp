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
#include <cstring>
#include <fstream>
#include <locale>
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
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/OverlaySupport.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/UndoCommand.h"
#include "Engine/Solv3D/Solv3DKnobHelpers.h"
#include "Global/StrUtils.h"

#include <Eigen/Dense>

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
    , _shift(false)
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
           "Drag beside the tracks to select with a rectangle, Shift adds. "
           "Survey tab (optional): tracks placed on a model (geo input) or at measured positions; line up of a single frame. "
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
        const char* rm2[3] = { "off", "known", "solve" };
        _rsMode = makeChoice(this, pg, "rolling_shutter", "rolling shutter", std::vector<std::string>(rm2, rm2 + 3), 0,
                             "Phones, DSLR / mirrorless and many cinema cameras expose the rows one after the other: fast moves "
                             "bend the image. off: global shutter. known: use 'readout'. solve: the solve finds it.", false);
        _rsMode.lock()->setEvaluateOnChange(false);
        _rsReadout = makeParam(this, pg, "rs_readout", "readout", 0.5, 0., 1.,
                               "Time from the first to the last row, as a fraction of the frame time (e.g. 0.5 = half a frame).");
    }
    _solveBtn = makeButton(this, pg, "solve", "solve", "Solves the camera (path, focal length, lens) and a 3D point for each track.", false);
    _retrackBtn = makeButton(this, pg, "retrack_solve", "re-track", "Tracks again with the help of the solve, then refines: every "
                             "pattern is searched where the solved camera sees it. Markers get more precise, lost points are found "
                             "again, tracks get longer, sliding markers go. Use it when the solve is already close.", false);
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
    {
        const char* tp[7] = { "custom", "default", "handheld", "drone / wide", "tripod pan", "low light / grain", "fast action" };
        _trackPreset = makeChoice(this, sp, "track_preset", "preset", std::vector<std::string>(tp, tp + 7), 1,
                                  "A starting point for the kind of shot: fills the settings below, change anything after. "
                                  "handheld: more features, room for shake. drone / wide: many small features all over the frame. "
                                  "tripod pan: fewer, longer tracks. low light / grain: bigger patterns, softer corners. "
                                  "fast action: long search, short tracks allowed.");
        _trackPreset.lock()->setEvaluateOnChange(false);
        _trackPreset.lock()->setAnimationEnabled(false);
    }
    makeDivider(this, sp, "preset_divider");
    _numFeatures = makeInt(this, sp, "num_features", "number of features", d.numFeatures, 10, 1000,
                           "How many tracks to keep alive on every frame. More = slower but steadier solves.");
    _detThreshold = makeParam(this, sp, "detection_threshold", "detection threshold", d.detectionThreshold, 0., 1.,
                              "How strong a corner must be to start a track (relative to the best corner of the frame). "
                              "Lower finds more features on soft or flat plates.");
    _minSeparation = makeParam(this, sp, "feature_separation", "feature separation", d.minSeparation, 0.001, 0.1,
                               "Minimum distance between features (fraction of the plate width). Higher spreads them more.");
    _gridCells = makeInt(this, sp, "spread_cells", "spread", d.gridCells, 1, 32,
                         "Features are spread over this many cells across the plate so the whole frame is covered.");
    _adaptive = makeParam(this, sp, "adaptive_density", "adaptive", d.adaptive, 0., 1.,
                          "How evenly features are shared. 0: the strongest corners win, wherever they are. 1: every part of the "
                          "frame gets its share, soft areas included (their corners are compared with their neighbours only).");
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
    makeDivider(this, sp, "shot_divider");
    _bothWays = makeBool(this, sp, "both_ways", "forward and backward", d.bothWays,
                         "After tracking forward, every track is also followed backward from where it started: longer tracks, "
                         "better coverage at the start of the shot.");
    _bothWays.lock()->setEvaluateOnChange(false);
    _merge = makeParam(this, sp, "merge_tracks", "join tracks", d.merge, 0., 1.,
                       "Joins two tracks of the same point (lost, then found again). 0: never. Low: only when they agree almost "
                       "perfectly on several frames. High: looser. Tracks seen side by side on a frame are never joined. Needs "
                       "forward and backward.");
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
    // ---------------------------------------------------------------- scene page
    KnobPagePtr scp = makePage(this, "Scene");
    {
        KnobStringPtr hint = makeLabel(this, scp, "scene_hint", "");
        hint->setDefaultValue("Select solved tracks in the viewer (click, Shift+click adds), then: ground plane (3+ tracks on the floor), "
                              "origin, X axis (1 track), scale (2 tracks + their real distance).");
        _btnGround = makeButton(this, scp, "set_ground_plane", "ground plane", "The selected tracks (3+) lie on the floor: it becomes the "
                                "XZ plane (Y up, the camera above it), the origin goes to their middle.", false);
        _btnOrigin = makeButton(this, scp, "set_origin", "origin", "The middle of the selected tracks becomes the origin.", false);
        _btnXAxis = makeButton(this, scp, "set_x_axis", "X axis", "Turns the scene around Y so the selected track lies on +X.", false);
        _btnResetScene = makeButton(this, scp, "reset_scene", "reset", "Back to the raw solve (no translate / rotate / scale).");
        _scDistance = makeParam(this, scp, "scale_distance", "distance", 100., 0.1, 1000.,
                                "Real distance between the 2 selected tracks (scene units: 1 = 1 cm).");
        _scDistance.lock()->setAddNewLine(false);
        _btnScale = makeButton(this, scp, "set_scale", "scale", "Scales the scene so the 2 selected tracks are 'distance' apart.");
        _btnCard = makeButton(this, scp, "card_from_selection", "card", "Creates a Card on the plane of the selected tracks (3+), "
                              "facing the camera, sized to cover them: ready for a projection.");
        makeDivider(this, scp, "scene_xform_divider");
        _scTranslate = makeDouble(this, scp, "scene_translate", "translate", 3, 0., -1000., 1000., "Moves the whole solved scene.");
        _scRotate = makeDouble(this, scp, "scene_rotate", "rotate", 3, 0., -180., 180., "Rotates the whole solved scene (degrees, XYZ).");
        _sceneScale = makeParam(this, scp, "scene_scale", "scale", 1., 0.01, 100.,
                                "Scales the whole solved scene (camera path and points). The solve puts the middle of the points "
                                "5 m (500 units) from the camera.");
        KnobDoublePtr sk[2] = { _scTranslate.lock(), _scRotate.lock() };
        for (int i = 0; i < 2; ++i) {
            sk[i]->setAnimationEnabled(false);
            sk[i]->setEvaluateOnChange(false);
        }
    }

    // ---------------------------------------------------------------- survey page
    KnobPagePtr vp = makePage(this, "Survey");
    {
        KnobStringPtr hint = makeLabel(this, vp, "survey_hint", "");
        hint->setDefaultValue("Optional: tracks whose place in the scene is known (measured, scanned, or a corner of a model). Select a "
                              "track in the viewer, type its position, press set. 3+ points place a shot, 4+ line up a single frame "
                              "(6+ when the focal is unknown).");
        _svPosition = makeDouble(this, vp, "survey_position", "position", 3, 0., -1000., 1000., "Scene position of the selected track (Y up).");
        _svPosition.lock()->setAnimationEnabled(false);
        _svPosition.lock()->setEvaluateOnChange(false);
        _svTolerance = makeParam(this, vp, "survey_tolerance", "tolerance", 0., 0., 50., "How far the solve may move this point (scene "
                                 "units). 0: exact.");
        _btnSvSet = makeButton(this, vp, "survey_set", "set", "Gives the selected track this position.", false);
        _btnSvRemove = makeButton(this, vp, "survey_remove", "remove", "The selected tracks are not survey points any more.");
        KnobStringPtr sp2 = AppManager::createKnob<KnobString>( this, std::string("survey points") );
        sp2->setName("survey_points");
        sp2->setAsMultiLine();
        sp2->setEvaluateOnChange(false);
        sp2->setAnimationEnabled(false);
        sp2->setHintToolTip( std::string("One line per point: track number, x, y, z, tolerance (optional). A list can be pasted here.") );
        vp->addKnob(sp2);
        _svPoints = sp2;
        makeDivider(this, vp, "survey_model_divider");
        {
            const char* sm[4] = { "vertex", "edge", "face", "face centre" };
            _svSnap = makeChoice(this, vp, "survey_snap", "snap to", std::vector<std::string>(sm, sm + 4), 0,
                                 "Model connected to the geo input: what a click in the 3D view and 'project' snap to. With one track "
                                 "selected, click the model in the 3D view to place it. face: the place under the mouse.");
            _svSnap.lock()->setEvaluateOnChange(false);
            _svSnap.lock()->setAnimationEnabled(false);
            _btnSvProject = makeButton(this, vp, "survey_project", "project selected", "Shoots the selected tracks from the camera of this "
                                       "frame onto the model: each one becomes a survey point where it lands. Needs a solve or a line up. "
                                       "With tolerance 0, places on edges and faces get the size of 2 pixels as tolerance.", false);
            _btnSvProjectAll = makeButton(this, vp, "survey_project_all", "project all", "The same for all the tracks of this frame that are "
                                          "no survey points yet. Solved tracks that are clearly not on the model are left out.");
            const char* md[3] = { "off", "wireframe", "wireframe, hidden lines off" };
            _svModel = makeChoice(this, vp, "survey_model", "show model", std::vector<std::string>(md, md + 3), 2,
                                  "Draws the model over the plate through the solved camera, lens included.");
            _svModel.lock()->setEvaluateOnChange(false);
            _svModel.lock()->setAnimationEnabled(false);
        }
        _svDrawLines = makeBool(this, vp, "survey_draw_lines", "draw lines", false, "On: drag on the plate draws a line along an edge you see. Then "
                                "click that edge on the model in the 3D view. A click on a line selects it again. Lines and points "
                                "together line up the frame.", false);
        _svDrawLines.lock()->setEvaluateOnChange(false);
        _btnSvLineDelete = makeButton(this, vp, "survey_line_delete", "delete line", "Deletes the selected line.", false);
        _btnSvLineClear = makeButton(this, vp, "survey_line_clear", "clear lines", "Deletes the lines of this frame.");
        {
            KnobStringPtr ld = AppManager::createKnob<KnobString>( this, std::string("survey lines") );
            ld->setName("survey_lines");
            ld->setSecretByDefault(true);
            ld->setEvaluateOnChange(false);
            ld->setAnimationEnabled(false);
            vp->addKnob(ld);
            _svLinesData = ld;
        }
        makeDivider(this, vp, "survey_file_divider");
        {
            KnobStringPtr nm = AppManager::createKnob<KnobString>( this, std::string("track name") );
            nm->setName("survey_track_name");
            nm->setEvaluateOnChange(false);
            nm->setAnimationEnabled(false);
            nm->setIsPersistent(false);
            nm->setHintToolTip( std::string("Name of the selected track. A survey file finds its tracks by name or number.") );
            vp->addKnob(nm);
            _svName = nm;
            KnobOutputFilePtr sf = AppManager::createKnob<KnobOutputFile>( this, std::string("survey file") );
            sf->setName("survey_file");
            sf->turnOffSequences();
            sf->setEvaluateOnChange(false);
            sf->setAnimationEnabled(false);
            sf->setHintToolTip( std::string("Text file, one point per line: name or number of the track, x, y, z, tolerance (optional). "
                                            "Spaces, tabs, commas or semicolons between the values, # starts a comment.") );
            vp->addKnob(sf);
            _svFile = sf;
        }
        _btnSvImport = makeButton(this, vp, "survey_import", "import", "Reads the file: the tracks with these names become survey points.", false);
        _btnSvExport = makeButton(this, vp, "survey_export", "export", "Writes the survey points and the solved tracks (scene setup applied).");
        makeDivider(this, vp, "survey_solve_divider");
        _btnSvSolve = makeButton(this, vp, "survey_solve", "solve with survey", "Solves the shot in the space of the survey: position, "
                                 "orientation and scale come from the known points. An existing solve is used as the start. "
                                 "Resets the Scene tab.", false);
        _btnSvLineUp = makeButton(this, vp, "survey_line_up", "line up this frame", "Camera of the current frame only, from its survey "
                                  "points (a still, a clean plate, a model to match).", false);
        _svLive = makeBool(this, vp, "survey_live", "live", false, "Lines up the frame again each time a survey point changes. Not used "
                           "when the shot has a camera solve.");
        _svLive.lock()->setEvaluateOnChange(false);
        _svStatus = makeLabel(this, vp, "survey_status", "");
        _svUsed = makeBool(this, vp, "survey_used", "survey used", false, "");
        _svUsed.lock()->setSecretByDefault(true);
        _svUsed.lock()->setEvaluateOnChange(false);
    }

    KnobPagePtr op = makePage(this, "Output");
    _oTranslate = makeDouble(this, op, "out_translate", "translate", 3, 0., -1000., 1000., "Position of the solved camera (scene setup applied).");
    _oRotate = makeDouble(this, op, "out_rotate", "rotate", 3, 0., -180., 180., "Degrees, rotation order XYZ.");
    _oFocal = makeDouble(this, op, "out_focal", "focal length", 1, 35., 5., 200., "mm");
    _oHAperture = makeDouble(this, op, "out_haperture", "horiz aperture", 1, 36., 1., 70., "mm");
    _oVAperture = makeDouble(this, op, "out_vaperture", "vert aperture", 1, 24., 1., 70., "mm");
    _oK1 = makeDouble(this, op, "out_k1", "lens k1", 1, 0., -0.5, 0.5, "Solved lens distortion, first value. 0 = no distortion.");
    _oK2 = makeDouble(this, op, "out_k2", "lens k2", 1, 0., -0.5, 0.5, "Solved lens distortion, second value: mostly seen in the corners.");
    _oCenter = makeDouble(this, op, "out_lens_center", "lens centre", 2, 0., -0.15, 0.15, "Centre of the distortion, from the middle of the plate (units of half the plate width).");
    _oReadout = makeDouble(this, op, "out_readout", "rolling shutter", 1, 0., 0., 1., "Solved readout (0 = global shutter).");
    _oReadout.lock()->setEvaluateOnChange(false);
    _oReadout.lock()->setAllDimensionsEnabled(false);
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
        const char* em[6] = { "camera", "point cloud", "scene (camera + points)", "scene + render", "lens undistort", "lens redistort" };
        _exportMode = makeChoice(this, op, "export_mode", "export", std::vector<std::string>(em, em + 6), 2,
                                 "camera: the solved Camera. point cloud: the solved points (PointCloud node). scene: Camera + "
                                 "PointCloud + Scene, ready for quick projections. scene + render: also a ScanlineRender over the plate "
                                 "(undistorted by a LensDistortion when the lens was solved). lens undistort / redistort: a LensDistortion "
                                 "node with the solved lens, to remove it from the plate or put it back on renders (its output mode can "
                                 "also make an STMap).", false);
        _exportMode.lock()->setEvaluateOnChange(false);
        _exportLinked = makeBool(this, op, "export_linked", "link", true,
                                 "On: the created nodes follow this tracker (refine / scene changes update them). Off: a copy.", false);
        _exportLinked.lock()->setEvaluateOnChange(false);
    }
    _createBtn = makeButton(this, op, "export_create", "create", "Creates the chosen nodes next to this one.");
    makeDivider(this, op, "colmap_divider");
    {
        KnobPathPtr cf = AppManager::createKnob<KnobPath>( this, std::string("COLMAP folder") );
        cf->setName("colmap_folder");
        cf->setMultiPath(false);
        cf->setHintToolTip( std::string("Folder for the COLMAP model (cameras.txt, images.txt, points3D.txt): Gaussian splatting / "
                                        "photogrammetry tools start from it.") );
        cf->setEvaluateOnChange(false);
        op->addKnob(cf);
        _colmapFolder = cf;
        KnobStringPtr nm = AppManager::createKnob<KnobString>( this, std::string("image names") );
        nm->setName("colmap_image_names");
        nm->setDefaultValue("%04d.png");
        nm->setHintToolTip( std::string("File names of the plate frames for the model (%04d = frame number). Write the plate with "
                                        "these names in the images folder of your splatting tool.") );
        nm->setEvaluateOnChange(false);
        nm->setAddNewLine(false);
        op->addKnob(nm);
        _colmapNames = nm;
        _colmapBtn = makeButton(this, op, "export_colmap", "export COLMAP", "Writes the COLMAP text model (scene setup applied).");
    }
    {
        KnobStringPtr opts = AppManager::createKnob<KnobString>( this, std::string("points") );
        opts->setName("out_points");
        opts->setSecretByDefault(true);
        opts->setEvaluateOnChange(false);
        opts->setAnimationEnabled(false);
        op->addKnob(opts);
        _outPoints = opts;
    }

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
    loadSurveyLines();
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
    if ( KnobStringPtr k = _svStatus.lock() ) {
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
    s.adaptive = (float)_adaptive.lock()->getValue();
    s.bothWays = _bothWays.lock()->getValue();
    s.merge = (float)_merge.lock()->getValue();

    return s;
}

void
Solv3DCameraTracker::applyTrackPreset(int i)
{
    // features, detection, separation, adaptive, pattern, search, track thr, key thr, back check, min length
    struct P { int n; double det, sep, ad; int pat, search; double thr, key, back; int len; };
    static const P table[6] = {
        { 150, 0.10, 0.020, 0.5, 21, 71, 0.70, 0.85, 0.5, 6 },      // default
        { 200, 0.08, 0.020, 0.6, 21, 121, 0.70, 0.85, 0.5, 6 },     // handheld
        { 300, 0.06, 0.012, 0.8, 17, 71, 0.75, 0.88, 0.4, 8 },      // drone / wide
        { 150, 0.10, 0.030, 0.7, 25, 91, 0.75, 0.85, 0.4, 12 },     // tripod pan
        { 200, 0.05, 0.020, 0.7, 35, 91, 0.60, 0.75, 0.8, 8 },      // low light / grain
        { 300, 0.06, 0.016, 0.6, 25, 201, 0.65, 0.80, 0.8, 4 }      // fast action
    };
    if ( (i < 1) || (i > 6) ) {
        return;
    }
    const P& p = table[i - 1];
    _numFeatures.lock()->setValue(p.n);
    _detThreshold.lock()->setValue(p.det);
    _minSeparation.lock()->setValue(p.sep);
    _adaptive.lock()->setValue(p.ad);
    _patternSize.lock()->setValue(p.pat);
    _searchSize.lock()->setValue(p.search);
    _trackThreshold.lock()->setValue(p.thr);
    _rekeyThreshold.lock()->setValue(p.key);
    _fbThreshold.lock()->setValue(p.back);
    _minLength.lock()->setValue(p.len);
    setStatus("preset applied: press track");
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
    if ( (kind == eJobSolve) || (kind == eJobRefine) || (kind == eJobSurvey) || (kind == eJobLineUp) ) {
        if ( _worker.joinable() ) {
            _worker.join();
        }
        TrackSet work;
        {
            std::lock_guard<std::mutex> g(_setLock);
            work = _set;
        }
        if ( work.tracks.empty() && !( (kind == eJobLineUp) && !_svLines.empty() ) ) {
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
        const std::vector<SolvTrack::SurveyPoint> survey = surveyPoints();
        if (kind == eJobLineUp) {
            if (cur.ok && cur.cams.size() > 1) {
                setStatus("this shot has a camera solve already: use 'solve with survey', or clear the solve first");

                return;
            }
            first = last = (int)std::floor(getApp()->getTimeLine()->currentFrame() + 0.5);
        }
        // a solve that sits on the survey stays on it
        // lines count for the line up of one frame, also when it is refined
        std::vector<SolvTrack::SurveyLine> lines;
        int lineFrame = first;
        if ( (kind == eJobLineUp) || ( (kind == eJobRefine) && _svUsed.lock()->getValue() && (cur.cams.size() == 1) ) ) {
            lineFrame = kind == eJobLineUp ? first : cur.cams.begin()->first;
            for (const SolvTrack::SurveyLine& l : _svLines) {
                if (l.matched && l.frame == lineFrame) {
                    lines = _svLines;
                }
            }
        }
        const bool onSurvey = !lines.empty() || (kind == eJobSurvey) || (kind == eJobLineUp) ||
                              ( (kind == eJobRefine) && _svUsed.lock()->getValue() && (survey.size() >= 3) );
        if ( (kind == eJobRefine) && onSurvey && !cur.cams.empty() ) {
            first = cur.cams.begin()->first;
            last = cur.cams.rbegin()->first;
        }
        _abort = false;
        _running = true;
        setStatus(kind == eJobRefine ? "refining..." : "solving...");
        Solv3DCameraTracker* me = this;
        _worker = std::thread([me, kind, work, cur, ss, first, last, survey, onSurvey, lines, lineFrame]() mutable {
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
            SolvTrack::SolveResult r = kind == eJobLineUp ? SolvTrack::SolveResult() : cur;
            const bool ok = !lines.empty() ? SolvTrack::lineUpFrame(work, lineFrame, survey, lines, ss, &r)
                            : onSurvey ? SolvTrack::solveSurvey(work, first, last, survey, ss, &r, progress)
                                     : ( (kind == eJobSolve) ? SolvTrack::solveCamera(work, first, last, ss, &r, progress)
                                                             : SolvTrack::refineSolve(work, ss, &r, progress) );
            const QString msg = QString::fromUtf8( r.message.c_str() );
            if (ok) {
                QMetaObject::invokeMethod(me, [me, work, r, msg, kind, onSurvey]() {
                    me->_svUsed.lock()->setValue(onSurvey);
                    me->onSolveDone(work, r, msg);
                    if (onSurvey && kind != eJobRefine) {
                        me->resetScene();   // the solve is in scene space already
                    }
                    if (me->_liveAgain) {
                        me->_liveAgain = false;
                        me->liveLineUp();
                    }
                }, Qt::QueuedConnection);
            } else {
                QMetaObject::invokeMethod(me, [me, msg]() {
                    if ( me->_worker.joinable() ) {
                        me->_worker.join();
                    }
                    me->_running = false;
                    me->setStatus( "solve failed: " + msg.toStdString() );
                    if (me->_liveAgain) {
                        me->_liveAgain = false;
                        me->liveLineUp();
                    }
                }, Qt::QueuedConnection);
            }
        });

        return;
    }
    if ( !getInput(0) ) {
        setStatus("connect a source plate first");

        return;
    }
    if ( (kind == eJobRetrack) && ( !_solve.ok || _solve.cams.empty() ) ) {
        setStatus("solve first: re-track needs a camera");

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
    const bool autoTracks = (kind == eJobAuto) || (kind == eJobRetrack);
    if (!autoTracks) {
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
    const SolvTrack::SolveSettings ss = solveSettings();
    const SolvTrack::SolveResult cur = _solve;
    // re-track: a solve that sits on the survey stays on it
    const std::vector<SolvTrack::SurveyPoint> keepSurvey = _svUsed.lock()->getValue() ? surveyPoints() : std::vector<SolvTrack::SurveyPoint>();
    _worker = std::thread([me, self, kind, autoTracks, work, settings, ss, cur, keepSurvey, maskMode, roi, rod, first, last, from, to, userIds]() mutable {
        SolvTrack::Tracker2D tracker(settings);
        std::mutex maskLock;
        std::map<int, SolvTrack::Image> masks;
        SolvTrack::FrameFn frames = [&](int f, SolvTrack::Image* grey) -> bool {
            if ( !renderChannel(self, 0, f, roi, rod, 0, grey) ) {
                return false;
            }
            SolvTrack::toTrackingSpace(grey);   // plates are scene-linear here
            if ( autoTracks && (maskMode > 0) ) {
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
        if ( autoTracks && (maskMode > 0) ) {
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
        if (kind == eJobRetrack) {
            SolvTrack::SolveResult r = cur;
            SolvTrack::RetrackStats st;
            const SolvTrack::PredictFn predict = [&](int i, int f, double* x, double* y) -> bool {
                const Track& t = work.tracks[i];

                return t.solved && SolvTrack::projectPointAt(cur, f, t.X, t.Y, t.Z, x, y);
            };
            const TrackSet before = work;
            bool ok = tracker.retrack(work, std::max( first, cur.cams.begin()->first ), std::min( last, cur.cams.rbegin()->first ), frames, mask,
                                      predict, std::max(1.5, 3. * cur.rms), &st, progress);
            ok = ok && !me->_abort &&
                 ( keepSurvey.size() >= 3 ? SolvTrack::solveSurvey(work, cur.cams.begin()->first, cur.cams.rbegin()->first, keepSurvey, ss, &r,
                                                                   SolvTrack::ProgressFn() )
                                          : SolvTrack::refineSolve(work, ss, &r, SolvTrack::ProgressFn()) );
            const QString msg = ok ? QString::fromUtf8("re-tracked: %1 markers refined, %2 added, %3 removed - %4").arg(st.refined).arg(st.added)
                                     .arg(st.removed).arg( QString::fromUtf8( r.message.c_str() ) )
                                   : QString::fromUtf8(me->_abort ? "stopped: nothing changed" : "re-track failed: nothing changed");
            const TrackSet out = ok ? work : before;
            const SolvTrack::SolveResult res = ok ? r : cur;
            QMetaObject::invokeMethod(me, [me, out, res, msg]() { me->onSolveDone(out, res, msg); }, Qt::QueuedConnection);

            return;
        }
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
    std::vector<TrackState> before;
    {
        std::lock_guard<std::mutex> g(_setLock);
        std::set<int> ids;
        for (const Track& t : _set.tracks) {
            if (t.type == SolvTrack::eTrackAuto) {
                ids.insert(t.id);
            }
        }
        before = trackStates(ids);
        _set.tracks.erase(std::remove_if(_set.tracks.begin(), _set.tracks.end(), [](const Track& t) {
            return t.type == SolvTrack::eTrackAuto;
        }), _set.tracks.end());
    }
    _selTrack = 0;
    _selSet.clear();
    saveData();
    pushTracksUndo(before, "clear tracks");
    setStatus("automatic tracks cleared");
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::deleteSelected()
{
    if ( !_selTrack && _selSet.empty() ) {
        return;
    }
    std::vector<TrackState> before;
    {
        std::lock_guard<std::mutex> g(_setLock);
        if (_selTrack) {
            _selSet.insert(_selTrack);
        }
        before = trackStates(_selSet);
        _set.tracks.erase(std::remove_if(_set.tracks.begin(), _set.tracks.end(), [this](const Track& t) {
            return _selSet.count(t.id) != 0;
        }), _set.tracks.end());
    }
    _selTrack = 0;
    _selSet.clear();
    saveData();
    pushTracksUndo(before, "delete tracks");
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
    _selSet.clear();
    _selSet.insert(t.id);
    _dragTrack = t.id;
    TrackState none;
    none.id = t.id;
    _dragBefore.assign(1, none);    // undo removes it
    _svLineSel = 0;                 // the next click in the 3D view is for this track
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
    ss.rollingShutter = _rsMode.lock()->getValue();
    ss.readout = _rsReadout.lock()->getValue();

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
    _oReadout.lock()->setValue(_solve.ok ? _solve.readout : 0.);
    if ( !_solve.ok || _solve.cams.empty() ) {
        fo->setValue(35.);
        _saving = true;
        _outPoints.lock()->setValue( std::string() );
        _saving = false;
        endChanges();

        return;
    }
    // scene setup: p' = R * (scale * p) + T
    const Solv3D::Mat4 Rs = sceneRotation();
    const Solv3D::Vec3 Ts( _scTranslate.lock()->getValue(0), _scTranslate.lock()->getValue(1), _scTranslate.lock()->getValue(2) );
    const double ppm = std::max(1, _solve.width) / fb;
    const double sc = std::max( 1e-6, _sceneScale.lock()->getValue() );
    bool zoom = false;
    const double f0 = _solve.cams.begin()->second.f;
    for (const auto& kv : _solve.cams) {
        if (std::fabs(kv.second.f - f0) > 1e-6 * f0) {
            zoom = true;
        }
    }
    Solv3D::Vec3 prev;
    for (const auto& kv : _solve.cams) {
        const double t = kv.first;
        double pos[3], rot[3];
        SolvTrack::hostCamera(kv.second, pos, rot);
        const Solv3D::Mat4 M = Rs * Solv3D::Mat4::rotateXYZ( Solv3D::Vec3(rot[0], rot[1], rot[2]) );
        const Solv3D::Vec3 P = Rs.vector( Solv3D::Vec3(pos[0], pos[1], pos[2]) * sc ) + Ts;
        const Solv3D::Vec3 r = Solv3D::matrixEuler(M, 0, prev);   // kept close to the previous frame (no 360 jumps)
        prev = r;
        for (int d = 0; d < 3; ++d) {
            tr->setValueAtTime(t, P[d], ViewSpec::all(), d);
            ro->setValueAtTime(t, r[d], ViewSpec::all(), d);
        }
        if (zoom) {
            fo->setValueAtTime(t, kv.second.f / ppm, ViewSpec::all(), 0);
        }
        ec->setValueAtTime(t, kv.second.rms, ViewSpec::all(), 0);
        cc->setValueAtTime(t, (double)kv.second.n, ViewSpec::all(), 0);
    }
    if (!zoom) {
        fo->setValue(f0 / ppm);
    }
    // points for the PointCloud nodes: x y z r g b, coloured by error like the viewer
    {
        std::ostringstream o;
        o.precision(8);
        const double thr = _maxTrackError.lock()->getValue();
        std::lock_guard<std::mutex> g(_setLock);
        for (const Track& tk : _set.tracks) {
            if (!tk.solved) {
                continue;
            }
            double hp[3];
            SolvTrack::hostPoint(tk.X, tk.Y, tk.Z, hp);
            const Solv3D::Vec3 P = Rs.vector( Solv3D::Vec3(hp[0], hp[1], hp[2]) * sc ) + Ts;
            const char* col = tk.rmsError <= thr * 0.5 ? "0.3 0.85 0.35" : (tk.rmsError <= thr ? "1 0.62 0.1" : "0.95 0.22 0.2");
            o << P.x << " " << P.y << " " << P.z << " " << col << "\n";
        }
        _saving = true;
        _outPoints.lock()->setValue( o.str() );
        _saving = false;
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
    std::vector<TrackState> before;
    int n = 0;
    {
        std::lock_guard<std::mutex> g(_setLock);
        std::set<int> ids;
        for (const Track& t : _set.tracks) {
            // user tracks are never deleted automatically
            if ( (t.type == SolvTrack::eTrackAuto) &&
                 ( !t.solved || ( !unsolvedOnly && ( (t.rmsError > maxErr) || (t.length() < minLen) ) ) ) ) {
                ids.insert(t.id);
            }
        }
        before = trackStates(ids);
        n = (int)ids.size();
        _set.tracks.erase( std::remove_if( _set.tracks.begin(), _set.tracks.end(), [&ids](const Track& t) { return ids.count(t.id) != 0; } ),
                           _set.tracks.end() );
        SolvTrack::computeErrors(_set, &_solve);
    }
    _selTrack = 0;
    _selSet.clear();
    saveData();
    saveSolve();
    writeOutputs();
    pushTracksUndo(before, "delete tracks");
    std::stringstream ss;
    ss << "deleted " << n << " tracks: press refine to update the solve";
    setStatus( ss.str() );
    redrawOverlayInteract();
}

NodePtr
Solv3DCameraTracker::createCamera(bool linked)
{
    NodePtr thisNode = getNode();
    AppInstancePtr app = getApp();
    if (!thisNode || !app) {
        return NodePtr();
    }
    CreateNodeArgs args( PLUGINID_SOLV3D_CAMERA, thisNode->getGroup() );
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    NodePtr cam = app->createNode(args);
    if (!cam) {
        return NodePtr();
    }
    double pos[2], size[2];
    thisNode->getPosition(&pos[0], &pos[1]);
    thisNode->getSize(&size[0], &size[1]);
    cam->setPosition(pos[0] + size[0] * 1.6, pos[1]);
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
            if ( pairs[i].src->isAnimated( d, ViewSpec::current() ) ) {
                for (const auto& kv : _solve.cams) {
                    dst->setValueAtTime(kv.first, pairs[i].src->getValueAtTime(kv.first, d), ViewSpec::all(), d);
                }
            } else {
                dst->setValue(pairs[i].src->getValue(d), ViewSpec::all(), d);
            }
        }
    }

    return cam;
}

NodePtr
Solv3DCameraTracker::createPointCloud(bool linked)
{
    NodePtr thisNode = getNode();
    AppInstancePtr app = getApp();
    if (!thisNode || !app) {
        return NodePtr();
    }
    CreateNodeArgs args( PLUGINID_SOLV3D_POINTCLOUD, thisNode->getGroup() );
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    NodePtr pc = app->createNode(args);
    if (!pc) {
        return NodePtr();
    }
    double pos[2], size[2];
    thisNode->getPosition(&pos[0], &pos[1]);
    thisNode->getSize(&size[0], &size[1]);
    pc->setPosition(pos[0] + size[0] * 3.0, pos[1]);
    KnobStringPtr dst = std::dynamic_pointer_cast<KnobString>( pc->getKnobByName("points") );
    if (dst) {
        if (linked) {
            dst->slaveTo(0, _outPoints.lock(), 0);
        } else {
            dst->setValue( _outPoints.lock()->getValue() );
        }
    }

    return pc;
}

void
Solv3DCameraTracker::exportCamera()
{
    if (!_solve.ok) {
        setStatus("solve first");

        return;
    }
    const int mode = _exportMode.lock()->getValue();
    const bool linked = _exportLinked.lock()->getValue();
    if (mode >= 4) {
        exportLens(mode == 4);

        return;
    }
    NodePtr cam, pc;
    if ( (mode == 0) || (mode >= 2) ) {
        cam = createCamera(linked);
    }
    if ( (mode == 1) || (mode >= 2) ) {
        pc = createPointCloud(linked);
    }
    if (mode >= 2) {
        NodePtr thisNode = getNode();
        CreateNodeArgs args( PLUGINID_SOLV3D_SCENE, thisNode->getGroup() );
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        NodePtr sc = getApp()->createNode(args);
        if (sc) {
            double pos[2], size[2];
            thisNode->getPosition(&pos[0], &pos[1]);
            thisNode->getSize(&size[0], &size[1]);
            sc->setPosition(pos[0] + size[0] * 2.3, pos[1] + size[1] * 2.5);
            if (cam) {
                sc->connectInput(cam, 0);
            }
            if (pc) {
                sc->connectInput(pc, 1);
            }
            if (mode == 3) {
                // render over the plate; the plate undistorted when the lens was solved
                CreateNodeArgs ra( PLUGINID_SOLV3D_SCANLINE, thisNode->getGroup() );
                ra.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
                ra.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
                NodePtr rn = getApp()->createNode(ra);
                if (rn) {
                    rn->setPosition(pos[0] + size[0] * 2.3, pos[1] + size[1] * 5.);
                    rn->connectInput(sc, 0);
                    if (cam) {
                        rn->connectInput(cam, 1);
                    }
                    NodePtr bg;
                    if ( (std::fabs(_solve.k1) > 1e-6) || (std::fabs(_solve.k2) > 1e-6) ) {
                        bg = exportLens(true);
                    } else if ( EffectInstancePtr src = getInput(0) ) {
                        bg = src->getNode();
                    }
                    if (bg) {
                        rn->connectInput(bg, 2);
                    }
                }
            }
        }
    }
    setStatus(std::string(mode == 0 ? "camera" : (mode == 1 ? "point cloud" : (mode == 2 ? "scene" : "scene + render"))) + " created" +
              (linked ? " (linked: refine / scene changes update it)" : " (copy)"));
}

// ---------------------------------------------------------------------------- scene setup

Solv3D::Mat4
Solv3DCameraTracker::sceneRotation() const
{
    return Solv3D::Mat4::rotateXYZ( Solv3D::Vec3( _scRotate.lock()->getValue(0), _scRotate.lock()->getValue(1), _scRotate.lock()->getValue(2) ) );
}

void
Solv3DCameraTracker::setSceneRotation(const Solv3D::Mat4& R)
{
    const Solv3D::Vec3 e = Solv3D::matrixEuler(R, 0, Solv3D::Vec3() );
    for (int d = 0; d < 3; ++d) {
        _scRotate.lock()->setValue(e[d], ViewSpec::all(), d);
    }
}

std::vector<int>
Solv3DCameraTracker::selectedSolved(std::vector<Solv3D::Vec3>* rawPts)
{
    std::vector<int> ids;
    rawPts->clear();
    std::set<int> sel = _selSet;
    if (_selTrack) {
        sel.insert(_selTrack);
    }
    std::lock_guard<std::mutex> g(_setLock);
    for (const Track& t : _set.tracks) {
        if ( !sel.count(t.id) || !t.solved ) {
            continue;
        }
        double hp[3];
        SolvTrack::hostPoint(t.X, t.Y, t.Z, hp);
        ids.push_back(t.id);
        rawPts->push_back( Solv3D::Vec3(hp[0], hp[1], hp[2]) );
    }

    return ids;
}

// ---------------------------------------------------------------------------- survey

namespace {

Solv3DCameraTracker*
trackerOf(const NodeWPtr& node)
{
    NodePtr n = node.lock();

    return n ? dynamic_cast<Solv3DCameraTracker*>( n->getEffectInstance().get() ) : 0;
}

// both are pushed when the change is done already: the first redo does nothing
class TracksUndo
    : public UndoCommand
{
public:
    typedef std::vector<Solv3DCameraTracker::TrackState> States;

    TracksUndo(const NodePtr& node, const States& before, const States& after, const std::string& what)
        : UndoCommand(what), _node(node), _before(before), _after(after), _first(true) {}

    virtual void redo() OVERRIDE FINAL
    {
        if (_first) {
            _first = false;
        } else if ( Solv3DCameraTracker* t = trackerOf(_node) ) {
            t->restoreTracks(_after);
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        if ( Solv3DCameraTracker* t = trackerOf(_node) ) {
            t->restoreTracks(_before);
        }
    }

private:
    NodeWPtr _node;
    States _before, _after;
    bool _first;
};

class SurveyUndo
    : public UndoCommand
{
public:
    SurveyUndo(const NodePtr& node, const std::string& points0, const std::string& lines0, const std::string& points1,
               const std::string& lines1, const std::string& what)
        : UndoCommand(what), _node(node), _points0(points0), _lines0(lines0), _points1(points1), _lines1(lines1), _first(true) {}

    virtual void redo() OVERRIDE FINAL
    {
        if (_first) {
            _first = false;
        } else if ( Solv3DCameraTracker* t = trackerOf(_node) ) {
            t->restoreSurvey(_points1, _lines1);
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        if ( Solv3DCameraTracker* t = trackerOf(_node) ) {
            t->restoreSurvey(_points0, _lines0);
        }
    }

private:
    NodeWPtr _node;
    std::string _points0, _lines0, _points1, _lines1;
    bool _first;
};

} // namespace

std::vector<SolvTrack::SurveyPoint>
Solv3DCameraTracker::surveyPoints() const
{
    std::vector<SolvTrack::SurveyPoint> r;
    std::istringstream in( _svPoints.lock()->getValue() );
    in.imbue( std::locale::classic() );
    std::string line;
    while ( std::getline(in, line) ) {
        for (char& c : line) {
            if ( (c == ',') || (c == ';') || (c == '\t') ) {
                c = ' ';
            }
        }
        std::istringstream l(line);
        l.imbue( std::locale::classic() );
        SolvTrack::SurveyPoint p;
        if ( !(l >> p.track >> p.X >> p.Y >> p.Z) || !std::isfinite(p.X + p.Y + p.Z) ) {
            continue;
        }
        double tol = 0;
        if ( (l >> tol) && std::isfinite(tol) ) {
            p.tolerance = std::max(0., tol);
        }
        // the last line of a track counts
        r.erase( std::remove_if( r.begin(), r.end(), [&p](const SolvTrack::SurveyPoint& o) { return o.track == p.track; } ), r.end() );
        r.push_back(p);
    }

    return r;
}

void
Solv3DCameraTracker::writeSurveyPoints(const std::vector<SolvTrack::SurveyPoint>& pts)
{
    std::ostringstream o;
    o.imbue( std::locale::classic() );
    o.precision(10);
    for (const SolvTrack::SurveyPoint& p : pts) {
        o << p.track << " " << p.X << " " << p.Y << " " << p.Z;
        if (p.tolerance > 0) {
            o << " " << p.tolerance;
        }
        o << "\n";
    }
    const std::string before = _svPoints.lock()->getValue(), after = o.str();
    if (before == after) {
        return;
    }
    _svPoints.lock()->setValue(after);
    const std::string lines = _svLinesData.lock()->getValue();
    pushUndoCommand( new SurveyUndo(getNode(), before, lines, after, lines, "survey points") );
    redrawOverlayInteract();
}

// ---------------------------------------------------------------------------- undo of track edits

std::vector<Solv3DCameraTracker::TrackState>
Solv3DCameraTracker::trackStates(const std::set<int>& ids) const
{
    std::vector<TrackState> r;
    for (int id : ids) {
        TrackState s;
        s.id = id;
        for (const Track& t : _set.tracks) {
            if (t.id == id) {
                s.track = std::make_shared<Track>(t);
                break;
            }
        }
        r.push_back(s);
    }

    return r;
}

// the tracks have changed already: remembers how they were and how they are now
void
Solv3DCameraTracker::pushTracksUndo(const std::vector<TrackState>& before, const std::string& what)
{
    if ( before.empty() ) {
        return;
    }
    std::set<int> ids;
    for (const TrackState& s : before) {
        ids.insert(s.id);
    }
    std::vector<TrackState> after;
    {
        std::lock_guard<std::mutex> g(_setLock);
        after = trackStates(ids);
    }
    pushUndoCommand( new TracksUndo(getNode(), before, after, what) );
}

void
Solv3DCameraTracker::restoreTracks(const std::vector<TrackState>& states)
{
    if (_running) {
        return; // the job works on its own copy and writes all the tracks at the end
    }
    {
        std::lock_guard<std::mutex> g(_setLock);
        std::set<int> ids;
        for (const TrackState& s : states) {
            ids.insert(s.id);
        }
        _set.tracks.erase( std::remove_if( _set.tracks.begin(), _set.tracks.end(), [&ids](const Track& t) { return ids.count(t.id) != 0; } ),
                           _set.tracks.end() );
        for (const TrackState& s : states) {
            if (s.track) {
                _set.tracks.push_back(*s.track);
                _set.nextId = std::max(_set.nextId, s.id + 1);
            }
        }
        std::sort( _set.tracks.begin(), _set.tracks.end(), [](const Track& a, const Track& b) { return a.id < b.id; } );
        if (_solve.ok) {
            SolvTrack::computeErrors(_set, &_solve);
        }
    }
    _selTrack = 0;
    _dragTrack = 0;
    _selSet.clear();
    saveData();
    if (_solve.ok) {
        saveSolve();
        writeOutputs();
    }
    setStatus("tracks restored");
    redrawOverlayInteract();
}

void
Solv3DCameraTracker::restoreSurvey(const std::string& points, const std::string& lines)
{
    _svPoints.lock()->setValue(points);
    _svLinesData.lock()->setValue(lines);
    loadSurveyLines();
    redrawOverlayInteract();
    liveLineUp();
}

// ---------------------------------------------------------------------------- survey lines

void
Solv3DCameraTracker::loadSurveyLines()
{
    _svLines.clear();
    std::istringstream in( _svLinesData.lock()->getValue() );
    in.imbue( std::locale::classic() );
    std::string row;
    while ( std::getline(in, row) ) {
        std::istringstream l(row);
        l.imbue( std::locale::classic() );
        SolvTrack::SurveyLine s;
        int matched = 0;
        if (l >> s.frame >> s.u0 >> s.v0 >> s.u1 >> s.v1 >> matched >> s.A[0] >> s.A[1] >> s.A[2] >> s.B[0] >> s.B[1] >> s.B[2]) {
            s.matched = matched != 0;
            _svLines.push_back(s);
        }
    }
    if ( _svLineSel > (int)_svLines.size() ) {
        _svLineSel = 0;
    }
}

void
Solv3DCameraTracker::saveSurveyLines()
{
    std::ostringstream o;
    o.imbue( std::locale::classic() );
    o.precision(12);
    for (const SolvTrack::SurveyLine& s : _svLines) {
        o << s.frame << " " << s.u0 << " " << s.v0 << " " << s.u1 << " " << s.v1 << " " << (s.matched ? 1 : 0);
        for (int i = 0; i < 3; ++i) {
            o << " " << s.A[i];
        }
        for (int i = 0; i < 3; ++i) {
            o << " " << s.B[i];
        }
        o << "\n";
    }
    const std::string before = _svLinesData.lock()->getValue(), after = o.str();
    if (before == after) {
        return;
    }
    _saving = true;
    _svLinesData.lock()->setValue(after);
    _saving = false;
    const std::string points = _svPoints.lock()->getValue();
    pushUndoCommand( new SurveyUndo(getNode(), points, before, points, after, "survey lines") );
}

void
Solv3DCameraTracker::deleteSurveyLines(bool all)
{
    if (all) {
        const int frame = (int)std::floor(getApp()->getTimeLine()->currentFrame() + 0.5);
        _svLines.erase( std::remove_if( _svLines.begin(), _svLines.end(), [frame](const SolvTrack::SurveyLine& l) { return l.frame == frame; } ),
                        _svLines.end() );
    } else if ( (_svLineSel > 0) && ( _svLineSel <= (int)_svLines.size() ) ) {
        _svLines.erase(_svLines.begin() + _svLineSel - 1);
    } else {
        setStatus("select a line first (draw lines on, click it)");

        return;
    }
    _svLineSel = 0;
    saveSurveyLines();
    redrawOverlayInteract();
    liveLineUp();
}

void
Solv3DCameraTracker::matchSelectedLine(const Solv3D::Vec3& a, const Solv3D::Vec3& b)
{
    if ( (_svLineSel <= 0) || ( _svLineSel > (int)_svLines.size() ) ) {
        return;
    }
    SolvTrack::SurveyLine& l = _svLines[_svLineSel - 1];
    for (int i = 0; i < 3; ++i) {
        l.A[i] = a[i];
        l.B[i] = b[i];
    }
    l.matched = true;
    std::stringstream ss;
    ss << "line " << _svLineSel << " has its edge";
    saveSurveyLines();
    setStatus( ss.str() );
    redrawOverlayInteract();
    liveLineUp();
}

// ---------------------------------------------------------------------------- survey file

void
Solv3DCameraTracker::importSurvey()
{
    std::string file = _svFile.lock()->getValue();
    getApp()->getProject()->canonicalizePath(file);
#ifdef __NATRON_WIN32__
    std::ifstream in( StrUtils::utf8_to_utf16(file).c_str() );
#else
    std::ifstream in( file.c_str() );
#endif
    if ( file.empty() || !in ) {
        setStatus("can not read the survey file");

        return;
    }
    std::map<std::string, int> names;
    {
        std::lock_guard<std::mutex> g(_setLock);
        for (const Track& t : _set.tracks) {
            names[std::to_string(t.id)] = t.id;
        }
        for (const Track& t : _set.tracks) {
            if ( !t.name.empty() ) {
                names[t.name] = t.id;   // a name counts more than a number
            }
        }
    }
    std::vector<SolvTrack::SurveyPoint> pts = surveyPoints();
    int found = 0, unknown = 0;
    std::string line, firstUnknown;
    while ( std::getline(in, line) ) {
        line = line.substr( 0, line.find('#') );
        for (char& c : line) {
            if ( (c == ',') || (c == ';') || (c == '\t') || (c == '\r') ) {
                c = ' ';
            }
        }
        std::istringstream l(line);
        l.imbue( std::locale::classic() );
        std::string name;
        SolvTrack::SurveyPoint p;
        if ( !(l >> name >> p.X >> p.Y >> p.Z) || !std::isfinite(p.X + p.Y + p.Z) ) {
            continue;
        }
        double tol = 0;
        if ( (l >> tol) && std::isfinite(tol) ) {
            p.tolerance = std::max(0., tol);
        }
        const std::map<std::string, int>::const_iterator it = names.find(name);
        if ( it == names.end() ) {
            ++unknown;
            if ( firstUnknown.empty() ) {
                firstUnknown = name;
            }
            continue;
        }
        p.track = it->second;
        pts.erase( std::remove_if( pts.begin(), pts.end(), [&p](const SolvTrack::SurveyPoint& q) { return q.track == p.track; } ), pts.end() );
        pts.push_back(p);
        ++found;
    }
    if (found) {
        writeSurveyPoints(pts);
    }
    std::stringstream ss;
    ss << found << " survey points read";
    if (unknown) {
        ss << ", " << unknown << " names have no track (the first: " << firstUnknown << ")";
    }
    setStatus( ss.str() );
    liveLineUp();
}

void
Solv3DCameraTracker::exportSurvey()
{
    std::string file = _svFile.lock()->getValue();
    getApp()->getProject()->canonicalizePath(file);
    std::ostringstream o;
    o.imbue( std::locale::classic() );
    o.precision(10);
    o << "# track x y z tolerance (scene units, Y up)\n";
    std::set<int> known;
    int n = 0;
    {
        std::lock_guard<std::mutex> g(_setLock);
        std::map<int, std::string> names;
        for (const Track& t : _set.tracks) {
            // names with spaces can not be read back: the number then
            const bool plain = !t.name.empty() && t.name.find_first_of(" \t,;#") == std::string::npos;
            names[t.id] = plain ? t.name : std::to_string(t.id);
        }
        for (const SolvTrack::SurveyPoint& p : surveyPoints() ) {
            if ( names.count(p.track) ) {
                o << names[p.track] << " " << p.X << " " << p.Y << " " << p.Z << " " << p.tolerance << "\n";
                known.insert(p.track);
                ++n;
            }
        }
        Solv3D::Mat4 R;
        Solv3D::Vec3 T;
        double sc = 1;
        sceneTransform(&R, &sc, &T);
        // solved tracks: their error in pixels at the first camera as tolerance
        for (const Track& t : _set.tracks) {
            if ( !_solve.ok || !t.solved || known.count(t.id) || _solve.cams.empty() ) {
                continue;
            }
            double h[3];
            SolvTrack::hostPoint(t.X, t.Y, t.Z, h);
            const Solv3D::Vec3 p = R.vector( Solv3D::Vec3(h[0], h[1], h[2]) * sc ) + T;
            const SolvTrack::SolvedCamera& c = _solve.cams.begin()->second;
            const double dist = std::sqrt( (t.X - c.C[0]) * (t.X - c.C[0]) + (t.Y - c.C[1]) * (t.Y - c.C[1]) + (t.Z - c.C[2]) * (t.Z - c.C[2]) ) * sc;
            o << names[t.id] << " " << p.x << " " << p.y << " " << p.z << " " << std::max(0.5, t.rmsError) * dist / std::max(1., c.f) << "\n";
            ++n;
        }
    }
    if (n == 0) {
        setStatus("nothing to export: no survey points and no solved tracks");

        return;
    }
#ifdef __NATRON_WIN32__
    std::ofstream out( StrUtils::utf8_to_utf16(file).c_str() );
#else
    std::ofstream out( file.c_str() );
#endif
    out << o.str();
    out.close();
    std::stringstream ss;
    if ( file.empty() || !out ) {
        ss << "can not write the survey file";
    } else {
        ss << n << " points written";
    }
    setStatus( ss.str() );
}

void
Solv3DCameraTracker::setSurveyFromFields(bool remove)
{
    std::set<int> sel = _selSet;
    if (_selTrack) {
        sel.insert(_selTrack);
    }
    if ( sel.empty() || ( !remove && (sel.size() > 1) ) ) {
        setStatus(remove ? "select the tracks first" : "select one track first");

        return;
    }
    std::vector<SolvTrack::SurveyPoint> pts = surveyPoints();
    pts.erase( std::remove_if( pts.begin(), pts.end(), [&sel](const SolvTrack::SurveyPoint& o) { return sel.count(o.track) != 0; } ), pts.end() );
    if (!remove) {
        SolvTrack::SurveyPoint p;
        p.track = *sel.begin();
        KnobDoublePtr k = _svPosition.lock();
        p.X = k->getValue(0);
        p.Y = k->getValue(1);
        p.Z = k->getValue(2);
        p.tolerance = std::max( 0., _svTolerance.lock()->getValue() );
        pts.push_back(p);
    }
    writeSurveyPoints(pts);
    std::stringstream ss;
    ss << pts.size() << " survey points";
    setStatus( ss.str() );
    liveLineUp();
}

// ---------------------------------------------------------------------------- survey on a model

bool
Solv3DCameraTracker::surveyScene(double time, Solv3D::Scene* scene)
{
    return getInput(2) && inputScene(this, 2, time, scene);
}

std::shared_ptr<Solv3D::SurveyGeo>
Solv3DCameraTracker::surveyGeo(double time)
{
    EffectInstancePtr in = getInput(2);
    if (!in) {
        _geo.reset();

        return _geo;
    }
    const U64 hash = in->getHash() ^ (U64)(uintptr_t)in.get();
    if ( _geo && (hash == _geoHash) && (time == _geoTime) ) {
        return _geo;
    }
    Solv3D::Scene scene;
    if ( !inputScene(this, 2, time, &scene) ) {
        _geo.reset();

        return _geo;
    }
    _geoHash = hash;
    _geoTime = time;
    if ( !_geo || !_geo->same(scene) ) {
        _geo = std::make_shared<Solv3D::SurveyGeo>();
        _geo->build( scene, (int)std::max( 1u, std::thread::hardware_concurrency() ) );
    }

    return _geo;
}

std::vector<Solv3DCameraTracker::SurveyMark>
Solv3DCameraTracker::surveyMarks() const
{
    std::vector<SurveyMark> r;
    for (const SolvTrack::SurveyPoint& p : surveyPoints() ) {
        SurveyMark m;
        m.track = p.track;
        m.pos = Solv3D::Vec3(p.X, p.Y, p.Z);
        m.selected = (p.track == _selTrack) || _selSet.count(p.track);
        r.push_back(m);
    }

    return r;
}

int
Solv3DCameraTracker::surveyTrack() const
{
    std::set<int> sel = _selSet;
    if (_selTrack) {
        sel.insert(_selTrack);
    }

    return sel.size() == 1 ? *sel.begin() : 0;
}

Solv3D::SurveyGeo::Snap
Solv3DCameraTracker::surveySnap() const
{
    return (Solv3D::SurveyGeo::Snap)std::max( 0, std::min( 3, _svSnap.lock()->getValue() ) );
}

U64
Solv3DCameraTracker::surveyState() const
{
    U64 h = 1469598103934665603ULL;
    const auto mix = [&h](U64 v) { h = (h ^ v) * 1099511628211ULL; };
    const auto mixD = [&mix](double d) {
        U64 v;
        std::memcpy(&v, &d, 8);
        mix(v);
    };
    for (char c : _svPoints.lock()->getValue() ) {
        mix( (unsigned char)c );
    }
    mix( (U64)_selTrack );
    for (int i : _selSet) {
        mix( (U64)i );
    }
    mix( (U64)_svSnap.lock()->getValue() );
    mix( (U64)_svLineSel );
    for (const SolvTrack::SurveyLine& l : _svLines) {
        mix(l.matched);
        for (int i = 0; i < 3; ++i) {
            mixD(l.A[i]);
            mixD(l.B[i]);
        }
    }
    mix( _solve.cams.size() );
    mixD(_solve.rms);
    mixD(_solve.k1);
    mixD(_solve.k2);
    if ( !_solve.cams.empty() ) {
        const SolvTrack::SolvedCamera& c = _solve.cams.begin()->second;
        for (int i = 0; i < 3; ++i) {
            mixD(c.C[i]);
            mixD(c.aa[i]);
        }
        mixD(c.f);
    }
    for (int i = 0; i < 3; ++i) {
        mixD( _scTranslate.lock()->getValue(i) );
        mixD( _scRotate.lock()->getValue(i) );
    }
    mixD( _sceneScale.lock()->getValue() );
    mixD( _filmBack.lock()->getValue() );

    return h;
}

void
Solv3DCameraTracker::placeSelectedTrack(const Solv3D::Vec3& p)
{
    if ( !surveyTrack() ) {
        setStatus("select one track first");

        return;
    }
    KnobDoublePtr k = _svPosition.lock();
    beginChanges();
    for (int d = 0; d < 3; ++d) {
        k->setValue(p[d], ViewSpec::all(), d);
    }
    endChanges();
    setSurveyFromFields(false);
}

bool
Solv3DCameraTracker::cameraFrame(int* frame) const
{
    if ( !_solve.ok || _solve.cams.empty() ) {
        return false;
    }
    if ( _solve.cams.count(*frame) ) {
        return true;
    }
    if (_solve.cams.size() == 1) {
        *frame = _solve.cams.begin()->first;

        return true;
    }

    return false;
}

bool
Solv3DCameraTracker::solvedCamera(double time, Solv3D::Mat4* world, Solv3D::Camera* cam) const
{
    int frame = (int)std::floor(time + 0.5);
    if ( !cameraFrame(&frame) ) {
        return false;
    }
    const SolvTrack::SolvedCamera& c = _solve.cams.find(frame)->second;
    Solv3D::Mat4 R;
    Solv3D::Vec3 T;
    double sc = 1, pos[3], rot[3];
    sceneTransform(&R, &sc, &T);
    SolvTrack::hostCamera(c, pos, rot);
    *world = Solv3D::Mat4::translate( R.vector( Solv3D::Vec3(pos[0], pos[1], pos[2]) * sc ) + T ) * R *
             Solv3D::Mat4::rotateXYZ( Solv3D::Vec3(rot[0], rot[1], rot[2]) );
    const double fb = std::max( 0.01, _filmBack.lock()->getValue() );
    cam->horizontalAperture = fb;
    cam->verticalAperture = fb * std::max(1, _solve.height) / std::max(1, _solve.width);
    cam->focalLength = c.f * fb / std::max(1, _solve.width);

    return true;
}

Solv3D::SurveyGeo::View
Solv3DCameraTracker::cameraView(int frame) const
{
    Solv3D::Mat4 R;
    Solv3D::Vec3 T;
    double sc = 1;
    sceneTransform(&R, &sc, &T);
    const Solv3D::Mat4 back = R.transposed();
    Solv3D::SurveyGeo::View v;
    v.screen = [this, back, T, sc, frame](const Solv3D::Vec3& p, double* x, double* y) {
        const Solv3D::Vec3 q = back.vector(p - T) * (1. / sc);  // scene -> solve, then its axes (y down)

        return SolvTrack::projectPointAt(_solve, frame, q.x, -q.y, -q.z, x, y);
    };
    double pos[3], rot[3];
    SolvTrack::hostCamera(_solve.cams.find(frame)->second, pos, rot);
    v.eye = R.vector( Solv3D::Vec3(pos[0], pos[1], pos[2]) * sc ) + T;

    return v;
}

void
Solv3DCameraTracker::projectOntoModel(bool all)
{
    if (_running) {
        return;
    }
    const double time = getApp()->getTimeLine()->currentFrame();
    const int now = (int)std::floor(time + 0.5);
    int frame = now;
    if ( !cameraFrame(&frame) || (frame != now) ) {
        setStatus("no camera on this frame: line it up (4+ survey points) or solve the shot first");

        return;
    }
    const std::shared_ptr<Solv3D::SurveyGeo> geo = surveyGeo(time);
    if ( !geo || geo->points().empty() ) {
        setStatus("connect a model to the geo input first");

        return;
    }
    std::set<int> sel = _selSet;
    if (_selTrack) {
        sel.insert(_selTrack);
    }
    if ( !all && sel.empty() ) {
        setStatus("select the tracks first (Shift+click adds)");

        return;
    }
    std::vector<SolvTrack::SurveyPoint> pts = surveyPoints();
    std::set<int> known;
    for (const SolvTrack::SurveyPoint& p : pts) {
        known.insert(p.track);
    }
    Solv3D::Mat4 R;
    Solv3D::Vec3 T;
    double sc = 1;
    sceneTransform(&R, &sc, &T);
    Solv3D::SurveyGeo::View view = cameraView(frame);
    const Solv3D::SurveyGeo::Snap mode = surveySnap();
    if ( (mode == Solv3D::SurveyGeo::eSnapVertex) || (mode == Solv3D::SurveyGeo::eSnapEdge) ) {
        geo->setView(&view);
    }
    const double wanted = std::max( 0., _svTolerance.lock()->getValue() );
    const double radius = std::max(8., _solve.width / 150.);
    const double f = std::max(1., _solve.cams.find(frame)->second.f);
    int made = 0, missed = 0, away = 0;
    {
        std::lock_guard<std::mutex> g(_setLock);
        for (const Track& t : _set.tracks) {
            const Marker* m = t.at(frame);
            if ( !t.enabled || !m || ( all ? known.count(t.id) != 0 : !sel.count(t.id) ) ) {
                continue;
            }
            double o[3], d[3];
            Solv3D::SurveyGeo::Hit hit;
            if ( !SolvTrack::cameraRay(_solve, frame, m->x, m->y, o, d) ) {
                ++missed;
                continue;
            }
            const Solv3D::Vec3 from = R.vector( Solv3D::Vec3(o[0], o[1], o[2]) * sc ) + T;
            const Solv3D::Vec3 dir = Solv3D::normalize( R.vector( Solv3D::Vec3(d[0], d[1], d[2]) ) );
            if ( !geo->snap(mode, view, from, dir, m->x, m->y, radius, &hit) ) {
                ++missed;
                continue;
            }
            const Solv3D::Vec3 to = hit.pos - from;
            const double dist = std::sqrt( Solv3D::dot(to, to) );
            if (all && t.solved && (_solve.cams.size() > 1) ) {
                // the solve saw it from several sides: is it on the model at all ?
                double h[3];
                SolvTrack::hostPoint(t.X, t.Y, t.Z, h);
                const Solv3D::Vec3 q = R.vector( Solv3D::Vec3(h[0], h[1], h[2]) * sc ) + T - hit.pos;
                if (std::sqrt( Solv3D::dot(q, q) ) > 0.05 * dist) {
                    ++away;
                    continue;
                }
            }
            SolvTrack::SurveyPoint p;
            p.track = t.id;
            p.X = hit.pos.x;
            p.Y = hit.pos.y;
            p.Z = hit.pos.z;
            p.tolerance = wanted;
            if ( (wanted <= 0) && ( (mode == Solv3D::SurveyGeo::eSnapEdge) || (mode == Solv3D::SurveyGeo::eSnapFace) ) ) {
                // only as good as the camera: 2 pixels there, more on faces seen from the side
                const double side = mode == Solv3D::SurveyGeo::eSnapFace ? std::fabs( Solv3D::dot(hit.normal, dir) ) : 1.;
                p.tolerance = 2. * dist / f / std::max(0.1, side);
            }
            if ( known.count(t.id) ) {
                pts.erase( std::remove_if( pts.begin(), pts.end(), [&p](const SolvTrack::SurveyPoint& q) { return q.track == p.track; } ), pts.end() );
            }
            pts.push_back(p);
            ++made;
        }
    }
    if (made) {
        writeSurveyPoints(pts);
    }
    std::stringstream ss;
    ss << made << " tracks projected";
    if (missed) {
        ss << ", " << missed << " found nothing to snap to";
    }
    if (away) {
        ss << ", " << away << " left out (not on the model)";
    }
    setStatus( ss.str() );
}

void
Solv3DCameraTracker::liveLineUp()
{
    if ( !_svLive.lock()->getValue() || ( _solve.ok && (_solve.cams.size() > 1) ) ) {
        return;
    }
    if (_running) {
        _liveAgain = true;

        return;
    }
    const int frame = (int)std::floor(getApp()->getTimeLine()->currentFrame() + 0.5);
    std::set<int> known;
    for (const SolvTrack::SurveyPoint& p : surveyPoints() ) {
        known.insert(p.track);
    }
    int here = 0;
    {
        std::lock_guard<std::mutex> g(_setLock);
        for (const Track& t : _set.tracks) {
            here += t.enabled && t.at(frame) && known.count(t.id);
        }
    }
    for (const SolvTrack::SurveyLine& l : _svLines) {
        here += l.matched && (l.frame == frame);
    }
    const int need = _focalMode.lock()->getValue() >= 2 ? 4 : 6;    // approximate / known, or unknown focal
    if (here < need) {
        std::stringstream ss;
        ss << here << " survey points and lines on this frame: " << need - here << " more to line up";
        setStatus( ss.str() );

        return;
    }
    startJob(eJobLineUp);
}

void
Solv3DCameraTracker::drawModel(int now)
{
    const int mode = _svModel.lock()->getValue();
    int frame = now;
    if ( (mode == 0) || !getInput(2) || !cameraFrame(&frame) ) {
        return;
    }
    const std::shared_ptr<Solv3D::SurveyGeo> geo = surveyGeo(now);
    if ( !geo || (geo->edgeCount() == 0) ) {
        return;
    }
    U64 key = surveyState();
    const U64 more[4] = { (U64)(uintptr_t)geo.get(), _geoHash, (U64)frame, (U64)mode };
    for (U64 v : more) {
        key = (key ^ v) * 1099511628211ULL;
    }
    if (key != _wireKey) {
        _wireKey = key;
        Solv3D::SurveyGeo::View v = cameraView(frame);
        geo->setView(&v);
        geo->wireframe(v, mode == 2, 30000, &_wire);
    }
    GLProtectAttrib a(GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_LINE_SMOOTH);
    glLineWidth(1.f);
    glColor4f(0.35f, 0.9f, 0.95f, 0.7f);
    glBegin(GL_LINES);
    for (size_t i = 0; i + 1 < _wire.size(); i += 2) {
        double x, y;
        toCanon(_wire[i], _wire[i + 1], &x, &y);
        glVertex2d(x, y);
    }
    glEnd();
}

void
Solv3DCameraTracker::showSurveyOf(int track)
{
    for (const SolvTrack::SurveyPoint& p : surveyPoints() ) {
        if (p.track == track) {
            KnobDoublePtr k = _svPosition.lock();
            beginChanges();
            k->setValue(p.X, ViewSpec::all(), 0);
            k->setValue(p.Y, ViewSpec::all(), 1);
            k->setValue(p.Z, ViewSpec::all(), 2);
            _svTolerance.lock()->setValue(p.tolerance);
            endChanges();
        }
    }
}

void
Solv3DCameraTracker::resetScene()
{
    beginChanges();
    for (int d = 0; d < 3; ++d) {
        _scTranslate.lock()->setValue(0., ViewSpec::all(), d);
        _scRotate.lock()->setValue(0., ViewSpec::all(), d);
    }
    _sceneScale.lock()->setValue(1.);
    endChanges();
    writeOutputs();
}

void
Solv3DCameraTracker::sceneFromSelection(int action)
{
    if (!_solve.ok) {
        setStatus("solve first");

        return;
    }
    std::vector<Solv3D::Vec3> P;
    selectedSolved(&P);
    const int need[4] = { 3, 1, 1, 2 };
    if ( (int)P.size() < need[action] ) {
        const char* msg[4] = { "select 3 or more solved tracks on the floor (Shift+click)", "select 1 or more solved tracks",
                               "select 1 solved track", "select 2 solved tracks" };
        setStatus(msg[action]);

        return;
    }
    Solv3D::Mat4 R = sceneRotation();
    double s = std::max( 1e-9, _sceneScale.lock()->getValue() );
    Solv3D::Vec3 T( _scTranslate.lock()->getValue(0), _scTranslate.lock()->getValue(1), _scTranslate.lock()->getValue(2) );
    Solv3D::Vec3 c;
    for (const Solv3D::Vec3& p : P) {
        c = c + p;
    }
    c = c * (1.0 / P.size());
    std::string done;
    if (action == 0) {
        // plane through the points (smallest axis of their spread), camera above it
        Eigen::Matrix3d cov = Eigen::Matrix3d::Zero();
        for (const Solv3D::Vec3& p : P) {
            Eigen::Vector3d d(p.x - c.x, p.y - c.y, p.z - c.z);
            cov += d * d.transpose();
        }
        Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> es(cov);
        Eigen::Vector3d n = es.eigenvectors().col(0).normalized();
        double cp[3] = { 0, 0, 0 }, rr[3];
        if ( !_solve.cams.empty() ) {
            SolvTrack::hostCamera(_solve.cams.begin()->second, cp, rr);
        }
        if ( n.dot( Eigen::Vector3d(cp[0] - c.x, cp[1] - c.y, cp[2] - c.z) ) < 0 ) {
            n = -n;
        }
        Eigen::Quaterniond q = Eigen::Quaterniond::FromTwoVectors( n, Eigen::Vector3d(0, 1, 0) );
        Eigen::Matrix3d Rm = q.toRotationMatrix();
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                R.m[i][j] = Rm(i, j);
            }
        }
        T = R.vector(c * s) * -1.0;
        done = "ground plane set";
    } else if (action == 1) {
        T = R.vector(c * s) * -1.0;
        done = "origin set";
    } else if (action == 2) {
        const Solv3D::Vec3 q = R.vector(P[0] * s) + T;
        const double ang = std::atan2(q.z, q.x) * 180. / 3.14159265358979323846;
        const Solv3D::Mat4 Ry = Solv3D::Mat4::rotateXYZ( Solv3D::Vec3(0, ang, 0) );
        R = Ry * R;
        T = Ry.vector(T);
        done = "X axis set";
    } else {
        const double d = std::sqrt( Solv3D::dot(P[0] - P[1], P[0] - P[1]) );
        if (d < 1e-12) {
            setStatus("the 2 tracks are at the same place");

            return;
        }
        const double sNew = _scDistance.lock()->getValue() / d;
        T = T * (sNew / s);
        s = sNew;
        done = "scale set";
    }
    beginChanges();
    setSceneRotation(R);
    for (int d = 0; d < 3; ++d) {
        _scTranslate.lock()->setValue(T[d], ViewSpec::all(), d);
    }
    _sceneScale.lock()->setValue(s);
    endChanges();
    writeOutputs();
    setStatus(done);
}

// ---------------------------------------------------------------------------- lens

NodePtr
Solv3DCameraTracker::exportLens(bool undistort)
{
    NodePtr thisNode = getNode();
    AppInstancePtr app = getApp();
    if (!thisNode || !app) {
        return NodePtr();
    }
    CreateNodeArgs args( "net.sf.openfx.LensDistortion", thisNode->getGroup() );
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    NodePtr ld = app->createNode(args);
    if (!ld) {
        setStatus("could not create a LensDistortion node");

        return NodePtr();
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

    return ld;
}

void
Solv3DCameraTracker::sceneTransform(Solv3D::Mat4* R, double* scale, Solv3D::Vec3* T) const
{
    *R = sceneRotation();
    *scale = std::max( 1e-9, _sceneScale.lock()->getValue() );
    *T = Solv3D::Vec3( _scTranslate.lock()->getValue(0), _scTranslate.lock()->getValue(1), _scTranslate.lock()->getValue(2) );
}

void
Solv3DCameraTracker::createCardFromSelection()
{
    if (!_solve.ok) {
        setStatus("solve first");

        return;
    }
    std::vector<Solv3D::Vec3> raw;
    selectedSolved(&raw);
    if (raw.size() < 3) {
        setStatus("select 3 or more solved tracks on the surface (Shift+click)");

        return;
    }
    Solv3D::Mat4 Rs;
    double sc;
    Solv3D::Vec3 Ts;
    sceneTransform(&Rs, &sc, &Ts);
    std::vector<Eigen::Vector3d> P;
    Eigen::Vector3d c = Eigen::Vector3d::Zero();
    for (const Solv3D::Vec3& p : raw) {
        const Solv3D::Vec3 q = Rs.vector(p * sc) + Ts;
        P.push_back( Eigen::Vector3d(q.x, q.y, q.z) );
        c += P.back();
    }
    c /= (double)P.size();
    Eigen::Matrix3d cov = Eigen::Matrix3d::Zero();
    for (const Eigen::Vector3d& p : P) {
        cov += (p - c) * (p - c).transpose();
    }
    Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> es(cov);
    Eigen::Vector3d n = es.eigenvectors().col(0).normalized();
    Eigen::Vector3d ax = es.eigenvectors().col(2).normalized();
    // the card faces the camera (first solved frame)
    const Solv3D::Vec3 camPos( _oTranslate.lock()->getValueAtTime( _solve.cams.begin()->first, 0 ),
                               _oTranslate.lock()->getValueAtTime( _solve.cams.begin()->first, 1 ),
                               _oTranslate.lock()->getValueAtTime( _solve.cams.begin()->first, 2 ) );
    if ( n.dot( Eigen::Vector3d(camPos.x, camPos.y, camPos.z) - c ) < 0 ) {
        n = -n;
    }
    ax = (ax - n * n.dot(ax)).normalized();
    if (ax.x() < 0) {
        ax = -ax;   // keep the card's x roughly along +X
    }
    const Eigen::Vector3d ay = n.cross(ax);
    double w = 0, h = 0;
    for (const Eigen::Vector3d& p : P) {
        w = std::max( w, std::fabs( (p - c).dot(ax) ) );
        h = std::max( h, std::fabs( (p - c).dot(ay) ) );
    }
    w = std::max(1.0, w * 2.4);   // a margin around the tracks
    h = std::max(1.0, h * 2.4);
    Solv3D::Mat4 M;
    for (int i = 0; i < 3; ++i) {
        M.m[i][0] = ax[i];
        M.m[i][1] = ay[i];
        M.m[i][2] = n[i];
    }
    const Solv3D::Vec3 rot = Solv3D::matrixEuler(M, 0, Solv3D::Vec3() );
    NodePtr thisNode = getNode();
    CreateNodeArgs args( PLUGINID_SOLV3D_CARD, thisNode->getGroup() );
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    NodePtr card = getApp()->createNode(args);
    if (!card) {
        return;
    }
    double pos[2], size[2];
    thisNode->getPosition(&pos[0], &pos[1]);
    thisNode->getSize(&size[0], &size[1]);
    card->setPosition(pos[0] + size[0] * 4., pos[1] + size[1] * 1.5);
    KnobChoicePtr rord = std::dynamic_pointer_cast<KnobChoice>( card->getKnobByName("rot_order") );
    if (rord) {
        rord->setValue(0);
    }
    KnobChoicePtr xord = std::dynamic_pointer_cast<KnobChoice>( card->getKnobByName("xform_order") );
    if (xord) {
        xord->setValue(0);
    }
    KnobBoolPtr asp = std::dynamic_pointer_cast<KnobBool>( card->getKnobByName("image_aspect") );
    if (asp) {
        asp->setValue(false);
    }
    KnobDoublePtr kt = std::dynamic_pointer_cast<KnobDouble>( card->getKnobByName("translate") );
    KnobDoublePtr kr = std::dynamic_pointer_cast<KnobDouble>( card->getKnobByName("rotate") );
    KnobDoublePtr ks = std::dynamic_pointer_cast<KnobDouble>( card->getKnobByName("scaling") );
    for (int d = 0; d < 3; ++d) {
        if (kt) {
            kt->setValue(c[d], ViewSpec::all(), d);
        }
        if (kr) {
            kr->setValue(rot[d], ViewSpec::all(), d);
        }
    }
    if (ks) {
        ks->setValue(w, ViewSpec::all(), 0);
        ks->setValue(h, ViewSpec::all(), 1);
        ks->setValue(1., ViewSpec::all(), 2);
    }
    setStatus("card created on the selected tracks");
}

void
Solv3DCameraTracker::exportColmap()
{
    std::string folder = _colmapFolder.lock()->getValue();
    if ( folder.empty() ) {
        setStatus("set the COLMAP folder first");

        return;
    }
    Solv3D::Mat4 Rs;
    double sc;
    Solv3D::Vec3 Ts;
    sceneTransform(&Rs, &sc, &Ts);
    double R9[9], T3[3] = { Ts.x, Ts.y, Ts.z };
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            R9[i * 3 + j] = Rs.m[i][j];
        }
    }
    std::string msg;
    {
        std::lock_guard<std::mutex> g(_setLock);
        SolvTrack::writeColmap(folder, _set, _solve, R9, sc, T3, _colmapNames.lock()->getValue(), &msg);
    }
    setStatus(msg);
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
    } else if ( k == _retrackBtn.lock().get() ) {
        startJob(eJobRetrack);
    } else if ( k == _trackPreset.lock().get() ) {
        if (reason == eValueChangedReasonUserEdited || reason == eValueChangedReasonNatronGuiEdited) {
            applyTrackPreset( _trackPreset.lock()->getValue() );
        }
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
    } else if ( k == _btnGround.lock().get() ) {
        sceneFromSelection(0);
    } else if ( k == _btnOrigin.lock().get() ) {
        sceneFromSelection(1);
    } else if ( k == _btnXAxis.lock().get() ) {
        sceneFromSelection(2);
    } else if ( k == _btnScale.lock().get() ) {
        sceneFromSelection(3);
    } else if ( k == _btnCard.lock().get() ) {
        createCardFromSelection();
    } else if ( k == _colmapBtn.lock().get() ) {
        exportColmap();
    } else if ( k == _btnSvSet.lock().get() ) {
        setSurveyFromFields(false);
    } else if ( k == _btnSvRemove.lock().get() ) {
        setSurveyFromFields(true);
    } else if ( k == _btnSvSolve.lock().get() ) {
        startJob(eJobSurvey);
    } else if ( k == _btnSvLineUp.lock().get() ) {
        startJob(eJobLineUp);
    } else if ( k == _btnSvLineDelete.lock().get() ) {
        deleteSurveyLines(false);
    } else if ( k == _btnSvLineClear.lock().get() ) {
        deleteSurveyLines(true);
    } else if ( k == _btnSvImport.lock().get() ) {
        importSurvey();
    } else if ( k == _btnSvExport.lock().get() ) {
        exportSurvey();
    } else if ( k == _svDrawLines.lock().get() ) {
        if ( !_svDrawLines.lock()->getValue() ) {
            _svLineSel = 0;
        }
        redrawOverlayInteract();
    } else if ( k == _svLinesData.lock().get() ) {
        if (!_saving) {
            loadSurveyLines();
            redrawOverlayInteract();
        }
    } else if ( k == _svName.lock().get() ) {
        if ( ( (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited) ) && !_running ) {
            const int id = surveyTrack();
            std::vector<TrackState> before;
            {
                std::lock_guard<std::mutex> g(_setLock);
                for (Track& t : _set.tracks) {
                    if (t.id == id) {
                        before = trackStates( std::set<int>{ id } );
                        t.name = _svName.lock()->getValue();
                    }
                }
            }
            if ( before.empty() ) {
                setStatus("select one track first");
            } else {
                saveData();
                pushTracksUndo(before, "track name");
            }
        }
    } else if ( k == _btnSvProject.lock().get() ) {
        projectOntoModel(false);
    } else if ( k == _btnSvProjectAll.lock().get() ) {
        projectOntoModel(true);
    } else if ( k == _svLive.lock().get() ) {
        liveLineUp();
    } else if ( k == _svModel.lock().get() ) {
        redrawOverlayInteract();
    } else if ( k == _svPoints.lock().get() ) {
        redrawOverlayInteract();
        if ( (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited) ) {
            liveLineUp();
        }
    } else if ( k == _btnResetScene.lock().get() ) {
        resetScene();
    } else if ( ( (k == _scTranslate.lock().get()) || (k == _scRotate.lock().get()) ) && (reason != eValueChangedReasonTimeChanged) ) {
        if (_solve.ok) {
            writeOutputs();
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
    drawModel( (int)std::floor(time + 0.5) );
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
    std::set<int> known;
    for (const SolvTrack::SurveyPoint& p : surveyPoints() ) {
        known.insert(p.track);
    }
    if ( !_svLines.empty() || _box ) {
        GLProtectAttrib sa(GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_LINE_SMOOTH);
        for (size_t i = 0; i < _svLines.size(); ++i) {
            // survey lines: yellow selected, green with their edge, red without
            const SolvTrack::SurveyLine& l = _svLines[i];
            if (l.frame != frame) {
                continue;
            }
            if ( (int)i + 1 == _svLineSel ) {
                glColor4f(1.f, 0.82f, 0.34f, 1.f);
            } else if (l.matched) {
                glColor4f(0.35f, 0.9f, 0.45f, 0.95f);
            } else {
                glColor4f(0.95f, 0.35f, 0.3f, 0.95f);
            }
            glLineWidth(2.f);
            double x0, y0, x1, y1;
            toCanon(l.u0, l.v0, &x0, &y0);
            toCanon(l.u1, l.v1, &x1, &y1);
            glBegin(GL_LINES);
            glVertex2d(x0, y0);
            glVertex2d(x1, y1);
            glEnd();
        }
        if (_box) {
            glLineWidth(1.f);
            glColor4f(1.f, 0.82f, 0.34f, 0.9f);
            glBegin(GL_LINE_LOOP);
            glVertex2d(_boxX0, _boxY0);
            glVertex2d(_boxX1, _boxY0);
            glVertex2d(_boxX1, _boxY1);
            glVertex2d(_boxX0, _boxY1);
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
        const bool sel = (t.id == _selTrack) || _selSet.count(t.id);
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
        if ( known.count(t.id) ) {
            // survey point: a diamond
            const double q = 2.2 * s;
            glBegin(GL_LINE_LOOP);
            glVertex2d(x - q, y);
            glVertex2d(x, y + q);
            glVertex2d(x + q, y);
            glVertex2d(x, y - q);
            glEnd();
        }
        if (cam && showSolved && t.solved) {
            double u, v;
            if ( SolvTrack::projectPointAt(_solve, frame, t.X, t.Y, t.Z, &u, &v) ) {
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
    if ( _svDrawLines.lock()->getValue() && !_ctrl && !_alt ) {
        // a click on a line selects it, a drag draws a new one
        double x, y;
        fromCanon(pos.x(), pos.y(), &x, &y);
        int hit = 0;
        double nearest = 8. * psx;
        for (size_t i = 0; i < _svLines.size(); ++i) {
            const SolvTrack::SurveyLine& l = _svLines[i];
            if (l.frame != frame) {
                continue;
            }
            const double ex = l.u1 - l.u0, ey = l.v1 - l.v0, n = ex * ex + ey * ey;
            const double u = n > 0 ? std::max( 0., std::min( 1., ( (x - l.u0) * ex + (y - l.v0) * ey ) / n ) ) : 0.;
            const double d = std::hypot(l.u0 + u * ex - x, l.v0 + u * ey - y);
            if (d < nearest) {
                nearest = d;
                hit = (int)i + 1;
            }
        }
        if (!hit) {
            RectD rod;
            plateRect(&rod);
            const RectI roi = rod.toPixelEnclosing(0, 1.);
            std::lock_guard<std::mutex> g(_setLock);
            if (_set.width == 0) {
                _set.width = roi.width();
                _set.height = roi.height();
                _set.originX = roi.x1;
                _set.originY = roi.y2;
                fromCanon(pos.x(), pos.y(), &x, &y);
            }
            SolvTrack::SurveyLine l;
            l.frame = frame;
            l.u0 = l.u1 = x;
            l.v0 = l.v1 = y;
            _svLines.push_back(l);
            hit = (int)_svLines.size();
            _svLineDrag = true;
        }
        _svLineSel = hit;
        std::stringstream ss;
        ss << "line " << hit << ( _svLines[hit - 1].matched ? " (has its edge)" : ": click its edge on the model in the 3D view" );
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
        if (_shift) {
            // Shift: add / remove from the selection
            if ( _selSet.count(best) ) {
                _selSet.erase(best);
            } else {
                _selSet.insert(best);
            }
        } else {
            _selSet.clear();
            _selSet.insert(best);
        }
        _selTrack = best;
        _dragTrack = (bestUser && !_shift) ? best : 0;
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
        showSurveyOf(best);
        {
            std::string name;
            {
                std::lock_guard<std::mutex> g(_setLock);
                for (const Track& t : _set.tracks) {
                    if (t.id == best) {
                        name = t.name;
                    }
                }
                if (_dragTrack) {
                    _dragBefore = trackStates( std::set<int>{ best } );
                }
            }
            _svName.lock()->setValue(name);
        }
        redrawOverlayInteract();

        return true;
    }
    if (_ctrl && _alt) {
        addUserTrack(pos.x(), pos.y(), frame);
        redrawOverlayInteract();

        return true;
    }
    if ( !_ctrl && !_alt && (_display.lock()->getValue() != 0) ) {
        bool any;
        {
            std::lock_guard<std::mutex> g(_setLock);
            any = !_set.tracks.empty();
        }
        if (any) {
            // beside the tracks: a rectangle selects (Shift adds), a click alone selects nothing
            _box = true;
            _boxX0 = _boxX1 = pos.x();
            _boxY0 = _boxY1 = pos.y();
            if (!_shift) {
                _selTrack = 0;
                _selSet.clear();
            }
            redrawOverlayInteract();

            return true;
        }
    }

    return false;
}

void
Solv3DCameraTracker::selectInBox(bool add)
{
    const int frame = (int)std::floor(getApp()->getTimeLine()->currentFrame() + 0.5);
    const double x1 = std::min(_boxX0, _boxX1), x2 = std::max(_boxX0, _boxX1), y1 = std::min(_boxY0, _boxY1), y2 = std::max(_boxY0, _boxY1);
    if (!add) {
        _selSet.clear();
        _selTrack = 0;
    }
    int n = 0, last = 0;
    {
        std::lock_guard<std::mutex> g(_setLock);
        for (const Track& t : _set.tracks) {
            const Marker* m = t.at(frame);
            if (!t.enabled || !m) {
                continue;
            }
            double x, y;
            toCanon(m->x, m->y, &x, &y);
            if ( (x >= x1) && (x <= x2) && (y >= y1) && (y <= y2) ) {
                _selSet.insert(t.id);
                last = t.id;
                ++n;
            }
        }
    }
    if (n) {
        _selTrack = last;
        std::stringstream ss;
        ss << _selSet.size() << " tracks selected";
        setStatus( ss.str() );
    }
}

bool
Solv3DCameraTracker::onOverlayPenMotion(double time, const RenderScale &, ViewIdx, const QPointF &, const QPointF & pos, double, double)
{
    if (_box) {
        _boxX1 = pos.x();
        _boxY1 = pos.y();
        redrawOverlayInteract();

        return true;
    }
    if ( _svLineDrag && !_svLines.empty() ) {
        fromCanon(pos.x(), pos.y(), &_svLines.back().u1, &_svLines.back().v1);
        redrawOverlayInteract();

        return true;
    }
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
    if (_box) {
        _box = false;
        if ( (_boxX0 != _boxX1) || (_boxY0 != _boxY1) ) {
            selectInBox(_shift);
        }
        redrawOverlayInteract();

        return true;
    }
    if (_svLineDrag) {
        _svLineDrag = false;
        if ( !_svLines.empty() && ( std::hypot( _svLines.back().u1 - _svLines.back().u0, _svLines.back().v1 - _svLines.back().v0 ) < 4 ) ) {
            _svLines.pop_back();    // a click, not a line
            _svLineSel = 0;
        }
        saveSurveyLines();
        redrawOverlayInteract();

        return true;
    }
    if (!_dragTrack) {
        return false;
    }
    const int moved = _dragTrack;
    _dragTrack = 0;
    // a click that only selected the track changes nothing
    bool changed = false;
    {
        std::lock_guard<std::mutex> g(_setLock);
        for (const Track& t : _set.tracks) {
            if ( (t.id == moved) && (_dragBefore.size() == 1) ) {
                const std::shared_ptr<Track>& b = _dragBefore[0].track;
                changed = !b || ( b->markers.size() != t.markers.size() );
                for (std::map<int, Marker>::const_iterator i = t.markers.begin(); !changed && (i != t.markers.end()); ++i) {
                    const Marker* q = b->at(i->first);
                    changed = !q || (q->x != i->second.x) || (q->y != i->second.y);
                }
            }
        }
    }
    if (!changed) {
        _dragBefore.clear();

        return true;
    }
    saveData();
    pushTracksUndo( _dragBefore, _dragBefore[0].track ? "move track" : "add track" );
    _dragBefore.clear();
    for (const SolvTrack::SurveyPoint& p : surveyPoints() ) {
        if (p.track == moved) {
            liveLineUp();
            break;
        }
    }

    return true;
}

bool
Solv3DCameraTracker::onOverlayKeyDown(double, const RenderScale &, ViewIdx, Key key, KeyboardModifiers)
{
    if ( (key == Key_Shift_L) || (key == Key_Shift_R) ) {
        _shift = true;
    } else if ( (key == Key_Control_L) || (key == Key_Control_R) ) {
        _ctrl = true;
    } else if ( (key == Key_Alt_L) || (key == Key_Alt_R) ) {
        _alt = true;
    } else if ( ( (key == Key_Delete) || (key == Key_BackSpace) ) && (_selTrack || !_selSet.empty()) && !_running ) {
        deleteSelected();

        return true;
    }

    return false;
}

bool
Solv3DCameraTracker::onOverlayKeyUp(double, const RenderScale &, ViewIdx, Key key, KeyboardModifiers)
{
    if ( (key == Key_Shift_L) || (key == Key_Shift_R) ) {
        _shift = false;
    } else if ( (key == Key_Control_L) || (key == Key_Control_R) ) {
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
    _shift = false;

    return false;
}

// ============================================================================ PointCloud

std::string
Solv3DPointCloud::getPluginDescription() const
{
    return "The 3D points of a camera solve (made by CameraTracker > Output > create). The points follow the tracker when linked. "
           "Use it to place geometry, cards and projections where the tracked features are.";
}

void
Solv3DPointCloud::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "PointCloud");
    _prim.create(this, page, 2 /* subcomponent */);
    makeDivider(this, page, "points_divider");
    _pointSize = makeDouble(this, page, "point_size", "point size", 1, 3., 1., 10., "Size of the points in the 3D viewer (pixels).");
    _pointSize.lock()->setAnimationEnabled(false);
    KnobStringPtr pts = AppManager::createKnob<KnobString>( this, std::string("points") );
    pts->setName("points");
    pts->setSecretByDefault(true);
    pts->setAnimationEnabled(false);
    page->addKnob(pts);
    _points = pts;
    _xf.create(this, page);
    _geo.create(this, page);
    _geo.createDisplay(this);
}

void
Solv3DPointCloud::buildScene(double t, Solv3D::Scene* scene)
{
    const std::string text = _points.lock()->getValue();
    std::shared_ptr<Solv3D::Mesh> m;
    {
        std::lock_guard<std::mutex> g(_cacheLock);
        if ( !_cacheMesh || (text != _cacheText) ) {
            std::shared_ptr<Solv3D::Mesh> nm = std::make_shared<Solv3D::Mesh>();
            std::istringstream in(text);
            double x, y, z, r, gg, b;
            while (in >> x >> y >> z >> r >> gg >> b) {
                nm->points.push_back( Solv3D::Vec3(x, y, z) );
                nm->pointColors.push_back( Solv3D::Vec3(r, gg, b) );
            }
            _cacheText = text;
            _cacheMesh = nm;
        }
        m = std::make_shared<Solv3D::Mesh>(*_cacheMesh);
    }
    m->pointSize = _pointSize.lock()->getValueAtTime(t);
    const std::string pp = primPath();
    Solv3D::Prim& p = scene->define(pp, Solv3D::PrimType::Mesh);
    p.mesh = m;
    p.local = _xf.matrix(t);
    _geo.apply( scene, t, nodeName(), pp );
    _prim.apply(scene, t, pp);
}

NATRON_NAMESPACE_EXIT
