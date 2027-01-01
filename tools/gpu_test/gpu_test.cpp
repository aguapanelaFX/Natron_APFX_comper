// Compares "use GPU if available" on and off for every node that has it, and times both. See run.sh
#include "tools/apfx_test/minihost.h"
#include <chrono>
#include <cmath>
#include <functional>
#include <random>
using namespace mini;
static double now() { return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now().time_since_epoch() ).count(); }
int main(int argc, char** argv)
{
    const std::string so = argv[1]; const int W = argc > 2 ? atoi(argv[2]) : 1400, H = W * 9 / 16; int bad = 0;
    // a textured wall that slides, with a disc that flies over it the other way
    const auto pic = [&](double t) { Img i(W, H); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const bool disc = std::hypot(x - W * .5 - t * 31, y - H * .5 + t * 9) < H * .18; const float X = disc ? x - t * 31 : x + t * 14, Y = disc ? y + t * 9 : y + t * 3; float* p = i.px(x, y); const float n = .15f * std::sin(X * .31f + Y * .17f) * std::sin(Y * .23f - X * .11f) + .1f * std::sin(X * .9f) * std::sin(Y * .8f); p[0] = .5f + .25f * std::sin(X * .05f) * std::cos(Y * .07f) + n; p[1] = .5f + .25f * std::sin(X * .021f + Y * .033f) + n; p[2] = (disc ? .1f : .5f) + .2f * std::cos(Y * .11f) + n; if ((int)X % 97 == 3 && (int)Y % 83 == 5) p[0] += 9; p[3] = 1; } return i; };
    std::map<int, Img> fr; for (int t = -3; t <= 3; ++t) fr.emplace(t, pic(t)); const std::function<Img*(double)> seq = [&](double t) { return &fr[(int)std::lround(t)]; };
    Img flt(65, 49), two(40, 90), dep(W, H), vec(W, H), elem(W, H), mask(W, H, 1); for (int y = 0; y < 49; ++y) for (int x = 0; x < 65; ++x) for (int c = 0; c < 4; ++c) flt.px(x, y)[c] = std::hypot(x - 32, y - 24) < 20; for (int y = 0; y < 90; ++y) for (int x = 0; x < 40; ++x) for (int c = 0; c < 4; ++c) two.px(x, y)[c] = (x * (c + 1) + y) % 7;
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const bool near = std::hypot(x - W * .4, y - H * .4) < H * .2; for (int c = 0; c < 4; ++c) dep.px(x, y)[c] = near ? .5f : .7f + 6.f * y / H; float* v = vec.px(x, y); v[0] = near ? 40 : -12; v[1] = near ? 11 : -3; v[2] = -v[0] * .8f; v[3] = -v[1]; const float a = near ? 1 : 0; for (int c = 0; c < 4; ++c) elem.px(x, y)[c] = a * fr[0].px(x, y)[c]; *mask.px(x, y) = (float)x / W; }
    struct Case { const char* name; const char* id; std::function<void(Plugin&)> set; double mean, most; };   // most: 99.9 % of the values are closer
    const std::vector<Case> cs = {
        { "Defocus", "Defocus", [](Plugin& p) { p.set("defocus", 40); }, 1e-5, 1e-4 },
        { "Defocus extend, blades, gamma", "Defocus", [&](Plugin& p) { p.image("Mask", &mask); p.set("defocus", 17.3); p.set("shape", 1); p.set("edges", 1); p.set("highlightBoost", 2); p.set("gammaBias", 1.5); p.set("quality", 1); }, 1e-5, 1e-4 },
        { "ZDefocus", "ZDefocus", [&](Plugin& p) { p.image("Depth", &dep); p.set("size", 30); }, 1e-5, 2e-4 },
        { "Convolve", "Convolve", [&](Plugin& p) { p.image("Filter", &flt); }, 1e-5, 1e-4 },
        { "Convolve, a filter per channel", "Convolve", [&](Plugin& p) { p.image("Filter", &two); p.set("filterChannel", 0); }, 1e-5, 1e-4 },
        { "ChromaticAberration", "ChromaticAberration", [](Plugin& p) { p.set("lateral", 1.2); p.set("mode", 1); }, 1e-4, 1e-3 },
        { "ChromaticAberration, moved", "ChromaticAberration", [](Plugin& p) { p.set("lateral", .5); p.set("mode", 0); p.set("rotateR", 1); p.set("edgeFalloff", .3); }, 1e-4, 1e-3 },
        { "MotionVectors", "MotionVectors", [](Plugin&) {}, 2e-2, 1. },
        { "MotionVectors, full detail", "MotionVectors", [](Plugin& p) { p.set("vectorDetail", 1); }, 2e-2, 1. },
        { "MotionBlur, footage", "MotionBlur", [](Plugin& p) { p.set("shutter", 1); }, 1e-3, 3e-2 },
        { "MotionBlur, vectors", "MotionBlur", [&](Plugin& p) { p.image("Vectors", &vec); p.set("from", 1); p.set("shutter", 1); }, 1e-4, 2e-3 },
        { "MotionBlur, element, depth", "MotionBlur", [&](Plugin& p) { p.image("Source", &elem); p.image("Vectors", &vec); p.image("Depth", &dep); p.set("front", 3); p.set("from", 1); p.set("shutter", 1); p.set("maxSamples", 12); }, 1e-4, 2e-3 },
        { "VectorBlend", "VectorBlend", [](Plugin&) {}, 1e-3, 2e-2 },
        { "VectorBlend, median, steady", "VectorBlend", [](Plugin& p) { p.set("blendOperation", 1); p.set("enableSmoothing", 1); p.set("processUnpremult", 1); p.set("filter", 0); }, 1e-3, 2e-2 },
        { "VectorBlend, max, linear", "VectorBlend", [](Plugin& p) { p.set("blendOperation", 3); p.set("processLog", 0); p.set("keepAlpha", 1); }, 1e-3, 2e-2 },
        { "FlowRetime", "FlowRetime", [](Plugin& p) { p.set("timing", 1); p.set("frame", .4); p.set("method", 2); }, 1e-3, 2e-2 },
        { "VectorWarp", "VectorWarp", [](Plugin& p) { p.set("referenceFrame", -2); p.set("vectorDetail", 1); }, 1e-3, 4e-2 } };
    printf("%dx%d\n%-32s %9s %9s %10s %10s\n", W, H, "", "processor", "GPU", "mean", "99.9 %");
    for (const Case& c : cs) {
        if (argc > 3 && !strstr(c.name, argv[3])) continue;
        Img o[2] = { Img(W, H), Img(W, H) }; double t[2]; std::string card;
        for (int g = 0; g < 2; ++g) {
            // a plug-in of its own for every pass: measured vectors are kept and would be used again
            const std::string copy = "/tmp/apfx_gpu_" + std::to_string(g) + "_" + std::to_string(&c - cs.data()) + ".ofx"; if (system(("cp '" + so + "' " + copy).c_str())) return 1;
            Plugin p(copy, std::string("com.aguapanelafx.APFX.") + c.id); p.image("Output", &o[g]); p.sequence("Source", seq(0), -3, 3, seq, "k" + std::to_string(g)); p.project(W, H); c.set(p); p.set("useGpu", g); p.create();
            if (g) { Plugin w(copy, "com.aguapanelafx.APFX.Defocus"); }
            const double t0 = now(); if (p.render(0, 0, 0, W, H)) { printf("%s: no picture\n", c.name); ++bad; } t[g] = now() - t0; remove(copy.c_str());
        }
        std::vector<float> e; double sum = 0, size = 0; for (size_t i = 0; i < o[0].d.size(); ++i) { const float a = o[0].d[i], b = o[1].d[i], d = std::fabs(a - b) / std::max(1.f, std::fabs(a)); e.push_back(std::isfinite(d) ? d : 1e9f); sum += e.back(); size += std::fabs(a); }
        std::nth_element(e.begin(), e.begin() + e.size() / 1000 * 999, e.end()); const double m = sum / e.size(), q = e[e.size() / 1000 * 999]; const bool ok = m <= c.mean && q <= c.most && size > 0; bad += !ok;
        printf("%-32s %6.0f ms %6.0f ms %10.2g %10.2g %s\n", c.name, t[0], t[1], m, q, ok ? "" : "FAILED"); fflush(stdout);
    }
    printf(bad ? "%d failed\n" : "all passed\n", bad); return bad;
}
