// Pictures for the manual: the plates of plates.py through the real nodes. shots.sh
#include "tools/apfx_test/minihost.h"
#include "Engine/Solv3D/Deep/SolvDeepOps.h"
#include <cmath>
using mini::Img; using mini::Plugin;
static const int W = 1280, H = 720; static std::string dir, so;
static Img load(const char* n) { Img i(W, H); FILE* f = fopen((dir + "/" + n + ".raw").c_str(), "rb"); if (!f || fread(i.d.data(), 4, i.d.size(), f) != i.d.size()) { printf("no %s\n", n); exit(1); } fclose(f); return i; }
static float enc(float v) { v = std::min(1.f, std::max(0.f, v)); return v <= .0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - .055f; }
static void save(Img& a, const char* n, bool raw = false) { FILE* f = fopen((dir + "/" + n + ".ppm").c_str(), "wb"); fprintf(f, "P6\n%d %d\n255\n", W, H); for (int y = H - 1; y >= 0; --y) for (int x = 0; x < W; ++x) for (int c = 0; c < 3; ++c) { const float v = a.px(x, y)[c]; fputc((int)((raw ? std::min(1.f, std::max(0.f, v)) : enc(v)) * 255 + .5f), f); } fclose(f); }
struct Node : Plugin { Img out; Node(const char* id, Img* src) : Plugin(so, std::string("com.aguapanelafx.APFX.") + id), out(W, H) { image("Source", src); image("Output", &out); project(W, H); } Img& run() { create(); const int s = render(1, 0, 0, W, H); if (s) printf("status %d\n", s); return out; } };
static Img over(Img& a, Img& b) { Img o(W, H); for (size_t i = 0; i < o.d.size(); ++i) o.d[i] = a.d[i] + b.d[i] * (1 - a.d[i | 3]); return o; }
int main(int, char** v)
{
    so = v[1]; dir = v[2]; Img town = load("town"), depth = load("town_depth"), green = load("green"), wall = load("wall"), matte = load("wall_matte");
    save(town, "town"); save(green, "green"); save(wall, "wall");
    { Img d(W, H); for (int i = 0; i < W * H; ++i) for (int c = 0; c < 4; ++c) d.d[i * 4 + c] = c == 3 ? 1 : 1 - std::log(depth.d[i * 4] / 100) / std::log(40.f); save(d, "depth", true); }
    { Node n("ZDefocus", &town); n.image("Depth", &depth); n.set("focalPlane", 200); n.set("depthOfField", 20); n.set("size", 26); n.set("maximum", 26); n.set("blades", 6); n.set("roundness", .3); save(n.run(), "zdefocus"); n.set("output", 1); save(n.run(), "zdefocus_plane"); }
    { Node n("ExpoGlow", &town); n.set("intensity", .55); n.set("size", .5); save(n.run(), "glow"); }
    { Node n("Halation", &town); n.set("intensity", 1.); n.set("size", 3); save(n.run(), "halation"); }
    { Node n("ChromaticAberration", &town); n.set("lateral", 1.4); n.set("center", W / 2, H / 2); n.set("mode", 1); save(n.run(), "aberration"); }
    { Node n("Look", &town); n.set("exposure", .4); n.set("contrast", .25); n.set("temperature", -.35); n.set("saturation", 1.1); n.set("shadows", .2); Img l = n.run(); save(l, "look"); }
    { Node n("Grain", &town); n.set("amount", .8); n.set("size", 2.4, 2.4, 2.8); Img g = n.run(); save(g, "grain"); }
    // green screen: key, despill, over the town out of focus
    Node k("ScreenKey", &green); k.run(); k.changed("analyse"); k.set("output", 2); save(k.run(), "key_alpha", true); k.set("output", 0); Img keyed = k.run();
    Node d("Despill", &green); d.set("screenMode", 0); d.set("edges", 0); Img clean = d.run(); save(clean, "despill");
    for (int i = 0; i < W * H; ++i) { const float a = keyed.d[i * 4 + 3]; for (int c = 0; c < 3; ++c) { const float s = green.d[i * 4 + c]; (void)s; clean.d[i * 4 + c] *= a; } clean.d[i * 4 + 3] = a; }
    Node z("ZDefocus", &town); z.image("Depth", &depth); z.set("focalPlane", 40); z.set("size", 24); z.set("maximum", 30); Img bg = z.run(); save(bg, "bg");
    Img raw = green; for (int i = 0; i < W * H; ++i) { const float a = keyed.d[i * 4 + 3]; for (int c = 0; c < 3; ++c) raw.d[i * 4 + c] *= a; raw.d[i * 4 + 3] = a; }
    Img c1 = over(raw, bg), c2 = over(clean, bg); save(c1, "comp_spill"); save(c2, "comp");
    // fog in deep: even, and with noise in 3D
    { using namespace SolvDeep; Flat c, z; c.reset(0, 0, W, H); z.reset(0, 0, W, H); std::copy(town.d.begin(), town.d.end(), c.d.begin()); std::copy(depth.d.begin(), depth.d.end(), z.d.begin()); const ImagePtr d = fromFlat(c, &z, 0, 0, 0, 1, 0, 0, threadedRows);
      const RayFn ray = [](double x, double y) { Ray r; r.d[0] = (x - W / 2.) / W * 1.1; r.d[1] = (y - 290) / W * 1.1; return r; }; const float col[3] = { .52f, .36f, .36f }; Noise n; n.size[0] = n.size[2] = 300; n.size[1] = 90; n.coverage = .36; n.softness = .4; n.detail = 5;
      for (int k = 0; k < 2; ++k) { const ImagePtr f = k ? noisyFog(0, 0, W, H, 120, 1500, .985, col, .3, nullptr, 0, n, ray, 16, d.get(), threadedRows) : fog(0, 0, W, H, 120, 1500, .55, col, .3, nullptr, 0, threadedRows); Flat o; o.reset(0, 0, W, H); flattenImage(*combine({ d, f }, threadedRows), &o, nullptr, eDepthFront, threadedRows); Img i(W, H); std::copy(o.d.begin(), o.d.end(), i.d.begin()); save(i, k ? "fog_noise" : "fog_even"); } }
    // clean-up
    { Node n("Inpaint", &wall); n.image("Matte", &matte); n.set("fill", 1); n.set("quality", 2); n.set("patchSize", 11); n.set("searchArea", 420); save(n.run(), "inpaint"); n.set("fill", 0); save(n.run(), "inpaint_smooth"); save(matte, "wall_matte", true); }
}
