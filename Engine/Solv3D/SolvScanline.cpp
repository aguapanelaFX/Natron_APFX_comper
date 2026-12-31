/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvScanline.h"
#include "SolvFog.h"
#include "SolvSplatRender.h"
#include "SolvSplatOps.h"
#include "SolvSplatTrace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

#include "SolvBvh.h"

namespace Solv3D {

static const double kPi = 3.14159265358979323846;

void
TexImage::sample(double px, double py, float* out) const
{
    // px, py: absolute pixel coordinates (pixel centres at +0.5)
    const double x = px - 0.5 - x1, y = py - 0.5 - y1;
    const int ix = (int)std::floor(x), iy = (int)std::floor(y);
    const float fx = (float)(x - ix), fy = (float)(y - iy);
    out[0] = out[1] = out[2] = out[3] = 0.f;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const int xx = ix + i, yy = iy + j;
            if ( (xx < 0) || (yy < 0) || (xx >= w) || (yy >= h) ) {
                continue;
            }
            const float wgt = (i ? fx : 1.f - fx) * (j ? fy : 1.f - fy);
            const float* p = &data[( (size_t)yy * w + xx ) * 4];
            for (int c = 0; c < 4; ++c) {
                out[c] += p[c] * wgt;
            }
        }
    }
}

void
TexImage::buildMips()
{
    mips.clear();
    const TexImage* prev = this;
    while ( (prev->w > 1) || (prev->h > 1) ) {
        TexImage n;
        n.w = std::max(1, prev->w / 2);
        n.h = std::max(1, prev->h / 2);
        n.data.assign( (size_t)n.w * n.h * 4, 0.f );
        for (int y = 0; y < n.h; ++y) {
            for (int x = 0; x < n.w; ++x) {
                for (int c = 0; c < 4; ++c) {
                    float acc = 0.f;
                    for (int j = 0; j < 2; ++j) {
                        for (int i = 0; i < 2; ++i) {
                            const int xx = std::min(prev->w - 1, 2 * x + i), yy = std::min(prev->h - 1, 2 * y + j);
                            acc += prev->data[( (size_t)yy * prev->w + xx ) * 4 + c];
                        }
                    }
                    n.data[( (size_t)y * n.w + x ) * 4 + c] = acc * 0.25f;
                }
            }
        }
        mips.push_back(n);
        prev = &mips.back();
        if (mips.size() > 16) {
            break;
        }
    }
}

void
TexImage::sampleLod(double px, double py, double lod, float* out) const
{
    if ( (lod <= 0.) || mips.empty() ) {
        sample(px, py, out);

        return;
    }
    const double L = std::min( lod, (double)mips.size() );
    const int l0 = (int)std::floor(L), l1 = std::min( (int)mips.size(), l0 + 1 );
    const float f = (float)(L - l0);
    auto at = [&](int l, float* o) {
        if (l == 0) {
            sample(px, py, o);

            return;
        }
        const TexImage& m = mips[l - 1];
        // continuous position in this level's pixels (the level starts at 0, 0)
        const double lx = (px - x1) * (double)m.w / w, ly = (py - y1) * (double)m.h / h;
        m.sample(lx, ly, o);
    };
    float a[4], b[4];
    at(l0, a);
    at(l1, b);
    for (int c = 0; c < 4; ++c) {
        out[c] = a[c] + (b[c] - a[c]) * f;
    }
}

namespace {

// separable reconstruction filters, x in pixels from the pixel centre, r = radius
inline double
filterWeight(ScanlineFilter f, double x, double r)
{
    const double ax = std::fabs(x);
    if (ax >= r) {
        return 0.;
    }
    switch (f) {
    case ScanlineFilter::Box:
        return 1.;
    case ScanlineFilter::Triangle:
        return 1. - ax / r;
    case ScanlineFilter::Gaussian: {
        const double sigma = r / 2.5;
        return std::exp( -0.5 * x * x / (sigma * sigma) ) - std::exp( -0.5 * r * r / (sigma * sigma) );
    }
    case ScanlineFilter::Mitchell: {
        const double B = 1. / 3., C = 1. / 3.;
        const double t = 2. * ax / r; // Mitchell-Netravali spans 2 units
        if (t < 1.) {
            return ( (12 - 9 * B - 6 * C) * t * t * t + (-18 + 12 * B + 6 * C) * t * t + (6 - 2 * B) ) / 6.;
        }
        return ( (-B - 6 * C) * t * t * t + (6 * B + 30 * C) * t * t + (-12 * B - 48 * C) * t + (8 * B + 24 * C) ) / 6.;
    }
    case ScanlineFilter::BlackmanHarris:
    default: {
        const double n = 0.5 + 0.5 * x / r; // 0..1 across the window
        const double a0 = 0.35875, a1 = 0.48829, a2 = 0.14128, a3 = 0.01168;
        return a0 - a1 * std::cos(2 * kPi * n) + a2 * std::cos(4 * kPi * n) - a3 * std::cos(6 * kPi * n);
    }
    }
}

struct EnvMips
{
    std::vector<std::vector<float> > lv; // rgb per level
    std::vector<int> w, h;

    void build(const TexImage& e)
    {
        int W = e.w, H = e.h;
        std::vector<float> base( (size_t)W * H * 3 );
        for (int i = 0; i < W * H; ++i) {
            const float a = e.data[(size_t)i * 4 + 3];
            for (int c = 0; c < 3; ++c) {
                base[(size_t)i * 3 + c] = e.data[(size_t)i * 4 + c] / (a > 1e-6f ? 1.f : 1.f); // environments are opaque
            }
        }
        lv.push_back(base); w.push_back(W); h.push_back(H);
        while ( (W > 4) && (H > 2) ) {
            const int nw = std::max(1, W / 2), nh = std::max(1, H / 2);
            std::vector<float> n( (size_t)nw * nh * 3, 0.f );
            const std::vector<float>& p = lv.back();
            for (int y = 0; y < nh; ++y) {
                for (int x = 0; x < nw; ++x) {
                    for (int c = 0; c < 3; ++c) {
                        float s = 0.f;
                        for (int j = 0; j < 2; ++j) {
                            for (int i = 0; i < 2; ++i) {
                                const int xx = std::min(W - 1, 2 * x + i), yy = std::min(H - 1, 2 * y + j);
                                s += p[( (size_t)yy * W + xx ) * 3 + c];
                            }
                        }
                        n[( (size_t)y * nw + x ) * 3 + c] = s * 0.25f;
                    }
                }
            }
            lv.push_back(n); w.push_back(nw); h.push_back(nh);
            W = nw; H = nh;
        }
    }

    void fetch(int l, double u, double v, float* out) const
    {
        const int W = w[l], H = h[l];
        double x = u * W - 0.5, y = v * H - 0.5;
        const int ix = (int)std::floor(x), iy = (int)std::floor(y);
        const float fx = (float)(x - ix), fy = (float)(y - iy);
        out[0] = out[1] = out[2] = 0.f;
        for (int j = 0; j < 2; ++j) {
            for (int i = 0; i < 2; ++i) {
                int xx = ( (ix + i) % W + W ) % W;                 // wraps around horizontally
                int yy = std::max( 0, std::min(H - 1, iy + j) );   // clamps at the poles
                const float wgt = (i ? fx : 1.f - fx) * (j ? fy : 1.f - fy);
                const float* p = &lv[l][( (size_t)yy * W + xx ) * 3];
                for (int c = 0; c < 3; ++c) {
                    out[c] += p[c] * wgt;
                }
            }
        }
    }

    // direction (Y up) -> lat-long, roughness 0..1 -> blurrier level
    void sample(const Vec3& d, double roughness, float* out) const
    {
        const double u = 0.5 + std::atan2(d.x, -d.z) / (2. * kPi);
        const double v = 0.5 + std::asin( std::max( -1., std::min(1., d.y) ) ) / kPi;
        const double L = std::max( 0., std::min(1., roughness) ) * (double)( lv.size() - 1 );
        const int l0 = (int)std::floor(L), l1 = std::min( (int)lv.size() - 1, l0 + 1 );
        const float f = (float)(L - l0);
        float a[3], b[3];
        fetch(l0, u, v, a);
        fetch(l1, u, v, b);
        for (int c = 0; c < 3; ++c) {
            out[c] = a[c] + (b[c] - a[c]) * f;
        }
    }
};

// dome light (HDRILight): reflections from the environment mips, diffuse from a small irradiance map
// (cosine-weighted sum of the environment, computed once per image)
struct DomeData
{
    EnvMips env;
    std::vector<float> irr; // rgb, IW x IH lat-long
    static const int IW = 32, IH = 16;

    static Vec3 dirOf(double u, double v)
    {
        // inverse of EnvMips::sample: u = 0.5 + atan2(x, -z) / 2pi, v = 0.5 + asin(y) / pi
        const double phi = (u - 0.5) * 2. * kPi, th = (v - 0.5) * kPi;
        const double c = std::cos(th);

        return Vec3( std::sin(phi) * c, std::sin(th), -std::cos(phi) * c );
    }

    void build(const TexImage& img)
    {
        env.build(img);
        // source level: the first one at most 64 wide
        size_t l = 0;
        while ( (l + 1 < env.lv.size()) && (env.w[l] > 64) ) {
            ++l;
        }
        const int SW = env.w[l], SH = env.h[l];
        const std::vector<float>& src = env.lv[l];
        std::vector<Vec3> sdir( (size_t)SW * SH );
        std::vector<double> sw( (size_t)SW * SH );
        for (int y = 0; y < SH; ++y) {
            const double v = (y + 0.5) / SH;
            const double solid = (2. * kPi / SW) * (kPi / SH) * std::cos( (v - 0.5) * kPi );
            for (int x = 0; x < SW; ++x) {
                sdir[(size_t)y * SW + x] = dirOf( (x + 0.5) / SW, v );
                sw[(size_t)y * SW + x] = solid;
            }
        }
        irr.assign( (size_t)IW * IH * 3, 0.f );
        for (int y = 0; y < IH; ++y) {
            for (int x = 0; x < IW; ++x) {
                const Vec3 n = dirOf( (x + 0.5) / IW, (y + 0.5) / IH );
                double acc[3] = { 0., 0., 0. };
                for (size_t i = 0; i < sdir.size(); ++i) {
                    const double c = dot(n, sdir[i]);
                    if (c <= 0.) {
                        continue;
                    }
                    const double w = c * sw[i];
                    acc[0] += src[i * 3] * w; acc[1] += src[i * 3 + 1] * w; acc[2] += src[i * 3 + 2] * w;
                }
                for (int ch = 0; ch < 3; ++ch) {
                    irr[( (size_t)y * IW + x ) * 3 + ch] = (float)(acc[ch] / kPi);
                }
            }
        }
    }

    // diffuse light arriving at a surface facing d (bilinear, wraps around)
    void irradiance(const Vec3& d, float* out) const
    {
        const double u = 0.5 + std::atan2(d.x, -d.z) / (2. * kPi);
        const double v = 0.5 + std::asin( std::max( -1., std::min(1., d.y) ) ) / kPi;
        const double fx = u * IW - 0.5, fy = v * IH - 0.5;
        const int ix = (int)std::floor(fx), iy = (int)std::floor(fy);
        const float ax = (float)(fx - ix), ay = (float)(fy - iy);
        out[0] = out[1] = out[2] = 0.f;
        for (int j = 0; j < 2; ++j) {
            for (int i = 0; i < 2; ++i) {
                const int xx = ( (ix + i) % IW + IW ) % IW;
                const int yy = std::max( 0, std::min(IH - 1, iy + j) );
                const float w = (i ? ax : 1.f - ax) * (j ? ay : 1.f - ay);
                const float* p = &irr[( (size_t)yy * IW + xx ) * 3];
                out[0] += p[0] * w; out[1] += p[1] * w; out[2] += p[2] * w;
            }
        }
    }
};

struct DomeEval
{
    const DomeData* data = nullptr;
    Mat4 toLocal;          // world direction -> environment direction (rotation of the light)
    Vec3 col;              // colour x intensity
    double saturation = 1., diffuse = 1., specular = 1.;

    void tint(float* c) const
    {
        const double lum = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
        const double k[3] = { col.x, col.y, col.z };
        for (int ch = 0; ch < 3; ++ch) {
            c[ch] = (float)( (lum + (c[ch] - lum) * saturation) * k[ch] );
        }
    }
};

// material values at one shading sample (the material with its maps applied)
struct ShadeParams
{
    Vec3 baseColor;
    double baseWeight, metalness, emission, specular;
    Vec3 specularColor;
    double roughness, ior, coat, coatRoughness;
    Vec3 emissionColor;
    double emissionWeight, opacity;

    explicit ShadeParams(const Material& m)
        : baseColor(m.baseColor), baseWeight(m.baseWeight), metalness(m.metalness), emission(m.emission)
        , specular(m.specular), specularColor(m.specularColor), roughness(m.roughness), ior(m.ior), coat(m.coat)
        , coatRoughness(m.coatRoughness), emissionColor(m.emissionColor), emissionWeight(m.emissionWeight), opacity(1.)
    {
    }
};

struct Tri
{
    // per vertex: world position, world normal, uv; screen x, y, 1/w, z/w
    Vec3 P[3], N[3];
    Vec2 T[3];
    double sx[3], sy[3], iw[3], zw[3];
    const Mesh* mesh;
    bool hasUV;
    bool textured = true; // render mode solid: no texture / projections
    double lodArea = 0.; // uv area / screen area (texture minification), 0 = unknown
    unsigned char edges = 0; // face edges among the triangle edges: bit0 = 0-1, bit1 = 1-2, bit2 = 2-0
    int lineMode = 0;        // 0 none, 1 wireframe only, 2 lines over the surface
    bool receiveShadow = true;
    bool catcher = false;    // shadow catcher
    // tangent frame from the uvs (normal maps), world space, not normalised
    Vec3 tg, bt;
    bool hasTangent = false;
};

// distance (pixels) from (px, py) to the nearest face edge of the triangle, large if none
double
edgeDistance(const Tri& t, double px, double py)
{
    double best = 1e30;
    for (int e = 0; e < 3; ++e) {
        if ( !( t.edges & (1 << e) ) ) {
            continue;
        }
        const int a = e, b = (e + 1) % 3;
        const double ex = t.sx[b] - t.sx[a], ey = t.sy[b] - t.sy[a];
        const double l2 = ex * ex + ey * ey;
        double u = l2 > 1e-12 ? ( (px - t.sx[a]) * ex + (py - t.sy[a]) * ey ) / l2 : 0.;
        u = std::max( 0., std::min(1., u) );
        const double dx = t.sx[a] + u * ex - px, dy = t.sy[a] + u * ey - py;
        best = std::min( best, std::sqrt(dx * dx + dy * dy) );
    }

    return best;
}

// pixel of a coordinate, inside lo..hi: a surface that passes under the camera reaches coordinates far larger than
// an int can hold
static inline int
pixelIn(double v, int lo, int hi)
{
    return v <= lo ? lo : (v >= hi ? hi : (int)v);
}

static const double kLineHalfWidth = 0.6; // pixels
static const size_t kRasterFrom = 30000;  // triangles from which the graphics card is worth the round trip

struct ClipVert
{
    double cx, cy, cz, cw; // clip space
    Vec3 P, N;
    Vec2 T;
};

ClipVert
lerpV(const ClipVert& a, const ClipVert& b, double t)
{
    ClipVert r;
    r.cx = a.cx + (b.cx - a.cx) * t; r.cy = a.cy + (b.cy - a.cy) * t; r.cz = a.cz + (b.cz - a.cz) * t; r.cw = a.cw + (b.cw - a.cw) * t;
    r.P = a.P + (b.P - a.P) * t; r.N = a.N + (b.N - a.N) * t;
    r.T.x = a.T.x + (b.T.x - a.T.x) * t; r.T.y = a.T.y + (b.T.y - a.T.y) * t;

    return r;
}

// clip-space point -> clip space (row-major Mat4, column vector)
inline void
toClip(const Mat4& m, const Vec3& p, double* c)
{
    for (int i = 0; i < 4; ++i) {
        c[i] = m.m[i][0] * p.x + m.m[i][1] * p.y + m.m[i][2] * p.z + m.m[i][3];
    }
}
// depth map seen from a projector (Project3D self occlusion): NDC depth per texel
struct OcclusionMap
{
    int W = 0, H = 0;
    Mat4 viewProj;
    std::vector<float> z;

    void build(const Mat4& vp, bool orthographic, const std::vector<std::array<Vec3, 3> >& world, int w, int h)
    {
        W = w; H = h; viewProj = vp; ortho = orthographic;
        z.assign( (size_t)W * H, std::numeric_limits<float>::max() );
        for (const std::array<Vec3, 3>& t : world) {
            double c[3][4];
            bool behind = false;
            for (int k = 0; k < 3; ++k) {
                toClip(vp, t[k], c[k]);
                if (c[k][3] <= 1e-6) {
                    behind = true;
                }
            }
            if (behind) {
                continue; // projector near plane: ignore (rare for occluders)
            }
            double sx[3], sy[3], sz[3];
            for (int k = 0; k < 3; ++k) {
                sx[k] = (c[k][0] / c[k][3] * 0.5 + 0.5) * W;
                sy[k] = (c[k][1] / c[k][3] * 0.5 + 0.5) * H;
                sz[k] = linearDepth(c[k]);
            }
            const double area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
            if (std::fabs(area) < 1e-12) {
                continue;
            }
            const int xa = pixelIn(std::floor( std::min( sx[0], std::min(sx[1], sx[2]) ) ), 0, W);
            const int xb = pixelIn(std::ceil( std::max( sx[0], std::max(sx[1], sx[2]) ) ), -1, W - 1);
            const int ya = pixelIn(std::floor( std::min( sy[0], std::min(sy[1], sy[2]) ) ), 0, H);
            const int yb = pixelIn(std::ceil( std::max( sy[0], std::max(sy[1], sy[2]) ) ), -1, H - 1);
            const double ia = 1. / area;
            for (int y = ya; y <= yb; ++y) {
                for (int x = xa; x <= xb; ++x) {
                    const double px = x + 0.5, py = y + 0.5;
                    const double w0 = ( (sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py) ) * ia;
                    const double w1 = ( (sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py) ) * ia;
                    const double w2 = 1. - w0 - w1;
                    if ( (w0 < 0) || (w1 < 0) || (w2 < 0) ) {
                        continue;
                    }
                    // linear depth is not linear in screen space (perspective): interpolate 1/z
                    const float zz = (float)( ortho ? (w0 * sz[0] + w1 * sz[1] + w2 * sz[2])
                                                    : 1. / (w0 / sz[0] + w1 / sz[1] + w2 / sz[2]) );
                    float& d = z[(size_t)y * W + x];
                    if (zz < d) {
                        d = zz;
                    }
                }
            }
        }
    }

    // true when the point is behind something else seen from the projector
    bool occluded(const Vec3& P) const
    {
        double c[4];
        toClip(viewProj, P, c);
        if (c[3] <= 1e-9) {
            return false;
        }
        const double nx = c[0] / c[3], ny = c[1] / c[3], lz = linearDepth(c);
        const int x = (int)std::floor( (nx * 0.5 + 0.5) * W ), y = (int)std::floor( (ny * 0.5 + 0.5) * H );
        if ( (x < 0) || (y < 0) || (x >= W) || (y >= H) ) {
            return false;
        }
        const float best = z[(size_t)y * W + x];
        return lz > best * 1.01 + 1e-4; // 1% relative bias: no self shadowing on curved surfaces
    }

    bool ortho = false;
    // distance along the projector axis: w for perspective, z for orthographic (both increase away from it)
    double linearDepth(const double* c) const
    {
        return ortho ? (c[2] + 1.) * 0.5 + 1e-6 : std::max(1e-9, c[3]);
    }
};

template <typename F>
void
parallelRange(int n, int grain, int threads, const F& f)
{
    const int hw = threads > 0 ? threads : (int)std::max(1u, std::thread::hardware_concurrency() );
    const int t = std::max( 1, std::min(hw, n / std::max(1, grain)) );
    std::vector<std::thread> pool;
    for (int i = 1; i < t; ++i) {
        pool.emplace_back( f, (int)( (long long)n * i / t ), (int)( (long long)n * (i + 1) / t ), i );
    }
    f( 0, (int)( (long long)n / t ), 0 );
    for (std::thread& th : pool) {
        th.join();
    }
}

// ---------------------------------------------------------------- lights and shadows
// shadow map seen from a light: linear depth per texel (perspective: distance along the light axis,
// orthographic: distance from the front plane)
struct ShadowView
{
    Mat4 vp;
    bool ortho = false;
    double n = 0.1, f = 1e5;
    int R = 0;
    double k = 1.;          // texels per scene unit (orthographic) or per unit at distance 1 (perspective)
    std::vector<float> z;
    std::vector<float> low; // nearest of every kCell x kCell texels
    int lowR = 0;
    enum { kCell = 16 };

    void finish()
    {
        lowR = (R + kCell - 1) / kCell;
        low.assign( (size_t)lowR * lowR, std::numeric_limits<float>::max() );
        for (int y = 0; y < R; ++y) {
            float* l = &low[(size_t)(y / kCell) * lowR];
            const float* q = &z[(size_t)y * R];
            for (int x = 0; x < R; ++x) { l[x / kCell] = std::min(l[x / kCell], q[x]); }
        }
    }

    // nothing nearer than d within r texels
    bool freeAround(double u, double v, double r, double d) const
    {
        const auto cell = [&](double q) { return std::max( 0, std::min(R - 1, (int)q) ) / kCell; };
        const int x0 = cell(u - r), x1 = cell(u + r), y0 = cell(v - r), y1 = cell(v + r);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                if (low[(size_t)y * lowR + x] < d) { return false; }
            }
        }

        return true;
    }

    double lin(const double* c) const
    {
        if (ortho) {
            return ( (c[2] / c[3]) * 0.5 + 0.5 ) * (f - n) + n;
        }

        return c[3];
    }

    void build(const std::vector<std::array<Vec3, 3> >& world, int threads)
    {
        z.assign( (size_t)R * R, std::numeric_limits<float>::max() );
        const int count = (int)world.size();
        struct Flat { float x[3], y[3]; double z[3]; bool ok; };
        std::vector<Flat> flat(count);
        parallelRange(count, 20000, threads, [&](int a, int b, int) {
            for (int i = a; i < b; ++i) {
                Flat& t = flat[i];
                t.ok = true;
                for (int q = 0; q < 3 && t.ok; ++q) {
                    double c[4];
                    toClip(vp, world[i][q], c);
                    t.ok = c[3] > 1e-6;
                    t.x[q] = (float)( (c[0] / c[3] * 0.5 + 0.5) * R );
                    t.y[q] = (float)( (c[1] / c[3] * 0.5 + 0.5) * R );
                    t.z[q] = lin(c);
                }
            }
        });
        parallelRange(R, 64, threads, [&](int row0, int row1, int) {
            for (const Flat& t : flat) {
                if (!t.ok) {
                    continue;
                }
                const int ya = pixelIn(std::floor( std::min( t.y[0], std::min(t.y[1], t.y[2]) ) ), row0, row1);
                const int yb = pixelIn(std::ceil( std::max( t.y[0], std::max(t.y[1], t.y[2]) ) ), row0 - 1, row1 - 1);
                if (ya > yb) {
                    continue;
                }
                const int xa = pixelIn(std::floor( std::min( t.x[0], std::min(t.x[1], t.x[2]) ) ), 0, R);
                const int xb = pixelIn(std::ceil( std::max( t.x[0], std::max(t.x[1], t.x[2]) ) ), -1, R - 1);
                if (xa > xb) {
                    continue;
                }
                const double sx[3] = { t.x[0], t.x[1], t.x[2] }, sy[3] = { t.y[0], t.y[1], t.y[2] };
                const double area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
                if (std::fabs(area) < 1e-12) {
                    continue;
                }
                const double ia = 1. / area;
                for (int y = ya; y <= yb; ++y) {
                    for (int x = xa; x <= xb; ++x) {
                        const double px = x + 0.5, py = y + 0.5;
                        const double w0 = ( (sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py) ) * ia;
                        const double w1 = ( (sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py) ) * ia;
                        const double w2 = 1. - w0 - w1;
                        if ( (w0 < 0) || (w1 < 0) || (w2 < 0) ) {
                            continue;
                        }
                        const float zz = (float)( ortho ? (w0 * t.z[0] + w1 * t.z[1] + w2 * t.z[2])
                                                        : 1. / (w0 / t.z[0] + w1 / t.z[1] + w2 / t.z[2]) );
                        float& d = z[(size_t)y * R + x];
                        if (zz < d) {
                            d = zz;
                        }
                    }
                }
            }
        });
    }

    // where P lands: texel position and linear depth. false when outside the map
    bool locate(const Vec3& P, double* u, double* v, double* d) const
    {
        double c[4];
        toClip(vp, P, c);
        if (c[3] <= 1e-9) {
            return false;
        }
        const double nx = c[0] / c[3], ny = c[1] / c[3];
        if ( (nx < -1.) || (nx > 1.) || (ny < -1.) || (ny > 1.) ) {
            return false;
        }
        *u = (nx * 0.5 + 0.5) * R;
        *v = (ny * 0.5 + 0.5) * R;
        *d = lin(c);

        return true;
    }

    float at(double u, double v) const
    {
        const int x = std::max( 0, std::min(R - 1, (int)u) ), y = std::max( 0, std::min(R - 1, (int)v) );

        return z[(size_t)y * R + x];
    }
};

// Vogel disk (golden angle spiral): even coverage for any sample count, rotated per pixel
static inline void
vogel(int i, int n, double rot, double* x, double* y)
{
    const double r = std::sqrt( (i + 0.5) / n );
    const double a = i * 2.39996322972865332 + rot;
    *x = r * std::cos(a);
    *y = r * std::sin(a);
}

static inline double
hash01(unsigned int a, unsigned int b, unsigned int c)
{
    unsigned int h = a * 73856093u ^ b * 19349663u ^ c * 83492791u;
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;

    return (h & 0xffffff) / 16777216.;
}

// noise that is even between neighbours (interleaved gradient noise): the pixel filter averages it well
static inline double
pixelNoise(int x, int y)
{
    const double v = 0.06711056 * x + 0.00583715 * y;
    const double w = 52.9829189 * (v - std::floor(v));

    return w - std::floor(w);
}

struct LightEval
{
    int kind = 0;           // 0 point, 1 spot, 2 distant, 3 ambient
    Vec3 col;               // colour * intensity
    Vec3 pos, dir;          // dir: where the light points
    int falloff = 0;
    double cosInner = 1., cosOuter = 0.;
    bool shadows = false;
    double size = 0.;       // point / spot: radius (units); distant: tan(half angle)
    int samples = 16;
    double bias = 0.1;
    std::vector<ShadowView> views; // spot / distant: 1, point: 6 faces
    std::vector<ShadowView> bare;  // without the shadows of splats: for the splats themselves (empty = the same)

    // 1 = lit, 0 = in shadow. PCSS: blocker search, then a filter as wide as the penumbra.
    double visibility(const Vec3& P, double NdotL, double rot, bool forSplats = false) const
    {
        const std::vector<ShadowView>& views = forSplats && !bare.empty() ? bare : this->views;
        if ( !shadows || views.empty() ) {
            return 1.;
        }
        const ShadowView* sv = &views[0];
        if (views.size() == 6) {
            const Vec3 d = P - pos;
            const double ax = std::fabs(d.x), ay = std::fabs(d.y), az = std::fabs(d.z);
            const int face = (ax >= ay && ax >= az) ? (d.x > 0 ? 0 : 1) : (ay >= az ? (d.y > 0 ? 2 : 3) : (d.z > 0 ? 4 : 5) );
            sv = &views[face];
        }
        double u, v, dR;
        if ( !sv->locate(P, &u, &v, &dR) ) {
            return 1.;
        }
        const double tanT = std::sqrt( std::max(0., 1. - NdotL * NdotL) ) / std::max(0.05, NdotL);
        const double b = std::max(bias, dR * 0.0015) * ( 1. + std::min(4., tanT) );
        const double ref = dR - b;
        // texels for a world size at the receiver
        const double kR = sv->ortho ? sv->k : sv->k / std::max(1e-9, dR);
        // blocker search region
        double rs;
        if (sv->ortho) {
            rs = sv->k * size * std::max(0., dR - sv->n);
        } else {
            rs = kR * size * 4.;
        }
        rs = std::max( 1.5, std::min(48., rs) );
        if ( sv->freeAround(u, v, rs, ref) ) {
            return 1.;
        }
        // receiver slope: a tilted surface changes depth across the filter -> bias grows with the radius
        const double slope = std::min(4., tanT) / std::max(1e-9, kR);
        double sumB = 0.;
        int nB = 0;
        const int ns = 16;
        for (int i = 0; i < ns; ++i) {
            double ox, oy;
            vogel(i, ns, rot, &ox, &oy);
            const float zb = sv->at(u + ox * rs, v + oy * rs);
            if ( zb < ref - slope * rs * std::sqrt(ox * ox + oy * oy) ) {
                sumB += zb;
                ++nB;
            }
        }
        if (nB == 0) {
            return 1.;
        }
        const double dB = sumB / nB;
        double pen;
        if (sv->ortho) {
            pen = sv->k * (dR - dB) * size;
        } else {
            pen = kR * size * (dR - dB) / std::max(1e-6, dB);
        }
        const double rf = std::max( 1., std::min(48., pen) );
        int lit = 0;
        const int n = std::max(4, samples);
        for (int i = 0; i < n; ++i) {
            double ox, oy;
            vogel(i, n, rot + 1.3, &ox, &oy);
            if ( sv->at(u + ox * rf, v + oy * rf) >= ref - slope * rf * std::sqrt(ox * ox + oy * oy) ) {
                ++lit;
            }
        }

        return (double)lit / n;
    }

    // the same for a point in the air: four looks, close together
    double through(const Vec3& P, double noise) const
    {
        const std::vector<ShadowView>& views = this->views;
        if ( !shadows || views.empty() ) {
            return 1.;
        }
        const ShadowView* sv = &views[0];
        if (views.size() == 6) {
            const Vec3 d = P - pos;
            const double ax = std::fabs(d.x), ay = std::fabs(d.y), az = std::fabs(d.z);
            sv = &views[(ax >= ay && ax >= az) ? (d.x > 0 ? 0 : 1) : (ay >= az ? (d.y > 0 ? 2 : 3) : (d.z > 0 ? 4 : 5) )];
        }
        double u, v, z;
        if ( !sv->locate(P, &u, &v, &z) ) {
            return 1.;
        }
        z -= std::max(bias, z * 0.0015);
        int lit = 0;
        for (int i = 0; i < 4; ++i) {
            double x, y;
            vogel(i, 4, noise * 6.283185307, &x, &y);
            lit += sv->at(u + x * 2., v + y * 2.) >= z;
        }

        return lit * 0.25;
    }
};

static Mat4
orthoMatrix(double l, double r, double b, double t, double n, double f)
{
    Mat4 m;
    m.m[0][0] = 2. / (r - l); m.m[0][3] = -(r + l) / (r - l);
    m.m[1][1] = 2. / (t - b); m.m[1][3] = -(t + b) / (t - b);
    m.m[2][2] = -2. / (f - n); m.m[2][3] = -(f + n) / (f - n);

    return m;
}

static Mat4
perspMatrix(double fovDeg, double n, double f)
{
    Mat4 m;
    const double c = 1. / std::tan(fovDeg * kPi / 360.);
    m.m[0][0] = c; m.m[1][1] = c;
    m.m[2][2] = -(f + n) / (f - n); m.m[2][3] = -2. * f * n / (f - n);
    m.m[3][2] = -1.; m.m[3][3] = 0.;

    return m;
}

// a visible mesh in the world: gives any of its triangles
struct Geo
{
    const Mesh* look = 0;              // material, textures, projections
    std::shared_ptr<Mesh> displaced;   // displaced copy of the points (look keeps the rest)
    const Mesh* mesh = 0;              // points
    Mat4 world, nrm;
    std::vector<std::array<int, 3> > t3, fv;
    bool hasN = false, hasUV = false, receiveShadow = true, castShadow = true, textured = true, catcher = false;
    int lineMode = 0;

    // world space part of a triangle; lodArea = uv area per world area
    void triangle(int i, Tri* t) const
    {
        t->mesh = look;
        t->receiveShadow = receiveShadow;
        t->catcher = catcher;
        t->hasUV = hasUV;
        t->textured = textured;
        t->lineMode = lineMode;
        for (int k = 0; k < 3; ++k) {
            t->P[k] = world.point(mesh->points[t3[i][k]]);
            t->N[k] = hasN ? normalize( nrm.vector(mesh->normals[fv[i][k]]) ) : Vec3();
            if (hasUV) {
                t->T[k] = mesh->st[fv[i][k]];
            }
        }
        const Vec3 e1 = t->P[1] - t->P[0], e2 = t->P[2] - t->P[0];
        const Vec3 cr = cross(e1, e2);
        if (!hasN) {
            t->N[0] = t->N[1] = t->N[2] = normalize(cr);
        }
        // tangent frame of the triangle from its uvs (normal maps)
        t->hasTangent = false;
        t->lodArea = 0.;
        if (hasUV) {
            const double du1 = t->T[1].x - t->T[0].x, dv1 = t->T[1].y - t->T[0].y;
            const double du2 = t->T[2].x - t->T[0].x, dv2 = t->T[2].y - t->T[0].y;
            const double r = du1 * dv2 - du2 * dv1;
            if (std::fabs(r) > 1e-14) {
                const double ir = 1. / r;
                t->tg = (e1 * dv2 - e2 * dv1) * ir;
                t->bt = (e2 * du1 - e1 * du2) * ir;
                t->hasTangent = true;
            }
            const double wa = std::sqrt( dot(cr, cr) );
            t->lodArea = wa > 1e-20 ? std::fabs(r) / wa : 0.;
        }
    }
};

// every triangle of the scene for the rays, also those outside of the picture (built the first time a ray needs it)
struct RayScene
{
    std::shared_ptr<const Bvh> bvh;
    std::vector<std::pair<int, int> > tris; // geo, triangle

    void build(const std::vector<Geo>& geos, int threads)
    {
        size_t n = 0;
        for (const Geo& g : geos) {
            n += (g.lineMode == 1) ? 0 : g.t3.size();
        }
        tris.reserve(n);
        std::vector<Bvh::Triangle> soup(n);
        for (size_t gi = 0; gi < geos.size(); ++gi) {
            const Geo& g = geos[gi];
            if (g.lineMode == 1) {
                continue; // wireframe: nothing to meet
            }
            const size_t base = tris.size();
            for (size_t i = 0; i < g.t3.size(); ++i) {
                tris.push_back( std::make_pair( (int)gi, (int)i ) );
            }
            parallelRange( (int)g.t3.size(), 20000, threads, [&](int a, int b, int) {
                for (int i = a; i < b; ++i) {
                    for (int k = 0; k < 3; ++k) {
                        const Vec3 p = g.world.point(g.mesh->points[g.t3[i][k]]);
                        float* v = soup[base + i].v[k];
                        v[0] = (float)p.x; v[1] = (float)p.y; v[2] = (float)p.z;
                    }
                }
            } );
        }
        // the same surfaces as in a recent render (moving camera, new material): the same tree
        unsigned long long key = 1469598103934665603ULL ^ n;
        const unsigned int* w = n ? (const unsigned int*)&soup[0] : 0;
        for (size_t i = 0; i < n * 9; ++i) {
            key = (key ^ w[i]) * 1099511628211ULL;
        }
        static std::mutex mutex;
        static std::list<std::pair<unsigned long long, std::shared_ptr<const Bvh> > > recent;
        {
            std::lock_guard<std::mutex> l(mutex);
            for (const auto& e : recent) {
                if (e.first == key) {
                    bvh = e.second;

                    return;
                }
            }
        }
        std::shared_ptr<Bvh> made = std::make_shared<Bvh>();
        made->build( soup, threads > 0 ? threads : (int)std::max(1u, std::thread::hardware_concurrency() ) );
        bvh = made;
        std::lock_guard<std::mutex> l(mutex);
        recent.push_front( std::make_pair(key, bvh) );
        while (recent.size() > 3) {
            recent.pop_back();
        }
    }
};

// Displacement map: cuts the triangles so that their sides are about 'edge' pixels and moves the points along the
// normal. The cuts per side are the same for the whole mesh and points at the same place move the same way, so
// there are no cracks (as long as the map agrees on both sides of a uv seam).
static std::shared_ptr<Mesh>
displaceMesh(const Geo& g, const TexImage& map, double scale, int cuts, int threads)
{
    const Mesh& m = *g.mesh;
    // one normal per place
    struct Key { double x, y, z; bool operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; } };
    struct Hash { size_t operator()(const Key& k) const { const std::hash<double> h; return h(k.x) * 73856093u ^ h(k.y) * 19349663u ^ h(k.z) * 83492791u; } };
    std::unordered_map<Key, int, Hash> places;
    std::vector<int> place( m.points.size() );
    std::vector<Vec3> smooth;
    for (size_t i = 0; i < m.points.size(); ++i) {
        const Key k = { m.points[i].x + 0., m.points[i].y + 0., m.points[i].z + 0. };
        const auto it = places.insert( std::make_pair( k, (int)smooth.size() ) );
        if (it.second) {
            smooth.push_back( Vec3() );
        }
        place[i] = it.first->second;
    }
    for (const std::array<int, 3>& t : g.t3) {
        const Vec3 n = cross(m.points[t[1]] - m.points[t[0]], m.points[t[2]] - m.points[t[0]]);
        for (int k = 0; k < 3; ++k) {
            // weighted by the angle: quads cut in two triangles count once per corner
            const Vec3 a = normalize(m.points[t[(k + 1) % 3]] - m.points[t[k]]), b = normalize(m.points[t[(k + 2) % 3]] - m.points[t[k]]);
            smooth[place[t[k]]] = smooth[place[t[k]]] + normalize(n) * std::acos( std::max( -1., std::min( 1., dot(a, b) ) ) );
        }
    }
    for (Vec3& n : smooth) {
        n = normalize(n);
    }
    const double tw = map.fx2 - map.fx1, th = map.fy2 - map.fy1;
    const int nt = (int)g.t3.size(), perV = (cuts + 1) * (cuts + 2) / 2, perF = cuts * cuts;
    std::shared_ptr<Mesh> out = std::make_shared<Mesh>();
    out->points.resize( (size_t)nt * perV );
    out->faceVertexCounts.assign( (size_t)nt * perF, 3 );
    out->faceVertexIndices.resize( (size_t)nt * perF * 3 );
    out->normals.resize( (size_t)nt * perF * 3 );
    out->st.resize( (size_t)nt * perF * 3 );
    parallelRange(nt, std::max(1, 20000 / perF), threads, [&](int ta, int tb, int) {
        std::vector<Vec3> vn(perV);
        std::vector<Vec2> vt(perV);
        for (int i = ta; i < tb; ++i) {
            Vec3 p[3], n[3], sn[3];
            Vec2 uv[3];
            for (int k = 0; k < 3; ++k) {
                p[k] = m.points[g.t3[i][k]];
                n[k] = smooth[place[g.t3[i][k]]];
                sn[k] = g.hasN ? m.normals[g.fv[i][k]] : n[k];
                uv[k] = m.st[g.fv[i][k]];
            }
            const Vec3 e1 = p[1] - p[0], e2 = p[2] - p[0];
            const double du1 = uv[1].x - uv[0].x, dv1 = uv[1].y - uv[0].y, du2 = uv[2].x - uv[0].x, dv2 = uv[2].y - uv[0].y;
            const double det = du1 * dv2 - du2 * dv1;
            const bool flat = std::fabs(det) < 1e-14;
            const Vec3 pu = flat ? Vec3() : (e1 * dv2 - e2 * dv1) * (1. / det), pv = flat ? Vec3() : (e2 * du1 - e1 * du2) * (1. / det);
            // map detail that the new triangles can hold
            const double step = std::sqrt( std::fabs(det) * tw * th ) / cuts;
            const double lod = std::log2( std::max(1., step) );
            const double pxStep = std::max(1., step);
            const auto height = [&](double u, double v) {
                float c[4];
                map.sampleLod( std::max( map.fx1 + 0.5, std::min(map.fx2 - 0.5, map.fx1 + u * tw) ), std::max( map.fy1 + 0.5, std::min(map.fy2 - 0.5, map.fy1 + v * th) ), lod, c );

                return (double)c[0] * scale;
            };
            int q = 0;
            for (int a = 0; a <= cuts; ++a) {
                for (int b = 0; a + b <= cuts; ++b, ++q) {
                    const double w1 = (double)a / cuts, w2 = (double)b / cuts, w0 = 1. - w1 - w2;
                    vt[q].x = uv[0].x * w0 + uv[1].x * w1 + uv[2].x * w2;
                    vt[q].y = uv[0].y * w0 + uv[1].y * w1 + uv[2].y * w2;
                    const Vec3 dir = normalize(n[0] * w0 + n[1] * w1 + n[2] * w2);
                    const double u = vt[q].x, v = vt[q].y;
                    out->points[(size_t)i * perV + q] = p[0] * w0 + p[1] * w1 + p[2] * w2 + dir * height(u, v);
                    // the normal leans against the slope of the map
                    Vec3 N = normalize(sn[0] * w0 + sn[1] * w1 + sn[2] * w2);
                    const double vol = dot( N, cross(pu, pv) );
                    if (!flat && (std::fabs(vol) > 1e-20) ) {
                        const double hu = ( height(u + pxStep / tw, v) - height(u - pxStep / tw, v) ) / (2. * pxStep / tw);
                        const double hv = ( height(u, v + pxStep / th) - height(u, v - pxStep / th) ) / (2. * pxStep / th);
                        N = normalize( N - ( cross(pv, N) * hu + cross(N, pu) * hv ) * (1. / vol) );
                    }
                    vn[q] = N;
                }
            }
            // rows of small triangles
            const auto at = [&](int a, int b) { return a * (cuts + 1) - a * (a - 1) / 2 + b; };
            size_t f = (size_t)i * perF * 3;
            const auto corner = [&](int k) {
                out->faceVertexIndices[f] = (int)( (size_t)i * perV + k );
                out->normals[f] = vn[k];
                out->st[f] = vt[k];
                ++f;
            };
            for (int a = 0; a < cuts; ++a) {
                for (int b = 0; a + b < cuts; ++b) {
                    corner( at(a, b) ); corner( at(a + 1, b) ); corner( at(a, b + 1) );
                    if (a + b < cuts - 1) {
                        corner( at(a + 1, b) ); corner( at(a + 1, b + 1) ); corner( at(a, b + 1) );
                    }
                }
            }
        }
    });

    return out;
}

// per motion-blur step: camera, triangles, projector occlusion maps, lights + shadow maps
struct Step
{
    Mat4 view, viewProj;
    Vec3 camPos, forward;
    bool orthographic = false;
    // splats of the scene, and what their renderer needs of the camera
    std::vector<SplatItem> splats;
    std::vector<FogItem> fogs;
    Mat4 toPixel;                            // world -> pixels of the picture (times w), depth, w
    double nearClip = 0.01, farClip = 1e30;
    double lensPixels = 0., focus = 1.;      // depth of field: blur radius = lensPixels * |1 / focus - 1 / depth|
    std::vector<Tri> tris;
    std::map<const Projection*, std::shared_ptr<OcclusionMap> > occMaps;
    std::vector<LightEval> lights;
    std::vector<DomeEval> domes;
    Vec3 ambientLight;
    bool anyLight = false;
    // for the rays
    std::vector<Geo> geos;
    double pixelAngle = 0., pixelFixed = 0.; // size of a pixel: at distance 1 (perspective), anywhere (orthographic)
    Vec3 lo, hi;                             // bounds of the surfaces

    const RayScene& rayScene(int threads) const
    {
        std::call_once(*_raysOnce, [&]() { _rays->build(geos, threads); });

        return *_rays;
    }

    // the splats, for the rays
    const SplatRays& splatRays(int threads) const
    {
        std::call_once(*_splatOnce, [&]() { _splatRays = std::make_shared<SplatRays>(splats, threads); });

        return *_splatRays;
    }

private:
    std::shared_ptr<std::once_flag> _splatOnce = std::make_shared<std::once_flag>();
    mutable std::shared_ptr<SplatRays> _splatRays;
    std::shared_ptr<std::once_flag> _raysOnce = std::make_shared<std::once_flag>();
    std::shared_ptr<RayScene> _rays = std::make_shared<RayScene>();
};

// ---------------------------------------------------------------- shading
// the shading of a surface point, for the pixels and for what the rays find (reflections, behind transparency)
struct Shader
{
    const ScanlineSettings& s;
    const TextureResolver& textures;
    const EnvMips& env;
    // splats in reflections: soft, so the samples of a pixel share a few rays. One entry per pixel (rows: one thread each)
    struct Seen { float c[4]; unsigned int key; };
    std::vector<Seen>* seenSplats = nullptr;    // surface, coat
    int seenWidth = 0;

    // the env image + every dome light (rotated, tinted)
    void environmentAt(const Step& stp, const Vec3& R, double rough, float* e) const
    {
        e[0] = e[1] = e[2] = 0.f;
        if ( !env.lv.empty() ) {
            env.sample(R, rough, e);
        }
        for (const DomeEval& de : stp.domes) {
            if (de.specular <= 0.) {
                continue;
            }
            float d[3];
            de.data->env.sample( normalize( de.toLocal.vector(R) ), rough, d );
            de.tint(d);
            for (int ch = 0; ch < 3; ++ch) {
                e[ch] += (float)(d[ch] * de.specular);
            }
        }
    }

    // what a surface reflects: the scene where the rays meet it, the environment elsewhere
    void reflected(const Step& stp, const Tri& t, const Vec3& P, const Vec3& N, const Vec3& V, const Vec3& R, double rough, bool rays,
                   double travelled, int x, int y, int si, int nS, int bounce, int coat, float* e) const
    {
        environmentAt(stp, R, rough, e);
        if (!rays) {
            return;
        }
        // the face as it is (N can be smoothed or come from a normal map)
        Vec3 G = normalize( cross(t.P[1] - t.P[0], t.P[2] - t.P[0]) );
        if (dot(G, V) < 0.) {
            G = G * -1.;
        }
        const double spread = rough * rough; // width of the reflection lobe
        // the samples of the pixel share the rays; a second bounce uses one
        const int n = ( (spread < 1e-4) || (bounce > 0) ) ? 1 : std::max(1, (s.reflectionSamples + nS - 1) / nS);
        const Vec3 up = std::fabs(R.y) < 0.9 ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
        const Vec3 tx = normalize( cross(up, R) ), ty = cross(R, tx);
        // at the first bounce the anti-aliasing samples share one even set of rays
        const int set = (bounce == 0) ? nS : 1, own = (bounce == 0) ? si : 0;
        const double rot = (bounce == 0 ? pixelNoise(x, y) : hash01( (unsigned)x, (unsigned)y, (unsigned)si + 101u )) * 6.283185307;
        double sum[3] = { 0., 0., 0. };
        for (int i = 0; i < n; ++i) {
            Vec3 d = R;
            if (spread >= 1e-4) {
                // GGX-like: many rays near the mirror direction, a few far from it
                const int k = i * set + own;
                const double u = (k + hash01( (unsigned)x + 7u, (unsigned)y, 53u )) / ( (double)n * set );
                const double r = 2. * spread * std::sqrt( std::min( 25., u / std::max(1e-3, 1. - u) ) );
                const double a = k * 2.39996322972865332 + rot;
                d = normalize( R + tx * (r * std::cos(a)) + ty * (r * std::sin(a)) );
            }
            const double below = dot(d, G);
            if (below < 0.01) {
                d = normalize( d + G * (0.02 - below) );
            }
            float c[4];
            double pv[eScanlinePassCount][3];
            trace(stp, P + G * rayGap(P), d, travelled, x, y, si * 16 + i, nS, bounce + 1, rough, c, pv, nullptr,
                   stp.splats.empty() ? 0 : (bounce > 0 || n > 1 || !seenSplats ? 1 : 2 + coat), si, t.mesh);
            for (int ch = 0; ch < 3; ++ch) {
                sum[ch] += c[ch] + (1. - c[3]) * e[ch];
            }
        }
        for (int ch = 0; ch < 3; ++ch) {
            e[ch] = (float)(sum[ch] / n);
        }
    }

    // distance that keeps a ray from meeting the surface it starts on (coordinates are floats)
    static double rayGap(const Vec3& P)
    {
        return 1e-5 * ( 1. + std::fabs(P.x) + std::fabs(P.y) + std::fabs(P.z) );
    }

    // colour (premultiplied) and passes seen along a ray, through the transparent surfaces
    void trace(const Step& stp, const Vec3& from, const Vec3& d, double travelled, int x, int y, int si, int nS, int bounce, double rough,
               float* c, double pv[][3], const std::function<void(const Mesh*, const Vec3&, const float*, double)>* seen = nullptr,
               int splats = 0, int sample = 0, const Mesh* on = nullptr) const
    {
        // splats: 0 = not seen (they are in the picture already), 1 = seen, 2 / 3 = shared with the other samples of the pixel
        const bool coarse = rough > 0.1;
        const auto splatsTo = [&](double t0, double t1, const Mesh* behind, bool first) {
            float v[4];
            const SplatRays& sr = stp.splatRays(s.threads);
            if ( sr.empty() ) {
                return;
            }
            if ( (splats > 1) && first ) {
                Seen& q = seenSplats[splats - 2][(size_t)y * seenWidth + x];
                // a mirror needs few, the filter mixes the pixels around too
                const int few = std::min( nS, coarse ? std::max(8, s.reflectionSamples) : std::max(2, s.reflectionSamples / 2) );
                const std::uint64_t h = ( (std::uint64_t)(uintptr_t)on * 31u + (std::uint64_t)(uintptr_t)behind ) * 0x9E3779B97F4A7C15ull;
                const unsigned int key = (unsigned int)(h >> 32) * 257u + (unsigned int)( (long long)sample * few / nS ) + 1u;
                if (q.key != key) {
                    q.key = key;
                    sr.along(from, d, t0, t1, q.c, coarse);
                }
                std::memcpy(v, q.c, sizeof(v));
            } else {
                sr.along(from, d, t0, t1, v, coarse);
            }
            const float under = 1.f - c[3];
            for (int ch = 0; ch < 4; ++ch) { c[ch] += v[ch] * under; }
            for (int ch = 0; ch < 3; ++ch) { pv[eScanlinePassBase][ch] += v[ch] * under; }
        };
        c[0] = c[1] = c[2] = c[3] = 0.f;
        std::memset( pv, 0, sizeof(double) * 3 * eScanlinePassCount );
        const RayScene& rs = stp.rayScene(s.threads);
        if ( rs.bvh->empty() ) {
            if (splats) { splatsTo(rayGap(from), 1e30, nullptr, true); }

            return;
        }
        const float o[3] = { (float)from.x, (float)from.y, (float)from.z }, dir[3] = { (float)d.x, (float)d.y, (float)d.z };
        float start = (float)rayGap(from);
        double past = start;
        for (int layer = 0; layer < 24 && c[3] < 0.999f; ++layer) {
            Bvh::Hit hit;
            const bool any = rs.bvh->closest(o, dir, start, &hit);
            if (splats) {
                splatsTo(past, any ? hit.t : 1e30, any ? stp.geos[rs.tris[hit.tri].first].mesh : nullptr, layer == 0);
                past = hit.t;
                if (c[3] >= 0.999f) {
                    break;
                }
            }
            if (!any) {
                break;
            }
            start = hit.t + (float)std::max( rayGap(from), hit.t * 1e-6 );
            Tri t;
            const std::pair<int, int>& ref = rs.tris[hit.tri];
            stp.geos[ref.first].triangle(ref.second, &t);
            const double b1 = hit.b1, b2 = hit.b2, b0 = 1. - b1 - b2;
            const Vec3 P = t.P[0] * b0 + t.P[1] * b1 + t.P[2] * b2;
            Vec3 N = normalize(t.N[0] * b0 + t.N[1] * b1 + t.N[2] * b2);
            if (dot(N, d) > 0.) {
                N = N * -1.;
            }
            Vec2 uv;
            uv.x = t.T[0].x * b0 + t.T[1].x * b1 + t.T[2].x * b2;
            uv.y = t.T[0].y * b0 + t.T[1].y * b1 + t.T[2].y * b2;
            // texture detail: size of the pixel's cone where it meets the surface
            const double distance = travelled + hit.t;
            const double cone = stp.pixelFixed + stp.pixelAngle * distance + hit.t * rough * rough;
            const double lod = t.lodArea * cone * cone / std::max( 0.1, std::fabs( dot(N, d) ) );
            float lc[4] = { 0, 0, 0, 0 };
            double lp[eScanlinePassCount][3] = {};
            double op = 1.;
            surface(stp, t, b0, b1, P, N, d * -1., uv, lod, distance, x, y, si, nS, bounce, lc, lp, &op, 0);
            op = std::max( 0., std::min(1., op * t.mesh->material.opacity) );
            const double under = 1. - c[3];
            if (seen) {
                (*seen)(t.mesh, P, lc, op * under);
            }
            for (int ch = 0; ch < 4; ++ch) {
                c[ch] += (float)(lc[ch] * op * under);
            }
            for (int q = 0; q < eScanlinePassCount; ++q) {
                for (int ch = 0; ch < 3; ++ch) {
                    pv[q][ch] += lp[q][ch] * op * under;
                }
            }
        }
    }

    // part of the hemisphere closed by something nearer than 'dist': 0 open .. 1 closed
    double occlusion(const Step& stp, const Tri& t, const Vec3& P, const Vec3& N, const Vec3& V, int rays, double dist, int x, int y, int si, int nS) const
    {
        const RayScene& rs = stp.rayScene(s.threads);
        Vec3 G = normalize( cross(t.P[1] - t.P[0], t.P[2] - t.P[0]) );
        if (dot(G, V) < 0.) {
            G = G * -1.;
        }
        const Vec3 from = P + G * rayGap(P);
        const float o[3] = { (float)from.x, (float)from.y, (float)from.z };
        const Vec3 up = std::fabs(N.y) < 0.9 ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
        const Vec3 tx = normalize( cross(up, N) ), ty = cross(N, tx);
        const double rot = pixelNoise(x, y) * 6.283185307, jit = hash01( (unsigned)x + 3u, (unsigned)y + 5u, 31u );
        int closed = 0;
        for (int i = 0; i < rays; ++i) {
            const int k = i * nS + si;
            const double r2 = (k + jit) / ( (double)rays * nS ), r = std::sqrt(r2), a = k * 2.39996322972865332 + rot;
            const Vec3 d = tx * (r * std::cos(a)) + ty * (r * std::sin(a)) + N * std::sqrt( std::max(0., 1. - r2) );
            if (dot(d, G) <= 0.) {
                continue;
            }
            const float dir[3] = { (float)d.x, (float)d.y, (float)d.z };
            if ( rs.bvh->any(o, dir, (float)rayGap(from), (float)dist) ) {
                ++closed;
            }
        }

        return (double)closed / rays;
    }

    // N: facing the viewer. c: premultiplied by the texture alpha, not by the opacity.
    // lodArea: uv area per pixel. travelled: length of the path from the camera
    void surface(const Step& stp, const Tri& t, double b0, double b1, const Vec3& P, Vec3 N, const Vec3& V, const Vec2& uv, double lodArea,
                 double travelled, int x, int y, int si, int nS, int bounce, float* c, double pv[][3], double* opacityMap, float* shadow) const
    {
        const double b2 = 1. - b0 - b1;
        const Material& mat = t.mesh->material;
        ShadeParams mt(mat);
        // texture maps of the material (multiply their value; single values use the red channel)
        if ( t.textured && t.hasUV && mat.hasMaps() ) {
            for (int mi = 0; mi < Material::eMapCount; ++mi) {
                if ( !mat.maps[mi] || (mi == Material::eMapDisplacement) ) {
                    continue;
                }
                const TexImage* tex = textures(mat.maps[mi]);
                if (!tex) {
                    continue;
                }
                const double tw = tex->fx2 - tex->fx1, thh = tex->fy2 - tex->fy1;
                double lod = 0.;
                if ( s.textureFiltering && (lodArea > 0.) ) {
                    lod = 0.5 * std::log2( std::max(1e-12, lodArea * tw * thh) );
                }
                float mv[4];
                tex->sampleLod( tex->fx1 + uv.x * tw, tex->fy1 + uv.y * thh, lod, mv );
                // colour maps are premultiplied images: un-premultiply
                if ( (mv[3] > 1e-6f) && (mv[3] < 0.999f) ) {
                    mv[0] /= mv[3]; mv[1] /= mv[3]; mv[2] /= mv[3];
                }
                const double r = mv[0];
                switch (mi) {
                case Material::eMapBaseWeight: mt.baseWeight *= r; break;
                case Material::eMapMetalness: mt.metalness *= r; break;
                case Material::eMapSpecular: mt.specular *= r; break;
                case Material::eMapSpecularColor: mt.specularColor = Vec3(mt.specularColor.x * mv[0], mt.specularColor.y * mv[1], mt.specularColor.z * mv[2]); break;
                case Material::eMapRoughness: mt.roughness *= r; break;
                case Material::eMapCoat: mt.coat *= r; break;
                case Material::eMapCoatRoughness: mt.coatRoughness *= r; break;
                case Material::eMapEmissionColor: mt.emissionColor = Vec3(mt.emissionColor.x * mv[0], mt.emissionColor.y * mv[1], mt.emissionColor.z * mv[2]); break;
                case Material::eMapEmissionWeight: mt.emissionWeight *= r; break;
                case Material::eMapOpacity: mt.opacity *= r; break;
                case Material::eMapNormal:
                    if (t.hasTangent) {
                        // tangent-space normal map (OpenGL convention, +Y up)
                        const double st = mat.normalStrength;
                        const double nx = (mv[0] * 2. - 1.) * st, ny = (mv[1] * 2. - 1.) * st, nz = mv[2] * 2. - 1.;
                        Vec3 tg = t.tg - N * dot(N, t.tg);
                        const double tl = std::sqrt( dot(tg, tg) );
                        if (tl > 1e-12) {
                            tg = tg * (1. / tl);
                            Vec3 bt = cross(N, tg);
                            if (dot(bt, t.bt) < 0.) {
                                bt = bt * -1.;
                            }
                            const Vec3 nn = normalize(tg * nx + bt * ny + N * std::max(0.05, nz) );
                            if ( dot(nn, nn) > 0.5 ) {
                                N = nn;
                            }
                        }
                    }
                    break;
                default: break;
                }
            }
            mt.roughness = std::max( 0., std::min(1., mt.roughness) );
            mt.coatRoughness = std::max( 0., std::min(1., mt.coatRoughness) );
        }
        *opacityMap = mt.opacity;
        float base[4] = { 1.f, 1.f, 1.f, 1.f };
        bool textured = false;
        if (t.textured && t.mesh->texture && t.hasUV) {
            const TexImage* tex = textures(t.mesh->texture);
            if (tex) {
                const double tw = tex->fx2 - tex->fx1, thh = tex->fy2 - tex->fy1;
                double lod = 0.;
                if ( s.textureFiltering && (lodArea > 0.) ) {
                    lod = 0.5 * std::log2( std::max(1e-12, lodArea * tw * thh) );
                }
                tex->sampleLod( tex->fx1 + uv.x * tw, tex->fy1 + uv.y * thh, lod, base );
                textured = true;
            }
        }
        // projections (Project3D): later ones go over earlier ones; a projected surface
        // without its own texture starts transparent (only the projections show)
        if ( !textured && t.textured && !t.mesh->projections.empty() ) {
            base[0] = base[1] = base[2] = base[3] = 0.f;
            textured = true;
        }
        for (const Projection& pr : t.mesh->projections) {
            if (!t.textured) {
                break;
            }
            const TexImage* tex = textures(pr.texture);
            if (!tex) {
                continue;
            }
            if (pr.projectOn != 0) {
                // front / back as seen from the projector (geometric normal, not the flipped one)
                const Vec3 gN = normalize(t.N[0] * b0 + t.N[1] * b1 + t.N[2] * b2);
                const Vec3 toProj = pr.orthographic ? pr.forward * -1. : pr.origin - P;
                const bool front = dot(gN, toProj) >= 0.;
                if ( front != (pr.projectOn == 1) ) {
                    continue;
                }
            }
            if (pr.occlusion) {
                std::map<const Projection*, std::shared_ptr<OcclusionMap> >::const_iterator om = stp.occMaps.find(&pr);
                if ( (om != stp.occMaps.end()) && om->second->occluded(P) ) {
                    continue;
                }
            }
            double cc[4];
            toClip(pr.viewProj, P, cc);
            if (cc[3] <= 1e-9) {
                continue;
            }
            const double nx = cc[0] / cc[3], ny = cc[1] / cc[3];
            if ( pr.crop && ( (nx < -1) || (nx > 1) || (ny < -1) || (ny > 1) ) ) {
                continue;
            }
            float pc[4];
            tex->sample( tex->fx1 + (nx * 0.5 + 0.5) * (tex->fx2 - tex->fx1), tex->fy1 + (ny * 0.5 + 0.5) * (tex->fy2 - tex->fy1), pc );
            if (!textured) {
                base[0] = base[1] = base[2] = base[3] = 0.f;
                textured = true;
            }
            for (int ch = 0; ch < 4; ++ch) {
                base[ch] = pc[ch] + base[ch] * (1.f - pc[3]);
            }
        }
        if (!s.transparency && textured) {
            // opaque: un-premultiply the texture, alpha 1
            const float ta = base[3];
            for (int ch = 0; ch < 3; ++ch) {
                base[ch] = ta > 1e-6f ? base[ch] / ta : 0.f;
            }
            base[3] = 1.f;
        }
        const float a = textured ? base[3] : 1.f;
        // MaterialX / OpenPBR-shaped layers: base (diffuse), specular, reflection, coat, emission.
        // Each layer is kept apart (passes); their sum is the rgba.
        double albedo[3];
        for (int ch = 0; ch < 3; ++ch) {
            albedo[ch] = base[ch] * mt.baseColor[ch] * mt.baseWeight;   // premultiplied by alpha
        }
        double* L_base = pv[eScanlinePassBase];
        double* L_spec = pv[eScanlinePassSpecular];
        double* L_refl = pv[eScanlinePassReflection];
        double* L_coat = pv[eScanlinePassCoat];
        for (int ch = 0; ch < 3; ++ch) {
            pv[eScanlinePassAlbedo][ch] = albedo[ch];
            pv[eScanlinePassEmission][ch] = mt.emissionColor[ch] * mt.emissionWeight * a;
        }
        const double cosT = std::max( 0., dot(N, V) );
        const double coatF = (mt.coat > 0.) ? mt.coat * ( 0.04 + 0.96 * std::pow(1. - cosT, 5.) ) : 0.;
        double caught = 0.;
        if ( !stp.anyLight || ( (mt.emission >= 1.) && !t.catcher ) ) {
            // no lights: headlight lambert for the lit part
            const double lam = std::max( s.ambient, dot(N, V) );
            const double lit = mt.emission + (1. - mt.emission) * lam;
            for (int ch = 0; ch < 3; ++ch) {
                L_base[ch] = albedo[ch] * lit;
            }
        } else {
            // lights: lambert + normalised Blinn-Phong (specular and coat lobes), soft shadows
            Vec3 dif = stp.ambientLight, spc, cspc;
            for (const DomeEval& de : stp.domes) {
                if (de.diffuse <= 0.) {
                    continue;
                }
                float ir[3];
                de.data->irradiance( normalize( de.toLocal.vector(N) ), ir );
                de.tint(ir);
                dif = dif + Vec3(ir[0], ir[1], ir[2]) * de.diffuse;
            }
            double litLum = 0., unlitLum = 0.;
            const double rough = std::max(0.02, mt.roughness);
            const double shin = std::max( 1., 2. / std::pow(rough, 4.) - 2. );
            const double crough = std::max(0.02, mt.coatRoughness);
            const double cshin = std::max( 1., 2. / std::pow(crough, 4.) - 2. );
            const bool wantSpec = (mt.specular > 0.) || (mt.metalness > 0.);
            const double rot = hash01( (unsigned)x, (unsigned)y, (unsigned)si ) * 6.283185307;
            for (const LightEval& le : stp.lights) {
                Vec3 L;
                double att = 1.;
                if (le.kind == 2) {
                    L = le.dir * -1.;
                } else {
                    const Vec3 d = le.pos - P;
                    const double dist = std::max( 1e-6, std::sqrt( dot(d, d) ) );
                    L = d * (1. / dist);
                    att = (le.falloff == 1) ? 1. / dist : (le.falloff == 2) ? 1. / (dist * dist) : 1.;
                    if (le.kind == 1) {
                        const double ca = dot(L * -1., le.dir);
                        const double tt = (ca - le.cosOuter) / std::max(1e-6, le.cosInner - le.cosOuter);
                        const double sm = std::max( 0., std::min(1., tt) );
                        att *= sm * sm * (3. - 2. * sm);
                    }
                }
                const double ndl = dot(N, L);
                if ( (ndl <= 0.) || (att <= 0.) ) {
                    continue;
                }
                const double vis = t.receiveShadow ? le.visibility(P, ndl, rot) : 1.;
                const double w = ndl * att;
                const double lum = (le.col.x + le.col.y + le.col.z) * w;
                unlitLum += lum;
                litLum += lum * vis;
                dif = dif + le.col * (w * vis);
                if ( wantSpec || (mt.coat > 0.) ) {
                    const Vec3 Hh = normalize(L + V);
                    const double nh = std::max( 0., dot(N, Hh) );
                    if (wantSpec) {
                        spc = spc + le.col * (std::pow(nh, shin) * (shin + 8.) / 25.1327 * att * vis * ndl);
                    }
                    if (mt.coat > 0.) {
                        cspc = cspc + le.col * (std::pow(nh, cshin) * (cshin + 8.) / 25.1327 * att * vis * ndl);
                    }
                }
            }
            if ( shadow && (unlitLum > 1e-12) ) {
                *shadow = (float)( 1. - litLum / unlitLum );
            }
            if (t.catcher) {
                // how much of all the light that comes here is taken away
                double around = stp.ambientLight.x + stp.ambientLight.y + stp.ambientLight.z;
                for (const DomeEval& de : stp.domes) {
                    if (de.diffuse > 0.) {
                        float ir[3];
                        de.data->irradiance( normalize( de.toLocal.vector(N) ), ir );
                        de.tint(ir);
                        around += (ir[0] + ir[1] + ir[2]) * de.diffuse;
                    }
                }
                caught = (unlitLum - litLum) / std::max(1e-9, unlitLum + around);
            }
            const double em = mt.emission, kd = (1. - em) * (1. - mt.metalness);
            const double ks = (1. - em) * std::max(mt.specular, mt.metalness);
            const double dl[3] = { dif.x, dif.y, dif.z }, sl[3] = { spc.x, spc.y, spc.z }, cl[3] = { cspc.x, cspc.y, cspc.z };
            for (int ch = 0; ch < 3; ++ch) {
                L_base[ch] = albedo[ch] * (em + kd * dl[ch]);
                // metals tint the highlight with their colour (premultiplied by alpha)
                const double sc = (1. - mt.metalness) * a * mt.specularColor[ch] + mt.metalness * albedo[ch];
                L_spec[ch] = ks * sl[ch] * sc;
                L_coat[ch] = (1. - em) * mt.coat * 0.04 * cl[ch] * a;
            }
        }
        if (t.catcher) {
            // only the shadow
            std::memset( pv, 0, sizeof(double) * 3 * eScanlinePassCount );
            c[0] = c[1] = c[2] = 0.f;
            c[3] = (float)( std::max( 0., std::min(1., caught) ) * a );

            return;
        }
        // environment reflection (split-sum style, Schlick Fresnel)
        const double reflW = std::max(mt.specular, mt.metalness);
        const bool rays = s.sceneReflections && (bounce < s.reflectionBounces);
        if ( ( rays || !env.lv.empty() || !stp.domes.empty() ) && ( (reflW > 0.) || (mt.coat > 0.) ) ) {
            const Vec3 R = normalize(N * (2. * cosT) - V);
            const double sch = std::pow(1. - cosT, 5.);
            if (reflW > 0.) {
                float e[3];
                reflected(stp, t, P, N, V, R, mt.roughness, rays, travelled, x, y, si, nS, bounce, 0, e);
                const double f0d = std::pow( (mt.ior - 1.) / (mt.ior + 1.), 2. );
                const double gloss = (1. - mt.roughness) * (1. - mt.roughness);
                for (int ch = 0; ch < 3; ++ch) {
                    // metals tint the reflection with the base colour (premultiplied: divide by alpha)
                    const double alb = a > 1e-6f ? albedo[ch] / a : 0.;
                    const double f0 = f0d + (alb - f0d) * mt.metalness;
                    const double F = f0 + (std::max(f0, gloss) - f0) * sch;
                    const double tint = (1. - mt.metalness) * mt.specularColor[ch] + mt.metalness;
                    L_refl[ch] = e[ch] * F * reflW * tint * a;
                    const double keep = 1. - F * mt.metalness;
                    L_base[ch] *= keep;
                    L_spec[ch] *= keep;
                }
            }
            if (mt.coat > 0.) {
                float e[3];
                reflected(stp, t, P, N, V, R, mt.coatRoughness, rays, travelled, x, y, si, nS, bounce, 1, e);
                const double g = (1. - mt.coatRoughness) * (1. - mt.coatRoughness);
                const double F = 0.04 + (std::max(0.04, g) - 0.04) * sch;
                for (int ch = 0; ch < 3; ++ch) {
                    L_coat[ch] += e[ch] * F * mt.coat * a;
                }
            }
        }
        // the coat dims what is under it
        if (coatF > 0.) {
            const double under = 1. - coatF;
            for (int ch = 0; ch < 3; ++ch) {
                L_base[ch] *= under;
                L_spec[ch] *= under;
                L_refl[ch] *= under;
            }
        }
        for (int ch = 0; ch < 3; ++ch) {
            c[ch] = (float)( L_base[ch] + L_spec[ch] + L_refl[ch] + L_coat[ch] + pv[eScanlinePassEmission][ch] );
        }
        c[3] = a;
    }
};
} // anon

void
scanlineRender(const Scene& scene,
               const std::string& cameraPath,
               const ScanlineSettings& s,
               const TextureResolver& textures,
               const TexImage* environment,
               std::vector<float>* out)
{
    std::vector<const Scene*> one(1, &scene);
    scanlineRenderSteps( one, cameraPath, s, textures, environment, out, ScanlineAOV() );
}

void
scanlineRenderSteps(const std::vector<const Scene*>& scenes,
                    const std::string& cameraPath,
                    const ScanlineSettings& s,
                    const TextureResolver& textures,
                    const TexImage* environment,
                    std::vector<float>* out,
                    const ScanlineAOV& aov)
{
    const int W = s.width, H = s.height;
    out->assign( (size_t)std::max(0, W) * std::max(0, H) * 4, 0.f );
    if (aov.depth) {
        aov.depth->assign( (size_t)std::max(0, W) * std::max(0, H), 0.f );
    }
    if (aov.shadow) {
        aov.shadow->assign( (size_t)std::max(0, W) * std::max(0, H), 0.f );
    }
    if (aov.ao) {
        aov.ao->assign( (size_t)std::max(0, W) * std::max(0, H), 1.f );
    }
    const size_t npx = (size_t)std::max(0, W) * std::max(0, H);
    if (aov.position) { aov.position->assign(npx * 3, 0.f); }
    if (aov.normal) { aov.normal->assign(npx * 3, 0.f); }
    if (aov.uv) { aov.uv->assign(npx * 2, 0.f); }
    if (aov.motion) { aov.motion->assign(npx * 2, 0.f); }
    if (aov.material) { aov.material->assign(npx * 3, 0.f); }
    for (int q = 0; q < eScanlinePassCount; ++q) {
        if (aov.pass[q]) { aov.pass[q]->assign(npx * 3, 0.f); }
    }
    if ( (W <= 0) || (H <= 0) || scenes.empty() ) {
        return;
    }
    const double fw = s.formatX2 - s.formatX1, fh = s.formatY2 - s.formatY1;
    const double aspect = fw * s.pixelAspect / std::max(1e-9, fh);

    std::map<const TexImage*, std::shared_ptr<DomeData> > domeCache; // one per environment image

    std::map<std::string, int> displacementCuts; // by prim path
    std::map<const TexImage*, APFXParticles::SpritePtr> sprites; // images of particles
    auto buildStep = [&](const Scene& scene, Step& stp) {
    // camera
    Camera cam;
    Mat4 camWorld = Mat4::translate( Vec3(0, 0, 5) );
    if ( const Prim* cp = scene.find(cameraPath) ) {
        if (cp->camera) {
            cam = *cp->camera;
            camWorld = scene.worldMatrix(cameraPath);
        }
    }
    if (s.projectionMode == 1) {
        cam.projectionMode = 0;
    } else if (s.projectionMode == 2) {
        cam.projectionMode = 1;
    }
    const Mat4 view = camWorld.inverse();
    const Mat4 viewProj = cam.projection(aspect) * view;
    const Vec3 camPos = camWorld.point( Vec3(0, 0, 0) );

    // triangles (world space attributes + clip, near-plane clipped)
    std::vector<Tri> tris;
    std::vector<std::array<Vec3, 3> > occluders; // world triangles (projector self occlusion)
    std::vector<std::array<Vec3, 3> > casters;   // world triangles that cast shadows
    bool needOccluders = false, needCasters = false;
    for (const auto& kv : scene.prims()) {
        if ( (kv.second.type == PrimType::Light) && kv.second.light && kv.second.visible && kv.second.light->castShadows ) {
            needCasters = true;
        }
    }
    for (const auto& kv : scene.prims()) {
        if (kv.second.mesh) {
            for (const Projection& pr : kv.second.mesh->projections) {
                needOccluders = needOccluders || pr.occlusion;
            }
        }
    }
    const double farC = std::max(1e-6, cam.farClip);
    for (const auto& kv : scene.prims()) {
        const Prim& p = kv.second;
        if (p.fog) {
            bool seen = p.visible;
            for (std::string par = parentPath(kv.first); !par.empty() && seen; par = parentPath(par)) {
                const Prim* pp = scene.find(par);
                seen = !pp || pp->visible;
            }
            if (seen) {
                FogItem it;
                it.fog = p.fog.get();
                it.world = scene.worldMatrix(kv.first);
                stp.fogs.push_back(it);
            }
        }
        if ( (p.type != PrimType::Mesh) || !p.mesh || !p.visible || (p.render == 0) ) {
            continue;
        }
        // hidden parent hides children; proxy / guide purposes are not rendered (purpose is inherited)
        bool hidden = false;
        auto notRendered = [](const Prim* q) {
            std::map<std::string, std::string>::const_iterator it = q->attributes.find("purpose");

            return ( it != q->attributes.end() ) && ( (it->second == "proxy") || (it->second == "guide") );
        };
        hidden = notRendered(&p);
        for (std::string par = parentPath(kv.first); !par.empty() && !hidden; par = parentPath(par)) {
            const Prim* pp = scene.find(par);
            if ( pp && ( !pp->visible || notRendered(pp) ) ) {
                hidden = true;
                break;
            }
        }
        if (hidden) {
            continue;
        }
        if (p.mesh->splats) {
            SplatItem it;
            it.splats = p.mesh->splats.get();
            it.world = scene.worldMatrix(kv.first);
            it.space = p.mesh->splatSpace;
            it.degree = p.mesh->splatDegree;
            it.size = p.mesh->splatSize;
            it.opacity = p.mesh->material.opacity;
            it.tint = p.mesh->material.baseColor;
            it.mesh = p.mesh.get();
            it.receiveShadow = p.receiveShadow;
            it.castShadow = p.castShadow;
            it.sprite = it.splats->sprite;
            // particles that show images
            const int limit = p.mesh->pictures.size() > 16 ? 256 : 512;
            for (const std::shared_ptr<void>& h : p.mesh->pictures) {
                const TexImage* tex = h ? textures(h) : nullptr;
                APFXParticles::SpritePtr kept;
                if ( tex && (tex->w > 0) && (tex->h > 0) ) {
                    APFXParticles::SpritePtr& known = sprites[tex];
                    if (!known) {
                        known = APFXParticles::spriteFrom(tex->w, tex->h, [tex](int x, int y, float* o) { std::memcpy(o, &tex->data[( (size_t)y * tex->w + x ) * 4], 16); }, limit);
                    }
                    kept = known;
                }
                it.pictures.push_back(kept);
            }
            stp.splats.push_back(it);
            continue;
        }
        Geo g;
        g.look = p.mesh.get();
        g.mesh = g.look;
        g.world = scene.worldMatrix(kv.first);
        g.nrm = g.world.inverse().transposed();
        g.receiveShadow = p.receiveShadow;
        g.castShadow = p.castShadow;
        g.catcher = p.shadowCatcher;
        g.textured = p.render >= 4;
        g.lineMode = (p.render == 1) ? 1 : ( (p.render == 3) || (p.render == 5) ) ? 2 : 0;
        g.look->triangulate(&g.t3, &g.fv);
        g.hasN = g.look->normals.size() == g.look->faceVertexIndices.size();
        g.hasUV = g.look->st.size() == g.look->faceVertexIndices.size();
        // displacement map
        const Material& dm = g.look->material;
        if ( dm.maps[Material::eMapDisplacement] && (dm.displacementScale != 0.) && g.textured && g.hasUV && !g.t3.empty() && (s.projectionMode != 3) ) {
            const TexImage* map = textures(dm.maps[Material::eMapDisplacement]);
            if ( map && (map->w > 0) && (map->h > 0) ) {
                std::map<std::string, int>::const_iterator known = displacementCuts.find(kv.first);
                int cuts;
                if ( known != displacementCuts.end() ) {
                    cuts = known->second; // the same for all the motion blur steps: their triangles must match
                } else {
                    // longest side on screen among the triangles near the picture
                    double longest = 0.;
                    for (const std::array<int, 3>& tr : g.t3) {
                        double q[3][2];
                        bool in = true;
                        double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
                        for (int k = 0; k < 3; ++k) {
                            double cc[4];
                            toClip(viewProj, g.world.point(g.look->points[tr[k]]), cc);
                            in = in && (cc[3] > 1e-5);
                            q[k][0] = cc[0] / cc[3] * 0.5 * fw; q[k][1] = cc[1] / cc[3] * 0.5 * fh;
                            x0 = std::min(x0, q[k][0]); x1 = std::max(x1, q[k][0]); y0 = std::min(y0, q[k][1]); y1 = std::max(y1, q[k][1]);
                        }
                        if ( !in || (x1 < -fw * 0.6) || (x0 > fw * 0.6) || (y1 < -fh * 0.6) || (y0 > fh * 0.6) ) {
                            longest = in ? longest : std::max(longest, fw);
                            continue;
                        }
                        for (int k = 0; k < 3; ++k) {
                            longest = std::max( longest, std::hypot(q[k][0] - q[(k + 1) % 3][0], q[k][1] - q[(k + 1) % 3][1]) );
                        }
                    }
                    const double most = std::floor( std::sqrt( 4e6 / g.t3.size() ) );
                    cuts = (int)std::max( 1., std::min( std::min(most, 1024.), std::ceil( longest / std::max(0.5, s.displacementEdge) ) ) );
                    displacementCuts[kv.first] = cuts;
                }
                g.displaced = displaceMesh(g, *map, dm.displacementScale, cuts, s.threads);
                g.mesh = g.displaced.get();
                g.mesh->triangulate(&g.t3, &g.fv);
                g.hasN = true;
            }
        }
        stp.geos.push_back( Geo() );
        std::swap(stp.geos.back(), g);
    }
    stp.lo = Vec3(1e30, 1e30, 1e30);
    stp.hi = Vec3(-1e30, -1e30, -1e30);
    for (const Geo& g : stp.geos) {
        const Mesh& m = *g.mesh;
        std::vector<int> faceEnd( m.faceVertexIndices.size(), 0 );
        {
            size_t base = 0;
            for (int n : m.faceVertexCounts) {
                for (int k = 0; k < n; ++k) {
                    faceEnd[base + k] = (int)(base + n);
                }
                base += n;
            }
        }
        // pieces made by the threads, put together in order (the same order at every motion blur step)
        struct Piece { std::vector<Tri> tris; std::vector<std::array<Vec3, 3> > world; Vec3 lo = Vec3(1e30, 1e30, 1e30), hi = Vec3(-1e30, -1e30, -1e30); };
        const int hw = s.threads > 0 ? s.threads : (int)std::max(1u, std::thread::hardware_concurrency() );
        std::vector<Piece> pieces( std::max(1, hw) );
        parallelRange( (int)g.t3.size(), 2000, hw, [&](int from, int to, int slot) {
        Piece& piece = pieces[slot];
        piece.lo = Vec3(1e30, 1e30, 1e30);
        piece.hi = Vec3(-1e30, -1e30, -1e30);
        piece.tris.reserve(to - from);
        for (int t = from; t < to; ++t) {
            Tri base;
            g.triangle(t, &base);
            ClipVert v[3];
            for (int k = 0; k < 3; ++k) {
                v[k].P = base.P[k];
                v[k].N = base.N[k];
                v[k].T = base.T[k];
                piece.lo = Vec3( std::min(piece.lo.x, v[k].P.x), std::min(piece.lo.y, v[k].P.y), std::min(piece.lo.z, v[k].P.z) );
                piece.hi = Vec3( std::max(piece.hi.x, v[k].P.x), std::max(piece.hi.y, v[k].P.y), std::max(piece.hi.z, v[k].P.z) );
                double c[4];
                if (s.projectionMode == 3) {
                    // uv unwrap: the 0..1 uv square fills the format
                    c[0] = v[k].T.x * 2. - 1.; c[1] = v[k].T.y * 2. - 1.; c[2] = 0.; c[3] = 1.;
                } else if (s.projectionMode == 4) {
                    // spherical: lat-long of the direction from the camera (camera space, -Z forward)
                    const Vec3 d = view.vector( v[k].P - camPos );
                    const double len = std::sqrt( dot(d, d) );
                    const Vec3 n = len > 1e-12 ? d * (1. / len) : Vec3(0, 0, -1);
                    const double u = 0.5 + std::atan2(n.x, -n.z) / (2. * kPi);
                    const double vv = 0.5 + std::asin( std::max( -1., std::min(1., n.y) ) ) / kPi;
                    c[0] = u * 2. - 1.; c[1] = vv * 2. - 1.; c[2] = std::min(1., len / farC) * 2. - 1.; c[3] = 1.;
                } else {
                    toClip(viewProj, v[k].P, c);
                }
                v[k].cx = c[0]; v[k].cy = c[1]; v[k].cz = c[2]; v[k].cw = c[3];
            }
            if ( needOccluders || (needCasters && g.castShadow) ) {
                piece.world.push_back( { { v[0].P, v[1].P, v[2].P } } );
            }
            if (s.projectionMode == 3 && !g.hasUV) {
                continue;
            }
            if (s.projectionMode == 4) {
                // triangles across the lat-long seam would stretch over the whole image: skip them
                const double u0 = v[0].cx, u1 = v[1].cx, u2 = v[2].cx;
                if ( std::max( u0, std::max(u1, u2) ) - std::min( u0, std::min(u1, u2) ) > 1. ) {
                    continue;
                }
            }
            // face edges of this fan triangle (no lines on the diagonals of quads / polygons)
            unsigned char edges = 2; // 1-2 is always a face edge
            if (g.fv[t][1] == g.fv[t][0] + 1) {
                edges |= 1;
            }
            if ( (g.fv[t][2] + 1) == faceEnd[g.fv[t][0]] ) {
                edges |= 4;
            }
            // clip against the near plane (w > eps)
            const double eps = 1e-5;
            ClipVert outp[4];
            int nOut = 0;
            for (int i = 0; i < 3; ++i) {
                const ClipVert& a = v[i];
                const ClipVert& b = v[(i + 1) % 3];
                const double da = a.cw - eps, db = b.cw - eps;
                if (da >= 0) {
                    outp[nOut++] = a;
                }
                if ( (da >= 0) != (db >= 0) ) {
                    outp[nOut++] = lerpV( a, b, da / (da - db) );
                }
            }
            for (int i = 1; i + 1 < nOut; ++i) {
                const ClipVert* q[3] = { &outp[0], &outp[i], &outp[i + 1] };
                Tri tr = base;
                tr.edges = (nOut == 3) ? edges : 0;
                for (int k = 0; k < 3; ++k) {
                    const double iw = 1. / q[k]->cw;
                    // NDC -> format pixels -> output buffer pixels
                    tr.sx[k] = s.formatX1 + (q[k]->cx * iw * 0.5 + 0.5) * fw - s.originX;
                    tr.sy[k] = s.formatY1 + (q[k]->cy * iw * 0.5 + 0.5) * fh - s.originY;
                    tr.iw[k] = iw;
                    tr.zw[k] = q[k]->cz * iw;
                    tr.P[k] = q[k]->P;
                    tr.N[k] = q[k]->N;
                    tr.T[k] = q[k]->T;
                }
                {
                    const double sa = std::fabs( (tr.sx[1] - tr.sx[0]) * (tr.sy[2] - tr.sy[0]) - (tr.sx[2] - tr.sx[0]) * (tr.sy[1] - tr.sy[0]) );
                    const double ua = std::fabs( (tr.T[1].x - tr.T[0].x) * (tr.T[2].y - tr.T[0].y) - (tr.T[2].x - tr.T[0].x) * (tr.T[1].y - tr.T[0].y) );
                    tr.lodArea = sa > 1e-12 ? ua / sa : 0.;
                }
                piece.tris.push_back(tr);
            }
        }
        } );
        {
            std::vector<size_t> start(1, tris.size() );
            for (const Piece& piece : pieces) {
                start.push_back( start.back() + piece.tris.size() );
            }
            tris.resize( start.back() );
            parallelRange( (int)pieces.size(), 1, hw, [&](int a, int b, int) {
                for (int i = a; i < b; ++i) {
                    std::copy( pieces[i].tris.begin(), pieces[i].tris.end(), tris.begin() + start[i] );
                    std::vector<Tri>().swap(pieces[i].tris);
                }
            } );
        }
        for (Piece& piece : pieces) {
            if (needOccluders) {
                occluders.insert( occluders.end(), piece.world.begin(), piece.world.end() );
            }
            if (needCasters && g.castShadow) {
                casters.insert( casters.end(), piece.world.begin(), piece.world.end() );
            }
            stp.lo = Vec3( std::min(stp.lo.x, piece.lo.x), std::min(stp.lo.y, piece.lo.y), std::min(stp.lo.z, piece.lo.z) );
            stp.hi = Vec3( std::max(stp.hi.x, piece.hi.x), std::max(stp.hi.y, piece.hi.y), std::max(stp.hi.z, piece.hi.z) );
        }
    }
    {
        // pixel size for the texture detail of the rays
        const double k = 2. / std::max( 1e-12, std::fabs(cam.projection(aspect).m[0][0]) * fw );
        stp.pixelAngle = (s.projectionMode == 4) ? 2. * kPi / std::max(1., fw) : (cam.projectionMode == 1) ? 0. : k;
        stp.pixelFixed = ( (cam.projectionMode == 1) && (s.projectionMode != 4) ) ? k : 0.;
    }

    // projector depth maps (one per occluding projection)
    // (Project3D gives every mesh a copy of the same projection: one map per distinct projector)
    std::map<const Projection*, std::shared_ptr<OcclusionMap> > occMaps;
    if (needOccluders) {
        std::vector<std::shared_ptr<OcclusionMap> > built;
        for (const auto& kv : scene.prims()) {
            if (!kv.second.mesh) {
                continue;
            }
            for (const Projection& pr : kv.second.mesh->projections) {
                if (!pr.occlusion) {
                    continue;
                }
                std::shared_ptr<OcclusionMap> found;
                for (const std::shared_ptr<OcclusionMap>& b : built) {
                    bool same = true;
                    for (int i = 0; i < 4 && same; ++i) {
                        for (int j = 0; j < 4 && same; ++j) {
                            same = b->viewProj.m[i][j] == pr.viewProj.m[i][j];
                        }
                    }
                    if (same) {
                        found = b;
                        break;
                    }
                }
                if (!found) {
                    found = std::make_shared<OcclusionMap>();
                    found->build(pr.viewProj, pr.orthographic, occluders, 1024, 1024);
                    built.push_back(found);
                }
                occMaps[&pr] = found;
            }
        }
    }

    // lights (+ shadow maps)
    stp.ambientLight = Vec3();
    stp.anyLight = false;
    Vec3 casLo(1e30, 1e30, 1e30), casHi(-1e30, -1e30, -1e30);
    for (const std::array<Vec3, 3>& t : casters) {
        for (int q = 0; q < 3; ++q) {
            casLo = Vec3( std::min(casLo.x, t[q].x), std::min(casLo.y, t[q].y), std::min(casLo.z, t[q].z) );
            casHi = Vec3( std::max(casHi.x, t[q].x), std::max(casHi.y, t[q].y), std::max(casHi.z, t[q].z) );
        }
    }
    // shadow maps: heavy scenes on the graphics card
    // splats that throw shadows
    std::vector<SplatItem> casting;
    for (const SplatItem& it : stp.splats) {
        if (it.mesh->splatCast && it.castShadow) {
            casting.push_back(it);
            for (const Vec3& q : it.mesh->points) {
                const Vec3 w = it.world.point(q);
                casLo = Vec3( std::min(casLo.x, w.x), std::min(casLo.y, w.y), std::min(casLo.z, w.z) );
                casHi = Vec3( std::max(casHi.x, w.x), std::max(casHi.y, w.y), std::max(casHi.z, w.z) );
            }
        }
    }
    std::vector<float> casterXyz;
    double farthest = 0.;
    bool casterUpload = true;
    const auto shadowMap = [&](ShadowView& sv) {
        if ( s.raster && (casters.size() >= kRasterFrom) ) {
            if ( casterXyz.empty() ) {
                casterXyz.resize(casters.size() * 9);
                for (size_t i = 0; i < casters.size(); ++i) {
                    for (int q = 0; q < 3; ++q) {
                        casterXyz[i * 9 + q * 3] = (float)casters[i][q].x;
                        casterXyz[i * 9 + q * 3 + 1] = (float)casters[i][q].y;
                        casterXyz[i * 9 + q * 3 + 2] = (float)casters[i][q].z;
                    }
                }
            }
            float m[16];
            double c8[4];
            farthest = 1e-3;
            for (int i = 0; i < 8; ++i) {
                toClip( sv.vp, Vec3( (i & 1) ? casHi.x : casLo.x, (i & 2) ? casHi.y : casLo.y, (i & 4) ? casHi.z : casLo.z ), c8 );
                farthest = std::max(farthest, c8[3]);
            }
            for (int i = 0; i < 16; ++i) {
                m[i] = (float)sv.vp.m[i / 4][i % 4];
            }
            const bool ok = s.raster->depthMap(casterXyz, casterUpload, m, sv.R, sv.ortho, sv.n, sv.f, farthest, &sv.z);
            casterUpload = false;
            if ( ok && ( sv.z.size() == (size_t)sv.R * sv.R ) ) {
                return;
            }
        }
        sv.build(casters, s.threads);
    };
    for (const auto& kv : scene.prims()) {
        const Prim& lp = kv.second;
        if ( (lp.type != PrimType::Light) || !lp.light || !lp.visible ) {
            continue;
        }
        bool hiddenL = false;
        for (std::string par = parentPath(kv.first); !par.empty(); par = parentPath(par)) {
            const Prim* pp = scene.find(par);
            if (pp && !pp->visible) {
                hiddenL = true;
                break;
            }
        }
        if (hiddenL) {
            continue;
        }
        const Light& L = *lp.light;
        stp.anyLight = true;
        const Vec3 col = L.color * L.intensity;
        const Mat4 lw = scene.worldMatrix(kv.first);
        if (L.kind == "dome") {
            const TexImage* img = L.texture ? textures(L.texture) : 0;
            if ( !img || (img->w <= 0) || (img->h <= 0) ) {
                stp.ambientLight = stp.ambientLight + col * L.diffuse;
                continue;
            }
            std::shared_ptr<DomeData>& dd = domeCache[img];
            if (!dd) {
                dd = std::make_shared<DomeData>();
                dd->build(*img);
            }
            DomeEval de;
            de.data = dd.get();
            // rotation only (no scale): orthonormalise the light's axes
            const Vec3 ax = normalize( lw.vector( Vec3(1, 0, 0) ) ), ay0 = lw.vector( Vec3(0, 1, 0) );
            const Vec3 az = normalize( cross(ax, ay0) ), ay = cross(az, ax);
            Mat4 rot;
            rot.m[0][0] = ax.x; rot.m[1][0] = ax.y; rot.m[2][0] = ax.z;
            rot.m[0][1] = ay.x; rot.m[1][1] = ay.y; rot.m[2][1] = ay.z;
            rot.m[0][2] = az.x; rot.m[1][2] = az.y; rot.m[2][2] = az.z;
            de.toLocal = rot.transposed();
            de.col = col;
            de.saturation = L.saturation;
            de.diffuse = L.diffuse;
            de.specular = L.specular;
            stp.domes.push_back(de);
            continue;
        }
        if (L.kind == "ambient") {
            stp.ambientLight = stp.ambientLight + col;
            continue;
        }
        LightEval le;
        le.kind = (L.kind == "spot") ? 1 : (L.kind == "distant") ? 2 : 0;
        le.col = col;
        le.pos = lw.point( Vec3() );
        le.dir = normalize( lw.vector( Vec3(0, 0, -1) ) );
        le.falloff = L.falloff;
        const double half = L.coneAngle * 0.5, pen = std::max(0., L.conePenumbra) * 0.5;
        le.cosInner = std::cos( std::max(0., half - pen) * kPi / 180. );
        le.cosOuter = std::cos( std::min(89.9, half + pen) * kPi / 180. );
        le.shadows = L.castShadows && ( !casters.empty() || !casting.empty() );
        // the map of the surfaces is ready: the splats go into it where they are more than half closed
        const auto addSplats = [&](ShadowView* sv) {
            if ( casting.empty() ) {
                return;
            }
            sv->finish();
            le.bare.push_back(*sv);
            std::vector<SplatItem> items(casting);
            for (SplatItem& it : items) {
                for (int q = 0; q < 4; ++q) {
                    it.pixel.m[0][q] = (sv->vp.m[0][q] * 0.5 + sv->vp.m[3][q] * 0.5) * sv->R;
                    it.pixel.m[1][q] = (sv->vp.m[1][q] * 0.5 + sv->vp.m[3][q] * 0.5) * sv->R;
                    it.pixel.m[2][q] = sv->ortho ? sv->vp.m[2][q] * 0.5 * (sv->f - sv->n) + (q == 3 ? 0.5 * (sv->f - sv->n) + sv->n : 0.) : sv->vp.m[3][q];
                    it.pixel.m[3][q] = sv->vp.m[3][q];
                }
                it.eye = le.pos;
                it.orthographic = sv->ortho;
                it.degree = 0;
            }
            SplatSettings q;
            q.width = q.height = sv->R;
            q.nearClip = std::max(1e-6, sv->n);
            q.threads = s.threads;
            q.full = 0.51;
            SplatImage o;
            renderSplats(items, q, nullptr, false, false, &o);
            for (size_t k = 0; k < sv->z.size(); ++k) {
                if ( (o.rgba[k * 4 + 3] > 0.5f) && (o.depth[k] > 0.f) ) { sv->z[k] = std::min(sv->z[k], o.depth[k]); }
            }
        };
        le.samples = std::max(4, std::min(256, L.shadowSamples) );
        le.bias = std::max(0., L.shadowBias);
        le.size = (le.kind == 2) ? std::tan( std::max(0., L.shadowSoftness) * 0.5 * kPi / 180. ) : std::max(0., L.shadowSoftness);
        if (le.shadows) {
            const int R = std::max( 128, std::min(8192, L.shadowResolution) );
            // light frame without scale
            const Vec3 zAx = le.dir * -1.;
            const Vec3 up0 = std::fabs(zAx.y) < 0.99 ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
            const Vec3 xAx = normalize( cross(up0, zAx) ), yAx = cross(zAx, xAx);
            auto frame = [](const Vec3& o, const Vec3& x, const Vec3& y, const Vec3& z) {
                Mat4 m;
                m.m[0][0] = x.x; m.m[1][0] = x.y; m.m[2][0] = x.z;
                m.m[0][1] = y.x; m.m[1][1] = y.y; m.m[2][1] = y.z;
                m.m[0][2] = z.x; m.m[1][2] = z.y; m.m[2][2] = z.z;
                m.m[0][3] = o.x; m.m[1][3] = o.y; m.m[2][3] = o.z;

                return m;
            };
            const Vec3 ext = casHi - casLo;
            const double sceneSize = std::max( 1e-3, std::sqrt( dot(ext, ext) ) );
            const double nearC = std::max(1e-3, sceneSize * 1e-4), farC2 = sceneSize * 4. + 1e4;
            if (le.kind == 2) {
                // distant: orthographic box around the casters, seen along the light
                const Mat4 lv = frame(Vec3(), xAx, yAx, zAx).inverse();
                Vec3 lo(1e30, 1e30, 1e30), hi(-1e30, -1e30, -1e30);
                for (int c8 = 0; c8 < 8; ++c8) {
                    const Vec3 cpt( (c8 & 1) ? casHi.x : casLo.x, (c8 & 2) ? casHi.y : casLo.y, (c8 & 4) ? casHi.z : casLo.z );
                    const Vec3 q = lv.point(cpt);
                    lo = Vec3( std::min(lo.x, q.x), std::min(lo.y, q.y), std::min(lo.z, q.z) );
                    hi = Vec3( std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z) );
                }
                const double mx = std::max(hi.x - lo.x, hi.y - lo.y) * 0.02 + 1e-3;
                ShadowView sv;
                sv.ortho = true;
                sv.R = R;
                sv.n = 0.;
                sv.f = (hi.z - lo.z) + 2. * mx;
                // camera at the front (largest z) looking down -z of the light frame
                const Mat4 eye = Mat4::translate( Vec3(0, 0, hi.z + mx) );
                const Mat4 v2 = eye.inverse() * lv;
                const Mat4 P = orthoMatrix(lo.x - mx, hi.x + mx, lo.y - mx, hi.y + mx, sv.n, sv.f);
                sv.vp = P * v2;
                sv.k = P.m[0][0] * R * 0.5;
                shadowMap(sv);
                addSplats(&sv);
                sv.finish();
                le.views.push_back(sv);
            } else if (le.kind == 1) {
                ShadowView sv;
                sv.R = R;
                const double fov = std::min( 170., (half + pen) * 2. + 4. );
                const Mat4 P = perspMatrix(fov, nearC, farC2);
                sv.vp = P * frame(le.pos, xAx, yAx, zAx).inverse();
                sv.n = nearC; sv.f = farC2;
                sv.k = P.m[0][0] * R * 0.5;
                shadowMap(sv);
                addSplats(&sv);
                sv.finish();
                le.views.push_back(sv);
            } else {
                // point: cube of 6 perspective maps (+x -x +y -y +z -z)
                const Vec3 dirs[6] = { Vec3(1, 0, 0), Vec3(-1, 0, 0), Vec3(0, 1, 0), Vec3(0, -1, 0), Vec3(0, 0, 1), Vec3(0, 0, -1) };
                const int Rp = std::max(128, R / 2);
                for (int fI = 0; fI < 6; ++fI) {
                    const Vec3 zz = dirs[fI] * -1.;
                    const Vec3 up = std::fabs(zz.y) < 0.99 ? Vec3(0, 1, 0) : Vec3(0, 0, 1);
                    const Vec3 xx = normalize( cross(up, zz) ), yy = cross(zz, xx);
                    ShadowView sv;
                    sv.R = Rp;
                    const Mat4 P = perspMatrix(92., nearC, farC2);
                    sv.vp = P * frame(le.pos, xx, yy, zz).inverse();
                    sv.n = nearC; sv.f = farC2;
                    sv.k = P.m[0][0] * Rp * 0.5;
                    shadowMap(sv);
                    addSplats(&sv);
                    sv.finish();
                    le.views.push_back(sv);
                }
            }
        }
        stp.lights.push_back(le);
    }

    stp.view = view;
    stp.viewProj = viewProj;
    stp.camPos = camPos;
    stp.orthographic = cam.projectionMode == 1;
    stp.forward = normalize( camWorld.vector( Vec3(0, 0, -1) ) );
    {
        const double k[2] = { fw * 0.5, fh * 0.5 }, o[2] = { s.formatX1 - s.originX + fw * 0.5, s.formatY1 - s.originY + fh * 0.5 };
        for (int c = 0; c < 4; ++c) {
            stp.toPixel.m[0][c] = viewProj.m[0][c] * k[0] + viewProj.m[3][c] * o[0];
            stp.toPixel.m[1][c] = viewProj.m[1][c] * k[1] + viewProj.m[3][c] * o[1];
            stp.toPixel.m[2][c] = -view.m[2][c];
            stp.toPixel.m[3][c] = viewProj.m[3][c];
        }
        stp.nearClip = std::max(1e-6, cam.nearClip);
        stp.farClip = cam.farClip;
        if ( s.depthOfField && (cam.projectionMode == 0) && (s.projectionMode < 3) && (cam.fStop > 0.) && (cam.focusDistance > 0.) ) {
            // radius of the lens opening in units, times the pixels of one unit at distance 1
            stp.lensPixels = cam.focalLength * 0.1 / cam.fStop * 0.5 * std::fabs(cam.projection(aspect).m[0][0]) * fw * 0.5;
            stp.focus = cam.focusDistance;
        }
        for (SplatItem& it : stp.splats) {
            it.pixel = stp.toPixel;
            it.eye = camPos;
            it.orthographic = stp.orthographic;
        }
    }
    // light in the fog
    bool litFog = false;
    for (const FogItem& it : stp.fogs) { litFog = litFog || (it.fog->light > 0.); }
    if (litFog) {
        // from everywhere: the mean of the environment
        Vec3 around = stp.ambientLight;
        for (const DomeEval& de : stp.domes) {
            for (int i = 0; i < 6; ++i) {
                float ir[3];
                de.data->irradiance( Vec3(i == 0 ? 1. : i == 1 ? -1. : 0., i == 2 ? 1. : i == 3 ? -1. : 0., i == 4 ? 1. : i == 5 ? -1. : 0.), ir );
                de.tint(ir);
                around = around + Vec3(ir[0], ir[1], ir[2]) * (de.diffuse / 6.);
            }
        }
        const Step* step = &stp;
        for (FogItem& it : stp.fogs) {
            const Fog* fog = it.fog;
            it.light = [=](const Vec3& P, const Vec3& V, double noise, double* rgb) {
                Vec3 sum = around;
                const double g = std::max( 0., std::min(0.95, fog->forward) );
                for (const LightEval& le : step->lights) {
                    Vec3 L = le.dir * -1.;
                    double w = 1.;
                    if (le.kind != 2) {
                        const Vec3 d = le.pos - P;
                        const double dist = std::max( 1e-6, std::sqrt( dot(d, d) ) );
                        L = d * (1. / dist);
                        w = (le.falloff == 1) ? 1. / dist : (le.falloff == 2) ? 1. / (dist * dist) : 1.;
                        if (le.kind == 1) {
                            const double t = (dot(L * -1., le.dir) - le.cosOuter) / std::max(1e-6, le.cosInner - le.cosOuter), m = std::max( 0., std::min(1., t) );
                            w *= m * m * (3. - 2. * m);
                        }
                    }
                    if ( (w > 0.) && fog->shadows ) { w *= le.through(P, noise); }
                    if (w <= 0.) {
                        continue;
                    }
                    if (g > 0.) {
                        // more of it goes on in its own direction; 1 on average
                        const double q = 1. + g * g + 2. * g * dot(L, V);
                        w *= (1. - g * g) / ( q * std::sqrt(q) );
                    }
                    sum = sum + le.col * w;
                }
                rgb[0] = sum.x; rgb[1] = sum.y; rgb[2] = sum.z;
            };
        }
    }
    // light on the splats
    for (SplatItem& it : stp.splats) {
        const double relight = stp.anyLight ? std::max( 0., std::min(1., it.mesh->splatRelight) ) : 0.;
        const double dark = std::max( 0., std::min(1., it.mesh->splatShadow) );
        bool shadows = false;
        for (const LightEval& le : stp.lights) { shadows = shadows || (le.shadows && it.receiveShadow); }
        if ( (relight <= 0.) && ( !shadows || (dark <= 0.) ) ) {
            continue;
        }
        const double shape = std::max( 0., std::min(1., it.mesh->splatShape) );
        const std::shared_ptr<const std::vector<float> > dirs = (relight > 0.) && (shape > 0.) ? splatNormals(*it.splats) : nullptr;
        const Mat4 turn = it.world.inverse().transposed();
        const Step* step = &stp;
        const bool receive = it.receiveShadow;
        it.light = [=](size_t i, const double* at, float* f) {
            const Vec3 P(at[0], at[1], at[2]), V = normalize(step->camPos - P);
            Vec3 N;
            double flat = 0.;
            if (dirs) {
                const float* n = &(*dirs)[i * 4];
                N = normalize( turn.vector( Vec3(n[0], n[1], n[2]) ) );
                if (dot(N, V) < 0.) { N = N * -1.; }
                flat = n[3] * shape;
            }
            Vec3 sum = step->ambientLight;
            if (relight > 0.) {
                for (const DomeEval& de : step->domes) {
                    if (de.diffuse > 0.) {
                        float ir[3];
                        de.data->irradiance( normalize( de.toLocal.vector(dirs ? N : V) ), ir );
                        de.tint(ir);
                        sum = sum + Vec3(ir[0], ir[1], ir[2]) * de.diffuse;
                    }
                }
            }
            double all = 0., gone = 0.;
            for (const LightEval& le : step->lights) {
                Vec3 L = le.dir * -1.;
                double w = 1.;
                if (le.kind != 2) {
                    const Vec3 d = le.pos - P;
                    const double dist = std::max( 1e-6, std::sqrt( dot(d, d) ) );
                    L = d * (1. / dist);
                    w = (le.falloff == 1) ? 1. / dist : (le.falloff == 2) ? 1. / (dist * dist) : 1.;
                    if (le.kind == 1) {
                        const double t = (dot(L * -1., le.dir) - le.cosOuter) / std::max(1e-6, le.cosInner - le.cosOuter), m = std::max( 0., std::min(1., t) );
                        w *= m * m * (3. - 2. * m);
                    }
                }
                if (w <= 0.) {
                    continue;
                }
                // the same pattern for all the splats: they overlap, so it evens out without noise
                const double vis = receive && le.shadows ? le.visibility(P, 1., 0.4, true) : 1.;
                if (le.shadows) {
                    const double lum = (le.col.x + le.col.y + le.col.z) * w;
                    all += lum;
                    gone += lum * (1. - vis);
                }
                if (flat > 0.) { w *= 1. - flat + flat * std::max( 0., dot(N, L) ); }
                sum = sum + le.col * (w * vis);
            }
            const double own = (1. - relight) * ( 1. - dark * (all > 1e-12 ? gone / all : 0.) );
            f[0] = (float)(own + relight * sum.x);
            f[1] = (float)(own + relight * sum.y);
            f[2] = (float)(own + relight * sum.z);
        };
    }
    stp.tris.swap(tris);
    stp.occMaps.swap(occMaps);
    }; // buildStep

    // build each distinct step once (unchanged scenes share the same pointer)
    std::vector<Step> stepsData( scenes.size() );
    std::vector<int> stepIndex( scenes.size() );
    for (size_t i = 0; i < scenes.size(); ++i) {
        stepIndex[i] = (int)i;
        for (size_t j = 0; j < i; ++j) {
            if (scenes[j] == scenes[i]) {
                stepIndex[i] = stepIndex[j];
                break;
            }
        }
        if (stepIndex[i] == (int)i) {
            buildStep(*scenes[i], stepsData[i]);
        }
    }
    if (aov.splatLight) {
        for (const SplatItem& it : stepsData[0].splats) {
            if (it.light) {
                SplatLighting l;
                l.splats = it.splats;
                l.world = it.world;
                l.rgb = std::make_shared<std::vector<float> >(it.splats->count * 3, 1.f);
                splatLight( it, s.threads, l.rgb->data() );
                aov.splatLight->push_back(l);
            }
        }

        return;
    }
    const int nSteps = (int)scenes.size();
    // motion vectors: the scene one frame later, same triangles
    Step nextStep;
    const bool wantMotion = aov.motion && aov.motionNext;
    if (wantMotion) {
        buildStep(*aov.motionNext, nextStep);
    }
    const bool dataAov = aov.position || aov.normal || aov.uv || aov.motion || aov.material;
    std::vector<float> closest;
    if (dataAov) {
        closest.assign( npx, std::numeric_limits<float>::max() );
    }

    EnvMips env;
    if ( environment && (environment->w > 0) && (environment->h > 0) ) {
        env.build(*environment);
    }

    // samples shared by the motion blur steps: max(samples, steps) passes in total
    int grid = (int)std::ceil( std::sqrt( (double)std::max( std::max( std::max(1, s.samples), nSteps ), s.timeSamples ) ) - 1e-9 );
    grid = std::max(1, std::min(16, grid) );
    const int nS = grid * grid;
    // time step of each sample: stratified in time, decorrelated from the sub-pixel position
    std::vector<int> sampleStep(nS, 0);
    std::vector<double> sampleTime(nS, 0.5);
    {
        int P = 1;
        for (int c = (int)(nS * 0.618) | 1; c < nS + 1000; c += 2) {
            int a = c, b = nS;
            while (b) { const int t = a % b; a = b; b = t; }
            if (a == 1) { P = c % std::max(1, nS); break; }
        }
        for (int k = 0; k < nS; ++k) {
            const int perm = (int)( ( (long long)k * std::max(1, P) ) % nS );
            // continuous time in [0, 1]: stratified, small jitter inside the stratum
            sampleTime[k] = (perm + 0.25 + 0.5 * hash01(k, 7u, 13u) ) / nS;
            const int nearest = (int)std::lround( sampleTime[k] * (nSteps - 1) );
            sampleStep[k] = stepIndex[ std::max(0, std::min(nSteps - 1, nearest) ) ];
        }
    }
    std::vector<Tri> lerpTris;
    bool anySplats = false, anyTris = false, lens = false, anyFog = false;
    for (const Step& st : stepsData) {
        anySplats = anySplats || !st.splats.empty();
        anyFog = anyFog || !st.fogs.empty();
        anyTris = anyTris || !st.tris.empty();
        lens = lens || (st.lensPixels > 0.);
    }
    // uv and lat-long pictures: no splats
    anySplats = anySplats && (s.projectionMode < 3) && (s.output == ScanlineOutput::RGBA);
    anyFog = anyFog && (s.projectionMode < 3) && (s.output == ScanlineOutput::RGBA);
    const bool anySoft = anySplats || anyFog;
    std::vector<float> shadowAcc, shadowSample;
    if (aov.shadow) {
        shadowAcc.assign( (size_t)W * H, 0.f );
        shadowSample.assign( (size_t)W * H, 0.f );
    }
    std::vector<float> aoAcc, aoSample; // closed part
    if (aov.ao) {
        aoAcc.assign( (size_t)W * H, 0.f );
        aoSample.assign( (size_t)W * H, 0.f );
    }
    std::vector<Shader::Seen> seenSplats[2];
    Shader shader = { s, textures, env };
    if (s.sceneReflections && anyTris) {
        bool any = false, coat = false;
        for (const Step& st : stepsData) {
            any = any || !st.splats.empty();
            for (const Geo& g : st.geos) { coat = coat || (g.look->material.coat > 0.) || g.look->material.maps[Material::eMapCoat]; }
        }
        for (int k = 0; any && k < (coat ? 2 : 1); ++k) { seenSplats[k].resize( npx, Shader::Seen() ); }
        shader.seenSplats = any ? seenSplats : nullptr;
        shader.seenWidth = W;
    }
    const int nThreads = s.threads > 0 ? s.threads : std::max(1u, std::thread::hardware_concurrency() );

    const double fr = std::max( 0.5, s.filterWidth * 0.5 );   // filter radius (pixels)
    const int fri = (int)std::ceil(fr);
    std::vector<float> wsum( (size_t)W * H, 0.f );
    // sample buffer: rgba + 3 channels per asked shading pass (passes go through the same smear / filter)
    int passSlot[eScanlinePassCount];
    int nPass = 0;
    for (int q = 0; q < eScanlinePassCount; ++q) {
        passSlot[q] = (aov.pass[q] && (s.output == ScanlineOutput::RGBA)) ? nPass++ : -1;
    }
    const int C = 4 + 3 * nPass;
    std::vector<float> passAcc( (size_t)W * H * 3 * nPass, 0.f );
    std::vector<float> sampleCol( (size_t)W * H * C );
    std::vector<int> triId( (size_t)W * H );
    std::vector<float> depth( (size_t)W * H );
    std::vector<float> bary( (size_t)W * H * 2 );

    auto runRows = [&](const std::function<void(int, int)>& fn) {
        std::vector<std::thread> pool;
        const int n = std::min(nThreads, H);
        for (int t = 0; t < n; ++t) {
            const int a = (int)( (long long)H * t / n ), b = (int)( (long long)H * (t + 1) / n );
            pool.emplace_back(fn, a, b);
        }
        for (std::thread& th : pool) {
            th.join();
        }
    };

    // deep output: numbers of the meshes (the same at every motion blur step)
    std::map<const Mesh*, int> meshId;
    if (aov.deep) {
        aov.deep->assign( H, std::vector<SolvDeep::Fragment>() );
        for (const Scene* sc : scenes) {
            int n = 0;
            for (const auto& kv : sc->prims()) {
                if (kv.second.mesh) {
                    meshId[ kv.second.mesh.get() ] = ++n;
                }
            }
        }
    }
    const float deepShare = 1.f / nS;
    // only the thread that shades row y gets here
    const auto deepAdd = [&](const Step& stp, int y, int x, const Mesh* m, const Vec3& P, const float* col, double w) {
        SolvDeep::Fragment f;
        f.x = x;
        const std::map<const Mesh*, int>::const_iterator it = meshId.find(m);
        f.id = it == meshId.end() ? 0 : it->second;
        f.z = (float)( s.projectionMode == 4 ? std::sqrt( dot(P - stp.camPos, P - stp.camPos) ) : -stp.view.point(P).z );
        bool any = false;
        for (int c = 0; c < 4; ++c) {
            f.c[c] = (float)(col[c] * w) * deepShare;
            any = any || (f.c[c] != 0.f);
        }
        if (any) {
            (*aov.deep)[y].push_back(f);
        }
    };

    std::vector<float> xyzw;
    std::vector<std::pair<float, float> > rows;
    const std::vector<Tri>* rowsOf = 0;
    bool wire = false; // wireframe needs the distance to the edges
    for (const Step& st : stepsData) {
        for (const Geo& g : st.geos) {
            wire = wire || (g.lineMode == 1);
        }
    }
    // draws the triangles of one sample: triId, depth, bary; trisPtr = where they are
    const std::vector<Tri>* trisPtr = 0;
    const std::vector<Tri>* velA = 0;       // motion between the two steps around this sample (smear)
    const std::vector<Tri>* velB = 0;
    double velScale = 0.;
    std::vector<Tri> lensTris;
    const auto rasterSample = [&](int si) {
        const double ox = ( (si % grid) + 0.5 ) / grid, oy = ( (si / grid) + 0.5 ) / grid;
        const Step& stp = stepsData[ sampleStep[si] ];
        // motion blur: every sample has its own time; geometry (and camera, through the screen positions) is
        // interpolated between the two evaluated steps around it when they match (same triangles)
        trisPtr = &stp.tris;
        velA = velB = 0;
        velScale = 0.;
        if (nSteps > 1) {
            const double u = std::min( 0.999999, sampleTime[si] ) * (nSteps - 1);
            const int i0 = std::min(nSteps - 2, (int)u);
            const double fr = u - i0;
            const Step& A = stepsData[ stepIndex[i0] ];
            const Step& B = stepsData[ stepIndex[i0 + 1] ];
            if ( (&A != &B) && (A.tris.size() == B.tris.size()) ) {
                lerpTris.resize( A.tris.size() );
                const double g = 1. - fr;
                for (size_t q = 0; q < A.tris.size(); ++q) {
                    const Tri& ta = A.tris[q];
                    const Tri& tb = B.tris[q];
                    Tri& o = lerpTris[q];
                    o = ta;
                    for (int v = 0; v < 3; ++v) {
                        o.P[v] = ta.P[v] * g + tb.P[v] * fr;
                        o.N[v] = ta.N[v] * g + tb.N[v] * fr;
                        o.sx[v] = ta.sx[v] * g + tb.sx[v] * fr;
                        o.sy[v] = ta.sy[v] * g + tb.sy[v] * fr;
                        o.iw[v] = ta.iw[v] * g + tb.iw[v] * fr;
                        o.zw[v] = ta.zw[v] * g + tb.zw[v] * fr;
                    }
                }
                trisPtr = &lerpTris;
                velA = &A.tris;
                velB = &B.tris;
                velScale = (double)(nSteps - 1);   // screen motion per unit of shutter time
            } else if (&A == &B) {
                trisPtr = &A.tris;
            }
        }
        if (stp.lensPixels > 0.) {
            // depth of field: the samples see the scene from places all over the lens; what is in focus stays where it is
            if (trisPtr != &lerpTris) {
                lensTris = *trisPtr;
            }
            std::vector<Tri>& L = trisPtr == &lerpTris ? lerpTris : lensTris;
            double lx, ly;
            vogel( (int)( ( (long long)si * 5 + 3 ) % nS ), nS, 0.7, &lx, &ly );
            lx *= stp.lensPixels;
            ly *= stp.lensPixels * s.pixelAspect;
            const double f = 1. / stp.focus;
            for (Tri& t : L) {
                for (int v = 0; v < 3; ++v) {
                    t.sx[v] += lx * (f - t.iw[v]);
                    t.sy[v] += ly * (f - t.iw[v]);
                }
            }
            trisPtr = &L;
        }
        const std::vector<Tri>& tris = *trisPtr;
        std::fill(triId.begin(), triId.end(), -1);
        std::fill( depth.begin(), depth.end(), std::numeric_limits<float>::max() );
        // raster pass
        const bool newTris = (&tris != rowsOf) || (trisPtr == &lerpTris) || (trisPtr == &lensTris);
        bool drawn = false;
        if ( s.raster && (tris.size() >= kRasterFrom) && !wire ) {
            if (newTris) {
                xyzw.resize(tris.size() * 12);
                parallelRange( (int)tris.size(), 20000, s.threads, [&](int a, int b, int) {
                    for (int i = a; i < b; ++i) {
                        for (int v = 0; v < 3; ++v) {
                            float* o = &xyzw[( (size_t)i * 3 + v ) * 4];
                            o[0] = (float)tris[i].sx[v]; o[1] = (float)tris[i].sy[v]; o[2] = (float)tris[i].zw[v]; o[3] = (float)(1. / tris[i].iw[v]);
                        }
                    }
                } );
            }
            drawn = s.raster->visibility(xyzw, newTris, W, H, ox, oy, s.zBuffer, &triId, &depth, &bary);
            if (drawn) {
                rowsOf = &tris;
                rows.clear();
            } else {
                std::fill(triId.begin(), triId.end(), -1);
                std::fill( depth.begin(), depth.end(), std::numeric_limits<float>::max() );
            }
        }
        if ( !drawn && ( newTris || rows.empty() ) ) {
            // rows of each triangle, small enough to go through quickly
            rows.resize( tris.size() );
            parallelRange( (int)tris.size(), 20000, s.threads, [&](int a, int b, int) {
                for (int i = a; i < b; ++i) {
                    const Tri& t = tris[i];
                    rows[i].first = (float)std::min( t.sy[0], std::min(t.sy[1], t.sy[2]) ) - 0.01f;
                    rows[i].second = (float)std::max( t.sy[0], std::max(t.sy[1], t.sy[2]) ) + 0.01f;
                }
            } );
            rowsOf = &tris;
        }
        if (!drawn) runRows([&](int y0, int y1) {
            for (size_t ti = 0; ti < tris.size(); ++ti) {
                if ( (rows[ti].second < y0 - 1) || (rows[ti].first > y1 + 1) ) {
                    continue;
                }
                const Tri& t = tris[ti];
                const double minY = std::min( t.sy[0], std::min(t.sy[1], t.sy[2]) ), maxY = std::max( t.sy[0], std::max(t.sy[1], t.sy[2]) );
                const int ya = pixelIn(std::floor(minY - oy), y0, y1), yb = pixelIn(std::ceil(maxY - oy), y0 - 1, y1 - 1);
                if (ya > yb) {
                    continue;
                }
                const double minX = std::min( t.sx[0], std::min(t.sx[1], t.sx[2]) ), maxX = std::max( t.sx[0], std::max(t.sx[1], t.sx[2]) );
                const int xa = pixelIn(std::floor(minX - ox), 0, W), xb = pixelIn(std::ceil(maxX - ox), -1, W - 1);
                const double area = (t.sx[1] - t.sx[0]) * (t.sy[2] - t.sy[0]) - (t.sx[2] - t.sx[0]) * (t.sy[1] - t.sy[0]);
                if (std::fabs(area) < 1e-12) {
                    continue;
                }
                const double ia = 1. / area;
                for (int y = ya; y <= yb; ++y) {
                    const double py = y + oy;
                    for (int x = xa; x <= xb; ++x) {
                        const double px = x + ox;
                        const double w0 = ( (t.sx[1] - px) * (t.sy[2] - py) - (t.sx[2] - px) * (t.sy[1] - py) ) * ia;
                        const double w1 = ( (t.sx[2] - px) * (t.sy[0] - py) - (t.sx[0] - px) * (t.sy[2] - py) ) * ia;
                        const double w2 = 1. - w0 - w1;
                        if ( (w0 < 0) || (w1 < 0) || (w2 < 0) ) {
                            continue;
                        }
                        const double z = w0 * t.zw[0] + w1 * t.zw[1] + w2 * t.zw[2];
                        if ( (z < -1.) || (z > 1.) ) {
                            continue;
                        }
                        if ( (t.lineMode == 1) && (edgeDistance(t, px, py) > kLineHalfWidth) ) {
                            continue; // wireframe: only the edges exist
                        }
                        const size_t k = (size_t)y * W + x;
                        if ( !s.zBuffer || (z < depth[k]) ) {
                            depth[k] = (float)z;
                            triId[k] = (int)ti;
                            // perspective-correct barycentrics
                            const double q0 = w0 * t.iw[0], q1 = w1 * t.iw[1], q2 = w2 * t.iw[2], qs = q0 + q1 + q2;
                            bary[k * 2] = (float)(q0 / qs);
                            bary[k * 2 + 1] = (float)(q1 / qs);
                        }
                    }
                }
            }
        });
    };

    // ---- splats: once for the whole picture (soft already), and what is in front of the surfaces at each pixel
    SplatImage splat;
    std::vector<float> splatNodes, sampleZ;
    if (anySoft) {
        if (anyTris && !aov.deep) {
            // depths of the surfaces: up to four per pixel, the first and the last are always kept
            const float none = std::numeric_limits<float>::max();
            const auto add = [&](float* n, float z) {
                float v[kSplatNodes + 1];
                int c = 0;
                while ( (c < kSplatNodes) && (n[c] < none) ) { v[c] = n[c]; ++c; }
                int at = c;
                while ( (at > 0) && (v[at - 1] > z) ) { v[at] = v[at - 1]; --at; }
                v[at] = z;
                if ( ( (at > 0) && (z == v[at - 1]) ) || ( (at < c) && (z == v[at + 1]) ) ) { return; }
                ++c;
                if (c > kSplatNodes) {
                    int drop = 1;
                    float best = none;
                    for (int i = 1; i + 1 < c; ++i) {
                        const float d = std::min(v[i] - v[i - 1], v[i + 1] - v[i]);
                        if (d < best) { best = d; drop = i; }
                    }
                    for (int i = drop; i + 1 < c; ++i) { v[i] = v[i + 1]; }
                    --c;
                }
                for (int i = 0; i < c; ++i) { n[i] = v[i]; }
            };
            splatNodes.assign(npx * kSplatNodes, none);
            // surfaces that may have holes or be seen through
            std::set<const Mesh*> holes;
            for (const Step& stp : stepsData) {
                for (const Geo& g : stp.geos) {
                    const Material& m = g.look->material;
                    if ( s.zBuffer && ( (m.opacity < 1.) || (s.transparency && g.textured && (g.look->texture || !g.look->projections.empty() || m.maps[Material::eMapOpacity]) ) ) ) { holes.insert(g.look); }
                }
            }
            for (int si = 0; si < nS; ++si) {
                rasterSample(si);
                const Step& stp = stepsData[ sampleStep[si] ];
                const std::vector<Tri>& tris = *trisPtr;
                runRows([&](int y0, int y1) {
                    for (size_t k = (size_t)y0 * W; k < (size_t)y1 * W; ++k) {
                        if (triId[k] < 0) {
                            continue;
                        }
                        const Tri& t = tris[triId[k]];
                        const double b0 = bary[k * 2], b1 = bary[k * 2 + 1];
                        const Vec3 P = t.P[0] * b0 + t.P[1] * b1 + t.P[2] * (1. - b0 - b1);
                        add( &splatNodes[k * kSplatNodes], (float)( -stp.view.point(P).z ) );
                        if ( !holes.count(t.mesh) || stp.rayScene(s.threads).bvh->empty() ) {
                            continue;
                        }
                        // what is behind it
                        const Vec3 d = stp.orthographic ? stp.forward : normalize(P - stp.camPos);
                        const float o[3] = { (float)P.x, (float)P.y, (float)P.z }, dir[3] = { (float)d.x, (float)d.y, (float)d.z };
                        float start = (float)Shader::rayGap(P);
                        for (int layer = 0; layer < 3; ++layer) {
                            Bvh::Hit hit;
                            if ( !stp.rayScene(s.threads).bvh->closest(o, dir, start, &hit) ) {
                                break;
                            }
                            add( &splatNodes[k * kSplatNodes], (float)( -stp.view.point(P + d * hit.t).z ) );
                            start = hit.t + (float)std::max(Shader::rayGap(P), hit.t * 1e-6);
                        }
                    }
                });
            }
            // the filter takes samples of the pixels around
            const std::vector<float> own(splatNodes);
            const int rd = std::min(2, fri);
            runRows([&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    for (int x = 0; x < W; ++x) {
                        float* n = &splatNodes[( (size_t)y * W + x ) * kSplatNodes];
                        for (int j = std::max(0, y - rd); j <= std::min(H - 1, y + rd); ++j) {
                            for (int i = std::max(0, x - rd); i <= std::min(W - 1, x + rd); ++i) {
                                const float* q = &own[( (size_t)j * W + i ) * kSplatNodes];
                                for (int e = 0; (e < kSplatNodes) && (q[e] < none); ++e) { add(n, q[e]); }
                            }
                        }
                    }
                }
            });
            sampleZ.assign(npx, 0.f);
        }
    }
    // splats at other depths: which part of them is in front of the fog
    std::vector<float> fogNodes, fogFront;
    if (anySplats) {
        SplatSettings st;
        st.width = W;
        st.height = H;
        st.sortPixels = s.splatSortPixels;
        st.threads = s.threads;
        // the same splats in another step
        const auto pair = [&](std::vector<SplatItem> items, const Step& other) {
            for (size_t i = 0; i < items.size(); ++i) {
                SplatItem& it = items[i];
                it.id = aov.deep ? meshId[it.mesh] : 0;
                if ( (i < other.splats.size()) && (other.splats[i].splats == it.splats) ) {
                    it.nextPixel = &other.splats[i].pixel;
                    it.nextWorld = &other.splats[i].world;
                } else if ( (i < other.splats.size()) && !it.splats->vel.empty() && !other.splats[i].splats->vel.empty() ) {
                    // particles: another set at every time, they know where they fly
                    it.nextPixel = &other.splats[i].pixel;
                    it.nextWorld = &other.splats[i].world;
                    it.nextFrames = other.splats[i].splats->frame - it.splats->frame;
                }
            }

            return items;
        };
        const auto draw = [&](const Step& at, const Step& other, double from, double to, bool motion, SplatImage* o, const std::vector<float>* nodes = nullptr) {
            st.nearClip = at.nearClip;
            st.farClip = at.farClip;
            st.focusScale = aov.deep ? 0. : at.lensPixels;
            st.focus = at.focus;
            st.motionFrom = from;
            st.motionTo = to;
            renderSplats(pair(at.splats, other), st, nodes ? nodes : (splatNodes.empty() ? nullptr : &splatNodes), motion, aov.deep != nullptr, o);
        };
        bool moves = false;
        for (int i = 1; i < nSteps; ++i) { moves = moves || (stepIndex[i] != stepIndex[0]); }
        if (!moves) {
            const Step& at = stepsData[stepIndex[0]];
            draw(at, wantMotion ? nextStep : at, 0., 0., wantMotion, &splat);
        } else {
            // every step covers its part of the shutter
            for (int i = 0; i < nSteps; ++i) {
                const bool last = i + 1 == nSteps, end = last || (i == 0);
                const float w = (float)( (end ? 0.5 : 1.) / (nSteps - 1) );
                SplatImage one;
                draw(stepsData[stepIndex[i]], stepsData[stepIndex[last ? i - 1 : i + 1]], end ? 0. : -0.5, 0.5, false, &one);
                if (i == 0) {
                    splat.rgba.assign(one.rgba.size(), 0.f);
                    splat.front.assign(one.front.size(), 0.f);
                    splat.deep.resize( one.deep.size() );
                }
                for (size_t q = 0; q < one.rgba.size(); ++q) { splat.rgba[q] += w * one.rgba[q]; }
                for (size_t q = 0; q < one.front.size(); ++q) { splat.front[q] += w * one.front[q]; }
                for (size_t y = 0; y < one.deep.size(); ++y) {
                    for (SolvDeep::Fragment f : one.deep[y]) {
                        for (int c = 0; c < 4; ++c) { f.c[c] *= w; }
                        splat.deep[y].push_back(f);
                    }
                }
                if (i == nSteps / 2) {
                    splat.depth.swap(one.depth);
                }
            }
            if (wantMotion) {
                SplatImage one;
                draw(stepsData[stepIndex[nSteps / 2]], nextStep, 0., 0., true, &one);
                splat.motion.swap(one.motion);
            }
        }
        if (anyFog && !aov.deep) {
            // most splats of a pixel are close to one depth: right before and after it, and half of the way to both ends
            float zmax = 1.f;
            for (float z : splat.depth) { zmax = std::max(zmax, z); }
            fogNodes.resize(npx * kSplatNodes);
            for (size_t k = 0; k < npx; ++k) {
                const float z = splat.depth[k] > 0.f ? splat.depth[k] : zmax * 0.5f;
                const float v[kSplatNodes] = { z * 0.5f, z * 0.97f, z * 1.03f, z * 1.6f };
                std::memcpy(&fogNodes[k * kSplatNodes], v, sizeof(v));
            }
            SplatImage one;
            draw(stepsData[stepIndex[nSteps / 2]], stepsData[stepIndex[nSteps / 2]], 0., 0., false, &one, &fogNodes);
            fogFront.swap(one.front);
        }
    }
    // ---- fog: into the same picture as the splats, each at its depth
    std::vector<float> splatAlpha;          // of the splats alone, for the data passes
    if (anyFog) {
        const Step& at = stepsData[stepIndex[nSteps / 2]];
        FogView fv;
        fv.view = at.view;
        fv.clip = at.viewProj;
        fv.eye = at.camPos;
        fv.forward = at.forward;
        fv.orthographic = at.orthographic;
        fv.width = W;
        fv.height = H;
        fv.originX = s.originX;
        fv.originY = s.originY;
        fv.formatX1 = s.formatX1; fv.formatY1 = s.formatY1; fv.formatX2 = s.formatX2; fv.formatY2 = s.formatY2;
        fv.nearClip = at.nearClip;
        fv.farClip = at.farClip;
        fv.threads = s.threads;
        if (aov.deep) {
            if (aov.fogDeep) { *aov.fogDeep = fogDeep(at.fogs, fv); }
        } else {
            const bool nodes = !splatNodes.empty();
            if (anySplats) {
                splatAlpha.resize(npx);
                for (size_t k = 0; k < npx; ++k) { splatAlpha[k] = splat.rgba[k * 4 + 3]; }
            } else {
                splat.rgba.assign(npx * 4, 0.f);
                if (nodes) { splat.front.assign(npx * kSplatNodes * 4, 0.f); }
            }
            const float none = std::numeric_limits<float>::max();
            fogPieces( at.fogs, fv, [&](int x, int y, const FogPiece* p, int n) {
                const size_t k = (size_t)y * W + x;
                float* all = &splat.rgba[k * 4];
                float* front = nodes ? &splat.front[k * kSplatNodes * 4] : nullptr;
                const float* sn = nodes ? &splatNodes[k * kSplatNodes] : nullptr;
                if ( !anySplats || !( (all[3] > 0.f) || (all[0] + all[1] + all[2] > 0.f) ) ) {
                    fogInFront(p, n, 1e30, all);
                    for (int i = 0; nodes && i < kSplatNodes; ++i) {
                        if (sn[i] < none) { fogInFront(p, n, sn[i], &front[i * 4]); } else { std::memcpy(&front[i * 4], all, 16); }
                    }

                    return;
                }
                // splats and fog: both are known in front of some depths. In between, what comes from one kind is seen
                // through half of what the other kind has there
                struct At { float z, c[4]; int out; };
                At a[kSplatNodes * 2 + 2];
                int m = 0;
                for (int i = 0; nodes && (i < kSplatNodes) && (sn[i] < none); ++i) { a[m].z = sn[i]; std::memcpy(a[m].c, &front[i * 4], 16); a[m++].out = i; }
                for (int i = 0; i < kSplatNodes; ++i) { a[m].z = fogNodes[k * kSplatNodes + i]; std::memcpy(a[m].c, &fogFront[(k * kSplatNodes + i) * 4], 16); a[m++].out = -1; }
                std::sort(a, a + m, [](const At& p, const At& q) { return p.z < q.z; });
                a[m].z = 1e30f; std::memcpy(a[m].c, all, 16); a[m++].out = -2;
                float sb[4] = { 0, 0, 0, 0 }, fb[4] = { 0, 0, 0, 0 }, r[4] = { 0, 0, 0, 0 };
                const int last = nodes ? kSplatNodes : 0;
                for (int i = 0; i < m; ++i) {
                    float f[4], q[4];
                    fogInFront(p, n, a[i].z, f);
                    for (int c = 0; c < 4; ++c) { q[c] = std::max(sb[c], std::min(all[c], a[i].c[c]) ); }
                    const float ts = 1.f - 0.5f * (sb[3] + q[3]), tf = 1.f - 0.5f * (fb[3] + f[3]);
                    for (int c = 0; c < 3; ++c) { r[c] += (q[c] - sb[c]) * tf + (f[c] - fb[c]) * ts; }
                    r[3] = 1.f - (1.f - q[3]) * (1.f - f[3]);
                    if (a[i].out >= 0) { std::memcpy(&front[a[i].out * 4], r, 16); }
                    std::memcpy(sb, q, 16);
                    std::memcpy(fb, f, 16);
                }
                for (int i = 0; i < last; ++i) { if ( !(sn[i] < none) ) { std::memcpy(&front[i * 4], r, 16); } }
                std::memcpy(all, r, 16);
            } );
            std::vector<float>().swap(fogNodes);
            std::vector<float>().swap(fogFront);
        }
    }
    const bool mix = !splat.front.empty();   // surfaces and splats in one picture
    // passes of the particles: depths of the surfaces in every pixel (some of the samples, 0 = open)
    const int kSolid = std::min(8, nS);
    std::vector<float> solid(aov.particles && mix ? npx * kSolid : 0, 0.f);

    for (int si = 0; si < nS && (anyTris || !anySoft); ++si) {
        const double ox = ( (si % grid) + 0.5 ) / grid, oy = ( (si / grid) + 0.5 ) / grid;
        const Step& stp = stepsData[ sampleStep[si] ];
        rasterSample(si);
        const std::vector<Tri>& tris = *trisPtr;
        const Vec3& camPos = stp.camPos;
        if (aov.shadow) {
            std::fill(shadowSample.begin(), shadowSample.end(), 0.f);
        }
        std::fill(aoSample.begin(), aoSample.end(), 0.f);
        const Vec3 span = stp.hi - stp.lo;
        const double aoDist = s.aoDistance > 0. ? s.aoDistance : 0.1 * std::sqrt( std::max( 0., dot(span, span) ) );
        const int aoRays = std::max( 1, (s.aoSamples + nS - 1) / nS );
        if (mix) {
            std::fill(sampleZ.begin(), sampleZ.end(), 0.f);
        }
        // shading pass (one shaded sample per pixel for this sample position)
        std::fill(sampleCol.begin(), sampleCol.end(), 0.f);
        runRows([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < W; ++x) {
                    const size_t k = (size_t)y * W + x;
                    const int ti = triId[k];
                    if (ti < 0) {
                        continue;
                    }
                    const Tri& t = tris[ti];
                    const double b0 = bary[k * 2], b1 = bary[k * 2 + 1], b2 = 1. - b0 - b1;
                    const Vec3 P = t.P[0] * b0 + t.P[1] * b1 + t.P[2] * b2;
                    Vec3 N = normalize(t.N[0] * b0 + t.N[1] * b1 + t.N[2] * b2);
                    Vec2 uv;
                    uv.x = t.T[0].x * b0 + t.T[1].x * b1 + t.T[2].x * b2;
                    uv.y = t.T[0].y * b0 + t.T[1].y * b1 + t.T[2].y * b2;
                    const Vec3 V = normalize(camPos - P);   // towards the camera
                    if (mix) {
                        sampleZ[k] = (float)( -stp.view.point(P).z );
                    }
                    if (aov.depth && !t.catcher) {
                        const double zc = -stp.view.point(P).z;
                        const float dv = (float)( aov.depthInverse ? (zc > 1e-9 ? 1. / zc : 0.) : zc );
                        float& dd = (*aov.depth)[k];
                        // closest surface wins (1/z: largest)
                        if ( (dd == 0.f) || (aov.depthInverse ? dv > dd : dv < dd) ) {
                            dd = dv;
                        }
                    }
                    if (dot(N, V) < 0.) {
                        N = N * -1.;                         // two-sided
                    }
                    if (dataAov && !t.catcher) {
                        const float zc = (float)( -stp.view.point(P).z );
                        if ( zc < closest[k] ) {
                            closest[k] = zc;
                            if (aov.position) {
                                float* d = &(*aov.position)[k * 3];
                                d[0] = (float)P.x; d[1] = (float)P.y; d[2] = (float)P.z;
                            }
                            if (aov.normal) {
                                float* d = &(*aov.normal)[k * 3];
                                d[0] = (float)N.x; d[1] = (float)N.y; d[2] = (float)N.z;
                            }
                            if (aov.material) {
                                const Material& dm = t.mesh->material;
                                float* d = &(*aov.material)[k * 3];
                                d[0] = (float)dm.roughness; d[1] = (float)dm.metalness; d[2] = (float)dm.specular;
                            }
                            if (aov.uv) {
                                float* d = &(*aov.uv)[k * 2];
                                d[0] = (float)uv.x; d[1] = (float)uv.y;
                            }
                            if (wantMotion && ( nextStep.tris.size() == tris.size() ) ) {
                                const Tri& tn = nextStep.tris[ti];
                                // screen barycentrics (not perspective-corrected) for the screen motion
                                float* d = &(*aov.motion)[k * 2];
                                double mx = 0., my = 0.;
                                const double bb[3] = { b0, b1, b2 };
                                for (int v = 0; v < 3; ++v) {
                                    mx += bb[v] * (tn.sx[v] - t.sx[v]);
                                    my += bb[v] * (tn.sy[v] - t.sy[v]);
                                }
                                d[0] = (float)mx; d[1] = (float)my;
                            }
                        }
                    }
                    if ( !aoSample.empty() ) {
                        aoSample[k] = (float)shader.occlusion(stp, t, P, N, V, aoRays, aoDist, x, y, si, nS);
                    }
                    float c[4] = { 0, 0, 0, 0 };
                    double opacityMap = 1.;                  // opacity map of the material
                    double pv[eScanlinePassCount][3] = {};   // shading passes of this sample
                    switch (s.output) {
                    case ScanlineOutput::Depth: {
                        const float d = (float)std::sqrt( dot(P - camPos, P - camPos) );
                        c[0] = c[1] = c[2] = d; c[3] = 1.f;
                        break;
                    }
                    case ScanlineOutput::Position:
                        c[0] = (float)P.x; c[1] = (float)P.y; c[2] = (float)P.z; c[3] = 1.f;
                        break;
                    case ScanlineOutput::Normal:
                        c[0] = (float)N.x; c[1] = (float)N.y; c[2] = (float)N.z; c[3] = 1.f;
                        break;
                    case ScanlineOutput::UV:
                        c[0] = (float)uv.x; c[1] = (float)uv.y; c[2] = 0.f; c[3] = 1.f;
                        break;
                    default: {
                        shader.surface(stp, t, b0, b1, P, N, V, uv, t.lodArea, std::sqrt( dot(P - camPos, P - camPos) ), x, y, si, nS, 0,
                                       c, pv, &opacityMap, shadowSample.empty() ? 0 : &shadowSample[k]);
                        break;
                    }
                    }
                    // wireframe / lines: rgba output only
                    if ( (t.lineMode != 0) && (s.output == ScanlineOutput::RGBA) ) {
                        const double pxs = x + ox, pys = y + oy;
                        if (t.lineMode == 1) {
                            // wireframe: flat lines in the base colour
                            const Vec3& bcol = t.mesh->material.baseColor;
                            c[0] = (float)bcol.x; c[1] = (float)bcol.y; c[2] = (float)bcol.z; c[3] = 1.f;
                            for (int q = 0; q < eScanlinePassCount; ++q) {
                                for (int ch = 0; ch < 3; ++ch) {
                                    pv[q][ch] = (q == eScanlinePassBase) ? c[ch] : 0.;
                                }
                            }
                        } else if (edgeDistance(t, pxs, pys) <= kLineHalfWidth) {
                            c[0] = c[1] = c[2] = 0.02f;
                            c[3] = 1.f;
                            for (int q = 0; q < eScanlinePassCount; ++q) {
                                for (int ch = 0; ch < 3; ++ch) {
                                    pv[q][ch] = (q == eScanlinePassBase) ? 0.02 : 0.;
                                }
                            }
                        }
                    }
                    float op = 1.f;
                    if ( (s.output == ScanlineOutput::RGBA) && (t.mesh->material.opacity * opacityMap < 1.) ) {
                        op = (float)std::max(0., t.mesh->material.opacity * opacityMap);
                        for (int ch = 0; ch < 4; ++ch) {
                            c[ch] *= op;
                        }
                        for (int q = 0; q < eScanlinePassCount; ++q) {
                            for (int ch = 0; ch < 3; ++ch) {
                                pv[q][ch] *= op;
                            }
                        }
                    }
                    if (aov.deep) {
                        deepAdd(stp, y, x, t.mesh, P, c, 1.);
                    }
                    // what is seen through a transparent surface (holes and soft edges of cards, opacity)
                    if ( (s.output == ScanlineOutput::RGBA) && (c[3] < 0.999f) && s.zBuffer && (s.projectionMode != 3) ) {
                        const Vec3 d = (s.projectionMode == 4) || !stp.orthographic ? V * -1. : stp.forward;
                        float bc[4];
                        double bp[eScanlinePassCount][3];
                        const float under = 1.f - c[3];
                        std::function<void(const Mesh*, const Vec3&, const float*, double)> seen;
                        double most = c[3];
                        if (aov.deep) {
                            seen = [&](const Mesh* m, const Vec3& at, const float* lc, double w) { deepAdd(stp, y, x, m, at, lc, w * under); };
                        } else if (mix) {
                            // splats and fog go in front of and behind the surface that is seen most
                            seen = [&](const Mesh*, const Vec3& at, const float* lc, double w) {
                                if (lc[3] * w * under > most) { most = lc[3] * w * under; sampleZ[k] = (float)( -stp.view.point(at).z ); }
                            };
                        }
                        shader.trace(stp, P, d, std::sqrt( dot(P - camPos, P - camPos) ), x, y, si, nS, 0, 0., bc, bp, seen ? &seen : nullptr);
                        for (int ch = 0; ch < 4; ++ch) {
                            c[ch] += bc[ch] * under;
                        }
                        for (int q = 0; q < eScanlinePassCount; ++q) {
                            for (int ch = 0; ch < 3; ++ch) {
                                pv[q][ch] += bp[q][ch] * under;
                            }
                        }
                    }
                    float* o = &sampleCol[k * C];
                    for (int ch = 0; ch < 4; ++ch) {
                        o[ch] = c[ch];
                    }
                    for (int q = 0; q < eScanlinePassCount; ++q) {
                        if (passSlot[q] >= 0) {
                            float* pd = o + 4 + 3 * passSlot[q];
                            pd[0] = (float)pv[q][0]; pd[1] = (float)pv[q][1]; pd[2] = (float)pv[q][2];
                        }
                    }
                }
            }
        });
        if (aov.deep) {
            continue;   // deep samples stay in their pixel: no smear, no filter
        }
        // motion blur smear: each time sample covers 1 / nS of the shutter, so its colour is spread along the
        // screen motion over that slice. Few samples then give a continuous streak instead of separate copies.
        // Premultiplied colours scatter exactly; a target closer to the camera than the source keeps its own.
        if ( velA && (nS > 1) ) {
            std::vector<float> sm( sampleCol.size(), 0.f );
            std::vector<float> stat( sampleCol.size(), 0.f ); // surfaces that do not move in this slice
            std::vector<float> movedLen( triId.size(), 0.f ), movedDir( triId.size() * 2, 0.f );
            const double slice = 1. / nS;
            for (size_t k = 0; k < triId.size(); ++k) {
                if (triId[k] < 0) {
                    // nothing rendered here: keep what the shading pass wrote (transparent)
                    for (int ch = 0; ch < C; ++ch) {
                        stat[k * C + ch] = sampleCol[k * C + ch];
                    }
                }
            }
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const size_t k = (size_t)y * W + x;
                    const int ti = triId[k];
                    const float* c = &sampleCol[k * C];
                    if ( (ti < 0) || ( (size_t)ti >= velA->size() ) ) {
                        continue;
                    }
                    const Tri& ta = (*velA)[ti];
                    const Tri& tb = (*velB)[ti];
                    const double b0 = bary[k * 2], b1 = bary[k * 2 + 1], b2 = 1. - b0 - b1;
                    const double vx = ( b0 * (tb.sx[0] - ta.sx[0]) + b1 * (tb.sx[1] - ta.sx[1]) + b2 * (tb.sx[2] - ta.sx[2]) ) * velScale * slice;
                    const double vy = ( b0 * (tb.sy[0] - ta.sy[0]) + b1 * (tb.sy[1] - ta.sy[1]) + b2 * (tb.sy[2] - ta.sy[2]) ) * velScale * slice;
                    const double len = std::sqrt(vx * vx + vy * vy);
                    if (len < 0.75) {
                        float* d = &stat[k * C];
                        for (int ch = 0; ch < C; ++ch) {
                            d[ch] = c[ch];
                        }
                        continue;
                    }
                    movedLen[k] = (float)len;
                    movedDir[k * 2] = (float)(vx / len);
                    movedDir[k * 2 + 1] = (float)(vy / len);
                    const int K = std::min( 64, (int)std::ceil(len * 1.5) );
                    const float wk = 1.f / K;
                    const float zs = depth[k];
                    for (int q = 0; q < K; ++q) {
                        const double f = ( (q + 0.5) / K ) - 0.5;
                        const int xx = (int)std::floor(x + 0.5 + vx * f), yy = (int)std::floor(y + 0.5 + vy * f);
                        if ( (xx < 0) || (xx >= W) || (yy < 0) || (yy >= H) ) {
                            continue;
                        }
                        const size_t kk = (size_t)yy * W + xx;
                        if ( (triId[kk] >= 0) && (depth[kk] < zs - 1e-5f) && (tris[triId[kk]].mesh != tris[ti].mesh) ) {
                            continue;   // occluded by a closer surface at that pixel
                        }
                        float* d = &sm[kk * C];
                        for (int ch = 0; ch < C; ++ch) {
                            d[ch] += c[ch] * wk;
                        }
                    }
                }
            }
            // what is behind a moving surface is unknown in this pass: borrow the nearest still surface along the
            // motion (the background the streak passes over), so the streak does not show holes
            {
                std::vector<float> fill(stat);
                for (int y = 0; y < H; ++y) {
                    for (int x = 0; x < W; ++x) {
                        const size_t k = (size_t)y * W + x;
                        const int ti = triId[k];
                        if ( (ti < 0) || (movedLen[k] <= 0.f) ) {
                            continue;
                        }
                        const double ux = movedDir[k * 2], uy = movedDir[k * 2 + 1];
                        float accC[4 + 3 * eScanlinePassCount] = {};
                        int found = 0;
                        for (int sgn = -1; sgn <= 1; sgn += 2) {
                            for (int r = 1; r <= 160; ++r) {
                                const int xx = (int)std::floor(x + 0.5 + sgn * ux * r), yy = (int)std::floor(y + 0.5 + sgn * uy * r);
                                if ( (xx < 0) || (xx >= W) || (yy < 0) || (yy >= H) ) {
                                    break;
                                }
                                const size_t kk = (size_t)yy * W + xx;
                                if ( (triId[kk] < 0) || (movedLen[kk] <= 0.f) ) {
                                    for (int ch = 0; ch < C; ++ch) {
                                        accC[ch] += stat[kk * C + ch];
                                    }
                                    ++found;
                                    break;
                                }
                            }
                        }
                        if (found) {
                            for (int ch = 0; ch < C; ++ch) {
                                fill[k * C + ch] = accC[ch] / found;
                            }
                        }
                    }
                }
                stat.swap(fill);
            }
            // moving streaks over the still surfaces
            for (size_t k = 0; k < triId.size(); ++k) {
                float* d = &sm[k * C];
                const float* st0 = &stat[k * C];
                const float a = std::min(1.f, d[3]);
                for (int ch = 0; ch < C; ++ch) {
                    d[ch] = std::min(ch == 3 ? 1.f : 1e30f, d[ch]) + st0[ch] * (1.f - a);
                }
            }
            sampleCol.swap(sm);
        }
        if ( !solid.empty() && (si * kSolid / nS != (si + 1) * kSolid / nS) ) {
            const int q = si * kSolid / nS;
            for (size_t k = 0; k < npx; ++k) { solid[k * kSolid + q] = sampleCol[k * C + 3] > 0.5f ? sampleZ[k] : 0.f; }
        }
        // with splats: the part of every row that has surfaces at all, the rest is only splats
        std::vector<int> from, to;
        float whole = 0.f;      // the weights of all the samples around a pixel
        if (mix) {
            for (int j = -fri; j <= fri; ++j) {
                const double wy = filterWeight(s.filter, j + oy - 0.5, fr);
                for (int i = -fri; (wy != 0.) && i <= fri; ++i) { whole += (float)( wy * filterWeight(s.filter, i + ox - 0.5, fr) ); }
            }
            from.assign(H, W);
            to.assign(H, -1);
            runRows([&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    for (int x = 0; x < W; ++x) {
                        const size_t k = (size_t)y * W + x;
                        const float* c = &sampleCol[k * C];
                        if ( (triId[k] >= 0) || (c[0] != 0.f) || (c[1] != 0.f) || (c[2] != 0.f) || (c[3] != 0.f) ) {
                            from[y] = std::min(from[y], x);
                            to[y] = x;
                        }
                    }
                }
            });
        }
        // filter pass (gather): every pixel takes the weighted samples around it
        runRows([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < W; ++x) {
                    float acc[4 + 3 * eScanlinePassCount] = {};
                    float accS = 0.f, accO = 0.f;
                    float ws = 0.f;
                    const size_t here = (size_t)y * W + x;
                    // particles that only add light have no alpha
                    const float* all = mix ? &splat.rgba[here * 4] : 0;
                    if ( all && !(all[3] > 0.f) && !(all[0] + all[1] + all[2] > 0.f) ) {
                        all = 0;
                    }
                    if ( mix && (x >= fri) && (y >= fri) && (x + fri < W) && (y + fri < H) ) {
                        bool alone = true;
                        for (int yy = std::max(0, y - fri); alone && yy <= std::min(H - 1, y + fri); ++yy) {
                            alone = (x + fri < from[yy]) || (x - fri > to[yy]);
                        }
                        if (alone) {
                            for (int ch = 0; all && ch < 4; ++ch) {
                                (*out)[here * 4 + ch] += whole * all[ch];
                                if ( (ch < 3) && (passSlot[eScanlinePassBase] >= 0) ) {
                                    passAcc[here * 3 * nPass + 3 * passSlot[eScanlinePassBase] + ch] += whole * all[ch];
                                }
                            }
                            wsum[here] += whole;
                            continue;
                        }
                    }
                    for (int j = -fri; j <= fri; ++j) {
                        const int yy = y + j;
                        if ( (yy < 0) || (yy >= H) ) {
                            continue;
                        }
                        const double wy = filterWeight(s.filter, (yy + oy) - (y + 0.5), fr);
                        if (wy == 0.) {
                            continue;
                        }
                        for (int i = -fri; i <= fri; ++i) {
                            const int xx = x + i;
                            if ( (xx < 0) || (xx >= W) ) {
                                continue;
                            }
                            const double w = wy * filterWeight(s.filter, (xx + ox) - (x + 0.5), fr);
                            if (w == 0.) {
                                continue;
                            }
                            const float* sc = &sampleCol[( (size_t)yy * W + xx ) * C];
                            if (all) {
                                // the splats of this pixel in front of the sample, the sample, the splats behind it
                                const float z = sampleZ[(size_t)yy * W + xx];
                                float f[4] = { all[0], all[1], all[2], all[3] };
                                if (z > 0.f) {
                                    splatsInFront(&splatNodes[here * kSplatNodes], &splat.front[here * kSplatNodes * 4], z, f);
                                }
                                const float open = (float)w * (1.f - f[3]), behind = 1.f - std::min(1.f, sc[3]);
                                for (int ch = 0; ch < C; ++ch) {
                                    acc[ch] += open * sc[ch];
                                }
                                for (int ch = 0; ch < 4; ++ch) {
                                    const float v = (float)w * ( f[ch] + (all[ch] - f[ch]) * behind );
                                    acc[ch] += v;
                                    if ( (ch < 3) && (passSlot[eScanlinePassBase] >= 0) ) {
                                        acc[4 + 3 * passSlot[eScanlinePassBase] + ch] += v;
                                    }
                                }
                            } else {
                                for (int ch = 0; ch < C; ++ch) {
                                    acc[ch] += (float)w * sc[ch];
                                }
                            }
                            if (!shadowSample.empty()) {
                                accS += (float)w * shadowSample[(size_t)yy * W + xx];
                            }
                            if ( !aoSample.empty() ) {
                                accO += (float)w * aoSample[(size_t)yy * W + xx];
                            }
                            ws += (float)w;
                        }
                    }
                    const size_t k = (size_t)y * W + x;
                    float* o = &(*out)[k * 4];
                    for (int ch = 0; ch < 4; ++ch) {
                        o[ch] += acc[ch];
                    }
                    for (int ch = 0; ch < 3 * nPass; ++ch) {
                        passAcc[k * 3 * nPass + ch] += acc[4 + ch];
                    }
                    if (!shadowAcc.empty()) {
                        shadowAcc[k] += accS;
                    }
                    if ( !aoAcc.empty() ) {
                        aoAcc[k] += accO;
                    }
                    wsum[k] += ws;
                }
            }
        });
    }
    if (aov.particles && !aov.deep) {
        aov.particles->clear(W, H);
        bool moves = false;
        for (int i = 1; i < nSteps; ++i) { moves = moves || (stepIndex[i] != stepIndex[0]); }
        for (int i = 0; anySplats && i < (moves ? nSteps : 1); ++i) {
            const Step& at = stepsData[stepIndex[i]];
            const bool last = i + 1 == nSteps, end = last || (i == 0), values = !moves || (i == nSteps / 2);
            const float w = moves ? (float)( (end ? 0.5 : 1.) / (nSteps - 1) ) : 1.f;
            const Step& other = moves ? stepsData[stepIndex[last ? i - 1 : i + 1]] : at;
            std::vector<SplatItem> items;
            for (const SplatItem& it : at.splats) {
                if ( it.splats->looks.empty() ) {
                    continue;
                }
                const size_t n = &it - at.splats.data();
                items.push_back(it);
                if ( moves && (n < other.splats.size()) && !other.splats[n].splats->vel.empty() ) {
                    items.back().nextPixel = &other.splats[n].pixel;
                    items.back().nextWorld = &other.splats[n].world;
                    items.back().nextFrames = other.splats[n].splats->frame - it.splats->frame;
                }
            }
            if ( items.empty() ) {
                continue;
            }
            SplatSettings st;
            st.width = W;
            st.height = H;
            st.sortPixels = s.splatSortPixels;
            st.threads = s.threads;
            st.nearClip = at.nearClip;
            st.farClip = at.farClip;
            st.focusScale = at.lensPixels;
            st.focus = at.focus;
            st.motionFrom = !moves || end ? 0. : -0.5;
            st.motionTo = moves ? 0.5 : 0.;
            st.hits = [&](int x, int y, const SplatHit* h, int n) {
                APFXParticles::InfoPixel* p = nullptr;
                const float* sd = solid.empty() ? nullptr : &solid[( (size_t)y * W + x ) * kSolid];
                for (int k = n - 1; k >= 0; --k) {
                    float open = 1.f;
                    if (sd) {
                        int c = 0;
                        for (int q = 0; q < kSolid; ++q) { c += (sd[q] <= 0.f) || (sd[q] > h[k].z); }
                        open = (float)c / kSolid;
                    }
                    if (open <= 0.f) {
                        continue;
                    }
                    if (!p) { p = &aov.particles->get(x, y); }
                    p->add(*h[k].info, h[k].cover * open * w);
                    if (values) { p->nearer(*h[k].info, h[k].cover * open); }
                }
            };
            SplatImage o;
            renderSplats(items, st, nullptr, false, false, &o);
        }
        runRows([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) { for (APFXParticles::InfoPixel& p : aov.particles->rows[y]) { p.finish(); } }
        });
    }
    for (size_t k = 0; k < wsum.size(); ++k) {
        const float w = wsum[k];
        float* o = &(*out)[k * 4];
        for (int ch = 0; ch < 4; ++ch) {
            o[ch] = w != 0.f ? o[ch] / w : 0.f;
        }
        if (aov.shadow) {
            (*aov.shadow)[k] = w != 0.f ? shadowAcc[k] / w : 0.f;
        }
        if (aov.ao) {
            (*aov.ao)[k] = w != 0.f ? std::max( 0.f, std::min(1.f, 1.f - aoAcc[k] / w) ) : 1.f;
        }
    }
    for (int q = 0; q < eScanlinePassCount; ++q) {
        if (passSlot[q] < 0) {
            continue;
        }
        std::vector<float>& pb = *aov.pass[q];
        pb.assign( (size_t)W * H * 3, 0.f );
        for (size_t k = 0; k < wsum.size(); ++k) {
            const float w = wsum[k];
            if (w == 0.f) {
                continue;
            }
            const float* src = &passAcc[k * 3 * nPass + 3 * passSlot[q]];
            pb[k * 3] = src[0] / w; pb[k * 3 + 1] = src[1] / w; pb[k * 3 + 2] = src[2] / w;
        }
    }
    if (!anySoft) {
        return;
    }
    if (!anyTris && !aov.deep) {
        *out = splat.rgba;
        if (aov.pass[eScanlinePassBase]) {
            for (size_t k = 0; k < npx; ++k) { for (int c = 0; c < 3; ++c) { (*aov.pass[eScanlinePassBase])[k * 3 + c] = splat.rgba[k * 4 + c]; } }
        }
    }
    if (aov.deep) {
        // both hide each other: every sample keeps what the other kind lets through in front of it
        runRows([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                std::vector<SolvDeep::Fragment>& A = (*aov.deep)[y];
                if ( (size_t)y >= splat.deep.size() ) {
                    continue;
                }
                std::vector<SolvDeep::Fragment>& B = splat.deep[y];
                if ( B.empty() ) {
                    continue;
                }
                const auto before = [](const SolvDeep::Fragment& p, const SolvDeep::Fragment& q) { return p.x < q.x || (p.x == q.x && p.z < q.z); };
                std::stable_sort(A.begin(), A.end(), before);
                std::stable_sort(B.begin(), B.end(), before);
                std::vector<SolvDeep::Fragment> r;
                r.reserve( A.size() + B.size() );
                size_t a = 0, b = 0;
                int x = -1;
                float ta = 1.f, tb = 1.f;
                while ( ( a < A.size() ) || ( b < B.size() ) ) {
                    const bool fromA = ( b >= B.size() ) || ( ( a < A.size() ) && before(A[a], B[b]) );
                    SolvDeep::Fragment f = fromA ? A[a++] : B[b++];
                    if (f.x != x) {
                        x = f.x;
                        ta = tb = 1.f;
                    }
                    const float k = std::max(0.f, fromA ? tb : ta);
                    ( fromA ? ta : tb ) -= f.c[3];
                    for (int c = 0; c < 4; ++c) { f.c[c] *= k; }
                    if ( (f.c[3] > 1e-6f) || (f.c[0] + f.c[1] + f.c[2] > 1e-6f) ) {
                        r.push_back(f);
                    }
                }
                A.swap(r);
            }
        });

        return;
    }
    if (!anySplats) {
        return;     // fog is not in the data passes
    }
    // data passes: where the splats are closed enough and closer than the surfaces
    if ( aov.depth || dataAov ) {
        const Step& at = stepsData[stepIndex[nSteps / 2]];
        const Mat4 back = at.viewProj.inverse();
        runRows([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < W; ++x) {
                    const size_t k = (size_t)y * W + x;
                    const float z = splat.depth[k];
                    if ( (z <= 0.f) || ( (splatAlpha.empty() ? splat.rgba[k * 4 + 3] : splatAlpha[k]) < 0.5f ) ) {
                        continue;
                    }
                    if (aov.depth) {
                        const float dv = aov.depthInverse ? 1.f / z : z;
                        float& dd = (*aov.depth)[k];
                        if ( (dd == 0.f) || (aov.depthInverse ? dv > dd : dv < dd) ) {
                            dd = dv;
                        }
                    }
                    if ( !dataAov || (closest[k] <= z) ) {
                        continue;
                    }
                    if (aov.position) {
                        const double nx = ( x + 0.5 + s.originX - s.formatX1 ) / fw * 2. - 1., ny = ( y + 0.5 + s.originY - s.formatY1 ) / fh * 2. - 1.;
                        const Vec3 p = back.point( Vec3(nx, ny, -1.) ), q = back.point( Vec3(nx, ny, 0.) );
                        const double zp = -at.view.point(p).z, zq = -at.view.point(q).z, t = std::fabs(zq - zp) > 1e-12 ? (z - zp) / (zq - zp) : 0.;
                        const Vec3 P = p + (q - p) * t;
                        float* d = &(*aov.position)[k * 3];
                        d[0] = (float)P.x; d[1] = (float)P.y; d[2] = (float)P.z;
                    }
                    if (aov.normal) { std::fill_n(&(*aov.normal)[k * 3], 3, 0.f); }
                    if (aov.uv) { std::fill_n(&(*aov.uv)[k * 2], 2, 0.f); }
                    if (aov.material) { std::fill_n(&(*aov.material)[k * 3], 3, 0.f); }
                    if ( aov.motion && !splat.motion.empty() ) {
                        (*aov.motion)[k * 2] = splat.motion[k * 2];
                        (*aov.motion)[k * 2 + 1] = splat.motion[k * 2 + 1];
                    }
                }
            }
        });
    }
}

void
splatLighting(const Scene& scene, const Vec3& eye, const TextureResolver& textures, int threads, std::vector<SplatLighting>* out)
{
    out->clear();
    Scene sc(scene);
    Prim& cp = sc.define("/__eye", PrimType::Camera);
    cp.camera = std::make_shared<Camera>();
    cp.local = Mat4::translate(eye);
    for (auto& kv : sc.prims()) {
        if (kv.second.light && kv.second.light->castShadows) {
            std::shared_ptr<Light> l = std::make_shared<Light>(*kv.second.light);
            l->shadowResolution = std::min(1024, l->shadowResolution);
            l->shadowSamples = std::min(8, l->shadowSamples);
            kv.second.light = l;
        }
    }
    ScanlineSettings s;
    s.width = s.height = 16;
    s.formatX2 = s.formatY2 = 16;
    s.threads = threads;
    std::vector<float> none;
    ScanlineAOV a;
    a.splatLight = out;
    scanlineRenderSteps(std::vector<const Scene*>(1, &sc), "/__eye", s, textures, nullptr, &none, a);
}
} // namespace Solv3D
