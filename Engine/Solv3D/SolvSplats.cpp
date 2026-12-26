/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvSplats.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <thread>

#include "Engine/Solv3D/stb_image.h"

extern "C" size_t ZSTD_decompress(void* dst, size_t dstCapacity, const void* src, size_t compressedSize);
extern "C" unsigned ZSTD_isError(size_t code);

namespace Solv3D {

static const float kC0 = 0.28209479177387814f;

static void
threads(size_t n, const std::function<void(size_t, size_t)>& f)
{
    const size_t t = std::max(1u, std::thread::hardware_concurrency() );
    if ( (n < 20000) || (t < 2) ) {
        f(0, n);

        return;
    }
    std::vector<std::thread> pool;
    for (size_t i = 0; i < t; ++i) {
        pool.emplace_back(f, n * i / t, n * (i + 1) / t);
    }
    for (std::thread& p : pool) {
        p.join();
    }
}

static float sigmoid(float v) { return 1.f / ( 1.f + std::exp(-v) ); }

static std::string
lowerOf(const std::string& s)
{
    std::string r = s;
    std::transform( r.begin(), r.end(), r.begin(), [](unsigned char c) { return (char)std::tolower(c); } );

    return r;
}

static bool
endsWith(const std::string& s, const char* e)
{
    const std::string x(e);

    return (s.size() >= x.size()) && (s.compare(s.size() - x.size(), x.size(), x) == 0);
}

// file names are UTF-8 (also on Windows)
static std::filesystem::path
pathOf(const std::string& f)
{
    return std::filesystem::u8path(f);
}

size_t
Splats::bytes() const
{
    return (pos.size() + rot.size() + scale.size() + alpha.size() + color.size() + vel.size() + roll.size()) * sizeof(float) + variant.size() + sh.size() * sizeof(std::int16_t);
}

void
Splats::resize(size_t n, int deg)
{
    count = n;
    degree = deg;
    pos.assign(n * 3, 0.f);
    rot.assign(n * 4, 0.f);
    scale.assign(n * 3, 0.f);
    alpha.assign(n, 0.f);
    color.assign(n * 3, 0.f);
    sh.assign(n * terms() * 3, 0);
}

void
Splats::setSh(const std::vector<float>& v)
{
    float most = 1e-6f;
    for (float f : v) {
        if ( std::isfinite(f) ) {
            most = std::max( most, std::fabs(f) );
        }
    }
    most = std::min(most, 8.f);
    shScale = most / 32767.f;
    sh.resize( v.size() );
    const float k = 32767.f / most;
    threads(v.size(), [&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            const float f = std::isfinite(v[i]) ? v[i] * k : 0.f;
            sh[i] = (std::int16_t)std::lround( std::max( -32767.f, std::min(32767.f, f) ) );
        }
    });
}

void
Splats::finish()
{
    static std::atomic<std::uint64_t> next(1);
    const int T = terms() * 3;
    size_t o = 0;
    const bool particles = (vel.size() == count * 3) && (roll.size() == count) && (variant.size() == count) && count;
    if (!particles) { vel.clear(); roll.clear(); variant.clear(); }
    for (size_t i = 0; i < count; ++i) {
        bool ok = std::isfinite(alpha[i]) && (alpha[i] > 0.001f);
        for (int k = 0; k < 3; ++k) { ok = ok && std::isfinite(pos[i * 3 + k]) && std::isfinite(scale[i * 3 + k]) && std::isfinite(color[i * 3 + k]); }
        double q = 0.;
        for (int k = 0; k < 4; ++k) { q += (double)rot[i * 4 + k] * rot[i * 4 + k]; }
        if ( !ok || !(q > 1e-12) || !std::isfinite(q) ) {
            continue;
        }
        const float iq = (float)( 1. / std::sqrt(q) );
        for (int k = 0; k < 4; ++k) { rot[o * 4 + k] = rot[i * 4 + k] * iq; }
        alpha[o] = std::min(1.f, alpha[i]);
        if (o != i) {
            for (int k = 0; k < 3; ++k) { pos[o * 3 + k] = pos[i * 3 + k]; scale[o * 3 + k] = scale[i * 3 + k]; color[o * 3 + k] = color[i * 3 + k]; }
            for (int k = 0; k < T; ++k) { sh[o * T + k] = sh[i * T + k]; }
            if (particles) {
                for (int k = 0; k < 3; ++k) { vel[o * 3 + k] = vel[i * 3 + k]; }
                roll[o] = roll[i];
                variant[o] = variant[i];
            }
        }
        ++o;
    }
    if (o != count) {
        count = o;
        pos.resize(o * 3); rot.resize(o * 4); scale.resize(o * 3); alpha.resize(o); color.resize(o * 3); sh.resize(o * T);
        if (particles) { vel.resize(o * 3); roll.resize(o); variant.resize(o); }
    }
    // bounds: the middle half and a few times its size around it. Skies far away do not count
    lo = hi = Vec3();
    if (count) {
        double L[3], H[3];
        std::vector<float> v;
        const size_t step = std::max( (size_t)1, count / 200000 );
        for (int k = 0; k < 3; ++k) {
            v.clear();
            for (size_t i = 0; i < count; i += step) { v.push_back(pos[i * 3 + k]); }
            std::sort( v.begin(), v.end() );
            const double q1 = v[v.size() / 4], q3 = v[v.size() - 1 - v.size() / 4], reach = 3. * (q3 - q1);
            const size_t c = v.size() / 200;
            L[k] = std::max(q1 - reach, (double)v[c]);
            H[k] = std::min(q3 + reach, (double)v[v.size() - 1 - c]);
        }
        lo = Vec3(L[0], L[1], L[2]);
        hi = Vec3(H[0], H[1], H[2]);
    }
    id = next++;
}

// ---------------------------------------------------------------- .ply

namespace {
struct PlyProp { std::string name; int type; bool list; int countType; size_t offset; };
struct PlyElement { std::string name; size_t count; std::vector<PlyProp> props; size_t stride; bool lists; size_t data; };
enum PlyType { tChar, tUchar, tShort, tUshort, tInt, tUint, tFloat, tDouble, tBad };

int
plyType(const std::string& s)
{
    static const char* n[16] = { "char", "int8", "uchar", "uint8", "short", "int16", "ushort", "uint16", "int", "int32", "uint", "uint32", "float", "float32", "double", "float64" };
    for (int i = 0; i < 16; ++i) { if (s == n[i]) { return i / 2; } }

    return tBad;
}

size_t plySize(int t) { static const size_t s[9] = { 1, 1, 2, 2, 4, 4, 4, 8, 0 }; return s[t]; }

struct Ply
{
    std::vector<PlyElement> el;
    bool ascii = false, big = false, filtered = false;
    const unsigned char* d = nullptr;
    size_t n = 0;
    std::vector<double> text;       // ascii: every number of the elements without lists, after each other

    double get(const unsigned char* p, int t) const
    {
        unsigned char b[8];
        const size_t s = plySize(t);
        if (big) { for (size_t i = 0; i < s; ++i) { b[i] = p[s - 1 - i]; } } else { std::memcpy(b, p, s); }
        switch (t) {
        case tChar: return (signed char)b[0];
        case tUchar: return b[0];
        case tShort: { std::int16_t v; std::memcpy(&v, b, 2); return v; }
        case tUshort: { std::uint16_t v; std::memcpy(&v, b, 2); return v; }
        case tInt: { std::int32_t v; std::memcpy(&v, b, 4); return v; }
        case tUint: { std::uint32_t v; std::memcpy(&v, b, 4); return v; }
        case tFloat: { float v; std::memcpy(&v, b, 4); return v; }
        default: { double v; std::memcpy(&v, b, 8); return v; }
        }
    }
    const PlyElement* find(const char* name) const { for (const PlyElement& e : el) { if (e.name == name) { return &e; } } return nullptr; }
    static int prop(const PlyElement& e, const std::string& name) { for (size_t i = 0; i < e.props.size(); ++i) { if (e.props[i].name == name) { return (int)i; } } return -1; }
    // value of an element without lists
    double value(const PlyElement& e, size_t i, int p) const
    {
        return ascii ? text[e.data + i * e.props.size() + p] : get(d + e.data + i * e.stride + e.props[p].offset, e.props[p].type);
    }
};

// header, and where the data of the elements is. Lists: only as the last element that is needed ("face")
bool
openPly(const unsigned char* d, size_t n, Ply* p, std::string* error, bool headerOnly)
{
    p->d = d;
    p->n = n;
    const std::string head( (const char*)d, std::min(n, (size_t)65536) );
    size_t end = head.find("end_header");
    if ( (head.compare(0, 3, "ply") != 0) || (end == std::string::npos) ) {
        *error = "not a .ply file";

        return false;
    }
    std::istringstream in( head.substr(0, end) );
    std::string line;
    while ( std::getline(in, line) ) {
        std::istringstream l(line);
        std::string w;
        l >> w;
        if (w == "format") {
            l >> w;
            p->ascii = w == "ascii";
            p->big = w == "binary_big_endian";
        } else if (w == "comment") {
            // trained with a filter for small splats (written by several training programs)
            if (line.find("SplatRenderMode:") != std::string::npos) {
                p->filtered = line.find("mip") != std::string::npos;
            } else if (line.find("anti_aliasing=") != std::string::npos) {
                p->filtered = line.find("anti_aliasing=1") != std::string::npos;
            }
        } else if (w == "element") {
            PlyElement e;
            e.stride = 0;
            e.lists = false;
            e.data = 0;
            e.count = 0;
            l >> e.name >> e.count;
            p->el.push_back(e);
        } else if ( (w == "property") && !p->el.empty() ) {
            PlyElement& e = p->el.back();
            PlyProp q;
            std::string t;
            l >> t;
            q.list = t == "list";
            q.countType = tUchar;
            if (q.list) {
                std::string c;
                l >> c >> t;
                q.countType = plyType(c);
                e.lists = true;
            }
            q.type = plyType(t);
            l >> q.name;
            q.offset = e.stride;
            if ( (q.type == tBad) || (q.countType == tBad) ) {
                *error = "unknown type in the .ply header";

                return false;
            }
            e.stride += q.list ? 0 : plySize(q.type);
            e.props.push_back(q);
        }
    }
    if (headerOnly) {
        return true;
    }
    end = head.find('\n', end);
    if (end == std::string::npos) {
        *error = "the .ply header has no end";

        return false;
    }
    size_t at = end + 1;
    if (p->ascii) {
        const char* c = (const char*)d + at;
        const char* e = (const char*)d + n;
        std::string body(c, e);
        const char* q = body.c_str();
        for (PlyElement& x : p->el) {
            x.data = p->text.size();
            for (size_t i = 0; i < x.count; ++i) {
                for (const PlyProp& pr : x.props) {
                    char* stop = nullptr;
                    double v = std::strtod(q, &stop);
                    if (stop == q) {
                        *error = "the .ply file ends too early";

                        return false;
                    }
                    q = stop;
                    p->text.push_back(v);
                    for (int k = pr.list ? (int)v : 0; k > 0; --k) {
                        v = std::strtod(q, &stop);
                        if (stop == q) { *error = "the .ply file ends too early"; return false; }
                        q = stop;
                        p->text.push_back(v);
                    }
                }
            }
        }

        return true;
    }
    for (PlyElement& x : p->el) {
        x.data = at;
        if (!x.lists) {
            if ( x.stride && (x.count > (n - at) / x.stride) ) {
                *error = "the .ply file ends too early";

                return false;
            }
            at += x.count * x.stride;
            continue;
        }
        for (size_t i = 0; i < x.count; ++i) {
            for (const PlyProp& pr : x.props) {
                if (!pr.list) { at += plySize(pr.type); continue; }
                if ( at + plySize(pr.countType) > n ) { *error = "the .ply file ends too early"; return false; }
                const double k = p->get(d + at, pr.countType);
                at += plySize(pr.countType) + (size_t)std::max(0., k) * plySize(pr.type);
            }
            if (at > n) { *error = "the .ply file ends too early"; return false; }
        }
    }

    return true;
}

bool
plyHasSplats(const Ply& p)
{
    const PlyElement* v = p.find("vertex");

    return v && ( (Ply::prop(*v, "packed_position") >= 0) || ( (Ply::prop(*v, "scale_0") >= 0) && (Ply::prop(*v, "rot_0") >= 0) ) );
}

float unorm(std::uint32_t v, int bits) { const std::uint32_t m = (1u << bits) - 1u; return (float)(v & m) / (float)m; }

int
degreeOf(int restPerChannel)
{
    return restPerChannel >= 15 ? 3 : (restPerChannel >= 8 ? 2 : (restPerChannel >= 3 ? 1 : 0));
}

std::shared_ptr<Splats>
splatsFromPly(const Ply& p, std::string* error)
{
    const PlyElement& v = *p.find("vertex");
    std::shared_ptr<Splats> s = std::make_shared<Splats>();
    s->yDown = true;
    s->antialiased = p.filtered;
    const size_t n = v.count;
    if (Ply::prop(v, "packed_position") >= 0) {
        // compressed: 256 splats share a box for positions, sizes and colours
        const PlyElement* ch = p.find("chunk");
        const PlyElement* se = p.find("sh");
        const char* cn[18] = { "min_x", "min_y", "min_z", "max_x", "max_y", "max_z", "min_scale_x", "min_scale_y", "min_scale_z", "max_scale_x", "max_scale_y", "max_scale_z",
                               "min_r", "min_g", "min_b", "max_r", "max_g", "max_b" };
        if ( !ch || (ch->count < (n + 255) / 256) || p.ascii ) {
            *error = "compressed .ply: the chunks are missing";

            return nullptr;
        }
        int ci[18];
        for (int i = 0; i < 18; ++i) { ci[i] = Ply::prop(*ch, cn[i]); }
        const int pp = Ply::prop(v, "packed_position"), pr = Ply::prop(v, "packed_rotation"), ps = Ply::prop(v, "packed_scale"), pc = Ply::prop(v, "packed_color");
        if ( (pr < 0) || (ps < 0) || (pc < 0) || (ci[11] < 0) ) {
            *error = "compressed .ply: values are missing";

            return nullptr;
        }
        int rest = 0;
        if ( se && (se->count >= n) ) { while (Ply::prop( *se, "f_rest_" + std::to_string(rest) ) >= 0) { ++rest; } }
        s->resize( n, degreeOf(rest / 3) );
        const int terms = s->terms(), per = rest / 3;
        std::vector<int> ri;
        for (int c = 0; c < 3; ++c) { for (int k = 0; k < terms; ++k) { ri.push_back( Ply::prop( *se, "f_rest_" + std::to_string(c * per + k) ) ); } }
        std::vector<float> shv(n * terms * 3);
        threads(n, [&](size_t a, size_t b) {
            for (size_t i = a; i < b; ++i) {
                float c[18];
                for (int k = 0; k < 18; ++k) { c[k] = ci[k] >= 0 ? (float)p.value(*ch, i / 256, ci[k]) : (k >= 15 ? 1.f : 0.f); }
                const std::uint32_t P = (std::uint32_t)p.value(v, i, pp), R = (std::uint32_t)p.value(v, i, pr), S = (std::uint32_t)p.value(v, i, ps), C = (std::uint32_t)p.value(v, i, pc);
                const float t[3] = { unorm(P >> 21, 11), unorm(P >> 11, 10), unorm(P, 11) }, z[3] = { unorm(S >> 21, 11), unorm(S >> 11, 10), unorm(S, 11) };
                const float col[3] = { unorm(C >> 24, 8), unorm(C >> 16, 8), unorm(C >> 8, 8) };
                for (int k = 0; k < 3; ++k) {
                    s->pos[i * 3 + k] = c[k] + (c[3 + k] - c[k]) * t[k];
                    s->scale[i * 3 + k] = std::exp(c[6 + k] + (c[9 + k] - c[6 + k]) * z[k]);
                    // colours are stored as 0.5 + first term already
                    s->color[i * 3 + k] = c[12 + k] + (c[15 + k] - c[12 + k]) * col[k];
                }
                s->alpha[i] = unorm(C, 8);
                const int big = (int)(R >> 30);
                float q[3], w = 1.f;
                for (int k = 0; k < 3; ++k) { q[k] = (unorm(R >> (20 - 10 * k), 10) - 0.5f) * 1.41421356f; w -= q[k] * q[k]; }
                for (int k = 0, m = 0; k < 4; ++k) { s->rot[i * 4 + k] = k == big ? std::sqrt( std::max(0.f, w) ) : q[m++]; }
                for (int k = 0; k < terms; ++k) {
                    for (int e = 0; e < 3; ++e) {
                        const float u = (float)p.value(*se, i, ri[e * terms + k]);
                        const float x = u <= 0.f ? 0.f : (u >= 255.f ? 1.f : (u + 0.5f) / 256.f);
                        shv[( i * terms + k ) * 3 + e] = (x - 0.5f) * 8.f;
                    }
                }
            }
        });
        s->setSh(shv);

        return s;
    }
    const char* names[14] = { "x", "y", "z", "rot_0", "rot_1", "rot_2", "rot_3", "scale_0", "scale_1", "scale_2", "opacity", "f_dc_0", "f_dc_1", "f_dc_2" };
    int idx[14];
    for (int i = 0; i < 14; ++i) {
        idx[i] = Ply::prop(v, names[i]);
    }
    for (int i = 0; i < 8; ++i) { if (idx[i] < 0) { *error = std::string("the .ply has no value '") + names[i] + "'"; return nullptr; } }
    const int rgb[3] = { Ply::prop(v, "red"), Ply::prop(v, "green"), Ply::prop(v, "blue") };
    int rest = 0;
    while (Ply::prop( v, "f_rest_" + std::to_string(rest) ) >= 0) { ++rest; }
    s->resize( n, degreeOf(rest / 3) );
    const int terms = s->terms(), per = rest / 3;
    std::vector<int> ri;
    for (int c = 0; c < 3; ++c) { for (int k = 0; k < terms; ++k) { ri.push_back( Ply::prop( v, "f_rest_" + std::to_string(c * per + k) ) ); } }
    std::vector<float> shv(n * terms * 3);
    threads(n, [&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            for (int k = 0; k < 3; ++k) {
                s->pos[i * 3 + k] = (float)p.value(v, i, idx[k]);
                // flat splats have two sizes
                s->scale[i * 3 + k] = idx[7 + k] >= 0 ? std::exp( (float)p.value(v, i, idx[7 + k]) ) : 1e-6f;
                s->color[i * 3 + k] = idx[11 + k] >= 0 ? 0.5f + kC0 * (float)p.value(v, i, idx[11 + k]) : (rgb[k] >= 0 ? (float)p.value(v, i, rgb[k]) / 255.f : 0.5f);
            }
            for (int k = 0; k < 4; ++k) { s->rot[i * 4 + k] = (float)p.value(v, i, idx[3 + k]); }
            s->alpha[i] = idx[10] >= 0 ? sigmoid( (float)p.value(v, i, idx[10]) ) : 1.f;
            for (int k = 0; k < terms; ++k) { for (int e = 0; e < 3; ++e) { shv[( i * terms + k ) * 3 + e] = (float)p.value(v, i, ri[e * terms + k]); } }
        }
    });
    s->setSh(shv);

    return s;
}

// ---------------------------------------------------------------- .splat

std::shared_ptr<Splats>
splatsFromSplat(const unsigned char* d, size_t n, std::string* error)
{
    if ( (n < 32) || (n % 32) ) {
        *error = "not a .splat file (its size is not a multiple of 32 bytes)";

        return nullptr;
    }
    std::shared_ptr<Splats> s = std::make_shared<Splats>();
    s->yDown = true;
    s->resize(n / 32, 0);
    threads(s->count, [&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            const unsigned char* p = d + i * 32;
            std::memcpy(&s->pos[i * 3], p, 12);
            std::memcpy(&s->scale[i * 3], p + 12, 12);
            for (int k = 0; k < 3; ++k) { s->color[i * 3 + k] = p[24 + k] / 255.f; }
            s->alpha[i] = p[27] / 255.f;
            for (int k = 0; k < 4; ++k) { s->rot[i * 4 + k] = (p[28 + k] - 128) / 128.f; }
        }
    });

    return s;
}

// ---------------------------------------------------------------- .spz

std::uint32_t u32(const unsigned char* p) { return (std::uint32_t)p[0] | ( (std::uint32_t)p[1] << 8 ) | ( (std::uint32_t)p[2] << 16 ) | ( (std::uint32_t)p[3] << 24 ); }
std::uint64_t u64(const unsigned char* p) { return (std::uint64_t)u32(p) | ( (std::uint64_t)u32(p + 4) << 32 ); }

float
half(const unsigned char* p)
{
    const unsigned h = p[0] | (p[1] << 8);
    const int e = (h >> 10) & 31, m = h & 1023;
    const float v = e == 0 ? std::ldexp( (float)m, -24 ) : (e == 31 ? NAN : std::ldexp( (float)(m + 1024), e - 25 ));

    return (h & 0x8000) ? -v : v;
}

std::shared_ptr<Splats>
splatsFromSpz(const unsigned char* d, size_t n, std::string* error)
{
    std::vector<unsigned char> raw;
    const unsigned char* part[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };    // positions, alphas, colours, sizes, rotations, sh
    std::uint32_t version = 0, count = 0;
    int degree = 0, frac = 12, flags = 0;
    size_t need[6];
    const auto sizes = [&]() {
        const size_t c = count;
        const int t = degree >= 4 ? 24 : Splats::termsOf(degree);
        need[0] = c * (version == 1 ? 6 : 9);
        need[1] = c;
        need[2] = c * 3;
        need[3] = c * 3;
        need[4] = c * (version >= 3 ? 4 : 3);
        need[5] = c * t * 3;
    };
    if ( (n >= 32) && (std::memcmp(d, "NGSP", 4) == 0) ) {
        version = u32(d + 4);
        count = u32(d + 8);
        degree = d[12];
        frac = d[13];
        flags = d[14];
        const size_t streams = d[15], toc = u32(d + 16);
        if ( (version != 4) || (degree > 4) || (toc + streams * 16 > n) || (streams > 6) || (count / 1024 > n) ) {
            *error = "this .spz version is not known";

            return nullptr;
        }
        sizes();
        size_t total = 0, at = toc + streams * 16;
        for (int i = 0; i < 6; ++i) { total += need[i]; }
        raw.resize(total);
        std::vector<size_t> from(6, 0), len(6, 0), to(6, 0);
        size_t used = 0;
        int k = 0;
        for (int i = 0; i < 6; ++i) {
            if (need[i] == 0) { continue; }
            if ( (size_t)k >= streams ) { *error = "the .spz file is not complete"; return nullptr; }
            const std::uint64_t c = u64(d + toc + k * 16), u = u64(d + toc + k * 16 + 8);
            if ( (u != need[i]) || (c > n - at) ) { *error = "the .spz file is damaged"; return nullptr; }
            from[i] = at; len[i] = (size_t)c; to[i] = used;
            part[i] = raw.data() + used;
            at += (size_t)c;
            used += need[i];
            ++k;
        }
        std::atomic<bool> bad(false);
        std::vector<std::thread> pool;
        for (int i = 0; i < 6; ++i) {
            if (need[i]) {
                pool.emplace_back([&, i]() {
                    const size_t r = ZSTD_decompress(raw.data() + to[i], need[i], d + from[i], len[i]);
                    if ( ZSTD_isError(r) || (r != need[i]) ) { bad = true; }
                });
            }
        }
        for (std::thread& t : pool) { t.join(); }
        if (bad) { *error = "the .spz file is damaged"; return nullptr; }
    } else if ( (n > 18) && (d[0] == 0x1f) && (d[1] == 0x8b) ) {
        // gzip header
        size_t at = 10;
        const int f = d[3];
        if (f & 4) { at += 2 + d[at] + (d[at + 1] << 8); }
        for (int k = 0; k < ( (f & 8) ? 1 : 0 ) + ( (f & 16) ? 1 : 0 ); ++k) { while ( (at < n) && d[at] ) { ++at; } ++at; }
        if (f & 2) { at += 2; }
        const std::uint32_t size = u32(d + n - 4);
        if ( (at + 8 >= n) || (size < 16) || (size > 0x7fffffffu) || (n > 0x7fffffffu) ) { *error = "the .spz file is damaged"; return nullptr; }
        raw.resize(size);
        const int got = stbi_zlib_decode_noheader_buffer( (char*)raw.data(), (int)size, (const char*)d + at, (int)(n - at - 8) );
        if ( (got != (int)size) || (std::memcmp(raw.data(), "NGSP", 4) != 0) ) { *error = "the .spz file is damaged"; return nullptr; }
        version = u32(raw.data() + 4);
        count = u32(raw.data() + 8);
        degree = raw[12];
        frac = raw[13];
        flags = raw[14];
        if ( (version < 1) || (version > 3) || (degree > 4) ) { *error = "this .spz version is not known"; return nullptr; }
        sizes();
        size_t p = 16;
        for (int i = 0; i < 6; ++i) { part[i] = raw.data() + p; p += need[i]; }
        if (p > size) { *error = "the .spz file is not complete"; return nullptr; }
    } else {
        *error = "not a .spz file";

        return nullptr;
    }
    std::shared_ptr<Splats> s = std::make_shared<Splats>();
    s->yDown = false;
    s->antialiased = (flags & 1) != 0;
    s->resize( count, std::min(3, degree) );
    const int inTerms = degree >= 4 ? 24 : Splats::termsOf(degree), terms = s->terms();
    s->shScale = 1.f / 128.f;
    const float k = 1.f / (float)(1 << std::min(30, frac));
    threads(count, [&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            for (int c = 0; c < 3; ++c) {
                if (version == 1) {
                    s->pos[i * 3 + c] = half(part[0] + i * 6 + c * 2);
                } else {
                    const unsigned char* q = part[0] + i * 9 + c * 3;
                    std::int32_t v = q[0] | (q[1] << 8) | (q[2] << 16);
                    if (v & 0x800000) { v -= 0x1000000; }
                    s->pos[i * 3 + c] = v * k;
                }
                s->scale[i * 3 + c] = std::exp(part[3][i * 3 + c] / 16.f - 10.f);
                s->color[i * 3 + c] = 0.5f + kC0 * (part[2][i * 3 + c] / 255.f - 0.5f) / 0.15f;
            }
            s->alpha[i] = part[1][i] / 255.f;
            float q[4];     // xyzw
            if (version >= 3) {
                std::uint32_t c = u32(part[4] + i * 4);
                const int big = (int)(c >> 30);
                float sum = 0.f;
                for (int e = 3; e >= 0; --e) {
                    if (e == big) { continue; }
                    q[e] = 0.70710678f * (float)(c & 511u) / 511.f;
                    if (c & 512u) { q[e] = -q[e]; }
                    sum += q[e] * q[e];
                    c >>= 10;
                }
                q[big] = std::sqrt( std::max(0.f, 1.f - sum) );
            } else {
                const unsigned char* c = part[4] + i * 3;
                for (int e = 0; e < 3; ++e) { q[e] = c[e] / 127.5f - 1.f; }
                q[3] = std::sqrt( std::max(0.f, 1.f - q[0] * q[0] - q[1] * q[1] - q[2] * q[2]) );
            }
            s->rot[i * 4] = q[3]; s->rot[i * 4 + 1] = q[0]; s->rot[i * 4 + 2] = q[1]; s->rot[i * 4 + 3] = q[2];
            const unsigned char* h = part[5] + i * inTerms * 3;
            for (int e = 0; e < terms * 3; ++e) { s->sh[i * terms * 3 + e] = (std::int16_t)(h[e] - 128); }
        }
    });

    return s;
}

bool
loadFile(const std::string& f, std::vector<unsigned char>* d, std::string* error, size_t most = ~(size_t)0)
{
    std::ifstream in(pathOf(f), std::ios::binary | std::ios::ate);
    if (!in) {
        *error = "cannot open " + f;

        return false;
    }
    const std::streamoff n = in.tellg();
    d->resize( (size_t)std::min( (std::uint64_t)std::max( (std::streamoff)0, n ), (std::uint64_t)most ) );
    in.seekg(0);
    if ( !d->empty() ) {
        in.read( (char*)d->data(), (std::streamsize)d->size() );
    }
    if (!in) {
        *error = "cannot read " + f;

        return false;
    }

    return true;
}
} // namespace

bool
isSplatName(const std::string& f)
{
    const std::string l = lowerOf(f);

    return endsWith(l, ".ply") || endsWith(l, ".splat") || endsWith(l, ".spz") || endsWith(l, ".gltf") || endsWith(l, ".glb");
}

bool
isGltfName(const std::string& f)
{
    const std::string l = lowerOf(f);

    return endsWith(l, ".gltf") || endsWith(l, ".glb");
}

bool
canWriteSplats(const std::string& f)
{
    return isSplatName(f) && !isGltfName(f);
}

bool
isSplatFile(const std::string& f)
{
    const std::string l = lowerOf(f);
    if ( endsWith(l, ".splat") || endsWith(l, ".spz") ) {
        return true;
    }
    if ( !endsWith(l, ".ply") ) {
        return false;
    }
    std::vector<unsigned char> d;
    std::string e;
    Ply p;

    return loadFile(f, &d, &e, 65536) && openPly(d.data(), d.size(), &p, &e, true) && plyHasSplats(p);
}

std::shared_ptr<Splats>
readSplatData(const unsigned char* d, size_t n, const std::string& name, std::string* error)
{
    const std::string l = lowerOf(name);
    std::shared_ptr<Splats> s;
    if ( endsWith(l, ".spz") ) {
        s = splatsFromSpz(d, n, error);
    } else if ( endsWith(l, ".splat") ) {
        s = splatsFromSplat(d, n, error);
    } else {
        Ply p;
        if ( !openPly(d, n, &p, error, false) ) {
            return nullptr;
        }
        if ( !plyHasSplats(p) ) {
            *error = "there are no splats in this .ply";

            return nullptr;
        }
        s = splatsFromPly(p, error);
    }
    if (s) {
        s->finish();
        if (s->count == 0) {
            *error = "the file has no splats that can be seen";

            return nullptr;
        }
    }

    return s;
}

std::shared_ptr<Splats>
readSplats(const std::string& f, std::string* error)
{
    std::vector<unsigned char> d;
    if ( !loadFile(f, &d, error) ) {
        return nullptr;
    }
    try {
        return readSplatData(d.data(), d.size(), f, error);
    } catch (const std::bad_alloc&) {
        *error = "not enough memory for " + f;

        return nullptr;
    }
}

std::shared_ptr<Mesh>
readPlyMesh(const std::string& f, std::string* error)
{
    std::vector<unsigned char> d;
    Ply p;
    if ( !loadFile(f, &d, error) || !openPly(d.data(), d.size(), &p, error, false) ) {
        return nullptr;
    }
    const PlyElement* v = p.find("vertex");
    const PlyElement* fc = p.find("face");
    if ( !v || v->lists ) {
        *error = "the .ply has no points";

        return nullptr;
    }
    const int x = Ply::prop(*v, "x"), y = Ply::prop(*v, "y"), z = Ply::prop(*v, "z"), r = Ply::prop(*v, "red"), g = Ply::prop(*v, "green"), b = Ply::prop(*v, "blue");
    if ( (x < 0) || (y < 0) || (z < 0) ) {
        *error = "the .ply has no points";

        return nullptr;
    }
    std::shared_ptr<Mesh> m = std::make_shared<Mesh>();
    m->points.reserve(v->count);
    const bool col = (r >= 0) && (g >= 0) && (b >= 0) && !(fc && fc->count);
    const double k = col && (v->props[r].type < tFloat) ? 1. / 255. : 1.;
    for (size_t i = 0; i < v->count; ++i) {
        m->points.push_back( Vec3( p.value(*v, i, x), p.value(*v, i, y), p.value(*v, i, z) ) );
        if (col) { m->pointColors.push_back( Vec3( p.value(*v, i, r) * k, p.value(*v, i, g) * k, p.value(*v, i, b) * k ) ); }
    }
    if (fc && fc->count) {
        size_t at = fc->data;
        for (size_t i = 0; i < fc->count; ++i) {
            for (const PlyProp& pr : fc->props) {
                const bool ix = pr.list && (pr.name.find("vertex_ind") == 0);
                int c = 1;
                if (pr.list) {
                    c = (int)( p.ascii ? p.text[at] : p.get(d.data() + at, pr.countType) );
                    at += p.ascii ? 1 : plySize(pr.countType);
                }
                bool ok = c >= 3;
                const size_t keep = m->faceVertexIndices.size();
                for (int e = 0; e < c; ++e) {
                    if (ix) {
                        const double q = p.ascii ? p.text[at] : p.get(d.data() + at, pr.type);
                        ok = ok && (q >= 0) && ( q < (double)v->count );
                        m->faceVertexIndices.push_back( (int)q );
                    }
                    at += p.ascii ? 1 : plySize(pr.type);
                }
                if (ix) {
                    if (ok) { m->faceVertexCounts.push_back(c); } else { m->faceVertexIndices.resize(keep); }
                }
            }
        }
    }

    return m;
}

std::shared_ptr<Mesh>
makeSplatMesh(const SplatsPtr& s)
{
    std::shared_ptr<Mesh> m = std::make_shared<Mesh>();
    m->splats = s;
    for (int i = 0; i < 8; ++i) {
        m->points.push_back( Vec3( (i & 1) ? s->hi.x : s->lo.x, (i & 2) ? s->hi.y : s->lo.y, (i & 4) ? s->hi.z : s->lo.z ) );
    }

    return m;
}

std::string
sequencePattern(const std::string& f)
{
    const size_t slash = f.find_last_of("/\\");
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    const auto escaped = [](const std::string& s) { std::string r; for (char c : s) { r += c; if (c == '%') { r += c; } } return r; };
    // %04d is there already
    const size_t pc = f.find('%', start);
    if ( (pc != std::string::npos) && (f.find('d', pc) != std::string::npos) && (f.find_first_not_of("0123456789", pc + 1) == f.find('d', pc)) ) {
        return escaped( f.substr(0, pc) ) + f.substr( pc, f.find('d', pc) - pc + 1 ) + escaped( f.substr(f.find('d', pc) + 1) );
    }
    size_t e = f.find_last_of('#');
    char ch = '#';
    if ( (e == std::string::npos) || (e < start) ) {
        const size_t dot = f.find_last_of('.');
        e = f.find_last_of("0123456789", (dot == std::string::npos) || (dot < start + 1) ? std::string::npos : dot - 1);
        ch = '0';
        if ( (e == std::string::npos) || (e < start) ) {
            return std::string();
        }
    }
    size_t b = e;
    while ( (b > start) && ( ch == '#' ? f[b - 1] == '#' : (std::isdigit( (unsigned char)f[b - 1] ) != 0) ) ) { --b; }

    return escaped( f.substr(0, b) ) + "%0" + std::to_string(e - b + 1) + "d" + escaped( f.substr(e + 1) );
}

std::string
sequenceFile(const std::string& pattern, int frame)
{
    std::vector<char> b(pattern.size() + 32);
    std::snprintf(b.data(), b.size(), pattern.c_str(), frame);

    return std::string( b.data() );
}
} // namespace Solv3D
