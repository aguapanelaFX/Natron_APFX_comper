/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Shared helpers for the APFX lens / glow / colour nodes (no OFX dependency)

#ifndef APFX_LENSOPS_H
#define APFX_LENSOPS_H

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "APFXImageOps.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace APFXLens {

using APFXOps::Plane;
using APFXOps::ParallelFor;

inline float
clampf(float v, float a, float b) { return std::max( a, std::min(b, v) ); }

inline float
smoothstep(float e0, float e1, float x)
{
    if (e1 == e0) {
        return x < e0 ? 0.f : 1.f;
    }
    const float t = clampf( (x - e0) / (e1 - e0), 0.f, 1.f );

    return t * t * (3.f - 2.f * t);
}

inline float
luma709(const float* c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

// bilinear sample of channel ch (clamped to the edge, or 0 outside when black=true)
inline float
sampleBilinear(const Plane& p, float x, float y, int ch, bool black = false)
{
    // x, y in pixel units, pixel centres at i + 0.5
    float fx = x - 0.5f, fy = y - 0.5f;
    if ( black && ( (fx < -1.f) || (fy < -1.f) || (fx > p.w) || (fy > p.h) ) ) {
        return 0.f;
    }
    fx = clampf(fx, 0.f, (float)(p.w - 1));
    fy = clampf(fy, 0.f, (float)(p.h - 1));
    const int x0 = (int)fx, y0 = (int)fy;
    const int x1 = std::min(x0 + 1, p.w - 1), y1 = std::min(y0 + 1, p.h - 1);
    const float ax = fx - x0, ay = fy - y0;
    const float a = p.px(x0, y0)[ch], b = p.px(x1, y0)[ch], c = p.px(x0, y1)[ch], d = p.px(x1, y1)[ch];

    return (a * (1.f - ax) + b * ax) * (1.f - ay) + (c * (1.f - ax) + d * ax) * ay;
}

// Gaussian blurs of any size of one picture: made on a pyramid level (halved while the sigma is over 6), then bilinear
// back to full size. The levels are kept: several blurs of the same picture share them.
class BigBlur
{
public:
    BigBlur(const Plane& src, const ParallelFor& pf) : _src(src), _pf(pf) {}

    // out += blur * weight; out has the size of the picture
    void add(float sigma, float weight, Plane& out)
    {
        const int nc = _src.c, w = _src.w, h = _src.h;
        size_t level = 0;
        float s = sigma;
        const Plane* cur = &_src;
        while ( (s > 6.f) && (cur->w > 8) && (cur->h > 8) ) {
            if (level >= _levels.size()) {
                _levels.push_back( std::unique_ptr<Plane>( new Plane( APFXOps::downsample(*cur, _pf) ) ) );
            }
            cur = _levels[level++].get();
            // the [1 3 3 1] downsample itself blurs by ~0.6 px of the finer level
            s = std::sqrt( std::max(0.f, s * s - 0.36f) ) / 2.f;
        }
        Plane blurred;
        if (sigma > 0.3f) {
            blurred = *cur;
            APFXOps::blur(blurred, s, _pf);
            cur = &blurred;
        }
        const Plane& low = *cur;
        if (level == 0) {
            _pf([&](int y0, int y1) {
                for (size_t j = (size_t)y0 * w * nc; j < (size_t)y1 * w * nc; ++j) {
                    out.d[j] += low.d[j] * weight;
                }
            }, h);

            return;
        }
        // bilinear (as sampleBilinear): the columns and their weights are the same on every row
        std::vector<int> i0(w), i1(w);
        std::vector<float> ax(w);
        for (int x = 0; x < w; ++x) {
            const float fx = clampf( (x + 0.5f) * low.w / (float)w - 0.5f, 0.f, (float)(low.w - 1) );
            i0[x] = (int)fx * nc;
            i1[x] = std::min( (int)fx + 1, low.w - 1 ) * nc;
            ax[x] = fx - (int)fx;
        }
        _pf([&](int y0, int y1) {
            std::vector<float> row( (size_t)low.w * nc );
            for (int y = y0; y < y1; ++y) {
                const float fy = clampf( (y + 0.5f) * low.h / (float)h - 0.5f, 0.f, (float)(low.h - 1) );
                const float ay = fy - (int)fy, wa = (1.f - ay) * weight, wb = ay * weight;
                const float* a = low.px(0, (int)fy);
                const float* b = low.px( 0, std::min( (int)fy + 1, low.h - 1 ) );
                for (size_t j = 0; j < row.size(); ++j) {
                    row[j] = a[j] * wa + b[j] * wb;
                }
                float* o = out.px(0, y);
                for (int x = 0; x < w; ++x, o += nc) {
                    const float* l = &row[i0[x]];
                    const float* r = &row[i1[x]];
                    const float k = ax[x];
                    for (int c = 0; c < nc; ++c) {
                        o[c] += l[c] + (r[c] - l[c]) * k;
                    }
                }
            }
        }, h);
    }

private:
    const Plane& _src;
    ParallelFor _pf;
    std::vector<std::unique_ptr<Plane> > _levels;
};

inline Plane
bigBlur(const Plane& src, float sigma, const ParallelFor& pf = APFXOps::serialFor)
{
    if (sigma <= 0.3f) {
        return src;
    }
    Plane out(src.w, src.h, src.c);
    BigBlur(src, pf).add(sigma, 1.f, out);

    return out;
}

// --------------------------------------------------------------------------- colour

inline void
rgbToHsv(float r, float g, float b, float* h, float* s, float* v)
{
    const float mx = std::max( r, std::max(g, b) ), mn = std::min( r, std::min(g, b) );
    const float d = mx - mn;
    *v = mx;
    *s = mx > 0.f ? d / mx : 0.f;
    if (d <= 0.f) {
        *h = 0.f;

        return;
    }
    float hh;
    if (mx == r) {
        hh = (g - b) / d;
    } else if (mx == g) {
        hh = 2.f + (b - r) / d;
    } else {
        hh = 4.f + (r - g) / d;
    }
    hh /= 6.f;
    if (hh < 0.f) {
        hh += 1.f;
    }
    *h = hh;
}

inline void
hsvToRgb(float h, float s, float v, float* r, float* g, float* b)
{
    if (s <= 0.f) {
        *r = *g = *b = v;

        return;
    }
    h = (h - std::floor(h)) * 6.f;
    const int i = (int)h;
    const float f = h - i, p = v * (1.f - s), q = v * (1.f - s * f), t = v * (1.f - s * (1.f - f));
    switch (i % 6) {
    case 0: *r = v; *g = t; *b = p; break;
    case 1: *r = q; *g = v; *b = p; break;
    case 2: *r = p; *g = v; *b = t; break;
    case 3: *r = p; *g = q; *b = v; break;
    case 4: *r = t; *g = p; *b = v; break;
    default: *r = v; *g = p; *b = q; break;
    }
}
} // namespace APFXLens

#endif // APFX_LENSOPS_H
