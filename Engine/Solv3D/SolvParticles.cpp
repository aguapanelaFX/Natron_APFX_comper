/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvParticles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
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

// one particle at the asked time
struct Body
{
    double p[3], v[3];          // place, way per frame
    double push[3];             // by the turbulence
    double age, rest;           // rest: age when it came to lie still (< 0: it flies)
    bool gone;
};

// the forces at every half frame that is needed
struct ForceTrack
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

    void push(const double* p, const double* v, double time, double h, double* dv) const
    {
        const long long i = std::max( 0LL, std::min( (long long)at.size() - 1, (long long)std::floor(time * 2.) - first ) );
        if (at[i]) { for (const ForceField& f : *at[i]) { f.push(p, v, time, h, dv); } }
    }
};

struct Flight
{
    const ParticleSettings& s;
    const ForceTrack& forces;

    // like fly(), through the forces. The part that needs none is exact: without forces both give the same.
    // The steps begin at the birth, not at the asked time: the way is the same whenever it is asked for
    Body flyForced(const P::Air& air, const double* p0, const double* v0, double birth, double time, double life, double turb) const
    {
        Body b;
        b.age = time - birth;
        b.rest = -1.;
        b.gone = false;
        b.push[0] = b.push[1] = b.push[2] = 0.;
        const double k = std::max(0., air.drag);
        const bool walls = s.ground || s.walls, ramp = s.ramps.on(P::eRampSpeed);
        // the way: start + launch speed (known) + wind (known) + d (gravity and forces)
        struct State { double p[3], v[3], from, d[3], dv[3], way; } z;
        for (int i = 0; i < 3; ++i) { z.p[i] = p0[i]; z.v[i] = v0[i]; z.d[i] = z.dv[i] = 0.; }
        z.from = birth;
        z.way = 0.;
        const auto place = [&](const State& q, double t, double* o) { for (int i = 0; i < 3; ++i) { o[i] = q.p[i] + q.v[i] * q.way + air.wind(t, i) - air.wind(q.from, i) + q.d[i]; } };
        const auto shake = [&](double t, double* o, double* pushed) {
            const double a = t - birth, turbulence = air.turbulence * turb * s.ramps.at(P::eRampTurbulence, a / life, a) * a / (a + 12.);
            if (turbulence == 0.) {
                return;
            }
            const double m = 1. / std::max(1e-6, air.turbulenceSize), q[3] = { o[0] * m, o[1] * m, o[2] * m };
            double w[3];
            P::swirl(q, t * air.turbulenceSpeed, w);
            for (int i = 0; i < 3; ++i) { o[i] += w[i] * turbulence; if (pushed) { pushed[i] = w[i] * turbulence; } }
        };
        const auto step = [&](State q, double t, double h) {
            const double age = t - q.from, m = age + h * 0.5, e = k > 1e-6 ? (1. - std::exp(-k * h)) / k : h, g = k > 1e-6 ? (h - e) / k : 0.5 * h * h;
            // the ramp of the speed is for the speed they leave with: until they hit something
            const bool first = ramp && (q.from == birth);
            const double now = (first ? s.ramps.at(P::eRampSpeed, age / life, age) : 1.) * std::exp(-k * age);
            double x[3], v[3], f[3] = { 0., 0., 0. };
            place(q, t, x);
            for (int i = 0; i < 3; ++i) { v[i] = q.v[i] * now + q.dv[i] + air.wind(t + 0.5, i) - air.wind(t - 0.5, i); }
            forces.push(x, v, t, h, f);
            q.way = first ? q.way + h * s.ramps.at(P::eRampSpeed, m / life, m) * std::exp(-k * m) : k > 1e-6 ? (1. - std::exp( -k * (age + h) )) / k : age + h;
            for (int i = 0; i < 3; ++i) {
                const double down = i == 1 ? air.gravity : 0.;
                q.d[i] += q.dv[i] * e - down * g + f[i] * 0.5 * h;
                q.dv[i] = q.dv[i] * (1. - k * e) - down * e + f[i];
            }

            return q;
        };
        double a[3];
        place(z, birth, a);
        int hits = 0;
        for (long long i = 0;; ) {
            const double t = z.from + i * 0.5, next = std::min( time, z.from + (i + 1) * 0.5 );
            const State q = step(z, t, next - t);
            double x[3];
            place(q, next, x);
            if (walls) {
                shake(next, x, nullptr);
                double at[3], n[3], part = 0.;
                if ( meets(a, x, at, n, &part) ) {
                    const double when = t + (next - t) * part;
                    double w[3], f[3] = { 0., 0., 0. };
                    const double still[3] = { 0., 0., 0. };
                    for (int c = 0; c < 3; ++c) { w[c] = (x[c] - a[c]) / std::max(1e-9, next - t); }
                    forces.push(at, still, when, 1., f);
                    // something carries it away: it does not lie still
                    const bool held = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]) <= std::fabs(air.gravity);
                    double p[3], v[3];
                    if ( !leaves(at, n, w, held, &hits, p, v, &b) ) {
                        if (b.gone) {
                            return b;
                        }
                        for (int c = 0; c < 3; ++c) { b.p[c] = p[c]; b.v[c] = 0.; }
                        b.rest = when - birth;

                        return b;
                    }
                    for (int c = 0; c < 3; ++c) { z.p[c] = a[c] = p[c]; z.v[c] = v[c]; z.d[c] = z.dv[c] = 0.; }
                    z.from = when;
                    z.way = 0.;
                    i = 0;
                    if (when >= time - 1e-6) {
                        for (int c = 0; c < 3; ++c) { b.p[c] = p[c]; b.v[c] = v[c]; }

                        return b;
                    }
                    continue;
                }
                for (int c = 0; c < 3; ++c) { a[c] = x[c]; }
            }
            if (next >= time) {
                const State later = step(z, t, next - t + 0.25);
                double y[3];
                place(q, time, b.p);
                place(later, time + 0.25, y);
                shake(time, b.p, b.push);
                shake(time + 0.25, y, nullptr);
                for (int c = 0; c < 3; ++c) { b.v[c] = (y[c] - b.p[c]) * 4.; }

                return b;
            }
            z = q;
            ++i;
        }
    }

    // after a hit at 'at' with the speed w: new place and speed, or false: gone, or it stays there
    bool leaves(const double* at, const double* n, const double* w, bool held, int* hits, double* p, double* v, Body* b) const
    {
        if (s.hit == ParticleSettings::eVanish) {
            b->gone = true;

            return false;
        }
        const double away = w[0] * n[0] + w[1] * n[1] + w[2] * n[2];
        // a little above the surface
        const double lift = 1e-3 + 1e-4 * ( std::fabs(at[0]) + std::fabs(at[1]) + std::fabs(at[2]) ), up = -away * std::max(0., s.bounce);
        for (int k = 0; k < 3; ++k) {
            v[k] = (w[k] - away * n[k]) * ( 1. - std::max( 0., std::min(1., s.friction) ) ) + n[k] * up;
            p[k] = at[k] + n[k] * lift;
        }
        const double speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

        // too slow to leave again: it lies still. Steep surfaces: it goes on sliding for a while
        return (s.hit != ParticleSettings::eStick) && (++*hits <= (held ? 12 : 200)) && !( held && (up < std::fabs(s.air.gravity) * 1.5) && ( (n[1] > 0.6) || (speed < 1e-3) ) );
    }

    // what is hit first between a and b
    bool meets(const double* a, const double* b, double* at, double* n, double* part) const
    {
        const double d[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        double best = 2.;
        if (l < 1e-9) {
            return false;
        }
        if ( s.ground && (a[1] >= s.groundHeight) && (b[1] < s.groundHeight) ) {
            best = (a[1] - s.groundHeight) / (a[1] - b[1]);
            n[0] = n[2] = 0.;
            n[1] = 1.;
        }
        if ( s.walls && !s.walls->bvh.empty() ) {
            const float o[3] = { (float)a[0], (float)a[1], (float)a[2] }, e[3] = { (float)(d[0] / l), (float)(d[1] / l), (float)(d[2] / l) };
            Bvh::Hit h;
            if ( s.walls->bvh.closest(o, e, 0.f, &h) && (h.t <= l) && (h.t / l < best) ) {
                best = h.t / l;
                const Bvh::Triangle& t = s.walls->tris[h.tri];
                double u[3], v[3];
                for (int k = 0; k < 3; ++k) { u[k] = t.v[1][k] - t.v[0][k]; v[k] = t.v[2][k] - t.v[0][k]; }
                n[0] = u[1] * v[2] - u[2] * v[1]; n[1] = u[2] * v[0] - u[0] * v[2]; n[2] = u[0] * v[1] - u[1] * v[0];
                const double m = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), q = (n[0] * d[0] + n[1] * d[1] + n[2] * d[2] > 0. ? -1. : 1.) / std::max(1e-30, m);
                for (int k = 0; k < 3; ++k) { n[k] *= q; }
            }
        }
        if (best > 1.) {
            return false;
        }
        for (int k = 0; k < 3; ++k) { at[k] = a[k] + d[k] * best; }
        *part = best;

        return true;
    }

    // born at 'birth' in p with speed v. turb: its own part of the turbulence
    Body fly(const double* p0, const double* v0, double birth, double time, double life, double turb) const
    {
        if ( forces.on() ) {
            return flyForced(s.air, p0, v0, birth, time, life, turb);
        }
        Body b;
        b.age = time - birth;
        b.rest = -1.;
        b.gone = false;
        b.push[0] = b.push[1] = b.push[2] = 0.;
        // the ramp of the speed is for the speed they leave with: until they hit something
        const auto go = [&](const double* p, const double* v, double from, double now, double* o, double* pushed) {
            const double a = now - birth;
            P::travel(s.air, p, v, now - from, now, o, (from == birth) && s.ramps.on(P::eRampSpeed) ? s.ramps.way(P::eRampSpeed, a, life, s.air.drag) : -1.,
                      turb * s.ramps.at(P::eRampTurbulence, a / life, a), pushed);
        };
        const auto simple = [&](const double* p, const double* v, double from) {
            double q[3];
            go(p, v, from, time, b.p, b.push);
            go(p, v, from, time + 0.25, q, nullptr);
            for (int k = 0; k < 3; ++k) { b.v[k] = (q[k] - b.p[k]) * 4.; }
        };
        if (!s.ground && !s.walls) {
            simple(p0, v0, birth);

            return b;
        }
        double p[3] = { p0[0], p0[1], p0[2] }, v[3] = { v0[0], v0[1], v0[2] }, from = birth, a[3] = { p[0], p[1], p[2] };
        int hits = 0;
        for (double t = birth; t < time; ) {
            const double next = std::min(time, t + 1.);
            double q[3], at[3], n[3], part = 0.;
            go(p, v, from, next, q, nullptr);
            if ( !meets(a, q, at, n, &part) ) {
                for (int k = 0; k < 3; ++k) { a[k] = q[k]; }
                t = next;
                continue;
            }
            const double when = t + (next - t) * part;
            double w[3];
            for (int k = 0; k < 3; ++k) { w[k] = (q[k] - a[k]) / std::max(1e-9, next - t); }
            if ( !leaves(at, n, w, true, &hits, p, v, &b) ) {
                for (int k = 0; k < 3; ++k) { b.p[k] = p[k]; b.v[k] = 0.; }
                b.rest = when - birth;

                return b;
            }
            for (int k = 0; k < 3; ++k) { a[k] = p[k]; }
            from = when;
            t = when + 1e-6;
        }
        simple(p, v, from);

        return b;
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
ParticleSurface::make(const Scene& scene, bool rays, int threads)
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
            if ( !(a > 0.) || !std::isfinite(a) ) {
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
    if (rays) {
        r->bvh.build( r->tris, threads > 0 ? threads : (int)std::max( 1u, std::thread::hardware_concurrency() ) );
    }

    return r;
}

SplatsPtr
makeParticles(const ParticleSettings& s, double time)
{
    std::shared_ptr<Splats> o = std::make_shared<Splats>();
    ForceTrack forces;
    forces.make( s, time - s.emission.life * std::max(s.emission.lifeRandom.lo, s.emission.lifeRandom.hi) - 1., time );
    const Flight flight = { s, forces };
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
    if (s.from == ParticleSettings::eAround) {
        const size_t n = (size_t)std::max( 0., std::min( 2e6, s.emission.amount(time) ) );
        const double w = std::max(1e-3, s.width), c[3] = { s.centre.x, s.centre.y, s.centre.z };
        const ParticleSettings::Leave leave = s.leave(s.emission.start);
        const double blown[2][3] = { { s.air.wind(time, 0), s.air.wind(time, 1), s.air.wind(time, 2) }, { s.air.wind(time + 0.25, 0), s.air.wind(time + 0.25, 1), s.air.wind(time + 0.25, 2) } };
        // with a ramp, or images that play from the birth, they live: one life after the other
        // through forces they fly from their birth on too
        bool lives = forces.on() || s.ramps.any() || ( (s.look.shape == P::eImage) && (s.look.play == P::ePlayBirth) );
        for (int k = 0; k < 3; ++k) { lives = lives || (s.look.colour[k] != s.look.colourEnd[k]); }
        P::Air calm = s.air;     // around: no gravity, no drag; the turbulence comes on top
        calm.gravity = calm.drag = calm.turbulence = 0.;
        room(n);
        parallel(n, s.threads, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i) {
                P::Cycle y = { 0., 1., -1., 0 };
                if (lives) { y = P::cycleOf(s.emission, (int)i, time); } else { y.age = time + P::Rng(seed, (long long)i, 556).next() * 1000.; }
                P::Rng g(seed, (long long)i, 555 + 1000 * y.number);
                const double p[3] = { g.next() * w, g.next() * w, g.next() * w };
                double v[3], q[2][3];
                velocity(leave, leave.direction, g, v);
                P::Seen l = P::lookAt( s.look, s.ramps, y.u, y.age, y.life, -1., time, P::Rng(seed, (long long)i, 777 + 1000 * y.number) );
                if (lives) { l.alpha *= P::cycleFade(y.u); }
                const double go = lives ? s.ramps.way(P::eRampSpeed, y.age, y.life, 0.) : time, more = lives ? s.ramps.way(P::eRampSpeed, y.age + 0.25, y.life, 0.) - go : 0.25;
                const double push = s.air.turbulence * s.turbulenceRandom.at( P::Rng(seed, (long long)i, 888 + 1000 * y.number).next() ) * s.ramps.at(P::eRampTurbulence, std::max(0., y.u), y.age);
                P::Info info;
                info.id = P::particleId(seed, s.node, (long long)i, y.number);
                info.life = (float)std::max(0., y.u);
                info.age = (float)(lives ? y.age : time - s.emission.start);
                if (!s.emission.before) { l.alpha *= P::ease( (time - s.emission.start - g.next() * s.emission.life) / 6. ); }
                double side = 1.;
                for (int k = 0; k < 3; ++k) {
                    const double x = p[k] + v[k] * go + blown[0][k];
                    q[0][k] = P::wrapInto(x, c[k], w);
                    q[1][k] = q[0][k] + v[k] * more + blown[1][k] - blown[0][k];
                    side = std::min( side, 0.5 - std::fabs(q[0][k] - c[k]) / w );
                }
                if ( forces.on() && (l.alpha > 0.) && (side > 0.) ) {
                    // it begins where it has to, to be here without the forces
                    const double born = time - y.age;
                    double p0[3];
                    for (int k = 0; k < 3; ++k) { p0[k] = q[0][k] - v[k] * go - s.air.wind(time, k) + s.air.wind(born, k); }
                    const Body b = flight.flyForced(calm, p0, v, born, time, y.life, 0.);
                    for (int k = 0; k < 3; ++k) {
                        q[0][k] = b.p[k];
                        q[1][k] = b.p[k] + b.v[k] * 0.25;
                        side = std::min( side, 0.5 - std::fabs(q[0][k] - c[k]) / w );
                    }
                }
                l.alpha *= P::ease(side / 0.1);
                if (push != 0.) {
                    const double z = 1. / std::max(1e-6, s.air.turbulenceSize);
                    for (int e = 0; e < 2; ++e) {
                        const double a[3] = { q[e][0] * z, q[e][1] * z, q[e][2] * z };
                        double t[3];
                        P::swirl(a, (time + e * 0.25) * s.air.turbulenceSpeed, t);
                        for (int k = 0; k < 3; ++k) { q[e][k] += t[k] * push; if (e == 0) { info.push[k] = (float)(t[k] * push); } }
                    }
                }
                if (s.hasEye) {
                    const double d = std::sqrt( (q[0][0] - s.eye.x) * (q[0][0] - s.eye.x) + (q[0][1] - s.eye.y) * (q[0][1] - s.eye.y) + (q[0][2] - s.eye.z) * (q[0][2] - s.eye.z) );
                    l.alpha *= P::ease( d / (0.03 * w) - 0.5 );
                }
                for (int k = 0; k < 3; ++k) { v[k] = (q[1][k] - q[0][k]) * 4.; }
                store(i, q[0], v, l, info);
            }
        });
    } else {
        const std::vector<P::Birth> all = P::births(s.emission, time);
        const size_t n = all.size();
        room(n);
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
        parallel(n, s.threads, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i) {
                const P::Birth& b = all[i];
                P::Rng g(seed, b.frame, (long long)b.index + 100000000LL);
                const ParticleSettings::Leave& leave = leaves.at( (long long)std::floor(b.time) );
                double p[3], v[3], carried[3] = { 0., 0., 0. };
                Vec3 dir = leave.direction;
                o->alpha[i] = 0.f;
                if (s.from == ParticleSettings::eSurface) {
                    const std::map<long long, ParticleSurfacePtr>::const_iterator f = surfaces.find( (long long)std::floor(std::floor(b.time) / step) );
                    if ( ( f == surfaces.end() ) || !f->second ) {
                        continue;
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
                const Body body = flight.fly(p, v, b.time, time, b.life, turb);
                if (body.gone) {
                    continue;
                }
                const P::Seen l = P::lookAt( s.look, s.ramps, body.age / b.life, body.age, b.life, body.rest, time, P::Rng(seed, b.frame, (long long)b.index + 200000000LL) );
                P::Info info;
                info.id = P::particleId(seed, s.node, b.frame, b.index);
                info.life = (float)(body.age / b.life);
                info.age = (float)body.age;
                for (int k = 0; k < 3; ++k) { info.push[k] = (float)body.push[k]; }
                store(i, body.p, body.v, l, info);
            }
        });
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
