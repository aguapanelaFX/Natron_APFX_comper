/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */


// APFX Inpaint: removes what is under a matte. Real background from other frames where it is seen there, smooth or
// texture fill for the rest; the fill of one frame can be kept on the surface. See APFXInpaint.h.

#include "APFXInpaint.h"
#include "APFXVectorsOfx.h"

using namespace OFX;
using APFXInpaint::Bytes;
using APFXInpaint::Hole;
using APFXOps::ParallelFor;
using APFXOps::Plane;

namespace {

#define kPluginIdentifier "com.aguapanelafx.APFX.Inpaint"

enum Fill { eFillSmooth = 0, eFillTexture };
enum Output { eOutResult = 0, eOutFill, eOutSTMap, eOutReal };

typedef std::shared_ptr<const Plane> PlanePtr;

// filled reference frames, the oldest ones go first
class Filled
{
public:
    static Filled& instance() { static Filled f; return f; }

    PlanePtr get(const std::string& k)
    {
        std::lock_guard<std::mutex> l(_m);
        for (size_t i = 0; i < _v.size(); ++i) {
            if (_v[i].first == k) {
                std::rotate(_v.begin(), _v.begin() + i, _v.begin() + i + 1);

                return _v[0].second;
            }
        }

        return PlanePtr();
    }

    void put(const std::string& k, const PlanePtr& p)
    {
        std::lock_guard<std::mutex> l(_m);
        _v.insert( _v.begin(), std::make_pair(k, p) );
        size_t n = 0;
        for (size_t i = 0; i < _v.size(); ++i) {
            n += _v[i].second->d.size() * sizeof(float);
            if ( i && (n > (size_t)512 << 20) ) {
                _v.resize(i);
                break;
            }
        }
    }

    std::mutex making;      // one at a time: frames that render together wait for the first one

private:
    std::mutex _m;
    std::vector<std::pair<std::string, PlanePtr> > _v;
};

struct Values
{
    int fill, quality, range, ref;
    double patch, area, smooth, stretch, direction, light, detail, detailSize, dx, dy, grain, grow, soft, mix;
    bool others, follow, persp, invert;
    double cx[4], cy[4];
};

// a part of the picture (encoded colours) while it is filled
struct Work
{
    int x0, y0, w, h;               // place in the window
    int nx0, ny0, nx1, ny1;         // the hole and what is near it (window)
    Plane p;                        // 3 channels
    Hole H;                         // still to fill
    std::vector<int> all;           // the whole hole
    std::vector<float> grain;       // power of the grain that is there
    std::vector<unsigned char> kind;    // 1 = real, 2 = made
    std::vector<float> mapx, mapy;  // where a copy comes from (window), or -1
};

class APFXInpaintPlugin
    : public ImageEffect
{
public:
    APFXInpaintPlugin(OfxImageEffectHandle h)
        : ImageEffect(h)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _matte = fetchClip("Matte");
        _det = fetchClip("Detail");
        _from = fetchClip("CopyFrom");
        _fill = fetchChoiceParam("fill");
        _quality = fetchChoiceParam("quality");
        _patch = fetchDoubleParam("patchSize");
        _area = fetchDoubleParam("searchArea");
        _smooth = fetchDoubleParam("smoothness");
        _stretch = fetchDoubleParam("stretch");
        _direction = fetchDoubleParam("direction");
        _others = fetchBooleanParam("otherFrames");
        _range = fetchIntParam("frameRange");
        _follow = fetchBooleanParam("follow");
        _ref = fetchIntParam("referenceFrame");
        _toCurrent = fetchPushButtonParam("setToCurrent");
        _light = fetchDoubleParam("matchLight");
        _persp = fetchBooleanParam("perspective");
        const char* names[4] = { "corner1", "corner2", "corner3", "corner4" };
        for (int i = 0; i < 4; ++i) { _corner[i] = fetchDouble2DParam(names[i]); }
        _detail = fetchDoubleParam("detail");
        _detailSize = fetchDoubleParam("detailSize");
        _offset = fetchDouble2DParam("detailOffset");
        _grain = fetchDoubleParam("grain");
        _grow = fetchDoubleParam("grow");
        _soft = fetchDoubleParam("softEdge");
        _invert = fetchBooleanParam("invertMatte");
        _mix = fetchDoubleParam("mix");
        _output = fetchChoiceParam("output");
        _std.fetch(*this, false);
        refresh();
    }

private:
    void refresh()
    {
        const bool tex = _fill->getValue() == eFillTexture, follow = _follow->getValue(), others = _others->getValue(), persp = tex && _persp->getValue();
        _quality->setEnabled(tex);
        _patch->setEnabled(tex);
        _area->setEnabled(tex);
        _persp->setEnabled(tex);
        for (int i = 0; i < 4; ++i) { _corner[i]->setIsSecretAndDisabled(!persp); }
        _range->setEnabled(others);
        _ref->setEnabled(follow);
        _toCurrent->setEnabled(follow);
        _light->setEnabled(follow || others);
        const bool d = _detail->getValue() > 0.;
        _detailSize->setEnabled(d);
        _offset->setEnabled(d);
    }

    void changedParam(const InstanceChangedArgs& args, const std::string& n) OVERRIDE FINAL
    {
        if (n == "setToCurrent") {
            _ref->setValue( (int)std::floor(args.time + 0.5) );
        } else if ( (n == "follow") && _follow->getValue() && (args.reason == eChangeUserEdit) && (_ref->getValue() == 0) ) {
            _ref->setValue( (int)std::floor(args.time + 0.5) );
        }
        if (args.reason != eChangeTime) {
            refresh();
        }
    }

    Values values(double t) const
    {
        Values v;
        v.fill = _fill->getValueAtTime(t);
        v.quality = _quality->getValueAtTime(t);
        v.patch = _patch->getValueAtTime(t);
        v.area = _area->getValueAtTime(t);
        v.smooth = _smooth->getValueAtTime(t);
        v.stretch = _stretch->getValueAtTime(t);
        v.direction = _direction->getValueAtTime(t);
        v.others = _others->getValueAtTime(t);
        v.range = std::max( 1, _range->getValueAtTime(t) );
        v.follow = _follow->getValueAtTime(t);
        v.ref = _ref->getValueAtTime(t);
        v.light = _light->getValueAtTime(t);
        v.persp = _persp->getValueAtTime(t);
        for (int i = 0; i < 4; ++i) { _corner[i]->getValueAtTime(t, v.cx[i], v.cy[i]); }
        v.detail = _detail->getValueAtTime(t);
        v.detailSize = _detailSize->getValueAtTime(t);
        _offset->getValueAtTime(t, v.dx, v.dy);
        v.grain = _grain->getValueAtTime(t);
        v.grow = _grow->getValueAtTime(t);
        v.soft = _soft->getValueAtTime(t);
        v.invert = _invert->getValueAtTime(t);
        v.mix = _mix->getValueAtTime(t);

        return v;
    }

    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE FINAL
    {
        const double t = args.time;
        const Values v = values(t);
        OfxRangeD r = { t, t };
        if (v.follow) {
            r.min = std::min( r.min, (double)v.ref );
            r.max = std::max( r.max, (double)v.ref );
        }
        if (v.others) {
            r.min -= v.range;
            r.max += v.range;
        }
        if (v.follow || v.others) {
            // off the frames: the host waits until they are asked for (see VectorWarp)
            r.min -= 0.25;
            r.max += 0.25;
        }
        Clip* all[4] = { _src, _matte, _det, _from };
        for (int i = 0; i < 4; ++i) {
            if ( all[i]->isConnected() ) {
                frames.setFramesNeeded(*all[i], r);
            }
        }
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL
    {
        const OfxRectD rod = _src->getRegionOfDefinition(args.time);
        Clip* all[4] = { _src, _matte, _det, _from };
        for (int i = 0; i < 4; ++i) {
            if ( all[i]->isConnected() ) {
                rois.setRegionOfInterest(*all[i], rod);
            }
        }
    }

    bool getRegionOfDefinition(const RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE FINAL
    {
        if ( !_src->isConnected() ) {
            return false;
        }
        rod = _src->getRegionOfDefinition(args.time);

        return true;
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE FINAL
    {
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        cp.setOutputFrameVarying(true);     // the grain
        cp.setOutputPremultiplication( _output->getValue() == eOutResult ? _src->getPreMultiplication() : (_output->getValue() == eOutFill ? eImagePreMultiplied : eImageUnPreMultiplied) );
    }

    // ---------------------------------------------------------------- one render

    struct Job
    {
        OfxRectI win;
        double scale;
        ParallelFor pf;
        std::function<bool()> stop;
        APFXVectorsOfx::Tracker tr;
        int W, H;
    };

    void halt(const Job& j) const
    {
        if ( j.stop() ) {
            throw APFXVectors::Aborted();
        }
    }

    // what has to be filled at t (window), and how much of the fill is shown
    void hole(Job& j, double t, Bytes& in, Plane* show)
    {
        const Values v = values(t);
        Plane m;
        const bool own = !_matte->isConnected();
        APFXFlowOfx::fetchPlane(own ? _src : _matte, t, j.win, 1, m);
        if (v.invert) {
            for (size_t i = 0; i < m.d.size(); ++i) { m.d[i] = 1.f - m.d[i]; }
        }
        const size_t n = m.d.size();
        in.resize(n);
        bool any = false;
        for (size_t i = 0; i < n; ++i) {
            in[i] = m.d[i] > 0.01f;
            any = any || in[i];
        }
        const double more = (v.grow + v.soft) * j.scale;
        if ( any && (more >= 0.5) ) {
            Bytes out(n);
            for (size_t i = 0; i < n; ++i) { out[i] = !in[i]; }
            const std::vector<float> d = APFXInpaint::distances(out, j.W, j.H, j.pf);
            for (size_t i = 0; i < n; ++i) { in[i] = d[i] <= more; }
            if (show) {
                const float s = 1.f / (float)(v.soft * j.scale + 1.), edge = (float)more + 1.f;
                for (size_t i = 0; i < n; ++i) { m.d[i] = in[i] ? std::max( std::min(1.f, 2.f * m.d[i]), std::min(1.f, (edge - d[i]) * s) ) : 0.f; }
            }
        } else if (show) {
            // the outer half of a soft matte mixes, inside there is only the fill
            for (size_t i = 0; i < n; ++i) { m.d[i] = in[i] ? std::min(1.f, 2.f * m.d[i]) : 0.f; }
        }
        if (show) {
            *show = std::move(m);
        }
    }

    std::string holeKey(double t)
    {
        const Values v = values(t);
        std::ostringstream o;
        o << v.grow << ',' << v.soft << ',' << v.invert << ',' << (_matte->isConnected() ? APFXVectorsOfx::contentKey(_matte) : std::string("own"));

        return o.str();
    }

    // vectors from frame a to frame b with the hole filled by the motion of what is behind it. trust: 1 = not hidden in b
    APFXVectors::MapPtr next(Job& j, double a, double b)
    {
        std::ostringstream k;
        k.precision(10);
        k << "behind|" << a << '|' << b << '|' << j.win.x1 << ',' << j.win.y1 << ',' << j.win.x2 << ',' << j.win.y2 << '|' << j.scale << '|' << j.tr.content(_src, a, true) << '|'
          << j.tr.content(_src, b, true) << '|' << holeKey(a) << '|' << holeKey(b);

        return APFXVectors::MapCache::instance().get(k.str(), [&]() -> APFXVectors::MapPtr {
            const APFXFlow::PairPtr p = j.tr.pair(a, b);
            std::shared_ptr<APFXVectors::Map> m = std::make_shared<APFXVectors::Map>();
            m->f = p->f01;
            Bytes A, B, ga, gb;
            hole(j, a, A, NULL);
            hole(j, b, B, NULL);
            shrink(A, j, m->f, ga);
            shrink(B, j, m->f, gb);
            APFXInpaint::behind(m->f, ga, j.pf);
            m->trust.resize( gb.size() );
            for (size_t i = 0; i < gb.size(); ++i) { m->trust[i] = gb[i] ? 0.f : 1.f; }

            return m;
        }, j.stop);
    }

    // the hole on the grid of the vectors
    static void shrink(const Bytes& in, const Job& j, const APFXFlow::Field& f, Bytes& out)
    {
        const int s = (int)f.scale;
        out.assign( (size_t)f.w * f.h, 0 );
        for (int y = 0; y < j.H; ++y) {
            unsigned char* o = &out[(size_t)std::min(f.h - 1, y / s) * f.w];
            const unsigned char* q = &in[(size_t)y * j.W];
            for (int x = 0; x < j.W; ++x) { o[std::min(f.w - 1, x / s)] |= q[x]; }
        }
    }

    // where the pixels of a part of frame t are in other frames
    struct Way
    {
        int gx, gy, gw, gh, s;          // the part, on the grid of the vectors
        APFXFlow::Field f;              // grid pixels
        double at;                      // frame it has come to
        Plane light;                    // change of the colours (encoded), on a grid 8 times smaller than the part
        // window position of a window pixel
        void go(float x, float y, float* X, float* Y) const
        {
            float u, v;
            f.atImage( x - gx * s, y - gy * s, &u, &v );
            *X = x + u;
            *Y = y + v;
        }
    };

    Way start(Job& j, const Work& w, double t)
    {
        Way y;
        y.s = 1 << j.tr.level();
        int W = j.W, H = j.H;
        for (int i = 0; i < j.tr.level(); ++i) { W = (W + 1) / 2; H = (H + 1) / 2; }
        const int m = 32;
        y.gx = std::max(0, w.nx0 / y.s - m);
        y.gy = std::max(0, w.ny0 / y.s - m);
        y.gw = std::min(W, (w.nx1 + y.s - 1) / y.s + m) - y.gx;
        y.gh = std::min(H, (w.ny1 + y.s - 1) / y.s + m) - y.gy;
        y.f.resize(y.gw, y.gh, (float)y.s);
        y.at = t;

        return y;
    }

    APFXVectors::MapPtr step(Job& j, Way& y, double to)
    {
        halt(j);
        const APFXVectors::MapPtr m = next(j, y.at, to);
        j.pf([&](int a, int b) {
            for (int q = a; q < b; ++q) {
                for (int x = 0; x < y.gw; ++x) {
                    const size_t i = (size_t)q * y.gw + x;
                    float u, v;
                    m->f.sample(y.gx + x + y.f.u[i], y.gy + q + y.f.v[i], &u, &v);
                    y.f.u[i] += u;
                    y.f.v[i] += v;
                }
            }
        }, y.gh);
        y.at = to;

        return m;
    }

    // 1 = seen there
    static float seenAt(const APFXVectors::Map& m, float X, float Y, const Job& j)
    {
        if ( (X < 0.f) || (Y < 0.f) || (X > j.W - 1.f) || (Y > j.H - 1.f) ) {
            return 0.f;
        }
        const float is = 1.f / m.f.scale;

        return APFXFlow::bilMap(m.trust, m.f.w, m.f.h, (X + 0.5f) * is - 0.5f, (Y + 0.5f) * is - 0.5f);
    }

    // brightness of a frame on the grid of the vectors, kept in memory
    APFXFlow::Gray lowres(Job& j, double t)
    {
        const int L = j.tr.level();
        std::ostringstream k;
        k.precision(10);
        k << "small|" << t << '|' << j.win.x1 << ',' << j.win.y1 << ',' << j.win.x2 << ',' << j.win.y2 << '|' << j.scale << '|' << j.tr.content(_src, t, true);
        const APFXVectors::MapPtr m = APFXVectors::MapCache::instance().get(k.str(), [&]() -> APFXVectors::MapPtr {
            const APFXFlow::Gray& g = j.tr.frame(t)->pyramid(L + 2, j.pf)[L];
            std::shared_ptr<APFXVectors::Map> o = std::make_shared<APFXVectors::Map>();
            o->f.w = g.w;
            o->f.h = g.h;
            o->trust = g.d;

            return o;
        }, j.stop);
        APFXFlow::Gray g;
        g.w = m->f.w;
        g.h = m->f.h;
        g.d = m->trust;

        return g;
    }

    // corrects the way by comparing the two frames around the hole
    void settle(Job& j, Way& y, double t, const Bytes& here, const APFXVectors::Map& there)
    {
        const APFXFlow::Gray A = lowres(j, t), B = lowres(j, y.at);
        APFXFlow::Gray now, that, seen;
        now.resize(y.gw, y.gh);
        that = seen = now;
        for (int q = 0; q < y.gh; ++q) {
            for (int x = 0; x < y.gw; ++x) {
                const size_t i = (size_t)q * y.gw + x;
                const float X = y.gx + x + y.f.u[i], Y = y.gy + q + y.f.v[i];
                now.d[i] = A.at(y.gx + x, y.gy + q);
                that.d[i] = B.bil(X, Y);
                const bool in = (X >= 0.f) && (Y >= 0.f) && (X <= there.f.w - 1.f) && (Y <= there.f.h - 1.f);
                seen.d[i] = in && !here[(size_t)(y.gy + q) * there.f.w + y.gx + x] && (APFXFlow::bilMap(there.trust, there.f.w, there.f.h, X, Y) > 0.99f) ? 1.f : 0.f;
            }
        }
        APFXInpaint::align(y.f, now, that, seen, j.pf);
    }

    // how the light around the hole has changed since the other picture (encoded colours, at window positions)
    template <class Look>
    void light(const Job& j, const Work& w, const Bytes& here, const Way& y, const Look& look, Plane* out) const
    {
        const int S = 8, W = (w.w + S - 1) / S, H = (w.h + S - 1) / S;
        Plane q(W, H, 4);
        j.pf([&](int a, int b) {
            for (int r = a; r < b; ++r) {
                for (int x = 0; x < W; ++x) {
                    float* o = q.px(x, r);
                    const int cx = w.x0 + x * S, cy = w.y0 + r * S;
                    if ( (cx + S <= w.nx0) || (cy + S <= w.ny0) || (cx >= w.nx1) || (cy >= w.ny1) ) {
                        continue;
                    }
                    for (int k = 1; k < S; k += 3) {
                        for (int i = 1; i < S; i += 3) {
                            const int X = w.x0 + x * S + i, Y = w.y0 + r * S + k;
                            if ( (X >= w.x0 + w.w) || (Y >= w.y0 + w.h) || here[(size_t)Y * j.W + X] ) {
                                continue;
                            }
                            float px, py, c[3];
                            y.go( (float)X, (float)Y, &px, &py );
                            if ( !look(px, py, c) ) {
                                continue;
                            }
                            const float* s = w.p.px(X - w.x0, Y - w.y0);
                            for (int m = 0; m < 3; ++m) { o[m] += s[m] - c[m]; }
                            o[3] += 1.f;
                        }
                    }
                }
            }
        }, H);
        // cells that differ much from the middle: something moves there
        std::vector<float> v[3];
        for (int i = 0; i < W * H; ++i) { if (q.d[i * 4 + 3] > 0.f) { for (int m = 0; m < 3; ++m) { q.d[i * 4 + m] /= q.d[i * 4 + 3]; v[m].push_back(q.d[i * 4 + m]); } } }
        *out = Plane(W, H, 3);
        if (v[0].size() < 8) {
            return;
        }
        float mid[3];
        for (int m = 0; m < 3; ++m) { std::nth_element( v[m].begin(), v[m].begin() + v[m].size() / 2, v[m].end() ); mid[m] = v[m][v[m].size() / 2]; }
        Bytes no( (size_t)W * H );
        for (int i = 0; i < W * H; ++i) {
            float d = 0.f;
            for (int m = 0; m < 3; ++m) { d = std::max( d, std::fabs(q.d[i * 4 + m] - mid[m]) ); }
            no[i] = (q.d[i * 4 + 3] <= 0.f) || (d > 0.12f);
        }
        Plane c(W, H, 3), k;
        for (int i = 0; i < W * H; ++i) { for (int m = 0; m < 3; ++m) { c.d[i * 3 + m] = q.d[i * 4 + m]; } }
        APFXInpaint::softKnown(c, no, 2, k, j.pf);
        for (int i = 0; i < W * H; ++i) {
            const float g = std::min(1.f, 2.f * k.d[i * 4 + 3]);
            for (int m = 0; m < 3; ++m) { k.d[i * 4 + m] *= g; }
            k.d[i * 4 + 3] = g;
        }
        *out = APFXOps::pullPush(std::move(k), 32, j.pf);
    }

    static void finish(Work& w, const std::vector<unsigned char>& done, const ParallelFor& pf)
    {
        for (size_t i = 0; i < done.size(); ++i) { if (done[i]) { w.H.in[i] = 0; } }
        w.H.build(pf);
    }

    // the real background, from the frames where it is seen
    void fromOthers(Job& j, Work& w, double t, const Values& v, const Bytes& in)
    {
        const OfxRangeD all = _src->getFrameRange();
        const int n = (int)w.H.list.size(), S = 3;
        if (!n) {
            return;
        }
        struct Sample { float c[3], k; };
        std::vector<Sample> got( (size_t)n * S );
        std::vector<unsigned char> count(n, 0);
        Bytes here;
        {
            APFXFlow::Field g;
            const Way y = start(j, w, t);
            int W = j.W, H = j.H;
            for (int i = 0; i < j.tr.level(); ++i) { W = (W + 1) / 2; H = (H + 1) / 2; }
            g.w = W;
            g.h = H;
            g.scale = (float)y.s;
            shrink(in, j, g, here);
        }
        Way way[2] = { start(j, w, t), start(j, w, t) };
        size_t enough = 0;
        for (int k = 1; k <= v.range && enough < (size_t)n; ++k) {
            for (int d = 0; d < 2 && enough < (size_t)n; ++d) {
                const double to = d ? t - k : t + k;
                if ( (to < all.min) || (to > all.max) ) {
                    continue;
                }
                Way& y = way[d];
                const APFXVectors::MapPtr m = step(j, y, to);
                int fresh = 0, more = 0;
                for (int i = 0; i < n; ++i) {
                    if (count[i] >= S) {
                        continue;
                    }
                    float X, Y;
                    y.go( (float)(w.x0 + w.H.list[i] % w.w), (float)(w.y0 + w.H.list[i] / w.w), &X, &Y );
                    if (seenAt(*m, X, Y, j) > 0.99f) { ++more; fresh += count[i] == 0; }
                }
                if ( (fresh < 1 + n / 1000) && (more < 1 + n / 8) ) {
                    continue;
                }
                settle(j, y, t, here, *m);
                Plane q;
                APFXFlowOfx::fetchPlane(_src, to, j.win, 3, q);
                const auto look = [&](float X, float Y, float* c) {
                    if (seenAt(*m, X, Y, j) <= 0.99f) {
                        return false;
                    }
                    APFXFlow::samplePlane(q, X, Y, 1, c);
                    for (int i = 0; i < 3; ++i) { c[i] = APFXInpaint::encode(c[i]); }

                    return true;
                };
                Plane L;
                if (v.light > 0.) {
                    light(j, w, in, y, look, &L);
                }
                const float amount = (float)v.light, power = 1.f / (1.f + 0.15f * k);
                APFXInpaint::each(w.H.list, j.pf, [&](int a, int b) {
                    for (int i = a; i < b; ++i) {
                        if (count[i] >= S) {
                            continue;
                        }
                        const int x = w.H.list[i] % w.w, r = w.H.list[i] / w.w;
                        float X, Y;
                        Sample& s = got[(size_t)i * S + count[i]];
                        y.go( (float)(w.x0 + x), (float)(w.y0 + r), &X, &Y );
                        if ( !look(X, Y, s.c) ) {
                            continue;
                        }
                        if ( !L.d.empty() ) {
                            float c[3];
                            APFXFlow::samplePlane(L, (x + 0.5f) / 8.f - 0.5f, (r + 0.5f) / 8.f - 0.5f, 0, c);
                            for (int e = 0; e < 3; ++e) { s.c[e] += c[e] * amount; }
                        }
                        s.k = power;
                        ++count[i];
                    }
                });
                enough = 0;
                for (int i = 0; i < n; ++i) { enough += count[i] >= S; }
            }
        }
        std::vector<unsigned char> done(w.H.in.size(), 0);
        for (int i = 0; i < n; ++i) {
            if (!count[i]) {
                continue;
            }
            const Sample* s = &got[(size_t)i * S];
            const int c = count[i];
            // the one the others agree with; the ones that differ from it are left out
            int mid = 0;
            float best = 1e30f;
            for (int a = 0; a < c; ++a) {
                float d = 0.f;
                for (int b = 0; b < c; ++b) { for (int e = 0; e < 3; ++e) { d += std::fabs(s[a].c[e] - s[b].c[e]); } }
                d /= s[a].k;
                if (d < best) { best = d; mid = a; }
            }
            float o[3] = { 0.f, 0.f, 0.f }, sw = 0.f, s2 = 0.f;
            for (int a = 0; a < c; ++a) {
                float d = 0.f;
                for (int e = 0; e < 3; ++e) { d = std::max( d, std::fabs(s[a].c[e] - s[mid].c[e]) ); }
                const float k = s[a].k * std::max(a == mid ? 1.f : 0.f, 1.f - d / 0.12f);
                for (int e = 0; e < 3; ++e) { o[e] += k * s[a].c[e]; }
                sw += k;
                s2 += k * k;
            }
            const int p = w.H.list[i];
            for (int e = 0; e < 3; ++e) { w.p.d[(size_t)p * 3 + e] = o[e] / sw; }
            w.grain[p] = 0.8f * s2 / (sw * sw);
            w.kind[p] = 1;
            done[p] = 1;
        }
        finish(w, done, j.pf);
    }

    // the fill of the reference frame, moved with the surface
    void fromReference(Job& j, Work& w, double t, const Values& v, const Bytes& in)
    {
        if ( w.H.list.empty() ) {
            return;
        }
        const double ref = v.ref;
        const PlanePtr F = filled(j, ref);
        Way y = start(j, w, t);
        Bytes here;
        const double dir = ref > t ? 1. : -1.;
        APFXVectors::MapPtr m;
        const int n = (int)std::floor(std::fabs(ref - t) + 0.5);
        for (int k = 1; k <= n; ++k) {
            m = step(j, y, t + dir * k);
            if ( here.empty() ) {
                shrink(in, j, m->f, here);
            }
            if ( (k == n) || (k % 8 == 0) ) {
                // behind the hole: from the whole way around it, not from many small guesses one after the other
                Bytes cov( (size_t)y.gw * y.gh );
                for (int q = 0; q < y.gh; ++q) { for (int x = 0; x < y.gw; ++x) { cov[(size_t)q * y.gw + x] = here[(size_t)(y.gy + q) * m->f.w + y.gx + x]; } }
                APFXInpaint::behind(y.f, cov, j.pf);
                settle(j, y, t, here, *m);
                APFXInpaint::behind(y.f, cov, j.pf);
            }
        }
        const auto look = [&](float X, float Y, float* c) {
            if ( (X < 0.f) || (Y < 0.f) || (X > j.W - 1.f) || (Y > j.H - 1.f) ) {
                return false;
            }
            APFXFlow::samplePlane(*F, X, Y, 1, c);

            return true;
        };
        const auto real = [&](float X, float Y, float* c) { return (seenAt(*m, X, Y, j) > 0.99f) && look(X, Y, c); };
        Plane L;
        if (v.light > 0.) {
            light(j, w, in, y, real, &L);
        }
        std::vector<unsigned char> done(w.H.in.size(), 0);
        APFXInpaint::each(w.H.list, j.pf, [&](int a, int b) {
            for (int i = a; i < b; ++i) {
                const int p = w.H.list[i], x = p % w.w, r = p / w.w;
                float X, Y, c[3];
                y.go( (float)(w.x0 + x), (float)(w.y0 + r), &X, &Y );
                if ( !look(X, Y, c) ) {
                    continue;
                }
                if ( !L.d.empty() ) {
                    float g[3];
                    APFXFlow::samplePlane(L, (x + 0.5f) / 8.f - 0.5f, (r + 0.5f) / 8.f - 0.5f, 0, g);
                    for (int e = 0; e < 3; ++e) { c[e] += g[e] * (float)v.light; }
                }
                std::memcpy(w.p.px(x, r), c, 12);
                w.kind[p] = seenAt(*m, X, Y, j) > 0.99f ? 1 : 2;
                done[p] = 1;
            }
        });
        std::vector<int> moved;
        for (size_t i = 0; i < done.size(); ++i) { if (done[i]) { moved.push_back( (int)i ); } }
        finish(w, done, j.pf);
        // its grain stands still on the surface: out, the grain of this frame comes later
        if (v.grain > 0.) {
            APFXInpaint::Grain G;
            G.measure(w.p, whole(w), j.pf);
            APFXInpaint::calm(w.p, moved, G.level, j.pf);
            for (size_t i = 0; i < moved.size(); ++i) { w.grain[moved[i]] = G.level > 0.f ? 0.1f : 1.f; }
        } else {
            for (size_t i = 0; i < moved.size(); ++i) { w.grain[moved[i]] = 1.f; }
        }
    }

    static Hole whole(const Work& w)
    {
        Hole h;
        h.w = w.w;
        h.h = w.h;
        h.in.assign( (size_t)w.w * w.h, 0 );
        h.list = w.all;
        for (size_t i = 0; i < w.all.size(); ++i) { h.in[w.all[i]] = 1; }

        return h;
    }

    // 3x3 matrix that takes (0, 0) (w, 0) (w, h) (0, h) to the corners
    static bool corners(const double* x, const double* y, double w, double h, double* M)
    {
        const double u[4] = { 0., w, w, 0. }, v[4] = { 0., 0., h, h };
        double m[8 * 9];
        for (int i = 0; i < 4; ++i) {
            const double a[9] = { u[i], v[i], 1., 0., 0., 0., -u[i] * x[i], -v[i] * x[i], x[i] }, b[9] = { 0., 0., 0., u[i], v[i], 1., -u[i] * y[i], -v[i] * y[i], y[i] };
            std::copy(a, a + 9, m + i * 18);
            std::copy(b, b + 9, m + i * 18 + 9);
        }
        if ( !APFXInpaint::detail::solve(m, 8) ) {
            return false;
        }
        for (int i = 0; i < 8; ++i) { M[i] = m[i * 9 + 8]; }
        M[8] = 1.;

        return true;
    }

    static bool project(const double* M, double x, double y, double* X, double* Y)
    {
        const double q = M[6] * x + M[7] * y + M[8];
        if (q <= 1e-6) {
            return false;
        }
        *X = (M[0] * x + M[1] * y + M[2]) / q;
        *Y = (M[3] * x + M[4] * y + M[5]) / q;

        return true;
    }

    static void invert3(const double* m, double* o)
    {
        o[0] = m[4] * m[8] - m[5] * m[7]; o[1] = m[2] * m[7] - m[1] * m[8]; o[2] = m[1] * m[5] - m[2] * m[4];
        o[3] = m[5] * m[6] - m[3] * m[8]; o[4] = m[0] * m[8] - m[2] * m[6]; o[5] = m[2] * m[3] - m[0] * m[5];
        o[6] = m[3] * m[7] - m[4] * m[6]; o[7] = m[1] * m[6] - m[0] * m[7]; o[8] = m[0] * m[4] - m[1] * m[3];
        const double d = m[0] * o[0] + m[1] * o[3] + m[2] * o[6], k = std::fabs(d) > 1e-30 ? 1. / d : 0.;
        for (int i = 0; i < 9; ++i) { o[i] *= k; }
    }

    APFXInpaint::Smooth smoothOf(const Values& v, double scale) const
    {
        APFXInpaint::Smooth s;
        s.soft = (float)(v.smooth * scale);
        s.stretch = (float)std::max( 0., std::min(1., v.stretch) );
        s.angle = (float)(v.direction * APFXInpaint::kPi / 180.);

        return s;
    }

    APFXInpaint::Texture textureOf(const Job& j, const Values& v) const
    {
        APFXInpaint::Texture x;
        x.radius = std::max( 1, (int)std::lround( (v.patch - 1.) / 2. ) );
        x.reach = (float)(v.area * j.scale);
        x.quality = v.quality;
        x.stop = j.stop;

        return x;
    }

    // copies on a flat surface seen at an angle: it is laid flat, filled, and put back
    void flat(Job& j, Work& w, const Values& v, const Bytes& allowed)
    {
        double x[4], y[4], M[9], I[9];
        for (int i = 0; i < 4; ++i) {
            x[i] = v.cx[i] * j.scale - j.win.x1 - w.x0 - 0.5;
            y[i] = v.cy[i] * j.scale - j.win.y1 - w.y0 - 0.5;
        }
        const auto side = [&](int a, int b) { return std::sqrt( (x[a] - x[b]) * (x[a] - x[b]) + (y[a] - y[b]) * (y[a] - y[b]) ); };
        double sw = std::max( side(0, 1), side(2, 3) ), sh = std::max( side(1, 2), side(3, 0) );
        if ( (sw < 24.) || (sh < 24.) || !corners(x, y, sw - 1., sh - 1., M) ) {
            return;
        }
        // as fine as the picture is where the hole is
        invert3(M, I);
        double fx = 1., fy = 1.;
        for (size_t n = 0; n < w.H.list.size(); n += 1 + w.H.list.size() / 500) {
            const double c = w.H.list[n] % w.w, r = w.H.list[n] / w.w;
            double a[3], b[3];
            if ( project(I, c, r, a, b) && project(I, c + 1., r, a + 1, b + 1) && project(I, c, r + 1., a + 2, b + 2) && (a[0] >= 0.) && (b[0] >= 0.) && (a[0] <= sw) && (b[0] <= sh) ) {
                fx = std::max( fx, 1. / std::max( 0.2, std::hypot(a[1] - a[0], a[2] - a[0]) ) );
                fy = std::max( fy, 1. / std::max( 0.2, std::hypot(b[1] - b[0], b[2] - b[0]) ) );
            }
        }
        const double lim = 2400.;
        sw = std::min(lim, sw * fx);
        sh = std::min(lim, sh * fy);
        const int W = (int)std::ceil(sw), H = (int)std::ceil(sh);
        if ( (W < 24) || (H < 24) || !corners(x, y, W - 1., H - 1., M) ) {
            return;
        }
        invert3(M, I);
        Plane q(W, H, 3);
        Hole K;
        K.w = W;
        K.h = H;
        K.in.assign( (size_t)W * H, 0 );
        Bytes ok( (size_t)W * H, 0 );
        Plane k4(W, H, 4);
        for (int r = 0; r < H; ++r) {
            for (int c = 0; c < W; ++c) {
                double X, Y;
                const size_t i = (size_t)r * W + c;
                if ( !project(M, c, r, &X, &Y) || (X < 0.) || (Y < 0.) || (X > w.w - 1.) || (Y > w.h - 1.) ) {
                    continue;
                }
                const int ix = std::min(w.w - 2, (int)X), iy = std::min(w.h - 2, (int)Y);
                bool in = false, al = true;
                for (int e = 0; e < 4; ++e) {
                    const size_t z = (size_t)(iy + (e >> 1)) * w.w + ix + (e & 1);
                    in = in || w.H.in[z];
                    al = al && allowed[z];
                }
                float o[3];
                APFXFlow::samplePlane(w.p, (float)X, (float)Y, 1, o);
                K.in[i] = in;
                ok[i] = al && !in;
                if (!in) { for (int e = 0; e < 3; ++e) { k4.d[i * 4 + e] = o[e]; } k4.d[i * 4 + 3] = 1.f; }
            }
        }
        const Plane base = APFXOps::pullPush(std::move(k4), 32, j.pf);
        q.d = base.d;
        K.build(j.pf);
        if ( K.list.empty() ) {
            return;
        }
        APFXInpaint::smoothFill(q, K, smoothOf(v, j.scale), j.pf);
        std::vector<int> from;
        if ( !APFXInpaint::textureFill(q, K, ok, textureOf(j, v), &from, j.pf) ) {
            return;
        }
        halt(j);
        APFXInpaint::join(q, K, from, 1.f, j.pf);
        std::vector<unsigned char> done(w.H.in.size(), 0);
        for (size_t n = 0; n < w.H.list.size(); ++n) {
            const int p = w.H.list[n], c = p % w.w, r = p / w.w;
            double X, Y;
            if ( !project(I, c, r, &X, &Y) || (X < 0.) || (Y < 0.) || (X > W - 1.) || (Y > H - 1.) ) {
                continue;
            }
            float o[3];
            APFXFlow::samplePlane(q, (float)X, (float)Y, 1, o);
            std::memcpy(&w.p.d[(size_t)p * 3], o, 12);
            w.grain[p] = 0.8f;
            w.kind[p] = 2;
            done[p] = 1;
            const int ix = (int)(X + 0.5), iy = (int)(Y + 0.5), f = from[(size_t)iy * W + ix];
            if (f >= 0) {
                double sx, sy;
                if ( project(M, f % W + X - ix, f / W + Y - iy, &sx, &sy) ) { w.mapx[p] = (float)(sx + w.x0); w.mapy[p] = (float)(sy + w.y0); }
            }
        }
        finish(w, done, j.pf);
    }

    // everything for one frame. Returns false when there is nothing to fill
    bool make(Job& j, double t, const Values& v, bool useRef, const Bytes& in, const Plane& src, Work& w)
    {
        int x0 = j.W, y0 = j.H, x1 = -1, y1 = -1;
        for (int y = 0; y < j.H; ++y) {
            const unsigned char* q = &in[(size_t)y * j.W];
            int a = 0, b = j.W - 1;
            while ( (a < j.W) && !q[a] ) { ++a; }
            if (a == j.W) {
                continue;
            }
            while (!q[b]) { --b; }
            x0 = std::min(x0, a); x1 = std::max(x1, b); y0 = std::min(y0, y); y1 = std::max(y1, y);
        }
        if (x1 < 0) {
            return false;
        }
        w.nx0 = std::max(0, x0 - 72);
        w.ny0 = std::max(0, y0 - 72);
        w.nx1 = std::min(j.W, x1 + 73);
        w.ny1 = std::min(j.H, y1 + 73);
        const bool tex = v.fill == eFillTexture, persp = tex && v.persp;
        const int m = std::max( 72, tex ? (int)(v.area * j.scale) : 0 );
        x0 -= m; y0 -= m; x1 += m; y1 += m;
        if (persp) {
            for (int i = 0; i < 4; ++i) {
                const int X = (int)(v.cx[i] * j.scale) - j.win.x1, Y = (int)(v.cy[i] * j.scale) - j.win.y1;
                x0 = std::min(x0, X - 2); x1 = std::max(x1, X + 2); y0 = std::min(y0, Y - 2); y1 = std::max(y1, Y + 2);
            }
        }
        w.x0 = std::max(0, x0);
        w.y0 = std::max(0, y0);
        w.w = std::min(j.W - 1, x1) - w.x0 + 1;
        w.h = std::min(j.H - 1, y1) - w.y0 + 1;
        const size_t n = (size_t)w.w * w.h;
        w.p.resize(w.w, w.h, 3);
        w.H.w = w.w;
        w.H.h = w.h;
        w.H.in.resize(n);
        j.pf([&](int a, int b) {
            for (int y = a; y < b; ++y) {
                for (int x = 0; x < w.w; ++x) {
                    const float* s = src.px(x + w.x0, y + w.y0);
                    float* d = w.p.px(x, y);
                    const unsigned char q = in[(size_t)(y + w.y0) * j.W + x + w.x0];
                    w.H.in[(size_t)y * w.w + x] = q;
                    for (int c = 0; c < 3; ++c) { d[c] = q || !std::isfinite(s[c]) ? 0.f : APFXInpaint::encode(s[c]); }
                }
            }
        }, w.h);
        w.H.build(j.pf);
        w.all = w.H.list;
        w.grain.assign(n, 0.f);
        w.kind.assign(n, 0);
        w.mapx.assign(n, -1.f);
        w.mapy.assign(n, -1.f);
        if (w.all.size() == n) {
            return true;            // nothing is known
        }
        if (v.others) {
            fromOthers(j, w, t, v, in);
        }
        if ( useRef && v.follow && (t != v.ref) ) {
            fromReference(j, w, t, v, in);
        }
        if ( w.H.list.empty() ) {
            return true;
        }
        halt(j);
        for (size_t i = 0; i < w.H.list.size(); ++i) { w.kind[w.H.list[i]] = 2; }
        Bytes allowed(n, 1);
        if ( tex && _from->isConnected() ) {
            Plane q;
            APFXFlowOfx::fetchPlane(_from, t, j.win, 1, q);
            for (int y = 0; y < w.h; ++y) { for (int x = 0; x < w.w; ++x) { allowed[(size_t)y * w.w + x] = q.px(x + w.x0, y + w.y0)[0] > 0.5f; } }
        }
        if (persp) {
            flat(j, w, v, allowed);
        }
        if ( w.H.list.empty() ) {
            return true;
        }
        APFXInpaint::smoothFill(w.p, w.H, smoothOf(v, j.scale), j.pf);
        if (tex) {
            halt(j);
            std::vector<int> from;
            if ( APFXInpaint::textureFill(w.p, w.H, allowed, textureOf(j, v), &from, j.pf) ) {
                halt(j);
                APFXInpaint::join(w.p, w.H, from, 1.f, j.pf);
                for (size_t i = 0; i < w.H.list.size(); ++i) {
                    const int p = w.H.list[i];
                    if (from[p] >= 0) {
                        w.grain[p] = 1.f;
                        w.mapx[p] = (float)(from[p] % w.w + w.x0);
                        w.mapy[p] = (float)(from[p] / w.w + w.y0);
                    }
                }
            }
        }

        return true;
    }

    // the reference frame without the hole (encoded), kept in memory
    PlanePtr filled(Job& j, double ref)
    {
        const Values v = values(ref);
        std::ostringstream k;
        k.precision(10);
        k << ref << '|' << j.win.x1 << ',' << j.win.y1 << ',' << j.win.x2 << ',' << j.win.y2 << '|' << j.scale << '|' << j.tr.content(_src, ref, true) << '|' << holeKey(ref) << '|'
          << APFXVectorsOfx::contentKey(_from) << '|' << v.fill << ',' << v.quality << ',' << v.patch << ',' << v.area << ',' << v.smooth << ',' << v.stretch << ',' << v.direction << ','
          << v.others << ',' << v.range << ',' << v.light << ',' << v.persp;
        for (int i = 0; i < 4; ++i) { k << ',' << v.cx[i] << ',' << v.cy[i]; }
        // hosts that do not tell what is connected: the matte itself
        if ( _matte->isConnected() && APFXVectorsOfx::contentKey(_matte).empty() ) {
            k << '|' << j.tr.frame(ref)->whash;
        }
        if ( _from->isConnected() && APFXVectorsOfx::contentKey(_from).empty() ) {
            Plane q;
            APFXFlowOfx::fetchPlane(_from, ref, j.win, 1, q);
            APFXFlow::Gray g;
            g.w = q.w;
            g.h = q.h;
            g.d.swap(q.d);
            k << '|' << APFXFlow::hashGray(g);
        }
        Filled& store = Filled::instance();
        std::unique_lock<std::mutex> l(store.making, std::defer_lock);
        while ( !l.try_lock() ) {
            if (PlanePtr p = store.get( k.str() )) {
                return p;
            }
            halt(j);
            std::this_thread::sleep_for( std::chrono::milliseconds(2) );
        }
        if (PlanePtr p = store.get( k.str() )) {
            return p;
        }
        Plane src;
        APFXFlowOfx::fetchPlane(_src, ref, j.win, 3, src);
        Bytes in;
        hole(j, ref, in, NULL);
        Work w;
        const bool any = make(j, ref, v, false, in, src, w);
        std::shared_ptr<Plane> p = std::make_shared<Plane>(std::move(src));
        for (size_t i = 0; i < p->d.size(); ++i) { p->d[i] = std::isfinite(p->d[i]) ? APFXInpaint::encode(p->d[i]) : 0.f; }
        if (any) {
            for (size_t i = 0; i < w.all.size(); ++i) { std::memcpy(p->px(w.x0 + w.all[i] % w.w, w.y0 + w.all[i] / w.w), &w.p.d[(size_t)w.all[i] * 3], 12); }
        }
        store.put(k.str(), p);

        return p;
    }

    // fine structure of another place, or of another picture
    void addDetail(Job& j, Work& w, double t, const Values& v, const Bytes& in, const Plane& src)
    {
        const int dx = (int)std::lround(v.dx * j.scale), dy = (int)std::lround(v.dy * j.scale), r = std::max( 1, (int)std::lround(v.detailSize * j.scale * 0.5) );
        const bool own = !_det->isConnected();
        Plane d;
        if (!own) {
            APFXFlowOfx::fetchPlane(_det, t, j.win, 3, d);
        }
        const Plane& s = own ? src : d;
        int x0 = w.w, y0 = w.h, x1 = 0, y1 = 0;
        for (size_t i = 0; i < w.all.size(); ++i) { const int x = w.all[i] % w.w, y = w.all[i] / w.w; x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
        const int m = 2 * r + 1, W = x1 - x0 + 1 + 2 * m, H = y1 - y0 + 1 + 2 * m, ox = w.x0 + x0 - m + dx, oy = w.y0 + y0 - m + dy;
        Plane q(W, H, 3);
        Bytes no( (size_t)W * H, 1 );
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const int X = x + ox, Y = y + oy;
                if ( (X < 0) || (Y < 0) || (X >= j.W) || (Y >= j.H) || ( own && in[(size_t)Y * j.W + X] ) ) {
                    continue;
                }
                no[(size_t)y * W + x] = 0;
                for (int c = 0; c < 3; ++c) { const float a = s.px(X, Y)[c]; q.px(x, y)[c] = std::isfinite(a) ? APFXInpaint::encode(a) : 0.f; }
            }
        }
        Plane b;
        APFXInpaint::softKnown(q, no, r, b, j.pf);
        for (size_t i = 0; i < w.all.size(); ++i) {
            const int x = w.all[i] % w.w - x0 + m, y = w.all[i] / w.w - y0 + m;
            if (!no[(size_t)y * W + x]) {
                for (int c = 0; c < 3; ++c) { w.p.d[(size_t)w.all[i] * 3 + c] += (float)v.detail * (q.px(x, y)[c] - b.px(x, y)[c]); }
            }
        }
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        std::unique_ptr<Image> dst( _dst->fetchImage(args.time) );
        if (!dst) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        const double t = args.time;
        const Values v = values(t);
        Job j;
        j.win = args.renderWindow;
        j.W = j.win.x2 - j.win.x1;
        j.H = j.win.y2 - j.win.y1;
        j.scale = args.renderScale.x;
        j.pf = APFXOfx::hostParallelFor();
        j.stop = [this]() { return abort(); };
        j.tr.plate = _src;
        j.tr.win = j.win;
        j.tr.scale = j.scale;
        j.tr.prm.detail = 0.5f;
        j.tr.pf = j.pf;
        j.tr.stop = j.stop;
        j.tr.hidden = [&](double f, Plane& m) {
            Bytes in;
            hole(j, f, in, NULL);
            m.resize(j.W, j.H, 1);
            for (size_t i = 0; i < in.size(); ++i) { m.d[i] = in[i] ? 1.f : 0.f; }
        };
        const int output = _output->getValueAtTime(t);
        try {
            Plane src, show;
            APFXFlowOfx::fetchPlane(_src, t, j.win, 4, src);
            Bytes in;
            hole(j, t, in, &show);
            Work w;
            const bool any = make(j, t, v, true, in, src, w);
            if ( any && ( (output == eOutResult) || (output == eOutFill) ) ) {
                if (v.detail > 0.) {
                    addDetail(j, w, t, v, in, src);
                }
                bool need = false;
                for (size_t i = 0; i < w.all.size() && !need; ++i) { need = w.grain[w.all[i]] < 0.99f; }
                if ( need && (v.grain > 0.) && (w.all.size() < (size_t)w.w * w.h) ) {
                    const Hole H = whole(w);
                    APFXInpaint::Grain G;
                    G.measure(w.p, H, j.pf);
                    APFXInpaint::addGrain(w.p, H, G, w.grain, (float)v.grain, (uint32_t)( (long long)std::floor(t + 0.5) * 7919 + 13 ), j.pf);
                }
            }
            // the plane that goes out
            Plane o;
            if (output == eOutResult) {
                o = std::move(src);
            } else {
                o.resize(j.W, j.H, 4);
                if (output == eOutSTMap) {
                    for (int y = 0; y < j.H; ++y) { for (int x = 0; x < j.W; ++x) { float* d = o.px(x, y); d[0] = (x + 0.5f) / j.W; d[1] = (y + 0.5f) / j.H; d[3] = 1.f; } }
                }
            }
            if (any) {
                bool ch[4];
                APFXOfx::OutputArgs oa;
                _std.get(t, oa);
                for (int c = 0; c < 4; ++c) { ch[c] = oa.proc[c]; }
                APFXInpaint::each(w.all, j.pf, [&](int a, int b) {
                    for (int n = a; n < b; ++n) {
                        const int p = w.all[n], x = p % w.w + w.x0, y = p / w.w + w.y0;
                        float* d = o.px(x, y);
                        const float k = show.px(x, y)[0] * (float)v.mix;
                        const float* c = &w.p.d[(size_t)p * 3];
                        if (output == eOutResult) {
                            for (int e = 0; e < 3; ++e) { if (ch[e]) { const float f = APFXInpaint::decode(c[e]); d[e] = std::isfinite(d[e]) && (k < 1.f) ? d[e] + (f - d[e]) * k : f; } }
                            if (ch[3]) { d[3] += (1.f - d[3]) * k; }
                        } else if (output == eOutFill) {
                            for (int e = 0; e < 3; ++e) { d[e] = APFXInpaint::decode(c[e]) * k; }
                            d[3] = k;
                        } else if (output == eOutSTMap) {
                            if (w.mapx[p] >= 0.f) { d[0] = (w.mapx[p] + 0.5f) / j.W; d[1] = (w.mapy[p] + 0.5f) / j.H; }
                        } else {
                            d[0] = w.kind[p] == 1 ? 1.f : 0.f;
                            d[1] = w.kind[p] == 2 ? 1.f : 0.f;
                            d[3] = 1.f;
                        }
                    }
                });
            }
            APFXVectorsOfx::writePlane(dst.get(), args.renderWindow, o);
        } catch (const APFXVectors::Aborted&) {
            // the host stopped the render: the picture is not used
        }
    }

    Clip* _dst;
    Clip* _src;
    Clip* _matte;
    Clip* _det;
    Clip* _from;
    ChoiceParam* _fill;
    ChoiceParam* _quality;
    DoubleParam* _patch;
    DoubleParam* _area;
    DoubleParam* _smooth;
    DoubleParam* _stretch;
    DoubleParam* _direction;
    BooleanParam* _others;
    IntParam* _range;
    BooleanParam* _follow;
    IntParam* _ref;
    PushButtonParam* _toCurrent;
    DoubleParam* _light;
    BooleanParam* _persp;
    Double2DParam* _corner[4];
    DoubleParam* _detail;
    DoubleParam* _detailSize;
    Double2DParam* _offset;
    DoubleParam* _grain;
    DoubleParam* _grow;
    DoubleParam* _soft;
    BooleanParam* _invert;
    DoubleParam* _mix;
    ChoiceParam* _output;
    APFXOfx::StdParams _std;
};

mDeclarePluginFactory(APFXInpaintFactory, {}, {});

void
APFXInpaintFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "Inpaint",
                            "APFX Inpaint: removes what is under a matte: markers, wires, blemishes, objects.\n"
                            "The matte comes from the matte input (alpha), or from the alpha of the source when nothing is connected.\n"
                            "smooth: for markers, wires and skin; lines and edges go on through the hole. texture: rebuilds brick, grass, stone, cloth from the rest of the picture.\n"
                            "use other frames: takes the real background from the frames where it is not covered. "
                            "follow one frame: fills one frame and keeps that fill on the surface, so nothing flickers.\n"
                            "The grain of the plate is put on the fill.");
    desc.setPluginGrouping("Filter");
    desc.setTemporalClipAccess(true);
}

DoubleParamDescriptor*
number(ImageEffectDescriptor& desc, PageParamDescriptor* page, const char* name, const char* label, const char* hint, double def, double hi, double rmax)
{
    return APFXOfx::defineDouble(desc, page, name, label, hint, def, 0., hi, 0., rmax);
}

void
APFXInpaintFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, false, "The plate.")->setTemporalClipAccess(true);
    const char* names[3][3] = { { "Matte", "matte", "What is removed: its alpha. Without it the alpha of the source is used. It has to cover the soft edge too." }, { "Detail", "detail", "Fine structure for the fill comes from this picture (detail above 0)." }, { "CopyFrom", "copy from", "White = where the texture may be copied from (fill: texture)." } };
    for (int i = 0; i < 3; ++i) {
        ClipDescriptor* c = desc.defineClip(names[i][0]);
        c->setLabel(names[i][1]);
        c->setHint(names[i][2]);
        c->addSupportedComponent(ePixelComponentRGBA);
        c->addSupportedComponent(ePixelComponentRGB);
        c->addSupportedComponent(ePixelComponentAlpha);
        c->setTemporalClipAccess(true);
        c->setSupportsTiles(false);
        c->setOptional(true);
        c->setIsMask(false);
    }
    {
        ClipDescriptor* c = desc.defineClip(kOfxImageEffectOutputClipName);
        c->addSupportedComponent(ePixelComponentRGBA);
        c->setSupportsTiles(false);
    }
    PageParamDescriptor* page = desc.definePageParam("Inpaint");
    APFXOfx::defineChannels(desc, page, false);
    number(desc, page, "grow", "grow matte", "Makes the matte larger, in pixels. The matte has to cover all of the object, with its soft edge and its blur.", 0., 20., 1000.);
    number(desc, page, "softEdge", "soft edge", "Soft border outside the matte, in pixels.", 0., 20., 1000.);
    APFXOfx::divider( APFXOfx::defineBool(desc, page, "invertMatte", "invert matte", "Fills where the matte is black.", false) );
    {
        ChoiceParamDescriptor* p = desc.defineChoiceParam("fill");
        p->setLabel("fill");
        p->setHint("smooth: fast; markers, wires, skin, sky. Lines and edges go on through the hole.\n"
                   "texture: copies fitting parts of the picture and joins them without seams.");
        p->appendOption("smooth");
        p->appendOption("texture");
        p->setDefault(eFillSmooth);
        p->setAnimates(false);
        page->addChild(*p);
    }
    number(desc, page, "smoothness", "smoothness", "Blur of the border that the colours of the smooth fill come from, in pixels. Higher: calmer, less detail at the edge.", 0., 20., 500.);
    number(desc, page, "stretch", "stretch", "0 = the directions are found in the picture, 1 = the colours are only pulled along 'direction'.", 0., 1., 1.);
    APFXOfx::divider( APFXOfx::defineDouble(desc, page, "direction", "direction", "Direction of the stretch, in degrees: 0 = left and right, 90 = up and down.", 0., -180., 180.) );
    {
        ChoiceParamDescriptor* p = desc.defineChoiceParam("quality");
        p->setLabel("quality");
        p->setHint("How long the texture fill searches. With 'follow one frame' only one frame is filled: high costs nothing there.");
        p->appendOption("quick");
        p->appendOption("normal");
        p->appendOption("high");
        p->setDefault(1);
        p->setAnimates(false);
        page->addChild(*p);
    }
    APFXOfx::defineDouble(desc, page, "patchSize", "patch size", "Size of the parts that are compared, in pixels: larger keeps bigger shapes together, smaller fits better into little space.", 7., 3., 9., 3., 9.);
    number(desc, page, "searchArea", "search area", "How far from the hole the texture may come from, in pixels. The copy from input limits it to a painted area (white).", 400., 1000., 10000.);
    {
        BooleanParamDescriptor* p = APFXOfx::defineBool(desc, page, "perspective", "surface in perspective",
                                                        "Put the four corners on a flat surface (wall, floor), in order around it. Inside it the texture follows the perspective.", false);
        (void)p;
    }
    const double at[4][2] = { { 0.3, 0.3 }, { 0.7, 0.3 }, { 0.7, 0.7 }, { 0.3, 0.7 } };
    const char* cn[4] = { "corner1", "corner2", "corner3", "corner4" };
    const char* cl[4] = { "corner 1", "corner 2", "corner 3", "corner 4" };
    for (int i = 0; i < 4; ++i) {
        Double2DParamDescriptor* p = desc.defineDouble2DParam(cn[i]);
        p->setLabel(cl[i]);
        p->setHint("Corner of the surface.");
        p->setDoubleType(eDoubleTypeXYAbsolute);
        p->setDefaultCoordinateSystem(eCoordinatesNormalised);
        p->setDefault(at[i][0], at[i][1]);
        p->setUseHostNativeOverlayHandle(true);
        p->setIsSecretAndDisabled(true);
        if (i == 3) {
            APFXOfx::divider(p);
        }
        page->addChild(*p);
    }
    APFXOfx::defineBool(desc, page, "otherFrames", "use other frames", "Takes the real background from frames where the object is somewhere else. What is never seen is filled as chosen above. "
                        "For objects that move against what is behind them.", false);
    {
        IntParamDescriptor* p = desc.defineIntParam("frameRange");
        p->setLabel("frames each side");
        p->setHint("How many frames before and after are looked at.");
        p->setDefault(20);
        p->setRange(1, 1000);
        p->setDisplayRange(1, 60);
        p->setAnimates(false);
        page->addChild(*p);
    }
    APFXOfx::defineBool(desc, page, "follow", "follow one frame", "Fills the reference frame and keeps that fill on the surface through the shot: no flicker. The settings at the reference frame count.", false);
    {
        IntParamDescriptor* p = desc.defineIntParam("referenceFrame");
        p->setLabel("reference frame");
        p->setHint("A frame where the fill looks good.");
        p->setDefault(0);
        p->setRange(-10000000, 10000000);
        p->setDisplayRange(1, 200);
        p->setAnimates(false);
        p->setLayoutHint(eLayoutHintNoNewLine, 8);
        page->addChild(*p);
    }
    {
        PushButtonParamDescriptor* p = desc.definePushButtonParam("setToCurrent");
        p->setLabel("set to current frame");
        p->setHint("The reference frame is the frame of the viewer.");
        page->addChild(*p);
    }
    APFXOfx::divider( number(desc, page, "matchLight", "match light", "Changes of light and colour between the frames are put on what comes from another frame. 0 = off, 1 = all of it.", 1., 1., 1.) );
    number(desc, page, "grain", "grain", "Grain of the plate on the fill: 1 = the same as around it, 0 = none.", 1., 2., 10.);
    number(desc, page, "detail", "detail", "Adds fine structure of another place of the source, or of the detail input. 0 = off.", 0., 1., 10.);
    number(desc, page, "detailSize", "detail size", "Structure up to this size is taken, in pixels.", 12., 50., 500.);
    {
        Double2DParamDescriptor* p = desc.defineDouble2DParam("detailOffset");
        p->setLabel("detail offset");
        p->setHint("How far away the detail is, in pixels.");
        p->setDefault(0., 0.);
        p->setDisplayRange(-500., -500., 500., 500.);
        APFXOfx::divider(p);
        page->addChild(*p);
    }
    number(desc, page, "mix", "mix", "0 = source, 1 = filled.", 1., 1., 1.);
    {
        ChoiceParamDescriptor* p = desc.defineChoiceParam("output");
        p->setLabel("output");
        p->setHint("fill only: the fill with alpha, to merge it yourself. STMap: where the texture fill copied every pixel from (32 bit, raw colours; without the light at the joins). "
                   "real or made: red = background that is seen in another frame, green = made up.");
        p->appendOption("result");
        p->appendOption("fill only");
        p->appendOption("STMap");
        p->appendOption("real or made");
        p->setDefault(eOutResult);
        p->setAnimates(false);
        page->addChild(*p);
    }
}

ImageEffect*
APFXInpaintFactory::createInstance(OfxImageEffectHandle h, ContextEnum)
{
    return new APFXInpaintPlugin(h);
}
} // anon namespace

static APFXInpaintFactory apfxInpaintFactory(kPluginIdentifier, 1, 0);
mRegisterPluginFactoryInstance(apfxInpaintFactory)
