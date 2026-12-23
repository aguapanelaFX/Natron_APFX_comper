/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX camera tracker — camera solver (no host dependency; Ceres + Eigen).
//
// Pipeline (published methods, own implementation):
//  1. keyframe pair: the pair of frames with many common tracks and the most parallax
//     that a homography cannot explain (model selection idea of Torr's GRIC /
//     Thormaehlen et al. keyframe selection, ECCV 2004)
//  2. relative pose: normalised 8-point essential matrix in RANSAC (Hartley), the 4
//     decompositions checked by points in front of both cameras; linear triangulation
//  3. sequential registration: every next frame starts from its neighbour's pose and is
//     refined on the known points (robust Cauchy loss); new tracks are triangulated once
//     they are seen with enough angle
//  4. bundle adjustment (Triggs et al. 1999) with Ceres: cameras, points, focal length
//     (constant or per frame with a smoothness term), radial lens distortion k1 / k2;
//     markers far from their solved point are rejected and the solve is refined
//  5. tripod (rotation only): rotations from frame-to-frame homographies H = K R K^-1,
//     points at a fixed distance
//  Unknown focal: several focal guesses are tried on the keyframe section, the best
//  (lowest error) is used for the whole shot.
//
// Camera model: x_cam = R (X - C), x right, y down, z forward (image y down); pinhole at the plate
// centre. Lens: division model of the lens distortion node (exports 1:1):
//   undistorted = (distorted - c) / (1 + k1 r^2 + k2 r^4) + c, r = |distorted - c| in units of half the
//   largest plate side, c = distortion centre offset from the plate centre.

#ifndef SOLVFX_SOLVSOLVE_H
#define SOLVFX_SOLVSOLVE_H

#include <map>
#include <string>

#include "SolvTrack2D.h"

namespace SolvTrack {

enum FocalMode
{
    eFocalUnknownConstant = 0,
    eFocalUnknownVarying,
    eFocalApproximate,
    eFocalKnown
};

enum MotionMode
{
    eMotionFree = 0,
    eMotionTripod
};

enum LensMode
{
    eLensNone = 0,
    eLensSolve,
    eLensKnown
};

struct SolveSettings
{
    FocalMode focalMode = eFocalUnknownConstant;
    double focalPx = 0;         // known / approximate focal (pixels)
    double focalTolPx = 0;      // approximate: tolerance (pixels)
    MotionMode motion = eMotionFree;
    LensMode lens = eLensNone;
    double k1 = 0, k2 = 0;      // known lens
    double lensCx = 0, lensCy = 0; // known lens: distortion centre offset (units of half the largest side, y down)
    bool solveCenter = false;   // solve the distortion centre too
    double outlierPx = 3;       // markers further than this from their solved point are not used
    double focalSmooth = 1;     // varying focal: smoothness weight
    int minTrackLength = 4;     // shorter tracks are not used by the solver
    // rolling shutter: rows are exposed one after the other; readout = time from the first to the
    // last row as a fraction of the frame time (0 = global shutter)
    int rollingShutter = 0;     // 0 off, 1 known readout, 2 solve the readout
    double readout = 0.5;
};

struct SolvedCamera
{
    double aa[3] = { 0, 0, 0 };     // angle-axis rotation world -> camera
    double C[3] = { 0, 0, 0 };      // camera centre (world)
    double f = 1000;                // focal (pixels)
    double rms = 0;                 // reprojection error of this frame (pixels)
    int n = 0;                      // tracks used on this frame
};

struct SolveResult
{
    bool ok = false;
    std::string message;
    std::map<int, SolvedCamera> cams;   // frame -> camera
    double k1 = 0, k2 = 0;               // lens (division model, see below)
    double lensCx = 0, lensCy = 0;       // distortion centre offset (half largest side units, y down)
    double focalSigma = 0;               // uncertainty of the focal (pixels, one sigma; not saved)
    double readout = 0;                  // rolling shutter readout (0 = global shutter)
    double rms = 0;                      // whole solve (pixels)
    int keyA = 0, keyB = 0;
    bool tripod = false;
    int width = 0, height = 0;
    int nPoints = 0;

    std::string serialize() const;
    bool deserialize(const std::string& s);
};

// full solve of frames [first, last]; writes points + errors into the tracks
bool solveCamera(TrackSet& set, int first, int last, const SolveSettings& s, SolveResult* out, const ProgressFn& progress);

// refine an existing solve (keeps the cameras; triangulates tracks that have no point yet,
// e.g. after deleting tracks or adding user tracks), bundle adjustment again
bool refineSolve(TrackSet& set, const SolveSettings& s, SolveResult* io, const ProgressFn& progress);

// a track whose place in the scene is known (measured on set, lidar, a corner of a model)
struct SurveyPoint
{
    int track = 0;                  // track id
    double X = 0, Y = 0, Z = 0;     // scene position, host axes (Y up)
    double tolerance = 0;           // 0 = exact; else how far the solve may leave it (scene units)
};

// Solve in the space of the survey: position, orientation and scale come from it.
//  - with a solve (or a shot that can be solved): moved onto the survey (3 points or more, not in a line), then adjusted
//    again with the known points held
//  - otherwise from the known points alone (4 or more on a frame), also on a single frame (lineup)
// The scene setup of the host must be reset: the result already is in scene space.
bool solveSurvey(TrackSet& set, int first, int last, const std::vector<SurveyPoint>& survey, const SolveSettings& s,
                 SolveResult* io, const ProgressFn& progress);

// a line drawn on the plate of one frame along an edge whose place in the scene is known
struct SurveyLine
{
    int frame = 0;
    double u0 = 0, v0 = 0, u1 = 0, v1 = 0;  // plate (y down)
    bool matched = false;                   // A, B are set
    double A[3] = { 0, 0, 0 }, B[3] = { 0, 0, 0 };  // two points of the edge, scene, host axes (Y up)
};

// camera of one frame from its known points and lines (4 together with a known focal, 6 without). The lens is the one of the
// settings when it is known, else none.
bool lineUpFrame(TrackSet& set, int frame, const std::vector<SurveyPoint>& survey, const std::vector<SurveyLine>& lines,
                 const SolveSettings& s, SolveResult* io);

// errors of every track / frame from the current solve
void computeErrors(TrackSet& set, SolveResult* r);

// project a world point with a solved camera (lens applied); false when behind the camera
bool projectPoint(const SolveResult& r, const SolvedCamera& c, double X, double Y, double Z, double* u, double* v);
// same with the rolling shutter of the solve (the row sees the camera between this frame and the next / previous one)
bool projectPointAt(const SolveResult& r, int frame, double X, double Y, double Z, double* u, double* v);
// the ray of a plate position through the solved camera, host axes (Y up), before the scene setup: start and unit direction
bool cameraRay(const SolveResult& r, int frame, double u, double v, double origin[3], double dir[3]);
// remove the solved lens from a plate position
void undistortPoint(const SolveResult& r, double u, double v, double* uu, double* vu);

// lens from straight lines (plumb line, Devernay & Faugeras 2001): every line drawn along a straight
// edge of the scene must be straight once undistorted. lines: plate points (y down), 3+ per line.
// k2 is used with 4+ lines, the centre only when asked (6+ lines). Returns false when there is not enough.
struct LensLinesResult
{
    double k1 = 0, k2 = 0, cx = 0, cy = 0;
    double rmsPx = 0;       // distance of the points to their straight line after undistortion
    double rmsBefore = 0;   // same with no lens correction
    std::string message;
};
bool lensFromLines(const std::vector<std::vector<std::pair<double, double> > >& lines, int width, int height,
                   bool useK2, bool solveCenter, LensLinesResult* out);

// COLMAP text model (cameras.txt, images.txt, points3D.txt) for Gaussian splatting / photogrammetry.
// The scene setup (host axes, Y up) is applied: p' = R * (scale * p) + T, R row major. The lens is
// written as SIMPLE_RADIAL (first-order match of the division model). namePattern: printf pattern of
// the image file names with the frame number (e.g. "%04d.png").
bool writeColmap(const std::string& folder, const TrackSet& set, const SolveResult& r, const double Rhost[9], double scale,
                 const double Thost[3], const std::string& namePattern, std::string* message);

// host convention: world Y up; camera x right, y up, looking down -Z.
// position + rotation XYZ in degrees (R = Rz * Ry * Rx)
void hostCamera(const SolvedCamera& c, double pos[3], double rotDeg[3]);
void hostPoint(double X, double Y, double Z, double out[3]);

} // namespace SolvTrack

#endif // SOLVFX_SOLVSOLVE_H
