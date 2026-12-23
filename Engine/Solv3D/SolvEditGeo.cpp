/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvEditGeo.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <locale>
#include <map>
#include <sstream>

namespace Solv3D {

static const char* const kNames[4] = { "move", "extrude", "subdivide", "delete" };

std::string
idsToText(const std::vector<int>& ids)
{
    std::string s;
    for (size_t i = 0; i < ids.size();) {
        size_t j = i;
        while ( (j + 1 < ids.size()) && (ids[j + 1] == ids[j] + 1) ) {
            ++j;
        }
        if ( !s.empty() ) {
            s += ',';
        }
        s += std::to_string(ids[i]);
        if (j > i) {
            s += '-' + std::to_string(ids[j]);
        }
        i = j + 1;
    }

    return s;
}

std::vector<int>
idsFromText(const std::string& text)
{
    std::vector<int> ids;
    std::stringstream ss(text);
    std::string part;
    while ( std::getline(ss, part, ',') ) {
        char* end = 0;
        const long a = std::strtol(part.c_str(), &end, 10);
        if ( (end == part.c_str()) || (a < 0) || (a > 100000000) ) {
            continue;
        }
        long b = a;
        if (*end == '-') {
            const char* from = end + 1;
            b = std::strtol(from, &end, 10);
            if ( (end == from) || (b < a) || (b > 100000000) ) {
                continue;
            }
        }
        for (long i = a; i <= b; ++i) {
            ids.push_back( (int)i );
        }
    }
    std::sort( ids.begin(), ids.end() );
    ids.erase( std::unique( ids.begin(), ids.end() ), ids.end() );

    return ids;
}

std::string
editsToText(const std::vector<GeoEdit>& edits)
{
    std::stringstream ss;
    ss.imbue( std::locale::classic() );
    ss.precision(10);
    for (const GeoEdit& e : edits) {
        ss << kNames[e.kind] << ' ' << e.path;
        if (e.kind == GeoEdit::eMove) {
            ss << ' ' << e.soft;
            for (double v : e.m) {
                ss << ' ' << v;
            }
        }
        ss << ' ' << idsToText(e.ids) << '\n';
    }

    return ss.str();
}

std::vector<GeoEdit>
editsFromText(const std::string& text)
{
    std::vector<GeoEdit> out;
    std::stringstream lines(text);
    std::string line;
    while ( std::getline(lines, line) ) {
        std::stringstream ss(line);
        ss.imbue( std::locale::classic() );
        std::string name, ids;
        GeoEdit e;
        if ( !(ss >> name >> e.path) ) {
            continue;
        }
        int k = 0;
        while ( (k < 4) && (name != kNames[k]) ) {
            ++k;
        }
        if (k == 4) {
            continue;
        }
        e.kind = (GeoEdit::Kind)k;
        bool ok = true;
        if (e.kind == GeoEdit::eMove) {
            ok = (bool)(ss >> e.soft);
            for (int i = 0; ok && i < 12; ++i) {
                ok = (ss >> e.m[i]) && std::isfinite(e.m[i]);
            }
        }
        if ( !ok || !(ss >> ids) ) {
            continue;
        }
        e.ids = idsFromText(ids);
        if ( !e.ids.empty() ) {
            out.push_back(e);
        }
    }

    return out;
}

bool
mergeMoves(const GeoEdit& a,
           const GeoEdit& b,
           GeoEdit* out)
{
    // (with a soft radius the followers depend on where the points are: kept as two steps)
    if ( (a.kind != GeoEdit::eMove) || (b.kind != GeoEdit::eMove) || (a.path != b.path) || (a.soft != 0.) || (b.soft != 0.) || (a.ids != b.ids) ) {
        return false;
    }
    GeoEdit r = a;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) {
            double v = (j == 3) ? b.m[i * 4 + 3] : 0.;
            for (int k = 0; k < 3; ++k) {
                v += b.m[i * 4 + k] * a.m[k * 4 + j];
            }
            r.m[i * 4 + j] = v;
        }
    }
    *out = r;

    return true;
}

static Vec3
moved(const double* m,
      const Vec3& p)
{
    return Vec3(m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7], m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]);
}

// first corner of every face, and the end
static std::vector<int>
faceStarts(const Mesh& m)
{
    std::vector<int> s(m.faceVertexCounts.size() + 1, 0);
    for (size_t i = 0; i < m.faceVertexCounts.size(); ++i) {
        s[i + 1] = s[i] + m.faceVertexCounts[i];
    }

    return s;
}

std::vector<int>
pointsOfFaces(const Mesh& m,
              const std::vector<int>& faces)
{
    const std::vector<int> start = faceStarts(m);
    std::vector<int> out;
    for (int f : faces) {
        if ( (f < 0) || ( f >= (int)m.faceVertexCounts.size() ) ) {
            continue;
        }
        out.insert(out.end(), m.faceVertexIndices.begin() + start[f], m.faceVertexIndices.begin() + start[f + 1]);
    }
    std::sort( out.begin(), out.end() );
    out.erase( std::unique( out.begin(), out.end() ), out.end() );

    return out;
}

typedef std::pair<int, int> Side; // edge in the direction of its face

static Side
unordered(int a,
          int b)
{
    return a < b ? Side(a, b) : Side(b, a);
}

static bool
extrude(Mesh* m,
        const std::vector<int>& faces)
{
    const std::vector<int> start = faceStarts(*m);
    const bool uv = m->st.size() == m->faceVertexIndices.size();
    // rim: sides that belong to one of the faces only
    std::map<Side, int> uses;
    for (int f : faces) {
        const int n = m->faceVertexCounts[f];
        for (int k = 0; k < n; ++k) {
            ++uses[unordered(m->faceVertexIndices[start[f] + k], m->faceVertexIndices[start[f] + (k + 1) % n])];
        }
    }
    // the faces get new points, shared between them
    std::map<int, int> copy;
    const size_t corners = m->faceVertexIndices.size();
    std::vector<int> sides;
    std::vector<Vec2> sideUv;
    for (int f : faces) {
        const int n = m->faceVertexCounts[f];
        std::vector<int> old( m->faceVertexIndices.begin() + start[f], m->faceVertexIndices.begin() + start[f + 1] );
        for (int k = 0; k < n; ++k) {
            const std::pair<std::map<int, int>::iterator, bool> it = copy.insert( std::make_pair( old[k], (int)m->points.size() ) );
            if (it.second) {
                const Vec3 p = m->points[old[k]];
                m->points.push_back(p);
                if ( !m->pointColors.empty() ) {
                    const Vec3 c = m->pointColors[old[k]];
                    m->pointColors.push_back(c);
                }
            }
            m->faceVertexIndices[start[f] + k] = it.first->second;
        }
        for (int k = 0; k < n; ++k) {
            const int a = old[k], b = old[(k + 1) % n];
            if (uses[unordered(a, b)] != 1) {
                continue;
            }
            sides.push_back(a); sides.push_back(b); sides.push_back(copy[b]); sides.push_back(copy[a]);
            if (uv) {
                const Vec2 ta = m->st[start[f] + k], tb = m->st[start[f] + (k + 1) % n];
                sideUv.push_back(ta); sideUv.push_back(tb); sideUv.push_back(tb); sideUv.push_back(ta);
            }
        }
    }
    m->faceVertexIndices.insert( m->faceVertexIndices.end(), sides.begin(), sides.end() );
    m->faceVertexCounts.insert(m->faceVertexCounts.end(), sides.size() / 4, 4);
    if (uv) {
        m->st.insert( m->st.end(), sideUv.begin(), sideUv.end() );
    }

    return m->faceVertexIndices.size() > corners;
}

static bool
subdivide(Mesh* m,
          const std::vector<int>& faces)
{
    const std::vector<int> start = faceStarts(*m);
    const bool uv = m->st.size() == m->faceVertexIndices.size();
    std::map<Side, int> middle;
    const auto addPoint = [&](const std::vector<int>& of) {
        Vec3 p, c;
        for (int i : of) {
            p = p + m->points[i];
            c = m->pointColors.empty() ? c : c + m->pointColors[i];
        }
        m->points.push_back( p * (1. / of.size()) );
        if ( !m->pointColors.empty() ) {
            m->pointColors.push_back( c * (1. / of.size()) );
        }

        return (int)m->points.size() - 1;
    };
    std::vector<bool> cut(m->faceVertexCounts.size(), false);
    for (int f : faces) {
        cut[f] = true;
        const int n = m->faceVertexCounts[f];
        for (int k = 0; k < n; ++k) {
            const int a = m->faceVertexIndices[start[f] + k], b = m->faceVertexIndices[start[f] + (k + 1) % n];
            if ( !middle.count( unordered(a, b) ) ) {
                std::vector<int> two(1, a);
                two.push_back(b);
                const int p = addPoint(two);
                middle[unordered(a, b)] = p;
            }
        }
    }
    std::vector<int> counts, idx, lateCounts, late;
    std::vector<Vec2> st, lateSt;
    const auto mid = [](const Vec2& a, const Vec2& b) {
        Vec2 r;
        r.x = 0.5 * (a.x + b.x);
        r.y = 0.5 * (a.y + b.y);

        return r;
    };
    for (size_t f = 0; f < m->faceVertexCounts.size(); ++f) {
        const int n = m->faceVertexCounts[f];
        const int* v = &m->faceVertexIndices[start[f]];
        const Vec2* t = uv ? &m->st[start[f]] : 0;
        if (!cut[f]) {
            // a neighbour takes the new points of the shared sides, so that no gap opens
            int c = 0;
            for (int k = 0; k < n; ++k) {
                idx.push_back(v[k]);
                ++c;
                if (uv) {
                    st.push_back(t[k]);
                }
                const std::map<Side, int>::const_iterator it = middle.find( unordered(v[k], v[(k + 1) % n]) );
                if ( it != middle.end() ) {
                    idx.push_back(it->second);
                    ++c;
                    if (uv) {
                        st.push_back( mid(t[k], t[(k + 1) % n]) );
                    }
                }
            }
            counts.push_back(c);
            continue;
        }
        const std::vector<int> all(v, v + n);
        const int centre = addPoint(all);
        Vec2 tc;
        for (int k = 0; uv && k < n; ++k) {
            tc.x += t[k].x / n;
            tc.y += t[k].y / n;
        }
        for (int k = 0; k < n; ++k) {
            const int prev = (k + n - 1) % n, next = (k + 1) % n;
            const int quad[4] = { all[k], middle[unordered(all[k], all[next])], centre, middle[unordered(all[prev], all[k])] };
            std::vector<int>& to = k == 0 ? idx : late;
            to.insert(to.end(), quad, quad + 4);
            (k == 0 ? counts : lateCounts).push_back(4);
            if (uv) {
                const Vec2 q[4] = { t[k], mid(t[k], t[next]), tc, mid(t[prev], t[k]) };
                std::vector<Vec2>& ts = k == 0 ? st : lateSt;
                ts.insert(ts.end(), q, q + 4);
            }
        }
    }
    counts.insert( counts.end(), lateCounts.begin(), lateCounts.end() );
    idx.insert( idx.end(), late.begin(), late.end() );
    st.insert( st.end(), lateSt.begin(), lateSt.end() );
    m->faceVertexCounts.swap(counts);
    m->faceVertexIndices.swap(idx);
    if (uv) {
        m->st.swap(st);
    }

    return true;
}

static bool
removeFaces(Mesh* m,
            const std::vector<int>& faces)
{
    const std::vector<int> start = faceStarts(*m);
    const bool uv = m->st.size() == m->faceVertexIndices.size(), nr = m->normals.size() == m->faceVertexIndices.size();
    std::vector<bool> gone(m->faceVertexCounts.size(), false);
    for (int f : faces) {
        gone[f] = true;
    }
    Mesh o;
    for (size_t f = 0; f < gone.size(); ++f) {
        if (gone[f]) {
            continue;
        }
        o.faceVertexCounts.push_back(m->faceVertexCounts[f]);
        for (int c = start[f]; c < start[f + 1]; ++c) {
            o.faceVertexIndices.push_back(m->faceVertexIndices[c]);
            if (uv) {
                o.st.push_back(m->st[c]);
            }
            if (nr) {
                o.normals.push_back(m->normals[c]);
            }
        }
    }
    // (points without faces stay: the numbers of the others do not change)
    m->faceVertexCounts.swap(o.faceVertexCounts);
    m->faceVertexIndices.swap(o.faceVertexIndices);
    if (uv) {
        m->st.swap(o.st);
    }
    if (nr) {
        m->normals.swap(o.normals);
    }

    return true;
}

bool
applyEdit(const GeoEdit& e,
          Mesh* m)
{
    const int count = (e.kind == GeoEdit::eMove) ? (int)m->points.size() : (int)m->faceVertexCounts.size();
    std::vector<int> ids;
    for (int i : e.ids) {
        if ( (i >= 0) && (i < count) ) {
            ids.push_back(i);
        }
    }
    if ( ids.empty() ) {
        return false;
    }
    switch (e.kind) {
    case GeoEdit::eExtrude:

        return extrude(m, ids);
    case GeoEdit::eSubdivide:

        return subdivide(m, ids);
    case GeoEdit::eDelete:

        return removeFaces(m, ids);
    default:
        break;
    }
    if (e.soft > 0.) {
        // nearest chosen point, through a grid with cells of the radius
        struct Cell { long long x, y, z; bool operator<(const Cell& o) const { return x != o.x ? x < o.x : (y != o.y ? y < o.y : z < o.z); } };
        const auto cellOf = [&](const Vec3& p) {
            const Cell c = { (long long)std::floor(p.x / e.soft), (long long)std::floor(p.y / e.soft), (long long)std::floor(p.z / e.soft) };

            return c;
        };
        std::map<Cell, std::vector<Vec3> > grid;
        std::vector<bool> chosen(m->points.size(), false);
        for (int i : ids) {
            chosen[i] = true;
            grid[cellOf(m->points[i])].push_back(m->points[i]);
        }
        for (size_t i = 0; i < m->points.size(); ++i) {
            const Vec3 p = m->points[i];
            double w = 1.;
            if (!chosen[i]) {
                const Cell c = cellOf(p);
                double best = e.soft * e.soft;
                for (long long x = c.x - 1; x <= c.x + 1; ++x) {
                    for (long long y = c.y - 1; y <= c.y + 1; ++y) {
                        for (long long z = c.z - 1; z <= c.z + 1; ++z) {
                            const Cell q = { x, y, z };
                            const std::map<Cell, std::vector<Vec3> >::const_iterator it = grid.find(q);
                            if ( it == grid.end() ) {
                                continue;
                            }
                            for (const Vec3& s : it->second) {
                                best = std::min( best, dot(s - p, s - p) );
                            }
                        }
                    }
                }
                const double u = 1. - std::sqrt(best) / e.soft;
                w = u * u * (3. - 2. * u);
            }
            if (w > 0.) {
                m->points[i] = p + (moved(e.m, p) - p) * w;
            }
        }

        return true;
    }
    for (int i : ids) {
        m->points[i] = moved(e.m, m->points[i]);
    }

    return true;
}
} // namespace Solv3D
