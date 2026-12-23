// SOLVFX: checks of the EditGeo steps. g++ -std=c++17 -I<Engine/Solv3D> edit_test.cpp SolvEditGeo.cpp SolvScene.cpp -pthread
#include "SolvEditGeo.h"
#include <cstdio>
#include <cmath>
#include <map>
#include <random>
using namespace Solv3D;
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
static double volume(const Mesh& m) { std::vector<std::array<int, 3> > t, f; m.triangulate(&t, &f); double v = 0; for (auto& q : t) v += dot( m.points[q[0]], cross(m.points[q[1]], m.points[q[2]]) ) / 6.; return v; }
static double area(const Mesh& m) { std::vector<std::array<int, 3> > t, f; m.triangulate(&t, &f); double v = 0; for (auto& q : t) { Vec3 c = cross(m.points[q[1]] - m.points[q[0]], m.points[q[2]] - m.points[q[0]]); v += std::sqrt( dot(c, c) ) / 2; } return v; }
// closed: every side is used once in each direction
static bool closed(const Mesh& m) { std::map<std::pair<int, int>, int> e; int s = 0; for (int n : m.faceVertexCounts) { for (int k = 0; k < n; ++k) ++e[{ m.faceVertexIndices[s + k], m.faceVertexIndices[s + (k + 1) % n] }]; s += n; } for (auto& q : e) if (q.second != 1 || !e.count({ q.first.second, q.first.first })) return false; return true; }
static bool valid(const Mesh& m) { size_t s = 0; for (int n : m.faceVertexCounts) { if (n < 3) return false; s += n; } if (s != m.faceVertexIndices.size()) return false; for (int i : m.faceVertexIndices) if (i < 0 || i >= (int)m.points.size()) return false; return m.st.empty() || m.st.size() == s; }
static Mesh cube() { Mesh m; m.points = { {0,0,0},{1,0,0},{1,1,0},{0,1,0},{0,0,1},{1,0,1},{1,1,1},{0,1,1} }; m.faceVertexCounts.assign(6, 4); m.faceVertexIndices = { 4,5,6,7, 1,0,3,2, 5,1,2,6, 0,4,7,3, 7,6,2,3, 0,1,5,4 }; m.st.resize(24); return m; }
int main()
{
    CHECK( idsToText({0,1,2,5,7,8}) == "0-2,5,7-8" ); CHECK( idsFromText("7-8,0-2,5,5,x,-3,9-4") == (std::vector<int>{0,1,2,5,7,8}) );
    Mesh c = cube(); CHECK( std::fabs(volume(c) - 1) < 1e-12 ); CHECK( closed(c) );
    GeoEdit x; x.kind = GeoEdit::eExtrude; x.path = "/a"; x.ids = {0};
    CHECK( applyEdit(x, &c) ); CHECK( c.faceVertexCounts.size() == 10 ); CHECK( valid(c) ); CHECK( closed(c) ); CHECK( std::fabs(volume(c) - 1) < 1e-12 );
    GeoEdit mv; mv.path = "/a"; mv.ids = pointsOfFaces(c, {0}); mv.m[11] = 2.; applyEdit(mv, &c); CHECK( std::fabs(volume(c) - 3) < 1e-12 ); CHECK( closed(c) );
    // two neighbouring faces: no wall between them
    Mesh d = cube(); x.ids = {0, 2}; applyEdit(x, &d); CHECK( d.faceVertexCounts.size() == 6 + 6 ); CHECK( closed(d) );
    Mesh s = cube(); GeoEdit sb; sb.kind = GeoEdit::eSubdivide; sb.ids = {0}; applyEdit(sb, &s); CHECK( valid(s) ); CHECK( closed(s) ); CHECK( std::fabs(area(s) - 6) < 1e-12 ); CHECK( s.faceVertexCounts.size() == 9 );
    sb.ids = {0, 1, 2, 3, 4, 5}; Mesh a = cube(); applyEdit(sb, &a); CHECK( a.faceVertexCounts.size() == 24 ); CHECK( a.points.size() == 26 ); CHECK( closed(a) );
    GeoEdit dl; dl.kind = GeoEdit::eDelete; dl.ids = {1, 99}; Mesh e = cube(); applyEdit(dl, &e); CHECK( e.faceVertexCounts.size() == 5 ); CHECK( valid(e) );
    // text and merge
    GeoEdit m1 = mv, m2 = mv, m3; for (int i = 0; i < 12; ++i) { m1.m[i] = .1 * i - .37; m2.m[i] = 1.3 - .21 * i; } CHECK( mergeMoves(m1, m2, &m3) );
    Mesh p = cube(), q = cube(); m1.ids = m2.ids = m3.ids = {1, 2, 6}; applyEdit(m1, &p); applyEdit(m2, &p); applyEdit(m3, &q); double err = 0; for (int i = 0; i < 8; ++i) { Vec3 v = p.points[i] - q.points[i]; err = std::max( err, dot(v, v) ); } CHECK( err < 1e-20 );
    sb.path = dl.path = "/a/b"; std::vector<GeoEdit> l = { m1, x, sb, dl }, r = editsFromText( editsToText(l) + "move /b 1 2\nnonsense\n\ndelete /c \n" ); CHECK( r.size() == 4 ); CHECK( editsToText(r) == editsToText(l) );
    // soft: falls to nothing at the radius
    Mesh g = *makeCard(10, 10, 20, 20); GeoEdit so; so.soft = 2.; so.m[11] = 1.; so.ids = { (int)g.points.size() / 2 }; const Vec3 o = g.points[so.ids[0]]; const Mesh g0 = g; applyEdit(so, &g);
    for (size_t i = 0; i < g.points.size(); ++i) { const Vec3 w = g0.points[i] - o; const double dist = std::sqrt( dot(w, w) ), z = g.points[i].z; CHECK( z >= 0 && z <= 1 && (dist < 2. || z == 0.) && (dist > 1e-9 || z == 1.) ); }
    // random steps never break the mesh
    std::mt19937 rng(4); for (int t = 0; t < 400; ++t) { Mesh k = t & 1 ? cube() : *makeSphere(1, 6, 8); for (int n = 0; n < 8; ++n) { GeoEdit z; z.kind = (GeoEdit::Kind)(rng() % 4); z.soft = rng() % 3 ? 0. : .5; const int top = 1 + (int)(z.kind == GeoEdit::eMove ? k.points.size() : k.faceVertexCounts.size()); for (int i = 0; i < 5; ++i) z.ids.push_back(rng() % top); z.ids = idsFromText( idsToText(z.ids) ); applyEdit(z, &k); if (!valid(k)) { ++bad; printf("random %d broke\n", t); break; } if (k.faceVertexCounts.empty()) break; } }
    printf(bad ? "%d checks failed\n" : "all checks passed\n", bad); return bad != 0;
}
