/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: banks of fog. A shape in the scene (box, ball or the view of a camera) with soft sides, ramps and layers of noise.
// It is cut into sheets that stand across the view. Every sheet has a thickness, so what stands in the fog is covered as far as
// it is inside: no hard lines. The sheets keep their places in the scene when the camera moves. No host code.
#ifndef SOLVFX_SOLVFOG_H
#define SOLVFX_SOLVFOG_H

#include <functional>
#include <vector>

#include "Engine/Solv3D/Deep/SolvDeepOps.h"
#include "SolvScene.h"

namespace Solv3D {

struct Fog
{
    enum Shape { eBox = 0, eBall, eCamera };
    enum Curve { eLinear = 0, eSmooth, eSlow, eFast };
    enum Mix { eMultiply = 0, eAdd, eSubtract, eMax };

    int shape = eBox;                       // box, ball: of size 1 around the middle, in the space of the prim
    double density = 1.;                    // 1 hides 63 % over 1000 units
    double most = 1.;                       // never hides more than this
    // soft sides, as a part of the shape: x-, x+, y-, y+, z-, z+. ball: the first one
    double feather[6] = { 0, 0, 0, 0, 0, 0 };
    int featherCurve = eSmooth;
    // soft sides of the picture, as a part of it: left, right, bottom, top
    double frame[4] = { 0, 0, 0, 0 };
    // camera shape: from, to (distance from the camera) and how long it takes to begin and to end (units)
    double from = 100., to = 5000., in = 500., out = 1000.;
    // not in front of the lens: nothing up to 'clear', everything after 'fade' more units
    double clear = 0., fade = 0.;
    // noise that eats into the soft sides
    double tear = 0.;
    SolvDeep::Noise tearNoise;
    // density along an axis: value 'v0' up to 'p0', 'v1' after 'p1'. inScene: units of the scene, else 0..1 across the shape
    struct Ramp { bool on = false; double v0 = 1., v1 = 1., p0 = 0., p1 = 1.; } ramp[3];
    bool rampInScene = false;
    int rampCurve = eSmooth;
    // noise. mix: with the layers before it
    struct Layer { int mix = eMultiply; double amount = 0.; SolvDeep::Noise noise; } layer[3];
    bool noiseMoves = false;                // the noise goes with the prim (else it stays in the scene)
    // colour by distance from the camera
    Vec3 nearColor = Vec3(.5, .5, .5), farColor = Vec3(.5, .5, .5);
    double colorFrom = 0., colorTo = 5000.;
    // light: 0 = the colour as it is, 1 = only what the lights give it
    double light = 0.;
    double forward = 0.;                    // brighter when looking towards a light, 0 .. 0.9
    bool shadows = true;
    // work
    int sheets = 16, looks = 1;             // looks: into the noise, for every sheet
    int coarse = 2;                         // worked out for every 1, 2, 4 pixels
    // the camera of the shape and of the soft sides of the picture (off: the one that renders)
    bool locked = false;
    Mat4 lockView, lockClip;                // world -> camera, world -> clip
};

struct FogItem
{
    const Fog* fog = nullptr;
    Mat4 world;
    // light at a point (linear, a factor for the colour). toEye: unit vector. noise: 0..1, differs from pixel to pixel
    std::function<void(const Vec3& at, const Vec3& toEye, double noise, double* rgb)> light;
};

struct FogView
{
    Mat4 view, clip;                        // world -> camera, world -> clip
    Vec3 eye, forward;
    bool orthographic = false;
    int width = 0, height = 0;
    double originX = 0, originY = 0;        // of the first pixel
    double formatX1 = 0, formatY1 = 0, formatX2 = 1, formatY2 = 1;
    double nearClip = 0.01, farClip = 1e30;
    int threads = 0;
};

// a piece of fog in a pixel, from depth a to b. od: optical depth (hides 1 - exp(-od)). c: colour times od
struct FogPiece { float a, b, od, c[3]; };

// density 0.. at a point of the world. s: place in the picture 0..1 (of the camera of the fog), z: distance from that camera
double fogDensity(const Fog& f, const Mat4& toShape, const Mat4& toNoise, const Vec3& at, const double s[2], double z);

// calls done(x, y, pieces, n) for the pixels that have fog, from several threads. The pieces do not overlap and are in order
void fogPieces(const std::vector<FogItem>& items, const FogView& v, const std::function<void(int x, int y, const FogPiece* p, int n)>& done);

// rgba (premultiplied) in front of depth z
void fogInFront(const FogPiece* p, int n, double z, float rgba[4]);

// deep picture, one volume sample for every piece
SolvDeep::MutablePtr fogDeep(const std::vector<FogItem>& items, const FogView& v);

// points with a size and an alpha that show about where the fog is, for the 3D viewer. n: along the longest side
struct FogDot { Vec3 at; double size[3]; float alpha; float rgb[3]; };
std::vector<FogDot> fogDots(const Fog& f, const Mat4& world, int n);
} // namespace Solv3D

#endif // SOLVFX_SOLVFOG_H
