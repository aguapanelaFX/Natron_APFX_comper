// The fog pictures of the manual, with the presets of the node. See fog.sh
#include "Engine/Solv3D/SolvFog.h"
#include "Engine/Solv3D/SolvScanline.h"
#include <cmath>
#include <cstdio>
#include "presets.h"
using namespace Solv3D; typedef std::vector<float> Buf; static const int W = 1920, H = 1080; static std::string dir;
static void save(const char* name, const Buf& o) { FILE* f = fopen( (dir + "/" + name + ".ppm").c_str(), "wb" ); fprintf(f, "P6 %d %d 255\n", W, H); for (int y = H - 1; y >= 0; --y) for (int x = 0; x < W; ++x) for (int c = 0; c < 3; ++c) { const float v = std::max(0.f, o[(size_t)(y * W + x) * 4 + c]); fputc( (int)( 255.f * std::min( 1.f, std::pow(v / (1 + .25f * v), 1 / 2.2f) ) + .5f ), f ); } fclose(f); }
static void mesh(Scene* s, const std::string& n, const std::shared_ptr<Mesh>& m, const Mat4& at, const Vec3& col, double unlit) { Prim& p = s->define(n, PrimType::Mesh); m->material.baseColor = col; m->material.emission = unlit; p.mesh = m; p.local = at; p.castShadow = p.receiveShadow = true; }
static Mat4 box(double x, double y, double z, double sx, double sy, double sz) { return Mat4::translate( Vec3(x, y, z) ) * Mat4::scale( Vec3(sx, sy, sz) ); }
static Prim& light(Scene* s, const std::string& n, const char* kind, const Mat4& at, const Vec3& c, double k) { Prim& p = s->define(n, PrimType::Light); p.light = std::make_shared<Light>(); p.light->kind = kind; p.light->color = c; p.light->intensity = k; p.light->castShadows = true; p.light->shadowSoftness = 1; p.local = at; return p; }
static void town(Scene* s, bool night)
{
    Prim& p = s->define("/cam", PrimType::Camera); p.camera = std::make_shared<Camera>(); p.camera->nearClip = 1; p.camera->farClip = 1e6; p.local = Mat4::translate( Vec3(-60, 175, 2200) ) * eulerMatrix(Vec3(3, -2, 0), 4);
    const Vec3 wall = night ? Vec3(.10, .10, .11) : Vec3(.30, .28, .27);
    for (int i = 0; i < 70; ++i) { const double z = 900 - (i * 1171 % 15000), side = i & 1 ? 1 : -1, w = 380 + i * 31 % 300, x = side * (480 + w / 2 + (i % 3) * 620), hh = 420 + i * 197 % 1300; const Vec3 c = wall * (.7 + (i * 37 % 10) * .05); mesh(s, "/t" + std::to_string(i), makeCube(1), box(x, hh / 2, z, w, hh, 420), c, 0); mesh(s, "/r" + std::to_string(i), makeCube(1), box(x, hh + 9, z, w + 24, 18, 444), c * .6, 0);
        for (int r = 0; (i % 3 == 0) && r < (int)(hh / 130); ++r) for (int k = 0; k < 3; ++k) if ( (i * 7 + r * 5 + k * 3) % 4 ) mesh( s, "/w" + std::to_string(i * 100 + r * 10 + k), makeCube(1), box(x - side * w / 2, 80 + r * 130, z - 130 + k * 130, 6, 74, 48), night && (i + r + k) % 3 == 0 ? Vec3(1.2, .75, .35) : Vec3(.05, .06, .075), night ? 1 : .3 ); }
    for (int i = 0; i < 12; ++i) { const double x = i & 1 ? 300 : -300, z = 1100 - i * 520., in = i & 1 ? -1 : 1; mesh(s, "/p" + std::to_string(i), makeCylinder(8, 430, 12, true), Mat4::translate( Vec3(x, 215, z) ), Vec3(.03, .03, .035), 0); mesh(s, "/a" + std::to_string(i), makeCube(1), box(x + in * 40, 428, z, 90, 8, 8), Vec3(.03, .03, .035), 0); mesh(s, "/l" + std::to_string(i), makeCube(1), box(x + in * 80, 421, z, 34, 8, 20), night ? Vec3(5, 3.4, 1.7) : Vec3(.5, .5, .5), 1);
        if (night && i < 8) { Prim& q = light(s, "/s" + std::to_string(i), "spot", Mat4::translate( Vec3(x + in * 80, 414, z) ) * eulerMatrix(Vec3(-90, 0, 0), 4), Vec3(1, .68, .36), 900); q.light->falloff = 1; q.light->coneAngle = 74; q.light->conePenumbra = 14; } }
    // somebody in the street
    mesh(s, "/body", makeCylinder(20, 100, 24, true), Mat4::translate( Vec3(70, 95, 620) ), Vec3(.04, .04, .05), 0); mesh(s, "/head", makeSphere(15, 16, 24), Mat4::translate( Vec3(70, 163, 620) ), Vec3(.05, .04, .04), 0); for (int k = -1; k < 2; k += 2) mesh(s, "/leg" + std::to_string(k), makeCylinder(8, 60, 16, true), Mat4::translate( Vec3(70 + k * 10, 30, 620) ), Vec3(.03, .03, .035), 0);
    mesh(s, "/sky", makeSphere(60000, 24, 48), Mat4(), night ? Vec3(.012, .016, .028) : Vec3(.42, .52, .66), 1); s->find("/sky")->castShadow = false; mesh(s, "/floor", makeCard(1, 1, 1, 1), eulerMatrix(Vec3(-90, 0, 0), 4) * Mat4::scale( Vec3(60000, 60000, 1) ), night ? Vec3(.07, .07, .08) : Vec3(.16, .16, .165), 0);
    if (!night) { Prim& q = light(s, "/sun", "distant", eulerMatrix(Vec3(-38, 48, 0), 4), Vec3(1, .9, .76), 2.2); q.light->shadowResolution = 4096; q.light->shadowSoftness = .3; Prim& a = light(s, "/sky_light", "ambient", Mat4(), Vec3(.62, .75, 1), .42); a.light->castShadows = false; }
}
int main(int, char** v)
{
    dir = v[1]; const char* names[5] = { "fogbank_off", "fogbank_ground", "fogbank_bank", "fogbank_haze", "fogbank_wisps" };
    for (int k = 0; k < 7; ++k) {
        Scene s; town(&s, k > 4); ScanlineSettings st; st.width = st.formatX2 = W; st.height = st.formatY2 = H; st.samples = 4; st.ambient = k > 4 ? .1 : .32;
        if ( k && (k != 5) ) {
            const FogPreset& p = kFogPresets[k > 4 ? 0 : k - 1]; Fog f = fogOf(p, 40); Mat4 at = Mat4::translate( Vec3(0, 0, -400) ) * fogPlace(p);
            if (k > 4) { f = Fog(); f.density = .28; f.light = 1; f.forward = .3; f.fade = 400; f.nearColor = f.farColor = Vec3(1, 1, 1); f.sheets = 40; f.looks = 3; f.feather[3] = .5; f.feather[5] = .3; f.layer[0].amount = .6; f.layer[0].noise.size[0] = f.layer[0].noise.size[2] = 500; f.layer[0].noise.size[1] = 160; at = box(0, 600, -700, 2400, 1200, 5200); } else for (int c = 0; c < 1; ++c) { f.nearColor = f.nearColor * 1.35; f.farColor = f.farColor * 1.35; }
            Prim& q = s.define("/fog", PrimType::Xform); q.fog = std::make_shared<Fog>(f); q.local = at;
        }
        Buf o; scanlineRenderSteps(std::vector<const Scene*>(1, &s), "/cam", st, [](const std::shared_ptr<void>&) { return (const TexImage*)nullptr; }, nullptr, &o, ScanlineAOV()); save(k < 5 ? names[k] : k == 5 ? "fogbank_night" : "fogbank_lights", o); printf("%d\n", k); fflush(stdout);
    }
}
