/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Particles for comp, shared by the 2D node (Particles2D) and the 3D one (Particles3D). Nothing is simulated from frame
// to frame: where a particle is follows from its birth and the time, so every frame can be made on its own, in any
// order and on any computer, always the same. C++11, no other files needed.

#ifndef APFX_PARTICLES_H
#define APFX_PARTICLES_H

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace APFXParticles {

typedef unsigned long long U64;
typedef std::function<void (const std::function<void (int, int)>&, int)> ParallelFor;
static const double kPi2 = 6.283185307179586;

// ---------------------------------------------------------------- random numbers, the same for the same particle
inline U64
mixBits(U64 x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;

    return x ^ (x >> 31);
}

struct Rng
{
    U64 s;
    Rng(int seed, long long a, long long b) : s( mixBits( mixBits( mixBits( (U64)(unsigned)seed ) ^ (U64)a ) ^ (U64)b ) ) {}
    double next()   // 0..1
    {
        s = mixBits(s);

        return (double)(s >> 11) * (1. / 9007199254740992.);
    }
    double both() { return next() * 2. - 1.; }
};

// ---------------------------------------------------------------- air that swirls: moves things around, never bunches them
inline void
noiseSlopes(double x, double y, double z, int channel, double* g)
{
    // gradient noise, its derivatives
    const double fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const double p[3] = { x - fx, y - fy, z - fz };
    double w[3], dw[3];
    for (int k = 0; k < 3; ++k) {
        w[k] = p[k] * p[k] * p[k] * (p[k] * (p[k] * 6. - 15.) + 10.);
        dw[k] = 30. * p[k] * p[k] * (p[k] * (p[k] - 2.) + 1.);
    }
    g[0] = g[1] = g[2] = 0.;
    for (int c = 0; c < 8; ++c) {
        const int i = c & 1, j = (c >> 1) & 1, k = c >> 2;
        const U64 h = mixBits( (U64)( (long long)fx + i ) * 73856093ULL ^ (U64)( (long long)fy + j ) * 19349663ULL ^ (U64)( (long long)fz + k ) * 83492791ULL ^ (U64)channel << 58 );
        const double a[3] = { (double)(h & 0xffff) / 32767.5 - 1., (double)( (h >> 16) & 0xffff ) / 32767.5 - 1., (double)( (h >> 32) & 0xffff ) / 32767.5 - 1. };
        const double d = a[0] * (p[0] - i) + a[1] * (p[1] - j) + a[2] * (p[2] - k);
        const double wx = i ? w[0] : 1. - w[0], wy = j ? w[1] : 1. - w[1], wz = k ? w[2] : 1. - w[2];
        g[0] += (i ? dw[0] : -dw[0]) * wy * wz * d + wx * wy * wz * a[0];
        g[1] += wx * (j ? dw[1] : -dw[1]) * wz * d + wx * wy * wz * a[1];
        g[2] += wx * wy * (k ? dw[2] : -dw[2]) * d + wx * wy * wz * a[2];
    }
}

// about -1..1 on every axis
inline void
swirl(const double* q, double t, double* o)
{
    o[0] = o[1] = o[2] = 0.;
    double f = 1., a = 0.8;
    for (int octave = 0; octave < 2; ++octave, f *= 2.17, a *= 0.35) {
        double n[3][3];
        for (int c = 0; c < 3; ++c) {
            // every channel goes its own way through the noise: it changes instead of drifting
            noiseSlopes(q[0] * f + 17.3 * c + (c == 0 ? t : 0.) + octave * 5.7, q[1] * f - 9.1 * c + (c == 1 ? t : 0.), q[2] * f + 4.9 * c + (c == 2 ? t : 0.), c + octave * 3, n[c]);
        }
        o[0] += a * (n[2][1] - n[1][2]);
        o[1] += a * (n[0][2] - n[2][0]);
        o[2] += a * (n[1][0] - n[0][1]);
    }
}

// ---------------------------------------------------------------- how they move (units per frame, y up)
// how far the wind has blown since a frame, when the wind changes over time
struct Blown
{
    long long first;
    std::vector<double> sum;    // 3 per frame

    // from frame a to frame b (and one more). at(frame, out)
    void make(double a, double b, const std::function<void (double, double*)>& at)
    {
        first = (long long)std::floor( std::min(a, b) );
        const int n = (int)std::min( 100000., std::floor( std::max(a, b) ) - (double)first + 3. );
        sum.assign( (size_t)n * 3, 0. );
        double w[3], v[3] = { 0., 0., 0. };
        at( (double)first, w );
        for (int i = 1; i < n; ++i) {
            at( (double)(first + i), v );
            for (int c = 0; c < 3; ++c) {
                sum[i * 3 + c] = sum[i * 3 - 3 + c] + (w[c] + v[c]) * 0.5;
                w[c] = v[c];
            }
        }
    }

    double operator()(double t, int c) const
    {
        const int n = (int)(sum.size() / 3), i = (int)std::max( 0., std::min( n - 2., std::floor(t - (double)first) ) );
        const double k = t - (double)(first + i);

        return sum[i * 3 + c] + (sum[i * 3 + 3 + c] - sum[i * 3 + c]) * k;
    }
};

struct Air
{
    double gravity, drag, turbulence, turbulenceSize, turbulenceSpeed;
    Blown wind;
    Air() : gravity(0.), drag(0.), turbulence(0.), turbulenceSize(100.), turbulenceSpeed(0.02) {}
};

// from place p, velocity v, after 'age' frames. time: the frame now
inline void
travel(const Air& a, const double* p, const double* v, double age, double time, double* o)
{
    const double k = std::max(0., a.drag);
    const double e = k > 1e-6 ? (1. - std::exp(-k * age)) / k : age, g = k > 1e-6 ? (age - e) / k : 0.5 * age * age;
    for (int i = 0; i < 3; ++i) { o[i] = p[i] + v[i] * e + a.wind(time, i) - a.wind(time - age, i); }
    o[1] -= a.gravity * g;
    if ( (a.turbulence != 0.) && (age > 0.) ) {
        const double s = 1. / std::max(1e-6, a.turbulenceSize), q[3] = { o[0] * s, o[1] * s, o[2] * s }, r = a.turbulence * age / (age + 12.);
        double w[3];
        swirl(q, time * a.turbulenceSpeed, w);
        for (int i = 0; i < 3; ++i) { o[i] += w[i] * r; }
    }
}

// a direction inside of a cone (degrees) around 'axis' (unit length)
inline void
scatter(const double* axis, double spread, Rng& r, double* o)
{
    const double c = 1. - r.next() * ( 1. - std::cos( std::min(180., std::max(0., spread)) * kPi2 / 360. ) ), s = std::sqrt( std::max(0., 1. - c * c) ), f = r.next() * kPi2;
    double u[3] = { 0., 0., 0. };
    u[std::fabs(axis[0]) < 0.7 ? 0 : 1] = 1.;
    double x[3] = { axis[1] * u[2] - axis[2] * u[1], axis[2] * u[0] - axis[0] * u[2], axis[0] * u[1] - axis[1] * u[0] };
    const double l = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    for (int i = 0; i < 3; ++i) { x[i] /= l; }
    const double y[3] = { axis[1] * x[2] - axis[2] * x[1], axis[2] * x[0] - axis[0] * x[2], axis[0] * x[1] - axis[1] * x[0] };
    for (int i = 0; i < 3; ++i) { o[i] = axis[i] * c + (x[i] * std::cos(f) + y[i] * std::sin(f)) * s; }
}

// ---------------------------------------------------------------- how they look
enum Shape { eSoft = 0, eDisc, eBokeh, eFlake, eSmoke, eDebris, eImage };

struct Look
{
    int shape;
    double size, sizeVary, sizeEnd;         // radius at birth, 0..1, times the size at the end of the life
    double colour[3], colourEnd[3], colourVary;
    double opacity, fadeIn, fadeOut;        // fades: parts of the life
    double flicker, spin;                   // 0..1, degrees per frame at most
    double glow;                            // 0 = covers what is behind, 1 = only adds light
    Look() : shape(eSoft), size(4.), sizeVary(0.5), sizeEnd(1.), colourVary(0.), opacity(1.), fadeIn(0.1), fadeOut(0.3), flicker(0.), spin(0.), glow(0.)
    { for (int i = 0; i < 3; ++i) { colour[i] = colourEnd[i] = 1.; } }
};

// one particle at a time of its life
struct Seen { double size, alpha, rgb[3], roll; int variant; };

inline double
ease(double x)
{
    x = std::max( 0., std::min(1., x) );

    return x * x * (3. - 2. * x);
}

// u: 0..1 of the life, or -1: no beginning and no end
inline Seen
lookAt(const Look& l, double u, double age, Rng r)
{
    Seen s;
    const double a = r.next(), b = r.both(), c = r.next(), d = r.both(), e = r.next(), k = u < 0. ? 0. : u;
    // more small ones than large ones
    s.size = std::max( 0., l.size * ( 1. + l.sizeVary * (a * a * 2. - 1.) ) * ( 1. + (l.sizeEnd - 1.) * k ) );
    s.alpha = l.opacity;
    if (u >= 0.) {
        if (l.fadeIn > 0.) { s.alpha *= ease(u / l.fadeIn); }
        if (l.fadeOut > 0.) { s.alpha *= ease( (1. - u) / l.fadeOut ); }
    }
    if (l.flicker > 0.) {
        const double f = 0.5 + 0.25 * ( std::sin(age * (0.9 + c) + e * 40.) + std::sin(age * (2.1 + e * 1.7) + c * 40.) );
        s.alpha *= 1. - std::min(1., l.flicker) * f;
    }
    const double v = 1. + l.colourVary * b;
    for (int i = 0; i < 3; ++i) { s.rgb[i] = std::max( 0., (l.colour[i] + (l.colourEnd[i] - l.colour[i]) * k) * v ); }
    s.roll = e * kPi2 + l.spin * d * age * (kPi2 / 360.);
    s.variant = (int)(c * 8.) & 7;

    return s;
}

// ---------------------------------------------------------------- pictures of the shapes
// 'n' x 'n' rgba (premultiplied), several of them, and smaller versions. Asked for from -1 to 1
struct Sprite
{
    int n, variants;
    std::vector<std::vector<float> > levels;
    std::vector<float> mean;    // of every variant, compared with a soft dot of the same radius: for tiny ones
    Sprite() : n(0), variants(1) {}

    void finish()   // smaller versions
    {
        mean.assign( (size_t)variants * 4, 0.f );
        for (int v = 0; v < variants; ++v) {
            for (int c = 0; c < 4; ++c) {
                double t = 0.;
                for (size_t i = 0; i < (size_t)n * n; ++i) { t += levels[0][( (size_t)v * n * n + i ) * 4 + c]; }
                mean[v * 4 + c] = (float)( t * 4. / ( (double)n * n ) / (kPi2 * 0.25) );
            }
        }
        for (int m = n; m > 4; m /= 2) {
            const std::vector<float>& a = levels.back();
            const int h = m / 2;
            std::vector<float> b( (size_t)h * h * variants * 4 );
            for (int v = 0; v < variants; ++v) {
                for (int y = 0; y < h; ++y) {
                    for (int x = 0; x < h; ++x) {
                        for (int c = 0; c < 4; ++c) {
                            const size_t i = ( ( (size_t)v * m + y * 2 ) * m + x * 2 ) * 4 + c;
                            b[( ( (size_t)v * h + y ) * h + x ) * 4 + c] = 0.25f * (a[i] + a[i + 4] + a[i + (size_t)m * 4] + a[i + (size_t)m * 4 + 4]);
                        }
                    }
                }
            }
            levels.push_back(b);
        }
    }

    // radius: of the particle in pixels
    int levelFor(double radius) const
    {
        int l = 0;
        for (double w = n * 0.5; (l + 1 < (int)levels.size()) && (w > radius * 1.4); w *= 0.5) { ++l; }

        return l;
    }

    bool get(int level, int variant, float u, float v, float* o) const
    {
        const int m = n >> level;
        const float x = (u + 1.f) * 0.5f * m - 0.5f, y = (v + 1.f) * 0.5f * m - 0.5f;
        if ( !(x > -1.f) || !(y > -1.f) || (x >= m) || (y >= m) ) {
            return false;
        }
        const int xi = (int)std::floor(x), yi = (int)std::floor(y);
        const float fx = x - xi, fy = y - yi;
        const float* d = &levels[level][(size_t)(variant % variants) * m * m * 4];
        const float w[4] = { (1.f - fx) * (1.f - fy), fx * (1.f - fy), (1.f - fx) * fy, fx * fy };
        o[0] = o[1] = o[2] = o[3] = 0.f;
        for (int k = 0; k < 4; ++k) {
            const int px = xi + (k & 1), py = yi + (k >> 1);
            if ( (px < 0) || (py < 0) || (px >= m) || (py >= m) ) {
                continue;
            }
            const float* q = d + ( (size_t)py * m + px ) * 4;
            for (int c = 0; c < 4; ++c) { o[c] += q[c] * w[k]; }
        }

        return true;
    }
};
typedef std::shared_ptr<const Sprite> SpritePtr;

inline double
valueNoise(double x, double y, int seed)
{
    const double fx = std::floor(x), fy = std::floor(y), u = ease(x - fx), v = ease(y - fy);
    double r = 0.;
    for (int c = 0; c < 4; ++c) {
        Rng g(seed, (long long)fx + (c & 1), (long long)fy + (c >> 1));
        r += g.next() * ( (c & 1) ? u : 1. - u ) * ( (c >> 1) ? v : 1. - v );
    }

    return r;
}

inline SpritePtr
makeSprite(int shape)
{
    std::shared_ptr<Sprite> s = std::make_shared<Sprite>();
    s->n = 128;
    s->variants = (shape == eDisc) || (shape == eBokeh) || (shape == eSoft) ? 1 : 8;
    const int n = s->n, A = 3;
    std::vector<float> d( (size_t)n * n * s->variants * 4 );
    for (int v = 0; v < s->variants; ++v) {
        Rng g(shape * 31 + 7, v, 0);
        double p[16];
        for (int i = 0; i < 16; ++i) { p[i] = g.next(); }
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                double al = 0., li = 0.;
                for (int sub = 0; sub < A * A; ++sub) {
                    const double X = ( x + (sub % A + 0.5) / A ) / n * 2. - 1., Y = ( y + (sub / A + 0.5) / A ) / n * 2. - 1.;
                    const double r = std::sqrt(X * X + Y * Y), f = std::atan2(Y, X);
                    double a = 0., l = 1.;
                    if (shape == eSoft) {
                        a = r < 1.4 ? std::exp(-2. * r * r) : 0.;
                    } else if (shape == eDisc) {
                        a = 1. - ease( (r - 0.86) / 0.1 );
                    } else if (shape == eBokeh) {
                        // light through the blades of a lens: rounded polygon, brighter rim
                        const double k = std::fmod(f + kPi2 * 2., kPi2 / 7.) - kPi2 / 14., e = r * (0.6 + 0.4 * std::cos(k) / std::cos(kPi2 / 14.));
                        a = 1. - ease( (e - 0.9) / 0.05 );
                        l = 0.62 + 0.5 * ease( (e - 0.6) / 0.3 );
                    } else if (shape == eFlake) {
                        // clump of soft lobes
                        for (int i = 0; i < 5; ++i) {
                            const double cx = (p[i * 3] - 0.5) * 0.75, cy = (p[i * 3 + 1] - 0.5) * 0.75, w = 0.22 + 0.24 * p[i * 3 + 2];
                            const double q = ( (X - cx) * (X - cx) + (Y - cy) * (Y - cy) ) / (w * w);
                            a += 0.75 * std::exp(-q);
                        }
                        a = std::min(1., a) * ( 1. - ease( (r - 0.7) / 0.3 ) );
                    } else if (shape == eSmoke) {
                        double m = 0., w = 0.5, z = 2.2;
                        for (int o = 0; o < 4; ++o, w *= 0.5, z *= 2.1) { m += w * valueNoise(X * z + 40. * p[0], Y * z + 40. * p[1], v * 7 + o); }
                        const double e = r + (m - 0.47) * 0.9;
                        a = ( 1. - ease( (e - 0.15) / 0.7 ) ) * ( 1. - ease( (r - 0.72) / 0.28 ) ) * (0.55 + 0.45 * m);
                        l = 0.75 + 0.5 * m;
                    } else {
                        // broken piece: cut by a few lines, one light and one dark side
                        a = 1.;
                        for (int i = 0; i < 6; ++i) {
                            const double q = ( i + 0.7 * p[i] ) * kPi2 / 6., h = 0.35 + 0.45 * p[i + 6];
                            a = std::min( a, 1. - ease( ( X * std::cos(q) + Y * std::sin(q) - h ) / 0.04 ) );
                        }
                        l = X * std::cos(p[12] * kPi2) + Y * std::sin(p[12] * kPi2) > (p[13] - 0.5) * 0.4 ? 1.1 : 0.65;
                    }
                    al += a;
                    li += a * l;
                }
                float* o = &d[( ( (size_t)v * n + y ) * n + x ) * 4];
                o[0] = o[1] = o[2] = (float)( li / (A * A) );
                o[3] = (float)( al / (A * A) );
            }
        }
    }
    s->levels.push_back(d);
    s->finish();

    return s;
}

// made once
inline SpritePtr
spriteOf(int shape)
{
    static std::mutex m;
    static SpritePtr kept[eImage];
    if ( (shape < 0) || (shape >= eImage) ) {
        shape = eSoft;
    }
    std::lock_guard<std::mutex> l(m);
    if (!kept[shape]) {
        kept[shape] = makeSprite(shape);
    }

    return kept[shape];
}

// from an image: at(x, y, out) reads its pixels (premultiplied rgba). It is fitted, not stretched
inline SpritePtr
spriteFrom(int w, int h, const std::function<void (int, int, float*)>& at)
{
    if ( (w < 1) || (h < 1) ) {
        return SpritePtr();
    }
    const int most = std::max(w, h);
    std::shared_ptr<Sprite> s = std::make_shared<Sprite>();
    s->n = most > 256 ? 512 : (most > 128 ? 256 : 128);
    const int n = s->n;
    std::vector<float> d( (size_t)n * n * 4, 0.f );
    const double k = (double)most / n;
    const int sub = std::max( 1, std::min( 16, (int)std::ceil(k) ) );
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            float* o = &d[( (size_t)y * n + x ) * 4];
            for (int i = 0; i < sub * sub; ++i) {
                // middle of the image = middle of the square
                const double X = ( x + (i % sub + 0.5) / sub - n * 0.5 ) * k + w * 0.5 - 0.5, Y = ( y + (i / sub + 0.5) / sub - n * 0.5 ) * k + h * 0.5 - 0.5;
                const int xi = (int)std::floor(X), yi = (int)std::floor(Y);
                const float fx = (float)(X - xi), fy = (float)(Y - yi);
                for (int c = 0; c < 4; ++c) {
                    const int px = xi + (c & 1), py = yi + (c >> 1);
                    if ( (px < 0) || (py < 0) || (px >= w) || (py >= h) ) {
                        continue;
                    }
                    float v[4];
                    at(px, py, v);
                    const float q = ( (c & 1) ? fx : 1.f - fx ) * ( (c >> 1) ? fy : 1.f - fy ) / (sub * sub);
                    for (int e = 0; e < 4; ++e) { o[e] += v[e] * q; }
                }
            }
        }
    }
    s->levels.push_back(d);
    s->finish();

    return s;
}

// A streak makes the particle itself longer, motion blur spreads it. How much stronger it has to be drawn when it goes
// 'shut' (motion blur) + 'streak' far (same unit as the radius)
inline double
streakGain(double radius, double shut, double streak)
{
    const double k = 1. / std::max(1e-9, radius * 1.2533141);

    return std::sqrt( ( 1. + (shut + streak) * (shut + streak) * k * k ) / (1. + shut * shut * k * k) );
}

// ---------------------------------------------------------------- births
struct Birth { long long frame; int index; double time, life; };

struct Emission
{
    std::function<double (double)> amount;  // how many are seen at the same time, at a frame
    double life, lifeVary;                  // frames, 0..1
    double start;                           // first frame
    bool before;                            // it was already going before the first frame
    int burst;                              // that many at once at the first frame
    int seed;
    Emission() : life(50.), lifeVary(0.3), start(1.), before(false), burst(0), seed(1) {}
};

// the particles that live at 'time', in the order of their birth
inline std::vector<Birth>
births(const Emission& e, double time)
{
    std::vector<Birth> r;
    const double life = std::max(1., e.life), vary = std::max( 0., std::min(1., e.lifeVary) );
    const int most = 2000000;
    const long long last = (long long)std::floor(time);
    for (long long f = (long long)std::floor( time - life * (1. + vary) ); f <= last; ++f) {
        if ( !e.before && ( (double)(f + 1) <= e.start ) ) {
            continue;
        }
        Rng c(e.seed, f, -1);
        const double rate = std::max( 0., e.amount( (double)f ) ) / life;
        const int n = (int)std::min( (double)most, std::floor( rate + c.next() ) );
        for (int i = 0; i < n; ++i) {
            Rng g(e.seed, f, i);
            Birth b;
            b.frame = f;
            b.index = i;
            b.time = f + (i + g.next()) / n;
            b.life = life * ( 1. + vary * g.both() );
            if ( (b.time <= time) && (time < b.time + b.life) && ( e.before || (b.time >= e.start) ) && ( (int)r.size() < most ) ) { r.push_back(b); }
        }
    }
    if ( (e.burst > 0) && (time >= e.start) ) {
        for (int i = 0; i < std::min(most, e.burst); ++i) {
            Rng g(e.seed, -777, i);
            Birth b;
            b.frame = (long long)std::floor(e.start);
            b.index = -1 - i;
            b.time = e.start;
            b.life = life * ( 1. + vary * g.both() );
            if (time < b.time + b.life) { r.push_back(b); }
        }
    }

    return r;
}

// from the middle of a box to its sides: fades before they jump to the other side
inline double
wrapInto(double x, double middle, double width)
{
    const double k = (x - middle) / width + 0.5;

    return middle + ( k - std::floor(k) - 0.5 ) * width;
}

// ---------------------------------------------------------------- drawing in 2D
struct Dot
{
    float x, y, r;          // pixels
    float mx, my;           // the way while the shutter is open, centred on x, y
    float rgb[3], alpha, glow, roll, depth;
    int variant;
};

// adds the dots, in their order, to rgba (premultiplied, w x h, its first pixel is at x0, y0)
inline void
drawDots(const std::vector<Dot>& dots, const Sprite* sprite, float* rgba, int w, int h, int x0, int y0, const ParallelFor& pf)
{
    // bands of rows, each with the dots that touch it
    const int B = 32, bands = (h + B - 1) / B;
    std::vector<std::vector<int> > in(bands);
    const auto reach = [&](const Dot& d) { return (d.r < 1.f ? 1.f : d.r) * 1.5f + 1.5f; };
    for (size_t i = 0; i < dots.size(); ++i) {
        const Dot& d = dots[i];
        const float q = reach(d), ry = q + 0.5f * std::fabs(d.my), rx = q + 0.5f * std::fabs(d.mx);
        if ( !(d.alpha > 0.f) || !(d.r > 0.f) || !(d.x + rx > x0) || !(d.x - rx < x0 + w) || !(d.y + ry > y0) || !(d.y - ry < y0 + h) ) {
            continue;
        }
        const int a = std::max( 0, (int)std::floor(d.y - ry - y0) / B ), b = std::min( bands - 1, (int)std::floor(d.y + ry - y0) / B );
        for (int k = a; k <= b; ++k) { in[k].push_back( (int)i ); }
    }
    pf([&](int ba, int bb) {
        for (int band = ba; band < bb; ++band) {
            const int ya = band * B, yb = std::min(h, ya + B);
            for (size_t q = 0; q < in[band].size(); ++q) {
                const Dot& d = dots[in[band][q]];
                const float len = std::sqrt(d.mx * d.mx + d.my * d.my), size = reach(d), cover = 1.f - d.glow;
                const float rx = size + 0.5f * std::fabs(d.mx), ry = size + 0.5f * std::fabs(d.my);
                const int xa = std::max( 0, (int)std::floor(d.x - rx - x0) ), xb = std::min( w - 1, (int)std::ceil(d.x + rx - x0) );
                const int y1 = std::max( ya, (int)std::floor(d.y - ry - y0) ), y2 = std::min( yb - 1, (int)std::ceil(d.y + ry - y0) );
                const auto put = [&](float* o, const float* c, float a) {
                    // c: colour times alpha
                    const float k = 1.f - a * cover;
                    for (int e = 0; e < 3; ++e) { o[e] = o[e] * k + c[e]; }
                    o[3] = o[3] * k + a * cover;
                };
                if ( !sprite || (d.r < 1.5f) ) {
                    // soft dot along its way: exact. Dots smaller than a pixel lose strength instead of growing
                    const float s2 = 0.25f * d.r * d.r, g2 = s2 + 0.16f, s = std::sqrt(g2), ux = len > 0.f ? d.mx / len : 1.f, uy = len > 0.f ? d.my / len : 0.f;
                    const float full = d.alpha * s2 / g2, i2 = 0.5f / g2, e1 = 1.f / (s * 1.41421356f);
                    const float white[4] = { 1.f, 1.f, 1.f, 1.f }, *tint = sprite ? &sprite->mean[(d.variant % sprite->variants) * 4] : white;
                    const float along = len > 0.05f ? s * 1.2533141f / len : 0.f;   // sqrt(pi / 2)
                    for (int y = y1; y <= y2; ++y) {
                        float* o = rgba + ( (size_t)y * w + xa ) * 4;
                        const float dy = y + y0 + 0.5f - d.y;
                        for (int x = xa; x <= xb; ++x, o += 4) {
                            const float dx = x + x0 + 0.5f - d.x, across = dx * uy - dy * ux, t = dx * ux + dy * uy;
                            float e = across * across * i2;
                            if (e > 6.f) {
                                continue;
                            }
                            float a;
                            if (along > 0.f) {
                                a = full * std::exp(-e) * along * ( std::erf( (t + 0.5f * len) * e1 ) - std::erf( (t - 0.5f * len) * e1 ) );
                            } else {
                                e += t * t * i2;
                                a = e > 6.f ? 0.f : full * std::exp(-e);
                            }
                            if (a < 0.0005f) {
                                continue;
                            }
                            a = std::min(1.f, a);
                            const float c[3] = { d.rgb[0] * a * tint[0], d.rgb[1] * a * tint[1], d.rgb[2] * a * tint[2] };
                            put( o, c, std::min(1.f, a * tint[3]) );
                        }
                    }
                    continue;
                }
                const int level = sprite->levelFor(d.r), steps = len < 0.5f ? 1 : std::max( 2, std::min( 32, (int)std::ceil( len / std::max(0.75f, 0.3f * d.r) ) ) );
                const float cs = std::cos(d.roll) / d.r, sn = std::sin(d.roll) / d.r;
                for (int y = y1; y <= y2; ++y) {
                    float* o = rgba + ( (size_t)y * w + xa ) * 4;
                    for (int x = xa; x <= xb; ++x, o += 4) {
                        float sum[4] = { 0.f, 0.f, 0.f, 0.f }, v[4];
                        for (int k = 0; k < steps; ++k) {
                            const float t = (k + 0.5f) / steps - 0.5f, dx = x + x0 + 0.5f - d.x - t * d.mx, dy = y + y0 + 0.5f - d.y - t * d.my;
                            if ( sprite->get(level, d.variant, dx * cs + dy * sn, dy * cs - dx * sn, v) ) {
                                for (int e = 0; e < 4; ++e) { sum[e] += v[e]; }
                            }
                        }
                        const float a = std::min(1.f, sum[3] * d.alpha / steps);
                        if ( (a < 0.0005f) && (sum[0] + sum[1] + sum[2] <= 0.f) ) {
                            continue;
                        }
                        const float g = d.alpha / steps, c[3] = { sum[0] * d.rgb[0] * g, sum[1] * d.rgb[1] * g, sum[2] * d.rgb[2] * g };
                        put(o, c, a);
                    }
                }
            }
        }
    }, bands);
}

// ---------------------------------------------------------------- ready looks
// lengths: 2D in pixels of a picture 1080 high, 3D in units of the scene (cm)
struct Preset
{
    const char* name;
    int from;               // 0 all around (whole frame / around the camera), 1 leave as it is
    double area, amount, life, lifeVary, speed, speedVary, spread;
    double direction[3];
    double gravity, drag, turbulence, turbulenceSize, turbulenceSpeed;
    int shape;
    double size, sizeVary, sizeEnd;
    double colour[3], colourEnd[3], colourVary, opacity, fadeIn, fadeOut, flicker, spin, glow, streak, defocus;
};

static const int kPresets = 9;

inline const Preset&
preset(bool threeD, int i)
{
    static const Preset p[2][kPresets] = {
    {   //  name       from area amount life vary  speed vary spread direction      grav   drag   turb  size  tspeed shape   size  vary  end    colour              at the end          vary  opac  in    out  flick spin glow streak defocus
        { "dust",        0, 0,   800,  120, .4,   .6,   .8,  180, { 1,  0, 0 },    0,     0,      60,  420,  .006, eSoft,    4.5,  .9,  1,   { 1, .97, .9 },     { 1, .97, .9 },      .2,  .6,   .2,  .3,   .25,  0,   .6,   0,   .15 },
        { "bokeh dust",  0, 0,   110,  150, .4,   .5,   .8,  180, { 1,  0, 0 },    0,     0,      70,  600,  .005, eBokeh,   30,   .8,  1,   { 1, .95, .85 },    { 1, .95, .85 },     .3,  .2,   .2,  .3,   .15,  0,   .7,   0,   .4 },
        { "snow",        0, 0,  1800,  200, .3,   6,    .35, 8,   { 0, -1, 0 },    0,     0,      40,  300,  .012, eFlake,   7,    .75, 1,   { .95, .97, 1 },    { .95, .97, 1 },     .08, .95,  .1,  .1,   0,    3,   0,    0,   .2 },
        { "rain",        0, 0,  1600,   30, .3,   70,   .15, 1.5, { 0, -1, 0 },    0,     0,      0,   300,  .01,  eSoft,    2.2,  .4,  1,   { 1.3, 1.4, 1.6 },  { 1.3, 1.4, 1.6 },   .2,  1,    .1,  .1,   0,    0,   .4,   .6,  .05 },
        { "sparks",      1, 3,   260,   28, .6,   26,   .75, 55,  { 0,  1, 0 },    .8,    .04,    15,  160,  .03,  eSoft,    2.8,  .6,  .4,  { 12, 6.5, 2.2 },   { 4, .7, .08 },      .3,  1,    0,   .45,  .3,   0,   1,    .5,  0 },
        { "embers",      1, 70,  170,   95, .5,   5,    .6,  35,  { 0,  1, 0 },   -.16,   .035,   110, 260,  .02,  eSoft,    3.2,  .75, .5,  { 9, 3.4, .7 },     { 2.5, .3, .03 },    .4,  1,    .05, .4,   .6,   0,   1,    0,   0 },
        { "ash",         0, 0,   450,  160, .4,   2,    .6,  40,  { .5, -1, 0 },   0,     0,      80,  280,  .012, eDebris,  7,    .85, 1,   { .16, .155, .15 }, { .1, .1, .1 },      .5,  .95,  .1,  .2,   0,    5,   0,    0,   .2 },
        { "smoke puffs", 1, 14,  110,   95, .4,   6,    .5,  20,  { 0,  1, 0 },   -.13,   .035,   60,  380,  .012, eSmoke,   26,   .4,  5,   { .42, .42, .43 },  { .3, .3, .31 },     .1,  .16,  .1,  .7,   0,    .8,  0,    0,   0 },
        { "debris",      1, 12,  170,   60, .4,   24,   .7,  55,  { 0,  1, 0 },    .8,    .01,    0,   300,  .01,  eDebris,  8,    .9,  1,   { .26, .22, .18 },  { .26, .22, .18 },   .5,  1,    0,   .1,   0,    20,  0,    0,   0 }
    },
    {
        { "dust",        0, 0,  5000,  120, .4,   .05,  .8,  180, { 1,  0, 0 },    0,     0,      14,  160,  .006, eSoft,    .32,  .9,  1,   { 1, .97, .9 },     { 1, .97, .9 },      .2,  .7,   .2,  .3,   .25,  0,   .6,   0,   0 },
        { "bokeh dust",  0, 0,   500,  150, .4,   .05,  .8,  180, { 1,  0, 0 },    0,     0,      14,  200,  .005, eBokeh,   2,    .8,  1,   { 1, .95, .85 },    { 1, .95, .85 },     .3,  .2,   .2,  .3,   .15,  0,   .7,   0,   0 },
        { "snow",        0, 0, 12000,  200, .3,   4.5,  .35, 8,   { 0, -1, 0 },    0,     0,      14,  150,  .012, eFlake,   .7,   .6,  1,   { .95, .97, 1 },    { .95, .97, 1 },     .08, .95,  .1,  .1,   0,    3,   0,    0,   0 },
        { "rain",        0, 0,  6000,   30, .3,   32,   .15, 1.5, { 0, -1, 0 },    0,     0,      0,   300,  .01,  eSoft,    .17,  .4,  1,   { 1.3, 1.4, 1.6 },  { 1.3, 1.4, 1.6 },   .2,  .55,  .1,  .1,   0,    0,   .4,   .6,  0 },
        { "sparks",      1, 1,   350,   28, .6,   10,   .75, 55,  { 0,  1, 0 },    .6,    .04,    5,   60,   .03,  eSoft,    .5,   .6,  .4,  { 12, 6.5, 2.2 },   { 4, .7, .08 },      .3,  1,    0,   .45,  .3,   0,   1,    .5,  0 },
        { "embers",      1, 25,  250,   95, .5,   2,    .6,  35,  { 0,  1, 0 },   -.06,   .035,   40,  110,  .02,  eSoft,    .5,   .75, .5,  { 9, 3.4, .7 },     { 2.5, .3, .03 },    .4,  1,    .05, .4,   .6,   0,   1,    0,   0 },
        { "ash",         0, 0,  2500,  160, .4,   .9,   .6,  40,  { .5, -1, 0 },   0,     0,      25,  130,  .012, eDebris,  .8,   .85, 1,   { .16, .155, .15 }, { .1, .1, .1 },      .5,  .95,  .1,  .2,   0,    5,   0,    0,   0 },
        { "smoke puffs", 1, 5,   160,   95, .4,   2.4,  .5,  20,  { 0,  1, 0 },   -.05,   .035,   24,  160,  .012, eSmoke,   10,   .4,  5,   { .42, .42, .43 },  { .3, .3, .31 },     .1,  .16,  .1,  .7,   0,    .8,  0,    0,   0 },
        { "debris",      1, 5,   220,   60, .4,   10,   .7,  55,  { 0,  1, 0 },    .5,    .01,    0,   300,  .01,  eDebris,  2.2,  .9,  1,   { .26, .22, .18 },  { .26, .22, .18 },   .5,  1,    0,   .1,   0,    20,  0,    0,   0 }
    } };

    return p[threeD ? 1 : 0][i];
}
} // namespace APFXParticles

#endif // APFX_PARTICLES_H
