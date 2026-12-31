/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/Solv3D/Deep/SolvDeepOps.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>

#include "Plugins/APFX/Defocus/APFXDefocusMath.h"

namespace SolvDeep {

static double
unit(double v)
{
    return v <= 0. ? 0. : (v >= 1. ? 1. : v);
}

static double
smooth(double t)
{
    t = unit(t);

    return t * t * (3. - 2. * t);
}

static std::vector<std::string>
names(const Image& in)
{
    std::vector<std::string> n;
    for (const Extra& e : in.extras) {
        n.push_back(e.name);
    }

    return n;
}

static void
copyExtras(const Image& in, size_t i, std::vector<float>* e)
{
    for (const Extra& q : in.extras) {
        e->push_back(q.v[i]);
    }
}

MutablePtr
transform(const Image& in, int dx, int dy, double zScale, double zOffset, const ParallelRows& rows)
{
    if (zScale < 0.) {
        // turned around: the order of the samples too
        return make(in.x1 + dx, in.y1 + dy, in.x2 + dx, in.y2 + dy, names(in), [&](int x, int y, std::vector<Sample>* s, std::vector<float>* e) {
            const size_t k = in.index(x - dx, y - dy);
            for (size_t i = in.start[k]; i < in.start[k + 1]; ++i) {
                Sample q = in.samples[i];
                const float a = (float)(q.z * zScale + zOffset), b = (float)(q.zb * zScale + zOffset);
                q.z = std::min(a, b);
                q.zb = std::max(a, b);
                s->push_back(q);
                copyExtras(in, i, e);
            }
        }, rows);
    }
    MutablePtr r = std::make_shared<Image>(in);
    r->x1 += dx; r->x2 += dx; r->y1 += dy; r->y2 += dy;
    if ( (zScale != 1.) || (zOffset != 0.) ) {
        rows( r->height(), [&](int a, int b) {
            const size_t w = (size_t)r->width();
            for (size_t i = r->start[a * w]; i < r->start[b * w]; ++i) {
                Sample& q = r->samples[i];
                q.z = (float)(q.z * zScale + zOffset);
                q.zb = (float)(q.zb * zScale + zOffset);
            }
        } );
    }

    return r;
}

MutablePtr
crop(const Image& in, const CropBox* box, bool useFront, double front, bool useBack, double back, double soft, bool outside, const ParallelRows& rows)
{
    const float big = std::numeric_limits<float>::max();
    const double nz = useFront ? front : -(double)big, fz = useBack ? back : (double)big;
    soft = std::max(0., soft);

    return make(in.x1, in.y1, in.x2, in.y2, names(in), [&](int x, int y, std::vector<Sample>* s, std::vector<float>* e) {
        const bool boxed = !box || ( (x >= box->x1) && (x < box->x2) && (y >= box->y1) && (y < box->y2) );
        if (!boxed && !outside) {
            return;
        }
        const size_t k = in.index(x, y);
        // weight of a depth: 1 inside, and outside of the kept depths it goes to 0 over 'soft'
        const auto weight = [&](double z) {
            double w = 1.;
            if (z < nz) {
                w = soft > 0. ? smooth(1. - (nz - z) / soft) : 0.;
            } else if (z > fz) {
                w = soft > 0. ? smooth(1. - (z - fz) / soft) : 0.;
            }

            return outside ? 1. - w : w;
        };
        const auto add = [&](Sample q, double w, size_t i) {
            if (w <= 0.) {
                return;
            }
            if (w < 1.) {
                // thinner: alpha and colour together
                for (int c = 0; c < 4; ++c) {
                    q.c[c] = (float)(q.c[c] * w);
                }
            }
            s->push_back(q);
            copyExtras(in, i, e);
        };
        for (size_t i = in.start[k]; i < in.start[k + 1]; ++i) {
            Sample q = in.samples[i];
            if (!boxed) {
                add(q, 1., i);
                continue;
            }
            if ( !(q.zb > q.z) ) {
                add(q, weight(q.z), i);
                continue;
            }
            // volumes are cut at the limits, and in slices where they fade
            double at[2 + 2 * 8];
            int n = 0;
            const int slices = soft > 0. ? 8 : 0;
            if (useFront) {
                for (int j = slices; j > 0; --j) { at[n++] = nz - soft * j / slices; }
                at[n++] = nz;
            }
            if (useBack) {
                at[n++] = fz;
                for (int j = 1; j <= slices; ++j) { at[n++] = fz + soft * j / slices; }
            }
            std::sort(at, at + n);
            for (int j = 0; j < n; ++j) {
                if ( ( (float)at[j] > q.z ) && ( (float)at[j] < q.zb ) ) {
                    const Sample f = splitFront(&q, (float)at[j]);
                    add(f, weight( 0.5 * ( (double)f.z + f.zb ) ), i);
                }
            }
            add(q, weight( 0.5 * ( (double)q.z + q.zb ) ), i);
        }
    }, rows);
}

MutablePtr
grade(const Image& in, const Grade& g, const Flat* mask, int maskChannel, const std::string& matte, const ParallelRows& rows)
{
    MutablePtr r = std::make_shared<Image>(in);
    const int me = matte.empty() ? -1 : in.extra(matte);
    if ( !matte.empty() && (me < 0) ) {
        return r;   // nothing is in a matte that does not exist
    }
    double ig[4];
    for (int c = 0; c < 4; ++c) {
        ig[c] = 1. / std::max(1e-4, g.gamma[c]);
    }
    const int w = r->width();
    rows( r->height(), [&](int a, int b) {
        for (int y = a; y < b; ++y) {
            for (int x = 0; x < w; ++x) {
                double m = g.mix;
                if (mask) {
                    const float* p = mask->at(x + r->x1, y + r->y1);
                    m *= p ? unit(p[maskChannel]) : 0.;
                }
                if (m == 0.) {
                    continue;
                }
                const size_t k = (size_t)y * w + x;
                for (size_t i = r->start[k]; i < r->start[k + 1]; ++i) {
                    const double t = me >= 0 ? m * unit(in.extras[me].v[i]) : m;
                    if (t == 0.) {
                        continue;
                    }
                    Sample& s = r->samples[i];
                    const double al = s.c[3], over = al > 1e-8 ? al : 1.; // no alpha: light, as it is
                    double v[3];
                    for (int c = 0; c < 3; ++c) {
                        v[c] = s.c[c] / over * g.gain[c] + g.offset[c] * (al > 1e-8 ? 1. : 0.);
                        if ( (g.gamma[c] != 1.) && (v[c] > 0.) ) {
                            v[c] = std::pow(v[c], ig[c]);
                        }
                    }
                    if (g.saturation != 1.) {
                        const double l = 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2];
                        for (int c = 0; c < 3; ++c) {
                            v[c] = l + (v[c] - l) * g.saturation;
                        }
                    }
                    double na = al * g.gain[3] + (al > 1e-8 ? g.offset[3] : 0.);
                    if ( (g.gamma[3] != 1.) && (na > 0.) ) {
                        na = std::pow(na, ig[3]);
                    }
                    na = unit(na);
                    const double no = al > 1e-8 ? na : 1.;
                    for (int c = 0; c < 3; ++c) {
                        s.c[c] = (float)( s.c[c] + (v[c] * no - s.c[c]) * t );
                    }
                    s.c[3] = (float)( al + (na - al) * t );
                }
            }
        }
    } );

    return r;
}

MutablePtr
addExtra(const Image& in, const std::string& name, const MatteFn& fn, const ParallelRows& rows)
{
    MutablePtr r = std::make_shared<Image>(in);
    int at = r->extra(name);
    if (at < 0) {
        at = (int)r->extras.size();
        r->extras.push_back( Extra() );
        r->extras.back().name = name;
        r->extras.back().v.assign(r->samples.size(), 0.f);
    }
    std::vector<float>& v = r->extras[at].v;
    const int w = r->width();
    rows( r->height(), [&](int a, int b) {
        for (int y = a; y < b; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t k = (size_t)y * w + x;
                for (size_t i = r->start[k]; i < r->start[k + 1]; ++i) {
                    v[i] = fn(x + r->x1, y + r->y1, r->samples[i], i);
                }
            }
        }
    } );

    return r;
}

MutablePtr
fromFlat(const Flat& rgba, const Flat* depth, int ch, int mode, double constant, double scale, double offset, double thickness, const ParallelRows& rows)
{
    return make(rgba.x1, rgba.y1, rgba.x2, rgba.y2, std::vector<std::string>(), [&](int x, int y, std::vector<Sample>* s, std::vector<float>*) {
        const float* p = rgba.at(x, y);
        if ( !p || ( (p[3] <= 0.f) && (p[0] == 0.f) && (p[1] == 0.f) && (p[2] == 0.f) ) ) {
            return;
        }
        double z = constant;
        if (mode != 2) {
            const float* d = depth ? depth->at(x, y) : nullptr;
            const double v = d ? d[ch] : 0.;
            if ( !(std::fabs(v) < 1e30) || (v == 0.) ) {
                return;     // nothing there
            }
            z = mode == 1 ? 1. / v : v;
        }
        z = z * scale + offset;
        if ( !(std::fabs(z) < 1e30) ) {
            return;
        }
        Sample q;
        q.z = (float)z;
        q.zb = (float)( z + std::max(0., thickness) );
        for (int c = 0; c < 4; ++c) {
            q.c[c] = p[c];
        }
        q.c[3] = (float)unit(q.c[3]);
        s->push_back(q);
    }, rows);
}

MutablePtr
fog(int x1, int y1, int x2, int y2, double front, double back, double opacity, const float rgb[3], double ramp, const Flat* mask, int mc, const ParallelRows& rows)
{
    if (back < front) {
        std::swap(front, back);
    }
    const int n = ramp > 0. ? 16 : 1;
    const double all = opacity >= 1. ? 14. : -std::log1p( -unit(opacity) );  // optical depth of the whole layer

    return make(x1, y1, x2, y2, std::vector<std::string>(), [&](int x, int y, std::vector<Sample>* s, std::vector<float>*) {
        double u = all;
        if (mask) {
            const float* p = mask->at(x, y);
            u *= p ? std::max(0.f, p[mc]) : 0.;
        }
        if (u <= 0.) {
            return;
        }
        for (int i = 0; i < n; ++i) {
            const double a = (double)i / n, b = (i + 1.) / n;
            // density 1 - ramp at the front, 1 + ramp at the back: the sum stays the same
            const double part = (b - a) * (1. - ramp + ramp * (a + b));
            Sample q;
            q.z = (float)(front + (back - front) * a);
            q.zb = (float)(front + (back - front) * b);
            q.c[3] = (float)-std::expm1(-u * part);
            for (int c = 0; c < 3; ++c) {
                q.c[c] = rgb[c] * q.c[3];
            }
            if (q.c[3] > 0.f) {
                s->push_back(q);
            }
        }
    }, rows);
}

MutablePtr
fromFragments(std::vector<std::vector<Fragment> >* fragments, int x1, int y1, int w, const ParallelRows& rows)
{
    const int h = (int)fragments->size();
    // rows sorted by pixel, then depth
    std::vector<std::vector<size_t> > at(h);
    rows(h, [&](int a, int b) {
        for (int y = a; y < b; ++y) {
            std::vector<Fragment>& f = (*fragments)[y];
            std::sort( f.begin(), f.end(), [](const Fragment& p, const Fragment& q) { return p.x != q.x ? p.x < q.x : p.z < q.z; } );
            at[y].assign(w + 1, 0);
            size_t i = 0;
            for (int x = 0; x < w; ++x) {
                while ( (i < f.size()) && (f[i].x < x) ) { ++i; }
                at[y][x] = i;
                while ( (i < f.size()) && (f[i].x == x) ) { ++i; }
            }
            at[y][w] = i;
        }
    });
    std::vector<std::string> id(1, "id");

    return make(x1, y1, x1 + w, y1 + h, id, [&](int x, int y, std::vector<Sample>* s, std::vector<float>* e) {
        const std::vector<Fragment>& f = (*fragments)[y - y1];
        size_t end = at[y - y1][x - x1 + 1];
        for (size_t i = at[y - y1][x - x1]; i < end; ++i) {
            const Fragment& q = f[i];
            // the last sample of the same object, close to this one
            if ( !s->empty() && ( (int)e->back() == q.id ) && (q.z - s->back().z <= 0.005 * std::fabs(q.z)) ) {
                for (int c = 0; c < 4; ++c) {
                    s->back().c[c] += q.c[c];
                }
                continue;
            }
            Sample n;
            n.z = n.zb = q.z;
            for (int c = 0; c < 4; ++c) {
                n.c[c] = q.c[c];
            }
            s->push_back(n);
            e->push_back( (float)q.id );
        }
        fromContributions(s);
    }, rows);
}

double
blurRadius(const Defocus& d, double z)
{
    if (z <= 1e-9) {
        return -d.maxSize;
    }

    return std::max( -d.maxSize, std::min(d.maxSize, d.size * (z - d.focus) / z) );
}

bool
defocus(const Image& in, const Defocus& d, Flat* out, const std::function<bool()>& stop, const ParallelRows& rows)
{
    using namespace APFXDefocus;
    const int X1 = out->x1, Y1 = out->y1, W = out->x2 - X1, H = out->y2 - Y1;
    std::fill(out->d.begin(), out->d.end(), 0.f);
    if ( (W <= 0) || (H <= 0) || in.empty() ) {
        return true;
    }
    // layers in depth: one for every small change of the blur. bounds[i] = blur between layer i and i + 1
    std::vector<double> bounds;
    {
        const double q = std::max(0.25, d.quality);
        std::vector<double> up;
        for (double r = 0.25; r < d.maxSize; ) {
            up.push_back(r);
            r += std::max(0.5 / q, r * 0.12 / q);
        }
        for (size_t i = up.size(); i-- > 0; ) { bounds.push_back(-up[i]); }
        for (double r : up) { bounds.push_back(r); }
    }
    const int layers = (int)bounds.size() + 1;
    // depth where the blur is r (blur grows with the depth)
    std::vector<float> cut( bounds.size() );
    for (size_t i = 0; i < bounds.size(); ++i) {
        const double t = 1. - bounds[i] / std::max(1e-9, d.size);
        cut[i] = t > 1e-9 ? (float)(d.focus / t) : std::numeric_limits<float>::max();
    }
    const auto layerOf = [&](float z) {
        return (int)( std::upper_bound(cut.begin(), cut.end(), z) - cut.begin() );
    };
    // every pixel: its light in each layer, on its own (not yet hidden by the layers in front)
    struct Bit { int layer; float c[4]; };
    const int iw = in.width(), ih = in.height();
    std::vector<std::vector<Bit> > bits(ih);
    std::vector<std::vector<size_t> > first(ih);
    std::vector<unsigned char> used(layers, 0);
    rows(ih, [&](int a, int b) {
        std::vector<Sample> t;
        for (int y = a; y < b; ++y) {
            std::vector<Bit>& v = bits[y];
            first[y].assign(iw + 1, 0);
            for (int x = 0; x < iw; ++x) {
                first[y][x] = v.size();
                const size_t k = (size_t)y * iw + x, n = in.start[k + 1] - in.start[k];
                const Sample* s = in.samples.data() + in.start[k];
                if ( !isTidy(s, n) ) {
                    tidy(s, n, &t);
                    s = t.data();
                }
                const size_t count = s == t.data() && n ? t.size() : n;
                const size_t begin = v.size();
                const auto add = [&](const Sample& q) {
                    if ( (q.c[3] <= 0.f) && (q.c[0] == 0.f) && (q.c[1] == 0.f) && (q.c[2] == 0.f) ) {
                        return;
                    }
                    const int l = layerOf( 0.5f * (q.z + q.zb) );
                    if ( (v.size() > begin) && (v.back().layer == l) ) {
                        Bit& p = v.back();
                        const float left = 1.f - (float)unit(p.c[3]);
                        for (int c = 0; c < 4; ++c) { p.c[c] += left * q.c[c]; }
                    } else {
                        Bit p;
                        p.layer = l;
                        std::memcpy( p.c, q.c, sizeof(p.c) );
                        v.push_back(p);
                    }
                };
                for (size_t i = 0; i < count; ++i) {
                    Sample q = s[i];
                    if (q.zb > q.z) {
                        for (int l = layerOf(q.z); (l < (int)cut.size()) && (cut[l] < q.zb); ++l) {
                            add( splitFront(&q, cut[l]) );
                        }
                    }
                    add(q);
                }
            }
            first[y][iw] = v.size();
        }
    });
    for (const std::vector<Bit>& v : bits) {
        for (const Bit& p : v) { used[p.layer] = 1; }
    }
    // Front to back. Layers with nearly the same blur look through the same part of the lens: what hides a point there is
    // what is in front of it in its own pixel (no seams on surfaces that go through many layers). Layers with a different
    // blur hide each other by how much of the lens they cover.
    const int window = std::max( 2, (int)std::lround( 4. * std::max(0.25, d.quality) ) );
    std::vector<float> covered( (size_t)W * H, 0.f );                   // by the layers before the window
    struct Added { int layer; std::vector<float> a; };
    std::deque<Added> recent;
    std::vector<float> reach( (size_t)W * H, 0.f );                     // largest blur that arrives at a pixel
    Buffer B;
    std::vector<int> from(ih), to(ih);
    for (int l = 0; l < layers; ++l) {
        if (!used[l]) {
            continue;
        }
        if ( stop && stop() ) {
            return false;
        }
        while ( !recent.empty() && (recent.front().layer <= l - window) ) {
            const std::vector<float>& a = recent.front().a;
            rows(H, [&](int r0, int r1) {
                for (size_t i = (size_t)r0 * W; i < (size_t)r1 * W; ++i) { covered[i] = std::min(1.f, covered[i] + a[i]); }
            });
            recent.pop_front();
        }
        const double lo = l == 0 ? -d.maxSize : bounds[l - 1], hi = l == layers - 1 ? d.maxSize : bounds[l];
        ShapeParams sp;
        sp.radius = std::fabs(lo + hi) * 0.5;
        sp.aspect = d.aspect;
        sp.blades = d.blades;
        sp.rotation = lo + hi < 0. ? d.rotation + 180. : d.rotation;    // turned over in front of the focus
        sp.roundness = d.roundness;
        const Kernel K = buildKernel(sp);
        B.allocate(in.x1, in.y1, iw, ih);
        rows(ih, [&](int a, int b) {
            for (int y = a; y < b; ++y) {
                float* o = B.row(y);
                from[y] = iw;
                to[y] = 0;
                const std::vector<Bit>& v = bits[y];
                for (int x = 0; x < iw; ++x) {
                    float through = 1.f;
                    for (size_t i = first[y][x]; (i < first[y][x + 1]) && (v[i].layer <= l); ++i) {
                        if (v[i].layer == l) {
                            for (int c = 0; c < 4; ++c) { o[x * 4 + c] = v[i].c[c] * through; }
                            from[y] = std::min(from[y], x);
                            to[y] = x + 1;
                        } else if (v[i].layer > l - window) {
                            through *= 1.f - (float)unit(v[i].c[3]);
                        }
                    }
                }
            }
            B.prefixRows(a, b);
        });
        recent.push_back( Added() );
        recent.back().layer = l;
        std::vector<float>& mine = recent.back().a;
        mine.assign( (size_t)W * H, 0.f );
        const float norm = (float)(1. / K.area);
        rows(H, [&](int r0, int r1) {
            std::vector<float> acc( (size_t)W * 4 );
            for (int y = r0; y < r1; ++y) {
                int c1 = 0, c2 = 0;
                convolveRowSparse(B, K, from.data(), to.data(), y + Y1, X1, X1 + W, acc.data(), &c1, &c2);
                for (int x = std::max(c1, X1); x < std::min(c2, X1 + W); ++x) {
                    const size_t i = (size_t)y * W + (x - X1);
                    const float t = norm * (1.f - covered[i]);
                    const float* p = &acc[(size_t)(x - X1) * 4];
                    float* o = &out->d[i * 4];
                    for (int c = 0; c < 4; ++c) { o[c] += p[c] * t; }
                    mine[i] = std::max(0.f, p[3] * t);
                    if (mine[i] > 1e-5f) { reach[i] = std::max(reach[i], (float)sp.radius); }
                }
            }
        });
    }
    // where the blur changes fast the light piles up a little
    rows(H, [&](int r0, int r1) {
        for (size_t i = (size_t)r0 * W; i < (size_t)r1 * W; ++i) {
            float* o = &out->d[i * 4];
            if (o[3] > 1.f) {
                const float k = 1.f / o[3];
                for (int c = 0; c < 4; ++c) { o[c] *= k; }
            }
        }
    });
    if (d.fill) {
        // where every pixel around was closed (alpha 1), the result is closed too: what the file does not have behind
        // the front objects, and what is outside of the frame, takes the colour of the rest. 'Around' = as far as the
        // blur reaches at that pixel, in steps of 2 (1, 2, 4... pixels)
        Flat flat;
        flat.reset(in.x1, in.y1, in.x2, in.y2);
        flattenImage(in, &flat, nullptr, eDepthFront, rows);
        const size_t n = (size_t)iw * ih;
        std::vector<float> alpha(n), m(n), m2(n);
        for (size_t i = 0; i < n; ++i) { alpha[i] = flat.d[i * 4 + 3]; }
        // smallest value of a window along a line
        const auto least = [](const float* s, int count, size_t step, int rad, float* o, std::vector<int>* q) {
            q->assign(count + 1, 0);
            int head = 0, tail = 0;
            for (int i = 0, j = 0; i < count; ++i) {
                for (; (j < count) && (j <= i + rad); ++j) {
                    while ( (tail > head) && (s[(size_t)(*q)[tail - 1] * step] >= s[(size_t)j * step]) ) { --tail; }
                    (*q)[tail++] = j;
                }
                while ( (*q)[head] < i - rad ) { ++head; }
                o[(size_t)i * step] = s[(size_t)(*q)[head] * step];
            }
        };
        for (int rad = 1; ; rad *= 2) {
            if ( stop && stop() ) {
                return false;
            }
            const float above = rad == 1 ? -1.f : rad * 0.5f;
            rows(ih, [&](int a, int b) {
                std::vector<int> q;
                for (int y = a; y < b; ++y) { least(&alpha[(size_t)y * iw], iw, 1, rad, &m[(size_t)y * iw], &q); }
            });
            rows(iw, [&](int a, int b) {
                std::vector<int> q;
                for (int x = a; x < b; ++x) { least(&m[x], ih, iw, rad, &m2[x], &q); }
            });
            rows(H, [&](int r0, int r1) {
                for (int y = r0; y < r1; ++y) {
                    for (int x = 0; x < W; ++x) {
                        const size_t i = (size_t)y * W + x;
                        if ( (reach[i] <= above) || (reach[i] > rad) || !in.inside(x + X1, y + Y1) ) {
                            continue;
                        }
                        float* o = &out->d[i * 4];
                        const double t = smooth( (m2[in.index(x + X1, y + Y1)] - 0.9) / 0.1 );
                        if ( (t <= 0.) || (o[3] <= 1e-4f) ) {
                            continue;
                        }
                        const float k = (float)(1. + t * (1. / o[3] - 1.) );
                        for (int c = 0; c < 4; ++c) { o[c] *= k; }
                    }
                }
            });
            if (rad >= d.maxSize) {
                break;
            }
        }
    }

    return true;
}

std::vector<Point>
toPoints(const Image& in, const RayFn& ray, int step, double minAlpha, bool firstOnly, size_t most)
{
    std::vector<Point> r;
    step = std::max(1, step);
    // over the limit: fewer pixels, evenly
    const double expect = (double)in.samples.size() / ( (double)step * step );
    if ( (most > 0) && (expect > most) && !firstOnly ) {
        step = (int)std::ceil( step * std::sqrt(expect / most) );
    }
    for (int y = in.y1; y < in.y2; y += step) {
        for (int x = in.x1; x < in.x2; x += step) {
            const size_t k = in.index(x, y);
            if (in.start[k] == in.start[k + 1]) {
                continue;
            }
            const Ray q = ray(x + 0.5, y + 0.5);
            for (size_t i = in.start[k]; i < in.start[k + 1]; ++i) {
                const Sample& s = in.samples[i];
                if (s.c[3] < minAlpha) {
                    continue;
                }
                if ( (most > 0) && (r.size() >= most) ) {
                    return r;
                }
                const double z = 0.5 * ( (double)s.z + s.zb );
                if ( !(std::fabs(z) < 1e20) ) {
                    continue;
                }
                Point p;
                for (int c = 0; c < 3; ++c) {
                    p.p[c] = (float)(q.o[c] + q.d[c] * z);
                    p.c[c] = s.c[3] > 1e-6f ? s.c[c] / s.c[3] : s.c[c];
                }
                r.push_back(p);
                if (firstOnly) {
                    break;
                }
            }
        }
    }

    return r;
}

// ============================================================================ noise in 3D space
// gradient noise in four dimensions (the fourth one is the evolution), about -1 .. 1. This runs hundreds of millions of times
// for one frame: the hash of a corner is put together from parts that are made once for each axis
static inline float
corner(std::uint32_t h, float x, float y, float z, float w)
{
    h ^= h >> 15;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    // one of 32 directions: three of the four axes, each up or down
    const float v[4][3] = { { y, z, w }, { x, z, w }, { x, y, w }, { x, y, z } };
    const float* p = v[h & 3];

    return ( (h & 4) ? p[0] : -p[0] ) + ( (h & 8) ? p[1] : -p[1] ) + ( (h & 16) ? p[2] : -p[2] );
}

static double
gradientNoise(const double p[4])
{
    static const std::uint32_t prime[4] = { 0x9E3779B1u, 0x7F4A7C15u, 0x94D049BBu, 0xD6E8FEB9u };
    std::uint32_t h[4][2];
    float f[4], w[4];
    for (int i = 0; i < 4; ++i) {
        const double q = std::max( -2e9, std::min(2e9, p[i]) );
        int c = (int)q;
        c -= q < c;
        f[i] = (float)(q - c);
        w[i] = f[i] * f[i] * f[i] * (f[i] * (f[i] * 6.f - 15.f) + 10.f);
        h[i][0] = (std::uint32_t)c * prime[i];
        h[i][1] = h[i][0] + prime[i];
    }
    const auto cell = [&](int k) {
        const float dw = f[3] - k;
        float zv[2];
        for (int z = 0; z < 2; ++z) {
            const std::uint32_t hz = h[3][k] ^ h[2][z];
            const float dz = f[2] - z;
            const std::uint32_t h0 = hz ^ h[1][0], h1 = hz ^ h[1][1];
            const float a = corner(h0 ^ h[0][0], f[0], f[1], dz, dw), b = corner(h0 ^ h[0][1], f[0] - 1.f, f[1], dz, dw);
            const float c = corner(h1 ^ h[0][0], f[0], f[1] - 1.f, dz, dw), d = corner(h1 ^ h[0][1], f[0] - 1.f, f[1] - 1.f, dz, dw);
            const float e = a + (b - a) * w[0], g = c + (d - c) * w[0];
            zv[z] = e + (g - e) * w[1];
        }

        return zv[0] + (zv[1] - zv[0]) * w[2];
    };
    const float a = cell(0);

    // standing still: only half of the work
    return f[3] > 0.f ? a + (cell(1) - a) * w[3] : a;
}

double
noiseAt(const Noise& n, const double p[3])
{
    if (n.amount <= 0.) {
        return 1.;
    }
    double q[4], sum = 0., all = 0., strength = 1.;
    for (int i = 0; i < 3; ++i) {
        q[i] = (p[i] - n.offset[i]) / std::max(1e-6, n.size[i]);
    }
    q[3] = n.evolution;
    const int layers = std::max( 1, std::min(10, n.detail) );
    for (int l = 0; l < layers; ++l) {
        const double v = gradientNoise(q);
        // each about 0 .. 1 with its middle at 0.5
        sum += strength * ( n.look == Noise::eClouds ? 0.5 + 0.75 * v : (n.look == Noise::eBillows ? 1.7 * std::fabs(v) : 1. - 1.7 * std::fabs(v)) );
        all += strength;
        strength *= unit(n.roughness);
        for (int i = 0; i < 3; ++i) {
            q[i] = q[i] * 2. + 17.13 * (i + 1); // away from the origin, where all the layers would meet
        }
        q[3] = q[3] * 2. + 7.;                  // whole numbers: a noise that stands still stays fast
    }
    const double v = sum / all, soft = std::max( 1e-3, 0.8 * unit(n.softness) ), low = 0.5 + ( 0.5 - unit(n.coverage) ) * (0.9 + soft) - 0.5 * soft;

    return 1. - unit(n.amount) * ( 1. - smooth( (v - low) / soft ) );
}

static double
density(double alpha)
{
    return -std::log1p( -std::min(alpha, 0.9999999) );
}

MutablePtr
thin(const Image& in, const Noise& noise, const RayFn& ray, const std::string& matte, const ParallelRows& rows)
{
    std::vector<std::string> names;
    for (const Extra& e : in.extras) {
        names.push_back(e.name);
    }
    const int me = matte.empty() ? -1 : in.extra(matte);
    // the smallest shape that matters for the pieces: the second layer
    const double step = std::max( 1e-6, 0.25 * std::min( noise.size[0], std::min(noise.size[1], noise.size[2]) ) );

    return make(in.x1, in.y1, in.x2, in.y2, names, [&](int x, int y, std::vector<Sample>* s, std::vector<float>* ex) {
        const size_t k = in.index(x, y);
        if (in.start[k] == in.start[k + 1]) {
            return;
        }
        const Ray r = ray(x + 0.5, y + 0.5);
        const double length = std::sqrt(r.d[0] * r.d[0] + r.d[1] * r.d[1] + r.d[2] * r.d[2]);
        const auto at = [&](double z) {
            const double p[3] = { r.o[0] + r.d[0] * z, r.o[1] + r.d[1] * z, r.o[2] + r.d[2] * z };

            return noiseAt(noise, p);
        };
        for (size_t i = in.start[k]; i < in.start[k + 1]; ++i) {
            Sample rest = in.samples[i];
            const double part = me >= 0 ? unit(in.extras[me].v[i]) : (matte.empty() ? 1. : 0.);
            const double z0 = rest.z, dz = (double)rest.zb - rest.z;
            const int pieces = ( (dz > 0.) && (part > 0.) ) ? std::max( 1, std::min( 24, (int)std::ceil(dz * length / step) ) ) : 1;
            for (int j = 0; j < pieces; ++j) {
                const double a = z0 + dz * j / pieces, b = z0 + dz * (j + 1) / pieces;
                Sample q = j + 1 < pieces ? splitFront(&rest, b) : rest;
                if (part > 0.) {
                    const double v = dz > 0. ? 0.5 * ( at(a + (b - a) * 0.25) + at(a + (b - a) * 0.75) ) : at(a);
                    const double m = 1. - part * (1. - v), al = unit(q.c[3]);
                    // volumes get less dense, surfaces less covering
                    const double na = ( (dz > 0.) && (al < 1.) ) ? -std::expm1(-density(al) * m) : al * m;
                    const double f = al > 0. ? na / al : m;
                    for (int c = 0; c < 3; ++c) {
                        q.c[c] = (float)(q.c[c] * f);
                    }
                    q.c[3] = (float)na;
                    if (m <= 0.) {
                        continue;
                    }
                }
                s->push_back(q);
                for (const Extra& e : in.extras) {
                    ex->push_back(e.v[i]);
                }
            }
        }
    }, rows);
}

MutablePtr
noisyFog(int x1, int y1, int x2, int y2, double front, double back, double opacity, const float rgb[3], double ramp, const Flat* mask, int mc,
         const Noise& noise, const RayFn& ray, int slices, const Image* solid, const ParallelRows& rows)
{
    if (back < front) {
        std::swap(front, back);
    }
    const int n = std::max( 1, std::min(64, slices) ), looks = 3;
    const double all = opacity >= 1. ? 14. : -std::log1p( -unit(opacity) );

    return make(x1, y1, x2, y2, std::vector<std::string>(), [&](int x, int y, std::vector<Sample>* s, std::vector<float>*) {
        double u = all;
        if (mask) {
            const float* p = mask->at(x, y);
            u *= p ? std::max(0.f, p[mc]) : 0.;
        }
        if (u <= 0.) {
            return;
        }
        double end = std::numeric_limits<double>::max();
        if ( solid && solid->inside(x, y) ) {
            const size_t k = solid->index(x, y);
            for (size_t i = solid->start[k]; i < solid->start[k + 1]; ++i) {
                if (solid->samples[i].c[3] >= 1.f) {
                    end = solid->samples[i].zb;
                    break;
                }
            }
        }
        const Ray r = ray(x + 0.5, y + 0.5);
        for (int i = 0; i < n; ++i) {
            const double z0 = front + (back - front) * i / n;
            if (z0 > end) {
                break;
            }
            double part = 0.;
            for (int j = 0; j < looks; ++j) {
                const double a = (i + (double)j / looks) / n, b = (i + (j + 1.) / looks) / n, z = front + (back - front) * 0.5 * (a + b);
                const double p[3] = { r.o[0] + r.d[0] * z, r.o[1] + r.d[1] * z, r.o[2] + r.d[2] * z };
                part += (b - a) * (1. - ramp + ramp * (a + b)) * noiseAt(noise, p);
            }
            Sample q;
            q.z = (float)z0;
            q.zb = (float)(front + (back - front) * (i + 1) / n);
            q.c[3] = (float)-std::expm1(-u * part);
            for (int c = 0; c < 3; ++c) {
                q.c[c] = rgb[c] * q.c[3];
            }
            if (q.c[3] > 1e-5f) {
                s->push_back(q);
            }
        }
    }, rows);
}

// ============================================================================ keymix
MutablePtr
keymix(const Image* a, const Image* b, const Flat* mask, int mc, bool invert, double mix, const ParallelRows& rows)
{
    const Image* in[2] = { b, a };
    std::vector<std::string> names;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    bool any = false;
    for (const Image* p : in) {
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
    std::vector<int> where[2];
    for (int i = 0; i < 2; ++i) {
        for (const std::string& n : names) {
            where[i].push_back(in[i] ? in[i]->extra(n) : -1);
        }
    }

    return make(x1, y1, x2, y2, names, [&](int x, int y, std::vector<Sample>* s, std::vector<float>* ex) {
        double m = unit(mix);
        if (mask) {
            const float* p = mask->at(x, y);
            const double v = p ? unit(p[mc]) : 0.;
            m *= invert ? 1. - v : v;
        }
        const Sample* list[2] = { nullptr, nullptr };
        size_t n[2] = { 0, 0 }, first[2] = { 0, 0 };
        for (int i = 0; i < 2; ++i) {
            if ( in[i] && in[i]->inside(x, y) ) {
                const size_t k = in[i]->index(x, y);
                first[i] = in[i]->start[k];
                n[i] = in[i]->start[k + 1] - first[i];
                list[i] = in[i]->samples.data() + first[i];
            }
        }
        const auto extrasOf = [&](int i, size_t j) {
            for (int e : where[i]) {
                ex->push_back(e >= 0 ? in[i]->extras[e].v[first[i] + j] : 0.f);
            }
        };
        if ( (m <= 0.) || (m >= 1.) ) {
            const int i = m >= 1. ? 1 : 0;
            for (size_t j = 0; j < n[i]; ++j) {
                s->push_back(list[i][j]);
                extrasOf(i, j);
            }

            return;
        }
        // Both lists are cut at the same depths. What every piece adds to its own picture is weighted, and a list that adds
        // the same amounts is made from the sum.
        static thread_local std::vector<Sample> own[2], parts;
        static thread_local std::vector<float> cut;
        static thread_local std::vector<int> from;
        static thread_local std::vector<std::pair<Sample, int> > sum;
        cut.clear();
        sum.clear();
        for (int i = 0; i < 2; ++i) {
            own[i].clear();
            if (n[i]) {
                tidy(list[i], n[i], &own[i]);
            }
            for (const Sample& q : own[i]) {
                cut.push_back(q.z);
                cut.push_back(q.zb);
            }
        }
        std::sort( cut.begin(), cut.end() );
        cut.erase( std::unique( cut.begin(), cut.end() ), cut.end() );
        for (int i = 0; i < 2; ++i) {
            const double weight = i ? m : 1. - m;
            double left = 1.;
            parts.clear();
            for (Sample q : own[i]) {
                if (q.zb > q.z) {
                    for (std::vector<float>::const_iterator c = std::upper_bound(cut.begin(), cut.end(), q.z); (c != cut.end()) && (*c < q.zb); ++c) {
                        parts.push_back( splitFront(&q, *c) );
                    }
                }
                parts.push_back(q);
            }
            for (Sample q : parts) {
                const double al = unit(q.c[3]);
                for (int c = 0; c < 3; ++c) {
                    q.c[c] = (float)(q.c[c] * left * weight);
                }
                q.c[3] = (float)(al * left * weight);
                sum.push_back( std::make_pair(q, i) );
                left *= 1. - al;
                if (left <= 0.) {
                    break;
                }
            }
        }
        std::stable_sort( sum.begin(), sum.end(), [](const std::pair<Sample, int>& p, const std::pair<Sample, int>& q) {
            return p.first.z != q.first.z ? p.first.z < q.first.z : p.first.zb < q.first.zb;
        } );
        parts.clear();
        from.clear();
        for (const std::pair<Sample, int>& q : sum) {
            if ( !parts.empty() && (parts.back().z == q.first.z) && (parts.back().zb == q.first.zb) ) {
                if (q.first.c[3] > parts.back().c[3]) {
                    from.back() = q.second;
                }
                for (int c = 0; c < 4; ++c) {
                    parts.back().c[c] += q.first.c[c];
                }
            } else {
                parts.push_back(q.first);
                from.push_back(q.second);
            }
        }
        fromContributions(&parts);
        for (size_t p = 0; p < parts.size(); ++p) {
            s->push_back(parts[p]);
            if ( names.empty() ) {
                continue;
            }
            // values of the strongest sample of that element at this depth
            const int i = from[p];
            const double z = 0.5 * ( (double)parts[p].z + parts[p].zb );
            size_t best = 0;
            float most = -1.f;
            for (size_t j = 0; j < n[i]; ++j) {
                if ( (list[i][j].z <= z) && (list[i][j].zb >= z) && (list[i][j].c[3] > most) ) {
                    most = list[i][j].c[3];
                    best = j;
                }
            }
            extrasOf(i, best);
        }
    }, rows);
}

} // namespace SolvDeep
