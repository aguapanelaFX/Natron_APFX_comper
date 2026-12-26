/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvSplatOps.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

#include "SolvSplatRender.h"

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace Solv3D {
namespace {

const float kC0 = 0.28209479177387814f;

void
threads(size_t n, const std::function<void(size_t, size_t)>& f)
{
    const size_t t = std::max(1u, std::thread::hardware_concurrency() );
    if ( (n < 20000) || (t < 2) ) {
        f(0, n);

        return;
    }
    std::vector<std::thread> pool;
    for (size_t i = 0; i < t; ++i) { pool.emplace_back(f, n * i / t, n * (i + 1) / t); }
    for (std::thread& p : pool) { p.join(); }
}

struct Affine
{
    double m[3][4];
    explicit Affine(const Mat4& a) { for (int r = 0; r < 3; ++r) { for (int c = 0; c < 4; ++c) { m[r][c] = a.m[r][c]; } } }
    void point(const float* p, double* o) const { for (int r = 0; r < 3; ++r) { o[r] = m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3]; } }
};

struct Weight
{
    const SplatRegion& r;
    Affine to;
    Weight(const SplatRegion& region, const Mat4& world) : r(region), to(region.place.inverse() * world) {}
    float at(const float* p) const
    {
        double w = 1.;
        if (r.shape != SplatRegion::eAll) {
            double q[3];
            to.point(p, q);
            // distance from the middle: 1 at the border
            const double d = 2. * ( r.shape == SplatRegion::eBox ? std::max( std::fabs(q[0]), std::max( std::fabs(q[1]), std::fabs(q[2]) ) ) : std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) );
            const double s = std::max( 1e-9, std::min(1., r.soft) );
            w = r.soft <= 0. ? (d <= 1. ? 1. : 0.) : std::max( 0., std::min(1., (1. - d) / s) );
            w = w * w * (3. - 2. * w);
        }

        return (float)(r.invert ? 1. - w : w);
    }
};

// keeps the splats with alpha > 0
std::shared_ptr<Splats>
compact(const Splats& s, const std::vector<float>& alpha)
{
    std::shared_ptr<Splats> o = std::make_shared<Splats>();
    size_t n = 0;
    std::vector<size_t> from;
    from.reserve(s.count);
    for (size_t i = 0; i < s.count; ++i) { if (alpha[i] > 0.001f) { from.push_back(i); } }
    n = from.size();
    o->resize(n, s.degree);
    o->shScale = s.shScale;
    o->antialiased = s.antialiased;
    o->yDown = s.yDown;
    o->linear = s.linear;
    o->sprite = s.sprite;
    o->pictures = s.pictures;
    o->pivot[0] = s.pivot[0];
    o->pivot[1] = s.pivot[1];
    o->align = s.align;
    o->glow = s.glow;
    o->frame = s.frame;
    o->shutter = s.shutter;
    const bool particles = !s.vel.empty();
    if (particles) {
        o->vel.resize(n * 3);
        o->looks.resize(n);
    }
    const size_t T = (size_t)s.terms() * 3;
    threads(n, [&](size_t a, size_t b) {
        for (size_t k = a; k < b; ++k) {
            const size_t i = from[k];
            std::memcpy(&o->pos[k * 3], &s.pos[i * 3], 12);
            std::memcpy(&o->rot[k * 4], &s.rot[i * 4], 16);
            std::memcpy(&o->scale[k * 3], &s.scale[i * 3], 12);
            std::memcpy(&o->color[k * 3], &s.color[i * 3], 12);
            o->alpha[k] = alpha[i];
            if (particles) {
                std::memcpy(&o->vel[k * 3], &s.vel[i * 3], 12);
                o->looks[k] = s.looks[i];
            }
            if (T) { std::memcpy(&o->sh[k * T], &s.sh[i * T], T * 2); }
        }
    });
    o->finish();

    return o;
}

struct Cell
{
    int x, y, z, l;
    bool operator==(const Cell& o) const { return x == o.x && y == o.y && z == o.z && l == o.l; }
};
struct CellHash
{
    size_t operator()(const Cell& c) const
    {
        std::uint64_t h = (std::uint32_t)c.x * 73856093ull ^ (std::uint32_t)c.y * 19349663ull ^ (std::uint32_t)c.z * 83492791ull ^ (std::uint32_t)(c.l + 64) * 2654435761ull;
        h ^= h >> 29;

        return (size_t)(h * 0x9E3779B97F4A7C15ull >> 7);
    }
};

// number of splats in the group each splat belongs to. Splats that nearly touch are one group: they are put in cells of
// about their own size, and cells next to each other (or a small one inside a large one) hang together
void
groupSizes(const Splats& s, const std::vector<float>& alpha, std::vector<int>* size)
{
    std::unordered_map<Cell, int, CellHash> cells;
    cells.reserve(s.count / 4);
    std::vector<int> parent, count, of(s.count, -1);
    std::vector<Cell> list;
    const std::function<int(int)> root = [&](int i) {
        while (parent[i] != i) { parent[i] = parent[parent[i]]; i = parent[i]; }

        return i;
    };
    const auto join = [&](int a, int b) {
        a = root(a);
        b = root(b);
        if (a != b) { if (count[a] < count[b]) { std::swap(a, b); } parent[b] = a; count[a] += count[b]; }
    };
    int most = -1000;
    for (size_t i = 0; i < s.count; ++i) {
        // very faint ones do not hold anything together
        if (alpha[i] < 0.1f) {
            continue;
        }
        const float e = std::max( s.scale[i * 3], std::max(s.scale[i * 3 + 1], s.scale[i * 3 + 2]) );
        const int l = (int)std::ceil( std::log2( std::max(1e-9f, e * 3.f) ) );
        const double k = std::ldexp(1., -l);
        const Cell c = { (int)std::floor(s.pos[i * 3] * k), (int)std::floor(s.pos[i * 3 + 1] * k), (int)std::floor(s.pos[i * 3 + 2] * k), l };
        const std::pair<std::unordered_map<Cell, int, CellHash>::iterator, bool> r = cells.insert( std::make_pair(c, (int)parent.size()) );
        if (r.second) {
            parent.push_back( (int)parent.size() );
            count.push_back(0);
            list.push_back(c);
        }
        of[i] = r.first->second;
        most = std::max(most, l);
    }
    for (size_t i = 0; i < s.count; ++i) { if (of[i] >= 0) { ++count[of[i]]; } }
    for (size_t i = 0; i < list.size(); ++i) {
        const Cell c = list[i];
        for (int z = 0; z <= 1; ++z) {
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    if ( (z * 9 + y * 3 + x) <= 0 ) {
                        continue;
                    }
                    const Cell n = { c.x + x, c.y + y, c.z + z, c.l };
                    const std::unordered_map<Cell, int, CellHash>::const_iterator it = cells.find(n);
                    if ( it != cells.end() ) { join( (int)i, it->second ); }
                }
            }
        }
        // larger cells around it
        Cell u = c;
        for (int l = c.l + 1; l <= std::min(most, c.l + 14); ++l) {
            u.x = (int)std::floor(u.x * 0.5); u.y = (int)std::floor(u.y * 0.5); u.z = (int)std::floor(u.z * 0.5); u.l = l;
            const std::unordered_map<Cell, int, CellHash>::const_iterator it = cells.find(u);
            if ( it != cells.end() ) { join( (int)i, it->second ); }
        }
    }
    size->assign(s.count, 0);
    for (size_t i = 0; i < s.count; ++i) { if (of[i] >= 0) { (*size)[i] = count[root(of[i])]; } }
}

float toLin(float v) { const float a = std::fabs(v), l = a <= 0.04045f ? a / 12.92f : std::pow( (a + 0.055f) / 1.055f, 2.4f ); return v < 0.f ? -l : l; }
float toSrgb(float v) { const float a = std::fabs(v), l = a <= 0.0031308f ? a * 12.92f : 1.055f * std::pow(a, 1.f / 2.4f) - 0.055f; return v < 0.f ? -l : l; }

// eigenvectors (columns of v) and values of a symmetric 3x3
void
eigen(double a[3][3], double v[3][3], double* w)
{
    for (int i = 0; i < 3; ++i) { for (int j = 0; j < 3; ++j) { v[i][j] = i == j; } }
    for (int sweep = 0; sweep < 12; ++sweep) {
        const double off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2], dia = a[0][0] * a[0][0] + a[1][1] * a[1][1] + a[2][2] * a[2][2];
        if (off <= 1e-22 * dia) {
            break;
        }
        for (int p = 0; p < 2; ++p) {
            for (int q = p + 1; q < 3; ++q) {
                if (std::fabs(a[p][q]) < 1e-300) {
                    continue;
                }
                const double th = (a[q][q] - a[p][p]) / (2. * a[p][q]), t = (th >= 0. ? 1. : -1.) / ( std::fabs(th) + std::sqrt(th * th + 1.) ), c = 1. / std::sqrt(t * t + 1.), s = t * c;
                for (int k = 0; k < 3; ++k) { const double x = a[k][p], y = a[k][q]; a[k][p] = c * x - s * y; a[k][q] = s * x + c * y; }
                for (int k = 0; k < 3; ++k) { const double x = a[p][k], y = a[q][k]; a[p][k] = c * x - s * y; a[q][k] = s * x + c * y; }
                for (int k = 0; k < 3; ++k) { const double x = v[k][p], y = v[k][q]; v[k][p] = c * x - s * y; v[k][q] = s * x + c * y; }
            }
        }
    }
    for (int i = 0; i < 3; ++i) { w[i] = a[i][i]; }
}

void
quatToMatrix(const float* q, double R[3][3])
{
    const double a = q[0], b = q[1], c = q[2], d = q[3];
    R[0][0] = 1. - 2. * (c * c + d * d); R[0][1] = 2. * (b * c - a * d); R[0][2] = 2. * (b * d + a * c);
    R[1][0] = 2. * (b * c + a * d); R[1][1] = 1. - 2. * (b * b + d * d); R[1][2] = 2. * (c * d - a * b);
    R[2][0] = 2. * (b * d - a * c); R[2][1] = 2. * (c * d + a * b); R[2][2] = 1. - 2. * (b * b + c * c);
}

void
matrixToQuat(const double R[3][3], float* q)
{
    const double t = R[0][0] + R[1][1] + R[2][2];
    double w, x, y, z;
    if (t > 0.) {
        const double s = std::sqrt(t + 1.) * 2.;
        w = 0.25 * s; x = (R[2][1] - R[1][2]) / s; y = (R[0][2] - R[2][0]) / s; z = (R[1][0] - R[0][1]) / s;
    } else if ( (R[0][0] > R[1][1]) && (R[0][0] > R[2][2]) ) {
        const double s = std::sqrt(1. + R[0][0] - R[1][1] - R[2][2]) * 2.;
        w = (R[2][1] - R[1][2]) / s; x = 0.25 * s; y = (R[0][1] + R[1][0]) / s; z = (R[0][2] + R[2][0]) / s;
    } else if (R[1][1] > R[2][2]) {
        const double s = std::sqrt(1. + R[1][1] - R[0][0] - R[2][2]) * 2.;
        w = (R[0][2] - R[2][0]) / s; x = (R[0][1] + R[1][0]) / s; y = 0.25 * s; z = (R[1][2] + R[2][1]) / s;
    } else {
        const double s = std::sqrt(1. + R[2][2] - R[0][0] - R[1][1]) * 2.;
        w = (R[1][0] - R[0][1]) / s; x = (R[0][2] + R[2][0]) / s; y = (R[1][2] + R[2][1]) / s; z = 0.25 * s;
    }
    const double n = 1. / std::sqrt( std::max(1e-30, w * w + x * x + y * y + z * z) );
    q[0] = (float)(w * n); q[1] = (float)(x * n); q[2] = (float)(y * n); q[3] = (float)(z * n);
}

// how the direction terms change when the splats are turned by R: new = M * old, per degree
struct TurnColors
{
    double m[3][7][7];
    explicit TurnColors(const double R[3][3])
    {
        const int N = 48, first[3] = { 0, 3, 8 };
        double Y[48][15], Z[48][15];
        for (int i = 0; i < N; ++i) {
            const double z = 1. - 2. * (i + 0.5) / N, r = std::sqrt(1. - z * z), a = i * 2.399963229728653;
            const double d[3] = { r * std::cos(a), r * std::sin(a), z };
            // the same direction seen from the splats before they were turned
            const double e[3] = { R[0][0] * d[0] + R[1][0] * d[1] + R[2][0] * d[2], R[0][1] * d[0] + R[1][1] * d[1] + R[2][1] * d[2], R[0][2] * d[0] + R[1][2] * d[1] + R[2][2] * d[2] };
            splatDirectionTerms(3, d, Y[i]);
            splatDirectionTerms(3, e, Z[i]);
        }
        for (int b = 0; b < 3; ++b) {
            const int n = 2 * b + 3, f = first[b];
            double A[7][14];
            for (int i = 0; i < n; ++i) {
                for (int j = 0; j < n; ++j) {
                    A[i][j] = A[i][n + j] = 0.;
                    for (int k = 0; k < N; ++k) { A[i][j] += Y[k][f + i] * Y[k][f + j]; A[i][n + j] += Y[k][f + i] * Z[k][f + j]; }
                }
            }
            for (int i = 0; i < n; ++i) {
                int p = i;
                for (int j = i + 1; j < n; ++j) { if (std::fabs(A[j][i]) > std::fabs(A[p][i])) { p = j; } }
                for (int k = 0; k < 2 * n; ++k) { std::swap(A[i][k], A[p][k]); }
                const double q = 1. / A[i][i];
                for (int k = 0; k < 2 * n; ++k) { A[i][k] *= q; }
                for (int j = 0; j < n; ++j) { if (j != i) { const double g = A[j][i]; for (int k = 0; k < 2 * n; ++k) { A[j][k] -= g * A[i][k]; } } }
            }
            for (int i = 0; i < n; ++i) { for (int j = 0; j < n; ++j) { m[b][i][j] = A[i][n + j]; } }
        }
    }
};

template <class T> void put(std::vector<unsigned char>* o, T v) { const size_t n = o->size(); o->resize( n + sizeof(T) ); std::memcpy(o->data() + n, &v, sizeof(T)); }

unsigned char u8(double v) { return (unsigned char)std::max( 0., std::min(255., std::floor(v + 0.5)) ); }

std::uint32_t
crc32(const unsigned char* d, size_t n)
{
    static std::uint32_t t[256];
    static std::once_flag once;
    std::call_once(once, []() { for (std::uint32_t i = 0; i < 256; ++i) { std::uint32_t c = i; for (int k = 0; k < 8; ++k) { c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; } t[i] = c; } });
    std::uint32_t c = ~0u;
    for (size_t i = 0; i < n; ++i) { c = t[(c ^ d[i]) & 255] ^ (c >> 8); }

    return ~c;
}
} // namespace

// ---------------------------------------------------------------- crop

std::string
cutsToText(const std::vector<SplatCut>& c)
{
    std::ostringstream o;
    o.precision(10);
    for (const SplatCut& q : c) {
        o << (q.kind == SplatCut::eKeep ? "keep" : (q.kind == SplatCut::eRestore ? "restore" : "remove")) << ' ' << q.x0 << ' ' << q.y0 << ' ' << q.x1 << ' ' << q.y1;
        for (int i = 0; i < 16; ++i) { o << ' ' << q.clip.m[i / 4][i % 4]; }
        o << '\n';
    }

    return o.str();
}

std::vector<SplatCut>
cutsFromText(const std::string& t)
{
    std::vector<SplatCut> r;
    std::istringstream in(t);
    std::string line, k;
    while ( std::getline(in, line) ) {
        std::istringstream l(line);
        SplatCut c;
        if ( !(l >> k >> c.x0 >> c.y0 >> c.x1 >> c.y1) ) {
            continue;
        }
        bool ok = true;
        for (int i = 0; i < 16; ++i) { ok = ok && (bool)(l >> c.clip.m[i / 4][i % 4]); }
        c.kind = k == "keep" ? SplatCut::eKeep : (k == "restore" ? SplatCut::eRestore : SplatCut::eRemove);
        if (ok) {
            r.push_back(c);
        }
    }

    return r;
}

SplatsPtr
cropSplats(const SplatsPtr& s, const Mat4& world, const SplatCrop& c)
{
    const size_t n = s->count;
    std::vector<float> a(s->alpha);
    if (c.region) {
        SplatRegion where = c.where;
        where.invert = where.invert != (c.region == 2);
        const Weight w(where, world);
        threads(n, [&](size_t p, size_t q) { for (size_t i = p; i < q; ++i) { a[i] *= w.at(&s->pos[i * 3]); } });
    }
    if ( !c.cuts.empty() ) {
        std::vector<Mat4> m;
        for (const SplatCut& q : c.cuts) { m.push_back(q.clip * world); }
        threads(n, [&](size_t p, size_t q) {
            for (size_t i = p; i < q; ++i) {
                const float* x = &s->pos[i * 3];
                bool gone = false;
                for (size_t k = 0; k < m.size(); ++k) {
                    double h[4];
                    for (int r = 0; r < 4; ++r) { h[r] = m[k].m[r][0] * x[0] + m[k].m[r][1] * x[1] + m[k].m[r][2] * x[2] + m[k].m[r][3]; }
                    const SplatCut& e = c.cuts[k];
                    const bool in = (h[3] > 1e-9) && (h[0] >= e.x0 * h[3]) && (h[0] <= e.x1 * h[3]) && (h[1] >= e.y0 * h[3]) && (h[1] <= e.y1 * h[3]);
                    if (e.kind == SplatCut::eKeep) { gone = gone || !in; } else if (in) { gone = e.kind == SplatCut::eRemove; }
                }
                if (gone) { a[i] = 0.f; }
            }
        });
    }
    if ( (c.largest > 0.) || (c.faintest > 0.) ) {
        // size in the world
        const double k = std::cbrt( std::fabs( dot( cross( world.vector(Vec3(1, 0, 0)), world.vector(Vec3(0, 1, 0)) ), world.vector(Vec3(0, 0, 1)) ) ) );
        for (size_t i = 0; i < n; ++i) {
            const float e = std::max( s->scale[i * 3], std::max(s->scale[i * 3 + 1], s->scale[i * 3 + 2]) );
            if ( ( (c.largest > 0.) && (e * k * 2. > c.largest) ) || (s->alpha[i] < c.faintest) ) { a[i] = 0.f; }
        }
    }
    if (c.looseBelow > 0) {
        std::vector<int> g;
        groupSizes(*s, a, &g);
        for (size_t i = 0; i < n; ++i) { if (g[i] < c.looseBelow) { a[i] = 0.f; } }
    }

    return compact(*s, a);
}

// ---------------------------------------------------------------- grade

SplatsPtr
gradeSplats(const SplatsPtr& s, const Mat4& world, const SplatGrade& g, bool linearFile)
{
    std::shared_ptr<Splats> o = std::make_shared<Splats>(*s);
    const Weight w(g.where, world);
    const int T = s->terms();
    const double gn[3] = { g.gain.x, g.gain.y, g.gain.z }, of[3] = { g.offset.x, g.offset.y, g.offset.z };
    const double ig[3] = { 1. / std::max(0.01, g.gamma.x), 1. / std::max(0.01, g.gamma.y), 1. / std::max(0.01, g.gamma.z) };
    const auto look = [&](const float* in, float* out) {
        double c[3];
        for (int k = 0; k < 3; ++k) { c[k] = linearFile ? in[k] : toLin(in[k]); }
        const double l = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
        for (int k = 0; k < 3; ++k) {
            double v = l + (c[k] - l) * g.saturation;
            if (g.contrast != 1.) { v = v > 0. ? 0.18 * std::pow(v / 0.18, g.contrast) : v; }
            v = v * gn[k] + of[k];
            if ( (ig[k] != 1.) && (v > 0.) ) { v = std::pow(v, ig[k]); }
            out[k] = linearFile ? (float)v : toSrgb( (float)v );
        }
    };
    const bool color = (g.saturation != 1.) || (g.contrast != 1.) || (gn[0] != 1.) || (gn[1] != 1.) || (gn[2] != 1.) || (of[0] != 0.) || (of[1] != 0.) || (of[2] != 0.) || (ig[0] != 1.) || (ig[1] != 1.) || (ig[2] != 1.);
    std::vector<float> sh;
    const bool terms = T && ( color || (g.shine != 1.) );
    if (terms) { sh.resize(s->count * T * 3); }
    threads(s->count, [&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            const float k = w.at(&s->pos[i * 3]);
            const float* in = &s->color[i * 3];
            float J[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
            if ( color && (k > 0.f) ) {
                float c[3];
                look(in, c);
                if (terms) {
                    // the direction part follows the slope of the grade
                    for (int e = 0; e < 3; ++e) {
                        const float h = 0.02f;
                        float p[3] = { in[0], in[1], in[2] }, q[3] = { in[0], in[1], in[2] }, u[3], v[3];
                        p[e] += h;
                        q[e] = std::max(0.f, q[e] - h);
                        look(p, u);
                        look(q, v);
                        for (int r = 0; r < 3; ++r) { J[r][e] = std::max( -8.f, std::min( 8.f, (u[r] - v[r]) / std::max(1e-4f, p[e] - q[e]) ) ); }
                    }
                }
                for (int e = 0; e < 3; ++e) { o->color[i * 3 + e] = in[e] + (c[e] - in[e]) * k; }
            }
            if (terms) {
                const float shine = (float)g.shine;
                for (int t = 0; t < T; ++t) {
                    const std::int16_t* h = &s->sh[(i * T + t) * 3];
                    for (int r = 0; r < 3; ++r) {
                        const float v = (J[r][0] * h[0] + J[r][1] * h[1] + J[r][2] * h[2]) * shine;
                        sh[(i * T + t) * 3 + r] = ( h[r] + (v - h[r]) * k ) * s->shScale;
                    }
                }
            }
            o->alpha[i] = (float)std::max( 0., std::min( 1., s->alpha[i] * ( 1. + (g.opacity - 1.) * k ) ) );
            if (g.size != 1.) { for (int e = 0; e < 3; ++e) { o->scale[i * 3 + e] = (float)( s->scale[i * 3 + e] * ( 1. + (g.size - 1.) * k ) ); } }
        }
    });
    if (terms) { o->setSh(sh); }
    o->finish();

    return o;
}

// ---------------------------------------------------------------- join and write

std::shared_ptr<Splats>
joinSplats(const std::vector<SplatPart>& parts)
{
    std::shared_ptr<Splats> o = std::make_shared<Splats>();
    size_t n = 0;
    int degree = 0;
    bool filtered = !parts.empty();
    for (const SplatPart& p : parts) {
        n += p.splats->count;
        degree = std::max( degree, std::min(p.degree, p.splats->degree) );
        filtered = filtered && p.splats->antialiased;
    }
    o->resize(n, degree);
    o->antialiased = filtered;
    const int T = o->terms();
    std::vector<float> sh(n * T * 3, 0.f);
    size_t at = 0;
    for (const SplatPart& p : parts) {
        const Splats& s = *p.splats;
        const Affine W(p.world);
        // turn and size, when it is only that
        double c[3];
        for (int k = 0; k < 3; ++k) { c[k] = std::sqrt(W.m[0][k] * W.m[0][k] + W.m[1][k] * W.m[1][k] + W.m[2][k] * W.m[2][k]); }
        double most = 0.;
        for (int a = 0; a < 3; ++a) { for (int b = a + 1; b < 3; ++b) { most = std::max( most, std::fabs(W.m[0][a] * W.m[0][b] + W.m[1][a] * W.m[1][b] + W.m[2][a] * W.m[2][b]) / std::max(1e-30, c[a] * c[b]) ); } }
        const double det = W.m[0][0] * (W.m[1][1] * W.m[2][2] - W.m[1][2] * W.m[2][1]) - W.m[0][1] * (W.m[1][0] * W.m[2][2] - W.m[1][2] * W.m[2][0]) + W.m[0][2] * (W.m[1][0] * W.m[2][1] - W.m[1][1] * W.m[2][0]);
        const bool simple = (det > 0.) && (most < 1e-9) && (std::fabs(c[0] - c[1]) < 1e-9 * c[0]) && (std::fabs(c[0] - c[2]) < 1e-9 * c[0]);
        // the turn (for a skewed or mirrored one: the closest to it, also mirrored: the colours follow)
        double R[3][3];
        {
            double A[3][3], V[3][3], w[3];
            for (int a = 0; a < 3; ++a) { for (int b = 0; b < 3; ++b) { A[a][b] = W.m[0][a] * W.m[0][b] + W.m[1][a] * W.m[1][b] + W.m[2][a] * W.m[2][b]; } }
            eigen(A, V, w);
            for (int a = 0; a < 3; ++a) {
                for (int b = 0; b < 3; ++b) {
                    R[a][b] = 0.;
                    for (int k = 0; k < 3; ++k) {
                        double x = 0.;
                        for (int e = 0; e < 3; ++e) { x += W.m[a][e] * V[e][k]; }
                        R[a][b] += x / std::sqrt( std::max(1e-30, w[k]) ) * V[b][k];
                    }
                }
            }
        }
        const TurnColors turn(R);
        const int t = std::min( T, Splats::termsOf( std::min(p.degree, s.degree) ) ), sT = s.terms();
        const size_t start = at;
        threads(s.count, [&](size_t a, size_t b) {
            for (size_t i = a; i < b; ++i) {
                const size_t k = start + i;
                double q[3], Q[3][3];
                W.point(&s.pos[i * 3], q);
                for (int e = 0; e < 3; ++e) { o->pos[k * 3 + e] = (float)q[e]; o->color[k * 3 + e] = s.color[i * 3 + e]; }
                o->alpha[k] = (float)(s.alpha[i] * p.opacity);
                quatToMatrix(&s.rot[i * 4], Q);
                if (simple) {
                    double M[3][3];
                    for (int x = 0; x < 3; ++x) { for (int y = 0; y < 3; ++y) { M[x][y] = R[x][0] * Q[0][y] + R[x][1] * Q[1][y] + R[x][2] * Q[2][y]; } }
                    matrixToQuat(M, &o->rot[k * 4]);
                    for (int e = 0; e < 3; ++e) { o->scale[k * 3 + e] = (float)(s.scale[i * 3 + e] * c[0] * p.size); }
                } else {
                    double A[3][3], V[3][3], w[3], M[3][3];
                    for (int x = 0; x < 3; ++x) { for (int y = 0; y < 3; ++y) { M[x][y] = (W.m[x][0] * Q[0][y] + W.m[x][1] * Q[1][y] + W.m[x][2] * Q[2][y]) * s.scale[i * 3 + y]; } }
                    for (int x = 0; x < 3; ++x) { for (int y = 0; y < 3; ++y) { A[x][y] = M[x][0] * M[y][0] + M[x][1] * M[y][1] + M[x][2] * M[y][2]; } }
                    eigen(A, V, w);
                    const double d = V[0][0] * (V[1][1] * V[2][2] - V[1][2] * V[2][1]) - V[0][1] * (V[1][0] * V[2][2] - V[1][2] * V[2][0]) + V[0][2] * (V[1][0] * V[2][1] - V[1][1] * V[2][0]);
                    if (d < 0.) { for (int e = 0; e < 3; ++e) { V[e][0] = -V[e][0]; } }
                    matrixToQuat(V, &o->rot[k * 4]);
                    for (int e = 0; e < 3; ++e) { o->scale[k * 3 + e] = (float)(std::sqrt( std::max(0., w[e]) ) * p.size); }
                }
                for (int band = 0, f = 0; (band < 3) && (f < t); f += 2 * band + 3, ++band) {
                    const int m = 2 * band + 3;
                    for (int x = 0; x < m; ++x) {
                        for (int ch = 0; ch < 3; ++ch) {
                            double v = 0.;
                            for (int y = 0; y < m; ++y) { v += turn.m[band][x][y] * s.sh[(i * sT + f + y) * 3 + ch]; }
                            sh[(k * T + f + x) * 3 + ch] = (float)(v * s.shScale);
                        }
                    }
                }
            }
        });
        at += s.count;
    }
    o->setSh(sh);
    o->finish();

    return o;
}

bool
writeSplats(const std::string& f, const Splats& in, std::string* error)
{
    std::string l = f;
    std::transform( l.begin(), l.end(), l.begin(), [](unsigned char c) { return (char)std::tolower(c); } );
    const auto ends = [&](const char* e) { const size_t n = std::strlen(e); return (l.size() > n) && (l.compare(l.size() - n, n, e) == 0); };
    const bool ply = ends(".ply"), splat = ends(".splat"), spz = ends(".spz");
    if (!ply && !splat && !spz) {
        *error = "splats are written as .ply, .splat or .spz";

        return false;
    }
    std::shared_ptr<Splats> turned;
    const Splats* q = &in;
    if (!spz) {
        SplatPart p;
        p.splats = SplatsPtr( &in, [](const Splats*) {} );
        p.world.m[1][1] = p.world.m[2][2] = -1.;
        turned = joinSplats( std::vector<SplatPart>(1, p) );
        q = turned.get();
    }
    const Splats& s = *q;
    const size_t n = s.count;
    const int T = s.terms();
    std::vector<unsigned char> d;
    if (ply) {
        std::ostringstream h;
        h << "ply\nformat binary_little_endian 1.0\n";
        if (s.antialiased) { h << "comment SplatRenderMode: mip\n"; }
        h << "element vertex " << n << "\n";
        const char* a[6] = { "x", "y", "z", "f_dc_0", "f_dc_1", "f_dc_2" };
        const char* b[8] = { "opacity", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3" };
        for (int i = 0; i < 6; ++i) { h << "property float " << a[i] << "\n"; }
        for (int i = 0; i < T * 3; ++i) { h << "property float f_rest_" << i << "\n"; }
        for (int i = 0; i < 8; ++i) { h << "property float " << b[i] << "\n"; }
        h << "end_header\n";
        const std::string head = h.str();
        const size_t row = 14 + T * 3;
        d.resize(head.size() + n * row * 4);
        std::memcpy( d.data(), head.data(), head.size() );
        threads(n, [&](size_t x, size_t y) {
            std::vector<float> v(row);
            for (size_t i = x; i < y; ++i) {
                float* p = v.data();
                for (int k = 0; k < 3; ++k) { *p++ = s.pos[i * 3 + k]; }
                for (int k = 0; k < 3; ++k) { *p++ = (s.color[i * 3 + k] - 0.5f) / kC0; }
                for (int c = 0; c < 3; ++c) { for (int k = 0; k < T; ++k) { *p++ = s.sh[(i * T + k) * 3 + c] * s.shScale; } }
                const float al = std::max( 1e-6f, std::min(1.f - 1e-6f, s.alpha[i]) );
                *p++ = std::log( al / (1.f - al) );
                for (int k = 0; k < 3; ++k) { *p++ = std::log( std::max(1e-12f, s.scale[i * 3 + k]) ); }
                for (int k = 0; k < 4; ++k) { *p++ = s.rot[i * 4 + k]; }
                std::memcpy(&d[head.size() + i * row * 4], v.data(), row * 4);
            }
        });
    } else if (splat) {
        // the ones that matter most come first (programs show the file while it loads)
        std::vector<std::pair<float, size_t> > o(n);
        for (size_t i = 0; i < n; ++i) { o[i] = std::make_pair(-s.scale[i * 3] * s.scale[i * 3 + 1] * s.scale[i * 3 + 2] * s.alpha[i], i); }
        std::sort( o.begin(), o.end() );
        d.resize(n * 32);
        for (size_t k = 0; k < n; ++k) {
            const size_t i = o[k].second;
            unsigned char* p = &d[k * 32];
            std::memcpy(p, &s.pos[i * 3], 12);
            std::memcpy(p + 12, &s.scale[i * 3], 12);
            for (int c = 0; c < 3; ++c) { p[24 + c] = u8(s.color[i * 3 + c] * 255.); }
            p[27] = u8(s.alpha[i] * 255.);
            for (int c = 0; c < 4; ++c) { p[28 + c] = u8(s.rot[i * 4 + c] * 128. + 128.); }
        }
    } else {
        double most = 1e-9;
        for (float v : s.pos) { most = std::max( most, (double)std::fabs(v) ); }
        const int frac = std::max( 0, std::min( 16, (int)std::floor( std::log2(8388000. / most) ) ) );
        const size_t total = 16 + n * (9 + 1 + 3 + 3 + 4 + T * 3);
        if (total > 0x7fffffffu) {
            *error = "too many splats for .spz: write a .ply";

            return false;
        }
        std::vector<unsigned char> r;
        r.reserve(total);
        put<std::uint32_t>(&r, 0x5053474e);
        put<std::uint32_t>(&r, 3);
        put<std::uint32_t>(&r, (std::uint32_t)n);
        r.push_back( (unsigned char)s.degree );
        r.push_back( (unsigned char)frac );
        r.push_back(s.antialiased ? 1 : 0);
        r.push_back(0);
        const double k = std::ldexp(1., frac);
        for (size_t i = 0; i < n * 3; ++i) {
            const long v = std::lround( std::max( -8388607., std::min(8388607., s.pos[i] * k) ) );
            r.push_back( (unsigned char)(v & 255) ); r.push_back( (unsigned char)( (v >> 8) & 255 ) ); r.push_back( (unsigned char)( (v >> 16) & 255 ) );
        }
        for (size_t i = 0; i < n; ++i) { r.push_back( u8(s.alpha[i] * 255.) ); }
        for (size_t i = 0; i < n * 3; ++i) { r.push_back( u8( ( (s.color[i] - 0.5) / kC0 * 0.15 + 0.5 ) * 255. ) ); }
        for (size_t i = 0; i < n * 3; ++i) { r.push_back( u8( (std::log( std::max(1e-12f, s.scale[i]) ) + 10.) * 16. ) ); }
        for (size_t i = 0; i < n; ++i) {
            const float q4[4] = { s.rot[i * 4 + 1], s.rot[i * 4 + 2], s.rot[i * 4 + 3], s.rot[i * 4] };
            int big = 0;
            for (int e = 1; e < 4; ++e) { if (std::fabs(q4[e]) > std::fabs(q4[big])) { big = e; } }
            const bool neg = q4[big] < 0.f;
            std::uint32_t c = (std::uint32_t)big;
            for (int e = 0; e < 4; ++e) {
                if (e != big) {
                    const std::uint32_t m = std::min( 511u, (std::uint32_t)(511.f * std::fabs(q4[e]) / 0.70710678f + 0.5f) );
                    c = (c << 10) | ( (std::uint32_t)( (q4[e] < 0.f) != neg ) << 9 ) | m;
                }
            }
            put<std::uint32_t>(&r, c);
        }
        for (size_t i = 0; i < n; ++i) {
            for (int t = 0; t < T; ++t) {
                // coarser steps, like other programs do: much smaller files, no difference to see
                const int step = t < 3 ? 8 : 16;
                for (int c = 0; c < 3; ++c) {
                    const int v = (int)std::lround(s.sh[(i * T + t) * 3 + c] * s.shScale * 128.f) + 128;
                    r.push_back( (unsigned char)std::max( 0, std::min(255, (v + step / 2) / step * step) ) );
                }
            }
        }
        int len = 0;
        unsigned char* z = stbi_zlib_compress(r.data(), (int)r.size(), &len, 6);
        if ( !z || (len < 7) ) {
            std::free(z);
            *error = "the .spz could not be compressed";

            return false;
        }
        const unsigned char head[10] = { 0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255 };
        d.assign(head, head + 10);
        d.insert(d.end(), z + 2, z + len - 4);
        std::free(z);
        put<std::uint32_t>( &d, crc32(r.data(), r.size()) );
        put<std::uint32_t>( &d, (std::uint32_t)r.size() );
    }
    std::ofstream out(std::filesystem::u8path(f), std::ios::binary);
    out.write( (const char*)d.data(), (std::streamsize)d.size() );
    out.close();
    if (!out) {
        *error = "cannot write " + f;

        return false;
    }

    return true;
}

// ---------------------------------------------------------------- normals

std::shared_ptr<const std::vector<float> >
splatNormals(const Splats& s)
{
    typedef std::shared_ptr<const std::vector<float> > Ptr;
    static std::mutex m;
    static std::list<std::pair<std::uint64_t, Ptr> > kept;
    std::lock_guard<std::mutex> l(m);
    for (std::list<std::pair<std::uint64_t, Ptr> >::iterator it = kept.begin(); it != kept.end(); ++it) {
        if (it->first == s.id) {
            kept.splice(kept.begin(), kept, it);

            return kept.front().second;
        }
    }
    // cells of a few splats: the thin sides of all of them, by their size
    std::vector<float> e;
    for (size_t i = 0; i < s.count; i += std::max( (size_t)1, s.count / 50000 )) { e.push_back( std::max( s.scale[i * 3], std::max(s.scale[i * 3 + 1], s.scale[i * 3 + 2]) ) ); }
    float size = 1.f;
    if ( !e.empty() ) { std::nth_element( e.begin(), e.begin() + e.size() / 2, e.end() ); size = std::max(1e-6f, e[e.size() / 2] * 6.f); }
    struct Sum { double t[6] = { 0, 0, 0, 0, 0, 0 }; };
    std::unordered_map<Cell, int, CellHash> cells;
    std::vector<Sum> sum;
    std::vector<Cell> list;
    std::vector<int> of(s.count);
    for (size_t i = 0; i < s.count; ++i) {
        const float* p = &s.pos[i * 3];
        const float* c = &s.scale[i * 3];
        const auto cell = [&](float v) { return (int)std::max( -1e9f, std::min( 1e9f, std::floor(v / size) ) ); };
        const Cell k = { cell(p[0]), cell(p[1]), cell(p[2]), 0 };
        const std::pair<std::unordered_map<Cell, int, CellHash>::iterator, bool> r = cells.insert( std::make_pair(k, (int)sum.size()) );
        if (r.second) { sum.push_back( Sum() ); list.push_back(k); }
        of[i] = r.first->second;
        const int thin = c[0] <= c[1] ? (c[0] <= c[2] ? 0 : 2) : (c[1] <= c[2] ? 1 : 2);
        double R[3][3];
        quatToMatrix(&s.rot[i * 4], R);
        const double a = c[(thin + 1) % 3], b = c[(thin + 2) % 3], flat = 1. - c[thin] / std::max( 1e-12, std::min(a, b) ), w = std::min(a, (double)size) * std::min(b, (double)size) * s.alpha[i] * flat;
        const double n[3] = { R[0][thin], R[1][thin], R[2][thin] };
        double* t = sum[of[i]].t;
        t[0] += w * n[0] * n[0]; t[1] += w * n[1] * n[1]; t[2] += w * n[2] * n[2]; t[3] += w * n[0] * n[1]; t[4] += w * n[0] * n[2]; t[5] += w * n[1] * n[2];
    }
    std::vector<float> cn(sum.size() * 4);
    threads(sum.size(), [&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            double t[6] = { 0, 0, 0, 0, 0, 0 };
            for (int z = -1; z <= 1; ++z) {
                for (int y = -1; y <= 1; ++y) {
                    for (int x = -1; x <= 1; ++x) {
                        const Cell k = { list[i].x + x, list[i].y + y, list[i].z + z, 0 };
                        const std::unordered_map<Cell, int, CellHash>::const_iterator it = cells.find(k);
                        if ( it != cells.end() ) {
                            const double g = x || y || z ? 0.35 : 1.;
                            for (int q = 0; q < 6; ++q) { t[q] += g * sum[it->second].t[q]; }
                        }
                    }
                }
            }
            double A[3][3] = { { t[0], t[3], t[4] }, { t[3], t[1], t[5] }, { t[4], t[5], t[2] } }, V[3][3], w[3];
            eigen(A, V, w);
            const int k = w[0] >= w[1] ? (w[0] >= w[2] ? 0 : 2) : (w[1] >= w[2] ? 1 : 2);
            const double all = w[0] + w[1] + w[2];
            for (int q = 0; q < 3; ++q) { cn[i * 4 + q] = (float)V[q][k]; }
            cn[i * 4 + 3] = all > 1e-20 ? (float)std::max( 0., std::min(1., (w[k] / all - 0.4) / 0.4) ) : 0.f;
        }
    });
    std::shared_ptr<std::vector<float> > r = std::make_shared<std::vector<float> >(s.count * 4);
    for (size_t i = 0; i < s.count; ++i) { std::memcpy(&(*r)[i * 4], &cn[(size_t)of[i] * 4], 16); }
    kept.push_front( std::make_pair(s.id, Ptr(r)) );
    if (kept.size() > 4) {
        kept.pop_back();
    }

    return r;
}
} // namespace Solv3D
