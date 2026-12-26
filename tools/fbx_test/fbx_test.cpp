// Checks of the FBX reader against a folder of files with OBJ references (name.obj, or name_<frame>.obj)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <regex>
#include <thread>

#include "Engine/Solv3D/SolvFbx.h"

using namespace Solv3D;
namespace fs = std::filesystem;

static std::vector<Vec3> corners(const Scene& s)
{
    std::vector<Vec3> r;
    for (const auto& kv : s.prims()) {
        if (!kv.second.mesh) { continue; }
        bool seen = true;
        for (std::string q = kv.first; !q.empty() && q != "/"; q = parentPath(q)) { const Prim* p = s.find(q); seen = seen && (!p || p->visible); }
        if (!seen) { continue; }
        const Mat4 w = s.worldMatrix(kv.first);
        std::vector<char> used(kv.second.mesh->points.size(), 0);
        for (int i : kv.second.mesh->faceVertexIndices) { used[i] = 1; }
        for (size_t i = 0; i < used.size(); ++i) { if (used[i]) { r.push_back(w.point(kv.second.mesh->points[i])); } }
    }

    return r;
}

// largest distance from a point of a to the nearest of b, by a grid
static double away(const std::vector<Vec3>& a, const std::vector<Vec3>& b, double cell)
{
    std::map<std::array<long long, 3>, std::vector<int> > g;
    const auto at = [&](const Vec3& p) { return std::array<long long, 3>{ { (long long)std::floor(p.x / cell), (long long)std::floor(p.y / cell), (long long)std::floor(p.z / cell) } }; };
    for (size_t i = 0; i < b.size(); ++i) { g[at(b[i])].push_back((int)i); }
    double worst = 0.;
    for (const Vec3& p : a) {
        double d = 1e300;
        const std::array<long long, 3> c = at(p);
        for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) for (int z = -1; z <= 1; ++z) {
            const auto it = g.find(std::array<long long, 3>{ { c[0] + x, c[1] + y, c[2] + z } });
            if (it != g.end()) { for (int i : it->second) { const Vec3 e = b[i] - p; d = std::min(d, dot(e, e)); } }
        }
        worst = std::max(worst, std::sqrt(d));
    }

    return worst;
}

int main(int argc, char** argv)
{
    const fs::path dir = argv[1];
    std::vector<fs::path> files;
    for (const auto& e : fs::recursive_directory_iterator(dir)) { if (isFbxName(e.path().string())) { files.push_back(e.path()); } }
    std::sort(files.begin(), files.end());
    int good = 0, bad = 0, read = 0, not_ = 0;
    const std::regex version("_[0-9]{4}_(ascii|binary)$");
    for (const fs::path& f : files) {
        Scene s;
        std::string e;
        FbxInfo in;
        const bool ok = readFbx(f.string(), 1, "", "/r", &s, &e) && fbxInfo(f.string(), "", &in, &e);
        ok ? ++read : ++not_;
        if (!ok) { printf("not read  %s\n", e.c_str()); continue; }
        for (const auto& kv : s.prims()) { if (kv.second.mesh) { const Mesh& m = *kv.second.mesh; for (int i : m.faceVertexIndices) { if (i < 0 || i >= (int)m.points.size()) { printf("BAD INDEX %s\n", f.c_str()); return 1; } } if ((m.normals.size() && m.normals.size() != m.faceVertexIndices.size()) || (m.st.size() && m.st.size() != m.faceVertexIndices.size())) { printf("BAD SIZE %s\n", f.c_str()); return 1; } } }
        const std::string base = std::regex_replace(f.stem().string(), version, "");
        for (const auto& o : fs::directory_iterator(f.parent_path())) {
            if (o.path().extension() != ".obj" || o.path().stem().string().compare(0, base.size(), base) != 0) { continue; }
            const std::string rest = o.path().stem().string().substr(base.size());
            if (!rest.empty() && !std::regex_match(rest, std::regex("_[0-9]+"))) { continue; }
            const double frame = rest.empty() ? 0. : std::stod(rest.substr(1));
            Scene a, b;
            if (!readFbx(f.string(), frame, "", "", &a, &e, true) || !readObj(o.path().string(), "", &b, &e)) { printf("  ? %s\n", e.c_str()); continue; }
            const std::vector<Vec3> p = corners(a), q = corners(b);
            double size = 1e-9;
            for (const Vec3& v : q) { size = std::max(size, std::sqrt(dot(v, v))); }
            const double d = p.empty() || q.empty() ? 1e300 : std::max(away(q, p, size * .02), away(p, q, size * .02)) / size;
            if (d < 2e-3) { ++good; } else { ++bad; printf("DIFF %-60s frame %3g  %.3g  (%zu / %zu points)\n", f.filename().c_str(), frame, d, p.size(), q.size()); }
        }
    }
    printf("read %d, not read %d; against references: same %d, different %d\n", read, not_, good, bad);
}
