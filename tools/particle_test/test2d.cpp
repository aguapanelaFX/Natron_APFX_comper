// Checks of Particles2D. See run2d.sh
#include "Plugins/APFX/Common/APFXParticles.h"
#include "tools/apfx_test/minihost.h"
#include <chrono>
#include <cstdio>
#include <set>
#include <map>
#include <functional>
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
        P::Drawing g;
        g.dots.resize(1);
        g.sprites.push_back( P::spriteOf(3) );
        P::Dot& q = g.dots[0];
        q.x = 200.3f; q.y = 150.7f; q.r = 5; q.glow = 1;
        const P::ParallelFor one = [](const std::function<void (int, int)>& f, int n) { f(0, n); };
        const auto light = [&]() { std::vector<float> a(400 * 300 * 4, 0.f); P::drawDots(g, a.data(), 400, 300, 0, 0, one); double s = 0; for (size_t i = 0; i < a.size(); i += 4) { s += a[i]; } return s; };
        for (int shape : { -1, 0 }) {
            double s[3];
            q.sprite = shape;
            for (int k = 0; k < 3; ++k) {
                q.mx = k == 0 ? 0 : 60; q.my = k == 2 ? 40 : 0;
                s[k] = light();
            }
            check(shape == 0 ? "motion blur keeps the light: picture" : "motion blur keeps the light: soft dot", std::fabs(s[1] / s[0] - 1) < .03 && std::fabs(s[2] / s[0] - 1) < .03, s[2] / s[0]);
        }
        q.mx = q.my = 0; q.sprite = -1;
        q.r = 3; const double a = light();
        q.r = .3f; const double b = light();
        check("tiny ones fade instead of growing", std::fabs(b / a * 100 - 1) < .1, b / a * 100);
        // wide and turned: the same as high
        q.sprite = 0; q.r = 12; q.sx = 2; const double w = light();
        q.sx = 1; const double n = light();
        check("twice as wide = twice the light", std::fabs(w / n - 2) < .02, w / n);
    }
    // ---- images: how many of each, colours, frames, flips
    {
        Img red(64, 64), blue(64, 64), empty(W, H);
        for (int i = 0; i < 64 * 64; ++i) { red.d[i * 4] = red.d[i * 4 + 3] = 1; blue.d[i * 4 + 2] = blue.d[i * 4 + 3] = 1; }
        Plugin p(so, id);
        make(p, 4, &o);
        p.image("Image1", &red); p.changed("Image1", kOfxTypeClip);
        p.image("Image3", &blue); p.changed("Image3", kOfxTypeClip);
        p.set("output", 1); p.set("glow", 1); p.set("amount", 3000); p.set("point", 960, 540); p.set("area", 400); p.set("size", 4); p.set("sizeRandom", 1, 1); p.set("flicker", 0);
        p.set("colour", 1, 1, 1); p.set("colourEnd", 1, 1, 1); p.set("valueRandom", 1, 1); p.set("shutter", 0); p.set("streak", 0); p.set("weight1", 3); p.set("speed", 0); p.set("gravity", 0);
        const double t0 = now();
        check("images: renders", p.render(60, 0, 0, W, H) == 0, now() - t0);
        check("images: 3 to 1", std::fabs(total(o, 0) / total(o, 2) - 3) < .5 && total(o, 1) == 0, total(o, 0) / total(o, 2));
        p.set("weight3", 0); p.set("hue", 120);
        p.render(60, 0, 0, W, H);
        check("images: red turned by 120 degrees is green", total(o, 1) > 100 && total(o, 0) < total(o, 1) * .01 && total(o, 2) < total(o, 1) * .01, total(o, 0) / total(o, 1));
        p.set("hue", 0); p.set("hueRandom", -180, 180);
        p.render(60, 0, 0, W, H);
        check("images: every hue", total(o, 0) > 100 && std::fabs(total(o, 1) / total(o, 0) - 1) < 1 && total(o, 2) > 100, total(o, 1) / total(o, 0));
        p.set("hueRandom", 0, 0); p.set("saturation", 0);
        p.render(60, 0, 0, W, H);
        check("images: grey without saturation", std::fabs(total(o, 1) / total(o, 0) - 1) < 1e-4, total(o, 1) / total(o, 0));
        // sequence: every frame has its own brightness
        p.set("saturation", 1);
        std::map<int, Img> film;
        std::set<int> asked;
        for (int f = 1; f <= 40; ++f) { Img m(64, 64); for (int i = 0; i < 64 * 64; ++i) { m.d[i * 4] = f; m.d[i * 4 + 3] = 1; } film[f] = m; }
        p.sequence("Image1", &film[1], 1, 40, [&](double t) { asked.insert( (int)t ); return &film.at( (int)t ); });
        Img age(W, H, 1), sprite(W, H, 1), idm(W, H, 4), idn(W, H, 4), ido(W, H, 4), life(W, H, 1), size(W, H, 1);
        p.layer("particle_age", "A", &age); p.layer("particle_life", "A", &life); p.layer("particle_size", "A", &size); p.layer("particle_sprite", "A", &sprite);
        p.layer("particle_crypto00", "RGBA", &idm); p.layer("particle_crypto01", "RGBA", &idn); p.layer("particle_crypto02", "RGBA", &ido);
        p.planes.push_back(kFnOfxImagePlaneColour);
        p.set("play", 1); p.set("firstImage", 1); p.set("lastImage", 40); p.set("glow", 0); p.set("opacity", 1); p.set("amount", 300); p.set("size", 8); p.set("life", 30); p.set("loop", 0);
        p.set("rotationRandom", 0, 0); p.set("spin", 0);
        auto& ramp = p.desc.p.at("rampLife")->curves;
        ramp[P::eRampOpacity] = { { 0, 1 }, { 1, 1 } };
        ramp[P::eRampSize] = { { 0, .2 }, { 1, 1 } };
        p.render(60, 0, 0, W, H);
        double worst = 0, worstSize = 0, cover = 0; int n = 0;
        for (int i = 0; i < W * H; ++i) {
            if ( (idm.d[i * 4 + 1] > .999f) && (o.d[i * 4 + 3] > .999f) ) {
                ++n;
                worst = std::max( worst, std::fabs( o.d[i * 4] - std::min(40., 1 + std::floor( (double)age.d[i] + 1e-4 )) ) );
                worstSize = std::max( worstSize, std::fabs( size.d[i] - 8 * (.2 + .8 * life.d[i]) ) );
            }
            cover = std::max( cover, std::fabs( (double)idm.d[i * 4 + 1] + idm.d[i * 4 + 3] + idn.d[i * 4 + 1] + idn.d[i * 4 + 3] + ido.d[i * 4 + 1] + ido.d[i * 4 + 3] - o.d[i * 4 + 3] ) );
        }
        check("sequence: every particle plays it from its birth", n > 1000 && worst < .01, worst);
        check("sequence: only frames that are seen are read", asked.size() <= 41 && *asked.begin() == 1, (double)asked.size());
        check("ramp: size over life", worstSize < .05, worstSize);
        check("id matte: covers what the alpha covers", cover < .02, cover);
        // the same particle has the same number later
        std::set<unsigned> a, b;
        const auto ids = [&](std::set<unsigned>& r) { for (int i = 0; i < W * H; ++i) { if (idm.d[i * 4 + 1] > .5f) { unsigned u; memcpy(&u, &idm.d[i * 4], 4); r.insert(u); } } };
        ids(a);
        p.render(63, 0, 0, W, H);
        ids(b);
        int same = 0;
        for (unsigned u : a) { same += b.count(u); }
        check("id: stays the same", same > (int)a.size() * .75 && same < (int)a.size(), (double)same / a.size());
        // age ramp
        ramp[P::eRampSize] = { { 0, 1 }, { 1, 1 } };
        p.desc.p.at("rampAge")->curves[P::eRampSize] = { { 0, 0 }, { 1, 1 } };
        p.set("rampFrames", 40);
        p.render(60, 0, 0, W, H);
        worstSize = 0;
        for (int i = 0; i < W * H; ++i) { if (idm.d[i * 4 + 1] > .9f) { worstSize = std::max( worstSize, std::fabs( size.d[i] - 8. * std::min(1.f, age.d[i] / 40) ) ); } }
        check("ramp: size over age", worstSize < .05, worstSize);
    }
    // ---- the ID mattes in the node that reads them
    {
        Plugin p(so, id);
        make(p, 8, &o);
        p.set("output", 1); p.set("size", 14);
        Img a(W, H), b(W, H), c(W, H), out(W, H);
        std::string n[3] = { p.layer("particle_crypto00", "RGBA", &a), p.layer("particle_crypto01", "RGBA", &b), p.layer("particle_crypto02", "RGBA", &c) };
        p.planes.push_back(kFnOfxImagePlaneColour);
        p.render(20, 0, 0, W, H);
        Plugin q(so, "com.aguapanelafx.APFX.Cryptomatte");
        q.image("Source", &o); q.image("Output", &out);
        mini::Clip& src = *q.desc.clips.at("Source");
        Img* l[3] = { &a, &b, &c };
        for (int i = 0; i < 3; ++i) { src.layers[n[i]] = l[i]; src.props.S(kFnOfxImageEffectPropComponentsPresent, n[i], i); }
        q.project(W, H);
        q.create();
        // pick the first whole one
        unsigned bits = 0; double area = 0;
        for (int i = 0; i < W * H && !bits; ++i) { if (a.d[i * 4 + 1] > .99f) { memcpy(&bits, &a.d[i * 4], 4); } }
        for (int i = 0; i < W * H; ++i) { for (Img* m : l) { for (int k = 0; k < 4; k += 2) { unsigned u; memcpy(&u, &m->d[i * 4 + k], 4); if (u == bits) { area += m->d[i * 4 + k + 1]; } } } }
        char t[16];
        snprintf(t, 16, "<%08x>", bits);
        q.setText("matteList", t);
        q.render(20, 0, 0, W, H);
        check("id matte: the node takes one particle out", bits && area > 50 && std::fabs(total(out, 3) / area - 1) < 1e-3, area);
    }
    // ---- whole frame with a ramp: they live, nothing jumps, as many as before
    {
        Plugin p(so, id);
        make(p, 0, &o);
        p.set("output", 1); p.set("size", 8); p.set("flicker", 0);
        p.desc.p.at("rampLife")->curves[P::eRampSize] = { { 0, .5 }, { 1, 1.5 } };
        double lo = 1e30, hi = 0, jump = 0;
        for (int t = 30; t <= 600; t += 95) {
            p.render(t, 0, 0, W, H); const double s = total(o, 0); lo = std::min(lo, s); hi = std::max(hi, s);
            p.image("Output", &o2); p.render(t + 1, 0, 0, W, H); p.image("Output", &o);
            double e = 0; for (size_t i = 0; i < o.d.size(); i += 4) { e += std::fabs(o.d[i] - o2.d[i]); }
            jump = std::max(jump, e / s);
        }
        check("whole frame with a ramp: equally dense (most / least)", hi / lo < 1.35, hi / lo);
        check("whole frame with a ramp: no jumps (change from frame to frame)", jump < .5, jump);
    }
    // ---- things that they hit
    {
        Img solid(W, H);
        const auto draw = [&](Img& m, const std::function<bool(double, double)>& in) { for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { const float v = in(x + .5, y + .5) ? 1.f : 0.f; for (int k = 0; k < 4; ++k) { m.px(x, y)[k] = v; } } } };
        const auto within = [&](const Img& a, const std::function<bool(double, double)>& in) { double s = 0; for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { if (in(x + .5, y + .5)) { s += const_cast<Img&>(a).px(x, y)[3]; } } } return s; };
        const auto disc = [](double x, double y) { return std::hypot(x - 960, y - 400) < 200; };
        const auto deep = [](double x, double y) { return std::hypot(x - 960, y - 400) < 192; };
        draw(solid, disc);
        const char* names[4] = { "bounce", "slide", "stick", "disappear" };
        Img* clean = new Img(W, H);
        for (int how = 0; how < 4; ++how) {
            Plugin p(so, id);
            make(p, 4, &o);
            p.image("Source", nullptr);
            p.set("output", 1); p.set("point", 960, 900); p.set("size", 1.5); p.set("shutter", 0); p.set("streak", 0); p.set("before", 1); p.set("flicker", 0); p.set("glow", 0);
            p.set("life", 90); p.set("amount", 1500); p.set("speed", 12); p.set("gravity", .4);
            p.render(60, 0, 0, W, H);
            const double free_ = within(o, deep), all = total(o, 3);
            p.image("Collide", &solid);
            p.changed("Collide", kOfxTypeClip);
            p.set("onHit", how);
            const double a = now();
            p.render(60, 0, 0, W, H);
            const double ms = now() - a, in = within(o, deep), left = total(o, 3), rim = within(o, [&](double x, double y) { return !deep(x, y) && std::hypot(x - 960, y - 400) < 206; });
            printf("     %s: %.0f ms, inside %.3g (without %.3g), at the edge %.3g, all %.3g of %.3g\n", names[how], ms, in, free_, rim, left, all);
            check( (std::string("matte, ") + names[how] + ": none in it").c_str(), free_ > 50 && in < free_ * .01, in / free_ );
            if (how == 2) { check("matte, stick: they lie on it", rim > free_, rim); }
            if (how == 0) { save(dir, "hit_sparks", o, W, H); }
            p.set("groundHeight", 100); p.set("collide", 3);
            p.render(60, 0, 0, W, H);
            const double low = within(o, [](double, double y) { return y < 96; });
            check( (std::string("ground, ") + names[how] + ": none below").c_str(), low < all * 1e-3, low );
            p.image("Collide", nullptr);
        }
        // weather: an umbrella on the left, a car that drives by
        const auto umbrella = [](double x, double y) { return y > 700 && std::hypot(x - 500, y - 640) < 240; };
        const auto car = [](double t) { return [t](double x, double y) { const double u = x - 400 - 9 * t; return (u > 0 && u < 620 && y > 60 && y < 200) || (u > 150 && u < 480 && y >= 200 && y < 320); }; };
        std::map<double, Img*> frames;
        std::set<double> asked;
        const auto at = [&](double t) { asked.insert(t); Img*& m = frames[t]; if (!m) { m = new Img(W, H); const auto c = car(t); draw(*m, [&](double x, double y) { return umbrella(x, y) || c(x, y); }); } return m; };
        for (int kind = 0; kind < 2; ++kind) {
            const std::string n = kind ? "rain" : "snow";
            Plugin p(so, id);
            make(p, kind ? 3 : 2, &o);
            p.set("parallax", .2);
            p.set("before", 1);
            p.set("shutter", 0);
            p.set("collide", 1); p.set("groundHeight", 40);
            if (kind) { p.set("life", 40); p.set("splash", 5); } else { p.set("life", 200); p.set("amount", 2500); p.set("size", 4); }
            p.set("onHit", kind ? 3 : 2);
            p.set("output", 1);
            p.image("Source", nullptr);
            p.sequence("Collide", &solid, -1000, 1000, at);
            p.changed("Collide", kOfxTypeClip);
            asked.clear();
            const double a = now();
            p.render(60, 0, 0, W, H);
            const double ms = now() - a;
            const double b = now();
            p.render(60, 0, 0, W, H);
            printf("     %s: %.0f ms the first time, %.0f again, %zu mattes from %g to %g\n", n.c_str(), ms, now() - b, asked.size(), *asked.begin(), *asked.rbegin());
            {
                const std::vector<double> need = p.needs(60, "Collide");
                bool all_ = !need.empty();
                for (double f : asked) { bool in = false; for (size_t i = 0; i + 1 < need.size(); i += 2) { in = in || (need[i] <= f && f <= need[i + 1]); } all_ = all_ && in; }
                check( (n + ": every matte it reads is announced").c_str(), all_, (double)need.size() );
            }
            const auto c = car(60);
            const auto inside = [&](double x, double y) { return (umbrella(x, y) && umbrella(x - 8, y - 8) && umbrella(x + 8, y + 8) && umbrella(x + 8, y - 8) && umbrella(x - 8, y + 8)) || (c(x, y) && c(x - 10, y - 10) && c(x + 10, y + 10) && c(x - 10, y + 10) && c(x + 10, y - 10)); };
            const double in = within(o, inside), all = total(o, 3);
            check( (n + ": none in the umbrella and the car").c_str(), in < all * .01, in / all );
            const double dry = within(o, [](double x, double y) { return std::fabs(x - 470) < 110 && y > 420 && y < 690; }), wet = within(o, [](double x, double y) { return std::fabs(x - 1500) < 110 && y > 420 && y < 690; });
            check( (n + ": dry under the umbrella").c_str(), dry < wet * .2, dry / wet );
            check( (n + ": none below the ground").c_str(), within(o, [](double, double y) { return y < 30; }) < all * .01, within(o, [](double, double y) { return y < 30; }) );
            save(dir, "hit_" + n, o, W, H);
            if (!kind) {
                // what lies on the roof drives along
                const auto roof = [&](Img& i, double t, double x, double y) { return i.px( (int)(400 + 9 * t + 150 + x), (int)y )[3]; };
                p.image("Output", &o2);
                p.render(61, 0, 0, W, H);
                double same = 0, still = 0, much = 0;
                for (int y = 318; y < 330; ++y) { for (int x = 20; x < 310; ++x) { const double a = roof(o, 60, x, y); much += a; same += std::fabs( a - roof(o2, 61, x, y) ); still += std::fabs( a - roof(o2, 60, x, y) ); } }
                printf("     on the roof: %.4g, changes %.3g when seen from the car, %.3g from outside\n", much, same, still);
                check("snow: it goes along with the car", much > 100 && same < still * .5, same / still);
                p.image("Output", &o);
            }
        }
        for (auto& f : frames) { delete f.second; }
        delete clean;
    }
    // ---- a tracked shot: what lies on the ground stays on it
    {
        Plugin p(so, id);
        make(p, 2, &o);
        p.image("Source", nullptr);
        p.set("output", 1); p.set("collide", 1); p.set("groundHeight", 300); p.set("onHit", 2); p.set("life", 200); p.set("before", 1); p.set("shutter", 0); p.set("size", 4); p.set("amount", 2500);
        p.curve("move", 0, [](double t) { return 5 * t; });
        p.curve("move", 1, [](double t) { return 2 * t - 100; });
        p.render(50, 0, 0, W, H);
        p.image("Output", &o2);
        p.render(54, 0, 0, W, H);
        double same = 0, much = 0;
        for (int y = 296; y < 306; ++y) { for (int x = 100; x < 1700; ++x) { much += o.px(x, y)[3]; same += std::fabs(o.px(x, y)[3] - o2.px(x + 20, y + 8)[3]); } }
        check("tracked: snow stays on the ground", much > 300 && same < much * .35, same / much);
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
