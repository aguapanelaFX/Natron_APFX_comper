/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/Solv3D/Deep/SolvDeep.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <system_error>
#include <thread>

namespace SolvDeep {

size_t
Image::bytes() const
{
    size_t n = sizeof(Image) + start.capacity() * sizeof(std::uint64_t) + samples.capacity() * sizeof(Sample);
    for (const Extra& e : extras) {
        n += e.v.capacity() * sizeof(float);
    }

    return n;
}

int
Image::extra(const std::string& name) const
{
    for (size_t i = 0; i < extras.size(); ++i) {
        if (extras[i].name == name) {
            return (int)i;
        }
    }

    return -1;
}

void
threadedRows(int n, const std::function<void(int, int)>& fn)
{
    const int cores = (int)std::max( 1u, std::thread::hardware_concurrency() );
    const int count = std::min(cores, n);
    if (count <= 1) {
        if (n > 0) {
            fn(0, n);
        }

        return;
    }
    // small pieces: the samples are never spread evenly
    const int piece = std::max( 1, n / (count * 8) );
    std::atomic<int> next(0);
    const auto work = [&]() {
        for (;;) {
            const int a = next.fetch_add(piece);
            if (a >= n) {
                return;
            }
            fn( a, std::min(n, a + piece) );
        }
    };
    std::vector<std::thread> pool;
    for (int i = 1; i < count; ++i) {
        try {
            pool.push_back( std::thread(work) );
        } catch (const std::system_error&) {
            break;
        }
    }
    work();
    for (std::thread& t : pool) {
        t.join();
    }
}

// ---------------------------------------------------------------------------- one pixel

static const double kMaxDepth = 80.;    // optical depth of "opaque"

static double
optical(double a)
{
    return a >= 1. ? kMaxDepth : (a <= 0. ? 0. : -std::log1p(-a));
}

Sample
splitFront(Sample* s, double z)
{
    Sample f = *s;
    if ( (z <= s->z) || !(s->zb > s->z) ) {
        f.zb = f.z;
        std::memset( f.c, 0, sizeof(f.c) );

        return f;
    }
    if (z >= s->zb) {
        s->z = s->zb;
        std::memset( s->c, 0, sizeof(s->c) );

        return f;
    }
    const double t = (z - s->z) / ( (double)s->zb - s->z );
    const double a = std::max( 0., std::min(1., (double)s->c[3]) );
    double kf = t, kb = 1. - t; // how much of the colour each part has
    if (a >= 1.) {
        // no density can be given to it: the front part hides everything
        kf = 1.;
        kb = 1.;
        f.c[3] = 1.f;
        s->c[3] = 1.f;
    } else {
        if (a > 0.) {
            const double u = optical(a);
            const double af = -std::expm1(-u * t), ab = -std::expm1( -u * (1. - t) );
            kf = af / a;
            kb = ab / a;
            f.c[3] = (float)af;
            s->c[3] = (float)ab;
        }
    }
    for (int i = 0; i < 3; ++i) {
        const float c = s->c[i];
        f.c[i] = (float)(c * kf);
        s->c[i] = (float)(c * kb);
    }
    f.zb = (float)z;
    s->z = (float)z;

    return f;
}

// n samples that cover the same depth: light of all of them, dense ones count more
static Sample
mix(const Sample* p, size_t n)
{
    Sample r = p[0];
    if (n == 1) {
        return r;
    }
    double c[3] = { 0, 0, 0 }, all = 0.;
    int solid = 0;
    for (size_t i = 0; i < n; ++i) {
        solid += p[i].c[3] >= 1.f;
        all += optical(p[i].c[3]);
    }
    for (size_t i = 0; i < n; ++i) {
        const double a = std::max( 0., std::min(1., (double)p[i].c[3]) );
        double k;
        if (solid) {
            k = a >= 1. ? 1. / solid : 0.;
        } else {
            k = (a > 0. ? optical(a) / a : 1.) * (all > 0. ? -std::expm1(-all) / all : 1.);
        }
        for (int j = 0; j < 3; ++j) {
            c[j] += p[i].c[j] * k;
        }
    }
    for (int j = 0; j < 3; ++j) {
        r.c[j] = (float)c[j];
    }
    r.c[3] = solid ? 1.f : (float)-std::expm1(-all);

    return r;
}

static bool
before(const Sample& a, const Sample& b)
{
    return (a.z != b.z) ? (a.z < b.z) : (a.zb < b.zb);
}

bool
isTidy(const Sample* in, size_t n)
{
    for (size_t i = 1; i < n; ++i) {
        // surfaces at the same depth are mixed too
        if ( (in[i].z < in[i - 1].zb) || ( (in[i].z == in[i - 1].z) && (in[i].zb == in[i - 1].zb) ) ) {
            return false;
        }
    }

    return true;
}

void
tidy(const Sample* in, size_t n, std::vector<Sample>* out)
{
    out->assign(in, in + n);
    if ( isTidy(in, n) ) {
        return;
    }
    // all the depths where something starts or ends
    std::vector<float> cut;
    cut.reserve(2 * n);
    for (size_t i = 0; i < n; ++i) {
        cut.push_back(in[i].z);
        cut.push_back(in[i].zb);
    }
    std::sort( cut.begin(), cut.end() );
    cut.erase( std::unique( cut.begin(), cut.end() ), cut.end() );
    std::vector<Sample> parts;
    parts.reserve(3 * n);
    for (size_t i = 0; i < n; ++i) {
        Sample s = in[i];
        if (s.zb > s.z) {
            for (std::vector<float>::const_iterator c = std::upper_bound(cut.begin(), cut.end(), s.z); (c != cut.end()) && (*c < s.zb); ++c) {
                parts.push_back( splitFront(&s, *c) );
            }
        }
        parts.push_back(s);
    }
    std::stable_sort(parts.begin(), parts.end(), before);
    out->clear();
    for (size_t i = 0; i < parts.size(); ) {
        size_t j = i + 1;
        while ( (j < parts.size()) && (parts[j].z == parts[i].z) && (parts[j].zb == parts[i].zb) ) {
            ++j;
        }
        out->push_back( mix(&parts[i], j - i) );
        i = j;
    }
}

void
flatten(const Sample* in, size_t n, float rgba[4], std::vector<Sample>* scratch)
{
    if ( !isTidy(in, n) ) {
        tidy(in, n, scratch);
        in = scratch->data();
        n = scratch->size();
    }
    double c[3] = { 0, 0, 0 }, left = 1.;   // what still gets through
    for (size_t i = 0; i < n && left > 0.; ++i) {
        for (int k = 0; k < 3; ++k) {
            c[k] += left * in[i].c[k];
        }
        left *= 1. - std::max( 0., std::min(1., (double)in[i].c[3]) );
    }
    for (int k = 0; k < 3; ++k) {
        rgba[k] = (float)c[k];
    }
    rgba[3] = (float)(1. - left);
}

void
fromContributions(std::vector<Sample>* in)
{
    double left = 1.;
    size_t n = 0;
    for (size_t i = 0; i < in->size(); ++i) {
        Sample s = (*in)[i];
        if (left <= 1e-6) {
            break;
        }
        const double a = std::max( 0., std::min(left, (double)s.c[3]) ), k = 1. / left;
        for (int c = 0; c < 3; ++c) {
            s.c[c] = (float)(s.c[c] * k);
        }
        s.c[3] = (float)std::min(1., a * k);
        // rounding: the last one closes the pixel
        if (s.c[3] > 0.999999f) {
            s.c[3] = 1.f;
        }
        left -= a;
        (*in)[n++] = s;
    }
    in->resize(n);
}

// ---------------------------------------------------------------------------- pictures

MutablePtr
make(int x1, int y1, int x2, int y2, const std::vector<std::string>& names, const FillFn& fill, const ParallelRows& rows)
{
    MutablePtr r = std::make_shared<Image>();
    r->x1 = x1;
    r->y1 = y1;
    r->x2 = std::max(x1, x2);
    r->y2 = std::max(y1, y2);
    const int w = r->width(), h = r->height();
    const size_t ne = names.size();
    r->start.assign( (size_t)w * h + 1, 0 );
    // each row on its own, then all in one piece
    struct Row
    {
        std::vector<Sample> s;
        std::vector<float> e;
    };
    std::vector<Row> all(h);
    rows(h, [&](int a, int b) {
        std::vector<Sample> s;
        std::vector<float> e;
        std::vector<int> order;
        for (int y = a; y < b; ++y) {
            Row& row = all[y];
            for (int x = 0; x < w; ++x) {
                s.clear();
                e.clear();
                fill(x1 + x, y1 + y, &s, &e);
                r->start[(size_t)y * w + x + 1] = s.size();
                if ( ne && ( e.size() < s.size() * ne ) ) {
                    e.resize(s.size() * ne, 0.f);
                }
                if ( std::is_sorted(s.begin(), s.end(), before) ) {
                    row.s.insert( row.s.end(), s.begin(), s.end() );
                    row.e.insert( row.e.end(), e.begin(), e.begin() + s.size() * ne );
                    continue;
                }
                order.resize( s.size() );
                for (size_t i = 0; i < s.size(); ++i) {
                    order[i] = (int)i;
                }
                std::stable_sort( order.begin(), order.end(), [&s](int p, int q) { return before(s[p], s[q]); } );
                for (int i : order) {
                    row.s.push_back(s[i]);
                    row.e.insert( row.e.end(), e.begin() + i * ne, e.begin() + (i + 1) * ne );
                }
            }
        }
    });
    for (size_t i = 1; i < r->start.size(); ++i) {
        r->start[i] += r->start[i - 1];
    }
    const size_t total = r->start.back();
    r->samples.resize(total);
    r->extras.resize(ne);
    for (size_t k = 0; k < ne; ++k) {
        r->extras[k].name = names[k];
        r->extras[k].v.resize(total);
    }
    rows(h, [&](int a, int b) {
        for (int y = a; y < b; ++y) {
            Row& row = all[y];
            const size_t at = r->start[(size_t)y * w];
            std::copy( row.s.begin(), row.s.end(), r->samples.begin() + at );
            for (size_t k = 0; k < ne; ++k) {
                for (size_t i = 0; i < row.s.size(); ++i) {
                    r->extras[k].v[at + i] = row.e[i * ne + k];
                }
            }
            std::vector<Sample>().swap(row.s);
            std::vector<float>().swap(row.e);
        }
    });

    return r;
}

static std::vector<std::string>
namesOf(const Image& in)
{
    std::vector<std::string> n;
    for (const Extra& e : in.extras) {
        n.push_back(e.name);
    }

    return n;
}

MutablePtr
combine(const std::vector<ImagePtr>& in, const ParallelRows& rows)
{
    std::vector<std::string> names;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    bool any = false;
    for (const ImagePtr& p : in) {
        if ( !p || (p->width() <= 0) || (p->height() <= 0) ) {
            continue;
        }
        x1 = any ? std::min(x1, p->x1) : p->x1;
        y1 = any ? std::min(y1, p->y1) : p->y1;
        x2 = any ? std::max(x2, p->x2) : p->x2;
        y2 = any ? std::max(y2, p->y2) : p->y2;
        any = true;
        for (const Extra& e : p->extras) {
            if ( std::find(names.begin(), names.end(), e.name) == names.end() ) {
                names.push_back(e.name);
            }
        }
    }
    std::vector<std::vector<int> > where( in.size() );
    for (size_t i = 0; i < in.size(); ++i) {
        for (const std::string& n : names) {
            where[i].push_back(in[i] ? in[i]->extra(n) : -1);
        }
    }

    return make(x1, y1, x2, y2, names, [&](int x, int y, std::vector<Sample>* s, std::vector<float>* e) {
        for (size_t i = 0; i < in.size(); ++i) {
            const Image* p = in[i].get();
            if ( !p || !p->inside(x, y) ) {
                continue;
            }
            const size_t k = p->index(x, y);
            for (size_t j = p->start[k]; j < p->start[k + 1]; ++j) {
                s->push_back(p->samples[j]);
                for (int q : where[i]) {
                    e->push_back(q >= 0 ? p->extras[q].v[j] : 0.f);
                }
            }
        }
    }, rows);
}

MutablePtr
holdout(const Image& a, const Image& b, double soften, const ParallelRows& rows)
{
    const size_t ne = a.extras.size();

    return make(a.x1, a.y1, a.x2, a.y2, namesOf(a), [&](int x, int y, std::vector<Sample>* out, std::vector<float>* e) {
        const size_t k = a.index(x, y);
        const size_t n = a.start[k + 1] - a.start[k];
        const Sample* sa = a.samples.data() + a.start[k];
        const size_t kb = b.inside(x, y) ? b.index(x, y) : 0;
        const size_t nb = b.inside(x, y) ? b.start[kb + 1] - b.start[kb] : 0;
        const auto keepExtras = [&](size_t i) {
            for (size_t q = 0; q < ne; ++q) {
                e->push_back(a.extras[q].v[a.start[k] + i]);
            }
        };
        if ( (n == 0) || (nb == 0) ) {
            for (size_t i = 0; i < n; ++i) {
                out->push_back(sa[i]);
                keepExtras(i);
            }

            return;
        }
        // Only the depths of B matter for A: A is cut there, each part loses what is in front of it, and shares the
        // light with B where both are volumes. The amounts that A adds to the merged picture become samples again.
        const Sample* sb = b.samples.data() + b.start[kb];
        struct Part { Sample s; size_t from; };
        std::vector<Part> parts;
        std::vector<float> cut;
        for (size_t i = 0; i < nb; ++i) {
            cut.push_back(sb[i].z);
            cut.push_back(sb[i].zb);
        }
        for (size_t i = 0; i < n; ++i) {
            cut.push_back(sa[i].z);     // A can overlap itself
            cut.push_back(sa[i].zb);
        }
        std::sort( cut.begin(), cut.end() );
        cut.erase( std::unique( cut.begin(), cut.end() ), cut.end() );
        for (size_t i = 0; i < n; ++i) {
            Sample s = sa[i];
            if (s.zb > s.z) {
                for (std::vector<float>::const_iterator c = std::upper_bound(cut.begin(), cut.end(), s.z); (c != cut.end()) && (*c < s.zb); ++c) {
                    Part p = { splitFront(&s, *c), i };
                    parts.push_back(p);
                }
            }
            Part p = { s, i };
            parts.push_back(p);
        }
        std::stable_sort( parts.begin(), parts.end(), [](const Part& p, const Part& q) { return before(p.s, q.s); } );
        std::vector<Sample> tb;
        tidy(sb, nb, &tb);
        double leftA = 1.;              // of A itself
        double added = 0.;              // alpha that A has added so far
        for (size_t i = 0; i < parts.size(); ) {
            // parts of A that cover the same depth
            size_t j = i + 1;
            while ( (j < parts.size()) && (parts[j].s.z == parts[i].s.z) && (parts[j].s.zb == parts[i].s.zb) ) {
                ++j;
            }
            const float z0 = parts[i].s.z, z1 = parts[i].s.zb;
            double front = 1., vb = 0.; // what gets through B in front of it; density of B at the same place
            int walls = 0;              // solid samples of B at the same place
            for (const Sample& s : tb) {
                const double alpha = std::max( 0., std::min(1., (double)s.c[3]) );
                if (s.zb > s.z) {
                    const double depth = (double)s.zb - s.z;
                    if (s.zb <= z0) {
                        front *= 1. - alpha;
                    } else {
                        // a volume: the part in front, and the part at the same place
                        if (s.z < z0) {
                            front *= std::exp(-optical(alpha) * (z0 - s.z) / depth);
                        }
                        const double shared = std::min(s.zb, z1) - (double)std::max(s.z, z0);
                        if (shared > 0.) {
                            vb += optical(alpha) * shared / depth;
                            walls += alpha >= 1.;
                        }
                    }
                } else if (soften > 0.) {
                    const double t = std::max( 0., std::min( 1., (z0 - s.z) / soften + 0.5 ) );
                    front *= 1. - alpha * t * t * (3. - 2. * t);
                } else if ( (s.z < z0) || ( (s.z == z0) && (z1 > z0) ) ) {
                    front *= 1. - alpha;
                } else if ( (s.z == z0) && (z1 == z0) ) {
                    vb += optical(alpha);   // two surfaces at the same depth
                    if (alpha >= 1.) {
                        for (size_t q = 0; q < nb; ++q) {
                            walls += (sb[q].z == z0) && (sb[q].zb == z0) && (sb[q].c[3] >= 1.f);
                        }
                    }
                }
            }
            // density of all the parts of A here
            double ua = 0.;
            int solid = 0;
            for (size_t q = i; q < j; ++q) {
                ua += optical(parts[q].s.c[3]);
                solid += parts[q].s.c[3] >= 1.f;
            }
            for (size_t q = i; q < j; ++q) {
                const Sample& s = parts[q].s;
                const double al = std::max( 0., std::min(1., (double)s.c[3]) );
                double k1;      // share of its colour that ends in the picture
                if (solid + walls > 0) {
                    k1 = al >= 1. ? 1. / ( solid + walls ) : 0.;
                } else {
                    const double u = optical(al), all = ua + vb;
                    const double w = all > 0. ? -std::expm1(-all) / all : 1.;
                    k1 = (al > 0. ? u / al : 1.) * w;
                }
                const double k2 = k1 * front * leftA;
                const double free = 1. - added;
                if ( (k2 <= 0.) || (free <= 1e-6) ) {
                    continue;
                }
                Sample r = s;
                for (int c = 0; c < 3; ++c) {
                    r.c[c] = (float)(s.c[c] * k2 / free);
                }
                const double got = std::min(free, al * k2);
                r.c[3] = (float)std::min(1., got / free);
                added += got;
                // several at the same depth would be mixed again: they are in order, so give them no thickness
                if (j - i > 1) {
                    r.z = r.zb = (float)( z0 + ( (double)z1 - z0 ) * (q - i + 0.5) / (j - i) );
                    if (z1 == z0) {
                        r.z = r.zb = std::nextafter( z0 + (float)(q - i) * std::fabs(z0) * 1e-6f, 1e30f );
                    }
                }
                out->push_back(r);
                keepExtras(parts[q].from);
            }
            leftA *= std::exp(-ua);
            if (solid) {
                break;
            }
            i = j;
        }
    }, rows);
}

MutablePtr
simplify(const Image& in, double distance, int maxSamples, const ParallelRows& rows)
{
    const size_t ne = in.extras.size();

    return make(in.x1, in.y1, in.x2, in.y2, namesOf(in), [&](int x, int y, std::vector<Sample>* out, std::vector<float>* e) {
        const size_t k = in.index(x, y), first = in.start[k], n = in.start[k + 1] - first;
        std::vector<Sample> t;
        std::vector<float> values;
        const bool clean = isTidy(in.samples.data() + first, n);
        tidy(in.samples.data() + first, n, &t);
        double d = distance;
        for (int pass = 0; pass < 40; ++pass) {
            out->clear();
            values.clear();
            double left = 1.;       // of the group
            double through = 1.;    // of the pixel
            for (size_t i = 0; i < t.size(); ++i) {
                const Sample& s = t[i];
                if (through <= 0.) {
                    break;
                }
                const bool join = !out->empty() && ( (double)s.zb - out->back().z <= d );
                if (!join) {
                    if ( (s.c[3] <= 0.f) && (s.c[0] == 0.f) && (s.c[1] == 0.f) && (s.c[2] == 0.f) ) {
                        continue;
                    }
                    out->push_back(s);
                    left = 1. - std::max( 0., std::min(1., (double)s.c[3]) );
                    for (size_t q = 0; q < ne; ++q) {
                        // values can not be added up: the first one of the group stays (cut samples: the closest)
                        size_t src = std::min(i, n - 1);
                        if (!clean) {
                            for (src = 0; (src + 1 < n) && (in.samples[first + src].zb < s.zb); ++src) {}
                        }
                        values.push_back(in.extras[q].v[first + src]);
                    }
                } else {
                    Sample& g = out->back();
                    for (int c = 0; c < 3; ++c) {
                        g.c[c] = (float)(g.c[c] + left * s.c[c]);
                    }
                    left *= 1. - std::max( 0., std::min(1., (double)s.c[3]) );
                    g.c[3] = (float)(1. - left);
                    g.zb = std::max(g.zb, s.zb);
                }
                through *= 1. - std::max( 0., std::min(1., (double)s.c[3]) );
            }
            if ( (maxSamples <= 0) || ( (int)out->size() <= maxSamples ) ) {
                break;
            }
            // too many: a wider distance
            const double span = (double)t.back().zb - t.front().z;
            d = std::max(d * 1.5, span / (maxSamples * 4.) );
        }
        e->swap(values);
    }, rows);
}

MutablePtr
resample(const Image& in, double sx, double sy, double ox, double oy, int x1, int y1, int x2, int y2, const ParallelRows& rows)
{
    const size_t ne = in.extras.size();

    return make(x1, y1, x2, y2, namesOf(in), [&](int x, int y, std::vector<Sample>* out, std::vector<float>* e) {
        const int u = (int)std::floor( (x + 0.5 - ox) / sx ), v = (int)std::floor( (y + 0.5 - oy) / sy );
        if ( !in.inside(u, v) ) {
            return;
        }
        const size_t k = in.index(u, v);
        for (size_t i = in.start[k]; i < in.start[k + 1]; ++i) {
            out->push_back(in.samples[i]);
            for (size_t q = 0; q < ne; ++q) {
                e->push_back(in.extras[q].v[i]);
            }
        }
    }, rows);
}

void
flattenImage(const Image& in, Flat* rgba, std::vector<float>* depth, DepthMode mode, const ParallelRows& rows)
{
    const int w = rgba->x2 - rgba->x1, h = rgba->y2 - rgba->y1;
    if (depth) {
        depth->assign( (size_t)std::max(0, w) * std::max(0, h), 0.f );
    }
    rows(h, [&](int a, int b) {
        std::vector<Sample> scratch;
        for (int y = a; y < b; ++y) {
            for (int x = 0; x < w; ++x) {
                const int px = rgba->x1 + x, py = rgba->y1 + y;
                float* o = rgba->px(px, py);
                if ( !in.inside(px, py) ) {
                    o[0] = o[1] = o[2] = o[3] = 0.f;
                    continue;
                }
                const size_t k = in.index(px, py);
                const Sample* s = in.samples.data() + in.start[k];
                const size_t n = in.start[k + 1] - in.start[k];
                flatten(s, n, o, &scratch);
                if (depth && n) {
                    double z = 0.;
                    if (mode == eDepthFront) {
                        z = s[0].z;
                        for (size_t i = 0; i < n; ++i) {
                            if (s[i].c[3] > 0.f) {
                                z = s[i].z;
                                break;
                            }
                        }
                    } else if (mode == eDepthBack) {
                        for (size_t i = 0; i < n; ++i) {
                            z = std::max(z, (double)s[i].zb);
                        }
                    } else {
                        double left = 1., sum = 0.;
                        for (size_t i = 0; i < n; ++i) {
                            const double al = std::max( 0., std::min(1., (double)s[i].c[3]) );
                            z += left * al * 0.5 * ( (double)s[i].z + s[i].zb );
                            sum += left * al;
                            left *= 1. - al;
                        }
                        z = sum > 0. ? z / sum : s[0].z;
                    }
                    (*depth)[(size_t)y * w + x] = (float)z;
                }
            }
        }
    });
}

MutablePtr
recolor(const Image& in, const Flat& flat, bool keep, bool matchAlpha, const ParallelRows& rows)
{
    const size_t ne = in.extras.size();

    return make(in.x1, in.y1, in.x2, in.y2, namesOf(in), [&](int x, int y, std::vector<Sample>* out, std::vector<float>* e) {
        const size_t k = in.index(x, y), first = in.start[k], n = in.start[k + 1] - first;
        if (n == 0) {
            return;
        }
        const float* f = flat.at(x, y);
        float was[4];
        std::vector<Sample> scratch;
        flatten(in.samples.data() + first, n, was, &scratch);
        const double fa = f ? std::max( 0., std::min(1., (double)f[3]) ) : 0.;
        // the density of every sample by the same factor gives the wanted alpha
        double power = 1.;
        if ( matchAlpha && (was[3] > 0.f) ) {
            double all = 0.;
            for (size_t i = 0; i < n; ++i) {
                all += optical(in.samples[first + i].c[3]);
            }
            power = all > 0. ? optical(fa) / all : 0.;
        }
        for (size_t i = 0; i < n; ++i) {
            Sample s = in.samples[first + i];
            const double a0 = std::max( 0., std::min(1., (double)s.c[3]) );
            const double a1 = matchAlpha ? ( (a0 >= 1.) && (fa >= 1.) ? 1. : -std::expm1(-optical(a0) * power) ) : a0;
            for (int c = 0; c < 3; ++c) {
                double v = 0.;
                if (f) {
                    // the colour under the alpha of the deep picture
                    const double total = matchAlpha ? fa : was[3];
                    const double flatColour = total > 0. ? f[c] / total : 0.;
                    if ( keep && (was[c] != 0.f) && (a0 > 0.) ) {
                        v = s.c[c] / a0 * a1 * ( flatColour * was[3] / was[c] );
                    } else {
                        v = flatColour * a1;
                    }
                }
                s.c[c] = (float)v;
            }
            s.c[3] = (float)a1;
            out->push_back(s);
            for (size_t q = 0; q < ne; ++q) {
                e->push_back(in.extras[q].v[first + i]);
            }
        }
    }, rows);
}

} // namespace SolvDeep
