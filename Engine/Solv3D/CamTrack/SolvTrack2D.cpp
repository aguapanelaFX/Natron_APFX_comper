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
    Image tmp(src.w, src.h), dst(src.w, src.h);
    const float k[5] = { 1.f / 16, 4.f / 16, 6.f / 16, 4.f / 16, 1.f / 16 };
    for (int y = 0; y < src.h; ++y) {
        const float* s = &src.px[(size_t)y * src.w];
        float* d = &tmp.px[(size_t)y * src.w];
        for (int x = 0; x < src.w; ++x) {
            float acc = 0;
            for (int i = -2; i <= 2; ++i) {
                int xx = std::min(std::max(x + i, 0), src.w - 1);
                acc += k[i + 2] * s[xx];
            }
            d[x] = acc;
        }
    }
    for (int y = 0; y < src.h; ++y) {
        float* d = &dst.px[(size_t)y * src.w];
        for (int x = 0; x < src.w; ++x) {
            float acc = 0;
            for (int i = -2; i <= 2; ++i) {
                int yy = std::min(std::max(y + i, 0), src.h - 1);
                acc += k[i + 2] * tmp.px[(size_t)yy * src.w + x];
            }
            d[x] = acc;
        }
    }
    return dst;
}

static void gradients(const Image& img, Image* gx, Image* gy)
{
    *gx = Image(img.w, img.h);
    *gy = Image(img.w, img.h);
    for (int y = 0; y < img.h; ++y) {
        int ym = std::max(y - 1, 0), yp = std::min(y + 1, img.h - 1);
        for (int x = 0; x < img.w; ++x) {
            int xm = std::max(x - 1, 0), xp = std::min(x + 1, img.w - 1);
            gx->at(x, y) = 0.5f * (img.at(xp, y) - img.at(xm, y));
            gy->at(x, y) = 0.5f * (img.at(x, yp) - img.at(x, ym));
        }
    }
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
        if (prev.w < 16 || prev.h < 16) {
            p->levels.resize(l);
            break;
        }
        Image b = blur5(prev);
        Image d(std::max(1, prev.w / 2), std::max(1, prev.h / 2));
        for (int y = 0; y < d.h; ++y) {
            for (int x = 0; x < d.w; ++x) {
                int x0 = 2 * x, y0 = 2 * y;
                int x1 = std::min(x0 + 1, prev.w - 1), y1 = std::min(y0 + 1, prev.h - 1);
                d.at(x, y) = 0.25f * (b.at(x0, y0) + b.at(x1, y0) + b.at(x0, y1) + b.at(x1, y1));
            }
        }
        p->levels[l].img = d;
    }
    for (PyramidLevel& lv : p->levels) {
        gradients(lv.img, &lv.gx, &lv.gy);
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
    _s.patternSize = std::max(7, _s.patternSize);
    _half = _s.patternSize / 2;
    _levels = pyramidLevelsFor(_s);
}

void Tracker2D::takeKey(State& st, const Pyramid& pyr, double x, double y) const
{
    int L = (int)pyr.levels.size();
    st.tmpl.assign(L, std::vector<float>());
    for (int l = 0; l < L; ++l) {
        double sc = std::ldexp(1.0, -l);
        const Image& im = pyr.levels[l].img;
        std::vector<float>& t = st.tmpl[l];
        t.resize((size_t)(2 * _half + 1) * (2 * _half + 1));
        size_t k = 0;
        for (int dy = -_half; dy <= _half; ++dy) {
            for (int dx = -_half; dx <= _half; ++dx) {
                t[k++] = sample(im, (float)(x * sc + dx), (float)(y * sc + dy));
            }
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

// solve n x n (n <= 8) symmetric system with Cholesky; returns false if singular
static bool solveSym(double* H, double* g, int n, double* out)
{
    double L[64];
    std::memset(L, 0, sizeof(L));
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
            double s = H[i * n + j];
            for (int k = 0; k < j; ++k) {
                s -= L[i * 8 + k] * L[j * 8 + k];
            }
            if (i == j) {
                if (s <= 1e-12) {
                    return false;
                }
                L[i * 8 + i] = std::sqrt(s);
            } else {
                L[i * 8 + j] = s / L[j * 8 + j];
            }
        }
    }
    double z[8];
    for (int i = 0; i < n; ++i) {
        double s = g[i];
        for (int k = 0; k < i; ++k) {
            s -= L[i * 8 + k] * z[k];
        }
        z[i] = s / L[i * 8 + i];
    }
    for (int i = n - 1; i >= 0; --i) {
        double s = z[i];
        for (int k = i + 1; k < n; ++k) {
            s -= L[k * 8 + i] * out[k];
        }
        out[i] = s / L[i * 8 + i];
    }
    return true;
}

// Gauss-Newton alignment of the template on one level.
// params: tx ty [a11 a12 a21 a22] [gain bias]
static bool alignLevel(const PyramidLevel& lv, const std::vector<float>& tmpl, int half,
                       double& cx, double& cy, double A[4], double& ga, double& gb,
                       bool doAffine, bool doGain, int maxIter)
{
    const int nA = doAffine ? 4 : 0;
    const int n = 2 + nA + (doGain ? 2 : 0);
    const int side = 2 * half + 1;
    for (int it = 0; it < maxIter; ++it) {
        double H[64], g[8];
        std::memset(H, 0, sizeof(double) * n * n);
        std::memset(g, 0, sizeof(double) * n);
        double J[8];
        size_t k = 0;
        int used = 0;
        for (int dy = -half; dy <= half; ++dy) {
            for (int dx = -half; dx <= half; ++dx, ++k) {
                float wx = (float)(cx + A[0] * dx + A[1] * dy);
                float wy = (float)(cy + A[2] * dx + A[3] * dy);
                if (wx < 1 || wy < 1 || wx > lv.img.w - 1 || wy > lv.img.h - 1) {
                    continue;
                }
                float I = sample(lv.img, wx, wy);
                float Ix = sample(lv.gx, wx, wy);
                float Iy = sample(lv.gy, wx, wy);
                float T = tmpl[k];
                double r = I - (ga * T + gb);
                // Huber weight (robust to partial occlusion / specular)
                const double hk = 0.08;
                double w = std::fabs(r) <= hk ? 1.0 : hk / std::fabs(r);
                int j = 0;
                J[j++] = Ix;
                J[j++] = Iy;
                if (doAffine) {
                    J[j++] = Ix * dx;
                    J[j++] = Ix * dy;
                    J[j++] = Iy * dx;
                    J[j++] = Iy * dy;
                }
                if (doGain) {
                    J[j++] = -T;
                    J[j++] = -1;
                }
                for (int a = 0; a < n; ++a) {
                    g[a] -= w * J[a] * r;
                    for (int b = 0; b <= a; ++b) {
                        H[a * n + b] += w * J[a] * J[b];
                    }
                }
                ++used;
            }
        }
        if (used < side * side / 3) {
            return false;
        }
        for (int a = 0; a < n; ++a) {
            for (int b = a + 1; b < n; ++b) {
                H[a * n + b] = H[b * n + a];
            }
            H[a * n + a] *= 1.0 + 1e-4;    // light Levenberg damping
            H[a * n + a] += 1e-9;
        }
        double d[8];
        if (!solveSym(H, g, n, d)) {
            return false;
        }
        // limit a single step (keeps coarse levels stable)
        double stepLen = std::sqrt(d[0] * d[0] + d[1] * d[1]);
        if (stepLen > half) {
            double s = half / stepLen;
            for (int a = 0; a < n; ++a) {
                d[a] *= s;
            }
        }
        cx += d[0];
        cy += d[1];
        int j = 2;
        if (doAffine) {
            A[0] += d[j++];
            A[1] += d[j++];
            A[2] += d[j++];
            A[3] += d[j++];
        }
        if (doGain) {
            ga += d[j++];
            gb += d[j++];
            ga = std::min(std::max(ga, 0.2), 5.0);
        }
        if (stepLen < 0.005) {
            break;
        }
    }
    // reject degenerate warps
    double det = A[0] * A[3] - A[1] * A[2];
    return det > 0.25 && det < 4.0 && std::isfinite(cx) && std::isfinite(cy);
}

static float zncc(const PyramidLevel& lv, const std::vector<float>& tmpl, int half,
                  double cx, double cy, const double A[4])
{
    double st = 0, si = 0, stt = 0, sii = 0, sti = 0;
    int n = 0;
    size_t k = 0;
    for (int dy = -half; dy <= half; ++dy) {
        for (int dx = -half; dx <= half; ++dx, ++k) {
            float wx = (float)(cx + A[0] * dx + A[1] * dy);
            float wy = (float)(cy + A[2] * dx + A[3] * dy);
            double I = sample(lv.img, wx, wy);
            double T = tmpl[k];
            st += T;
            si += I;
            stt += T * T;
            sii += I * I;
            sti += T * I;
            ++n;
        }
    }
    double vt = stt - st * st / n, vi = sii - si * si / n;
    if (vt <= 1e-10 || vi <= 1e-10) {
        return 0.f;
    }
    return (float)((sti - st * si / n) / std::sqrt(vt * vi));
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
    int L = std::min((int)pyr.levels.size(), (int)st.tmpl.size());
    if (L <= 0) {
        return -1.f;
    }
    double px = st.x + st.vx, py = st.y + st.vy;     // constant-velocity prediction
    double A[4] = { st.a11, st.a12, st.a21, st.a22 };
    double ga = 1, gb = 0;
    bool ok = true;
    for (int l = L - 1; l >= 0; --l) {
        double sc = std::ldexp(1.0, -l);
        double cx = px * sc, cy = py * sc;
        bool fine = (l == 0);
        ok = alignLevel(pyr.levels[l], st.tmpl[l], _half, cx, cy, A, ga, gb,
                        fine && _s.affine, _s.gain, fine ? 20 : 10);
        if (!ok) {
            if (l > 0) {
                // a coarse level can fail on flat areas: keep the prediction and go on
                ok = true;
                continue;
            }
            break;
        }
        px = cx / sc;
        py = cy / sc;
    }
    if (!ok) {
        return -1.f;
    }
    const Image& im0 = pyr.levels[0].img;
    double ext = _half * std::max(std::fabs(A[0]) + std::fabs(A[1]), std::fabs(A[2]) + std::fabs(A[3])) + 1;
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
    float score = zncc(pyr.levels[0], st.tmpl[0], _half, px, py, A);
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
    State b;
    takeKey(b, cur, cx, cy);
    // translation-only back step is enough for a one-frame check
    Tracker2D t(_s);
    t._s.affine = false;
    float sc = t.step(b, prev);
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
    // detect on level 1 for big plates (speed), refined positions are not needed:
    // the tracker takes its key at the exact position anyway
    int lvl = (pyr.levels[0].img.w > 1600 && pyr.levels.size() > 1) ? 1 : 0;
    const PyramidLevel& lv = pyr.levels[lvl];
    const double up = std::ldexp(1.0, lvl);
    const int w = lv.img.w, h = lv.img.h;
    // structure tensor min eigenvalue, 5x5 box
    Image sxx(w, h), syy(w, h), sxy(w, h);
    for (size_t i = 0; i < lv.gx.px.size(); ++i) {
        float a = lv.gx.px[i], b = lv.gy.px[i];
        sxx.px[i] = a * a;
        syy.px[i] = b * b;
        sxy.px[i] = a * b;
    }
    sxx = blur5(sxx);
    syy = blur5(syy);
    sxy = blur5(sxy);
    Image resp(w, h);
    float maxR = 0;
    for (size_t i = 0; i < resp.px.size(); ++i) {
        float a = sxx.px[i], c = syy.px[i], b = sxy.px[i];
        float tr = 0.5f * (a + c);
        float d = std::sqrt(std::max(0.f, 0.25f * (a - c) * (a - c) + b * b));
        float r = tr - d;
        resp.px[i] = r;
        maxR = std::max(maxR, r);
    }
    if (maxR <= 0) {
        return out;
    }
    const float thr = std::max(1e-7f, _s.detectionThreshold * _s.detectionThreshold * maxR);
    const int border = (int)std::ceil((_half + 3) / up);
    struct Cand { float r; int x, y; };
    std::vector<Cand> cands;
    for (int y = border; y < h - border; ++y) {
        for (int x = border; x < w - border; ++x) {
            float r = resp.at(x, y);
            if (r < thr) {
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
    const int gcx = std::max(1, _s.gridCells);
    const int gcy = std::max(1, (int)std::round(gcx * (double)H0 / std::max(1, W0)));
    std::vector<int> occ((size_t)gcx * gcy, 0);
    for (const auto& p : existing) {
        int i = std::min(gcx - 1, std::max(0, (int)(p.first * gcx / W0)));
        int j = std::min(gcy - 1, std::max(0, (int)(p.second * gcy / H0)));
        occ[(size_t)j * gcx + i]++;
    }
    const int total = wanted + (int)existing.size();
    const int quota = std::max(1, (total + gcx * gcy - 1) / (gcx * gcy));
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
    struct Live { int trackIndex; State st; };
    std::vector<Live> live;
    std::shared_ptr<Pyramid> prev, cur;
    Image grey;
    const int nFrames = last - first + 1;
    for (int f = first; f <= last; ++f) {
        if (progress && !progress((double)(f - first) / nFrames, "tracking frame " + std::to_string(f))) {
            return false;
        }
        if (!frames(f, &grey) || grey.empty()) {
            // missing frame: everything stops here, new features start after it
            live.clear();
            prev.reset();
            continue;
        }
        if (set.width == 0) {
            set.width = grey.w;
            set.height = grey.h;
        }
        cur = buildPyramid(grey, _levels, f);
        if (prev && !live.empty()) {
            std::vector<float> scores(live.size(), -1.f);
            std::vector<char> rekey(live.size(), 0);
            const Pyramid& P = *prev;
            const Pyramid& C = *cur;
            parallelFor((int)live.size(), [&](int i) {
                Live& L = live[i];
                double ox = L.st.x, oy = L.st.y;
                float sc = step(L.st, C);
                if (sc < _s.trackThreshold) {
                    scores[i] = -1.f;
                    return;
                }
                if (_s.fbThreshold > 0 && backCheck(P, C, ox, oy, L.st.x, L.st.y) > _s.fbThreshold) {
                    scores[i] = -1.f;
                    return;
                }
                if (mask && mask(f, L.st.x, L.st.y)) {
                    scores[i] = -1.f;
                    return;
                }
                scores[i] = sc;
                if (sc < _s.rekeyThreshold) {
                    double x = L.st.x, y = L.st.y, vx = L.st.vx, vy = L.st.vy;
                    takeKey(L.st, C, x, y);
                    L.st.vx = vx;
                    L.st.vy = vy;
                    rekey[i] = 1;
                }
            });
            std::vector<Live> keep;
            keep.reserve(live.size());
            for (size_t i = 0; i < live.size(); ++i) {
                if (scores[i] < 0) {
                    continue;
                }
                Marker m;
                m.x = live[i].st.x;
                m.y = live[i].st.y;
                m.score = scores[i];
                m.key = rekey[i] != 0;
                set.tracks[live[i].trackIndex].markers[f] = m;
                keep.push_back(std::move(live[i]));
            }
            live.swap(keep);
        }
        // top up with new features where the frame is empty
        if ((int)live.size() < (int)(_s.numFeatures * 0.9) || !prev) {
            std::vector<std::pair<float, float> > existing;
            existing.reserve(live.size());
            for (const Live& L : live) {
                existing.push_back(std::make_pair((float)L.st.x, (float)L.st.y));
            }
            std::vector<std::pair<float, float> > nf = detect(*cur, f, existing, _s.numFeatures - (int)live.size(), mask);
            for (const auto& p : nf) {
                Track& t = set.add(eTrackAuto);
                Marker m;
                m.x = p.first;
                m.y = p.second;
                m.score = 1.f;
                m.key = true;
                t.markers[f] = m;
                Live L;
                L.trackIndex = (int)set.tracks.size() - 1;
                L.st.mode = eModePattern;
                takeKey(L.st, *cur, p.first, p.second);
                live.push_back(std::move(L));
            }
        }
        prev = cur;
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
    Image grey;
    if (!frames(from, &grey) || grey.empty()) {
        return false;
    }
    std::shared_ptr<Pyramid> prev = buildPyramid(grey, _levels, from);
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
            takeKey(L.st, *prev, m->x, m->y);
            live.push_back(std::move(L));
            break;
        }
    }
    const int dir = to >= from ? 1 : -1;
    const int n = std::abs(to - from);
    for (int k = 1; k <= n && !live.empty(); ++k) {
        int f = from + dir * k;
        if (progress && !progress((double)k / n, "tracking frame " + std::to_string(f))) {
            return false;
        }
        if (!frames(f, &grey) || grey.empty()) {
            break;
        }
        std::shared_ptr<Pyramid> cur = buildPyramid(grey, _levels, f);
        std::vector<float> scores(live.size(), -1.f);
        std::vector<char> rekey(live.size(), 0);
        parallelFor((int)live.size(), [&](int i) {
            Live& L = live[i];
            float sc = step(L.st, *cur);
            if (sc < _s.trackThreshold) {
                return;
            }
            scores[i] = sc;
            if (sc < _s.rekeyThreshold) {
                double x = L.st.x, y = L.st.y, vx = L.st.vx, vy = L.st.vy;
                takeKey(L.st, *cur, x, y);
                L.st.vx = vx;
                L.st.vy = vy;
                rekey[i] = 1;
            }
        });
        std::vector<Live> keep;
        for (size_t i = 0; i < live.size(); ++i) {
            if (scores[i] < 0) {
                continue;
            }
            Marker m;
            m.x = live[i].st.x;
            m.y = live[i].st.y;
            m.score = scores[i];
            m.key = rekey[i] != 0;
            set.tracks[live[i].trackIndex].markers[f] = m;
            keep.push_back(std::move(live[i]));
        }
        live.swap(keep);
        prev = cur;
    }
    if (progress) {
        progress(1.0, "done");
    }
    return true;
}

} // namespace SolvTrack
