// Test of the steady refining on a real clip: steady <folder> <flat 0|1> <left out share> [rounds] [steady]
// the folder has: job.txt (w h frames ref fw fh), grey.raw (8 bit), area.raw (8 bit), flow.raw (float x, y), trust.raw (float)
#include "AllTracker/APFXSteady.h"
#include <chrono>
#include <cstdlib>
using namespace APFXTrack;
static double med(std::vector<double>& v, double p) { if (v.empty()) return -1; std::sort(v.begin(), v.end()); return v[(size_t)(p * (v.size() - 1))]; }
int main(int c, char** v)
{
    const std::string d = v[1]; SteadyJob j; FILE* f = fopen((d + "/job.txt").c_str(), "r"); if (!f || fscanf(f, "%d %d %d %d %d %d", &j.w, &j.h, &j.frames, &j.ref, &j.fw, &j.fh) != 6) return 1; fclose(f);
    j.flat = atoi(v[2]); const double share = atof(v[3]); const int T = 2; if (c > 4) j.rounds = atoi(v[4]); if (c > 5) j.steady = atof(v[5]);
    FILE *g = fopen((d + "/grey.raw").c_str(), "rb"), *fl = fopen((d + "/flow.raw").c_str(), "rb"), *tr = fopen((d + "/trust.raw").c_str(), "rb"); const size_t P = (size_t)j.w * j.h, F = (size_t)j.fw * j.fh; std::mutex m;
    { std::vector<uint8_t> a(P); FILE* q = fopen((d + "/area.raw").c_str(), "rb"); if (fread(a.data(), 1, P, q) != P) return 2; fclose(q); j.area.resize(P); for (size_t i = 0; i < P; ++i) j.area[i] = a[i] / 255.f; }
    j.grey = [&](int k, float* o) { std::vector<uint8_t> b(P); { std::lock_guard<std::mutex> l(m); fseeko(g, (off_t)P * k, SEEK_SET); if (fread(b.data(), 1, P, g) != P) return false; } for (size_t i = 0; i < P; ++i) o[i] = b[i]; return true; };
    j.start = [&](int k, float* a, float* b) { fseeko(fl, (off_t)F * 8 * k, SEEK_SET); fseeko(tr, (off_t)F * 4 * k, SEEK_SET); if (fread(a, 8, F, fl) != F || fread(b, 4, F, tr) != F) abort(); };
    j.pf = [&](const std::function<void (int, int)>& fn, int n) { std::vector<std::thread> t; for (int i = 0; i < T; ++i) t.emplace_back([&, i] { const int a = (long long)n * i / T, b = (long long)n * (i + 1) / T; if (b > a) fn(a, b); }); for (auto& x : t) x.join(); };
    const auto t0 = std::chrono::steady_clock::now(); const auto now = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    const char* last = ""; j.progress = [&](double p, const char* w) { if (strcmp(last, w)) { printf("%6.1f s  %3.0f%%  %s\n", now(), p * 100, w); fflush(stdout); last = w; } return true; };
    Steady s(j); std::vector<uint8_t> out;
    j.report = [&](int r) {
        if (out.empty()) { unsigned z = 1; out.assign(s.nodes(), 0); for (int n = 0; n < s.nodes(); ++n) { z = z * 1103515245u + 12345u; if (s.measured()[n] && (z >> 16) % 1000 < share * 1000) out[n] = 1; } if (share > 0) j.leftOut = out; printf("   nodes %d x %d, step %.1f\n", s.columns(), s.nodes() / s.columns(), s.step()); }
        printf("   round %d (%s):", r, share > 0 ? "left out" : "all");
        for (int k : { 5, 0, 1, 2 }) { std::vector<double> e; for (int q = 0; q < j.frames; ++q) for (int n = 0; n < s.nodes(); ++n) { const auto& x = s.match(k, q, n); if (x.w > .25 && (share <= 0 || out[n])) e.push_back(j.flat ? std::sqrt(std::max(0.f, x.xx * x.x * x.x + 2 * x.xy * x.x * x.y + x.yy * x.y * x.y)) : std::hypot(x.x, x.y)); } printf(" %s %.2f/%.2f (%zu)", k == 5 ? "reference" : k == 0 ? "+1" : k == 1 ? "+2" : "+4", med(e, .5), med(e, .9), e.size()); }
        long bad = 0, all = 0; const int nx = s.columns(), ny = s.nodes() / nx; const auto& D = s.moves(); std::vector<double> acc;
        for (int q = 0; q < j.frames; ++q) for (int n = 0; n < s.nodes(); ++n) { const float* p = &D[((size_t)q * s.nodes() + n) * 2]; if (n % nx < nx - 1 && n / nx < ny - 1 && s.active()[n] && s.active()[n + 1] && s.active()[n + nx]) { const float *a = p + 2, *b = p + nx * 2; const double G = s.step(); ++all; bad += (G + a[0] - p[0]) * (G + b[1] - p[1]) - (a[1] - p[1]) * (b[0] - p[0]) <= 0; } if (q > 0 && q < j.frames - 1 && s.active()[n]) { const float *a = p - s.nodes() * 2, *b = p + s.nodes() * 2; acc.push_back(std::hypot(a[0] - 2 * p[0] + b[0], a[1] - 2 * p[1] + b[1])); } }
        if (j.flat) printf(" lens %.2f wall %.2f %.2f read out %.3f", 1.2 * std::exp(s.lens()[0]), s.lens()[1], s.lens()[2], s.lens()[3]); printf(" folded %ld of %ld, jumpy %.2f/%.2f\n", bad, all, med(acc, .5), med(acc, .99)); fflush(stdout); };
    Mesh o; if (!s.run(&o)) { printf("failed: %s\n", j.error.c_str()); return 3; }
    o.width = j.w; o.height = j.h; o.reference = j.ref; if (!o.save(d + "/out.track")) return 4; Mesh b; if (!b.load(d + "/out.track") || b.move != o.move) return 5; printf("%.1f s, saved\n", now()); return 0;
}
