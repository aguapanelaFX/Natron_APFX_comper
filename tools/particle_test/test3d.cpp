// Checks of the 3D particles. See run3d.sh
#include "Engine/Solv3D/Deep/SolvDeep.h"
#include "Engine/Solv3D/SolvParticles.h"
#include "Engine/Solv3D/SolvScanline.h"
#include <chrono>
#include <cstdio>
#include <cstring>
using namespace Solv3D;
namespace P = APFXParticles;
typedef std::vector<float> Buf;

static int bad = 0;
static void check(const std::string& n, bool ok, double v) { printf("%s %s (%.4g)\n", ok ? "ok  " : "FAIL", n.c_str(), v); bad += !ok; }
static double now() { return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now().time_since_epoch() ).count(); }
static double sum(const Buf& o, int c) { double s = 0; for (size_t i = c; i < o.size(); i += 4) { s += o[i]; } return s; }

static void
save(const std::string& dir, const std::string& name, const Buf& o, int W, int H)
{
    if ( dir.empty() ) { return; }
    FILE* f = fopen( (dir + "/" + name + ".ppm").c_str(), "wb" );
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (int y = H - 1; y >= 0; --y) {
        for (int x = 0; x < W; ++x) {
            for (int c = 0; c < 3; ++c) { fputc( (int)( 255.f * std::pow( std::min( 1.f, std::max(0.f, o[(size_t)(y * W + x) * 4 + c]) ), 1 / 2.2f ) + .5f ), f ); }
        }
    }
    fclose(f);
}

static ParticleSettings
settings(int i, const Mat4& place = Mat4())
{
    const P::Preset& p = P::preset(true, i);
    ParticleSettings s;
    s.from = p.from == 0 ? ParticleSettings::eAround : ParticleSettings::eSphere;
    s.width = 600;
    s.centre = Vec3(0, 120, 0);
    s.eye = Vec3(0, 120, 400);
    s.hasEye = true;
    const double a = std::max(.001, p.area * 2);
    s.place = [=](double) { return place * Mat4::scale( Vec3(a, a, a) ); };
    s.leave = [=](double) { ParticleSettings::Leave l; l.speed = p.speed; l.speedRandom = P::Span(1 - p.speedVary, 1 + p.speedVary); l.spread = p.spread; l.direction = Vec3(p.direction[0], p.direction[1], p.direction[2]); return l; };
    s.emission.amount = [=](double) { return p.amount; };
    s.emission.life = p.life;
    s.emission.lifeRandom = P::Span(1 - p.lifeVary, 1 + p.lifeVary);
    s.emission.before = p.from == 0 || p.gravity <= 0;
    s.air.gravity = p.gravity;
    s.air.drag = p.drag;
    s.air.turbulence = p.turbulence;
    s.air.turbulenceSize = p.turbulenceSize;
    s.air.turbulenceSpeed = p.turbulenceSpeed;
    s.air.wind.make( -300, 400, [](double, double* w) { w[0] = w[1] = w[2] = 0; } );
    P::Look& l = s.look;
    l.shape = p.shape; l.size = p.size; l.sizeRandom = P::Span(1 - p.sizeVary, 1 + p.sizeVary);
    for (int k = 0; k < P::eRamps; ++k) { const P::Points c = P::presetRamp(p, k); if ( !c.empty() ) { s.ramps.set( false, k, [&](double x) { size_t i = 1; while ( (i + 1 < c.size()) && (c[i].first < x) ) { ++i; } const double q = std::max( 0., std::min( 1., (x - c[i - 1].first) / (c[i].first - c[i - 1].first) ) ); return c[i - 1].second + (c[i].second - c[i - 1].second) * q; } ); } }
    for (int k = 0; k < 3; ++k) { l.colour[k] = p.colour[k]; l.colourEnd[k] = p.colourEnd[k]; }
    l.valueRandom = P::Span(1 - p.colourVary, 1 + p.colourVary); l.opacity = p.opacity; l.flicker = p.flicker; l.spin = p.spin; l.glow = p.glow;
    s.streak = p.streak;
    s.shutter = .5;

    return s;
}

static void
stage(Scene& s, bool objects, double camX = 0)
{
    Prim& c = s.define("/cam", PrimType::Camera);
    c.local = Mat4::translate( Vec3(camX, 120, 400) ) * Mat4::rotateXYZ( Vec3(-6, 0, 0) );
    c.camera = std::make_shared<Camera>();
    c.camera->focalLength = 28;
    if (!objects) { return; }
    const auto add = [&](const char* n, const Mat4& m, const std::shared_ptr<Mesh>& g, const Vec3& col) { Prim& p = s.define(n, PrimType::Mesh); p.local = m; p.mesh = g; p.mesh->material.baseColor = col; p.mesh->material.emission = 0; };
    add( "/floor", Mat4::rotateXYZ( Vec3(-90, 0, 0) ), makeCard(3000, 3000), Vec3(.12, .13, .15) );
    add( "/cube", Mat4::translate( Vec3(-60, 40, 0) ) * Mat4::rotateXYZ( Vec3(0, 30, 0) ), makeCube(80), Vec3(.25, .22, .2) );
    Prim& l = s.define("/sun", PrimType::Light);
    l.local = Mat4::rotateXYZ( Vec3(-50, 30, 0) );
    l.light = std::make_shared<Light>();
    l.light->kind = "distant";
}

static void
put(Scene& s, const SplatsPtr& q)
{
    Prim& p = s.define("/particles", PrimType::Mesh);
    p.mesh = makeSplatMesh(q);
    p.mesh->splatSpace = 2;
    p.mesh->splatShadow = 0;
}

static Buf
render(const std::vector<Scene>& s, int W, int H, const ScanlineAOV& a = ScanlineAOV(), const TexImage* tex = nullptr)
{
    ScanlineSettings z;
    z.width = W; z.height = H; z.formatX2 = W; z.formatY2 = H;
    z.timeSamples = s.size() > 1 ? 9 : 1;
    std::vector<const Scene*> v;
    for (const Scene& q : s) { v.push_back(&q); }
    Buf o;
    scanlineRenderSteps(v, "/cam", z, [tex](const std::shared_ptr<void>&) { return tex; }, 0, &o, a);

    return o;
}

int
main(int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : "";
    const int W = getenv("SMALL") ? 480 : 1920, H = W * 9 / 16;
    for (int i = 0; i < P::kPresets; ++i) {
        std::vector<Scene> s(1);
        stage(s[0], true);
        ParticleSettings q = settings( i, Mat4::translate( Vec3(70, 10, 20) ) );
        q.ground = q.from != ParticleSettings::eAround;
        double t0 = now();
        const SplatsPtr p = makeParticles(q, 40);
        const double a = now() - t0;
        put(s[0], p);
        t0 = now();
        const Buf o = render(s, W, H);
        const double b = now() - t0;
        s[0].remove("/particles");
        const Buf e = render(s, W, H);
        double d = 0, nan = 0;
        for (size_t k = 0; k < o.size(); ++k) { d += std::fabs(o[k] - e[k]); nan += !std::isfinite(o[k]); }
        printf("     %-12s %6zu particles: made in %.1f ms, picture %.0f ms\n", P::preset(true, i).name, p->count, a, b);
        check(std::string("preset ") + P::preset(true, i).name, p->count > 0 && d > 10 && nan == 0, d);
        save(dir, std::string("p") + char('0' + i), o, W, H);
    }
    // ---- the same every time; any order
    {
        const SplatsPtr a = makeParticles(settings(4), 33), c = makeParticles(settings(4), 80), b = makeParticles(settings(4), 33);
        check( "the same every time", a->pos == b->pos && a->color == b->color && a->alpha == b->alpha && c->pos != a->pos, (double)a->count );
    }
    // ---- they fly where their speed says
    for (int i : { 1, 2, 4, 5 }) {
        ParticleSettings q = settings(i);
        q.look.sizeRandom = P::Span(); q.look.flicker = 0; q.ramps = P::Ramps();
        q.emission.before = true;
        const SplatsPtr a = makeParticles(q, 40), b = makeParticles(q, 40.1);
        // the same particles: found by their nearest forecast
        double e = 0, m = 0;
        int n = 0;
        for (size_t k = 0; k < a->count; k += a->count / 200 + 1) {
            double best = 1e30;
            for (size_t j = 0; j < b->count; ++j) {
                double d = 0;
                for (int c = 0; c < 3; ++c) { const double x = a->pos[k * 3 + c] + a->vel[k * 3 + c] * .1 - b->pos[j * 3 + c]; d += x * x; }
                best = std::min(best, d);
            }
            const double v = std::sqrt(a->vel[k * 3] * a->vel[k * 3] + a->vel[k * 3 + 1] * a->vel[k * 3 + 1] + a->vel[k * 3 + 2] * a->vel[k * 3 + 2]) * .1;
            if (std::sqrt(best) < v * .5 + .02) { e += std::sqrt(best); m += v; ++n; }
        }
        check(std::string("speed = way: ") + P::preset(true, i).name, n > 100 && e < m * .06, e / m);
    }
    // ---- bouncing: nothing below the ground or inside the cube, and it comes to rest
    {
        Scene st;
        stage(st, true);
        st.remove("/floor");
        ParticleSettings q = settings( 8, Mat4::translate( Vec3(-60, 160, 0) ) );
        q.emission.life = 200;
        q.emission.before = true;
        q.ground = true;
        q.walls = ParticleSurface::make(st, true, 0);
        const Mat4 back = st.worldMatrix("/cube").inverse();
        const double t0 = now();
        const SplatsPtr p = makeParticles(q, 150);
        const double ms = now() - t0;
        int below = 0, inside = 0, still = 0, top = 0;
        for (size_t i = 0; i < p->count; ++i) {
            const Vec3 w(p->pos[i * 3], p->pos[i * 3 + 1], p->pos[i * 3 + 2]), c = back.point(w);
            below += w.y < -1e-3;
            inside += std::fabs(c.x) < 39.9 && std::fabs(c.y) < 39.9 && std::fabs(c.z) < 39.9;
            still += p->vel[i * 3] == 0 && p->vel[i * 3 + 1] == 0 && p->vel[i * 3 + 2] == 0;
            top += std::fabs(w.y - 80) < .1 && std::fabs(c.x) < 40;
        }
        printf("     %zu particles in %.1f ms, %d lie still, %d of them on the cube\n", p->count, ms, still, top);
        check("bounce: none under the ground", below == 0, below);
        check("bounce: none inside of the cube", inside == 0, inside);
        check("bounce: they come to rest, on the cube too", still > (int)p->count / 3 && top > 0, still);
        // a moment later: nothing jumps
        const SplatsPtr r = makeParticles(q, 150.01);
        q.hit = ParticleSettings::eVanish;
        check( "vanish: fewer", makeParticles(q, 150)->count < p->count / 2, (double)makeParticles(q, 150)->count );
        q.hit = ParticleSettings::eStick;
        const SplatsPtr k = makeParticles(q, 150);
        int st2 = 0;
        for (size_t i = 0; i < k->count; ++i) { st2 += k->vel[i * 3] == 0 && k->vel[i * 3 + 1] == 0 && k->vel[i * 3 + 2] == 0; }
        check("stick: more of them still", st2 >= still, st2);
        (void)r;
    }
    // ---- around the camera: world stays where it is when the camera moves
    {
        ParticleSettings q = settings(2);
        const SplatsPtr a = makeParticles(q, 10);
        q.centre = q.centre + Vec3(25, 0, 0);
        q.eye = q.eye + Vec3(25, 0, 0);
        const SplatsPtr b = makeParticles(q, 10);
        size_t same = 0;
        std::map<float, float> at;
        for (size_t i = 0; i < a->count; ++i) { at[a->pos[i * 3 + 1]] = a->pos[i * 3]; }
        for (size_t i = 0; i < b->count; ++i) { const auto f = at.find(b->pos[i * 3 + 1]); same += f != at.end() && std::fabs(f->second - b->pos[i * 3]) < 1e-3; }
        check("around: they do not travel with the camera (part)", same > b->count * .85, (double)same / b->count);
    }
    // ---- motion blur: with steps of the renderer = on their own; light is kept
    {
        ParticleSettings q = settings( 4, Mat4::translate( Vec3(0, 100, 100) ) );
        q.streak = 0;
        q.look.flicker = 0;
        q.ramps = P::Ramps();
        std::vector<Scene> one(1), nine(9), hard(1);
        stage(one[0], false);
        put( one[0], makeParticles(q, 40) );
        for (int i = 0; i < 9; ++i) { stage(nine[i], false); put( nine[i], makeParticles(q, 39.75 + i / 16.) ); }
        q.shutter = 0;
        stage(hard[0], false);
        put( hard[0], makeParticles(q, 40) );
        const Buf a = render(one, W, H), b = render(nine, W, H), c = render(hard, W, H);
        check("motion blur keeps the light", std::fabs(sum(a, 0) / sum(c, 0) - 1) < .06, sum(a, 0) / sum(c, 0));
        check("blur of the renderer: the same light", std::fabs(sum(b, 0) / sum(c, 0) - 1) < .06, sum(b, 0) / sum(c, 0));
        double e = 0, s = 0, e0 = 0;
        for (size_t i = 0; i < a.size(); ++i) { e += (a[i] - b[i]) * (a[i] - b[i]); e0 += (c[i] - b[i]) * (c[i] - b[i]); s += b[i] * b[i]; }
        check("blur of their own = blur of the renderer (error / picture)", e < s * .15 && e < e0 * .3, e / s);
        double al = 0;
        for (size_t i = 3; i < a.size(); i += 4) { al = std::max( al, (double)a[i] ); }
        check("glow: only light, no alpha", al < 1e-5, al);
        save(dir, "blur_own", a, W, H);
        save(dir, "blur_steps", b, W, H);
        // motion vectors
        ScanlineAOV v;
        Buf mv, dz;
        Scene n;
        ParticleSettings g = settings( 8, Mat4::translate( Vec3(0, 100, 100) ) );
        g.shutter = 0; g.look.size = 6;
        g.look.shape = P::eDisc;
        const SplatsPtr set = makeParticles(g, 20);
        Scene cur;
        stage(cur, false); put(cur, set);
        stage(n, false); put( n, makeParticles(g, 21) );
        v.motion = &mv; v.depth = &dz; v.depthInverse = false; v.motionNext = &n;
        std::vector<Scene> l(1, cur);
        const Buf o = render(l, W, H, v);
        double most = 0; int seen = 0;
        for (int i = 0; i < W * H; ++i) { if (o[i * 4 + 3] > .9) { ++seen; most = std::max( most, std::hypot( (double)mv[i * 2], (double)mv[i * 2 + 1] ) ); } }
        check("motion vectors of the particles (longest, pixels)", seen > 100 && most > 10 && most < 400, most);
        // deep = flat
        std::vector<std::vector<SolvDeep::Fragment> > fr;
        ScanlineAOV d;
        d.deep = &fr;
        render(one, W, H, d);
        double r = 0;
        for (const auto& row : fr) { for (const auto& f : row) { r += f.c[0]; } }
        check("deep: glowing particles are in it", std::fabs(r / sum(a, 0) - 1) < .03, r / sum(a, 0));
    }
    // ---- images on them
    {
        TexImage t, u;
        t.w = 64; t.h = 32;
        t.data.assign(64 * 32 * 4, 0.f);
        for (int y = 0; y < 32; ++y) { for (int x = 0; x < 64; ++x) { float* c = &t.data[(y * 64 + x) * 4]; c[x < 32 ? 0 : 2] = 1; c[3] = 1; } }
        u = t;
        for (int i = 0; i < 64 * 32; ++i) { u.data[i * 4] = u.data[i * 4 + 2] = 0; u.data[i * 4 + 1] = 1; }
        ParticleSettings q = settings( 8, Mat4::translate( Vec3(0, 100, 100) ) );
        q.look.shape = P::eImage; q.look.size = 12; q.look.spin = 0; q.look.weight[1] = 1; q.look.weight[4] = 3; q.emission.amount = [](double) { return 2000.; };
        for (int k = 0; k < 3; ++k) { q.look.colour[k] = q.look.colourEnd[k] = 1; }
        q.look.valueRandom = P::Span(); q.look.glow = 1; q.ramps = P::Ramps(); q.look.sizeRandom = P::Span();
        const auto picture = [&](const char* name) {
            std::vector<Scene> s(1);
            stage(s[0], false);
            const SplatsPtr set = makeParticles(q, 20);
            put(s[0], set);
            Mesh& m = *s[0].find("/particles")->mesh;
            std::map<void*, const TexImage*> of;
            for (const auto& p : set->pictures) { m.pictures.push_back( std::make_shared<int>(1) ); of[m.pictures.back().get()] = p.first == 1 ? &t : &u; }
            ScanlineSettings z;
            z.width = W; z.height = H; z.formatX2 = W; z.formatY2 = H;
            Buf o;
            scanlineRenderSteps( { &s[0] }, "/cam", z, [&](const std::shared_ptr<void>& h) { return of[h.get()]; }, 0, &o, ScanlineAOV() );
            save(dir, name, o, W, H);

            return o;
        };
        Buf o = picture("images");
        check("images: red and blue half", std::fabs(sum(o, 2) / sum(o, 0) - 1) < .15, sum(o, 2) / sum(o, 0));
        {
            const SplatsPtr set = makeParticles(q, 20);
            double c[2] = { 0, 0 };
            for (const auto& k : set->looks) { ++c[set->pictures[k.picture].first == 4]; }
            check("images: 3 to 1", std::fabs(c[1] / c[0] - 3) < .5, c[1] / c[0]);
        }
        q.look.weight[1] = 0; q.look.hue = 120;
        o = picture("images_hue");
        check("images: green turned by 120 degrees is blue", sum(o, 2) > 10 && sum(o, 1) < sum(o, 2) * .001, sum(o, 1) / sum(o, 2));
        q.look.hue = 0; q.shutter = 0;
        const double one = sum(picture("images_one"), 1);
        q.look.width = 2;
        check("images: twice as wide = twice the light", std::fabs(sum(picture("images_wide"), 1) / one - 2) < .08, sum(picture("images_wide"), 1) / one);
        q.look.width = 1; q.look.weight[1] = 1; q.look.weight[4] = 0; q.look.rotationRandom = P::Span(0, 0); q.align = true; q.pivot[1] = 1; q.look.size = 8;
        picture("images_align");
    }
    // ---- passes, also behind surfaces and with motion blur
    for (int blur = 0; blur < 2; ++blur) {
        ParticleSettings q = settings( 8, Mat4::translate( Vec3(-60, 60, -20) ) );
        q.look.shape = P::eDisc; q.look.size = 3; q.shutter = 0; q.ramps = P::Ramps();
        q.ramps.set( false, P::eRampSize, [](double x) { return .5 + x; } );
        q.look.sizeRandom = P::Span();
        std::vector<Scene> s(blur ? 9 : 1);
        for (int i = 0; i < (int)s.size(); ++i) { stage(s[i], true); put( s[i], makeParticles(q, 20 + (blur ? (i - 4) / 16. : 0.)) ); }
        P::InfoImage info;
        ScanlineAOV a;
        a.particles = &info;
        const Buf o = render(s, W, H, a);
        for (Scene& c : s) { c.remove("/cube"); c.remove("/floor"); }
        const Buf only = render(s, W, H);
        double worst = 0, cover = 0, all = 0, hidden = 0, high = 0;
        int n = 0;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const P::InfoPixel* p = info.at(x, y);
                double c = 0;
                for (int k = 0; p && k < p->n; ++k) { c += p->cover[k]; }
                if (c > .9) { ++n; worst = std::max( worst, std::fabs( (double)p->front.size - 3 * (.5 + p->front.life) ) ); }
                high = std::max(high, c - only[(y * W + x) * 4 + 3]);
                all += c; hidden += only[(y * W + x) * 4 + 3];
            }
        }
        (void)cover; (void)o;
        check(blur ? "passes with blur: size over life" : "passes: size over life", n > W / 10 && worst < .01, n);
        check("passes: never more than the alpha of the particles", high < .03, high);
        check("passes: some are behind the cube", all < hidden * .97 && all > hidden * .2, all / hidden);
    }
    // ---- around with a ramp: they live, nothing jumps
    {
        ParticleSettings q = settings(0);
        q.ramps.set( false, P::eRampSize, [](double x) { return .5 + x; } );
        double lo = 1e30, hi = 0;
        for (int t = 10; t < 500; t += 61) {
            const SplatsPtr p = makeParticles(q, t);
            double l = 0;
            for (size_t i = 0; i < p->count; ++i) { l += p->alpha[i] * p->scale[i * 3] * p->scale[i * 3]; }
            lo = std::min(lo, l); hi = std::max(hi, l);
        }
        check("around with a ramp: equally dense (most / least)", hi / lo < 1.15, hi / lo);
    }
    // ---- out of a surface
    {
        Scene st;
        stage(st, true);
        st.remove("/floor");
        const ParticleSurfacePtr c = ParticleSurface::make(st, false, 0);
        ParticleSettings q = settings(8);
        q.from = ParticleSettings::eSurface;
        q.fromSurface = true;
        q.surface = [&](double) { return c; };
        q.air.gravity = 0; q.emission.life = 5;
        const SplatsPtr p = makeParticles(q, 50);
        const Mat4 back = st.worldMatrix("/cube").inverse();
        int in = 0;
        for (size_t i = 0; i < p->count; ++i) { const Vec3 w = back.point( Vec3(p->pos[i * 3], p->pos[i * 3 + 1], p->pos[i * 3 + 2]) ); in += std::max( std::fabs(w.x), std::max( std::fabs(w.y), std::fabs(w.z) ) ) < 39.9; }
        check("surface: they leave it outwards", p->count > 50 && in < (int)p->count / 50, in);
        q.surface = [](double) { return ParticleSurfacePtr(); };
        check("surface: nothing there, no particles", makeParticles(q, 50)->count == 0, 0);
    }
    // ---- forces
    {
        const auto with = [](ParticleSettings& q, const std::vector<ForceField>& f) { const ForceFields k = std::make_shared<std::vector<ForceField> >(f); q.forces = [k](double) { return k; }; };
        const auto place = [](ForceField f, const Mat4& m) { f.setPlace(m); return f; };
        const auto close = [](const SplatsPtr& a, const SplatsPtr& b) {
            double e = a->count == b->count ? 0 : 1e9;
            for (size_t i = 0; e < 1e8 && i < a->pos.size(); ++i) { e = std::max( e, (double)std::fabs(a->pos[i] - b->pos[i]) ); }
            return e;
        };
        ForceField none;    // a force that does nothing
        none.strength = 0; none.area = ForceField::eEverywhere;
        for (int i : { 4, 5, 8, 2 }) {
            ParticleSettings a = settings(i), b = settings(i);
            with( b, { place( none, Mat4() ) } );
            if (i == 2) { a.ramps.set( false, P::eRampSize, [](double x) { return .9 + .2 * x; } ); b.ramps = a.ramps; }
            const double e = close( makeParticles(a, 40), makeParticles(b, 40) );
            check(std::string("no force = the known way: ") + P::preset(true, i).name, e < .02, e);
        }
        const auto flat = [&](double speed) {
            ParticleSettings q = settings(8);
            q.air.gravity = q.air.turbulence = 0; q.air.drag = 0;
            q.leave = [=](double) { ParticleSettings::Leave l; l.speed = speed; l.spread = 180; l.direction = Vec3(0, 1, 0); return l; };
            q.place = [](double) { return Mat4::scale( Vec3(200, 200, 200) ); };
            q.emission.life = 100; q.emission.before = true; q.emission.amount = [](double) { return 2000.; };
            return q;
        };
        const auto far_ = [](const SplatsPtr& p, bool old) { double s = 0; int n = 0; for (size_t i = 0; i < p->count; ++i) { if (!old || p->looks[i].info.age > 60) { s += std::sqrt(p->pos[i * 3] * p->pos[i * 3] + p->pos[i * 3 + 1] * p->pos[i * 3 + 1] + p->pos[i * 3 + 2] * p->pos[i * 3 + 2]); ++n; } } return s / n; };
        const double free_ = far_(makeParticles(flat(1), 200), true);
        ForceField f;
        f.kind = ForceField::eAttract; f.strength = .3; f.area = ForceField::eEverywhere;
        ParticleSettings q = flat(1);
        with( q, { place( f, Mat4::scale( Vec3(200, 200, 200) ) ) } );
        const double in = far_(makeParticles(q, 200), true);
        f.strength = -.3;
        with( q, { place( f, Mat4::scale( Vec3(200, 200, 200) ) ) } );
        const double out = far_(makeParticles(q, 200), true);
        check("attract pulls in, below 0 pushes out", in < free_ * .8 && out > free_ * 2, in / free_);
        // vortex: circles, held
        ForceField v;
        v.kind = ForceField::eVortex; v.strength = 6; v.response = .2; v.area = ForceField::eEverywhere;
        q = flat(0);
        with( q, { place( v, Mat4::scale( Vec3(200, 200, 200) ) ) } );
        SplatsPtr p = makeParticles(q, 200);
        double turn = 0, away = 0, t0 = now(); int n = 0;
        for (size_t i = 0; i < p->count; ++i) {
            const double x = p->pos[i * 3], z = p->pos[i * 3 + 2], l = std::hypot(x, z);
            if (l > 20 && p->looks[i].info.age > 40) { turn += (z * p->vel[i * 3] - x * p->vel[i * 3 + 2]) / l; away += (x * p->vel[i * 3] + z * p->vel[i * 3 + 2]) / l; ++n; }
        }
        check("vortex: turns with its speed", std::fabs(turn / n - 6) < 1.2, turn / n);
        check("vortex: they stay on their circles", std::fabs(away / n) < .4, away / n);
        // wind only in its box, drag stops them
        ForceField w;
        w.kind = ForceField::eWind; w.strength = 9; w.response = .3; w.area = ForceField::eBox; w.softness = .1;
        q = flat(0);
        with( q, { place( w, Mat4::translate( Vec3(0, 50, 0) ) * Mat4::scale( Vec3(5000, 100, 5000) ) ) } );
        p = makeParticles(q, 200);
        double up = 0, down = 0; int nu = 0, nd = 0;
        for (size_t i = 0; i < p->count; ++i) { if (p->looks[i].info.age < 40) { continue; } if (p->pos[i * 3 + 1] > 20 && p->pos[i * 3 + 1] < 80) { up += p->vel[i * 3]; ++nu; } if (p->pos[i * 3 + 1] < -1) { down += std::fabs(p->vel[i * 3]); ++nd; } }
        check("wind: its speed inside of the box", std::fabs(up / nu - 9) < .3, up / nu);
        check("wind: nothing outside of it", nd > 100 && down == 0, down);
        ForceField d;
        d.kind = ForceField::eDrag; d.strength = 1; d.area = ForceField::eEverywhere;
        q = flat(5);
        with( q, { place( d, Mat4() ) } );
        p = makeParticles(q, 200);
        double fast = 0;
        for (size_t i = 0; i < p->count; ++i) { if (p->looks[i].info.age > 20) { fast = std::max( fast, (double)p->looks[i].info.speed ); } }
        check("drag: they stop", fast < .01, fast);
        // the same way whenever it is asked for, smooth, with moving forces and walls
        ForceField tb;
        tb.kind = ForceField::eTurbulence; tb.strength = .4; tb.area = ForceField::eSphere; tb.swirlSize = 60;
        for (int walls = 0; walls < 2; ++walls) {
            q = flat(3);
            q.air.gravity = walls ? .4 : 0;
            q.ground = walls;
            q.groundHeight = -110;
            q.forces = [&](double t) { return std::make_shared<std::vector<ForceField> >( std::vector<ForceField>{ place( v, Mat4::translate( Vec3(t * .5, 0, 0) ) * Mat4::scale( Vec3(200, 200, 200) ) ), place( tb, Mat4::scale( Vec3(300, 300, 300) ) ) } ); };
            t0 = now();
            const SplatsPtr a = makeParticles(q, 150);
            const double ms = now() - t0;
            const SplatsPtr b = makeParticles(q, 150.05);
            std::map<unsigned, size_t> at;
            for (size_t i = 0; i < b->count; ++i) { unsigned u; memcpy(&u, &b->looks[i].info.id, 4); at[u] = i; }
            double e = 0; int c = 0, below = 0, off = 0;
            for (size_t i = 0; i < a->count; ++i) {
                unsigned u; memcpy(&u, &a->looks[i].info.id, 4);
                below += a->pos[i * 3 + 1] < -110.001;
                if ( !at.count(u) ) { continue; }
                double m = 0;
                for (int k = 0; k < 3; ++k) { m = std::max( m, (double)std::fabs(a->pos[i * 3 + k] + a->vel[i * 3 + k] * .05 - b->pos[at[u] * 3 + k]) ); }
                ++c; e = std::max(e, m); off += m > .1;
            }
            printf("     %d particles, 2 forces, life 100: %.0f ms\n", (int)a->count, ms);
            check(walls ? "forces and ground: they fly on where they were (jumps)" : "forces: they fly on where they were (jumps)", c > 1000 && off <= (walls ? c / 50 : 0), off);
            if (walls) { check("forces and ground: none under it", below == 0, below); }
        }
        // around the camera: calm where there is no force, as dense as before
        q = settings(2);
        ParticleSettings calm = q;
        f.kind = ForceField::eVortex; f.strength = 10; f.response = .2; f.area = ForceField::eSphere;
        with( q, { place( f, Mat4::translate( Vec3(0, 120, 0) ) * Mat4::scale( Vec3(150, 150, 150) ) ) } );
        double lo = 1e30, hi = 0;
        t0 = now();
        for (int t = 10; t < 500; t += 98) { p = makeParticles(q, t); double l = 0; for (size_t i = 0; i < p->count; ++i) { l += p->alpha[i]; } lo = std::min(lo, l); hi = std::max(hi, l); }
        printf("     12000 snow flakes around the camera with a vortex: %.0f ms\n", (now() - t0) / 5);
        check("around with a force: equally dense (most / least)", hi / lo < 1.1, hi / lo);
        Scene st;
        stage(st, true);
        q = settings( 5, Mat4::translate( Vec3(40, 5, 20) ) );
        q.emission.amount = [](double) { return 1500.; };
        f.strength = 7; f.lift = 3; f.pull = .5; f.area = ForceField::eEverywhere; f.response = .15;
        with( q, { place( f, Mat4::translate( Vec3(40, 60, 20) ) * Mat4::scale( Vec3(150, 150, 150) ) ) } );
        put( st, makeParticles(q, 120) );
        std::vector<Scene> one(1, st);
        save(dir, "vortex", render(one, W, H), W, H);
    }
    printf(bad ? "%d failed\n" : "all passed\n", bad);

    return bad;
}
