/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// OFX side of the vector nodes: frames for the vectors, vectors read from a file, chains of vectors.

#ifndef APFX_VECTORSOFX_H
#define APFX_VECTORSOFX_H

#include <sstream>

#include "APFXFlowOfx.h"
#include "APFXVectors.h"

namespace APFXVectorsOfx {

using APFXFlow::Field;
using APFXFlow::FrameData;
using APFXFlow::PairFlows;
using APFXFlow::PairPtr;
using APFXFlow::Params;
using APFXOps::ParallelFor;
using APFXOps::Plane;
using APFXVectors::MapPtr;

// SOLVFX tells what a clip holds without rendering it: a text that changes when anything above it changes.
// Empty in other hosts
inline std::string
contentKey(const OFX::Clip* clip)
{
    if ( !clip || !clip->isConnected() ) {
        return std::string();
    }
    try {
        return clip->getPropertySet().propGetString("SolvfxClipPropContentKey", 0, false);
    } catch (...) {
        return std::string();
    }
}

inline std::string
hex(uint64_t h)
{
    char b[24];
    std::snprintf(b, sizeof(b), "%016llx", (unsigned long long)h);

    return b;
}

class Tracker
{
public:
    OFX::Clip* plate = NULL;
    OFX::Clip* matte = NULL;        // where to measure (white), optional
    std::function<void(double, Plane&)> hidden;     // instead of matte: 1 = do not measure here
    OFX::Clip* vectors = NULL;      // files of the MotionVectors node: used instead of measuring, optional
    OfxRectI win = { 0, 0, 0, 0 };
    double scale = 1.;              // render scale
    Params prm;
    bool lock = true;
    ParallelFor pf;
    std::function<bool()> stop;

    typedef std::shared_ptr<FrameData> FramePtr;

    FramePtr frame(double t)
    {
        const long long k = APFXFlowOfx::FrameStore::key(t);
        std::map<long long, FramePtr>::const_iterator it = _frames.find(k);
        if ( it != _frames.end() ) {
            return it->second;
        }
        FramePtr f = std::make_shared<FrameData>();
        {
            Plane p;
            APFXFlowOfx::fetchPlane(plate, t, win, 4, p);
            APFXFlowOfx::grayOf(p, *f);
        }
        if (hidden) {
            Plane m;
            hidden(t, m);
            APFXFlowOfx::weightsOf(m, false, *f);
        } else if ( matte && matte->isConnected() ) {
            Plane m;
            if ( APFXFlowOfx::fetchPlane(matte, t, win, 1, m) ) {
                APFXFlowOfx::weightsOf(m, true, *f);
            }
        }
        _frames[k] = f;

        return f;
    }

    void forget(double t) { _frames.erase( APFXFlowOfx::FrameStore::key(t) ); }

    bool fromFile() const { return vectors && vectors->isConnected(); }

    int level() const
    {
        return APFXFlow::finestLevel( prm.detail, APFXFlow::pyramidLevels(win.x2 - win.x1, win.y2 - win.y1) );
    }

    // vectors between two frames that are next to each other, both directions
    PairPtr pair(double a, double b)
    {
        if ( fromFile() ) {
            const bool ahead = b > a;
            std::shared_ptr<PairFlows> r = std::make_shared<PairFlows>();
            r->f01 = fileField(a, ahead);
            r->f10 = fileField(b, !ahead);

            return r;
        }
        FramePtr A = frame(a), B = frame(b);

        return APFXFlow::pairFlows(a, b, *A, *B, prm, 2, pf);
    }

    // where the pixels of frame t are in the reference frame
    MapPtr map(double t, double ref)
    {
        const int L = level();
        int w = win.x2 - win.x1, h = win.y2 - win.y1;
        for (int i = 0; i < L; ++i) {
            w = std::max(1, (w + 1) / 2);
            h = std::max(1, (h + 1) / 2);
        }
        if (t == ref) {
            return APFXVectors::identity( w, h, (float)(1 << L) );
        }
        APFXVectors::MapCache& cache = APFXVectors::MapCache::instance();
        const double dir = t > ref ? 1. : -1.;
        const int n = (int)std::floor(std::fabs(t - ref) + 0.5);
        // back to the last one that is known
        int k = n;
        MapPtr m;
        for (; k > 0; --k) {
            m = cache.peek( key(ref + dir * k, ref) );
            if (m) {
                break;
            }
        }
        if (!m) {
            m = APFXVectors::identity( w, h, (float)(1 << L) );
        }
        for (++k; k <= n; ++k) {
            if ( stop && stop() ) {
                throw APFXVectors::Aborted();
            }
            const double now = ref + dir * k, before = now - dir;
            const MapPtr last = m;
            m = cache.get(key(now, ref), [&]() -> MapPtr {
                const PairPtr p = pair(now, before);
                APFXVectors::Step s;
                s.smoothness = prm.smoothness;
                s.gpu = prm.gpu;
                s.lock = lock && plate && plate->isConnected();
                FramePtr a, r;
                if (s.lock) {
                    a = frame(now);
                    r = frame(ref);
                    const APFXFlow::Pyramid& pa = a->pyramid(L + 2, pf);
                    const APFXFlow::Pyramid& pr = r->pyramid(L + 2, pf);
                    s.now = &pa[L];
                    s.ref = &pr[L];
                    s.nowHalf = &pa[L + 1];
                    s.refHalf = &pr[L + 1];
                }

                return APFXVectors::step(*last, p->f01, p->f10, s, pf);
            }, stop);
            if (before != ref) {
                forget(before);
            }
        }

        return m;
    }

    // text for the content of a frame
    std::string content(const OFX::Clip* c, double t, bool image)
    {
        const std::string k = contentKey(c);
        if ( !k.empty() || !image ) {
            return k;
        }
        const FramePtr f = frame(t);

        return hex(f->hash) + hex(f->whash);
    }

private:
    // rg: motion to the next frame, ba: to the previous one, pixels of the full size
    Field fileField(double t, bool ahead)
    {
        Plane p;
        APFXFlowOfx::fetchPlane(vectors, t, win, 4, p);
        const int L = level();
        int w = p.w, h = p.h;
        for (int i = 0; i < L; ++i) {
            w = std::max(1, (w + 1) / 2);
            h = std::max(1, (h + 1) / 2);
        }
        const float s = (float)(1 << L), k = (float)scale / s;
        const int c = ahead ? 0 : 2;
        Field f;
        f.resize(w, h, s);
        pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < w; ++x) {
                    float v[4];
                    APFXFlow::samplePlane(p, (x + 0.5f) * s - 0.5f, (y + 0.5f) * s - 0.5f, 0, v);
                    f.u[(size_t)y * w + x] = v[c] * k;
                    f.v[(size_t)y * w + x] = v[c + 1] * k;
                }
            }
        }, h);

        return f;
    }

    std::string key(double t, double ref)
    {
        std::ostringstream o;
        o.precision(10);
        o << t << '|' << ref << '|' << win.x1 << ',' << win.y1 << ',' << win.x2 << ',' << win.y2 << '|' << scale << '|' << prm.detail << '|' << prm.smoothness
          << '|' << lock << '|' << content(plate, t, true) << '|' << content(plate, ref, true) << '|' << contentKey(matte);
        if ( fromFile() ) {
            std::string v = contentKey(vectors);
            if ( v.empty() ) {
                Plane p;
                APFXFlowOfx::fetchPlane(vectors, t, win, 4, p);
                uint64_t h = 14695981039346656037ULL;
                for (size_t i = 0; i < p.d.size(); i += 7) { h = (h ^ (uint64_t)(int64_t)(p.d[i] * 4096.f)) * 1099511628211ULL; }
                v = hex(h);
            }
            o << "|v" << v;
        }

        return o.str();
    }

    std::map<long long, FramePtr> _frames;
};

// both directions of a frame, complete (see bothWays). lo, hi: frames that exist
inline void
around(Tracker& tr, double t, double lo, double hi, Field* fwd, Field* bwd, std::vector<float>* seen)
{
    PairPtr n, p;
    if (t + 1. <= hi) {
        n = tr.pair(t, t + 1.);
    }
    if (t - 1. >= lo) {
        p = tr.pair(t, t - 1.);
    }
    if (!n && !p) {
        const int s = 1 << tr.level();
        fwd->resize( std::max(1, (tr.win.x2 - tr.win.x1) / s), std::max(1, (tr.win.y2 - tr.win.y1) / s), (float)s );
        *bwd = *fwd;
        if (seen) {
            seen->assign(fwd->u.size() * 2, 1.f);
        }

        return;
    }
    APFXVectors::bothWays(n.get(), p.get(), fwd, bwd, seen, tr.pf);
}

// writes a plane that covers the window
inline void
writePlane(OFX::Image* dst, const OfxRectI& win, const Plane& p)
{
    const int nc = dst->getPixelComponentCount();
    for (int y = win.y1; y < win.y2; ++y) {
        float* d = (float*)dst->getPixelAddress(win.x1, y);
        if (!d) {
            continue;
        }
        const float* s = p.px(0, y - win.y1);
        for (int x = win.x1; x < win.x2; ++x, d += nc, s += p.c) {
            if (nc == 1) {
                d[0] = s[p.c - 1];
            } else {
                for (int c = 0; c < nc; ++c) { d[c] = s[c]; }
            }
        }
    }
}
} // namespace APFXVectorsOfx

#endif // APFX_VECTORSOFX_H
