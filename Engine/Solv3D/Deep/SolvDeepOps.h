/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// What the deep nodes do to a deep image, without host code (tools/deep_test uses it).
#ifndef SOLVFX_SOLVDEEPOPS_H
#define SOLVFX_SOLVDEEPOPS_H

#include <functional>
#include <string>
#include <vector>

#include "Engine/Solv3D/Deep/SolvDeep.h"

namespace SolvDeep {

// world position of a sample: o + d * z
struct Ray { double o[3] = { 0, 0, 0 }, d[3] = { 0, 0, -1 }; };
typedef std::function<Ray(double x, double y)> RayFn;   // x, y in pixels

// moved by whole pixels; depth = depth * zScale + zOffset
MutablePtr transform(const Image& in, int dx, int dy, double zScale, double zOffset, const ParallelRows& rows);

struct CropBox { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };
// box: pixels kept (null = all). front, back: depths kept (back <= front: no limit behind). soft: depth over which the
// samples fade at both ends. outside: keeps what the crop takes away
MutablePtr crop(const Image& in, const CropBox* box, bool useFront, double front, bool useBack, double back, double soft, bool outside,
                const ParallelRows& rows);

struct Grade
{
    double gain[4] = { 1, 1, 1, 1 }, gamma[4] = { 1, 1, 1, 1 }, offset[4] = { 0, 0, 0, 0 };
    double saturation = 1., mix = 1.;
};
// rgb without alpha: ((c * gain + offset) ^ (1 / gamma)), then saturation. The 4th value works on the alpha, colours follow it.
// mask: flat, its channel maskChannel; matte: extra channel of the samples ("" = none)
MutablePtr grade(const Image& in, const Grade& g, const Flat* mask, int maskChannel, const std::string& matte, const ParallelRows& rows);

// adds (or replaces) an extra channel
typedef std::function<float(int x, int y, const Sample& s, size_t index)> MatteFn;
MutablePtr addExtra(const Image& in, const std::string& name, const MatteFn& fn, const ParallelRows& rows);

// flat picture -> one sample per pixel. depth: 'channels' floats per pixel of the same picture area, one is used
// mode 0: distance, 1: 1/z (0 = infinitely far), 2: constant. thickness > 0: volumes. alpha 0 = no sample
MutablePtr fromFlat(const Flat& rgba, const Flat* depth, int depthChannel, int mode, double constant, double scale, double offset,
                    double thickness, const ParallelRows& rows);

// a layer of haze of constant density from 'front' to 'back' that hides 'opacity' of what is behind it. Weighted by
// the mask. steps > 1: thinner near the front ('ramp' 0 = even density .. 1 = nothing at the front)
MutablePtr fog(int x1, int y1, int x2, int y2, double front, double back, double opacity, const float rgb[3], double ramp,
               const Flat* mask, int maskChannel, const ParallelRows& rows);

// ---- noise in 3D space
struct Noise
{
    enum Look { eClouds = 0, eBillows, eWisps };
    int look = eClouds, detail = 4;             // detail: layers, each half the size of the one before
    double size[3] = { 100, 100, 100 };         // of the largest shapes, in scene units
    double roughness = 0.5;                     // how strong the small layers are
    double coverage = 0.5, softness = 0.6;      // how much is filled, how soft the borders are
    double offset[3] = { 0, 0, 0 }, evolution = 0;
    double amount = 1;                          // 0 = 1 everywhere
};
double noiseAt(const Noise& n, const double p[3]);  // 0 (empty) .. 1 (full)

// makes the samples thinner with the noise, as if the element had less substance there: volumes are cut into pieces so that
// it goes through them. A solid surface fades. matte: only as far as the extra channel says ("" = everywhere)
MutablePtr thin(const Image& in, const Noise& n, const RayFn& ray, const std::string& matte, const ParallelRows& rows);
// fog() with noise. slices: samples per pixel. solid: another deep image, no haze is made behind what is opaque in it (or null)
MutablePtr noisyFog(int x1, int y1, int x2, int y2, double front, double back, double opacity, const float rgb[3], double ramp,
                    const Flat* mask, int maskChannel, const Noise& n, const RayFn& ray, int slices, const Image* solid, const ParallelRows& rows);

// from b (mix 0) to a (mix 1). The flat result is exactly the mix of the two flat pictures. mask: flat, or null. Either may be null
MutablePtr keymix(const Image* a, const Image* b, const Flat* mask, int maskChannel, bool invert, double mix, const ParallelRows& rows);

// what a renderer adds to its pixels: sub-pixel samples divided by their number
struct Fragment { int x; int id; float z; float c[4]; };
// fragments[row], row 0 = y1. ids go to the extra channel "id". Close fragments of the same id become one sample
MutablePtr fromFragments(std::vector<std::vector<Fragment> >* fragments, int x1, int y1, int w, const ParallelRows& rows);

// depth of field. Radius of the blur (pixels) at depth z: size * (z - focus) / z, never more than maxSize
struct Defocus
{
    double focus = 100., size = 10., maxSize = 60.;
    double aspect = 1.;             // width / height of the blur
    int blades = 0;
    double rotation = 0., roundness = 0.;
    bool fill = true;               // pixels that were closed stay closed where the file has nothing behind the front
    double quality = 1.;            // more layers
};
double blurRadius(const Defocus& d, double z);  // negative in front of the focus
// false: stop() said so
bool defocus(const Image& in, const Defocus& d, Flat* out, const std::function<bool()>& stop, const ParallelRows& rows);

struct Point { float p[3]; float c[3]; };
// one point per sample (alpha over minAlpha), every 'step' pixels, at most 'most' points
std::vector<Point> toPoints(const Image& in, const RayFn& ray, int step, double minAlpha, bool firstOnly, size_t most);

} // namespace SolvDeep

#endif // SOLVFX_SOLVDEEPOPS_H
