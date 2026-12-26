/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvSplatTrace.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <list>
#include <mutex>
#include <thread>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define SOLV_TRACE_SSE
#endif

namespace Solv3D {

static const float kLeast = 0.005f;     // what adds less than this to a reflection is left out
static const int kLeaf = 4;

struct SplatTree
{
    // children are next to each other: first, first + 1. count > 0: a leaf, splats first ... first + count
    struct Node { float lo[3], hi[3]; int first, count; };
    // to the space where the splat is a ball of size 1: rows of the turn divided by the sizes
    struct Ball { float w[9], p[3], alpha; int id; };

    // the same boxes four by four: child = place in quads, or of the first splat (count > 0)
    struct Quad { float lo[3][4], hi[3][4]; int child[4], count[4]; };

    std::vector<Node> nodes;            // only while it is made
    std::vector<Quad> quads;
    std::vector<Ball> balls;
};

namespace {
struct Box
{
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    void add(const Box& b) { for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], b.lo[k]); hi[k] = std::max(hi[k], b.hi[k]); } }
    void add(const float* p) { for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], p[k]); hi[k] = std::max(hi[k], p[k]); } }
    double area() const
    {
        const double x = hi[0] - lo[0], y = hi[1] - lo[1], z = hi[2] - lo[2];

        return x < 0. ? 0. : x * y + y * z + z * x;
    }
};

int
gather(SplatTree* t, int node)
{
    // opens the largest box until there are four
    int c[4] = { node, 0, 0, 0 }, n = 1;
    while (n < 4) {
        int pick = -1;
        double most = -1.;
        for (int i = 0; i < n; ++i) {
            const SplatTree::Node& q = t->nodes[c[i]];
            Box b;
            b.add(q.lo);
            b.add(q.hi);
            if ( (q.count == 0) && (b.area() > most) ) { most = b.area(); pick = i; }
        }
        if (pick < 0) {
            break;
        }
        const int f = t->nodes[c[pick]].first;
        c[pick] = f;
        c[n++] = f + 1;
    }
    const int at = (int)t->quads.size();
    t->quads.push_back( SplatTree::Quad() );
    for (int i = 0; i < 4; ++i) {
        for (int k = 0; k < 3; ++k) {
            t->quads[at].lo[k][i] = i < n ? t->nodes[c[i]].lo[k] : 1e30f;
            t->quads[at].hi[k][i] = i < n ? t->nodes[c[i]].hi[k] : 1e30f;
        }
        t->quads[at].child[i] = -1;
        t->quads[at].count[i] = 0;
    }
    for (int i = 0; i < n; ++i) {
        const SplatTree::Node q = t->nodes[c[i]];
        const int to = q.count ? q.first : gather(t, c[i]);
        t->quads[at].child[i] = to;
        t->quads[at].count[i] = q.count;
    }

    return at;
}

struct Builder
{
    std::vector<Box> box;
    std::vector<float> mid;             // 3 per splat
    std::vector<int> ids;
    SplatTree* out;
    std::atomic<int> used;

    void split(int node, int a, int b, int threads)
    {
        Box all, mids;
        for (int i = a; i < b; ++i) { all.add(box[ids[i]]); mids.add(&mid[(size_t)ids[i] * 3]); }
        SplatTree::Node& n = out->nodes[node];
        for (int k = 0; k < 3; ++k) { n.lo[k] = all.lo[k]; n.hi[k] = all.hi[k]; }
        n.first = a;
        n.count = b - a;
        if (b - a <= kLeaf) {
            return;
        }
        // the cheapest of a few cuts along every axis
        const int B = 16;
        double best = 1e300;
        int axis = -1, at = 0;
        for (int k = 0; k < 3; ++k) {
            const float len = mids.hi[k] - mids.lo[k];
            if ( !(len > 0.f) ) {
                continue;
            }
            Box bins[B];
            int c[B] = { 0 };
            const float s = B * 0.9999f / len;
            for (int i = a; i < b; ++i) {
                const int q = std::min( B - 1, (int)( (mid[(size_t)ids[i] * 3 + k] - mids.lo[k]) * s ) );
                bins[q].add(box[ids[i]]);
                ++c[q];
            }
            double right[B];
            Box r;
            int rc = 0;
            for (int q = B - 1; q > 0; --q) { r.add(bins[q]); rc += c[q]; right[q] = r.area() * rc; }
            Box l;
            int lc = 0;
            for (int q = 1; q < B; ++q) {
                l.add(bins[q - 1]);
                lc += c[q - 1];
                if ( (lc == 0) || (lc == b - a) ) {
                    continue;
                }
                const double cost = l.area() * lc + right[q];
                if (cost < best) { best = cost; axis = k; at = q; }
            }
        }
        int m = (a + b) / 2;
        if (axis >= 0) {
            const float s = B * 0.9999f / (mids.hi[axis] - mids.lo[axis]), lo = mids.lo[axis];
            m = (int)( std::partition( ids.begin() + a, ids.begin() + b, [&](int i) { return std::min( B - 1, (int)( (mid[(size_t)i * 3 + axis] - lo) * s ) ) < at; } ) - ids.begin() );
        }
        const int two = used.fetch_add(2);
        n.first = two;
        n.count = 0;
        if ( (threads > 1) && (b - a > 20000) ) {
            std::thread t( [=]() { split(two, a, m, threads / 2); } );
            split(two + 1, m, b, threads - threads / 2);
            t.join();
        } else {
            split(two, a, m, 1);
            split(two + 1, m, b, 1);
        }
    }
};

std::shared_ptr<const SplatTree>
makeTree(const Splats& s, double size, int threads)
{
    std::shared_ptr<SplatTree> t = std::make_shared<SplatTree>();
    Builder b;
    b.out = t.get();
    b.used = 1;
    std::vector<SplatTree::Ball> ball(s.count);
    b.box.resize(s.count);
    b.mid = s.pos;
    b.ids.reserve(s.count);
    for (size_t i = 0; i < s.count; ++i) {
        if ( (s.alpha[i] <= kLeast) || (size <= 0.) ) {
            continue;
        }
        const float* r = &s.rot[i * 4];
        const double a = r[0], x = r[1], y = r[2], z = r[3];
        const double R[3][3] = { { 1 - 2 * (y * y + z * z), 2 * (x * y - a * z), 2 * (x * z + a * y) }, { 2 * (x * y + a * z), 1 - 2 * (x * x + z * z), 2 * (y * z - a * x) },
                                 { 2 * (x * z - a * y), 2 * (y * z + a * x), 1 - 2 * (x * x + y * y) } };
        const float* c = &s.scale[i * 3];
        const double most = std::max( c[0], std::max(c[1], c[2]) );
        if ( !(most > 0.) ) {
            continue;
        }
        const double reach = std::sqrt( 2. * std::log(s.alpha[i] / kLeast) );
        SplatTree::Ball& o = ball[i];
        double e[3];
        for (int k = 0; k < 3; ++k) {
            e[k] = std::max( (double)c[k], most * 1e-3 ) * size;
            for (int q = 0; q < 3; ++q) { o.w[k * 3 + q] = (float)(R[q][k] / e[k]); }
            o.p[k] = s.pos[i * 3 + k];
        }
        o.alpha = s.alpha[i];
        o.id = (int)i;
        for (int q = 0; q < 3; ++q) {
            const double h = std::sqrt(R[q][0] * R[q][0] * e[0] * e[0] + R[q][1] * R[q][1] * e[1] * e[1] + R[q][2] * R[q][2] * e[2] * e[2]) * reach;
            b.box[i].lo[q] = (float)(s.pos[i * 3 + q] - h);
            b.box[i].hi[q] = (float)(s.pos[i * 3 + q] + h);
        }
        b.ids.push_back( (int)i );
    }
    if ( b.ids.empty() ) {
        return t;
    }
    t->nodes.resize(b.ids.size() * 2);
    b.split(0, 0, (int)b.ids.size(), threads);
    t->nodes.resize(b.used);
    t->balls.resize( b.ids.size() );
    for (size_t i = 0; i < b.ids.size(); ++i) { t->balls[i] = ball[b.ids[i]]; }
    t->quads.reserve(t->nodes.size() / 4);
    gather(t.get(), 0);
    std::vector<SplatTree::Node>().swap(t->nodes);

    return t;
}

std::shared_ptr<const SplatTree>
treeOf(const Splats& s, double size, int threads)
{
    struct Kept { std::uint64_t id; double size; std::shared_ptr<const SplatTree> tree; };
    static std::mutex m;
    static std::list<Kept> kept;
    std::lock_guard<std::mutex> l(m);
    for (std::list<Kept>::iterator it = kept.begin(); it != kept.end(); ++it) {
        if ( (it->id == s.id) && (it->size == size) ) {
            kept.splice(kept.begin(), kept, it);

            return kept.front().tree;
        }
    }
    Kept k = { s.id, size, makeTree(s, size, threads) };
    kept.push_front(k);
    if (kept.size() > 4) { kept.pop_back(); }

    return k.tree;
}

struct Open { float t; int node, count, set; };
struct Met { float t, a; int ball, set; };
inline bool later(const Open& a, const Open& b) { return a.t > b.t; }
inline bool laterMet(const Met& a, const Met& b) { return a.t > b.t; }
} // namespace

SplatRays::SplatRays(const std::vector<SplatItem>& items, int threads)
{
    threads = threads > 0 ? threads : (int)std::max( 1u, std::thread::hardware_concurrency() );
    for (const SplatItem& it : items) {
        if ( !it.splats || !it.splats->count || (it.opacity <= 0.) || (it.size <= 0.) ) {
            continue;
        }
        Set s;
        s.splats = it.splats;
        s.tree = treeOf(*it.splats, it.size, threads);
        if ( s.tree->quads.empty() ) {
            continue;
        }
        s.inverse = it.world.inverse();
        s.space = it.space;
        s.degree = it.degree;
        s.keep = 1.f - std::max( 0.f, std::min(1.f, it.splats->glow) );
        s.opacity = (float)it.opacity;
        s.tint[0] = (float)it.tint.x; s.tint[1] = (float)it.tint.y; s.tint[2] = (float)it.tint.z;
        if (it.light) {
            const size_t n = it.splats->count;
            s.light = std::make_shared<std::vector<float> >(n * 3, 1.f);
            splatLight(it, threads, s.light->data());
        }
        _mixed = _mixed || ( !_sets.empty() && (_sets[0].space != s.space) );
        _sets.push_back(s);
    }
}

void
SplatRays::along(const Vec3& from, const Vec3& d, double t0, double t1, float rgba[4], bool coarse) const
{
    const float least = coarse ? 0.03f : kLeast, full = coarse ? 0.95f : 0.99f, widest = coarse ? 7.f : 12.f;
    rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0.f;
    struct Ray { float o[3], d[3], i[3]; double unit[3]; };
    static thread_local std::vector<Ray> rays;
    static thread_local std::vector<Open> open;
    static thread_local std::vector<Met> met;
    open.clear();
    met.clear();
    rays.resize( _sets.size() );
    const float a0 = (float)t0, a1 = (float)std::min(t1, 1e30);
    // where the ray enters the four boxes: bits of those it meets
    const auto enter = [&](const SplatTree::Quad& n, const Ray& r, float* at) {
#ifdef SOLV_TRACE_SSE
        __m128 lo = _mm_set1_ps(a0), hi = _mm_set1_ps(a1);
        for (int k = 0; k < 3; ++k) {
            const __m128 o = _mm_set1_ps(r.o[k]), i = _mm_set1_ps(r.i[k]);
            const __m128 p = _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(n.lo[k]), o), i), q = _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(n.hi[k]), o), i);
            lo = _mm_max_ps( lo, _mm_min_ps(p, q) );
            hi = _mm_min_ps( hi, _mm_max_ps(p, q) );
        }
        _mm_storeu_ps(at, lo);

        return _mm_movemask_ps( _mm_cmple_ps(lo, hi) );
#else
        int bits = 0;
        for (int c = 0; c < 4; ++c) {
            float lo = a0, hi = a1;
            for (int k = 0; k < 3; ++k) {
                const float p = (n.lo[k][c] - r.o[k]) * r.i[k], q = (n.hi[k][c] - r.o[k]) * r.i[k];
                lo = std::max( lo, std::min(p, q) );
                hi = std::min( hi, std::max(p, q) );
            }
            at[c] = lo;
            bits |= (lo <= hi ? 1 : 0) << c;
        }

        return bits;
#endif
    };
    for (size_t s = 0; s < _sets.size(); ++s) {
        Ray& r = rays[s];
        const Vec3 o = _sets[s].inverse.point(from), e = _sets[s].inverse.vector(d);
        const double c[3] = { e.x, e.y, e.z }, p[3] = { o.x, o.y, o.z }, l = 1. / std::max( 1e-30, std::sqrt( dot(e, e) ) );
        for (int k = 0; k < 3; ++k) {
            r.o[k] = (float)p[k];
            r.d[k] = (float)c[k];
            r.i[k] = 1.f / ( std::fabs(r.d[k]) > 1e-20f ? r.d[k] : 1e-20f );
            r.unit[k] = c[k] * l;
        }
        open.push_back( Open{ a0, 0, 0, (int)s } );
    }
    std::make_heap(open.begin(), open.end(), later);
    const int space = _mixed ? 2 : (_sets.empty() ? 2 : _sets[0].space);
    // near first: a splat is taken when no box in front of it is left
    while ( !open.empty() || !met.empty() ) {
        if ( !met.empty() && ( open.empty() || (met.front().t <= open.front().t) ) ) {
            const Met h = met.front();
            std::pop_heap(met.begin(), met.end(), laterMet);
            met.pop_back();
            const Set& s = _sets[h.set];
            const size_t i = (size_t)h.ball;
            float c[3] = { s.splats->color[i * 3], s.splats->color[i * 3 + 1], s.splats->color[i * 3 + 2] };
            const float k = h.a * (1.f - rgba[3]);
            if ( (s.degree > 0) && (s.splats->degree > 0) ) { splatDirectionColor(*s.splats, i, k > 0.02f && !coarse ? s.degree : 1, rays[h.set].unit, c); }
            for (int q = 0; q < 3; ++q) { c[q] = std::max(0.f, c[q]) * s.tint[q]; }
            if (s.light) { splatLit(s.space, &(*s.light)[i * 3], c); }
            if (_mixed) { float v[4] = { c[0], c[1], c[2], 1.f }; splatToLinear(s.space, v); c[0] = v[0]; c[1] = v[1]; c[2] = v[2]; }
            for (int q = 0; q < 3; ++q) { rgba[q] += c[q] * k; }
            rgba[3] += k * s.keep;
            if (rgba[3] >= full) {
                break;
            }
            continue;
        }
        const Open n = open.front();
        std::pop_heap(open.begin(), open.end(), later);
        open.pop_back();
        const SplatTree& tree = *_sets[n.set].tree;
        const Ray& r = rays[n.set];
        if (n.count == 0) {
            const SplatTree::Quad& q = tree.quads[n.node];
            float t[4];
            const int bits = enter(q, r, t);
            for (int k = 0; k < 4; ++k) {
                if ( (bits & (1 << k)) && (q.child[k] >= 0) ) {
                    open.push_back( Open{ t[k], q.child[k], q.count[k], n.set } );
                    std::push_heap(open.begin(), open.end(), later);
                }
            }
            continue;
        }
        for (int j = n.node; j < n.node + n.count; ++j) {
            const SplatTree::Ball& b = tree.balls[j];
            const float v[3] = { r.o[0] - b.p[0], r.o[1] - b.p[1], r.o[2] - b.p[2] };
            float o[3], e[3];
            for (int k = 0; k < 3; ++k) {
                o[k] = b.w[k * 3] * v[0] + b.w[k * 3 + 1] * v[1] + b.w[k * 3 + 2] * v[2];
                e[k] = b.w[k * 3] * r.d[0] + b.w[k * 3 + 1] * r.d[1] + b.w[k * 3 + 2] * r.d[2];
            }
            const float t = -(o[0] * e[0] + o[1] * e[1] + o[2] * e[2]) / std::max(1e-30f, e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            if ( !(t > a0) || (t >= a1) ) {
                continue;
            }
            const float x = o[0] + e[0] * t, y = o[1] + e[1] * t, z = o[2] + e[2] * t, m = x * x + y * y + z * z;
            if (m > widest) {
                continue;
            }
            const float a = b.alpha * _sets[n.set].opacity * std::exp(-0.5f * m);
            if (a < least) {
                continue;
            }
            met.push_back( Met{ t, a, b.id, n.set } );
            std::push_heap(met.begin(), met.end(), laterMet);
        }
    }
    splatToLinear(space, rgba);
    if (rgba[3] >= full) {
        // nearly closed is closed
        const float g = 1.f / rgba[3];
        for (int k = 0; k < 4; ++k) { rgba[k] *= g; }
    }
}
} // namespace Solv3D
