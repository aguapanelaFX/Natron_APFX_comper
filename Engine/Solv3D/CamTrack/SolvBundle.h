/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX camera tracker — bundle adjustment made for video (Eigen only, own implementation).
//
//  - Levenberg-Marquardt on cameras + points + shared lens, exact derivatives.
//  - The points are eliminated first (Schur complement, Triggs et al. 1999). In a video a track
//    only links nearby frames, so the camera system is a band: it is factorised as a band with a
//    small dense border for the shared values (focal, k1, k2, centre, rolling shutter).
//  - Robust Cauchy loss. Multithreaded.
//  - Gives the uncertainty of the shared values (is the focal / lens really determined?).
//
// Camera model: see SolvSolve.h.

#ifndef SOLVFX_SOLVBUNDLE_H
#define SOLVFX_SOLVBUNDLE_H

#include <vector>
#include <Eigen/Core>

namespace SolvTrack {

struct BACamera
{
    double p[7] = { 0, 0, 0, 0, 0, 0, 0 };  // angle-axis, centre, focal (per-frame focal only)
    bool fixedR = false, fixedC = false;
};

struct BAObs
{
    int cam = 0;
    int cam1 = -1;          // rolling shutter: neighbour camera (-1 = none)
    int pt = 0;             // observations must be sorted by point
    double frac = 0;        // rolling shutter: distance of the row from the middle (0..0.5)
    double u = 0, v = 0;    // plate pixels
    double weight = 1;
};

enum BAShared
{
    eBAFocal = 0, eBAK1, eBAK2, eBACx, eBACy, eBAReadout, eBASharedCount
};

struct BAProblem
{
    int width = 0, height = 0;
    std::vector<BACamera> cams;             // in time order
    std::vector<int> camFrame;              // frame number of each camera
    std::vector<Eigen::Vector3d> pts;
    std::vector<BAObs> obs;

    double shared[eBASharedCount] = { 1000, 0, 0, 0, 0, 0 };
    bool sharedFree[eBASharedCount] = { false, false, false, false, false, false };
    double sharedMin[eBASharedCount] = { 1, -0.8, -0.8, -0.15, -0.15, 0 };
    double sharedMax[eBASharedCount] = { 1e9, 0.8, 0.8, 0.15, 0.15, 1 };
    bool perFrameFocal = false;             // cams[].p[6] instead of shared[eBAFocal]
    bool freeFrameFocal = false;

    double focalPrior = 0, focalPriorTol = 0;   // approximate focal (0 = off)
    double focalSmooth = 0;                     // per-frame focal: neighbours stay close
    int scaleA = -1, scaleB = -1;               // gauge: distance between two cameras stays scaleDist
    double scaleDist = 1;
    double pointDistance = 0;                   // rotation-only: points stay at this distance (0 = off)

    // points with a known position (survey): pulled to anchor[i] with this strength (1 / distance^2), 0 = free.
    // Empty = none.
    std::vector<Eigen::Vector3d> anchor;
    std::vector<double> anchorWeight;

    double lossScale = 1.5;                 // Cauchy (pixels)
    int maxIterations = 30;
    double tolerance = 1e-6;                // relative cost change
    int threads = 0;                        // 0 = all cores

    // output
    double initialCost = 0, finalCost = 0;
    int iterations = 0;
    double sharedSigma[eBASharedCount] = { 0, 0, 0, 0, 0, 0 };  // standard deviation (free values only)
};

bool solveBundle(BAProblem& pb);

// one camera against fixed points (every new frame of the solve); freeFocal: p[6] is solved too.
// Returns the robust cost, < 0 on failure.
double solvePose(BAProblem& pb, int cam, const std::vector<int>& obsIds, bool freeFocal, int maxIterations);

} // namespace SolvTrack

#endif // SOLVFX_SOLVBUNDLE_H
