/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvParticles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

namespace Solv3D {
namespace P = APFXParticles;
namespace {

void
parallel(size_t n, int threads, const std::function<void(size_t, size_t)>& f)
{
    threads = threads > 0 ? threads : (int)std::max( 1u, std::thread::hardware_concurrency() );
    const size_t parts = std::min( (size_t)threads, n / 1000 + 1 );
    if (parts < 2) {
        f(0, n);

        return;
    }
    std::vector<std::thread> pool;
    for (size_t i = 0; i < parts; ++i) { pool.emplace_back(f, n * i / parts, n * (i + 1) / parts); }
    for (std::thread& t : pool) { t.join(); }
}

// the forces at every half frame that is needed
struct ForceTrack
    : public P::Pushes
{
    long long first = 0;
    std::vector<ForceFields> at;

    void make(const ParticleSettings& s, double from, double to)
    {
        if (!s.forces) {
            return;
        }
        first = (long long)std::floor(from * 2.) - 1;
        const long long n = std::min( 200000LL, (long long)std::floor(to * 2.) - first + 3 );
        bool any = false;
        for (long long i = 0; i < n; ++i) {
            at.push_back( s.forces( (first + i) * 0.5 ) );
            any = any || ( at.back() && !at.back()->empty() );
        }
        if (!any) { at.clear(); }
    }
    bool on() const { return !at.empty(); }

    void push(const double* p, const double* v, double time, double h, double* dv) const override
    {
        const long long i = std::max( 0LL, std::min( (long long)at.size() - 1, (long long)std::floor(time * 2.) - first ) );
        if (at[i]) { for (const ForceField& f : *at[i]) { f.push(p, v, time, h, dv); } }
    }
};

Vec3
apply(const Mat4& m, const double* p)
{
    return m.point( Vec3(p[0], p[1], p[2]) );
}
} // namespace

void
ForceField::setPlace(const Mat4& m)
{
    _in = m.inverse();
    const Vec3 c = m.point( Vec3() ), a = normalize( m.vector( Vec3(0, 1, 0) ) ), w = normalize( m.vector(direction) );
    const Vec3 x = m.vector( Vec3(1, 0, 0) ), y = m.vector( Vec3(0, 1, 0) ), z = m.vector( Vec3(0, 0, 1) );
    _centre[0] = c.x; _centre[1] = c.y; _centre[2] = c.z;
    _axis[0] = a.x; _axis[1] = a.y; _axis[2] = a.z;
    _wind[0] = w.x; _wind[1] = w.y; _wind[2] = w.z;
    _radius = std::max( 1e-6, 0.5 * std::cbrt( std::sqrt( dot(x, x) * dot(y, y) * dot(z, z) ) ) );
}

double
ForceField::weight(const double* p) const
{
    if (area == eEverywhere) {
        return amount;
    }
    const Vec3 l = _in.point( Vec3(p[0], p[1], p[2]) );
    const double r = 2. * std::sqrt( dot(l, l) );
    if (area == ePoint) {
        return amount / (1. + r * r);
    }
    const double in = 1. - ( area == eSphere ? r : 2. * std::max( std::fabs(l.x), std::max( std::fabs(l.y), std::fabs(l.z) ) ) );

    return in <= 0. ? 0. : softness > 1e-6 ? amount * P::ease(in / softness) : amount;
}

void
ForceField::push(const double* p, const double* v, double time, double h, double* dv) const
{
    const double w = weight(p);
    if (w == 0.) {
        return;
    }
    const double take = 1. - std::exp( -std::max(0., response) * std::fabs(w) * h );
    switch (kind) {
    case eAttract: {
        const double d[3] = { _centre[0] - p[0], _centre[1] - p[1], _centre[2] - p[2] };
        // soft in the middle, or they would be thrown out of it
        const double l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] + 0.01 * _radius * _radius);
        for (int i = 0; i < 3; ++i) { dv[i] += d[i] / l * strength * w * h; }
        break;
    }
    case eVortex: {
        double d[3] = { p[0] - _centre[0], p[1] - _centre[1], p[2] - _centre[2] };
        const double up = d[0] * _axis[0] + d[1] * _axis[1] + d[2] * _axis[2];
        for (int i = 0; i < 3; ++i) { d[i] -= _axis[i] * up; }
        const double l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), q = 1. / std::max(1e-9, l);
        const double n[3] = { d[0] * q, d[1] * q, d[2] * q };
        const double t[3] = { _axis[1] * n[2] - _axis[2] * n[1], _axis[2] * n[0] - _axis[0] * n[2], _axis[0] * n[1] - _axis[1] * n[0] };
        const double middle = l / (l + 0.1 * _radius);      // still in the middle
        const double vt = v[0] * t[0] + v[1] * t[1] + v[2] * t[2], vn = v[0] * n[0] + v[1] * n[1] + v[2] * n[2], va = v[0] * _axis[0] + v[1] * _axis[1] + v[2] * _axis[2];
        const double ct = (strength * middle - vt) * take, ca = lift != 0. ? (lift - va) * take : 0.;
        // held on its circle
        const double cn = (-pull * middle - vn) * take - vt * vt / (l + 0.02 * _radius) * std::min( 1., std::fabs(w) ) * h;
        for (int i = 0; i < 3; ++i) { dv[i] += t[i] * ct + n[i] * cn + _axis[i] * ca; }
        break;
    }
    case eWind:
        for (int i = 0; i < 3; ++i) { dv[i] += ( _wind[i] * strength * (w < 0. ? -1. : 1.) - v[i] ) * take; }
        break;
    case eTurbulence: {
        const double m = 1. / std::max(1e-6, swirlSize), q[3] = { p[0] * m + 31.7, p[1] * m, p[2] * m };
        double o[3];
        P::swirl(q, time * swirlSpeed, o);
        for (int i = 0; i < 3; ++i) { dv[i] += o[i] * strength * w * h; }
        break;
    }
    default: {
        const double k = 1. - std::exp( -std::max(0., strength * w) * h );
        for (int i = 0; i < 3; ++i) { dv[i] -= v[i] * k; }
    }
    }
}

std::shared_ptr<const ParticleSurface>
ParticleSurface::make(const Scene& scene, bool all)
{
    std::shared_ptr<ParticleSurface> r = std::make_shared<ParticleSurface>();
    double sum = 0.;
    for (const auto& kv : scene.prims()) {
        const Prim& p = kv.second;
        if ( (p.type != PrimType::Mesh) || !p.mesh || p.mesh->splats || !p.visible || p.region || p.mesh->faceVertexCounts.empty() ) {
            continue;
        }
        std::vector<std::array<int, 3> > t, f;
        p.mesh->triangulate(&t, &f);
        const Mat4 w = scene.worldMatrix(kv.first);
        std::vector<Vec3> q( p.mesh->points.size() );
        for (size_t i = 0; i < q.size(); ++i) { q[i] = w.point(p.mesh->points[i]); }
        for (const std::array<int, 3>& c : t) {
            Bvh::Triangle o;
            bool ok = true;
            for (int k = 0; k < 3; ++k) {
                ok = ok && (c[k] >= 0) && ( c[k] < (int)q.size() );
                if (ok) { o.v[k][0] = (float)q[c[k]].x; o.v[k][1] = (float)q[c[k]].y; o.v[k][2] = (float)q[c[k]].z; }
            }
            if (!ok) {
                continue;
            }
            const Vec3 n = cross(q[c[1]] - q[c[0]], q[c[2]] - q[c[0]]);
            const double a = 0.5 * std::sqrt( dot(n, n) );
            if ( !std::isfinite(a) || (!all && !(a > 0.)) ) {
                continue;
            }
            sum += a;
            r->tris.push_back(o);
            r->area.push_back(sum);
        }
    }
    if ( r->tris.empty() ) {
        return std::shared_ptr<const ParticleSurface>();
    }
    return r;
}

MovingSurface::MovingSurface(const ParticleSurfacePtr& a, const ParticleSurfacePtr& b)
    : _a(a)
    , _b(b && (b->tris.size() == a->tris.size()) ? b : a)
{
    const int n = (int)_a->tris.size();
    std::vector<float> box( (size_t)n * 6 );
    _order.resize(n);
    for (int i = 0; i < n; ++i) {
        _order[i] = i;
        for (int k = 0; k < 3; ++k) {
            float lo = _a->tris[i].v[0][k], hi = lo;
            for (int e = 0; e < 3; ++e) {
                lo = std::min( lo, std::min(_a->tris[i].v[e][k], _b->tris[i].v[e][k]) );
                hi = std::max( hi, std::max(_a->tris[i].v[e][k], _b->tris[i].v[e][k]) );
            }
            box[(size_t)i * 6 + k] = lo;
            box[(size_t)i * 6 + 3 + k] = hi;
        }
    }
    _nodes.reserve( (size_t)n + 1 );
    _nodes.push_back( Node() );
    std::vector<std::array<int, 3> > todo(1, std::array<int, 3>{ { 0, 0, n } });
    while ( !todo.empty() ) {
        const std::array<int, 3> t = todo.back();
        todo.pop_back();
        Node node;
        float cl[3], ch[3];
        for (int k = 0; k < 3; ++k) { node.lo[k] = cl[k] = 1e30f; node.hi[k] = ch[k] = -1e30f; }
        for (int i = t[1]; i < t[2]; ++i) {
            const float* b = &box[(size_t)_order[i] * 6];
            for (int k = 0; k < 3; ++k) {
                node.lo[k] = std::min(node.lo[k], b[k]);
                node.hi[k] = std::max(node.hi[k], b[k + 3]);
                cl[k] = std::min(cl[k], b[k] + b[k + 3]);
                ch[k] = std::max(ch[k], b[k] + b[k + 3]);
            }
        }
        // room for the rounding
        for (int k = 0; k < 3; ++k) { const float e = 1e-5f * (1.f + std::fabs(node.lo[k]) + std::fabs(node.hi[k])); node.lo[k] -= e; node.hi[k] += e; }
        if (t[2] - t[1] <= 4) {
            node.first = t[1];
            node.count = t[2] - t[1];
        } else {
            const int k = ch[0] - cl[0] >= std::max(ch[1] - cl[1], ch[2] - cl[2]) ? 0 : ch[1] - cl[1] >= ch[2] - cl[2] ? 1 : 2, m = (t[1] + t[2]) / 2;
            std::nth_element(_order.begin() + t[1], _order.begin() + m, _order.begin() + t[2], [&](int x, int y) { return box[(size_t)x * 6 + k] + box[(size_t)x * 6 + 3 + k] < box[(size_t)y * 6 + k] + box[(size_t)y * 6 + 3 + k]; });
            node.first = (int)_nodes.size();
            node.count = 0;
            _nodes.push_back( Node() );
            _nodes.push_back( Node() );
            todo.push_back( std::array<int, 3>{ { node.first, t[1], m } } );
            todo.push_back( std::array<int, 3>{ { node.first + 1, m, t[2] } } );
        }
        _nodes[t[0]] = node;
    }
}

void
MovingSurface::corners(int tri, double s, double (*v)[3]) const
{
    const Bvh::Triangle& a = _a->tris[tri];
    const Bvh::Triangle& b = _b->tris[tri];
    for (int e = 0; e < 3; ++e) { for (int k = 0; k < 3; ++k) { v[e][k] = a.v[e][k] + ( (double)b.v[e][k] - a.v[e][k] ) * s; } }
}

namespace {
inline double
normalOf(const double (*v)[3], double* n)
{
    const double p[3] = { v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2] }, q[3] = { v[2][0] - v[0][0], v[2][1] - v[0][1], v[2][2] - v[0][2] };
    n[0] = p[1] * q[2] - p[2] * q[1]; n[1] = p[2] * q[0] - p[0] * q[2]; n[2] = p[0] * q[1] - p[1] * q[0];
    const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l > 0.) { for (int k = 0; k < 3; ++k) { n[k] /= l; } }

    return l;
}
}

void
MovingSurface::spot(int tri, double u, double v, double s, double* p, double* n) const
{
    double c[3][3];
    corners(tri, s, c);
    normalOf(c, n);
    for (int k = 0; k < 3; ++k) { p[k] = c[0][k] + (c[1][k] - c[0][k]) * u + (c[2][k] - c[0][k]) * v; }
}

bool
MovingSurface::meets(const double* a, const double* b, double s0, double s1, P::Contact* c) const
{
    double best = 2.;
    const double d[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    double inv[3];
    for (int k = 0; k < 3; ++k) { inv[k] = std::fabs(d[k]) > 1e-12 ? 1. / d[k] : 1e30; }
    int stack[64], top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = _nodes[stack[--top]];
        // the way against the box
        double t0 = 0., t1 = std::min(1., best);
        for (int k = 0; (k < 3) && (t0 <= t1); ++k) {
            if (inv[k] == 1e30) {
                if ( (a[k] < node.lo[k]) || (a[k] > node.hi[k]) ) { t1 = -1.; }
                continue;
            }
            double x = (node.lo[k] - a[k]) * inv[k], y = (node.hi[k] - a[k]) * inv[k];
            if (x > y) { std::swap(x, y); }
            t0 = std::max(t0, x);
            t1 = std::min(t1, y);
        }
        if (t0 > t1) {
            continue;
        }
        if (node.count == 0) {
            if (top < 62) { stack[top++] = node.first; stack[top++] = node.first + 1; }
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i) {
            const int tri = _order[i];
            double v0[3][3], v1[3][3], n0[3], n1[3];
            corners(tri, s0, v0);
            if ( !(normalOf(v0, n0) > 0.) ) {
                continue;
            }
            const double h0 = (a[0] - v0[0][0]) * n0[0] + (a[1] - v0[0][1]) * n0[1] + (a[2] - v0[0][2]) * n0[2];
            const bool still = !moves();
            if (still) {
                std::memcpy( v1, v0, sizeof(v0) );
                std::memcpy( n1, n0, sizeof(n0) );
            } else {
                corners(tri, s1, v1);
                if ( !(normalOf(v1, n1) > 0.) ) {
                    continue;
                }
            }
            const double h1 = (b[0] - v1[0][0]) * n1[0] + (b[1] - v1[0][1]) * n1[1] + (b[2] - v1[0][2]) * n1[2];
            // from one side to the other while both move
            if ( (h0 == 0.) || ( (h0 > 0.) == (h1 > 0.) ) ) {
                continue;
            }
            double f = h0 / (h0 - h1);
            if ( still && (f >= best) ) {
                continue;
            }
            double m[3][3], n[3], area = 0.;
            // one that turns on its way is not where a straight line says: closer, step by step
            double lo = 0., hi = 1., hl = h0, hh = h1;
            for (int i = 0; i < 12; ++i) {
                for (int e = 0; e < 3; ++e) { for (int k = 0; k < 3; ++k) { m[e][k] = v0[e][k] + (v1[e][k] - v0[e][k]) * f; } }
                area = normalOf(m, n);
                if ( still || !(area > 0.) ) {
                    break;
                }
                const double h = (a[0] + d[0] * f - m[0][0]) * n[0] + (a[1] + d[1] * f - m[0][1]) * n[1] + (a[2] + d[2] * f - m[0][2]) * n[2];
                if ( (std::fabs(h) < 1e-6) || (i == 11) ) {
                    break;
                }
                if ( (h > 0.) == (h0 > 0.) ) { lo = f; hl = h; hh *= 0.5; } else { hi = f; hh = h; hl *= 0.5; }
                f = (lo * hh - hi * hl) / (hh - hl);
                if ( !(f > lo) || !(f < hi) ) { f = 0.5 * (lo + hi); }
            }
            if (f >= best) {
                continue;
            }
            if ( !(area > 0.) ) {
                continue;
            }
            const double p[3] = { a[0] + d[0] * f, a[1] + d[1] * f, a[2] + d[2] * f };
            double w[3];
            for (int e = 0; e < 3; ++e) {
                const double* q = m[(e + 1) % 3];
                const double* o = m[(e + 2) % 3];
                const double x[3] = { o[0] - q[0], o[1] - q[1], o[2] - q[2] }, y[3] = { p[0] - q[0], p[1] - q[1], p[2] - q[2] };
                w[e] = ( (x[1] * y[2] - x[2] * y[1]) * n[0] + (x[2] * y[0] - x[0] * y[2]) * n[1] + (x[0] * y[1] - x[1] * y[0]) * n[2] ) / area;
            }
            // nothing slips through between two of them
            if ( (w[0] < -1e-6) || (w[1] < -1e-6) || (w[2] < -1e-6) ) {
                continue;
            }
            best = f;
            c->part = f;
            c->piece = tri;
            c->spot[0] = w[1];
            c->spot[1] = w[2];
            c->side = h0 > 0. ? 1. : -1.;
            for (int k = 0; k < 3; ++k) {
                c->at[k] = p[k];
                c->n[k] = n[k] * c->side;
                c->vel[k] = still || (s1 <= s0) ? 0. : ( w[0] * (v1[0][k] - v0[0][k]) + w[1] * (v1[1][k] - v0[1][k]) + w[2] * (v1[2][k] - v0[2][k]) ) / (s1 - s0);
            }
        }
    }

    return best <= 1.;
}

bool
MovingSurface::inside(const double* p, double s) const
{
    if ( !moves() || _nodes.empty() ) {
        return false;
    }
    // how often a line from here to far away goes through them
    static const double d[3] = { 0.5377, 0.7291, 0.4236 };
    int n = 0, stack[64], top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = _nodes[stack[--top]];
        double t0 = 0., t1 = 1e30;
        for (int k = 0; k < 3; ++k) { t0 = std::max(t0, (node.lo[k] - p[k]) / d[k]); t1 = std::min(t1, (node.hi[k] - p[k]) / d[k]); }
        if (t0 > t1) {
            continue;
        }
        if (node.count == 0) {
            if (top < 62) { stack[top++] = node.first; stack[top++] = node.first + 1; }
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i) {
            const int tri = _order[i];
            if (std::memcmp( _a->tris[tri].v, _b->tris[tri].v, sizeof(_a->tris[tri].v) ) == 0) {
                continue;
            }
            double v[3][3];
            corners(tri, s, v);
            // seen along the line: is the point in the triangle?
            double w[3], c[3];
            for (int e = 0; e < 3; ++e) {
                const double* q = v[(e + 1) % 3];
                const double* o = v[(e + 2) % 3];
                const double x[3] = { q[0] - p[0], q[1] - p[1], q[2] - p[2] }, y[3] = { o[0] - p[0], o[1] - p[1], o[2] - p[2] };
                c[0] = x[1] * y[2] - x[2] * y[1]; c[1] = x[2] * y[0] - x[0] * y[2]; c[2] = x[0] * y[1] - x[1] * y[0];
                w[e] = c[0] * d[0] + c[1] * d[1] + c[2] * d[2];
            }
            if ( !( (w[0] >= 0. && w[1] >= 0. && w[2] >= 0.) || (w[0] < 0. && w[1] < 0. && w[2] < 0.) ) || (w[0] + w[1] + w[2] == 0.) ) {
                continue;
            }
            const double m = 1. / (w[0] + w[1] + w[2]);
            double far_ = 0.;
            for (int k = 0; k < 3; ++k) { far_ += ( (v[0][k] * w[0] + v[1][k] * w[1] + v[2][k] * w[2]) * m - p[k] ) * d[k]; }
            n += far_ > 0.;
        }
    }

    return n & 1;
}

bool
ParticleWalls::inside(const double* p, double t) const
{
    if ( parts.empty() ) {
        return false;
    }
    const int i = partAt(t);

    return parts[i] && parts[i]->inside( p, std::max( 0., std::min(1., (t - first) / step - i) ) );
}

int
ParticleWalls::partAt(double t) const
{
    return std::max( 0, std::min( (int)parts.size() - 1, (int)std::floor( (t - first) / step ) ) );
}

bool
ParticleWalls::meets(const double* a, const double* b, double t0, double t1, P::Contact* c) const
{
    bool found = false;
    double best = 2.;
    if ( ground && (a[1] >= height) && (b[1] < height) ) {
        best = (a[1] - height) / (a[1] - b[1]);
        found = true;
        c->part = best;
        c->piece = -1;
        c->side = 1.;
        for (int k = 0; k < 3; ++k) { c->at[k] = a[k] + (b[k] - a[k]) * best; c->n[k] = k == 1 ? 1. : 0.; c->vel[k] = 0.; }
    }
    if ( parts.empty() ) {
        return found;
    }
    // every part of the walls has its own time
    const int i0 = partAt(t0), i1 = partAt( std::max(t0, t1 - 1e-9) );
    for (int i = i0; i <= i1; ++i) {
        const double from = i == i0 ? t0 : first + i * step, to = i == i1 ? t1 : first + (i + 1) * step, dt = t1 - t0;
        const double u0 = dt > 0. ? (from - t0) / dt : 0., u1 = dt > 0. ? (to - t0) / dt : 1.;
        if (u0 > best) {
            break;
        }
        double p[3], q[3];
        for (int k = 0; k < 3; ++k) { p[k] = a[k] + (b[k] - a[k]) * u0; q[k] = a[k] + (b[k] - a[k]) * u1; }
        if (!parts[i]) {
            continue;
        }
        P::Contact d;
        if ( parts[i]->meets( p, q, (from - first) / step - i, (to - first) / step - i, &d ) ) {
            const double u = u0 + (u1 - u0) * d.part;
            if (u < best) {
                d.part = u;
                for (int k = 0; k < 3; ++k) { d.vel[k] /= step; }
                *c = d;

                return true;
            }
        }
    }

    return found;
}

bool
ParticleWalls::follow(const P::Contact& c, double from, double t, double* p, double* lost) const
{
    (void)lost;
    for (int k = 0; k < 3; ++k) { p[k] = c.at[k]; }
    if ( (c.piece < 0) || parts.empty() ) {
        return true;
    }
    // it stays on its triangle, as long as that is the same one
    const int i0 = partAt(from);
    int i = partAt(t);
    for (int k = i0; k <= i; ++k) {
        if ( !parts[k] || !parts[i0] || ( parts[k]->count() != parts[i0]->count() ) ) {
            i = std::max(i0, k - 1);
            t = std::min(t, first + (i + 1) * step);
            break;
        }
    }
    if (!parts[i]) {
        return true;
    }
    double n[3];
    parts[i]->spot(c.piece, c.spot[0], c.spot[1], std::max( 0., std::min(1., (t - first) / step - i) ), p, n);
    const double lift = ( 1e-3 + 1e-4 * ( std::fabs(p[0]) + std::fabs(p[1]) + std::fabs(p[2]) ) ) * c.side;
    for (int k = 0; k < 3; ++k) { p[k] += n[k] * lift; }

    return true;
}

SplatsPtr
makeParticles(const ParticleSettings& s, double time)
{
    std::shared_ptr<Splats> o = std::make_shared<Splats>();
    ForceTrack forces;
    forces.make( s, time - s.emission.life * std::max(s.emission.lifeRandom.lo, s.emission.lifeRandom.hi) - s.splash.longest() - 1., time );
    P::Flight flight;
    flight.air = &s.air;
    flight.ramps = &s.ramps;
    flight.pushes = forces.on() ? &forces : nullptr;
    flight.walls = s.walls.get();
    flight.how = s.hit;
    flight.bounce = s.bounce;
    flight.friction = s.friction;
    // what is made, in parts that keep their order
    struct Made { double p[3], v[3]; P::Seen look; P::Info info; };
    std::map<size_t, std::vector<Made> > parts;
    std::mutex partsMutex;
    const auto each = [&](size_t n, const std::function<void(size_t, std::vector<Made>&)>& f) {
        parallel(n, s.threads, [&](size_t from, size_t to) {
            std::vector<Made> r;
            for (size_t i = from; i < to; ++i) { f(i, r); }
            std::lock_guard<std::mutex> l(partsMutex);
            parts[from].swap(r);
        });
    };
    const auto keep = [](std::vector<Made>& r, const double* p, const double* v, const P::Seen& l, const P::Info& info) {
        if (l.alpha <= 0.) {
            return;
        }
        Made m;
        std::copy(p, p + 3, m.p);
        std::copy(v, v + 3, m.v);
        m.look = l;
        m.info = info;
        r.push_back(m);
    };
    // the drops where a particle has hit something. l: how it looked then
    const auto drops = [&](std::vector<Made>& r, const P::Body& b, const P::Seen& l, long long key, const std::function<double(const double*)>& fade) {
        std::vector<P::Drop> d;
        P::splash(s.splash, b, s.walls.get(), time, s.emission.seed, key, false, &d);
        for (const P::Drop& q : d) {
            P::Seen k = l;
            k.size *= q.size;
            k.alpha *= q.alpha * fade(q.p);
            P::Info info;
            info.id = P::particleId(s.emission.seed, s.node + 1, key, q.number);
            info.life = (float)(q.age / q.life);
            info.age = (float)q.age;
            keep(r, q.p, q.v, k, info);
        }
    };
    std::vector<std::pair<int, int> > shown;
    const auto store = [&](size_t i, const double* p, const double* v, const P::Seen& l, const P::Info& known) {
        const float sd = (float)(l.size * 0.5);
        float* r = &o->rot[i * 4];
        r[0] = 1.f; r[1] = r[2] = r[3] = 0.f;
        for (int k = 0; k < 3; ++k) {
            o->pos[i * 3 + k] = (float)p[k];
            o->vel[i * 3 + k] = (float)v[k];
            o->scale[i * 3 + k] = sd;
            o->color[i * 3 + k] = (float)l.rgb[k];
        }
        o->alpha[i] = (float)std::max( 0., std::min(1., l.alpha) );
        const double speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        P::PartLook& k = o->looks[i];
        k.roll = (float)std::fmod(l.roll, P::kPi2);
        k.variant = l.sprite < 0 ? (unsigned char)l.variant : 0;
        k.sx = (float)l.width;
        k.sy = (float)l.height;
        k.tinted = l.tinted;
        if (l.tinted) { std::copy(l.tint, l.tint + 9, k.tint); }
        // the image: first its number and frame, made a place in the list at the end
        k.picture = -1;
        shown[i] = std::make_pair(l.sprite, l.frame);
        k.info = known;
        k.info.speed = (float)speed;
        k.info.size = (float)l.size;
        const double turn = l.roll * 360. / P::kPi2;
        k.info.rotation = (float)( turn - std::floor(turn / 360.) * 360. );
        k.info.random = (float)l.random;
        k.info.sprite = l.sprite + 1;
        if ( (s.streak > 0.) && (speed > 1e-9) ) {
            // longer the way it flies: x of the splat turned to the direction
            const double L = speed * s.streak, x = v[0] / speed, y = v[1] / speed, z = v[2] / speed;
            o->scale[i * 3] = (float)std::sqrt(sd * sd + L * L / 12.);
            double q[4] = { 1. + x, 0., -z, y };
            if (q[0] < 1e-6) { q[0] = 0.; q[1] = 0.; q[2] = 0.; q[3] = 1.; }
            const double m = 1. / std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            for (int k = 0; k < 4; ++k) { r[k] = (float)(q[k] * m); }
        }
    };
    const auto room = [&](size_t n) {
        o->resize(n, 0);
        o->vel.assign(n * 3, 0.f);
        o->looks.assign( n, P::PartLook() );
        shown.assign( n, std::make_pair(-1, 0) );
    };
    const auto velocity = [](const ParticleSettings::Leave& l, const Vec3& dir, P::Rng& g, double* v) {
        const double m = std::sqrt( dot(dir, dir) ), a[3] = { m > 1e-9 ? dir.x / m : 0., m > 1e-9 ? dir.y / m : 1., m > 1e-9 ? dir.z / m : 0. };
        P::scatter(a, l.spread, g, v);
        const double k = l.speed * l.speedRandom.at( g.next() );
        for (int i = 0; i < 3; ++i) { v[i] *= k; }
    };
    const int seed = s.emission.seed;
    // the turbulence on top of a place now and a quarter of a frame later
    const auto shaken = [&](double (*q)[3], double push, P::Info& info) {
        if (push == 0.) {
            return;
        }
        const double z = 1. / std::max(1e-6, s.air.turbulenceSize);
        for (int e = 0; e < 2; ++e) {
            const double a[3] = { q[e][0] * z, q[e][1] * z, q[e][2] * z };
            double t[3];
            P::swirl(a, (time + e * 0.25) * s.air.turbulenceSpeed, t);
            for (int k = 0; k < 3; ++k) { q[e][k] += t[k] * push; if (e == 0) { info.push[k] = (float)(t[k] * push); } }
        }
    };
    if (s.from == ParticleSettings::eAround) {
        const size_t n = (size_t)std::max( 0., std::min( 2e6, s.emission.amount(time) ) );
        const double w = std::max(1e-3, s.width), c[3] = { s.centre.x, s.centre.y, s.centre.z };
        const ParticleSettings::Leave leave = s.leave(s.emission.start);
        const double blown[2][3] = { { s.air.wind(time, 0), s.air.wind(time, 1), s.air.wind(time, 2) }, { s.air.wind(time + 0.25, 0), s.air.wind(time + 0.25, 1), s.air.wind(time + 0.25, 2) } };
        // with a ramp, or images that play from the birth, they live: one life after the other
        // through forces they fly from their birth on too
        bool lives = forces.on() || s.walls || s.ramps.any() || ( (s.look.shape == P::eImage) && (s.look.play == P::ePlayBirth) );
        for (int k = 0; k < 3; ++k) { lives = lives || (s.look.colour[k] != s.look.colourEnd[k]); }
        // around: no gravity, no drag. Without walls the turbulence comes on top, with walls they must not be blown through
        P::Air calm = s.air;
        calm.gravity = calm.drag = 0.;
        if (!s.walls) { calm.turbulence = 0.; }
        P::Flight fly = flight;
        fly.air = &calm;
        const bool follows = forces.on() || s.walls;
        fly.home = 0.12;
        const auto sideOf = [&](const double* p) { double d = 1.; for (int k = 0; k < 3; ++k) { d = std::min( d, 0.5 - std::fabs(p[k] - c[k]) / w ); } return d; };
        const auto near_ = [&](const double* p) {
            return !s.hasEye ? 1. : P::ease( std::sqrt( (p[0] - s.eye.x) * (p[0] - s.eye.x) + (p[1] - s.eye.y) * (p[1] - s.eye.y) + (p[2] - s.eye.z) * (p[2] - s.eye.z) ) / (0.03 * w) - 0.5 );
        };
        const auto one = [&](size_t i, P::Cycle y, bool onlyDrops, std::vector<Made>& r) {
            P::Rng g(seed, (long long)i, 555 + 1000 * y.number);
            const double p[3] = { g.next() * w, g.next() * w, g.next() * w };
            double v[3];
            velocity(leave, leave.direction, g, v);
            P::Rng looks(seed, (long long)i, 777 + 1000 * y.number);
            const double go = lives ? s.ramps.way(P::eRampSpeed, y.age, y.life, 0.) : time, more = lives ? s.ramps.way(P::eRampSpeed, y.age + 0.25, y.life, 0.) - go : 0.25;
            const double turb = s.turbulenceRandom.at( P::Rng(seed, (long long)i, 888 + 1000 * y.number).next() );
            const double push = s.walls ? 0. : s.air.turbulence * turb * s.ramps.at(P::eRampTurbulence, std::max(0., y.u), y.age);
            P::Info info;
            info.id = P::particleId(seed, s.node, (long long)i, y.number);
            info.life = (float)std::max(0., y.u);
            info.age = (float)(lives ? y.age : time - s.emission.start);
            const double appear = s.emission.before ? 1. : P::ease( (time - s.emission.start - g.next() * s.emission.life) / 6. );
            if (appear <= 0.) {
                return;
            }
            double q[2][3];
            for (int k = 0; k < 3; ++k) {
                q[0][k] = P::wrapInto(p[k] + v[k] * go + blown[0][k], c[k], w);
                q[1][k] = q[0][k] + v[k] * more + blown[1][k] - blown[0][k];
            }
            if (!follows) {
                P::Seen l = P::lookAt(s.look, s.ramps, y.u, y.age, y.life, -1., time, looks);
                l.alpha *= appear * (lives ? P::cycleFade(y.u) : 1.) * P::ease(sideOf(q[0]) / 0.1);
                shaken(q, push, info);
                l.alpha *= near_(q[0]);
                for (int k = 0; k < 3; ++k) { v[k] = (q[1][k] - q[0][k]) * 4.; }
                keep(r, q[0], v, l, info);

                return;
            }
            // it begins where it has to, to be here when nothing is in its way
            const double born = time - y.age;
            double p0[3], all[3], longest = 0.;
            int axis = 1;
            for (int k = 0; k < 3; ++k) {
                all[k] = v[k] * go + s.air.wind(time, k) - s.air.wind(born, k);
                p0[k] = q[0][k] - all[k];
                if (std::fabs(all[k]) > longest) { longest = std::fabs(all[k]); axis = k; }
            }
            // the ones that would have left the box by now can lie in it: the same one, one box further
            const int copies = s.walls ? std::min( 6, (int)std::ceil(longest / w) ) : 0;
            const double free_ = sideOf(q[0]);
            for (int copy = 0; copy <= copies; ++copy) {
                double z[3] = { p0[0], p0[1], p0[2] };
                z[axis] += (all[axis] > 0. ? w : -w) * copy;
                if (s.walls && (longest > 0.)) {
                    // under a roof, or in something: it would never have come here
                    double from[3];
                    for (int k = 0; k < 3; ++k) { from[k] = z[k] - all[k] / longest * 2. * w; }
                    P::Contact roof;
                    if ( s.walls->meets(from, z, born, born, &roof) ) {
                        continue;
                    }
                }
                const P::Body b = fly.fly(z, v, born, std::min(time, born + y.life), y.life, turb);
                if ( (copy > 0) && !b.hit ) {
                    continue;
                }
                if (b.hit && (s.splash.amount > 0.)) {
                    const double a = b.hitTime - born;
                    P::Seen l = P::lookAt(s.look, s.ramps, a / y.life, a, y.life, -1., time, looks);
                    l.alpha *= appear;
                    drops( r, b, l, (long long)( P::mixBits( ( (P::U64)i << 24 ) ^ (P::U64)y.number ^ ( (P::U64)copy << 60 ) ) >> 2 ), [&](const double* d) { return P::ease(sideOf(d) / 0.1) * near_(d); } );
                }
                if (onlyDrops || b.gone) {
                    continue;
                }
                P::Seen l = P::lookAt(s.look, s.ramps, y.u, y.age, y.life, b.rest, time, looks);
                double e[2][3];
                for (int k = 0; k < 3; ++k) { e[0][k] = b.p[k]; e[1][k] = b.p[k] + b.v[k] * 0.25; if (s.walls) { info.push[k] = (float)b.push[k]; } }
                const double side = b.hit ? sideOf(e[0]) : std::min( free_, sideOf(e[0]) );
                l.alpha *= appear * P::cycleFade(y.u) * P::ease(side / 0.1);
                shaken(e, push, info);
                l.alpha *= near_(e[0]);
                double u[3];
                for (int k = 0; k < 3; ++k) { u[k] = (e[1][k] - e[0][k]) * 4.; }
                P::Info own = info;
                if (copy > 0) { own.id = P::particleId(seed, s.node + 2 + copy, (long long)i, y.number); }
                keep(r, e[0], u, l, own);
            }
        };
        each(n, [&](size_t i, std::vector<Made>& r) {
            P::Cycle y = { 0., 1., -1., 0 };
            if (lives) { y = P::cycleOf(s.emission, (int)i, time); } else { y.age = time + P::Rng(seed, (long long)i, 556).next() * 1000.; }
            one(i, y, false, r);
            // drops of the life before
            if ( s.walls && (s.splash.amount > 0.) && (y.age < s.splash.longest()) ) {
                P::Cycle o = y;
                o.number -= 1;
                o.age += y.life;
                o.u = 1.;
                one(i, o, true, r);
            }
        });
    } else {
        const std::vector<P::Birth> all = P::births( s.emission, time, s.walls ? s.splash.longest() : 0. );
        const size_t n = all.size();
        // the shape at quarter frames, straight between them; surfaces at up to 16 frames of the life
        std::map<long long, Mat4> places;
        std::map<long long, ParticleSurfacePtr> surfaces;
        const double step = std::max( 1., std::ceil(s.emission.life * std::max(s.emission.lifeRandom.lo, s.emission.lifeRandom.hi) / 16.) );
        std::map<long long, ParticleSettings::Leave> leaves;
        for (const P::Birth& b : all) {
            if (s.from == ParticleSettings::eSurface) {
                const long long f = (long long)std::floor(std::floor(b.time) / step);
                if ( s.surface && !surfaces.count(f) ) { surfaces[f] = s.surface(f * step); }
            } else {
                const long long f = (long long)std::floor(b.time * 4.);
                for (int k = 0; k < 2; ++k) { if ( !places.count(f + k) ) { places[f + k] = s.place( (f + k) * 0.25 ); } }
            }
            const long long f = (long long)std::floor(b.time);
            if ( !leaves.count(f) ) { leaves[f] = s.leave( (double)f ); }
        }
        each(n, [&](size_t i, std::vector<Made>& r) {
            {
                const P::Birth& b = all[i];
                P::Rng g(seed, b.frame, (long long)b.index + 100000000LL);
                const ParticleSettings::Leave& leave = leaves.at( (long long)std::floor(b.time) );
                double p[3], v[3], carried[3] = { 0., 0., 0. };
                Vec3 dir = leave.direction;
                if (s.from == ParticleSettings::eSurface) {
                    const std::map<long long, ParticleSurfacePtr>::const_iterator f = surfaces.find( (long long)std::floor(std::floor(b.time) / step) );
                    if ( ( f == surfaces.end() ) || !f->second ) {
                        return;
                    }
                    const ParticleSurface& q = *f->second;
                    const size_t t = std::min( q.tris.size() - 1, (size_t)( std::upper_bound(q.area.begin(), q.area.end(), g.next() * q.area.back()) - q.area.begin() ) );
                    double u = g.next(), w = g.next();
                    if (u + w > 1.) { u = 1. - u; w = 1. - w; }
                    const float (*c)[3] = q.tris[t].v;
                    for (int k = 0; k < 3; ++k) { p[k] = c[0][k] + (c[1][k] - c[0][k]) * u + (c[2][k] - c[0][k]) * w; }
                    if (s.fromSurface) {
                        dir = cross( Vec3(c[1][0] - c[0][0], c[1][1] - c[0][1], c[1][2] - c[0][2]), Vec3(c[2][0] - c[0][0], c[2][1] - c[0][1], c[2][2] - c[0][2]) );
                        // off the surface, or it would hit it at once
                        const double m = std::sqrt( dot(dir, dir) );
                        if (m > 0.) { const Vec3 e = dir * (0.01 / m); p[0] += e.x; p[1] += e.y; p[2] += e.z; }
                    }
                } else {
                    double q[3] = { 0., 0., 0. };
                    if (s.from == ParticleSettings::eBox) {
                        for (int k = 0; k < 3; ++k) { q[k] = g.next() - 0.5; }
                    } else if (s.from == ParticleSettings::eSphere) {
                        const double z = g.both(), a = g.next() * P::kPi2, r = 0.5 * std::cbrt( g.next() ), e = std::sqrt( std::max(0., 1. - z * z) );
                        q[0] = r * e * std::cos(a); q[1] = r * z; q[2] = r * e * std::sin(a);
                    }
                    const long long f = (long long)std::floor(b.time * 4.);
                    const Mat4& A = places.at(f);
                    const Mat4& B = places.at(f + 1);
                    const double k = b.time * 4. - f;
                    const Vec3 x = apply(A, q), y = apply(B, q);
                    p[0] = x.x + (y.x - x.x) * k; p[1] = x.y + (y.y - x.y) * k; p[2] = x.z + (y.z - x.z) * k;
                    carried[0] = (y.x - x.x) * 4. * s.inherit; carried[1] = (y.y - x.y) * 4. * s.inherit; carried[2] = (y.z - x.z) * 4. * s.inherit;
                    // the direction turns with the shape
                    dir = A.vector(dir);
                }
                velocity(leave, dir, g, v);
                for (int k = 0; k < 3; ++k) { v[k] += carried[k]; }
                P::Rng more(seed, b.frame, (long long)b.index + 300000000LL);
                const double turb = s.turbulenceRandom.at( more.next() );
                p[0] += s.offset.x + s.offsetRandom.x * more.both();
                p[1] += s.offset.y + s.offsetRandom.y * more.both();
                p[2] += s.offset.z + s.offsetRandom.z * more.both();
                const bool dead = time >= b.time + b.life;
                const P::Body body = flight.fly(p, v, b.time, std::min(time, b.time + b.life), b.life, turb);
                const P::Rng looks(seed, b.frame, (long long)b.index + 200000000LL);
                if (body.hit && (s.splash.amount > 0.)) {
                    const double a = body.hitTime - b.time;
                    drops( r, body, P::lookAt(s.look, s.ramps, a / b.life, a, b.life, -1., time, looks), (long long)( P::mixBits( ( (P::U64)b.frame << 32 ) ^ (P::U64)(unsigned)b.index ) >> 2 ),
                           [](const double*) { return 1.; } );
                }
                if (body.gone || dead) {
                    return;
                }
                const P::Seen l = P::lookAt(s.look, s.ramps, body.age / b.life, body.age, b.life, body.rest, time, looks);
                P::Info info;
                info.id = P::particleId(seed, s.node, b.frame, b.index);
                info.life = (float)(body.age / b.life);
                info.age = (float)body.age;
                for (int k = 0; k < 3; ++k) { info.push[k] = (float)body.push[k]; }
                keep(r, body.p, body.v, l, info);
            }
        });
    }
    {
        size_t n = 0;
        for (const auto& q : parts) { n += q.second.size(); }
        room(n);
        size_t i = 0;
        for (const auto& q : parts) { for (const Made& m : q.second) { store(i++, m.p, m.v, m.look, m.info); } }
    }
    o->linear = true;
    o->antialiased = true;
    o->glow = (float)std::max( 0., std::min(1., s.look.glow) );
    o->frame = time;
    o->shutter = std::max(0., s.shutter);
    o->pivot[0] = (float)s.pivot[0];
    o->pivot[1] = (float)s.pivot[1];
    o->align = s.align;
    const bool drawn = s.look.stretched() || s.ramps.on(P::eRampWidth) || s.ramps.on(P::eRampHeight) || (s.pivot[0] != 0.) || (s.pivot[1] != 0.);
    if (s.look.shape == P::eImage) {
        std::map<std::pair<int, int>, int> places;
        for (size_t i = 0; i < shown.size(); ++i) {
            if (shown[i].first < 0) {
                continue;
            }
            const std::map<std::pair<int, int>, int>::iterator k = places.insert( std::make_pair( shown[i], (int)places.size() ) ).first;
            if ( k->second == (int)o->pictures.size() ) { o->pictures.push_back(shown[i]); }
            o->looks[i].picture = k->second;
        }
    } else if ( (s.look.shape != P::eSoft) || drawn ) {
        o->sprite = P::spriteOf(s.look.shape);
    }
    o->finish();

    return o;
}
} // namespace Solv3D
