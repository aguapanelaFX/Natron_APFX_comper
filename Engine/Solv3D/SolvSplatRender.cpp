/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvSplatRender.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <thread>

namespace Solv3D {
namespace {
float srgbToLinear(float v)
{
    const float a = std::fabs(v), l = a <= 0.04045f ? a / 12.92f : std::pow( (a + 0.055f) / 1.055f, 2.4f );

    return v < 0.f ? -l : l;
}

float linearToSrgb(float v)
{
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
}

} // namespace

void
splatLit(int space, const float* light, float* c)
{
    for (int k = 0; k < 3; ++k) { c[k] = space == 2 ? c[k] * light[k] : linearToSrgb(srgbToLinear(c[k]) * light[k]); }
}

namespace {

const int kTile = 16;
const double kSmear = 0.15;
const int kWindow = 16;             // splats that wait for their turn in a pixel

int
threadCount(int asked)
{
    return asked > 0 ? asked : (int)std::max( 1u, std::thread::hardware_concurrency() );
}

void
parallel(int n, int threads, int grain, const std::function<void(int, int, int)>& f)
{
    std::atomic<int> next(0);
    const auto work = [&](int id) {
        for (;;) {
            const int a = next.fetch_add(grain);
            if (a >= n) {
                return;
            }
            f( a, std::min(n, a + grain), id );
        }
    };
    if ( (threads < 2) || (n <= grain) ) {
        work(0);

        return;
    }
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back(work, t);
    }
    for (std::thread& t : pool) {
        t.join();
    }
}

// a splat on the picture
struct Dot
{
    float x, y;                     // centre
    float a, b, c;                  // a dx^2 + 2 b dx dy + c dy^2 = squared distance in standard deviations
    float alpha, r, g, bl;
    float z, zx, zy;                // depth at the centre, and how it changes across the splat
    float away;                     // distance of the centre from the camera
    float rx, ry;                   // half size of the box
    float cut;                      // largest squared distance that is seen
    float mx, my;                   // motion
    int item;
    int stamp;                      // particles with a picture: place in the list of stamps, or -1
    std::uint32_t part;             // number of the splat in its set
};

// the picture of a particle
struct Stamp
{
    const APFXParticles::Sprite* sprite;
    float m[4];                     // pixels from the centre -> -1..1 of the picture
    float wx, wy;                   // its way (motion blur)
    int level, variant, steps;
    float px, py;                   // pivot
    const float* tint;              // colours of the image, or null
};

// colours of the files -> linear
void
toLinear(int space, float* c)
{
    if (space == 2) {
        return;
    }
    const float r = srgbToLinear(c[0]), g = srgbToLinear(c[1]), b = srgbToLinear(c[2]);
    if (space == 1) {
        // Rec.709 -> AP1 (white D65 -> D60)
        c[0] = 0.613097f * r + 0.339523f * g + 0.047379f * b;
        c[1] = 0.070194f * r + 0.916354f * g + 0.013452f * b;
        c[2] = 0.020616f * r + 0.109570f * g + 0.869815f * b;
    } else {
        c[0] = r; c[1] = g; c[2] = b;
    }
}

// premultiplied
void
toLinearMul(int space, float* c)
{
    if ( (space == 2) || (c[3] <= 1e-6f) ) {
        return;
    }
    const float i = 1.f / c[3];
    float v[3] = { c[0] * i, c[1] * i, c[2] * i };
    toLinear(space, v);
    for (int k = 0; k < 3; ++k) { c[k] = v[k] * c[3]; }
}

struct Projector
{
    double p[4][4];                 // rows x, y, z (depth), w
    explicit Projector(const Mat4& m) { std::memcpy(p, m.m, sizeof(p)); }
    void row(const double* v, double* o) const { for (int r = 0; r < 4; ++r) { o[r] = p[r][0] * v[0] + p[r][1] * v[1] + p[r][2] * v[2] + p[r][3]; } }
};

void
makeDots(const SplatItem& it, int item, const SplatSettings& s, bool wantMotion, bool linearFirst, int threads, std::vector<std::vector<Dot> >* parts, std::vector<std::vector<Stamp> >* stamps)
{
    const Splats& S = *it.splats;
    const Projector P(it.pixel * it.world);
    const Mat4 nextM = (it.nextPixel ? *it.nextPixel : it.pixel) * (it.nextWorld ? *it.nextWorld : it.world);
    const Projector N(nextM);
    // particles fly on their own; without steps in the renderer they blur themselves
    const bool flies = S.vel.size() == S.count * 3, alone = flies && (s.motionTo == s.motionFrom) && (S.shutter > 0.);
    const double fly = alone && (it.nextFrames == 0.) ? 1. : it.nextFrames;
    const bool looks = S.looks.size() == S.count, pictures = looks && ( it.sprite || !it.pictures.empty() );
    const bool moves = it.nextPixel || it.nextWorld || alone;
    const Vec3 eye = it.world.inverse().point(it.eye);
    const double W = s.width, H = s.height, ks = it.size;
    const double half = 0.5 * std::max(W, H);
    // world distance from the camera: does not change when the camera only turns. Orthographic: depth
    const Mat4& M = it.world;
    const auto apart = [&](const double* v) {
        const Vec3 w = M.point( Vec3(v[0], v[1], v[2]) );
        const double dx = w.x - it.eye.x, dy = w.y - it.eye.y, dz = w.z - it.eye.z;

        return it.orthographic ? w.x * it.pixel.m[2][0] + w.y * it.pixel.m[2][1] + w.z * it.pixel.m[2][2] + it.pixel.m[2][3] : std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    const bool filtered = s.antialias || S.antialiased;
    const float tint[3] = { (float)it.tint.x, (float)it.tint.y, (float)it.tint.z };
    const bool smear = moves && ( alone || (s.motionTo != s.motionFrom) );
    const double mid = alone ? 0. : (s.motionFrom + s.motionTo) * 0.5, len = alone ? S.shutter / std::fabs(fly) : s.motionTo - s.motionFrom;
    const int G = 8192, blocks = (int)( (S.count + G - 1) / G );
    parts->assign( blocks, std::vector<Dot>() );
    stamps->assign( pictures ? blocks : 0, std::vector<Stamp>() );
    parallel(blocks, threads, 1, [&](int ba, int bb, int) {
        for (int block = ba; block < bb; ++block) {
            std::vector<Dot>& out = (*parts)[block];
            const size_t end = std::min(S.count, (size_t)(block + 1) * G);
            for (size_t i = (size_t)block * G; i < end; ++i) {
                float alpha = (float)(S.alpha[i] * it.opacity);
                if (alpha < 0.004f) {
                    continue;
                }
                const double v[3] = { S.pos[i * 3], S.pos[i * 3 + 1], S.pos[i * 3 + 2] };
                double h[4];
                P.row(v, h);
                if ( (h[2] <= s.nearClip) || (h[2] >= s.farClip) || (h[3] <= 1e-9) ) {
                    continue;
                }
                const double iw = 1. / h[3];
                double x = h[0] * iw, y = h[1] * iw;
                const double sm = std::max( S.scale[i * 3], std::max(S.scale[i * 3 + 1], S.scale[i * 3 + 2]) ) * ks;
                // far outside: the flat picture of a splat is wrong there (and it is not seen)
                if ( (std::fabs(x - W * 0.5) > W * 0.5 + half * 1.5) || (std::fabs(y - H * 0.5) > H * 0.5 + half * 1.5) ) {
                    continue;
                }
                if (sm <= 0.) {
                    continue;
                }
                // axes of the splat on the picture (first order), limited to a little outside of the frame
                const double cx = std::max( -0.3 * W, std::min(1.3 * W, x) ), cy = std::max( -0.3 * H, std::min(1.3 * H, y) );
                const double jx[3] = { (P.p[0][0] - cx * P.p[3][0]) * iw, (P.p[0][1] - cx * P.p[3][1]) * iw, (P.p[0][2] - cx * P.p[3][2]) * iw };
                const double jy[3] = { (P.p[1][0] - cy * P.p[3][0]) * iw, (P.p[1][1] - cy * P.p[3][1]) * iw, (P.p[1][2] - cy * P.p[3][2]) * iw };
                const double q0 = S.rot[i * 4], q1 = S.rot[i * 4 + 1], q2 = S.rot[i * 4 + 2], q3 = S.rot[i * 4 + 3];
                const double R[3][3] = { { 1. - 2. * (q2 * q2 + q3 * q3), 2. * (q1 * q2 - q0 * q3), 2. * (q1 * q3 + q0 * q2) },
                                         { 2. * (q1 * q2 + q0 * q3), 1. - 2. * (q1 * q1 + q3 * q3), 2. * (q2 * q3 - q0 * q1) },
                                         { 2. * (q1 * q3 - q0 * q2), 2. * (q2 * q3 + q0 * q1), 1. - 2. * (q1 * q1 + q2 * q2) } };
                double xx = 0., xy = 0., yy = 0., xz = 0., yz = 0.;
                for (int k = 0; k < 3; ++k) {
                    const double e = S.scale[i * 3 + k] * ks;
                    const double ax = (jx[0] * R[0][k] + jx[1] * R[1][k] + jx[2] * R[2][k]) * e;
                    const double ay = (jy[0] * R[0][k] + jy[1] * R[1][k] + jy[2] * R[2][k]) * e;
                    const double az = (P.p[2][0] * R[0][k] + P.p[2][1] * R[1][k] + P.p[2][2] * R[2][k]) * e;
                    xx += ax * ax; xy += ax * ay; yy += ay * ay; xz += ax * az; yz += ay * az;
                }
                // slope of the depth: before anything blurs the splat
                double zx = 0., zy = 0.;
                {
                    const double a = xx + 0.05, c = yy + 0.05, det = a * c - xy * xy;
                    if (det > 1e-12) { zx = (c * xz - xy * yz) / det; zy = (a * yz - xy * xz) / det; }
                }
                Dot d;
                d.mx = d.my = 0.f;
                double before = -1.;
                d.stamp = -1;
                Stamp stamp;
                bool pictured = false;
                float mean[4] = { 1.f, 1.f, 1.f, 1.f };
                d.part = (std::uint32_t)i;
                const APFXParticles::PartLook* const look = looks ? &S.looks[i] : nullptr;
                const APFXParticles::Sprite* const sprite = !pictures ? nullptr
                                                            : look->picture < 0 ? it.sprite.get()
                                                            : look->picture < (int)it.pictures.size() ? it.pictures[look->picture].get() : nullptr;
                if ( look && (look->picture >= 0) && !sprite ) {
                    continue;   // no image: nothing to see
                }
                if (sprite) {
                    std::memcpy( mean, &sprite->mean[(size_t)(look->variant % sprite->variants) * 4], sizeof(mean) );
                    const float wide = std::fabs(look->sx * look->sy);
                    if ( !(wide > 0.f) ) {
                        continue;
                    }
                    double cxx = xx, cyy = yy, cxy = xy;
                    if (s.focusScale > 0.) {
                        const double r = std::min( 0.25 * half, s.focusScale * std::fabs(1. / s.focus - 1. / h[2]) );
                        cxx += r * r * 0.25;
                        cyy += r * r * 0.25;
                    }
                    const double det = cxx * cyy - cxy * cxy, small_ = std::sqrt( std::sqrt( std::max(0., det) ) * wide ) * 2.;    // radius
                    if (small_ > 1.5) {
                        // the picture fills the ellipse of the splat: its radius is two standard deviations
                        const double sd = std::sqrt(det), tr = std::sqrt(cxx + cyy + 2. * sd), a = (cxx + sd) / tr, b = cxy / tr, c = (cyy + sd) / tr, iq = 0.5 / (a * c - b * b);
                        double roll = look->roll;
                        if (S.align && flies) {
                            double w[4];
                            const double u[3] = { v[0] + S.vel[i * 3], v[1] + S.vel[i * 3 + 1], v[2] + S.vel[i * 3 + 2] };
                            P.row(u, w);
                            const double ax = w[0] / std::max(1e-9, w[3]) - x, ay = w[1] / std::max(1e-9, w[3]) - y;
                            if (ax * ax + ay * ay > 1e-12) { roll += std::atan2(ay, ax) - APFXParticles::kPi2 * 0.25; }
                        }
                        const double cs = std::cos(roll), sn = std::sin(roll);
                        const double n[4] = { c * iq, -b * iq, -b * iq, a * iq };
                        pictured = true;
                        stamp.sprite = sprite;
                        stamp.variant = look->variant;
                        stamp.px = S.pivot[0];
                        stamp.py = S.pivot[1];
                        stamp.tint = look->tinted ? look->tint : nullptr;
                        stamp.level = sprite->levelFor(small_);
                        const double wx = 1. / look->sx, wy = 1. / look->sy;
                        stamp.m[0] = (float)( (cs * n[0] + sn * n[2]) * wx );
                        stamp.m[1] = (float)( (cs * n[1] + sn * n[3]) * wx );
                        stamp.m[2] = (float)( (cs * n[2] - sn * n[0]) * wy );
                        stamp.m[3] = (float)( (cs * n[3] - sn * n[1]) * wy );
                        stamp.wx = stamp.wy = 0.f;
                        stamp.steps = 1;
                    }
                }
                const double grow = filtered ? 0.16 : 0.3;
                if (filtered) {
                    before = (xx + 1e-4) * (yy + 1e-4) - xy * xy;
                }
                xx += grow;
                yy += grow;
                if (!filtered) {
                    before = xx * yy - xy * xy;
                }
                bool blurred = filtered;
                double vx = 0., vy = 0.;
                if ( moves && (smear || wantMotion) ) {
                    double nh[4];
                    if (flies) {
                        const double u[3] = { v[0] + S.vel[i * 3] * fly, v[1] + S.vel[i * 3 + 1] * fly, v[2] + S.vel[i * 3 + 2] * fly };
                        N.row(u, nh);
                    } else {
                        N.row(v, nh);
                    }
                    if (nh[3] > 1e-9) {
                        vx = nh[0] / nh[3] - x;
                        vy = nh[1] / nh[3] - y;
                    }
                    d.mx = (float)vx;
                    d.my = (float)vy;
                    if (smear) {
                        x += vx * mid;
                        y += vy * mid;
                        const double lx = vx * len, ly = vy * len;
                        if (pictured) {
                            const double way = std::sqrt(lx * lx + ly * ly), r = std::sqrt( std::sqrt( std::max(1e-12, xx * yy - xy * xy) ) ) * 2.;
                            stamp.wx = (float)lx;
                            stamp.wy = (float)ly;
                            stamp.steps = way < 0.5 ? 1 : std::max( 2, std::min( 16, (int)std::ceil( way / std::max(0.75, 0.3 * r) ) ) );
                        }
                        // spread of this part of the way: enough to run into the parts beside it without ripples
                        xx += lx * lx * kSmear; xy += lx * ly * kSmear; yy += ly * ly * kSmear;
                        blurred = true;
                    }
                }
                if (s.focusScale > 0.) {
                    const double r = std::min( 0.25 * half, s.focusScale * std::fabs(1. / s.focus - 1. / h[2]) );
                    xx += r * r * 0.25;
                    yy += r * r * 0.25;
                    blurred = blurred || (r > 0.1);
                }
                const double det = xx * yy - xy * xy;
                if ( !(det > 1e-12) ) {
                    continue;
                }
                if (pictured) {
                    if ( (s.focusScale > 0.) && blurred ) {
                        const double r = std::min( 0.25 * half, s.focusScale * std::fabs(1. / s.focus - 1. / h[2]) );
                        const double sharp = std::max(1e-12, before);
                        // 'before' has no blur in it; the way is in the steps of the picture
                        const double e = std::sqrt(sharp) + r * r * 0.25;
                        alpha *= (float)std::min( 1., std::sqrt(sharp) / e );
                    }
                } else if (blurred) {
                    // the same light on a larger area
                    alpha *= (float)std::min( 1., std::sqrt(std::max(0., before) / det) );
                }
                if (alpha < 0.002f) {
                    continue;
                }
                if (sprite && !pictured) {
                    alpha *= std::min( 1.f, mean[3] * std::fabs(look->sx * look->sy) );
                    if (alpha < 0.002f) {
                        continue;
                    }
                }
                const double id = 1. / det;
                d.a = (float)(yy * id);
                d.b = (float)(-xy * id);
                d.c = (float)(xx * id);
                d.cut = std::min( 9.f, 2.f * std::log(alpha / 0.0015f) );
                const double cut = std::sqrt( std::max(0.f, d.cut) );
                double hx = std::sqrt(xx) * cut, hy = std::sqrt(yy) * cut;
                if (pictured) {
                    // the square of the picture, turned
                    const double det2 = ( 1. + std::max( std::fabs(stamp.px), std::fabs(stamp.py) ) ) / ( (double)stamp.m[0] * stamp.m[3] - (double)stamp.m[1] * stamp.m[2] );
                    hx = ( std::fabs(stamp.m[3]) + std::fabs(stamp.m[1]) ) * std::fabs(det2) + std::fabs(stamp.wx) * 0.5 + 1.;
                    hy = ( std::fabs(stamp.m[2]) + std::fabs(stamp.m[0]) ) * std::fabs(det2) + std::fabs(stamp.wy) * 0.5 + 1.;
                }
                if ( (x + hx < 0.) || (y + hy < 0.) || (x - hx > W) || (y - hy > H) ) {
                    continue;
                }
                d.rx = (float)hx;
                d.ry = (float)hy;
                d.x = (float)x;
                d.y = (float)y;
                d.alpha = alpha;
                d.z = (float)h[2];
                d.away = (float)( s.sortPixels ? h[2] : apart(v) );
                // the depth does not run away at the thin sides
                const double most = 3. * std::sqrt(xx * zx * zx + 2. * xy * zx * zy + yy * zy * zy), lim = 0.9 * h[2];
                const double kz = most > lim ? lim / most : 1.;
                d.zx = (float)(zx * kz);
                d.zy = (float)(zy * kz);
                float c[3] = { S.color[i * 3], S.color[i * 3 + 1], S.color[i * 3 + 2] };
                if ( (it.degree > 0) && (S.degree > 0) ) {
                    double dir[3] = { v[0] - eye.x, v[1] - eye.y, v[2] - eye.z };
                    const double l = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
                    if (l > 1e-12) {
                        for (int k = 0; k < 3; ++k) { dir[k] /= l; }
                        splatDirectionColor(S, i, it.degree, dir, c);
                    }
                }
                for (int k = 0; k < 3; ++k) { c[k] = std::max(0.f, c[k]) * tint[k]; }
                if (it.light) {
                    const Vec3 w = M.point( Vec3(v[0], v[1], v[2]) );
                    const double at[3] = { w.x, w.y, w.z };
                    float f[3] = { 1.f, 1.f, 1.f };
                    it.light(i, at, f);
                    splatLit(it.space, f, c);
                }
                if (linearFirst) {
                    toLinear(it.space, c);
                }
                if (sprite && !pictured) {
                    for (int k = 0; k < 3; ++k) { c[k] *= mean[k] / std::max(1e-6f, mean[3]); }
                    if (look->tinted) { APFXParticles::through(look->tint, c); }
                }
                d.r = c[0];
                d.g = c[1];
                d.bl = c[2];
                d.item = item;
                if (pictured) {
                    d.stamp = (int)(*stamps)[block].size();
                    (*stamps)[block].push_back(stamp);
                }
                out.push_back(d);
            }
        }
    });
}

// order of the dots, near first (radix sort)
void
order(const std::vector<Dot>& d, std::vector<std::uint32_t>* o)
{
    const size_t n = d.size();
    std::vector<std::uint32_t> key(n), key2(n), o2(n);
    o->resize(n);
    for (size_t i = 0; i < n; ++i) {
        std::memcpy(&key[i], &d[i].away, 4);       // positive floats sort like whole numbers
        (*o)[i] = (std::uint32_t)i;
    }
    for (int pass = 0; pass < 3; ++pass) {
        const int sh = pass * 11;
        std::vector<size_t> c(2049, 0);
        for (size_t i = 0; i < n; ++i) { ++c[( (key[i] >> sh) & 2047 ) + 1]; }
        for (int i = 0; i < 2048; ++i) { c[i + 1] += c[i]; }
        for (size_t i = 0; i < n; ++i) {
            const size_t t = c[(key[i] >> sh) & 2047]++;
            key2[t] = key[i];
            o2[t] = (*o)[i];
        }
        key.swap(key2);
        o->swap(o2);
    }
}

struct Frag { float z, a, r, g, b, mx, my; int id; float keep; std::uint32_t part; };   // keep: 0 = only adds light, covers nothing

// a pixel while the splats go through it, front to back
struct Pixel
{
    float c[4];                     // rgba so far
    float depth;
    float m[2], mw;
    int waiting;
    Frag wait[kWindow];             // nearest first
};
} // namespace

void
splatToLinear(int space, float* rgba)
{
    toLinearMul(space, rgba);
}

void
splatLight(const SplatItem& it, int threads, float* rgb)
{
    const Splats& s = *it.splats;
    parallel( (int)( (s.count + 8191) / 8192 ), threadCount(threads), 1, [&](int a, int b, int) {
        for (size_t i = (size_t)a * 8192; i < std::min(s.count, (size_t)b * 8192); ++i) {
            const Vec3 w = it.world.point( Vec3(s.pos[i * 3], s.pos[i * 3 + 1], s.pos[i * 3 + 2]) );
            const double at[3] = { w.x, w.y, w.z };
            it.light(i, at, rgb + i * 3);
        }
    });
}

void
splatDirectionTerms(int n, const double* d, double* w)
{
    const float x = (float)d[0], y = (float)d[1], z = (float)d[2];
    w[0] = -0.48860251f * y; w[1] = 0.48860251f * z; w[2] = -0.48860251f * x;
    if (n > 1) {
        const float xx = x * x, yy = y * y, zz = z * z;
        w[3] = 1.09254843f * x * y; w[4] = -1.09254843f * y * z; w[5] = 0.31539157f * (2.f * zz - xx - yy);
        w[6] = -1.09254843f * x * z; w[7] = 0.54627422f * (xx - yy);
        if (n > 2) {
            w[8] = -0.59004359f * y * (3.f * xx - yy); w[9] = 2.89061144f * x * y * z; w[10] = -0.45704580f * y * (4.f * zz - xx - yy);
            w[11] = 0.37317633f * z * (2.f * zz - 3.f * xx - 3.f * yy); w[12] = -0.45704580f * x * (4.f * zz - xx - yy);
            w[13] = 1.44530572f * z * (xx - yy); w[14] = -0.59004359f * x * (xx - 3.f * yy);
        }
    }
}

// direction part of the colour. d: unit vector from the camera to the splat, in the space of the splats
void
splatDirectionColor(const Splats& s, size_t i, int degree, const double* d, float* rgb)
{
    const int n = std::min(degree, s.degree), T = s.terms(), t = Splats::termsOf(n);
    if (t <= 0) {
        return;
    }
    double w[15];
    splatDirectionTerms(n, d, w);
    const std::int16_t* h = &s.sh[i * T * 3];
    float o[3] = { 0.f, 0.f, 0.f };
    for (int k = 0; k < t; ++k) {
        for (int c = 0; c < 3; ++c) { o[c] += (float)w[k] * (float)h[k * 3 + c]; }
    }
    for (int c = 0; c < 3; ++c) { rgb[c] += o[c] * s.shScale; }
}

void
splatsInFront(const float* nodes, const float* front, float z, float rgba[4])
{
    int i = 0;
    while ( (i < kSplatNodes) && (nodes[i] < z) ) { ++i; }
    if (i == 0) {
        std::memcpy(rgba, front, 16);

        return;
    }
    if (i == kSplatNodes) {
        std::memcpy(rgba, front + (kSplatNodes - 1) * 4, 16);

        return;
    }
    const float t = (z - nodes[i - 1]) / std::max(1e-12f, nodes[i] - nodes[i - 1]);
    for (int k = 0; k < 4; ++k) { rgba[k] = front[(i - 1) * 4 + k] + (front[i * 4 + k] - front[(i - 1) * 4 + k]) * t; }
}

void
renderSplats(const std::vector<SplatItem>& items, const SplatSettings& s, const std::vector<float>* nodes, bool wantMotion, bool wantDeep, SplatImage* out)
{
    const int W = s.width, H = s.height, threads = threadCount(s.threads);
    const size_t N = (size_t)std::max(0, W) * std::max(0, H);
    const float full = (float)s.full;
    out->rgba.assign(N * 4, 0.f);
    out->depth.assign(N, 0.f);
    out->motion.assign(wantMotion ? N * 2 : 0, 0.f);
    out->front.assign(nodes ? N * kSplatNodes * 4 : 0, 0.f);
    out->deep.assign( wantDeep ? std::max(0, H) : 0, std::vector<SolvDeep::Fragment>() );
    if (!N) {
        return;
    }
    // colours are mixed like in training, then made linear; sets with different colours: linear first
    bool mixed = false;
    int space = 2;
    for (size_t i = 0; i < items.size(); ++i) {
        mixed = mixed || (items[i].space != items[0].space);
        space = items[0].space;
    }
    if (mixed) {
        space = 2;
    }
    std::vector<Dot> dots;
    std::vector<Stamp> stamps;
    std::vector<float> keep( items.size(), 1.f );
    for (size_t i = 0; i < items.size(); ++i) {
        if (!items[i].splats || !items[i].splats->count) {
            continue;
        }
        std::vector<std::vector<Dot> > parts;
        std::vector<std::vector<Stamp> > pictures;
        makeDots(items[i], (int)i, s, wantMotion, mixed, threads, &parts, &pictures);
        keep[i] = 1.f - std::max( 0.f, std::min(1.f, items[i].splats->glow) );
        for (size_t p = 0; p < pictures.size(); ++p) {
            const int at = (int)stamps.size();
            stamps.insert( stamps.end(), pictures[p].begin(), pictures[p].end() );
            for (Dot& d : parts[p]) { if (d.stamp >= 0) { d.stamp += at; } }
        }
        size_t n = dots.size();
        for (const std::vector<Dot>& p : parts) { n += p.size(); }
        dots.reserve(n);
        for (const std::vector<Dot>& p : parts) { dots.insert( dots.end(), p.begin(), p.end() ); }
    }
    if ( dots.empty() ) {
        return;
    }
    std::vector<std::uint32_t> ord;
    order(dots, &ord);
    // tiles: which dots touch them, near first
    const int tw = (W + kTile - 1) / kTile, th = (H + kTile - 1) / kTile;
    std::vector<std::uint32_t> first( (size_t)tw * th + 1, 0 );
    const auto box = [&](const Dot& d, int* b) {
        // pixel centres are at .5
        b[0] = std::max( 0, (int)std::floor(d.x - d.rx - 0.5f) + 1 ) / kTile;
        b[1] = std::max( 0, (int)std::floor(d.y - d.ry - 0.5f) + 1 ) / kTile;
        b[2] = std::min( W - 1, (int)std::floor(d.x + d.rx - 0.5f) );
        b[3] = std::min( H - 1, (int)std::floor(d.y + d.ry - 0.5f) );
        b[2] = b[2] < 0 ? -1 : b[2] / kTile;
        b[3] = b[3] < 0 ? -1 : b[3] / kTile;
    };
    for (const Dot& d : dots) {
        int b[4];
        box(d, b);
        for (int y = b[1]; y <= b[3]; ++y) { for (int x = b[0]; x <= b[2]; ++x) { ++first[(size_t)y * tw + x + 1]; } }
    }
    for (size_t i = 0; i + 1 < first.size(); ++i) { first[i + 1] += first[i]; }
    std::vector<std::uint32_t> fill( first.begin(), first.end() - 1 ), list(first.back());
    for (std::uint32_t o : ord) {
        int b[4];
        box(dots[o], b);
        for (int y = b[1]; y <= b[3]; ++y) { for (int x = b[0]; x <= b[2]; ++x) { list[fill[(size_t)y * tw + x]++] = o; } }
    }
    // deep samples of a row come from several tiles: the tiles of a row of tiles stay with one thread
    parallel(th, threads, 1, [&](int ta, int tb, int) {
        std::vector<Pixel> px(kTile * kTile);
        std::vector<std::vector<SplatHit> > hits(s.hits ? kTile * kTile : 0);
        std::vector<std::vector<Frag> > deep(wantDeep ? kTile * kTile : 0);
        std::vector<std::vector<SolvDeep::Fragment> > rows(wantDeep ? kTile : 0);
        for (int ty = ta; ty < tb; ++ty) {
            for (std::vector<SolvDeep::Fragment>& r : rows) { r.clear(); }
            for (int tx = 0; tx < tw; ++tx) {
                const size_t t = (size_t)ty * tw + tx;
                if (first[t] == first[t + 1]) {
                    continue;
                }
                const int x0 = tx * kTile, y0 = ty * kTile, x1 = std::min(W, x0 + kTile), y1 = std::min(H, y0 + kTile);
                for (Pixel& p : px) {
                    p.c[0] = p.c[1] = p.c[2] = p.c[3] = 0.f;
                    p.depth = 0.f;
                    p.m[0] = p.m[1] = p.mw = 0.f;
                    p.waiting = 0;
                }
                for (std::vector<Frag>& d : deep) { d.clear(); }
                for (std::vector<SplatHit>& h : hits) { h.clear(); }
                int open = (x1 - x0) * (y1 - y0);
                const auto put = [&](Pixel& p, const Frag& f, int x, int y) {
                    if (nodes) {
                        // the picture in front of every node, whatever order the splats come in
                        const size_t q = ( (size_t)y * W + x ) * kSplatNodes;
                        const float* nz = &(*nodes)[q];
                        for (int i = kSplatNodes - 1; (i >= 0) && (nz[i] > f.z); --i) {
                            float* c = &out->front[(q + i) * 4];
                            const float k = f.a * (1.f - c[3]);
                            c[0] += f.r * k; c[1] += f.g * k; c[2] += f.b * k; c[3] += k * f.keep;
                        }
                    }
                    const float k = f.a * (1.f - p.c[3]), was = p.c[3];
                    p.c[0] += f.r * k;
                    p.c[1] += f.g * k;
                    p.c[2] += f.b * k;
                    const float shut = k * f.keep;
                    p.c[3] += shut;
                    // middle of what is seen: found again when more comes
                    if ( (was < 0.5f) && (p.c[3] >= 0.5f) ) {
                        p.depth = f.z;
                    } else if ( (was < 0.5f) && (shut > 0.f) ) {
                        p.depth = p.depth == 0.f ? f.z : p.depth + (f.z - p.depth) * shut / p.c[3];
                    }
                    if (wantMotion) {
                        p.m[0] += f.mx * k; p.m[1] += f.my * k;
                        p.mw += k;
                    }
                    if (wantDeep) {
                        Frag q = f;
                        q.a = k;
                        deep[(y - y0) * kTile + x - x0].push_back(q);
                    }
                    if ( s.hits && (k > 0.002f) ) {
                        const Splats& S = *items[f.id].splats;
                        if (S.looks.size() == S.count) { hits[(y - y0) * kTile + x - x0].push_back( SplatHit{ &S.looks[f.part].info, f.z, k } ); }
                    }
                    if ( (was < full) && (p.c[3] >= full) ) {
                        --open;
                    }
                };
                for (std::uint32_t l = first[t]; (l < first[t + 1]) && (open > 0); ++l) {
                    const Dot& d = dots[list[l]];
                    const Stamp* const stamp = d.stamp >= 0 ? &stamps[d.stamp] : nullptr;
                    const float kept = keep[d.item];
                    const int xa = std::max( x0, (int)std::floor(d.x - d.rx - 0.5f) + 1 ), xb = std::min( x1 - 1, (int)std::floor(d.x + d.rx - 0.5f) );
                    const int ya = std::max( y0, (int)std::floor(d.y - d.ry - 0.5f) + 1 ), yb = std::min( y1 - 1, (int)std::floor(d.y + d.ry - 0.5f) );
                    for (int y = ya; y <= yb; ++y) {
                        const float dy = y + 0.5f - d.y;
                        float e[kTile];
                        const float cc = d.c * dy * dy, bb = 2.f * d.b * dy;
                        const int n = xb - xa + 1;
                        for (int i = 0; i < n; ++i) {
                            const float dx = xa + i + 0.5f - d.x;
                            e[i] = d.a * dx * dx + bb * dx + cc;
                        }
                        for (int i = 0; i < n; ++i) {
                            if ( (e[i] >= d.cut) && !stamp ) {
                                continue;
                            }
                            const int x = xa + i;
                            Pixel& p = px[(y - y0) * kTile + x - x0];
                            if (p.c[3] >= full) {
                                continue;
                            }
                            Frag f;
                            f.keep = kept;
                            f.r = d.r; f.g = d.g; f.b = d.bl;
                            if (stamp) {
                                const float dx = x + 0.5f - d.x, n1 = 1.f / stamp->steps;
                                float sum[4] = { 0.f, 0.f, 0.f, 0.f }, v[4];
                                for (int q = 0; q < stamp->steps; ++q) {
                                    const float w = (q + 0.5f) * n1 - 0.5f, X = dx - w * stamp->wx, Y = dy - w * stamp->wy;
                                    if ( stamp->sprite->get(stamp->level, stamp->variant, X * stamp->m[0] + Y * stamp->m[1] + stamp->px, X * stamp->m[2] + Y * stamp->m[3] + stamp->py, v) ) {
                                        for (int c = 0; c < 4; ++c) { sum[c] += v[c]; }
                                    }
                                }
                                f.a = std::min(1.f, d.alpha * sum[3] * n1);
                                if (f.a < 0.0005f) {
                                    continue;
                                }
                                const float ia = 1.f / sum[3];
                                f.r *= sum[0] * ia; f.g *= sum[1] * ia; f.b *= sum[2] * ia;
                                if (stamp->tint) {
                                    float c[3] = { f.r, f.g, f.b };
                                    APFXParticles::through(stamp->tint, c);
                                    f.r = c[0]; f.g = c[1]; f.b = c[2];
                                }
                            } else {
                                // exp(-e / 2)
                                float g = 1.f - e[i] * (0.5f / 64.f);
                                g *= g; g *= g; g *= g; g *= g; g *= g; g *= g;
                                g *= 1.f - e[i] * e[i] * (-0.125f / 64.f);
                                f.a = std::min(1.f, d.alpha * g);
                            }
                            f.mx = d.mx; f.my = d.my;
                            f.id = d.item;
                            f.part = d.part;
                            f.z = std::max( 1e-6f, d.z + d.zx * (x + 0.5f - d.x) + d.zy * dy );
                            if (!s.sortPixels) {
                                put(p, f, x, y);
                                continue;
                            }
                            if (p.waiting == kWindow) {
                                if (f.z <= p.wait[0].z) {
                                    put(p, f, x, y);
                                    continue;
                                }
                                put(p, p.wait[0], x, y);
                                std::memmove( p.wait, p.wait + 1, sizeof(Frag) * (kWindow - 1) );
                                --p.waiting;
                            }
                            int at = p.waiting++;
                            for (; (at > 0) && (p.wait[at - 1].z > f.z); --at) { p.wait[at] = p.wait[at - 1]; }
                            p.wait[at] = f;
                        }
                    }
                }
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        Pixel& p = px[(y - y0) * kTile + x - x0];
                        for (int i = 0; (i < p.waiting) && (p.c[3] < full); ++i) { put(p, p.wait[i], x, y); }
                        const size_t k = (size_t)y * W + x;
                        if (nodes) {
                            // nearly closed is closed
                            for (int i = 0; i < kSplatNodes; ++i) {
                                float* f = &out->front[(k * kSplatNodes + i) * 4];
                                toLinearMul(space, f);
                                if (f[3] >= full) { const float g = 1.f / f[3]; for (int c = 0; c < 4; ++c) { f[c] *= g; } }
                            }
                        }
                        float* o = &out->rgba[k * 4];
                        std::memcpy(o, p.c, 16);
                        toLinearMul(space, o);
                        if (o[3] >= full) { const float g = 1.f / o[3]; for (int c = 0; c < 4; ++c) { o[c] *= g; } }
                        out->depth[k] = p.depth;
                        if (s.hits) {
                            const std::vector<SplatHit>& h = hits[(y - y0) * kTile + x - x0];
                            if ( !h.empty() ) { s.hits( x, y, h.data(), (int)h.size() ); }
                        }
                        if ( wantMotion && (p.mw > 0.f) ) {
                            out->motion[k * 2] = p.m[0] / p.mw;
                            out->motion[k * 2 + 1] = p.m[1] / p.mw;
                        }
                        if (wantDeep) {
                            // splats that follow each other closely become one sample; the flat picture stays the same
                            const std::vector<Frag>& q = deep[(y - y0) * kTile + x - x0];
                            std::vector<SolvDeep::Fragment>& row = rows[y - y0];
                            const size_t from = row.size();
                            float sum[3] = { 0.f, 0.f, 0.f };
                            double az = 0.;
                            SolvDeep::Fragment w;
                            w.x = x;
                            w.c[0] = w.c[1] = w.c[2] = w.c[3] = 0.f;
                            w.id = 0;
                            w.z = 0.f;
                            float z0 = 0.f;
                            float any = 0.f;    // of the light too: what only adds light has no alpha
                            const auto flush = [&]() {
                                if (any > 0.f) {
                                    w.z = (float)(az / any);
                                    for (int c = 0; c < 3; ++c) { sum[c] += w.c[c]; }
                                    row.push_back(w);
                                }
                                w.c[0] = w.c[1] = w.c[2] = w.c[3] = 0.f;
                                az = 0.;
                                any = 0.f;
                            };
                            for (const Frag& f : q) {
                                const int id = items[f.id].id;
                                if ( (any > 0.f) && ( (id != w.id) || (any > 0.04f) || (f.z > z0 * 1.03f) ) ) { flush(); }
                                if (any == 0.f) { z0 = f.z; w.id = id; }
                                float v[3] = { f.r, f.g, f.b };
                                toLinear(space, v);
                                for (int c = 0; c < 3; ++c) { w.c[c] += v[c] * f.a; }
                                w.c[3] += f.a * f.keep;
                                any += f.a;
                                az += (double)f.z * f.a;
                            }
                            flush();
                            for (size_t i = from; i < row.size(); ++i) {
                                for (int c = 0; c < 3; ++c) { row[i].c[c] *= sum[c] > 1e-9f ? o[c] / sum[c] : 1.f; }
                                row[i].c[3] *= p.c[3] > 0.f ? o[3] / p.c[3] : 1.f;
                            }
                        }
                    }
                }
            }
            for (int y = 0; wantDeep && (y < kTile) && (ty * kTile + y < H); ++y) { out->deep[ty * kTile + y].swap(rows[y]); }
        }
    });
}
} // namespace Solv3D
