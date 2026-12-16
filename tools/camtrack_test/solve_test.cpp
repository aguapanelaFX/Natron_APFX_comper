// SOLVFX camera tracker — synthetic test of the solver.
// Random 3D scene, moving camera with a known focal length + lens distortion, tracks with
// limited life, pixel noise, a share of bad tracks (moving objects). Solves with unknown
// focal and compares with the truth (focal, path after similarity alignment, error).
// Build: g++ -O2 -std=c++17 -pthread -I../../Engine/Solv3D/CamTrack -I/usr/include/eigen3 solve_test.cpp
//        ../../Engine/Solv3D/CamTrack/SolvSolve.cpp ../../Engine/Solv3D/CamTrack/SolvTrack2D.cpp -lceres -lglog -o solve_test
// Args: frames focal_mm(36 mm back) k1 noise_px motion(0 dolly / 1 orbit / 2 pan-only) lens(0 none/1 solve) focal(0 unknown/1 varying)

#include "SolvSolve.h"

#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <random>
#include <chrono>
#include <functional>
#include <algorithm>

#include <Eigen/Dense>
#include <ceres/rotation.h>

using namespace SolvTrack;
typedef Eigen::Vector3d V3;
typedef Eigen::Matrix3d M3;

static M3 lookRot(const V3& C, const V3& target)
{
    // camera: x right, y down, z forward
    V3 z = (target - C).normalized();
    V3 upWorld(0, -1, 0);           // world y up = image y down
    V3 x = z.cross(upWorld).normalized() * -1.0;
    V3 y = z.cross(x);
    M3 R;
    R.row(0) = x;
    R.row(1) = y;
    R.row(2) = z;
    if (R.determinant() < 0) {
        R.row(0) *= -1;
    }

    return R;
}

int main(int argc, char** argv)
{
    const int N = argc > 1 ? atoi(argv[1]) : 100;
    const double focalMm = argc > 2 ? atof(argv[2]) : 32;
    const double k1 = argc > 3 ? atof(argv[3]) : -0.04;
    const double noise = argc > 4 ? atof(argv[4]) : 0.3;
    const int motion = argc > 5 ? atoi(argv[5]) : 0;
    const int lensSolve = argc > 6 ? atoi(argv[6]) : 1;
    const int focalVar = argc > 7 ? atoi(argv[7]) : 0;
    const int W = 1920, H = 1080;
    const double f = focalMm / 36.0 * W;
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> U(-1, 1);
    std::normal_distribution<double> G(0, noise);

    // scene: ground + walls + scattered points (units: cm)
    std::vector<V3> P;
    const int nScene = argc > 8 ? atoi(argv[8]) : 3000;
    for (int i = 0; i < nScene; ++i) {
        double r = (U(rng) + 1) * 0.5;
        if (r < 0.4) {
            P.push_back(V3(U(rng) * 800, -150, 400 + U(rng) * 700));               // ground (y = -150)
        } else if (r < 0.7) {
            P.push_back(V3(U(rng) * 800, -150 + (U(rng) + 1) * 300, 1100));         // back wall
        } else {
            P.push_back(V3(U(rng) * 600, -150 + (U(rng) + 1) * 200, 300 + (U(rng) + 1) * 500)); // props
        }
    }
    // camera path
    std::vector<M3> Rs(N);
    std::vector<V3> Cs(N);
    for (int t = 0; t < N; ++t) {
        double a = (double)t / std::max(1, N - 1);
        V3 C, target;
        if (motion == 0) {          // dolly + slight crane
            C = V3(-200 + 400 * a, 20 + 40 * a, 50 * a);
            target = V3(-50 + 100 * a, -20, 800);
        } else if (motion == 1) {   // orbit around the middle
            double ang = -0.5 + 1.0 * a;
            C = V3(700 * std::sin(ang), 60, 750 - 700 * std::cos(ang));
            target = V3(0, -50, 750);
        } else {                    // pan only (tripod)
            C = V3(0, 0, 0);
            target = V3(400 * std::sin(-0.4 + 0.8 * a), -30 + 40 * a, 800);
        }
        Cs[t] = C;
        Rs[t] = lookRot(C, target);
    }
    std::vector<double> fs(N, f);
    if (focalVar) {
        for (int t = 0; t < N; ++t) {
            fs[t] = f * (1.0 + 0.4 * t / std::max(1, N - 1));   // zoom in 40 %
        }
    }
    const double hw = W * 0.5;
    const double rsTrue = argc > 9 ? atof(argv[9]) : 0.0;
    const int rsMode = argc > 10 ? atoi(argv[10]) : 0;
    std::function<bool(int, const V3&, double*, double*)> proj;
    auto projBase = [&](const M3& R, const V3& C, double f, const V3& X, double* u, double* v) -> bool {
        V3 p = R * (X - C);
        if (p.z() < 1) {
            return false;
        }
        double xu = f * p.x() / p.z() / hw, yu = f * p.y() / p.z() / hw, xd = xu, yd = yu;
        for (int i = 0; i < 50; ++i) {
            double d = 1 + k1 * (xd * xd + yd * yd);
            xd = xu * d;
            yd = yu * d;
        }
        *u = W * 0.5 + xd * hw;
        *v = H * 0.5 + yd * hw;
        return true;
    };
    auto projRS = [&](int t, const V3& X, double* u, double* v) -> bool {
        if (!projBase(Rs[t], Cs[t], fs[t], X, u, v)) return false;
        if (rsTrue > 0) {
            for (int it = 0; it < 3; ++it) {
                int nb = t + (*v >= H * 0.5 ? 1 : -1);
                if (nb < 0 || nb >= N) break;
                double tau = rsTrue * std::fabs(*v / H - 0.5);
                Eigen::Quaterniond q0(Rs[t]), q1(Rs[nb]);
                M3 R = q0.slerp(tau, q1).toRotationMatrix();
                V3 C = Cs[t] + tau * (Cs[nb] - Cs[t]);
                if (!projBase(R, C, fs[t], X, u, v)) return false;
            }
        }
        return *u > 10 && *v > 10 && *u < W - 10 && *v < H - 10;
    };
    auto projOld = [&](int t, const V3& X, double* u, double* v) -> bool {
        V3 p = Rs[t] * (X - Cs[t]);
        if (p.z() < 1) {
            return false;
        }
        // division model: undistorted = distorted / (1 + k1 r_d^2), solved for the distorted point
        double xu = fs[t] * p.x() / p.z() / hw, yu = fs[t] * p.y() / p.z() / hw, xd = xu, yd = yu;
        for (int i = 0; i < 50; ++i) {
            double d = 1 + k1 * (xd * xd + yd * yd);
            xd = xu * d;
            yd = yu * d;
        }
        *u = W * 0.5 + xd * hw;
        *v = H * 0.5 + yd * hw;

        return *u > 10 && *v > 10 && *u < W - 10 && *v < H - 10;
    };
    (void)projOld;
    proj = projRS;
    TrackSet set;
    set.width = W;
    set.height = H;
    std::uniform_int_distribution<int> life(8, 60);
    int nBad = 0;
    for (size_t i = 0; i < P.size(); ++i) {
        int start = (int)( (U(rng) + 1) * 0.5 * N );
        int len = life(rng);
        bool bad = (U(rng) + 1) * 0.5 < 0.05;   // 5 % tracks on moving objects
        Track tr;
        tr.type = eTrackAuto;
        for (int t = start; t < std::min(N, start + len); ++t) {
            V3 X = P[i];
            if (bad) {
                X += V3(3.0 * (t - start), 0, 0);   // moving 3 cm / frame
            }
            double u, v;
            if ( !proj(t, X, &u, &v) ) {
                if ( !tr.markers.empty() ) {
                    break;
                }
                continue;
            }
            Marker m;
            m.x = u + G(rng);
            m.y = v + G(rng);
            tr.markers[t] = m;
        }
        if (tr.markers.size() >= 4) {
            Track& t = set.add(eTrackAuto);
            t.markers = tr.markers;
            nBad += bad;
        }
    }
    printf("scene: %zu tracks (%d bad), %d frames, focal %.1f mm (%.0f px)%s, k1 %.3f, noise %.2f px, motion %s\n",
           set.tracks.size(), nBad, N, focalMm, f, focalVar ? " zooming +40%" : "", k1, noise,
           motion == 0 ? "dolly" : (motion == 1 ? "orbit" : "pan only"));

    SolveSettings s;
    s.focalMode = focalVar ? eFocalUnknownVarying : eFocalUnknownConstant;
    s.lens = lensSolve ? eLensSolve : eLensNone;
    s.motion = motion == 2 ? eMotionTripod : eMotionFree;
    s.rollingShutter = rsMode;
    s.readout = rsTrue;
    SolveResult r;
    auto t0 = std::chrono::steady_clock::now();
    bool ok = solveCamera(set, 0, N - 1, s, &r, ProgressFn());
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    printf("solve: %s - %s (%.2f s)\n", ok ? "ok" : "FAILED", r.message.c_str(), secs);
    if (!ok) {
        return 1;
    }
    // focal
    double fsum = 0, fmaxErr = 0;
    for (auto& kv : r.cams) {
        fsum += kv.second.f;
        fmaxErr = std::max(fmaxErr, std::fabs(kv.second.f - fs[kv.first]) / fs[kv.first]);
    }
    printf("focal: solved %.1f mm (true %.1f mm), worst frame focal error %.2f %%, k1 solved %.4f (true %.4f)\n",
           fsum / r.cams.size() / W * 36.0, focalMm, 100 * fmaxErr, r.k1, k1);
    // path: similarity alignment (Umeyama) of the camera centres
    if (motion != 2) {
        std::vector<V3> a, b;
        for (auto& kv : r.cams) {
            a.push_back( V3(kv.second.C[0], kv.second.C[1], kv.second.C[2]) );
            b.push_back(Cs[kv.first]);
        }
        Eigen::MatrixXd A(3, a.size()), B(3, b.size());
        for (size_t i = 0; i < a.size(); ++i) {
            A.col(i) = a[i];
            B.col(i) = b[i];
        }
        Eigen::Matrix4d T = Eigen::umeyama(A, B, true);
        double se = 0, pathLen = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            V3 p = (T * a[i].homogeneous()).head<3>();
            se += (p - b[i]).squaredNorm();
            if (i) {
                pathLen += (b[i] - b[i - 1]).norm();
            }
        }
        printf("camera path error after alignment: %.2f cm rms (path length %.0f cm)\n", std::sqrt(se / a.size()), pathLen);
    } else {
        // rotation error: relative rotations frame 0 -> t
        double worst = 0;
        auto first = r.cams.begin();
        double m0[9];
        ceres::AngleAxisToRotationMatrix(first->second.aa, m0);
        M3 R0s = Eigen::Map<M3>(m0);
        for (auto& kv : r.cams) {
            double m[9];
            ceres::AngleAxisToRotationMatrix(kv.second.aa, m);
            M3 Rs_t = Eigen::Map<M3>(m);
            M3 relS = Rs_t * R0s.transpose(), relT = Rs[kv.first] * Rs[first->first].transpose();
            Eigen::AngleAxisd d(relS * relT.transpose());
            worst = std::max(worst, std::fabs(d.angle()) * 180 / 3.14159265);
        }
        printf("worst rotation error: %.3f deg\n", worst);
    }
    int solvedBad = 0, solvedTracks = 0;
    for (const Track& t : set.tracks) {
        solvedTracks += t.solved;
    }
    (void)solvedBad;
    printf("frames solved %zu / %d, points %d, solve error %.3f px, readout %.3f (true %.3f)\n", r.cams.size(), N, solvedTracks, r.rms, r.readout, rsTrue);
    // host camera check: Euler XYZ (R = Rz Ry Rx) camera -> world, y up, looking down -Z
    {
        double worst = 0;
        for (auto& kv : r.cams) {
            double pos[3], rot[3];
            hostCamera(kv.second, pos, rot);
            const double d2r = 3.14159265358979 / 180;
            M3 Rx = Eigen::AngleAxisd(rot[0] * d2r, V3::UnitX()).toRotationMatrix();
            M3 Ry = Eigen::AngleAxisd(rot[1] * d2r, V3::UnitY()).toRotationMatrix();
            M3 Rz = Eigen::AngleAxisd(rot[2] * d2r, V3::UnitZ()).toRotationMatrix();
            M3 Rw = Rz * Ry * Rx;
            for (const Track& t : set.tracks) {
                if (!t.solved) continue;
                double u, v;
                SolveResult r0 = r; r0.k1 = r0.k2 = r0.lensCx = r0.lensCy = 0;
                if (!projectPoint(r0, kv.second, t.X, t.Y, t.Z, &u, &v)) continue;
                double hp[3];
                hostPoint(t.X, t.Y, t.Z, hp);
                V3 pc = Rw.transpose() * (V3(hp[0], hp[1], hp[2]) - V3(pos[0], pos[1], pos[2]));
                if (pc.z() >= 0) { worst = 1e9; continue; }
                double hu = W * 0.5 + kv.second.f * pc.x() / -pc.z();
                double hvUp = H * 0.5 + kv.second.f * pc.y() / -pc.z();
                worst = std::max(worst, std::hypot(hu - u, (H - hvUp) - v));
            }
        }
        printf("host camera conversion: worst reprojection difference %.2e px\n", worst);
    }
    // refine: delete tracks over 2 px (bad ones), refine
    {
        size_t before = set.tracks.size();
        int badLeft = 0;
        set.tracks.erase(std::remove_if(set.tracks.begin(), set.tracks.end(), [](const Track& t) { return !t.solved || t.rmsError > 2.0; }), set.tracks.end());
        (void)badLeft;
        auto r0 = std::chrono::steady_clock::now();
        bool ok2 = refineSolve(set, s, &r, ProgressFn());
        printf("refine after deleting %zu rejected tracks: %s - %s (%.2f s)\n", before - set.tracks.size(), ok2 ? "ok" : "FAILED",
               r.message.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - r0).count());
    }
    {
        // COLMAP export with a scene setup (rotation 30 deg around Y, scale 2, offset)
        const double a = 0.5235987756;
        double R9[9] = { std::cos(a), 0, std::sin(a), 0, 1, 0, -std::sin(a), 0, std::cos(a) }, T3[3] = { 10, -5, 3 };
        std::string msg;
        system("mkdir -p /tmp/colmap_test");
        writeColmap("/tmp/colmap_test", set, r, R9, 2.0, T3, "%04d.png", &msg);
        printf("%s\n", msg.c_str());
    }
    SolveResult b;
    printf("result serialize round trip: %s\n", (b.deserialize(r.serialize()) && b.cams.size() == r.cams.size()) ? "ok" : "FAILED");

    return 0;
}
