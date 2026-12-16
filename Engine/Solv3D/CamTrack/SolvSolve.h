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
// Camera model: x_cam = R (X - C), x right, y down, z forward (image y down);
// pixel = centre + d(r) * f * (x/z, y/z), d(r) = 1 + k1 r^2 + k2 r^4, r = radius / (width / 2).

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
    double outlierPx = 3;       // markers further than this from their solved point are not used
    double focalSmooth = 1;     // varying focal: smoothness weight
    int minTrackLength = 4;     // shorter tracks are not used by the solver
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
    double k1 = 0, k2 = 0;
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

// errors of every track / frame from the current solve
void computeErrors(TrackSet& set, SolveResult* r);

// project a world point with a solved camera; false when behind the camera
bool projectPoint(const SolvedCamera& c, double k1, double k2, int width, int height,
                  double X, double Y, double Z, double* u, double* v);

// host convention: world Y up; camera x right, y up, looking down -Z.
// position + rotation XYZ in degrees (R = Rz * Ry * Rx)
void hostCamera(const SolvedCamera& c, double pos[3], double rotDeg[3]);
void hostPoint(double X, double Y, double Z, double out[3]);

} // namespace SolvTrack

#endif // SOLVFX_SOLVSOLVE_H
