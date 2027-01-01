/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "APFXGpuImage.h"

#include <algorithm>
#include <cmath>

#include "APFXGpu.h"

namespace APFXGpu {
namespace {

const char* const kDefocus = R"CL(
#define AT(x, y, w) ((size_t)(y) * (w) + (x))

// colours before the blur, then sums along the row (one more than pixels)
__kernel void rows(__global const float4* src, __global float4* P, int w, float threshold, float boost, float gamma)
{
    const int y = get_global_id(1);
    __global const float4* s = src + (size_t)y * w;
    __global float4* p = P + (size_t)y * (w + 1);
    float4 a = (float4)(0.f);
    p[0] = a;
    for (int x = 0; x < w; ++x) {
        float4 c = s[x];
        if (boost > 0.f) {
            const float l = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
            if (l > threshold) { c.xyz *= 1.f + boost * (l - threshold) / max(l, 1e-6f); }
        }
        if (gamma != 1.f) {
            if (c.x > 0.f) { c.x = pow(c.x, gamma); }
            if (c.y > 0.f) { c.y = pow(c.y, gamma); }
            if (c.z > 0.f) { c.z = pow(c.z, gamma); }
        }
        a += c;
        p[x + 1] = a;
    }
}

// the sum up to a position between two pixels; outside: the last pixel goes on (extend) or nothing
static inline float4 upTo(__global const float4* p, int n, float a, int extend)
{
    if (!extend) { a = clamp(a, 0.f, (float)n); }
    const int i = clamp((int)floor(a), 0, n - 1);
    return p[i] + (p[i + 1] - p[i]) * (a - i);
}

// K: row, left, right, weight
__kernel void blur(__global const float4* P, __global const float4* K, __global float4* out, int count, int w, int h, int dx, int dy, int extend, float inv, float gamma, int across)
{
    const int x = get_global_id(0), y = get_global_id(1), bx = x + dx, by = y + dy;
    float4 sum = (float4)(0.f);
    for (int i = 0; i < count; ++i) {
        const float4 k = K[i];
        int r = by + (int)k.x;
        if (r < 0 || r >= h) {
            if (!extend) { continue; }
            r = clamp(r, 0, h - 1);
        }
        __global const float4* p = P + (size_t)r * (w + 1);
        sum += k.w * (upTo(p, w, bx + k.z + 0.5f, extend) - upTo(p, w, bx + k.y + 0.5f, extend));
    }
    sum *= inv;
    if (gamma != 1.f) {
        if (sum.x > 0.f) { sum.x = pow(sum.x, gamma); }
        if (sum.y > 0.f) { sum.y = pow(sum.y, gamma); }
        if (sum.z > 0.f) { sum.z = pow(sum.z, gamma); }
    }
    out[AT(x, y, across)] = sum;
}

__kernel void empty(__global float4* out, int across) { out[AT(get_global_id(0), get_global_id(1), across)] = (float4)(0.f); }

// one layer of a ZDefocus: sums of its pixels on the part (x0, y0, w, h) of the picture
__kernel void layerRows(__global const float4* src, __global const char* layer, __global float4* P, int sw, int x0, int y0, int w, int which)
{
    const int y = get_global_id(1);
    const size_t o = AT(x0, y0 + y, sw);
    __global float4* p = P + (size_t)y * (w + 1);
    float4 a = (float4)(0.f);
    p[0] = a;
    for (int x = 0; x < w; ++x) {
        if (layer[o + x] == which) { a += src[o + x]; }
        p[x + 1] = a;
    }
}

// its blur, over what is there. origin (ox, oy): the first pixel of this job in the output; (dx, dy): from the output to the part
__kernel void layerOver(__global const float4* src, __global const char* layer, __global const float4* P, __global const float4* K, __global const int* from, __global const int* to,
                        __global float4* out, int count, int sw, int x0, int y0, int w, int h, int which, int ow, int ox, int oy, int dx, int dy, int rowsAt, float inv, int exact)
{
    const int x = get_global_id(0) + ox, y = get_global_id(1) + oy, bx = x + dx, by = y + dy;
    float4 sum = (float4)(0.f);
    int any = 0;
    for (int i = 0; i < count; ++i) {
        const float4 k = K[i];
        const int r = by + (int)k.x;
        if (r < 0 || r >= h) { continue; }
        const int f = from[rowsAt + r] - x0, t = to[rowsAt + r] - x0;
        const float a = clamp(bx + k.y + 0.5f, 0.f, (float)w), b = clamp(bx + k.z + 0.5f, 0.f, (float)w);
        if (f >= t || b <= f || a >= t) { continue; }
        any = 1;
        __global const float4* p = P + (size_t)r * (w + 1);
        if (!exact) {
            sum += k.w * (upTo(p, w, b, 0) - upTo(p, w, a, 0));
            continue;
        }
        // small ones: the pixels themselves, so that what is sharp stays exactly as it was
        const size_t o = AT(x0, y0 + r, sw);
        const int ia = min(w - 1, (int)a), ib = (int)b;
        const float4 va = layer[o + ia] == which ? src[o + ia] : (float4)(0.f);
        if (ia == ib) { sum += k.w * (b - a) * va; continue; }
        float4 s = (ib > ia + 1 ? p[ib] - p[ia + 1] : (float4)(0.f)) + va * (ia + 1 - a);
        if (ib < w && layer[o + ib] == which) { s += src[o + ib] * (b - ib); }
        sum += k.w * s;
    }
    if (!any) { return; }
    sum *= inv;
    const size_t q = AT(x, y, ow);
    out[q] = sum + out[q] * max(0.f, 1.f - sum.w);
}
)CL";

std::vector<float>
rowsOf(const APFXDefocus::Kernel& K)
{
    std::vector<float> r;
    for (size_t i = 0; i < K.rows.size(); ++i) {
        r.push_back( (float)K.rows[i].dy );
        r.push_back(K.rows[i].left);
        r.push_back(K.rows[i].right);
        r.push_back(K.rows[i].weight);
    }

    return r;
}

// ---------------------------------------------------------------- FFT
const char* const kFFT = R"CL(
#define AT(x, y, w) ((size_t)(y) * (w) + (x))
static inline float2 mul(float2 a, float2 b) { return (float2)(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x); }

// One step of a transform of n values, 'gap' apart in memory, for every line ('line' apart). Self sorting. s: 1, 4, 16 ...
// w: table of the circle. side -1: the other way (not scaled)
__kernel void four(__global const float2* in, __global float2* out, __global const float2* w, int n, int gap, int line, int s, float side)
{
    const int j = get_global_id(0), q = j % s, p = j / s, d = n / 4;
    const size_t base = (size_t)get_global_id(1) * line;
    const float2 a = in[base + (size_t)j * gap], b = in[base + (size_t)(j + d) * gap], c = in[base + (size_t)(j + 2 * d) * gap], e = in[base + (size_t)(j + 3 * d) * gap];
    const float2 u = a + c, v = a - c, x = b + e, y = (b - e).yx * (float2)(-1.f, 1.f) * side;
    float2 w1 = w[p * s], w2 = w[2 * p * s], w3 = w[3 * p * s];
    w1.y *= side; w2.y *= side; w3.y *= side;
    const int o = 4 * p * s + q;
    out[base + (size_t)o * gap] = u + x;
    out[base + (size_t)(o + s) * gap] = mul(v - y, w1);
    out[base + (size_t)(o + 2 * s) * gap] = mul(u - x, w2);
    out[base + (size_t)(o + 3 * s) * gap] = mul(v + y, w3);
}
__kernel void two(__global const float2* in, __global float2* out, int n, int gap, int line)
{
    const int j = get_global_id(0), d = n / 2;
    const size_t base = (size_t)get_global_id(1) * line;
    const float2 a = in[base + (size_t)j * gap], b = in[base + (size_t)(j + d) * gap];
    out[base + (size_t)j * gap] = a + b;
    out[base + (size_t)(j + d) * gap] = a - b;
}

__kernel void filter(__global const float* fa, __global const float* fb, __global float2* out, int T, int U, int kw, int kh, int kcx, int kcy, float ka, float kb, int same)
{
    const int i = get_global_id(0), j = get_global_id(1);
    int x = (i + kcx) % T, y = (j + kcy) % U;
    float2 v = (float2)(0.f);
    if (x < kw && y < kh) { const size_t q = AT(x, y, kw); v = (float2)(fa[q] * ka, same ? 0.f : fb[q] * kb); }
    out[AT(i, j, T)] = v;
}
// two filters that went through together: half the sum and half the difference of their spectra
__kernel void apart(__global const float2* k, __global float4* out, int T, int U)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const float2 z = k[AT(x, y, T)], c = k[AT((T - x) % T, (U - y) % U, T)] * (float2)(1.f, -1.f);
    const float2 k0 = 0.5f * (z + c), k1 = (float2)(0.5f * (z.y - c.y), -0.5f * (z.x - c.x));
    out[AT(x, y, T)] = (float4)(0.5f * (k0 + k1), 0.5f * (k0 - k1));
}
// a tile of the picture, two channels. (x0, y0): its first pixel in the source
__kernel void take(__global const float* src, __global float2* out, int w, int h, int x0, int y0, int ca, int cb, int across)
{
    const int x = get_global_id(0), y = get_global_id(1), X = x + x0, Y = y + y0;
    float2 v = (float2)(0.f);
    if (X >= 0 && Y >= 0 && X < w && Y < h) { const size_t q = AT(X, Y, w) * 4; v.x = src[q + ca]; if (cb >= 0) { v.y = src[q + cb]; } }
    out[AT(x, y, across)] = v;
}
__kernel void times(__global const float2* z, __global const float2* S, __global const float4* D, __global float2* out, int T, int U, int same)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const size_t i = AT(x, y, T);
    if (same) { out[i] = mul(z[i], S[i]); return; }
    const float2 c = z[AT((T - x) % T, (U - y) % U, T)] * (float2)(1.f, -1.f);
    out[i] = mul(z[i], D[i].xy) + mul(c, D[i].zw);
}
__kernel void give(__global const float2* in, __global float* out, int T, int lx, int ly, int W, int x0, int y0, int ca, int cb, float scale)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const float2 v = in[AT(x + lx, y + ly, T)] * scale;
    const size_t q = AT(x + x0, y + y0, W) * 4;
    out[q + ca] = v.x;
    if (cb >= 0) { out[q + cb] = v.y; }
}
)CL";

Buffer
circle(Task& t, int n)
{
    std::vector<float> w( (size_t)n * 2 );
    for (int i = 0; i < n; ++i) {
        const double a = -2. * M_PI * i / n;
        w[i * 2] = (float)std::cos(a);
        w[i * 2 + 1] = (float)std::sin(a);
    }

    return t.upload(w.data(), w.size() * 4);
}

// transform of T x U values in a, b: work space. Both directions, the result is in a
void
transform(Task& t, Buffer& a, Buffer& b, const Buffer& wx, const Buffer& wy, int T, int U, float side)
{
    for (int dir = 0; dir < 2; ++dir) {
        const int n = dir ? U : T, lines = dir ? T : U, gap = dir ? T : 1, line = dir ? 1 : T;
        int s = 1, m = n;
        for (; m >= 4; m /= 4, s *= 4) {
            t.run(kFFT, "four", n / 4, lines, 8, a, b, dir ? wy : wx, n, gap, line, s, side);
            std::swap(a, b);
        }
        if (m == 2) {
            t.run(kFFT, "two", n / 2, lines, 4, a, b, n, gap, line);
            std::swap(a, b);
        }
    }
}

const char* const kFringes = R"CL(
#define AT(x, y, w) ((size_t)(y) * (w) + (x))
static inline float look(__global const float* p, int w, int h, float x, float y)
{
    x = clamp(x - 0.5f, 0.f, (float)(w - 1)); y = clamp(y - 0.5f, 0.f, (float)(h - 1));
    const int ix = (int)x, iy = (int)y, jx = min(ix + 1, w - 1), jy = min(iy + 1, h - 1);
    return mix(mix(p[AT(ix, iy, w)], p[AT(jx, iy, w)], x - ix), mix(p[AT(ix, jy, w)], p[AT(jx, jy, w)], x - ix), y - iy);
}
// one channel. xf: a b c d
__kernel void channel(__global const float* src, __global const float4* samples, __global float* out, int w, int h, int c, int n, float2 centre, float halfDiag,
                      float lateral, float k2, float edge, float4 xf, float2 move)
{
    const int x = get_global_id(0), y = get_global_id(1);
    const float2 d = (float2)(x + 0.5f, y + 0.5f) - centre;
    const float r = length(d) / halfDiag, t = clamp((r - edge) / (1.f - edge), 0.f, 1.f), e = edge > 0.f ? t * t * (3.f - 2.f * t) : 1.f;
    const float radial = (r * r + k2 * r * r * r * r) / (1.f + k2);
    const float2 u = d - move, q = (float2)(xf.x * u.x + xf.y * u.y, xf.z * u.x + xf.w * u.y), b = d + (q - d) * e;
    float sum = 0.f;
    if (n > 0) {
        for (int i = 0; i < n; ++i) {
            const float4 s = samples[i];
            const float k = c == 0 ? s.y : c == 1 ? s.z : s.w;
            if (k == 0.f) { continue; }
            const float2 p = centre + b / (1.f + lateral * s.x * radial * e);
            sum += k * look(src, w, h, p.x, p.y);
        }
    } else {
        const float2 p = centre + b / (1.f + lateral * (c == 0 ? 1.f : c == 2 ? -1.f : 0.f) * radial * e);
        sum = look(src, w, h, p.x, p.y);
    }
    out[AT(x, y, w) * 4 + c] = sum;
}
)CL";
} // namespace

bool
defocus(const Region& src, const Window& win, const APFXDefocus::Kernel& K, const DefocusLook& look, const Stop& stop, std::vector<float>& out)
{
    const size_t n = (size_t)win.w * win.h;
    // a small blur is done before the picture has gone to the card and back
    if ( (n < 200000) || (K.ry < 4) || (src.w < 1) || (src.h < 1) ) {
        return false;
    }
    const std::vector<float> rows = rowsOf(K);
    Task t( (size_t)(src.w + 1) * src.h * 32 + n * 16, stop );
    if ( !t.ok() ) {
        return false;
    }
    const Buffer s = t.uploadRows(src.data, (size_t)src.w * 16, src.stride, src.h), P = t.make( (size_t)(src.w + 1) * src.h * 16 );
    const Buffer k = t.upload(rows.data(), rows.size() * 4), o = t.make(n * 16);
    t.run(kDefocus, "rows", 1, src.h, src.w * 8., s, P, src.w, look.threshold, look.boost, look.gamma);
    t.run(kDefocus, "blur", win.w, win.h, K.rows.size() * 4., P, k, o, (int)K.rows.size(), src.w, src.h, win.x - src.x, win.y - src.y, look.extend ? 1 : 0,
          (float)(1. / K.area), 1.f / look.gamma, win.w);
    out.resize(n * 4);

    return t.read(o, out.data(), n * 16) || t.stopped();
}

bool
layeredDefocus(const Region& src, const Window& win, const std::vector<signed char>& layer, const std::vector<int>& from, const std::vector<int>& to,
               int n, double step, const std::vector<int>& order, APFXDefocus::ShapeParams shape, const Stop& stop, std::vector<float>& out)
{
    const size_t pixels = (size_t)win.w * win.h;
    if ( (pixels < 200000) || (src.w < 1) || (src.h < 1) ) {
        return false;
    }
    Task t( (size_t)(src.w + 1) * src.h * 36 + pixels * 16, stop );
    if ( !t.ok() ) {
        return false;
    }
    const Buffer s = t.uploadRows(src.data, (size_t)src.w * 16, src.stride, src.h), l = t.upload( layer.data(), layer.size() );
    const Buffer f = t.upload(from.data(), from.size() * 4), e = t.upload(to.data(), to.size() * 4);
    const Buffer P = t.make( (size_t)(src.w + 1) * src.h * 16 ), o = t.make(pixels * 16);
    t.run(kDefocus, "empty", win.w, win.h, 1, o, win.w);
    for (size_t q = 0; (q < order.size()) && t.ok(); ++q) {
        const int li = order[q], first = (li + n - 1) * src.h;
        int x1 = src.w, x2 = 0, y1 = src.h, y2 = 0;
        for (int y = 0; y < src.h; ++y) {
            if (from[first + y] < to[first + y]) {
                x1 = std::min(x1, from[first + y]);
                x2 = std::max(x2, to[first + y]);
                y1 = std::min(y1, y);
                y2 = y + 1;
            }
        }
        if (x1 >= x2) {
            continue;
        }
        shape.radius = step * std::abs(li);
        const APFXDefocus::Kernel K = APFXDefocus::buildKernel(shape);
        // the part of the window that it reaches
        const int ox1 = std::max(0, src.x + x1 - K.rx - 1 - win.x), ox2 = std::min(win.w, src.x + x2 + K.rx + 1 - win.x);
        const int oy1 = std::max(0, src.y + y1 - K.ry - 1 - win.y), oy2 = std::min(win.h, src.y + y2 + K.ry + 1 - win.y);
        if ( (ox1 >= ox2) || (oy1 >= oy2) ) {
            continue;
        }
        const std::vector<float> rows = rowsOf(K);
        const Buffer k = t.upload(rows.data(), rows.size() * 4);
        t.run(kDefocus, "layerRows", 1, y2 - y1, (x2 - x1) * 6., s, l, P, src.w, x1, y1, x2 - x1, li);
        t.run(kDefocus, "layerOver", ox2 - ox1, oy2 - oy1, K.rows.size() * 4., s, l, P, k, f, e, o, (int)K.rows.size(), src.w, x1, y1, x2 - x1, y2 - y1, li, win.w, ox1, oy1,
              win.x - src.x - x1, win.y - src.y - y1, first + y1, (float)(1. / K.area), K.ry < 4 ? 1 : 0);
    }
    out.resize(pixels * 4);

    return t.read(o, out.data(), pixels * 16) || t.stopped();
}

bool
convolve(const std::vector<float>& src, int w, int h, int x0, int y0, const float* const filters[4], const float scale[4], int kw, int kh, int kcx, int kcy,
         int W, int H, const Stop& stop, std::vector<float>& out)
{
    const size_t n = (size_t)W * H;
    if ( (n < 200000) || (w < 1) || (h < 1) || (kw < 1) || (kh < 1) ) {
        return false;
    }
    // the cheapest tiles: every one also costs some time of its own
    int T = 0, U = 0;
    double best = 1e300;
    for (int a = 64; a <= 16384; a *= 2) {
        for (int b = 64; b <= 16384; b *= 2) {
            const int ox = a - kw + 1, oy = b - kh + 1;
            if ( (ox <= 0) || (oy <= 0) ) {
                continue;
            }
            const double c = (double)( (W + ox - 1) / ox ) * ( (H + oy - 1) / oy ) * ( (double)a * b * (std::log2( (double)a ) + std::log2( (double)b ) + 6.) + 4e6 );
            if (c < best) { best = c; T = a; U = b; }
        }
    }
    if (!T) {
        return false;
    }
    const size_t m = (size_t)T * U;
    Task t( m * 48 + (size_t)w * h * 16 + n * 16 + (size_t)kw * kh * 8, stop );
    if ( !t.ok() ) {
        return false;
    }
    const Buffer wx = circle(t, T), wy = circle(t, U), s = t.upload(src.data(), (size_t)w * h * 16), o = t.upload(out.data(), n * 16);
    Buffer a = t.make(m * 8), b = t.make(m * 8), S = t.make(m * 8);
    std::vector<int> todo;
    for (int c = 0; c < 4; ++c) {
        if (filters[c]) { todo.push_back(c); }
    }
    const int ox = T - kw + 1, oy = U - kh + 1, lx = kw - 1 - kcx, ly = kh - 1 - kcy;
    const float* have[2] = { NULL, NULL };
    Buffer D;
    bool same = true;
    for (size_t q = 0; (q < todo.size()) && t.ok(); q += 2) {
        const int ca = todo[q], cb = q + 1 < todo.size() ? todo[q + 1] : -1;
        const float* fa = filters[ca];
        const float* fb = cb >= 0 ? filters[cb] : fa;
        if ( (have[0] != fa) || (have[1] != fb) ) {
            have[0] = fa;
            have[1] = fb;
            same = fa == fb;
            const Buffer ba = t.upload(fa, (size_t)kw * kh * 4), bb = same ? ba : t.upload(fb, (size_t)kw * kh * 4);
            t.run(kFFT, "filter", T, U, 2, ba, bb, S, T, U, kw, kh, kcx, kcy, scale[ca], scale[cb >= 0 ? cb : ca], same ? 1 : 0);
            transform(t, S, b, wx, wy, T, U, 1.f);
            if (!same) {
                if (!D) { D = t.make(m * 16); }
                t.run(kFFT, "apart", T, U, 4, S, D, T, U);
            }
        }
        if (!D) { D = t.make(16); }
        for (int y = 0; (y < H) && t.ok(); y += oy) {
            for (int x = 0; (x < W) && t.ok(); x += ox) {
                t.run(kFFT, "take", T, U, 2, s, a, w, h, x - lx + x0, y - ly + y0, ca, cb, T);
                transform(t, a, b, wx, wy, T, U, 1.f);
                t.run(kFFT, "times", T, U, 6, a, S, D, b, T, U, same ? 1 : 0);
                std::swap(a, b);
                transform(t, a, b, wx, wy, T, U, -1.f);
                t.run( kFFT, "give", std::min(ox, W - x), std::min(oy, H - y), 2, a, o, T, lx, ly, W, x, y, ca, cb, (float)(1. / (double)m) );
            }
        }
    }

    std::vector<float> r(n * 4);
    if ( !t.read(o, r.data(), n * 16) ) {
        return t.stopped();
    }
    out.swap(r);

    return true;
}

bool
fringes(const float* const channels[3], int w, int h, const Fringes& f, const Stop& stop, std::vector<float>& rgba)
{
    const size_t n = (size_t)w * h;
    if (n < 200000) {
        return false;
    }
    Task t(n * 20, stop);
    if ( !t.ok() ) {
        return false;
    }
    const float none[4] = { 0, 0, 0, 0 };
    const int count = (int)f.samples.size() / 4;
    const Buffer k = count ? t.upload(f.samples.data(), f.samples.size() * 4) : t.upload(none, 16), o = t.upload(rgba.data(), n * 16);
    for (int c = 0; c < 3; ++c) {
        const Buffer s = t.upload(channels[c], n * 4);
        const float* q = f.xf[c];
        const F2 centre = { f.cx, f.cy }, move = { q[4], q[5] };
        const F4 m = { q[0], q[1], q[2], q[3] };
        t.run(kFringes, "channel", w, h, 4. + count * 4., s, k, o, w, h, c, count, centre, f.halfDiag, f.lateral, f.k2, f.edge, m, move);
    }
    std::vector<float> r(n * 4);
    if ( !t.read(o, r.data(), n * 16) ) {
        return t.stopped();
    }
    rgba.swap(r);

    return true;
}
} // namespace APFXGpu
