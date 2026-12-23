// SOLVFX camera tracker: line up of a frame from points and lines, random cameras around a box
// Build: g++ -O2 -std=c++17 -pthread -I../../Engine/Solv3D/CamTrack -I/usr/include/eigen3 lineup_test.cpp ../../Engine/Solv3D/CamTrack/*.cpp -lceres -lglog
#include "SolvSolve.h"
#include <Eigen/Dense>
#include <chrono>
#include <cstdio>
#include <random>
using namespace SolvTrack; typedef Eigen::Vector3d V; typedef Eigen::Matrix3d M;
int main()
{
    struct Case { const char* name; int points, lines; bool known; double k1, limit; int minOk; }; int bad = 0;
    const Case cs[] = { { "4 lines, focal known", 0, 4, true, 0, 25, 34 }, { "6 lines, focal known", 0, 6, true, 0, 15, 39 }, { "2 points + 3 lines, known", 2, 3, true, 0, 12, 38 }, { "9 lines, focal unknown", 0, 9, false, 0, 40, 36 }, { "4 points + 5 lines, unknown, lens", 4, 5, false, -.08, 40, 37 } };
    for (const Case& c : cs) {
        std::mt19937 g(7); std::uniform_real_distribution<double> u(-1, 1); std::normal_distribution<double> no(0, .3); int ok = 0, tried = 0; std::vector<double> err; double ms = 0;
        while (tried < 40) {
            const V eye(600 * u(g), 150 + 200 * std::fabs(u(g)), 500 + 300 * u(g)), at(30 * u(g), 50 + 30 * u(g), 30 * u(g)); const double f = 1400 + 500 * u(g); const double roll = .15 * u(g);
            const auto S = [](const V& p) { return V(p.x(), -p.y(), -p.z()); }; const V z = (S(at) - S(eye)).normalized(), x0 = V(0, 1, 0).cross(z).normalized(), y0 = z.cross(x0); M R; R.row(0) = std::cos(roll) * x0 + std::sin(roll) * y0; R.row(1) = -std::sin(roll) * x0 + std::cos(roll) * y0; R.row(2) = z;
            SolveResult t; t.width = 1920; t.height = 1080; t.k1 = c.k1; const auto pr = [&](const V& w, double* q) { const V p = R * (S(w) - S(eye)); SolvedCamera k; k.f = f; return p.z() > 1 && projectPoint(t, k, p.x(), p.y(), p.z(), q, q + 1) && std::isfinite(q[0] + q[1]) && q[0] > 0 && q[1] > 0 && q[0] < 1920 && q[1] < 1080; };
            std::vector<V> cor; for (int i = 0; i < 8; ++i) cor.push_back( V(i & 1 ? 120 : -120, i & 2 ? 110 : 0, i & 4 ? 90 : -90) ); std::vector<std::pair<V, V>> ed; for (int i = 0; i < 8; ++i) for (int j = 0; j < 3; ++j) if (!(i >> j & 1)) ed.push_back({ cor[i], cor[i | 1 << j] }); std::shuffle(ed.begin(), ed.end(), g); std::shuffle(cor.begin(), cor.end(), g);
            TrackSet set; set.width = 1920; set.height = 1080; std::vector<SurveyPoint> sv; std::vector<SurveyLine> ln;
            for (const V& p : cor) { double q[2]; if ((int)sv.size() < c.points && pr(p, q)) { Track& k = set.add(eTrackUser); Marker m; m.x = q[0] + no(g); m.y = q[1] + no(g); k.markers[5] = m; SurveyPoint s; s.track = k.id; s.X = p.x(); s.Y = p.y(); s.Z = p.z(); sv.push_back(s); } }
            for (auto& e : ed) { double a[2], b[2]; const V p = e.first + .2 * (e.second - e.first), q = e.first + .85 * (e.second - e.first); if ((int)ln.size() >= c.lines || !pr(p, a) || !pr(q, b) || std::hypot(a[0] - b[0], a[1] - b[1]) < 60) continue; SurveyLine l; l.frame = 5; l.matched = true; l.u0 = a[0] + no(g); l.v0 = a[1] + no(g); l.u1 = b[0] + no(g); l.v1 = b[1] + no(g); for (int i = 0; i < 3; ++i) { l.A[i] = e.first[i]; l.B[i] = e.second[i]; } ln.push_back(l); }
            if ((int)sv.size() < c.points || (int)ln.size() < c.lines) continue; ++tried;
            SolveSettings s; s.focalMode = c.known ? eFocalKnown : eFocalUnknownConstant; s.focalPx = f; if (c.k1 != 0) { s.lens = eLensKnown; s.k1 = c.k1; } SolveResult r; const auto t0 = std::chrono::steady_clock::now(); const bool got = lineUpFrame(set, 5, sv, ln, s, &r); ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            double d = 1e9; if (got) { double p[3], ro[3]; hostCamera(r.cams[5], p, ro); d = (V(p[0], p[1], p[2]) - eye).norm(); } err.push_back(d); ok += d < c.limit; if (tried == 40) printf("      %s\n", r.message.c_str());
        }
        std::sort(err.begin(), err.end()); const bool good = ok >= c.minOk; bad += !good; printf("%-36s %s %d / 40 within %.0f units, middle %.2f, 90 %% %.2f, %.0f ms each\n", c.name, good ? "ok    " : "FAILED", ok, c.limit, err[20], err[36], ms / 40);
    }
    { TrackSet set; set.width = 1920; set.height = 1080; SolveResult r; SolveSettings s; const bool k = lineUpFrame(set, 1, {}, {}, s, &r); printf("nothing: %s\n", r.message.c_str()); bad += k; }
    printf(bad ? "%d failed\n" : "all passed\n", bad); return bad;
}
