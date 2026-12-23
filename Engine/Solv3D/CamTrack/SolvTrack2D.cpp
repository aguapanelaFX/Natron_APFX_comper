/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvTrack2D.h"

#include <cmath>
#include <algorithm>
#include <thread>
#include <sstream>
#include <cstring>
#include <condition_variable>
#include <mutex>
#include <unordered_map>

namespace SolvTrack {

// ================================================================ helpers

void parallelFor(int n, const std::function<void (int)>& fn, int minItems)
{
    if (n <= 0) {
        return;
    }
    int nt = (int)std::thread::hardware_concurrency();
    if (nt < 1) {
        nt = 1;
    }
    nt = std::min(nt, n);
    if (nt == 1 || n < minItems) {
        for (int i = 0; i < n; ++i) {
            fn(i);
        }
        return;
    }
    std::atomic<int> next(0);
    std::vector<std::thread> pool;
    pool.reserve(nt);
    for (int t = 0; t < nt; ++t) {
        pool.emplace_back([&]() {
            for (;;) {
                int i = next.fetch_add(1);
                if (i >= n) {
                    break;
                }
                fn(i);
            }
        });
    }
    for (std::thread& th : pool) {
        th.join();
    }
}

float sample(const Image& img, float x, float y)
{
    float u = x - 0.5f, v = y - 0.5f;
    if (u < 0) u = 0;
    if (v < 0) v = 0;
    if (u > img.w - 1) u = (float)(img.w - 1);
    if (v > img.h - 1) v = (float)(img.h - 1);
    int x0 = (int)u, y0 = (int)v;
    int x1 = std::min(x0 + 1, img.w - 1), y1 = std::min(y0 + 1, img.h - 1);
    float fx = u - x0, fy = v - y0;
    const float* r0 = &img.px[(size_t)y0 * img.w];
    const float* r1 = &img.px[(size_t)y1 * img.w];
    float a = r0[x0] + (r0[x1] - r0[x0]) * fx;
    float b = r1[x0] + (r1[x1] - r1[x0]) * fx;
    return a + (b - a) * fy;
}

// separable [1 4 6 4 1]/16 blur, edges clamped
static Image blur5(const Image& src)
{
    const int w = src.w, h = src.h;
    Image tmp(w, h), dst(w, h);
    if (w < 5 || h < 5) {
        return src;
    }
    parallelFor((h + 31) / 32, [&](int c) {
        for (int y = c * 32; y < std::min(h, (c + 1) * 32); ++y) {
            // vertical, then horizontal on the finished row
            const float* r[5];
            for (int i = 0; i < 5; ++i) {
                r[i] = &src.px[(size_t)std::min(std::max(y + i - 2, 0), h - 1) * w];
            }
            float* t = &tmp.px[(size_t)y * w];
            for (int x = 0; x < w; ++x) {
                t[x] = (r[0][x] + r[4][x] + 4.f * (r[1][x] + r[3][x]) + 6.f * r[2][x]) * (1.f / 16);
            }
            float* d = &dst.px[(size_t)y * w];
            for (int x = 2; x < w - 2; ++x) {
                d[x] = (t[x - 2] + t[x + 2] + 4.f * (t[x - 1] + t[x + 1]) + 6.f * t[x]) * (1.f / 16);
            }
            const int edge[4] = { 0, 1, w - 2, w - 1 };
            for (int x : edge) {
                auto at = [&](int i) { return t[std::min(std::max(i, 0), w - 1)]; };
                d[x] = (at(x - 2) + at(x + 2) + 4.f * (at(x - 1) + at(x + 1)) + 6.f * t[x]) * (1.f / 16);
            }
        }
    }, 2);
    return dst;
}

void toTrackingSpace(Image* img)
{
    const int h = img->h, w = img->w;
    parallelFor((h + 31) / 32, [&](int c) {
        for (size_t i = (size_t)c * 32 * w; i < (size_t)std::min(h, (c + 1) * 32) * w; ++i) {
            const float v = img->px[i];
            if (!(v > 0.f)) {
                img->px[i] = 0.f;                       // negative, NaN
            } else if (v <= 1.f) {
                img->px[i] = std::sqrt(v);
            } else {
                img->px[i] = 1.f + 0.5f * std::log(std::min(v, 1e6f));
            }
        }
    }, 2);
}

std::shared_ptr<Pyramid> buildPyramid(const Image& grey, int nLevels, int frame)
{
    std::shared_ptr<Pyramid> p = std::make_shared<Pyramid>();
    p->frame = frame;
    if (grey.empty()) {
        return p;
    }
    nLevels = std::max(1, nLevels);
    p->levels.resize(nLevels);
    // light smoothing on level 0 keeps sub-pixel gradients stable on grain / noise
    p->levels[0].img = blur5(grey);
    for (int l = 1; l < nLevels; ++l) {
        const Image& prev = p->levels[l - 1].img;
        if (prev.w < 32 || prev.h < 32) {
            p->levels.resize(l);
            break;
        }
        // level 0 is already smooth: only the box average is needed on the way to level 1
        const Image b = l == 1 ? Image() : blur5(prev);
        const Image& s = l == 1 ? prev : b;
        Image d(prev.w / 2, prev.h / 2);
        for (int y = 0; y < d.h; ++y) {
            const float* r0 = &s.px[(size_t)(2 * y) * s.w];
            const float* r1 = r0 + s.w;
            float* o = &d.px[(size_t)y * d.w];
            for (int x = 0; x < d.w; ++x) {
                o[x] = 0.25f * (r0[2 * x] + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1]);
            }
        }
        p->levels[l].img = std::move(d);
    }
    return p;
}

int pyramidLevelsFor(const TrackSettings& s)
{
    int half = std::max(3, s.patternSize / 2);
    double need = std::max(1.0, (s.searchSize * 0.5) / half);
    int L = 1 + (int)std::ceil(std::log2(need)) + 1;
    return std::min(std::max(L, 2), 6);
}

// ================================================================ track set

int TrackSet::countOn(int frame) const
{
    int n = 0;
    for (const Track& t : tracks) {
        if (t.enabled && t.markers.count(frame)) {
            ++n;
        }
    }
    return n;
}

void TrackSet::removeShort(int minLength)
{
    tracks.erase(std::remove_if(tracks.begin(), tracks.end(), [&](const Track& t) {
        return t.type == eTrackAuto && t.length() < minLength;
    }), tracks.end());
}

std::string TrackSet::serialize() const
{
    std::ostringstream o;
    o.precision(9);
    o << "SOLVTRACK 1 " << width << " " << height << " " << nextId << " " << originX << " " << originY << "\n";
    for (const Track& t : tracks) {
        std::string nm = t.name;
        for (char& c : nm) {
            if (c == ' ' || c == '\n' || c == '\t') {
                c = '_';
            }
        }
        if (nm.empty()) {
            nm = "-";
        }
        o << "T " << t.id << " " << (int)t.type << " " << (int)t.mode << " " << (t.enabled ? 1 : 0) << " "
          << t.weight << " " << (t.solved ? 1 : 0) << " " << t.X << " " << t.Y << " " << t.Z << " "
          << t.rmsError << " " << nm << " " << t.markers.size() << "\n";
        for (const auto& m : t.markers) {
            o << m.first << " " << m.second.x << " " << m.second.y << " " << m.second.score << " "
              << (m.second.key ? 1 : 0) << "\n";
        }
    }
    return o.str();
}

bool TrackSet::deserialize(const std::string& s)
{
    tracks.clear();
    nextId = 1;
    if (s.empty()) {
        return true;
    }
    std::istringstream in(s);
    std::string magic;
    int ver = 0;
    in >> magic >> ver >> width >> height >> nextId >> originX >> originY;
    if (magic != "SOLVTRACK" || ver != 1) {
        tracks.clear();
        return false;
    }
    std::string tag;
    while (in >> tag) {
        if (tag != "T") {
            return false;
        }
        Track t;
        int type, mode, en, solved;
        size_t n;
        in >> t.id >> type >> mode >> en >> t.weight >> solved >> t.X >> t.Y >> t.Z >> t.rmsError >> t.name >> n;
        if (!in) {
            return false;
        }
        t.type = (TrackType)type;
        t.mode = (TrackMode)mode;
        t.enabled = en != 0;
        t.solved = solved != 0;
        if (t.name == "-") {
            t.name.clear();
        }
        for (size_t i = 0; i < n; ++i) {
            int f, key;
            Marker m;
            in >> f >> m.x >> m.y >> m.score >> key;
            m.key = key != 0;
            t.markers[f] = m;
        }
        if (!in) {
            return false;
        }
        nextId = std::max(nextId, t.id + 1);
        tracks.push_back(t);
    }
    return true;
}

// ================================================================ tracker

Tracker2D::Tracker2D(const TrackSettings& s)
    : _s(s)
{
    if (_s.patternSize % 2 == 0) {
        _s.patternSize += 1;
    }
    _s.patternSize = std::min(101, std::max(7, _s.patternSize));
    _half = _s.patternSize / 2;
    _levels = pyramidLevelsFor(_s);
    _fineAffine = _s.affine;
}

const float kOutside = -1e9f;

// patch of (2 half + 1)^2 samples around (cx, cy), warped by A; samples outside the image = kOutside
static void samplePatch(const Image& im, double cx, double cy, const double A[4], int half, float* out)
{
    const int side = 2 * half + 1;
    const double ex = half * (std::fabs(A[0]) + std::fabs(A[1])), ey = half * (std::fabs(A[2]) + std::fabs(A[3]));
    const bool inside = (cx - ex >= 0.5) && (cy - ey >= 0.5) && (cx + ex < im.w - 1.5) && (cy + ey < im.h - 1.5);
    if (inside && A[0] == 1 && A[1] == 0 && A[2] == 0 && A[3] == 1) {
        // plain shift: the same weights everywhere
        const double u = cx - half - 0.5, v = cy - half - 0.5;
        const int x0 = (int)u, y0 = (int)v;
        const float fx = (float)(u - x0), fy = (float)(v - y0);
        const float w00 = (1 - fx) * (1 - fy), w10 = fx * (1 - fy), w01 = (1 - fx) * fy, w11 = fx * fy;
        for (int y = 0; y < side; ++y) {
            const float* a = &im.px[(size_t)(y0 + y) * im.w + x0];
            const float* b = a + im.w;
            float* o = out + y * side;
            for (int x = 0; x < side; ++x) {
                o[x] = w00 * a[x] + w10 * a[x + 1] + w01 * b[x] + w11 * b[x + 1];
            }
        }
        return;
    }
    const float ax = (float)A[0], ay = (float)A[2];
    for (int y = 0; y < side; ++y) {
        const int dy = y - half;
        const float ux = (float)(cx - 0.5 + A[1] * dy - A[0] * half), uy = (float)(cy - 0.5 + A[3] * dy - A[2] * half);
        float* o = out + y * side;
        for (int x = 0; x < side; ++x) {
            const float u = ux + ax * x, v = uy + ay * x;
            if (!inside && !(u >= 0 && v >= 0 && u < im.w - 1 && v < im.h - 1)) {     // also NaN
                o[x] = kOutside;
                continue;
            }
            const int x0 = (int)u, y0 = (int)v;
            const float fx = u - x0, fy = v - y0;
            const float* p = &im.px[(size_t)y0 * im.w + x0];
            const float a = p[0] + (p[1] - p[0]) * fx, b = p[im.w] + (p[im.w + 1] - p[im.w]) * fx;
            o[x] = a + (b - a) * fy;
        }
    }
}

// inverse of a symmetric n x n matrix (n <= 8), Cholesky; false if singular
static bool invertSym(const double* H, int n, double* inv)
{
    double L[64] = { 0 };
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
            double s = H[i * n + j];
            for (int k = 0; k < j; ++k) {
                s -= L[i * 8 + k] * L[j * 8 + k];
            }
            if (i == j) {
                if (s <= 1e-9 * H[i * n + i] || s <= 1e-14) {
                    return false;
                }
                L[i * 8 + i] = std::sqrt(s);
            } else {
                L[i * 8 + j] = s / L[j * 8 + j];
            }
        }
    }
    for (int c = 0; c < n; ++c) {
        double z[8];
        for (int i = 0; i < n; ++i) {
            double s = i == c ? 1 : 0;
            for (int k = 0; k < i; ++k) {
                s -= L[i * 8 + k] * z[k];
            }
            z[i] = s / L[i * 8 + i];
        }
        for (int i = n - 1; i >= 0; --i) {
            for (int k = i + 1; k < n; ++k) {
                z[i] -= L[k * 8 + i] * z[k];
            }
            z[i] /= L[i * 8 + i];
            inv[i * n + c] = z[i];
        }
    }
    return true;
}

// values solved per pixel: shift x y, [4 affine], [gain, bias]. Affine terms use offsets / half.
static inline void rowTerms(const Tracker2D::KeyLevel& K, int half, int k, int dx, int dy, bool affine, bool gain, float* J)
{
    int j = 0;
    const float gx = K.gx[k], gy = K.gy[k];
    J[j++] = gx;
    J[j++] = gy;
    if (affine) {
        const float x = (float)dx / half, y = (float)dy / half;
        J[j++] = gx * x;
        J[j++] = gx * y;
        J[j++] = gy * x;
        J[j++] = gy * y;
    }
    if (gain) {
        J[j++] = K.T[k];
        J[j++] = 1.f;
    }
}

void Tracker2D::takeKey(State& st, const Pyramid& pyr, double x, double y, int maxLevels) const
{
    const int L = std::min((int)pyr.levels.size(), maxLevels), half = _half, side = 2 * half + 1, bside = side + 2;
    const double I2[4] = { 1, 0, 0, 1 };
    std::vector<float> big((size_t)bside * bside);
    st.key.resize(L);
    for (int l = 0; l < L; ++l) {
        KeyLevel& K = st.key[l];
        const double sc = std::ldexp(1.0, -l);
        K.n = 0;
        samplePatch(pyr.levels[l].img, x * sc, y * sc, I2, half + 1, big.data());
        K.T.resize((size_t)side * side);
        K.gx.resize(K.T.size());
        K.gy.resize(K.T.size());
        bool out = false;
        double mean = 0;
        for (int v = 0; v < side; ++v) {
            const float* r = &big[(size_t)(v + 1) * bside + 1];
            for (int u = 0; u < side; ++u) {
                const size_t k = (size_t)v * side + u;
                out = out || r[u - 1] == kOutside || r[u + 1] == kOutside || r[u - bside] == kOutside || r[u + bside] == kOutside;
                K.T[k] = r[u];
                K.gx[k] = 0.5f * (r[u + 1] - r[u - 1]);
                K.gy[k] = 0.5f * (r[u + bside] - r[u - bside]);
                mean += r[u];
            }
        }
        if (out) {
            continue;       // too close to the edge on this level
        }
        K.mean = (float)(mean / K.T.size());
        for (float& t : K.T) {
            t -= K.mean;
        }
        const bool affine = (l == 0) && _fineAffine;
        const int n = 2 + (affine ? 4 : 0) + (_s.gain ? 2 : 0);
        float H[64] = { 0 }, J[8];
        int k = 0;
        for (int dy = -half; dy <= half; ++dy) {
            for (int dx = -half; dx <= half; ++dx, ++k) {
                rowTerms(K, half, k, dx, dy, affine, _s.gain, J);
                for (int a = 0; a < n; ++a) {
                    for (int b = 0; b <= a; ++b) {
                        H[a * n + b] += J[a] * J[b];
                    }
                }
            }
        }
        double Hd[64];
        for (int a = 0; a < n; ++a) {
            for (int b = 0; b <= a; ++b) {
                Hd[a * n + b] = Hd[b * n + a] = H[a * n + b];
            }
        }
        for (int a = 0; a < n; ++a) {
            Hd[a * n + a] = Hd[a * n + a] * (1 + 1e-5) + 1e-9;
        }
        if (invertSym(Hd, n, K.inv)) {
            K.n = n;
        }
    }
    st.keyX = x;
    st.keyY = y;
    st.x = x;
    st.y = y;
    st.a11 = 1;
    st.a12 = 0;
    st.a21 = 0;
    st.a22 = 1;
}

// inverse compositional alignment of the key on one level; score = match (ZNCC) of the last step
static bool alignLevel(const Image& im, const Tracker2D::KeyLevel& K, int half, double& cx, double& cy, double A[4],
                       bool affine, bool gain, int maxIter, float* score)
{
    if (K.n == 0) {
        return false;
    }
    const int side = 2 * half + 1, N = side * side, n = K.n;
    float I[101 * 101 + 1], R[101 * 101 + 1];
    double g = 1, b = K.mean, sigma = -1;
    double lastStep = 1e9;
    for (int it = 0; it < maxIter; ++it) {
        samplePatch(im, cx, cy, A, half, I);
        if (it == 0 && gain) {
            // starting gain / bias from the two patches
            double sI = 0, sT = 0, sTT = 0, sIT = 0;
            int m = 0;
            for (int k = 0; k < N; ++k) {
                if (I[k] != kOutside) {
                    sI += I[k];
                    sT += K.T[k];
                    sTT += (double)K.T[k] * K.T[k];
                    sIT += (double)I[k] * K.T[k];
                    ++m;
                }
            }
            if (m < N / 3) {
                return false;
            }
            const double vt = sTT - sT * sT / m;
            g = vt > 1e-12 ? (sIT - sI * sT / m) / vt : 1;
            g = std::min(std::max(g, 0.3), 3.);     // far from the match the fit means nothing
            b = (sI - g * sT) / m;
        }
        const float fg = (float)g, fb = (float)b;
        double sum = 0;
        int m = 0;
        for (int k = 0; k < N; ++k) {
            const bool ok = I[k] != kOutside;
            R[k] = ok ? I[k] - fg * K.T[k] - fb : 0.f;
            sum += std::fabs(R[k]);
            m += ok;
        }
        if (m < N / 3) {
            return false;
        }
        sigma = 1.2533 * sum / m;                   // noise + mismatch level
        const float lim = (float)std::max(1e-4, 1.6 * sigma);
        double q[8] = { 0 };
        for (int y = 0; y < side; ++y) {
            // sums per row: the affine terms are the shift terms times the offset
            float s0 = 0, s1 = 0, s0x = 0, s1x = 0, st = 0, sb = 0;
            const float* r = R + y * side;
            const float* gx = &K.gx[(size_t)y * side];
            const float* gy = &K.gy[(size_t)y * side];
            const float* T = &K.T[(size_t)y * side];
            for (int x = 0; x < side; ++x) {
                const float w = std::min(lim, std::max(-lim, r[x]));   // Huber
                s0 += w * gx[x];
                s1 += w * gy[x];
                s0x += w * gx[x] * (x - half);
                s1x += w * gy[x] * (x - half);
                st += w * T[x];
                sb += w;
            }
            int j = 0;
            q[j++] += s0;
            q[j++] += s1;
            if (affine) {
                const double dy = (double)(y - half) / half;
                q[j++] += s0x / half;
                q[j++] += s0 * dy;
                q[j++] += s1x / half;
                q[j++] += s1 * dy;
            }
            if (gain) {
                q[j++] += st;
                q[j++] += sb;
            }
        }
        double d[8];
        for (int i = 0; i < n; ++i) {
            d[i] = 0;
            for (int j = 0; j < n; ++j) {
                d[i] += K.inv[i * n + j] * q[j];
            }
        }
        const double ig = 1 / std::max(0.1, g);
        double tx = d[0] * ig, ty = d[1] * ig;
        double D[4] = { 0, 0, 0, 0 };
        if (affine) {
            for (int i = 0; i < 4; ++i) {
                D[i] = d[2 + i] * ig / half;
            }
        }
        if (gain) {
            g = std::min(std::max(g + d[n - 2], 0.1), 10.);
            b += d[n - 1];
        }
        const double len = std::hypot(tx, ty);
        if (len > half) {
            const double s = half / len;
            tx *= s;
            ty *= s;
            for (double& v : D) {
                v *= s;
            }
        }
        // W <- W o (1 + D, t)^-1
        const double a = 1 + D[0], bb = D[1], c = D[2], e = 1 + D[3], det = a * e - bb * c;
        if (!(det > 0.3 && det < 3)) {
            return false;
        }
        const double i0 = e / det, i1 = -bb / det, i2 = -c / det, i3 = a / det;
        const double n0 = A[0] * i0 + A[1] * i2, n1 = A[0] * i1 + A[1] * i3, n2 = A[2] * i0 + A[3] * i2, n3 = A[2] * i1 + A[3] * i3;
        A[0] = n0;
        A[1] = n1;
        A[2] = n2;
        A[3] = n3;
        cx -= A[0] * tx + A[1] * ty;
        cy -= A[2] * tx + A[3] * ty;
        const double step = len + (std::fabs(D[0]) + std::fabs(D[1]) + std::fabs(D[2]) + std::fabs(D[3])) * half;
        if (step < 0.004 || (it > 6 && step > 0.95 * lastStep && step < 0.03)) {
            break;
        }
        lastStep = step;
    }
    const double det = A[0] * A[3] - A[1] * A[2];
    if (!(det > 0.25 && det < 4.0) || !std::isfinite(cx) || !std::isfinite(cy)) {
        return false;
    }
    if (score) {
        samplePatch(im, cx, cy, A, half, I);
        double sI = 0, sII = 0, sIT = 0, sT = 0, sTT = 0;
        int m = 0;
        for (int k = 0; k < N; ++k) {
            if (I[k] == kOutside) {
                continue;
            }
            const double v = I[k] - b, t = K.T[k];
            sI += v;
            sII += v * v;
            sT += t;
            sTT += t * t;
            sIT += v * t;
            ++m;
        }
        const double vi = sII - sI * sI / std::max(1, m), vt = sTT - sT * sT / std::max(1, m);
        *score = (m < N / 2 || vi <= 1e-10 || vt <= 1e-10) ? 0.f : (float)((sIT - sI * sT / m) / std::sqrt(vi * vt));
    }
    return true;
}

// intensity-weighted centroid of a round marker (bright or dark)
static bool markerCentroid(const PyramidLevel& lv, int half, bool bright, double& x, double& y)
{
    for (int it = 0; it < 3; ++it) {
        double mean = 0;
        int n = 0;
        for (int dy = -half; dy <= half; ++dy) {
            for (int dx = -half; dx <= half; ++dx) {
                mean += sample(lv.img, (float)(x + dx), (float)(y + dy));
                ++n;
            }
        }
        mean /= n;
        double sw = 0, sx = 0, sy = 0;
        for (int dy = -half; dy <= half; ++dy) {
            for (int dx = -half; dx <= half; ++dx) {
                if (dx * dx + dy * dy > half * half) {
                    continue;
                }
                double v = sample(lv.img, (float)(x + dx), (float)(y + dy)) - mean;
                double w = bright ? v : -v;
                if (w <= 0) {
                    continue;
                }
                sw += w;
                sx += w * dx;
                sy += w * dy;
            }
        }
        if (sw < 1e-6) {
            return false;
        }
        x += sx / sw;
        y += sy / sw;
    }
    return true;
}

float Tracker2D::step(State& st, const Pyramid& pyr) const
{
    const int L = std::min((int)pyr.levels.size(), (int)st.key.size());
    if (L <= 0) {
        return -1.f;
    }
    double px = st.x + st.vx, py = st.y + st.vy;     // constant-velocity prediction
    double A[4] = { st.a11, st.a12, st.a21, st.a22 };
    float score = -1.f;
    for (int l = L - 1; l >= 0; --l) {
        const double sc = std::ldexp(1.0, -l);
        double cx = px * sc, cy = py * sc;
        double Al[4] = { A[0], A[1], A[2], A[3] };
        const bool fine = l == 0;
        const bool affine = fine && _fineAffine;
        if (alignLevel(pyr.levels[l].img, st.key[l], _half, cx, cy, Al, affine, _s.gain, fine ? 25 : 8, fine ? &score : nullptr)) {
            px = cx / sc;
            py = cy / sc;
            if (affine) {
                std::copy(Al, Al + 4, A);
            }
        } else if (fine) {
            return -1.f;
        }
        // (a coarse level can fail on flat areas or near the edge: the prediction is kept)
    }
    const Image& im0 = pyr.levels[0].img;
    const double ext = _half * std::max(std::fabs(A[0]) + std::fabs(A[1]), std::fabs(A[2]) + std::fabs(A[3])) + 1;
    if (px < ext || py < ext || px > im0.w - ext || py > im0.h - ext) {
        return -1.f;
    }
    if (st.mode != eModePattern) {
        double mx = px, my = py;
        if (markerCentroid(pyr.levels[0], _half, st.mode == eModeMarkerBright, mx, my)) {
            if (std::hypot(mx - px, my - py) < _half) {
                px = mx;
                py = my;
            }
        }
    }
    st.vx = px - st.x;
    st.vy = py - st.y;
    st.x = px;
    st.y = py;
    st.a11 = A[0];
    st.a12 = A[1];
    st.a21 = A[2];
    st.a22 = A[3];
    return score;
}

float Tracker2D::backCheck(const Pyramid& prev, const Pyramid& cur, double px, double py,
                           double cx, double cy) const
{
    // translation-only back step is enough for a one-frame check
    Tracker2D t(_s);
    t._fineAffine = false;
    State b;
    t.takeKey(b, cur, cx, cy);
    const float sc = t.step(b, prev);
    if (sc < 0) {
        return 1e9f;
    }
    return (float)std::hypot(b.x - px, b.y - py);
}

std::vector<std::pair<float, float> > Tracker2D::detect(const Pyramid& pyr, int frame,
                                                        const std::vector<std::pair<float, float> >& existing,
                                                        int wanted, const MaskFn& mask) const
{
    std::vector<std::pair<float, float> > out;
    if (pyr.levels.empty() || wanted <= 0) {
        return out;
    }
    // detect on level 1 for big plates (speed): the tracker takes its key at the exact position anyway
    int lvl = (pyr.levels[0].img.w > 1600 && pyr.levels.size() > 1) ? 1 : 0;
    const Image& im = pyr.levels[lvl].img;
    const double up = std::ldexp(1.0, lvl);
    const int w = im.w, h = im.h;
    if (w < 16 || h < 16) {
        return out;
    }
    // structure tensor min eigenvalue, 5x5 window
    Image sxx(w, h), syy(w, h), sxy(w, h);
    parallelFor((h + 31) / 32, [&](int c) {
        for (int y = std::max(1, c * 32); y < std::min(h - 1, (c + 1) * 32); ++y) {
            const float* r = &im.px[(size_t)y * w];
            const size_t o = (size_t)y * w;
            for (int x = 1; x < w - 1; ++x) {
                const float a = 0.5f * (r[x + 1] - r[x - 1]), b = 0.5f * (r[x + w] - r[x - w]);
                sxx.px[o + x] = a * a;
                syy.px[o + x] = b * b;
                sxy.px[o + x] = a * b;
            }
        }
    }, 2);
    sxx = blur5(sxx);
    syy = blur5(syy);
    sxy = blur5(sxy);
    Image resp(w, h);
    for (size_t i = 0; i < resp.px.size(); ++i) {
        const float a = sxx.px[i], c = syy.px[i], b = sxy.px[i];
        resp.px[i] = 0.5f * (a + c) - std::sqrt(0.25f * (a - c) * (a - c) + b * b);
    }
    // thresholds: relative to the frame, and to each cell (adaptive)
    const int gcx = std::max(1, _s.gridCells);
    const int gcy = std::max(1, (int)std::round(gcx * (double)h / w));
    std::vector<float> cellMax((size_t)gcx * gcy, 0.f);
    for (int y = 0; y < h; ++y) {
        float* cm = &cellMax[(size_t)(y * gcy / h) * gcx];
        for (int x = 0; x < w; ++x) {
            float& m = cm[x * gcx / w];
            m = std::max(m, resp.at(x, y));
        }
    }
    // one burnt-in label or highlight must not set the level of the whole frame
    std::vector<float> sorted = cellMax;
    std::sort(sorted.begin(), sorted.end());
    const float maxR = sorted[(size_t)((sorted.size() - 1) * 0.9)];
    if (sorted.back() <= 0) {
        return out;
    }
    const float ad = std::min(1.f, std::max(0.f, _s.adaptive)), t2 = _s.detectionThreshold * _s.detectionThreshold;
    std::vector<float> thr(cellMax.size());
    for (size_t i = 0; i < thr.size(); ++i) {
        const float all = t2 * maxR, own = std::max(std::min(all, 4 * t2 * cellMax[i]), all * 0.02f);
        thr[i] = std::max(1e-8f, all + (own - all) * ad);
    }
    const int border = (int)std::ceil((_half + 3) / up);
    struct Cand { float r; int x, y; };
    std::vector<Cand> cands;
    for (int y = border; y < h - border; ++y) {
        for (int x = border; x < w - border; ++x) {
            float r = resp.at(x, y);
            if (r < thr[(size_t)(y * gcy / h) * gcx + x * gcx / w]) {
                continue;
            }
            bool peak = true;
            for (int j = -1; j <= 1 && peak; ++j) {
                for (int i = -1; i <= 1; ++i) {
                    if ((i || j) && resp.at(x + i, y + j) > r) {
                        peak = false;
                        break;
                    }
                }
            }
            if (peak) {
                cands.push_back({ r, x, y });
            }
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.r > b.r; });

    const int W0 = pyr.levels[0].img.w, H0 = pyr.levels[0].img.h;
    const double minD = std::max(3.0, (double)_s.minSeparation * W0);
    // spatial hash for separation
    const double cell = minD;
    const int hw = (int)(W0 / cell) + 1, hh = (int)(H0 / cell) + 1;
    std::vector<std::vector<std::pair<float, float> > > hash((size_t)hw * hh);
    auto put = [&](float x, float y) {
        int cx = std::min(std::max((int)(x / cell), 0), hw - 1);
        int cy = std::min(std::max((int)(y / cell), 0), hh - 1);
        hash[(size_t)cy * hw + cx].push_back(std::make_pair(x, y));
    };
    auto tooClose = [&](float x, float y) {
        int cx = (int)(x / cell), cy = (int)(y / cell);
        for (int j = cy - 1; j <= cy + 1; ++j) {
            for (int i = cx - 1; i <= cx + 1; ++i) {
                if (i < 0 || j < 0 || i >= hw || j >= hh) {
                    continue;
                }
                for (const auto& p : hash[(size_t)j * hw + i]) {
                    if ((p.first - x) * (p.first - x) + (p.second - y) * (p.second - y) < minD * minD) {
                        return true;
                    }
                }
            }
        }
        return false;
    };
    for (const auto& p : existing) {
        put(p.first, p.second);
    }
    // grid quota so features cover the whole frame
    std::vector<int> occ((size_t)gcx * gcy, 0);
    for (const auto& p : existing) {
        int i = std::min(gcx - 1, std::max(0, (int)(p.first * gcx / W0)));
        int j = std::min(gcy - 1, std::max(0, (int)(p.second * gcy / H0)));
        occ[(size_t)j * gcx + i]++;
    }
    const int total = wanted + (int)existing.size();
    // adaptive 1: the same number everywhere; 0: up to 4 times more in busy cells
    const int quota = std::max(1, (int)std::ceil(total * (1 + 3 * (1 - ad)) / (gcx * gcy)));
    std::vector<char> used(cands.size(), 0);
    for (int pass = 0; pass < 2 && (int)out.size() < wanted; ++pass) {
        for (size_t c = 0; c < cands.size() && (int)out.size() < wanted; ++c) {
            if (used[c]) {
                continue;
            }
            float x = (float)((cands[c].x + 0.5) * up), y = (float)((cands[c].y + 0.5) * up);
            int i = std::min(gcx - 1, (int)(x * gcx / W0)), j = std::min(gcy - 1, (int)(y * gcy / H0));
            if (pass == 0 && occ[(size_t)j * gcx + i] >= quota) {
                continue;
            }
            used[c] = 1;
            if (tooClose(x, y)) {
                continue;
            }
            if (mask && mask(frame, x, y)) {
                continue;
            }
            out.push_back(std::make_pair(x, y));
            put(x, y);
            occ[(size_t)j * gcx + i]++;
        }
    }
    return out;
}

// ================================================================ frames

namespace {

// frames in order, read and prepared one ahead on their own thread while the current one is tracked.
// Keeps a compact copy (16 bit) of what was read for the later passes, within a memory budget.
class FrameStore
{
public:
    FrameStore(const FrameFn& f, const MaskFn& m, int levels, size_t cacheBytes)
        : _fn(f), _mask(m), _levels(levels), _budget(cacheBytes)
    {
        _th = std::thread([this]() { run(); });
    }

    ~FrameStore()
    {
        {
            std::lock_guard<std::mutex> g(_m);
            _quit = true;
        }
        _cv.notify_all();
        _th.join();
    }

    struct Frame
    {
        std::shared_ptr<Pyramid> pyr;       // null = frame not available
        std::shared_ptr<std::vector<unsigned char> > mask;
        int mw = 0;
        bool masked(double x, double y) const
        {
            if (!mask) {
                return false;
            }
            const int mh = (int)mask->size() / mw;
            const int i = std::min(std::max((int)(x / 4), 0), mw - 1), j = std::min(std::max((int)(y / 4), 0), mh - 1);
            return (*mask)[(size_t)j * mw + i] != 0;
        }
    };

    // next = frame that will be asked for after this one (read ahead)
    Frame get(int frame, int next)
    {
        std::unique_lock<std::mutex> g(_m);
        if (!_ready.count(frame)) {
            _want.assign(1, frame);
        }
        _cv.notify_all();
        _cv.wait(g, [&]() { return _ready.count(frame) != 0; });
        const Frame f = _ready[frame];
        _ready.clear();
        _want.assign(1, next);
        _cv.notify_all();
        return f;
    }

private:
    struct Packed
    {
        int w = 0, h = 0;
        float lo = 0, range = 1;
        std::vector<unsigned short> px;
        std::shared_ptr<std::vector<unsigned char> > mask;
        int mw = 0;
    };

    void run()
    {
        for (;;) {
            int f;
            {
                std::unique_lock<std::mutex> g(_m);
                _cv.wait(g, [&]() { return _quit || !_want.empty(); });
                if (_quit) {
                    return;
                }
                f = _want.front();
                _want.clear();
                if (f == kNone || _ready.count(f)) {
                    continue;
                }
            }
            const Frame r = load(f);
            {
                std::lock_guard<std::mutex> g(_m);
                _ready[f] = r;
            }
            _cv.notify_all();
        }
    }

    Frame load(int f)
    {
        Frame r;
        Image grey;
        const auto it = _cache.find(f);
        if (it != _cache.end()) {
            const Packed& p = it->second;
            grey = Image(p.w, p.h);
            const float k = p.range / 65535.f;
            for (size_t i = 0; i < p.px.size(); ++i) {
                grey.px[i] = p.lo + k * p.px[i];
            }
            r.mask = p.mask;
            r.mw = p.mw;
        } else {
            if (!_fn(f, &grey) || grey.empty()) {
                return r;
            }
            if (_mask) {
                // the mask at a quarter of the size
                r.mw = (grey.w + 3) / 4;
                const int mh = (grey.h + 3) / 4;
                r.mask = std::make_shared<std::vector<unsigned char> >((size_t)r.mw * mh);
                for (int y = 0; y < mh; ++y) {
                    for (int x = 0; x < r.mw; ++x) {
                        (*r.mask)[(size_t)y * r.mw + x] = _mask(f, std::min(x * 4 + 2., grey.w - 1.), std::min(y * 4 + 2., grey.h - 1.));
                    }
                }
            }
            const size_t bytes = grey.px.size() * sizeof(unsigned short);
            if (_used + bytes <= _budget) {
                _used += bytes;
                Packed& p = _cache[f];
                p.w = grey.w;
                p.h = grey.h;
                p.mask = r.mask;
                p.mw = r.mw;
                const auto mm = std::minmax_element(grey.px.begin(), grey.px.end());
                p.lo = *mm.first;
                p.range = std::max(1e-6f, *mm.second - p.lo);
                p.px.resize(grey.px.size());
                const float k = 65535.f / p.range;
                for (size_t i = 0; i < p.px.size(); ++i) {
                    p.px[i] = (unsigned short)((grey.px[i] - p.lo) * k + 0.5f);
                }
            }
        }
        r.pyr = buildPyramid(grey, _levels, f);
        return r;
    }

public:
    enum { kNone = -2147483647 };

private:
    FrameFn _fn;
    MaskFn _mask;
    int _levels;
    size_t _budget, _used = 0;
    std::map<int, Packed> _cache;       // reading thread only
    std::map<int, Frame> _ready;
    std::vector<int> _want;
    bool _quit = false;
    std::mutex _m;
    std::condition_variable _cv;
    std::thread _th;
};

} // anonymous namespace

// ================================================================ drivers

bool Tracker2D::autoTrack(TrackSet& set, int first, int last, const FrameFn& frames,
                          const MaskFn& mask, const ProgressFn& progress)
{
    set.tracks.erase(std::remove_if(set.tracks.begin(), set.tracks.end(), [](const Track& t) {
        return t.type == eTrackAuto;
    }), set.tracks.end());
    if (last < first) {
        return false;
    }
    struct Live
    {
        int trackIndex = 0;
        State st;
        int other = -1, meets = 0;      // backward pass: older track it runs on top of
        double sx = 0, sy = 0, sxx = 0, syy = 0;
    };
    std::vector<Live> live;
    FrameStore store(frames, mask, _levels, _s.bothWays ? (size_t)std::max(0, _s.cacheMB) << 20 : 0);
    const int nFrames = last - first + 1;
    const double span = _s.bothWays ? 0.6 : 1.0;

    // one frame for all live tracks: marker positions, dead tracks out
    std::vector<float> scores;
    std::vector<char> rekey;
    auto advance = [&](const FrameStore::Frame& P, const FrameStore::Frame& C) {
        scores.assign(live.size(), -1.f);
        rekey.assign(live.size(), 0);
        parallelFor((int)live.size(), [&](int i) {
            Live& L = live[i];
            const double ox = L.st.x, oy = L.st.y;
            const float sc = step(L.st, *C.pyr);
            if (sc < _s.trackThreshold || C.masked(L.st.x, L.st.y)) {
                return;
            }
            if (_s.fbThreshold > 0 && backCheck(*P.pyr, *C.pyr, ox, oy, L.st.x, L.st.y) > _s.fbThreshold) {
                return;
            }
            scores[i] = sc;
            if (sc < _s.rekeyThreshold) {
                const double x = L.st.x, y = L.st.y, vx = L.st.vx, vy = L.st.vy;
                takeKey(L.st, *C.pyr, x, y);
                L.st.vx = vx;
                L.st.vy = vy;
                rekey[i] = 1;
            }
        });
    };
    auto markerOf = [&](size_t i) {
        Marker m;
        m.x = live[i].st.x;
        m.y = live[i].st.y;
        m.score = scores[i];
        m.key = rekey[i] != 0;
        return m;
    };

    // ---------------------------------------------------------------- forward
    FrameStore::Frame prev;
    for (int f = first; f <= last; ++f) {
        if (progress && !progress(span * (f - first) / nFrames, "tracking frame " + std::to_string(f))) {
            return false;
        }
        const FrameStore::Frame cur = store.get(f, f < last ? f + 1 : (int)FrameStore::kNone);
        if (!cur.pyr) {
            // missing frame: everything stops here, new features start after it
            live.clear();
            prev = FrameStore::Frame();
            continue;
        }
        if (set.width == 0) {
            set.width = cur.pyr->levels[0].img.w;
            set.height = cur.pyr->levels[0].img.h;
        }
        if (prev.pyr && !live.empty()) {
            advance(prev, cur);
            std::vector<Live> keep;
            keep.reserve(live.size());
            for (size_t i = 0; i < live.size(); ++i) {
                if (scores[i] >= 0) {
                    set.tracks[live[i].trackIndex].markers[f] = markerOf(i);
                    keep.push_back(std::move(live[i]));
                }
            }
            live.swap(keep);
        }
        // top up with new features where the frame is empty
        if ((int)live.size() < (int)(_s.numFeatures * 0.9) || !prev.pyr) {
            std::vector<std::pair<float, float> > existing;
            existing.reserve(live.size());
            for (const Live& L : live) {
                existing.push_back(std::make_pair((float)L.st.x, (float)L.st.y));
            }
            MaskFn m;
            if (cur.mask) {
                m = [&](int, double x, double y) { return cur.masked(x, y); };
            }
            const std::vector<std::pair<float, float> > nf = detect(*cur.pyr, f, existing, _s.numFeatures - (int)live.size(), m);
            const size_t base = live.size();
            for (const auto& p : nf) {
                Track& t = set.add(eTrackAuto);
                Marker mk;
                mk.x = p.first;
                mk.y = p.second;
                mk.score = 1.f;
                mk.key = true;
                t.markers[f] = mk;
                Live L;
                L.trackIndex = (int)set.tracks.size() - 1;
                live.push_back(std::move(L));
            }
            parallelFor((int)nf.size(), [&](int i) { takeKey(live[base + i].st, *cur.pyr, nf[i].first, nf[i].second); });
        }
        prev = cur;
    }

    // ---------------------------------------------------------------- backward: every track also grows
    // back from where it started; meeting an older track on several frames = the same point
    if (_s.bothWays && nFrames > 1) {
        live.clear();
        std::vector<char> dead(set.tracks.size(), 0);
        std::vector<std::vector<int> > startsAt(nFrames), on(nFrames);
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            const Track& t = set.tracks[i];
            if (t.type != eTrackAuto || t.markers.empty()) {
                continue;
            }
            if (t.length() >= 3) {
                startsAt[t.firstFrame() - first].push_back((int)i);
            }
            for (const auto& m : t.markers) {
                on[m.first - first].push_back((int)i);
            }
        }
        std::vector<int> origStart(set.tracks.size(), 0);
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            origStart[i] = set.tracks[i].firstFrame();
        }
        const double tol = 0.6 + 1.2 * _s.merge, maxDev = 0.12 + 0.3 * _s.merge;
        const int need = 6 - (int)std::floor(3 * std::min(1.f, std::max(0.f, _s.merge)) + 0.5);
        prev = FrameStore::Frame();
        for (int f = last; f >= first; --f) {
            if (progress && !progress(span + (1 - span) * (last - f) / nFrames, "tracking back, frame " + std::to_string(f))) {
                break;      // stopped: the forward tracks are complete, they stay
            }
            const FrameStore::Frame cur = store.get(f, f > first ? f - 1 : (int)FrameStore::kNone);
            if (!cur.pyr) {
                live.clear();
                prev = FrameStore::Frame();
                continue;
            }
            if (prev.pyr && !live.empty()) {
                advance(prev, cur);
                // forward tracks on this frame, by position
                const double cell = 8;
                std::unordered_map<long long, std::vector<int> > grid;
                auto keyOf = [&](double x, double y) { return (long long)std::floor(y / cell) * 100000 + (long long)std::floor(x / cell); };
                for (int j : on[f - first]) {
                    const Marker* m = dead[j] ? nullptr : set.tracks[j].at(f);
                    if (m) {
                        grid[keyOf(m->x, m->y)].push_back(j);
                    }
                }
                std::vector<Live> keep;
                keep.reserve(live.size());
                for (size_t i = 0; i < live.size(); ++i) {
                    if (scores[i] < 0) {
                        continue;
                    }
                    Live& L = live[i];
                    // nearest older track
                    int nearest = -1;
                    double nd = tol;
                    for (int gy = -1; gy <= 1; ++gy) {
                        for (int gx = -1; gx <= 1; ++gx) {
                            const auto it = grid.find(keyOf(L.st.x + gx * cell, L.st.y + gy * cell));
                            if (it == grid.end()) {
                                continue;
                            }
                            for (int j : it->second) {
                                const Marker* m = set.tracks[j].at(f);
                                const double d = std::hypot(m->x - L.st.x, m->y - L.st.y);
                                if (j != L.trackIndex && d < nd) {
                                    nd = d;
                                    nearest = j;
                                }
                            }
                        }
                    }
                    Track& t = set.tracks[L.trackIndex];
                    if (nearest >= 0) {
                        const Marker* m = set.tracks[nearest].at(f);
                        const double dx = L.st.x - m->x, dy = L.st.y - m->y;
                        if (nearest != L.other) {
                            L.other = nearest;
                            L.meets = 0;
                            L.sx = L.sy = L.sxx = L.syy = 0;
                        }
                        ++L.meets;
                        L.sx += dx;
                        L.sy += dy;
                        L.sxx += dx * dx;
                        L.syy += dy * dy;
                        if (L.meets >= need) {
                            const double n = L.meets, mx = L.sx / n, my = L.sy / n;
                            const double dev = std::sqrt(std::max(0., (L.sxx + L.syy) / n - mx * mx - my * my));
                            Track& o = set.tracks[nearest];
                            // joined only when the older one had ended before this one started: two tracks that
                            // lived side by side were two different points
                            if (_s.merge > 0 && dev < maxDev && o.lastFrame() < origStart[L.trackIndex]) {
                                for (const auto& mk : t.markers) {
                                    if (mk.first > f && (!o.markers.count(mk.first) || mk.first > o.lastFrame() - 2)) {
                                        Marker q = mk.second;
                                        q.x -= mx;      // both patterns are centred on their own corner
                                        q.y -= my;
                                        o.markers[mk.first] = q;
                                    }
                                }
                                dead[L.trackIndex] = 1;
                            } else {
                                // on top of another track: these markers would count twice
                                for (int k = 0; k < L.meets; ++k) {
                                    t.markers.erase(f + k);
                                }
                            }
                            continue;
                        }
                    } else {
                        L.other = -1;
                        L.meets = 0;
                    }
                    t.markers[f] = markerOf(i);
                    keep.push_back(std::move(L));
                }
                live.swap(keep);
            }
            const size_t base = live.size();
            for (int i : startsAt[f - first]) {
                if (!dead[i]) {
                    Live L;
                    L.trackIndex = i;
                    live.push_back(std::move(L));
                }
            }
            parallelFor((int)(live.size() - base), [&](int i) {
                Live& L = live[base + i];
                const Marker* m = set.tracks[L.trackIndex].at(f);
                takeKey(L.st, *cur.pyr, m->x, m->y);
            });
            prev = cur;
        }
        size_t w = 0;
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            if (!dead[i]) {
                if (w != i) {
                    set.tracks[w] = std::move(set.tracks[i]);
                }
                ++w;
            }
        }
        set.tracks.resize(w);
    }
    set.removeShort(_s.minLength);
    if (progress) {
        progress(1.0, "done");
    }
    return true;
}

bool Tracker2D::trackUser(TrackSet& set, const std::vector<int>& trackIds, int from, int to,
                          const FrameFn& frames, const ProgressFn& progress)
{
    struct Live { int trackIndex; State st; };
    std::vector<Live> live;
    const int dir = to >= from ? 1 : -1;
    const int n = std::abs(to - from);
    FrameStore store(frames, MaskFn(), _levels, 0);
    FrameStore::Frame cur = store.get(from, n > 0 ? from + dir : (int)FrameStore::kNone);
    if (!cur.pyr) {
        return false;
    }
    for (int id : trackIds) {
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            Track& t = set.tracks[i];
            if (t.id != id) {
                continue;
            }
            const Marker* m = t.at(from);
            if (!m) {
                break;
            }
            Live L;
            L.trackIndex = (int)i;
            L.st.mode = t.mode;
            takeKey(L.st, *cur.pyr, m->x, m->y);
            live.push_back(std::move(L));
            break;
        }
    }
    for (int k = 1; k <= n && !live.empty(); ++k) {
        int f = from + dir * k;
        if (progress && !progress((double)k / n, "tracking frame " + std::to_string(f))) {
            return false;
        }
        cur = store.get(f, k < n ? f + dir : (int)FrameStore::kNone);
        if (!cur.pyr) {
            break;
        }
        std::vector<Live> keep;
        for (size_t i = 0; i < live.size(); ++i) {
            Live& L = live[i];
            const float sc = step(L.st, *cur.pyr);
            if (sc < _s.trackThreshold) {
                continue;
            }
            Marker m;
            m.x = L.st.x;
            m.y = L.st.y;
            m.score = sc;
            if (sc < _s.rekeyThreshold) {
                const double vx = L.st.vx, vy = L.st.vy;
                takeKey(L.st, *cur.pyr, m.x, m.y);
                L.st.vx = vx;
                L.st.vy = vy;
                m.key = true;
            }
            set.tracks[L.trackIndex].markers[f] = m;
            keep.push_back(std::move(L));
        }
        live.swap(keep);
    }
    if (progress) {
        progress(1.0, "done");
    }
    return true;
}

bool Tracker2D::retrack(TrackSet& set, int first, int last, const FrameFn& frames, const MaskFn& mask, const PredictFn& predict,
                        double maxError, RetrackStats* stats, const ProgressFn& progress)
{
    *stats = RetrackStats();
    struct Item
    {
        int track = 0, ref = 0;
        State key, st;              // reference pattern, running state
        double dx = 0, dy = 0;      // last distance to the prediction
        bool lost = false;
        std::map<int, Marker> found;
    };
    std::vector<Item> items;
    std::vector<std::vector<int> > refAt(last - first + 1);
    for (size_t i = 0; i < set.tracks.size(); ++i) {
        const Track& t = set.tracks[i];
        if (t.type != eTrackAuto || !t.enabled || !t.solved) {
            continue;
        }
        // reference = the marker closest to its solved position around the middle of the track
        const int a = std::max(first, t.firstFrame()), b = std::min(last, t.lastFrame());
        double best = 1e18;
        int ref = 0;
        for (const auto& m : t.markers) {
            double x, y;
            if (m.first < a || m.first > b || !predict((int)i, m.first, &x, &y)) {
                continue;
            }
            const double mid = b > a ? std::fabs(m.first - 0.5 * (a + b)) / (b - a) : 0;
            const double c = std::hypot(m.second.x - x, m.second.y - y) + mid;
            if (c < best) {
                best = c;
                ref = m.first;
            }
        }
        if (best < maxError + 1) {
            Item it;
            it.track = (int)i;
            it.ref = ref;
            refAt[ref - first].push_back((int)items.size());
            items.push_back(std::move(it));
        }
    }
    if (items.empty()) {
        return false;
    }
    FrameStore store(frames, mask, std::min(_levels, 2), (size_t)std::max(0, _s.cacheMB) << 20);
    const int n = last - first + 1;
    // two sweeps: away from each reference forward, then backward
    for (int pass = 0; pass < 2; ++pass) {
        const int dir = pass == 0 ? 1 : -1;
        std::vector<int> active;
        for (int k = 0; k < n; ++k) {
            const int f = pass == 0 ? first + k : last - k;
            if (progress && !progress(0.5 * pass + 0.5 * k / n, "tracking with the solve, frame " + std::to_string(f))) {
                return false;
            }
            const FrameStore::Frame cur = store.get(f, k + 1 < n ? f + dir : (int)FrameStore::kNone);
            if (!cur.pyr) {
                continue;
            }
            const Image& im = cur.pyr->levels[0].img;
            parallelFor((int)active.size(), [&](int a) {
                Item& it = items[active[a]];
                double px, py;
                if (!predict(it.track, f, &px, &py) || !(px >= _half + 2 && py >= _half + 2 && px <= im.w - _half - 2 && py <= im.h - _half - 2) ||
                    cur.masked(px, py)) {
                    it.lost = true;
                    return;
                }
                State st = it.st;
                st.x = px + it.dx;
                st.y = py + it.dy;
                st.vx = st.vy = 0;
                const float sc = step(st, *cur.pyr);
                const double ex = st.x - px, ey = st.y - py;
                // a point found again after a gap must match better than one that was simply followed
                const float need = it.lost ? std::max(_s.trackThreshold, 0.85f) : _s.trackThreshold;
                if (sc < need || std::hypot(ex, ey) > maxError) {
                    it.lost = true;
                    return;
                }
                it.lost = false;
                it.st = std::move(st);
                it.dx = ex;
                it.dy = ey;
                Marker m;
                m.x = it.st.x;
                m.y = it.st.y;
                m.score = sc;
                if (sc < _s.rekeyThreshold) {
                    takeKey(it.st, *cur.pyr, m.x, m.y, 2);
                    m.key = true;
                }
                it.found[f] = m;
            });
            for (int i : refAt[f - first]) {
                Item& it = items[i];
                const Marker m = *set.tracks[it.track].at(f);
                if (pass == 0) {
                    takeKey(it.key, *cur.pyr, m.x, m.y, 2);
                    it.found[f] = m;
                    it.found[f].key = true;
                }
                it.st = it.key;
                it.lost = false;
                double px = m.x, py = m.y;
                if (!predict(it.track, f, &px, &py) || !std::isfinite(px) || !std::isfinite(py)) {
                    px = m.x;
                    py = m.y;
                }
                it.dx = m.x - px;
                it.dy = m.y - py;
                active.push_back(i);
            }
        }
    }
    for (Item& it : items) {
        Track& t = set.tracks[it.track];
        std::map<int, Marker> out;
        for (const auto& m : t.markers) {
            if (m.first < first || m.first > last) {
                out.insert(m);
                continue;
            }
            if (it.found.count(m.first)) {
                continue;
            }
            // not confirmed: kept only when it agrees with the solve
            double x, y;
            if (predict(it.track, m.first, &x, &y) && std::hypot(m.second.x - x, m.second.y - y) < 0.5 * maxError) {
                out.insert(m);
            } else {
                ++stats->removed;
            }
        }
        for (const auto& m : it.found) {
            (t.markers.count(m.first) ? stats->refined : stats->added)++;
            out.insert(m);
        }
        t.markers.swap(out);
    }
    if (progress) {
        progress(1.0, "done");
    }
    return true;
}

} // namespace SolvTrack
