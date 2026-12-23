// SOLVFX camera tracker — synthetic test of the 2D tracking engine.
// Renders a textured plane seen through a moving perspective warp (known homography per
// frame), adds noise, auto tracks, and compares every marker with the ground truth.
// Build: g++ -O2 -std=c++14 -pthread -I../../Engine/Solv3D/CamTrack track2d_test.cpp ../../Engine/Solv3D/CamTrack/SolvTrack2D.cpp -o track2d_test

#include "SolvTrack2D.h"

#include <cstdio>
#include <cmath>
#include <random>
#include <algorithm>
#include <chrono>

using namespace SolvTrack;

struct H3 { double m[9]; };

static H3 mul(const H3& a, const H3& b)
{
    H3 r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r.m[i * 3 + j] = a.m[i * 3] * b.m[j] + a.m[i * 3 + 1] * b.m[3 + j] + a.m[i * 3 + 2] * b.m[6 + j];
        }
    }
    return r;
}

static H3 inv(const H3& a)
{
    const double* m = a.m;
    double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    H3 r;
    r.m[0] = (m[4] * m[8] - m[5] * m[7]) / det;
    r.m[1] = (m[2] * m[7] - m[1] * m[8]) / det;
    r.m[2] = (m[1] * m[5] - m[2] * m[4]) / det;
    r.m[3] = (m[5] * m[6] - m[3] * m[8]) / det;
    r.m[4] = (m[0] * m[8] - m[2] * m[6]) / det;
    r.m[5] = (m[2] * m[3] - m[0] * m[5]) / det;
    r.m[6] = (m[3] * m[7] - m[4] * m[6]) / det;
    r.m[7] = (m[1] * m[6] - m[0] * m[7]) / det;
    r.m[8] = (m[0] * m[4] - m[1] * m[3]) / det;
    return r;
}

static void apply(const H3& h, double x, double y, double* ox, double* oy)
{
    double w = h.m[6] * x + h.m[7] * y + h.m[8];
    *ox = (h.m[0] * x + h.m[1] * y + h.m[2]) / w;
    *oy = (h.m[3] * x + h.m[4] * y + h.m[5]) / w;
}

// homography: texture plane -> image for frame f
static double gSpeed = 1.0;
static H3 frameH(int f, int W, int H)
{
    double t = f * gSpeed;
    double ang = 0.004 * t;                 // slow roll
    double s = 1.0 + 0.004 * t;             // push in
    double tx = -2.5 * t, ty = 1.2 * t;     // pan
    double px = 0.00004 * std::sin(t * 0.05), py = 0.00003 * t / 40.0;  // perspective change
    double c = std::cos(ang) * s, sn = std::sin(ang) * s;
    // centre the warp on the frame centre
    H3 T1 = { { 1, 0, -W / 2.0, 0, 1, -H / 2.0, 0, 0, 1 } };
    H3 R = { { c, -sn, tx, sn, c, ty, px, py, 1 } };
    H3 T2 = { { 1, 0, W / 2.0, 0, 1, H / 2.0, 0, 0, 1 } };
    return mul(T2, mul(R, T1));
}

int main(int argc, char** argv)
{
    const int W = argc > 1 ? atoi(argv[1]) : 1280;
    const int H = argc > 2 ? atoi(argv[2]) : 720;
    const int N = argc > 3 ? atoi(argv[3]) : 60;
    const double noise = argc > 4 ? atof(argv[4]) : 0.01;
    gSpeed = argc > 5 ? atof(argv[5]) : 1.0;
    double renderSecs = 0;

    // texture: 2x the plate, random soft blobs + lines (corners everywhere)
    const int TW = W * 2, TH = H * 2;
    Image tex(TW, TH);
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> U(0, 1);
    for (float& v : tex.px) {
        v = 0.45f;
    }
    for (int k = 0; k < TW * TH / 900; ++k) {
        double cx = U(rng) * TW, cy = U(rng) * TH, r = 2 + U(rng) * 14, val = U(rng) * 0.8 - 0.4;
        bool square = U(rng) < 0.5;
        int x0 = std::max(0, (int)(cx - r - 2)), x1 = std::min(TW - 1, (int)(cx + r + 2));
        int y0 = std::max(0, (int)(cy - r - 2)), y1 = std::min(TH - 1, (int)(cy + r + 2));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                double d = square ? std::max(std::fabs(x - cx), std::fabs(y - cy)) : std::hypot(x - cx, y - cy);
                double a = std::min(1.0, std::max(0.0, r - d + 0.5));   // antialiased edge
                tex.at(x, y) += (float)(a * val);
            }
        }
    }
    // texture origin: plate pixel (x,y) at frame 0 <-> texture (x + W/2, y + H/2)
    H3 texToPlane = { { 1, 0, -W / 2.0, 0, 1, -H / 2.0, 0, 0, 1 } };

    std::vector<H3> Hs(N);
    for (int f = 0; f < N; ++f) {
        Hs[f] = mul(frameH(f, W, H), texToPlane);   // texture -> image
    }
    FrameFn frames = [&](int f, Image* out) {
        if (f < 0 || f >= N) {
            return false;
        }
        auto r0 = std::chrono::steady_clock::now();
        *out = Image(W, H);
        H3 inverse = inv(Hs[f]);
        std::mt19937 nr(1000 + f);
        std::normal_distribution<float> G(0.f, (float)noise);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                // 2x2 supersample
                float acc = 0;
                for (int sy = 0; sy < 2; ++sy) {
                    for (int sx = 0; sx < 2; ++sx) {
                        double tx, ty;
                        apply(inverse, x + 0.25 + 0.5 * sx, y + 0.25 + 0.5 * sy, &tx, &ty);
                        acc += sample(tex, (float)tx, (float)ty);
                    }
                }
                out->at(x, y) = acc * 0.25f + G(nr);
            }
        }
        renderSecs += std::chrono::duration<double>(std::chrono::steady_clock::now() - r0).count();
        return true;
    };

    // all frames rendered first, so that only the tracking is timed
    std::vector<Image> shot(N);
    parallelFor(N, [&](int f) { frames(f, &shot[f]); });
    renderSecs = 0;
    FrameFn ready = [&](int f, Image* out) {
        *out = shot[f];

        return true;
    };
    TrackSettings s;
#ifdef OPTS
    OPTS
#endif
    TrackSet set;
    Tracker2D tr(s);
    auto t0 = std::chrono::steady_clock::now();
    tr.autoTrack(set, 0, N - 1, ready, MaskFn(), ProgressFn());
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    std::vector<double> errs;
    double sumLen = 0;
    int bad = 0;
    for (const Track& t : set.tracks) {
        sumLen += t.length();
        // ground truth = the texture point this track stays on (average over its markers)
        double u = 0, v = 0;
        for (const auto& kv : t.markers) {
            double a, b;
            apply(inv(Hs[kv.first]), kv.second.x, kv.second.y, &a, &b);
            u += a / t.length();
            v += b / t.length();
        }
        for (const auto& kv : t.markers) {
            double gx, gy;
            apply(Hs[kv.first], u, v, &gx, &gy);
            double e = std::hypot(kv.second.x - gx, kv.second.y - gy);
            errs.push_back(e);
            if (e > 2) {
                ++bad;
            }
        }
    }
    std::sort(errs.begin(), errs.end());
    double mean = 0;
    for (double e : errs) {
        mean += e;
    }
    mean /= std::max<size_t>(1, errs.size());
    printf("plate %dx%d, %d frames, noise %.3f\n", W, H, N, noise);
    printf("tracks %zu, markers %zu, avg length %.1f, live on last frame %d\n", set.tracks.size(), errs.size(),
           sumLen / std::max<size_t>(1, set.tracks.size()), set.countOn(N - 1));
    printf("distance to ground truth (px): mean %.3f  median %.3f  p95 %.3f  max %.3f  (>2px: %d)\n", mean,
           errs.empty() ? 0 : errs[errs.size() / 2], errs.empty() ? 0 : errs[errs.size() * 95 / 100],
           errs.empty() ? 0 : errs.back(), bad);
    printf("speed x%.1f, tracking time %.2f s (%.1f ms / frame, test render excluded)\n", gSpeed, secs - renderSecs, 1000 * (secs - renderSecs) / N);

    // serialize round trip
    TrackSet b;
    bool ok = b.deserialize(set.serialize()) && b.tracks.size() == set.tracks.size();
    printf("serialize round trip: %s\n", ok ? "ok" : "FAILED");
    return 0;
}
