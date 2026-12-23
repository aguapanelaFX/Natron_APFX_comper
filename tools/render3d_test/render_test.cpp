// SOLVFX: ScanlineRender test bench. Writes raw float images (compare.py reads them) and prints times.
// g++ -O2 -std=c++17 -I<Engine/Solv3D> render_test.cpp SolvScanline.cpp SolvScene.cpp ... -pthread
#include "SolvScanline.h"
#include <chrono>
#include <cstdio>
#include <cmath>
#include <string>
using namespace Solv3D;
static double now() { return std::chrono::duration<double>( std::chrono::steady_clock::now().time_since_epoch() ).count(); }

std::shared_ptr<TexImage> checker(int n, bool holes)
{
    std::shared_ptr<TexImage> t = std::make_shared<TexImage>();
    t->w = t->h = n; t->fx2 = t->fy2 = n; t->data.resize( (size_t)n * n * 4 );
    for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) {
        const bool c = ( (x * 8 / n) + (y * 8 / n) ) & 1;
        float* p = &t->data[( (size_t)y * n + x ) * 4];
        const float a = holes && !c ? 0.f : 1.f;
        p[0] = a * (c ? .8f : .15f); p[1] = a * (c ? .3f : .5f); p[2] = a * .25f; p[3] = a;
    }
    t->buildMips();
    return t;
}
std::shared_ptr<TexImage> sky()
{
    std::shared_ptr<TexImage> t = std::make_shared<TexImage>();
    t->w = 256; t->h = 128; t->fx2 = 256; t->fy2 = 128; t->data.resize(256 * 128 * 4);
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 256; ++x) {
        float* p = &t->data[(y * 256 + x) * 4]; const float v = y / 127.f;
        const float sun = std::exp( -( (x - 60) * (x - 60) + (y - 95) * (y - 95) ) / 40.f ) * 12.f;
        p[0] = .2f + .3f * v + sun; p[1] = .25f + .4f * v + sun * .9f; p[2] = .3f + .6f * v + sun * .7f; p[3] = 1.f;
    }
    return t;
}
void add(Scene& s, const std::string& path, std::shared_ptr<Mesh> m, const Mat4& xf, const Material& mt, std::shared_ptr<TexImage> tex = nullptr)
{
    Prim& p = s.define(path, PrimType::Mesh); p.local = xf; p.mesh = m; m->material = mt; m->texture = tex;
}
void light(Scene& s, const std::string& path, const std::string& kind, const Vec3& pos, const Vec3& rot, double i, bool sh)
{
    Prim& p = s.define(path, PrimType::Light); p.light = std::make_shared<Light>(); p.light->kind = kind; p.light->intensity = i;
    p.light->castShadows = sh; p.light->shadowSoftness = kind == "distant" ? 2. : .4; p.local = Mat4::trs( pos, rot, Vec3(1, 1, 1) );
}
void camera(Scene& s, const Vec3& pos, const Vec3& rot)
{
    Prim& p = s.define("/cam", PrimType::Camera); p.camera = std::make_shared<Camera>(); p.local = Mat4::trs( pos, rot, Vec3(1, 1, 1) );
}
Material mat(double r, double g, double b) { Material m; m.baseColor = Vec3(r, g, b); m.emission = 0.; return m; }

Scene makeScene(const std::string& name, double t)
{
    Scene s;
    Material floorM = mat(.5, .5, .5); floorM.specular = 1.; floorM.roughness = 0.; floorM.ior = 1.8;
    if (name == "cards") { // stacked cards with holes
        camera( s, Vec3(0, 0, 10), Vec3() );
        for (int i = 0; i < 3; ++i) { Material m; add( s, "/c" + std::to_string(i), makeCard(6, 6), Mat4::translate( Vec3(-1 + i, .4 * i, -i * 1.5) ), m, checker(256, true) ); }
        return s;
    }
    if (name == "displace") {
        camera( s, Vec3(0, 2, 9), Vec3(-8, 0, 0) );
        std::shared_ptr<TexImage> bump = std::make_shared<TexImage>();
        bump->w = bump->h = 512; bump->fx2 = bump->fy2 = 512; bump->data.resize(512 * 512 * 4);
        for (int y = 0; y < 512; ++y) for (int x = 0; x < 512; ++x) { const float v = .5f + .5f * std::sin(x * 6.2831853f / 64) * std::sin(y * 6.2831853f / 64); for (int c = 0; c < 4; ++c) bump->data[(y * 512 + x) * 4 + c] = c < 3 ? v : 1.f; }
        bump->buildMips();
        Material m = mat(.7, .6, .5); m.specular = .4; m.roughness = .3; m.maps[Material::eMapDisplacement] = bump; m.displacementScale = .35;
        add( s, "/ball", makeSphere(1.3, 24, 48), Mat4::translate( Vec3(-2.2, 1.4, 0) ), m );
        add( s, "/cube", makeCube(1.8), Mat4::trs( Vec3(1.2, 1.1, 0), Vec3(0, 35, 0), Vec3(1, 1, 1) ), m );
        m.displacementScale = .15; add( s, "/ground", makeCard(14, 14), Mat4::rotateXYZ( Vec3(-90, 0, 0) ), m );
        light( s, "/sun", "distant", Vec3(), Vec3(-35, 40, 0), 1.1, true );
        return s;
    }
    camera( s, Vec3(0, 3, 12), Vec3(-10, 0, 0) );
    const int d = name == "heavy" ? 700 : 40;
    add( s, "/floor", makeCard(30, 30), Mat4::rotateXYZ( Vec3(-90, 0, 0) ), floorM, checker(512, false) );
    Material red = mat(.8, .15, .1); red.specular = .5; red.roughness = .3; red.coat = .3;
    Material metal = mat(.9, .75, .4); metal.metalness = 1.; metal.roughness = .15;
    add( s, "/ball", makeSphere(1.5, d, d), Mat4::translate( Vec3(-2 + t * 1.5, 1.5, 0) ), red );
    add( s, "/metal", makeSphere(1.2, d, d), Mat4::translate( Vec3(2, 1.2, 1) ), metal );
    add( s, "/box", makeCube(1.5), Mat4::trs( Vec3(0, .75, 3), Vec3(0, 30 + 40 * t, 0), Vec3(1, 1, 1) ), mat(.2, .4, .8) );
    light( s, "/sun", "distant", Vec3(), Vec3(-45, 40, 0), 1., true );
    light( s, "/spot", "spot", Vec3(3, 8, 6), Vec3(-50, 20, 0), 1., true );
    light( s, "/pt", "point", Vec3(-5, 4, 4), Vec3(), .5, true );
    Prim& dome = s.define("/dome", PrimType::Light); dome.light = std::make_shared<Light>(); dome.light->kind = "dome"; dome.light->texture = sky(); dome.light->intensity = .6;
    return s;
}
void save(const std::string& f, const std::vector<float>& v, int w, int h, int c)
{
    if ( v.empty() ) return;
    FILE* o = fopen(f.c_str(), "wb"); int hd[3] = { w, h, c }; fwrite(hd, 4, 3, o); fwrite(v.data(), 4, v.size(), o); fclose(o);
}
#ifndef SETTINGS
#define SETTINGS(st, aov)
#endif
int main(int argc, char** argv)
{
    const std::string name = argv[1], out = argv[2];
    ScanlineSettings st; st.width = argc > 3 ? atoi(argv[3]) : 640; st.height = argc > 4 ? atoi(argv[4]) : 360;
    st.formatX2 = st.width; st.formatY2 = st.height; st.samples = argc > 5 ? atoi(argv[5]) : 4;
    const int blur = argc > 6 ? atoi(argv[6]) : 1; st.timeSamples = blur;
    std::vector<Scene> sc; std::vector<const Scene*> ps; const int n = std::min(blur, 5);
    for (int i = 0; i < n; ++i) sc.push_back( makeScene(name, n > 1 ? i / (n - 1.) * .5 : 0.) );
    for (Scene& x : sc) ps.push_back(&x);
    std::vector<float> img, sh, dep, refl, base, ao; ScanlineAOV aov; aov.shadow = &sh; aov.depth = &dep; aov.pass[eScanlinePassReflection] = &refl; aov.pass[eScanlinePassBase] = &base;
    SETTINGS(st, aov);
    double b = 1e9;
    for (int r = 0; r < (st.samples > 1 ? 1 : 3); ++r) { const double t0 = now();
        scanlineRenderSteps(ps, "/cam", st, [](const std::shared_ptr<void>& h) { return (const TexImage*)h.get(); }, nullptr, &img, aov); b = std::min(b, now() - t0); }
    printf("%-8s %dx%d %d spp: %.0f ms\n", name.c_str(), st.width, st.height, st.samples, b * 1000);
    save(out + ".rgba", img, st.width, st.height, 4); save(out + ".shadow", sh, st.width, st.height, 1); save(out + ".depth", dep, st.width, st.height, 1);
    save(out + ".refl", refl, st.width, st.height, 3); save(out + ".ao", ao, st.width, st.height, 1);
}
