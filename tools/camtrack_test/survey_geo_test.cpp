// SOLVFX camera tracker: survey points taken from a model (snap, project through the camera, line up, whole shot)
// Build: g++ -O2 -std=c++17 -pthread -I../.. -I../../Engine/Solv3D/CamTrack -I/usr/include/eigen3 survey_geo_test.cpp
//        ../../Engine/Solv3D/{SolvSurveyGeo,SolvScene}.cpp ../../Engine/Solv3D/CamTrack/*.cpp -lceres -lglog
#include "Engine/Solv3D/SolvSurveyGeo.h"
#include "SolvSolve.h"
#include <chrono>
#include <cstdio>
#include <random>
using namespace Solv3D; using namespace SolvTrack;
static int bad = 0; static void check(const char* n, bool ok, const char* f = "", double v = 0) { printf("%-52s %s ", n, ok ? "ok" : "FAILED"); printf(f, v); printf("\n"); bad += !ok; }
static double len(const Vec3& v) { return std::sqrt( dot(v, v) ); }
static SolvedCamera lookAt(Vec3 eye, Vec3 at, double f)
{   // solver axes: y down, z forward
    Vec3 e(eye.x, -eye.y, -eye.z), a(at.x, -at.y, -at.z), z = normalize(a - e), x = normalize( cross(Vec3(0, 1, 0), z) ), y = cross(z, x); double R[3][3] = { { x.x, x.y, x.z }, { y.x, y.y, y.z }, { z.x, z.y, z.z } };
    const double tr = R[0][0] + R[1][1] + R[2][2], an = std::acos( std::max( -1., std::min(1., (tr - 1) / 2) ) ), k = an < 1e-9 ? 0 : an / (2 * std::sin(an));
    SolvedCamera c; c.aa[0] = k * (R[2][1] - R[1][2]); c.aa[1] = k * (R[0][2] - R[2][0]); c.aa[2] = k * (R[1][0] - R[0][1]); c.C[0] = e.x; c.C[1] = e.y; c.C[2] = e.z; c.f = f; return c;
}
static SurveyGeo::View viewOf(const SurveyGeo& g, const SolveResult& r, int frame)
{
    SurveyGeo::View v; v.screen = [&r, frame](const Vec3& p, double* x, double* y) { return projectPointAt(r, frame, p.x, -p.y, -p.z, x, y); };
    double o[3], d[3]; cameraRay(r, frame, 960, 540, o, d); v.eye = Vec3(o[0], o[1], o[2]); g.setView(&v); return v;
}
int main()
{
    Scene sc; Prim& cube = sc.define("/model/box", PrimType::Mesh); cube.mesh = makeCube(200); cube.local = Mat4::trs( Vec3(20, 100, -10), Vec3(0, 25, 0), Vec3(1, 1, 1) );
    Prim& ground = sc.define("/model/ground", PrimType::Mesh); ground.mesh = makeCard(1200, 1200, 6, 6); ground.local = Mat4::rotateXYZ( Vec3(-90, 0, 0) );
    Prim& hid = sc.define("/model/hidden", PrimType::Mesh); hid.mesh = makeSphere(400); hid.visible = false;
    SurveyGeo g; check( "model built", g.build(sc, 2) && g.points().size() == cube.mesh->points.size() + ground.mesh->points.size() ); check( "same scene recognised", g.same(sc) );
    { Scene s2 = sc; s2.find("/model/box")->mesh = makeCube(200); check( "same after a rebuild of the mesh", g.same(s2) ); s2.find("/model/box")->local = Mat4(); check( "moved box noticed", !g.same(s2) ); }
    SolveResult r; r.ok = true; r.width = 1920; r.height = 1080; r.k1 = -.06; const int N = 50; for (int t = 1; t <= N; ++t) r.cams[t] = lookAt( Vec3(500 - 6 * t, 330 + t, 620), Vec3(0, 60, 0), 1700 );
    // ray and projection agree, also with a rolling shutter
    for (double ro : { 0., .8 }) { r.readout = ro; double worst = 0; for (int i = 0; i < 400; ++i) { const double u = 40 + (i * 97) % 1840, v = 30 + (i * 61) % 1020; double o[3], d[3], x, y; if (!cameraRay(r, 20, u, v, o, d)) { worst = 1e9; break; } const double t = 300 + i; projectPointAt(r, 20, o[0] + t * d[0], -(o[1] + t * d[1]), -(o[2] + t * d[2]), &x, &y); worst = std::max( worst, std::hypot(x - u, y - v) ); } check(ro ? "ray <-> projection, rolling shutter" : "ray <-> projection, lens", worst < .02, "(%.5f px)", worst); }
    r.readout = 0; SurveyGeo::View v = viewOf(g, r, 20); int vis = 0, wrong = 0, leak = 0; double ew = 0;
    for (size_t i = 0; i < g.points().size(); ++i) { const Vec3 p = g.points()[i]; double x, y, o[3], d[3]; if (!v.screen(p, &x, &y) || !std::isfinite(x + y) || x < 0 || y < 0 || x > 1920 || y > 1080) continue; const bool s = g.seen(v, p); cameraRay(r, 20, x + 3, y - 2, o, d); SurveyGeo::Hit h; const bool got = g.snap(SurveyGeo::eSnapVertex, v, Vec3(o[0], o[1], o[2]), Vec3(d[0], d[1], d[2]), x + 3, y - 2, 12, &h); if (s && (!got || len(h.pos - p) > 1e-9)) printf("      %zu (%.1f %.1f %.1f) at %.0f %.0f: %s (%.1f %.1f %.1f)\n", i, p.x, p.y, p.z, x, y, got ? "took" : "nothing", h.pos.x, h.pos.y, h.pos.z); if (s) { ++vis; wrong += !got || len(h.pos - p) > 1e-9; } else leak += got && len(h.pos - p) < 1e-9; }
    check("vertices: the visible one is taken", vis > 20 && !wrong, "(%.0f visible)", vis); check("vertices: hidden ones are not", !leak);
    { // the middle of a box edge that is visible, 4 px off
        int n = 0, off = 0; const Mat4 W = sc.worldMatrix("/model/box"); for (int i = 0; i < 8; ++i) for (int j = 0; j < 3; ++j) { if (i >> j & 1) continue; const auto c = [&](int q) { return W.point( Vec3( (q & 1 ? 100 : -100), (q & 2 ? 100 : -100), (q & 4 ? 100 : -100) ) ); }; const Vec3 p = c(i) * .6 + c(i | 1 << j) * .4; double x, y, o[3], d[3]; if (!g.seen(v, p) || !v.screen(p, &x, &y)) continue; cameraRay(r, 20, x + 1, y + 1, o, d); SurveyGeo::Hit h; if (!g.snap(SurveyGeo::eSnapEdge, v, Vec3(o[0], o[1], o[2]), Vec3(d[0], d[1], d[2]), x + 1, y + 1, 12, &h)) { ++off; continue; } ++n; ew = std::max( ew, len(h.pos - p) ); } check("edges: place along the edge", n >= 7 && !off && ew < 3, "(within %.2f units)", ew); }
    std::vector<float> all, front; g.wireframe(v, false, 100000, &all); g.wireframe(v, true, 100000, &front); check( "wireframe, hidden lines out", !front.empty() && front.size() < all.size(), "(%.0f %% stays)", 100. * front.size() / all.size() );
    // the whole way: 6 corners snapped, frame 20 lined up, other tracks projected on the model, shot solved with them
    std::mt19937 rng(3); std::normal_distribution<double> no(0, .25); std::uniform_real_distribution<double> un(0, 1); TrackSet set; set.width = 1920; set.height = 1080; std::vector<Vec3> truth;
    std::vector<SurveyPoint> sv; for (size_t i = 0; i < cube.mesh->points.size() && sv.size() < 6; ++i) { const Vec3 p = g.points()[i]; if (!g.seen(v, p)) continue; bool twice = false; for (const Vec3& q : truth) twice |= len(q - p) < 1; if (twice) continue; const int id = set.add(eTrackUser).id; truth.push_back(p); SurveyPoint s; s.track = id; s.X = p.x; s.Y = p.y; s.Z = p.z; sv.push_back(s); }
    while (truth.size() < 140) { double o[3], d[3]; cameraRay(r, 20, 60 + un(rng) * 1800, 60 + un(rng) * 960, o, d); SurveyGeo::Hit h; if (!g.raycast(Vec3(o[0], o[1], o[2]), Vec3(d[0], d[1], d[2]), &h)) continue; truth.push_back(h.pos); set.add(eTrackAuto); }
    for (int t = 1; t <= N; ++t) for (size_t i = 0; i < truth.size(); ++i) { double x, y; if (projectPointAt(r, t, truth[i].x, -truth[i].y, -truth[i].z, &x, &y) && x > 0 && y > 0 && x < 1920 && y < 1080) { Marker m; m.x = x + no(rng); m.y = y + no(rng); set.tracks[i].markers[t] = m; } }
    SolveSettings st; st.lens = eLensKnown; st.k1 = r.k1; SolveResult one; const bool lu = solveSurvey(set, 20, 20, sv, st, &one, ProgressFn()); const size_t corners = sv.size(); double e1 = 0; if (lu) for (int i = 0; i < 3; ++i) e1 += std::pow(one.cams[20].C[i] - r.cams[20].C[i], 2); check("line up from snapped corners", lu && corners >= 6 && std::sqrt(e1) < 15, "(camera off by %.2f units)", std::sqrt(e1)); printf("      %s\n", one.message.c_str());
    double worst = 0; int made = 0; if (lu) for (size_t i = corners; i < truth.size(); ++i) { auto m = set.tracks[i].markers.find(20); if (m == set.tracks[i].markers.end()) continue; double o[3], d[3]; SurveyGeo::Hit h; if (!cameraRay(one, 20, m->second.x, m->second.y, o, d) || !g.raycast(Vec3(o[0], o[1], o[2]), Vec3(d[0], d[1], d[2]), &h)) continue; ++made; worst = std::max( worst, len(h.pos - truth[i]) ); SurveyPoint s; s.track = set.tracks[i].id; s.X = h.pos.x; s.Y = h.pos.y; s.Z = h.pos.z; s.tolerance = 2 * len( h.pos - Vec3(o[0], o[1], o[2]) ) / one.cams[20].f; sv.push_back(s); }
    printf("      %d tracks projected, the worst %.2f units off\n", made, worst);
    const bool ok = solveSurvey(set, 1, N, sv, st, &one, ProgressFn()); double e = 0; if (ok) for (auto& kv : one.cams) { double q = 0; for (int i = 0; i < 3; ++i) q += std::pow(kv.second.C[i] - r.cams[kv.first].C[i], 2); e = std::max( e, std::sqrt(q) ); } check("whole shot on the model", ok && (int)one.cams.size() == N && e < 3, "(camera within %.2f units)", e); printf("      %s\n", one.message.c_str());
    { Scene b; b.define("/s", PrimType::Mesh).mesh = makeSphere(100, 500, 1000); SurveyGeo q; auto t0 = std::chrono::steady_clock::now(); q.build(b, 2); auto t1 = std::chrono::steady_clock::now(); SurveyGeo::View w = viewOf(q, r, 20); auto t2 = std::chrono::steady_clock::now(); std::vector<float> l; q.wireframe(w, true, 60000, &l); auto t3 = std::chrono::steady_clock::now(); const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); }; printf("500k faces: build %.0f ms, view %.0f ms, wireframe %.0f ms, %zu lines\n", ms(t0, t1), ms(t1, t2), ms(t2, t3), l.size() / 4); check("dense smooth model has an outline", l.size() > 400); }
    printf(bad ? "%d failed\n" : "all passed\n", bad); return bad;
}
