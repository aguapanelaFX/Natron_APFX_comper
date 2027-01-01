/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Long-range motion: where every pixel of a frame was in a reference frame, for paint and patches that stick to a
// surface (APFX VectorWarp). Own design:
//
//  - the vectors between neighbour frames are chained from the reference frame to the frame
//  - lock: after every step the reference picture is warped with the chain and compared with the frame itself; what is
//    left (a fraction of a pixel) is measured and corrected. Errors do not add up over the shot
//  - trust: per pixel, how well it still looks like the reference (brightness changes do not matter) and whether the
//    vectors agree forward and backward
//  - what can not be trusted (something in front, just uncovered, out of the frame) moves like the surface around it,
//    and the lock finds it again when it is visible

#ifndef APFX_VECTORS_H
#define APFX_VECTORS_H

#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include "APFXFlow.h"

namespace APFXVectors {

using APFXFlow::Field;
using APFXFlow::Gray;
using APFXOps::ParallelFor;
using APFXOps::Plane;

struct Aborted : public std::runtime_error { Aborted() : std::runtime_error("aborted") {} };

inline float
ramp(float a, float b, float x)
{
    const float t = std::max( 0.f, std::min(1.f, (x - a) / (b - a)) );

    return t * t * (3.f - 2.f * t);
}

// frame -> reference frame: pixel x of the frame is at x + (u, v) in the reference (pixels of the grid)
struct Map
{
    Field f;
    std::vector<float> trust;   // 0..1

    size_t bytes() const { return (f.u.size() * 2 + trust.size()) * sizeof(float); }
};
typedef std::shared_ptr<const Map> MapPtr;

// ---------------------------------------------------------------- helpers

// box blur of one channel, in place (radius in pixels, 'passes' times)
inline void
blur(std::vector<float>& m, int w, int h, int r, int passes, const ParallelFor& pf)
{
    if (r <= 0) {
        return;
    }
    std::vector<float> t( m.size() );
    for (int p = 0; p < passes; ++p) {
        pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                const float* s = &m[(size_t)y * w];
                float* d = &t[(size_t)y * w];
                float a = 0.f;
                for (int k = -r; k <= r; ++k) { a += s[std::max( 0, std::min(w - 1, k) )]; }
                const float n = 1.f / (2 * r + 1);
                for (int x = 0; x < w; ++x) {
                    d[x] = a * n;
                    a += s[std::min(w - 1, x + r + 1)] - s[std::max(0, x - r)];
                }
            }
        }, h);
        // columns, a strip at a time
        pf([&](int c0, int c1) {
            const float n = 1.f / (2 * r + 1);
            std::vector<float> a(c1 - c0, 0.f);
            const int W = c1 - c0;
            for (int k = -r; k <= r; ++k) {
                const float* s = &t[(size_t)std::max( 0, std::min(h - 1, k) ) * w + c0];
                for (int x = 0; x < W; ++x) { a[x] += s[x]; }
            }
            for (int y = 0; y < h; ++y) {
                float* d = &m[(size_t)y * w + c0];
                const float* in = &t[(size_t)std::min(h - 1, y + r + 1) * w + c0];
                const float* out = &t[(size_t)std::max(0, y - r) * w + c0];
                for (int x = 0; x < W; ++x) {
                    d[x] = a[x] * n;
                    a[x] += in[x] - out[x];
                }
            }
        }, w);
    }
}

// values where the weight is low come from around them (pull-push pyramid). a, b: channels; k: weights 0..1
inline void
fillWeak(std::vector<float>& a, std::vector<float>& b, const std::vector<float>& k, int w, int h, const ParallelFor& pf)
{
    struct Level { int w, h; std::vector<float> a, b, k; };
    std::vector<Level> L(1);
    L[0].w = w;
    L[0].h = h;
    L[0].k = k;
    L[0].a.resize( a.size() );
    L[0].b.resize( b.size() );
    for (size_t i = 0; i < k.size(); ++i) {
        L[0].a[i] = a[i] * k[i];
        L[0].b[i] = b[i] * k[i];
    }
    while ( (L.back().w > 1) || (L.back().h > 1) ) {
        const Level& s = L.back();
        Level d;
        d.w = (s.w + 1) / 2;
        d.h = (s.h + 1) / 2;
        const size_t n = (size_t)d.w * d.h;
        d.a.resize(n); d.b.resize(n); d.k.resize(n);
        pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < d.w; ++x) {
                    float A = 0.f, B = 0.f, K = 0.f;
                    for (int j = 0; j < 2; ++j) {
                        for (int i = 0; i < 2; ++i) {
                            const int X = 2 * x + i, Y = 2 * y + j;
                            if ( (X < s.w) && (Y < s.h) ) {
                                const size_t q = (size_t)Y * s.w + X;
                                A += s.a[q]; B += s.b[q]; K += s.k[q];
                            }
                        }
                    }
                    // weights saturate: a level that has enough does not ask the coarser one
                    const float g = K > 1.f ? 1.f / K : 1.f;
                    const size_t q = (size_t)y * d.w + x;
                    d.a[q] = A * g; d.b[q] = B * g; d.k[q] = K * g;
                }
            }
        }, d.h);
        L.push_back(d);
    }
    for (size_t l = L.size() - 1; l-- > 0; ) {
        Level& d = L[l];
        const Level& s = L[l + 1];
        pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < d.w; ++x) {
                    const size_t q = (size_t)y * d.w + x;
                    const float m = 1.f - d.k[q];
                    if (m <= 0.f) {
                        continue;
                    }
                    const float X = (x + 0.5f) * 0.5f - 0.5f, Y = (y + 0.5f) * 0.5f - 0.5f;
                    d.a[q] += m * APFXFlow::bilMap(s.a, s.w, s.h, X, Y);
                    d.b[q] += m * APFXFlow::bilMap(s.b, s.w, s.h, X, Y);
                    d.k[q] += m * APFXFlow::bilMap(s.k, s.w, s.h, X, Y);
                }
            }
        }, d.h);
        // back to values
        if (l == 0) {
            break;
        }
    }
    for (size_t i = 0; i < k.size(); ++i) {
        const float n = L[0].k[i] > 1e-6f ? 1.f / L[0].k[i] : 0.f;
        a[i] = L[0].a[i] * n;
        b[i] = L[0].b[i] * n;
    }
}

inline Gray
warpGray(const Gray& r, const Field& f, const ParallelFor& pf)
{
    Gray o;
    o.resize(f.w, f.h);
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < f.w; ++x) {
                const size_t i = (size_t)y * f.w + x;
                o.d[i] = r.bil(x + f.u[i], y + f.v[i]);
            }
        }
    }, f.h);

    return o;
}

// 1 = the two pictures look the same around the pixel, whatever the brightness; 0 = nothing in common
inline std::vector<float>
likeness(const Gray& a, const Gray& b, int r, const ParallelFor& pf)
{
    const size_t n = a.d.size();
    std::vector<float> ma(n), mb(n), va(n), vb(n), vd(n);
    for (size_t i = 0; i < n; ++i) {
        const float p = a.d[i], q = b.d[i], d = p - q;
        ma[i] = p; mb[i] = q;
        va[i] = p * p; vb[i] = q * q;
        vd[i] = d * d;
    }
    std::vector<float>* all[5] = { &ma, &mb, &va, &vb, &vd };
    for (int k = 0; k < 5; ++k) { blur(*all[k], a.w, a.h, r, 1, pf); }
    std::vector<float> o(n);
    const float noise = 2.f * 0.012f * 0.012f;
    for (size_t i = 0; i < n; ++i) {
        const float md = ma[i] - mb[i];
        const float A = std::max(0.f, va[i] - ma[i] * ma[i]), B = std::max(0.f, vb[i] - mb[i] * mb[i]), D = std::max(0.f, vd[i] - md * md);
        o[i] = 1.f - ramp( 0.25f, 0.8f, D / (A + B + noise) );
        o[i] *= 1.f - ramp(0.25f, 0.5f, std::fabs(md));     // a very different brightness is something else
    }

    return o;
}

// Places that do not look like the reference (just uncovered, or dragged along by something that passed): the vectors of
// other parts of the picture, near and far, are tried there; the one that fits brings the surface back. Works at half
// the size. The map has to be filled before
inline void
rescue(Field& f, const std::vector<float>& like, const Gray& now, const Gray& ref, const ParallelFor& pf)
{
    using namespace APFXFlow::detail;
    const int w = now.w, h = now.h, nx = w / 4 - 1, ny = h / 4 - 1;
    if ( (nx < 2) || (ny < 2) ) {
        return;
    }
    Gray gx, gy;
    gradients(now, gx, gy, pf);
    struct Hit { float u, v; bool ok; };
    std::vector<Hit> hit( (size_t)nx * ny );
    const Field src = f;
    pf([&](int r0, int r1) {
        Patch P;
        for (int r = r0; r < r1; ++r) {
            for (int c = 0; c < nx; ++c) {
                Hit& o = hit[(size_t)r * nx + c];
                o.ok = false;
                const int px = c * 4, py = r * 4;
                const float X = px + 3.5f, Y = py + 3.5f;
                const float l = APFXFlow::bilMap(like, f.w, f.h, 2.f * X + 0.5f, 2.f * Y + 0.5f);
                if (l > 0.35f) {
                    continue;
                }
                loadPatch(now, gx, gy, NULL, px, py, P);
                if (!P.ok) {
                    continue;
                }
                // something to recognise
                float var = 0.f;
                for (int k = 0; k < 16; ++k) {
                    const f4 d = P.T[k] - P.m0;
                    var += sum4(d * d);
                }
                if (var < 64.f * 4e-4f) {
                    continue;
                }
                float u, v;
                src.sample(2.f * X + 0.5f, 2.f * Y + 0.5f, &u, &v);
                u *= 0.5f;
                v *= 0.5f;
                float best = fitPatch<false>(P, ref, px + u, py + v).cost, bu = u, bv = v;
                bool found = false;
                static const float dx[8] = { 1.f, -1.f, 0.f, 0.f, 0.7f, -0.7f, 0.7f, -0.7f }, dy[8] = { 0.f, 0.f, 1.f, -1.f, 0.7f, 0.7f, -0.7f, -0.7f };
                for (float R = 8.f; R < w; R *= 1.6f) {
                    for (int k = 0; k < 8; ++k) {
                        const float qx = X + dx[k] * R, qy = Y + dy[k] * R;
                        if ( (qx < 0.f) || (qy < 0.f) || (qx > w - 1.f) || (qy > h - 1.f) ||
                             (APFXFlow::bilMap(like, f.w, f.h, 2.f * qx + 0.5f, 2.f * qy + 0.5f) < 0.6f) ) {
                            continue;
                        }
                        src.sample(2.f * qx + 0.5f, 2.f * qy + 0.5f, &u, &v);
                        u *= 0.5f;
                        v *= 0.5f;
                        if ( (std::fabs(u - bu) < 0.5f) && (std::fabs(v - bv) < 0.5f) ) {
                            continue;
                        }
                        const PatchFit t = descend(P, ref, px, py, &u, &v, 4);
                        if ( (t.cost < best * 0.9f) && (std::fabs(t.mean) < 0.4f) ) {
                            best = t.cost;
                            bu = u;
                            bv = v;
                            found = true;
                        }
                    }
                }
                if ( found && (best < 0.3f * var) ) {
                    o.u = bu * 2.f;
                    o.v = bv * 2.f;
                    o.ok = true;
                }
            }
        }
    }, ny);
    // a hit alone among others that say something else is chance
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < f.w; ++x) {
                const int c = std::max( 0, std::min(nx - 1, (x - 3) / 8) ), r = std::max( 0, std::min(ny - 1, (y - 3) / 8) );
                const Hit& a = hit[(size_t)r * nx + c];
                if (!a.ok) {
                    continue;
                }
                int agree = 0;
                for (int j = -1; j <= 1; ++j) {
                    for (int i = -1; i <= 1; ++i) {
                        if ( ( (i == 0) && (j == 0) ) || (c + i < 0) || (r + j < 0) || (c + i >= nx) || (r + j >= ny) ) {
                            continue;
                        }
                        const Hit& b = hit[(size_t)(r + j) * nx + c + i];
                        if ( b.ok && (std::fabs(a.u - b.u) < 2.f) && (std::fabs(a.v - b.v) < 2.f) ) {
                            ++agree;
                        }
                    }
                }
                if (agree >= 3) {
                    f.u[(size_t)y * f.w + x] = a.u;
                    f.v[(size_t)y * f.w + x] = a.v;
                }
            }
        }
    }, f.h);
}

// Motion to the next and from the previous frame, made whole: what is covered in one of the two frames is seen in the
// other one, so each direction completes the other. next: frame -> next and back; prev: frame -> previous and back. One
// of them may be null (ends of the shot). Results on the grid of the fields: fwd to the next, bwd to the previous frame
inline void
bothWays(const APFXFlow::PairFlows* next, const APFXFlow::PairFlows* prev, Field* fwd, Field* bwd, std::vector<float>* seen, const ParallelFor& pf)
{
    const Field& any = next ? next->f01 : prev->f01;
    const int w = any.w, h = any.h;
    const size_t n = (size_t)w * h;
    fwd->resize(w, h, any.scale);
    bwd->resize(w, h, any.scale);
    std::vector<float> k(n);
    if (seen) {
        seen->assign(n * 2, 1.f);
    }
    const auto agree = [&](const Field& F, const Field& R, int x, int y) {
        const size_t i = (size_t)y * w + x;
        const float X = x + F.u[i], Y = y + F.v[i];
        if ( (X < -0.5f) || (Y < -0.5f) || (X > w - 0.5f) || (Y > h - 0.5f) ) {
            return 0.f;
        }
        float bu, bv;
        R.sample(X, Y, &bu, &bv);
        const float eu = F.u[i] + bu, ev = F.v[i] + bv, tol = 0.6f + 0.05f * std::sqrt(F.u[i] * F.u[i] + F.v[i] * F.v[i]);

        return std::exp( -(eu * eu + ev * ev) / (tol * tol) );
    };
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = (size_t)y * w + x;
                const float a = next ? agree(next->f01, next->f10, x, y) : 0.f, b = prev ? agree(prev->f01, prev->f10, x, y) : 0.f;
                const float fu = next ? next->f01.u[i] : 0.f, fv = next ? next->f01.v[i] : 0.f;
                const float bu = prev ? prev->f01.u[i] : 0.f, bv = prev ? prev->f01.v[i] : 0.f;
                // how much of its own direction each one keeps
                const float ka = std::max( ramp(0.2f, 0.6f, a), (b <= a) && next ? 1.f : 0.f ), kb = std::max( ramp(0.2f, 0.6f, b), (a <= b) && prev ? 1.f : 0.f );
                fwd->u[i] = fu * ka - bu * (1.f - ka);
                fwd->v[i] = fv * ka - bv * (1.f - ka);
                bwd->u[i] = bu * kb - fu * (1.f - kb);
                bwd->v[i] = bv * kb - fv * (1.f - kb);
                k[i] = ramp( 0.1f, 0.4f, std::max(a, b) );
                if (seen) {
                    (*seen)[i * 2] = next ? a : 1.f;
                    (*seen)[i * 2 + 1] = prev ? b : 1.f;
                }
            }
        }
    }, h);
    std::vector<float> k2 = k;
    fillWeak(fwd->u, fwd->v, k, w, h, pf);
    fillWeak(bwd->u, bwd->v, k2, w, h, pf);
}

// ---------------------------------------------------------------- one step

struct Step
{
    const Gray* now = NULL;         // the frame, on the grid of the maps
    const Gray* ref = NULL;         // the reference frame, same grid
    const Gray* nowHalf = NULL;     // both at half the size (larger corrections), may be null
    const Gray* refHalf = NULL;
    bool lock = true;
    float smoothness = 0.5f;
    bool gpu = false;
};

// map of the frame from the map of its neighbour. F: frame -> neighbour, B: neighbour -> frame
inline MapPtr
step(const Map& before, const Field& F, const Field& B, const Step& s, const ParallelFor& pf)
{
    const int w = F.w, h = F.h;
    const size_t n = (size_t)w * h;
    std::shared_ptr<Map> m = std::make_shared<Map>();
    m->f.resize(w, h, F.scale);
    m->trust.assign(n, 0.f);
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = (size_t)y * w + x;
                const float X = x + F.u[i], Y = y + F.v[i];
                float bu, bv, mu, mv;
                B.sample(X, Y, &bu, &bv);
                before.f.sample(X, Y, &mu, &mv);
                const float eu = F.u[i] + bu, ev = F.v[i] + bv;
                const float tol = 0.5f + 0.06f * std::sqrt(F.u[i] * F.u[i] + F.v[i] * F.v[i]);
                float t = std::exp( -(eu * eu + ev * ev) / (tol * tol) ) * APFXFlow::bilMap(before.trust, w, h, X, Y);
                if ( (X < -0.5f) || (Y < -0.5f) || (X > w - 0.5f) || (Y > h - 0.5f) ) {
                    t = 0.f;
                }
                m->f.u[i] = F.u[i] + mu;
                m->f.v[i] = F.v[i] + mv;
                m->trust[i] = t * 0.995f;
            }
        }
    }, h);
    const auto fill = [&]() {
        std::vector<float> k(n);
        bool any = false;
        for (size_t i = 0; i < n; ++i) {
            k[i] = ramp(0.15f, 0.5f, m->trust[i]);
            any = any || (k[i] < 1.f);
        }
        if (any) {
            fillWeak(m->f.u, m->f.v, k, w, h, pf);
        }
    };
    fill();
    if (!s.lock || !s.now || !s.ref) {
        return m;
    }
    // the reference picture as it should look now, and what is left to correct
    Gray W = warpGray(*s.ref, m->f, pf);
    if (s.nowHalf && s.refHalf) {
        rescue(m->f, likeness(*s.now, W, 3, pf), *s.nowHalf, *s.refHalf, pf);
        W = warpGray(*s.ref, m->f, pf);
    }
    Field d;
    std::vector<float> conf;
    APFXFlow::Params prm;
    prm.smoothness = std::max(0.5f, s.smoothness);
    prm.iterations = 6;
    prm.lookAround = false;     // small corrections only
    prm.gpu = s.gpu;
    if (s.nowHalf) {
        const Gray wh = APFXFlow::half(W, pf);
        d.resize(wh.w, wh.h, 2.f);
        APFXFlow::detail::refineLevel(*s.nowHalf, wh, NULL, d, conf, prm, false, pf);
        d = APFXFlow::detail::upsample(d, w, h, pf);
    } else {
        d.resize(w, h, 1.f);
    }
    APFXFlow::detail::refineLevel(*s.now, W, NULL, d, conf, prm, true, pf);
    const std::vector<float> like0 = likeness(*s.now, W, 3, pf);
    Field c;
    c.resize(w, h, F.scale);
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = (size_t)y * w + x;
                float mu, mv;
                m->f.sample(x + d.u[i], y + d.v[i], &mu, &mv);
                c.u[i] = d.u[i] + mu;
                c.v[i] = d.v[i] + mv;
            }
        }
    }, h);
    const Gray W1 = warpGray(*s.ref, c, pf);
    std::vector<float> like1 = likeness(*s.now, W1, 3, pf);
    // the correction is used where it makes the pictures more alike, softly
    std::vector<float> g(n);
    for (size_t i = 0; i < n; ++i) {
        const float l = std::sqrt(d.u[i] * d.u[i] + d.v[i] * d.v[i]);
        g[i] = ramp(0.3f, 0.7f, like1[i]) * ramp(-0.05f, 0.02f, like1[i] - like0[i]) * ( 1.f - ramp(4.f, 8.f, l) );
    }
    blur(g, w, h, 2, 1, pf);
    blur(like1, w, h, 2, 1, pf);
    for (size_t i = 0; i < n; ++i) {
        m->f.u[i] += (c.u[i] - m->f.u[i]) * g[i];
        m->f.v[i] += (c.v[i] - m->f.v[i]) * g[i];
    }
    // look-alikes found here and there make a torn map; a surface that is really seen gives a smooth one
    // (differences between neighbours: exact for long vectors too)
    std::vector<float> torn(n, 0.f);
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = (size_t)y * w + x, r = x + 1 < w ? i + 1 : i, d = y + 1 < h ? i + w : i;
                torn[i] = std::min( 4.f, std::fabs(m->f.u[r] - m->f.u[i]) + std::fabs(m->f.v[r] - m->f.v[i]) + std::fabs(m->f.u[d] - m->f.u[i]) + std::fabs(m->f.v[d] - m->f.v[i]) );
            }
        }
    }, h);
    blur(torn, w, h, 3, 1, pf);
    for (size_t i = 0; i < n; ++i) { torn[i] = ramp(0.6f, 1.4f, torn[i]); }
    blur(torn, w, h, 3, 1, pf);
    for (size_t i = 0; i < n; ++i) {
        like1[i] *= 1.f - std::min(1.f, 1.5f * torn[i]);
        // seen again: trusted again. Different from the reference: loses trust little by little
        const float l = like1[i];
        m->trust[i] = std::max( l * ramp(0.5f, 0.9f, l), m->trust[i] * (l < 0.3f ? 0.6f : 1.f) );
    }
    fill();

    return m;
}

inline MapPtr
identity(int w, int h, float scale)
{
    std::shared_ptr<Map> m = std::make_shared<Map>();
    m->f.resize(w, h, scale);
    m->trust.assign( (size_t)w * h, 1.f );

    return m;
}

// reference -> frame, from frame -> reference
inline Field
invert(const Map& m, const ParallelFor& pf)
{
    const int w = m.f.w, h = m.f.h;
    const size_t n = (size_t)w * h;
    std::vector<float> a(n, 0.f), b(n, 0.f), k(n, 0.f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t)y * w + x;
            const int X = (int)std::floor(x + m.f.u[i] + 0.5f), Y = (int)std::floor(y + m.f.v[i] + 0.5f);
            if ( (X < 0) || (Y < 0) || (X >= w) || (Y >= h) ) {
                continue;
            }
            const size_t j = (size_t)Y * w + X;
            const float t = 0.01f + m.trust[i];
            a[j] -= t * m.f.u[i];
            b[j] -= t * m.f.v[i];
            k[j] += t;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (k[i] > 0.f) {
            a[i] /= k[i];
            b[i] /= k[i];
            k[i] = 1.f;
        }
    }
    fillWeak(a, b, k, w, h, pf);
    Field f;
    f.resize(w, h, m.f.scale);
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = (size_t)y * w + x;
                float X = x + a[i], Y = y + b[i], best = 1e30f, bx = X, by = Y;
                for (int it = 0; it < 8; ++it) {
                    float u, v;
                    m.f.sample(X, Y, &u, &v);
                    const float ex = X + u - x, ey = Y + v - y, e = ex * ex + ey * ey;
                    if (e < best) {
                        best = e;
                        bx = X;
                        by = Y;
                    }
                    if (e < 1e-6f) {
                        break;
                    }
                    X -= ex;
                    Y -= ey;
                }
                f.u[i] = bx - x;
                f.v[i] = by - y;
            }
        }
    }, h);

    return f;
}

// ---------------------------------------------------------------- memory

// results shared by all the nodes, the oldest ones go first; the same thing is never made twice at once
class MapCache
{
public:
    static MapCache& instance() { static MapCache c; return c; }

    MapPtr peek(const std::string& k)
    {
        std::lock_guard<std::mutex> l(_m);
        std::map<std::string, Entry>::iterator it = _map.find(k);
        if ( ( it == _map.end() ) || !it->second.done ) {
            return MapPtr();
        }
        it->second.use = ++_clock;

        return it->second.done;
    }

    MapPtr get(const std::string& k, const std::function<MapPtr()>& make, const std::function<bool()>& stop)
    {
        for (;;) {
            std::shared_ptr<std::mutex> busy;
            {
                std::lock_guard<std::mutex> l(_m);
                Entry& e = _map[k];
                e.use = ++_clock;
                if (e.done) {
                    return e.done;
                }
                if (!e.busy) {
                    e.busy = std::make_shared<std::mutex>();
                }
                busy = e.busy;
            }
            std::unique_lock<std::mutex> b(*busy, std::try_to_lock);
            if ( !b.owns_lock() ) {
                // somebody else makes it
                if ( stop && stop() ) {
                    throw Aborted();
                }
                std::this_thread::sleep_for( std::chrono::milliseconds(2) );
                continue;
            }
            if ( MapPtr p = peek(k) ) {
                return p;
            }
            const MapPtr p = make();    // may throw: then the next one tries
            std::lock_guard<std::mutex> l(_m);
            Entry& e = _map[k];
            e.done = p;
            e.busy = busy;
            e.use = ++_clock;
            trim();

            return p;
        }
    }

    void setBudgetBytes(size_t b) { std::lock_guard<std::mutex> l(_m); _budget = b; }

private:
    struct Entry
    {
        MapPtr done;
        std::shared_ptr<std::mutex> busy;
        uint64_t use = 0;
    };

    void trim()
    {
        size_t total = 0;
        for (std::map<std::string, Entry>::const_iterator it = _map.begin(); it != _map.end(); ++it) {
            total += it->second.done ? it->second.done->bytes() : 0;
        }
        while (total > _budget) {
            std::map<std::string, Entry>::iterator o = _map.end();
            for (std::map<std::string, Entry>::iterator it = _map.begin(); it != _map.end(); ++it) {
                if ( it->second.done && ( ( o == _map.end() ) || (it->second.use < o->second.use) ) ) {
                    o = it;
                }
            }
            if ( o == _map.end() ) {
                break;
            }
            total -= o->second.done->bytes();
            _map.erase(o);
        }
    }

    std::mutex _m;
    std::map<std::string, Entry> _map;
    uint64_t _clock = 0;
    size_t _budget = (size_t)2048 << 20;
};
} // namespace APFXVectors

#endif // APFX_VECTORS_H
