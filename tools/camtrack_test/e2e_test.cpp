// SOLVFX camera tracker — whole chain on rendered frames: track, solve, re-track with the solve, refine.
// A textured room (floor, walls, boxes) seen by a moving camera with lens distortion, grain, a flicker and
// a moving object in front. Compares focal, lens and camera path with the truth.
// Build: g++ -O2 -std=c++17 -pthread -I../../Engine/Solv3D/CamTrack -I/usr/include/eigen3 e2e_test.cpp
//        ../../Engine/Solv3D/CamTrack/*.cpp -lceres -lglog -o e2e_test
// Args: width height frames focal_mm k1 grain motion(0 dolly, 1 handheld, 2 fast) occluder(0/1) known_focal(0/1)

#include "SolvSolve.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>

#include <Eigen/Dense>

using namespace SolvTrack;
typedef Eigen::Vector3d V3;
typedef Eigen::Matrix3d M3;

static Image texture(int seed)
{
    const int S = 2048;
    Image t(S, S);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> U(0, 1);
    for (float& v : t.px) {
        v = 0.35f;
    }
    for (int k = 0; k < 9000; ++k) {
        const double cx = U(rng) * S, cy = U(rng) * S, r = 2 + 22 * U(rng) * U(rng), val = 0.5 * (U(rng) - 0.5), a = U(rng) * 3.14, ca = std::cos(a), sa = std::sin(a);
        const bool box = U(rng) < 0.6;
        const int R = (int)(1.5 * r + 2);
        for (int y = std::max(0, (int)cy - R); y < std::min(S, (int)cy + R); ++y) {
            for (int x = std::max(0, (int)cx - R); x < std::min(S, (int)cx + R); ++x) {
                const double dx = x - cx, dy = y - cy, u = dx * ca + dy * sa, w = -dx * sa + dy * ca;
                const double d = box ? std::max(std::fabs(u), 1.6 * std::fabs(w)) : std::hypot(dx, dy);
                t.at(x, y) += (float)(std::min(1., std::max(0., r - d + 0.5)) * val);
            }
        }
    }
    return t;
}

struct Quad { V3 o, u, v, n; double lu, lv; int tex; };     // corner, unit axes, size

int main(int argc, char** argv)
{
    auto arg = [&](int i, double d) { return argc > i ? atof(argv[i]) : d; };
    const int W = (int)arg(1, 1280), H = (int)arg(2, 720), N = (int)arg(3, 60);
    const double mm = arg(4, 32), k1 = arg(5, -0.03), grain = arg(6, 0.02);
    const int motion = (int)arg(7, 0), occ = (int)arg(8, 1);
    const double f = mm / 36 * W, hw = W * 0.5;
    std::vector<Image> tex;
    for (int i = 0; i < 4; ++i) {
        tex.push_back( texture(10 + i) );
    }
    // y down, z forward (cm)
    std::vector<Quad> q;
    auto quad = [&](V3 o, V3 a, V3 b, int t) {
        Quad k;
        k.o = o;
        k.lu = a.norm();
        k.lv = b.norm();
        k.u = a / k.lu;
        k.v = b / k.lv;
        k.n = k.u.cross(k.v);
        k.tex = t;
        q.push_back(k);
    };
    quad(V3(-900, 150, -400), V3(1800, 0, 0), V3(0, 0, 1800), 0);           // floor
    quad(V3(-900, -500, 1300), V3(1800, 0, 0), V3(0, 650, 0), 1);           // back wall
    quad(V3(-700, -500, -400), V3(0, 0, 1700), V3(0, 650, 0), 2);           // left wall
    quad(V3(700, -500, -400), V3(0, 0, 1700), V3(0, 650, 0), 3);            // right wall
    quad(V3(-300, 0, 600), V3(180, 0, 60), V3(0, 150, 0), 2);               // boxes
    quad(V3(150, -60, 750), V3(220, 0, -80), V3(0, 210, 0), 1);
    quad(V3(-60, 40, 450), V3(120, 0, 0), V3(0, 110, 0), 3);
    std::vector<M3> R(N);
    std::vector<V3> C(N);
    std::mt19937 rng(4);
    std::normal_distribution<double> G(0, 1);
    double jx = 0, jy = 0, jz = 0;
    for (int t = 0; t < N; ++t) {
        const double a = N > 1 ? (double)t / (N - 1) : 0, sp = motion == 2 ? 2.2 : 1;
        C[t] = V3( (-140 + 280 * a) * sp, -20 + 30 * a, 120 * a * sp );
        double yaw = 0.18 * (0.5 - a) * sp, pitch = 0.03, roll = 0.02 * a;
        if (motion == 1) {
            jx = 0.8 * jx + 0.004 * G(rng);
            jy = 0.8 * jy + 0.004 * G(rng);
            jz = 0.8 * jz + 0.003 * G(rng);
            yaw += jx;
            pitch += jy;
            roll += jz;
            C[t] += V3(300 * jy, 300 * jx, 200 * jz);
        }
        R[t] = ( Eigen::AngleAxisd(roll, V3::UnitZ()) * Eigen::AngleAxisd(pitch, V3::UnitX()) * Eigen::AngleAxisd(yaw, V3::UnitY()) ).toRotationMatrix();
    }
    std::vector<Image> shot(N);
    parallelFor(N, [&](int t) {
        Image im(W, H);
        const M3 Rt = R[t].transpose();
        std::mt19937 nr(100 + t);
        std::normal_distribution<float> g(0.f, (float)grain);
        const double ox = W * (0.1 + 0.8 * t / N), oy = H * 0.62, light = 1 + 0.05 * std::sin(t * 0.9);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                double acc = 0;
                for (int s = 0; s < 4; ++s) {
                    const double px = x + 0.25 + 0.5 * (s & 1), py = y + 0.25 + 0.5 * (s >> 1);
                    if ( occ && (std::fabs(px - ox) < W * 0.05) && (py > oy - H * 0.3) ) {
                        // moving object with its own texture
                        acc += 0.1 + 0.8 * sample( tex[0], (float)(500 + px - ox), (float)(500 + py) );
                        continue;
                    }
                    const double xd = (px - W * 0.5) / hw, yd = (py - H * 0.5) / hw, d = 1 + k1 * (xd * xd + yd * yd);
                    const V3 dir = Rt * V3(xd / d * hw / f, yd / d * hw / f, 1);
                    double best = 1e18, val = 0.1;
                    for (const Quad& k : q) {
                        const double den = dir.dot(k.n);
                        if (std::fabs(den) < 1e-9) {
                            continue;
                        }
                        const double z = (k.o - C[t]).dot(k.n) / den;
                        if ( (z <= 1) || (z >= best) ) {
                            continue;
                        }
                        const V3 p = C[t] + z * dir - k.o;
                        const double a = p.dot(k.u), b = p.dot(k.v);
                        if ( (a < 0) || (b < 0) || (a > k.lu) || (b > k.lv) ) {
                            continue;
                        }
                        best = z;
                        val = sample( tex[k.tex], (float)std::fmod(a * 1.6 + 40, 2047.), (float)std::fmod(b * 1.6 + 40, 2047.) );
                    }
                    acc += val;
                }
                im.at(x, y) = (float)(acc * 0.25 * light) + g(nr);
            }
        }
        shot[t] = std::move(im);
    }, 2);
    FrameFn frames = [&](int t, Image* o) {
        *o = shot[t];

        return true;
    };
    typedef std::chrono::steady_clock Clock;
    auto secs = [](Clock::time_point a) { return std::chrono::duration<double>(Clock::now() - a).count(); };
    auto report = [&](const char* name, const SolveResult& r, double time) {
        Eigen::MatrixXd A(3, r.cams.size()), B(3, r.cams.size());
        int i = 0;
        double fs = 0;
        for (const auto& kv : r.cams) {
            A.col(i) = V3(kv.second.C[0], kv.second.C[1], kv.second.C[2]);
            B.col(i++) = C[kv.first];
            fs += kv.second.f / r.cams.size();
        }
        const Eigen::Matrix4d T = Eigen::umeyama(A, B, true);
        double se = 0;
        for (int k = 0; k < i; ++k) {
            se += ( (T * A.col(k).homogeneous()).head<3>() - B.col(k) ).squaredNorm();
        }
        printf("%-9s %3zu/%d frames, %4d points, error %.3f px, focal %+.3f %%, k1 %.4f (true %.4f), path %.3f cm  [%.2f s]\n", name,
               r.cams.size(), N, r.nPoints, r.rms, 100 * (fs / f - 1), r.k1, k1, std::sqrt(se / i), time);
    };
    TrackSettings ts;
#ifdef OPTS
    OPTS
#endif
    Tracker2D tr(ts);
    TrackSet set;
    auto t0 = Clock::now();
    tr.autoTrack(set, 0, N - 1, frames, MaskFn(), ProgressFn());
    double len = 0;
    for (const Track& t : set.tracks) {
        len += t.length();
    }
    printf("track     %zu tracks, average length %.1f  [%.2f s, %.1f ms / frame]\n", set.tracks.size(), len / std::max<size_t>(1, set.tracks.size()),
           secs(t0), 1000 * secs(t0) / N);
    SolveSettings ss;
    ss.lens = eLensSolve;
    if (arg(9, 0) > 0) {
        ss.focalMode = eFocalKnown;
        ss.focalPx = f;
    }
    SolveResult r;
    t0 = Clock::now();
    if ( !solveCamera(set, 0, N - 1, ss, &r, ProgressFn()) ) {
        printf("solve failed: %s\n", r.message.c_str());

        return 1;
    }
    report("solve", r, secs(t0));
#ifndef OLD
    t0 = Clock::now();
    PredictFn predict = [&](int i, int t, double* x, double* y) {
        const Track& k = set.tracks[i];

        return k.solved && projectPointAt(r, t, k.X, k.Y, k.Z, x, y);
    };
    RetrackStats st;
    tr.retrack(set, 0, N - 1, frames, MaskFn(), predict, 2.0, &st, ProgressFn());
    printf("re-track  %d refined, %d added, %d removed  [%.2f s]\n", st.refined, st.added, st.removed, secs(t0));
    t0 = Clock::now();
    refineSolve(set, ss, &r, ProgressFn());
    report("refine", r, secs(t0));
#endif

    return 0;
}
