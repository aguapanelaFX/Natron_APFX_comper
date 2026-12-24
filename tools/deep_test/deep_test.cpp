// SOLVFX deep: sample maths and files, checked against the OpenEXR library. Build: see run.sh
#include "Engine/Solv3D/Deep/SolvDeep.h"
#include "Engine/Solv3D/Deep/SolvDeepExr.h"
#include <ImfArray.h>
#include <ImfChannelList.h>
#include <ImfDeepFrameBuffer.h>
#include <ImfDeepScanLineInputFile.h>
#include <ImfDeepScanLineOutputPart.h>
#include <ImfDeepTiledOutputPart.h>
#include <ImfHeader.h>
#include <ImfMultiPartOutputFile.h>
#include <ImfPartType.h>
#include <ImfStringAttribute.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <half.h>
#include <random>
using namespace SolvDeep; static int bad = 0;
static void check(const std::string& n, bool ok, double v = NAN) { printf("%-58s %s", n.c_str(), ok ? "ok" : "FAILED"); if (!std::isnan(v)) printf("  (%.3g)", v); printf("\n"); bad += !ok; }
static double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// slow reference: the pixel as thin slices
static void march(std::vector<Sample> v, double out[4], const std::vector<Sample>* hide = nullptr)
{   // every sample: density per depth; surfaces: at their depth. 'hide' only absorbs
    std::vector<double> cut; for (const std::vector<Sample>* l : { (const std::vector<Sample>*)&v, hide }) if (l) for (auto& s : *l) { cut.push_back(s.z); cut.push_back(s.zb); } std::sort(cut.begin(), cut.end()); cut.erase(std::unique(cut.begin(), cut.end()), cut.end());
    double left = 1; for (int c = 0; c < 4; ++c) out[c] = 0; const auto od = [](double a) { return -std::log1p(-std::min(a, 1 - 1e-13)); };
    for (size_t i = 0; i < cut.size(); ++i) {
        // surfaces here, mixed by density
        const auto slab = [&](double z0, double z1, int steps) { int solid = 0; if (z0 == z1) for (int pass = 0; pass < 2; ++pass) if (const std::vector<Sample>* l = pass ? hide : (const std::vector<Sample>*)&v) for (auto& s : *l) solid += !(s.zb > s.z) && s.z == z0 && s.c[3] >= 1; double u = 0; double c[4] = { 0, 0, 0, 0 }; for (int pass = 0; pass < 2; ++pass) { const std::vector<Sample>* l = pass ? hide : &v; if (!l) continue; for (auto& s : *l) { const bool surf = !(s.zb > s.z); if (surf != (z0 == z1)) continue; if (surf ? s.z != z0 : (s.z > z0 || s.zb < z1)) continue; if (solid && s.c[3] < 1) continue; const double f = surf ? 1 : (z1 - z0) / ((double)s.zb - s.z), q = od(s.c[3]) * f; u += q; if (!pass) for (int k = 0; k < 4; ++k) c[k] += s.c[3] > 0 ? s.c[k] / s.c[3] * q : s.c[k] * f; } }
            for (int n = 0; n < steps; ++n) { const double a = -std::expm1(-u / steps), m = u > 0 ? a / u : 1. / steps; for (int k = 0; k < 4; ++k) out[k] += left * c[k] * m; left *= 1 - a; } };
        slab(cut[i], cut[i], 1); if (i + 1 < cut.size()) slab(cut[i], cut[i + 1], 1);
    }
}
static std::vector<Sample> pixel(std::mt19937& g, int most, bool solid)
{
    std::uniform_real_distribution<float> u(0, 1); std::vector<Sample> v; const int n = g() % (most + 1);
    for (int i = 0; i < n; ++i) { Sample s; s.z = 1 + 0.25f * (int)(u(g) * 40); s.zb = u(g) < .5f ? s.z : s.z + 0.25f * (1 + (int)(u(g) * 12)); s.c[3] = u(g) < .1f ? 0.f : .97f * u(g); if (solid && u(g) < .15f && s.zb == s.z) s.c[3] = 1; for (int c = 0; c < 3; ++c) s.c[c] = s.c[3] * 2 * u(g); v.push_back(s); }
    std::stable_sort(v.begin(), v.end(), [](const Sample& a, const Sample& b) { return a.z != b.z ? a.z < b.z : a.zb < b.zb; }); return v;
}
static MutablePtr random(int w, int h, int most, unsigned seed, bool solid, bool extra) { std::vector<std::string> n; if (extra) n.push_back("id"); return make(3, -2, 3 + w, -2 + h, n, [&](int x, int y, std::vector<Sample>* s, std::vector<float>* e) { std::mt19937 g(seed + x * 7919 + y * 104729); *s = pixel(g, most, solid); if (extra) for (auto& q : *s) e->push_back(q.z * 10); }, threadedRows); }
static double diff(const Flat& a, const Flat& b) { double d = 0; for (size_t i = 0; i < a.d.size(); ++i) { const double e = std::fabs(a.d[i] - b.d[i]); d = std::isnan(e) ? 1e9 : std::max(d, e); } return d; }
static Flat flat(const Image& i) { Flat f; f.reset(i.x1, i.y1, i.x2, i.y2); flattenImage(i, &f, nullptr, eDepthFront, threadedRows); return f; }
static bool sorted(const Image& i) { for (size_t k = 0; k + 1 < i.start.size(); ++k) for (size_t j = i.start[k] + 1; j < i.start[k + 1]; ++j) if (i.samples[j].z < i.samples[j - 1].z) return false; return i.start.back() == i.samples.size(); }

namespace EX = OPENEXR_IMF_NAMESPACE;
// the image written by the library, y down
static void libWrite(const std::string& file, const Image& im, int W, int H, EX::Compression comp, bool tiled, bool halfC, bool back, bool arAgAb, const char* prefix, bool twoParts, bool randomOrder)
{
    using namespace EX; const int w = im.width(), h = im.height(), top = H - im.y2; const PixelType ct = halfC ? HALF : FLOAT; const std::string P = prefix;
    Header hd(IMATH_NAMESPACE::Box2i({ 0, 0 }, { W - 1, H - 1 }), IMATH_NAMESPACE::Box2i({ im.x1, top }, { im.x2 - 1, top + h - 1 })); hd.compression() = comp; hd.setType(tiled ? DEEPTILE : DEEPSCANLINE); hd.setName("beauty"); if (tiled) hd.setTileDescription(TileDescription(17, 13, ONE_LEVEL));
    std::vector<std::string> cn = { P + "R", P + "G", P + "B" }; if (arAgAb) { cn.push_back("AR"); cn.push_back("AG"); cn.push_back("AB"); } else cn.push_back(P + "A"); const size_t nc = cn.size(); for (auto& c : cn) hd.channels().insert(c, Channel(ct)); hd.channels().insert("Z", Channel(FLOAT)); if (back) hd.channels().insert("ZBack", Channel(FLOAT)); hd.channels().insert("id", Channel(UINT)); hd.channels().insert("P.X", Channel(FLOAT)); hd.channels().insert("P.Y", Channel(FLOAT)); hd.channels().insert("P.Z", Channel(FLOAT));
    Array2D<unsigned> cnt(h, w); std::vector<std::vector<half>> hv(nc); std::vector<std::vector<float>> fv(nc + 5); std::vector<unsigned> id; std::vector<size_t> at(w * h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const size_t k = (size_t)(h - 1 - y) * w + x; cnt[y][x] = im.start[k + 1] - im.start[k]; at[y * w + x] = id.size(); for (size_t q = 0; q < cnt[y][x]; ++q) { const size_t i = randomOrder ? im.start[k + 1] - 1 - q : im.start[k] + q; const Sample& s = im.samples[i]; for (size_t c = 0; c < nc; ++c) { const float v = s.c[std::min<size_t>(c, 3)]; hv[c].push_back(half(v)); fv[c].push_back(v); } fv[nc].push_back(s.z); fv[nc + 1].push_back(s.zb); id.push_back((unsigned)(s.z * 10)); fv[nc + 2].push_back(1); fv[nc + 3].push_back(2); fv[nc + 4].push_back(-77); } }
    std::vector<Array2D<void*>> ptr(nc + 6); for (auto& p : ptr) p.resizeErase(h, w); for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const size_t o = at[y * w + x]; for (size_t c = 0; c < nc; ++c) ptr[c][y][x] = halfC ? (void*)(hv[c].data() + o) : (void*)(fv[c].data() + o); for (int c = 0; c < 5; ++c) ptr[nc + c][y][x] = fv[nc + c].data() + o; ptr[nc + 5][y][x] = id.data() + o; }
    DeepFrameBuffer fb; const auto base = [&](void* p, size_t s) { return (char*)p - (ptrdiff_t)im.x1 * s - (ptrdiff_t)top * s * w; }; fb.insertSampleCountSlice(Slice(UINT, base(&cnt[0][0], 4), 4, 4 * w)); const auto add = [&](const std::string& n, PixelType t, int i, int sz) { fb.insert(n, DeepSlice(t, base(&ptr[i][0][0], sizeof(void*)), sizeof(void*), sizeof(void*) * w, sz)); };
    for (size_t c = 0; c < nc; ++c) add(cn[c], ct, c, halfC ? 2 : 4); add("Z", FLOAT, nc, 4); if (back) add("ZBack", FLOAT, nc + 1, 4); add("P.X", FLOAT, nc + 2, 4); add("P.Y", FLOAT, nc + 3, 4); add("P.Z", FLOAT, nc + 4, 4); add("id", UINT, nc + 5, 4);
    std::vector<Header> hs(1, hd); if (twoParts) { Header o = hd; o.setName("other"); hs.insert(hs.begin(), o); }
    MultiPartOutputFile out(file.c_str(), hs.data(), hs.size()); for (int p = (int)hs.size() - 1; p >= 0; --p) { if (tiled) { DeepTiledOutputPart o(out, p); o.setFrameBuffer(fb); o.writeTiles(0, o.numXTiles() - 1, 0, o.numYTiles() - 1); } else { DeepScanLineOutputPart o(out, p); o.setFrameBuffer(fb); o.writePixels(h); } }
}
int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0); std::mt19937 g(5);
    { double w = 0, m = 0; std::vector<Sample> t, a, b; for (int i = 0; i < 200000; ++i) { auto v = pixel(g, 7, i & 1); float f[4]; flatten(v.data(), v.size(), f, &t); double r[4]; march(v, r); bool s0 = false; std::vector<double> solids; for (auto& q : v) if (q.c[3] >= 1) { s0 |= std::count(solids.begin(), solids.end(), q.z) > 0; solids.push_back(q.z); } for (int c = 0; c < 4; ++c) w = std::max(w, std::fabs(f[c] - r[c])); Sample s; s.z = 1; s.zb = 3; s.c[3] = .9f * (i % 1000) / 1000.f; s.c[0] = .5f; std::vector<Sample> p(1, s); float f0[4], f1[4]; flatten(p.data(), 1, f0, &t); Sample q = s; const Sample h = splitFront(&q, 1.1 + 1.8 * (i % 777) / 777.); p = { h, q }; flatten(p.data(), 2, f1, &t); for (int c = 0; c < 4; ++c) m = std::max(m, (double)std::fabs(f0[c] - f1[c])); } check("flatten against thin slices, 200000 pixels", w < 2e-5, w); check("a sample cut in two gives the same pixel", m < 1e-6, m); }
    const MutablePtr A = random(150, 110, 8, 1, true, true), B = random(130, 120, 8, 900001, true, false); check("sorted, complete", sorted(*A) && sorted(*B));
    const MutablePtr AB = combine({ A, B }, threadedRows), BA = combine({ B, A }, threadedRows); check("combine: order does not matter", diff(flat(*AB), flat(*BA)) < 2e-5 && AB->samples.size() == A->samples.size() + B->samples.size() && AB->extra("id") == 0, diff(flat(*AB), flat(*BA)));
    { const MutablePtr C = holdout(*A, *B, 0, threadedRows), D = holdout(*B, *A, 0, threadedRows); Flat m = flat(*AB), s = m, c = flat(*C), d = flat(*D); for (int y = m.y1; y < m.y2; ++y) for (int x = m.x1; x < m.x2; ++x) for (int k = 0; k < 4; ++k) s.px(x, y)[k] = (c.at(x, y) ? c.at(x, y)[k] : 0) + (d.at(x, y) ? d.at(x, y)[k] : 0); check("holdout: A without B + B without A = both together", diff(m, s) < 3e-5, diff(m, s)); check("holdout keeps ids, sorted", C->extras.size() == 1 && sorted(*C)); double w = 0; for (int y = A->y1; y < std::min(A->y2, B->y2); ++y) for (int x = A->x1; x < std::min(A->x2, B->x2); ++x) { const size_t a = A->index(x, y), b = B->index(x, y); double r[4]; std::vector<Sample> va(A->samples.begin() + A->start[a], A->samples.begin() + A->start[a + 1]), vb(B->samples.begin() + B->start[b], B->samples.begin() + B->start[b + 1]); march(va, r, &vb); for (int k = 0; k < 4; ++k) w = std::max(w, std::fabs(r[k] - c.at(x, y)[k])); } check("holdout against thin slices", w < 3e-5, w);
      const MutablePtr S = holdout(*A, *B, 1.5, threadedRows); const Flat s2 = flat(*S), a = flat(*A); bool ok = sorted(*S); for (size_t i = 0; i < s2.d.size(); ++i) ok = ok && std::isfinite(s2.d[i]) && s2.d[i] >= 0 && (i % 4 != 3 || s2.d[i] <= a.d[i] + 1e-5); check("soft holdout stays between none and all", ok); }
    { double w = 0; for (double d : { 0., .3, 2., 1e9 }) { const MutablePtr S = simplify(*AB, d, 0, threadedRows); w = std::max(w, diff(flat(*S), flat(*AB))); if (d > 1) printf("      distance %g: %zu -> %zu samples\n", d, AB->samples.size(), S->samples.size()); } check("simplify keeps the picture", w < 3e-5, w); const MutablePtr S = simplify(*AB, 0, 3, threadedRows); size_t most = 0; for (size_t i = 1; i < S->start.size(); ++i) most = std::max<size_t>(most, S->start[i] - S->start[i - 1]); check("simplify to 3 samples", most <= 3 && diff(flat(*S), flat(*AB)) < 3e-5, most); }
    { const Flat f = flat(*A); check("recolor with its own picture, keep", diff(flat(*recolor(*A, f, true, false, threadedRows)), f) < 2e-4, diff(flat(*recolor(*A, f, true, false, threadedRows)), f)); check("recolor with its own picture, replace", diff(flat(*recolor(*A, f, false, false, threadedRows)), f) < 2e-4, diff(flat(*recolor(*A, f, false, false, threadedRows)), f)); Flat h = f; for (size_t i = 0; i < h.d.size(); ++i) h.d[i] *= .6f; Flat r = flat(*recolor(*A, h, false, true, threadedRows)); check("recolor takes the alpha", diff(r, h) < 3e-4, diff(r, h)); }
    { std::vector<Sample> v; double want[4] = { 0, 0, 0, 0 }; for (int i = 0; i < 64; ++i) { Sample s; s.z = s.zb = 1 + i * .01f; s.c[3] = i % 5 ? 1 / 64.f : .3f / 64; for (int c = 0; c < 3; ++c) s.c[c] = s.c[3] * (c + 1); for (int c = 0; c < 4; ++c) want[c] += s.c[c]; v.push_back(s); } fromContributions(&v); float f[4]; std::vector<Sample> t; flatten(v.data(), v.size(), f, &t); double w = 0; for (int c = 0; c < 4; ++c) w = std::max(w, std::fabs(f[c] - want[c])); check("samples of a renderer add up", w < 1e-5, w); }
    { const MutablePtr R = resample(*A, 2, 2, 0, 0, A->x1 * 2, A->y1 * 2, A->x2 * 2, A->y2 * 2, threadedRows); check("twice as large: 4 x the samples", R->samples.size() == 4 * A->samples.size()); }
    // ---- files
    const int W = 200, H = 140; const std::string f = "/tmp/deep_test.exr"; std::string err; int n = 0, wrong = 0;
    for (int c = 0; c < 3; ++c) for (int tiled = 0; tiled < 2; ++tiled) for (int hc = 0; hc < 2; ++hc) for (int v = 0; v < 6; ++v) {
        const EX::Compression comp = c == 0 ? EX::NO_COMPRESSION : c == 1 ? EX::RLE_COMPRESSION : EX::ZIPS_COMPRESSION; const bool back = v != 1, ar = v == 2, two = v == 4, order = v == 5; const char* pre = v == 3 ? "beauty." : "";
        libWrite(f, *A, W, H, comp, tiled, hc, back, ar, pre, two, order); FileInfo in; ReadOptions o; o.extras = { "id" }; if (two) o.layer = "other"; const ImagePtr r = readDeep(f, o, &in, &err, threadedRows); ++n;
        bool ok = r && r->samples.size() == A->samples.size() && r->start == A->start && r->x1 == A->x1 && r->y1 == A->y1 && r->extras.size() == 1 && in.volumes == back && in.displayX2 == W && in.displayY2 == H && std::count(in.channels.begin(), in.channels.end(), "P.Z") >= 1;
        for (size_t i = 0; ok && i < r->samples.size(); ++i) { const Sample &p = r->samples[i], &q = A->samples[i]; if (order || (!back && i)) { ok = p.z == q.z || !ok; if (order) continue; } ok = p.z == q.z && (!back || p.zb == q.zb) && (back || p.zb == p.z) && r->extras[0].v[i] == (float)(unsigned)(q.z * 10); if (!back) { continue; } for (int k = 0; k < 4; ++k) { const float want = hc ? (float)half(q.c[k]) : q.c[k]; ok = ok && std::fabs(p.c[k] - want) < 1e-6f; } }
        if (!ok) { ++wrong; printf("   comp %d tiled %d half %d case %d: %s\n", c, tiled, hc, v, err.c_str()); }
    }
    check("files of the EXR library, " + std::to_string(n) + " kinds", !wrong);
    for (int hc = 0; hc < 2; ++hc) { check("write", writeDeep(f, *A, W, H, 1, hc, &err, threadedRows)); FileInfo in; ReadOptions o; o.extras = { "id" }; const ImagePtr r = readDeep(f, o, &in, &err, threadedRows); bool ok = r && r->start == A->start && r->x1 == A->x1 && r->y1 == A->y1; double w = 0; for (size_t i = 0; ok && i < r->samples.size(); ++i) { ok = r->samples[i].z == A->samples[i].z && r->samples[i].zb == A->samples[i].zb && r->extras[0].v[i] == A->extras[0].v[i]; for (int k = 0; k < 4; ++k) w = std::max(w, (double)std::fabs(r->samples[i].c[k] - A->samples[i].c[k])); } check(hc ? "own file back, half" : "own file back, float", ok && w < (hc ? 1e-3 : 1e-12), w);
        using namespace EX; DeepScanLineInputFile x(f.c_str()); const auto dw = x.header().dataWindow(); const int w2 = dw.max.x - dw.min.x + 1, h2 = dw.max.y - dw.min.y + 1; Array2D<unsigned> cnt(h2, w2); Array2D<float*> pz(h2, w2); DeepFrameBuffer fb; fb.insertSampleCountSlice(Slice(UINT, (char*)&cnt[0][0] - dw.min.x * 4 - (ptrdiff_t)dw.min.y * 4 * w2, 4, 4 * w2)); fb.insert("Z", DeepSlice(FLOAT, (char*)&pz[0][0] - (ptrdiff_t)dw.min.x * 8 - (ptrdiff_t)dw.min.y * 8 * w2, 8, 8 * w2, 4)); x.setFrameBuffer(fb); x.readPixelSampleCounts(dw.min.y, dw.max.y); std::vector<std::vector<float>> z(w2 * h2); size_t total = 0; for (int y = 0; y < h2; ++y) for (int q = 0; q < w2; ++q) { z[y * w2 + q].resize(cnt[y][q] + 1); pz[y][q] = z[y * w2 + q].data(); total += cnt[y][q]; } x.readPixels(dw.min.y, dw.max.y); bool same = total == A->samples.size() && w2 == A->width() && h2 == A->height(); for (int y = 0; same && y < h2; ++y) for (int q = 0; q < w2; ++q) for (unsigned i = 0; i < cnt[y][q]; ++i) same = same && z[y * w2 + q][i] == A->samples[A->start[(size_t)(h2 - 1 - y) * w2 + q] + i].z; check("the EXR library reads it the same", same && x.header().channels().findChannel("id")); }
    { // damaged files: an answer, never a crash
        int answered = 0, tries = 0; for (int tiled = 0; tiled < 2; ++tiled) { libWrite(f, *random(40, 30, 5, 3, true, false), W, H, EX::ZIPS_COMPRESSION, tiled, true, true, false, "", tiled, false); std::ifstream is(f, std::ios::binary); std::string d((std::istreambuf_iterator<char>(is)), {}); for (int i = 0; i < 1500; ++i, ++tries) { std::string q = d; const int k = 1 + g() % 6; for (int j = 0; j < k; ++j) q[g() % (i % 3 ? 1500 : q.size())] = (char)g(); if (i % 7 == 0) q.resize(g() % q.size()); std::ofstream("/tmp/deep_bad.exr", std::ios::binary).write(q.data(), q.size()); FileInfo in; err.clear(); const ImagePtr r = readDeep("/tmp/deep_bad.exr", ReadOptions(), &in, &err, [](int n2, const std::function<void(int, int)>& fn) { fn(0, n2); }); answered += r || !err.empty(); } } check("3000 damaged files", answered == tries); }
#ifndef SLOW
    { const MutablePtr big = make(0, 0, 1920, 1080, {}, [](int x, int y, std::vector<Sample>* s, std::vector<float>*) { const int n = 6 + (x + y) % 9; for (int i = 0; i < n; ++i) { Sample q; q.z = i + 1 + (x * 13 + y * 7) % 100 * .003f; q.zb = q.z + .8f; q.c[3] = .1f; for (int c = 0; c < 3; ++c) q.c[c] = .05f + (x ^ y) % 64 * .0005f; s->push_back(q); } }, threadedRows); double t = now(); writeDeep(f, *big, 1920, 1080, 1, true, &err, threadedRows); const double t1 = now(); FileInfo in; const ImagePtr r = readDeep(f, ReadOptions(), &in, &err, threadedRows); const double t2 = now(); const Flat fl = flat(*r); const double t3 = now(); const MutablePtr c = combine({ r, big }, threadedRows); const double t4 = now(); const MutablePtr h = holdout(*r, *big, 0, threadedRows); const double t5 = now(); printf("HD, %.0f million samples, %.0f MB: write %.0f ms, read %.0f, flatten %.0f, merge %.0f, holdout %.0f\n", r->samples.size() * 1e-6, r->bytes() * 1e-6, t1 - t, t2 - t1, t3 - t2, t4 - t3, t5 - t4); }
#endif
    printf(bad ? "%d failed\n" : "all passed\n", bad); return bad;
}
