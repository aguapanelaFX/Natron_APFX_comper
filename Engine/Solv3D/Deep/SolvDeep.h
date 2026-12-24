/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX deep images: every pixel holds a list of samples, each with a colour, an alpha and the depth range it covers.
// Point samples (front = back) are surfaces, the others are volumes of constant density. Maths from the public
// descriptions of deep pixels (splitting, merging and flattening samples). No host code: tools/deep_test uses it.
#ifndef SOLVFX_SOLVDEEP_H
#define SOLVFX_SOLVDEEP_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace SolvDeep {

struct Sample
{
    float z = 0, zb = 0;                    // distance along the view axis, front and back
    float c[4] = { 0, 0, 0, 0 };            // rgba, colour multiplied by alpha
};

struct Extra                                // one more value per sample (id, matte, position...)
{
    std::string name;
    std::vector<float> v;
};

struct Image
{
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;     // pixels that have a list, y up
    std::vector<std::uint64_t> start;       // first sample of each pixel (rows from the bottom), one more at the end
    std::vector<Sample> samples;            // front to back in every pixel
    std::vector<Extra> extras;

    int width() const { return x2 - x1; }
    int height() const { return y2 - y1; }
    bool empty() const { return samples.empty(); }
    bool inside(int x, int y) const { return (x >= x1) && (x < x2) && (y >= y1) && (y < y2); }
    size_t index(int x, int y) const { return (size_t)(y - y1) * (x2 - x1) + (x - x1); }
    size_t bytes() const;
    int extra(const std::string& name) const;   // -1 = none
};

typedef std::shared_ptr<const Image> ImagePtr;
typedef std::shared_ptr<Image> MutablePtr;

// runs fn(first row, end row) on the rows 0..n
typedef std::function<void(int n, const std::function<void(int, int)>& fn)> ParallelRows;
void threadedRows(int n, const std::function<void(int, int)>& fn);

// ---- one pixel
// the part of a volume sample in front of depth z (the rest stays in *s)
Sample splitFront(Sample* s, double z);
// samples that overlap in depth are cut and mixed: 'in' (sorted by front) -> 'out' (sorted, no overlaps)
void tidy(const Sample* in, size_t n, std::vector<Sample>* out);
bool isTidy(const Sample* in, size_t n);
// rgba of the pixel; depth of the first surface that is seen (coverage over 'threshold'), 0 = nothing
void flatten(const Sample* in, size_t n, float rgba[4], std::vector<Sample>* scratch);

// ---- pictures
// built pixel by pixel in parallel: fill(x, y, samples, extras) adds the samples of a pixel (extras: values of each
// sample, one after the other). They are sorted here.
typedef std::function<void(int x, int y, std::vector<Sample>* s, std::vector<float>* extras)> FillFn;
MutablePtr make(int x1, int y1, int x2, int y2, const std::vector<std::string>& extras, const FillFn& fill, const ParallelRows& rows);

// all the samples of the inputs together
MutablePtr combine(const std::vector<ImagePtr>& in, const ParallelRows& rows);
// A where B does not hide it. The colours of B are gone; A + B flat = combine flat.
// soften: depth over which a surface of B fades A in, instead of a hard cut
MutablePtr holdout(const Image& a, const Image& b, double soften, const ParallelRows& rows);
// samples closer than 'distance' in depth become one, samples behind an opaque one go away. The flat picture does not
// change. maxSamples: 0 = as many as needed
MutablePtr simplify(const Image& in, double distance, int maxSamples, const ParallelRows& rows);
// nearest pixel resize: a pixel x of the result shows (x - ox) / sx
MutablePtr resample(const Image& in, double sx, double sy, double ox, double oy, int x1, int y1, int x2, int y2, const ParallelRows& rows);

// flat pictures: rgba float rows from the bottom
struct Flat
{
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    std::vector<float> d;                   // 4 per pixel
    void reset(int ax1, int ay1, int ax2, int ay2) { x1 = ax1; y1 = ay1; x2 = ax2; y2 = ay2; d.assign( (size_t)(x2 - x1) * (y2 - y1) * 4, 0.f ); }
    float* px(int x, int y) { return &d[( (size_t)(y - y1) * (x2 - x1) + (x - x1) ) * 4]; }
    const float* at(int x, int y) const { return (x < x1 || x >= x2 || y < y1 || y >= y2) ? nullptr : &d[( (size_t)(y - y1) * (x2 - x1) + (x - x1) ) * 4]; }
};

// depth: front of the first sample (0 where there is nothing), or with 'back' the last one, or with 'mean' the average
// weighted by what is seen
enum DepthMode { eDepthFront = 0, eDepthMean, eDepthBack };
void flattenImage(const Image& in, Flat* rgba, std::vector<float>* depth, DepthMode mode, const ParallelRows& rows);

// colours of a flat picture on the samples (premultiplied by alpha). keep: the samples keep their own differences
// (flat new / flat old), else all get the same colour. matchAlpha: the alpha of the flat picture is taken too.
MutablePtr recolor(const Image& in, const Flat& flat, bool keep, bool matchAlpha, const ParallelRows& rows);

// adds up to colour and alpha of the pixel exactly when they are flattened: 'in' are the amounts each sample adds to the
// picture, sorted by depth (from renderers: sub-pixel samples / their number)
void fromContributions(std::vector<Sample>* in);

} // namespace SolvDeep

#endif // SOLVFX_SOLVDEEP_H
