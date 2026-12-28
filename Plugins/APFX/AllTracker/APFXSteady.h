/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Makes a dense track steady. Maths only, all frames together:
//  1. every frame is pulled back to the reference frame with the track as it is,
//  2. small patches are compared with the reference frame and with frames 1, 2, 4, 8 and 16 further,
//  3. one solve over all frames finds the movement that fits all of them best. What is straight stays
//     straight, the stretch changes evenly over time, and where nothing is seen it stays near the start.
// Three rounds. Or, for flat things, one wall and one camera.
// All places here: pixel centres are whole numbers, y up, from the first pixel of the plate.

#ifndef APFX_STEADY_H
#define APFX_STEADY_H

#include <atomic>
#include <thread>

#include "APFXTrackMesh.h"

namespace APFXTrack {

#ifndef APFX_BORDER
#define APFX_BORDER 8.
#endif
const double kBorder = APFX_BORDER;   // pixels of HD

struct Fix
{
    double x, y;                                // on the reference frame
    std::vector<int> frame;                     // 0 = first of the range
    std::vector<Vec> place;                     // where it is there
};

struct SteadyJob
{
    int w = 0, h = 0, frames = 0, ref = 0;
    std::function<bool (int, float*)> grey;     // 0 .. 255, any thread
    std::function<bool (int, float*)> ignore;   // 0 .. 1, any thread, may be empty
    std::vector<float> area;                    // w * h, 0 .. 1
    // the start: movement and trust at a smaller size, y up, in pixels of that size
    int fw = 0, fh = 0;
    std::function<void (int, float*, float*)> start;
    bool flat = false;
    double steady = 0.5;
    int rounds = 3;                             // at full size, after three at a third of it
    std::vector<Fix> fixes;
    ParallelFor pf;
    std::function<bool (double, const char*)> progress;     // false: stop
    std::string error;
    // tests: nodes that are measured and not used
    std::vector<uint8_t> leftOut;
    std::function<void (int)> report;
};

class Steady
{
public:
    explicit Steady(SteadyJob& j, bool third = false) : J(j), N(j.frames), R(j.ref), _small(third) {}

    bool run(Mesh* out)
    {
        if ( !grid() || !(_small ? fromStart() : fromSmall()) ) {
            return false;
        }
        for (_round = 0; _round < J.rounds; ++_round) {
            const bool wide = _round < 2;
            if ( !pullBack() || !compare(wide ? 14 : 9, wide ? 8 : 6) ) {
                return false;
            }
            if (J.report) { J.report(_round); }
            if ( !(J.flat ? solveFlat() : solveBends()) ) {
                return false;
            }
        }
        if (J.report) {
            if ( !pullBack() || !compare(9, 6) ) { return false; }
            J.report(J.rounds);
        }
        write(out);

        return true;
    }

    // of one comparison: shift, how sure, and how sure in x, xy, y
    struct Match { float x, y, w, xx, xy, yy; };
    enum { kPairs = 5 };
    static int pairStep(int k) { static const int d[kPairs + 1] = { 1, 2, 4, 8, 16, 0 }; return d[k]; }
    // k = kPairs: with the reference frame
    const Match& match(int k, int f, int n) const { return _m[k][(size_t)f * NP + n]; }
    int nodes() const { return NP; }
    int columns() const { return nx; }
    const std::vector<uint8_t>& measured() const { return _meas; }
    const std::vector<uint8_t>& active() const { return _act; }
    const std::vector<float>& moves() const { return D; }
    double step() const { return G; }
    Vec node(int n) const { const Vec v = { X0 + (n % nx) * G, Y0 + (n / nx) * G }; return v; }

    const double* lens() const { return _lens; }

private:
    SteadyJob& J;
    const int N, R;
    const bool _small;                                  // the first pass, at a third of the size
    int nx = 0, ny = 0, NP = 0, _round = 0;
    double G = 40., X0 = 0., Y0 = 0., _unit = 1.;
    int bx = 0, by = 0, bw = 0, bh = 0, _half = 42;     // box that is pulled back
    std::vector<float> _keep;                           // of the box: 1 on the area, soft to 0 a bit outside
    std::vector<float> _in;                             // of the nodes: how far inside
    std::vector<uint8_t> _act, _meas;
    std::vector<float> D, D0, _la;                      // N * NP * 2
    std::vector<int8_t> S1, S2;                         // pulled back: full and half size
    std::vector<uint8_t> _bad;
    std::vector<Match> _m[kPairs + 1];
    std::vector<double> _H;                             // flat: 9 for every frame, reference -> frame
    std::vector<float> _wx, _wy;                        // node weights of columns and rows
    std::vector<int> _ix, _iy;

    bool say(double part, const char* what)
    {
        // the small pass is quick
        const double k = ( _round + part ) / (J.rounds + (J.report ? 1. : 0.)), all = _small ? k : 0.12 + 0.88 * k;

        return !J.progress || J.progress(all, what);
    }

    bool each(int n, double a, double b, const char* what, const std::function<void (int)>& fn)
    {
        // in bunches: the bar moves and stop works
        const int threads = std::max( 1, (int)std::thread::hardware_concurrency() ), bunch = threads * 4;
        for (int s = 0; s < n; s += bunch) {
            const int e = std::min(n, s + bunch);
            std::atomic<int> next(s);
            J.pf([&](int p, int q) {
                (void)p; (void)q;
                for (int k = next++; k < e; k = next++) { fn(k); }
            }, threads);
            if ( !say(a + (b - a) * e / n, what) ) {
                return false;
            }
        }

        return true;
    }

    // ---- where to look
    bool grid()
    {
        int x1 = J.w, y1 = J.h, x2 = -1, y2 = -1;
        double count = 0.;
        for (int y = 0; y < J.h; ++y) {
            for (int x = 0; x < J.w; ++x) {
                if (J.area[(size_t)y * J.w + x] > 0.5f) { x1 = std::min(x1, x); x2 = std::max(x2, x); y1 = std::min(y1, y); y2 = std::max(y2, y); ++count; }
            }
        }
        if (count < 400.) {
            J.error = "The area is empty or too small on the reference frame.";

            return false;
        }
        _unit = _small ? 1. : std::max(0.5, std::max(J.w, J.h) / 1920.);
        G = std::max( 14., std::min( 48. * _unit, std::sqrt(count / 500.) ) );
        _half = (int)std::max( 18., std::min(42. * _unit, G * 1.08) );
        // the grid goes one cell further than the area
        nx = (int)std::ceil( (x2 - x1) / G ) + 3; ny = (int)std::ceil( (y2 - y1) / G ) + 3;
        X0 = 0.5 * (x1 + x2) - 0.5 * (nx - 1) * G; Y0 = 0.5 * (y1 + y2) - 0.5 * (ny - 1) * G;
        NP = nx * ny;
        const int pad = (int)std::ceil(0.5 * G);
        bx = std::max(0, x1 - pad); by = std::max(0, y1 - pad); bw = std::min(J.w, x2 + pad + 1) - bx; bh = std::min(J.h, y2 + pad + 1) - by;
        if ( (bw < 40) || (bh < 40) ) {
            J.error = "The area is too small: at least 40 pixels are needed.";

            return false;
        }
        // distance to the border of the area, inside and outside, in the box of the grid
        const int gx = (int)std::floor(X0) - 2, gy = (int)std::floor(Y0) - 2, gw = (int)( (nx - 1) * G ) + 6, gh = (int)( (ny - 1) * G ) + 6;
        std::vector<float> in( (size_t)gw * gh ), ot( (size_t)gw * gh );
        for (int y = 0; y < gh; ++y) {
            for (int x = 0; x < gw; ++x) {
                const int px = x + gx, py = y + gy;
                const bool a = px >= 0 && py >= 0 && px < J.w && py < J.h && J.area[(size_t)py * J.w + px] > 0.5f;
                in[(size_t)y * gw + x] = a ? 1e6f : 0.f; ot[(size_t)y * gw + x] = a ? 0.f : 1e6f;
            }
        }
        chamfer(in, gw, gh); chamfer(ot, gw, gh);
        _in.resize(NP); _act.resize(NP); _meas.resize(NP);
        int seen = 0;
        for (int n = 0; n < NP; ++n) {
            const Vec p = node(n);
            const size_t at = (size_t)( (int)(p.y + 0.5) - gy ) * gw + (int)(p.x + 0.5) - gx;
            _in[n] = in[at] > 0.f ? in[at] : -ot[at];
            _act[n] = _in[n] > -0.75f * G; _meas[n] = _in[n] > 0.35f * G;
            seen += _meas[n];
        }
        if (seen < 4) {
            // a thin area: what there is
            for (int n = 0; n < NP; ++n) { _meas[n] = _in[n] > 0.f; seen += _meas[n]; }
        }
        if (seen < 4) {
            J.error = "The area is too thin to follow.";

            return false;
        }
        // what lies next to the area moves on its own: only its very border is looked at
        _keep.resize( (size_t)bw * bh );
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) { _keep[(size_t)y * bw + x] = (float)std::max( 0., std::min( 1., 2. - ot[(size_t)(y + by - gy) * gw + x + bx - gx] / kBorder / _unit ) ); }
        }
        weightsOf(bx, bw, X0, nx, &_wx, &_ix);
        weightsOf(by, bh, Y0, ny, &_wy, &_iy);
        const double bytes = (double)bw * bh * N * 1.25;
        if (bytes > 24e9) {
            J.error = "Too many pixels: choose a smaller area, fewer frames or half resolution.";

            return false;
        }
        try {
            S1.resize( (size_t)bw * bh * N ); S2.resize( (size_t)(bw / 2) * (bh / 2) * N );
        } catch (const std::bad_alloc&) {
            J.error = "Not enough memory: choose a smaller area, fewer frames or half resolution.";

            return false;
        }

        return true;
    }

    static void chamfer(std::vector<float>& d, int w, int h)
    {
        const float a = 1.f, b = 1.41421f;
        const auto at = [&](int x, int y) { return (x < 0 || y < 0 || x >= w || y >= h) ? 1e6f : d[(size_t)y * w + x]; };
        for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) { float& v = d[(size_t)y * w + x]; v = std::min( v, std::min( std::min(at(x - 1, y) + a, at(x, y - 1) + a), std::min(at(x - 1, y - 1) + b, at(x + 1, y - 1) + b) ) ); } }
        for (int y = h - 1; y >= 0; --y) { for (int x = w - 1; x >= 0; --x) { float& v = d[(size_t)y * w + x]; v = std::min( v, std::min( std::min(at(x + 1, y) + a, at(x, y + 1) + a), std::min(at(x + 1, y + 1) + b, at(x - 1, y + 1) + b) ) ); } }
    }

    void weightsOf(int first, int count, double origin, int n, std::vector<float>* w, std::vector<int>* i) const
    {
        w->resize( (size_t)count * 4 ); i->resize(count);
        for (int k = 0; k < count; ++k) {
            const double u = (first + k - origin) / G;
            const int c = std::max( 0, std::min( n - 2, (int)std::floor(u) ) );
            double q[4];
            catmull(u - c, q);
            for (int e = 0; e < 4; ++e) { (*w)[(size_t)k * 4 + e] = (float)q[e]; }
            (*i)[k] = c;
        }
    }

    // ---- first at a third of the size: larger steps, softer things
    bool fromSmall()
    {
        SteadyJob q = J;
        const int k = 3, w = J.w, h = J.h;
        q.w = w / k; q.h = h / k;
        if ( (bw < 40 * k) || (bh < 40 * k) || (q.w < 60) || (q.h < 60) ) {
            return fromStart();
        }
        const auto less = [k, w, h](const std::vector<float>& a, float* o) {
            const int W = w / k, H = h / k;
            for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { float s = 0.f; for (int b = 0; b < k; ++b) { const float* r = &a[(size_t)(y * k + b) * w + x * k]; for (int i = 0; i < k; ++i) { s += r[i]; } } o[(size_t)y * W + x] = s / (k * k); } }
        };
        SteadyJob& j = J;
        q.grey = [&j, less](int f, float* o) { std::vector<float> a( (size_t)j.w * j.h ); if ( !j.grey( f, a.data() ) ) { return false; } less(a, o); return true; };
        if (J.ignore) { q.ignore = [&j, less](int f, float* o) { std::vector<float> a( (size_t)j.w * j.h ); if ( !j.ignore( f, a.data() ) ) { return false; } less(a, o); return true; }; }
        q.area.resize( (size_t)q.w * q.h );
        less( J.area, q.area.data() );
        const double off = (k - 1) / 2.;
        for (size_t i = 0; i < q.fixes.size(); ++i) { Fix& x = q.fixes[i]; x.x = (x.x - off) / k; x.y = (x.y - off) / k; for (size_t n = 0; n < x.place.size(); ++n) { x.place[n].x = (x.place[n].x - off) / k; x.place[n].y = (x.place[n].y - off) / k; } }
        q.report = std::function<void (int)>(); q.leftOut.clear();
        q.rounds = 3;
        q.progress = [&j](double v, const char* what) { return !j.progress || j.progress(v * 0.12, what); };
        Steady s(q, true);
        Mesh m;
        if ( !s.run(&m) ) {
            J.error = q.error;

            return q.error.empty() ? false : fromStart();
        }
        D.assign( (size_t)N * NP * 2, 0.f );
        if (J.flat) {
            _pose = s._pose; std::copy(s._lens, s._lens + kAll, _lens);
            _H.assign( (size_t)N * 9, 0. );
            for (int f = 0; f < N; ++f) { flatOf(&_pose[f * kOwn], _lens, &_H[f * 9]); }
            fromFlat();
            D0 = D;

            return true;
        }
        for (int f = 0; f < N; ++f) {
            const std::vector<double> mv( m.move.begin() + (size_t)f * m.nodes() * 2, m.move.begin() + (size_t)(f + 1) * m.nodes() * 2 );
            for (int n = 0; n < NP; ++n) { const Vec p = node(n), d = m.moveOf(mv, (p.x + 0.5) / k, (p.y + 0.5) / k); float* o = &D[( (size_t)f * NP + n ) * 2]; o[0] = (float)(d.x * k); o[1] = (float)(d.y * k); }
        }
        beyond(D);
        D0 = D;
        _la.assign( (size_t)N * NP, 0.004f );
        moveFixes();

        return true;
    }

    // ---- the start
    bool fromStart()
    {
        D.assign( (size_t)N * NP * 2, 0.f );
        std::vector<float> trust( (size_t)N * NP, 0.f );
        const double sx = (double)J.w / J.fw, sy = (double)J.h / J.fh;
        std::mutex m;
        J.error.clear();
        if ( !each(N, 0., 0.02, "reading the track", [&](int f) {
            std::vector<float> fl( (size_t)J.fw * J.fh * 2 ), cf( (size_t)J.fw * J.fh );
            {
                std::lock_guard<std::mutex> l(m);
                J.start( f, fl.data(), cf.data() );
            }
            for (int n = 0; n < NP; ++n) {
                const Vec p = node(n);
                const double u = (p.x + 0.5) / sx - 0.5, v = (p.y + 0.5) / sy - 0.5;
                const int i = (int)std::floor(u), j = (int)std::floor(v);
                double s[3] = { 0., 0., 0. }, all = 0.;
                // a small soft average
                for (int b = -2; b <= 3; ++b) {
                    for (int a = -2; a <= 3; ++a) {
                        const int x = std::max( 0, std::min(J.fw - 1, i + a) ), y = std::max( 0, std::min(J.fh - 1, j + b) );
                        const double dx = i + a - u, dy = j + b - v, w = std::exp( -(dx * dx + dy * dy) / (2. * 0.6 * 0.6) );
                        const size_t at = (size_t)y * J.fw + x;
                        s[0] += w * fl[at * 2]; s[1] += w * fl[at * 2 + 1]; s[2] += w * cf[at]; all += w;
                    }
                }
                float* d = &D[( (size_t)f * NP + n ) * 2];
                d[0] = (float)(s[0] / all * sx); d[1] = (float)(s[1] / all * sy);
                trust[(size_t)f * NP + n] = (float)(s[2] / all);
            }
        }) ) {
            return false;
        }
        for (int n = 0; n < NP * 2; ++n) { D[(size_t)R * NP * 2 + n] = 0.f; }
        if (J.flat) {
            startFlat(trust);

            return true;
        }
        beyond(D);
        // the movement is evened out where the start was not sure of it
        D0 = D;
        _la.assign( (size_t)N * NP, 0.f );
        for (size_t i = 0; i < trust.size(); ++i) { _la[i] = 0.0005f + 0.3f * trust[i] * trust[i]; }
        for (int k = 0; k <= kPairs; ++k) { _m[k].clear(); }
        std::vector<float> u;
        solve(&u, 0.);
        for (size_t i = 0; i < D.size(); ++i) { D[i] += u[i]; }
        beyond(D);
        D0 = D;
        std::fill(_la.begin(), _la.end(), 0.004f);
        moveFixes();

        return true;
    }

    // places outside of the area follow what is inside, straight on
    void beyond(std::vector<float>& d) const
    {
        std::vector<int> in;
        for (int n = 0; n < NP; ++n) { if (_in[n] > 0.1f * G) { in.push_back(n); } }
        if (in.size() < 3) {
            return;
        }
        for (int n = 0; n < NP; ++n) {
            if (_in[n] > 0.1f * G) {
                continue;
            }
            const Vec p = node(n);
            std::vector<std::pair<double, int> > q;
            for (size_t k = 0; k < in.size(); ++k) { const Vec o = node(in[k]); q.push_back( std::make_pair( (o.x - p.x) * (o.x - p.x) + (o.y - p.y) * (o.y - p.y), in[k] ) ); }
            const size_t c = std::min( (size_t)9, q.size() );
            std::partial_sort( q.begin(), q.begin() + c, q.end() );
            // a plane through the nearest; not further than a cell and a half along its slope
            const Vec a = node(q[0].second);
            double ex = (p.x - a.x) / G, ey = (p.y - a.y) / G;
            const double away = std::sqrt(ex * ex + ey * ey), k = away > 1.5 ? 1.5 / away : 1.;
            ex *= k; ey *= k;
            double A[9] = { 0. };
            for (size_t i = 0; i < c; ++i) {
                const Vec o = node(q[i].second);
                const double r[3] = { 1., (o.x - a.x) / G, (o.y - a.y) / G };
                for (int s = 0; s < 3; ++s) { for (int t = 0; t < 3; ++t) { A[s * 3 + t] += r[s] * r[t]; } }
            }
            A[4] += 0.3; A[8] += 0.3;
            double I[9];
            if ( !invert3(A, I) ) {
                continue;
            }
            const double g[3] = { I[0] + I[1] * ex + I[2] * ey, I[3] + I[4] * ex + I[5] * ey, I[6] + I[7] * ex + I[8] * ey };
            std::vector<double> w(c);
            for (size_t i = 0; i < c; ++i) { const Vec o = node(q[i].second); w[i] = g[0] + g[1] * (o.x - a.x) / G + g[2] * (o.y - a.y) / G; }
            for (int f = 0; f < N; ++f) {
                double s[2] = { 0., 0. };
                for (size_t i = 0; i < c; ++i) { const float* v = &d[( (size_t)f * NP + q[i].second ) * 2]; s[0] += w[i] * v[0]; s[1] += w[i] * v[1]; }
                float* v = &d[( (size_t)f * NP + n ) * 2];
                v[0] = (float)s[0]; v[1] = (float)s[1];
            }
        }
    }

    // as the frames are pulled back
    Vec moveIn(const std::vector<float>& E, int f, const Vec& p) const
    {
        const double u = (p.x - X0) / G, v = (p.y - Y0) / G;
        const int i = std::max( 0, std::min( nx - 2, (int)std::floor(u) ) ), j = std::max( 0, std::min( ny - 2, (int)std::floor(v) ) );
        double a[4], b[4];
        catmull(u - i, a); catmull(v - j, b);
        const float* d = &E[(size_t)f * NP * 2];
        const auto get = [&](int x, int y, int k) {
            const auto row = [&](int y2) { const auto one = [&](int x2) { return (double)d[( (size_t)y2 * nx + x2 ) * 2 + k]; }; return x < 0 ? 2. * one(0) - one(1) : x >= nx ? 2. * one(nx - 1) - one(nx - 2) : one(x); };

            return y < 0 ? 2. * row(0) - row(1) : y >= ny ? 2. * row(ny - 1) - row(ny - 2) : row(y);
        };
        Vec r = { 0., 0. };
        for (int q = 0; q < 4; ++q) { for (int p2 = 0; p2 < 4; ++p2) { const double w = a[p2] * b[q]; r.x += w * get(i + p2 - 1, j + q - 1, 0); r.y += w * get(i + p2 - 1, j + q - 1, 1); } }

        return r;
    }

    Vec moveOf(int f, double x, double y) const
    {
        const double u = std::max( 0., std::min(nx - 1., (x - X0) / G) ), v = std::max( 0., std::min(ny - 1., (y - Y0) / G) );
        const int i = std::min(nx - 2, (int)u), j = std::min(ny - 2, (int)v);
        Vec r = { 0., 0. };
        for (int b = 0; b < 2; ++b) { for (int a = 0; a < 2; ++a) { const double w = (a ? u - i : 1. - u + i) * (b ? v - j : 1. - v + j); const float* d = &D[( (size_t)f * NP + (size_t)(j + b) * nx + i + a ) * 2]; r.x += w * d[0]; r.y += w * d[1]; } }

        return r;
    }

    // points put right by hand: the start goes there and is held there
    void moveFixes()
    {
        for (size_t q = 0; q < J.fixes.size(); ++q) {
            const Fix& x = J.fixes[q];
            const size_t c = x.frame.size();
            if (c == 0) {
                continue;
            }
            std::vector<Vec> off(c);
            for (size_t k = 0; k < c; ++k) { const Vec d = moveOf(x.frame[k], x.x, x.y); off[k].x = x.place[k].x - x.x - d.x; off[k].y = x.place[k].y - x.y - d.y; }
            const double fade = 12., wide = 2.5 * G;
            for (int f = 0; f < N; ++f) {
                if (f == R) {
                    continue;
                }
                Vec o = { 0., 0. };
                if (f <= x.frame[0]) {
                    const double k = std::max(0., 1. - (x.frame[0] - f) / fade);
                    o.x = off[0].x * k; o.y = off[0].y * k;
                } else if (f >= x.frame[c - 1]) {
                    const double k = std::max(0., 1. - (f - x.frame[c - 1]) / fade);
                    o.x = off[c - 1].x * k; o.y = off[c - 1].y * k;
                } else {
                    size_t i = 0;
                    while (f > x.frame[i + 1]) { ++i; }
                    // long gaps: only near the frames that were put right
                    const double a = f - x.frame[i], b = x.frame[i + 1] - f, t = a / (a + b);
                    const double ka = a + b > 2. * fade ? std::max(0., 1. - a / fade) : 1. - t, kb = a + b > 2. * fade ? std::max(0., 1. - b / fade) : t;
                    o.x = off[i].x * ka + off[i + 1].x * kb; o.y = off[i].y * ka + off[i + 1].y * kb;
                }
                const bool here = std::find(x.frame.begin(), x.frame.end(), f) != x.frame.end();
                for (int n = 0; n < NP; ++n) {
                    const Vec p = node(n);
                    const double r = (p.x - x.x) * (p.x - x.x) + (p.y - x.y) * (p.y - x.y), k = std::exp( -r / (2. * wide * wide) );
                    float* d = &D[( (size_t)f * NP + n ) * 2];
                    d[0] += (float)(o.x * k); d[1] += (float)(o.y * k);
                    if ( here && (r < 1.6 * 1.6 * G * G) ) { _la[(size_t)f * NP + n] = 25.f; }
                }
            }
        }
        D0 = D;
    }

    // ---- 1. all frames as the reference frame sees them
    static void boxes(std::vector<float>& v, std::vector<float>& t, int w, int h, double sigma)
    {
        // three running means: as good as a bell
        const int r = std::max( 1, (int)std::floor( ( std::sqrt(4. * sigma * sigma + 1.) - 1. ) / 2. + 0.5 ) );
        for (int k = 0; k < 3; ++k) {
            const float g = 1.f / (2 * r + 1);
            for (int y = 0; y < h; ++y) {
                const float* a = &v[(size_t)y * w];
                float* o = &t[(size_t)y * w];
                double s = 0.;
                for (int i = -r; i <= r; ++i) { s += a[std::max( 0, std::min(w - 1, i) )]; }
                for (int x = 0; x < w; ++x) { o[x] = (float)s * g; s += a[std::min(w - 1, x + r + 1)] - a[std::max(0, x - r)]; }
            }
            std::vector<float> s(w, 0.f);
            for (int i = -r; i <= r; ++i) { const float* a = &t[(size_t)std::max( 0, std::min(h - 1, i) ) * w]; for (int x = 0; x < w; ++x) { s[x] += a[x]; } }
            for (int y = 0; y < h; ++y) {
                float* o = &v[(size_t)y * w];
                const float *a = &t[(size_t)std::min(h - 1, y + r + 1) * w], *b = &t[(size_t)std::max(0, y - r) * w];
                for (int x = 0; x < w; ++x) { o[x] = s[x] * g; s[x] += a[x] - b[x]; }
            }
        }
    }

    static void soft1(std::vector<float>& v, std::vector<float>& t, int w, int h)
    {
        static const float k[4] = { 0.3991f, 0.2420f, 0.0540f, 0.0044f };
        for (int y = 0; y < h; ++y) {
            const float* a = &v[(size_t)y * w];
            float* o = &t[(size_t)y * w];
            for (int x = 0; x < w; ++x) {
                float s = a[x] * k[0];
                for (int i = 1; i < 4; ++i) { s += k[i] * (a[std::max(0, x - i)] + a[std::min(w - 1, x + i)]); }
                o[x] = s;
            }
        }
        for (int y = 0; y < h; ++y) {
            float* o = &v[(size_t)y * w];
            const float* a = &t[(size_t)y * w];
            for (int x = 0; x < w; ++x) { o[x] = a[x] * k[0]; }
            for (int i = 1; i < 4; ++i) { const float *p = &t[(size_t)std::max(0, y - i) * w], *q = &t[(size_t)std::min(h - 1, y + i) * w]; for (int x = 0; x < w; ++x) { o[x] += k[i] * (p[x] + q[x]); } }
        }
    }

    bool pullBack()
    {
        _bad.assign( (size_t)N * NP, 0 );
        std::atomic<bool> ok(true);
        const bool go = each(N, 0.02, 0.35, "lining up the frames", [&](int f) {
            std::vector<float> g( (size_t)J.w * J.h ), ig, s( (size_t)bw * bh ), a, t( (size_t)bw * bh );
            if ( !J.grey( f, g.data() ) ) {
                ok = false;

                return;
            }
            if (J.ignore) {
                ig.resize( (size_t)J.w * J.h );
                if ( !J.ignore( f, ig.data() ) ) { ig.clear(); }
            }
            std::vector<uint8_t> off( (size_t)bw * bh, 0 );
            std::vector<float> row(nx * 2);
            const int w = J.w, h = J.h;
            for (int y = 0; y < bh; ++y) {
                // the movement along this row
                rowOf(f, y, row);
                for (int x = 0; x < bw; ++x) {
                    double px = bx + x, py = by + y;
                    {
                        const float* q = &_wx[(size_t)x * 4];
                        const int i = _ix[x];
                        float dx = 0.f, dy = 0.f;
                        for (int e = 0; e < 4; ++e) { const int c = i + e - 1; dx += q[e] * at(row, c, 0); dy += q[e] * at(row, c, 1); }
                        px += dx; py += dy;
                    }
                    const size_t o = (size_t)y * bw + x;
                    if ( !(px >= 4.) || !(py >= 4.) || (px > w - 5) || (py > h - 5) ) {
                        off[o] = 1;
                        px = std::max( 0., std::min(w - 1., px) ); py = std::max( 0., std::min(h - 1., py) );
                        s[o] = g[(size_t)(int)py * w + (int)px];
                        continue;
                    }
                    const int i = (int)px, j = (int)py;
                    const float fx = (float)(px - i), fy = (float)(py - j);
                    float cx[4], cy[4];
                    cubic(fx, cx); cubic(fy, cy);
                    float v = 0.f;
                    for (int b = 0; b < 4; ++b) { const float* r = &g[(size_t)(j + b - 1) * w + i - 1]; v += cy[b] * (r[0] * cx[0] + r[1] * cx[1] + r[2] * cx[2] + r[3] * cx[3]); }
                    s[o] = v;
                    if ( !ig.empty() && (ig[(size_t)(j + (fy > 0.5f)) * w + i + (fx > 0.5f)] > 0.4f) ) { off[o] = 1; }
                }
            }
            // only the texture, equally strong everywhere
            a = s;
            soft1(s, t, bw, bh); boxes(a, t, bw, bh, 6.);
            for (size_t i = 0; i < s.size(); ++i) { s[i] -= a[i]; a[i] = s[i] * s[i]; }
            boxes(a, t, bw, bh, 18.);
            for (size_t i = 0; i < s.size(); ++i) { s[i] *= _keep[i] / ( std::sqrt( std::max(0.f, a[i]) ) + 1.2f ); }
            int8_t* o = &S1[(size_t)f * bw * bh];
            for (size_t i = 0; i < s.size(); ++i) { o[i] = (int8_t)std::max( -127.f, std::min(127.f, s[i] * 32.f) ); }
            const int hw = bw / 2, hh = bh / 2;
            int8_t* p = &S2[(size_t)f * hw * hh];
            for (int y = 0; y < hh; ++y) { for (int x = 0; x < hw; ++x) { const float* q = &s[(size_t)y * 2 * bw + x * 2]; p[(size_t)y * hw + x] = (int8_t)std::max( -127.f, std::min(127.f, (q[0] + q[1] + q[bw] + q[bw + 1]) * 11.f) ); } }
            // patches that are partly not there
            for (int n = 0; n < NP; ++n) {
                if (!_meas[n]) {
                    continue;
                }
                const Vec c = node(n);
                const int r = _half * 2 / 3, x1 = std::max(0, (int)c.x - bx - r), x2 = std::min(bw, (int)c.x - bx + r), y1 = std::max(0, (int)c.y - by - r), y2 = std::min(bh, (int)c.y - by + r);
                int k = 0, all = 0;
                for (int y = y1; y < y2; y += 3) { for (int x = x1; x < x2; x += 3) { k += off[(size_t)y * bw + x]; ++all; } }
                _bad[(size_t)f * NP + n] = all == 0 || k * 8 > all;
            }
        });
        if (!ok) { J.error = "A frame could not be read back."; }

        return go && ok;
    }

    static void cubic(float t, float* w)
    {
        // a bit sharper than the smooth one, as the tests were done
        const float A = -0.75f;
        w[0] = ( ( A * (t + 1.f) - 5.f * A ) * (t + 1.f) + 8.f * A ) * (t + 1.f) - 4.f * A;
        w[1] = ( (A + 2.f) * t - (A + 3.f) ) * t * t + 1.f;
        w[2] = ( (A + 2.f) * (1.f - t) - (A + 3.f) ) * (1.f - t) * (1.f - t) + 1.f;
        w[3] = 1.f - w[0] - w[1] - w[2];
    }

    float at(const std::vector<float>& r, int c, int k) const
    {
        return c < 0 ? 2.f * r[k] - r[2 + k] : c >= nx ? 2.f * r[(nx - 1) * 2 + k] - r[(nx - 2) * 2 + k] : r[c * 2 + k];
    }

    void rowOf(int f, int y, std::vector<float>& row) const
    {
        const float* q = &_wy[(size_t)y * 4];
        const float* d = &D[(size_t)f * NP * 2];
        const int j = _iy[y];
        for (int i = 0; i < nx * 2; ++i) {
            float s = 0.f;
            for (int e = 0; e < 4; ++e) {
                const int r = j + e - 1;
                const float v = r < 0 ? 2.f * d[i] - d[nx * 2 + i] : r >= ny ? 2.f * d[(size_t)(ny - 1) * nx * 2 + i] - d[(size_t)(ny - 2) * nx * 2 + i] : d[(size_t)r * nx * 2 + i];
                s += q[e] * v;
            }
            row[i] = s;
        }
    }

    // ---- 2. small patches compared
    static int dot(const int16_t* a, const int16_t* b, int n)
    {
        int s = 0;
        for (int i = 0; i < n; ++i) { s += (int)a[i] * b[i]; }

        return s;
    }

    struct Scores
    {
        std::vector<int16_t> a, b;
        std::vector<int64_t> s1, s2;
        std::vector<float> r;
        int side = 0;

        float operator()(int x, int y) const { return r[(size_t)y * side + x]; }

        // how alike: patch [x1, x2) of A and the same of B, shifted around (ox, oy) by up to s. false: outside
        bool make(const int8_t* A, const int8_t* B, int w, int h, int x1, int y1, int x2, int y2, int ox, int oy, int s)
        {
            const int pw = x2 - x1, ph = y2 - y1, bx1 = x1 + ox - s, by1 = y1 + oy - s, qw = pw + 2 * s, qh = ph + 2 * s;
            if ( (x1 < 0) || (y1 < 0) || (x2 > w) || (y2 > h) || (bx1 < 0) || (by1 < 0) || (bx1 + qw > w) || (by1 + qh > h) || (pw < 8) || (ph < 8) ) {
                return false;
            }
            side = 2 * s + 1;
            a.resize( (size_t)pw * ph ); b.resize( (size_t)qw * qh ); s1.assign( (size_t)(qw + 1) * (qh + 1), 0 ); s2.assign( (size_t)(qw + 1) * (qh + 1), 0 ); r.resize( (size_t)side * side );
            int64_t sa = 0, saa = 0;
            for (int y = 0; y < ph; ++y) { const int8_t* p = A + (size_t)(y1 + y) * w + x1; for (int x = 0; x < pw; ++x) { a[(size_t)y * pw + x] = p[x]; sa += p[x]; saa += (int)p[x] * p[x]; } }
            for (int y = 0; y < qh; ++y) {
                const int8_t* p = B + (size_t)(by1 + y) * w + bx1;
                int64_t l1 = 0, l2 = 0;
                for (int x = 0; x < qw; ++x) {
                    b[(size_t)y * qw + x] = p[x]; l1 += p[x]; l2 += (int)p[x] * p[x];
                    s1[(size_t)(y + 1) * (qw + 1) + x + 1] = s1[(size_t)y * (qw + 1) + x + 1] + l1; s2[(size_t)(y + 1) * (qw + 1) + x + 1] = s2[(size_t)y * (qw + 1) + x + 1] + l2;
                }
            }
            const double n = (double)pw * ph, va = saa - (double)sa * sa / n;
            for (int dy = 0; dy < side; ++dy) {
                for (int dx = 0; dx < side; ++dx) {
                    int64_t c = 0;
                    for (int y = 0; y < ph; ++y) { c += dot(&a[(size_t)y * pw], &b[(size_t)(y + dy) * qw + dx], pw); }
                    const auto sum = [&](const std::vector<int64_t>& q) { return q[(size_t)(dy + ph) * (qw + 1) + dx + pw] - q[(size_t)dy * (qw + 1) + dx + pw] - q[(size_t)(dy + ph) * (qw + 1) + dx] + q[(size_t)dy * (qw + 1) + dx]; };
                    const double sb = (double)sum(s1), vb = (double)sum(s2) - sb * sb / n, d = va * vb;
                    r[(size_t)dy * side + dx] = d > 1. ? (float)( (c - sa * sb / n) / std::sqrt(d) ) : 0.f;
                }
            }

            return true;
        }

        void best(int* x, int* y) const
        {
            const int k = (int)( std::max_element( r.begin(), r.end() ) - r.begin() );
            *x = k % side; *y = k / side;
        }
    };

    bool one(int i, int j, int n, int s, Scores& c, Match* o) const
    {
        const Vec p = node(n);
        const int x = (int)std::floor(p.x + 0.5) - bx, y = (int)std::floor(p.y + 0.5) - by, h = _half, hw = bw / 2, hh = bh / 2, sh = s / 2;
        // half size first
        const int x1 = std::max(x / 2 - h / 2, sh), x2 = std::min(x / 2 + h / 2, hw - sh), y1 = std::max(y / 2 - h / 2, sh), y2 = std::min(y / 2 + h / 2, hh - sh);
        if ( ( (x2 - x1) * (y2 - y1) * 5 < h * h ) || (std::min(x2 - x1, y2 - y1) * 3 < h) ) {
            return false;
        }
        const size_t half = (size_t)hw * hh, full = (size_t)bw * bh;
        if ( !c.make(&S2[i * half], &S2[j * half], hw, hh, x1, y1, x2, y2, 0, 0, sh) ) {
            return false;
        }
        int px, py;
        c.best(&px, &py);
        const float m = c(px, py);
        float second = 0.f;
        if (!J.flat) {
            if ( (px == 0) || (py == 0) || (px == 2 * sh) || (py == 2 * sh) || (m < 0.25f) ) {
                return false;
            }
            second = -1.f;
            for (int b = 0; b <= 2 * sh; ++b) { for (int a = 0; a <= 2 * sh; ++a) { if ( (a - px) * (a - px) + (b - py) * (b - py) > 9 ) { second = std::max( second, c(a, b) ); } } }
        } else if (m < 0.5f) {
            return false;
        }
        // then full size around it
        int ox = (px - sh) * 2, oy = (py - sh) * 2;
        const int r = 2;
        for (int t = 0; ; ++t) {
            const int e = std::max( std::abs(ox), std::abs(oy) ) + r;
            const int u1 = std::max(x - h, e), u2 = std::min(x + h, bw - e), v1 = std::max(y - h, e), v2 = std::min(y + h, bh - e);
            if ( !c.make(&S1[i * full], &S1[j * full], bw, bh, u1, v1, u2, v2, ox, oy, r) ) {
                return false;
            }
            c.best(&px, &py);
            if ( (px > 0) && (py > 0) && (px < 2 * r) && (py < 2 * r) ) {
                break;
            }
            if (t == 2) {
                if (!J.flat) {
                    return false;
                }
                px = std::max( 1, std::min(2 * r - 1, px) ); py = std::max( 1, std::min(2 * r - 1, py) );
                break;
            }
            ox += px - r; oy += py - r;
            if (std::max( std::abs(ox), std::abs(oy) ) > s + 4) {
                return false;
            }
        }
        const double M = c(px, py), dx = (c(px + 1, py) - c(px - 1, py)) / 2., dy = (c(px, py + 1) - c(px, py - 1)) / 2.;
        double xx = c(px + 1, py) - 2. * M + c(px - 1, py), yy = c(px, py + 1) - 2. * M + c(px, py - 1), xy = (c(px + 1, py + 1) - c(px + 1, py - 1) - c(px - 1, py + 1) + c(px - 1, py - 1)) / 4.;
        if (J.flat) { xx = std::min(xx, -1e-4) - 1e-4; yy = std::min(yy, -1e-4) - 1e-4; }
        const double det = xx * yy - xy * xy;
        if ( !(det > 1e-9) || (xx >= 0.) ) {
            return false;
        }
        const double ux = std::max( -1., std::min(1., -(yy * dx - xy * dy) / det) ), uy = std::max( -1., std::min(1., -(xx * dy - xy * dx) / det) );
        double w;
        const double mean = std::max(1e-6, -(xx + yy) / 2.);
        double a = -xx / mean, b = -xy / mean, d = -yy / mean;
        if (J.flat) {
            // along a line nothing is known: only what is across it counts
            w = std::max( 0., std::min(1., (M - 0.55) / 0.4) );
            const double g = std::sqrt( (a - d) * (a - d) / 4. + b * b ), l1 = (a + d) / 2. + g, l2 = (a + d) / 2. - g;
            if (l2 < 0.15 * l1) {
                double ex = b, ey = l1 - a;
                if (std::fabs(b) < 1e-9) { ex = a >= d ? 1. : 0.; ey = a >= d ? 0. : 1.; }
                const double q = std::sqrt(ex * ex + ey * ey);
                ex /= q; ey /= q;
                a = l1 * ex * ex; b = l1 * ex * ey; d = l1 * ey * ey;
            }
        } else {
            w = std::max( 0., std::min(1., (M - 0.3) / 0.4) ) * std::max( 0., std::min(1., (m - second - 0.03) / 0.12) );
        }
        if (w <= 0.05) {
            return false;
        }
        o->x = (float)(ox + px - r + ux); o->y = (float)(oy + py - r + uy); o->w = (float)w;
        o->xx = (float)a; o->xy = (float)b; o->yy = (float)d;

        return true;
    }

    bool compare(int sa, int sp)
    {
        sa = (int)(sa * _unit + 0.5); sp = (int)(sp * _unit + 0.5);
        const Match none = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
        for (int k = 0; k <= kPairs; ++k) { _m[k].assign( (size_t)N * NP, none ); }

        return each(N, 0.35, 0.8, "comparing", [&](int f) {
            Scores c;
            for (int n = 0; n < NP; ++n) {
                if (!_meas[n] || _bad[(size_t)f * NP + n]) {
                    continue;
                }
                const size_t at = (size_t)f * NP + n;
                if ( (f != R) && !_bad[(size_t)R * NP + n] ) { one(R, f, n, sa, c, &_m[kPairs][at]); }
                for (int k = 0; k < kPairs; ++k) {
                    const int g = f + pairStep(k);
                    if ( (g < N) && !_bad[(size_t)g * NP + n] ) { one(f, g, n, sp, c, &_m[k][at]); }
                }
            }
        });
    }

    // ---- 3. one solve
    // weights of the matches for the step: far ones count less
    struct Row { float xx, xy, yy, x, y; };
    std::vector<Row> _w[kPairs + 1];

    void weigh(const std::vector<float>& u, double c)
    {
        for (int k = 0; k <= kPairs; ++k) {
            const Row none = { 0.f, 0.f, 0.f, 0.f, 0.f };
            if ( _m[k].empty() ) { _w[k].clear(); continue; }
            _w[k].assign( (size_t)N * NP, none );
            const int d = pairStep(k);
            J.pf([&](int a, int b) {
                for (int f = a; f < b; ++f) {
                    for (int n = 0; n < NP; ++n) {
                        const size_t at = (size_t)f * NP + n;
                        const Match& m = _m[k][at];
                        if ( (m.w <= 0.f) || ( !J.leftOut.empty() && J.leftOut[n] ) ) {
                            continue;
                        }
                        const float *p = &u[at * 2], *q = k == kPairs ? NULL : &u[( (size_t)(f + d) * NP + n ) * 2];
                        const double rx = (q ? q[0] - p[0] : p[0]) - m.x, ry = (q ? q[1] - p[1] : p[1]) - m.y;
                        // flat: only across the lines
                        const double rr = J.flat ? m.xx * rx * rx + 2. * m.xy * rx * ry + m.yy * ry * ry : rx * rx + ry * ry;
                        const double e = 1. + rr / (c * c), w = m.w * (k == kPairs ? 4.0 : 1.) / (e * e);
                        Row& o = _w[k][at];
                        o.xx = (float)(w * m.xx); o.xy = (float)(w * m.xy); o.yy = (float)(w * m.yy); o.x = m.x; o.y = m.y;
                    }
                }
            }, N);
        }
    }

    // shape terms of one frame: out += a * straight + b * even (both of v)
    void shape(const float* v, float* out, float a, float b) const
    {
        for (int y = 0; y < ny; ++y) {
            for (int x = 0; x < nx; ++x) {
                const int n = y * nx + x;
                if (!_act[n]) {
                    continue;
                }
                for (int e = 0; e < 2; ++e) {
                    const int s = e ? nx : 1;
                    if ( (e ? y + 1 >= ny : x + 1 >= nx) || !_act[n + s] ) {
                        continue;
                    }
                    if (b != 0.f) { for (int c = 0; c < 2; ++c) { const float g = b * (v[(n + s) * 2 + c] - v[n * 2 + c]); out[(n + s) * 2 + c] += g; out[n * 2 + c] -= g; } }
                    if ( (e ? y + 2 >= ny : x + 2 >= nx) || !_act[n + 2 * s] ) {
                        continue;
                    }
                    if (a != 0.f) { for (int c = 0; c < 2; ++c) { const float g = a * (v[n * 2 + c] - 2.f * v[(n + s) * 2 + c] + v[(n + 2 * s) * 2 + c]); out[n * 2 + c] += g; out[(n + s) * 2 + c] -= 2.f * g; out[(n + 2 * s) * 2 + c] += g; } }
                }
            }
        }
    }

    double timeWeight(int f, int o) const
    {
        // of "changes evenly": the second difference over time, squared
        double s = 0.;
        for (int t = std::max(0, f - 2); t <= std::min(N - 3, f); ++t) {
            const int g = f + o - t;
            if ( (g >= 0) && (g <= 2) ) { s += ( (f - t) == 1 ? -2. : 1. ) * (g == 1 ? -2. : 1.); }
        }

        return s;
    }

    std::vector<double> _tw;    // N * 5
    double _ls = 0.02, _lt = 0.08, _l1 = 0.03;

    // regular part: v -> out. since: movement away from the start counts too
    void regular(const std::vector<float>& v, const std::vector<float>* since, std::vector<float>* out, std::vector<float>* g) const
    {
        const size_t F = (size_t)NP * 2;
        g->assign(v.size(), 0.f);
        J.pf([&](int a, int b) { for (int f = a; f < b; ++f) { shape(&v[f * F], &(*g)[f * F], 0.f, 1.f); } }, N);
        J.pf([&](int a, int b) {
            for (int f = a; f < b; ++f) {
                float* o = &(*out)[f * F];
                std::fill(o, o + F, 0.f);
                shape(&v[f * F], o, (float)_ls, 0.f);
                for (int t = -2; t <= 2; ++t) {
                    const float w = (float)(_lt * _tw[f * 5 + t + 2]);
                    if ( (f + t < 0) || (f + t >= N) || (w == 0.f) ) {
                        continue;
                    }
                    const float* q = &(*g)[(f + t) * F];
                    for (size_t i = 0; i < F; ++i) { o[i] += w * q[i]; }
                }
                const float* q = since ? &(*since)[f * F] : &v[f * F];
                shape(q, o, 0.f, (float)_l1);
                const float* l = &_la[(size_t)f * NP];
                for (int n = 0; n < NP; ++n) { if (_act[n]) { o[n * 2] += l[n] * q[n * 2]; o[n * 2 + 1] += l[n] * q[n * 2 + 1]; } }
            }
        }, N);
    }

    void matches(const std::vector<float>& u, std::vector<float>* out) const
    {
        J.pf([&](int a, int b) {
            for (int f = a; f < b; ++f) {
                float* o = &(*out)[(size_t)f * NP * 2];
                const float* p = &u[(size_t)f * NP * 2];
                if ( !_w[kPairs].empty() ) { for (int n = 0; n < NP; ++n) { const Row& w = _w[kPairs][(size_t)f * NP + n]; o[n * 2] += w.xx * p[n * 2] + w.xy * p[n * 2 + 1]; o[n * 2 + 1] += w.xy * p[n * 2] + w.yy * p[n * 2 + 1]; } }
                for (int k = 0; k < kPairs; ++k) {
                    for (int s = 0; s < 2 && !_w[k].empty(); ++s) {
                        const int g = s ? f - pairStep(k) : f + pairStep(k);
                        if ( (g < 0) || (g >= N) ) {
                            continue;
                        }
                        const Row* w = &_w[k][(size_t)(s ? g : f) * NP];
                        const float* q = &u[(size_t)g * NP * 2];
                        for (int n = 0; n < NP; ++n) { const float x = p[n * 2] - q[n * 2], y = p[n * 2 + 1] - q[n * 2 + 1]; o[n * 2] += w[n].xx * x + w[n].xy * y; o[n * 2 + 1] += w[n].xy * x + w[n].yy * y; }
                    }
                }
            }
        }, N);
    }

    void hold(std::vector<float>& v) const
    {
        // the reference frame does not move
        std::fill(v.begin() + (size_t)R * NP * 2, v.begin() + (size_t)(R + 1) * NP * 2, 0.f);
    }

    double dots(const std::vector<float>& a, const std::vector<float>& b) const
    {
        std::vector<double> s(N, 0.);
        const size_t F = (size_t)NP * 2;
        J.pf([&](int p, int q) { for (int f = p; f < q; ++f) { double t = 0.; const float *x = &a[f * F], *y = &b[f * F]; for (size_t i = 0; i < F; ++i) { t += (double)x[i] * y[i]; } s[f] = t; } }, N);
        double t = 0.;
        for (int f = 0; f < N; ++f) { t += s[f]; }

        return t;
    }

    // the correction of all nodes on all frames
    bool solve(std::vector<float>* out, double from)
    {
        const size_t T = (size_t)N * NP * 2;
        _tw.resize( (size_t)N * 5 );
        for (int f = 0; f < N; ++f) { for (int o = -2; o <= 2; ++o) { _tw[f * 5 + o + 2] = timeWeight(f, o); } }
        const bool start = _m[0].empty();
        _lt = 0.08 * std::pow(8., J.steady * 2. - 1.); _l1 = start ? 0. : 0.03; _ls = 0.02;
        std::vector<float>& u = *out;
        u.assign(T, 0.f);
        std::vector<float> away(T), base(T), rhs(T), r(T), z(T), p(T), A(T), g;
        for (size_t i = 0; i < T; ++i) { away[i] = D[i] - D0[i]; }
        regular(D, &away, &base, &g);
        // how much of the shape terms falls on a node itself
        std::vector<float> ds(NP, 0.f), de(NP, 0.f);
        for (int y = 0; y < ny; ++y) {
            for (int x = 0; x < nx; ++x) {
                const int n = y * nx + x;
                for (int e = 0; e < 2; ++e) {
                    const int s = e ? nx : 1;
                    if ( !_act[n] || (e ? y + 1 >= ny : x + 1 >= nx) || !_act[n + s] ) { continue; }
                    de[n] += 1.f; de[n + s] += 1.f;
                    if ( (e ? y + 2 >= ny : x + 2 >= nx) || !_act[n + 2 * s] ) { continue; }
                    ds[n] += 1.f; ds[n + s] += 4.f; ds[n + 2 * s] += 1.f;
                }
            }
        }
        const int its = start ? 1 : 6;
        for (int it = 0; it < its; ++it) {
            weigh(u, it < 2 ? 2.5 : 1.2);
            // right side and the block of every node
            std::vector<float> P( (size_t)N * NP * 3 );
            J.pf([&](int a, int b) {
                for (int f = a; f < b; ++f) {
                    for (int n = 0; n < NP; ++n) {
                        const size_t at = (size_t)f * NP + n;
                        double bx_ = -base[at * 2], by_ = -base[at * 2 + 1], xx = _ls * ds[n] + ( _l1 + _lt * _tw[f * 5 + 2] ) * de[n] + _la[at] + 1e-6, xy = 0., yy = xx;
                        const auto add = [&](const Row& w, double s) { bx_ += s * (w.xx * w.x + w.xy * w.y); by_ += s * (w.xy * w.x + w.yy * w.y); xx += w.xx; xy += w.xy; yy += w.yy; };
                        for (int k = 0; k <= kPairs && !_w[k].empty(); ++k) {
                            const int d = pairStep(k);
                            if (k == kPairs) { add(_w[k][at], 1.); continue; }
                            if (f + d < N) { add(_w[k][at], -1.); }
                            if (f - d >= 0) { add(_w[k][at - (size_t)d * NP], 1.); }
                        }
                        rhs[at * 2] = _act[n] ? (float)bx_ : 0.f; rhs[at * 2 + 1] = _act[n] ? (float)by_ : 0.f;
                        const double q = 1. / (xx * yy - xy * xy);
                        P[at * 3] = (float)(yy * q); P[at * 3 + 1] = (float)(-xy * q); P[at * 3 + 2] = (float)(xx * q);
                    }
                }
            }, N);
            hold(rhs);
            const auto apply = [&](const std::vector<float>& v, std::vector<float>* o) { regular(v, NULL, o, &g); matches(v, o); hold(*o); };
            const auto pre = [&]() { J.pf([&](int a, int b) { for (size_t i = (size_t)a * NP; i < (size_t)b * NP; ++i) { z[i * 2] = P[i * 3] * r[i * 2] + P[i * 3 + 1] * r[i * 2 + 1]; z[i * 2 + 1] = P[i * 3 + 1] * r[i * 2] + P[i * 3 + 2] * r[i * 2 + 1]; } }, N); };
            apply(u, &A);
            for (size_t i = 0; i < T; ++i) { r[i] = rhs[i] - A[i]; }
            pre();
            p = z;
            double rz = dots(r, z);
            const double stop = 1e-8 * std::max( dots(rhs, rhs), 1e-12 );
            for (int k = 0; k < 400; ++k) {
                apply(p, &A);
                const double pa = dots(p, A);
                if ( !(pa > 0.) ) { break; }
                const float al = (float)(rz / pa);
                for (size_t i = 0; i < T; ++i) { u[i] += al * p[i]; r[i] -= al * A[i]; }
                if (dots(r, r) < stop) { break; }
                pre();
                const double rn = dots(r, z);
                const float be = (float)(rn / rz);
                rz = rn;
                for (size_t i = 0; i < T; ++i) { p[i] = z[i] + be * p[i]; }
                if ( (k % 40 == 39) && !say(from + (1. - from) * (it + k / 400.) / its, "solving all frames together") ) { return false; }
            }
        }

        return true;
    }

    bool solveBends()
    {
        std::vector<float> u;
        if ( !solve(&u, 0.8) ) {
            return false;
        }
        // the correction is seen from the reference frame: turned and stretched as the surface is there
        const float most = (float)(14. * _unit);
        J.pf([&](int a, int b) {
            std::vector<double> X(NP * 2), Y(NP * 2);
            static const double k[4] = { 0.3991, 0.2420, 0.0540, 0.0044 };
            for (int f = a; f < b; ++f) {
                float *d = &D[(size_t)f * NP * 2], *v = &u[(size_t)f * NP * 2];
                // the surface, a bit softer
                for (int n = 0; n < NP; ++n) { X[n * 2] = d[n * 2]; X[n * 2 + 1] = d[n * 2 + 1]; }
                for (int e = 0; e < 2; ++e) {
                    for (int n = 0; n < NP; ++n) {
                        const int c = e ? n / nx : n % nx, s = e ? nx : 1, m = e ? ny : nx;
                        for (int q = 0; q < 2; ++q) { double t = k[0] * X[n * 2 + q]; for (int i = 1; i < 4; ++i) { t += k[i] * ( X[(n + s * (std::max(0, c - i) - c)) * 2 + q] + X[(n + s * (std::min(m - 1, c + i) - c)) * 2 + q] ); } Y[n * 2 + q] = t; }
                    }
                    X.swap(Y);
                }
                for (int n = 0; n < NP; ++n) {
                    if (!_act[n]) {
                        continue;
                    }
                    double j[2][2];
                    for (int e = 0; e < 2; ++e) {
                        const int c = e ? n / nx : n % nx, s = e ? nx : 1, m = e ? ny : nx, p = std::min(m - 1, c + 1), q = std::max(0, c - 1);
                        for (int i = 0; i < 2; ++i) { j[i][e] = ( X[(n + s * (p - c)) * 2 + i] - X[(n + s * (q - c)) * 2 + i] ) / ( (p - q) * G ) + (i == e ? 1. : 0.); }
                    }
                    const float ux = std::max( -most, std::min(most, v[n * 2]) ), uy = std::max( -most, std::min(most, v[n * 2 + 1]) );
                    d[n * 2] += (float)(j[0][0] * ux + j[0][1] * uy); d[n * 2 + 1] += (float)(j[1][0] * ux + j[1][1] * uy);
                }
            }
        }, N);
        // far outside nothing was solved
        std::vector<float> e = D;
        beyond(e);
        for (int f = 0; f < N; ++f) { for (int n = 0; n < NP; ++n) { if (!_act[n]) { const size_t at = ( (size_t)f * NP + n ) * 2; D[at] = e[at]; D[at + 1] = e[at + 1]; } } }

        return true;
    }

    // ---- flat: one wall seen by one camera that turns and moves
    // of every frame: turn (3), move (3), zoom; of the clip: the lens, how the wall is turned to the reference frame,
    // and how long the camera takes to read a picture from top to bottom (part of a frame)
    enum { kOwn = 7, kAll = 4 };
    std::vector<double> _pose;      // N * kOwn
    double _lens[kAll] = { 0., 0., 0., 0. };
    std::vector<float> _v;          // how fast the places move, for the read out

    void flatOf(const double* q, const double* g, double* H) const
    {
        const double w = J.w, cx = 0.5 * (J.w - 1), cy = 0.5 * (J.h - 1), l = 1.2 * w * std::exp(g[0]), l2 = l * std::exp(q[6]);
        const double t = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]), s = t > 1e-9 ? std::sin(t) / t : 1., c = t > 1e-9 ? (1. - std::cos(t)) / (t * t) : 0.5, C = std::cos(t);
        const double A[9] = { C + c * q[0] * q[0], c * q[0] * q[1] - s * q[2], c * q[0] * q[2] + s * q[1], c * q[0] * q[1] + s * q[2], C + c * q[1] * q[1], c * q[1] * q[2] - s * q[0],
                              c * q[0] * q[2] - s * q[1], c * q[1] * q[2] + s * q[0], C + c * q[2] * q[2] };
        double M[9], x[9];
        for (int i = 0; i < 3; ++i) { M[i * 3] = A[i * 3] + q[3 + i] * g[1]; M[i * 3 + 1] = A[i * 3 + 1] + q[3 + i] * g[2]; M[i * 3 + 2] = A[i * 3 + 2] + q[3 + i]; }
        const double Ki[9] = { 1. / l, 0., -cx / l, 0., 1. / l, -cy / l, 0., 0., 1. }, K[9] = { l2, 0., cx, 0., l2, cy, 0., 0., 1. };
        times(M, Ki, x); times(K, x, H);
        for (int i = 0; i < 9; ++i) { H[i] /= H[8]; }
    }

    double line(double y) const { return std::max( -1., std::min(1., y / J.h - 0.5) ); }

    void speeds()
    {
        _v.assign( (size_t)N * NP * 2, 0.f );
        J.pf([&](int a, int b) {
            for (int f = a; f < b; ++f) {
                const int i = std::max(0, f - 1), j = std::min(N - 1, f + 1);
                for (int n = 0; n < NP && j > i; ++n) { const Vec p = node(n), u = through(&_H[i * 9], p), v = through(&_H[j * 9], p); float* o = &_v[( (size_t)f * NP + n ) * 2]; o[0] = (float)( (v.x - u.x) / (j - i) ); o[1] = (float)( (v.y - u.y) / (j - i) ); }
            }
        }, N);
    }

    // how the place of a point on the frame changes with every number: 2 * (kOwn + kAll)
    void slopes(const double* q, const std::vector<Vec>& p, std::vector<double>* o) const
    {
        const int K = kOwn + kAll;
        o->resize(p.size() * 2 * K);
        for (int k = 0; k < K; ++k) {
            if (k == kOwn + 3) { for (size_t i = 0; i < p.size(); ++i) { (*o)[i * 2 * K + k] = (*o)[i * 2 * K + K + k] = 0.; } continue; }
            double a[kOwn], g[kAll], H1[9], H2[9];
            const double h = 1e-5;
            for (int s = 0; s < 2; ++s) {
                std::copy(q, q + kOwn, a); std::copy(_lens, _lens + kAll, g);
                (k < kOwn ? a[k] : g[k - kOwn]) += s ? h : -h;
                flatOf(a, g, s ? H2 : H1);
            }
            for (size_t i = 0; i < p.size(); ++i) { const Vec u = through(H1, p[i]), v = through(H2, p[i]); (*o)[i * 2 * K + k] = (v.x - u.x) / (2. * h); (*o)[i * 2 * K + K + k] = (v.y - u.y) / (2. * h); }
        }
    }

    void startFlat(const std::vector<float>& trust)
    {
        const int K = kOwn + kAll;
        _H.assign( (size_t)N * 9, 0. );
        _pose.assign( (size_t)N * kOwn, 0. );
        for (int i = 0; i < kAll; ++i) { _lens[i] = 0.; }
        std::vector<int> in;
        std::vector<Vec> p;
        for (int n = 0; n < NP; ++n) { if (_in[n] > 0.1f * G) { in.push_back(n); p.push_back( node(n) ); } }
        flatOf(&_pose[R * kOwn], _lens, &_H[R * 9]);
        // from frame to frame, away from the reference frame
        for (int s = 0; s < 2; ++s) {
            for (int f = R + (s ? -1 : 1); f >= 0 && f < N; f += s ? -1 : 1) {
                double* q = &_pose[f * kOwn];
                std::copy(&_pose[(f + (s ? 1 : -1)) * kOwn], &_pose[(f + (s ? 1 : -1)) * kOwn] + kOwn, q);
                double sure = 0.;
                for (size_t i = 0; i < in.size(); ++i) { sure += trust[(size_t)f * NP + in[i]]; }
                if (sure > 0.03 * in.size()) {
                    std::vector<double> S;
                    for (int it = 0; it < 15; ++it) {
                        double H[9], A[36] = { 0. }, r[6] = { 0. };
                        flatOf(q, _lens, H);
                        slopes(q, p, &S);
                        const double c = std::max(2., 40. / (1 + it)) * _unit;
                        for (size_t i = 0; i < p.size(); ++i) {
                            const float* d = &D[( (size_t)f * NP + in[i] ) * 2];
                            const Vec e = through(H, p[i]);
                            const double dx = p[i].x + d[0] - e.x, dy = p[i].y + d[1] - e.y, t = trust[(size_t)f * NP + in[i]], z = 1. + (dx * dx + dy * dy) / (c * c), w = (1e-4 + t * t) / (z * z);
                            const double *sx = &S[i * 2 * K], *sy = sx + K;
                            for (int a = 0; a < 6; ++a) { r[a] += w * (sx[a] * dx + sy[a] * dy); for (int b = 0; b < 6; ++b) { A[a * 6 + b] += w * (sx[a] * sx[b] + sy[a] * sy[b]); } }
                        }
                        for (int a = 0; a < 6; ++a) { A[a * 7] *= 1.0001; A[a * 7] += 1e-6; }
                        if ( !solveSmall(A, r, 6) ) { break; }
                        double most = 0.;
                        for (int a = 0; a < 6; ++a) { most = std::max( most, std::fabs(r[a]) ); }
                        const double k = most > 0.3 ? 0.3 / most : 1.;
                        for (int a = 0; a < 6; ++a) { q[a] += k * r[a]; }
                    }
                }
                flatOf(q, _lens, &_H[f * 9]);
            }
        }
        fromFlat();
        D0 = D;
    }

    static Vec through(const double* H, const Vec& p)
    {
        const double z = H[6] * p.x + H[7] * p.y + H[8];
        const Vec r = { (H[0] * p.x + H[1] * p.y + H[2]) / z, (H[3] * p.x + H[4] * p.y + H[5]) / z };

        return r;
    }

    void fromFlat()
    {
        speeds();
        const double ro = _lens[3];
        for (int f = 0; f < N; ++f) {
            for (int n = 0; n < NP; ++n) {
                const Vec a = node(n);
                const float *v = &_v[( (size_t)f * NP + n ) * 2], *w = &_v[( (size_t)R * NP + n ) * 2];
                const double q = ro * line(a.y);
                const Vec i = { a.x - q * w[0], a.y - q * w[1] }, b = through(&_H[f * 9], i);
                const double t = ro * line(b.y);
                float* d = &D[( (size_t)f * NP + n ) * 2];
                d[0] = f == R ? 0.f : (float)(b.x + t * v[0] - a.x); d[1] = f == R ? 0.f : (float)(b.y + t * v[1] - a.y);
            }
        }
    }

    // back from a frame to the reference frame, near node n
    Vec toFlat(int f, const double* I, int n, const Vec& p) const
    {
        const float *v = &_v[( (size_t)f * NP + n ) * 2], *w = &_v[( (size_t)R * NP + n ) * 2];
        const double t = _lens[3] * line(p.y);
        const Vec i = { p.x - t * v[0], p.y - t * v[1] };
        Vec o = through(I, i);
        const double q = _lens[3] * line(o.y);
        o.x += q * w[0]; o.y += q * w[1];

        return o;
    }

    // the same slopes, seen from the reference frame
    static void seen(const double* H, const Vec& p, double* s)
    {
        const int K = kOwn + kAll;
        const double z = H[6] * p.x + H[7] * p.y + H[8];
        const Vec e = through(H, p);
        const double a = (H[0] - e.x * H[6]) / z, b = (H[1] - e.x * H[7]) / z, c = (H[3] - e.y * H[6]) / z, d = (H[4] - e.y * H[7]) / z, det = a * d - b * c;
        for (int k = 0; k < K; ++k) { const double x = s[k], y = s[K + k]; s[k] = (d * x - b * y) / det; s[K + k] = (a * y - c * x) / det; }
    }

    bool solveFlat()
    {
        // the matches as places on the frames: they stay true when camera and wall change
        const std::vector<float> D1 = D;
        std::vector<Match> m[kPairs + 1];
        for (int k = 0; k <= kPairs; ++k) { m[k] = _m[k]; }
        const int turns = 9;
        bool ok = true;
        for (int t = 0; t < turns && ok; ++t) {
            if (t > 0) {
                std::vector<double> I( (size_t)N * 9 );
                for (int f = 0; f < N; ++f) { if ( !invert3(&_H[f * 9], &I[f * 9]) ) { return false; } }
                for (int k = 0; k <= kPairs; ++k) {
                    const int d = pairStep(k);
                    J.pf([&](int a, int b) {
                        for (int f = a; f < b; ++f) {
                            const int i = k == kPairs ? R : f, j = f + d;
                            if (j >= N) { continue; }
                            for (int n = 0; n < NP; ++n) {
                                Match& o = _m[k][(size_t)f * NP + n];
                                if (o.w <= 0.f) { continue; }
                                const Match& q = m[k][(size_t)f * NP + n];
                                const Vec p = node(n), s = { p.x + q.x, p.y + q.y };
                                const std::vector<float>& E = D1;
                                const Vec c = moveIn(E, i, p), e = moveIn(E, j, s), A = { p.x + c.x, p.y + c.y }, B = { s.x + e.x, s.y + e.y };
                                const Vec x = toFlat(i, &I[i * 9], n, A), y = toFlat(j, &I[j * 9], n, B);
                                o.x = (float)(y.x - x.x); o.y = (float)(y.y - x.y);
                            }
                        }
                    }, N);
                }
            }
            ok = turnFlat( 3, std::max(0.8, 12. / (1 << t)) );
            if ( ok && !say(0.8 + 0.2 * (t + 1) / turns, "solving all frames together") ) { ok = false; }
        }
        for (int k = 0; k <= kPairs; ++k) { _m[k].swap(m[k]); }

        return ok;
    }

    bool turnFlat(int its, double loose)
    {
        // frames up to 16 apart touch: a band. What belongs to the whole clip stands beside it
        const int K = kOwn + kAll, B = 17 * kOwn, T = N * kOwn;
        std::vector<Vec> all(NP), few;
        std::vector<int> act;
        for (int n = 0; n < NP; ++n) { all[n] = node(n); if (_act[n]) { act.push_back(n); } }
        const size_t each_ = std::max( (size_t)1, act.size() / 40 );
        for (size_t i = each_ / 2; i < act.size(); i += each_) { few.push_back(all[act[i]]); }
        std::vector<float> Bn( (size_t)N * NP * 2 * K );
        std::vector<double> Fn(N * few.size() * 2 * K), Fp(N * few.size() * 2);
        J.pf([&](int a, int b) {
            std::vector<double> s;
            for (int f = a; f < b; ++f) {
                slopes(&_pose[f * kOwn], all, &s);
                for (int n = 0; n < NP; ++n) {
                    double* x = &s[(size_t)n * 2 * K];
                    const float *v = &_v[( (size_t)f * NP + n ) * 2], *w = &_v[( (size_t)R * NP + n ) * 2];
                    const double t = line( through(&_H[f * 9], all[n]).y ), q = line(all[n].y);
                    x[K - 1] = t * v[0]; x[2 * K - 1] = t * v[1];
                    seen(&_H[f * 9], all[n], x);
                    x[K - 1] -= q * w[0]; x[2 * K - 1] -= q * w[1];
                }
                for (size_t i = 0; i < s.size(); ++i) { Bn[(size_t)f * NP * 2 * K + i] = (float)s[i]; }
                slopes(&_pose[f * kOwn], few, &s);
                std::copy( s.begin(), s.end(), Fn.begin() + f * s.size() );
                for (size_t i = 0; i < few.size(); ++i) { const Vec e = through(&_H[f * 9], few[i]); Fp[(f * few.size() + i) * 2] = e.x; Fp[(f * few.size() + i) * 2 + 1] = e.y; }
            }
        }, N);
        const double lt = 0.004 * std::pow(8., J.steady * 2. - 1.) * act.size() / few.size();
        std::vector<float> u( (size_t)N * NP * 2, 0.f );
        std::vector<double> c(T, 0.);
        double e[kAll] = { 0., 0., 0. };
        _tw.resize( (size_t)N * 5 );
        for (int f = 0; f < N; ++f) { for (int o = -2; o <= 2; ++o) { _tw[f * 5 + o + 2] = timeWeight(f, o); } }
        for (int it = 0; it < its; ++it) {
            weigh(u, loose * _unit);
            std::vector<double> A( (size_t)T * B, 0. ), r( (size_t)T * (1 + kAll), 0. );     // lower part: A[row][row - column]; right side and the columns of the clip
            double S[kAll * kAll] = { 0. }, sr[kAll] = { 0. };
            // block (f, g), f >= g; m: K wide
            const auto put = [&](int f, int g, const double* m, double s) {
                for (int i = 0; i < kOwn; ++i) { for (int k = 0; k < kOwn; ++k) { const int a = f * kOwn + i, b = g * kOwn + k; if (a >= b) { A[(size_t)a * B + a - b] += s * m[i * K + k]; } } }
            };
            const auto side = [&](int f, const double* m, double s) { for (int i = 0; i < kOwn; ++i) { for (int k = 0; k < kAll; ++k) { r[(size_t)(1 + k) * T + f * kOwn + i] += s * m[i * K + kOwn + k]; } } };
            for (int k = 0; k <= kPairs; ++k) {
                const int d = pairStep(k), Z = 4 * K * K + 2 * K;
                std::vector<double> M( (size_t)N * Z, 0. );
                J.pf([&](int a, int b) {
                    for (int f = a; f < b; ++f) {
                        const int g = f + d;
                        if (g >= N) { continue; }
                        double* m = &M[(size_t)f * Z];
                        for (int n = 0; n < NP; ++n) {
                            const Row& w = _w[k][(size_t)f * NP + n];
                            if (w.xx + w.yy <= 0.f) { continue; }
                            // residual: at g minus at f minus what was measured
                            const float *q[2] = { &Bn[( (size_t)f * NP + n ) * 2 * K], &Bn[( (size_t)g * NP + n ) * 2 * K] };
                            const double rx = w.xx * w.x + w.xy * w.y, ry = w.xy * w.x + w.yy * w.y;
                            for (int s = 0; s < 2; ++s) {
                                for (int i = 0; i < K; ++i) {
                                    const double x = q[s][i] * w.xx + q[s][K + i] * w.xy, y = q[s][i] * w.xy + q[s][K + i] * w.yy;
                                    for (int t = 0; t < 2; ++t) { double* o = &m[(s * 2 + t) * K * K + i * K]; for (int h = 0; h < K; ++h) { o[h] += x * q[t][h] + y * q[t][K + h]; } }
                                    m[4 * K * K + s * K + i] += q[s][i] * rx + q[s][K + i] * ry;
                                }
                            }
                        }
                    }
                }, N);
                for (int f = 0; f + d < N; ++f) {
                    const double *m = &M[(size_t)f * Z], *ff = m, *fg = m + K * K, *gf = m + 2 * K * K, *gg = m + 3 * K * K, *rf = m + 4 * K * K, *rg = rf + K;
                    const int g = f + d;
                    if (k == kPairs) {
                        // the reference frame stands still
                        put(f, f, ff, 1.); side(f, ff, 1.);
                        for (int i = 0; i < kOwn; ++i) { r[f * kOwn + i] += rf[i]; }
                        for (int i = 0; i < kAll; ++i) { sr[i] += rf[kOwn + i]; for (int h = 0; h < kAll; ++h) { S[i * kAll + h] += ff[(kOwn + i) * K + kOwn + h]; } }
                        continue;
                    }
                    put(f, f, ff, 1.); put(g, g, gg, 1.); put(g, f, gf, -1.);
                    side(f, ff, 1.); side(f, fg, -1.); side(g, gg, 1.); side(g, gf, -1.);
                    for (int i = 0; i < kOwn; ++i) { r[f * kOwn + i] -= rf[i]; r[g * kOwn + i] += rg[i]; }
                    for (int i = 0; i < kAll; ++i) {
                        sr[i] += rg[kOwn + i] - rf[kOwn + i];
                        for (int h = 0; h < kAll; ++h) { const int o = (kOwn + i) * K + kOwn + h; S[i * kAll + h] += ff[o] + gg[o] - fg[o] - gf[o]; }
                    }
                }
            }
            // the places move evenly over time where nothing says otherwise
            const size_t C = few.size() * 2;
            for (int f = 0; f < N; ++f) {
                for (int o = -2; o <= 2; ++o) {
                    const int g = f + o;
                    const double w = g >= 0 && g < N ? lt * _tw[f * 5 + o + 2] : 0.;
                    if (w == 0.) { continue; }
                    const double *p = &Fn[f * C * K], *q = &Fn[g * C * K], *v = &Fp[g * C];
                    double m[(kOwn + kAll) * (kOwn + kAll)] = { 0. };
                    for (size_t i = 0; i < C; ++i) {
                        for (int a = 0; a < K; ++a) {
                            const double x = p[i * K + a];
                            for (int b = 0; b < K; ++b) { m[a * K + b] += x * q[i * K + b]; }
                            if (a < kOwn) { r[f * kOwn + a] -= w * x * v[i]; } else { sr[a - kOwn] -= w * x * v[i]; }
                        }
                    }
                    if (o <= 0) { put(f, g, m, w); }
                    side(f, m, w);
                    for (int a = 0; a < kAll; ++a) { for (int b = 0; b < kAll; ++b) { S[a * kAll + b] += w * m[(kOwn + a) * K + kOwn + b]; } }
                }
                // zoom only when the picture asks for it, and evenly
                const double z = 0.02 * act.size() * J.w * J.w * 0.1, y = 20. * z;
                const double* q = &_pose[f * kOwn];
                const size_t at = (size_t)f * kOwn + 6;
                A[at * B] += z; r[at] -= z * q[6];
                if (f > 0) { A[at * B] += y; A[(at - kOwn) * B] += y; A[at * B + kOwn] -= y; const double j = q[6] - q[6 - kOwn]; r[at] -= y * j; r[at - kOwn] += y * j; }
            }
            // points put right by hand
            for (size_t q = 0; q < J.fixes.size(); ++q) {
                const Fix& x = J.fixes[q];
                for (size_t k = 0; k < x.frame.size(); ++k) {
                    const int f = x.frame[k];
                    double I[9];
                    if ( !invert3(&_H[f * 9], I) ) { continue; }
                    const std::vector<Vec> a( 1, Vec{ x.x, x.y } );
                    const Vec t = through(I, x.place[k]);
                    std::vector<double> b;
                    slopes(&_pose[f * kOwn], a, &b);
                    seen(&_H[f * 9], a[0], &b[0]);
                    double m[(kOwn + kAll) * (kOwn + kAll)];
                    const double w = 8. * act.size();
                    for (int i = 0; i < K; ++i) {
                        for (int h = 0; h < K; ++h) { m[i * K + h] = b[i] * b[h] + b[K + i] * b[K + h]; }
                        const double v = w * ( b[i] * (t.x - x.x) + b[K + i] * (t.y - x.y) );
                        if (i < kOwn) { r[f * kOwn + i] += v; } else { sr[i - kOwn] += v; }
                    }
                    put(f, f, m, w); side(f, m, w);
                    for (int i = 0; i < kAll; ++i) { for (int h = 0; h < kAll; ++h) { S[i * kAll + h] += w * m[(kOwn + i) * K + kOwn + h]; } }
                }
            }
            for (int i = 0; i < T; ++i) { double& a = A[(size_t)i * B]; a += 1e-7 * a + 1e-3; }
            for (int i = 0; i < kOwn; ++i) { A[(size_t)(R * kOwn + i) * B] += 1e18; }
            // a usual lens and a wall that faces the camera, unless the clip tells
            static const double usual[kAll] = { 0.5, 0.5, 0.5, 0.3 };
            for (int i = 0; i < kAll; ++i) { const double w = 1. * act.size() / (usual[i] * usual[i]); S[i * kAll + i] += w; sr[i] -= w * _lens[i]; }
            if ( !bandSplit(A, T, B) ) {
                J.error = "The flat solve failed: try the other surface type.";

                return false;
            }
            for (int k = 1; k <= kAll; ++k) { bandForward(A, &r[(size_t)k * T], T, B); }
            bandForward(A, &r[0], T, B);
            for (int i = 0; i < kAll; ++i) {
                const double* x = &r[(size_t)(1 + i) * T];
                for (int t = 0; t < T; ++t) { sr[i] -= x[t] * r[t]; }
                for (int h = 0; h < kAll; ++h) { const double* y = &r[(size_t)(1 + h) * T]; for (int t = 0; t < T; ++t) { S[i * kAll + h] -= x[t] * y[t]; } }
            }
            if ( !solveSmall(S, sr, kAll) ) { std::fill(sr, sr + kAll, 0.); }
            for (int i = 0; i < kAll; ++i) { e[i] = sr[i]; const double* x = &r[(size_t)(1 + i) * T]; for (int t = 0; t < T; ++t) { r[t] -= x[t] * e[i]; } }
            bandBack(A, &r[0], T, B);
            std::copy( r.begin(), r.begin() + T, c.begin() );
            J.pf([&](int a, int b) {
                for (int f = a; f < b; ++f) {
                    const double* v = &c[f * kOwn];
                    for (int n = 0; n < NP; ++n) {
                        const float* q = &Bn[( (size_t)f * NP + n ) * 2 * K];
                        double s[2] = { 0., 0. };
                        for (int i = 0; i < K; ++i) { const double z = i < kOwn ? v[i] : e[i - kOwn]; s[0] += q[i] * z; s[1] += q[K + i] * z; }
                        u[( (size_t)f * NP + n ) * 2] = (float)s[0]; u[( (size_t)f * NP + n ) * 2 + 1] = (float)s[1];
                    }
                }
            }, N);
        }
        for (int i = 0; i < kAll; ++i) { _lens[i] += std::max( -0.4, std::min(0.4, e[i]) ); }
        for (int f = 0; f < N; ++f) {
            for (int i = 0; i < kOwn && f != R; ++i) { _pose[f * kOwn + i] += c[f * kOwn + i]; }
            flatOf(&_pose[f * kOwn], _lens, &_H[f * 9]);
        }
        fromFlat();

        return true;
    }

    static void times(const double* a, const double* b, double* o)
    {
        for (int r = 0; r < 3; ++r) { for (int c = 0; c < 3; ++c) { o[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c]; } }
    }

    static bool bandSplit(std::vector<double>& A, int T, int B)
    {
        for (int i = 0; i < T; ++i) {
            double* a = &A[(size_t)i * B];
            for (int d = std::min(i, B - 1); d >= 0; --d) {
                const int j = i - d;
                const double* b = &A[(size_t)j * B];
                double s = a[d];
                for (int k = 1; k < B - d && k <= j; ++k) { s -= a[d + k] * b[k]; }
                if (d) {
                    a[d] = s / b[0];
                } else {
                    if ( !(s > 0.) ) { return false; }
                    a[0] = std::sqrt(s);
                }
            }
        }

        return true;
    }

    static void bandForward(const std::vector<double>& A, double* r, int T, int B)
    {
        for (int i = 0; i < T; ++i) { const double* a = &A[(size_t)i * B]; for (int d = 1; d < B && d <= i; ++d) { r[i] -= a[d] * r[i - d]; } r[i] /= a[0]; }
    }

    static void bandBack(const std::vector<double>& A, double* r, int T, int B)
    {
        for (int i = T - 1; i >= 0; --i) { const double* a = &A[(size_t)i * B]; r[i] /= a[0]; for (int d = 1; d < B && d <= i; ++d) { r[i - d] -= a[d] * r[i]; } }
    }

    // ---- the result
    void write(Mesh* o)
    {
        o->nx = nx; o->ny = ny; o->frames = N; o->flat = J.flat;
        o->x0 = X0 + 0.5; o->y0 = Y0 + 0.5; o->step = G;
        o->move = D;
        o->inside.resize(NP);
        for (int n = 0; n < NP; ++n) { o->inside[n] = _in[n] > 0.f; }
        // a cell that the area only touches: its nearest node
        for (int y = by; y < by + bh; ++y) {
            for (int x = bx; x < bx + bw; ++x) {
                if (J.area[(size_t)y * J.w + x] > 0.5f) { const int i = (int)( (x - X0) / G + 0.5 ), j = (int)( (y - Y0) / G + 0.5 ); if ( (i >= 0) && (j >= 0) && (i < nx) && (j < ny) ) { o->inside[(size_t)j * nx + i] = 1; } }
            }
        }
        // how sure: what was seen there and around
        o->sure.assign( (size_t)N * NP, 0 );
        J.pf([&](int a, int b) {
            for (int f = a; f < b; ++f) {
                std::vector<double> s(NP, 0.);
                for (int n = 0; n < NP; ++n) {
                    const size_t at = (size_t)f * NP + n;
                    double t = 2. * _m[kPairs][at].w;
                    for (int k = 0; k < kPairs; ++k) { const int d = pairStep(k); t += 0.35 * _m[k][at].w; if (f - d >= 0) { t += 0.35 * _m[k][at - (size_t)d * NP].w; } }
                    s[n] = std::min(1., t / 1.6);
                }
                double all = 0., count = 0.;
                for (int n = 0; n < NP; ++n) { if (_meas[n]) { all += s[n]; ++count; } }
                for (int n = 0; n < NP; ++n) {
                    double t = 0., w = 0.;
                    for (int dy = -1; dy <= 1; ++dy) { for (int dx = -1; dx <= 1; ++dx) { const int x = n % nx + dx, y = n / nx + dy; if ( (x < 0) || (y < 0) || (x >= nx) || (y >= ny) || !_meas[y * nx + x] ) { continue; } const double q = dx || dy ? 0.5 : 1.; t += q * s[y * nx + x]; w += q; } }
                    double v = w > 0. ? t / w : 0.;
                    // flat: all places hold together
                    if (J.flat) { v = std::min( 1., 3. * all / std::max(1., count) ); }
                    o->sure[(size_t)f * NP + n] = (uint8_t)(f == R ? 255. : 255. * v);
                }
            }
        }, N);
    }
};
} // namespace APFXTrack

#endif // APFX_STEADY_H
