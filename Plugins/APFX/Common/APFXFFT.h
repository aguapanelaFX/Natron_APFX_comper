/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// FFT convolution of images. The picture is cut in tiles that fit in the processor cache when the filter allows it
// (overlap-save), and two channels go through each transform (one as real, one as imaginary part).

#ifndef APFX_FFT_H
#define APFX_FFT_H

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace APFXFFT {

// parallelFor(fn(begin, end), count)
typedef std::function<void(const std::function<void(int, int)>&, int)> PF;

static const int kBatch = 16;   // transforms done side by side

// complex FFT of a power of 2, self sorting (Stockham), radix 4. The data are n rows of kBatch values.
class Plan
{
public:
    explicit Plan(int n) : _n(n)
    {
        for (int m = n; m >= 4; m /= 4) {
            for (int p = 0; p < m / 4; ++p) {
                for (int k = 1; k <= 3; ++k) {
                    const double a = -2. * M_PI * p * k / m;
                    _w.push_back( (float)std::cos(a) );
                    _w.push_back( (float)std::sin(a) );
                }
            }
        }
    }

    int size() const { return _n; }

    // forward; exchange re and im for the inverse (not normalised). Result in re, im; t0, t1: work space
    void run(float* re, float* im, float* t0, float* t1) const
    {
        float* xr = re;
        float* xi = im;
        float* yr = t0;
        float* yi = t1;
        const float* w = _w.data();
        int s = kBatch;
        int m = _n;
        for (; m >= 4; m /= 4, s *= 4) {
            const int q = m / 4;
            for (int p = 0; p < q; ++p, w += 6) {
                step4(xr + s * p, xi + s * p, s * q, yr + s * 4 * p, yi + s * 4 * p, s, w);
            }
            std::swap(xr, yr);
            std::swap(xi, yi);
        }
        if (m == 2) {
            step2(xr, xi, yr, yi, s);
            std::swap(xr, yr);
            std::swap(xi, yi);
        }
        if (xr != re) {
            std::copy(xr, xr + (size_t)_n * kBatch, re);
            std::copy(xi, xi + (size_t)_n * kBatch, im);
        }
    }

private:
    static void step4(const float* __restrict__ xr, const float* __restrict__ xi, int gap, float* __restrict__ yr, float* __restrict__ yi,
                      int s, const float* w)
    {
        const float w1r = w[0], w1i = w[1], w2r = w[2], w2i = w[3], w3r = w[4], w3i = w[5];
        const int f2 = 2 * gap, f3 = 3 * gap, s2 = 2 * s, s3 = 3 * s;
        for (int q = 0; q < s; ++q) {
            const float ar = xr[q], ai = xi[q], br = xr[q + gap], bi = xi[q + gap];
            const float cr = xr[q + f2], ci = xi[q + f2], dr = xr[q + f3], di = xi[q + f3];
            const float pr = ar + cr, pi = ai + ci, mr = ar - cr, mi = ai - ci;
            const float sr = br + dr, si = bi + di, jr = -(bi - di), ji = br - dr;
            yr[q] = pr + sr;
            yi[q] = pi + si;
            const float ur = mr - jr, ui = mi - ji, vr = pr - sr, vi = pi - si, zr = mr + jr, zi = mi + ji;
            yr[q + s] = ur * w1r - ui * w1i;
            yi[q + s] = ur * w1i + ui * w1r;
            yr[q + s2] = vr * w2r - vi * w2i;
            yi[q + s2] = vr * w2i + vi * w2r;
            yr[q + s3] = zr * w3r - zi * w3i;
            yi[q + s3] = zr * w3i + zi * w3r;
        }
    }

    static void step2(const float* __restrict__ xr, const float* __restrict__ xi, float* __restrict__ yr, float* __restrict__ yi, int s)
    {
        for (int q = 0; q < s; ++q) {
            yr[q] = xr[q] + xr[q + s];
            yi[q] = xi[q] + xi[q + s];
            yr[q + s] = xr[q] - xr[q + s];
            yi[q + s] = xi[q] - xi[q + s];
        }
    }

    int _n;
    std::vector<float> _w;
};

inline void
serialPF(const std::function<void(int, int)>& fn, int n)
{
    fn(0, n);
}

// transform of the columns of a w x h picture, written transposed (h x w)
inline void
columns(const Plan& plan, const float* sr, const float* si, float* dr, float* di, int w, int h, const PF& pf)
{
    pf([&](int a, int b) {
        std::vector<float> buf( (size_t)h * kBatch * 4 );
        float* br = buf.data();
        float* bi = br + (size_t)h * kBatch;
        float* t0 = bi + (size_t)h * kBatch;
        float* t1 = t0 + (size_t)h * kBatch;
        for (int g = a; g < b; ++g) {
            const int x = g * kBatch;
            for (int y = 0; y < h; ++y) {
                const float* r = sr + (size_t)y * w + x;
                const float* i = si + (size_t)y * w + x;
                std::copy(r, r + kBatch, br + (size_t)y * kBatch);
                std::copy(i, i + kBatch, bi + (size_t)y * kBatch);
            }
            plan.run(br, bi, t0, t1);
            for (int k = 0; k < kBatch; ++k) {
                float* r = dr + (size_t)(x + k) * h;
                float* i = di + (size_t)(x + k) * h;
                for (int y = 0; y < h; ++y) {
                    r[y] = br[(size_t)y * kBatch + k];
                    i[y] = bi[(size_t)y * kBatch + k];
                }
            }
        }
    }, w / kBatch);
}

struct Pair
{
    std::vector<float> r, i;
    void resize(size_t n) { r.resize(n); i.resize(n); }
};

struct Tiles
{
    int w = 16, h = 16;     // transform size (powers of 2)
    int nx = 1, ny = 1;     // tiles over the output
};

// cheapest tile size for a kw x kh filter over a W x H output
inline Tiles
chooseTiles(int W, int H, int kw, int kh)
{
    Tiles best;
    double bestCost = 1e300;
    for (int tw = 16; ; tw *= 2) {
        const int ox = tw - kw + 1;
        if (ox > 0) {
            for (int th = 16; ; th *= 2) {
                const int oy = th - kh + 1;
                if (oy > 0) {
                    const int nx = (W + ox - 1) / ox, ny = (H + oy - 1) / oy;
                    const double area = (double)tw * th;
                    double cost = area * nx * ny * ( std::log2( (double)tw ) + std::log2( (double)th ) + 6. );
                    cost *= area > 1024. * 1024. ? 2. : (area > 256. * 256. ? 1.3 : 1.);  // out of the cache
                    if (cost < bestCost) {
                        bestCost = cost;
                        best.w = tw;
                        best.h = th;
                        best.nx = nx;
                        best.ny = ny;
                    }
                    if (oy >= H) {
                        break;
                    }
                }
            }
            if (ox >= W) {
                break;
            }
        }
    }

    return best;
}

// Two channels at once: out(x, y) = sum of in(x - i, y - j) * filter(i, j), i and j from the centre (kcx, kcy).
// get(x, y, n, a, b): input row pieces of both channels from x (output coordinates), n values, false when all are 0.
// put(x, y, n, a, b): result. fa, fb: kw x kh filters (the same pointer when equal), scaled by ka and kb.
typedef std::function<bool(int, int, int, float*, float*)> GetFn;
typedef std::function<void(int, int, int, const float*, const float*)> PutFn;

inline void
convolve2(int W, int H, const float* fa, const float* fb, float ka, float kb, int kw, int kh, int kcx, int kcy,
          const GetFn& get, const PutFn& put, int threads, const PF& pf)
{
    const Tiles t = chooseTiles(W, H, kw, kh);
    const int T = t.w, U = t.h;
    const size_t n = (size_t)T * U;
    const Plan px(T), py(U);
    const bool same = (fa == fb) && (ka == kb);
    const float scale = 1.f / (float)n;

    // spectrum of the filters: sum and difference (see the product below)
    Pair S, D;
    {
        Pair k, q;
        k.resize(n);
        q.resize(n);
        for (int y = 0; y < kh; ++y) {
            const int j = ( (y - kcy) % U + U ) % U;
            for (int x = 0; x < kw; ++x) {
                const int i = ( (x - kcx) % T + T ) % T;
                k.r[(size_t)j * T + i] = fa[(size_t)y * kw + x] * ka * scale;
                if (!same) {
                    k.i[(size_t)j * T + i] = fb[(size_t)y * kw + x] * kb * scale;
                }
            }
        }
        columns(py, k.r.data(), k.i.data(), q.r.data(), q.i.data(), T, U, pf);
        columns(px, q.r.data(), q.i.data(), k.r.data(), k.i.data(), U, T, pf);
        if (same) {
            S.r.swap(k.r);
            S.i.swap(k.i);
        } else {
            S.resize(n);
            D.resize(n);
            for (int y = 0; y < U; ++y) {
                const int ym = (U - y) % U;
                for (int x = 0; x < T; ++x) {
                    const size_t f = (size_t)y * T + x, m = (size_t)ym * T + (T - x) % T;
                    // the two filters apart: K0 = (Z + Z*) / 2, K1 = (Z - Z*) / 2i, Z* = conjugate at -f
                    const float zr = k.r[f], zi = k.i[f], cr = k.r[m], ci = -k.i[m];
                    const float k0r = 0.5f * (zr + cr), k0i = 0.5f * (zi + ci);
                    const float k1r = 0.5f * (zi - ci), k1i = -0.5f * (zr - cr);
                    S.r[f] = 0.5f * (k0r + k1r);
                    S.i[f] = 0.5f * (k0i + k1i);
                    D.r[f] = 0.5f * (k0r - k1r);
                    D.i[f] = 0.5f * (k0i - k1i);
                }
            }
        }
    }
    const int ox = T - kw + 1, oy = U - kh + 1;     // output of a tile
    const int lx = kw - 1 - kcx, ly = kh - 1 - kcy; // where it starts in the tile
    const int count = t.nx * t.ny;
    // many tiles: one per thread; few large ones: one after the other, all threads inside
    const bool apart = count >= 2 * threads;
    const PF inside = apart ? PF(serialPF) : pf;
    const auto work = [&](int a, int b) {
        Pair A, B;
        A.resize(n);
        B.resize(n);
        for (int c = a; c < b; ++c) {
            const int x0 = (c % t.nx) * ox, y0 = (c / t.nx) * oy;
            const int w = std::min(ox, W - x0), h = std::min(oy, H - y0);
            bool any = false;
            for (int y = 0; y < U; ++y) {
                any = get(x0 - lx, y0 - ly + y, T, &A.r[(size_t)y * T], &A.i[(size_t)y * T]) || any;
            }
            if (!any) {
                const std::vector<float> zero(w, 0.f);
                for (int y = 0; y < h; ++y) {
                    put( x0, y0 + y, w, zero.data(), zero.data() );
                }
                continue;
            }
            columns(py, A.r.data(), A.i.data(), B.r.data(), B.i.data(), T, U, inside);
            columns(px, B.r.data(), B.i.data(), A.r.data(), A.i.data(), U, T, inside);
            // each channel times its own filter: Z * S + Z* * D
            const float* sr = S.r.data();
            const float* si = S.i.data();
            inside([&](int ya, int yb) {
                for (int y = ya; y < yb; ++y) {
                    const size_t o = (size_t)y * T;
                    const float* zr = &A.r[o];
                    const float* zi = &A.i[o];
                    float* br = &B.r[o];
                    float* bi = &B.i[o];
                    for (int x = 0; x < T; ++x) {
                        br[x] = zr[x] * sr[o + x] - zi[x] * si[o + x];
                        bi[x] = zr[x] * si[o + x] + zi[x] * sr[o + x];
                    }
                    if (!same) {
                        const size_t m = (size_t)( (U - y) % U ) * T;
                        for (int x = 0; x < T; ++x) {
                            const size_t j = m + (T - x) % T;
                            const float cr = A.r[j], ci = -A.i[j], dr = D.r[o + x], di = D.i[o + x];
                            br[x] += cr * dr - ci * di;
                            bi[x] += cr * di + ci * dr;
                        }
                    }
                }
            }, U);
            // inverse: real and imaginary parts exchanged
            columns(py, B.i.data(), B.r.data(), A.i.data(), A.r.data(), T, U, inside);
            columns(px, A.i.data(), A.r.data(), B.i.data(), B.r.data(), U, T, inside);
            for (int y = 0; y < h; ++y) {
                put(x0, y0 + y, w, &B.r[(size_t)(ly + y) * T + lx], &B.i[(size_t)(ly + y) * T + lx]);
            }
        }
    };
    if (apart) {
        pf(work, count);
    } else {
        work(0, count);
    }
}
} // namespace APFXFFT

#endif // APFX_FFT_H
