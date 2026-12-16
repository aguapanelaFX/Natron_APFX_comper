// SOLVFX camera tracker — synthetic test of lens from straight lines (division model).
#include "SolvSolve.h"
#include <cstdio>
#include <cmath>
#include <random>
using namespace SolvTrack;
int main(int argc, char** argv)
{
    const double k1 = argc > 1 ? atof(argv[1]) : -0.06, k2 = argc > 2 ? atof(argv[2]) : 0.0;
    const int W = 1920, H = 1080, nLines = argc > 3 ? atoi(argv[3]) : 6;
    const double hw = W * 0.5;
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> U(-1, 1);
    std::normal_distribution<double> G(0, 0.3);
    std::vector<std::vector<std::pair<double, double> > > lines;
    for (int l = 0; l < nLines; ++l) {
        // straight line in undistorted normalised coords, near the edges (where distortion shows)
        double a = U(rng) * 3.14159, off = 0.35 + 0.15 * U(rng);
        double nx = std::cos(a), ny = std::sin(a);
        std::vector<std::pair<double, double> > pts;
        for (int i = 0; i < 7; ++i) {
            double t = -0.8 + 1.6 * i / 6.0;
            double xu = nx * off - ny * t, yu = ny * off + nx * t;
            double xd = xu, yd = yu;
            for (int it = 0; it < 60; ++it) {
                double r2 = xd * xd + yd * yd, d = 1 + k1 * r2 + k2 * r2 * r2;
                xd = xu * d;
                yd = yu * d;
            }
            double u = W * 0.5 + xd * hw + G(rng), v = H * 0.5 + yd * hw + G(rng);
            if (u > 0 && v > 0 && u < W && v < H) pts.push_back(std::make_pair(u, v));
        }
        lines.push_back(pts);
    }
    LensLinesResult r;
    bool ok = lensFromLines(lines, W, H, true, false, &r);
    printf("%s: %s (true k1 %.4f k2 %.4f)\n", ok ? "ok" : "FAILED", r.message.c_str(), k1, k2);
    return 0;
}
