/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Fills holes in a picture. All colours here are encoded (see encode): light changes become sums, highlights stay calm.
//  smoothFill   every pixel looks through the hole in many directions. Where both ends look alike, something goes on
//               through the hole there, and that direction counts more: edges and lines are continued, the rest is even.
//  textureFill  patches of the known picture, found with a randomised search from a small version of the picture to the
//               full one; the parts are joined by their gradients, so no seams and no steps of light are left.
//  addGrain     the grain of the plate around the hole, on what has none.

#ifndef APFX_INPAINT_H
#define APFX_INPAINT_H

#include <cstdint>
#include <cstring>
#include <map>

#include "APFXFlow.h"
#include "APFXVectors.h"

namespace APFXInpaint {

using APFXOps::ParallelFor;
using APFXOps::Plane;
using APFXFlow::detail::f4;
using APFXFlow::detail::ld;
using APFXFlow::detail::set4;
using APFXFlow::detail::sum4;

typedef std::vector<unsigned char> Bytes;
const float kPi = 3.14159265f;

// ---------------------------------------------------------------- colours

inline float
encode(float v)
{
    const float a = std::log(1.f + std::fabs(v) * 16.f) * 0.35296f;     // 1 -> 1

    return v < 0.f ? -a : a;
}

inline float
decode(float v)
{
    const float a = (std::exp( std::min(30.f, std::fabs(v) * 2.83321f) ) - 1.f) * 0.0625f;

    return v < 0.f ? -a : a;
}

// ---------------------------------------------------------------- shape of the hole

struct Hole
{
    int w = 0, h = 0;
    Bytes in;                       // 1 = to fill
    std::vector<float> dist;        // pixels to the nearest known pixel (0 outside)
    std::vector<int> list;          // the pixels to fill
    float deepest = 0.f;

    bool is(int x, int y) const { return in[(size_t)y * w + x] != 0; }
    void build(const ParallelFor& pf);
};

// distance of every pixel to the nearest one that is not 'in' (exact along rows, then columns)
inline std::vector<float>
distances(const Bytes& in, int w, int h, const ParallelFor& pf)
{
    const float far_ = 1e6f;
    std::vector<float> g( (size_t)w * h ), o( (size_t)w * h );
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* r = &g[(size_t)y * w];
            const unsigned char* m = &in[(size_t)y * w];
            float d = far_;
            for (int x = 0; x < w; ++x) { d = m[x] ? d + 1.f : 0.f; r[x] = d; }
            d = far_;
            for (int x = w - 1; x >= 0; --x) { d = m[x] ? d + 1.f : 0.f; r[x] = std::min(r[x], d); }
        }
    }, h);
    pf([&](int x0, int x1) {
        std::vector<int> v(h);
        std::vector<float> z(h + 1), f(h);
        for (int x = x0; x < x1; ++x) {
            bool any = false;
            for (int y = 0; y < h; ++y) {
                const float a = std::min(far_, g[(size_t)y * w + x]);
                f[y] = a * a;
                any = any || (a > 0.f);
            }
            if (!any) {
                for (int y = 0; y < h; ++y) { o[(size_t)y * w + x] = 0.f; }
                continue;
            }
            // lower envelope of parabolas
            int k = 0;
            v[0] = 0;
            z[0] = -1e20f;
            z[1] = 1e20f;
            for (int q = 1; q < h; ++q) {
                float s;
                for (;;) {
                    const int p = v[k];
                    s = ( (f[q] - f[p]) / (float)(q - p) + (float)(q + p) ) * 0.5f;
                    if ( (s > z[k]) || (k == 0) ) {
                        break;
                    }
                    --k;
                }
                if (s <= z[k]) {
                    v[k] = q;
                } else {
                    ++k;
                    v[k] = q;
                    z[k] = s;
                }
                z[k + 1] = 1e20f;
            }
            k = 0;
            for (int q = 0; q < h; ++q) {
                while (z[k + 1] < q) { ++k; }
                const float d = (float)(q - v[k]);
                o[(size_t)q * w + x] = std::sqrt(d * d + f[v[k]]);
            }
        }
    }, w);

    return o;
}

inline void
Hole::build(const ParallelFor& pf)
{
    dist = distances(in, w, h, pf);
    list.clear();
    deepest = 0.f;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i]) {
            list.push_back( (int)i );
            deepest = std::max(deepest, dist[i]);
        }
    }
}

// splits a list of pixels between the threads
inline void
each(const std::vector<int>& list, const ParallelFor& pf, const std::function<void(int, int)>& fn)
{
    const int B = 256, n = (int)( (list.size() + B - 1) / B );
    pf([&](int a, int b) { fn( a * B, std::min( (int)list.size(), b * B ) ); }, n);
}

// box blur of the known pixels only (two passes); unknown ones get what reaches them. Weight 0 = nothing near
inline void
softKnown(const Plane& p, const Bytes& in, int r, Plane& out, const ParallelFor& pf)
{
    const int c = p.c;
    out.resize(p.w, p.h, c + 1);
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < p.w; ++x) {
                const float k = in[(size_t)y * p.w + x] ? 0.f : 1.f;
                const float* s = p.px(x, y);
                float* d = out.px(x, y);
                for (int i = 0; i < c; ++i) { d[i] = s[i] * k; }
                d[c] = k;
            }
        }
    }, p.h);
    if (r <= 0) {
        return;
    }
    const int C = c + 1, w = p.w, h = p.h;
    Plane t(w, h, C);
    const float n = 1.f / (2 * r + 1);
    for (int pass = 0; pass < 2; ++pass) {
        pf([&](int y0, int y1) {
            std::vector<float> a(C);
            for (int y = y0; y < y1; ++y) {
                std::fill(a.begin(), a.end(), 0.f);
                for (int k = 0; k <= std::min(r, w - 1); ++k) { for (int i = 0; i < C; ++i) { a[i] += out.px(k, y)[i]; } }
                for (int x = 0; x < w; ++x) {
                    float* d = t.px(x, y);
                    for (int i = 0; i < C; ++i) { d[i] = a[i] * n; }
                    if (x + r + 1 < w) { const float* s = out.px(x + r + 1, y); for (int i = 0; i < C; ++i) { a[i] += s[i]; } }
                    if (x - r >= 0) { const float* s = out.px(x - r, y); for (int i = 0; i < C; ++i) { a[i] -= s[i]; } }
                }
            }
        }, h);
        pf([&](int x0, int x1) {
            const int W = (x1 - x0) * C;
            std::vector<float> a(W, 0.f);
            for (int k = 0; k <= std::min(r, h - 1); ++k) { const float* s = t.px(x0, k); for (int i = 0; i < W; ++i) { a[i] += s[i]; } }
            for (int y = 0; y < h; ++y) {
                float* d = out.px(x0, y);
                for (int i = 0; i < W; ++i) { d[i] = a[i] * n; }
                if (y + r + 1 < h) { const float* s = t.px(x0, y + r + 1); for (int i = 0; i < W; ++i) { a[i] += s[i]; } }
                if (y - r >= 0) { const float* s = t.px(x0, y - r); for (int i = 0; i < W; ++i) { a[i] -= s[i]; } }
            }
        }, w);
    }
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                float* d = out.px(x, y);
                const float k = d[c] > 1e-4f ? 1.f / d[c] : 0.f;
                for (int i = 0; i < c; ++i) { d[i] *= k; }
                if (k == 0.f) { d[c] = 0.f; }
            }
        }
    }, h);
}

// ---------------------------------------------------------------- smooth fill

struct Smooth
{
    float soft = 0.f;           // blur of the border the colours come from, pixels
    float stretch = 0.f;        // 0 = finds the directions, 1 = only 'angle'
    float angle = 0.f;          // radians
};

inline void
smoothFillAt(Plane& p, const Hole& H, const Smooth& s, const ParallelFor& pf)
{
    const int w = p.w, h = p.h, r = std::max( 0, (int)std::lround(s.soft) );
    // colours from far away are softer: no streaks through deep holes
    Plane k, wide;
    softKnown(p, H.in, r, k, pf);
    const int R = std::max( r + 1, std::min( 24, (int)(H.deepest * 0.35f) ) );
    const bool deep = H.deepest > 8.f;
    if (deep) {
        softKnown(p, H.in, R, wide, pf);
    }
    const int N = H.deepest > 4.f ? 48 : 32;
    std::vector<float> dx(N), dy(N), dw(N);
    for (int i = 0; i < N; ++i) {
        const float a = s.angle + kPi * i / N;      // the wanted direction is one of them
        dx[i] = std::cos(a);
        dy[i] = std::sin(a);
        const float c = std::cos( kPi * i / N ), off = 1.f - c * c;
        dw[i] = std::exp( -off * 60.f * s.stretch * s.stretch * s.stretch ) * ( (s.stretch >= 0.999f) && i ? 0.f : 1.f );
    }
    // from (x, y) to the border along d: the distance to it, or -1 when the way leaves the picture
    const auto reach = [&](float x, float y, float ux, float uy) {
        float t = 0.f;
        for (int n = 0; n < 200; ++n) {
            const int X = (int)std::floor(x + ux * t + 0.5f), Y = (int)std::floor(y + uy * t + 0.5f);
            if ( (X < 0) || (Y < 0) || (X >= w) || (Y >= h) ) {
                return -1.f;
            }
            const float d = H.dist[(size_t)Y * w + X];
            if (d <= 0.f) {
                return t;
            }
            t += std::max(0.7f, d - 1.f);
        }

        return -1.f;
    };
    const auto look = [&](float x, float y, float t, float* o) {
        const int X = std::max( 0, std::min( w - 1, (int)std::floor(x + 0.5f) ) ), Y = std::max( 0, std::min( h - 1, (int)std::floor(y + 0.5f) ) );
        const float* q = k.px(X, Y);
        o[0] = q[0]; o[1] = q[1]; o[2] = q[2];
        if ( deep && (t > 4.f) && (q[3] > 0.f) ) {
            const float g = std::min( 0.85f, (t - 4.f) / (3.f * R) ) * (1.f - s.stretch);
            const float* z = wide.px(X, Y);
            for (int m = 0; m < 3; ++m) { o[m] += (z[m] - o[m]) * g; }
        }

        return q[3] > 0.f;
    };
    const float past = 0.5f + r, side = 2.f + r;
    const Plane src = p;
    each(H.list, pf, [&](int a, int b) {
        for (int n = a; n < b; ++n) {
            const int x = H.list[n] % w, y = H.list[n] / w;
            float sum[3] = { 0.f, 0.f, 0.f }, sw = 0.f;
            for (int i = 0; i < N; ++i) {
                if (dw[i] < 1e-6f) {
                    continue;
                }
                float c[2][3][3], t[2];
                for (int e = 0; e < 2; ++e) {
                    const float ux = e ? -dx[i] : dx[i], uy = e ? -dy[i] : dy[i];
                    t[e] = reach( (float)x, (float)y, ux, uy );
                    if (t[e] < 0.f) {
                        continue;
                    }
                    const float X = x + ux * (t[e] + past), Y = y + uy * (t[e] + past);
                    if ( !look(X, Y, t[e], c[e][0]) ) {
                        t[e] = -1.f;
                        continue;
                    }
                    // what is beside it, on the same side for both ends
                    if ( !look(X - dy[i] * side, Y + dx[i] * side, t[e], c[e][1]) ) { std::memcpy(c[e][1], c[e][0], 12); }
                    if ( !look(X + dy[i] * side, Y - dx[i] * side, t[e], c[e][2]) ) { std::memcpy(c[e][2], c[e][0], 12); }
                }
                if ( (t[0] < 0.f) && (t[1] < 0.f) ) {
                    continue;
                }
                float g = dw[i], q[2] = { 0.f, 0.f };
                if ( (t[0] >= 0.f) && (t[1] >= 0.f) ) {
                    float d = 0.f;
                    for (int j = 0; j < 3; ++j) { for (int m = 0; m < 3; ++m) { const float f = c[0][j][m] - c[1][j][m]; d += f * f; } }
                    d *= 0.1111f;
                    g *= 0.03f + std::exp( -d / (2.f * 0.1f * 0.1f) );
                } else {
                    g *= 0.02f;
                }
                for (int e = 0; e < 2; ++e) {
                    if (t[e] >= 0.f) {
                        const float z = 1.f / (t[e] + 0.5f);
                        q[e] = z;
                    }
                }
                const float len = (t[0] >= 0.f ? t[0] : 0.f) + (t[1] >= 0.f ? t[1] : 0.f) + 1.f;
                g /= len * len;                               // long ways know less
                for (int e = 0; e < 2; ++e) {
                    if (q[e] > 0.f) {
                        for (int m = 0; m < 3; ++m) { sum[m] += g * q[e] * c[e][0][m]; }
                        sw += g * q[e];
                    }
                }
            }
            float* o = p.px(x, y);
            if (sw > 0.f) {
                for (int m = 0; m < 3; ++m) { o[m] = sum[m] / sw; }
            } else {
                o[0] = o[1] = o[2] = NAN;
            }
        }
    });
    // directions that never meet the border (corners of the picture): from around
    bool lost = false;
    for (size_t i = 0; i < H.list.size() && !lost; ++i) { lost = std::isnan(p.d[(size_t)H.list[i] * p.c]); }
    if (lost) {
        Plane q(w, h, 4);
        for (size_t i = 0; i < (size_t)w * h; ++i) {
            const float g = std::isnan(p.d[i * p.c]) ? 0.f : 1.f;
            for (int m = 0; m < 3; ++m) { q.d[i * 4 + m] = g > 0.f ? p.d[i * p.c + m] : 0.f; }
            q.d[i * 4 + 3] = g;
        }
        const Plane f = APFXOps::pullPush(std::move(q), 32, pf);
        for (size_t i = 0; i < (size_t)w * h; ++i) {
            if ( std::isnan(p.d[i * p.c]) ) {
                for (int m = 0; m < 3; ++m) { p.d[i * p.c + m] = f.d[i * f.c + m]; }
            }
        }
    }
}

// half the size: colours of the known pixels, a pixel is known when any of its four is
inline void
halfKnown(const Plane& p, const Bytes& in, Plane& o, Bytes& oin, const ParallelFor& pf)
{
    o.resize( (p.w + 1) / 2, (p.h + 1) / 2, p.c );
    oin.assign( (size_t)o.w * o.h, 1 );
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < o.w; ++x) {
                float* d = o.px(x, y);
                int n = 0;
                for (int j = 0; j < 2; ++j) {
                    for (int i = 0; i < 2; ++i) {
                        const int X = 2 * x + i, Y = 2 * y + j;
                        if ( (X < p.w) && (Y < p.h) && !in[(size_t)Y * p.w + X] ) {
                            const float* s = p.px(X, Y);
                            for (int c = 0; c < p.c; ++c) { d[c] += s[c]; }
                            ++n;
                        }
                    }
                }
                if (n) {
                    for (int c = 0; c < p.c; ++c) { d[c] /= n; }
                    oin[(size_t)y * o.w + x] = 0;
                }
            }
        }
    }, o.h);
}

inline void
smoothFill(Plane& p, const Hole& H, const Smooth& s, const ParallelFor& pf)
{
    if ( H.list.empty() ) {
        return;
    }
    // Deep holes: the middle is even anyway, so it is made at half the size. The rim is always done at full size
    if ( (H.deepest > 14.f) && (H.list.size() > 2500) && (s.stretch < 0.3f) && (std::min(p.w, p.h) > 32) ) {
        Plane q;
        Hole K;
        halfKnown(p, H.in, q, K.in, pf);
        K.w = q.w;
        K.h = q.h;
        K.build(pf);
        Smooth t = s;
        t.soft = s.soft * 0.5f;
        smoothFill(q, K, t, pf);
        Hole R;
        R.w = H.w;
        R.h = H.h;
        R.in = H.in;
        R.dist = H.dist;
        R.deepest = H.deepest;
        for (size_t i = 0; i < H.list.size(); ++i) {
            if (H.dist[H.list[i]] < 7.f) {
                R.list.push_back(H.list[i]);
            }
        }
        smoothFillAt(p, R, s, pf);
        each(H.list, pf, [&](int a, int b) {
            for (int n = a; n < b; ++n) {
                const int i = H.list[n], x = i % p.w, y = i / p.w;
                const float g = std::max( 0.f, std::min(1.f, (H.dist[i] - 2.f) / 4.f) );
                if (g <= 0.f) {
                    continue;
                }
                float c[4];
                APFXFlow::samplePlane(q, (x + 0.5f) * 0.5f - 0.5f, (y + 0.5f) * 0.5f - 0.5f, 0, c);
                float* o = p.px(x, y);
                for (int m = 0; m < 3; ++m) { o[m] = g >= 1.f ? c[m] : o[m] + (c[m] - o[m]) * g; }
            }
        });

        return;
    }
    smoothFillAt(p, H, s, pf);
}

// ---------------------------------------------------------------- texture fill

struct Texture
{
    int radius = 3;             // patches of 2 * radius + 1 pixels
    float reach = 1e9f;         // how far the patches may come from, pixels of the full size
    int quality = 1;            // 0 = quick, 1 = normal, 2 = high
    std::function<bool()> stop;
};

struct Near { int x, y; float c; };     // centre of the patch that fits, how badly it fits

namespace detail {
inline uint32_t
rnd(uint32_t& s)
{
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;

    return s;
}

struct Level
{
    Plane p;                    // luminance, two colour differences, amount of texture
    Hole H;
    Bytes ok;                   // centres of patches that may be used
    std::vector<int> okList;
    std::vector<int> target;    // centres of the patches that touch the hole
    std::vector<int> order;     // their first index in every band of rows
    std::vector<float> trust;   // of the pixels: 1 outside, less towards the middle of the hole
    std::vector<Near> nn;       // all pixels (used at the targets)
};

const int kBand = 16;
const float kTexture = 5.f;
const float kGuess = 0.1f;

inline void
prepare(Level& L, const Bytes& allowed, int r, const ParallelFor& pf)
{
    const int w = L.p.w, h = L.p.h;
    L.H.w = w;
    L.H.h = h;
    L.H.build(pf);
    // sums of the forbidden pixels, to know if a whole patch is free
    std::vector<int> s( (size_t)(w + 1) * (h + 1), 0 ), t = s;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t)y * w + x, j = (size_t)(y + 1) * (w + 1) + x + 1;
            s[j] = s[j - 1] + s[j - w - 1] - s[j - w - 2] + (L.H.in[i] || !allowed[i]);
            t[j] = t[j - 1] + t[j - w - 1] - t[j - w - 2] + (L.H.in[i] != 0);
        }
    }
    L.ok.assign( (size_t)w * h, 0 );
    L.okList.clear();
    L.target.clear();
    L.order.clear();
    for (int y = 0; y < h; ++y) {
        if (y % kBand == 0) {
            L.order.push_back( (int)L.target.size() );
        }
        for (int x = 0; x < w; ++x) {
            const int xa = std::max(0, x - r), xb = std::min(w, x + r + 1), ya = std::max(0, y - r), yb = std::min(h, y + r + 1);
            const auto sum = [&](const std::vector<int>& q) { return q[(size_t)yb * (w + 1) + xb] - q[(size_t)ya * (w + 1) + xb] - q[(size_t)yb * (w + 1) + xa] + q[(size_t)ya * (w + 1) + xa]; };
            const int i = y * w + x;
            if ( (x >= r) && (y >= r) && (x + r < w) && (y + r < h) && (sum(s) == 0) ) {
                L.ok[i] = 1;
                L.okList.push_back(i);
            }
            if (sum(t) > 0) {
                L.target.push_back(i);
            }
        }
    }
    L.order.push_back( (int)L.target.size() );
    L.trust.resize( (size_t)w * h );
    for (size_t i = 0; i < L.trust.size(); ++i) { L.trust[i] = L.H.in[i] ? std::max( 0.05f, 0.6f * std::exp( -0.12f * L.H.dist[i] ) ) : 1.f; }
}

struct Target
{
    f4 v[81];
    float w[81];
    int n;                      // side
    float inv;

    void load(const Level& L, int x, int y, int r)
    {
        n = 2 * r + 1;
        float s = 0.f;
        for (int j = -r, k = 0; j <= r; ++j) {
            for (int i = -r; i <= r; ++i, ++k) {
                const int X = x + i, Y = y + j;
                if ( (X < 0) || (Y < 0) || (X >= L.p.w) || (Y >= L.p.h) ) {
                    v[k] = set4(0.f);
                    w[k] = 0.f;
                    continue;
                }
                v[k] = ld( L.p.px(X, Y) );
                w[k] = L.trust[(size_t)Y * L.p.w + X];
                s += w[k];
            }
        }
        inv = 1.f / std::max(1e-6f, s);
    }
    // stops when it is worse than 'best' already
    float cost(const Level& L, int sx, int sy, int r, float best) const
    {
        const float lim = best / inv;
        float a = 0.f;
        for (int j = 0, k = 0; j < n; ++j) {
            const float* s = L.p.px(sx - r, sy - r + j);
            f4 q = set4(0.f);
            for (int i = 0; i < n; ++i, ++k, s += 4) {
                const f4 d = v[k] - ld(s);
                q += d * d * w[k];
            }
            a += sum4(q);
            if (a >= lim) {
                return best;
            }
        }

        return a * inv;
    }
};

// better patches for all the targets: from the neighbours, then at random, closer and closer
inline void
search(Level& L, int r, int rounds, float reach, float span, uint32_t seed, const ParallelFor& pf)
{
    const int w = L.p.w, h = L.p.h, bands = (int)L.order.size() - 1;
    const float r2 = reach * reach;
    std::vector<Near> old;
    for (int round = 0; round < rounds; ++round) {
        const bool back = (round & 1) != 0;
        old = L.nn;             // what the other threads are working on is read from here: same result with any number of them
        pf([&](int b0, int b1) {
            for (int b = b0; b < b1; ++b) {
                const int n0 = L.order[b], n1 = L.order[b + 1], ya = b * kBand, yb = ya + kBand;
                for (int m = 0; m < n1 - n0; ++m) {
                    const int i = L.target[back ? n1 - 1 - m : n0 + m], x = i % w, y = i / w;
                    Target T;
                    T.load(L, x, y, r);
                    Near best = L.nn[i];
                    best.c = T.cost(L, best.x, best.y, r, 1e30f);
                    const auto attempt = [&](int X, int Y) {
                        if ( (X < r) || (Y < r) || (X + r >= w) || (Y + r >= h) || !L.ok[(size_t)Y * w + X] || ( (X == best.x) && (Y == best.y) ) ) {
                            return;
                        }
                        const float ex = (float)(X - x), ey = (float)(Y - y);
                        if (ex * ex + ey * ey > r2) {
                            return;
                        }
                        const float c = T.cost(L, X, Y, r, best.c);
                        if (c < best.c) {
                            best.x = X;
                            best.y = Y;
                            best.c = c;
                        }
                    };
                    const int dir = back ? 1 : -1;
                    static const int step[2] = { 1, 4 };
                    for (int k = 0; k < 2; ++k) {
                        const int d = dir * step[k];
                        if ( (x + d >= 0) && (x + d < w) ) {
                            const Near& q = L.nn[i + d];
                            if (q.x >= 0) { attempt(q.x - d, q.y); }
                        }
                        if ( (y + d >= 0) && (y + d < h) ) {
                            const Near& q = (y + d >= ya) && (y + d < yb) ? L.nn[i + d * w] : old[i + d * w];
                            if (q.x >= 0) { attempt(q.x, q.y - d); }
                        }
                    }
                    uint32_t s = (uint32_t)(i + 1) * 2654435761u ^ (seed + round * 7919u) * 40503u;
                    if (!s) {
                        s = 1;
                    }
                    rnd(s);
                    for (float R = std::min( span, (float)std::max(w, h) ); R >= 1.f; R *= 0.5f) {
                        const int bx = best.x, by = best.y, q = (int)R;
                        attempt( bx + (int)(rnd(s) % (2 * q + 1)) - q, by + (int)(rnd(s) % (2 * q + 1)) - q );
                    }
                    L.nn[i] = best;
                }
            }
        }, bands);
    }
}

// the picture in the hole from the patches: all the patches over a pixel agree on it, the ones that fit best count most
inline void
rebuild(Level& L, int r, float even, const ParallelFor& pf, const std::vector<int>* only = NULL)
{
    const int w = L.p.w, h = L.p.h;
    const std::vector<int>& list = only ? *only : L.H.list;
    std::vector<f4> out( list.size() );
    each(list, pf, [&](int a, int b) {
        for (int n = a; n < b; ++n) {
            const int x = list[n] % w, y = list[n] / w;
            float lo = 1e30f;
            const int xa = std::max(0, x - r), xb = std::min(w - 1, x + r), ya = std::max(0, y - r), yb = std::min(h - 1, y + r);
            for (int Y = ya; Y <= yb; ++Y) { for (int X = xa; X <= xb; ++X) { lo = std::min(lo, L.nn[(size_t)Y * w + X].c); } }
            const float k = -1.f / (even * lo + 1e-6f);
            f4 s = set4(0.f);
            float sw = 0.f;
            for (int Y = ya; Y <= yb; ++Y) {
                for (int X = xa; X <= xb; ++X) {
                    const Near& q = L.nn[(size_t)Y * w + X];
                    const float e = (q.c - lo) * k;
                    if (e < -7.f) {
                        continue;
                    }
                    const float g = std::exp(e);
                    s += ld( L.p.px(q.x + x - X, q.y + y - Y) ) * g;
                    sw += g;
                }
            }
            out[n] = s * (1.f / sw);
        }
    });
    for (size_t n = 0; n < out.size(); ++n) { std::memcpy(&L.p.d[(size_t)list[n] * 4], &out[n], 16); }
}
// ---- pieces: the hole is covered with few large copies of the picture, cut where the joins are seen least

// smallest cut of a graph whose nodes have up to four neighbours
struct Cut
{
    int n = 0;
    std::vector<int> nb;            // 4 per node, -1 = none; k and k ^ 1 are opposite sides
    std::vector<float> cap, term;   // term > 0: from the source, < 0: to the sink
    std::vector<int> level, arc, queue, path;

    void init(int n_) { n = n_; nb.assign( (size_t)n * 4, -1 ); cap.assign( (size_t)n * 4, 0.f ); term.assign(n, 0.f); }
    void clear() { std::fill(cap.begin(), cap.end(), 0.f); std::fill(term.begin(), term.end(), 0.f); }
    // after this level[i] >= 0: on the side of the source
    void run()
    {
        const float eps = 1e-6f;
        level.resize(n);
        arc.resize(n);
        for (int turn = 0; turn < 1000; ++turn) {
            std::fill(level.begin(), level.end(), -1);
            queue.clear();
            for (int i = 0; i < n; ++i) { if (term[i] > eps) { level[i] = 0; queue.push_back(i); } }
            bool found = false;
            for (size_t q = 0; q < queue.size(); ++q) {
                const int i = queue[q];
                found = found || (term[i] < -eps);
                for (int k = 0; k < 4; ++k) {
                    const int j = nb[(size_t)i * 4 + k];
                    if ( (j >= 0) && (level[j] < 0) && (cap[(size_t)i * 4 + k] > eps) ) {
                        level[j] = level[i] + 1;
                        queue.push_back(j);
                    }
                }
            }
            if (!found) {
                return;
            }
            std::fill(arc.begin(), arc.end(), 0);
            const size_t sources = queue.size();
            for (size_t q = 0; q < sources; ++q) {
                const int root = queue[q];
                if (level[root] != 0) {
                    break;
                }
                while (term[root] > eps) {
                    // one way from the root to the sink
                    path.clear();
                    int i = root;
                    bool out = false;
                    for (;;) {
                        if (term[i] < -eps) {
                            out = true;
                            break;
                        }
                        int k = arc[i];
                        for (; k < 4; ++k) {
                            const int j = nb[(size_t)i * 4 + k];
                            if ( (j >= 0) && (cap[(size_t)i * 4 + k] > eps) && (level[j] == level[i] + 1) ) {
                                break;
                            }
                        }
                        arc[i] = k;
                        if (k < 4) {
                            path.push_back(i * 4 + k);
                            i = nb[(size_t)i * 4 + k];
                            continue;
                        }
                        if ( path.empty() ) {
                            break;
                        }
                        i = path.back() / 4;
                        path.pop_back();
                        ++arc[i];
                    }
                    if (!out) {
                        break;
                    }
                    float f = std::min(term[root], -term[i]);
                    for (size_t m = 0; m < path.size(); ++m) { f = std::min(f, cap[path[m]]); }
                    for (size_t m = 0; m < path.size(); ++m) {
                        const int e = path[m];
                        cap[e] -= f;
                        cap[(size_t)nb[e] * 4 + ( (e & 3) ^ 1 )] += f;
                    }
                    term[root] -= f;
                    term[i] += f;
                }
            }
        }
    }
};

struct Offset { int x, y; bool operator==(const Offset& o) const { return x == o.x && y == o.y; } };

// the offsets that most of the votes are for; blurred, so that near ones count together
inline void
peaks(const std::vector<Offset>& votes, int w, int h, int count, std::vector<Offset>* out)
{
    const int W = 2 * w + 1, H = 2 * h + 1;
    std::vector<float> m( (size_t)W * H, 0.f );
    for (size_t i = 0; i < votes.size(); ++i) {
        for (int j = -1; j <= 1; ++j) {
            for (int k = -1; k <= 1; ++k) {
                const int X = votes[i].x + w + k, Y = votes[i].y + h + j;
                if ( (X >= 0) && (Y >= 0) && (X < W) && (Y < H) ) { m[(size_t)Y * W + X] += (j ? 0.5f : 1.f) * (k ? 0.5f : 1.f); }
            }
        }
    }
    std::vector<std::pair<float, int> > c;
    for (int y = 1; y + 1 < H; ++y) {
        for (int x = 1; x + 1 < W; ++x) {
            const float* q = &m[(size_t)y * W + x];
            if ( (*q >= 2.f) && (q[0] >= q[-1]) && (q[0] > q[1]) && (q[0] >= q[-W]) && (q[0] > q[W]) ) { c.push_back( std::make_pair(-*q, y * W + x) ); }
        }
    }
    std::sort( c.begin(), c.end() );
    for (size_t i = 0; i < c.size() && (int)i < count; ++i) {
        const Offset o = { c[i].second % W - w, c[i].second / W - h };
        if ( std::find(out->begin(), out->end(), o) == out->end() ) { out->push_back(o); }
    }
}

// how the known picture near the hole repeats itself: offsets to its best other place, not right beside
inline void
repeats(const Level& L, int r, std::vector<Offset>* out, const ParallelFor& pf)
{
    const int w = L.p.w, h = L.p.h, far_ = std::max( 3, std::max(w, h) / 15 ), S = 2;
    const int gw = (w - 2 * r) / S, gh = (h - 2 * r) / S;
    if ( (gw < 4) || (gh < 4) || (L.okList.size() < 200) ) {
        return;
    }
    std::vector<Near> nn( (size_t)gw * gh ), old;
    for (int g = 0; g < 4; ++g) {
        old = nn;
        pf([&](int b0, int b1) {
            for (int b = b0; b < b1; ++b) {
                const int ya = b * kBand, yb = std::min(gh, ya + kBand);
                for (int m = 0; m < (yb - ya) * gw; ++m) {
                    const int n = (g & 1) ? (yb - ya) * gw - 1 - m : m, gx = n % gw, gy = ya + n / gw, i = gy * gw + gx, x = r + gx * S, y = r + gy * S;
                    if (!L.ok[(size_t)y * w + x]) {
                        const Near no = { -1, -1, 0.f };
                        nn[i] = no;
                        continue;
                    }
                    Target T;
                    T.load(L, x, y, r);
                    uint32_t s = (uint32_t)(i + 1) * 2654435761u ^ (uint32_t)(g + 1) * 40503u;
                    s |= 1u;
                    Near best = nn[i];
                    if (g == 0) {
                        best.x = best.y = -1;
                        best.c = 1e30f;
                    }
                    const auto attempt = [&](int X, int Y) {
                        if ( (X < r) || (Y < r) || (X + r >= w) || (Y + r >= h) || !L.ok[(size_t)Y * w + X] || ( (X - x) * (X - x) + (Y - y) * (Y - y) < far_ * far_ ) ) {
                            return;
                        }
                        const float c = T.cost(L, X, Y, r, best.c);
                        if (c < best.c) { best.x = X; best.y = Y; best.c = c; }
                    };
                    const int d = (g & 1) ? 1 : -1;
                    if (g > 0) {
                        if ( (gx + d >= 0) && (gx + d < gw) && (nn[i + d].x >= 0) ) { attempt(nn[i + d].x - d * S, nn[i + d].y); }
                        if ( (gy + d >= 0) && (gy + d < gh) ) {
                            const Near& q = (gy + d >= ya) && (gy + d < yb) ? nn[i + d * gw] : old[i + d * gw];
                            if (q.x >= 0) { attempt(q.x, q.y - d * S); }
                        }
                    }
                    for (int k = 0; k < 4; ++k) { const int j = L.okList[rnd(s) % L.okList.size()]; attempt(j % w, j / w); }
                    if (best.x >= 0) {
                        for (int R = std::max(w, h) / 2; R >= 1; R /= 2) { attempt( best.x + (int)(rnd(s) % (2 * R + 1)) - R, best.y + (int)(rnd(s) % (2 * R + 1)) - R ); }
                    }
                    nn[i] = best;
                }
            }
        }, (gh + kBand - 1) / kBand);
    }
    std::vector<Offset> v;
    for (int y = 0; y < gh; ++y) {
        for (int x = 0; x < gw; ++x) {
            const Near& q = nn[(size_t)y * gw + x];
            if (q.x >= 0) {
                const Offset o = { q.x - r - x * S, q.y - r - y * S }, b = { -o.x, -o.y };
                v.push_back(o);
                v.push_back(b);
            }
        }
    }
    peaks(v, w, h, 50, out);
}

struct Pieces
{
    const Level& L;
    const Bytes& allowed;
    float reach2;
    std::vector<int> at;            // pixel -> index in the hole, -1
    std::vector<Offset> now;        // offset of every pixel of the hole
    Cut cut;

    Pieces(const Level& l, const Bytes& al, float reach) : L(l), allowed(al), reach2(reach * reach)
    {
        at.assign( L.H.in.size(), -1 );
        for (size_t i = 0; i < L.H.list.size(); ++i) { at[L.H.list[i]] = (int)i; }
    }
    bool known(int x, int y) const { return (x >= 0) && (y >= 0) && (x < L.p.w) && (y < L.p.h) && !L.H.is(x, y); }
    bool good(int x, int y, const Offset& o) const
    {
        return known(x + o.x, y + o.y) && allowed[(size_t)(y + o.y) * L.p.w + x + o.x] && ( (float)(o.x * o.x + o.y * o.y) <= reach2 );
    }
    static float len(f4 d) { return std::sqrt( sum4(d * d) ); }
    // how much two offsets differ at a pixel
    float apart(int x, int y, const Offset& a, const Offset& b) const
    {
        if ( !known(x + a.x, y + a.y) || !known(x + b.x, y + b.y) ) {
            return 0.4f;
        }

        return len( ld( L.p.px(x + a.x, y + a.y) ) - ld( L.p.px(x + b.x, y + b.y) ) );
    }
    float seam(int x, int y, int X, int Y, const Offset& a, const Offset& b) const { return a == b ? 0.f : apart(x, y, a, b) + apart(X, Y, a, b) + 0.004f; }
    // a pixel alone: like the first guess, and it goes on from the known picture
    float alone(int x, int y, const Offset& o, float guess) const
    {
        if ( !good(x, y, o) ) {
            return 1e3f;
        }
        float s = guess * len( ld( L.p.px(x + o.x, y + o.y) ) - ld( L.p.px(x, y) ) );
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                if ( (i || j) && known(x + i, y + j) ) {
                    const float k = i && j ? 0.5f : 1.f;
                    s += k * ( known(x + i + o.x, y + j + o.y) ? 2.f * len( ld( L.p.px(x + i + o.x, y + j + o.y) ) - ld( L.p.px(x + i, y + j) ) ) : 0.4f );
                }
            }
        }

        return s;
    }
    void solve(const std::vector<Offset>& cand, float guess, int rounds, const std::function<bool()>& stop, const ParallelFor& pf)
    {
        const int n = (int)L.H.list.size(), w = L.p.w, h = L.p.h;
        cut.init(n);
        for (int i = 0; i < n; ++i) {
            const int x = L.H.list[i] % w, y = L.H.list[i] / w;
            const int e[4] = { x > 0 ? at[L.H.list[i] - 1] : -1, x + 1 < w ? at[L.H.list[i] + 1] : -1, y > 0 ? at[L.H.list[i] - w] : -1, y + 1 < h ? at[L.H.list[i] + w] : -1 };
            for (int k = 0; k < 4; ++k) { cut.nb[(size_t)i * 4 + k] = e[k]; }
        }
        // what every offset costs alone
        std::vector<std::vector<float> > one( cand.size() );
        pf([&](int a, int b) {
            for (int c = a; c < b; ++c) {
                one[c].resize(n);
                for (int i = 0; i < n; ++i) { one[c][i] = alone(L.H.list[i] % w, L.H.list[i] / w, cand[c], guess); }
            }
        }, (int)cand.size());
        std::vector<float> cost(n);
        for (int i = 0; i < n; ++i) { cost[i] = alone(L.H.list[i] % w, L.H.list[i] / w, now[i], guess); }
        for (int round = 0; round < rounds; ++round) {
            bool changed = false;
            for (size_t c = 0; c < cand.size(); ++c) {
                if ( stop && stop() ) {
                    return;
                }
                cut.clear();
                for (int i = 0; i < n; ++i) { cut.term[i] = one[c][i] - cost[i]; }
                const Offset& N = cand[c];
                for (int i = 0; i < n; ++i) {
                    const int x = L.H.list[i] % w, y = L.H.list[i] / w;
                    for (int k = 1; k < 4; k += 2) {
                        const int j = cut.nb[(size_t)i * 4 + k];
                        if (j < 0) {
                            continue;
                        }
                        const int X = x + (k == 1), Y = y + (k == 3);
                        const float A = seam(x, y, X, Y, now[i], now[j]), B = seam(x, y, X, Y, now[i], N), C = seam(x, y, X, Y, N, now[j]);
                        cut.term[i] += C - A;
                        cut.term[j] -= C;
                        cut.cap[(size_t)i * 4 + k] += std::max(0.f, B + C - A);
                    }
                }
                cut.run();
                for (int i = 0; i < n; ++i) {
                    if ( (cut.level[i] < 0) && (one[c][i] < 500.f) && !(now[i] == N) ) {
                        now[i] = N;
                        cost[i] = one[c][i];
                        changed = true;
                    }
                }
            }
            if (!changed) {
                break;
            }
        }
    }
    // pixels at the joins take the offset of a neighbour, or one beside it, when that is seen less
    void polish(int times, float guess, const ParallelFor& pf)
    {
        const int w = L.p.w, h = L.p.h, n = (int)L.H.list.size();
        const auto total = [&](int x, int y, const Offset& o, const std::vector<Offset>& f) {
            float s = alone(x, y, o, guess);
            const int nx[4] = { x - 1, x + 1, x, x }, ny[4] = { y, y, y - 1, y + 1 };
            for (int k = 0; k < 4; ++k) {
                if ( (nx[k] >= 0) && (ny[k] >= 0) && (nx[k] < w) && (ny[k] < h) ) {
                    const int j = at[(size_t)ny[k] * w + nx[k]];
                    if (j >= 0) { s += seam(x, y, nx[k], ny[k], o, f[j]); }
                }
            }

            return s;
        };
        for (int t = 0; t < times * 2; ++t) {
            const std::vector<Offset> f = now;
            pf([&](int a, int b) {
                for (int i = a; i < b; ++i) {
                    const int x = L.H.list[i] % w, y = L.H.list[i] / w;
                    if ( ( (x + y) & 1 ) != (t & 1) ) {
                        continue;
                    }
                    Offset c[4];
                    int m = 0;
                    const int nx[4] = { x - 1, x + 1, x, x }, ny[4] = { y, y, y - 1, y + 1 };
                    for (int k = 0; k < 4; ++k) {
                        if ( (nx[k] >= 0) && (ny[k] >= 0) && (nx[k] < w) && (ny[k] < h) ) {
                            const int j = at[(size_t)ny[k] * w + nx[k]];
                            if ( (j >= 0) && !(f[j] == f[i]) ) { c[m++] = f[j]; }
                        }
                    }
                    if ( !m && good(x, y, f[i]) ) {
                        continue;
                    }
                    float best = total(x, y, f[i], f);
                    for (int k = 0; k < m; ++k) {
                        const float q = total(x, y, c[k], f);
                        if (q < best) { best = q; now[i] = c[k]; }
                    }
                }
            }, n);
        }
    }
};
} // namespace detail

// Fills the hole of p (3 encoded colours) with patches. p has to be filled already (smoothFill): that is the start.
// allowed: where the patches may come from. from: for every pixel of the hole the pixel it is a copy of (-1 = none).
// Returns false when there is nothing to take patches from
inline bool
textureFill(const Plane& p, const Hole& H, const Bytes& allowed, const Texture& t, std::vector<int>* from, const ParallelFor& pf)
{
    using namespace detail;
    const int r = std::max( 1, std::min(4, t.radius) );
    std::vector<Level> P(1);
    std::vector<Bytes> al(1, allowed);
    // full size: luminance and colour, and how much texture there is (the hole gets that from its border)
    {
        Level& L = P[0];
        const int w = p.w, h = p.h;
        L.p.resize(w, h, 4);
        L.H.in = H.in;
        pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < w; ++x) {
                    const float* s = p.px(x, y);
                    float* d = L.p.px(x, y);
                    d[0] = 0.3f * s[0] + 0.59f * s[1] + 0.11f * s[2];
                    d[1] = 0.7f * (s[0] - s[1]);
                    d[2] = 0.7f * (s[2] - s[1]);
                }
            }
        }, h);
        Plane e(w, h, 1);
        pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < w; ++x) {
                    const int X = x + 1 < w ? x + 1 : x - 1, Y = y + 1 < h ? y + 1 : y - 1;
                    e.px(x, y)[0] = (w < 2 || h < 2) ? 0.f : std::fabs(L.p.px(X, y)[0] - L.p.px(x, y)[0]) + std::fabs(L.p.px(x, Y)[0] - L.p.px(x, y)[0]);
                }
            }
        }, h);
        // the last pixel before the hole sees the fill
        Bytes in = H.in;
        for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) { if ( (x + 1 < w && H.is(x + 1, y)) || (y + 1 < h && H.is(x, y + 1)) ) { in[(size_t)y * w + x] = 1; } } }
        Plane q;
        softKnown(e, in, 4, q, pf);
        for (size_t i = 0; i < (size_t)w * h; ++i) {
            const float k = in[i] ? 0.f : 1.f;
            q.d[i * 2] *= k;
            q.d[i * 2 + 1] = k;
        }
        const Plane f = APFXOps::pullPush(std::move(q), 32, pf);
        for (size_t i = 0; i < (size_t)w * h; ++i) { L.p.d[i * 4 + 3] = std::min(2.f, kTexture * f.d[i]); }
        prepare(L, al[0], r, pf);
        if ( L.okList.empty() ) {
            return false;
        }
    }
    // smaller and smaller, until a patch or two span the hole
    while ( (P.back().H.deepest > r * 0.8f) && (P.size() < 8) && (std::min(P.back().p.w, P.back().p.h) >= 8 * r) ) {
        Level L;
        const Level& b = P.back();
        const Bytes& ba = al.back();
        const int w = (b.p.w + 1) / 2, h = (b.p.h + 1) / 2;
        L.p.resize(w, h, 4);
        L.H.in.assign( (size_t)w * h, 0 );
        Bytes a( (size_t)w * h, 1 );
        pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < w; ++x) {
                    f4 s = set4(0.f);
                    int hole = 0, no = 0;
                    for (int j = 0; j < 2; ++j) {
                        for (int i = 0; i < 2; ++i) {
                            const int X = std::min(b.p.w - 1, 2 * x + i), Y = std::min(b.p.h - 1, 2 * y + j);
                            s += ld( b.p.px(X, Y) );
                            hole += b.H.is(X, Y);
                            no += !ba[(size_t)Y * b.p.w + X];
                        }
                    }
                    s *= 0.25f;
                    std::memcpy(L.p.px(x, y), &s, 16);
                    L.H.in[(size_t)y * w + x] = hole > 0;
                    a[(size_t)y * w + x] = no == 0;
                }
            }
        }, h);
        prepare(L, a, r, pf);
        if (L.okList.size() < 64) {
            break;
        }
        P.push_back(L);
        al.push_back(a);
    }
    const int top = (int)P.size() - 1;
    // patches down to the size where the cuts are quick, then pieces
    int work = 0;
    const size_t most = t.quality > 1 ? 9000 : (t.quality ? 4000 : 2000);
    while ( (work < top) && (P[work].H.list.size() > most) ) { ++work; }
    for (int l = top; l >= work; --l) {
        Level& L = P[l];
        const int w = L.p.w, h = L.p.h;
        const float reach = std::max( (float)(4 * r), t.reach / (1 << l) );
        const Near none = { -1, -1, 0.f };
        L.nn.assign( (size_t)w * h, none );
        const auto random = [&](int i) {
            uint32_t s = (uint32_t)(i + 1) * 2654435761u ^ 0x9e37u;
            Near q = { 0, 0, 1e30f };
            float best = 1e30f;
            for (int k = 0; k < 24; ++k) {      // near, when it can be
                const int j = L.okList[rnd(s) % L.okList.size()], X = j % w, Y = j / w;
                const float d = (float)( (X - i % w) * (X - i % w) + (Y - i / w) * (Y - i / w) );
                if (d < best) {
                    best = d;
                    q.x = X;
                    q.y = Y;
                }
                if (d <= reach * reach) {
                    break;
                }
            }

            return q;
        };
        for (size_t n = 0; n < L.target.size(); ++n) {
            const int i = L.target[n];
            if (l < top) {
                const Level& C = P[l + 1];
                const int x = i % w, y = i / w, cx = std::min(C.p.w - 1, x / 2), cy = std::min(C.p.h - 1, y / 2);
                const Near& q = C.nn[(size_t)cy * C.p.w + cx];
                const int X = 2 * q.x + (x & 1), Y = 2 * q.y + (y & 1);
                if ( (q.x >= 0) && (X < w) && (Y < h) && L.ok[(size_t)Y * w + X] ) {
                    L.nn[i].x = X;
                    L.nn[i].y = Y;
                    continue;
                }
            }
            L.nn[i] = random(i);
        }
        const int more = t.quality;
        if (l < top) {
            // costs of the patches from below, then the picture with them
            search(L, r, 1, reach, 1.f, 17u + l, pf);
            rebuild(L, r, 0.3f, pf);
        } else {
            // the smallest picture: from the border inwards, so that the first guess is made of real patches already
            std::vector<float> trust;
            trust.swap(L.trust);
            L.trust.assign( trust.size(), 0.f );
            for (size_t i = 0; i < trust.size(); ++i) { L.trust[i] = L.H.in[i] ? 0.f : 1.f; }
            std::vector<std::vector<int> > ring( (size_t)std::ceil(L.H.deepest) + 1 );
            for (size_t n = 0; n < L.H.list.size(); ++n) { ring[(size_t)std::ceil(L.H.dist[L.H.list[n]] - 1e-3f)].push_back(L.H.list[n]); }
            for (size_t k = 0; k < ring.size(); ++k) {
                if ( ring[k].empty() ) {
                    continue;
                }
                search(L, r, 6, reach, 1e9f, 500u + (uint32_t)k, pf);
                rebuild(L, r, 0.2f, pf, &ring[k]);
                for (size_t n = 0; n < ring[k].size(); ++n) { L.trust[ring[k][n]] = trust[ring[k][n]]; }
            }
            L.trust.swap(trust);
        }
        const bool big = L.H.list.size() > 60000;
        const int turns = l == top ? 8 + 6 * more : l == 0 ? (big ? 1 : 1 + more) : (big ? 1 + more : 2 + 2 * more);
        for (int k = 0; k < turns; ++k) {
            if ( t.stop && t.stop() ) {
                return true;
            }
            search(L, r, l == top ? 4 : (l == 0 ? 1 + (more > 1) : 2), reach, l == top ? 1e9f : (l == 0 ? 16.f : 64.f), 1000u * l + 31u * k, pf);
            rebuild(L, r, k + 1 == turns ? 0.05f : 0.3f, pf);
        }
    }
    std::vector<Offset> last;
    for (int l = work; l >= 0; --l) {
        Level& L = P[l];
        const int w = L.p.w, h = L.p.h, n = (int)L.H.list.size();
        Pieces C( L, al[l], std::max( (float)(4 * r), t.reach / (1 << l) ) );
        C.now.resize(n);
        if (l == work) {
            std::vector<Offset> cand, v(n);
            for (int i = 0; i < n; ++i) {
                const int k = L.H.list[i];
                v[i].x = L.nn[k].x - k % w;
                v[i].y = L.nn[k].y - k / w;
            }
            C.now = v;
            peaks(v, w, h, t.quality > 1 ? 80 : 40, &cand);
            repeats(L, r, &cand, pf);
            C.solve(cand, kGuess, 1 + t.quality, t.stop, pf);
        } else {
            const Level& B = P[l + 1];
            std::vector<int> at( B.H.in.size(), -1 );
            for (size_t i = 0; i < B.H.list.size(); ++i) { at[B.H.list[i]] = (int)i; }
            for (int i = 0; i < n; ++i) {
                const int x = L.H.list[i] % w, y = L.H.list[i] / w, j = at[(size_t)(y / 2) * B.p.w + x / 2];
                C.now[i].x = 2 * last[j].x;
                C.now[i].y = 2 * last[j].y;
            }
            // every piece may move by a pixel, to where it goes on best
            std::map<std::pair<int, int>, std::vector<int> > part;
            for (int i = 0; i < n; ++i) { part[std::make_pair(C.now[i].x, C.now[i].y)].push_back(i); }
            const std::vector<Offset> f = C.now;
            std::vector<const std::vector<int>*> list;
            for (std::map<std::pair<int, int>, std::vector<int> >::const_iterator it = part.begin(); it != part.end(); ++it) { list.push_back(&it->second); }
            pf([&](int a, int b) {
                for (int q = a; q < b; ++q) {
                    const std::vector<int>& m = *list[q];
                    const Offset o = f[m[0]];
                    float best = 1e30f;
                    Offset to = o;
                    for (int k = 0; k < 9; ++k) {
                        static const int dx[9] = { 0, 1, -1, 0, 0, 1, 1, -1, -1 }, dy[9] = { 0, 0, 0, 1, -1, 1, -1, 1, -1 };
                        const Offset z = { o.x + dx[k], o.y + dy[k] };
                        float s = 0.f;
                        for (size_t e = 0; e < m.size() && s < best; ++e) {
                            const int i = L.H.list[m[e]], x = i % w, y = i / w;
                            if (L.H.dist[i] < 1.5f) { s += C.alone(x, y, z, 0.f); } else if ( !C.good(x, y, z) ) { s += 1e3f; }
                            const int nx[4] = { x - 1, x + 1, x, x }, ny[4] = { y, y, y - 1, y + 1 };
                            for (int g = 0; g < 4; ++g) {
                                if ( (nx[g] >= 0) && (ny[g] >= 0) && (nx[g] < w) && (ny[g] < h) ) {
                                    const int j = C.at[(size_t)ny[g] * w + nx[g]];
                                    if ( (j >= 0) && !(f[j] == o) ) { s += C.seam(x, y, nx[g], ny[g], z, f[j]); }
                                }
                            }
                        }
                        if (s < best) { best = s; to = z; }
                    }
                    for (size_t e = 0; e < m.size(); ++e) { C.now[m[e]] = to; }
                }
            }, (int)list.size());
            C.polish(6, 0.f, pf);
        }
        last = C.now;
    }
    {
        const int w = p.w;
        from->assign( H.in.size(), -1 );
        for (size_t i = 0; i < H.list.size(); ++i) {
            const int k = H.list[i], x = k % w + last[i].x, y = k / w + last[i].y;
            if ( (x >= 0) && (y >= 0) && (x < w) && (y < p.h) && !H.is(x, y) ) { (*from)[k] = y * w + x; }
        }
    }

    return true;
}

// ---------------------------------------------------------------- joining

// Colours in the hole of p from the copies, joined by their differences: the joins between the patches and the border
// of the hole disappear. amount: 0 = plain copies
inline void
join(Plane& p, const Hole& H, const std::vector<int>& from, float amount, const ParallelFor& pf)
{
    const int W = p.w, h = p.h;
    const Plane src = p;
    each(H.list, pf, [&](int a, int b) {
        for (int n = a; n < b; ++n) {
            const int i = H.list[n];
            if (from[i] >= 0) {
                std::memcpy(&p.d[(size_t)i * 3], &src.d[(size_t)from[i] * 3], 12);
            }
        }
    });
    if (amount <= 0.f) {
        return;
    }
    // unknown: the change e of every pixel. Four neighbours: sum(e_p - e_q) = sum(wanted difference - difference now)
    struct Grid { int w, h; std::vector<f4> e, b; Bytes in; std::vector<int> red, black; };
    std::vector<Grid> G(1);
    G[0].w = W;
    G[0].h = h;
    G[0].in = H.in;
    G[0].e.assign( (size_t)W * h, set4(0.f) );
    G[0].b = G[0].e;
    const auto at = [](const Plane& q, int i) { const float* s = &q.d[(size_t)i * 3]; const f4 v = { s[0], s[1], s[2], 0.f }; return v; };
    each(H.list, pf, [&](int a, int b) {
        for (int n = a; n < b; ++n) {
            const int i = H.list[n], x = i % W, y = i / W;
            if (from[i] < 0) {
                continue;
            }
            f4 s = set4(0.f);
            const int nx[4] = { x - 1, x + 1, x, x }, ny[4] = { y, y, y - 1, y + 1 };
            for (int k = 0; k < 4; ++k) {
                if ( (nx[k] < 0) || (ny[k] < 0) || (nx[k] >= W) || (ny[k] >= h) ) {
                    continue;
                }
                const int j = ny[k] * W + nx[k];
                const int sx = from[i] % W + nx[k] - x, sy = from[i] / W + ny[k] - y;
                f4 want = set4(0.f);
                float c = 0.f;
                if ( (sx >= 0) && (sy >= 0) && (sx < W) && (sy < h) && !H.is(sx, sy) ) {
                    want += at(src, from[i]) - at(src, sy * W + sx);
                    c += 1.f;
                }
                if ( H.in[j] && (from[j] >= 0) ) {
                    const int qx = from[j] % W + x - nx[k], qy = from[j] / W + y - ny[k];
                    if ( (qx >= 0) && (qy >= 0) && (qx < W) && (qy < h) && !H.is(qx, qy) ) {
                        want += at(src, qy * W + qx) - at(src, from[j]);
                        c += 1.f;
                    }
                }
                if (c > 0.f) {
                    s += want * (1.f / c) - ( at(p, i) - at(p, j) );
                }
            }
            G[0].b[i] = s;
        }
    });
    // coarser grids carry the wide changes
    while ( (std::min(G.back().w, G.back().h) > 2) && (G.size() < 9) ) {
        const Grid& f = G.back();
        Grid c;
        c.w = (f.w + 1) / 2;
        c.h = (f.h + 1) / 2;
        c.in.assign( (size_t)c.w * c.h, 0 );
        bool any = false;
        for (int y = 0; y < c.h; ++y) {
            for (int x = 0; x < c.w; ++x) {
                int n = 0, m = 0;
                for (int j = 0; j < 2; ++j) { for (int i = 0; i < 2; ++i) { if ( (2 * x + i < f.w) && (2 * y + j < f.h) ) { ++m; n += f.in[(size_t)(2 * y + j) * f.w + 2 * x + i]; } } }
                c.in[(size_t)y * c.w + x] = n == m;
                any = any || (n == m);
            }
        }
        if (!any) {
            break;
        }
        c.e.assign( (size_t)c.w * c.h, set4(0.f) );
        c.b = c.e;
        G.push_back(c);
    }
    for (size_t l = 0; l < G.size(); ++l) {
        Grid& g = G[l];
        for (int y = 0; y < g.h; ++y) { for (int x = 0; x < g.w; ++x) { if (g.in[(size_t)y * g.w + x]) { ( (x + y) & 1 ? g.red : g.black ).push_back(y * g.w + x); } } }
    }
    const auto around = [](const Grid& g, int i, float* n) {
        const int x = i % g.w, y = i / g.w;
        f4 s = set4(0.f);
        *n = 0.f;
        if (x > 0) { s += g.e[i - 1]; *n += 1.f; }
        if (x + 1 < g.w) { s += g.e[i + 1]; *n += 1.f; }
        if (y > 0) { s += g.e[i - g.w]; *n += 1.f; }
        if (y + 1 < g.h) { s += g.e[i + g.w]; *n += 1.f; }

        return s;
    };
    const auto relax = [&](Grid& g, int times, bool up) {
        for (int k = 0; k < times; ++k) {
            for (int c = 0; c < 2; ++c) {
                each( (c == 0) == up ? g.black : g.red, pf, [&](int a, int b) {
                    const std::vector<int>& q = (c == 0) == up ? g.black : g.red;
                    for (int n = a; n < b; ++n) {
                        float m;
                        const f4 s = around(g, q[n], &m);
                        g.e[q[n]] = (s + g.b[q[n]]) * (1.f / m);
                    }
                });
            }
        }
    };
    const int last = (int)G.size() - 1;
    for (int cycle = 0; cycle < 5; ++cycle) {
        for (int l = 0; l < last; ++l) {
            Grid& g = G[l];
            Grid& c = G[l + 1];
            relax(g, 2, false);
            std::fill( c.b.begin(), c.b.end(), set4(0.f) );
            std::fill( c.e.begin(), c.e.end(), set4(0.f) );
            for (int half = 0; half < 2; ++half) {
                const std::vector<int>& q = half ? g.red : g.black;
                for (size_t n = 0; n < q.size(); ++n) {
                    float m;
                    const f4 s = around(g, q[n], &m);
                    c.b[(size_t)(q[n] / g.w / 2) * c.w + (q[n] % g.w) / 2] += g.b[q[n]] - (g.e[q[n]] * m - s);
                }
            }
        }
        relax(G[last], 30, false);
        for (int l = last - 1; l >= 0; --l) {
            Grid& g = G[l];
            const Grid& c = G[l + 1];
            for (int half = 0; half < 2; ++half) {
                const std::vector<int>& q = half ? g.red : g.black;
                each(q, pf, [&](int a, int b) {
                    for (int n = a; n < b; ++n) {
                        const int x = q[n] % g.w, y = q[n] / g.w, X = x / 2, Y = y / 2;
                        const int X2 = std::max( 0, std::min(c.w - 1, X + ( (x & 1) ? 1 : -1 )) ), Y2 = std::max( 0, std::min(c.h - 1, Y + ( (y & 1) ? 1 : -1 )) );
                        g.e[q[n]] += c.e[(size_t)Y * c.w + X] * 0.5625f + (c.e[(size_t)Y * c.w + X2] + c.e[(size_t)Y2 * c.w + X]) * 0.1875f + c.e[(size_t)Y2 * c.w + X2] * 0.0625f;
                    }
                });
            }
            relax(g, 2, true);
        }
    }
    for (size_t n = 0; n < H.list.size(); ++n) {
        const int i = H.list[n];
        float e[4];
        std::memcpy(e, &G[0].e[i], 16);
        for (int c = 0; c < 3; ++c) { p.d[(size_t)i * 3 + c] += amount * e[c]; }
    }
}

// ---------------------------------------------------------------- grain

// The evenest places of the known picture: what is left there after a small blur is grain
struct Grain
{
    enum { S = 16 };
    struct Block { float v, d; int x, y; };
    std::vector<Block> blocks;
    Plane soft;
    float level = 0.f;              // strength (standard deviation)

    void measure(const Plane& p, const Hole& H, const ParallelFor& pf)
    {
        const int w = p.w, h = p.h;
        blocks.clear();
        level = 0.f;
        if ( (w < 2 * S) || (h < 2 * S) ) {
            return;
        }
        Plane m;
        softKnown(p, H.in, 2, soft, pf);
        softKnown(p, H.in, 7, m, pf);
        std::vector<Block> B;
        for (int y = 0; y + S <= h; y += S / 2) {
            for (int x = 0; x + S <= w; x += S / 2) {
                float v = 0.f, sharp = 0.f;
                bool ok = true;
                for (int j = 0; j < S && ok; j += 2) {
                    for (int i = 0; i < S; i += 2) {
                        if ( H.is(x + i, y + j) || H.is(std::min(w - 1, x + i + 1), std::min(h - 1, y + j + 1)) ) {
                            ok = false;
                            break;
                        }
                        const float* a = soft.px(x + i, y + j);
                        const float* b = m.px(x + i, y + j);
                        const float* q = p.px(x + i, y + j);
                        for (int c = 0; c < 3; ++c) { v += (a[c] - b[c]) * (a[c] - b[c]); sharp += (q[c] - a[c]) * (q[c] - a[c]); }
                    }
                }
                if (ok) {
                    const Block b = { v, sharp, x, y };
                    B.push_back(b);
                }
            }
        }
        if ( B.empty() ) {
            return;
        }
        const size_t keep = std::max( (size_t)1, std::min( B.size(), std::max( (size_t)6, B.size() / 8 ) ) );
        std::partial_sort( B.begin(), B.begin() + keep, B.end(), [](const Block& a, const Block& b) { return a.v < b.v || (a.v == b.v && (a.y < b.y || (a.y == b.y && a.x < b.x))); } );
        B.resize(keep);
        // no block much stronger than the middle one (edges, dust)
        std::vector<float> e(keep);
        for (size_t i = 0; i < keep; ++i) { e[i] = B[i].d; }
        std::nth_element( e.begin(), e.begin() + keep / 2, e.end() );
        const float mid = e[keep / 2];
        if (mid <= 1e-9f) {
            return;
        }
        level = std::sqrt(mid / (S * S / 4 * 3));
        for (size_t i = 0; i < keep; ++i) { if (B[i].d <= 1.6f * mid) { blocks.push_back(B[i]); } }
    }
};

// Takes the grain out of the pixels where 'where' is set (small differences only)
inline void
calm(Plane& p, const std::vector<int>& where, float level, const ParallelFor& pf)
{
    if ( (level <= 0.f) || where.empty() ) {
        return;
    }
    const Plane s = p;
    const float k = -1.f / (3.f * 2.f * 6.f * level * level);
    each(where, pf, [&](int a, int b) {
        for (int n = a; n < b; ++n) {
            const int x = where[n] % p.w, y = where[n] / p.w;
            const float* c = s.px(x, y);
            float o[3] = { 0.f, 0.f, 0.f }, sw = 0.f;
            for (int j = std::max(0, y - 2); j <= std::min(p.h - 1, y + 2); ++j) {
                for (int i = std::max(0, x - 2); i <= std::min(p.w - 1, x + 2); ++i) {
                    const float* q = s.px(i, j);
                    const float d0 = q[0] - c[0], d1 = q[1] - c[1], d2 = q[2] - c[2];
                    const float g = std::exp( (d0 * d0 + d1 * d1 + d2 * d2) * k );
                    for (int m = 0; m < 3; ++m) { o[m] += g * q[m]; }
                    sw += g;
                }
            }
            for (int m = 0; m < 3; ++m) { p.px(x, y)[m] = o[m] / sw; }
        }
    });
}

// Grain of the known picture near the hole. has: how much of the grain power each pixel of the hole has already (0..1)
inline void
addGrain(Plane& p, const Hole& H, const Grain& G, const std::vector<float>& has, float amount, uint32_t seed, const ParallelFor& pf)
{
    const int w = p.w, S = Grain::S;
    typedef Grain::Block Block;
    const std::vector<Block>& C = G.blocks;
    const Plane& s = G.soft;
    if ( (amount <= 0.f) || C.empty() ) {
        return;
    }
    // overlapping blocks with windows whose squares add up to one: the strength stays
    float win[16];
    for (int i = 0; i < S; ++i) { win[i] = std::sin( kPi * (i + 0.5f) / S ); }
    // the small blur keeps a part of the grain
    const float back = amount * 1.04f;
    each(H.list, pf, [&](int a, int b) {
        for (int n = a; n < b; ++n) {
            const int i = H.list[n], x = i % w, y = i / w;
            const float g = std::sqrt( std::max(0.f, 1.f - has[i]) ) * back;
            if (g <= 0.f) {
                continue;
            }
            float o[3] = { 0.f, 0.f, 0.f };
            for (int k = 0; k < 4; ++k) {
                const int X = x + (k & 1 ? S / 2 : 0), Y = y + (k & 2 ? S / 2 : 0), bx = X / S, by = Y / S, u = X % S, v = Y % S;
                uint32_t r = ( (uint32_t)(bx * 73856093) ^ (uint32_t)(by * 19349663) ^ (uint32_t)(k * 83492791) ^ (seed * 2654435761u) ) | 1u;
                detail::rnd(r);
                detail::rnd(r);
                const Block& q = C[detail::rnd(r) % C.size()];
                const uint32_t f = detail::rnd(r);
                const int U = q.x + (f & 16 ? S - 1 - u : u), V = q.y + (f & 32 ? S - 1 - v : v);
                const float* z = p.px(U, V);
                const float* t = s.px(U, V);
                const float W = win[u] * win[v];
                for (int c = 0; c < 3; ++c) { o[c] += W * (z[c] - t[c]); }
            }
            float* d = p.px(x, y);
            for (int c = 0; c < 3; ++c) { d[c] += g * o[c]; }
        }
    });
}

// ---------------------------------------------------------------- time

namespace detail {
// n equations (n <= 8), row major with the right side in column n
inline bool
solve(double* m, int n)
{
    const int c = n + 1;
    for (int i = 0; i < n; ++i) {
        int p = i;
        for (int j = i + 1; j < n; ++j) { if (std::fabs(m[j * c + i]) > std::fabs(m[p * c + i])) { p = j; } }
        if (std::fabs(m[p * c + i]) < 1e-12) {
            return false;
        }
        for (int k = 0; k < c; ++k) { std::swap(m[i * c + k], m[p * c + k]); }
        for (int j = 0; j < n; ++j) {
            if (j != i) {
                const double f = m[j * c + i] / m[i * c + i];
                for (int k = i; k < c; ++k) { m[j * c + k] -= f * m[i * c + k]; }
            }
        }
    }
    for (int i = 0; i < n; ++i) { m[i * c + n] /= m[i * c + i]; }

    return true;
}
} // namespace detail

// Values inside the hole (dist <= 2) become the smoothest surface that continues the slope of the border, not only its
// height. From coarse to fine
inline void
even(std::vector<float>& a, std::vector<float>& b, const std::vector<float>& dist, int w, int h, const ParallelFor& pf)
{
    if (std::min(w, h) < 12) {
        return;
    }
    std::vector<int> in;
    for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) { if (dist[(size_t)y * w + x] <= 2.f) { in.push_back(y * w + x); } } }
    if ( in.empty() ) {
        return;
    }
    if ( (in.size() > 60) && (std::min(w, h) >= 24) ) {
        const int W = (w + 1) / 2, H = (h + 1) / 2;
        std::vector<float> A( (size_t)W * H ), B( (size_t)W * H ), D( (size_t)W * H );
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const int X = std::min(w - 1, 2 * x + 1), Y = std::min(h - 1, 2 * y + 1), i = 2 * y * w + 2 * x, r = 2 * y * w + X, d = Y * w + 2 * x, q = Y * w + X, j = y * W + x;
                A[j] = 0.25f * (a[i] + a[r] + a[d] + a[q]);
                B[j] = 0.25f * (b[i] + b[r] + b[d] + b[q]);
                D[j] = std::min( std::min(dist[i], dist[r]), std::min(dist[d], dist[q]) );
            }
        }
        even(A, B, D, W, H, pf);
        for (size_t n = 0; n < in.size(); ++n) {
            const float x = (in[n] % w + 0.5f) * 0.5f - 0.5f, y = (in[n] / w + 0.5f) * 0.5f - 0.5f;
            a[in[n]] = APFXFlow::bilMap(A, W, H, x, y);
            b[in[n]] = APFXFlow::bilMap(B, W, H, x, y);
        }
    }
    const auto at = [&](const std::vector<float>& m, int x, int y) { return m[(size_t)std::max( 0, std::min(h - 1, y) ) * w + std::max( 0, std::min(w - 1, x) )]; };
    for (int it = 0; it < 24; ++it) {
        for (size_t n = 0; n < in.size(); ++n) {
            const int i = in[it & 1 ? in.size() - 1 - n : n], x = i % w, y = i / w;
            for (int c = 0; c < 2; ++c) {
                std::vector<float>& m = c ? b : a;
                m[i] = ( 8.f * ( at(m, x - 1, y) + at(m, x + 1, y) + at(m, x, y - 1) + at(m, x, y + 1) ) - 2.f * ( at(m, x - 1, y - 1) + at(m, x + 1, y - 1) + at(m, x - 1, y + 1) + at(m, x + 1, y + 1) )
                         - at(m, x - 2, y) - at(m, x + 2, y) - at(m, x, y - 2) - at(m, x, y + 2) ) * 0.05f;
            }
        }
    }
}

// The motion of what is behind the hole: a flat surface that moves like the surroundings do (things that move on their
// own are left out), plus what the border of the hole does differently. cov: the hole, on the grid of the field
inline void
behind(APFXFlow::Field& f, const Bytes& cov, const ParallelFor& pf)
{
    const int w = f.w, h = f.h;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) { if (cov[(size_t)y * w + x]) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); } } }
    if (x1 < 0) {
        return;
    }
    const int D = std::max( 24, std::min( 90, std::max(x1 - x0, y1 - y0) ) );
    x0 = std::max(0, x0 - D); y0 = std::max(0, y0 - D); x1 = std::min(w - 1, x1 + D); y1 = std::min(h - 1, y1 + D);
    const int W = x1 - x0 + 1, H = y1 - y0 + 1;
    Bytes open( (size_t)W * H );
    for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { open[(size_t)y * W + x] = !cov[(size_t)(y + y0) * w + x + x0]; } }
    const std::vector<float> dist = distances(open, W, H, pf);      // to the hole
    struct P { float x, y, u, v, k; };
    std::vector<P> pts;
    const int st = std::max( 1, (int)std::sqrt(W * H / 6000.) );
    const float n = 2.f / std::max(W, H);
    for (int y = st / 2; y < H; y += st) {
        for (int x = st / 2; x < W; x += st) {
            const float d = dist[(size_t)y * W + x];
            if ( (d > 2.f) && (d <= D) ) {
                const size_t i = (size_t)(y + y0) * w + x + x0;
                const P p = { (x - W * 0.5f) * n, (y - H * 0.5f) * n, f.u[i], f.v[i], 1.f / (1.f + 3.f * d / D) };
                pts.push_back(p);
            }
        }
    }
    double a[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    float sigma = 1.f;
    if (pts.size() >= 16) {
        // start: the middle motion
        std::vector<float> t( pts.size() );
        for (size_t i = 0; i < pts.size(); ++i) { t[i] = pts[i].u; }
        std::nth_element( t.begin(), t.begin() + t.size() / 2, t.end() );
        a[0] = t[t.size() / 2];
        for (size_t i = 0; i < pts.size(); ++i) { t[i] = pts[i].v; }
        std::nth_element( t.begin(), t.begin() + t.size() / 2, t.end() );
        a[3] = t[t.size() / 2];
        const auto res = [&](const P& p, double* ru, double* rv) {
            *ru = p.u - (a[0] + a[1] * p.x + a[2] * p.y + (a[6] * p.x + a[7] * p.y) * p.x);
            *rv = p.v - (a[3] + a[4] * p.x + a[5] * p.y + (a[6] * p.x + a[7] * p.y) * p.y);
        };
        for (int it = 0; it < 12; ++it) {
            for (size_t i = 0; i < pts.size(); ++i) {
                double ru, rv;
                res(pts[i], &ru, &rv);
                t[i] = (float)std::sqrt(ru * ru + rv * rv);
            }
            std::vector<float> q = t;
            std::nth_element( q.begin(), q.begin() + q.size() / 2, q.end() );
            sigma = std::max(0.05f, 1.2f * q[q.size() / 2]);
            const bool wide = it > 3;       // the bent part only after the simple one fits
            double m[8 * 9];
            std::fill(m, m + 72, 0.);
            double sk = 0.;
            for (size_t i = 0; i < pts.size(); ++i) {
                const P& p = pts[i];
                const double z = t[i] / (2. * sigma), k = p.k / ( (1. + z * z) * (1. + z * z) );
                const double x = p.x, y = p.y;
                const double r0[9] = { 1, x, y, 0, 0, 0, x * x, x * y, p.u }, r1[9] = { 0, 0, 0, 1, x, y, x * y, y * y, p.v };
                for (int j = 0; j < 8; ++j) { for (int l = 0; l < 9; ++l) { m[j * 9 + l] += k * (r0[j] * r0[l] + r1[j] * r1[l]); } }
                sk += k;
            }
            for (int j = 0; j < 8; ++j) { m[j * 10] += sk * ( j >= 6 ? (wide ? 1e-3 : 1e6) : (j % 3 ? 1e-4 : 1e-9) ); }
            if ( !detail::solve(m, 8) ) {
                break;
            }
            for (int j = 0; j < 8; ++j) { a[j] = m[j * 9 + 8]; }
        }
    }
    std::vector<float> ru( (size_t)W * H ), rv( (size_t)W * H ), k( (size_t)W * H );
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const size_t i = (size_t)y * W + x, j = (size_t)(y + y0) * w + x + x0;
            const float X = (x - W * 0.5f) * n, Y = (y - H * 0.5f) * n;
            const float mu = (float)(a[0] + a[1] * X + a[2] * Y + (a[6] * X + a[7] * Y) * X), mv = (float)(a[3] + a[4] * X + a[5] * Y + (a[6] * X + a[7] * Y) * Y);
            ru[i] = f.u[j] - mu;
            rv[i] = f.v[j] - mv;
            const float z = (ru[i] * ru[i] + rv[i] * rv[i]) / (9.f * sigma * sigma + 0.04f);
            k[i] = dist[i] > 2.f ? 1.f / ( (1.f + z) * (1.f + z) ) : 0.f;
        }
    }
    APFXVectors::fillWeak(ru, rv, k, W, H, pf);
    // Without bends at the border: the surface is even
    even(ru, rv, dist, W, H, pf);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const size_t i = (size_t)y * W + x, j = (size_t)(y + y0) * w + x + x0;
            if (dist[i] <= 2.f) {
                const float X = (x - W * 0.5f) * n, Y = (y - H * 0.5f) * n;
                f.u[j] = (float)(a[0] + a[1] * X + a[2] * Y + (a[6] * X + a[7] * Y) * X) + ru[i];
                f.v[j] = (float)(a[3] + a[4] * X + a[5] * Y + (a[6] * X + a[7] * Y) * Y) + rv[i];
            }
        }
    }
}

// What is left between a frame and another one warped onto it is measured where both are seen, and continued behind the
// hole. pos: vectors of the part of the frame (now is that part). seen: 1 = seen in both
inline void
align(APFXFlow::Field& pos, const APFXFlow::Gray& now, const APFXFlow::Gray& warped, const APFXFlow::Gray& seen, const ParallelFor& pf)
{
    const int w = pos.w, h = pos.h;
    if ( (w < 24) || (h < 24) ) {
        return;
    }
    APFXFlow::Params prm;
    prm.iterations = 6;
    prm.lookAround = false;
    std::vector<float> conf;
    APFXFlow::Field d;
    const APFXFlow::Gray n2 = APFXFlow::half(now, pf), w2 = APFXFlow::half(warped, pf), s2 = APFXFlow::half(seen, pf);
    d.resize(n2.w, n2.h, 2.f);
    APFXFlow::detail::refineLevel(n2, w2, &s2, d, conf, prm, false, pf);
    d = APFXFlow::detail::upsample(d, w, h, pf);
    APFXFlow::detail::refineLevel(now, warped, &seen, d, conf, prm, true, pf);
    Bytes cov( (size_t)w * h );
    size_t open = 0;
    for (size_t i = 0; i < cov.size(); ++i) {
        cov[i] = (seen.d[i] < 0.99f) || (std::fabs(d.u[i]) + std::fabs(d.v[i]) > 6.f);
        open += !cov[i];
    }
    if (open < 200) {
        return;
    }
    behind(d, cov, pf);
    const APFXFlow::Field o = pos;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t)y * w + x;
            const float du = std::max( -8.f, std::min(8.f, d.u[i]) ), dv = std::max( -8.f, std::min(8.f, d.v[i]) );
            float u, v;
            o.sample(x + du, y + dv, &u, &v);
            pos.u[i] = du + u;
            pos.v[i] = dv + v;
        }
    }
}
} // namespace APFXInpaint

#endif // APFX_INPAINT_H
