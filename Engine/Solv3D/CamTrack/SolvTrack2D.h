/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX camera tracker — 2D tracking engine (no host dependency).
//
// Maths (published methods, own implementation):
//  - corners: minimum eigenvalue of the structure tensor (Shi & Tomasi 1994),
//    spread over a grid of cells so the whole frame is covered.
//  - tracking: Gauss-Newton image alignment (Lucas & Kanade; Baker & Matthews 2004)
//    coarse to fine on an image pyramid, translation on coarse levels, affine + gain / bias
//    on the finest level, against a key template (no frame-to-frame drift). The key
//    template is renewed when the match score drops (re-key).
//  - forward-backward check (Kalal et al. 2010): track back one frame, reject when it
//    does not land where it started.
//  - marker mode: refine on the intensity-weighted centroid of a bright or dark blob.
//
// Image coordinates: x right, y down, pixel centres at integer + 0.5.

#ifndef SOLVFX_SOLVTRACK2D_H
#define SOLVFX_SOLVTRACK2D_H

#include <vector>
#include <map>
#include <string>
#include <memory>
#include <atomic>
#include <functional>

namespace SolvTrack {

// ---------------------------------------------------------------- images

struct Image
{
    int w = 0, h = 0;
    std::vector<float> px;     // row major, y down

    Image() {}
    Image(int ww, int hh) : w(ww), h(hh), px((size_t)ww * hh, 0.f) {}
    float at(int x, int y) const { return px[(size_t)y * w + x]; }
    float& at(int x, int y) { return px[(size_t)y * w + x]; }
    bool empty() const { return w <= 0 || h <= 0; }
};

// bilinear sample, coordinates in pixel units (centre of pixel i = i + 0.5)
float sample(const Image& img, float x, float y);

struct PyramidLevel
{
    Image img, gx, gy;         // smoothed image + gradients (per pixel unit)
};

struct Pyramid
{
    std::vector<PyramidLevel> levels;
    int frame = 0;
};

// build a pyramid with `nLevels` levels from a grey image
std::shared_ptr<Pyramid> buildPyramid(const Image& grey, int nLevels, int frame);

// ---------------------------------------------------------------- tracks

enum TrackType
{
    eTrackAuto = 0,
    eTrackUser = 1
};

enum TrackMode
{
    eModePattern = 0,          // corner / texture pattern
    eModeMarkerBright = 1,     // round bright marker (centroid)
    eModeMarkerDark = 2        // round dark marker (centroid)
};

struct Marker
{
    double x = 0, y = 0;       // image coordinates (y down)
    float score = 0;           // match score 0..1 (ZNCC)
    bool key = false;          // a key (template) was taken on this frame
};

struct Track
{
    int id = 0;
    TrackType type = eTrackAuto;
    TrackMode mode = eModePattern;
    bool enabled = true;
    float weight = 1.f;
    std::string name;
    std::map<int, Marker> markers;  // frame -> marker

    // solve results (filled by the solver later)
    bool solved = false;
    double X = 0, Y = 0, Z = 0;
    double rmsError = 0;

    int length() const { return (int)markers.size(); }
    int firstFrame() const { return markers.empty() ? 0 : markers.begin()->first; }
    int lastFrame() const { return markers.empty() ? 0 : markers.rbegin()->first; }
    const Marker* at(int f) const { auto it = markers.find(f); return it == markers.end() ? nullptr : &it->second; }
};

struct TrackSet
{
    std::vector<Track> tracks;
    int nextId = 1;
    int width = 0, height = 0;      // plate size the coordinates refer to
    double originX = 0, originY = 0;// host placement of the plate (left, top), for the host only

    Track& add(TrackType t) { tracks.emplace_back(); tracks.back().id = nextId++; tracks.back().type = t; return tracks.back(); }
    int countOn(int frame) const;
    void removeShort(int minLength);         // auto tracks only
    std::string serialize() const;
    bool deserialize(const std::string& s);
};

// ---------------------------------------------------------------- settings

struct TrackSettings
{
    // detection
    int numFeatures = 150;          // target number of live tracks per frame
    float detectionThreshold = 0.1f;// relative to the strongest corner of the frame (0..1)
    float minSeparation = 0.02f;    // minimum distance between features, fraction of plate width
    int gridCells = 8;              // cells along the long side (spread features evenly)

    // tracking
    int patternSize = 21;           // pattern (template) size in pixels, odd
    int searchSize = 71;            // how far a feature may move between frames (pixels)
    float trackThreshold = 0.70f;   // minimum ZNCC to keep tracking
    float rekeyThreshold = 0.85f;   // take a new key template below this score
    float fbThreshold = 0.5f;       // forward-backward error limit (pixels)
    bool affine = true;             // affine (rotate / scale / shear) on the finest level
    bool gain = true;               // brightness / contrast compensation

    // cleanup
    int minLength = 6;              // auto tracks shorter than this are removed
};

// mask callback: true when the point (image coords) must not be tracked
typedef std::function<bool (int frame, double x, double y)> MaskFn;
// frame source: fills a grey image for `frame`, returns false if unavailable
typedef std::function<bool (int frame, Image* grey)> FrameFn;
// progress: 0..1 + message; return false to cancel
typedef std::function<bool (double progress, const std::string& msg)> ProgressFn;

int pyramidLevelsFor(const TrackSettings& s);

// ---------------------------------------------------------------- engine

class Tracker2D
{
public:
    explicit Tracker2D(const TrackSettings& s);

    // automatic tracking of the whole range [first, last] (forward); existing user
    // tracks are kept; existing auto tracks are replaced.
    bool autoTrack(TrackSet& set, int first, int last, const FrameFn& frames,
                   const MaskFn& mask, const ProgressFn& progress);

    // track the given user tracks from `from` to `to` (to < from = backward).
    bool trackUser(TrackSet& set, const std::vector<int>& trackIds, int from, int to,
                   const FrameFn& frames, const ProgressFn& progress);

    // corner detection on one level-0 image; avoids `existing` points.
    std::vector<std::pair<float, float> > detect(const Pyramid& pyr, int frame,
                                                 const std::vector<std::pair<float, float> >& existing,
                                                 int wanted, const MaskFn& mask) const;

    // single step: track a point from a key template into `pyr`.
    struct State
    {
        // key template (per level) and the key position on its frame
        std::vector<std::vector<float> > tmpl;
        double keyX = 0, keyY = 0;
        // current warp: position + 2x2 affine
        double x = 0, y = 0;
        double a11 = 1, a12 = 0, a21 = 0, a22 = 1;
        double vx = 0, vy = 0;      // last velocity (prediction)
        TrackMode mode = eModePattern;
        bool alive = true;
    };

    void takeKey(State& st, const Pyramid& pyr, double x, double y) const;
    // returns score (ZNCC) or < 0 on failure; updates st
    float step(State& st, const Pyramid& pyr) const;
    // forward-backward check between pyramids: returns error in pixels
    float backCheck(const Pyramid& prev, const Pyramid& cur, double px, double py,
                    double cx, double cy) const;

    const TrackSettings& settings() const { return _s; }

private:
    TrackSettings _s;
    int _levels;
    int _half;
};

// run fn(i) for i in [0, n) on all cores
// (serial below minItems items)
void parallelFor(int n, const std::function<void (int)>& fn, int minItems = 8);

} // namespace SolvTrack

#endif // SOLVFX_SOLVTRACK2D_H
