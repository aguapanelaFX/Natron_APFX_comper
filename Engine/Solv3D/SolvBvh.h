/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: ray queries on triangles (bounding volume hierarchy, binned surface area heuristic, built on
// several threads). Used by ScanlineRender for reflections of the scene, ambient occlusion and what is seen
// through transparent surfaces. Standard C++17, no platform code.
#ifndef SOLVFX_SOLVBVH_H
#define SOLVFX_SOLVBVH_H

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <thread>
#include <vector>

namespace Solv3D {

class Bvh
{
public:
    struct Triangle { float v[3][3]; };

    struct Hit
    {
        float t = std::numeric_limits<float>::max();
        int tri = -1;
        float b1 = 0.f, b2 = 0.f; // barycentrics of the 2nd and 3rd vertex
    };

    void build(const std::vector<Triangle>& tris, int threads)
    {
        const int n = (int)tris.size();
        _nodes.clear();
        _leaf.clear();
        _index.resize(n);
        if (n == 0) {
            return;
        }
        std::vector<Box> box(n);
        parallel(n, threads, [&](int a, int b) {
            for (int i = a; i < b; ++i) {
                _index[i] = i;
                for (int k = 0; k < 3; ++k) {
                    box[i].add(tris[i].v[k]);
                }
            }
        });
        _nodes.resize( (size_t)n * 2 );
        _used = 1;
        _spare = std::max(0, threads - 1);
        split(0, 0, n, box);
        _nodes.resize(_used);
        // triangles in leaf order, as the intersection test wants them
        _leaf.resize(n);
        parallel(n, threads, [&](int a, int b) {
            for (int i = a; i < b; ++i) {
                const Triangle& t = tris[_index[i]];
                for (int c = 0; c < 3; ++c) {
                    _leaf[i].o[c] = t.v[0][c];
                    _leaf[i].e1[c] = t.v[1][c] - t.v[0][c];
                    _leaf[i].e2[c] = t.v[2][c] - t.v[0][c];
                }
            }
        });
    }

    bool empty() const { return _nodes.empty(); }

    // closest hit between tmin and hit->t
    bool closest(const float* o, const float* d, float tmin, Hit* hit) const { return traverse<false>(o, d, tmin, hit); }

    // anything between tmin and tmax ?
    bool any(const float* o, const float* d, float tmin, float tmax) const
    {
        Hit h;
        h.t = tmax;

        return traverse<true>(o, d, tmin, &h);
    }

private:
    struct Box
    {
        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };

        void add(const float* p)
        {
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], p[c]);
                hi[c] = std::max(hi[c], p[c]);
            }
        }

        void add(const Box& b)
        {
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], b.lo[c]);
                hi[c] = std::max(hi[c], b.hi[c]);
            }
        }

        float area() const
        {
            const float x = hi[0] - lo[0], y = hi[1] - lo[1], z = hi[2] - lo[2];

            return x < 0.f ? 0.f : x * y + y * z + z * x;
        }

        float centre(int c) const { return 0.5f * (lo[c] + hi[c]); }
    };

    struct Node
    {
        float lo[3];
        int first; // inner: left child (right = first + 1); leaf: first triangle
        float hi[3];
        int count; // 0: inner node
    };

    struct LeafTri { float o[3], e1[3], e2[3]; };

    template <typename F>
    static void parallel(int n, int threads, const F& f)
    {
        const int t = std::max( 1, std::min(threads, n / 4096) );
        std::vector<std::thread> pool;
        for (int i = 1; i < t; ++i) {
            pool.emplace_back( f, (int)( (long long)n * i / t ), (int)( (long long)n * (i + 1) / t ) );
        }
        f( 0, (int)( (long long)n / t ) );
        for (std::thread& th : pool) {
            th.join();
        }
    }

    void split(int node, int a, int b, const std::vector<Box>& box)
    {
        Box all, mid;
        for (int i = a; i < b; ++i) {
            const Box& q = box[_index[i]];
            all.add(q);
            const float c[3] = { q.centre(0), q.centre(1), q.centre(2) };
            mid.add(c);
        }
        Node& nd = _nodes[node];
        for (int c = 0; c < 3; ++c) {
            nd.lo[c] = all.lo[c];
            nd.hi[c] = all.hi[c];
        }
        const int n = b - a;
        nd.first = a;
        nd.count = n;
        if (n <= 2) {
            return;
        }
        // best of 16 planes on each axis
        const int B = 16;
        float best = (float)n * all.area();
        int axis = -1, plane = 0;
        for (int c = 0; c < 3; ++c) {
            const float w = mid.hi[c] - mid.lo[c];
            if ( !(w > 0.f) ) {
                continue;
            }
            Box bins[B];
            int cnt[B] = {};
            const float k = B * 0.9999f / w;
            for (int i = a; i < b; ++i) {
                const Box& q = box[_index[i]];
                const int j = std::max( 0, std::min( B - 1, (int)( (q.centre(c) - mid.lo[c]) * k ) ) );
                bins[j].add(q);
                ++cnt[j];
            }
            float right[B];
            Box acc;
            int m = 0;
            for (int j = B - 1; j > 0; --j) {
                acc.add(bins[j]);
                m += cnt[j];
                right[j] = m * acc.area();
            }
            acc = Box();
            m = 0;
            for (int j = 0; j < B - 1; ++j) {
                acc.add(bins[j]);
                m += cnt[j];
                const float cost = 0.5f * all.area() + m * acc.area() + right[j + 1];
                if ( (m > 0) && (m < n) && (cost < best) ) {
                    best = cost;
                    axis = c;
                    plane = j;
                }
            }
        }
        int cut;
        if (axis >= 0) {
            const float k = B * 0.9999f / (mid.hi[axis] - mid.lo[axis]);
            int* p = std::partition(_index.data() + a, _index.data() + b, [&](int i) {
                return std::max( 0, std::min( B - 1, (int)( (box[i].centre(axis) - mid.lo[axis]) * k ) ) ) <= plane;
            });
            cut = (int)( p - _index.data() );
        } else if (n > 8) {
            cut = a + n / 2; // all in the same place: cut the list
        } else {
            return;
        }
        if ( (cut == a) || (cut == b) ) {
            if (n <= 8) {
                return;
            }
            cut = a + n / 2;
        }
        const int child = _used.fetch_add(2);
        nd.first = child;
        nd.count = 0;
        if ( (n > 20000) && (_spare.fetch_sub(1) > 0) ) {
            std::thread other([&, child, a, cut]() { split(child, a, cut, box); });
            split(child + 1, cut, b, box);
            other.join();
            ++_spare;
        } else {
            if (n > 20000) {
                ++_spare;
            }
            split(child, a, cut, box);
            split(child + 1, cut, b, box);
        }
    }

    static float enter(const Node& n, const float* o, const float* inv, float tmin, float tmax)
    {
        for (int c = 0; c < 3; ++c) {
            const float a = (n.lo[c] - o[c]) * inv[c], b = (n.hi[c] - o[c]) * inv[c];
            tmin = std::max( tmin, std::min(a, b) );
            tmax = std::min( tmax, std::max(a, b) * 1.0000004f );
        }

        return tmin <= tmax ? tmin : 1e30f;
    }

    template <bool ANY>
    bool traverse(const float* o, const float* d, float tmin, Hit* hit) const
    {
        if ( _nodes.empty() ) {
            return false;
        }
        float inv[3];
        for (int c = 0; c < 3; ++c) {
            inv[c] = 1.f / (std::fabs(d[c]) > 1e-20f ? d[c] : (d[c] < 0.f ? -1e-20f : 1e-20f) );
        }
        struct Entry { int node; float t; };
        Entry stack[96];
        int top = 0;
        int node = 0;
        bool found = false;
        if (enter(_nodes[0], o, inv, tmin, hit->t) >= 1e30f) {
            return false;
        }
        for (;;) {
            const Node& n = _nodes[node];
            if (n.count > 0) {
                for (int i = n.first; i < n.first + n.count; ++i) {
                    const LeafTri& t = _leaf[i];
                    const float px = d[1] * t.e2[2] - d[2] * t.e2[1], py = d[2] * t.e2[0] - d[0] * t.e2[2], pz = d[0] * t.e2[1] - d[1] * t.e2[0];
                    const float det = t.e1[0] * px + t.e1[1] * py + t.e1[2] * pz;
                    if (det == 0.f) {
                        continue;
                    }
                    const float id = 1.f / det;
                    const float sx = o[0] - t.o[0], sy = o[1] - t.o[1], sz = o[2] - t.o[2];
                    const float u = (sx * px + sy * py + sz * pz) * id;
                    if ( !(u >= -1e-6f && u <= 1.000001f) ) {
                        continue;
                    }
                    const float qx = sy * t.e1[2] - sz * t.e1[1], qy = sz * t.e1[0] - sx * t.e1[2], qz = sx * t.e1[1] - sy * t.e1[0];
                    const float v = (d[0] * qx + d[1] * qy + d[2] * qz) * id;
                    if ( !(v >= -1e-6f && u + v <= 1.000001f) ) {
                        continue;
                    }
                    const float dist = (t.e2[0] * qx + t.e2[1] * qy + t.e2[2] * qz) * id;
                    if ( (dist > tmin) && (dist < hit->t) ) {
                        hit->t = dist;
                        hit->tri = _index[i];
                        hit->b1 = u;
                        hit->b2 = v;
                        found = true;
                        if (ANY) {
                            return true;
                        }
                    }
                }
            } else {
                const int l = n.first, r = n.first + 1;
                const float tl = enter(_nodes[l], o, inv, tmin, hit->t), tr = enter(_nodes[r], o, inv, tmin, hit->t);
                const bool hl = tl < 1e30f, hr = tr < 1e30f;
                if (hl && hr) {
                    if (top < 95) {
                        stack[top].node = tl <= tr ? r : l;
                        stack[top].t = std::max(tl, tr);
                        ++top;
                    }
                    node = tl <= tr ? l : r;
                    continue;
                } else if (hl || hr) {
                    node = hl ? l : r;
                    continue;
                }
            }
            do {
                if (top == 0) {
                    return found;
                }
                --top;
            } while (stack[top].t >= hit->t);
            node = stack[top].node;
        }
    }

    std::vector<Node> _nodes;
    std::vector<int> _index;
    std::vector<LeafTri> _leaf;
    std::atomic<int> _used{0};
    std::atomic<int> _spare{0};
};
} // namespace Solv3D

#endif // SOLVFX_SOLVBVH_H
