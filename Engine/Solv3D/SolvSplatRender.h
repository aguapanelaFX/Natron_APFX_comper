/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: renderer of Gaussian splats (CPU, small tiles on all cores). The splats are drawn in the order of their
// distance from the camera, not of their depth: turning the camera does not change it, so nothing pops.
// ScanlineRender puts the result together with the surfaces: it asks for the picture in front of up to four depths.

#ifndef SOLVFX_SOLVSPLATRENDER_H
#define SOLVFX_SOLVSPLATRENDER_H

#include <functional>
#include <vector>

#include "Engine/Solv3D/Deep/SolvDeepOps.h"
#include "Plugins/APFX/Common/APFXParticles.h"
#include "SolvSplats.h"

namespace Solv3D {

// one set of splats seen from a camera
struct SplatItem
{
    const Splats* splats = nullptr;
    Mat4 world;
    Mat4 pixel;                     // world -> x, y in pixels of the picture (times w), z = depth along the view axis, w
    Vec3 eye;                       // camera position (direction of view for the colours, order of the splats)
    bool orthographic = false;      // the order is the depth then
    // the same a moment later / earlier: motion inside the shutter and motion vectors (null = does not move)
    const Mat4* nextPixel = nullptr;
    const Mat4* nextWorld = nullptr;
    int space = 0;                  // see Mesh::splatSpace
    int degree = 3;
    double size = 1., opacity = 1.;
    Vec3 tint = Vec3(1, 1, 1);
    // light: factors for the linear colour of splat i at a world position (empty = as it is)
    std::function<void(size_t i, const double* at, float* rgb)> light;
    int id = 0;                     // for the deep samples
    // particles: frames from this set to the one at 'nextPixel', the picture they show (null = soft balls)
    double nextFrames = 0.;
    std::shared_ptr<const APFXParticles::Sprite> sprite;
    std::vector<std::shared_ptr<const APFXParticles::Sprite> > pictures;   // see Splats::pictures
    const Mesh* mesh = nullptr;     // of the scene (not used here)
    bool receiveShadow = true, castShadow = true; // (not used here)
};

// a particle in a pixel: how much of the pixel it covers behind the particles before it
struct SplatHit { const APFXParticles::Info* info; float z, cover; };

struct SplatSettings
{
    // for the passes of the particles: the ones of a pixel, near first. Comes from several threads, a pixel from one
    std::function<void(int x, int y, const SplatHit* h, int n)> hits;
    int width = 0, height = 0;
    double nearClip = 0.01, farClip = 1e30;
    bool sortPixels = false;        // every pixel has its own order: splats cut through each other (hard edges)
    bool antialias = false;         // splats smaller than a pixel lose strength instead of growing to it
    // blur along the motion between 'pixel' and 'nextPixel': the part of it that is covered (0 = none) and its middle
    double motionFrom = 0., motionTo = 0.;
    // depth of field: radius of the blur in pixels = focusScale * |1 / focus - 1 / z|
    double focusScale = 0., focus = 1.;
    double full = 0.998;            // a pixel this closed takes no more splats
    int threads = 0;
};

const int kSplatNodes = 4;

struct SplatImage
{
    std::vector<float> rgba;        // premultiplied, linear
    std::vector<float> depth;       // where half of what is seen is reached; 0 = nothing
    std::vector<float> motion;      // pixels, to 'next' (when asked for)
    // in front of the asked depths: rgba, kSplatNodes per pixel
    std::vector<float> front;
    // deep: what every splat adds to its pixel (rows of the picture), as if there was nothing else
    std::vector<std::vector<SolvDeep::Fragment> > deep;
};

// nodes: kSplatNodes rising depths per pixel or null. wantMotion / wantDeep: fills those parts
void renderSplats(const std::vector<SplatItem>& items, const SplatSettings& s, const std::vector<float>* nodes,
                  bool wantMotion, bool wantDeep, SplatImage* out);

// values of the terms of the direction part (3, 8 or 15 for degree 1, 2, 3)
void splatDirectionTerms(int degree, const double* d, double* w);

// colour of a splat times light (factors for linear light), in the space of the file
void splatLit(int space, const float* light, float* rgb);
// premultiplied colour of the file -> linear
void splatToLinear(int space, float* rgba);
// the light of every splat of an item that has one: 3 per splat
void splatLight(const SplatItem& it, int threads, float* rgb);

// adds the direction part to rgb. d: unit vector from the camera to the splat, in the space of the splats
void splatDirectionColor(const Splats& s, size_t i, int degree, const double* d, float* rgb);

// rgba in front of depth z from the values at the nodes (between them: a straight line)
void splatsInFront(const float* nodes, const float* front, float z, float rgba[4]);
} // namespace Solv3D

#endif // SOLVFX_SOLVSPLATRENDER_H
