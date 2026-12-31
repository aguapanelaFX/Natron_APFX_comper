/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvFog.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

namespace Solv3D {

static double
unit(double v)
{
    return v <= 0. ? 0. : (v >= 1. ? 1. : v);
}

static double
curved(int curve, double t)
{
    t = unit(t);
    switch (curve) {
    case Fog::eSmooth: return t * t * (3. - 2. * t);
    case Fog::eSlow: return t * t;
    case Fog::eFast: return t * (2. - t);
    default: return t;
    }
}

// the world without its scale: for noise that goes with the prim
static Mat4
withoutScale(const Mat4& w)
{
    Mat4 r = w;
    for (int c = 0; c < 3; ++c) {
        const double l = std::sqrt(w.m[0][c] * w.m[0][c] + w.m[1][c] * w.m[1][c] + w.m[2][c] * w.m[2][c]);
        for (int k = 0; k < 3; ++k) { r.m[k][c] = l > 1e-12 ? w.m[k][c] / l : (k == c ? 1. : 0.); }
    }

    return r;
}

double
fogDensity(const Fog& f, const Mat4& toShape, const Mat4& toNoise, const Vec3& at, const double s[2], double z)
{
    // how far inside of every side: 0 at the border, 1 where the soft part ends
    double t[12];
    int n = 0;
    double u[3] = { s[0], s[1], f.to > f.from ? (z - f.from) / (f.to - f.from) : 0. };
    if (f.shape == Fog::eCamera) {
        if ( (z <= f.from) || (z >= f.to) ) {
            return 0.;
        }
        if (f.in > 0.) { t[n++] = (z - f.from) / f.in; }
        if (f.out > 0.) { t[n++] = (f.to - z) / f.out; }
    } else {
        const Vec3 q = toShape.point(at);
        u[0] = q.x + 0.5; u[1] = q.y + 0.5; u[2] = q.z + 0.5;
        if (f.shape == Fog::eBall) {
            const double r = 2. * std::sqrt( dot(q, q) );
            if (r >= 1.) {
                return 0.;
            }
            if (f.feather[0] > 0.) { t[n++] = (1. - r) / f.feather[0]; }
        } else {
            for (int i = 0; i < 3; ++i) {
                if ( (u[i] <= 0.) || (u[i] >= 1.) ) {
                    return 0.;
                }
                if (f.feather[i * 2] > 0.) { t[n++] = u[i] / f.feather[i * 2]; }
                if (f.feather[i * 2 + 1] > 0.) { t[n++] = (1. - u[i]) / f.feather[i * 2 + 1]; }
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (f.frame[i * 2] > 0.) { t[n++] = s[i] / f.frame[i * 2]; }
        if (f.frame[i * 2 + 1] > 0.) { t[n++] = (1. - s[i]) / f.frame[i * 2 + 1]; }
    }
    double d = f.density;
    if ( (f.clear > 0.) || (f.fade > 0.) ) {
        d *= f.fade > 0. ? curved(Fog::eSmooth, (z - f.clear) / f.fade) : (z >= f.clear ? 1. : 0.);
    }
    bool soft = false;
    for (int i = 0; i < n; ++i) {
        if (t[i] <= 0.) {
            return 0.;
        }
        soft = soft || (t[i] < 1.);
    }
    for (int i = 0; (d > 0.) && (i < 3); ++i) {
        const Fog::Ramp& r = f.ramp[i];
        if (!r.on) {
            continue;
        }
        const double c = f.rampInScene ? (i == 0 ? at.x : i == 1 ? at.y : at.z) : u[i];
        const double k = std::fabs(r.p1 - r.p0) > 1e-12 ? (c - r.p0) / (r.p1 - r.p0) : (c >= r.p0 ? 1. : 0.);
        d *= std::max( 0., r.v0 + (r.v1 - r.v0) * curved(f.rampCurve, k) );
    }
    if (d <= 0.) {
        return 0.;
    }
    const Vec3 w = f.noiseMoves ? toNoise.point(at) : at;
    const double p[3] = { w.x, w.y, w.z };
    if (soft) {
        // the noise takes most at the border and nothing where the soft part ends
        const double e = f.tear > 0. ? unit(f.tear) * 0.98 * SolvDeep::noiseAt(f.tearNoise, p) : 0.;
        for (int i = 0; i < n; ++i) {
            if (t[i] < 1.) { d *= curved( f.featherCurve, (t[i] - e) / (1. - e) ); }
        }
        if (d <= 1e-6 * f.density) {
            return 0.;
        }
    }
    double v = 1.;
    for (int i = 0; i < 3; ++i) {
        const Fog::Layer& l = f.layer[i];
        if (l.amount <= 0.) {
            continue;
        }
        const double a = unit(l.amount);
        if ( (v <= 0.) && ( (l.mix == Fog::eMultiply) || (l.mix == Fog::eSubtract) ) ) {
            continue;
        }
        const double q = SolvDeep::noiseAt(l.noise, p);
        switch (i == 0 ? (int)Fog::eMultiply : l.mix) {
        case Fog::eAdd: v = std::min(1., v + a * q); break;
        case Fog::eSubtract: v = std::max(0., v - a * q); break;
        case Fog::eMax: v = std::max(v, a * q); break;
        default: v *= 1. - a + a * q; break;
        }
    }

    return d * v;
}

namespace {

// one bank, ready for a view
struct Bank
{
    const Fog* f = nullptr;
    const FogItem* item = nullptr;
    Mat4 toShape, toNoise;
    double step = 1., shift = 0.;   // sheet k: depth from k * step - shift
    int k0 = 0, count = 0;          // sheets that can be seen
    double z0 = 0., z1 = 0.;        // depths of the whole bank
    int coarse = 1;
};

struct Ray
{
    Vec3 o, d;                      // place at depth z = o + d * z
    double length;                  // of the way for one unit of depth
};

// ray through a place of the picture
struct Rays
{
    explicit Rays(const FogView& v) : v(v), back( v.clip.inverse() ) {}

    Ray at(double px, double py) const
    {
        const double nx = (px + v.originX - v.formatX1) / (v.formatX2 - v.formatX1) * 2. - 1., ny = (py + v.originY - v.formatY1) / (v.formatY2 - v.formatY1) * 2. - 1.;
        const Vec3 a = back.point( Vec3(nx, ny, -1.) ), b = back.point( Vec3(nx, ny, 0.) );
        const double za = -v.view.point(a).z, zb = -v.view.point(b).z, dz = zb - za;
        Ray r;
        r.d = (b - a) * ( 1. / (std::fabs(dz) > 1e-12 ? dz : 1e-12) );
        r.o = a - r.d * za;
        r.length = std::sqrt( dot(r.d, r.d) );

        return r;
    }

    const FogView& v;
    Mat4 back;
};

// the part of the ray inside of the shape
bool
span(const Bank& b, const Ray& r, const FogView& v, double* z0, double* z1)
{
    *z0 = std::max(b.z0, v.nearClip);
    *z1 = std::min(b.z1, v.farClip);
    const Fog& f = *b.f;
    if ( (f.shape == Fog::eBox) || (f.shape == Fog::eBall) ) {
        const Vec3 o = b.toShape.point(r.o), d = b.toShape.vector(r.d);
        if (f.shape == Fog::eBall) {
            const double A = dot(d, d), B = dot(o, d), C = dot(o, o) - 0.25, D = B * B - A * C;
            if ( (D <= 0.) || (A <= 0.) ) {
                return false;
            }
            const double q = std::sqrt(D);
            *z0 = std::max( *z0, (-B - q) / A );
            *z1 = std::min( *z1, (-B + q) / A );
        } else {
            const double oo[3] = { o.x, o.y, o.z }, dd[3] = { d.x, d.y, d.z };
            for (int i = 0; i < 3; ++i) {
                if (std::fabs(dd[i]) < 1e-15) {
                    if (std::fabs(oo[i]) >= 0.5) {
                        return false;
                    }
                    continue;
                }
                const double a = (-0.5 - oo[i]) / dd[i], c = (0.5 - oo[i]) / dd[i];
                *z0 = std::max( *z0, std::min(a, c) );
                *z1 = std::min( *z1, std::max(a, c) );
            }
        }
    }
    if (f.clear > 0. && !f.locked) { *z0 = std::max(*z0, f.clear); }

    return *z1 > *z0;
}

// the values of all the sheets for one place of the picture: od and colour * od
void
column(const Bank& b, const Rays& rays, double px, double py, float* out, float* range)
{
    const FogView& v = rays.v;
    const Fog& f = *b.f;
    std::memset( out, 0, sizeof(float) * 4 * b.count );
    const Ray r = rays.at(px, py);
    double z0, z1;
    if ( !span(b, r, v, &z0, &z1) ) {
        return;
    }
    double s[2] = { (px + v.originX - v.formatX1) / (v.formatX2 - v.formatX1), (py + v.originY - v.formatY1) / (v.formatY2 - v.formatY1) };
    const int looks = std::max( 1, std::min(8, f.looks) );
    // even between neighbours, so that the soft shadows do not make rings
    const double n0 = 52.9829189 * ( 0.06711056 * px + 0.00583715 * py - std::floor(0.06711056 * px + 0.00583715 * py) ), noise = n0 - std::floor(n0);
    double all = 0.;
    for (int i = 0; i < b.count; ++i) {
        const double za = std::max( z0, (b.k0 + i) * b.step - b.shift ), zb = std::min( z1, (b.k0 + i + 1) * b.step - b.shift );
        if (range) { range[i * 2] = (float)za; range[i * 2 + 1] = (float)zb; }
        if (zb <= za) {
            continue;
        }
        const bool lit = (f.light > 0.) && b.item->light;
        double sum = 0., l[3] = { 0, 0, 0 };
        for (int q = 0; q < looks; ++q) {
            const double z = za + (zb - za) * (q + 0.5) / looks;
            const Vec3 P = r.o + r.d * z;
            double zc = z;
            if (f.locked) {
                const double w = f.lockClip.m[3][0] * P.x + f.lockClip.m[3][1] * P.y + f.lockClip.m[3][2] * P.z + f.lockClip.m[3][3];
                zc = -f.lockView.point(P).z;
                if ( (zc <= 0.) || (std::fabs(w) < 1e-12) ) {
                    continue;
                }
                const Vec3 c = f.lockClip.point(P);
                s[0] = c.x * 0.5 + 0.5;
                s[1] = c.y * 0.5 + 0.5;
                if ( (f.shape == Fog::eCamera) && ( (s[0] <= 0.) || (s[0] >= 1.) || (s[1] <= 0.) || (s[1] >= 1.) ) ) {
                    continue;
                }
            }
            const double here = fogDensity(f, b.toShape, b.toNoise, P, s, zc);
            sum += here;
            if (lit && (here > 0.)) {
                // a sheet can be thicker than a beam: the light is looked up as often as the noise
                double e[3] = { 0, 0, 0 };
                b.item->light(P, r.d * (-1. / r.length), noise, e);
                for (int j = 0; j < 3; ++j) { l[j] += here * e[j]; }
            }
        }
        const double od = sum / looks * (zb - za) * r.length * 0.001;
        if (od <= 1e-7) {
            continue;
        }
        all += od;
        const double zm = 0.5 * (za + zb), k = f.colorTo > f.colorFrom ? unit( (zm - f.colorFrom) / (f.colorTo - f.colorFrom) ) : (zm >= f.colorFrom ? 1. : 0.);
        double c[3] = { f.nearColor.x + (f.farColor.x - f.nearColor.x) * k, f.nearColor.y + (f.farColor.y - f.nearColor.y) * k, f.nearColor.z + (f.farColor.z - f.nearColor.z) * k };
        if (lit) {
            for (int q = 0; q < 3; ++q) { c[q] *= 1. - f.light + f.light * l[q] / sum; }
        }
        out[i * 4] = (float)od;
        for (int q = 0; q < 3; ++q) { out[i * 4 + 1 + q] = (float)(c[q] * od); }
    }
    if ( (f.most < 1.) && (all > 0.) ) {
        // bends towards the limit and never gets over it
        const double M = std::max( 1e-6, -std::log1p( -unit(f.most) ) ), k = M * -std::expm1(-all / M) / all;
        for (int i = 0; i < b.count * 4; ++i) { out[i] = (float)(out[i] * k); }
    }
}

// depth range of the corners, seen from the camera
void
prepare(Bank* b, const FogView& v)
{
    const Fog& f = *b->f;
    const Mat4& w = b->item->world;
    b->toShape = w.inverse();
    b->toNoise = withoutScale(w).inverse();
    b->coarse = std::max( 1, std::min(8, f.coarse) );
    const int sheets = std::max( 1, std::min(256, f.sheets) );
    double lo = std::numeric_limits<double>::max(), hi = -lo, extent;
    if ( (f.shape == Fog::eCamera) && !f.locked ) {
        lo = f.from;
        hi = f.to;
        extent = hi - lo;
    } else {
        Vec3 c[8];
        if (f.shape == Fog::eCamera) {
            const Mat4 back = f.lockClip.inverse(), toWorld = f.lockView.inverse();
            for (int i = 0; i < 4; ++i) {
                const Vec3 p = f.lockView.point( back.point( Vec3(i & 1 ? 1. : -1., i & 2 ? 1. : -1., -1.) ) ), q = f.lockView.point( back.point( Vec3(i & 1 ? 1. : -1., i & 2 ? 1. : -1., 0.) ) );
                const Vec3 d = (q - p) * ( 1. / std::max(1e-12, p.z - q.z) );   // one unit of depth
                for (int k = 0; k < 2; ++k) { c[i * 2 + k] = toWorld.point( p + d * ( (k ? f.to : f.from) + p.z ) ); }
            }
        } else {
            for (int i = 0; i < 8; ++i) { c[i] = w.point( Vec3(i & 1 ? 0.5 : -0.5, i & 2 ? 0.5 : -0.5, i & 4 ? 0.5 : -0.5) ); }
        }
        for (const Vec3& p : c) {
            const double z = -v.view.point(p).z;
            lo = std::min(lo, z);
            hi = std::max(hi, z);
        }
        extent = hi - lo;
    }
    b->z0 = lo;
    b->z1 = hi;
    b->step = std::max(1e-6, extent / sheets);
    // the sheets stay where they are when the camera goes forward
    b->shift = dot(v.eye, v.forward);
    b->shift -= std::floor(b->shift / b->step) * b->step;
    const double z0 = std::max(lo, v.nearClip), z1 = std::min(hi, v.farClip);
    if ( !(z1 > z0) || (f.density <= 0.) || (f.most <= 0.) ) {
        b->count = 0;

        return;
    }
    b->k0 = (int)std::floor( (z0 + b->shift) / b->step );
    b->count = std::max( 0, std::min( 520, (int)std::ceil( (z1 + b->shift) / b->step ) - b->k0 ) );
}
} // namespace

void
fogPieces(const std::vector<FogItem>& items, const FogView& v, const std::function<void(int x, int y, const FogPiece* p, int n)>& done)
{
    std::vector<Bank> banks;
    for (const FogItem& it : items) {
        Bank b;
        b.f = it.fog;
        b.item = &it;
        prepare(&b, v);
        if (b.count > 0) {
            banks.push_back(b);
        }
    }
    if ( banks.empty() || (v.width <= 0) || (v.height <= 0) ) {
        return;
    }
    const Rays rays(v);
    const int W = v.width, H = v.height;
    // blocks of rows in turn: fog is often only in a part of the picture
    const int block = 32, blocks = (H + block - 1) / block;
    const int threads = std::max( 1, std::min( blocks, v.threads > 0 ? v.threads : (int)std::max(1u, std::thread::hardware_concurrency() ) ) );
    const auto work = [&](int first) {
        std::vector<std::vector<float> > grid( banks.size() );
        std::vector<int> gw( banks.size() ), gy( banks.size() );
        std::vector<float> one, range;
        std::vector<FogPiece> list, parts;
        std::vector<float> cut;
        for (int bl = first; bl < blocks; bl += threads) {
            const int y0 = bl * block, y1 = std::min(H, y0 + block);
            // coarse places: at the pixels -0.5 + (i + 0.5) * n, so that they are also there around the border
            for (size_t q = 0; q < banks.size(); ++q) {
                const Bank& b = banks[q];
                const int n = b.coarse;
                if (n == 1) {
                    continue;
                }
                const int j0 = (int)std::floor( (y0 + 0.5) / n - 0.5 ), j1 = (int)std::floor( (y1 - 0.5) / n - 0.5 ) + 1;
                gw[q] = (int)std::floor( (W - 0.5) / n - 0.5 ) + 3;     // from -1
                gy[q] = j0;
                grid[q].resize( (size_t)gw[q] * (j1 - j0 + 1) * b.count * 4 );
                for (int j = j0; j <= j1; ++j) {
                    for (int i = 0; i < gw[q]; ++i) {
                        column(b, rays, (i - 1 + 0.5) * n, (j + 0.5) * n, &grid[q][( (size_t)(j - j0) * gw[q] + i ) * b.count * 4], nullptr);
                    }
                }
            }
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < W; ++x) {
                    list.clear();
                    int found = 0;
                    for (size_t q = 0; q < banks.size(); ++q) {
                        const Bank& b = banks[q];
                        const size_t before = list.size();
                        if (b.coarse == 1) {
                            one.resize(b.count * 4);
                            range.assign(b.count * 2, 0.f);
                            column(b, rays, x + 0.5, y + 0.5, &one[0], &range[0]);
                            for (int k = 0; k < b.count; ++k) {
                                if (one[k * 4] > 0.f) {
                                    const FogPiece p = { range[k * 2], range[k * 2 + 1], one[k * 4], { one[k * 4 + 1], one[k * 4 + 2], one[k * 4 + 3] } };
                                    list.push_back(p);
                                }
                            }
                        } else {
                            const int n = b.coarse;
                            const double u = (x + 0.5) / n - 0.5, w = (y + 0.5) / n - 0.5;
                            const int i = (int)std::floor(u), j = (int)std::floor(w);
                            const float a = (float)(u - i), c = (float)(w - j);
                            const float* g00 = &grid[q][( (size_t)(j - gy[q]) * gw[q] + (i + 1) ) * b.count * 4];
                            const float* g01 = g00 + (size_t)b.count * 4;
                            const float* g10 = g00 + (size_t)gw[q] * b.count * 4;
                            const float* g11 = g10 + (size_t)b.count * 4;
                            const float w00 = (1.f - a) * (1.f - c), w01 = a * (1.f - c), w10 = (1.f - a) * c, w11 = a * c;
                            for (int k = 0; k < b.count; ++k) {
                                float m[4];
                                for (int e = 0; e < 4; ++e) { m[e] = g00[k * 4 + e] * w00 + g01[k * 4 + e] * w01 + g10[k * 4 + e] * w10 + g11[k * 4 + e] * w11; }
                                if (m[0] > 0.f) {
                                    FogPiece p;
                                    p.a = (float)std::max( v.nearClip, std::max(b.z0, (b.k0 + k) * b.step - b.shift) );
                                    p.b = (float)std::min( b.z1, (b.k0 + k + 1) * b.step - b.shift );
                                    p.od = m[0];
                                    p.c[0] = m[1]; p.c[1] = m[2]; p.c[2] = m[3];
                                    if (p.b > p.a) { list.push_back(p); }
                                }
                            }
                        }
                        found += list.size() > before;
                    }
                    if ( list.empty() ) {
                        continue;
                    }
                    if (found == 1) {
                        done( x, y, &list[0], (int)list.size() );
                        continue;
                    }
                    // several banks in this pixel: cut at every border, what is in the same place is added
                    cut.clear();
                    for (const FogPiece& p : list) { cut.push_back(p.a); cut.push_back(p.b); }
                    std::sort( cut.begin(), cut.end() );
                    cut.erase( std::unique( cut.begin(), cut.end() ), cut.end() );
                    parts.clear();
                    for (size_t i = 0; i + 1 < cut.size(); ++i) {
                        FogPiece s = { cut[i], cut[i + 1], 0.f, { 0.f, 0.f, 0.f } };
                        for (const FogPiece& p : list) {
                            if ( (p.a <= s.a) && (p.b >= s.b) ) {
                                const float k = (s.b - s.a) / (p.b - p.a);
                                s.od += p.od * k;
                                for (int e = 0; e < 3; ++e) { s.c[e] += p.c[e] * k; }
                            }
                        }
                        if (s.od > 0.f) { parts.push_back(s); }
                    }
                    done( x, y, &parts[0], (int)parts.size() );
                }
            }
        }
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; ++t) { pool.emplace_back(work, t); }
    work(0);
    for (std::thread& t : pool) { t.join(); }
}

void
fogInFront(const FogPiece* p, int n, double z, float rgba[4])
{
    double open = 1., c[3] = { 0, 0, 0 };
    for (int i = 0; (i < n) && (p[i].a < z); ++i) {
        const double part = p[i].b <= z ? 1. : (z - p[i].a) / ( (double)p[i].b - p[i].a ), od = p[i].od * part;
        if (od <= 0.) {
            continue;
        }
        const double a = -std::expm1(-od), k = open * a / p[i].od;
        for (int e = 0; e < 3; ++e) { c[e] += p[i].c[e] * k; }
        open *= 1. - a;
    }
    for (int e = 0; e < 3; ++e) { rgba[e] = (float)c[e]; }
    rgba[3] = (float)(1. - open);
}

SolvDeep::MutablePtr
fogDeep(const std::vector<FogItem>& items, const FogView& v)
{
    std::vector<std::vector<std::pair<int, FogPiece> > > rows( std::max(0, v.height) );
    fogPieces( items, v, [&](int x, int y, const FogPiece* p, int n) {
        for (int i = 0; i < n; ++i) { rows[y].push_back( std::make_pair(x, p[i]) ); }
    } );
    const int X = (int)v.originX, Y = (int)v.originY;
    std::vector<std::vector<size_t> > start(v.height);
    for (int y = 0; y < v.height; ++y) {
        start[y].assign(v.width + 1, 0);
        for (const std::pair<int, FogPiece>& q : rows[y]) { ++start[y][q.first + 1]; }
        for (int x = 0; x < v.width; ++x) { start[y][x + 1] += start[y][x]; }
    }

    return SolvDeep::make(X, Y, X + v.width, Y + v.height, std::vector<std::string>(), [&](int x, int y, std::vector<SolvDeep::Sample>* s, std::vector<float>*) {
        const std::vector<size_t>& st = start[y - Y];
        for (size_t i = st[x - X]; i < st[x - X + 1]; ++i) {
            const FogPiece& p = rows[y - Y][i].second;
            SolvDeep::Sample q;
            q.z = p.a;
            q.zb = p.b;
            q.c[3] = (float)-std::expm1(-p.od);
            for (int e = 0; e < 3; ++e) { q.c[e] = p.c[e] / p.od * q.c[3]; }
            s->push_back(q);
        }
    }, SolvDeep::threadedRows);
}

std::vector<FogDot>
fogDots(const Fog& f, const Mat4& world, int n)
{
    std::vector<FogDot> r;
    const bool cam = f.shape == Fog::eCamera;
    if (cam && !f.locked) {
        return r;   // only the renderer knows where it is
    }
    Fog g = f;
    if (!cam) {
        std::fill(g.frame, g.frame + 4, 0.);
        g.clear = g.fade = 0.;
    }
    g.tearNoise.detail = std::min(2, g.tearNoise.detail);
    for (Fog::Layer& l : g.layer) { l.noise.detail = std::min(2, l.noise.detail); }
    const Mat4 toShape = world.inverse(), toNoise = withoutScale(world).inverse(), back = f.lockClip.inverse(), toWorld = f.lockView.inverse();
    double len[3] = { 1, 1, 1 };
    for (int c = 0; (c < 3) && !cam; ++c) { len[c] = std::sqrt(world.m[0][c] * world.m[0][c] + world.m[1][c] * world.m[1][c] + world.m[2][c] * world.m[2][c]); }
    const double longest = std::max( 1e-9, std::max( len[0], std::max(len[1], len[2]) ) );
    int k[3];
    for (int c = 0; c < 3; ++c) { k[c] = std::max( 4, std::min( n, (int)std::ceil(n * len[c] / longest) ) ); }
    for (int z = 0; z < k[2]; ++z) {
        for (int y = 0; y < k[1]; ++y) {
            for (int x = 0; x < k[0]; ++x) {
                const double u[3] = { (x + 0.5) / k[0], (y + 0.5) / k[1], (z + 0.5) / k[2] };
                FogDot d;
                double s[2] = { u[0], u[1] }, depth = 0.;
                if (cam) {
                    depth = f.from + (f.to - f.from) * u[2];
                    const Vec3 p = f.lockView.point( back.point( Vec3(s[0] * 2. - 1., s[1] * 2. - 1., -1.) ) ), q = f.lockView.point( back.point( Vec3(s[0] * 2. - 1., s[1] * 2. - 1., 0.) ) );
                    const Vec3 dir = (q - p) * ( 1. / std::max(1e-12, p.z - q.z) );
                    d.at = toWorld.point( p + dir * (depth + p.z) );
                    const double* m = f.lockClip.m[0];
                    const double wide = 2. * depth / std::max( 1e-9, std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]) );
                    d.size[0] = d.size[1] = wide / k[0];
                    d.size[2] = (f.to - f.from) / k[2];
                } else {
                    d.at = world.point( Vec3(u[0] - 0.5, u[1] - 0.5, u[2] - 0.5) );
                    for (int c = 0; c < 3; ++c) { d.size[c] = len[c] / k[c]; }
                }
                const double v = fogDensity(g, toShape, toNoise, d.at, s, depth), through = std::max( d.size[0], std::max(d.size[1], d.size[2]) );
                d.alpha = (float)-std::expm1(-v * through * 0.001);
                const double q = cam ? u[2] : 0.;
                d.rgb[0] = (float)(f.nearColor.x + (f.farColor.x - f.nearColor.x) * q);
                d.rgb[1] = (float)(f.nearColor.y + (f.farColor.y - f.nearColor.y) * q);
                d.rgb[2] = (float)(f.nearColor.z + (f.farColor.z - f.nearColor.z) * q);
                if (d.alpha > 0.004f) { r.push_back(d); }
            }
        }
    }

    return r;
}
} // namespace Solv3D
