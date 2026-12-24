/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/Solv3D/Deep/SolvDeepExr.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

#include <zlib.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace SolvDeep {

namespace {

typedef unsigned char Byte;
typedef std::vector<Byte> Bytes;

FILE*
openFile(const std::string& name, bool write)
{
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, NULL, 0);
    std::vector<wchar_t> w(std::max(1, n), 0);
    MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, w.data(), n);

    return _wfopen(w.data(), write ? L"wb" : L"rb");
#else

    return std::fopen(name.c_str(), write ? "wb" : "rb");
#endif
}

bool
seek(FILE* f, std::uint64_t at)
{
#ifdef _WIN32

    return _fseeki64(f, (long long)at, SEEK_SET) == 0;
#else

    return fseeko(f, (off_t)at, SEEK_SET) == 0;
#endif
}

std::uint64_t
fileSize(FILE* f)
{
#ifdef _WIN32
    _fseeki64(f, 0, SEEK_END);
    const long long n = _ftelli64(f);
#else
    fseeko(f, 0, SEEK_END);
    const long long n = (long long)ftello(f);
#endif
    seek(f, 0);

    return n < 0 ? 0 : (std::uint64_t)n;
}

struct File
{
    FILE* f;
    File(const std::string& n, bool w) : f( openFile(n, w) ) {}
    ~File() { if (f) { std::fclose(f); } }
    bool close() { const bool ok = f && (std::fclose(f) == 0); f = nullptr; return ok; }
};

std::uint32_t u32(const Byte* p) { return p[0] | (std::uint32_t)p[1] << 8 | (std::uint32_t)p[2] << 16 | (std::uint32_t)p[3] << 24; }
std::int32_t i32(const Byte* p) { return (std::int32_t)u32(p); }
std::uint64_t u64(const Byte* p) { return u32(p) | (std::uint64_t)u32(p + 4) << 32; }
float f32(const Byte* p) { const std::uint32_t v = u32(p); float f; std::memcpy(&f, &v, 4); return f; }
void put32(Bytes* b, std::uint32_t v) { for (int i = 0; i < 4; ++i) { b->push_back( (Byte)(v >> 8 * i) ); } }
void put64(Bytes* b, std::uint64_t v) { put32(b, (std::uint32_t)v); put32( b, (std::uint32_t)(v >> 32) ); }
void putF(Bytes* b, float f) { std::uint32_t v; std::memcpy(&v, &f, 4); put32(b, v); }

float
fromHalf(unsigned h)
{
    const std::uint32_t sign = (h & 0x8000u) << 16, e = (h >> 10) & 31, m = h & 1023;
    std::uint32_t v;
    if (e == 0) {
        const float f = (float)m * 5.9604644775390625e-8f;  // 2^-24
        std::memcpy(&v, &f, 4);
        v |= sign;
    } else if (e == 31) {
        v = sign | 0x7f800000u | m << 13;
    } else {
        v = sign | (e + 112) << 23 | m << 13;
    }
    float f;
    std::memcpy(&f, &v, 4);

    return f;
}

unsigned
toHalf(float f)
{
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    const unsigned sign = (v >> 16) & 0x8000u;
    const std::uint32_t a = v & 0x7fffffffu;
    if (a > 0x7f800000u) {
        return sign | 0x7e00u;
    }
    if (a >= 0x477ff000u) {
        return sign | 0x7c00u;      // rounds over 65504
    }
    if (a < 0x38800000u) {          // below the smallest normal half
        float x;
        std::memcpy(&x, &a, 4);

        return sign | (unsigned)std::lrint(x * 16777216.f);
    }
    std::uint32_t h = (a - 0x38000000u) >> 13;
    const std::uint32_t rest = a & 0x1fffu;
    if ( (rest > 0x1000u) || ( (rest == 0x1000u) && (h & 1) ) ) {
        ++h;
    }

    return sign | h;
}

struct Channel
{
    std::string name;
    int type;               // 0 uint, 1 half, 2 float
    int size() const { return type == 1 ? 2 : 4; }
};

struct Part
{
    std::string name, type;
    std::vector<Channel> channels;
    int comp = 0;
    int dx1 = 0, dy1 = 0, dx2 = -1, dy2 = -1;   // data window, inclusive, y down
    int wx1 = 0, wy1 = 0, wx2 = -1, wy2 = -1;   // display window
    float aspect = 1;
    int tw = 0, th = 0, levels = 0;
    int chunks = -1;
    std::vector<std::uint64_t> offsets;

    bool deep() const { return type == "deepscanline" || type == "deeptile"; }
    bool tiled() const { return type == "deeptile"; }
};

struct Reader
{
    std::string error;
    std::vector<Part> parts;
    bool multi = false;
    std::uint64_t size = 0;

    bool fail(const std::string& e) { error = e; return false; }

    bool head(FILE* f)
    {
        size = fileSize(f);
        Byte b[8];
        if ( (std::fread(b, 1, 8, f) != 8) || (u32(b) != 20000630u) ) {
            return fail("not an EXR file");
        }
        const std::uint32_t version = u32(b + 4);
        if ( (version & 255) != 2 ) {
            return fail("unknown EXR version");
        }
        multi = (version & 0x1000) != 0;
        const bool nonImage = (version & 0x800) != 0;
        for (;;) {
            Part p;
            bool any = false;
            if ( !header(f, &p, &any) ) {
                return false;
            }
            if (!any) {
                break;
            }
            parts.push_back(p);
            if (!multi) {
                break;
            }
            if (parts.size() > 4096) {
                return fail("damaged file (parts)");
            }
        }
        if ( parts.empty() ) {
            return fail("damaged file (no header)");
        }
        for (Part& p : parts) {
            if ( p.type.empty() ) {
                p.type = nonImage ? "deepscanline" : (p.tw > 0 ? "tiledimage" : "scanlineimage");
            }
            const long long w = (long long)p.dx2 - p.dx1 + 1, h = (long long)p.dy2 - p.dy1 + 1;
            if ( (w <= 0) || (h <= 0) || (w > 200000) || (h > 200000) ) {
                return fail("damaged file (size)");
            }
            if ( p.tiled() && (p.tw <= 0) ) {
                return fail("damaged file (tiles)");
            }
            long long n = p.chunks;
            if (n < 0) {
                static const int lines[10] = { 1, 1, 1, 16, 32, 16, 32, 32, 32, 256 };
                const int per = (p.comp >= 0 && p.comp < 10) ? lines[p.comp] : 1;
                n = p.tw > 0 ? ( (w + p.tw - 1) / p.tw ) * ( (h + p.th - 1) / p.th ) : (h + per - 1) / per;
            }
            if ( (n <= 0) || ( (std::uint64_t)n * 8 > size ) ) {
                return fail("damaged file (chunks)");
            }
            Bytes t( (size_t)n * 8 );
            if ( std::fread(t.data(), 1, t.size(), f) != t.size() ) {
                return fail("the file ends too early");
            }
            p.offsets.resize( (size_t)n );
            for (size_t i = 0; i < p.offsets.size(); ++i) {
                p.offsets[i] = u64(&t[i * 8]);
            }
        }

        return true;
    }

private:
    bool text(FILE* f, std::string* s)
    {
        s->clear();
        for (;;) {
            const int c = std::fgetc(f);
            if (c == EOF) {
                return fail("the file ends too early");
            }
            if (c == 0) {
                return true;
            }
            s->push_back( (char)c );
            if (s->size() > 255) {
                return fail("damaged file (names)");
            }
        }
    }

    bool header(FILE* f, Part* p, bool* any)
    {
        *any = false;
        for (;;) {
            std::string name, type;
            if ( !text(f, &name) ) {
                return false;
            }
            if ( name.empty() ) {
                return true;
            }
            Byte l[4];
            if ( !text(f, &type) ) {
                return false;
            }
            if (std::fread(l, 1, 4, f) != 4) {
                return fail("the file ends too early");
            }
            const std::uint32_t n = u32(l);
            if ( (n > size) || (n > 256u * 1024 * 1024) ) {
                return fail("damaged file (attributes)");
            }
            Bytes v(n + 1, 0);
            if ( n && (std::fread(v.data(), 1, n, f) != n) ) {
                return fail("the file ends too early");
            }
            *any = true;
            const Byte* d = v.data();
            if ( (name == "channels") && (type == "chlist") ) {
                size_t i = 0;
                while ( (i < n) && d[i] ) {
                    Channel c;
                    while ( (i < n) && d[i] ) {
                        c.name.push_back( (char)d[i++] );
                    }
                    ++i;
                    if (i + 16 > n) {
                        return fail("damaged file (channels)");
                    }
                    c.type = i32(d + i);
                    if ( (c.type < 0) || (c.type > 2) ) {
                        return fail("damaged file (channels)");
                    }
                    i += 16;
                    p->channels.push_back(c);
                }
            } else if ( (name == "compression") && (n >= 1) ) {
                p->comp = d[0];
            } else if ( (name == "dataWindow") && (n >= 16) ) {
                p->dx1 = i32(d); p->dy1 = i32(d + 4); p->dx2 = i32(d + 8); p->dy2 = i32(d + 12);
            } else if ( (name == "displayWindow") && (n >= 16) ) {
                p->wx1 = i32(d); p->wy1 = i32(d + 4); p->wx2 = i32(d + 8); p->wy2 = i32(d + 12);
            } else if ( (name == "pixelAspectRatio") && (n >= 4) ) {
                p->aspect = f32(d);
            } else if (name == "type") {
                p->type.assign( (const char*)d, n );
            } else if (name == "name") {
                p->name.assign( (const char*)d, n );
            } else if ( (name == "chunkCount") && (n >= 4) ) {
                p->chunks = i32(d);
            } else if ( (name == "tiles") && (n >= 9) ) {
                p->tw = i32(d);
                p->th = i32(d + 4);
                p->levels = d[8] & 15;
                if ( (p->tw <= 0) || (p->th <= 0) || (p->tw > 200000) || (p->th > 200000) ) {
                    return fail("damaged file (tiles)");
                }
            }
        }
    }
};

// bytes were split (even, odd) and stored as differences
void
unpredict(const Bytes& in, Byte* out)
{
    Bytes t(in);
    const size_t n = t.size();
    for (size_t i = 1; i < n; ++i) {
        t[i] = (Byte)(t[i - 1] + t[i] - 128);
    }
    const size_t half = (n + 1) / 2;
    for (size_t i = 0; i < n; ++i) {
        out[i] = (i & 1) ? t[half + i / 2] : t[i / 2];
    }
}

void
predict(const Byte* in, size_t n, Bytes* out)
{
    out->resize(n);
    const size_t half = (n + 1) / 2;
    for (size_t i = 0; i < n; ++i) {
        (*out)[ (i & 1) ? half + i / 2 : i / 2 ] = in[i];
    }
    for (size_t i = n; i-- > 1; ) {
        (*out)[i] = (Byte)( (*out)[i] - (*out)[i - 1] + 128 );
    }
}

bool
unpack(int comp, const Byte* in, size_t n, Byte* out, size_t want)
{
    if (want == 0) {
        return true;
    }
    if ( (n == want) || ( (comp == 0) && (n > want) ) ) {   // stored as it is when packing does not help
        std::memcpy(out, in, want);

        return true;
    }
    if ( (comp == 0) || (n == 0) ) {
        return false;
    }
    Bytes t(want);
    if (comp == 1) {
        size_t i = 0, o = 0;
        while (i < n) {
            const int c = (signed char)in[i++];
            if (c < 0) {
                const size_t k = (size_t)-c;
                if ( (i + k > n) || (o + k > want) ) {
                    return false;
                }
                std::memcpy(&t[o], in + i, k);
                i += k;
                o += k;
            } else {
                const size_t k = (size_t)c + 1;
                if ( (i >= n) || (o + k > want) ) {
                    return false;
                }
                std::memset(&t[o], in[i++], k);
                o += k;
            }
        }
        if (o != want) {
            return false;
        }
    } else {
        uLongf got = (uLongf)want;
        if ( (uncompress(t.data(), &got, in, (uLong)n) != Z_OK) || (got != want) ) {
            return false;
        }
    }
    unpredict(t, out);

    return true;
}

bool
endsWith(const std::string& s, const std::string& e)
{
    return (s.size() >= e.size()) && (s.compare(s.size() - e.size(), e.size(), e) == 0);
}

std::string
lowered(std::string s)
{
    for (char& c : s) {
        if ( (c >= 'A') && (c <= 'Z') ) {
            c = (char)(c + 32);
        }
    }

    return s;
}

// what the channels of a part are for
enum Role { eR = 0, eG, eB, eA, eAR, eAG, eAB, eZ, eZBack, eNone };

Role
roleOf(const std::string& channel, std::string* layer)
{
    const size_t dot = channel.rfind('.');
    *layer = dot == std::string::npos ? std::string() : channel.substr(0, dot);
    const std::string n = lowered( dot == std::string::npos ? channel : channel.substr(dot + 1) );
    static const struct { const char* n; Role r; } names[] = {
        { "r", eR }, { "red", eR }, { "g", eG }, { "green", eG }, { "b", eB }, { "blue", eB }, { "a", eA }, { "alpha", eA },
        { "ar", eAR }, { "ag", eAG }, { "ab", eAB }, { "ra", eAR }, { "ga", eAG }, { "ba", eAB },
        { "z", eZ }, { "depth", eZ }, { "zback", eZBack }
    };
    for (const auto& k : names) {
        if (n == k.n) {
            return k.r;
        }
    }

    return eNone;
}

struct Layer
{
    int part = 0;
    std::string name;       // as shown
    int ch[9] = { -1, -1, -1, -1, -1, -1, -1, -1, -1 };
};

// the picture layers of the file, and where their depth and alpha are
std::vector<Layer>
layersOf(const Reader& r, FileInfo* info)
{
    std::vector<Layer> out;
    int deepParts = 0;
    for (const Part& p : r.parts) {
        deepParts += p.deep();
    }
    for (size_t pi = 0; pi < r.parts.size(); ++pi) {
        const Part& p = r.parts[pi];
        if ( !p.deep() ) {
            continue;
        }
        std::vector<Layer> here;
        std::map<std::string, size_t> at;
        int z = -1, zb = -1, a = -1, common[3] = { -1, -1, -1 };
        for (size_t c = 0; c < p.channels.size(); ++c) {
            std::string layer;
            const Role role = roleOf(p.channels[c].name, &layer);
            const bool main = layer.empty();
            // a position layer has X, Y, Z: its Z is no depth
            const bool vec = !main && (role == eZ) && std::any_of( p.channels.begin(), p.channels.end(), [&layer](const Channel& q) {
                return lowered(q.name) == lowered(layer) + ".x";
            } );
            if ( (role == eZ) && !vec && ( (z < 0) || main ) ) { z = (int)c; }
            if ( (role == eZBack) && ( (zb < 0) || main ) ) { zb = (int)c; }
            if ( (role == eA) && ( (a < 0) || main ) ) { a = (int)c; }
            if ( (role >= eAR) && (role <= eAB) && ( (common[role - eAR] < 0) || main ) ) { common[role - eAR] = (int)c; }
            if ( (role == eNone) || vec ) {
                info->channels.push_back(p.channels[c].name);
                continue;
            }
            if (role <= eAB) {
                std::map<std::string, size_t>::iterator it = at.find(layer);
                if ( it == at.end() ) {
                    Layer l;
                    l.part = (int)pi;
                    l.name = layer;
                    here.push_back(l);
                    it = at.insert( std::make_pair(layer, here.size() - 1) ).first;
                }
                here[it->second].ch[role] = (int)c;
            } else if (main) {
                continue;
            }
        }
        if ( here.empty() ) {       // depth only
            Layer l;
            l.part = (int)pi;
            here.push_back(l);
        }
        info->volumes = info->volumes || (zb >= 0);
        for (Layer& l : here) {
            l.ch[eZ] = z;
            l.ch[eZBack] = zb;
            if ( (l.ch[eA] < 0) && (l.ch[eAR] < 0) ) {
                l.ch[eA] = a;
                for (int i = 0; (a < 0) && (i < 3); ++i) {
                    l.ch[eAR + i] = common[i];
                }
            }
            if ( (deepParts > 1) && !p.name.empty() ) {
                l.name = l.name.empty() ? p.name : p.name + ": " + l.name;
            }
            out.push_back(l);
        }
    }
    // the plain rgba first
    std::stable_sort( out.begin(), out.end(), [](const Layer& p, const Layer& q) {
        const auto rank = [](const Layer& l) { return (l.ch[eR] < 0 ? 4 : 0) + (l.name.empty() ? 0 : 1); };

        return rank(p) < rank(q);
    } );
    for (const Layer& l : out) {
        info->layers.push_back(l.name);
    }

    return out;
}

void
fillInfo(const Part& p, FileInfo* info)
{
    // rows from the bottom of the display window
    info->displayX1 = p.wx1;
    info->displayX2 = p.wx2 + 1;
    info->displayY1 = 0;
    info->displayY2 = p.wy2 - p.wy1 + 1;
    info->pixelAspect = p.aspect > 0 ? p.aspect : 1.;
}

bool
open(const std::string& file, FILE* f, Reader* r, std::string* error)
{
    if (!f) {
        *error = "can not open " + file;

        return false;
    }
    if ( !r->head(f) ) {
        *error = r->error + ": " + file;

        return false;
    }
    for (const Part& p : r->parts) {
        if ( p.deep() ) {
            return true;
        }
    }
    *error = "this EXR has no deep data (use Read for flat pictures): " + file;

    return false;
}

} // namespace

bool
readDeepInfo(const std::string& file, FileInfo* info, std::string* error)
{
    File f(file, false);
    Reader r;
    if ( !open(file, f.f, &r, error) ) {
        return false;
    }
    const std::vector<Layer> l = layersOf(r, info);
    fillInfo(r.parts[l[0].part], info);

    return true;
}

ImagePtr
readDeep(const std::string& file, const ReadOptions& o, FileInfo* info, std::string* error, const ParallelRows& rows)
{
    File f(file, false);
    Reader r;
    if ( !open(file, f.f, &r, error) ) {
        return ImagePtr();
    }
    const std::vector<Layer> layers = layersOf(r, info);
    Layer use = layers[0];
    for (const Layer& l : layers) {
        if (l.name == o.layer) {
            use = l;
            break;
        }
    }
    const Part& p = r.parts[use.part];
    fillInfo(p, info);
    if (p.comp > 3) {
        *error = "this deep EXR has a compression that is not supported (only none, RLE and ZIP): " + file;

        return ImagePtr();
    }
    if (use.ch[eZ] < 0) {
        *error = "this deep EXR has no depth channel (Z): " + file;

        return ImagePtr();
    }
    const bool noAlpha = (use.ch[eA] < 0) && (use.ch[eAR] < 0);
    if (noAlpha) {
        info->note = "no alpha in the file: every sample counts as solid";
    }
    const int W = p.dx2 - p.dx1 + 1, H = p.dy2 - p.dy1 + 1;
    MutablePtr img = std::make_shared<Image>();
    img->x1 = p.dx1;
    img->x2 = p.dx2 + 1;
    // y down from the top of the display window -> y up from its bottom
    img->y1 = p.wy2 - p.dy2;
    img->y2 = p.wy2 - p.dy1 + 1;
    img->start.assign( (size_t)W * H + 1, 0 );

    std::vector<int> extraCh;
    for (const std::string& name : o.extras) {
        int c = -1;
        for (size_t i = 0; i < p.channels.size(); ++i) {
            if (p.channels[i].name == name) {
                c = (int)i;
            }
        }
        if ( (c >= 0) && (img->extra(name) < 0) ) {
            Extra e;
            e.name = name;
            img->extras.push_back(e);
            extraCh.push_back(c);
        }
    }

    // every chunk: where its pixels are
    struct Chunk
    {
        int x, y, w, h;         // from the top left of the data window
        std::uint64_t table = 0, packed = 0, unpacked = 0, at = 0;
        std::vector<int> count; // samples per pixel
    };
    std::vector<Chunk> chunks;
    const int across = p.tiled() ? (W + p.tw - 1) / p.tw : 1;
    const int down = p.tiled() ? (H + p.th - 1) / p.th : 0;
    const int lines = p.comp == 3 ? 16 : 1;
    const size_t need = p.tiled() ? (size_t)across * down : (size_t)( (H + lines - 1) / lines );  // full size level only
    std::mutex io;
    std::string bad;
    std::atomic<bool> stop(false);
    const auto problem = [&](const char* what) {
        std::lock_guard<std::mutex> g(io);
        if ( bad.empty() ) {
            bad = what;
        }
        stop = true;
    };
    const auto load = [&](std::uint64_t at, Bytes* b, std::uint64_t n) {
        if ( (at > r.size) || (n > r.size - at) ) {
            return false;
        }
        b->resize( (size_t)n );
        std::lock_guard<std::mutex> g(io);

        return (n == 0) || ( seek(f.f, at) && ( std::fread(b->data(), 1, (size_t)n, f.f) == n ) );
    };
    if ( p.offsets.size() < need ) {
        *error = "damaged file (chunks): " + file;

        return ImagePtr();
    }
    chunks.resize(need);
    std::vector<char> seen(need, 0);
    std::mutex mark;
    // 1: sample counts
    rows( (int)need, [&](int a, int b) {
        Bytes h, t;
        for (int i = a; i < b && !stop; ++i) {
            const int pre = r.multi ? 4 : 0;
            const int coords = p.tiled() ? 16 : 4;
            if (p.offsets[i] == 0) {
                continue;       // never written (stopped render)
            }
            if ( !load(p.offsets[i], &h, pre + coords + 24) ) {
                problem("the file ends too early");
                break;
            }
            if ( r.multi && (i32( h.data() ) != use.part) ) {
                problem("damaged file (part)");
                break;
            }
            const Byte* q = h.data() + pre;
            Chunk c;
            size_t slot;
            if ( p.tiled() ) {
                const int tx = i32(q), ty = i32(q + 4);
                if ( (i32(q + 8) != 0) || (i32(q + 12) != 0) ) {
                    continue;
                }
                if ( (tx < 0) || (ty < 0) || (tx >= across) || (ty >= down) ) {
                    problem("damaged file (tile)");
                    break;
                }
                c.x = tx * p.tw;
                c.y = ty * p.th;
                c.w = std::min(p.tw, W - c.x);
                c.h = std::min(p.th, H - c.y);
                slot = (size_t)ty * across + tx;
            } else {
                const long long y = (long long)i32(q) - p.dy1;
                if ( (y < 0) || (y >= H) || (y % lines) ) {
                    problem("damaged file (line)");
                    break;
                }
                c.x = 0;
                c.y = (int)y;
                c.w = W;
                c.h = std::min(lines, H - c.y);
                slot = (size_t)(y / lines);
            }
            q += coords;
            c.table = u64(q);
            c.packed = u64(q + 8);
            c.unpacked = u64(q + 16);
            c.at = p.offsets[i] + pre + coords + 24 + c.table;
            const size_t pixels = (size_t)c.w * c.h;
            Bytes raw(pixels * 4);
            // tiles at the border: some writers store the table of a whole tile when it is not packed
            const size_t largest = p.tiled() ? (size_t)p.tw * p.th * 4 : pixels * 4;
            if ( (c.table > largest + 1024) || !load(c.at - c.table, &t, c.table) || !unpack(p.comp, t.data(), t.size(), raw.data(), raw.size()) ) {
                problem("damaged file (sample counts)");
                break;
            }
            c.count.resize(pixels);
            bool good = true;
            for (int y = 0; y < c.h; ++y) {
                int last = 0;       // running sum in each line
                for (int x = 0; x < c.w; ++x) {
                    const size_t k = (size_t)y * c.w + x;
                    const int v = i32(&raw[k * 4]);
                    good = good && (v >= last);
                    c.count[k] = v - last;
                    last = v;
                }
            }
            if (!good) {
                problem("damaged file (sample counts)");
                break;
            }
            for (int y = 0; y < c.h; ++y) {
                const int up = H - 1 - (c.y + y);
                for (int x = 0; x < c.w; ++x) {
                    img->start[(size_t)up * W + c.x + x + 1] = c.count[(size_t)y * c.w + x];
                }
            }
            {
                std::lock_guard<std::mutex> g(mark);
                if (seen[slot]) {
                    c.count.clear();
                }
                seen[slot] = 1;
            }
            chunks[i] = c;
        }
    } );
    if (stop) {
        *error = bad + ": " + file;

        return ImagePtr();
    }
    size_t missing = 0;
    for (char c : seen) {
        missing += !c;
    }
    if (missing) {
        info->note += (info->note.empty() ? "" : "; ") + std::string("the file is not complete: ") + std::to_string(missing) + (p.tiled() ? " tiles" : " lines") + " are missing";
    }
    int stride = 0;
    for (const Channel& c : p.channels) {
        stride += c.size();
    }
    for (size_t i = 1; i < img->start.size(); ++i) {
        img->start[i] += img->start[i - 1];
    }
    const std::uint64_t total = img->start.back();
    // a pixel can not have more samples than the file has room for (packing: at most about 1000 to 1)
    if ( total * stride > r.size * 1100 + 65536 ) {
        *error = "damaged file (too many samples): " + file;

        return ImagePtr();
    }
    try {
        img->samples.resize( (size_t)total );
        for (Extra& e : img->extras) {
            e.v.resize( (size_t)total );
        }
    } catch (const std::bad_alloc&) {
        *error = "not enough memory for " + file;

        return ImagePtr();
    }
    // 2: values
    rows( (int)need, [&](int a, int b) {
        Bytes t, raw;
        for (int i = a; i < b && !stop; ++i) {
            const Chunk& c = chunks[i];
            std::uint64_t n = 0;
            for (int v : c.count) {
                n += v;
            }
            if (n == 0) {
                continue;
            }
            const std::uint64_t want = n * stride;
            if ( (c.unpacked != want) && (c.unpacked != 0) ) {
                problem("damaged file (sample data)");
                break;
            }
            raw.resize( (size_t)want );
            if ( !load(c.at, &t, c.packed) || !unpack(p.comp, t.data(), t.size(), raw.data(), raw.size()) ) {
                problem("damaged file (sample data)");
                break;
            }
            const Byte* q = raw.data();
            for (int y = 0; y < c.h; ++y) {
                const int up = H - 1 - (c.y + y);
                size_t line = 0;
                for (int x = 0; x < c.w; ++x) {
                    line += c.count[(size_t)y * c.w + x];
                }
                for (size_t ch = 0; ch < p.channels.size(); ++ch) {
                    const int type = p.channels[ch].type, bytes = p.channels[ch].size();
                    int slot = -1;
                    for (int k = 0; k < 9; ++k) {
                        if (use.ch[k] == (int)ch) {
                            slot = k;
                        }
                    }
                    bool wanted = slot >= 0;
                    for (int k : extraCh) {
                        wanted = wanted || (k == (int)ch);
                    }
                    if (wanted) {
                        const Byte* s = q;
                        for (int x = 0; x < c.w; ++x) {
                            const size_t to = (size_t)img->start[(size_t)up * W + c.x + x];
                            const int m = c.count[(size_t)y * c.w + x];
                            for (int j = 0; j < m; ++j, s += bytes) {
                                const float v = type == 1 ? fromHalf( s[0] | (unsigned)s[1] << 8 ) : (type == 2 ? f32(s) : (float)u32(s) );
                                Sample& d = img->samples[to + j];
                                switch (slot) {
                                case eR: d.c[0] = v; break;
                                case eG: d.c[1] = v; break;
                                case eB: d.c[2] = v; break;
                                case eA: d.c[3] = v; break;
                                case eAR: case eAG: case eAB: d.c[3] += v / 3.f; break;    // one alpha is enough
                                case eZ: d.z = v; break;
                                case eZBack: d.zb = v; break;
                                default: break;
                                }
                                for (size_t k = 0; k < extraCh.size(); ++k) {
                                    if (extraCh[k] == (int)ch) {
                                        img->extras[k].v[to + j] = v;
                                    }
                                }
                            }
                        }
                    }
                    q += line * bytes;
                }
            }
        }
    } );
    if (stop) {
        *error = bad + ": " + file;

        return ImagePtr();
    }
    // clean up what renderers write: order, back depth, numbers
    const bool back = use.ch[eZBack] >= 0;
    rows(H, [&](int a, int b) {
        std::vector<int> order;
        std::vector<Sample> s;
        std::vector<float> e;
        for (int y = a; y < b; ++y) {
            for (int x = 0; x < W; ++x) {
                const size_t k = (size_t)y * W + x;
                Sample* v = img->samples.data() + img->start[k];
                const size_t n = (size_t)(img->start[k + 1] - img->start[k]);
                bool sorted = true;
                for (size_t i = 0; i < n; ++i) {
                    Sample& d = v[i];
                    if ( !std::isfinite(d.z) ) {
                        // infinite depth: the far background
                        d.z = 1e30f;
                    }
                    if ( !back || !std::isfinite(d.zb) || (d.zb < d.z) ) {
                        d.zb = d.z;
                    }
                    if (noAlpha) {
                        d.c[3] = 1.f;
                    }
                    for (int c = 0; c < 4; ++c) {
                        if ( !std::isfinite(d.c[c]) ) {
                            d.c[c] = 0.f;
                        }
                    }
                    d.c[3] = std::max( 0.f, std::min(1.f, d.c[3]) );
                    sorted = sorted && ( (i == 0) || (v[i - 1].z < d.z) || ( (v[i - 1].z == d.z) && (v[i - 1].zb <= d.zb) ) );
                }
                if (sorted) {
                    continue;
                }
                order.resize(n);
                for (size_t i = 0; i < n; ++i) {
                    order[i] = (int)i;
                }
                std::stable_sort( order.begin(), order.end(), [v](int p1, int q1) {
                    return (v[p1].z != v[q1].z) ? (v[p1].z < v[q1].z) : (v[p1].zb < v[q1].zb);
                } );
                s.assign(v, v + n);
                for (size_t i = 0; i < n; ++i) {
                    v[i] = s[order[i]];
                }
                for (Extra& ex : img->extras) {
                    float* w = ex.v.data() + img->start[k];
                    e.assign(w, w + n);
                    for (size_t i = 0; i < n; ++i) {
                        w[i] = e[order[i]];
                    }
                }
            }
        }
    } );

    return img;
}

bool
writeDeep(const std::string& file, const Image& im, int displayW, int displayH, double pixelAspect, bool halfColour,
          std::string* error, const ParallelRows& rows)
{
    const int W = im.width(), H = im.height();
    if ( (W <= 0) || (H <= 0) || (displayW <= 0) || (displayH <= 0) ) {
        *error = "nothing to write";

        return false;
    }
    // channels in alphabetical order; field: 0..3 rgba, 4 z, 5 zback, 6... extras
    struct Out { std::string name; int type, field; };
    std::vector<Out> ch;
    const int ct = halfColour ? 1 : 2;
    ch.push_back( Out{ "R", ct, 0 } );
    ch.push_back( Out{ "G", ct, 1 } );
    ch.push_back( Out{ "B", ct, 2 } );
    ch.push_back( Out{ "A", ct, 3 } );
    ch.push_back( Out{ "Z", 2, 4 } );
    ch.push_back( Out{ "ZBack", 2, 5 } );
    for (size_t i = 0; i < im.extras.size(); ++i) {
        const std::string& n = im.extras[i].name;
        if ( n.empty() || (n.size() > 200) || std::any_of( ch.begin(), ch.end(), [&n](const Out& o) { return o.name == n; } ) ) {
            continue;
        }
        ch.push_back( Out{ n, 2, 6 + (int)i } );
    }
    std::sort( ch.begin(), ch.end(), [](const Out& a, const Out& b) { return a.name < b.name; } );
    Bytes h;
    put32(&h, 20000630u);
    put32( &h, 2u | 0x800u | 0x400u );
    const auto str = [&h](const std::string& s) { h.insert( h.end(), s.begin(), s.end() ); h.push_back(0); };
    const auto attr = [&](const char* name, const char* type, const Bytes& v) {
        str(name);
        str(type);
        put32( &h, (std::uint32_t)v.size() );
        h.insert( h.end(), v.begin(), v.end() );
    };
    Bytes v;
    for (const Out& o : ch) {
        v.insert( v.end(), o.name.begin(), o.name.end() );
        v.push_back(0);
        put32( &v, (std::uint32_t)o.type );
        put32(&v, 0);
        put32(&v, 1);
        put32(&v, 1);
    }
    v.push_back(0);
    attr("channels", "chlist", v);
    v.clear(); put32(&v, (std::uint32_t)H);
    attr("chunkCount", "int", v);
    attr( "compression", "compression", Bytes(1, 2) );      // ZIPS
    const int top = displayH - im.y2;                       // y down
    v.clear(); put32( &v, (std::uint32_t)im.x1 ); put32( &v, (std::uint32_t)top ); put32( &v, (std::uint32_t)(im.x2 - 1) ); put32( &v, (std::uint32_t)(top + H - 1) );
    attr("dataWindow", "box2i", v);
    v.clear(); put32(&v, 0); put32(&v, 0); put32( &v, (std::uint32_t)(displayW - 1) ); put32( &v, (std::uint32_t)(displayH - 1) );
    attr("displayWindow", "box2i", v);
    attr( "lineOrder", "lineOrder", Bytes(1, 0) );
    v.clear(); putF( &v, (float)pixelAspect );
    attr("pixelAspectRatio", "float", v);
    v.clear(); putF(&v, 0.f); putF(&v, 0.f);
    attr("screenWindowCenter", "v2f", v);
    v.clear(); putF(&v, 1.f);
    attr("screenWindowWidth", "float", v);
    const std::string kind = "deepscanline";
    attr( "type", "string", Bytes( kind.begin(), kind.end() ) );
    v.clear(); put32(&v, 1);
    attr("version", "int", v);
    h.push_back(0);

    File f(file, true);
    if (!f.f) {
        *error = "can not write " + file;

        return false;
    }
    const std::uint64_t table = h.size();
    std::vector<std::uint64_t> offsets(H, 0);
    h.resize(h.size() + (size_t)H * 8, 0);
    bool ok = std::fwrite(h.data(), 1, h.size(), f.f) == h.size();
    std::uint64_t at = h.size();
    // some lines at a time
    const int batch = 64;
    const auto packLine = [](const Bytes& raw, Bytes* out) {
        Bytes t;
        predict(raw.data(), raw.size(), &t);
        uLongf n = compressBound( (uLong)t.size() );
        out->resize(n);
        if ( raw.empty() || (compress2(out->data(), &n, t.data(), (uLong)t.size(), 4) != Z_OK) || (n >= raw.size()) ) {
            *out = raw;
        } else {
            out->resize(n);
        }
    };
    for (int y0 = 0; ok && (y0 < H); y0 += batch) {
        const int n = std::min(batch, H - y0);
        std::vector<Bytes> out(n);
        rows(n, [&](int a, int b) {
            for (int l = a; l < b; ++l) {
                const int y = y0 + l;           // from the top
                const size_t row = (size_t)(H - 1 - y) * W;
                const size_t s0 = (size_t)im.start[row], s1 = (size_t)im.start[row + W];
                Bytes counts, data;
                counts.reserve( (size_t)W * 4 );
                for (int x = 0; x < W; ++x) {
                    put32( &counts, (std::uint32_t)(im.start[row + x + 1] - s0) );
                }
                for (const Out& o : ch) {
                    for (size_t i = s0; i < s1; ++i) {
                        const Sample& s = im.samples[i];
                        const float val = o.field < 4 ? s.c[o.field] : (o.field == 4 ? s.z : (o.field == 5 ? s.zb : im.extras[o.field - 6].v[i]) );
                        if (o.type == 1) {
                            const unsigned q = toHalf(val);
                            data.push_back( (Byte)q );
                            data.push_back( (Byte)(q >> 8) );
                        } else {
                            putF(&data, val);
                        }
                    }
                }
                Bytes pc, pd;
                packLine(counts, &pc);
                packLine(data, &pd);
                Bytes& d = out[l];
                put32( &d, (std::uint32_t)(top + y) );
                put64( &d, pc.size() );
                put64( &d, pd.size() );
                put64( &d, data.size() );
                d.insert( d.end(), pc.begin(), pc.end() );
                d.insert( d.end(), pd.begin(), pd.end() );
            }
        } );
        for (int l = 0; ok && (l < n); ++l) {
            offsets[y0 + l] = at;
            ok = std::fwrite(out[l].data(), 1, out[l].size(), f.f) == out[l].size();
            at += out[l].size();
        }
    }
    Bytes t;
    for (std::uint64_t q : offsets) {
        put64(&t, q);
    }
    ok = ok && seek(f.f, table) && ( std::fwrite(t.data(), 1, t.size(), f.f) == t.size() );
    ok = f.close() && ok;
    if (!ok) {
        *error = "could not write all of " + file + " (disk full ?)";
    }

    return ok;
}

} // namespace SolvDeep
