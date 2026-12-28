/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// A tracked surface: a mesh drawn on the reference frame and where it is on every other frame.
// Places are in pixels of the plate, y up, the middle of the first pixel is 0.5.
// Written by APFX_AllTracker, read by the warp, transform and corner pin nodes.

#ifndef APFX_TRACKMESH_H
#define APFX_TRACKMESH_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace APFXTrack {

#ifdef _WIN32
inline std::wstring
wide(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) { MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n); }

    return w;
}

inline FILE* openFile(const std::string& path, const char* mode) { return _wfopen( wide(path).c_str(), wide(mode).c_str() ); }
#else
inline FILE* openFile(const std::string& path, const char* mode) { return fopen(path.c_str(), mode); }
#endif

struct Vec { double x, y; };

// weights of the 4 neighbours: smooth through the points, and what is straight stays straight
inline void
catmull(double t, double* w)
{
    const double a = t * t, b = a * t;
    w[0] = -0.5 * t + a - 0.5 * b; w[1] = 1. - 2.5 * a + 1.5 * b; w[2] = 0.5 * t + 2. * a - 1.5 * b; w[3] = -0.5 * a + 0.5 * b;
}

struct Mesh
{
    int width = 0, height = 0;              // of the plate
    int left = 0, bottom = 0;               // its first pixel
    int reference = 0, first = 0, frames = 0;
    int nx = 0, ny = 0;
    double x0 = 0., y0 = 0., step = 40.;    // of the grid on the reference frame
    int flat = 0;
    std::vector<uint8_t> inside;            // ny * nx: on the tracked area
    std::vector<float> move;                // frames * ny * nx * 2: from the place on the reference frame
    std::vector<uint8_t> sure;              // frames * ny * nx: 0 .. 255
    int areaW = 0, areaH = 0;               // the area on the reference frame, small
    std::vector<uint8_t> area;

    bool empty() const { return move.empty(); }
    size_t nodes() const { return (size_t)nx * ny; }
    float* at(int f, int n) { return &move[( (size_t)f * nodes() + n ) * 2]; }
    const float* at(int f, int n) const { return &move[( (size_t)f * nodes() + n ) * 2]; }

    // movement of every node at a time, between frames too. Outside of the range: the nearest frame
    void moveAt(double t, std::vector<double>* m) const
    {
        const double u = std::max( 0., std::min(frames - 1., t - first) );
        const int a = (int)std::floor(u), b = std::min(frames - 1, a + 1);
        const double k = u - a;
        m->resize(nodes() * 2);
        const float *p = at(a, 0), *q = at(b, 0);
        for (size_t i = 0; i < m->size(); ++i) { (*m)[i] = p[i] + (q[i] - p[i]) * k; }
    }

    // movement of any place. Outside of the grid it goes on straight
    Vec moveOf(const std::vector<double>& m, double x, double y) const
    {
        double u = (x - x0) / step, v = (y - y0) / step;
        const double cu = std::max( 0., std::min(nx - 1., u) ), cv = std::max( 0., std::min(ny - 1., v) );
        Vec r = inner(m, cu, cv);
        if (u != cu) {
            const double in = u < 0. ? std::min(1., nx - 1.) : std::max(0., nx - 2.), k = (u - cu) / (cu - in);
            const Vec s = inner(m, in, cv);
            r.x += (r.x - s.x) * k; r.y += (r.y - s.y) * k;
        }
        if (v != cv) {
            const double in = v < 0. ? std::min(1., ny - 1.) : std::max(0., ny - 2.), k = (v - cv) / (cv - in);
            const Vec p = inner(m, cu, cv), s = inner(m, cu, in);
            r.x += (p.x - s.x) * k; r.y += (p.y - s.y) * k;
        }

        return r;
    }

    // alpha of the tracked area, a place on the reference frame
    double areaAt(double x, double y) const
    {
        if ( area.empty() ) {
            return 1.;
        }
        const double u = (x - left) / width * areaW - 0.5, v = (y - bottom) / height * areaH - 0.5;
        const int i = (int)std::floor(u), j = (int)std::floor(v);
        double s = 0.;
        for (int b = 0; b < 2; ++b) {
            for (int a = 0; a < 2; ++a) {
                if ( (i + a < 0) || (j + b < 0) || (i + a >= areaW) || (j + b >= areaH) ) {
                    continue;
                }
                s += area[(size_t)(j + b) * areaW + i + a] * (a ? u - i : 1. - u + i) * (b ? v - j : 1. - v + j);
            }
        }

        return s / 255.;
    }

    bool save(const std::string& path) const
    {
        FILE* f = openFile(path, "wb");
        if (!f) {
            return false;
        }
        const int32_t h[14] = { 0x4B545041, 1, width, height, reference, first, frames, nx, ny, flat, areaW, areaH, left, bottom };
        const double d[3] = { x0, y0, step };
        bool ok = fwrite(h, sizeof(h), 1, f) == 1 && fwrite(d, sizeof(d), 1, f) == 1;
        ok = ok && fwrite(inside.data(), 1, inside.size(), f) == inside.size() && fwrite(move.data(), 4, move.size(), f) == move.size();
        ok = ok && fwrite(sure.data(), 1, sure.size(), f) == sure.size() && ( area.empty() || (fwrite(area.data(), 1, area.size(), f) == area.size()) );

        return (fclose(f) == 0) && ok;
    }

    bool load(const std::string& path)
    {
        FILE* f = openFile(path, "rb");
        if (!f) {
            return false;
        }
        int32_t h[14];
        double d[3];
        bool ok = fread(h, sizeof(h), 1, f) == 1 && fread(d, sizeof(d), 1, f) == 1 && h[0] == 0x4B545041 && h[1] == 1;
        // nothing larger than what can be: a broken file must not take all the memory
        ok = ok && h[2] > 0 && h[3] > 0 && h[6] > 0 && h[6] < 1000000 && h[7] > 1 && h[8] > 1 && h[7] < 10000 && h[8] < 10000 && h[10] >= 0 && h[11] >= 0 && h[10] < 20000 && h[11] < 20000 && d[2] > 0.;
        if (ok) {
            const long at = ftell(f);
            fseek(f, 0, SEEK_END);
#ifdef _WIN32
            const long long size = _ftelli64(f);
#else
            const long long size = ftello(f);
#endif
            fseek(f, at, SEEK_SET);
            const long long n = (long long)h[7] * h[8];
            ok = size == at + n + n * h[6] * 9 + (long long)h[10] * h[11];
        }
        if (ok) {
            width = h[2]; height = h[3]; reference = h[4]; first = h[5]; frames = h[6]; nx = h[7]; ny = h[8]; flat = h[9]; areaW = h[10]; areaH = h[11]; left = h[12]; bottom = h[13];
            x0 = d[0]; y0 = d[1]; step = d[2];
            inside.resize( nodes() ); move.resize(nodes() * frames * 2); sure.resize(nodes() * frames); area.resize( (size_t)areaW * areaH );
            ok = fread(inside.data(), 1, inside.size(), f) == inside.size() && fread(move.data(), 4, move.size(), f) == move.size() &&
                 fread(sure.data(), 1, sure.size(), f) == sure.size() && ( area.empty() || (fread(area.data(), 1, area.size(), f) == area.size()) );
            for (size_t i = 0; ok && i < move.size(); ++i) { ok = std::isfinite(move[i]); }
        }
        fclose(f);
        if (!ok) { *this = Mesh(); }

        return ok;
    }

private:
    Vec inner(const std::vector<double>& m, double u, double v) const
    {
        const int i = std::min( std::max(0, nx - 2), (int)u ), j = std::min( std::max(0, ny - 2), (int)v );
        double a[4], b[4];
        catmull(u - i, a);
        catmull(v - j, b);
        Vec r = { 0., 0. };
        for (int q = 0; q < 4; ++q) {
            for (int p = 0; p < 4; ++p) {
                const Vec n = node(m, i + p - 1, j + q - 1);
                r.x += n.x * a[p] * b[q];
                r.y += n.y * a[p] * b[q];
            }
        }

        return r;
    }

    // one row more on every side, straight on
    Vec node(const std::vector<double>& m, int i, int j) const
    {
        if ( (i < 0) || (i >= nx) ) {
            const int e = i < 0 ? 0 : nx - 1, n = i < 0 ? 1 : nx - 2;
            const Vec p = node(m, e, j), q = node(m, n, j);
            const Vec r = { 2. * p.x - q.x, 2. * p.y - q.y };

            return r;
        }
        if ( (j < 0) || (j >= ny) ) {
            const int e = j < 0 ? 0 : ny - 1, n = j < 0 ? 1 : ny - 2;
            const Vec p = node(m, i, e), q = node(m, i, n);
            const Vec r = { 2. * p.x - q.x, 2. * p.y - q.y };

            return r;
        }
        const double* d = &m[( (size_t)j * nx + i ) * 2];
        const Vec r = { d[0], d[1] };

        return r;
    }
};
typedef std::shared_ptr<const Mesh> MeshPtr;

// the last files, kept. Every new track has a new name: a name never changes what it holds
inline MeshPtr
loadMesh(const std::string& path)
{
    static std::mutex mutex;
    static std::map<std::string, MeshPtr> kept;
    if ( path.empty() ) {
        return MeshPtr();
    }
    std::lock_guard<std::mutex> l(mutex);
    std::map<std::string, MeshPtr>::iterator i = kept.find(path);
    if ( i != kept.end() ) {
        return i->second;
    }
    std::shared_ptr<Mesh> m(new Mesh);
    if ( !m->load(path) ) {
        return MeshPtr();
    }
    if (kept.size() > 16) { kept.clear(); }
    kept[path] = m;

    return m;
}

// ---- where every pixel of a frame comes from on the reference frame

struct BackMap
{
    int w = 0, h = 0, x1 = 0, y1 = 0;
    std::vector<float> uv;      // place on the reference frame
    std::vector<float> sure;    // -1: not on the surface
    std::vector<float> scale;   // how many pixels of the reference frame one pixel covers

    bool on(int x, int y) const { return sure[(size_t)(y - y1) * w + x - x1] >= 0.f; }
};

typedef std::function<void (const std::function<void (int, int)>&, int)> ParallelFor;

// draws the mesh as it is at a time into the window. margin: cells around the area that are drawn too
inline void
backMap(const Mesh& mesh, double t, int x1, int y1, int x2, int y2, double renderScale, int margin, const ParallelFor& pf, BackMap* o)
{
    o->w = std::max(0, x2 - x1); o->h = std::max(0, y2 - y1); o->x1 = x1; o->y1 = y1;
    const size_t n = (size_t)o->w * o->h;
    o->uv.assign(n * 2, 0.f); o->sure.assign(n, -1.f); o->scale.assign(n, 1.f);
    if ( mesh.empty() || (n == 0) ) {
        return;
    }
    std::vector<double> m;
    mesh.moveAt(t, &m);
    const int fr = (int)std::max( 0., std::min( mesh.frames - 1., std::floor(t - mesh.first + 0.5) ) );
    const uint8_t* sr = &mesh.sure[(size_t)fr * mesh.nodes()];
    // corners of the small triangles, every 5 pixels or so
    const int sub = std::max( 1, std::min( 12, (int)std::ceil(mesh.step / 5.) ) );
    // cells to draw: the area and some around it. A flat one has no end
    std::vector<uint8_t> use( (size_t)(mesh.nx + 2 * margin) * (mesh.ny + 2 * margin), 0 );
    const int cw = mesh.nx + 2 * margin, ch = mesh.ny + 2 * margin;
    for (int j = 0; j < ch - 1; ++j) {
        for (int i = 0; i < cw - 1; ++i) {
            bool in = false;
            for (int b = -margin; b <= margin + 1 && !in; ++b) {
                for (int a = -margin; a <= margin + 1 && !in; ++a) {
                    const int p = i + a - margin, q = j + b - margin;
                    in = p >= 0 && q >= 0 && p < mesh.nx && q < mesh.ny && mesh.inside[(size_t)q * mesh.nx + p];
                }
            }
            use[(size_t)j * cw + i] = in;
        }
    }
    const int gw = (cw - 1) * sub + 1, gh = (ch - 1) * sub + 1;
    std::vector<float> g( (size_t)gw * gh * 2 );
    const auto refX = [&](int i) { return mesh.x0 + ( i / (double)sub - margin ) * mesh.step; };
    const auto refY = [&](int j) { return mesh.y0 + ( j / (double)sub - margin ) * mesh.step; };
    pf([&](int a, int b) {
        for (int j = a; j < b; ++j) {
            for (int i = 0; i < gw; ++i) {
                const double x = refX(i), y = refY(j);
                const Vec d = mesh.moveOf(m, x, y);
                float* q = &g[( (size_t)j * gw + i ) * 2];
                q[0] = (float)( (x + d.x) * renderScale ); q[1] = (float)( (y + d.y) * renderScale );
            }
        }
    }, gh);
    // bands of the picture: every one draws all triangles that touch it
    const int bands = std::max(1, o->h / 32);
    pf([&](int ba, int bb) {
        for (int band = ba; band < bb; ++band) {
            const int ya = y1 + (int)( (long long)o->h * band / bands ), yb = y1 + (int)( (long long)o->h * (band + 1) / bands );
            for (int j = 0; j + 1 < gh; ++j) {
                for (int i = 0; i + 1 < gw; ++i) {
                    if (!use[(size_t)(j / sub) * cw + i / sub]) {
                        continue;
                    }
                    const float *p[4] = { &g[( (size_t)j * gw + i ) * 2], &g[( (size_t)j * gw + i + 1 ) * 2], &g[( (size_t)(j + 1) * gw + i ) * 2], &g[( (size_t)(j + 1) * gw + i + 1 ) * 2] };
                    if ( ( std::max( std::max(p[0][1], p[1][1]), std::max(p[2][1], p[3][1]) ) < ya ) || ( std::min( std::min(p[0][1], p[1][1]), std::min(p[2][1], p[3][1]) ) > yb ) ) {
                        continue;
                    }
                    static const int tri[2][3] = { { 0, 1, 3 }, { 0, 3, 2 } };
                    for (int k = 0; k < 2; ++k) {
                        const float *a = p[tri[k][0]], *b = p[tri[k][1]], *c = p[tri[k][2]];
                        const double det = (double)(b[0] - a[0]) * (c[1] - a[1]) - (double)(b[1] - a[1]) * (c[0] - a[0]);
                        // turned over: the back of a fold is not seen
                        if ( !(det > 1e-9) ) {
                            continue;
                        }
                        const int X0 = std::max( x1, (int)std::floor( std::min( a[0], std::min(b[0], c[0]) ) - 0.5 ) ), X1 = std::min( x2 - 1, (int)std::ceil( std::max( a[0], std::max(b[0], c[0]) ) - 0.5 ) );
                        const int Y0 = std::max( ya, (int)std::floor( std::min( a[1], std::min(b[1], c[1]) ) - 0.5 ) ), Y1 = std::min( yb - 1, (int)std::ceil( std::max( a[1], std::max(b[1], c[1]) ) - 0.5 ) );
                        const double cell = mesh.step / sub, area = cell * cell / det;
                        const float sc = (float)std::sqrt( std::max(0., area) );
                        for (int y = Y0; y <= Y1; ++y) {
                            for (int x = X0; x <= X1; ++x) {
                                const double px = x + 0.5 - a[0], py = y + 0.5 - a[1];
                                const double v = ( px * (c[1] - a[1]) - py * (c[0] - a[0]) ) / det, w = ( py * (b[0] - a[0]) - px * (b[1] - a[1]) ) / det;
                                if ( (v < -1e-6) || (w < -1e-6) || (v + w > 1. + 1e-6) ) {
                                    continue;
                                }
                                const double fu = i + (k == 0 ? v + w : v), fv = j + (k == 0 ? w : v + w);
                                const size_t at = (size_t)(y - y1) * o->w + x - x1;
                                o->uv[at * 2] = (float)refX(0) + (float)( fu / sub * mesh.step ); o->uv[at * 2 + 1] = (float)refY(0) + (float)( fv / sub * mesh.step );
                                o->scale[at] = sc;
                                const int ni = std::max( 0, std::min(mesh.nx - 1, (int)(fu / sub + 0.5) - margin) ), nj = std::max( 0, std::min(mesh.ny - 1, (int)(fv / sub + 0.5) - margin) );
                                o->sure[at] = sr[(size_t)nj * mesh.nx + ni] / 255.f;
                            }
                        }
                    }
                }
            }
        }
    }, bands);
}

// ---- one movement for the whole area

struct Whole
{
    double centre[2], translate[2], rotate, scale;      // about the centre, degrees
    double h[9];                                        // reference -> frame, perspective
};

inline bool
solveSmall(double* a, double* b, int n)
{
    // straight, with pivots
    for (int c = 0; c < n; ++c) {
        int p = c;
        for (int r = c + 1; r < n; ++r) { if ( std::fabs(a[r * n + c]) > std::fabs(a[p * n + c]) ) { p = r; } }
        if (std::fabs(a[p * n + c]) < 1e-14) {
            return false;
        }
        if (p != c) { for (int k = 0; k < n; ++k) { std::swap(a[p * n + k], a[c * n + k]); } std::swap(b[p], b[c]); }
        for (int r = c + 1; r < n; ++r) {
            const double f = a[r * n + c] / a[c * n + c];
            for (int k = c; k < n; ++k) { a[r * n + k] -= f * a[c * n + k]; }
            b[r] -= f * b[c];
        }
    }
    for (int r = n - 1; r >= 0; --r) {
        for (int k = r + 1; k < n; ++k) { b[r] -= a[r * n + k] * b[k]; }
        b[r] /= a[r * n + r];
    }

    return true;
}

// perspective from points to points, weighted. Places are brought near 0 first
inline bool
fitPerspective(const std::vector<Vec>& p, const std::vector<Vec>& q, const std::vector<double>& w, double* h)
{
    double sw = 0., mp[2] = { 0., 0. }, mq[2] = { 0., 0. }, sp = 0., sq = 0.;
    for (size_t i = 0; i < p.size(); ++i) { sw += w[i]; mp[0] += w[i] * p[i].x; mp[1] += w[i] * p[i].y; mq[0] += w[i] * q[i].x; mq[1] += w[i] * q[i].y; }
    if ( (p.size() < 4) || !(sw > 0.) ) {
        return false;
    }
    for (int k = 0; k < 2; ++k) { mp[k] /= sw; mq[k] /= sw; }
    for (size_t i = 0; i < p.size(); ++i) { sp += w[i] * ( (p[i].x - mp[0]) * (p[i].x - mp[0]) + (p[i].y - mp[1]) * (p[i].y - mp[1]) ); sq += w[i] * ( (q[i].x - mq[0]) * (q[i].x - mq[0]) + (q[i].y - mq[1]) * (q[i].y - mq[1]) ); }
    sp = std::sqrt(sp / sw); sq = std::sqrt(sq / sw);
    if ( !(sp > 1e-6) || !(sq > 1e-6) ) {
        return false;
    }
    double A[64] = { 0. }, b[8] = { 0. };
    for (size_t i = 0; i < p.size(); ++i) {
        const double x = (p[i].x - mp[0]) / sp, y = (p[i].y - mp[1]) / sp, u = (q[i].x - mq[0]) / sq, v = (q[i].y - mq[1]) / sq;
        const double r[2][8] = { { x, y, 1., 0., 0., 0., -u * x, -u * y }, { 0., 0., 0., x, y, 1., -v * x, -v * y } }, t[2] = { u, v };
        for (int e = 0; e < 2; ++e) { for (int a = 0; a < 8; ++a) { for (int c = 0; c < 8; ++c) { A[a * 8 + c] += w[i] * r[e][a] * r[e][c]; } b[a] += w[i] * r[e][a] * t[e]; } }
    }
    for (int a = 0; a < 8; ++a) { A[a * 9] += 1e-12 * sw; }
    if ( !solveSmall(A, b, 8) ) {
        return false;
    }
    const double g[9] = { b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], 1. };
    // back to pixels: Tq * g * Tp
    const double Tp[9] = { 1. / sp, 0., -mp[0] / sp, 0., 1. / sp, -mp[1] / sp, 0., 0., 1. }, Tq[9] = { sq, 0., mq[0], 0., sq, mq[1], 0., 0., 1. };
    double k[9];
    for (int r = 0; r < 3; ++r) { for (int c = 0; c < 3; ++c) { k[r * 3 + c] = g[r * 3] * Tp[c] + g[r * 3 + 1] * Tp[3 + c] + g[r * 3 + 2] * Tp[6 + c]; } }
    for (int r = 0; r < 3; ++r) { for (int c = 0; c < 3; ++c) { h[r * 3 + c] = Tq[r * 3] * k[c] + Tq[r * 3 + 1] * k[3 + c] + Tq[r * 3 + 2] * k[6 + c]; } }
    if (std::fabs(h[8]) < 1e-12) {
        return false;
    }
    const double z = h[8];
    for (int c = 0; c < 9; ++c) { h[c] /= z; }

    return true;
}

inline bool
invert3(const double* m, double* o)
{
    const double a = m[4] * m[8] - m[5] * m[7], b = m[5] * m[6] - m[3] * m[8], c = m[3] * m[7] - m[4] * m[6], d = m[0] * a + m[1] * b + m[2] * c;
    if (std::fabs(d) < 1e-300) {
        return false;
    }
    const double r[9] = { a, m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4], b, m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5], c, m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3] };
    for (int i = 0; i < 9; ++i) { o[i] = r[i] / d; }

    return true;
}

inline bool
wholeMove(const Mesh& mesh, double t, Whole* o)
{
    std::vector<double> m;
    mesh.moveAt(t, &m);
    const int fr = (int)std::max( 0., std::min( mesh.frames - 1., std::floor(t - mesh.first + 0.5) ) );
    std::vector<Vec> p, q;
    std::vector<double> w;
    for (int j = 0; j < mesh.ny; ++j) {
        for (int i = 0; i < mesh.nx; ++i) {
            const size_t n = (size_t)j * mesh.nx + i;
            if (!mesh.inside[n]) {
                continue;
            }
            const Vec a = { mesh.x0 + i * mesh.step, mesh.y0 + j * mesh.step }, b = { a.x + m[n * 2], a.y + m[n * 2 + 1] };
            p.push_back(a); q.push_back(b);
            // the same for all frames, or it would jump when one gets better or worse
            w.push_back(1.);
        }
    }
    (void)fr;
    if ( p.empty() ) {
        return false;
    }
    double cp[2] = { 0., 0. }, cq[2] = { 0., 0. }, s = 0.;
    for (size_t i = 0; i < p.size(); ++i) { cp[0] += p[i].x; cp[1] += p[i].y; cq[0] += q[i].x; cq[1] += q[i].y; s += 1.; }
    for (int k = 0; k < 2; ++k) { cp[k] /= s; cq[k] /= s; }
    double c = 0., d = 0., e = 0.;
    for (size_t i = 0; i < p.size(); ++i) {
        const double x = p[i].x - cp[0], y = p[i].y - cp[1], u = q[i].x - cq[0], v = q[i].y - cq[1];
        c += x * u + y * v; d += x * v - y * u; e += x * x + y * y;
    }
    o->centre[0] = cp[0]; o->centre[1] = cp[1];
    o->translate[0] = cq[0] - cp[0]; o->translate[1] = cq[1] - cp[1];
    o->rotate = e > 0. ? std::atan2(d, c) * 57.29577951308232 : 0.;
    o->scale = e > 0. ? std::sqrt(c * c + d * d) / e : 1.;
    if ( !fitPerspective(p, q, w, o->h) ) {
        const double a = o->rotate / 57.29577951308232, C = std::cos(a) * o->scale, S = std::sin(a) * o->scale;
        const double h[9] = { C, -S, cq[0] - C * cp[0] + S * cp[1], S, C, cq[1] - S * cp[0] - C * cp[1], 0., 0., 1. };
        std::copy(h, h + 9, o->h);
    }

    return true;
}
} // namespace APFXTrack

#endif // APFX_TRACKMESH_H
