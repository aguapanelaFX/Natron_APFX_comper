// Checks of Particles2D. See run2d.sh
#include "Plugins/APFX/Common/APFXParticles.h"
#include "tools/apfx_test/minihost.h"
#include <chrono>
#include <cstdio>
using mini::Img;
using mini::Plugin;
namespace P = APFXParticles;

static int bad = 0;
static void check(const char* n, bool ok, double v) { printf("%s %s (%.4g)\n", ok ? "ok  " : "FAIL", n, v); bad += !ok; }
static double now() { return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now().time_since_epoch() ).count(); }
static double most(const Img& a, const Img& b) { double e = 0; for (size_t i = 0; i < a.d.size(); ++i) { e = std::max( e, (double)std::fabs(a.d[i] - b.d[i]) ); } return e; }
static double total(const Img& a, int c) { double s = 0; for (size_t i = c; i < a.d.size(); i += 4) { s += a.d[i]; } return s; }

static void
save(const std::string& dir, const std::string& name, Img& o, int W, int H)
{
    if ( dir.empty() ) { return; }
    FILE* f = fopen( (dir + "/" + name + ".ppm").c_str(), "wb" );
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (int y = H - 1; y >= 0; --y) {
        for (int x = 0; x < W; ++x) {
            for (int c = 0; c < 3; ++c) { fputc( (int)( 255.f * std::pow( std::min( 1.f, std::max(0.f, o.px(x, y)[c]) ), 1 / 2.2f ) + .5f ), f ); }
        }
    }
    fclose(f);
}

int
main(int argc, char** argv)
{
    const std::string so = argv[1], id = "com.aguapanelafx.APFX.Particles2D", dir = argc > 2 ? argv[2] : "";
    const int W = 1920, H = 1080;
    Img plate(W, H), matte(W, H), o(W, H), o2(W, H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            float* c = plate.px(x, y);
            const float g = .03f + .12f * y / H;
            c[0] = g * .8f; c[1] = g; c[2] = g * 1.3f; c[3] = 1.f;
            const float m = std::hypot(x - 700.f, y - 400.f) < 150 ? 1.f : 0.f;
            for (int k = 0; k < 4; ++k) { matte.px(x, y)[k] = m; }
        }
    }
    const auto make = [&](Plugin& p, int preset, Img* out) {
        p.image("Source", &plate);
        p.image("Output", out);
        p.project(W, H);
        p.create();
        if (preset >= 0) { p.set("preset", preset + 1); p.changed("preset"); }
    };
    // ---- every preset
    for (int i = 0; i < P::kPresets; ++i) {
        Plugin p(so, id);
        make(p, i, &o);
        if (P::preset(false, i).from == 1) { p.set("point", 960, 300); }
        const double a = now();
        const int st = p.render(40, 0, 0, W, H);
        const double ms = now() - a;
        double nan = 0;
        for (float v : o.d) { nan += !std::isfinite(v); }
        check( (std::string("preset ") + P::preset(false, i).name + ": ms").c_str(), st == 0 && nan == 0 && most(o, plate) > .01, ms );
        save(dir, std::string("p") + char('0' + i), o, W, H);
    }
    // ---- the same in pieces, in any order, on one or many processors
    for (int i : { 2, 4, 7 }) {
        Plugin p(so, id), q(so, id);
        make(p, i, &o);
        make(q, i, &o2);
        p.render(33, 0, 0, W, H);
        q.render(80, 0, 0, W, H);
        for (int y = 0; y < H; y += 270) { for (int x = 0; x < W; x += 640) { q.render(33, x, y, x + 640, y + 270); } }
        check("pieces = whole frame", most(o, o2) < 1e-6, most(o, o2));
    }
    // ---- half size preview: same picture, smaller
    {
        Plugin p(so, id);
        make(p, 2, &o);
        p.set("output", 1);
        p.render(20, 0, 0, W, H);
        const double a = total(o, 3);
        Img half(W / 2, H / 2), hp(W / 2, H / 2);
        p.image("Output", &half);
        p.image("Source", &hp);
        p.render(20, 0, 0, W / 2, H / 2, false, .5);
        const double r = total(half, 3) * 4 / a;
        check("half size preview: same amount of light", std::fabs(r - 1) < .03, r);
    }
    // ---- density does not change over time, and it flows without jumps
    {
        Plugin p(so, id);
        make(p, 2, &o);
        p.set("output", 1);
        double lo = 1e30, hi = 0;
        for (int t = 1; t <= 900; t += 60) { p.render(t, 0, 0, W, H); const double s = total(o, 3); lo = std::min(lo, s); hi = std::max(hi, s); }
        check("snow: equally dense over time (most / least)", hi / lo < 1.2, hi / lo);
    }
    // ---- births: about the asked number
    {
        P::Emission e;
        e.amount = [](double) { return 500.; };
        e.life = 40;
        e.before = true;
        double n = 0;
        for (int t = 0; t < 100; ++t) { n += P::births(e, t * 7.3).size() / 100.; }
        check("as many as asked for (500)", std::fabs(n - 500) < 15, n);
        e.before = false;
        e.start = 10;
        check( "none before the first frame", P::births(e, 9.9).empty(), (double)P::births(e, 9.9).size() );
        e.burst = 300;
        e.amount = [](double) { return 0.; };
        check("burst", P::births(e, 11).size() == 300, (double)P::births(e, 11).size());
    }
    // ---- matte: born inside
    {
        Plugin p(so, id);
        make(p, 4, &o);
        p.image("Matte", &matte);
        p.changed("Matte", kOfxTypeClip);
        p.set("output", 1);
        p.set("speed", 0); p.set("gravity", 0); p.set("turbulence", 0); p.set("shutter", 0); p.set("streak", 0);
        double ms = now();
        p.render(60, 0, 0, W, H);
        ms = now() - ms;
        double in = 0, out = 0;
        for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { (std::hypot(x - 700.f, y - 400.f) < 156 ? in : out) += o.px(x, y)[0]; } }
        check("matte: born inside (light outside / inside)", in > 0 && out < in * .002, out / in);
        p.set("from", 3);
        p.render(60, 0, 0, W, H);
        in = out = 0;
        for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { const float r = std::hypot(x - 700.f, y - 400.f); (r > 138 && r < 162 ? in : out) += o.px(x, y)[0]; } }
        check("matte edges: born on the edge", in > 0 && out < in * .01, out / in);
        // moves with a tracker
        p.set("from", 1); p.set("point", 500, 500); p.set("area", 0);
        p.render(60, 0, 0, W, H);
        double cx = 0, s = 0;
        for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { cx += o.px(x, y)[0] * (x + .5); s += o.px(x, y)[0]; } }
        check("point: where it is", std::fabs(cx / s - 500) < .05, cx / s);
    }
    // ---- motion blur keeps the light
    {
        std::vector<P::Dot> d(1);
        P::Dot& q = d[0];
        q.x = 200.3f; q.y = 150.7f; q.r = 5; q.rgb[0] = q.rgb[1] = q.rgb[2] = 1; q.alpha = .001f; q.alpha = 1; q.glow = 1; q.roll = 0; q.variant = 0; q.depth = 0;
        const P::ParallelFor one = [](const std::function<void (int, int)>& f, int n) { f(0, n); };
        for (int shape : { 0, 3 }) {
            double s[3];
            for (int k = 0; k < 3; ++k) {
                q.mx = k == 0 ? 0 : 60; q.my = k == 2 ? 40 : 0;
                std::vector<float> a(400 * 300 * 4, 0.f);
                P::drawDots(d, shape ? P::spriteOf(shape).get() : nullptr, a.data(), 400, 300, 0, 0, one);
                s[k] = 0;
                for (size_t i = 0; i < a.size(); i += 4) { s[k] += a[i]; }
            }
            check(shape ? "motion blur keeps the light: picture" : "motion blur keeps the light: soft dot", std::fabs(s[1] / s[0] - 1) < .03 && std::fabs(s[2] / s[0] - 1) < .03, s[2] / s[0]);
        }
        q.mx = q.my = 0;
        double s[2];
        for (int k = 0; k < 2; ++k) {
            q.r = k ? .3f : 3.f;
            std::vector<float> a(400 * 300 * 4, 0.f);
            P::drawDots(d, nullptr, a.data(), 400, 300, 0, 0, one);
            s[k] = 0;
            for (size_t i = 0; i < a.size(); i += 4) { s[k] += a[i]; }
        }
        check("tiny ones fade instead of growing", std::fabs(s[1] / s[0] * 100 - 1) < .1, s[1] / s[0] * 100);
    }
    // ---- a lot of them
    {
        Plugin p(so, id);
        make(p, 2, &o);
        p.set("amount", 50000);
        const double a = now();
        p.render(20, 0, 0, W, H);
        check("50000 snow flakes: ms", now() - a < 5000, now() - a);
    }
    printf(bad ? "%d failed\n" : "all passed\n", bad);

    return bad;
}
