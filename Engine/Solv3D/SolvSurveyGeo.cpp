/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/Solv3D/SolvSurveyGeo.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Solv3D {

static double
length(const Vec3& v)
{
    return std::sqrt( dot(v, v) );
}

static bool
equal(const Vec3& a, const Vec3& b)
{
    return (a.x == b.x) && (a.y == b.y) && (a.z == b.z);
}

void
SurveyGeo::collect(const Scene& scene, std::vector<Part>* parts)
{
    for (const auto& kv : scene.prims()) {
        const Prim& p = kv.second;
        if ( (p.type != PrimType::Mesh) || !p.mesh || p.mesh->points.empty() ) {
            continue;
        }
        bool visible = true;
        for (std::string at = kv.first; visible && !at.empty() && (at != "/"); at = parentPath(at) ) {
            const Prim* q = scene.find(at);
            visible = !q || q->visible;
        }
        if (visible) {
            Part part;
            part.mesh = p.mesh;
            part.world = scene.worldMatrix(kv.first);
            parts->push_back(part);
        }
    }
}

bool
SurveyGeo::same(const Scene& scene) const
{
    std::vector<Part> now;
    collect(scene, &now);
    if ( now.size() != _parts.size() ) {
        return false;
    }
    for (size_t i = 0; i < now.size(); ++i) {
        if ( std::memcmp( now[i].world.m, _parts[i].world.m, sizeof(now[i].world.m) ) != 0 ) {
            return false;
        }
        const Mesh& a = *now[i].mesh;
        const Mesh& b = *_parts[i].mesh;
        if (&a == &b) {
            continue;
        }
        if ( (a.faceVertexCounts != b.faceVertexCounts) || (a.faceVertexIndices != b.faceVertexIndices) ||
             ( a.points.size() != b.points.size() ) || !std::equal(a.points.begin(), a.points.end(), b.points.begin(), equal) ) {
            return false;
        }
    }

    return true;
}

bool
SurveyGeo::build(const Scene& scene, int threads)
{
    _parts.clear();
    _points.clear();
    _edges.clear();
    _faceStart.assign(1, 0);
    _faceIndex.clear();
    _triFace.clear();
    collect(scene, &_parts);
    std::vector<Bvh::Triangle> tris;
    for (const Part& part : _parts) {
        const Mesh& m = *part.mesh;
        const int base = (int)_points.size(), n = (int)m.points.size();
        for (const Vec3& p : m.points) {
            _points.push_back( part.world.point(p) );
        }
        size_t at = 0;
        for (int c : m.faceVertexCounts) {
            if ( (c < 0) || ( at + c > m.faceVertexIndices.size() ) ) {
                break;
            }
            bool ok = c >= 3;
            for (int k = 0; k < c; ++k) {
                const int i = m.faceVertexIndices[at + k];
                ok = ok && (i >= 0) && (i < n);
            }
            if (ok) {
                const int face = (int)_faceStart.size() - 1;
                for (int k = 0; k < c; ++k) {
                    _faceIndex.push_back(base + m.faceVertexIndices[at + k]);
                }
                _faceStart.push_back( (int)_faceIndex.size() );
                const int* f = &_faceIndex[_faceStart[face]];
                for (int k = 1; k + 1 < c; ++k) {
                    const Vec3* v[3] = { &_points[f[0]], &_points[f[k]], &_points[f[k + 1]] };
                    Bvh::Triangle t;
                    for (int q = 0; q < 3; ++q) {
                        t.v[q][0] = (float)v[q]->x;
                        t.v[q][1] = (float)v[q]->y;
                        t.v[q][2] = (float)v[q]->z;
                    }
                    tris.push_back(t);
                    _triFace.push_back(face);
                }
            }
            at += c;
        }
    }
    // edges once, with the angle between their faces
    const int faces = (int)_faceStart.size() - 1;
    std::vector<Vec3>& normal = _normal;
    normal.assign( faces, Vec3() );
    struct Side { int a, b, face; };
    std::vector<Side> sides;
    sides.reserve( _faceIndex.size() );
    for (int f = 0; f < faces; ++f) {
        const int s = _faceStart[f], c = _faceStart[f + 1] - s;
        Vec3 n;
        for (int k = 0; k < c; ++k) {
            const int a = _faceIndex[s + k], b = _faceIndex[s + (k + 1) % c];
            if (k > 0 && k + 1 < c) {
                n = n + cross(_points[a] - _points[_faceIndex[s]], _points[b] - _points[_faceIndex[s]]);
            }
            if (a != b) {
                Side e = { std::min(a, b), std::max(a, b), f };
                sides.push_back(e);
            }
        }
        const double l = length(n);
        normal[f] = l > 0 ? n * (1. / l) : Vec3();
    }
    std::sort( sides.begin(), sides.end(), [](const Side& p, const Side& q) { return p.a != q.a ? p.a < q.a : p.b < q.b; } );
    for (size_t i = 0; i < sides.size(); ) {
        size_t j = i + 1;
        while ( j < sides.size() && sides[j].a == sides[i].a && sides[j].b == sides[i].b ) {
            ++j;
        }
        Edge e = { sides[i].a, sides[i].b, true, sides[i].face, sides[i + (j > i + 1 ? 1 : 0)].face };
        if (j == i + 2) {
            e.sharp = dot(normal[sides[i].face], normal[sides[i + 1].face]) < 0.906;
        }
        _edges.push_back(e);
        i = j;
    }
    Vec3 lo, hi;
    if ( !_points.empty() ) {
        lo = hi = _points[0];
    }
    for (const Vec3& p : _points) {
        lo = Vec3( std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z) );
        hi = Vec3( std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z) );
    }
    _size = std::max( 1e-9, length(hi - lo) );
    _bvh.build( tris, std::max(1, threads) );

    return !_points.empty();
}

void
SurveyGeo::setView(View* v) const
{
    const size_t n = _points.size();
    v->x.assign(n, 0.f);
    v->y.assign(n, 0.f);
    v->front.assign(n, 0);
    for (size_t i = 0; i < n; ++i) {
        double x, y;
        if ( v->screen(_points[i], &x, &y) && std::isfinite(x) && std::isfinite(y) ) {
            v->x[i] = (float)x;
            v->y[i] = (float)y;
            v->front[i] = 1;
        }
    }
}

bool
SurveyGeo::seen(const View& v, const Vec3& p) const
{
    if ( _triFace.empty() ) {
        return true;
    }
    const Vec3 o = v.parallel ? p - v.dir * (2. * _size) : v.eye;
    const Vec3 to = p - o;
    const double l = length(to);
    if (l < 1e-12) {
        return false;
    }
    const float fo[3] = { (float)o.x, (float)o.y, (float)o.z };
    const float fd[3] = { (float)(to.x / l), (float)(to.y / l), (float)(to.z / l) };
    // just before the point: its own faces do not hide it
    const double gap = std::min( l * 0.002, _size * 0.002 );

    return !_bvh.any( fo, fd, 0.f, (float)(l - gap) );
}

bool
SurveyGeo::raycast(const Vec3& o, const Vec3& d, Hit* out) const
{
    if ( _triFace.empty() ) {
        return false;
    }
    const float fo[3] = { (float)o.x, (float)o.y, (float)o.z }, fd[3] = { (float)d.x, (float)d.y, (float)d.z };
    Bvh::Hit h;
    if ( !_bvh.closest(fo, fd, 0.f, &h) ) {
        return false;
    }
    out->face = _triFace[h.tri];
    // the exact place in double precision: the ray against the plane of the triangle
    const int first = (int)( std::lower_bound(_triFace.begin(), _triFace.end(), out->face) - _triFace.begin() );
    const int* f = &_faceIndex[_faceStart[out->face]];
    const int k = h.tri - first + 1;
    const Vec3& a = _points[f[0]];
    const Vec3 n = cross(_points[f[k]] - a, _points[f[k + 1]] - a);
    const double l = length(n), nd = dot(n, d);
    double t = h.t;
    if (std::fabs(nd) > 1e-9 * l) {
        const double exact = dot(n, a - o) / nd;
        if (std::fabs(exact - t) < 1e-3 * std::max( 1e-9, std::fabs(t) ) ) {
            t = exact;
        }
    }
    out->normal = l > 0 ? n * (1. / l) : Vec3();
    out->pos = o + d * t;

    return true;
}

bool
SurveyGeo::snap(Snap mode, const View& v, const Vec3& o, const Vec3& d, double x, double y, double radius, Hit* out) const
{
    if ( (mode == eSnapFace) || (mode == eSnapFaceCentre) ) {
        if ( !raycast(o, d, out) ) {
            return false;
        }
        if (mode == eSnapFaceCentre) {
            const int s = _faceStart[out->face], c = _faceStart[out->face + 1] - s;
            Vec3 m;
            for (int k = 0; k < c; ++k) {
                m = m + _points[_faceIndex[s + k]] * (1. / c);
            }
            out->pos = m;
        }

        return true;
    }
    // the closest ones in the picture, until one is not hidden
    std::vector<std::pair<double, int> > found;
    if (mode == eSnapVertex) {
        for (size_t i = 0; i < _points.size(); ++i) {
            if (v.front[i]) {
                const double q = std::hypot(v.x[i] - x, v.y[i] - y);
                if (q <= radius) {
                    found.push_back( std::make_pair( q, (int)i ) );
                }
            }
        }
    } else {
        for (size_t i = 0; i < _edges.size(); ++i) {
            const Edge& e = _edges[i];
            if (!v.front[e.a] || !v.front[e.b]) {
                continue;
            }
            const double ax = v.x[e.a], ay = v.y[e.a], ex = v.x[e.b] - ax, ey = v.y[e.b] - ay, l = ex * ex + ey * ey;
            const double u = l > 1e-12 ? std::max( 0., std::min( 1., ( (x - ax) * ex + (y - ay) * ey ) / l ) ) : 0.;
            const double q = std::hypot(ax + u * ex - x, ay + u * ey - y);
            if (q <= radius) {
                found.push_back( std::make_pair( q, (int)i ) );
            }
        }
    }
    std::sort( found.begin(), found.end() );
    for (const std::pair<double, int>& c : found) {
        Vec3 p;
        if (mode == eSnapVertex) {
            p = _points[c.second];
        } else {
            // where the edge comes closest to the ray
            const Vec3 a = _points[_edges[c.second].a], e = _points[_edges[c.second].b] - a, w = a - o;
            const double ee = dot(e, e), ed = dot(e, d), den = ee - ed * ed;
            const double u = den > 1e-12 * ee ? ( ed * dot(d, w) - dot(e, w) ) / den : 0.5;
            p = a + e * std::max( 0., std::min(1., u) );
        }
        if ( seen(v, p) ) {
            out->pos = p;
            out->normal = Vec3();
            out->face = -1;
            if (mode == eSnapEdge) {
                out->a = _points[_edges[c.second].a];
                out->b = _points[_edges[c.second].b];
            }

            return true;
        }
    }

    return false;
}

void
SurveyGeo::wireframe(const View& v, bool hidden, size_t maxEdges, std::vector<float>* lines) const
{
    lines->clear();
    const bool all = _edges.size() <= maxEdges;
    for (const Edge& e : _edges) {
        if (!v.front[e.a] && !v.front[e.b]) {
            continue;
        }
        if (!all && !e.sharp) {
            // outline: one face towards the camera, the other away
            const Vec3 to = v.parallel ? v.dir : _points[e.a] - v.eye;
            if (dot(_normal[e.f0], to) * dot(_normal[e.f1], to) > 0) {
                continue;
            }
        }
        // in pieces: the lens bends them, and a part can be hidden or behind the camera
        const bool whole = v.front[e.a] && v.front[e.b];
        const double px = whole ? std::hypot(v.x[e.b] - v.x[e.a], v.y[e.b] - v.y[e.a]) : 1e9;
        const int n = std::max( 1, (int)std::min(32., px / 24.) );
        const Vec3 a = _points[e.a], d = _points[e.b] - a;
        double x0 = v.x[e.a], y0 = v.y[e.a];
        bool ok0 = v.front[e.a];
        for (int i = 1; i <= n; ++i) {
            double x1 = v.x[e.b], y1 = v.y[e.b];
            bool ok1 = v.front[e.b];
            if (i < n) {
                ok1 = v.screen(a + d * ( (double)i / n ), &x1, &y1) && std::isfinite(x1) && std::isfinite(y1);
            }
            if ( ok0 && ok1 && ( !hidden || seen(v, a + d * ( (i - 0.5) / n ) ) ) ) {
                const float s[4] = { (float)x0, (float)y0, (float)x1, (float)y1 };
                lines->insert(lines->end(), s, s + 4);
            }
            x0 = x1;
            y0 = y1;
            ok0 = ok1;
        }
    }
}

} // namespace Solv3D
