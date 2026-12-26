/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// Gaussian splats in glTF files (.gltf, .glb): the KHR_gaussian_splatting extension, plain or packed as .spz

#include "SolvSplats.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <stdexcept>

namespace Solv3D {
namespace {

// ---------------------------------------------------------------- the text part: JSON
struct Json
{
    enum Type { eNull, eBool, eNumber, eText, eList, eMap };
    Type type = eNull;
    double number = 0.;
    std::string text;
    std::vector<Json> list;
    std::map<std::string, Json> map;

    const Json& operator[](const char* k) const
    {
        static const Json none;
        const std::map<std::string, Json>::const_iterator it = map.find(k);

        return it == map.end() ? none : it->second;
    }
    const Json& at(double i) const
    {
        static const Json none;

        return (i >= 0.) && ( i < (double)list.size() ) ? list[(size_t)i] : none;
    }
    double num(double def) const { return type == eNumber ? number : def; }
    bool there() const { return type != eNull; }
};

struct Parser
{
    const char* p;
    const char* e;

    [[noreturn]] void bad() const { throw std::runtime_error("the text of the file is damaged"); }
    void space() { while ( (p < e) && ( (*p == ' ') || (*p == '\n') || (*p == '\r') || (*p == '\t') ) ) { ++p; } }
    bool word(const char* w)
    {
        const size_t n = std::strlen(w);
        if ( ( (size_t)(e - p) < n ) || (std::memcmp(p, w, n) != 0) ) {
            return false;
        }
        p += n;

        return true;
    }

    std::string string()
    {
        std::string s;
        for (++p; ; ++p) {
            if (p >= e) { bad(); }
            if (*p == '"') { ++p; return s; }
            if (*p != '\\') { s += *p; continue; }
            if (++p >= e) { bad(); }
            switch (*p) {
            case 'n': s += '\n'; break;
            case 't': s += '\t'; break;
            case 'r': s += '\r'; break;
            case 'b': s += '\b'; break;
            case 'f': s += '\f'; break;
            case 'u': {
                if (e - p < 5) { bad(); }
                const unsigned int c = (unsigned int)std::strtoul(std::string(p + 1, p + 5).c_str(), nullptr, 16);
                if (c < 0x80) {
                    s += (char)c;
                } else if (c < 0x800) {
                    s += (char)( 0xc0 | (c >> 6) );
                    s += (char)( 0x80 | (c & 63) );
                } else {
                    s += (char)( 0xe0 | (c >> 12) );
                    s += (char)( 0x80 | ( (c >> 6) & 63 ) );
                    s += (char)( 0x80 | (c & 63) );
                }
                p += 4;
                break;
            }
            default: s += *p; break;
            }
        }
    }

    Json value(int depth = 0)
    {
        if (depth > 64) { bad(); }
        space();
        if (p >= e) { bad(); }
        Json v;
        if (*p == '{') {
            v.type = Json::eMap;
            ++p;
            space();
            if ( (p < e) && (*p == '}') ) { ++p; return v; }
            for (;;) {
                space();
                if ( (p >= e) || (*p != '"') ) { bad(); }
                const std::string k = string();
                space();
                if ( (p >= e) || (*p != ':') ) { bad(); }
                ++p;
                v.map[k] = value(depth + 1);
                space();
                if (p >= e) { bad(); }
                if (*p == ',') { ++p; continue; }
                if (*p == '}') { ++p; return v; }
                bad();
            }
        }
        if (*p == '[') {
            v.type = Json::eList;
            ++p;
            space();
            if ( (p < e) && (*p == ']') ) { ++p; return v; }
            for (;;) {
                v.list.push_back( value(depth + 1) );
                space();
                if (p >= e) { bad(); }
                if (*p == ',') { ++p; continue; }
                if (*p == ']') { ++p; return v; }
                bad();
            }
        }
        if (*p == '"') { v.type = Json::eText; v.text = string(); return v; }
        if ( word("true") ) { v.type = Json::eBool; v.number = 1.; return v; }
        if ( word("false") ) { v.type = Json::eBool; return v; }
        if ( word("null") ) { return v; }
        // numbers: always with a dot, whatever the language of the computer
        const char* q = p;
        while ( (q < e) && ( std::strchr("+-.eE", *q) || ( (*q >= '0') && (*q <= '9') ) ) && *q ) { ++q; }
        if (q == p) { bad(); }
        bool neg = false;
        const char* r = p;
        if (*r == '-') { neg = true; ++r; }
        double m = 0.;
        int ex = 0;
        for (; (r < q) && (*r >= '0') && (*r <= '9'); ++r) { m = m * 10. + (*r - '0'); }
        if ( (r < q) && (*r == '.') ) { for (++r; (r < q) && (*r >= '0') && (*r <= '9'); ++r) { m = m * 10. + (*r - '0'); --ex; } }
        if ( (r < q) && ( (*r == 'e') || (*r == 'E') ) ) { ex += std::atoi( std::string(r + 1, q).c_str() ); }
        p = q;
        v.type = Json::eNumber;
        v.number = (neg ? -m : m) * std::pow(10., ex);

        return v;
    }
};

typedef std::vector<unsigned char> Bytes;

Bytes
fromBase64(const std::string& s, size_t from)
{
    Bytes o;
    unsigned int v = 0;
    int bits = 0;
    for (size_t i = from; i < s.size(); ++i) {
        const char c = s[i];
        const int k = (c >= 'A') && (c <= 'Z') ? c - 'A' : (c >= 'a') && (c <= 'z') ? c - 'a' + 26 : (c >= '0') && (c <= '9') ? c - '0' + 52
                      : (c == '+') || (c == '-') ? 62 : (c == '/') || (c == '_') ? 63 : -1;
        if (k < 0) {
            continue;
        }
        v = (v << 6) | (unsigned int)k;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            o.push_back( (unsigned char)(v >> bits) );
        }
    }

    return o;
}

Bytes
fileBytes(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) {
        throw std::runtime_error( "cannot open " + p.u8string() );
    }
    Bytes d( (size_t)f.tellg() );
    f.seekg(0);
    f.read( (char*)d.data(), (std::streamsize)d.size() );
    if (!f) {
        throw std::runtime_error( "cannot read " + p.u8string() );
    }

    return d;
}

struct File
{
    Json doc;
    std::filesystem::path folder;
    Bytes all;                          // .glb
    size_t binAt = 0, binSize = 0;
    std::vector<Bytes> own;             // buffers from elsewhere
    std::vector<std::pair<const unsigned char*, size_t> > buffer;

    void open(const std::string& name)
    {
        const std::filesystem::path path = std::filesystem::u8path(name);
        folder = path.parent_path();
        all = fileBytes(path);
        const char* text = (const char*)all.data();
        size_t n = all.size();
        const auto u32 = [&](size_t at) { unsigned int v; std::memcpy(&v, &all[at], 4); return v; };
        if ( (n >= 20) && (std::memcmp(text, "glTF", 4) == 0) ) {
            size_t at = 12;
            bool found = false;
            while (at + 8 <= all.size()) {
                const size_t len = u32(at), kind = u32(at + 4);
                if (len > all.size() - at - 8) {
                    throw std::runtime_error("the file is not complete");
                }
                if (kind == 0x4E4F534Au) { text = (const char*)&all[0] + at + 8; n = len; found = true; }
                if ( (kind == 0x004E4942u) && !binSize ) { binAt = at + 8; binSize = len; }
                at += 8 + len;
            }
            if (!found) {
                throw std::runtime_error("the file is damaged");
            }
        } else if ( (n >= 3) && (std::memcmp(text, "\xEF\xBB\xBF", 3) == 0) ) {
            text += 3;
            n -= 3;
        }
        Parser p = { text, text + n };
        doc = p.value();
        const std::vector<Json>& b = doc["buffers"].list;
        own.resize( b.size() );
        for (size_t i = 0; i < b.size(); ++i) {
            const Json& uri = b[i]["uri"];
            if ( !uri.there() ) {
                buffer.push_back( std::make_pair(binSize ? &all[binAt] : nullptr, binSize) );
                continue;
            }
            if (uri.text.compare(0, 5, "data:") == 0) {
                const size_t c = uri.text.find(',');
                own[i] = fromBase64(uri.text, c == std::string::npos ? uri.text.size() : c + 1);
            } else {
                // names in links: %20 and so on
                std::string f;
                for (size_t k = 0; k < uri.text.size(); ++k) {
                    if ( (uri.text[k] == '%') && (k + 2 < uri.text.size()) ) {
                        f += (char)std::strtol(uri.text.substr(k + 1, 2).c_str(), nullptr, 16);
                        k += 2;
                    } else {
                        f += uri.text[k];
                    }
                }
                own[i] = fileBytes( folder / std::filesystem::u8path(f) );
            }
            buffer.push_back( std::make_pair(own[i].data(), own[i].size()) );
        }
    }

    std::pair<const unsigned char*, size_t> view(double index, size_t* stride) const
    {
        const Json& v = doc["bufferViews"].at(index);
        const double b = v["buffer"].num(-1), at = v["byteOffset"].num(0), n = v["byteLength"].num(-1);
        if ( !(b >= 0) || ( b >= (double)buffer.size() ) || !(at >= 0) || !(n >= 0) || ( at + n > (double)buffer[(size_t)b].second ) ) {
            throw std::runtime_error("the file is not complete");
        }
        if (stride) {
            *stride = (size_t)std::max( 0., std::min( 4096., v["byteStride"].num(0) ) );
        }

        return std::make_pair(buffer[(size_t)b].first + (size_t)at, (size_t)n);
    }

    // numbers of an accessor; want: values per entry, count: 0 = any
    std::vector<float> numbers(const Json& index, int want, size_t* count) const
    {
        const Json& a = doc["accessors"].at( index.num(-1) );
        const std::string& kind = a["type"].text;
        const int per = kind == "SCALAR" ? 1 : kind == "VEC2" ? 2 : kind == "VEC3" ? 3 : kind == "VEC4" ? 4 : 0;
        const double n = a["count"].num(-1), at = a["byteOffset"].num(0);
        const int comp = (int)a["componentType"].num(0), size = comp == 5126 ? 4 : (comp == 5122) || (comp == 5123) ? 2 : (comp == 5120) || (comp == 5121) ? 1 : 0;
        if ( (per != want) || !size || !(n >= 0) || (n > 2e9) || !(at >= 0) || a["sparse"].there() || !a["bufferView"].there() ||
             ( *count && ( n != (double)*count ) ) ) {
            throw std::runtime_error("this kind of glTF data is not supported");
        }
        size_t stride = 0;
        const std::pair<const unsigned char*, size_t> v = view(a["bufferView"].num(-1), &stride);
        if (!stride) {
            stride = (size_t)per * size;
        }
        *count = (size_t)n;
        if ( (n > 0) && ( at + (n - 1) * (double)stride + per * size > (double)v.second ) ) {
            throw std::runtime_error("the file is not complete");
        }
        const bool norm = a["normalized"].number != 0.;
        std::vector<float> o(*count * per);
        for (size_t i = 0; i < *count; ++i) {
            const unsigned char* d = v.first + (size_t)at + i * stride;
            for (int k = 0; k < per; ++k) {
                float f = 0.f;
                if (comp == 5126) {
                    std::memcpy(&f, d + k * 4, 4);
                } else if (size == 2) {
                    std::uint16_t u;
                    std::memcpy(&u, d + k * 2, 2);
                    f = comp == 5123 ? (norm ? u / 65535.f : u) : (norm ? std::max(-1.f, (std::int16_t)u / 32767.f) : (std::int16_t)u);
                } else {
                    f = comp == 5121 ? (norm ? d[k] / 255.f : d[k]) : (norm ? std::max(-1.f, (signed char)d[k] / 127.f) : (signed char)d[k]);
                }
                o[i * per + k] = f;
            }
        }

        return o;
    }
};

std::shared_ptr<Splats>
splatsOf(const File& f, const Json& prim)
{
    const Json& ext = prim["extensions"]["KHR_gaussian_splatting"];
    // packed
    for (const char* n : { "KHR_gaussian_splatting_compression_spz_2", "KHR_gaussian_splatting_compression_spz" }) {
        const Json& z = ext["extensions"][n].there() ? ext["extensions"][n] : prim["extensions"][n];
        if ( z.there() ) {
            const std::pair<const unsigned char*, size_t> v = f.view(z["bufferView"].num(-1), nullptr);
            std::string e;
            const std::shared_ptr<Splats> s = readSplatData(v.first, v.second, "packed.spz", &e);
            if (!s) {
                throw std::runtime_error(e);
            }

            return s;
        }
    }
    const Json& at = prim["attributes"];
    const auto get = [&](const std::string& n) -> const Json& {
        const Json& a = at[("KHR_gaussian_splatting:" + n).c_str()];

        return a.there() ? a : at[("_" + n).c_str()];
    };
    size_t n = 0;
    const std::vector<float> pos = f.numbers(at["POSITION"], 3, &n);
    const std::vector<float> rot = f.numbers(get("ROTATION"), 4, &n), scale = f.numbers(get("SCALE"), 3, &n), alpha = f.numbers(get("OPACITY"), 1, &n);
    const std::vector<float> dc = f.numbers(get("SH_DEGREE_0_COEF_0"), 3, &n);
    int degree = 0;
    while ( (degree < 3) && get("SH_DEGREE_" + std::to_string(degree + 1) + "_COEF_0").there() ) { ++degree; }
    std::shared_ptr<Splats> s = std::make_shared<Splats>();
    s->resize(n, degree);
    s->pos = pos;
    s->scale = scale;
    s->alpha = alpha;
    for (size_t i = 0; i < n; ++i) {
        // x y z w in the file
        for (int k = 0; k < 4; ++k) { s->rot[i * 4 + k] = rot[i * 4 + (k + 3) % 4]; }
        for (int k = 0; k < 3; ++k) { s->color[i * 3 + k] = 0.5f + 0.28209479f * dc[i * 3 + k]; }
        s->alpha[i] = std::max( 0.f, std::min(1.f, alpha[i]) );
    }
    if (degree > 0) {
        const int T = s->terms();
        std::vector<float> sh(n * T * 3);
        int at0 = 0;
        for (int d = 1; d <= degree; ++d) {
            for (int c = 0; c < 2 * d + 1; ++c, ++at0) {
                const std::vector<float> v = f.numbers(get("SH_DEGREE_" + std::to_string(d) + "_COEF_" + std::to_string(c)), 3, &n);
                for (size_t i = 0; i < n; ++i) { for (int k = 0; k < 3; ++k) { sh[(i * T + at0) * 3 + k] = v[i * 3 + k]; } }
            }
        }
        s->setSh(sh);
    }
    s->linear = ext["colorSpace"].text.compare(0, 4, "lin_") == 0;
    s->finish();

    return s;
}

Mat4
localOf(const Json& node)
{
    Mat4 m;
    const std::vector<Json>& a = node["matrix"].list;
    if (a.size() == 16) {
        for (int i = 0; i < 16; ++i) { m.m[i % 4][i / 4] = a[i].num(0); }

        return m;
    }
    const auto v = [&](const char* k, int i, double def) { return node[k].at(i).num(def); };
    const double x = v("rotation", 0, 0), y = v("rotation", 1, 0), z = v("rotation", 2, 0), w = v("rotation", 3, 1);
    Mat4 r;
    r.m[0][0] = 1 - 2 * (y * y + z * z); r.m[0][1] = 2 * (x * y - w * z); r.m[0][2] = 2 * (x * z + w * y);
    r.m[1][0] = 2 * (x * y + w * z); r.m[1][1] = 1 - 2 * (x * x + z * z); r.m[1][2] = 2 * (y * z - w * x);
    r.m[2][0] = 2 * (x * z - w * y); r.m[2][1] = 2 * (y * z + w * x); r.m[2][2] = 1 - 2 * (x * x + y * y);

    return Mat4::translate( Vec3(v("translation", 0, 0), v("translation", 1, 0), v("translation", 2, 0)) ) * r *
           Mat4::scale( Vec3(v("scale", 0, 1), v("scale", 1, 1), v("scale", 2, 1)) );
}
} // namespace

bool
readGltfSplats(const std::string& filename, const std::string& root, Scene* scene, std::string* error)
{
    try {
        File f;
        f.open(filename);
        const Json& nodes = f.doc["nodes"];
        std::map<std::pair<int, int>, SplatsPtr> known;     // the same mesh can be in several places
        int count = 0;
        std::vector<char> on(nodes.list.size(), 0);
        const std::function<void(int, const Mat4&, int)> walk = [&](int i, const Mat4& up, int depth) {
            if ( (i < 0) || ( i >= (int)nodes.list.size() ) || on[i] || (depth > 256) ) {
                return;
            }
            on[i] = 1;
            const Json& n = nodes.list[i];
            const Mat4 w = up * localOf(n);
            const int mesh = (int)n["mesh"].num(-1);
            const std::vector<Json>& prims = f.doc["meshes"].at(mesh)["primitives"].list;
            for (size_t k = 0; k < prims.size(); ++k) {
                if ( !prims[k]["extensions"]["KHR_gaussian_splatting"].there() ) {
                    continue;
                }
                SplatsPtr& s = known[std::make_pair(mesh, (int)k)];
                if (!s) {
                    s = splatsOf(f, prims[k]);
                }
                Prim& p = scene->define(root + "/splats" + (count ? "_" + std::to_string(count) : std::string()), PrimType::Mesh);
                p.mesh = makeSplatMesh(s);
                p.local = w;
                ++count;
            }
            for (const Json& c : n["children"].list) { walk( (int)c.num(-1), w, depth + 1 ); }
        };
        const std::vector<Json>& scenes = f.doc["scenes"].list;
        if ( scenes.empty() ) {
            // no scene: everything that is nobody's child
            std::vector<char> child(nodes.list.size(), 0);
            for (const Json& n : nodes.list) {
                for (const Json& c : n["children"].list) { const double q = c.num(-1); if ( (q >= 0) && ( q < (double)child.size() ) ) { child[(size_t)q] = 1; } }
            }
            for (size_t i = 0; i < child.size(); ++i) { if (!child[i]) { walk( (int)i, Mat4(), 0 ); } }
        } else {
            for (const Json& r : f.doc["scenes"].at( f.doc["scene"].num(0) )["nodes"].list) { walk( (int)r.num(-1), Mat4(), 0 ); }
        }
        if (!count) {
            throw std::runtime_error("there are no Gaussian splats in this glTF file (its other geometry is not read)");
        }

        return true;
    } catch (const std::bad_alloc&) {
        *error = "not enough memory for " + filename;
    } catch (const std::exception& e) {
        *error = filename + ": " + e.what();
    }

    return false;
}
} // namespace Solv3D
