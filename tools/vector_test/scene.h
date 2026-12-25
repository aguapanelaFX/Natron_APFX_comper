// Moving test scene with known motion: a textured wall that pans / turns / zooms, a face-like patch that deforms, and
// a foreground bar that passes in front.
#pragma once
#include "Plugins/APFX/Common/APFXFlow.h"
#include <chrono>
#include <cstdio>
#include <random>
#include <thread>
using namespace APFXFlow;
static double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static int bad = 0;
static void check(const char* n, bool ok, double v = 0) { printf("%s %-64s %.4g\n", ok ? "ok    " : "FAILED", n, v); bad += !ok; }
static ParallelFor pool() { return [](const std::function<void(int, int)>& f, int n) { const int T = std::max(1u, std::thread::hardware_concurrency()); std::vector<std::thread> t; for (int i = 0; i < T; ++i) t.emplace_back([&, i] { const int a = (long long)n * i / T, b = (long long)n * (i + 1) / T; if (b > a) f(a, b); }); for (auto& x : t) x.join(); }; }
static float ramp01(float d) { return std::max(0.f, std::min(1.f, 2.5f - d)); }
struct Noise { std::vector<float> g; Noise(unsigned s) : g(256 * 256) { std::mt19937 r(s); for (float& v : g) v = (r() & 0xffff) / 65535.f; }
    float at(float x, float y) const { const float fx = std::floor(x), fy = std::floor(y); float a = x - fx, b = y - fy; a = a * a * (3 - 2 * a); b = b * b * (3 - 2 * b); const int i = (int)fx & 255, j = (int)fy & 255, i1 = (i + 1) & 255, j1 = (j + 1) & 255; const float p = g[j * 256 + i], q = g[j * 256 + i1], r = g[j1 * 256 + i], s = g[j1 * 256 + i1]; return (p + (q - p) * a) * (1 - b) + (r + (s - r) * a) * b; }
    float fbm(float x, float y, int o = 6) const { float v = 0, w = .5f; for (int k = 0; k < o; ++k) { v += w * at(x, y); x = x * 2.03f + 17.3f; y = y * 2.01f + 5.1f; w *= .62f; } return v; } };
struct Scene
{
    int W, H; float s; Noise n0, n1; bool bar = true, flicker = false; float grain = 0, speed = 1;
    Scene(int w, int h) : W(w), H(h), s(w / 1920.f), n0(1), n1(2) {}
    // place on the wall (material coordinates, pixels of frame 0) of the pixel (x, y) at time t
    void wall(float x, float y, float t, float* u, float* v) const { t *= speed; const float a = .0022f * t, k = 1 + .0018f * t, cx = W * .5f, cy = H * .5f; float dx = (x - cx - 2.7f * s * t) / k, dy = (y - cy - .9f * s * t) / k; float X = cx + dx * std::cos(a) + dy * std::sin(a), Y = cy - dx * std::sin(a) + dy * std::cos(a);
        // the skin: bends around the middle, comes back every 40 frames
        const float r2 = ((X - cx) * (X - cx) + (Y - cy) * (Y - cy)) / (300 * s * 300 * s), g = std::exp(-r2) * std::sin(t * .157f) * 14 * s; X += g * std::sin(Y * .012f / s); Y += g * .7f * std::cos(X * .01f / s); *u = X; *v = Y; }
    bool isBar(float x, float y, float t) const { if (!bar) return false; const float c = W * .1f + 22 * s * t * speed + (y - H * .5f) * .2f; return std::fabs(x - c) < 45 * s; }
    void color(float x, float y, float t, float* c) const { if (isBar(x, y, t)) { const float b = W * .1f + 22 * s * t * speed; const float v = n1.fbm((x - b) / (9 * s), y / (9 * s), 4); c[0] = .1f + .8f * v; c[1] = .1f + .5f * v; c[2] = .05f + .2f * v; } else { float u, v; wall(x, y, t, &u, &v); const float a = n0.fbm(u / (60 * s), v / (60 * s)), b = n0.fbm(u / (45 * s) + 50, v / (45 * s) + 9); c[0] = a * a * .9f; c[1] = a * b * .8f; c[2] = b * b * .7f; }
        if (flicker) { const float k = 1 + .35f * std::sin(t * 1.3f) + .3f * x / W; for (int i = 0; i < 3; ++i) c[i] *= k; } c[3] = 1; }
    Plane frame(float t, const ParallelFor& pf) const { Plane p(W, H, 4); pf([&](int a, int b) { std::mt19937 r(a * 77 + (int)(t * 13)); std::normal_distribution<float> g(0, grain); for (int y = a; y < b; ++y) for (int x = 0; x < W; ++x) { float* o = p.px(x, y); for (int k = 0; k < 4; ++k) o[k] = 0; for (int j = 0; j < 2; ++j) for (int i = 0; i < 2; ++i) { float c[4]; color(x + (i - .5f) * .5f, y + (j - .5f) * .5f, t, c); for (int k = 0; k < 4; ++k) o[k] += c[k] * .25f; } if (grain > 0) for (int k = 0; k < 3; ++k) o[k] = std::max(0.f, o[k] + g(r)); } }, H); return p; }
    // where the wall point seen at (x, y) at time a is at time b (search from the start value)
    void moved(float x, float y, float a, float b, float* X, float* Y) const { float u, v; wall(x, y, a, &u, &v); float px = x, py = y; for (int k = 0; k < 60; ++k) { float uu, vv; wall(px, py, b, &uu, &vv); px += (u - uu) * .9f; py += (v - vv) * .9f; if (std::fabs(u - uu) + std::fabs(v - vv) < 1e-3f) break; } *X = px; *Y = py; }
};
static Gray gray(const Plane& p) { Gray g; g.resize(p.w, p.h); for (size_t i = 0; i < g.d.size(); ++i) g.d[i] = flowLuma(p.d[i * 4], p.d[i * 4 + 1], p.d[i * 4 + 2]); return g; }
