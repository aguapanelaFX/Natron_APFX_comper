/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Motion blur from motion vectors (APFX MotionBlur). Own design:
//
// Every pixel looks at the picture at many moments while the shutter is open. At each moment it finds which pixels of the
// image have moved to its place: its own surface, but also fast things from farther away (small tiles know which motions
// can reach them). The one in front hides the others: from a depth, or from what the next and previous frames show at
// the places where two motions meet, or else the faster one. The background that comes out behind it, and that the frame
// does not have, is built from the one next to it. Paths are curved when the motion to the next and from the previous frame are known.
// Still parts are copied, parts with one motion need one look per moment.

#ifndef APFX_MOTIONBLUR_H
#define APFX_MOTIONBLUR_H

#include "APFXFlow.h"

namespace APFXMotion {

using APFXFlow::Gray;
using APFXOps::ParallelFor;
using APFXOps::Plane;

// motion of a pixel: d(s) = a s + c s^2 pixels at s frames from now
struct Vel { float au, av, cu, cv; };

inline void
at(const Vel& v, float s, float* x, float* y)
{
    *x = (v.au + v.cu * s) * s;
    *y = (v.av + v.cv * s) * s;
}

struct Settings
{
    float open = -0.25f, close = 0.25f;     // shutter, in frames from this one
    int maxSamples = 64;
    float order = 0.f;                      // 1: the faster one is in front, -1: the slower one, 0: found out (or the faster one)
    bool transparent = false;               // elements with an alpha: what is outside is empty. false: closed picture
    bool cubic = false;
    bool sharpen = false;                   // measured vectors: sharp borders between motions
    bool gpu = false;                       // the pixels on the graphics card
};

struct Input
{
    const Plane* color = NULL;              // rgba, premultiplied
    const std::vector<Vel>* vel = NULL;
    const std::vector<float>* front = NULL; // larger = closer to the camera (from a depth), or null
    // to find out what is in front: this frame, the next and the previous one (any of the two may be null)
    const Gray* now = NULL;
    const Gray* next = NULL;
    const Gray* previous = NULL;
};

namespace detail {
const int TILE = 16;
const int MANY = 6;

struct Tile
{
    int n = 0;              // motions that can be seen in this tile
    Vel v[MANY];
    float z[MANY];          // how much in front each one is (only with a depth)
    float order = 1.f;      // 1: the faster one is in front, -1: the slower one
};

// rgba at (x, y), bilinear, clamped to the picture: four channels at a time
inline APFXFlow::detail::f4
rgba(const Plane& p, float x, float y)
{
    using APFXFlow::detail::ld;
    x = std::max( 0.f, std::min( (float)(p.w - 1), x ) );
    y = std::max( 0.f, std::min( (float)(p.h - 1), y ) );
    const int ix = std::min(p.w - 2, (int)x), iy = std::min(p.h - 2, (int)y);
    const float ax = x - ix, ay = y - iy;
    const float* a = p.px(ix, iy);
    const float* b = a + (size_t)p.w * 4;

    return ( ld(a) * (1.f - ax) + ld(a + 4) * ax ) * (1.f - ay) + ( ld(b) * (1.f - ax) + ld(b + 4) * ax ) * ay;
}

inline float
reach(const Vel& v, float s0, float s1)
{
    float x0, y0, x1, y1;
    at(v, s0, &x0, &y0);
    at(v, s1, &x1, &y1);

    return std::sqrt( (x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0) );
}

inline float
apart(const Vel& a, const Vel& b, float s0, float s1)
{
    float m = 0.f;
    const float ss[2] = { s0, s1 };
    for (int i = 0; i < 2; ++i) {
        float x0, y0, x1, y1;
        at(a, ss[i], &x0, &y0);
        at(b, ss[i], &x1, &y1);
        m = std::max( m, std::max( std::fabs(x1 - x0), std::fabs(y1 - y0) ) );
    }

    return m;
}

inline bool
addMotion(Tile& t, const Vel& v, float s0, float s1, float tol, float z = 0.f)
{
    for (int i = 0; i < t.n; ++i) {
        if (apart(t.v[i], v, s0, s1) < tol) {
            return true;
        }
    }
    if (t.n < MANY) {
        t.z[t.n] = z;
        t.v[t.n++] = v;

        return true;
    }

    return false;
}
} // namespace detail

// the last step on the graphics card (Gpu/APFXGpuMotion.cpp), not set in programs without it
typedef bool (*GpuBlur)(const Input& in, const Settings& st, const std::vector<Vel>& vel, const std::vector<detail::Tile>& tiles, int TW, Plane& out);
inline GpuBlur&
gpuBlur()
{
    static GpuBlur f = NULL;

    return f;
}

// velocities of soft and empty pixels at the edge of an element come from the solid pixels next to them
inline void
solidEdges(std::vector<Vel>& vel, const Plane& color, int r, const ParallelFor& pf)
{
    const std::vector<Vel> src = vel;
    const int w = color.w, h = color.h;
    pf([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const float a = color.px(x, y)[3];
                if ( (a >= 0.98f) || (a <= 0.f) ) {
                    continue;
                }
                float best = a;
                int bx = x, by = y, bd = 1 << 20;
                for (int j = -r; j <= r; ++j) {
                    for (int i = -r; i <= r; ++i) {
                        const int X = x + i, Y = y + j;
                        if ( (X < 0) || (Y < 0) || (X >= w) || (Y >= h) ) {
                            continue;
                        }
                        const float q = std::min(0.98f, color.px(X, Y)[3]);
                        const int d = i * i + j * j;
                        if ( (q > best) || ( (q == best) && (d < bd) ) ) {
                            best = q;
                            bx = X;
                            by = Y;
                            bd = d;
                        }
                    }
                }
                vel[(size_t)y * w + x] = src[(size_t)by * w + bx];
            }
        }
    }, h);
}

inline void
motionBlur(const Input& in, const Settings& st, Plane& out, const ParallelFor& pf)
{
    using namespace detail;
    const Plane& C = *in.color;
    const std::vector<Vel>& V = *in.vel;
    std::vector<Vel> fixed;
    const std::vector<Vel>* now = &V;
    const int W = C.w, H = C.h;
    const float s0 = st.open, s1 = st.close;
    out = C;
    if ( (W < 2) || (H < 2) || (s1 <= s0) ) {
        return;
    }
    const int TW = (W + TILE - 1) / TILE, TH = (H + TILE - 1) / TILE;
    const auto velAt = [&](float x, float y) -> const Vel& {
        const int X = std::max( 0, std::min( W - 1, (int)(x + 0.5f) ) ), Y = std::max( 0, std::min( H - 1, (int)(y + 0.5f) ) );

        return (*now)[(size_t)Y * W + X];
    };
    const auto solid = [&](int x, int y) { return !st.transparent || (C.px(x, y)[3] > 0.f); };

    // ---- the motions of each tile
    std::vector<Tile> own;
    const auto motions = [&](const std::vector<Vel>& V) {
    own.assign( (size_t)TW * TH, Tile() );
    pf([&](int r0, int r1) {
        for (int ty = r0; ty < r1; ++ty) {
            for (int tx = 0; tx < TW; ++tx) {
                Tile& t = own[(size_t)ty * TW + tx];
                const int x1 = std::min(W, (tx + 1) * TILE), y1 = std::min(H, (ty + 1) * TILE);
                // the fastest and the slowest one, then others that are different enough
                float mx = -1.f, mn = 1e30f;
                Vel a = {}, b = {};
                size_t ia = 0, ib = 0;
                for (int y = ty * TILE; y < y1; ++y) {
                    for (int x = tx * TILE; x < x1; ++x) {
                        if ( !solid(x, y) ) {
                            continue;
                        }
                        const Vel& v = V[(size_t)y * W + x];
                        const float l = reach(v, s0, s1);
                        if (l > mx) { mx = l; a = v; ia = (size_t)y * W + x; }
                        if (l < mn) { mn = l; b = v; ib = (size_t)y * W + x; }
                    }
                }
                if (mx < 0.f) {
                    continue;
                }
                const float tol = std::max(1.f, mx * 0.12f);
                addMotion(t, a, s0, s1, tol, in.front ? (*in.front)[ia] : 0.f);
                addMotion(t, b, s0, s1, tol, in.front ? (*in.front)[ib] : 0.f);
                for (int y = ty * TILE + 1; (y < y1) && (t.n < 4); y += 3) {
                    for (int x = tx * TILE + 1; (x < x1) && (t.n < 4); x += 3) {
                        if ( solid(x, y) ) {
                            addMotion(t, V[(size_t)y * W + x], s0, s1, tol, in.front ? (*in.front)[(size_t)y * W + x] : 0.f);
                        }
                    }
                }
            }
        }
    }, TH);
    };
    motions(V);

    // ---- measured vectors are soft where two motions meet: each pixel there takes the motion that fits the frames around
    if ( st.sharpen && in.now && (in.next || in.previous) ) {
        std::vector<Vel> sharp = V;
        pf([&](int r0, int r1) {
            const int R = 2, E = TILE + 2 * R;
            std::vector<float> d(E * E), cost(TILE * TILE);
            for (int ty = r0; ty < r1; ++ty) {
                for (int tx = 0; tx < TW; ++tx) {
                    Tile t;
                    for (int j = -2; j <= 2; ++j) {
                        for (int i = -2; i <= 2; ++i) {
                            if ( (tx + i < 0) || (ty + j < 0) || (tx + i >= TW) || (ty + j >= TH) ) {
                                continue;
                            }
                            const Tile& q = own[(size_t)(ty + j) * TW + tx + i];
                            for (int k = 0; k < q.n; ++k) {
                                addMotion(t, q.v[k], -1.f, 1.f, 2.f);
                            }
                        }
                    }
                    if (t.n < 2) {
                        continue;
                    }
                    const int X0 = tx * TILE, Y0 = ty * TILE;
                    float best[TILE * TILE];
                    signed char pick[TILE * TILE];
                    // -1: the vector of the pixel itself
                    for (int k = -1; k < t.n; ++k) {
                        std::fill(cost.begin(), cost.end(), 1e9f);
                        for (int q = 0; q < 2; ++q) {
                            const Gray* other = q ? in.previous : in.next;
                            if (!other) {
                                continue;
                            }
                            for (int y = 0; y < E; ++y) {
                                for (int x = 0; x < E; ++x) {
                                    const int X = std::max( 0, std::min(W - 1, X0 + x - R) ), Y = std::max( 0, std::min(H - 1, Y0 + y - R) );
                                    float dx, dy;
                                    at(k < 0 ? V[(size_t)Y * W + X] : t.v[k], q ? -1.f : 1.f, &dx, &dy);
                                    d[y * E + x] = std::min( 0.25f, std::fabs( other->bil(X + dx, Y + dy) - in.now->at(X, Y) ) );
                                }
                            }
                            for (int y = 0; y < TILE; ++y) {
                                for (int x = 0; x < TILE; ++x) {
                                    float a = 0.f;
                                    for (int j = 0; j <= 2 * R; ++j) {
                                        for (int i = 0; i <= 2 * R; ++i) { a += d[(y + j) * E + x + i]; }
                                    }
                                    cost[y * TILE + x] = std::min(cost[y * TILE + x], a);
                                }
                            }
                        }
                        for (int i = 0; i < TILE * TILE; ++i) {
                            if (k < 0) {
                                best[i] = cost[i] * 0.7f - 0.05f;   // changes only for a good reason
                                pick[i] = -1;
                            } else if (cost[i] < best[i]) {
                                best[i] = cost[i];
                                pick[i] = (signed char)k;
                            }
                        }
                    }
                    for (int y = 0; (y < TILE) && (Y0 + y < H); ++y) {
                        for (int x = 0; (x < TILE) && (X0 + x < W); ++x) {
                            if (pick[y * TILE + x] >= 0) {
                                sharp[(size_t)(Y0 + y) * W + X0 + x] = t.v[(int)pick[y * TILE + x]];
                            }
                        }
                    }
                }
            }
        }, TH);
        fixed.swap(sharp);
        now = &fixed;
        motions(fixed);
    }

    // ---- what is in front where two motions meet: the frames around know
    if ( !in.front && (st.order == 0.f) && in.now && (in.next || in.previous) ) {
        std::vector<float> votes( (size_t)TW * TH, 0.f );
        pf([&](int r0, int r1) {
            for (int ty = r0; ty < r1; ++ty) {
                for (int tx = 0; tx < TW; ++tx) {
                    // motions here and in the tiles around
                    Tile t;
                    for (int j = -1; j <= 1; ++j) {
                        for (int i = -1; i <= 1; ++i) {
                            if ( (tx + i < 0) || (ty + j < 0) || (tx + i >= TW) || (ty + j >= TH) ) {
                                continue;
                            }
                            const Tile& q = own[(size_t)(ty + j) * TW + tx + i];
                            for (int k = 0; k < q.n; ++k) {
                                addMotion(t, q.v[k], -1.f, 1.f, 3.f);
                            }
                        }
                    }
                    if (t.n < 2) {
                        continue;
                    }
                    float sum = 0.f;
                    for (int y = ty * TILE; y < std::min(H, (ty + 1) * TILE); y += 2) {
                        for (int x = tx * TILE; x < std::min(W, (tx + 1) * TILE); x += 2) {
                            for (int d = 0; d < 2; ++d) {
                                const Gray* other = d ? in.previous : in.next;
                                const float s = d ? -1.f : 1.f;
                                if (!other) {
                                    continue;
                                }
                                // two pixels that go to the same place: which one is there in the other frame?
                                float len[2] = { 0, 0 }, err[2] = { 0, 0 };
                                int hits = 0;
                                for (int k = 0; (k < t.n) && (hits < 2); ++k) {
                                    float dx, dy;
                                    at(t.v[k], s, &dx, &dy);
                                    const float qx = x - dx, qy = y - dy;
                                    if ( (qx < 0.f) || (qy < 0.f) || (qx > W - 1.f) || (qy > H - 1.f) ) {
                                        continue;
                                    }
                                    float ex, ey;
                                    at(velAt(qx, qy), s, &ex, &ey);
                                    if (std::fabs(ex - dx) + std::fabs(ey - dy) > 1.5f) {
                                        continue;
                                    }
                                    err[hits] = std::fabs( in.now->bil(qx, qy) - other->at(x, y) );
                                    len[hits] = dx * dx + dy * dy;
                                    ++hits;
                                }
                                if (hits == 2) {
                                    const float v = std::max( -0.2f, std::min(0.2f, err[1] - err[0]) );    // > 0: the first one is seen
                                    sum += (len[0] >= len[1]) ? v : -v;
                                }
                            }
                        }
                    }
                    votes[(size_t)ty * TW + tx] = sum;
                }
            }
        }, TH);
        for (int ty = 0; ty < TH; ++ty) {
            for (int tx = 0; tx < TW; ++tx) {
                float sum = 0.f;
                for (int j = -2; j <= 2; ++j) {
                    for (int i = -2; i <= 2; ++i) {
                        if ( (tx + i >= 0) && (ty + j >= 0) && (tx + i < TW) && (ty + j < TH) ) {
                            sum += votes[(size_t)(ty + j) * TW + tx + i];
                        }
                    }
                }
                own[(size_t)ty * TW + tx].order = sum < -0.5f ? -1.f : 1.f;
            }
        }
    }

    // ---- every motion goes to the tiles that it passes over while the shutter is open
    std::vector<Tile> tiles = own;
    for (int ty = 0; ty < TH; ++ty) {
        for (int tx = 0; tx < TW; ++tx) {
            const Tile& t = own[(size_t)ty * TW + tx];
            for (int k = 0; k < t.n; ++k) {
                const float l = reach(t.v[k], s0, s1);
                const float longest = std::max( std::fabs(s0), std::fabs(s1) );
                float mx, my;
                at(t.v[k], longest, &mx, &my);
                const int steps = 1 + (int)( std::max(l, std::sqrt(mx * mx + my * my) ) / (TILE * 0.5f) );
                int lx = -99999, ly = -99999;
                for (int q = 0; q <= steps; ++q) {
                    float dx, dy;
                    at(t.v[k], s0 + (s1 - s0) * q / steps, &dx, &dy);
                    const int ax = (int)std::floor( (tx * TILE + dx - 1.f) / TILE ), ay = (int)std::floor( (ty * TILE + dy - 1.f) / TILE );
                    if ( (ax == lx) && (ay == ly) ) {
                        continue;
                    }
                    lx = ax;
                    ly = ay;
                    for (int j = 0; j < 2 + 1; ++j) {
                        for (int i = 0; i < 2 + 1; ++i) {
                            const int X = ax + i, Y = ay + j;
                            // only tiles that the moved tile touches
                            if ( (X < 0) || (Y < 0) || (X >= TW) || (Y >= TH) || ( X * TILE > (tx + 1) * TILE + dx + 1.f ) || ( Y * TILE > (ty + 1) * TILE + dy + 1.f ) ) {
                                continue;
                            }
                            Tile& o = tiles[(size_t)Y * TW + X];
                            const float tol = std::max(1.f, l * 0.12f);
                            if ( !addMotion(o, t.v[k], s0, s1, tol, t.z[k]) ) {
                                // full: the fastest ones matter most
                                int slow = 1;
                                for (int z = 2; z < o.n; ++z) {
                                    if ( reach(o.v[z], s0, s1) < reach(o.v[slow], s0, s1) ) { slow = z; }
                                }
                                if (reach(o.v[slow], s0, s1) < l) { o.v[slow] = t.v[k]; o.z[slow] = t.z[k]; }
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- pixels
    if ( st.gpu && gpuBlur() && gpuBlur()(in, st, *now, tiles, TW, out) ) {
        return;
    }
    pf([&](int r0, int r1) {
        struct Hit { float c[4]; float score, w; };
        struct Hole { float s, w; };
        std::vector<Hole> hole( std::max(4, st.maxSamples) );
        for (int ty = r0; ty < r1; ++ty) {
            for (int tx = 0; tx < TW; ++tx) {
                const Tile& t = tiles[(size_t)ty * TW + tx];
                float len = 0.f;
                for (int k = 0; k < t.n; ++k) {
                    float x, y;
                    at(t.v[k], s0, &x, &y);
                    len = std::max( len, std::sqrt(x * x + y * y) );
                    at(t.v[k], s1, &x, &y);
                    len = std::max( len, std::sqrt(x * x + y * y) );
                    len = std::max( len, reach(t.v[k], s0, s1) );
                }
                if ( (t.n == 0) || (len < 0.25f) ) {
                    continue;   // still: already there
                }
                const int N = std::max( 3, std::min( st.maxSamples, (int)std::ceil(len) + 1 ) );
                const float inv = 1.f / N;
                const bool jitter = N < (int)(len * 0.7f);
                const bool single = t.n == 1;
                const float order = st.order != 0.f ? st.order : t.order;
                for (int y = ty * TILE; y < std::min(H, (ty + 1) * TILE); ++y) {
                    float* o = out.px(tx * TILE, y);
                    for (int x = tx * TILE; x < std::min(W, (tx + 1) * TILE); ++x, o += 4) {
                        float off = 0.5f;
                        if (jitter) {
                            // fine noise instead of steps, when there are fewer moments than pixels on the path
                            const float q = 52.9829189f * std::fmod(0.06711056f * x + 0.00583715f * y, 1.f);
                            off = q - std::floor(q);
                        }
                        float sum[4] = { 0, 0, 0, 0 }, open = 0.f;
                        int nb = 0;
                        if (single && !st.transparent && !st.cubic) {
                            // one motion in this part, on a closed picture: something is always here
                            APFXFlow::detail::f4 a = { 0, 0, 0, 0 };
                            for (int i = 0; i < N; ++i) {
                                const float s = s0 + (s1 - s0) * (i + off) * inv;
                                float gx, gy;
                                at(velAt( (float)x, (float)y ), s, &gx, &gy);
                                at(velAt(x - gx, y - gy), s, &gx, &gy);
                                a += rgba(C, x - gx, y - gy);
                            }
                            a *= inv;
                            std::memcpy(o, &a, 16);
                            continue;
                        }
                        for (int i = 0; i < N; ++i) {
                            const float s = s0 + (s1 - s0) * (i + off) * inv;
                            Hit h[MANY];
                            float hx[MANY], hy[MANY];
                            int n = 0;
                            for (int k = 0; k < t.n; ++k) {
                                float dx, dy;
                                at(t.v[k], s, &dx, &dy);
                                float qx = x - dx, qy = y - dy;
                                // the pixel that comes here has its own motion, a little different from the one of the tile
                                float gx = dx, gy = dy;
                                for (int it = 0; it < 2; ++it) {
                                    at(velAt(qx, qy), s, &gx, &gy);
                                    qx = x - gx;
                                    qy = y - gy;
                                }
                                const Vel& vq = velAt(qx, qy);
                                at(vq, s, &dx, &dy);
                                const float e = std::max( std::fabs(dx - gx), std::fabs(dy - gy) );
                                const float w = e < 0.6f ? 1.f : (e > 1.6f ? 0.f : 1.6f - e);
                                if (w <= 0.f) {
                                    continue;
                                }
                                bool same = false;
                                for (int z = 0; z < n; ++z) {
                                    same = same || ( (std::fabs(hx[z] - qx) < 1.5f) && (std::fabs(hy[z] - qy) < 1.5f) );
                                }
                                if (same) {
                                    continue;
                                }
                                Hit& q = h[n];
                                const bool outside = (qx < -0.5f) || (qy < -0.5f) || (qx > W - 0.5f) || (qy > H - 0.5f);
                                if (outside && st.transparent) {
                                    q.c[0] = q.c[1] = q.c[2] = q.c[3] = 0.f;
                                } else {
                                    if (st.cubic) {
                                        APFXFlow::samplePlane(C, qx, qy, 1, q.c);
                                    } else {
                                        const APFXFlow::detail::f4 v = rgba(C, qx, qy);
                                        std::memcpy(q.c, &v, 16);
                                    }
                                }
                                q.w = w;
                                if (in.front) {
                                    const int X = std::max( 0, std::min( W - 1, (int)(qx + 0.5f) ) ), Y = std::max( 0, std::min( H - 1, (int)(qy + 0.5f) ) );
                                    q.score = (*in.front)[(size_t)Y * W + X];
                                } else {
                                    q.score = order * reach(vq, s0, s1);
                                }
                                if ( st.transparent && (q.c[3] <= 0.f) && (q.c[0] == 0.f) && (q.c[1] == 0.f) && (q.c[2] == 0.f) ) {
                                    q.score = -1e29f;   // empty is behind everything
                                }
                                hx[n] = qx;
                                hy[n] = qy;
                                ++n;
                            }
                            // front to back
                            for (int a = 1; a < n; ++a) {
                                for (int b = a; (b > 0) && (h[b].score > h[b - 1].score); --b) {
                                    std::swap(h[b], h[b - 1]);
                                }
                            }
                            float left = 1.f;
                            for (int a = 0; (a < n) && (left > 1e-3f); ++a) {
                                const float g = left * h[a].w;
                                for (int c = 0; c < 4; ++c) { sum[c] += g * h[a].c[c]; }
                                left -= g * (st.transparent ? std::min( 1.f, std::max(0.f, h[a].c[3]) ) : 1.f);
                                if ( st.transparent && (a + 1 == n) ) {
                                    left = 0.f;     // nothing behind an element
                                }
                            }
                            if (left > 1e-3f) {
                                open += left;
                                hole[nb].s = s;
                                hole[nb].w = left;
                                ++nb;
                            }
                        }
                        if (open > 1e-3f) {
                            // Moments when nothing of the picture is here: the thing in front moved away and the frame does
                            // not have what is behind it. The background next to it, mirrored at the border, takes its place
                            int kb = 0;
                            for (int k = 1; k < t.n; ++k) {
                                const float a = in.front ? t.z[k] : order * reach(t.v[k], s0, s1), b = in.front ? t.z[kb] : order * reach(t.v[kb], s0, s1);
                                if (a < b) { kb = k; }
                            }
                            const Vel vb = t.v[kb];
                            const Vel& me = velAt( (float)x, (float)y );
                            float ox = 0.f, oy = 0.f;
                            if ( !single && (apart(me, vb, s0, s1) > 1.f) ) {
                                // the border: along the motion of the thing in front against the background, the nearest one
                                float ax, ay, bx, by;
                                at(me, s0, &ax, &ay);
                                at(vb, s0, &bx, &by);
                                float ux = ax - bx, uy = ay - by;
                                at(me, s1, &ax, &ay);
                                at(vb, s1, &bx, &by);
                                ux = ax - bx - ux;
                                uy = ay - by - uy;
                                const float l = std::max( 1e-3f, std::sqrt(ux * ux + uy * uy) );
                                ux /= l;
                                uy /= l;
                                const int most = (int)l + 4;
                                for (int d = 1; d <= most; ++d) {
                                    bool got = false;
                                    for (int g = 1; (g >= -1) && !got; g -= 2) {
                                        const float qx = x + ux * d * g, qy = y + uy * d * g;
                                        if ( (qx < 0.f) || (qy < 0.f) || (qx > W - 1.f) || (qy > H - 1.f) || (apart(velAt(qx, qy), vb, s0, s1) > 1.f) ) {
                                            continue;
                                        }
                                        got = true;
                                        const int fx = 2 * d;
                                        const float mx = x + ux * fx * g, my = y + uy * fx * g;
                                        const bool good = (mx >= 0.f) && (my >= 0.f) && (mx <= W - 1.f) && (my <= H - 1.f) && (apart(velAt(mx, my), vb, s0, s1) <= 1.f);
                                        ox = ux * g * (good ? fx : d + 1);
                                        oy = uy * g * (good ? fx : d + 1);
                                    }
                                    if (got) {
                                        break;
                                    }
                                }
                            }
                            for (int i = 0; i < nb; ++i) {
                                float dx, dy, c[4];
                                at(vb, hole[i].s, &dx, &dy);
                                APFXFlow::samplePlane(C, x + ox - dx, y + oy - dy, 0, c);
                                for (int k = 0; k < 4; ++k) { sum[k] += hole[i].w * c[k]; }
                            }
                        }
                        for (int c = 0; c < 4; ++c) { o[c] = sum[c] * inv; }
                    }
                }
            }
        }
    }, TH);
}
} // namespace APFXMotion

#endif // APFX_MOTIONBLUR_H
