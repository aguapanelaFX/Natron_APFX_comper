// Test of the APFX_AllTracker nodes on a real clip.
//   nodes <APFX.ofx> <folder with job.txt grey.raw area.raw rgb%03d.raw (8 bit)> <first> <last> <ai|file.ai> <pictures>
// ai: runs the model (APFX_ALLTRACKER_PACK and APFX_ALLTRACKER_RUN have to be set)
#include "tools/apfx_test/minihost.h"
#include "Plugins/APFX/Common/APFXTrackMesh.h"
#include <chrono>
#include <cmath>
using mini::Img;
static int bad = 0;
static void check(bool ok, const char* what, double v = 0) { printf("%s %s (%.4g)\n", ok ? "ok  " : "BAD ", what, v); if (!ok) ++bad; }
static float lin(float v) { return v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f); }
static void ppm(const std::string& p, const Img& a, int div = 2) { const int w = a.x2 / div, h = a.y2 / div; FILE* f = fopen(p.c_str(), "wb"); fprintf(f, "P6\n%d %d\n255\n", w, h); std::vector<unsigned char> r(w * 3); for (int y = h - 1; y >= 0; --y) { for (int x = 0; x < w; ++x) for (int c = 0; c < 3; ++c) { float s = 0; for (int j = 0; j < div; ++j) for (int i = 0; i < div; ++i) s += a.d[((size_t)(y * div + j) * a.x2 + x * div + i) * a.c + c]; s /= div * div; s = s <= .0031308f ? 12.92f * s : 1.055f * std::pow(s, 1 / 2.4f) - .055f; r[x * 3 + c] = (unsigned char)std::max(0.f, std::min(255.f, s * 255 + .5f)); } fwrite(r.data(), 1, r.size(), f); } fclose(f); }
int main(int c, char** v)
{
    if (c < 7) return 1;
    const std::string so = v[1], d = v[2], ai = v[5], pic = v[6]; const int first = atoi(v[3]), last = atoi(v[4]); int w, h, n, ref, fw, fh;
    FILE* f = fopen((d + "/job.txt").c_str(), "r"); if (!f || fscanf(f, "%d %d %d %d %d %d", &w, &h, &n, &ref, &fw, &fh) != 6) return 1; fclose(f);
    float tab[256]; for (int i = 0; i < 256; ++i) tab[i] = lin(i / 255.f);
    std::map<int, std::unique_ptr<Img>> cache;
    auto plate = [&](double t) { const int k = (int)std::floor(t + .5); auto& e = cache[k]; if (!e) { if (cache.size() > 24) { cache.clear(); } e = nullptr; auto& g = cache[k]; g.reset(new Img(w, h)); std::vector<unsigned char> b((size_t)w * h * 3); char nm[32]; snprintf(nm, 32, "/rgb%03d.raw", k); FILE* q = fopen((d + nm).c_str(), "rb"); if (q) { if (fread(b.data(), 1, b.size(), q) != b.size()) abort(); fclose(q); } for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { float* o = &g->d[((size_t)y * w + x) * 4]; const unsigned char* s = &b[((size_t)(h - 1 - y) * w + x) * 3]; for (int i = 0; i < 3; ++i) o[i] = tab[s[i]]; o[3] = 1; } return g.get(); } return e.get(); };
    Img area(w, h, 1); { std::vector<unsigned char> b((size_t)w * h); FILE* q = fopen((d + "/area.raw").c_str(), "rb"); if (fread(b.data(), 1, b.size(), q) != b.size()) return 2; fclose(q); for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) area.d[(size_t)y * w + x] = b[(size_t)(h - 1 - y) * w + x] / 255.f; }
    Img any(w, h), out(w, h);
    mini::Plugin T(so, "com.aguapanelafx.APFX.AllTracker"); T.project(w, h);
    T.sequence("Source", &any, first, last, plate); T.image("Area", &area); T.image("Ignore", nullptr); T.image("Output", &out);
    T.set("referenceFrame", ref); T.setText("folder", pic); if (c > 7) T.set("surface", atoi(v[7])); T.create();
    const auto t0 = std::chrono::steady_clock::now(); auto secs = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    if (ai == "ai") {
        mini::stopAt() = .3; T.changed("track"); check(T.desc.p["trackFile"]->s.empty() && T.desc.p["status"]->s == "Stopped.", "stop works", secs()); mini::stopAt() = 2;
        T.changed("track");
    } else { T.setText("aiFile", ai); T.create(); T.changed("refine"); }
    printf("status: %s   file: %s  %.0f s\n", T.desc.p["status"]->s.c_str(), T.desc.p["trackFile"]->s.c_str(), secs());
    const std::string file = T.desc.p["trackFile"]->s; APFXTrack::MeshPtr m = APFXTrack::loadMesh(file); check(!!m, "a track was saved"); if (!m) return 1;
    check(m->width == w && m->reference == ref && m->first == first && m->frames == last - first + 1, "it knows the plate");
    // the way back: place on the frame -> reference -> frame
    auto pf = [](const std::function<void(int, int)>& fn, int k) { fn(0, k); }; double worst = 0, sum = 0; long cnt = 0;
    for (int t : { first, ref, (ref + last) / 2, last }) { APFXTrack::BackMap b; APFXTrack::backMap(*m, t, 0, 0, w, h, 1, 1, pf, &b); std::vector<double> mv; m->moveAt(t, &mv); for (int y = 5; y < h; y += 23) for (int x = 5; x < w; x += 23) if (b.on(x, y)) { const float* u = &b.uv[((size_t)y * w + x) * 2]; const auto q = m->moveOf(mv, u[0], u[1]); const double e = std::hypot(u[0] + q.x - x - .5, u[1] + q.y - y - .5); sum += e; worst = std::max(worst, e); ++cnt; } }
    check(sum / cnt < .03 && worst < .6, "back and forth comes to the same place", sum / cnt);
    const int shots[5] = { first, (first + ref) / 2, ref, (ref + last) / 2, last };
    T.set("output", 1);
    // a texture on the reference frame: checks with fine lines and a letter-like mark
    Img tex(w, h); for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { float* o = &tex.d[((size_t)y * w + x) * 4]; const bool k = ((x / 60) + (y / 60)) & 1, l = x % 60 < 4 || y % 60 < 4; const float a = l ? .9f : .45f; o[0] = (l ? 1.f : k ? .8f : .05f) * a; o[1] = (l ? .9f : k ? .1f : .3f) * a; o[2] = (l ? .3f : k ? .08f : .6f) * a; o[3] = a; }
    mini::Plugin W(so, "com.aguapanelafx.APFX.AllTrackerWarp"); W.project(w, h); W.image("Source", &tex); W.image("Track", nullptr); Img wo(w, h); W.image("Output", &wo); W.setText("trackFile", file); W.create();
    for (int i = 0; i < 5; ++i) {
        const int t = shots[i]; T.render(t, 0, 0, w, h); ppm(pic + "/grid" + std::to_string(i) + ".ppm", out);
        const auto a = std::chrono::steady_clock::now(); W.render(t, 0, 0, w, h); if (i == 0) printf("warp: %.0f ms a frame\n", 1000 * std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count());
        Img* p = plate(t); Img o = wo; for (size_t k = 0; k < o.d.size(); k += 4) for (int q = 0; q < 3; ++q) o.d[k + q] += p->d[k + q] * (1 - o.d[k + 3]); ppm(pic + "/warp" + std::to_string(i) + ".ppm", o);
        if (t == ref) { double e = 0; long z = 0; for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) if (area.d[(size_t)y * w + x] > .99f && x > 3 && y > 3 && x < w - 3 && y < h - 3 && area.d[(size_t)(y + 3) * w + x + 3] > .99f && area.d[(size_t)(y - 3) * w + x - 3] > .99f) { e += std::fabs(wo.px(x, y)[0] - tex.px(x, y)[0]); ++z; } check(e / z < 2e-3, "on the reference frame the texture is as it was painted", e / z); }
    }
    // hold still, then stick: the plate again
    { const int t = shots[3]; W.image("Source", plate(t)); W.set("mode", 1); W.render(t, 0, 0, w, h); ppm(pic + "/still.ppm", wo); Img st = wo; W.image("Source", &st); W.set("mode", 0); W.render(t, 0, 0, w, h); Img* p = plate(t); double e = 0; long z = 0; for (size_t k = 0; k < wo.d.size(); k += 4) if (wo.d[k + 3] > .999f) { e += std::fabs(wo.d[k] - p->d[k]); ++z; } check(z > 1000 && e / z < .02, "hold still and stick give the plate back", e / z);
      // stmap does the same
      W.set("output", 1); W.render(t, 0, 0, w, h); APFXTrack::BackMap b; APFXTrack::backMap(*m, t, 0, 0, w, h, 1, 1, pf, &b); double s = 0; for (int y = 7; y < h; y += 31) for (int x = 7; x < w; x += 31) if (b.on(x, y)) s = std::max(s, (double)std::hypot(wo.px(x, y)[0] * w - b.uv[((size_t)y * w + x) * 2], wo.px(x, y)[1] * h - b.uv[((size_t)y * w + x) * 2 + 1])); check(s < .01, "stmap says where every pixel comes from", s); W.set("output", 0); W.image("Source", &tex);
      // half size: the same picture
      W.render(t, 0, 0, w, h); Img full = wo; Img half(w / 2, h / 2), ho(w / 2, h / 2); for (int y = 0; y < h / 2; ++y) for (int x = 0; x < w / 2; ++x) for (int q = 0; q < 4; ++q) half.px(x, y)[q] = .25f * (tex.px(2 * x, 2 * y)[q] + tex.px(2 * x + 1, 2 * y)[q] + tex.px(2 * x, 2 * y + 1)[q] + tex.px(2 * x + 1, 2 * y + 1)[q]);
      W.image("Source", &half); W.image("Output", &ho); W.desc.clips["Source"]->props.D(kOfxImageEffectPropRegionOfDefinition, 0, 0); W.render(t, 0, 0, w / 2, h / 2, false, .5); double g = 0; long z2 = 0; for (int y = 2; y < h / 2 - 2; ++y) for (int x = 2; x < w / 2 - 2; ++x) { g += std::fabs(ho.px(x, y)[3] - .25f * (full.px(2 * x, 2 * y)[3] + full.px(2 * x + 1, 2 * y)[3] + full.px(2 * x, 2 * y + 1)[3] + full.px(2 * x + 1, 2 * y + 1)[3])); ++z2; } check(g / z2 < .01, "half size proxy is in the same place", g / z2); W.image("Source", &tex); W.image("Output", &wo);
      W.set("motionBlur", 1); W.render(t, 0, 0, w, h); ppm(pic + "/blur.ppm", wo); W.set("motionBlur", 0); }
    // one movement: against the mesh
    mini::Plugin X(so, "com.aguapanelafx.APFX.AllTrackerTransform"); X.project(w, h); X.image("Source", &tex); X.image("Track", nullptr); Img xo(w, h); X.image("Output", &xo); X.setText("trackFile", file); X.create(); X.render(ref, 0, 0, w, h); { double e = 0; for (int y = 9; y < h - 9; y += 3) for (int x = 9; x < w - 9; x += 3) e = std::max(e, (double)std::fabs(xo.px(x, y)[0] - tex.px(x, y)[0])); check(e < 1e-3, "transform: nothing moves on the reference frame", e); }
    X.changed("bake"); check((int)X.desc.p["translate"]->keys.size() == m->frames, "bake writes a key on every frame"); for (int k = 0; k < 2; ++k) { X.set("kind", k); X.render(shots[3], 0, 0, w, h); Img* p = plate(shots[3]); Img o = xo; for (size_t q = 0; q < o.d.size(); q += 4) for (int i = 0; i < 3; ++i) o.d[q + i] += p->d[q + i] * (1 - o.d[q + 3]); ppm(pic + "/transform" + std::to_string(k) + ".ppm", o); }
    X.image("Source", plate(shots[3])); X.set("mode", 1); X.render(shots[3], 0, 0, w, h); ppm(pic + "/stab.ppm", xo);
    mini::Plugin P(so, "com.aguapanelafx.APFX.AllTrackerCornerPin"); P.project(w, h); P.image("Source", &tex); P.image("Track", nullptr); Img po(w, h); P.image("Output", &po); P.setText("trackFile", file); P.create(); P.changed("fromArea"); P.changed("bake"); check((int)P.desc.p["to3"]->keys.size() == m->frames, "corner pin: bake"); for (int i : { 2, 3 }) { P.render(shots[i], 0, 0, w, h); Img* p = plate(shots[i]); Img o = po; for (size_t q = 0; q < o.d.size(); q += 4) for (int k = 0; k < 3; ++k) o.d[q + k] += p->d[q + k] * (1 - o.d[q + 3]); ppm(pic + "/pin" + std::to_string(i) + ".ppm", o); }
    // a point put right by hand
    { std::vector<double> mv; const int t = shots[3]; m->moveAt(t, &mv); double gx = 0, gy = 0; int k = 0; for (int y = 0; y < m->ny; ++y) for (int x = 0; x < m->nx; ++x) if (m->inside[y * m->nx + x]) { gx += m->x0 + x * m->step; gy += m->y0 + y * m->step; ++k; } gx /= k; gy /= k; const auto a = m->moveOf(mv, gx, gy);
      T.set("fixes", 1); T.set("fixPoint1", gx, gy); T.changed("fixHere1", kOfxTypeParameter, t); auto& key = T.desc.p["fixPlace1"]->keys; check(key.size() == 1 && std::hypot(key.begin()->second[0] - gx - a.x, key.begin()->second[1] - gy - a.y) < .01, "key: starts where it is tracked");
      key.begin()->second[0] += 9; key.begin()->second[1] -= 6; T.changed("refine"); APFXTrack::MeshPtr q = APFXTrack::loadMesh(T.desc.p["trackFile"]->s); q->moveAt(t, &mv); const auto e = q->moveOf(mv, gx, gy); check(std::hypot(e.x - a.x - 9, e.y - a.y + 6) < 1.5, "the surface goes through the point put right", std::hypot(e.x - a.x - 9, e.y - a.y + 6)); }
    T.set("referenceFrame", ref + 1); T.changed("refine"); check(T.desc.p["status"]->s.find("press track") != std::string::npos, "another reference frame needs the AI again");
    printf(bad ? "%d BAD\n" : "all good\n", bad); return bad != 0;
}
