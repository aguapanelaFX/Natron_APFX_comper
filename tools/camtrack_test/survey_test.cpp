// SOLVFX camera tracker: known points (survey) and lineup on synthetic shots
#include "SolvSolve.h"
#include <Eigen/Dense>
#include <cstdio>
#include <random>
using namespace SolvTrack; typedef Eigen::Vector3d V; typedef Eigen::Matrix3d M;
static const int W = 1920, H = 1080;
struct Shot { TrackSet set; std::vector<V> X; std::map<int, V> C; std::map<int, M> R; double f, k1; };
static Shot make(int frames, int n, double f, double k1, double noise, bool plane, unsigned seed, double move = 1.)
{
    Shot s; s.f = f; s.k1 = k1; s.set.width = W; s.set.height = H; std::mt19937 g(seed); std::uniform_real_distribution<double> u(-1, 1); std::normal_distribution<double> no(0, noise > 0 ? noise : 1e-12);
    for (int i = 0; i < n; ++i) { s.X.push_back( plane ? V(u(g) * 300, 0, u(g) * 200) : V(u(g) * 300, 100 + u(g) * 100, u(g) * 200) ); s.set.add(eTrackUser); }  // host axes, Y up
    SolveResult lens; lens.width = W; lens.height = H; lens.k1 = k1;
    for (int t = 1; t <= frames; ++t) {
        const double a = move * .25 * (t - 1) / std::max(1, frames - 1) + .3; const V c(900 * std::sin(a), 260 + 10 * std::sin(t * .3), 900 * std::cos(a)), z = (V(0, 80, 0) - c).normalized(), x = z.cross(V(0, 1, 0)).normalized(), y = z.cross(x);
        M R; R.row(0) = x; R.row(1) = y; R.row(2) = z; s.C[t] = c; s.R[t] = R;                                 // x right, y down, z forward, host world
        for (int i = 0; i < n; ++i) { const V p = R * (s.X[i] - c); if (p.z() < 1) continue; SolvedCamera cam; cam.f = f; double q[2]; if (!projectPoint(lens, cam, p.x(), p.y(), p.z(), q, q + 1)) continue; if (q[0] < 5 || q[1] < 5 || q[0] > W - 5 || q[1] > H - 5) continue; Marker m; m.x = q[0] + no(g); m.y = q[1] + no(g); s.set.tracks[i].markers[t] = m; }
    }
    return s;
}
static bool run(const char* name, Shot& s, int known, SolveSettings st, double tol, double wrongBy, double posLimit, double fLimit, bool presolve = false)
{
    std::vector<SurveyPoint> sv; for (int i = 0; i < known; ++i) { SurveyPoint p; p.track = s.set.tracks[i].id; p.X = s.X[i].x(); p.Y = s.X[i].y(); p.Z = s.X[i].z(); p.tolerance = tol; if (i == 0) p.X += wrongBy; sv.push_back(p); }
    SolveResult r; const int last = s.C.rbegin()->first; if (presolve) solveCamera(s.set, 1, last, st, &r, ProgressFn());
    const bool ok = solveSurvey(s.set, 1, last, sv, st, &r, ProgressFn()); double e = 0, turn = 0;
    for (auto& kv : r.cams) { double p[3], ro[3]; hostCamera(kv.second, p, ro); e = std::max( e, (V(p[0], p[1], p[2]) - s.C[kv.first]).norm() ); }
    const double fe = ok && !r.cams.empty() ? 100 * (r.cams.begin()->second.f / s.f - 1) : 99; const bool good = ok && (int)r.cams.size() == last && e < posLimit && std::fabs(fe) < fLimit;
    printf("%-34s %s  %zu/%d frames, camera within %.2f units, focal %+.3f %%, k1 %.4f (%.4f)\n      %s\n", name, good ? "ok    " : "FAILED", r.cams.size(), last, e, fe, r.k1, s.k1, r.message.c_str()); (void)turn; return good;
}
int main()
{
    int bad = 0; SolveSettings u, k; k.focalMode = eFocalKnown; k.focalPx = 1800; SolveSettings l = u; l.lens = eLensSolve;
    { Shot s = make(1, 4, 1800, 0, .2, false, 1); bad += !run("1 frame, 4 points, focal known", s, 4, k, 0, 0, 8, .01); }
    { Shot s = make(1, 6, 1800, 0, .2, false, 2); bad += !run("1 frame, 6 points, focal unknown", s, 6, u, 0, 0, 12, 2); }
    { Shot s = make(1, 8, 1300, 0, .2, true, 3); bad += !run("1 frame, 8 on a plane, unknown", s, 8, u, 0, 0, 25, 3); }
    { Shot s = make(1, 20, 1800, -.08, .2, false, 4); bad += !run("1 frame, 20 points, lens too", s, 20, l, 0, 0, 8, 1); }
    { Shot s = make(40, 7, 2400, 0, .2, false, 5); bad += !run("40 frames, 7 known points only", s, 7, u, 0, 0, 5, .5); }
    { Shot s = make(60, 150, 1800, -.04, .2, false, 6); bad += !run("60 frames, 150 tracks, 5 known", s, 5, l, 0, 0, 2, .2); }
    { Shot s = make(60, 150, 1800, 0, .2, false, 7); bad += !run("same, solved before, 3 known", s, 3, u, 0, 0, 2.5, .3, true); }
    { Shot s = make(60, 150, 1800, 0, .2, false, 8); bad += !run("approximate: one is 6 units off", s, 8, u, 5, 6, 10, .5); }
    { Shot s = make(60, 150, 1800, 0, .2, false, 9, .02); bad += !run("camera nearly still, 6 known", s, 6, u, 0, 0, 12, 1.5); }
    { Shot s = make(60, 150, 1800, 0, .2, false, 10); std::vector<SurveyPoint> v; for (int i = 0; i < 6; ++i) { SurveyPoint q; q.track = s.set.tracks[i].id; q.X = s.X[i].x() + (i == 2 ? 60 : 0); q.Y = s.X[i].y(); q.Z = s.X[i].z(); v.push_back(q); }
      SolveResult r; const bool ok = solveSurvey(s.set, 1, 60, v, u, &r, ProgressFn()); const bool named = !ok || r.message.find("check the position of track 3") != std::string::npos; printf("a typing mistake in track 3: %s\n      %s\n", named ? "named" : "FAILED", r.message.c_str()); bad += !named; }
    { Shot s = make(60, 150, 1800, 0, .2, false, 11); std::vector<SurveyPoint> v; for (int i = 0; i < 5; ++i) { SurveyPoint q; q.track = s.set.tracks[i].id; q.X = s.X[i].x(); q.Y = s.X[i].y(); q.Z = s.X[i].z(); v.push_back(q); }
      SolveResult r; solveSurvey(s.set, 1, 60, v, u, &r, ProgressFn()); const SolveResult a = r; const bool ok = solveSurvey(s.set, 1, 60, v, u, &r, ProgressFn()); double d = 0; for (auto& kv : r.cams) for (int i = 0; i < 3; ++i) d = std::max(d, std::fabs(kv.second.C[i] - a.cams.at(kv.first).C[i])); printf("refine stays on the survey: %s (moved %.3f)\n", ok && d < 1 ? "ok" : "FAILED", d); bad += !(ok && d < 1); }
    { Shot s = make(1, 3, 1800, 0, .2, false, 1); SolveResult r; std::vector<SurveyPoint> v(2); v[0].track = 1; v[1].track = 2; const bool ok = solveSurvey(s.set, 1, 1, v, k, &r, ProgressFn()); printf("too few points: %s (%s)\n", ok ? "FAILED" : "refused", r.message.c_str()); bad += ok; }
    printf(bad ? "%d failed\n" : "all passed\n", bad); return bad;
}
