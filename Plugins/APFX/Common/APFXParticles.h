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
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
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

// ---------------------------------------------------------------- random between two numbers, and ramps over the life
struct Span
{
    double lo, hi;
    Span(double a = 1., double b = 1.) : lo(a), hi(b) {}
    double at(double r) const { return lo + (hi - lo) * r; }
    bool flat(double v) const { return (lo == v) && (hi == v); }
};

enum Ramp { eRampSize = 0, eRampWidth, eRampHeight, eRampOpacity, eRampSpeed, eRampSpin, eRampTurbulence, eRampHue, eRampSaturation, eRampValue, eRamps };

inline const char*
rampName(int i)
{
    static const char* const n[eRamps] = { "size", "width", "height", "opacity", "speed", "spin", "turbulence", "hue", "saturation", "value" };

    return n[i];
}
// the height that changes nothing. Hue is added: 1 = once around
inline double rampRest(int i) { return i == eRampHue ? 0. : 1.; }

typedef std::vector<std::pair<double, double> > Points;     // of a curve, from 0 to 1

static const int kReadyRamps = 6;
inline const char*
readyRampName(int i)
{
    static const char* const n[kReadyRamps] = { "flat (off)", "grow", "shrink", "grow then shrink", "fade in and out", "flicker" };

    return n[i];
}
inline Points
readyRamp(int i, int ramp)
{
    static const double p[kReadyRamps][13][2] = { { { 0, 1 }, { 1, 1 } }, { { 0, 0 }, { 1, 1 } }, { { 0, 1 }, { 1, 0 } }, { { 0, 0 }, { .5, 1 }, { 1, 0 } }, { { 0, 0 }, { .15, 1 }, { .7, 1 }, { 1, 0 } },
                                                  { { 0, 1 }, { .08, .3 }, { .17, .9 }, { .25, .45 }, { .33, 1 }, { .42, .2 }, { .5, .8 }, { .58, .5 }, { .67, 1 }, { .75, .25 }, { .83, .85 }, { .92, .4 }, { 1, .7 } } };
    static const int n[kReadyRamps] = { 2, 2, 2, 3, 4, 13 };
    Points r;
    for (int k = 0; k < n[i]; ++k) { r.push_back( std::make_pair(p[i][k][0], i == 0 ? rampRest(ramp) : p[i][k][1]) ); }

    return r;
}

struct Ramps
{
    enum { N = 256 };
    std::vector<float> life[eRamps], age[eRamps];   // empty = changes nothing
    double ageSpan;                                 // frames from one end of the second kind to the other
    Ramps() : ageSpan(100.) {}

    // at(x): height of the curve, x from 0 to 1
    void set(bool overAge, int ramp, const std::function<double (double)>& at)
    {
        std::vector<float> t(N + 1);
        bool flat = true;
        for (int i = 0; i <= N; ++i) {
            t[i] = (float)at( (double)i / N );
            flat = flat && ( std::fabs(t[i] - rampRest(ramp)) < 1e-5 );
        }
        if (flat) { t.clear(); }
        (overAge ? age : life)[ramp].swap(t);
    }

    bool on(int i) const { return !life[i].empty() || !age[i].empty(); }
    bool any() const
    {
        for (int i = 0; i < eRamps; ++i) { if ( on(i) ) { return true; } }

        return false;
    }

    // u: 0..1 of the life, frames: since the birth
    double at(int i, double u, double frames) const
    {
        const double a = look(life[i], u, rampRest(i)), b = look(age[i], frames / std::max(1e-6, ageSpan), rampRest(i));

        return i == eRampHue ? a + b : a * b;
    }

    // how far something with speed 1 and that ramp has come. drag: it also slows down by itself
    double way(int i, double frames, double lifetime, double drag) const
    {
        if ( !on(i) ) {
            return drag > 1e-6 ? (1. - std::exp(-drag * frames)) / drag : frames;
        }
        // same steps for all ages, or the way would tremble: the last one is cut
        const double step = std::max(0.25, lifetime / 64.);
        double sum = 0.;
        for (double a = 0.; a < frames; a += step) {
            const double w = std::min(step, frames - a), m = a + w * 0.5;
            sum += w * at(i, m / lifetime, m) * std::exp(-drag * m);
        }

        return sum;
    }

private:
    static double look(const std::vector<float>& t, double x, double rest)
    {
        if ( t.empty() ) {
            return rest;
        }
        const double p = std::max( 0., std::min(1., x) ) * N;
        const int i = std::min( (int)p, (int)N - 1 );

        return t[i] + (t[i + 1] - t[i]) * (p - i);
    }
};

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

// from place p, velocity v, after 'age' frames. time: the frame now. reach: how far speed 1 has come (below 0: by the drag
// alone), push: times the turbulence, pushed: what the turbulence did
inline void
travel(const Air& a, const double* p, const double* v, double age, double time, double* o, double reach = -1., double push = 1., double* pushed = 0)
{
    const double k = std::max(0., a.drag);
    const double e = k > 1e-6 ? (1. - std::exp(-k * age)) / k : age, g = k > 1e-6 ? (age - e) / k : 0.5 * age * age;
    for (int i = 0; i < 3; ++i) { o[i] = p[i] + v[i] * (reach < 0. ? e : reach) + a.wind(time, i) - a.wind(time - age, i); }
    o[1] -= a.gravity * g;
    if ( (a.turbulence != 0.) && (age > 0.) ) {
        const double s = 1. / std::max(1e-6, a.turbulenceSize), q[3] = { o[0] * s, o[1] * s, o[2] * s }, r = a.turbulence * push * age / (age + 12.);
        double w[3];
        swirl(q, time * a.turbulenceSpeed, w);
        for (int i = 0; i < 3; ++i) { o[i] += w[i] * r; if (pushed) { pushed[i] = w[i] * r; } }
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

static const int kSprites = 8;          // image inputs

struct Look
{
    int shape;
    double size; Span sizeRandom;           // radius
    double width, height; Span widthRandom, heightRandom;
    double opacity; Span opacityRandom;
    double colour[3], colourEnd[3];
    double hue, saturation, value;          // degrees, times, times
    Span hueRandom, saturationRandom, valueRandom;
    double flicker;
    double rotation, spin; Span rotationRandom, spinRandom;     // degrees, degrees per frame
    bool flipH, flipV;                      // half of them
    double glow;                            // 0 = covers what is behind, 1 = only adds light
    // images: how many of each, 0 = not connected
    double weight[kSprites];
    int play, first, last;                  // see SpritePlay; frames of the images
    bool loop;
    Look() : shape(eSoft), size(4.), sizeRandom(.5, 1.5), width(1.), height(1.), opacity(1.), hue(0.), saturation(1.), value(1.), hueRandom(0., 0.), flicker(0.), rotation(0.), spin(0.),
             rotationRandom(0., 360.), spinRandom(-1., 1.), flipH(false), flipV(false), glow(0.), play(0), first(1), last(1), loop(true)
    { for (int i = 0; i < 3; ++i) { colour[i] = colourEnd[i] = 1.; } for (int i = 0; i < kSprites; ++i) { weight[i] = 0.; } }

    bool stretched() const { return (width != 1.) || (height != 1.) || !widthRandom.flat(1.) || !heightRandom.flat(1.); }
};

enum SpritePlay { ePlayNow = 0, ePlayBirth, ePlayRandom, ePlayStill };

// one particle at a time of its life
struct Seen
{
    double size, width, height, alpha, rgb[3], roll, random;    // width, height: below 0 = flipped
    int variant, sprite, frame;     // sprite: image input or -1, frame: of it
    bool tinted;                    // the colours of the image go through 'tint'
    float tint[9];
};

inline double
ease(double x)
{
    x = std::max( 0., std::min(1., x) );

    return x * x * (3. - 2. * x);
}

// turns the hue (degrees) and changes the saturation of linear colours, brightness stays
inline void
hueSaturation(double hue, double saturation, float* m)
{
    const double a = hue * kPi2 / 360., c = std::cos(a), n = (1. - c) / 3., q = std::sin(a) / std::sqrt(3.);
    const double t[9] = { c + n, n - q, n + q, n + q, c + n, n - q, n - q, n + q, c + n }, l[3] = { 0.2126, 0.7152, 0.0722 };
    double g[3] = { 0., 0., 0. };
    for (int j = 0; j < 3; ++j) { for (int k = 0; k < 3; ++k) { g[j] += l[k] * t[k * 3 + j]; } }
    for (int i = 0; i < 3; ++i) { for (int j = 0; j < 3; ++j) { m[i * 3 + j] = (float)( g[j] + (t[i * 3 + j] - g[j]) * saturation ); } }
}

inline void
through(const float* m, float* c)
{
    const float a = c[0], b = c[1], d = c[2];
    for (int i = 0; i < 3; ++i) { c[i] = std::max(0.f, m[i * 3] * a + m[i * 3 + 1] * b + m[i * 3 + 2] * d); }
}

// u: 0..1 of the life, or -1: no beginning and no end. rested: age when it came to lie still, or below 0. now: the frame
inline Seen
lookAt(const Look& l, const Ramps& ramps, double u, double age, double life, double rested, double now, Rng r)
{
    Seen s;
    const double a = r.next(), b = r.next(), c = r.next(), d = r.next(), e = r.next(), k = u < 0. ? 0. : u;
    const double ra = r.next(), wa = r.next(), ha = r.next(), oa = r.next(), hu = r.next(), sa = r.next(), fh = r.next(), fv = r.next(), pick = r.next(), film = r.next();
    s.random = ra;
    // more small ones than large ones
    s.size = std::max( 0., l.size * l.sizeRandom.at(a * a) * ramps.at(eRampSize, k, age) );
    s.width = std::max( 0., l.width * l.widthRandom.at(wa) * ramps.at(eRampWidth, k, age) );
    s.height = std::max( 0., l.height * l.heightRandom.at(ha) * ramps.at(eRampHeight, k, age) );
    if ( l.flipH && (fh < 0.5) ) { s.width = -s.width; }
    if ( l.flipV && (fv < 0.5) ) { s.height = -s.height; }
    s.alpha = std::max( 0., l.opacity * l.opacityRandom.at(oa) * ramps.at(eRampOpacity, k, age) );
    if (l.flicker > 0.) {
        const double f = 0.5 + 0.25 * ( std::sin(age * (0.9 + c) + e * 40.) + std::sin(age * (2.1 + e * 1.7) + c * 40.) );
        s.alpha *= 1. - std::min(1., l.flicker) * f;
    }
    const double v = std::max( 0., l.value * l.valueRandom.at(b) * ramps.at(eRampValue, k, age) );
    for (int i = 0; i < 3; ++i) { s.rgb[i] = std::max( 0., (l.colour[i] + (l.colourEnd[i] - l.colour[i]) * k) * v ); }
    s.variant = (int)(c * 8.) & 7;
    // which image, and which frame of it
    s.sprite = -1;
    s.frame = 0;
    if (l.shape == eImage) {
        double all = 0.;
        for (int i = 0; i < kSprites; ++i) { all += std::max(0., l.weight[i]); }
        double x = pick * all;
        for (int i = 0; (i < kSprites) && (all > 0.); ++i) {
            const double w = std::max(0., l.weight[i]);
            if (w > 0.) { s.sprite = i; }
            if ( (x -= w) < 0. ) { break; }
        }
        const int first = std::min(l.first, l.last), n = std::abs(l.last - l.first) + 1;
        if (l.play == ePlayNow) {
            s.frame = (int)std::floor(now);
        } else {
            const int start = l.play == ePlayBirth ? 0 : (int)(film * n);
            const long long f = start + ( l.play == ePlayStill ? 0 : (long long)std::floor( std::max(0., age) + 1e-6 ) );
            s.frame = first + (int)( l.loop ? f % n : std::min( f, (long long)n - 1 ) );
        }
    }
    // hue and saturation: of the colour, or of the image times the colour
    const double hue = l.hue + l.hueRandom.at(hu) + ramps.at(eRampHue, k, age) * 360., sat = std::max( 0., l.saturation * l.saturationRandom.at(sa) * ramps.at(eRampSaturation, k, age) );
    s.tinted = false;
    if ( (hue != 0.) || (sat != 1.) ) {
        hueSaturation(hue, sat, s.tint);
        s.tinted = s.sprite >= 0;
        if (!s.tinted) {
            float o[3] = { (float)s.rgb[0], (float)s.rgb[1], (float)s.rgb[2] };
            through(s.tint, o);
            for (int i = 0; i < 3; ++i) { s.rgb[i] = o[i]; }
        }
    }
    const double turned = rested >= 0. ? rested : age;
    s.roll = ( l.rotation + l.rotationRandom.at(e) + l.spin * l.spinRandom.at(d) * ramps.way(eRampSpin, turned, life, 0.) ) * (kPi2 / 360.);

    return s;
}

// ---------------------------------------------------------------- what is known about a particle, for the passes
inline float
idFromBits(unsigned h)
{
    // a number that every program keeps as it is: no infinity, no denormal ones
    const unsigned e = std::max( 1u, std::min(254u, (h >> 23) & 255u) ), b = (h & 0x80000000u) | (e << 23) | (h & 0x7fffffu);
    float f;
    std::memcpy(&f, &b, 4);

    return f;
}

// the number for a name in ID mattes (MurmurHash3, public domain)
inline float
idOfName(const std::string& s)
{
    const size_t n = s.size();
    unsigned h = 0;
    const auto turn = [](unsigned x, int r) { return (x << r) | ( x >> (32 - r) ); };
    for (size_t i = 0; i < n; i += 4) {
        unsigned k = 0;
        for (size_t j = i; j < std::min(n, i + 4); ++j) { k |= (unsigned)(unsigned char)s[j] << (8 * (j - i)); }
        k = turn(k * 0xcc9e2d51u, 15) * 0x1b873593u;
        h ^= k;
        if (i + 4 <= n) { h = turn(h, 13) * 5u + 0xe6546b64u; }
    }
    h ^= (unsigned)n;
    h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16;

    return idFromBits(h);
}

struct Info
{
    float id, life, age, speed, push[3], size, rotation, random, motion[2];
    int sprite;     // 1.., 0 = a shape
    Info() : id(0.f), life(0.f), age(0.f), speed(0.f), size(0.f), rotation(0.f), random(0.f), sprite(0) { push[0] = push[1] = push[2] = motion[0] = motion[1] = 0.f; }
};

inline float
particleId(int seed, U64 node, long long a, long long b)
{
    return idFromBits( (unsigned)( mixBits(Rng(seed, a, b).s ^ node) >> 32 ) );
}

// how one particle looks, for the 3D renderer
struct PartLook
{
    float roll, sx, sy;             // radians; width and height, below 0 = flipped
    float tint[9];                  // of the colours of an image, when 'tinted'
    bool tinted;
    unsigned char variant;
    int picture;                    // place in the list of images, or -1 = the shape
    Info info;
    PartLook() : roll(0.f), sx(1.f), sy(1.f), tinted(false), variant(0), picture(-1) { for (int i = 0; i < 9; ++i) { tint[i] = i % 4 ? 0.f : 1.f; } }
};

// a pixel of the passes: the front particle, and how much of the pixel each particle covers
struct InfoPixel
{
    enum { N = 8 };
    float id[N], cover[N];
    int sprite[N], n;
    Info front;
    float frontAlpha;
    InfoPixel() : n(0), frontAlpha(0.f) {}

    void add(const Info& i, float c)
    {
        int least = 0;
        for (int k = 0; k < n; ++k) {
            if ( !std::memcmp(&id[k], &i.id, 4) ) {
                cover[k] += c;

                return;
            }
            if (cover[k] < cover[least]) { least = k; }
        }
        if (n < N) {
            least = n++;
        } else if (cover[least] >= c) {
            return;
        }
        id[least] = i.id;
        cover[least] = c;
        sprite[least] = i.sprite;
    }
    // something in front of all of it
    void under(float open) { for (int k = 0; k < n; ++k) { cover[k] *= open; } }

    // the one in front that is really seen. Asked in the order from far to near
    void nearer(const Info& i, float a)
    {
        if ( (a >= 0.25f) || (a > frontAlpha) ) {
            front = i;
            frontAlpha = a;
        }
    }

    void finish()
    {
        float all = 0.f;
        for (int i = 0; i < n; ++i) {
            for (int k = i; (k > 0) && (cover[k] > cover[k - 1]); --k) { std::swap(cover[k], cover[k - 1]); std::swap(id[k], id[k - 1]); std::swap(sprite[k], sprite[k - 1]); }
        }
        for (int i = 0; i < n; ++i) { all += cover[i]; }
        // particles that only add light can be more than a whole pixel
        for (int i = 0; (all > 1.f) && (i < n); ++i) { cover[i] /= all; }
    }
};

struct InfoImage
{
    int w, h;
    std::vector<int> slot;                          // in its row, -1 = no particle
    std::vector<std::vector<InfoPixel> > rows;
    InfoImage() : w(0), h(0) {}
    void clear(int W, int H) { w = W; h = H; slot.assign( (size_t)std::max(0, W) * std::max(0, H), -1 ); rows.assign( std::max(0, H), std::vector<InfoPixel>() ); }
    InfoPixel& get(int x, int y)
    {
        int& s = slot[(size_t)y * w + x];
        if (s < 0) { s = (int)rows[y].size(); rows[y].push_back( InfoPixel() ); }

        return rows[y][s];
    }
    const InfoPixel* at(int x, int y) const
    {
        const int s = (x < 0) || (y < 0) || (x >= w) || (y >= h) ? -1 : slot[(size_t)y * w + x];

        return s < 0 ? 0 : &rows[y][s];
    }
};

enum Pass { ePassLife = 0, ePassAge, ePassSpeed, ePassMotion, ePassTurbulence, ePassSize, ePassRotation, ePassRandom, ePassSprite, ePassColour, ePassId, ePassSpriteId, ePasses };

struct PassKind
{
    const char *name, *label, *hint, *plane;
    int channels, parts;            // parts > 1: planes with a number behind the name
    const char* channel[4];
};

inline const PassKind&
passKind(int i)
{
    static const PassKind k[ePasses] = {
        { "pass_life", "life", "0 at birth, 1 at the end.", "particle_life", 1, 0, { "A", "", "", "" } },
        { "pass_age", "age", "Frames since the birth.", "particle_age", 1, 0, { "A", "", "", "" } },
        { "pass_speed", "speed", "Units per frame.", "particle_speed", 1, 0, { "A", "", "", "" } },
        { "pass_motion", "motion vectors", "Pixels to the next frame.", "motion", 2, 0, { "U", "V", "", "" } },
        { "pass_turbulence", "turbulence", "How far and where to the air has pushed it.", "particle_turbulence", 3, 0, { "X", "Y", "Z", "" } },
        { "pass_size", "size", "Radius.", "particle_size", 1, 0, { "A", "", "", "" } },
        { "pass_rotation", "rotation", "Degrees, 0 to 360.", "particle_rotation", 1, 0, { "A", "", "", "" } },
        { "pass_random", "random", "Its own number between 0 and 1, the same all its life.", "particle_random", 1, 0, { "A", "", "", "" } },
        { "pass_sprite", "sprite number", "Which image it shows: 1 to 8, 0 = a shape.", "particle_sprite", 1, 0, { "A", "", "", "" } },
        { "pass_colour", "id colour", "A flat colour for every particle.", "particle_colour", 3, 0, { "R", "G", "B", "" } },
        { "pass_id", "id matte", "For the Cryptomatte node: pick single particles in the viewer, with soft edges and motion blur.", "particle_crypto", 4, 3, { "R", "G", "B", "A" } },
        { "pass_sprite_id", "sprite id matte", "For the Cryptomatte node: pick all the particles that show the same image. Names: sprite1 to sprite8, shape.", "sprite_crypto", 4, 2, { "R", "G", "B", "A" } }
    };

    return k[i];
}
inline int passParts(int i) { return std::max(1, passKind(i).parts); }
inline std::string
passPlane(int i, int part)
{
    return passKind(i).parts ? std::string(passKind(i).plane) + "0" + (char)('0' + part) : std::string(passKind(i).plane);
}

// p: null = no particle
inline void
passValue(int pass, int part, const InfoPixel* p, float* o)
{
    o[0] = o[1] = o[2] = o[3] = 0.f;
    if (!p) {
        return;
    }
    const Info& f = p->front;
    switch (pass) {
    case ePassLife: o[0] = f.life; break;
    case ePassAge: o[0] = f.age; break;
    case ePassSpeed: o[0] = f.speed; break;
    case ePassMotion: o[0] = f.motion[0]; o[1] = f.motion[1]; break;
    case ePassTurbulence: for (int k = 0; k < 3; ++k) { o[k] = f.push[k]; } break;
    case ePassSize: o[0] = f.size; break;
    case ePassRotation: o[0] = f.rotation; break;
    case ePassRandom: o[0] = f.random; break;
    case ePassSprite: o[0] = (float)f.sprite; break;
    case ePassColour: {
        unsigned b;
        std::memcpy(&b, &f.id, 4);
        U64 h = mixBits(b);
        for (int k = 0; k < 3; ++k, h >>= 16) { o[k] = 0.05f + 0.95f * (float)(h & 0xffff) / 65535.f; }
        break;
    }
    case ePassId:
        for (int k = 0; k < 2; ++k) {
            const int i = part * 2 + k;
            if (i < p->n) { o[k * 2] = p->id[i]; o[k * 2 + 1] = p->cover[i]; }
        }
        break;
    case ePassSpriteId: {
        float sum[kSprites + 1] = {};
        for (int i = 0; i < p->n; ++i) { sum[std::max( 0, std::min(kSprites, p->sprite[i]) )] += p->cover[i]; }
        static const std::array<float, kSprites + 1> ids = []() {
            std::array<float, kSprites + 1> r;
            for (int i = 0; i <= kSprites; ++i) { r[i] = idOfName( i ? std::string("sprite") + (char)('0' + i) : std::string("shape") ); }

            return r;
        }();
        for (int k = 0; k < part * 2 + 2; ++k) {
            const int m = (int)(std::max_element(sum, sum + kSprites + 1) - sum);
            if ( !(sum[m] > 0.f) ) { break; }
            if (k >= part * 2) { o[(k - part * 2) * 2] = ids[m]; o[(k - part * 2) * 2 + 1] = sum[m]; }
            sum[m] = 0.f;
        }
        break;
    }
    default: break;
    }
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
spriteFrom(int w, int h, const std::function<void (int, int, float*)>& at, int limit = 512)
{
    if ( (w < 1) || (h < 1) ) {
        return SpritePtr();
    }
    const int most = std::max(w, h);
    std::shared_ptr<Sprite> s = std::make_shared<Sprite>();
    s->n = 32;
    while ( (s->n < limit) && (s->n < most) && (s->n < 512) ) { s->n *= 2; }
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
    double life; Span lifeRandom;           // frames, times
    double start;                           // first frame
    bool before;                            // it was already going before the first frame
    int burst;                              // that many at once at the first frame
    int seed;
    Emission() : life(50.), lifeRandom(.7, 1.3), start(1.), before(false), burst(0), seed(1) {}
};

// the particles that live at 'time', in the order of their birth
inline std::vector<Birth>
births(const Emission& e, double time, double after = 0.)
{
    std::vector<Birth> r;
    const double life = std::max(1., e.life), lo = std::max( 0., std::min(e.lifeRandom.lo, e.lifeRandom.hi) ), hi = std::max( 0.01, std::max(e.lifeRandom.lo, e.lifeRandom.hi) );
    const int most = 2000000;
    const long long last = (long long)std::floor(time);
    for (long long f = (long long)std::floor( time - after - life * hi ); f <= last; ++f) {
        if ( !e.before && ( (double)(f + 1) <= e.start ) ) {
            continue;
        }
        Rng c(e.seed, f, -1);
        const double rate = std::max( 0., e.amount( (double)f ) ) / ( life * (lo + hi) * 0.5 );
        const int n = (int)std::min( (double)most, std::floor( rate + c.next() ) );
        for (int i = 0; i < n; ++i) {
            Rng g(e.seed, f, i);
            Birth b;
            b.frame = f;
            b.index = i;
            b.time = f + (i + g.next()) / n;
            b.life = std::max( 0.01, life * ( lo + (hi - lo) * g.next() ) );
            if ( (b.time <= time) && (time < b.time + b.life + after) && ( e.before || (b.time >= e.start) ) && ( (int)r.size() < most ) ) { r.push_back(b); }
        }
    }
    if ( (e.burst > 0) && (time >= e.start) ) {
        for (int i = 0; i < std::min(most, e.burst); ++i) {
            Rng g(e.seed, -777, i);
            Birth b;
            b.frame = (long long)std::floor(e.start);
            b.index = -1 - i;
            b.time = e.start;
            b.life = std::max( 0.01, life * ( lo + (hi - lo) * g.next() ) );
            if (time < b.time + b.life + after) { r.push_back(b); }
        }
    }

    return r;
}

// particles that are always there: with ramps they live too, one life after the other, each beginning at another time
struct Cycle { double age, life, u; long long number; };

inline Cycle
cycleOf(const Emission& e, int i, double time)
{
    Rng g(e.seed, i, 333);
    Cycle c;
    c.life = std::max( 1., e.life * e.lifeRandom.at( g.next() ) );
    const double t = time + g.next() * c.life;
    c.number = (long long)std::floor(t / c.life);
    c.age = t - c.number * c.life;
    c.u = c.age / c.life;

    return c;
}
// they come and go softly
inline double cycleFade(double u) { return ease(u / 0.12) * ease( (1. - u) / 0.12 ); }

// from the middle of a box to its sides: fades before they jump to the other side
inline double
wrapInto(double x, double middle, double width)
{
    const double k = (x - middle) / width + 0.5;

    return middle + ( k - std::floor(k) - 0.5 ) * width;
}

// ---------------------------------------------------------------- flying into things, through forces
// The way is followed from the birth, in steps that begin at the birth: it is the same whenever it is asked for
struct Contact
{
    double at[3], n[3], vel[3];     // place, the side it came from (length 1), way of the wall per frame
    double part;                    // when: 0 .. 1 of the asked way
    int piece;                      // of the wall, for follow()
    double spot[2], side;
};

struct Walls
{
    virtual ~Walls() {}
    // what is hit first on the way from a (at t0) to b (at t1). The walls can move
    virtual bool meets(const double* a, const double* b, double t0, double t1, Contact* c) const = 0;
    // where something is at t that lies on the wall since 'from'. false: it lost its hold, at *lost
    virtual bool follow(const Contact& c, double from, double t, double* p, double* lost) const = 0;
    // in something at that time: whoever is born there comes out freely
    virtual bool inside(const double* p, double t) const { (void)p; (void)t; return false; }
};

struct Pushes
{
    virtual ~Pushes() {}
    // change of the speed v at p in h frames, added to dv
    virtual void push(const double* p, const double* v, double time, double h, double* dv) const = 0;
};

enum Hit { eHitBounce = 0, eHitSlide, eHitStick, eHitVanish };

// one particle at the asked time
struct Body
{
    double p[3], v[3];              // place, way per frame
    double push[3];                 // by the turbulence
    double age, rest;               // rest: age when it came to lie still (< 0: it moves)
    bool gone, hit;
    double hitTime;                 // the first one
    Contact first;
};

struct Flight
{
    const Air* air;
    const Ramps* ramps;
    const Pushes* pushes;           // or null
    const Walls* walls;             // or null
    int how;                        // see Hit
    double bounce, friction, windPart;
    double home;                    // > 0: after a hit they come back to the speed they had, that part of it per frame (weather without gravity)
    Flight() : air(0), ramps(0), pushes(0), walls(0), how(eHitBounce), bounce(0.4), friction(0.3), windPart(1.), home(0.) {}

    // born at 'birth' in p0 with speed v0. turb: its own part of the turbulence
    Body fly(const double* p0, const double* v0, double birth, double time, double life, double turb) const
    {
        Body b;
        b.age = time - birth;
        b.rest = -1.;
        b.gone = b.hit = false;
        b.hitTime = 0.;
        for (int i = 0; i < 3; ++i) { b.p[i] = p0[i]; b.v[i] = b.push[i] = 0.; }
        const double dt = pushes ? 0.5 : 1.;
        const double fall = std::sqrt(v0[0] * v0[0] + v0[1] * v0[1] + v0[2] * v0[2]);
        // what pulls it against a wall it lies on, and where to
        const double pull = std::fabs(air->gravity) + home * fall;
        double down_[3] = { 0., -1., 0. };
        if ( (home > 0.) && (fall > 1e-9) ) { for (int i = 0; i < 3; ++i) { down_[i] = v0[i] / fall; } }
        const bool ramp = ramps->on(eRampSpeed);
        // the way: start + launch speed (known) + wind (known) + d (gravity and forces). Exact without forces
        struct State { double p[3], v[3], from, d[3], dv[3], way; bool back; } z;
        for (int i = 0; i < 3; ++i) { z.p[i] = p0[i]; z.v[i] = v0[i]; z.d[i] = z.dv[i] = 0.; }
        z.from = birth;
        z.way = 0.;
        z.back = false;
        const auto restart = [&](const double* p, const double* v, double t) { for (int i = 0; i < 3; ++i) { z.back = home > 0.; z.p[i] = p[i]; z.v[i] = z.back ? v0[i] : v[i]; z.d[i] = 0.; z.dv[i] = v[i] - z.v[i]; } z.from = t; z.way = 0.; };
        const auto place = [&](const State& q, double t, double* o) { for (int i = 0; i < 3; ++i) { o[i] = q.p[i] + q.v[i] * q.way + (air->wind(t, i) - air->wind(q.from, i)) * windPart + q.d[i]; } };
        // the turbulence begins at zero after every hit, or it would throw them into the wall
        const auto shake = [&](const State& q, double t, double* o, double* pushed) {
            const double a = t - birth, c = t - q.from, m = air->turbulence * turb * ramps->at(eRampTurbulence, a / life, a) * c / (c + 12.);
            if (m == 0.) {
                return;
            }
            const double g = 1. / std::max(1e-6, air->turbulenceSize), x[3] = { o[0] * g, o[1] * g, o[2] * g };
            double w[3];
            swirl(x, t * air->turbulenceSpeed, w);
            for (int i = 0; i < 3; ++i) { o[i] += w[i] * m; if (pushed) { pushed[i] = w[i] * m; } }
        };
        const auto step = [&](State q, double t, double h) {
            const double k = q.back ? home : std::max(0., air->drag), age = t - q.from, m = age + h * 0.5, e = k > 1e-6 ? (1. - std::exp(-k * h)) / k : h, g = k > 1e-6 ? (h - e) / k : 0.5 * h * h;
            // the ramp of the speed is for the speed they leave with: until they hit something
            const bool first = ramp && (q.from == birth);
            double f[3] = { 0., 0., 0. };
            if (pushes) {
                const double now = (first ? ramps->at(eRampSpeed, age / life, age) : 1.) * (q.back ? 1. : std::exp(-k * age));
                double x[3], v[3];
                place(q, t, x);
                for (int i = 0; i < 3; ++i) { v[i] = q.v[i] * now + q.dv[i] + (air->wind(t + 0.5, i) - air->wind(t - 0.5, i)) * windPart; }
                pushes->push(x, v, t, h, f);
            }
            q.way = q.back ? age + h : first ? q.way + h * ramps->at(eRampSpeed, m / life, m) * std::exp(-k * m) : k > 1e-6 ? (1. - std::exp( -k * (age + h) )) / k : age + h;
            for (int i = 0; i < 3; ++i) {
                const double down = i == 1 ? air->gravity : 0.;
                q.d[i] += q.dv[i] * e - down * g + f[i] * 0.5 * h;
                q.dv[i] = q.dv[i] * (1. - k * e) - down * e + f[i];
            }

            return q;
        };
        double a[3];
        place(z, birth, a);
        int hits = 0, busy = 0;
        long long guard = 0;
        bool in = walls && walls->inside(a, birth);
        for (long long i = 0;; ) {
            const double t = z.from + i * dt, next = std::min( time, z.from + (i + 1) * dt );
            const State q = step(z, t, next - t);
            double x[3];
            if (walls) {
                place(q, next, x);
                shake(q, next, x, 0);
                Contact c;
                if (in) {
                    in = walls->inside(x, next);
                } else if ( (next > t) && walls->meets(a, x, t, next, &c) && (++guard < 100000) ) {
                    const double when = t + (next - t) * c.part;
                    if (!b.hit) {
                        b.hit = true;
                        b.hitTime = when;
                        b.first = c;
                    }
                    if (how == eHitVanish) {
                        b.gone = true;

                        return b;
                    }
                    // speed against the wall
                    double w[3], away = 0., p[3], v[3];
                    for (int e = 0; e < 3; ++e) { w[e] = (x[e] - a[e]) / std::max(1e-9, next - t) - c.vel[e]; away += w[e] * c.n[e]; }
                    // a little above it
                    const double lift = 1e-3 + 1e-4 * ( std::fabs(c.at[0]) + std::fabs(c.at[1]) + std::fabs(c.at[2]) );
                    for (int e = 0; e < 3; ++e) { p[e] = c.at[e] + c.n[e] * lift; }
                    // is there something that takes it away again?
                    double f[3] = { 0., 0., 0. };
                    if (pushes) {
                        const double still[3] = { 0., 0., 0. };
                        pushes->push(p, still, when, 1., f);
                    }
                    const bool held = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]) <= pull;
                    const double up = -away * std::max(0., bounce);
                    const bool weak = up < pull * 1.5, flat = c.n[0] * down_[0] + c.n[1] * down_[1] + c.n[2] * down_[2] < -0.6;
                    if ( (how == eHitStick) || ( (how == eHitBounce) && held && ( (weak && flat) || (hits >= 12) ) ) ) {
                        double lost = time;
                        if ( walls->follow(c, when, time, b.p, &lost) ) {
                            double y[3];
                            if ( !walls->follow(c, when, time + 0.25, y, &lost) ) { std::copy(b.p, b.p + 3, y); }
                            for (int e = 0; e < 3; ++e) { b.v[e] = (y[e] - b.p[e]) * 4.; }
                            b.rest = when - birth;

                            return b;
                        }
                        // what it lay on is gone
                        for (int e = 0; e < 3; ++e) { v[e] = 0.; a[e] = b.p[e]; }
                        restart(b.p, v, lost);
                        i = 0;
                        continue;
                    }
                    ++hits;
                    if ( (how == eHitSlide) || weak ) {
                        // along the wall for the rest of the step
                        const double left = next - when, keep = std::pow( 1. - std::max( 0., std::min(1., friction) ), std::max(0., next - t) );
                        double to[3], in = 0.;
                        for (int e = 0; e < 3; ++e) { in += ( x[e] - c.at[e] - c.vel[e] * left ) * c.n[e]; }
                        for (int e = 0; e < 3; ++e) { to[e] = x[e] - c.n[e] * in + c.n[e] * lift; v[e] = (w[e] - away * c.n[e]) * keep + c.vel[e]; }
                        Contact d;
                        if ( (left > 1e-9) && walls->meets(p, to, when, next, &d) ) {
                            // a wall that turns, or a corner: in small steps, and when that does not help it is carried along
                            double lost = next;
                            if ( (++busy <= 8) && (left > 0.02) ) {
                                std::copy(p, p + 3, a);
                                restart(p, v, when);
                                i = 0;
                                continue;
                            }
                            if ( !walls->follow(c, when, next, to, &lost) ) { std::copy(p, p + 3, to); }
                            std::copy(c.vel, c.vel + 3, v);
                        }
                        busy = 0;
                        if (next >= time) {
                            for (int e = 0; e < 3; ++e) { b.p[e] = to[e]; b.v[e] = v[e]; }

                            return b;
                        }
                        std::copy(to, to + 3, a);
                        restart(to, v, next);
                        i = 0;
                        continue;
                    }
                    const double keep = 1. - std::max( 0., std::min(1., friction) );
                    for (int e = 0; e < 3; ++e) { v[e] = (w[e] - away * c.n[e]) * keep + c.n[e] * up + c.vel[e]; a[e] = p[e]; }
                    restart(p, v, when);
                    i = 0;
                    if (when >= time - 1e-6) {
                        for (int e = 0; e < 3; ++e) { b.p[e] = p[e]; b.v[e] = v[e]; }

                        return b;
                    }
                    continue;
                }
                std::copy(x, x + 3, a);
            }
            if (next >= time) {
                const State later = step(z, t, next - t + 0.25);
                double y[3];
                place(q, time, b.p);
                place(later, time + 0.25, y);
                shake(q, time, b.p, b.push);
                shake(later, time + 0.25, y, 0);
                for (int e = 0; e < 3; ++e) { b.v[e] = (y[e] - b.p[e]) * 4.; }

                return b;
            }
            z = q;
            ++i;
        }
    }
};

// small ones that fly off where a particle hits something for the first time
struct Splash
{
    double amount, speed, size, life, gravity;      // amount: how many per hit, size: times the particle
    Splash() : amount(0.), speed(3.), size(0.4), life(10.), gravity(0.5) {}
    double longest() const { return amount > 0. ? std::max(1., life) * 1.4 : 0.; }
};
struct Drop { double p[3], v[3], size, alpha, age, life; int number; };

// the drops of one hit that are seen at 'time'. flat: 2D
inline void
splash(const Splash& s, const Body& b, const Walls* walls, double time, int seed, long long key, bool flat, std::vector<Drop>* out)
{
    const double since = time - b.hitTime;
    if ( !b.hit || (s.amount <= 0.) || (since < 0.) || (since >= s.longest()) ) {
        return;
    }
    Rng c(seed, key, 400000000LL);
    const int n = (int)std::min( 200., std::floor( s.amount + c.next() ) );
    for (int i = 0; i < n; ++i) {
        Rng g(seed, key, 400000001LL + i);
        Drop d;
        d.number = i;
        d.life = std::max(1., s.life) * (0.6 + 0.8 * g.next());
        d.age = since;
        double v[3];
        if (flat) {
            const double a = std::atan2(b.first.n[1], b.first.n[0]) + g.both() * 1.2;
            v[0] = std::cos(a); v[1] = std::sin(a); v[2] = 0.;
        } else {
            scatter(b.first.n, 65., g, v);
        }
        const double q = s.speed * (0.3 + 0.7 * g.next()), r = g.next();
        d.size = s.size * (0.4 + r * r * 1.2);
        if (since >= d.life) {
            continue;
        }
        double over = 0.;
        for (int k = 0; k < 3; ++k) {
            v[k] = v[k] * q + b.first.vel[k];
            const double down = k == 1 ? s.gravity : 0.;
            d.p[k] = b.first.at[k] + v[k] * since - 0.5 * down * since * since;
            d.v[k] = v[k] - down * since;
            over += ( d.p[k] - b.first.at[k] - b.first.vel[k] * since ) * b.first.n[k];
        }
        // back in the wall, or in another one
        if (over < 0.) {
            continue;
        }
        if (walls && (since > 0.)) {
            const double lift = 1e-3 + 1e-4 * ( std::fabs(b.first.at[0]) + std::fabs(b.first.at[1]) + std::fabs(b.first.at[2]) );
            double from[3];
            for (int k = 0; k < 3; ++k) { from[k] = b.first.at[k] + b.first.n[k] * lift; }
            Contact c;
            if ( walls->meets(from, d.p, b.hitTime, time, &c) ) {
                continue;
            }
        }
        d.alpha = ease( (1. - since / d.life) / 0.6 );
        out->push_back(d);
    }
}

// ---------------------------------------------------------------- walls in 2D: a matte and the ground
// distance to the edge of a matte, below 0 inside
struct Distance
{
    int w, h;
    double x0, y0, cell;            // middle of the first cell
    std::vector<float> d;
    // things in the matte that do not touch each other, and which one is the nearest to every cell
    struct Part { double x, y, cells; };
    std::vector<Part> parts;
    std::vector<unsigned char> near_;
    Distance() : w(0), h(0), x0(0.), y0(0.), cell(1.) {}

    // m: matte (w x h)
    void make(const std::vector<float>& m)
    {
        const size_t n = (size_t)w * h;
        findParts(m);
        d.assign(n, 0.f);
        std::vector<float> f[2];
        for (int side = 0; side < 2; ++side) {
            f[side].resize(n);
            for (size_t i = 0; i < n; ++i) { f[side][i] = (m[i] >= 0.5f) == (side == 0) ? 0.f : 1e10f; }
            squares(f[side]);
        }
        for (size_t i = 0; i < n; ++i) {
            const float a = std::min(1e5f, std::sqrt(f[0][i])), b = std::min(1e5f, std::sqrt(f[1][i]));
            d[i] = (a > 0.f ? a - 0.5f : 0.5f - b) * (float)cell;
            // a part of a cell: the edge goes through it
            if ( (m[i] > 0.02f) && (m[i] < 0.98f) && (std::fabs(d[i]) < (float)cell) ) { d[i] = (0.5f - m[i]) * (float)cell; }
        }
        // the steps of the pixels away: the normals come from here
        {
            std::vector<float> s(d);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    float t = 0.f;
                    for (int j = -1; j <= 1; ++j) { for (int i = -1; i <= 1; ++i) { t += s[(size_t)std::max( 0, std::min(h - 1, y + j) ) * w + std::max( 0, std::min(w - 1, x + i) )]; } }
                    d[(size_t)y * w + x] = t / 9.f;
                }
            }
        }
    }

    int partAt(double x, double y) const
    {
        if ( parts.empty() ) {
            return -1;
        }
        const int i = std::max( 0, std::min(w - 1, (int)std::floor( (x - x0) / cell + 0.5 ) ) ), j = std::max( 0, std::min(h - 1, (int)std::floor( (y - y0) / cell + 0.5 ) ) );

        return near_[(size_t)j * w + i];
    }

    double at(double x, double y) const
    {
        if ( d.empty() ) {
            return 1e9;
        }
        const double u = (x - x0) / cell, v = (y - y0) / cell, cu = std::max( 0., std::min(w - 1., u) ), cv = std::max( 0., std::min(h - 1., v) );
        const int i = std::min( std::max(0, w - 2), (int)cu ), j = std::min( std::max(0, h - 2), (int)cv ), i1 = std::min(w - 1, i + 1), j1 = std::min(h - 1, j + 1);
        const double a = cu - i, b = cv - j;
        const double r = ( d[(size_t)j * w + i] * (1. - a) + d[(size_t)j * w + i1] * a ) * (1. - b) + ( d[(size_t)j1 * w + i] * (1. - a) + d[(size_t)j1 * w + i1] * a ) * b;
        // outside of the picture there is nothing
        const double off = std::sqrt( (u - cu) * (u - cu) + (v - cv) * (v - cv) ) * cell;

        return off > 0. ? std::max(0., r) + off : r;
    }

private:
    void findParts(const std::vector<float>& m)
    {
        const size_t n = (size_t)w * h;
        std::vector<int> label(n, -1);
        std::vector<Part> all;
        std::vector<int> todo;
        for (size_t s = 0; s < n; ++s) {
            if ( (m[s] < 0.5f) || (label[s] >= 0) ) {
                continue;
            }
            const int id = (int)all.size();
            Part p = { 0., 0., 0. };
            label[s] = id;
            todo.assign(1, (int)s);
            while ( !todo.empty() ) {
                const int c = todo.back(), x = c % w, y = c / w;
                todo.pop_back();
                p.x += x0 + x * cell;
                p.y += y0 + y * cell;
                p.cells += 1.;
                for (int e = 0; e < 4; ++e) {
                    const int X = x + (e == 0) - (e == 1), Y = y + (e == 2) - (e == 3);
                    if ( (X < 0) || (Y < 0) || (X >= w) || (Y >= h) ) {
                        continue;
                    }
                    const int o = Y * w + X;
                    if ( (label[o] < 0) && (m[o] >= 0.5f) ) { label[o] = id; todo.push_back(o); }
                }
            }
            p.x /= p.cells;
            p.y /= p.cells;
            all.push_back(p);
        }
        // the largest ones
        std::vector<int> order( all.size() ), to(all.size(), -1);
        for (size_t i = 0; i < order.size(); ++i) { order[i] = (int)i; }
        std::sort( order.begin(), order.end(), [&all](int a, int b) { return all[a].cells != all[b].cells ? all[a].cells > all[b].cells : a < b; } );
        parts.clear();
        for (size_t i = 0; (i < order.size()) && (i < 24); ++i) { to[order[i]] = (int)i; parts.push_back(all[order[i]]); }
        near_.assign(n, 0);
        if ( parts.empty() ) {
            return;
        }
        // from their borders outwards
        std::vector<unsigned char> known(n, 0);
        std::vector<int> ring, next;
        for (size_t i = 0; i < n; ++i) {
            if ( (label[i] >= 0) && (to[label[i]] >= 0) ) { known[i] = 1; near_[i] = (unsigned char)to[label[i]]; ring.push_back( (int)i ); }
        }
        while ( !ring.empty() ) {
            next.clear();
            for (size_t k = 0; k < ring.size(); ++k) {
                const int c = ring[k], x = c % w, y = c / w;
                for (int e = 0; e < 4; ++e) {
                    const int X = x + (e == 0) - (e == 1), Y = y + (e == 2) - (e == 3);
                    if ( (X < 0) || (Y < 0) || (X >= w) || (Y >= h) || known[Y * w + X] ) {
                        continue;
                    }
                    known[Y * w + X] = 1;
                    near_[Y * w + X] = near_[c];
                    next.push_back(Y * w + X);
                }
            }
            ring.swap(next);
        }
    }

    // squared distance to the nearest zero, line by line in both directions
    void squares(std::vector<float>& f) const
    {
        const int most = std::max(w, h);
        std::vector<double> g(most), z(most + 1);
        std::vector<int> v(most);
        for (int pass = 0; pass < 2; ++pass) {
            const int n = pass ? h : w, lines = pass ? w : h, st = pass ? w : 1, ln = pass ? 1 : w;
            for (int l = 0; l < lines; ++l) {
                float* p = &f[(size_t)l * ln];
                for (int i = 0; i < n; ++i) { g[i] = p[(size_t)i * st]; }
                int k = 0;
                v[0] = 0; z[0] = -1e20; z[1] = 1e20;
                for (int q = 1; q < n; ++q) {
                    double s = ( (g[q] + (double)q * q) - (g[v[k]] + (double)v[k] * v[k]) ) / (2. * q - 2. * v[k]);
                    while (s <= z[k]) {
                        --k;
                        s = ( (g[q] + (double)q * q) - (g[v[k]] + (double)v[k] * v[k]) ) / (2. * q - 2. * v[k]);
                    }
                    ++k;
                    v[k] = q; z[k] = s; z[k + 1] = 1e20;
                }
                k = 0;
                for (int q = 0; q < n; ++q) {
                    while (z[k + 1] < q) { ++k; }
                    p[(size_t)q * st] = (float)( (double)(q - v[k]) * (q - v[k]) + g[v[k]] );
                }
            }
        }
    }
};
typedef std::shared_ptr<const Distance> DistancePtr;

// how far the parts of a matte have moved, from a to b: where their edges fit best
typedef std::vector<std::array<double, 2> > Ways;
inline Ways
waysOf(const Distance& a, const Distance& b)
{
    const std::array<double, 2> none = { { 0., 0. } };
    Ways all(a.parts.size(), none);
    const double wide = 18. * a.cell;
    std::vector<std::vector<std::array<double, 3> > > edges( a.parts.size() );
    for (int y = 0; y < a.h; ++y) {
        for (int x = 0; x < a.w; ++x) {
            const size_t i = (size_t)y * a.w + x;
            if ( !edges.empty() && (std::fabs(a.d[i]) < 3. * a.cell) ) {
                const std::array<double, 3> p = { { a.x0 + x * a.cell, a.y0 + y * a.cell, a.d[i] } };
                edges[a.near_[i]].push_back(p);
            }
        }
    }
    for (size_t q = 0; q < edges.size(); ++q) {
        const std::vector<std::array<double, 3> >& edge = edges[q];
        const size_t skip = edge.size() / 1200 + 1;
        const auto miss = [&](double x, double y) {
            double s = 0., n = 0.;
            for (size_t i = 0; i < edge.size(); i += skip) {
                const double px = edge[i][0] + x, py = edge[i][1] + y;
                n += 1.;
                // out of the picture: not known
                if ( (px < b.x0) || (py < b.y0) || ( px > b.x0 + (b.w - 1) * b.cell ) || ( py > b.y0 + (b.h - 1) * b.cell ) ) {
                    s += 0.3 * a.cell;
                    continue;
                }
                s += std::min( wide, std::fabs( b.at(px, py) - edge[i][2] ) );
            }

            return n > 0. ? s / n : 0.;
        };
        // from not at all, or from the way to a part of about the same size
        std::array<double, 2> w = none;
        double best = miss(0., 0.);
        for (size_t o = 0; o < b.parts.size(); ++o) {
            const double size = b.parts[o].cells / a.parts[q].cells;
            if ( (size < 0.5) || (size > 2.) ) {
                continue;
            }
            const double x = b.parts[o].x - a.parts[q].x, y = b.parts[o].y - a.parts[q].y, m = miss(x, y);
            if (m < best * 0.98) { best = m; w[0] = x; w[1] = y; }
        }
        int guard = 0;
        for (double go = wide * 0.5; (go > 0.05 * a.cell) && (best > 0.02 * a.cell) && (++guard < 100); ) {
            const double x = w[0], y = w[1], way[4][2] = { { go, 0. }, { -go, 0. }, { 0., go }, { 0., -go } };
            bool better = false;
            for (int i = 0; i < 4; ++i) {
                const double m = miss(x + way[i][0], y + way[i][1]);
                // a straight edge does not say how far along: not at all then
                if (m < best * 0.995) { best = m; w[0] = x + way[i][0]; w[1] = y + way[i][1]; better = true; }
            }
            if (!better) { go *= 0.5; }
        }
        all[q] = w;
    }

    return all;
}

struct FlatWalls
{
    std::vector<DistancePtr> frames;        // at first, first + step, ... straight between them
    double first, step;
    bool ground;
    double height;
    std::vector<Ways> ways;                 // of the parts from every frame to the next one: what lies on them goes along
    Ways moved;  // of the plate since the first frame, every frame from movedFrom. The ground goes along
    double movedFrom;
    FlatWalls() : first(0.), step(1.), ground(false), height(0.), movedFrom(0.) {}

    double at(double x, double y, double t) const
    {
        if ( frames.empty() ) {
            return 1e9;
        }
        const double u = std::max( 0., std::min( frames.size() - 1., (t - first) / step ) );
        const size_t i = std::min( frames.size() - 1, (size_t)u ), j = std::min(frames.size() - 1, i + 1);
        const double k = u - i;
        if ( !(k > 0.) || (frames[i] == frames[j]) ) {
            return frames[i]->at(x, y);
        }
        double o[2];
        way(i, x, y, k, o);
        const double a = frames[i]->at(x - o[0] * k, y - o[1] * k), b = frames[j]->at( x + o[0] * (1. - k), y + o[1] * (1. - k) );

        return a + (b - a) * k;
    }
    // way from frame i to the next one of what is at x, y a part of k later
    void way(size_t i, double x, double y, double k, double* o) const
    {
        o[0] = o[1] = 0.;
        if ( ( i >= ways.size() ) || ways[i].empty() ) {
            return;
        }
        int p = frames[i]->partAt(x, y);
        const int q = frames[i]->partAt(x - ways[i][p][0] * k, y - ways[i][p][1] * k);
        // two that say something else: the one that is there when it is taken back
        if (q != p) { p = frames[i]->at(x - ways[i][p][0] * k, y - ways[i][p][1] * k) < frames[i]->at(x - ways[i][q][0] * k, y - ways[i][q][1] * k) ? p : q; }
        o[0] = ways[i][p][0];
        o[1] = ways[i][p][1];
    }
    // per frame, at a time
    void speed(double x, double y, double t, double* o) const
    {
        const double u = std::max( 0., (t - first) / step );
        way(std::min(ways.size(), (size_t)u), x, y, u - std::floor(u), o);
        o[0] /= step;
        o[1] /= step;
    }
    double grid() const { return frames.empty() ? 1. : std::max(1e-3, frames[0]->cell); }
    void slope(double x, double y, double t, double* n) const
    {
        const double e = grid();
        n[0] = at(x + e, y, t) - at(x - e, y, t);
        n[1] = at(x, y + e, t) - at(x, y - e, t);
        const double l = std::sqrt(n[0] * n[0] + n[1] * n[1]);
        if (l > 1e-9) { n[0] /= l; n[1] /= l; } else { n[0] = 0.; n[1] = 1.; }
    }
    void move(double t, double* o) const { between(moved, t - movedFrom, o); }

private:
    static void between(const Ways& l, double u, double* o)
    {
        o[0] = o[1] = 0.;
        if ( l.empty() ) {
            return;
        }
        u = std::max( 0., std::min(l.size() - 1., u) );
        const size_t i = std::min( l.size() - 1, (size_t)u ), j = std::min(l.size() - 1, i + 1);
        for (int k = 0; k < 2; ++k) { o[k] = l[i][k] + (l[j][k] - l[i][k]) * (u - i); }
    }
};

// the walls as a particle sees them that moves with the plate: its place + part x (move now - 'zero')
struct FlatView
    : public Walls
{
    const FlatWalls& w;
    double part, zero[2];
    FlatView(const FlatWalls& walls, double p, double zx, double zy) : w(walls), part(p) { zero[0] = zx; zero[1] = zy; }

    void shift(double t, double* o) const { w.move(t, o); for (int k = 0; k < 2; ++k) { o[k] = (o[k] - zero[k]) * part; } }

    bool meets(const double* a, const double* b, double t0, double t1, Contact* c) const
    {
        double s0[2], s1[2];
        shift(t0, s0);
        shift(t1, s1);
        const double ax = a[0] + s0[0], ay = a[1] + s0[1], dx = b[0] + s1[0] - ax, dy = b[1] + s1[1] - ay, len = std::sqrt(dx * dx + dy * dy), dt = t1 - t0;
        double best = 2., n[2] = { 0., 1. }, vel[2] = { 0., 0. };
        c->piece = 0;
        if (w.ground) {
            // the ground goes with the plate
            double g0[2], g1[2];
            w.move(t0, g0);
            w.move(t1, g1);
            const double h0 = ay - w.height - g0[1], h1 = ay + dy - w.height - g1[1];
            if ( (h0 >= 0.) && (h1 < 0.) ) {
                best = h0 / (h0 - h1);
                c->piece = -1;
                if (dt > 1e-9) { for (int k = 0; k < 2; ++k) { vel[k] = (g1[k] - g0[k]) / dt; } }
            }
        }
        const auto far_ = [&](double u) { return w.at(ax + dx * u, ay + dy * u, t0 + dt * u); };
        double f = w.frames.empty() ? -1. : far_(0.);
        if (f >= 0.) {
            // as far as the distance allows, at least half a cell
            const double g = w.grid();
            double u = 0., last = 0.;
            for (int guard = 0; (u < std::min(1., best)) && (guard < 4000); ++guard) {
                last = u;
                u = std::min( std::min(1., best), u + std::max(f * 0.9, g * 0.5) / std::max(len, g) );
                f = far_(u);
                if (f < 0.) {
                    break;
                }
            }
            if (f < 0.) {
                for (int i = 0; i < 20; ++i) { const double m = 0.5 * (last + u); if (far_(m) < 0.) { u = m; } else { last = m; } }
                best = last;
                c->piece = 0;
                const double x = ax + dx * best, y = ay + dy * best, t = t0 + dt * best;
                w.slope(x, y, t, n);
                // the edge comes nearer: it moves along the normal
                const double r = w.at(x, y, t + 0.5) - w.at(x, y, t - 0.5);
                double o[2];
                w.speed(x, y, t, o);
                const double along = o[0] * n[0] + o[1] * n[1];
                for (int k = 0; k < 2; ++k) { vel[k] = o[k] - n[k] * (along + r); }
            }
        }
        if (best > 1.) {
            return false;
        }
        c->part = best;
        c->at[0] = a[0] + (b[0] - a[0]) * best;
        c->at[1] = a[1] + (b[1] - a[1]) * best;
        c->at[2] = a[2] + (b[2] - a[2]) * best;
        c->n[0] = n[0]; c->n[1] = n[1]; c->n[2] = 0.;
        for (int k = 0; k < 2; ++k) { c->vel[k] = vel[k] - (dt > 1e-9 ? (s1[k] - s0[k]) / dt : 0.); }
        c->vel[2] = 0.;
        c->side = 1.;

        return true;
    }

    bool follow(const Contact& c, double from, double t, double* p, double* lost) const
    {
        double s[2], x[2];
        shift(from, s);
        x[0] = c.at[0] + s[0];
        x[1] = c.at[1] + s[1];
        const double g = w.grid();
        bool held = true;
        double now = from;
        if (c.piece >= 0) {
            // with the matte, and always to the nearest edge. When that is far away the matte is gone
            for (int i = 1; now < t; ++i) {
                const double last = now;
                double o[2];
                now = std::min(t, from + i * 0.5);
                w.speed(x[0], x[1], last, o);
                for (int k = 0; k < 2; ++k) { x[k] += o[k] * (now - last); }
                const double d = w.at(x[0], x[1], now);
                if (std::fabs(d) > 25. * g) {
                    held = false;
                    now = from + i * 0.5;
                    break;
                }
                if (std::fabs(d) > 0.02 * g) {
                    double n[2];
                    w.slope(x[0], x[1], now, n);
                    x[0] -= n[0] * d;
                    x[1] -= n[1] * d;
                }
            }
        } else {
            double o[2], q[2];
            w.move(from, o);
            w.move(t, q);
            for (int k = 0; k < 2; ++k) { x[k] += q[k] - o[k]; }
            now = t;
        }
        if (!held && (now >= t)) {
            held = true;
            now = t;
        }
        shift(now, s);
        p[0] = x[0] - s[0];
        p[1] = x[1] - s[1];
        p[2] = c.at[2];
        *lost = now;

        return held;
    }

    bool inside(const double* p, double t) const
    {
        double s[2];
        shift(t, s);

        return !w.frames.empty() && (w.at(p[0] + s[0], p[1] + s[1], t) < 0.);
    }
};

// ---------------------------------------------------------------- drawing in 2D
struct Dot
{
    float x, y, r;          // pixels
    float mx, my;           // the way while the shutter is open, centred on x, y
    float rgb[3], alpha, glow, roll, depth;
    float sx, sy;           // width and height, below 0 = flipped
    int variant, sprite;    // sprite: place in the list, or -1 = soft dot
    int tint, info;         // place in the lists, or -1
    Dot() : x(0.f), y(0.f), r(1.f), mx(0.f), my(0.f), alpha(1.f), glow(0.f), roll(0.f), depth(0.f), sx(1.f), sy(1.f), variant(0), sprite(-1), tint(-1), info(-1) { rgb[0] = rgb[1] = rgb[2] = 1.f; }
};

struct Drawing
{
    std::vector<Dot> dots;                          // far first
    std::vector<SpritePtr> sprites;
    std::vector<std::array<float, 9> > tints;
    std::vector<Info> infos;
    float pivot[2];                                 // of the pictures, -1..1: this point sits on the particle
    Drawing() { pivot[0] = pivot[1] = 0.f; }
};

// adds the dots, in their order, to rgba (premultiplied, w x h, its first pixel is at x0, y0; or null).
// seen: for the passes, or null
inline void
drawDots(const Drawing& g, float* rgba, int w, int h, int x0, int y0, const ParallelFor& pf, InfoImage* seen = 0)
{
    // bands of rows, each with the dots that touch it
    const int B = 32, bands = (h + B - 1) / B;
    const std::vector<Dot>& dots = g.dots;
    std::vector<std::vector<int> > in(bands);
    const float off = 1.f + std::max( std::fabs(g.pivot[0]), std::fabs(g.pivot[1]) );
    if (seen) { seen->clear(w, h); }
    const auto reach = [&](const Dot& d) { const float r = d.sprite < 0 ? d.r : d.r * std::max( std::fabs(d.sx), std::fabs(d.sy) ) * off; return (r < 1.f ? 1.f : r) * 1.5f + 1.5f; };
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
                const Sprite* const sprite = d.sprite >= 0 ? g.sprites[d.sprite].get() : 0;
                const float* const tone = d.tint >= 0 ? g.tints[d.tint].data() : 0;
                const float flat = std::sqrt( std::fabs(d.sx * d.sy) ), radius = d.r * flat;    // the same area
                if ( !(radius > 0.f) ) {
                    continue;
                }
                const float len = std::sqrt(d.mx * d.mx + d.my * d.my), size = reach(d), cover = 1.f - d.glow;
                const float rx = size + 0.5f * std::fabs(d.mx), ry = size + 0.5f * std::fabs(d.my);
                const int xa = std::max( 0, (int)std::floor(d.x - rx - x0) ), xb = std::min( w - 1, (int)std::ceil(d.x + rx - x0) );
                const int y1 = std::max( ya, (int)std::floor(d.y - ry - y0) ), y2 = std::min( yb - 1, (int)std::ceil(d.y + ry - y0) );
                const auto put = [&](int x, int y, float* o, float* c, float a) {
                    // c: colour times alpha
                    const float k = 1.f - a * cover;
                    if (rgba) {
                        if (tone) { through(tone, c); }
                        for (int e = 0; e < 3; ++e) { o[e] = o[e] * k + c[e]; }
                        o[3] = o[3] * k + a * cover;
                    }
                    if ( seen && (d.info >= 0) && (a > 0.004f) ) {
                        InfoPixel& p = seen->get(x, y);
                        p.under(k);
                        p.add(g.infos[d.info], a);
                        p.nearer(g.infos[d.info], a);
                    }
                };
                if ( !sprite || (radius < 1.5f) ) {
                    // soft dot along its way: exact. Dots smaller than a pixel lose strength instead of growing
                    const float s2 = 0.25f * radius * radius, g2 = s2 + 0.16f, s = std::sqrt(g2), ux = len > 0.f ? d.mx / len : 1.f, uy = len > 0.f ? d.my / len : 0.f;
                    const float full = d.alpha * s2 / g2, i2 = 0.5f / g2, e1 = 1.f / (s * 1.41421356f);
                    const float white[4] = { 1.f, 1.f, 1.f, 1.f }, *mean = sprite ? &sprite->mean[(d.variant % sprite->variants) * 4] : white;
                    const float along = len > 0.05f ? s * 1.2533141f / len : 0.f;   // sqrt(pi / 2)
                    for (int y = y1; y <= y2; ++y) {
                        float* o = rgba ? rgba + ( (size_t)y * w + xa ) * 4 : 0;
                        const float dy = y + y0 + 0.5f - d.y;
                        for (int x = xa; x <= xb; ++x, o += rgba ? 4 : 0) {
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
                            float c[3] = { d.rgb[0] * a * mean[0], d.rgb[1] * a * mean[1], d.rgb[2] * a * mean[2] };
                            put( x, y, o, c, std::min(1.f, a * mean[3]) );
                        }
                    }
                    continue;
                }
                const int level = sprite->levelFor(radius), steps = len < 0.5f ? 1 : std::max( 2, std::min( 32, (int)std::ceil( len / std::max(0.75f, 0.3f * radius) ) ) );
                const float ix = 1.f / (d.r * d.sx), iy = 1.f / (d.r * d.sy), cs = std::cos(d.roll), sn = std::sin(d.roll);
                for (int y = y1; y <= y2; ++y) {
                    float* o = rgba ? rgba + ( (size_t)y * w + xa ) * 4 : 0;
                    for (int x = xa; x <= xb; ++x, o += rgba ? 4 : 0) {
                        float sum[4] = { 0.f, 0.f, 0.f, 0.f }, v[4];
                        for (int k = 0; k < steps; ++k) {
                            const float t = (k + 0.5f) / steps - 0.5f, dx = x + x0 + 0.5f - d.x - t * d.mx, dy = y + y0 + 0.5f - d.y - t * d.my;
                            if ( sprite->get(level, d.variant, (dx * cs + dy * sn) * ix + g.pivot[0], (dy * cs - dx * sn) * iy + g.pivot[1], v) ) {
                                for (int e = 0; e < 4; ++e) { sum[e] += v[e]; }
                            }
                        }
                        const float a = std::min(1.f, sum[3] * d.alpha / steps);
                        if ( (a < 0.0005f) && (sum[0] + sum[1] + sum[2] <= 0.f) ) {
                            continue;
                        }
                        const float f = d.alpha / steps;
                        float c[3] = { sum[0] * d.rgb[0] * f, sum[1] * d.rgb[1] * f, sum[2] * d.rgb[2] * f };
                        put(x, y, o, c, a);
                    }
                }
            }
            if (seen) {
                for (int y = ya; y < yb; ++y) { for (InfoPixel& p : seen->rows[y]) { p.finish(); } }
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

// what the ramps over the life of a preset look like (empty = flat). Particles that are always there have none
inline Points
presetRamp(const Preset& p, int ramp)
{
    Points r;
    if (p.from == 0) {
        return r;
    }
    if (ramp == eRampOpacity) {
        if (p.fadeIn > 0.) { r.push_back( std::make_pair(0., 0.) ); }
        r.push_back( std::make_pair(p.fadeIn, 1.) );
        if (1. - p.fadeOut > p.fadeIn) { r.push_back( std::make_pair(1. - p.fadeOut, 1.) ); }
        r.push_back( std::make_pair(1., 0.) );
    } else if ( (ramp == eRampSize) && (p.sizeEnd != 1.) ) {
        r.push_back( std::make_pair(0., 1.) );
        r.push_back( std::make_pair(1., p.sizeEnd) );
    }

    return r;
}
} // namespace APFXParticles

#endif // APFX_PARTICLES_H
