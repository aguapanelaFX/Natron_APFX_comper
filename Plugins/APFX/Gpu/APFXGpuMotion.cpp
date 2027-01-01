/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// The motion measuring and the pictures made from it on the graphics card: the same steps as in APFXFlow.h,
// APFXVectorBlend.h and APFXMotionBlur.h. Every function gives false when the processor has to do it.

#include <algorithm>
#include <cmath>
#include <vector>

#include "APFXGpu.h"
#include "APFXFlow.h"
#include "APFXMotionBlur.h"
#include "APFXVectorBlend.h"

namespace {
using APFXGpu::Buffer;
using APFXGpu::F2;
using APFXGpu::F4;
using APFXGpu::Task;

#define APFX_CL_SAMPLING R"CL(
#define AT(x, y, w) ((size_t)(y) * (w) + (x))
static inline float pixel(__global const float* d, int w, int h, int x, int y) { return d[AT(clamp(x, 0, w - 1), clamp(y, 0, h - 1), w)]; }
// a value on a grid, bilinear, clamped
static inline float grid1(__global const float* m, int w, int h, float x, float y)
{
    if (w < 2 || h < 2) { return m[0]; }
    x = clamp(x, 0.f, (float)(w - 1)); y = clamp(y, 0.f, (float)(h - 1));
    const int ix = min(w - 2, (int)x), iy = min(h - 2, (int)y);
    const float ax = x - ix, ay = y - iy;
    const size_t i = AT(ix, iy, w);
    return mix(mix(m[i], m[i + 1], ax), mix(m[i + w], m[i + w + 1], ax), ay);
}
static inline float4 bilinear(__global const float4* p, int w, int h, float x, float y)
{
    x = clamp(x, 0.f, (float)(w - 1)); y = clamp(y, 0.f, (float)(h - 1));
    const int ix = min(w - 1, (int)x), iy = min(h - 1, (int)y), jx = min(w - 1, ix + 1), jy = min(h - 1, iy + 1);
    return mix(mix(p[AT(ix, iy, w)], p[AT(jx, iy, w)], x - ix), mix(p[AT(ix, jy, w)], p[AT(jx, jy, w)], x - ix), y - iy);
}
static inline float4 weights(float t)
{
    const float t2 = t * t, t3 = t2 * t;
    return (float4)(-0.5f * t3 + t2 - 0.5f * t, 1.5f * t3 - 2.5f * t2 + 1.f, -1.5f * t3 + 2.f * t2 + 0.5f * t, 0.5f * t3 - 0.5f * t2);
}
// filter 1: bicubic that stays between its 4 nearest pixels
static inline float4 look(__global const float4* p, int w, int h, float x, float y, int filter)
{
    if (filter == 0 || w < 4 || h < 4) { return bilinear(p, w, h, x, y); }
    x = clamp(x, 0.f, (float)(w - 1)); y = clamp(y, 0.f, (float)(h - 1));
    const int ix = min(w - 1, (int)x), iy = min(h - 1, (int)y);
    const float4 wx = weights(x - ix), wy = weights(y - iy);
    const float ky[4] = { wy.x, wy.y, wy.z, wy.w };
    const int x0 = max(ix - 1, 0), x2 = min(w - 1, ix + 1), x3 = min(w - 1, ix + 2);
    float4 sum = (float4)(0.f), lo = (float4)(0.f), hi = (float4)(0.f);
    for (int j = 0; j < 4; ++j) {
        __global const float4* r = p + (size_t)clamp(iy - 1 + j, 0, h - 1) * w;
        const float4 b = r[ix], c = r[x2];
        sum += ky[j] * (wx.x * r[x0] + wx.y * b + wx.z * c + wx.w * r[x3]);
        if (j == 1) { lo = min(b, c); hi = max(b, c); }
        if (j == 2) { lo = min(lo, min(b, c)); hi = max(hi, max(b, c)); }
    }
    return clamp(sum, lo, hi);
}
)CL"

// ---------------------------------------------------------------- measuring: one level of the pyramid
const char* const kFlow = APFX_CL_SAMPLING R"CL(
typedef struct { float T[64], W[64]; float2 G[64]; float sw, sgx, sgy, i11, i12, i22, m0; int ok; } Patch;
typedef struct { float cost, bx, by, mean; } Fit;

__kernel void gradients(__global const float* I, __global float2* G, int w, int h)
{
    const int x = get_global_id(0), y = get_global_id(1);
    G[AT(x, y, w)] = 0.5f * (float2)(pixel(I, w, h, x + 1, y) - pixel(I, w, h, x - 1, y), pixel(I, w, h, x, y + 1) - pixel(I, w, h, x, y - 1));
}

static inline void load(Patch* P, __global const float* I, __global const float2* G, __global const float* W, int weighted, int w, int px, int py)
{
    float sw = 0.f, st = 0.f, sgx = 0.f, sgy = 0.f, h11 = 0.f, h12 = 0.f, h22 = 0.f;
    for (int j = 0; j < 8; ++j) {
        for (int i = 0; i < 8; ++i) {
            const size_t q = AT(px + i, py + j, w);
            const float t = I[q], k = weighted ? W[q] : 1.f;
            const float2 g = G[q];
            P->T[j * 8 + i] = t; P->W[j * 8 + i] = k; P->G[j * 8 + i] = g;
            sw += k; st += k * t; sgx += k * g.x; sgy += k * g.y;
            h11 += k * g.x * g.x; h12 += k * g.x * g.y; h22 += k * g.y * g.y;
        }
    }
    P->sw = sw; P->sgx = sgx; P->sgy = sgy;
    P->ok = sw >= 0.05f * 64.f;
    P->m0 = P->ok ? st / sw : 0.f;
    P->i11 = P->i12 = P->i22 = 0.f;
    if (!P->ok) { return; }
    const float reg = 1e-6f * sw + 1e-9f;
    h11 += reg - sgx * sgx / sw; h22 += reg - sgy * sgy / sw; h12 -= sgx * sgy / sw;
    const float det = h11 * h22 - h12 * h12;
    if (!(det > 1e-18f)) { P->ok = 0; return; }
    P->i11 = h22 / det; P->i12 = -h12 / det; P->i22 = h11 / det;
}

static inline Fit fit(const Patch* P, __global const float* I, int w, int h, float x, float y)
{
    const float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy;
    const int ix = (int)fx, iy = (int)fy;
    const float w00 = (1.f - ax) * (1.f - ay), w10 = ax * (1.f - ay), w01 = (1.f - ax) * ay, w11 = ax * ay;
    const int inside = ix >= 0 && iy >= 0 && ix + 9 <= w && iy + 9 <= h;
    float above[9], se = 0.f, see = 0.f, sx = 0.f, sy = 0.f;
    for (int i = 0; i < 9; ++i) { above[i] = inside ? I[AT(ix + i, iy, w)] : pixel(I, w, h, ix + i, iy); }
    for (int j = 0; j < 8; ++j) {
        float left = inside ? I[AT(ix, iy + j + 1, w)] : pixel(I, w, h, ix, iy + j + 1);
        for (int i = 0; i < 8; ++i) {
            const int q = j * 8 + i;
            const float right = inside ? I[AT(ix + i + 1, iy + j + 1, w)] : pixel(I, w, h, ix + i + 1, iy + j + 1);
            const float e = above[i] * w00 + above[i + 1] * w10 + left * w01 + right * w11 - P->T[q], we = P->W[q] * e;
            above[i] = left; left = right;
            se += we; see += we * e; sx += P->G[q].x * we; sy += P->G[q].y * we;
        }
        above[8] = left;
    }
    Fit f;
    f.mean = se / P->sw;
    f.cost = max(0.f, see - se * f.mean);
    f.bx = sx - P->sgx * f.mean;
    f.by = sy - P->sgy * f.mean;
    return f;
}

static inline Fit descend(const Patch* P, __global const float* I, int w, int h, int px, int py, float2* at, int steps)
{
    float2 b = *at, c = b;
    Fit f = fit(P, I, w, h, px + c.x, py + c.y), best = f;
    for (int it = 0; it < steps; ++it) {
        float2 d = (float2)(P->i11 * f.bx + P->i12 * f.by, P->i12 * f.bx + P->i22 * f.by);
        const float sl = dot(d, d);
        if (sl > 4.f) { d *= 2.f / sqrt(sl); }
        c -= d;
        f = fit(P, I, w, h, px + c.x, py + c.y);
        if (f.cost < best.cost) { best = f; b = c; } else if (f.cost > 1.5f * best.cost) { break; }
        if (sl < 1e-4f) { break; }
    }
    *at = b;
    return best;
}

// result of a patch: u, v, m0, m1, ok, cost
__kernel void search(__global const float* I0, __global const float2* G, __global const float* W, __global const float* I1, __global const float* U, __global const float* V,
                     __global const int* xs, __global const int* ys, __global float8* out, int w, int h, int weighted, int steps, int across)
{
    const int c = get_global_id(0), r = get_global_id(1), nx = across, px = xs[c], py = ys[r];
    Patch P;
    load(&P, I0, G, W, weighted, w, px, py);
    float2 s = (float2)(grid1(U, w, h, px + 3.5f, py + 3.5f), grid1(V, w, h, px + 3.5f, py + 3.5f));
    if (!P.ok) { out[AT(c, r, nx)] = (float8)(s, P.m0, P.m0, 0.f, 0.f, 0.f, 0.f); return; }
    float c0 = fit(&P, I1, w, h, px + s.x, py + s.y).cost;
    const int dx[8] = { 1, -1, 0, 0, 1, -1, 1, -1 }, dy[8] = { 0, 0, 1, -1, 1, 1, -1, -1 };
    for (int q = 0; q < 8; ++q) {
        const float x = px + 3.5f + dx[q] * 12.f, y = py + 3.5f + dy[q] * 12.f;
        const float2 t = (float2)(grid1(U, w, h, x, y), grid1(V, w, h, x, y));
        if (fabs(t.x - s.x) < 0.25f && fabs(t.y - s.y) < 0.25f) { continue; }
        const float cq = fit(&P, I1, w, h, px + t.x, py + t.y).cost;
        if (cq < c0 * 0.98f) { c0 = cq; s = t; }
    }
    float2 v = s;
    Fit f = descend(&P, I1, w, h, px, py, &v, steps);
    if (dot(v - s, v - s) > 64.f) { v = s; f = fit(&P, I1, w, h, px + v.x, py + v.y); }
    out[AT(c, r, nx)] = (float8)(v, P.m0, P.m0 + f.mean, 1.f, f.cost, 0.f, 0.f);
}

// what fits best goes to the patches next to it
__kernel void spread(__global const float* I0, __global const float2* G, __global const float* W, __global const float* I1, __global const int* xs, __global const int* ys,
                     __global const float8* in, __global float8* out, int w, int h, int weighted, int ny, int across)
{
    const int c = get_global_id(0), r = get_global_id(1), nx = across, px = xs[c], py = ys[r];
    const float8 me = in[AT(c, r, nx)];
    out[AT(c, r, nx)] = me;
    if (me.s4 <= 0.f || me.s5 < 2e-4f * 64.f) { return; }
    Patch P;
    int loaded = 0;
    float2 b = me.s01;
    float bc = me.s5;
    const int dx[8] = { -1, 1, 0, 0, -2, 2, 0, 0 }, dy[8] = { 0, 0, -1, 1, 0, 0, -2, 2 };
    for (int q = 0; q < 8; ++q) {
        const int cc = c + dx[q], rr = r + dy[q];
        if (cc < 0 || rr < 0 || cc >= nx || rr >= ny) { continue; }
        const float8 n = in[AT(cc, rr, nx)];
        if (n.s4 <= 0.f || n.s5 > me.s5 || (fabs(n.s0 - b.x) < 0.25f && fabs(n.s1 - b.y) < 0.25f)) { continue; }
        if (!loaded) { load(&P, I0, G, W, weighted, w, px, py); loaded = 1; }
        const float cq = fit(&P, I1, w, h, px + n.s0, py + n.s1).cost;
        if (cq < 0.9f * bc) { bc = cq; b = n.s01; }
    }
    if (bc < me.s5) {
        const Fit f = descend(&P, I1, w, h, px, py, &b, 4);
        out[AT(c, r, nx)] = (float8)(b, me.s2, me.s2 + f.mean, 1.f, f.cost, 0.f, 0.f);
    }
}

// every pixel: average of the patches over it, by how well each one fits there. D: u, v, trust
__kernel void dense(__global const float* I0, __global const float* W, __global const float* I1, __global const float* U, __global const float* V, __global const int* xs,
                    __global const int* ys, __global const float8* in, __global float4* D, int w, int h, int weighted, int nx, int ny, int st)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const size_t i = AT(x, y, w);
    const int c0 = min(nx - 1, max(0, x - 7 + st - 1) / st), r0 = min(ny - 1, max(0, y - 7 + st - 1) / st);
    float su = 0.f, sv = 0.f, sw = 0.f;
    const float here = I0[i], k = weighted ? W[i] : 1.f;
    for (int r = r0; r < ny && ys[r] <= y; ++r) {
        if (ys[r] + 8 <= y) { continue; }
        for (int c = c0; c < nx && xs[c] <= x; ++c) {
            if (xs[c] + 8 <= x) { continue; }
            const float8 p = in[AT(c, r, nx)];
            if (p.s4 <= 0.f) { continue; }
            const float X = x + p.s0, Y = y + p.s1, fx = floor(X), fy = floor(Y), ax = X - fx, ay = Y - fy;
            const int ix = (int)fx, iy = (int)fy;
            const float s = mix(mix(pixel(I1, w, h, ix, iy), pixel(I1, w, h, ix + 1, iy), ax), mix(pixel(I1, w, h, ix, iy + 1), pixel(I1, w, h, ix + 1, iy + 1), ax), ay);
            const float d = s - here + (p.s2 - p.s3), g = k / sqrt(d * d + 1.6e-5f);
            su += g * p.s0; sv += g * p.s1; sw += g;
        }
    }
    D[i] = sw > 0.f ? (float4)(su / sw, sv / sw, sw / (sw + 25.f), 0.f) : (float4)(U[i], V[i], 0.f, 0.f);
}

// how much every pixel belongs to its neighbours on the right and above (next row)
__kernel void ties(__global const float* I0, __global float2* N, int w, int h, float lambda)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const size_t i = AT(x, y, w);
    const float a = I0[i], inv = 1.f / (2.f * 0.03f * 0.03f);
    float2 n = (float2)(0.f);
    if (x + 1 < w) { const float d = I0[i + 1] - a; n.x = lambda * exp(-d * d * inv); }
    if (y + 1 < h) { const float d = I0[i + w] - a; n.y = lambda * exp(-d * d * inv); }
    N[i] = n;
}

__kernel void smooth(__global const float4* D, __global const float2* N, __global const float2* in, __global float2* out, int w, int h)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const size_t i = AT(x, y, w);
    const float4 d = D[i];
    const float2 n = N[i], m = in[i];
    const float l = x > 0 ? N[i - 1].x : 0.f, e = y > 0 ? N[i - w].y : 0.f;
    float2 s = d.z * d.xy + 1e-9f * m;
    if (x + 1 < w) { s += n.x * in[i + 1]; }
    if (x > 0) { s += l * in[i - 1]; }
    if (y + 1 < h) { s += n.y * in[i + w]; }
    if (y > 0) { s += e * in[i - w]; }
    out[i] = s / (d.z + n.x + l + n.y + e + 1e-9f);
}

__kernel void start(__global const float4* D, __global float2* out, int across) { const size_t i = get_global_id(1) * across + get_global_id(0); out[i] = D[i].xy; }
__kernel void split(__global const float4* D, __global const float2* in, __global float4* out, int across) { const size_t i = get_global_id(1) * across + get_global_id(0); out[i] = (float4)(in[i], D[i].z, 0.f); }
)CL";

bool
refine(const APFXFlow::Gray& I0, const APFXFlow::Gray& I1, const APFXFlow::Gray* W, APFXFlow::Field& flow, std::vector<float>& conf, const APFXFlow::Params& prm, bool finest)
{
    const int w = I0.w, h = I0.h;
    const size_t n = (size_t)w * h;
    // small levels are done before the card has started. The wide search of the small ones is only on the processor
    if ( (n < 200000) || (w <= 640) || (w < 9) || (h < 9) || (I1.w != w) || (I1.h != h) ) {
        return false;
    }
    const int st = finest ? 3 : 4;
    const std::vector<int> xs = APFXFlow::detail::grid(w, 8, st), ys = APFXFlow::detail::grid(h, 8, st);
    const int nx = (int)xs.size(), ny = (int)ys.size();
    Task t( n * 80 + (size_t)nx * ny * 64 );
    if ( !t.ok() ) {
        return false;
    }
    const int weighted = W ? 1 : 0;
    const Buffer a = t.upload(I0.d.data(), n * 4), b = t.upload(I1.d.data(), n * 4), k = W ? t.upload(W->d.data(), n * 4) : t.make(16);
    const Buffer u = t.upload(flow.u.data(), n * 4), v = t.upload(flow.v.data(), n * 4);
    const Buffer px = t.upload(xs.data(), xs.size() * 4), py = t.upload(ys.data(), ys.size() * 4);
    const Buffer g = t.make(n * 8), p0 = t.make( (size_t)nx * ny * 32 ), p1 = t.make( (size_t)nx * ny * 32 ), d = t.make(n * 16);
    Buffer c0 = t.make(n * 8), c1 = t.make(n * 8);
    t.run(kFlow, "gradients", w, h, 4, a, g, w, h);
    t.run(kFlow, "search", nx, ny, 1500, a, g, k, b, u, v, px, py, p0, w, h, weighted, std::max(1, prm.iterations), nx);
    t.run(kFlow, "spread", nx, ny, 600, a, g, k, b, px, py, p0, p1, w, h, weighted, ny, nx);
    t.run(kFlow, "dense", w, h, 50, a, k, b, u, v, px, py, p1, d, w, h, weighted, nx, ny, st);
    t.run(kFlow, "ties", w, h, 3, a, g, w, h, 0.15f + prm.smoothness * 1.6f);
    t.run(kFlow, "start", w, h, 1, d, c0, w);
    const int passes = (int)std::lround( 1.f + prm.smoothness * (finest ? 6.f : 4.f) );
    for (int i = 0; i < passes; ++i) {
        t.run(kFlow, "smooth", w, h, 8, d, g, c0, c1, w, h);
        std::swap(c0, c1);
    }
    std::vector<float> o(n * 4);
    t.run(kFlow, "split", w, h, 1, d, c0, d, w);
    if ( !t.read(d, o.data(), n * 16) ) {
        return false;
    }
    conf.resize(n);
    for (size_t i = 0; i < n; ++i) {
        flow.u[i] = o[i * 4];
        flow.v[i] = o[i * 4 + 1];
        conf[i] = o[i * 4 + 2];
    }

    return true;
}

// ---------------------------------------------------------------- the frame between two frames
const char* const kBetween = APFX_CL_SAMPLING R"CL(
__kernel void between(__global const float4* A, __global const float4* B, __global const float* g6, __global float4* out, __global float2* seen,
                      int w, int h, int fw, int fh, float scale, float a, int filter, int want)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const float gx = clamp((x + 0.5f) / scale - 0.5f, 0.f, (float)(fw - 1)), gy = clamp((y + 0.5f) / scale - 0.5f, 0.f, (float)(fh - 1));
    const int ix = min(max(0, fw - 2), (int)gx), iy = min(max(0, fh - 2), (int)gy), jx = min(fw - 1, ix + 1), jy = min(fh - 1, iy + 1);
    const float ax = fw < 2 ? 0.f : gx - ix, ay = fh < 2 ? 0.f : gy - iy;
    float g[6];
    for (int k = 0; k < 6; ++k) {
        g[k] = mix(mix(g6[AT(ix, iy, fw) * 6 + k], g6[AT(jx, iy, fw) * 6 + k], ax), mix(g6[AT(ix, jy, fw) * 6 + k], g6[AT(jx, jy, fw) * 6 + k], ax), ay);
    }
    float wa = (1.f - a) * g[4], wb = a * g[5];
    if (wa + wb < 1e-3f) { wa = 1.f - a; wb = a; }
    out[AT(x, y, w)] = (wa * look(A, w, h, x + g[0] * scale, y + g[1] * scale, filter) + wb * look(B, w, h, x + g[2] * scale, y + g[3] * scale, filter)) / (wa + wb);
    if (want) { seen[AT(x, y, w)] = (float2)(1.f - g[4], 1.f - g[5]); }
}
)CL";

bool
between(const APFXOps::Plane& A, const APFXOps::Plane& B, const std::vector<float>& g6, int fw, int fh, float scale, float a, int filter, APFXOps::Plane& out, APFXOps::Plane* seen)
{
    const int w = A.w, h = A.h;
    const size_t n = (size_t)w * h;
    if ( (A.c != 4) || (B.c != 4) || (B.w != w) || (B.h != h) || (n < 200000) ) {
        return false;
    }
    Task t(n * 56 + g6.size() * 4);
    if ( !t.ok() ) {
        return false;
    }
    const Buffer x = t.upload(A.d.data(), n * 16), y = t.upload(B.d.data(), n * 16), g = t.upload(g6.data(), g6.size() * 4), o = t.make(n * 16), s = t.make(seen ? n * 8 : 16);
    t.run(kBetween, "between", w, h, 60, x, y, g, o, s, w, h, fw, fh, scale, a, filter, seen ? 1 : 0);

    return t.read(o, out.d.data(), n * 16) && ( !seen || t.read(s, seen->d.data(), n * 8) );
}

// ---------------------------------------------------------------- neighbour frames pushed onto this one and put together
const char* const kBlend = APFX_CL_SAMPLING R"CL(
__kernel void toLog(__global float4* p, int across)
{
    const size_t i = get_global_id(1) * across + get_global_id(0);
    const float4 v = p[i];
    p[i] = (float4)(log1p(max((float3)(-0.99f), v.xyz)), v.w);
}

// op 0: sum, 1: smallest, 2: largest, 3: keep it
__kernel void push(__global const float4* frame, __global const float* U, __global const float* V, __global const float* CU, __global const float* CV, __global float4* sum,
                   int w, int h, int fw, int fh, float scale, int cw, int ch, float cscale, int moves, int corrected, int filter, int op, int first)
{
    const int x = get_global_id(0), y = get_global_id(1);
    float px = x, py = y;
    if (corrected) {
        const float gx = (x + 0.5f) / cscale - 0.5f, gy = (y + 0.5f) / cscale - 0.5f;
        px -= grid1(CU, cw, ch, gx, gy) * cscale; py -= grid1(CV, cw, ch, gx, gy) * cscale;
    }
    float sx = px, sy = py;
    if (moves) {
        const float gx = (px + 0.5f) / scale - 0.5f, gy = (py + 0.5f) / scale - 0.5f;
        sx += grid1(U, fw, fh, gx, gy) * scale; sy += grid1(V, fw, fh, gx, gy) * scale;
    }
    const float4 c = look(frame, w, h, sx, sy, filter);
    const size_t i = AT(x, y, w);
    sum[i] = (first || op == 3) ? c : op == 1 ? min(sum[i], c) : op == 2 ? max(sum[i], c) : sum[i] + c;
}

__kernel void median(__global const float4* a, __global const float4* b, __global const float4* c, __global const float4* d, __global const float4* e, __global const float4* f,
                     __global const float4* g, __global const float4* h, __global const float4* j, __global const float4* k, __global const float4* l, __global float4* out, int n, int across)
{
    const size_t i = get_global_id(1) * across + get_global_id(0);
    float4 v[11];
    v[0] = a[i];
    if (n > 1) { v[1] = b[i]; }  if (n > 2) { v[2] = c[i]; }  if (n > 3) { v[3] = d[i]; }  if (n > 4) { v[4] = e[i]; }  if (n > 5) { v[5] = f[i]; }
    if (n > 6) { v[6] = g[i]; }  if (n > 7) { v[7] = h[i]; }  if (n > 8) { v[8] = j[i]; }  if (n > 9) { v[9] = k[i]; }  if (n > 10) { v[10] = l[i]; }
    for (int p = 1; p < n; ++p) {
        for (int q = p; q > 0; --q) { const float4 s = min(v[q - 1], v[q]); v[q] = max(v[q - 1], v[q]); v[q - 1] = s; }
    }
    out[i] = (n & 1) ? v[n / 2] : 0.5f * (v[n / 2] + v[n / 2 - 1]);
}

__kernel void finish(__global float4* p, __global const float4* now, float scale, int logs, int keep, int limit, int mult, int across)
{
    const size_t i = get_global_id(1) * across + get_global_id(0);
    float4 v = p[i] * scale;
    if (logs) { v.xyz = expm1(v.xyz); }
    if (keep) { v.w = now[i].w; }
    if (limit) { v.w = clamp(v.w, 0.f, 1.f); }
    if (mult) { v.xyz *= v.w; }
    p[i] = v;
}
)CL";

// work: the prepared frames (not in log yet), V: vectors to them, both by offset + R. C: correction, may be empty
bool
blend(const std::vector<APFXOps::Plane>& work, const std::vector<bool>& have, const std::vector<const APFXFlow::Field*>& V, int R, int br, const APFXVB::Settings& st,
      const APFXFlow::Field& C, const APFXOps::Plane& now, APFXOps::Plane& out)
{
    const int w = now.w, h = now.h;
    const size_t n = (size_t)w * h;
    int count = 0;
    for (int k = -br; k <= br; ++k) { count += have[k + R] ? 1 : 0; }
    if ( (n < 200000) || (count < 1) || (count > 11) ) {
        return false;
    }
    const bool median = st.blendOp == APFXVB::eBlendMedian, corrected = !C.empty();
    Task t( n * ( 48 + 16 * (median ? count : 1) ) );
    if ( !t.ok() ) {
        return false;
    }
    const Buffer none = t.make(16);
    const Buffer cu = corrected ? t.upload(C.u.data(), C.u.size() * 4) : none, cv = corrected ? t.upload(C.v.data(), C.v.size() * 4) : none;
    Buffer sum = t.make(n * 16);
    Buffer kept[11];
    const int op = median ? 3 : (st.blendOp == APFXVB::eBlendMin ? 1 : (st.blendOp == APFXVB::eBlendMax ? 2 : 0));
    int i = 0;
    for (int k = -br; (k <= br) && t.ok(); ++k) {
        if (!have[k + R]) {
            continue;
        }
        const APFXFlow::Field* f = k ? V[k + R] : NULL;
        const Buffer p = t.upload(work[k + R].d.data(), n * 16);
        const Buffer u = f ? t.upload(f->u.data(), f->u.size() * 4) : none, v = f ? t.upload(f->v.data(), f->v.size() * 4) : none;
        if (st.logSpace) {
            t.run(kBlend, "toLog", w, h, 2, p, w);
        }
        if (median) {
            kept[i] = t.make(n * 16);
        }
        t.run(kBlend, "push", w, h, 40, p, u, v, cu, cv, median ? kept[i] : sum, w, h, f ? f->w : 1, f ? f->h : 1, f ? f->scale : 1.f, C.w, C.h, C.scale, f ? 1 : 0, corrected ? 1 : 0,
              st.filter, op, i == 0 ? 1 : 0);
        ++i;
    }
    if (median) {
        for (int q = count; q < 11; ++q) { kept[q] = none; }
        t.run(kBlend, "median", w, h, 30, kept[0], kept[1], kept[2], kept[3], kept[4], kept[5], kept[6], kept[7], kept[8], kept[9], kept[10], sum, count, w);
    }
    const Buffer a = st.keepAlpha ? t.upload(now.d.data(), n * 16) : none;
    t.run(kBlend, "finish", w, h, 3, sum, a, st.blendOp == APFXVB::eBlendAverage ? 1.f / count : 1.f, st.logSpace ? 1 : 0, st.keepAlpha ? 1 : 0, st.clampAlpha ? 1 : 0, st.unpremult ? 1 : 0, w);

    return t.read(sum, out.d.data(), n * 16);
}

// ---------------------------------------------------------------- motion blur
const char* const kMotion = APFX_CL_SAMPLING R"CL(
#define TILE 16
#define MANY 6
typedef struct { int n; float order; float v[MANY * 4]; float z[MANY]; } Tile;
typedef struct { float4 c; float score, w; float2 at; } Hit;

static inline float2 path(float4 v, float s) { return (v.xy + v.zw * s) * s; }
static inline float reach(float4 v, float s0, float s1) { return length(path(v, s1) - path(v, s0)); }
static inline float apart(float4 a, float4 b, float s0, float s1)
{
    const float2 p = fabs(path(b, s0) - path(a, s0)), q = fabs(path(b, s1) - path(a, s1));
    return max(max(p.x, p.y), max(q.x, q.y));
}
static inline size_t near(int W, int H, float2 p) { return AT(clamp((int)(p.x + 0.5f), 0, W - 1), clamp((int)(p.y + 0.5f), 0, H - 1), W); }

__kernel void blur(__global const float4* C, __global const float4* V, __global const float* front, __global const Tile* tiles, __global float4* out,
                   int W, int H, int TW, float s0, float s1, int most, float setOrder, int transparent, int cubic, int depth)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const size_t here = AT(x, y, W);
    __global const Tile* t = tiles + AT(x / TILE, y / TILE, TW);
    const int tn = t->n;
    float4 tv[MANY];
    float len = 0.f;
    for (int k = 0; k < tn; ++k) {
        tv[k] = vload4(k, t->v);
        len = max(len, max(max(length(path(tv[k], s0)), length(path(tv[k], s1))), reach(tv[k], s0, s1)));
    }
    if (tn == 0 || len < 0.25f) { out[here] = C[here]; return; }
    const int N = max(3, min(most, (int)ceil(len) + 1));
    const float inv = 1.f / N, order = setOrder != 0.f ? setOrder : t->order;
    float off = 0.5f;
    if (N < (int)(len * 0.7f)) {
        const float q = 52.9829189f * fmod(0.06711056f * x + 0.00583715f * y, 1.f);
        off = q - floor(q);
    }
    const float2 me = (float2)((float)x, (float)y);
    float4 sum = (float4)(0.f);
    if (tn == 1 && !transparent && !cubic) {
        const float4 own = V[here];
        for (int i = 0; i < N; ++i) {
            const float s = s0 + (s1 - s0) * (i + off) * inv;
            const float2 p = me - path(V[near(W, H, me - path(own, s))], s);
            sum += bilinear(C, W, H, p.x, p.y);
        }
        out[here] = sum * inv;
        return;
    }
    int known = 0;      // the background for the holes is looked for when there is one
    float4 vb = (float4)(0.f);
    float2 shift = (float2)(0.f);
    for (int i = 0; i < N; ++i) {
        const float s = s0 + (s1 - s0) * (i + off) * inv;
        Hit h[MANY];
        int n = 0;
        for (int k = 0; k < tn; ++k) {
            float2 d = path(tv[k], s), q = me - d, g = d;
            for (int it = 0; it < 2; ++it) { g = path(V[near(W, H, q)], s); q = me - g; }
            const size_t at = near(W, H, q);
            const float4 vq = V[at];
            d = fabs(path(vq, s) - g);
            const float e = max(d.x, d.y), w = e < 0.6f ? 1.f : (e > 1.6f ? 0.f : 1.6f - e);
            if (w <= 0.f) { continue; }
            int same = 0;
            for (int z = 0; z < n; ++z) { same = same || (fabs(h[z].at.x - q.x) < 1.5f && fabs(h[z].at.y - q.y) < 1.5f); }
            if (same) { continue; }
            Hit o;
            const int outside = q.x < -0.5f || q.y < -0.5f || q.x > W - 0.5f || q.y > H - 0.5f;
            o.c = (outside && transparent) ? (float4)(0.f) : look(C, W, H, q.x, q.y, cubic);
            o.w = w;
            o.at = q;
            o.score = depth ? front[at] : order * reach(vq, s0, s1);
            if (transparent && o.c.w <= 0.f && o.c.x == 0.f && o.c.y == 0.f && o.c.z == 0.f) { o.score = -1e29f; }
            // front to back
            int b = n++;
            for (; b > 0 && o.score > h[b - 1].score; --b) { h[b] = h[b - 1]; }
            h[b] = o;
        }
        float left = 1.f;
        for (int a = 0; a < n && left > 1e-3f; ++a) {
            const float g = left * h[a].w;
            sum += g * h[a].c;
            left -= g * (transparent ? clamp(h[a].c.w, 0.f, 1.f) : 1.f);
            if (transparent && a + 1 == n) { left = 0.f; }
        }
        if (left <= 1e-3f) { continue; }
        if (!known) {
            known = 1;
            int kb = 0;
            for (int k = 1; k < tn; ++k) {
                const float a = depth ? t->z[k] : order * reach(tv[k], s0, s1), b = depth ? t->z[kb] : order * reach(tv[kb], s0, s1);
                if (a < b) { kb = k; }
            }
            vb = tv[kb];
            const float4 own = V[here];
            if (tn > 1 && apart(own, vb, s0, s1) > 1.f) {
                float2 u = path(own, s1) - path(vb, s1) - (path(own, s0) - path(vb, s0));
                const float l = max(1e-3f, length(u));
                u /= l;
                const int far = (int)l + 4;
                int got = 0;
                for (int d = 1; d <= far && !got; ++d) {
                    for (int g = 1; g >= -1 && !got; g -= 2) {
                        const float2 q = me + u * (float)(d * g);
                        if (q.x < 0.f || q.y < 0.f || q.x > W - 1.f || q.y > H - 1.f || apart(V[near(W, H, q)], vb, s0, s1) > 1.f) { continue; }
                        got = 1;
                        const float2 m = me + u * (float)(2 * d * g);
                        const int good = m.x >= 0.f && m.y >= 0.f && m.x <= W - 1.f && m.y <= H - 1.f && apart(V[near(W, H, m)], vb, s0, s1) <= 1.f;
                        shift = u * (float)(g * (good ? 2 * d : d + 1));
                    }
                }
            }
        }
        const float2 p = me + shift - path(vb, s);
        sum += left * bilinear(C, W, H, p.x, p.y);
    }
    out[here] = sum * inv;
}
)CL";

struct ClTile { int n; float order; float v[24]; float z[6]; };

bool
blurred(const APFXMotion::Input& in, const APFXMotion::Settings& st, const std::vector<APFXMotion::Vel>& vel, const std::vector<APFXMotion::detail::Tile>& tiles, int TW, APFXOps::Plane& out)
{
    const int w = in.color->w, h = in.color->h;
    const size_t n = (size_t)w * h;
    if (n < 200000) {
        return false;
    }
    std::vector<ClTile> ct( tiles.size() );
    double longest = 0., many = 0.;
    for (size_t i = 0; i < tiles.size(); ++i) {
        const APFXMotion::detail::Tile& a = tiles[i];
        ct[i].n = a.n;
        ct[i].order = a.order;
        for (int k = 0; k < APFXMotion::detail::MANY; ++k) {
            const APFXMotion::Vel v = k < a.n ? a.v[k] : APFXMotion::Vel();
            ct[i].v[k * 4] = v.au; ct[i].v[k * 4 + 1] = v.av; ct[i].v[k * 4 + 2] = v.cu; ct[i].v[k * 4 + 3] = v.cv;
            ct[i].z[k] = k < a.n ? a.z[k] : 0.f;
            if (k < a.n) { longest = std::max<double>( longest, APFXMotion::detail::reach(v, st.open, st.close) ); }
        }
        many += a.n;
    }
    Task t( n * 52 + ct.size() * sizeof(ClTile) );
    if ( !t.ok() ) {
        return false;
    }
    const Buffer c = t.upload(in.color->d.data(), n * 16), v = t.upload(vel.data(), n * 16), f = in.front ? t.upload(in.front->data(), n * 4) : t.make(16);
    const Buffer q = t.upload( ct.data(), ct.size() * sizeof(ClTile) ), o = t.make(n * 16);
    const double looks = std::min<double>(st.maxSamples, longest + 2.) * std::max( 1., many / std::max<size_t>( 1, ct.size() ) ) * (st.cubic ? 20. : 8.);
    t.run(kMotion, "blur", w, h, looks, c, v, f, q, o, w, h, TW, st.open, st.close, st.maxSamples, st.order, st.transparent ? 1 : 0, st.cubic ? 1 : 0, in.front ? 1 : 0);

    return t.read(o, out.d.data(), n * 16);
}

struct Register
{
    Register()
    {
        APFXFlow::gpu().refine = refine;
        APFXFlow::gpu().between = between;
        APFXVB::gpuBlend() = blend;
        APFXMotion::gpuBlur() = blurred;
    }
} registered;
} // namespace
