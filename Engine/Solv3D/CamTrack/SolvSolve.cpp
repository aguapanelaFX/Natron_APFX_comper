/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvSolve.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <set>
#include <sstream>
#include <thread>
#include <fstream>
#include <cstdio>
#include <memory>
#include <chrono>
#include <array>
#include <vector>
#include <cstdio>
#include <cstdlib>

#include <Eigen/Dense>

#include <ceres/ceres.h>
#include <ceres/rotation.h>

namespace SolvTrack {

namespace {

typedef Eigen::Vector3d Vec3;
typedef Eigen::Matrix3d Mat3;
typedef Eigen::Vector2d Vec2;

const double kPi = 3.14159265358979323846;
const bool kDebug = std::getenv("SOLV_DEBUG") != nullptr;

// ---------------------------------------------------------------- cost functions

// lens: division model (the "Nuke" model of the LensDistortion node), radius in units of half
// the largest plate side, around the distortion centre (offset from the plate centre):
//   undistorted = (distorted - c) / (1 + k1 r^2 + k2 r^4) + c,   r = |distorted - c|
// The observation is undistorted (closed form) and compared with the pinhole projection.
struct ReprojCost
{
    ReprojCost(double u, double v, double w, double h)
    {
        hwn = std::max(w, h) * 0.5;
        xn0 = (u - w * 0.5) / hwn;
        yn0 = (v - h * 0.5) / hwn;
    }

    template <typename T>
    bool operator()(const T* aa, const T* C, const T* f, const T* k1, const T* k2, const T* ctr, const T* X, T* r) const
    {
        T p[3] = { X[0] - C[0], X[1] - C[1], X[2] - C[2] };
        T xc[3];
        ceres::AngleAxisRotatePoint(aa, p, xc);
        T z = xc[2];
        if (z < T(1e-9)) {
            z = T(1e-9);
        }
        T x = T(xn0) - ctr[0], y = T(yn0) - ctr[1];
        T r2 = x * x + y * y;
        T d = T(1) + k1[0] * r2 + k2[0] * r2 * r2;
        T qxo = (x / d + ctr[0]) * T(hwn);
        T qyo = (y / d + ctr[1]) * T(hwn);
        // back to plate pixels (first order): the error is weighted like on the plate
        r[0] = (f[0] * xc[0] / z - qxo) * d;
        r[1] = (f[0] * xc[1] / z - qyo) * d;

        return true;
    }

    double xn0, yn0, hwn;
};

// rolling shutter: the observation row v sees the camera at frame time + readout * (v / h - 0.5);
// pose interpolated toward the neighbour frame (next one below the middle row, previous one above)
struct RSReprojCost
{
    RSReprojCost(double u, double v, double w, double h)
        : base(u, v, w, h)
    {
        frac = std::fabs(v / h - 0.5);
    }

    template <typename T>
    bool operator()(const T* aa0, const T* C0, const T* aa1, const T* C1, const T* f, const T* k1, const T* k2, const T* ctr,
                    const T* X, const T* rs, T* r) const
    {
        T tau = rs[0] * T(frac);
        T aa[3], C[3];
        for (int i = 0; i < 3; ++i) {
            aa[i] = aa0[i] + tau * (aa1[i] - aa0[i]);
            C[i] = C0[i] + tau * (C1[i] - C0[i]);
        }

        return base(aa, C, f, k1, k2, ctr, X, r);
    }

    ReprojCost base;
    double frac;
};

// approximate focal: stay near f0 within tol
struct FocalPrior
{
    FocalPrior(double f0, double tol) : f0(f0), tol(tol) {}

    template <typename T>
    bool operator()(const T* f, T* r) const
    {
        r[0] = (f[0] - T(f0)) / T(tol);

        return true;
    }

    double f0, tol;
};

// varying focal: neighbours stay close
struct FocalSmooth
{
    FocalSmooth(double w, double fref) : w(w), fref(fref) {}

    template <typename T>
    bool operator()(const T* f1, const T* f2, T* r) const
    {
        r[0] = T(w) * (f2[0] - f1[0]) / T(fref) * T(100);

        return true;
    }

    double w, fref;
};

// gauge: distance between the two key cameras stays d0
struct ScalePrior
{
    explicit ScalePrior(double d0) : d0(d0) {}

    template <typename T>
    bool operator()(const T* ca, const T* cb, T* r) const
    {
        T dx = cb[0] - ca[0], dy = cb[1] - ca[1], dz = cb[2] - ca[2];
        T d = ceres::sqrt(dx * dx + dy * dy + dz * dz + T(1e-18));
        r[0] = T(100) * (d - T(d0)) / T(d0);

        return true;
    }

    double d0;
};

// tripod: points stay at distance D from the camera centre (origin)
struct DistancePrior
{
    explicit DistancePrior(double D) : D(D) {}

    template <typename T>
    bool operator()(const T* X, T* r) const
    {
        T d = ceres::sqrt(X[0] * X[0] + X[1] * X[1] + X[2] * X[2] + T(1e-18));
        r[0] = T(10) * (d - T(D)) / T(D);

        return true;
    }

    double D;
};

// ---------------------------------------------------------------- geometry helpers

Mat3 rotOf(const SolvedCamera& c)
{
    double m[9];
    ceres::AngleAxisToRotationMatrix(c.aa, m);   // column major

    return Eigen::Map<const Mat3>(m);
}

void setRot(SolvedCamera& c, const Mat3& R)
{
    Mat3 Rc = R;
    ceres::RotationMatrixToAngleAxis(Rc.data(), c.aa);
}

Mat3 orthonormal(const Mat3& M)
{
    Eigen::JacobiSVD<Mat3> svd(M, Eigen::ComputeFullU | Eigen::ComputeFullV);
    Mat3 R = svd.matrixU() * svd.matrixV().transpose();
    if (R.determinant() < 0) {
        Mat3 U = svd.matrixU();
        U.col(2) *= -1;
        R = U * svd.matrixV().transpose();
    }

    return R;
}

// distorted pixel -> undistorted offset from the plate centre (pixels)
void undistortPx(double u, double v, int W, int H, double k1, double k2, double ccx, double ccy, double* qx, double* qy)
{
    const double hwn = std::max(W, H) * 0.5;
    const double x = (u - W * 0.5) / hwn - ccx, y = (v - H * 0.5) / hwn - ccy;
    const double r2 = x * x + y * y;
    double d = 1 + k1 * r2 + k2 * r2 * r2;
    if (std::fabs(d) < 1e-6) {
        d = 1e-6;
    }
    *qx = (x / d + ccx) * hwn;
    *qy = (y / d + ccy) * hwn;
}

// undistorted offset from the plate centre -> distorted pixel (fixed point iteration)
void distortPx(double qx, double qy, int W, int H, double k1, double k2, double ccx, double ccy, double* u, double* v)
{
    const double hwn = std::max(W, H) * 0.5;
    const double xu = qx / hwn - ccx, yu = qy / hwn - ccy;
    double xd = xu, yd = yu;
    for (int i = 0; i < 40; ++i) {
        const double r2 = xd * xd + yd * yd;
        const double d = 1 + k1 * r2 + k2 * r2 * r2;
        const double nx = xu * d, ny = yu * d;
        const double ch = std::fabs(nx - xd) + std::fabs(ny - yd);
        xd = nx;
        yd = ny;
        if (ch < 1e-12) {
            break;
        }
    }
    *u = W * 0.5 + (xd + ccx) * hwn;
    *v = H * 0.5 + (yd + ccy) * hwn;
}

struct Obs
{
    int track;      // index in the solver's track list
    int frame;
    double u, v;
    bool out;       // rejected (outlier)
};

class Recon
{
public:
    Recon(TrackSet& set, int first, int last, const SolveSettings& s)
        : set(set), s(s), first(first), last(last)
    {
        w = set.width;
        h = set.height;
        cx = w * 0.5;
        cy = h * 0.5;
        const double hw = std::max(1.0, w * 0.5);
        invHw2 = 1.0 / (hw * hw);
        k1b[0] = (s.lens == eLensKnown) ? s.k1 : 0.0;
        k2b[0] = (s.lens == eLensKnown) ? s.k2 : 0.0;
        ctr[0] = (s.lens == eLensKnown) ? s.lensCx : 0.0;
        ctr[1] = (s.lens == eLensKnown) ? s.lensCy : 0.0;
        rsB[0] = (s.rollingShutter == 1) ? s.readout : 0.0;
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            const Track& t = set.tracks[i];
            if (!t.enabled || t.weight <= 0) {
                continue;
            }
            int n = 0;
            for (const auto& m : t.markers) {
                if (m.first >= first && m.first <= last) {
                    ++n;
                }
            }
            if (n < std::max(2, s.minTrackLength)) {
                continue;
            }
            const int ti = (int)trackIdx.size();
            trackIdx.push_back((int)i);
            obsOfTrack.push_back(std::vector<int>());
            for (const auto& m : t.markers) {
                if (m.first < first || m.first > last) {
                    continue;
                }
                Obs o;
                o.track = ti;
                o.frame = m.first;
                o.u = m.second.x;
                o.v = m.second.y;
                o.out = false;
                obsOfTrack[ti].push_back((int)obs.size());
                obsOfFrame[m.first].push_back((int)obs.size());
                obs.push_back(o);
            }
        }
        pts.assign(trackIdx.size(), Vec3::Zero());
        hasPt.assign(trackIdx.size(), 0);
    }

    // ---- data
    TrackSet& set;
    SolveSettings s;
    int first, last;
    int w = 0, h = 0;
    double cx = 0, cy = 0, invHw2 = 0;
    std::vector<int> trackIdx;                  // solver track -> set index
    std::vector<std::vector<int> > obsOfTrack;
    std::map<int, std::vector<int> > obsOfFrame;
    std::vector<Obs> obs;
    std::vector<Vec3> pts;
    std::vector<char> hasPt;
    std::map<int, SolvedCamera> cams;
    double fShared = 1000;
    double k1b[1] = { 0 }, k2b[1] = { 0 }, ctr[2] = { 0, 0 };
    double rsB[1] = { 0 };
    bool useRS = false;     // final passes with the rolling shutter model
    bool tripod = false;
    int keyA = 0, keyB = 0;
    double keyDist = 1;
    ProgressFn progress;
    std::string lostMessage;
    int threads = 0;    // Ceres threads (0 = all cores)

    bool varying() const { return s.focalMode == eFocalUnknownVarying; }

    double medianFocal()
    {
        if ( !varying() || cams.empty() ) {
            return fShared;
        }
        std::vector<double> f;
        for (auto& kv : cams) {
            f.push_back(kv.second.f);
        }
        std::nth_element(f.begin(), f.begin() + f.size() / 2, f.end());

        return f[f.size() / 2];
    }

    double& focalOf(int frame)
    {
        if ( varying() ) {
            return cams[frame].f;
        }

        return fShared;
    }

    // undistorted offset from the centre (pixels)
    Vec2 undist(double u, double v) const
    {
        double qx, qy;
        undistortPx(u, v, w, h, k1b[0], k2b[0], ctr[0], ctr[1], &qx, &qy);

        return Vec2(qx, qy);
    }

    Vec3 ray(const Obs& o, double f) const
    {
        Vec2 q = undist(o.u, o.v);

        return Vec3(q.x() / f, q.y() / f, 1.0);
    }

    bool project(const SolvedCamera& c, double f, const Vec3& X, double* u, double* v) const
    {
        Vec3 p = rotOf(c) * ( X - Vec3(c.C[0], c.C[1], c.C[2]) );
        if (p.z() <= 1e-9) {
            return false;
        }
        distortPx(f * p.x() / p.z(), f * p.y() / p.z(), w, h, k1b[0], k2b[0], ctr[0], ctr[1], u, v);

        return true;
    }

    double obsError(const Obs& o)
    {
        if ( !hasPt[o.track] || !cams.count(o.frame) ) {
            return -1;
        }
        double u, v;
        SolvedCamera c = cams[o.frame];
        if (useRS) {
            const int nb = o.frame + ( (o.v >= h * 0.5) ? 1 : -1 );
            auto itn = cams.find(nb);
            if ( itn != cams.end() ) {
                const double tau = rsB[0] * std::fabs(o.v / h - 0.5);
                for (int i = 0; i < 3; ++i) {
                    c.aa[i] += tau * (itn->second.aa[i] - c.aa[i]);
                    c.C[i] += tau * (itn->second.C[i] - c.C[i]);
                }
            }
        }
        if ( !project(c, focalOf(o.frame), pts[o.track], &u, &v) ) {
            return 1e9;
        }

        return std::hypot(u - o.u, v - o.v);
    }

    bool cancelled(double p, const std::string& msg)
    {
        return progress && !progress(p, msg);
    }

    // ------------------------------------------------------------ robust estimators

    static Mat3 homographyDLT(const std::vector<Vec2>& a, const std::vector<Vec2>& b)
    {
        // Hartley normalisation
        auto norm = [](const std::vector<Vec2>& p, Mat3* T) {
            Vec2 c(0, 0);
            for (const Vec2& q : p) {
                c += q;
            }
            c /= (double)p.size();
            double d = 0;
            for (const Vec2& q : p) {
                d += (q - c).norm();
            }
            d /= (double)p.size();
            double sc = d > 1e-12 ? std::sqrt(2.0) / d : 1.0;
            *T << sc, 0, -sc * c.x(), 0, sc, -sc * c.y(), 0, 0, 1;
        };
        Mat3 Ta, Tb;
        norm(a, &Ta);
        norm(b, &Tb);
        const int n = (int)a.size();
        Eigen::MatrixXd A(2 * n, 9);
        for (int i = 0; i < n; ++i) {
            Vec3 p = Ta * Vec3(a[i].x(), a[i].y(), 1), q = Tb * Vec3(b[i].x(), b[i].y(), 1);
            double x = p.x() / p.z(), y = p.y() / p.z(), X = q.x() / q.z(), Y = q.y() / q.z();
            A.row(2 * i) << -x, -y, -1, 0, 0, 0, X * x, X * y, X;
            A.row(2 * i + 1) << 0, 0, 0, -x, -y, -1, Y * x, Y * y, Y;
        }
        Eigen::JacobiSVD<Eigen::MatrixXd> svd(A, Eigen::ComputeFullV);
        Eigen::VectorXd hv = svd.matrixV().col(8);
        Mat3 H;
        H << hv(0), hv(1), hv(2), hv(3), hv(4), hv(5), hv(6), hv(7), hv(8);

        return Tb.inverse() * H * Ta;
    }

    static double transferErr(const Mat3& H, const Vec2& a, const Vec2& b)
    {
        Vec3 p = H * Vec3(a.x(), a.y(), 1);
        if (std::fabs(p.z()) < 1e-12) {
            return 1e9;
        }

        return ( Vec2(p.x() / p.z(), p.y() / p.z()) - b ).norm();
    }

    static bool ransacHomography(const std::vector<Vec2>& a, const std::vector<Vec2>& b, double thr, Mat3* Hout, double* medianResidual)
    {
        const int n = (int)a.size();
        if (n < 8) {
            return false;
        }
        std::mt19937 rng(12345);
        std::uniform_int_distribution<int> U(0, n - 1);
        int bestIn = -1;
        Mat3 best = Mat3::Identity();
        std::vector<Vec2> sa(4), sb(4);
        for (int it = 0; it < 200; ++it) {
            int id[4];
            for (int j = 0; j < 4; ++j) {
                bool dup;
                do {
                    id[j] = U(rng);
                    dup = false;
                    for (int q = 0; q < j; ++q) {
                        dup = dup || id[q] == id[j];
                    }
                } while (dup);
                sa[j] = a[id[j]];
                sb[j] = b[id[j]];
            }
            Mat3 H = homographyDLT(sa, sb);
            int in = 0;
            for (int i = 0; i < n; ++i) {
                if (transferErr(H, a[i], b[i]) < thr) {
                    ++in;
                }
            }
            if (in > bestIn) {
                bestIn = in;
                best = H;
            }
        }
        std::vector<Vec2> ia, ib;
        for (int i = 0; i < n; ++i) {
            if (transferErr(best, a[i], b[i]) < thr) {
                ia.push_back(a[i]);
                ib.push_back(b[i]);
            }
        }
        if (ia.size() >= 4) {
            best = homographyDLT(ia, ib);
        }
        std::vector<double> res(n);
        for (int i = 0; i < n; ++i) {
            res[i] = transferErr(best, a[i], b[i]);
        }
        std::nth_element(res.begin(), res.begin() + n / 2, res.end());
        *medianResidual = res[n / 2];
        *Hout = best;

        return true;
    }

    static Mat3 essential8(const std::vector<Vec3>& x1, const std::vector<Vec3>& x2, const std::vector<int>& ids)
    {
        const int n = (int)ids.size();
        Eigen::MatrixXd A(n, 9);
        for (int i = 0; i < n; ++i) {
            const Vec3& a = x1[ids[i]];
            const Vec3& b = x2[ids[i]];
            A.row(i) << b.x() * a.x(), b.x() * a.y(), b.x(), b.y() * a.x(), b.y() * a.y(), b.y(), a.x(), a.y(), 1;
        }
        Eigen::JacobiSVD<Eigen::MatrixXd> svd(A, Eigen::ComputeFullV);
        Eigen::VectorXd e = svd.matrixV().col(8);
        Mat3 E;
        E << e(0), e(1), e(2), e(3), e(4), e(5), e(6), e(7), e(8);
        Eigen::JacobiSVD<Mat3> s2(E, Eigen::ComputeFullU | Eigen::ComputeFullV);
        Eigen::Vector3d sv(1, 1, 0);

        return s2.matrixU() * sv.asDiagonal() * s2.matrixV().transpose();
    }

    static double sampson(const Mat3& E, const Vec3& a, const Vec3& b)
    {
        Vec3 Ea = E * a, Etb = E.transpose() * b;
        double num = b.dot(Ea);
        double den = Ea.x() * Ea.x() + Ea.y() * Ea.y() + Etb.x() * Etb.x() + Etb.y() * Etb.y();

        return den > 1e-18 ? num * num / den : 1e9;
    }

    // linear triangulation from several views (normalised rays)
    static bool triangulate(const std::vector<Mat3>& R, const std::vector<Vec3>& C, const std::vector<Vec3>& x, Vec3* X)
    {
        const int n = (int)R.size();
        Eigen::MatrixXd A(2 * n, 4);
        for (int i = 0; i < n; ++i) {
            Eigen::Matrix<double, 3, 4> P;
            P.block<3, 3>(0, 0) = R[i];
            P.col(3) = -R[i] * C[i];
            A.row(2 * i) = x[i].x() * P.row(2) - P.row(0);
            A.row(2 * i + 1) = x[i].y() * P.row(2) - P.row(1);
        }
        Eigen::JacobiSVD<Eigen::MatrixXd> svd(A, Eigen::ComputeFullV);
        Eigen::Vector4d Xh = svd.matrixV().col(3);
        if (std::fabs(Xh(3)) < 1e-12) {
            return false;
        }
        *X = Xh.head<3>() / Xh(3);
        for (int i = 0; i < n; ++i) {
            if ( (R[i] * (*X - C[i])).z() <= 0 ) {
                return false;
            }
        }

        return true;
    }

    // ------------------------------------------------------------ keyframe pair

    struct Pair
    {
        int a = 0, b = 0, n = 0;
        double parallax = 0;
    };

    std::vector<int> frameList() const
    {
        std::vector<int> f;
        for (const auto& kv : obsOfFrame) {
            if (kv.second.size() >= 8) {
                f.push_back(kv.first);
            }
        }

        return f;
    }

    void common(int a, int b, std::vector<int>* oa, std::vector<int>* ob) const
    {
        oa->clear();
        ob->clear();
        auto ia = obsOfFrame.find(a), ib = obsOfFrame.find(b);
        if ( (ia == obsOfFrame.end()) || (ib == obsOfFrame.end()) ) {
            return;
        }
        std::map<int, int> inB;
        for (int i : ib->second) {
            if (!obs[i].out) {
                inB[obs[i].track] = i;
            }
        }
        for (int i : ia->second) {
            if (obs[i].out) {
                continue;
            }
            auto it = inB.find(obs[i].track);
            if ( it != inB.end() ) {
                oa->push_back(i);
                ob->push_back(it->second);
            }
        }
    }

    Pair choosePair()
    {
        std::vector<int> fl = frameList();
        Pair best;
        double bestScore = -1;
        if (fl.size() < 2) {
            return best;
        }
        const int stepA = std::max(1, (int)fl.size() / 40);
        const int gaps[] = { 3, 5, 8, 12, 16, 24, 32, 48, 64, 96 };
        for (size_t ia = 0; ia < fl.size(); ia += stepA) {
            const int a = fl[ia];
            for (int g : gaps) {
                const int b = a + g;
                if (b > fl.back()) {
                    break;
                }
                std::vector<int> oa, ob;
                common(a, b, &oa, &ob);
                const int n = (int)oa.size();
                if (n < 20) {
                    continue;
                }
                std::vector<Vec2> pa(n), pb(n);
                for (int i = 0; i < n; ++i) {
                    pa[i] = Vec2(obs[oa[i]].u, obs[oa[i]].v);
                    pb[i] = Vec2(obs[ob[i]].u, obs[ob[i]].v);
                }
                Mat3 H;
                double med = 0;
                if ( !ransacHomography(pa, pb, 1.5, &H, &med) ) {
                    continue;
                }
                const double score = std::sqrt((double)n) * std::min(med, 6.0);
                if (score > bestScore) {
                    bestScore = score;
                    best.a = a;
                    best.b = b;
                    best.n = n;
                    best.parallax = med;
                }
            }
        }

        return best;
    }

    // ------------------------------------------------------------ bundle adjustment

    struct BAOptions
    {
        bool freeFocal = false;
        bool freeLens = false;
        bool freeK2 = false;
        int iterations = 30;
        bool poseOnlyFrame = false;
        int frame = 0;
    };

    void addFocalTerms(ceres::Problem& pb, const std::set<double*>& fBlocks, bool freeFocal)
    {
        for (double* fb : fBlocks) {
            if ( !pb.HasParameterBlock(fb) ) {
                continue;
            }
            if ( !freeFocal || (s.focalMode == eFocalKnown) ) {
                pb.SetParameterBlockConstant(fb);
                continue;
            }
            pb.SetParameterLowerBound(fb, 0, 0.1 * w);
            pb.SetParameterUpperBound(fb, 0, 30.0 * w);
            if ( (s.focalMode == eFocalApproximate) && (s.focalPx > 0) ) {
                pb.AddResidualBlock(new ceres::AutoDiffCostFunction<FocalPrior, 1, 1>(
                                        new FocalPrior( s.focalPx, std::max(1.0, s.focalTolPx) ) ), nullptr, fb);
            }
        }
        if ( varying() && freeFocal ) {
            int prev = -1;
            for (auto& kv : cams) {
                if ( (prev >= 0) && (kv.first == prev + 1) && pb.HasParameterBlock(&cams[prev].f) && pb.HasParameterBlock(&kv.second.f) ) {
                    pb.AddResidualBlock(new ceres::AutoDiffCostFunction<FocalSmooth, 1, 1, 1>(
                                            new FocalSmooth(s.focalSmooth, kv.second.f) ), nullptr, &cams[prev].f, &kv.second.f);
                }
                prev = kv.first;
            }
        }
    }

    void solveProblem(ceres::Problem& pb, int iterations)
    {
        ceres::Solver::Options o;
        o.max_num_iterations = iterations;
        o.linear_solver_type = cams.size() <= 300 ? ceres::DENSE_SCHUR : ceres::ITERATIVE_SCHUR;
        if (o.linear_solver_type == ceres::ITERATIVE_SCHUR) {
            o.preconditioner_type = ceres::SCHUR_JACOBI;
        }
        o.num_threads = threads > 0 ? threads : std::max(1, (int)std::thread::hardware_concurrency());
        o.minimizer_progress_to_stdout = false;
        o.logging_type = ceres::SILENT;
        o.function_tolerance = 1e-7;
        o.parameter_tolerance = 1e-9;
        ceres::Solver::Summary sum;
        ceres::Solve(o, &pb, &sum);
    }

    void bundle(const BAOptions& bo)
    {
        ceres::Problem pb;
        std::set<double*> fBlocks;
        int nRes = 0;
        for (const Obs& o : obs) {
            if ( o.out || !hasPt[o.track] || !cams.count(o.frame) ) {
                continue;
            }
            if ( bo.poseOnlyFrame && (o.frame != bo.frame) ) {
                continue;
            }
            SolvedCamera& c = cams[o.frame];
            double* fb = &focalOf(o.frame);
            fBlocks.insert(fb);
            if ( useRS && !bo.poseOnlyFrame ) {
                const int nb = o.frame + ( (o.v >= h * 0.5) ? 1 : -1 );
                auto itn = cams.find(nb);
                if ( itn != cams.end() ) {
                    pb.AddResidualBlock(new ceres::AutoDiffCostFunction<RSReprojCost, 2, 3, 3, 3, 3, 1, 1, 1, 2, 3, 1>(
                                            new RSReprojCost(o.u, o.v, w, h) ),
                                        new ceres::CauchyLoss(1.5), c.aa, c.C, itn->second.aa, itn->second.C, fb, k1b, k2b, ctr,
                                        pts[o.track].data(), rsB);
                    ++nRes;
                    continue;
                }
            }
            pb.AddResidualBlock(new ceres::AutoDiffCostFunction<ReprojCost, 2, 3, 3, 1, 1, 1, 2, 3>(
                                    new ReprojCost(o.u, o.v, w, h) ),
                                new ceres::CauchyLoss(1.5), c.aa, c.C, fb, k1b, k2b, ctr, pts[o.track].data());
            ++nRes;
        }
        if (nRes == 0) {
            return;
        }
        if (bo.poseOnlyFrame) {
            for (int i = 0; i < (int)pts.size(); ++i) {
                if ( hasPt[i] && pb.HasParameterBlock( pts[i].data() ) ) {
                    pb.SetParameterBlockConstant( pts[i].data() );
                }
            }
            for (double* fb : fBlocks) {
                if ( varying() && (cams.size() >= 3) ) {
                    // zoom: the new frame finds its own focal (pose + focal from the known points)
                    pb.SetParameterLowerBound(fb, 0, 0.1 * w);
                    pb.SetParameterUpperBound(fb, 0, 30.0 * w);
                } else {
                    pb.SetParameterBlockConstant(fb);
                }
            }
            pb.SetParameterBlockConstant(k1b);
            pb.SetParameterBlockConstant(k2b);
            pb.SetParameterBlockConstant(ctr);
            if (tripod) {
                pb.SetParameterBlockConstant(cams[bo.frame].C);
            }
            solveProblem(pb, bo.iterations);

            return;
        }
        // gauge
        if ( cams.count(keyA) && pb.HasParameterBlock(cams[keyA].aa) ) {
            pb.SetParameterBlockConstant(cams[keyA].aa);
            pb.SetParameterBlockConstant(cams[keyA].C);
        }
        if (tripod) {
            for (auto& kv : cams) {
                if ( pb.HasParameterBlock(kv.second.C) ) {
                    pb.SetParameterBlockConstant(kv.second.C);
                }
            }
            for (int i = 0; i < (int)pts.size(); ++i) {
                if ( hasPt[i] && pb.HasParameterBlock( pts[i].data() ) ) {
                    pb.AddResidualBlock(new ceres::AutoDiffCostFunction<DistancePrior, 1, 3>( new DistancePrior(500.0) ), nullptr, pts[i].data() );
                }
            }
        } else if ( cams.count(keyB) && pb.HasParameterBlock(cams[keyB].C) && pb.HasParameterBlock(cams[keyA].C) ) {
            pb.AddResidualBlock(new ceres::AutoDiffCostFunction<ScalePrior, 1, 3, 3>( new ScalePrior(keyDist) ), nullptr,
                                cams[keyA].C, cams[keyB].C);
        }
        addFocalTerms(pb, fBlocks, bo.freeFocal);
        if ( pb.HasParameterBlock(rsB) ) {
            if ( (s.rollingShutter == 2) && bo.freeLens ) {
                pb.SetParameterLowerBound(rsB, 0, 0.0);
                pb.SetParameterUpperBound(rsB, 0, 1.0);
            } else {
                pb.SetParameterBlockConstant(rsB);
            }
        }
        const bool lensFree = bo.freeLens && (s.lens == eLensSolve);
        if (lensFree) {
            pb.SetParameterLowerBound(k1b, 0, -0.8);
            pb.SetParameterUpperBound(k1b, 0, 0.8);
        } else {
            pb.SetParameterBlockConstant(k1b);
        }
        if (lensFree && bo.freeK2) {
            pb.SetParameterLowerBound(k2b, 0, -0.8);
            pb.SetParameterUpperBound(k2b, 0, 0.8);
        } else {
            pb.SetParameterBlockConstant(k2b);
        }
        if (lensFree && s.solveCenter) {
            for (int j = 0; j < 2; ++j) {
                pb.SetParameterLowerBound(ctr, j, -0.15);
                pb.SetParameterUpperBound(ctr, j, 0.15);
            }
        } else {
            pb.SetParameterBlockConstant(ctr);
        }
        solveProblem(pb, bo.iterations);
    }

    // marks rejected markers; drops points with < 2 good observations. Returns rms of good markers.
    double rejectOutliers(double thr)
    {
        std::vector<double> errs;
        for (Obs& o : obs) {
            double e = obsError(o);
            if (e >= 0) {
                errs.push_back(e);
            }
        }
        if ( errs.empty() ) {
            return 0;
        }
        std::vector<double> sorted = errs;
        std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
        const double med = sorted[sorted.size() / 2];
        const double t = std::max(thr, 4.0 * med);
        for (Obs& o : obs) {
            double e = obsError(o);
            o.out = (e < 0) ? o.out : (e > t);
        }
        for (int ti = 0; ti < (int)pts.size(); ++ti) {
            if (!hasPt[ti]) {
                continue;
            }
            int good = 0;
            for (int oi : obsOfTrack[ti]) {
                if ( !obs[oi].out && cams.count(obs[oi].frame) ) {
                    ++good;
                }
            }
            if (good < 2) {
                hasPt[ti] = 0;
            }
        }

        return rms();
    }

    double rms()
    {
        double se = 0;
        int n = 0;
        for (Obs& o : obs) {
            if (o.out) {
                continue;
            }
            double e = obsError(o);
            if ( (e >= 0) && (e < 1e8) ) {
                se += e * e;
                ++n;
            }
        }

        return n ? std::sqrt(se / n) : 1e9;
    }

    // ------------------------------------------------------------ triangulation of new tracks

    int triangulateNew(int frame, double minAngleDeg)
    {
        auto it = obsOfFrame.find(frame);
        if ( it == obsOfFrame.end() ) {
            return 0;
        }
        int added = 0;
        const double cosMin = std::cos(minAngleDeg * kPi / 180.0);
        for (int oi : it->second) {
            const Obs& o = obs[oi];
            if ( o.out || hasPt[o.track] ) {
                continue;
            }
            tryTriangulate(o.track, frame, cosMin, &added);
        }

        return added;
    }

    void tryTriangulate(int ti, int refFrame, double cosMin, int* added)
    {
        std::vector<Mat3> R;
        std::vector<Vec3> C, x;
        std::vector<Vec3> worldRays;
        Vec3 refRay(0, 0, 0);
        for (int oi : obsOfTrack[ti]) {
            const Obs& o = obs[oi];
            if ( o.out || !cams.count(o.frame) ) {
                continue;
            }
            const SolvedCamera& c = cams[o.frame];
            Mat3 Rc = rotOf(c);
            Vec3 r = ray(o, focalOf(o.frame));
            R.push_back(Rc);
            C.push_back( Vec3(c.C[0], c.C[1], c.C[2]) );
            x.push_back(r);
            Vec3 wr = (Rc.transpose() * r).normalized();
            worldRays.push_back(wr);
            if ( (o.frame == refFrame) || (refRay.squaredNorm() == 0) ) {
                refRay = wr;
            }
        }
        if (R.size() < 2) {
            return;
        }
        double minCos = 1;
        for (const Vec3& wr : worldRays) {
            minCos = std::min( minCos, wr.dot(refRay) );
        }
        if (!tripod && minCos > cosMin) {
            return;   // not enough angle yet
        }
        Vec3 X;
        if (tripod) {
            X = refRay * 500.0;
        } else if ( !triangulate(R, C, x, &X) ) {
            return;
        }
        // check the reprojection on all views
        Vec3 keep = pts[ti];
        pts[ti] = X;
        hasPt[ti] = 1;
        int bad = 0, n = 0;
        for (int oi : obsOfTrack[ti]) {
            double e = obsError(obs[oi]);
            if (e < 0) {
                continue;
            }
            ++n;
            if ( e > std::max(4.0, 2.0 * s.outlierPx) ) {
                ++bad;
            }
        }
        if ( (n < 2) || (bad * 3 > n) ) {
            pts[ti] = keep;
            hasPt[ti] = 0;

            return;
        }
        ++*added;
    }

    // ------------------------------------------------------------ registration

    bool registerFrame(int t, int nb)
    {
        auto it = obsOfFrame.find(t);
        if ( it == obsOfFrame.end() ) {
            return false;
        }
        int known = 0;
        for (int oi : it->second) {
            if ( !obs[oi].out && hasPt[obs[oi].track] ) {
                ++known;
            }
        }
        if (known < 8) {
            return false;
        }
        SolvedCamera c = cams[nb];
        cams[t] = c;
        BAOptions bo;
        bo.poseOnlyFrame = true;
        bo.frame = t;
        bo.iterations = 25;
        bundle(bo);
        int good = 0;
        for (int oi : it->second) {
            double e = obsError(obs[oi]);
            if ( (e >= 0) && ( e < std::max(4.0, 2.0 * s.outlierPx) ) ) {
                ++good;
            }
        }
        if (good < 8) {
            cams.erase(t);

            return false;
        }

        return true;
    }

    // ------------------------------------------------------------ free camera

    bool initPair(const Pair& p, double f)
    {
        cams.clear();
        std::fill(hasPt.begin(), hasPt.end(), 0);
        for (Obs& o : obs) {
            o.out = false;
        }
        fShared = f;
        keyA = p.a;
        keyB = p.b;
        std::vector<int> oa, ob;
        common(p.a, p.b, &oa, &ob);
        const int n = (int)oa.size();
        if (n < 12) {
            return false;
        }
        std::vector<Vec3> x1(n), x2(n);
        for (int i = 0; i < n; ++i) {
            x1[i] = ray(obs[oa[i]], f);
            x2[i] = ray(obs[ob[i]], f);
        }
        // RANSAC essential matrix
        const double thr = (1.5 / f) * (1.5 / f);
        std::mt19937 rng(777);
        std::uniform_int_distribution<int> U(0, n - 1);
        Mat3 bestE = Mat3::Zero();
        int bestIn = -1;
        std::vector<int> sample(8);
        for (int it = 0; it < 500; ++it) {
            std::set<int> used;
            for (int j = 0; j < 8; ++j) {
                int id;
                do {
                    id = U(rng);
                } while ( used.count(id) );
                used.insert(id);
                sample[j] = id;
            }
            Mat3 E = essential8(x1, x2, sample);
            int in = 0;
            for (int i = 0; i < n; ++i) {
                if (sampson(E, x1[i], x2[i]) < thr) {
                    ++in;
                }
            }
            if (in > bestIn) {
                bestIn = in;
                bestE = E;
            }
        }
        std::vector<int> inl;
        for (int i = 0; i < n; ++i) {
            if (sampson(bestE, x1[i], x2[i]) < thr) {
                inl.push_back(i);
            }
        }
        if (inl.size() < 10) {
            return false;
        }
        Mat3 E = essential8(x1, x2, inl);
        // decompose
        Eigen::JacobiSVD<Mat3> svd(E, Eigen::ComputeFullU | Eigen::ComputeFullV);
        Mat3 U3 = svd.matrixU(), V3 = svd.matrixV();
        if (U3.determinant() < 0) {
            U3 *= -1;
        }
        if (V3.determinant() < 0) {
            V3 *= -1;
        }
        Mat3 W;
        W << 0, -1, 0, 1, 0, 0, 0, 0, 1;
        Mat3 Rs[2] = { U3 * W * V3.transpose(), U3 * W.transpose() * V3.transpose() };
        Vec3 ts[2] = { U3.col(2), -U3.col(2) };
        int bestFront = -1;
        Mat3 Rb = Mat3::Identity();
        Vec3 tb(0, 0, 1);
        for (int ri = 0; ri < 2; ++ri) {
            for (int tj = 0; tj < 2; ++tj) {
                const Mat3& R2 = Rs[ri];
                Vec3 C2 = -R2.transpose() * ts[tj];
                std::vector<Mat3> R = { Mat3::Identity(), R2 };
                std::vector<Vec3> C = { Vec3::Zero(), C2 };
                int front = 0;
                for (int i : inl) {
                    Vec3 X;
                    std::vector<Vec3> x = { x1[i], x2[i] };
                    if ( triangulate(R, C, x, &X) ) {
                        ++front;
                    }
                }
                if (front > bestFront) {
                    bestFront = front;
                    Rb = R2;
                    tb = ts[tj];
                }
            }
        }
        if (kDebug) {
            std::fprintf(stderr, "initPair %d-%d f %.0f: common %d inliers %zu front %d\n", p.a, p.b, f, n, inl.size(), bestFront);
        }
        if ( bestFront < (int)inl.size() / 2 ) {
            return false;
        }
        SolvedCamera ca, cb;
        ca.f = f;
        cb.f = f;
        setRot(cb, Rb);
        Vec3 C2 = -Rb.transpose() * tb;
        cb.C[0] = C2.x();
        cb.C[1] = C2.y();
        cb.C[2] = C2.z();
        cams[p.a] = ca;
        cams[p.b] = cb;
        keyDist = 1.0;
        // triangulate the inliers
        std::set<int> inSet(inl.begin(), inl.end());
        for (int i = 0; i < n; ++i) {
            if ( !inSet.count(i) ) {
                obs[oa[i]].out = true;   // re-checked at the next outlier pass
                continue;
            }
            int added = 0;
            tryTriangulate(obs[oa[i]].track, p.b, std::cos(0.05 * kPi / 180.0), &added);
        }
        for (Obs& o : obs) {
            o.out = false;
        }
        int np0 = 0;
        for (char c : hasPt) {
            np0 += c;
        }
        BAOptions bo;
        bo.iterations = 30;
        bundle(bo);
        double e = rejectOutliers(s.outlierPx * 2);
        if (kDebug) {
            int np = 0;
            for (char c : hasPt) {
                np += c;
            }
            std::fprintf(stderr, "  points %d -> %d after BA, rms %.3f\n", np0, np, e);
        }

        return true;
    }

    // registers frames around the pair; maxFrames limits how many (focal search)
    bool grow(int maxFrames, double progressBase, double progressSpan)
    {
        std::vector<int> fl = frameList();
        if ( fl.empty() ) {
            return false;
        }
        int lastBA = (int)cams.size();
        int count = (int)cams.size();
        const int total = std::min( (int)fl.size(), maxFrames );
        auto step = [&](int t, int nb) -> bool {
            if ( cams.count(t) ) {
                return true;
            }
            if ( (int)cams.size() >= maxFrames ) {
                return false;
            }
            if ( !registerFrame(t, nb) ) {
                std::ostringstream ss;
                ss << "lost the camera at frame " << t << " (not enough good tracks)";
                lostMessage = ss.str();

                return false;
            }
            triangulateNew(t, 0.5);
            ++count;
            if ( (int)cams.size() >= lastBA * 5 / 4 + 3 ) {
                BAOptions bo;
                bo.freeFocal = cams.size() >= 8;
                bo.iterations = 15;
                bundle(bo);
                rejectOutliers(s.outlierPx * 2);
                for (auto& kv : cams) {
                    triangulateNew(kv.first, 0.5);
                }
                lastBA = (int)cams.size();
            }

            return !cancelled( progressBase + progressSpan * count / std::max(1, total), "solving" );
        };
        // between the keys, then forward, then backward
        for (int t = keyA + 1; t < keyB; ++t) {
            if ( !step(t, t - 1) ) {
                break;
            }
        }
        for (int t = keyB + 1; t <= fl.back(); ++t) {
            if ( !obsOfFrame.count(t) ) {
                break;
            }
            if ( !step(t, t - 1) ) {
                break;
            }
        }
        for (int t = keyA - 1; t >= fl.front(); --t) {
            if ( !obsOfFrame.count(t) ) {
                break;
            }
            if ( !step(t, t + 1) ) {
                break;
            }
        }

        return true;
    }

    double finish(bool full)
    {
        auto pass = [&](bool freeLens, bool freeK2, int iters, double thr) {
            BAOptions bo;
            bo.freeFocal = cams.size() >= 6;
            bo.freeLens = freeLens;
            bo.freeK2 = freeK2;
            bo.iterations = iters;
            bundle(bo);
            rejectOutliers(thr);
            for (auto& kv : cams) {
                triangulateNew(kv.first, 0.3);
            }
        };
        if (!full) {
            pass(false, false, 25, s.outlierPx);

            return rms();
        }
        pass(false, false, 60, s.outlierPx);
        if (s.lens != eLensSolve) {
            if (s.rollingShutter != 0) {
                useRS = true;
            }
            // (the rolling shutter readout is solved in a lens-free pass when there is no lens solve)
            BAOptions bo;
            bo.freeFocal = cams.size() >= 6;
            bo.freeLens = (s.rollingShutter == 2);   // frees only the readout: the lens stays fixed
            bo.iterations = 60;
            bundle(bo);
            rejectOutliers(s.outlierPx);

            return rms();
        }
        if (s.rollingShutter != 0) {
            // rolling shutter model on the solved cameras (readout solved with the lens passes)
            useRS = true;
            pass(false, false, 40, s.outlierPx);
        }
        // lens: k1 first; k2 only when it really improves the fit (no overfitting)
        pass(true, false, 60, s.outlierPx);
        const double e1 = rms();
        const double k1Keep = k1b[0], cKeep[2] = { ctr[0], ctr[1] };
        pass(true, true, 60, s.outlierPx);
        const double e2 = rms();
        if (e2 > e1 * 0.97) {
            k1b[0] = k1Keep;
            k2b[0] = 0;
            ctr[0] = cKeep[0];
            ctr[1] = cKeep[1];
            pass(true, false, 40, s.outlierPx);
        }

        return rms();
    }

    // ------------------------------------------------------------ tripod

    bool initTripod(double f)
    {
        cams.clear();
        std::fill(hasPt.begin(), hasPt.end(), 0);
        for (Obs& o : obs) {
            o.out = false;
        }
        tripod = true;
        fShared = f;
        std::vector<int> fl = frameList();
        if (fl.size() < 2) {
            return false;
        }
        Mat3 K;
        K << f, 0, 0, 0, f, 0, 0, 0, 1;
        Mat3 Ki = K.inverse();
        keyA = fl.front();
        keyB = fl.back();
        SolvedCamera c0;
        c0.f = f;
        cams[keyA] = c0;
        Mat3 Rprev = Mat3::Identity();
        for (size_t i = 1; i < fl.size(); ++i) {
            const int a = fl[i - 1], b = fl[i];
            if (b != a + 1) {
                break;
            }
            std::vector<int> oa, ob;
            common(a, b, &oa, &ob);
            if (oa.size() < 8) {
                std::ostringstream ss;
                ss << "lost the camera at frame " << b << " (not enough good tracks)";
                lostMessage = ss.str();
                break;
            }
            std::vector<Vec2> pa, pb;
            for (size_t j = 0; j < oa.size(); ++j) {
                Vec2 qa = undist(obs[oa[j]].u, obs[oa[j]].v), qb = undist(obs[ob[j]].u, obs[ob[j]].v);
                pa.push_back(qa);
                pb.push_back(qb);
            }
            Mat3 H;
            double med;
            if ( !ransacHomography(pa, pb, 2.0, &H, &med) ) {
                break;
            }
            Mat3 Rr = Ki * H * K;
            double det = Rr.determinant();
            Rr /= std::cbrt(det);
            Rr = orthonormal(Rr);
            Mat3 Rb = Rr * Rprev;
            SolvedCamera cb;
            cb.f = f;
            setRot(cb, Rb);
            cams[b] = cb;
            Rprev = Rb;
        }
        for (auto& kv : cams) {
            triangulateNew(kv.first, 0.0);
        }
        BAOptions bo;
        bo.iterations = 30;
        bundle(bo);
        rejectOutliers(s.outlierPx * 2);

        return cams.size() >= 2;
    }

    // ------------------------------------------------------------ output

    void normaliseScale()
    {
        // median distance of the points from the first key camera = 500 units (5 m at 1 unit = 1 cm)
        if (tripod) {
            return;
        }
        std::vector<double> d;
        const SolvedCamera& c = cams[keyA];
        Vec3 C(c.C[0], c.C[1], c.C[2]);
        for (int i = 0; i < (int)pts.size(); ++i) {
            if (hasPt[i]) {
                d.push_back( (pts[i] - C).norm() );
            }
        }
        if ( d.empty() ) {
            return;
        }
        std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
        const double med = d[d.size() / 2];
        if (med <= 1e-12) {
            return;
        }
        const double sc = 500.0 / med;
        for (auto& kv : cams) {
            for (int j = 0; j < 3; ++j) {
                kv.second.C[j] = C[j] + (kv.second.C[j] - C[j]) * sc;
            }
        }
        for (int i = 0; i < (int)pts.size(); ++i) {
            if (hasPt[i]) {
                pts[i] = C + (pts[i] - C) * sc;
            }
        }
        keyDist *= sc;
    }

    void write(SolveResult* r)
    {
        r->cams.clear();
        for (auto& kv : cams) {
            SolvedCamera c = kv.second;
            c.f = focalOf(kv.first);
            r->cams[kv.first] = c;
        }
        r->k1 = k1b[0];
        r->k2 = k2b[0];
        r->lensCx = ctr[0];
        r->lensCy = ctr[1];
        r->readout = useRS ? rsB[0] : 0.0;
        r->keyA = keyA;
        r->keyB = keyB;
        r->tripod = tripod;
        r->width = w;
        r->height = h;
        // points into the tracks
        for (Track& t : set.tracks) {
            t.solved = false;
        }
        int np = 0;
        for (int i = 0; i < (int)pts.size(); ++i) {
            Track& t = set.tracks[trackIdx[i]];
            t.solved = hasPt[i] != 0;
            if (t.solved) {
                t.X = pts[i].x();
                t.Y = pts[i].y();
                t.Z = pts[i].z();
                ++np;
            }
        }
        r->nPoints = np;
        computeErrors(set, r);
        r->rms = rms();   // solve error: accepted markers only (bad tracks show in their own error)
    }

    void loadFrom(const SolveResult& r)
    {
        cams = r.cams;
        k1b[0] = r.k1;
        k2b[0] = r.k2;
        ctr[0] = r.lensCx;
        ctr[1] = r.lensCy;
        rsB[0] = r.readout;
        useRS = r.readout > 0;
        keyA = r.keyA;
        keyB = r.keyB;
        tripod = r.tripod;
        if ( !cams.empty() ) {
            fShared = cams.count(keyA) ? cams[keyA].f : cams.begin()->second.f;
        }
        if ( cams.count(keyA) && cams.count(keyB) ) {
            const SolvedCamera& a = cams[keyA];
            const SolvedCamera& b = cams[keyB];
            keyDist = std::max( 1e-6, std::sqrt( (b.C[0] - a.C[0]) * (b.C[0] - a.C[0]) + (b.C[1] - a.C[1]) * (b.C[1] - a.C[1]) +
                                                 (b.C[2] - a.C[2]) * (b.C[2] - a.C[2]) ) );
        }
        for (int i = 0; i < (int)trackIdx.size(); ++i) {
            const Track& t = set.tracks[trackIdx[i]];
            if (t.solved) {
                pts[i] = Vec3(t.X, t.Y, t.Z);
                hasPt[i] = 1;
            }
        }
    }
};

} // anonymous namespace

// ================================================================ public

bool
projectPoint(const SolveResult& r, const SolvedCamera& c, double X, double Y, double Z, double* u, double* v)
{
    double p[3] = { X - c.C[0], Y - c.C[1], Z - c.C[2] };
    double xc[3];
    ceres::AngleAxisRotatePoint(c.aa, p, xc);
    if (xc[2] <= 1e-9) {
        return false;
    }
    distortPx(c.f * xc[0] / xc[2], c.f * xc[1] / xc[2], r.width, r.height, r.k1, r.k2, r.lensCx, r.lensCy, u, v);

    return true;
}

bool
projectPointAt(const SolveResult& r, int frame, double X, double Y, double Z, double* u, double* v)
{
    auto it = r.cams.find(frame);
    if ( it == r.cams.end() ) {
        return false;
    }
    if ( !projectPoint(r, it->second, X, Y, Z, u, v) ) {
        return false;
    }
    if (r.readout <= 0) {
        return true;
    }
    // the row depends on the projection: two fixed point steps
    for (int iter = 0; iter < 2; ++iter) {
        auto itn = r.cams.find( frame + ( (*v >= r.height * 0.5) ? 1 : -1 ) );
        if ( itn == r.cams.end() ) {
            return true;
        }
        const double tau = r.readout * std::fabs(*v / std::max(1, r.height) - 0.5);
        SolvedCamera c = it->second;
        for (int i = 0; i < 3; ++i) {
            c.aa[i] += tau * (itn->second.aa[i] - c.aa[i]);
            c.C[i] += tau * (itn->second.C[i] - c.C[i]);
        }
        if ( !projectPoint(r, c, X, Y, Z, u, v) ) {
            return false;
        }
    }

    return true;
}

void
undistortPoint(const SolveResult& r, double u, double v, double* uu, double* vu)
{
    double qx, qy;
    undistortPx(u, v, r.width, r.height, r.k1, r.k2, r.lensCx, r.lensCy, &qx, &qy);
    *uu = r.width * 0.5 + qx;
    *vu = r.height * 0.5 + qy;
}

void
hostPoint(double X, double Y, double Z, double out[3])
{
    out[0] = X;
    out[1] = -Y;
    out[2] = -Z;
}

void
hostCamera(const SolvedCamera& c, double pos[3], double rotDeg[3])
{
    Mat3 R = rotOf(c);                                  // world -> camera (solver axes)
    Mat3 S = Eigen::Vector3d(1, -1, -1).asDiagonal();   // y down / z forward <-> y up / -z forward
    Mat3 M = S * R.transpose() * S;                     // camera -> world (host axes)
    hostPoint(c.C[0], c.C[1], c.C[2], pos);
    const double toDeg = 180.0 / kPi;
    const double ry = -std::asin( std::max( -1.0, std::min(1.0, M(2, 0)) ) );
    const double rx = std::atan2( M(2, 1), M(2, 2) );
    const double rz = std::atan2( M(1, 0), M(0, 0) );
    rotDeg[0] = rx * toDeg;
    rotDeg[1] = ry * toDeg;
    rotDeg[2] = rz * toDeg;
}

void
computeErrors(TrackSet& set, SolveResult* r)
{
    std::map<int, std::pair<double, int> > perFrame;
    double se = 0;
    int n = 0;
    for (Track& t : set.tracks) {
        t.rmsError = 0;
        if (!t.solved) {
            continue;
        }
        double tse = 0;
        int tn = 0;
        for (const auto& m : t.markers) {
            auto it = r->cams.find(m.first);
            if ( it == r->cams.end() ) {
                continue;
            }
            double u, v;
            double e2;
            if ( projectPointAt(*r, m.first, t.X, t.Y, t.Z, &u, &v) ) {
                e2 = (u - m.second.x) * (u - m.second.x) + (v - m.second.y) * (v - m.second.y);
            } else {
                e2 = 1e4;
            }
            tse += e2;
            ++tn;
            std::pair<double, int>& pf = perFrame[m.first];
            pf.first += e2;
            pf.second += 1;
        }
        t.rmsError = tn ? std::sqrt(tse / tn) : 0;
        se += tse;
        n += tn;
    }
    for (auto& kv : r->cams) {
        auto it = perFrame.find(kv.first);
        kv.second.n = (it == perFrame.end()) ? 0 : it->second.second;
        kv.second.rms = (it == perFrame.end() || !it->second.second) ? 0 : std::sqrt(it->second.first / it->second.second);
    }
    r->rms = n ? std::sqrt(se / n) : 0;
}

bool
solveCamera(TrackSet& set, int first, int last, const SolveSettings& sIn, SolveResult* out, const ProgressFn& progress)
{
    const SolveSettings& s = sIn;
    *out = SolveResult();
    out->width = set.width;
    out->height = set.height;
    if ( (set.width <= 0) || (set.height <= 0) ) {
        out->message = "no tracks: track the shot first";

        return false;
    }
    Recon rc(set, first, last, s);
    rc.progress = progress;
    if (rc.trackIdx.size() < 12) {
        out->message = "not enough tracks to solve (need 12 or more long enough tracks)";

        return false;
    }
    const double W = set.width;
    std::vector<double> guesses;
    if ( ( (s.focalMode == eFocalKnown) || (s.focalMode == eFocalApproximate) ) && (s.focalPx > 0) ) {
        guesses.push_back(s.focalPx);
    } else {
        // wide / normal / tele on the plate width (35 mm equivalents about 22, 43, 86 mm): the final
        // bundle adjustment converges from any of them; the search only avoids a wrong basin
        const double g[3] = { 0.6, 1.2, 2.4 };
        for (double x : g) {
            guesses.push_back(x * W);
        }
    }
    bool tripod = (s.motion == eMotionTripod);
    std::string note;
    Recon::Pair pair;
    if (!tripod) {
        if ( rc.cancelled(0.0, "choosing keyframes") ) {
            out->message = "stopped";

            return false;
        }
        pair = rc.choosePair();
        if (pair.n == 0) {
            out->message = "no pair of frames shares enough tracks: track again with more features or longer tracks";

            return false;
        }
        if (pair.parallax < 0.8) {
            tripod = true;
            note = " (very little parallax: solved as a rotation-only camera)";
        }
    }
    // focal search on a section of the shot: the guesses run in parallel (one core each)
    double bestF = guesses[0], bestErr = 1e18;
    std::vector<double> candidates;
    if (guesses.size() > 1) {
        if ( rc.cancelled(0.05, "finding the focal length") ) {
            out->message = "stopped";

            return false;
        }
        struct Trial { double f = 0, score = 1e18; };
        std::vector<Trial> trials( guesses.size() );
        parallelFor( (int)guesses.size(), [&](int gi) {
            Recon trial(set, first, last, s);
            trial.threads = 1;
            bool ok;
            if (tripod) {
                ok = trial.initTripod(guesses[gi]);
                if (ok) {
                    trial.finish(false);
                }
            } else {
                ok = trial.initPair(pair, guesses[gi]);
                if (ok) {
                    trial.grow( (pair.b - pair.a) + 15, 0, 0 );
                    trial.finish(false);
                }
            }
            if (!ok) {
                return;
            }
            const double e = trial.rms();
            const double f = trial.medianFocal();
            int np = 0;
            for (char c : trial.hasPt) {
                np += c;
            }
            // coverage: frames registered on the section and points kept; a guess that keeps
            // few points / frames looks precise but is not an answer
            const int section = tripod ? (int)trial.frameList().size() : std::min( (int)trial.frameList().size(), (pair.b - pair.a) + 15 );
            const double frameCov = (double)trial.cams.size() / std::max(1, section);
            const double ptCov = (double)np / std::max(1, tripod ? (int)trial.trackIdx.size() : pair.n);
            const bool atBound = (f <= 0.1 * W * 1.01) || (f >= 30.0 * W * 0.99);
            const double cov = std::min(1.0, frameCov) * std::min(1.0, ptCov * 1.5);
            trials[gi].f = f;
            trials[gi].score = (e + 0.05) * (atBound ? 3.0 : 1.0) / std::max(1e-3, cov * cov);
            if (kDebug) {
                std::fprintf(stderr, "guess %.0f -> f %.0f rms %.3f frames %zu/%d points %d score %.3f\n", guesses[gi], f, e,
                             trial.cams.size(), section, np, trials[gi].score);
            }
        });
        for (const Trial& t : trials) {
            if (t.score < bestErr) {
                bestErr = t.score;
                bestF = t.f;
            }
        }
        // close scores: the section cannot tell them apart (long lenses, short tracks); the full solves decide
        std::sort(trials.begin(), trials.end(), [](const Trial& a, const Trial& b) { return a.score < b.score; });
        for (const Trial& t : trials) {
            if ( (t.score <= bestErr * 1.15) && (t.score < 1e17) ) {
                bool dup = false;
                for (double c : candidates) {
                    dup = dup || std::fabs(c - t.f) < 0.05 * t.f;
                }
                if (!dup && candidates.size() < 3) {
                    candidates.push_back(t.f);
                }
            }
        }
    }
    if ( candidates.empty() ) {
        candidates.push_back(bestF);
    }
    const auto T0 = std::chrono::steady_clock::now();
    auto lap = [&](const char* what) {
        if (kDebug) {
            std::fprintf(stderr, "[%.2f s] %s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - T0).count(), what);
        }
    };
    lap("focal search done");
    // full solve (each close focal candidate; the lowest error over the most frames wins)
    std::unique_ptr<Recon> best;
    double bestScore = 1e18;
    std::string lost;
    for (size_t ci = 0; ci < candidates.size(); ++ci) {
        std::unique_ptr<Recon> r( new Recon(set, first, last, s) );
        r->progress = progress;
        const double base = 0.3 + 0.6 * ci / candidates.size(), span = 0.6 / candidates.size();
        bool ok;
        if (tripod) {
            ok = r->initTripod(candidates[ci]);
        } else {
            ok = r->initPair(pair, candidates[ci]);
            if (ok) {
                ok = r->grow(1 << 30, base, span * 0.8);
            }
        }
        if (!ok) {
            lost = r->lostMessage;
            continue;
        }
        if ( r->cancelled(base + span * 0.8, "bundle adjustment") ) {
            out->message = "stopped";

            return false;
        }
        r->finish(true);
        const double sc = r->rms() / std::max(0.05, (double)r->cams.size() / std::max(1, (int)r->frameList().size()));
        if (kDebug) {
            std::fprintf(stderr, "candidate f %.0f -> f %.0f rms %.3f frames %zu score %.3f\n", candidates[ci], r->medianFocal(), r->rms(),
                         r->cams.size(), sc);
        }
        if (sc < bestScore) {
            bestScore = sc;
            best = std::move(r);
        }
    }
    if (!best) {
        out->message = lost.empty() ? "could not start the solve: track again or change the focal settings" : lost;

        return false;
    }
    Recon& rc2 = *best;
    lap("final done");
    rc2.normaliseScale();
    rc2.write(out);
    out->ok = true;
    std::ostringstream ss;
    ss.precision(2);
    ss << std::fixed << "solved " << out->cams.size() << " frames, " << out->nPoints << " points, error " << out->rms << " px" << note;
    if ( !rc2.lostMessage.empty() ) {
        ss << " - " << rc2.lostMessage;
    }
    out->message = ss.str();
    if (progress) {
        progress(1.0, "done");
    }

    return true;
}

bool
refineSolve(TrackSet& set, const SolveSettings& s, SolveResult* io, const ProgressFn& progress)
{
    if ( !io->ok || io->cams.empty() ) {
        io->message = "nothing to refine: solve first";

        return false;
    }
    const int first = io->cams.begin()->first, last = io->cams.rbegin()->first;
    Recon rc(set, first, last, s);
    rc.progress = progress;
    rc.loadFrom(*io);
    if (s.rollingShutter != 0) {
        rc.useRS = true;
        if (s.rollingShutter == 1) {
            rc.rsB[0] = s.readout;
        }
    } else {
        rc.useRS = false;
        rc.rsB[0] = 0;
    }
    if ( (s.lens == eLensKnown) ) {
        rc.k1b[0] = s.k1;
        rc.k2b[0] = s.k2;
        rc.ctr[0] = s.lensCx;
        rc.ctr[1] = s.lensCy;
    }
    if ( (s.focalMode == eFocalKnown) && (s.focalPx > 0) ) {
        rc.fShared = s.focalPx;
        for (auto& kv : rc.cams) {
            kv.second.f = s.focalPx;
        }
    }
    if ( rc.cancelled(0.1, "refining") ) {
        io->message = "stopped";

        return false;
    }
    for (auto& kv : rc.cams) {
        rc.triangulateNew(kv.first, 0.3);
    }
    rc.finish(true);
    rc.write(io);
    io->ok = true;
    std::ostringstream ss;
    ss.precision(2);
    ss << std::fixed << "refined: " << io->cams.size() << " frames, " << io->nPoints << " points, error " << io->rms << " px";
    io->message = ss.str();
    if (progress) {
        progress(1.0, "done");
    }

    return true;
}

// ================================================================ lens from lines

namespace {

struct LineCost
{
    LineCost(double u, double v, double w, double h)
    {
        hwn = std::max(w, h) * 0.5;
        xn0 = (u - w * 0.5) / hwn;
        yn0 = (v - h * 0.5) / hwn;
    }

    // line: x cos(t) + y sin(t) = rho, in undistorted normalised coordinates
    template <typename T>
    bool operator()(const T* k1, const T* k2, const T* ctr, const T* line, T* r) const
    {
        T x = T(xn0) - ctr[0], y = T(yn0) - ctr[1];
        T r2 = x * x + y * y;
        T d = T(1) + k1[0] * r2 + k2[0] * r2 * r2;
        T xu = x / d + ctr[0], yu = y / d + ctr[1];
        r[0] = (xu * ceres::cos(line[0]) + yu * ceres::sin(line[0]) - line[1]) * T(hwn) * d;

        return true;
    }

    double xn0, yn0, hwn;
};

} // anonymous namespace

bool
lensFromLines(const std::vector<std::vector<std::pair<double, double> > >& linesIn, int width, int height,
              bool useK2, bool solveCenter, LensLinesResult* out)
{
    *out = LensLinesResult();
    std::vector<std::vector<std::pair<double, double> > > lines;
    int nPts = 0;
    for (const auto& l : linesIn) {
        if (l.size() >= 3) {
            lines.push_back(l);
            nPts += (int)l.size();
        }
    }
    if (lines.size() < 2) {
        out->message = "draw at least 2 lines of 3 or more points along straight edges";

        return false;
    }
    useK2 = useK2 && lines.size() >= 4 && nPts >= 20;
    solveCenter = solveCenter && lines.size() >= 6;
    const double hwn = std::max(width, height) * 0.5;
    double k1[1] = { 0 }, k2[1] = { 0 }, ctr[2] = { 0, 0 };
    std::vector<std::array<double, 2> > lp( lines.size() );
    // initial lines: through the first and last points
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto& a = lines[i].front();
        const auto& b = lines[i].back();
        const double ax = (a.first - width * 0.5) / hwn, ay = (a.second - height * 0.5) / hwn;
        const double bx = (b.first - width * 0.5) / hwn, by = (b.second - height * 0.5) / hwn;
        const double t = std::atan2(bx - ax, -(by - ay));   // normal of the segment
        lp[i][0] = t;
        lp[i][1] = ax * std::cos(t) + ay * std::sin(t);
    }
    auto measure = [&]() {
        double se = 0;
        int n = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            for (const auto& p : lines[i]) {
                LineCost c(p.first, p.second, width, height);
                double r;
                c(k1, k2, ctr, lp[i].data(), &r);
                se += r * r;
                ++n;
            }
        }

        return n ? std::sqrt(se / n) : 0.0;
    };
    auto solveStage = [&](bool lens, bool k2Free, bool cFree) {
        ceres::Problem pb;
        for (size_t i = 0; i < lines.size(); ++i) {
            for (const auto& p : lines[i]) {
                pb.AddResidualBlock(new ceres::AutoDiffCostFunction<LineCost, 1, 1, 1, 2, 2>( new LineCost(p.first, p.second, width, height) ),
                                    new ceres::HuberLoss(2.0), k1, k2, ctr, lp[i].data() );
            }
        }
        if (!lens) {
            pb.SetParameterBlockConstant(k1);
        } else {
            pb.SetParameterLowerBound(k1, 0, -0.8);
            pb.SetParameterUpperBound(k1, 0, 0.8);
        }
        if (!k2Free) {
            pb.SetParameterBlockConstant(k2);
        } else {
            pb.SetParameterLowerBound(k2, 0, -0.8);
            pb.SetParameterUpperBound(k2, 0, 0.8);
        }
        if (!cFree) {
            pb.SetParameterBlockConstant(ctr);
        } else {
            for (int j = 0; j < 2; ++j) {
                pb.SetParameterLowerBound(ctr, j, -0.15);
                pb.SetParameterUpperBound(ctr, j, 0.15);
            }
        }
        ceres::Solver::Options o;
        o.max_num_iterations = 100;
        o.linear_solver_type = ceres::DENSE_QR;
        o.logging_type = ceres::SILENT;
        ceres::Solver::Summary sum;
        ceres::Solve(o, &pb, &sum);
    };
    solveStage(false, false, false);     // best straight lines with no correction
    out->rmsBefore = measure();
    solveStage(true, false, false);
    if (useK2) {
        // k2 only when it clearly straightens the lines more (no overfitting)
        const double e1 = measure(), k1Keep = k1[0];
        solveStage(true, true, false);
        if (measure() > e1 * 0.95) {
            k1[0] = k1Keep;
            k2[0] = 0;
            useK2 = false;
            solveStage(true, false, false);
        }
    }
    if (solveCenter) {
        solveStage(true, useK2, true);
    }
    out->k1 = k1[0];
    out->k2 = k2[0];
    out->cx = ctr[0];
    out->cy = ctr[1];
    out->rmsPx = measure();
    std::ostringstream ss;
    ss.precision(4);
    ss << std::fixed << "lens from " << lines.size() << " lines: k1 " << out->k1;
    if (useK2) {
        ss << ", k2 " << out->k2;
    }
    ss.precision(2);
    ss << ", straightness " << out->rmsBefore << " -> " << out->rmsPx << " px";
    out->message = ss.str();

    return true;
}

// ================================================================ COLMAP export

bool
writeColmap(const std::string& folder, const TrackSet& set, const SolveResult& r, const double Rhost[9], double scale,
            const double Thost[3], const std::string& namePattern, std::string* message)
{
    if ( !r.ok || r.cams.empty() ) {
        *message = "solve first";

        return false;
    }
    // scene setup in solver axes (y down, z forward): S = diag(1, -1, -1); R_sim = S Rh S, t_sim = S T
    Mat3 Rh;
    Rh << Rhost[0], Rhost[1], Rhost[2], Rhost[3], Rhost[4], Rhost[5], Rhost[6], Rhost[7], Rhost[8];
    const Mat3 S = Eigen::Vector3d(1, -1, -1).asDiagonal();
    const Mat3 Rsim = S * Rh * S;
    const Vec3 tsim = S * Vec3(Thost[0], Thost[1], Thost[2]);
    auto toWorld = [&](const Vec3& X) { return Rsim * (X * scale) + tsim; };
    std::string dir = folder;
    while ( !dir.empty() && (dir.back() == '/' || dir.back() == '\\') ) {
        dir.pop_back();
    }
    const std::string sep = "/";
    std::ofstream fc( (dir + sep + "cameras.txt").c_str() ), fi( (dir + sep + "images.txt").c_str() ), fp( (dir + sep + "points3D.txt").c_str() );
    if (!fc || !fi || !fp) {
        *message = "cannot write in " + folder + " (does the folder exist?)";

        return false;
    }
    fc.precision(12);
    fi.precision(12);
    fp.precision(12);
    const double hwn = std::max(r.width, r.height) * 0.5;
    // one camera, or one per frame when the focal changes (zoom)
    bool zoom = false;
    const double f0 = r.cams.begin()->second.f;
    for (const auto& kv : r.cams) {
        zoom = zoom || std::fabs(kv.second.f - f0) > 1e-6 * f0;
    }
    fc << "# Camera list with one line of data per camera:\n#   CAMERA_ID, MODEL, WIDTH, HEIGHT, PARAMS[]\n";
    std::map<int, int> camId, imgId;
    int nextCam = 1, nextImg = 1;
    for (const auto& kv : r.cams) {
        imgId[kv.first] = nextImg++;
        if (zoom || nextCam == 1) {
            const double f = kv.second.f;
            const double k = r.k1 * (f / hwn) * (f / hwn);
            fc << nextCam << " SIMPLE_RADIAL " << r.width << " " << r.height << " " << f << " " << r.width * 0.5 << " " << r.height * 0.5
               << " " << k << "\n";
            camId[kv.first] = nextCam++;
        } else {
            camId[kv.first] = 1;
        }
    }
    // 2D points per image, index of each track's observation
    std::map<int, std::vector<std::pair<int, std::pair<double, double> > > > obs;   // frame -> (point id, xy)
    std::map<int, std::vector<std::pair<int, int> > > trackOfPoint;                 // point id -> (image id, 2D index)
    std::map<int, int> pointId;
    int nextPt = 1;
    for (const Track& t : set.tracks) {
        if (!t.solved || !t.enabled) {
            continue;
        }
        const int pid = nextPt++;
        pointId[t.id] = pid;
        for (const auto& m : t.markers) {
            if ( !r.cams.count(m.first) ) {
                continue;
            }
            std::vector<std::pair<int, std::pair<double, double> > >& v = obs[m.first];
            trackOfPoint[pid].push_back( std::make_pair( imgId[m.first], (int)v.size() ) );
            v.push_back( std::make_pair( pid, std::make_pair(m.second.x, m.second.y) ) );
        }
    }
    fi << "# Image list with two lines of data per image:\n#   IMAGE_ID, QW, QX, QY, QZ, TX, TY, TZ, CAMERA_ID, NAME\n"
       << "#   POINTS2D[] as (X, Y, POINT3D_ID)\n";
    for (const auto& kv : r.cams) {
        const Mat3 R = rotOf(kv.second) * Rsim.transpose();
        const Vec3 C = toWorld( Vec3(kv.second.C[0], kv.second.C[1], kv.second.C[2]) );
        const Vec3 tt = -R * C;
        Eigen::Quaterniond q(R);
        char name[512];
        std::snprintf(name, sizeof(name), namePattern.c_str(), kv.first);
        fi << imgId[kv.first] << " " << q.w() << " " << q.x() << " " << q.y() << " " << q.z() << " " << tt.x() << " " << tt.y() << " " << tt.z()
           << " " << camId[kv.first] << " " << name << "\n";
        const auto it = obs.find(kv.first);
        if ( it != obs.end() ) {
            for (size_t i = 0; i < it->second.size(); ++i) {
                fi << (i ? " " : "") << it->second[i].second.first << " " << it->second[i].second.second << " " << it->second[i].first;
            }
        }
        fi << "\n";
    }
    fp << "# 3D point list with one line of data per point:\n#   POINT3D_ID, X, Y, Z, R, G, B, ERROR, TRACK[] as (IMAGE_ID, POINT2D_IDX)\n";
    for (const Track& t : set.tracks) {
        auto it = pointId.find(t.id);
        if ( it == pointId.end() ) {
            continue;
        }
        const Vec3 X = toWorld( Vec3(t.X, t.Y, t.Z) );
        fp << it->second << " " << X.x() << " " << X.y() << " " << X.z() << " 128 128 128 " << t.rmsError;
        for (const auto& o : trackOfPoint[it->second]) {
            fp << " " << o.first << " " << o.second;
        }
        fp << "\n";
    }
    std::ostringstream ss;
    ss << "COLMAP model written: " << r.cams.size() << " images, " << pointId.size() << " points (" << folder << ")";
    *message = ss.str();

    return true;
}

// ================================================================ result text

std::string
SolveResult::serialize() const
{
    std::ostringstream o;
    o.precision(12);
    o << "SOLVSOLVE 3 " << (ok ? 1 : 0) << " " << width << " " << height << " " << k1 << " " << k2 << " " << lensCx << " " << lensCy << " "
      << readout << " " << rms << " "
      << keyA << " " << keyB << " " << (tripod ? 1 : 0) << " " << nPoints << " " << cams.size() << "\n";
    for (const auto& kv : cams) {
        const SolvedCamera& c = kv.second;
        o << kv.first << " " << c.aa[0] << " " << c.aa[1] << " " << c.aa[2] << " " << c.C[0] << " " << c.C[1] << " " << c.C[2]
          << " " << c.f << " " << c.rms << " " << c.n << "\n";
    }

    return o.str();
}

bool
SolveResult::deserialize(const std::string& s)
{
    *this = SolveResult();
    if ( s.empty() ) {
        return true;
    }
    std::istringstream in(s);
    std::string magic;
    int ver = 0, okI = 0, tri = 0;
    size_t n = 0;
    in >> magic >> ver >> okI >> width >> height >> k1 >> k2;
    if (ver >= 2) {
        in >> lensCx >> lensCy;
    }
    if (ver >= 3) {
        in >> readout;
    }
    in >> rms >> keyA >> keyB >> tri >> nPoints >> n;
    if ( !in || (magic != "SOLVSOLVE") || (ver < 1) || (ver > 3) ) {
        *this = SolveResult();

        return false;
    }
    ok = okI != 0;
    tripod = tri != 0;
    for (size_t i = 0; i < n; ++i) {
        int f;
        SolvedCamera c;
        in >> f >> c.aa[0] >> c.aa[1] >> c.aa[2] >> c.C[0] >> c.C[1] >> c.C[2] >> c.f >> c.rms >> c.n;
        if (!in) {
            *this = SolveResult();

            return false;
        }
        cams[f] = c;
    }

    return true;
}

} // namespace SolvTrack
