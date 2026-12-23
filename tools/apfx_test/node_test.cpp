// Compares nodes of two builds of the APFX plug-in file (reference, new) and times them. See run.sh
#include "minihost.h"
#include <chrono>
#include <cmath>
#include <functional>
#include <random>
using namespace mini;
static double ms(const std::function<void()>& f) { auto a = std::chrono::steady_clock::now(); f(); return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count(); }
static Img plate(int W, int H, unsigned seed) { Img i(W, H); std::mt19937 g(seed); std::uniform_real_distribution<float> u(0, 1); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { float* p = i.px(x, y); const float a = (std::hypot(x - W * .5f, y - H * .45f) < H * .4f) ? 1.f : .35f; p[0] = a * (.5f + .4f * std::sin(x * .02f) * std::cos(y * .03f)); p[1] = a * (float)x / W; p[2] = a * (float)y / H; p[3] = a; if (u(g) < .0004f) for (int c = 0; c < 3; ++c) p[c] += 20 * u(g); } return i; }
static Img depth(int W, int H) { Img i(W, H); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const float z = std::hypot(x - W * .3f, y - H * .5f) < H * .25f ? .6f : .7f + 6.f * y / H; float* p = i.px(x, y); p[0] = p[1] = p[2] = z; p[3] = 1; } return i; }
int main(int argc, char** argv)
{
    const std::string ref = argv[1], now = argv[2]; const int W = argc > 3 ? atoi(argv[3]) : 960, H = W * 9 / 16; int bad = 0;
    Img src = plate(W, H, 1), dep = depth(W, H), flt = plate(65, 49, 3), big = plate(701, 433, 4), streak = plate(601, 7, 5), one = plate(1, 1, 6), mask(W, H, 1); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) *mask.px(x, y) = std::min(1.f, 2.f * x / W);
    struct Case { const char* name; const char* id; std::function<void(Plugin&)> set; double tol; };
    const auto base = [&](Plugin& p) { p.image("Source", &src); p.project(W, H); };
    std::vector<Case> cs = {
        { "ZDefocus", "ZDefocus", [&](Plugin& p) { base(p); p.image("Depth", &dep); p.set("size", 30); p.set("maximum", 40); }, 2e-4 },
        { "ZDefocus blades mask", "ZDefocus", [&](Plugin& p) { base(p); p.image("Depth", &dep); p.image("Mask", &mask); p.set("size", 12); p.set("maximum", 15); p.set("blades", 5); p.set("rotation", 20); p.set("aspect", .6); p.set("layers", 24); p.set("focalPlane", 2); p.set("mix", .8); }, 2e-4 },
        { "ZDefocus radius", "ZDefocus", [&](Plugin& p) { base(p); p.image("Depth", &dep); p.set("output", 2); }, 1e-6 },
        { "Defocus 40", "Defocus", [&](Plugin& p) { base(p); p.set("defocus", 40); }, 2e-4 },
        { "Defocus blades extend", "Defocus", [&](Plugin& p) { base(p); p.image("Mask", &mask); p.set("defocus", 17.3); p.set("shape", 1); p.set("blades", 6); p.set("aspectRatio", .7); p.set("edges", 1); p.set("highlightBoost", 2); p.set("gammaBias", 1.5); }, 3e-4 },
        { "Convolve", "Convolve", [&](Plugin& p) { base(p); p.image("Filter", &flt); }, 2e-4 },
        { "Convolve luma mask", "Convolve", [&](Plugin& p) { base(p); p.image("Filter", &flt); p.image("Mask", &mask); p.set("filterChannel", 1); p.set("gain", 2); p.set("NatronOfxParamProcessG", 0); }, 4e-4 },
        { "Convolve large filter", "Convolve", [&](Plugin& p) { base(p); p.image("Filter", &big); }, 4e-4 },
        { "Convolve streak", "Convolve", [&](Plugin& p) { base(p); p.image("Filter", &streak); p.set("NatronOfxParamProcessR", 0); }, 4e-4 },
        { "Convolve one pixel", "Convolve", [&](Plugin& p) { base(p); p.image("Filter", &one); p.set("filterChannel", 2); }, 4e-4 },
        { "Defocus tiny", "Defocus", [&](Plugin& p) { base(p); p.set("defocus", .3); }, 1e-5 },
        { "ZDefocus huge", "ZDefocus", [&](Plugin& p) { base(p); p.image("Depth", &dep); p.set("size", 400); p.set("maximum", 200); p.set("layers", 5); p.set("focalPlane", .1); }, 2e-4 },
        { "Glow", "ExpoGlow", [&](Plugin& p) { base(p); }, 1e-4 },
        { "Halation", "Halation", [&](Plugin& p) { base(p); }, 1e-4 },
        { "ChromaticAberration", "ChromaticAberration", [&](Plugin& p) { base(p); }, 1e-4 },
        { "Grain", "Grain", [&](Plugin& p) { base(p); p.image("Mask", &mask); }, 2e-3 },
    };
    printf("%dx%d, %d threads\n%-24s %9s %9s   %s\n", W, H, threads(), "", "before", "now", "largest difference");
    for (const Case& c : cs) {
        if (argc > 4 && !strstr(c.name, argv[4])) continue;
        Img a(W, H), b(W, H); double t[2]; int k = 0;
        for (const std::string& f : { ref, now }) { Plugin p(f, std::string("com.aguapanelafx.APFX.") + c.id); Img& o = k ? b : a; p.image("Output", &o); c.set(p); p.create(); int st = 0; const auto go = [&] { st |= p.render(3, 0, 0, W, H); }; if (W < 2000) go(); t[k] = ms(go); if (st) { printf("%s: status %d\n", c.name, st); ++bad; } ++k; }
        double d = 0, sum = 0; for (size_t i = 0; i < a.d.size(); ++i) { const double e = std::fabs(a.d[i] - b.d[i]) / std::max(1.f, std::fabs(a.d[i])); if (!(e <= d)) d = std::isnan(e) ? 1e9 : e; sum += std::fabs(a.d[i]); }
        // a part of the picture gives the same pixels (nodes that look at everything)
        if (!strstr(c.name, "Grain")) { Plugin p(now, std::string("com.aguapanelafx.APFX.") + c.id); const int X1 = W / 3 + 1, Y1 = H / 4 + 3, X2 = W / 2 + 6, Y2 = H - 17; Img o(X2 - X1, Y2 - Y1); o.x1 = X1; o.y1 = Y1; o.x2 = X2; o.y2 = Y2; p.image("Output", &o); c.set(p); p.create(); p.render(3, X1, Y1, X2, Y2); double q = 0; for (int y = Y1; y < Y2; ++y) for (int x = X1; x < X2; ++x) for (int k = 0; k < 4; ++k) q = std::max(q, (double)std::fabs(o.px(x, y)[k] - b.px(x, y)[k]) / std::max(1.f, std::fabs(b.px(x, y)[k]))); if (!(q <= c.tol)) { printf("part of the picture differs: %g\n", q); d = 1e9; } }
        const bool ok = d <= c.tol && sum > 0; bad += !ok; printf("%-24s %6.0f ms %6.0f ms   %.2g  (mean %.3f) %s\n", c.name, t[0], t[1], d, sum / a.d.size(), ok ? "" : "FAILED");
    }
    return bad;
}
