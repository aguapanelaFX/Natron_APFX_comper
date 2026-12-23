/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvSolve.h"
#include "SolvBundle.h"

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
#include <climits>
#include <iomanip>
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
    double weight;
    bool out;       // rejected (outlier)
};

class Recon
{
public:
    Recon(TrackSet& set, int first, int last, const SolveSettings& s, const std::vector<SurveyPoint>* survey = nullptr)
        : set(set), s(s), first(first), last(last)
    {
        std::map<int, const SurveyPoint*> known; // by track id
        if (survey) {
            for (const SurveyPoint& p : *survey) {
                known[p.track] = &p;
            }
        }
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
            const auto place = known.find(t.id);
            if ( ( place == known.end() ) ? (n < std::max(2, s.minTrackLength)) : (n < 1) ) {
                continue;
            }
            const int ti = (int)trackIdx.size();
            trackIdx.push_back((int)i);
            obsOfTrack.push_back(std::vector<int>());
            if ( place != known.end() ) {
                const SurveyPoint& p = *place->second;
                anchorOf.push_back( (int)anchors.size() );
                Anchor a;
                a.X = Vec3(p.X, -p.Y, -p.Z);    // host axes -> solver axes
                a.tolerance = std::max(0., p.tolerance);
                a.ti = ti;
                anchors.push_back(a);
            } else {
                anchorOf.push_back(-1);
            }
            for (const auto& m : t.markers) {
                if (m.first < first || m.first > last) {
                    continue;
                }
                Obs o;
                o.track = ti;
                o.frame = m.first;
                o.u = m.second.x;
                o.v = m.second.y;
                o.weight = t.weight;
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
    struct Anchor { Vec3 X; double tolerance; int ti; };
    std::vector<Anchor> anchors;                // survey points on these frames
    std::vector<int> anchorOf;                  // solver track -> anchor, -1 = none
    double anchorSize = 1;                      // size of the survey
    bool held = false;                          // the anchors hold the solve (it is in survey space)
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
    int threads = 0;        // 0 = all cores
    double lossScale = 1.5; // Cauchy loss (pixels); tightened to the real noise of the tracks at the end
    double sigma[eBASharedCount] = { 0, 0, 0, 0, 0, 0 };   // uncertainty of the shared values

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
        const auto itc = cams.find(o.frame);
        if ( !hasPt[o.track] || ( itc == cams.end() ) ) {
            return -1;
        }
        double u, v;
        SolvedCamera c = itc->second;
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
        if ( !project(c, varying() ? c.f : fShared, pts[o.track], &u, &v) ) {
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
        typedef Eigen::Matrix<double, 9, 1> V9;
        Eigen::Matrix<double, 9, 9> A = Eigen::Matrix<double, 9, 9>::Zero();
        for (size_t i = 0; i < a.size(); ++i) {
            Vec3 p = Ta * Vec3(a[i].x(), a[i].y(), 1), q = Tb * Vec3(b[i].x(), b[i].y(), 1);
            V9 r1, r2;
            r1 << -p.x(), -p.y(), -1, 0, 0, 0, q.x() * p.x(), q.x() * p.y(), q.x();
            r2 << 0, 0, 0, -p.x(), -p.y(), -1, q.y() * p.x(), q.y() * p.y(), q.y();
            A.noalias() += r1 * r1.transpose() + r2 * r2.transpose();
        }
        Eigen::SelfAdjointEigenSolver<Eigen::Matrix<double, 9, 9> > es(A);
        const V9 hv = es.eigenvectors().col(0);
        Mat3 H;
        H << hv(0), hv(1), hv(2), hv(3), hv(4), hv(5), hv(6), hv(7), hv(8);

        return Tb.inverse() * H * Ta;
    }

    // exact homography of 4 points (RANSAC samples)
    static bool homography4(const Vec2* a, const Vec2* b, Mat3* H)
    {
        Eigen::Matrix<double, 8, 8> A;
        Eigen::Matrix<double, 8, 1> r;
        const double sc = 1e-3;     // keeps the system well scaled
        for (int i = 0; i < 4; ++i) {
            const double x = a[i].x() * sc, y = a[i].y() * sc, X = b[i].x() * sc, Y = b[i].y() * sc;
            A.row(2 * i) << x, y, 1, 0, 0, 0, -X * x, -X * y;
            A.row(2 * i + 1) << 0, 0, 0, x, y, 1, -Y * x, -Y * y;
            r[2 * i] = X;
            r[2 * i + 1] = Y;
        }
        const Eigen::Matrix<double, 8, 1> h = A.partialPivLu().solve(r);
        if ( !h.allFinite() ) {
            return false;
        }
        *H << h[0], h[1], h[2] / sc, h[3], h[4], h[5] / sc, h[6] * sc, h[7] * sc, 1;

        return true;
    }

    static double transferErr(const Mat3& H, const Vec2& a, const Vec2& b)
    {
        Vec3 p = H * Vec3(a.x(), a.y(), 1);
        if (std::fabs(p.z()) < 1e-12) {
            return 1e9;
        }

        return ( Vec2(p.x() / p.z(), p.y() / p.z()) - b ).norm();
    }

    // parallax = average distance (capped) to the best homography: also counts when most points lie on one plane
    static bool ransacHomography(const std::vector<Vec2>& a, const std::vector<Vec2>& b, double thr, Mat3* Hout, double* parallax)
    {
        const int n = (int)a.size();
        if (n < 8) {
            return false;
        }
        std::mt19937 rng(12345);
        std::uniform_int_distribution<int> U(0, n - 1);
        int bestIn = -1;
        Mat3 best = Mat3::Identity();
        Vec2 sa[4], sb[4];
        int maxIt = 200;
        for (int it = 0; it < maxIt; ++it) {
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
            Mat3 H;
            if ( !homography4(sa, sb, &H) ) {
                continue;
            }
            int in = 0;
            for (int i = 0; i < n; ++i) {
                if (transferErr(H, a[i], b[i]) < thr) {
                    ++in;
                }
            }
            if (in > bestIn) {
                bestIn = in;
                best = H;
                // enough samples to be 99.9 % sure of a clean one
                const double w4 = std::pow( (double)in / n, 4 );
                maxIt = std::min( maxIt, 10 + (int)( std::log(1e-3) / std::log( std::min( std::max(1 - w4, 1e-9), 1 - 1e-9 ) ) ) );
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
        double sum = 0;
        for (int i = 0; i < n; ++i) {
            sum += std::min( 8.0, transferErr(best, a[i], b[i]) );
        }
        *parallax = sum / n;
        *Hout = best;

        return true;
    }

    static Mat3 essential8(const std::vector<Vec3>& x1, const std::vector<Vec3>& x2, const std::vector<int>& ids)
    {
        // Hartley normalisation: without it long lenses (tiny ray angles) are badly conditioned
        Mat3 T[2];
        const std::vector<Vec3>* xs[2] = { &x1, &x2 };
        for (int q = 0; q < 2; ++q) {
            Vec2 c(0, 0);
            for (int id : ids) {
                c += (*xs[q])[id].head<2>();
            }
            c /= (double)ids.size();
            double d = 0;
            for (int id : ids) {
                d += ( (*xs[q])[id].head<2>() - c ).norm();
            }
            d /= (double)ids.size();
            const double sc = d > 1e-12 ? std::sqrt(2.0) / d : 1.0;
            T[q] << sc, 0, -sc * c.x(), 0, sc, -sc * c.y(), 0, 0, 1;
        }
        typedef Eigen::Matrix<double, 9, 1> V9;
        Eigen::Matrix<double, 9, 9> A = Eigen::Matrix<double, 9, 9>::Zero();
        for (int id : ids) {
            const Vec3 a = T[0] * x1[id], b = T[1] * x2[id];
            V9 r;
            r << b.x() * a.x(), b.x() * a.y(), b.x(), b.y() * a.x(), b.y() * a.y(), b.y(), a.x(), a.y(), 1;
            A.noalias() += r * r.transpose();
        }
        Eigen::SelfAdjointEigenSolver<Eigen::Matrix<double, 9, 9> > es(A);
        const V9 e = es.eigenvectors().col(0);
        Mat3 E;
        E << e(0), e(1), e(2), e(3), e(4), e(5), e(6), e(7), e(8);
        E = T[1].transpose() * E * T[0];
        Eigen::JacobiSVD<Mat3> s2(E, Eigen::ComputeFullU | Eigen::ComputeFullV);
        Eigen::Vector3d sv(1, 1, 0);

        return s2.matrixU() * sv.asDiagonal() * s2.matrixV().transpose();
    }

    // camera motions that explain a plane seen in both views (Ma et al., "An Invitation to 3-D Vision"):
    // up to 4 (R, t), H in normalised coordinates
    static void motionsFromPlane(const Mat3& Hin, const std::vector<Vec3>& x1, const std::vector<Vec3>& x2, std::vector<std::pair<Mat3, Vec3> >* out)
    {
        Mat3 H = Hin / Eigen::JacobiSVD<Mat3>(Hin).singularValues()(1);
        int pos = 0;
        for (size_t i = 0; i < x1.size(); ++i) {
            pos += x2[i].dot(H * x1[i]) > 0 ? 1 : -1;
        }
        if (pos < 0) {
            H = -H;
        }
        Eigen::SelfAdjointEigenSolver<Mat3> es(H.transpose() * H);
        const double s1 = es.eigenvalues()(2), s3 = es.eigenvalues()(0);
        if (s1 - s3 < 1e-9) {
            return;     // rotation only
        }
        Vec3 v1 = es.eigenvectors().col(2), v2 = es.eigenvectors().col(1), v3 = es.eigenvectors().col(0);
        const double a = std::sqrt( std::max(0., 1 - s3) / (s1 - s3) ), b = std::sqrt( std::max(0., s1 - 1) / (s1 - s3) );
        for (int q = 0; q < 2; ++q) {
            const Vec3 u = a * v1 + (q ? -b : b) * v3;
            Mat3 U, W;
            U << v2, u, v2.cross(u);
            const Vec3 Hv = H * v2, Hu = H * u;
            W << Hv, Hu, Hv.cross(Hu);
            const Mat3 R = orthonormal( W * U.transpose() );
            const Vec3 t = (H - R) * v2.cross(u);
            if (t.norm() > 1e-9) {
                out->push_back( std::make_pair(R, t.normalized()) );
                out->push_back( std::make_pair(R, -t.normalized()) );
            }
        }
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
        Eigen::Matrix4d A = Eigen::Matrix4d::Zero();
        for (int i = 0; i < n; ++i) {
            Eigen::Matrix<double, 3, 4> P;
            P.block<3, 3>(0, 0) = R[i];
            P.col(3) = -R[i] * C[i];
            const Eigen::Vector4d r1 = ( x[i].x() * P.row(2) - P.row(0) ).transpose();
            const Eigen::Vector4d r2 = ( x[i].y() * P.row(2) - P.row(1) ).transpose();
            A.noalias() += r1 * r1.transpose() + r2 * r2.transpose();
        }
        Eigen::SelfAdjointEigenSolver<Eigen::Matrix4d> es(A);
        const Eigen::Vector4d Xh = es.eigenvectors().col(0);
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
        std::vector<Pair> pairs;
        for (size_t ia = 0; ia < fl.size(); ia += stepA) {
            for (int g : gaps) {
                if (fl[ia] + g <= fl.back()) {
                    Pair p;
                    p.a = fl[ia];
                    p.b = fl[ia] + g;
                    pairs.push_back(p);
                }
            }
        }
        parallelFor( (int)pairs.size(), [&](int ip) {
            Pair& p = pairs[ip];
            std::vector<int> oa, ob;
            common(p.a, p.b, &oa, &ob);
            const int n = (int)oa.size();
            if (n < 20) {
                return;
            }
            std::vector<Vec2> pa(n), pb(n);
            for (int i = 0; i < n; ++i) {
                pa[i] = Vec2(obs[oa[i]].u, obs[oa[i]].v);
                pb[i] = Vec2(obs[ob[i]].u, obs[ob[i]].v);
            }
            Mat3 H;
            double med = 0;
            if ( ransacHomography(pa, pb, 1.5, &H, &med) ) {
                p.n = n;
                p.parallax = med;
            }
        }, 2);
        for (const Pair& p : pairs) {
            const double score = std::sqrt( (double)p.n ) * std::min(p.parallax, 6.0);
            if ( (p.n > 0) && (score > bestScore) ) {
                bestScore = score;
                best = p;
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
        double tolerance = 1e-5;
    };

    // shared settings of a problem on the given cameras
    void setupProblem(BAProblem* pb, std::map<int, int>* camIdx)
    {
        pb->width = w;
        pb->height = h;
        pb->shared[eBAFocal] = fShared;
        pb->shared[eBAK1] = k1b[0];
        pb->shared[eBAK2] = k2b[0];
        pb->shared[eBACx] = ctr[0];
        pb->shared[eBACy] = ctr[1];
        pb->shared[eBAReadout] = rsB[0];
        pb->sharedMin[eBAFocal] = 0.1 * w;
        pb->sharedMax[eBAFocal] = 30.0 * w;
        pb->perFrameFocal = varying();
        pb->lossScale = lossScale;
        pb->threads = threads;
        for (const auto& kv : cams) {
            (*camIdx)[kv.first] = (int)pb->cams.size();
            BACamera c;
            for (int i = 0; i < 3; ++i) {
                c.p[i] = kv.second.aa[i];
                c.p[3 + i] = kv.second.C[i];
            }
            c.p[6] = kv.second.f;
            c.fixedC = tripod;
            pb->cams.push_back(c);
            pb->camFrame.push_back(kv.first);
        }
    }

    void bundle(const BAOptions& bo)
    {
        BAProblem pb;
        std::map<int, int> camIdx;
        setupProblem(&pb, &camIdx);
        std::vector<int> ptOf;
        for (int ti = 0; ti < (int)pts.size(); ++ti) {
            if (!hasPt[ti]) {
                continue;
            }
            const size_t before = pb.obs.size();
            for (int oi : obsOfTrack[ti]) {
                const Obs& o = obs[oi];
                auto it = camIdx.find(o.frame);
                if ( o.out || ( it == camIdx.end() ) ) {
                    continue;
                }
                BAObs b;
                b.cam = it->second;
                b.pt = (int)ptOf.size();
                b.u = o.u;
                b.v = o.v;
                b.weight = o.weight;
                if (useRS) {
                    // the row sees the camera between this frame and the next (below the middle) or previous one
                    auto itn = camIdx.find( o.frame + ( (o.v >= h * 0.5) ? 1 : -1 ) );
                    if ( itn != camIdx.end() ) {
                        b.cam1 = itn->second;
                        b.frac = std::fabs(o.v / h - 0.5);
                    }
                }
                pb.obs.push_back(b);
            }
            if (pb.obs.size() > before) {
                ptOf.push_back(ti);
                pb.pts.push_back(pts[ti]);
            }
        }
        if ( pb.obs.empty() ) {
            return;
        }
        if (held) {
            pb.anchor = pb.pts;
            pb.anchorWeight.assign(pb.pts.size(), 0.);
            for (size_t i = 0; i < ptOf.size(); ++i) {
                const int a = anchorOf[ptOf[i]];
                if (a >= 0) {
                    const double sigma = anchors[a].tolerance > 0 ? anchors[a].tolerance : 1e-6 * anchorSize;
                    pb.anchor[i] = anchors[a].X;
                    pb.anchorWeight[i] = 1. / (sigma * sigma);
                }
            }
        }
        // gauge: the first key camera is fixed, the distance to the second one too (a survey needs neither)
        if ( !held && camIdx.count(keyA) ) {
            pb.cams[camIdx[keyA]].fixedR = true;
            pb.cams[camIdx[keyA]].fixedC = true;
        }
        if (tripod) {
            pb.pointDistance = 500.0;
        } else if ( !held && camIdx.count(keyA) && camIdx.count(keyB) ) {
            pb.scaleA = camIdx[keyA];
            pb.scaleB = camIdx[keyB];
            pb.scaleDist = keyDist;
        }
        const bool freeF = bo.freeFocal && (s.focalMode != eFocalKnown);
        pb.sharedFree[eBAFocal] = freeF && !varying();
        pb.freeFrameFocal = freeF && varying();
        pb.focalSmooth = s.focalSmooth;
        if ( (s.focalMode == eFocalApproximate) && (s.focalPx > 0) ) {
            pb.focalPrior = s.focalPx;
            pb.focalPriorTol = std::max(1.0, s.focalTolPx);
        } else if (holdFocal > 0) {
            pb.focalPrior = holdFocal;
            pb.focalPriorTol = 0.02 * holdFocal;
        }
        const bool lensFree = bo.freeLens && (s.lens == eLensSolve);
        pb.sharedFree[eBAK1] = lensFree;
        pb.sharedFree[eBAK2] = lensFree && bo.freeK2;
        pb.sharedFree[eBACx] = pb.sharedFree[eBACy] = lensFree && s.solveCenter;
        pb.sharedFree[eBAReadout] = useRS && bo.freeLens && (s.rollingShutter == 2);
        pb.maxIterations = bo.iterations;
        pb.tolerance = bo.tolerance;
        if ( !solveBundle(pb) ) {
            return;
        }
        if (kDebug) {
            std::fprintf(stderr, "  ba %zu cams %zu pts %zu obs: %d it, cost %.1f -> %.1f\n", pb.cams.size(), pb.pts.size(), pb.obs.size(),
                         pb.iterations, pb.initialCost, pb.finalCost);
        }
        lastCost = pb.finalCost;
        fShared = pb.shared[eBAFocal];
        k1b[0] = pb.shared[eBAK1];
        k2b[0] = pb.shared[eBAK2];
        ctr[0] = pb.shared[eBACx];
        ctr[1] = pb.shared[eBACy];
        rsB[0] = pb.shared[eBAReadout];
        for (int g = 0; g < eBASharedCount; ++g) {
            sigma[g] = pb.sharedSigma[g];
        }
        for (const auto& kv : camIdx) {
            SolvedCamera& c = cams[kv.first];
            const BACamera& b = pb.cams[kv.second];
            for (int i = 0; i < 3; ++i) {
                c.aa[i] = b.p[i];
                c.C[i] = b.p[3 + i];
            }
            if ( varying() ) {
                c.f = b.p[6];
            }
        }
        for (size_t i = 0; i < ptOf.size(); ++i) {
            pts[ptOf[i]] = pb.pts[i];
        }
        holdAnchors();
    }

    // the exact points are where the survey says, also when a pass left them out
    void holdAnchors()
    {
        for (const Anchor& a : anchors) {
            if ( held && ( (a.tolerance <= 0) || !hasPt[a.ti] ) ) {
                pts[a.ti] = a.X;
                hasPt[a.ti] = 1;
            }
        }
    }

    // pose of one frame from the known points; returns the robust cost per marker
    double solveFramePose(int t, int iterations)
    {
        BAProblem pb;
        pb.width = w;
        pb.height = h;
        pb.shared[eBAFocal] = fShared;
        pb.shared[eBAK1] = k1b[0];
        pb.shared[eBAK2] = k2b[0];
        pb.shared[eBACx] = ctr[0];
        pb.shared[eBACy] = ctr[1];
        pb.sharedMin[eBAFocal] = 0.1 * w;
        pb.sharedMax[eBAFocal] = 30.0 * w;
        pb.perFrameFocal = varying();
        pb.lossScale = 1.5;
        SolvedCamera& c = cams[t];
        BACamera b;
        for (int i = 0; i < 3; ++i) {
            b.p[i] = c.aa[i];
            b.p[3 + i] = c.C[i];
        }
        b.p[6] = c.f;
        b.fixedC = tripod;
        pb.cams.push_back(b);
        std::vector<int> ids;
        for (int oi : obsOfFrame[t]) {
            const Obs& o = obs[oi];
            if ( o.out || !hasPt[o.track] ) {
                continue;
            }
            BAObs ob;
            ob.pt = (int)pb.pts.size();
            ob.u = o.u;
            ob.v = o.v;
            ob.weight = o.weight;
            pb.pts.push_back(pts[o.track]);
            ids.push_back( (int)pb.obs.size() );
            pb.obs.push_back(ob);
        }
        if ( ids.empty() ) {
            return 1e18;
        }
        // zoom: the new frame finds its own focal too
        const double cost = solvePose(pb, 0, ids, varying() && (cams.size() >= 3) && (s.focalMode != eFocalKnown), iterations);
        for (int i = 0; i < 3; ++i) {
            c.aa[i] = pb.cams[0].p[i];
            c.C[i] = pb.cams[0].p[3 + i];
        }
        c.f = pb.cams[0].p[6];

        return cost / ids.size();
    }

    // reprojection error of every marker (-1 = no camera / point); one rotation per frame, all cores
    std::vector<double> allErrors()
    {
        std::vector<double> err(obs.size(), -1.);
        std::vector<std::pair<const std::vector<int>*, const SolvedCamera*> > fr;
        for (const auto& kv : cams) {
            auto it = obsOfFrame.find(kv.first);
            if ( it != obsOfFrame.end() ) {
                fr.push_back( std::make_pair(&it->second, &kv.second) );
            }
        }
        auto one = [&](int i) {
            const SolvedCamera& c = *fr[i].second;
            const Mat3 R = rotOf(c);
            const Vec3 C(c.C[0], c.C[1], c.C[2]);
            const double f = varying() ? c.f : fShared;
            for (int oi : *fr[i].first) {
                const Obs& o = obs[oi];
                if (!hasPt[o.track]) {
                    continue;
                }
                if (useRS) {
                    err[oi] = obsError(o);
                    continue;
                }
                const Vec3 p = R * (pts[o.track] - C);
                if (p.z() <= 1e-9) {
                    err[oi] = 1e9;
                    continue;
                }
                double u, v;
                distortPx(f * p.x() / p.z(), f * p.y() / p.z(), w, h, k1b[0], k2b[0], ctr[0], ctr[1], &u, &v);
                err[oi] = std::hypot(u - o.u, v - o.v);
            }
        };
        if (threads == 1) {
            for (int i = 0; i < (int)fr.size(); ++i) {
                one(i);
            }
        } else {
            parallelFor( (int)fr.size(), one );
        }

        return err;
    }

    // marks rejected markers; drops points with < 2 good observations. Returns rms of good markers.
    // tight: the limit follows the real noise of the tracks instead of thr
    double rejectOutliers(double thr, bool tight = false)
    {
        const std::vector<double> err = allErrors();
        std::vector<double> sorted;
        sorted.reserve( err.size() );
        for (double e : err) {
            if (e >= 0) {
                sorted.push_back(e);
            }
        }
        if ( sorted.empty() ) {
            return 0;
        }
        std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
        const double med = sorted[sorted.size() / 2];
        noise = med / 1.1774;       // per axis (the median of a 2D gaussian distance is 1.1774 sigma)
        const double t = tight ? std::max( 0.3, 4.5 * noise ) : std::max(thr, 4.0 * med);
        double se = 0;
        int n = 0;
        for (size_t i = 0; i < obs.size(); ++i) {
            Obs& o = obs[i];
            if (err[i] >= 0) {
                o.out = err[i] > t;
            }
        }
        for (int ti = 0; ti < (int)pts.size(); ++ti) {
            if (!hasPt[ti]) {
                continue;
            }
            int good = 0, all = 0;
            for (int oi : obsOfTrack[ti]) {
                if (err[oi] >= 0) {
                    ++all;
                    good += !obs[oi].out;
                }
            }
            // tight: a track that is off on most of its frames slides: it is not used at all
            if ( (good < 2) || ( tight && (good * 2 < all) ) ) {
                hasPt[ti] = 0;
                continue;
            }
            for (int oi : obsOfTrack[ti]) {
                if ( (err[oi] >= 0) && !obs[oi].out ) {
                    se += err[oi] * err[oi];
                    ++n;
                }
            }
        }

        return n ? std::sqrt(se / n) : 1e9;
    }

    double noise = 1;   // noise of the markers (pixels per axis), from the last outlier pass

    double rms()
    {
        const std::vector<double> err = allErrors();
        double se = 0;
        int n = 0;
        for (size_t i = 0; i < obs.size(); ++i) {
            if ( !obs[i].out && (err[i] >= 0) && (err[i] < 1e8) ) {
                se += err[i] * err[i];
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

    // every track without a point, once (not once per frame it is on)
    void triangulateAll(double minAngleDeg)
    {
        const double cosMin = std::cos(minAngleDeg * kPi / 180.0);
        std::vector<int> todo;
        for (int ti = 0; ti < (int)pts.size(); ++ti) {
            if (!hasPt[ti]) {
                todo.push_back(ti);
            }
        }
        auto one = [&](int i) {
            int added = 0;
            tryTriangulate(todo[i], INT_MIN, cosMin, &added);
        };
        if (threads == 1) {
            for (int i = 0; i < (int)todo.size(); ++i) {
                one(i);
            }
        } else {
            parallelFor( (int)todo.size(), one );
        }
    }

    void tryTriangulate(int ti, int refFrame, double cosMin, int* added)
    {
        std::vector<Mat3> R;
        std::vector<Vec3> C, x;
        std::vector<Vec3> worldRays;
        Vec3 refRay(0, 0, 0);
        for (int oi : obsOfTrack[ti]) {
            const Obs& o = obs[oi];
            const auto itc = cams.find(o.frame);
            if ( o.out || ( itc == cams.end() ) ) {
                continue;
            }
            const SolvedCamera& c = itc->second;
            Mat3 Rc = rotOf(c);
            Vec3 r = ray(o, varying() ? c.f : fShared);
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
        // two starts: the neighbour's pose, and its last move carried on (fast cameras)
        cams[t] = cams[nb];
        double best = solveFramePose(t, 25);
        const int nb2 = 2 * nb - t;
        if ( cams.count(nb2) ) {
            const SolvedCamera still = cams[t], a = cams[nb2], b = cams[nb];
            SolvedCamera g = b;
            setRot( g, rotOf(b) * rotOf(a).transpose() * rotOf(b) );
            for (int i = 0; i < 3; ++i) {
                g.C[i] = 2 * b.C[i] - a.C[i];
            }
            if ( varying() ) {
                g.f = b.f * b.f / std::max(1., a.f);
            }
            cams[t] = g;
            if (solveFramePose(t, 25) > best) {
                cams[t] = still;
            }
        }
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
        std::vector<std::pair<Mat3, Vec3> > motions;
        if (inl.size() >= 10) {
            const Mat3 E = essential8(x1, x2, inl);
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
            const Vec3 t3 = U3.col(2);
            for (int q = 0; q < 2; ++q) {
                const Mat3 Rq = q ? Mat3( U3 * W.transpose() * V3.transpose() ) : Mat3( U3 * W * V3.transpose() );
                motions.push_back( std::make_pair(Rq, t3) );
                motions.push_back( std::make_pair(Rq, -t3) );
            }
        }
        {
            // most points on one plane (wall, floor): the 8 points say nothing there, the plane does
            std::vector<Vec2> pa(n), pb(n);
            for (int i = 0; i < n; ++i) {
                pa[i] = f * x1[i].head<2>();
                pb[i] = f * x2[i].head<2>();
            }
            Mat3 H;
            double par;
            if ( ransacHomography(pa, pb, 1.5, &H, &par) ) {
                const Mat3 K = Vec3(f, f, 1).asDiagonal(), Ki = Vec3(1 / f, 1 / f, 1).asDiagonal();
                motionsFromPlane(Ki * H * K, x1, x2, &motions);
            }
        }
        // each motion is refined on all points (short two-view adjustment) and judged by what it explains
        int bestFront = -1;
        double bestCost = 1e18;
        Mat3 Rb = Mat3::Identity();
        Vec3 tb(0, 0, 1);
        for (const auto& mo : motions) {
            Mat3 R2 = mo.first;
            Vec3 t2 = mo.second;
            BAProblem pb;
            pb.width = w;
            pb.height = h;
            pb.shared[eBAFocal] = f;
            pb.shared[eBAK1] = k1b[0];
            pb.shared[eBAK2] = k2b[0];
            pb.shared[eBACx] = ctr[0];
            pb.shared[eBACy] = ctr[1];
            pb.lossScale = 1.0;
            pb.threads = threads;
            pb.cams.resize(2);
            pb.camFrame.push_back(p.a);
            pb.camFrame.push_back(p.b);
            pb.cams[0].fixedR = pb.cams[0].fixedC = true;
            SolvedCamera c2;
            setRot(c2, R2);
            Vec3 C2 = -R2.transpose() * t2;
            for (int d = 0; d < 3; ++d) {
                pb.cams[1].p[d] = c2.aa[d];
                pb.cams[1].p[3 + d] = C2[d];
            }
            pb.scaleA = 0;
            pb.scaleB = 1;
            pb.scaleDist = 1;
            const std::vector<Mat3> R = { Mat3::Identity(), R2 };
            const std::vector<Vec3> C = { Vec3::Zero(), C2 };
            for (int i = 0; i < n; ++i) {
                Vec3 X;
                if ( !triangulate(R, C, std::vector<Vec3>{ x1[i], x2[i] }, &X) ) {
                    continue;
                }
                for (int q = 0; q < 2; ++q) {
                    const Obs& src = obs[q ? ob[i] : oa[i]];
                    BAObs bo;
                    bo.cam = q;
                    bo.pt = (int)pb.pts.size();
                    bo.u = src.u;
                    bo.v = src.v;
                    pb.obs.push_back(bo);
                }
                pb.pts.push_back(X);
            }
            const int front = (int)pb.pts.size();
            if (front < 10) {
                continue;
            }
            pb.maxIterations = 12;
            solveBundle(pb);
            // points this motion cannot explain cost as much as a clear miss
            const double miss = std::log1p(16.0);
            const double cost = pb.finalCost + (n - front) * miss;
            if (cost < bestCost) {
                bestCost = cost;
                bestFront = front;
                for (int d = 0; d < 3; ++d) {
                    c2.aa[d] = pb.cams[1].p[d];
                    C2[d] = pb.cams[1].p[3 + d];
                }
                Rb = rotOf(c2);
                tb = -Rb * C2.normalized();
            }
        }
        if (bestFront < 0) {
            return false;
        }
        inl.clear();
        {
            Mat3 T;
            T << 0, -tb.z(), tb.y(), tb.z(), 0, -tb.x(), -tb.y(), tb.x(), 0;
            const Mat3 E = T * Rb;
            for (int i = 0; i < n; ++i) {
                if (sampson(E, x1[i], x2[i]) < 4 * thr) {
                    inl.push_back(i);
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

    const Recon* twin = nullptr;    // finished solve of another focal start
    bool merged = false;

    // same focal (every frame) and same camera turn as another solve
    bool sameAs(const Recon& o) const
    {
        if (cams.size() < 12) {
            return false;
        }
        double worst = 0;
        for (const auto& kv : cams) {
            const auto it = o.cams.find(kv.first);
            if ( it == o.cams.end() ) {
                return false;
            }
            const double a = varying() ? kv.second.f : fShared, b = varying() ? it->second.f : o.fShared;
            worst = std::max( worst, std::fabs(a / b - 1) );
        }

        return worst < 0.02;
    }

    // registers frames around the pair; maxFrames limits how many (focal search)
    bool grow(int maxFrames, double progressBase, double progressSpan)
    {
        std::vector<int> fl = frameList();
        if ( fl.empty() ) {
            return false;
        }
        int lastBA = (int)cams.size();
        bool stop = false;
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
                triangulateAll(0.5);
                lastBA = (int)cams.size();
                if ( twin && sameAs(*twin) ) {
                    merged = true;      // on the way to a solution already found: no need to finish it twice

                    return false;
                }
            }

            stop = cancelled( progressBase + progressSpan * count / std::max(1, total), "solving" );

            return !stop;
        };
        // between the keys, then forward, then backward. A few bad frames in a row (flash, blur, frame
        // without tracks) are jumped over: the camera is picked up again after them
        const int maxGap = 10;
        auto run = [&](int from, int to, int dir) -> bool {
            int good = from - dir;
            for (int t = from; (to - t) * dir >= 0; t += dir) {
                if ( obsOfFrame.count(t) && step(t, good) ) {
                    good = t;
                } else if ( merged || stop || ( (int)cams.size() >= maxFrames ) ) {
                    return false;
                } else if ( (t - good) * dir > maxGap ) {
                    std::ostringstream ss;
                    ss << "lost the camera at frame " << good + dir << " (not enough good tracks)";
                    lostMessage = ss.str();

                    return true;
                }
            }

            return true;
        };
        if ( run(keyA + 1, keyB - 1, 1) && run(keyB + 1, fl.back(), 1) ) {
            run(keyA - 1, fl.front(), -1);
        }
        // the jumped frames, now from both sides
        for (int pass = 0; pass < 2 && !merged && !stop && ( (int)cams.size() < maxFrames ); ++pass) {
            for (int t : fl) {
                if ( !cams.count(t) && ( cams.count(t - 1) || cams.count(t + 1) ) ) {
                    registerFrame(t, cams.count(t - 1) ? t - 1 : t + 1);
                }
            }
        }

        return true;
    }

    double holdFocal = 0;       // > 0: the focal stays near this value while the solve grows (few frames cannot tell it)
    double lastCost = 1e18;     // cost of the last bundle adjustment

    // Long lenses: focal and depth trade against each other in a long flat valley where the bundle
    // adjustment stops half-way. Jumps along it: focal times q, scene and path stretched by q along the
    // view axis, poses found again, adjusted; kept while the fit improves.
    void probeFocal()
    {
        if ( held || varying() || tripod || (s.focalMode == eFocalKnown) || (fShared < 1.3 * w) || (cams.size() < 8) || !cams.count(keyA) ) {
            return;
        }
        BAOptions bo;
        bo.freeFocal = true;
        bo.iterations = 25;
        bundle(bo);
        double cost = lastCost, step = 1.35;
        int dir = 0;
        for (int tries = 0; tries < 14 && step > 1.02; ++tries) {
            const std::map<int, SolvedCamera> camsKeep = cams;
            const std::vector<Vec3> ptsKeep = pts;
            const double fKeep = fShared;
            const int d = dir ? dir : ( (tries & 1) ? 1 : -1 );
            const double q = d > 0 ? step : 1 / step;
            const SolvedCamera key = cams[keyA];
            const Vec3 C0(key.C[0], key.C[1], key.C[2]), axis = rotOf(key).row(2).transpose();
            auto stretch = [&](const Vec3& X) { return Vec3( X + (q - 1) * axis.dot(X - C0) * axis ); };
            for (size_t i = 0; i < pts.size(); ++i) {
                if (hasPt[i]) {
                    pts[i] = stretch(pts[i]);
                }
            }
            fShared = fKeep * q;
            for (auto& kv : cams) {
                const Vec3 C = stretch( Vec3(kv.second.C[0], kv.second.C[1], kv.second.C[2]) );
                for (int j = 0; j < 3; ++j) {
                    kv.second.C[j] = C[j];
                }
                if (kv.first != keyA) {
                    solveFramePose(kv.first, 15);
                }
            }
            if ( cams.count(keyB) ) {
                const SolvedCamera& b = cams[keyB];
                keyDist = std::max( 1e-9, (Vec3(b.C[0], b.C[1], b.C[2]) - C0).norm() );
            }
            bundle(bo);
            const bool better = lastCost < cost * 0.999;
            if (kDebug) {
                std::fprintf(stderr, "  focal probe %.0f -> %.0f: cost %.2f -> %.2f\n", fKeep, fShared, cost, lastCost);
            }
            if (better) {
                cost = lastCost;
                dir = fShared > fKeep ? 1 : -1;
                continue;
            }
            cams = camsKeep;
            pts = ptsKeep;
            fShared = fKeep;
            if ( cams.count(keyB) ) {
                const SolvedCamera& b = cams[keyB];
                keyDist = std::max( 1e-9, (Vec3(b.C[0], b.C[1], b.C[2]) - C0).norm() );
            }
            if ( dir || (tries & 1) ) {
                dir = 0;
                step = 1 + (step - 1) * 0.4;
                tries |= 1;     // next try starts with the other direction again
            }
        }
    }

    double finish(bool full)
    {
        auto pass = [&](bool freeLens, bool freeK2, int iters, bool tight, double tol) {
            BAOptions bo;
            bo.freeFocal = held || cams.size() >= 6;
            bo.freeLens = freeLens;
            bo.freeK2 = freeK2;
            bo.iterations = iters;
            bo.tolerance = tol;
            bundle(bo);
            const double e = rejectOutliers(s.outlierPx, tight);
            holdAnchors();
            triangulateAll(0.3);

            return e;
        };
        lossScale = 1.5;
        if (!full) {
            return pass(false, false, 25, false, 1e-4);
        }
        const bool lens = (s.lens == eLensSolve);
        pass(false, false, 40, false, 1e-4);
        probeFocal();
        useRS = (s.rollingShutter != 0);
        if (lens || useRS) {
            pass(true, false, 60, false, 1e-5);     // k1 + rolling shutter readout
        }
        // from here the limits follow the real noise of the tracks (accurate tracks: tight limits)
        auto follow = [&]() { lossScale = std::min( 1.5, std::max(0.15, 2.4 * noise) ); };
        rejectOutliers(s.outlierPx, true);
        follow();
        pass(true, false, 40, true, 1e-6);
        follow();
        if (lens) {
            // k2 only when it is clearly there: its value against its own uncertainty, and a better fit
            const std::map<int, SolvedCamera> camsKeep = cams;
            const std::vector<Vec3> ptsKeep = pts;
            const double f0 = fShared, k10 = k1b[0], c0[2] = { ctr[0], ctr[1] }, rs0 = rsB[0];
            BAOptions bo;
            bo.freeFocal = held || cams.size() >= 6;
            bo.freeLens = bo.freeK2 = true;
            bo.iterations = 40;
            bo.tolerance = 1e-6;
            const double e1 = rms();
            bundle(bo);
            const double e2 = rms();
            if (kDebug) {
            std::fprintf(stderr, "  f %.1f +- %.2f, k1 %.4f +- %.4f\n", fShared, sigma[eBAFocal], k1b[0], sigma[eBAK1]);
        }
        const bool keep = (std::fabs(k2b[0]) > 6 * sigma[eBAK2]) && (std::fabs(k2b[0]) > 0.002) && (e2 < e1 * 0.995);
            if (kDebug) {
                std::fprintf(stderr, "  k2 %.4f +- %.4f, rms %.4f -> %.4f: %s\n", k2b[0], sigma[eBAK2], e1, e2, keep ? "kept" : "dropped");
            }
            if (!keep) {
                cams = camsKeep;
                pts = ptsKeep;
                fShared = f0;
                k1b[0] = k10;
                k2b[0] = 0;
                ctr[0] = c0[0];
                ctr[1] = c0[1];
                rsB[0] = rs0;
            }
            useK2 = keep;
        }
        const double e = pass(true, useK2, 40, true, 1e-7);
        if (!useK2) {
            sigma[eBAK2] = 0;
        }

        return e;
    }

    bool useK2 = false;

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
        triangulateAll(0.0);
        BAOptions bo;
        bo.iterations = 30;
        bo.freeFocal = (s.focalMode != eFocalKnown);
        bundle(bo);
        rejectOutliers(s.outlierPx * 2);

        return cams.size() >= 2;
    }

    // ------------------------------------------------------------ output

    void normaliseScale()
    {
        // median distance of the points from the first key camera = 500 units (5 m at 1 unit = 1 cm)
        if (tripod || held) {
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

    // ------------------------------------------------------------ survey

    // markers of the known points on a frame
    std::vector<int> knownOn(int t) const
    {
        std::vector<int> ids;
        const auto it = obsOfFrame.find(t);
        if ( it != obsOfFrame.end() ) {
            for (int oi : it->second) {
                if (anchorOf[obs[oi].track] >= 0) {
                    ids.push_back(oi);
                }
            }
        }

        return ids;
    }

    // robust cost of the camera of frame t on its known points, after an adjustment (focal too when free)
    double fitKnown(int t, const std::vector<int>& ids, bool freeFocal, int iterations)
    {
        BAProblem pb;
        std::map<int, int> none;
        const std::map<int, SolvedCamera> all = cams;
        const SolvedCamera start = cams[t];
        cams.clear();
        setupProblem(&pb, &none);
        cams = all;
        pb.perFrameFocal = true;
        pb.lossScale = 3;
        BACamera b;
        for (int i = 0; i < 3; ++i) {
            b.p[i] = start.aa[i];
            b.p[3 + i] = start.C[i];
        }
        b.p[6] = start.f;
        pb.cams.push_back(b);
        std::vector<int> use;
        for (int oi : ids) {
            BAObs o;
            o.pt = (int)pb.pts.size();
            o.u = obs[oi].u;
            o.v = obs[oi].v;
            pb.pts.push_back(anchors[anchorOf[obs[oi].track]].X);
            use.push_back( (int)pb.obs.size() );
            pb.obs.push_back(o);
        }
        const double cost = solvePose(pb, 0, use, freeFocal, iterations);
        SolvedCamera& c = cams[t];
        for (int i = 0; i < 3; ++i) {
            c.aa[i] = pb.cams[0].p[i];
            c.C[i] = pb.cams[0].p[3 + i];
        }
        c.f = pb.cams[0].p[6];
        // everything has to be in front
        const Mat3 R = rotOf(c);
        for (const Vec3& X : pb.pts) {
            if ( ( R * ( X - Vec3(c.C[0], c.C[1], c.C[2]) ) ).z() <= 1e-9 ) {
                return 1e18;
            }
        }

        return (cost < 0 || !std::isfinite(cost)) ? 1e18 : cost;
    }

    // Camera of a frame from its known points without any start: for many orientations the position follows from
    // linear equations, the best ones are adjusted. Works for points on a plane too.
    double lineUp(int t, const std::vector<int>& ids, const std::vector<double>& focals, bool freeFocal)
    {
        struct Start { double err; Mat3 R; Vec3 C; double f; };
        std::vector<Start> starts;
        std::vector<Mat3> turns;
        // directions spread over the sphere x rolls
        const int nd = 60, nr = 10;
        for (int i = 0; i < nd; ++i) {
            const double z = 1 - (2 * i + 1.) / nd, a = i * 2.39996322972865332, r = std::sqrt(1 - z * z);
            const Vec3 fwd(r * std::cos(a), r * std::sin(a), z);
            const Vec3 side = ( std::fabs(fwd.y()) < 0.9 ? Vec3(0, 1, 0) : Vec3(1, 0, 0) ).cross(fwd).normalized(), down = fwd.cross(side);
            for (int j = 0; j < nr; ++j) {
                const double q = 2 * kPi * j / nr;
                Mat3 R;
                R.row(0) = std::cos(q) * side + std::sin(q) * down;
                R.row(1) = -std::sin(q) * side + std::cos(q) * down;
                R.row(2) = fwd;
                turns.push_back(R);
            }
        }
        std::vector<Vec2> q;
        for (int oi : ids) {
            q.push_back( undist(obs[oi].u, obs[oi].v) );
        }
        for (double f : focals) {
            for (const Mat3& R : turns) {
                Mat3 A = Mat3::Zero();
                Vec3 b = Vec3::Zero();
                std::vector<Vec3> rx( ids.size() );
                for (size_t i = 0; i < ids.size(); ++i) {
                    const Vec3 d = Vec3(q[i].x() / f, q[i].y() / f, 1).normalized();
                    rx[i] = R * anchors[anchorOf[obs[ids[i]].track]].X;
                    const Mat3 M = Mat3::Identity() - d * d.transpose(); // away from the ray
                    A += M;
                    b -= M * rx[i];
                }
                const Vec3 tr = A.ldlt().solve(b);
                double e = 0;
                for (size_t i = 0; i < ids.size(); ++i) {
                    const Vec3 p = rx[i] + tr;
                    const double px = p.z() > 1e-9 ? std::hypot(f * p.x() / p.z() - q[i].x(), f * p.y() / p.z() - q[i].y()) : 1e5;
                    e += std::min(px, 1e5);
                }
                if ( std::isfinite(e) ) {
                    starts.push_back( Start{ e, R, Vec3(-R.transpose() * tr), f } );
                }
            }
        }
        const size_t keep = std::min<size_t>(starts.size(), 40);
        std::partial_sort( starts.begin(), starts.begin() + keep, starts.end(), [](const Start& a, const Start& b) { return a.err < b.err; } );
        double best = 1e18;
        SolvedCamera won;
        for (size_t i = 0; i < keep; ++i) {
            SolvedCamera c;
            setRot(c, starts[i].R);
            for (int k = 0; k < 3; ++k) {
                c.C[k] = starts[i].C[k];
            }
            c.f = starts[i].f;
            cams[t] = c;
            const double e = fitKnown(t, ids, freeFocal, 60);
            if (e < best) {
                best = e;
                won = cams[t];
            }
        }
        if (best < 1e17) {
            cams[t] = won;
        } else {
            cams.erase(t);
        }

        return best;
    }

    // cameras of all the frames with enough known points
    bool fromSurvey()
    {
        held = true;
        holdAnchors();
        std::vector<int> frames = frameList();
        if ( frames.empty() ) {
            for (const auto& kv : obsOfFrame) {
                frames.push_back(kv.first);
            }
        }
        std::map<int, std::vector<int> > known;
        int startAt = 0;
        size_t most = 0;
        for (int t : frames) {
            known[t] = knownOn(t);
            if (known[t].size() > most) {
                most = known[t].size();
                startAt = t;
            }
        }
        if (most < 4) {
            return false;
        }
        std::vector<double> focals;
        const bool freeF = s.focalMode != eFocalKnown;
        if ( (s.focalMode == eFocalKnown || s.focalMode == eFocalApproximate) && (s.focalPx > 0) ) {
            focals.push_back(s.focalPx);
        } else {
            for (double q : { 0.5, 0.7, 1.0, 1.4, 2.0, 3.0, 5.0 }) {
                focals.push_back(q * w);
            }
        }
        const double e = lineUp(startAt, known[startAt], focals, freeF);
        // a camera that misses the points by more than 5 % of the picture is not an answer
        if ( e / known[startAt].size() > 9. * std::log1p( std::pow(0.05 * w, 2) / 9. ) ) {
            return false;
        }
        fShared = cams[startAt].f;
        keyA = keyB = startAt;
        for (int dir : { 1, -1 }) {
            int closest = startAt;
            for (int t = startAt + dir; (t >= frames.front()) && (t <= frames.back()); t += dir) {
                if ( !known.count(t) || (known[t].size() < 4) ) {
                    continue;
                }
                cams[t] = cams[closest];
                double c = fitKnown(t, known[t], varying(), 40);
                if (c / known[t].size() > 60) {
                    // too far from the last one: look everywhere, with the focal that is known now
                    c = lineUp(t, known[t], std::vector<double>(1, cams[closest].f), varying());
                }
                if (c / known[t].size() > 9. * std::log1p( std::pow(0.05 * w, 2) / 9. )) {
                    cams.erase(t);
                    continue;
                }
                closest = t;
                keyB = t;
            }
        }

        return true;
    }

    // moves the solve onto the survey (similarity transform)
    bool ontoSurvey()
    {
        std::vector<Vec3> from, to;
        for (const Anchor& a : anchors) {
            if (hasPt[a.ti]) {
                from.push_back(pts[a.ti]);
                to.push_back(a.X);
            }
        }
        if (from.size() < 3) {
            return false;
        }
        Eigen::Matrix3Xd A(3, from.size()), B(3, to.size());
        for (size_t i = 0; i < from.size(); ++i) {
            A.col(i) = from[i];
            B.col(i) = to[i];
        }
        // not in a line
        const Eigen::Vector3d sv = Eigen::JacobiSVD<Eigen::Matrix3Xd>( B.colwise() - B.rowwise().mean() ).singularValues();
        if ( !(sv[1] > 1e-3 * sv[0]) ) {
            return false;
        }
        const Eigen::Matrix4d T = Eigen::umeyama(A, B, true);
        const double sc = T.block<3, 1>(0, 0).norm();
        if ( !std::isfinite(sc) || (sc < 1e-12) ) {
            return false;
        }
        const Mat3 Rt = T.block<3, 3>(0, 0) / sc;
        const Vec3 tt = T.block<3, 1>(0, 3);
        // the fit has to make sense: a wrong number pulls everything
        double miss = 0;
        for (size_t i = 0; i < from.size(); ++i) {
            miss += (sc * Rt * from[i] + tt - to[i]).squaredNorm() / from.size();
        }
        if (std::sqrt(miss) > 0.2 * anchorSize) {
            return false;
        }
        for (size_t i = 0; i < pts.size(); ++i) {
            if (hasPt[i]) {
                pts[i] = sc * Rt * pts[i] + tt;
            }
        }
        for (auto& kv : cams) {
            const Vec3 C = sc * Rt * Vec3(kv.second.C[0], kv.second.C[1], kv.second.C[2]) + tt;
            for (int k = 0; k < 3; ++k) {
                kv.second.C[k] = C[k];
            }
            setRot( kv.second, rotOf(kv.second) * Rt.transpose() );
        }
        held = true;
        holdAnchors();

        return true;
    }

    // frames without enough known points, from the points that were found with the others
    void registerRest()
    {
        const std::vector<int> fl = frameList();
        for (bool more = true; more;) {
            more = false;
            triangulateAll(0.5);
            for (int t : fl) {
                const int nb = cams.count(t - 1) ? t - 1 : t + 1;
                if ( !cams.count(t) && cams.count(nb) && registerFrame(t, nb) ) {
                    more = true;
                }
            }
        }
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
        r->focalSigma = varying() ? 0 : sigma[eBAFocal];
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

bool
cameraRay(const SolveResult& r, int frame, double u, double v, double origin[3], double dir[3])
{
    const auto it = r.cams.find(frame);
    if ( ( it == r.cams.end() ) || !(it->second.f > 0) ) {
        return false;
    }
    SolvedCamera c = it->second;
    if (r.readout > 0) {
        // the camera when this row was read
        const auto itn = r.cams.find( frame + ( (v >= r.height * 0.5) ? 1 : -1 ) );
        if ( itn != r.cams.end() ) {
            const double tau = r.readout * std::fabs(v / std::max(1, r.height) - 0.5);
            for (int i = 0; i < 3; ++i) {
                c.aa[i] += tau * (itn->second.aa[i] - c.aa[i]);
                c.C[i] += tau * (itn->second.C[i] - c.C[i]);
            }
        }
    }
    double qx, qy;
    undistortPx(u, v, r.width, r.height, r.k1, r.k2, r.lensCx, r.lensCy, &qx, &qy);
    const Vec3 d = rotOf(c).transpose() * Vec3(qx / c.f, qy / c.f, 1).normalized();
    hostPoint(c.C[0], c.C[1], c.C[2], origin);
    hostPoint(d.x(), d.y(), d.z(), dir);

    return std::isfinite( d.sum() );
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
        // little parallax: is a camera that only turns enough to explain the whole shot?
        if (pair.parallax < 2.0) {
            Recon turn(set, first, last, s);
            if ( turn.initTripod(guesses.size() > 1 ? guesses[1] : guesses[0]) ) {
                turn.finish(false);
                int np = 0;
                for (char c : turn.hasPt) {
                    np += c;
                }
                const bool all = turn.cams.size() >= 0.9 * turn.frameList().size();
                if (kDebug) {
                    std::fprintf(stderr, "parallax %.2f px, rotation only: noise %.2f px, %d / %zu points\n", pair.parallax, turn.noise, np, turn.pts.size());
                }
                tripod = all && (turn.noise < 0.6) && (np >= 0.7 * turn.pts.size()) && (pair.parallax < 3 * turn.noise + 0.6);
            }
            if (tripod) {
                note = " (no parallax: solved as a camera that only turns)";
            }
        }
    }
    // focal search on a section of the shot: the guesses run in parallel (one core each)
    double bestF = guesses[0], bestErr = 1e18, sectionNoise = 0;
    std::vector<double> candidates;
    if (guesses.size() > 1) {
        if ( rc.cancelled(0.05, "finding the focal length") ) {
            out->message = "stopped";

            return false;
        }
        struct Trial { double f = 0, score = 1e18, noise = 1e18; };
        std::vector<Trial> trials( guesses.size() );
        sectionNoise = 1e18;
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
            trials[gi].noise = trial.noise;
            trials[gi].score = (e + 0.05) * (atBound ? 3.0 : 1.0) / std::max(1e-3, cov * cov);
            if (kDebug) {
                std::fprintf(stderr, "guess %.0f -> f %.0f rms %.3f frames %zu/%d points %d score %.3f\n", guesses[gi], f, e,
                             trial.cams.size(), section, np, trials[gi].score);
            }
        }, 2);
        for (const Trial& t : trials) {
            if (t.score < bestErr) {
                bestErr = t.score;
                bestF = t.f;
            }
        }
        for (const Trial& t : trials) {
            if (t.score <= bestErr * 1.15) {
                sectionNoise = std::min(sectionNoise, t.noise);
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
                r->twin = best.get();
                r->holdFocal = candidates[ci] > 1.3 * W ? candidates[ci] : 0;
                ok = r->grow(1 << 30, base, span * 0.8);
                r->holdFocal = 0;
            }
        }
        if (r->merged) {
            continue;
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
        // the whole shot fits as well as the short section did: a wrong focal cannot do that
        if ( (best->noise <= 1.08 * sectionNoise) && (best->cams.size() >= 0.95 * best->frameList().size()) &&
             (best->cams.size() >= 40) ) {
            break;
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
    if ( out->focalSigma > 0.02 * rc2.medianFocal() ) {
        ss << " - focal uncertain (+- " << std::setprecision(0) << 100 * out->focalSigma / rc2.medianFocal() << std::setprecision(2)
           << " %): little parallax, set it to known / approximate if you can";
    }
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
solveSurvey(TrackSet& set, int first, int last, const std::vector<SurveyPoint>& survey, const SolveSettings& s,
            SolveResult* io, const ProgressFn& progress)
{
    // size of the survey, and how many of its tracks are there
    std::map<int, int> here;
    for (const Track& t : set.tracks) {
        for (const auto& m : t.markers) {
            if ( t.enabled && (m.first >= first) && (m.first <= last) ) {
                here[t.id] = 1;
            }
        }
    }
    Vec3 mean = Vec3::Zero();
    int count = 0;
    for (const SurveyPoint& p : survey) {
        if ( here.count(p.track) ) {
            mean += Vec3(p.X, -p.Y, -p.Z);
            ++count;
        }
    }
    if (count < 3) {
        io->message = "survey: give the position of at least 3 tracks (4 without a camera solve)";

        return false;
    }
    mean /= count;
    double size = 0;
    for (const SurveyPoint& p : survey) {
        if ( here.count(p.track) ) {
            size = std::max( size, 2 * (Vec3(p.X, -p.Y, -p.Z) - mean).norm() );
        }
    }
    if (size <= 0) {
        io->message = "survey: all the points are at the same place";

        return false;
    }
    std::string how;
    std::unique_ptr<Recon> rc;
    // a camera path from the tracks, if there can be one
    SolveResult path = *io;
    if ( !path.ok && ( (int)here.size() >= 20 ) && (last > first) ) {
        solveCamera(set, first, last, s, &path, progress);
        if (path.message == "stopped") {
            io->message = "stopped";

            return false;
        }
    }
    if ( path.ok && !path.tripod && (path.cams.size() > 1) ) {
        rc.reset( new Recon(set, first, last, s, &survey) );
        rc->anchorSize = size;
        rc->loadFrom(path);
        if ( rc->ontoSurvey() ) {
            how = "moved onto the survey";
        } else {
            rc.reset();
        }
    }
    if (!rc) {
        rc.reset( new Recon(set, first, last, s, &survey) );
        rc->anchorSize = size;
        if ( !rc->fromSurvey() ) {
            io->message = "survey: no camera fits these points. 4 or more tracks with a position are needed on one frame (6 when they "
                          "are nearly on a plane and the focal is unknown); check the positions";

            return false;
        }
        how = "camera from the survey points";
        rc->registerRest();
    }
    rc->progress = progress;
    if ( rc->cancelled(0.6, "adjusting to the survey") ) {
        io->message = "stopped";

        return false;
    }
    const bool lonely = rc->obs.size() < 60; // a lineup: nothing to spare, every marker counts
    if (lonely) {
        for (int pass = 0; pass < 2; ++pass) {
            Recon::BAOptions bo;
            bo.freeFocal = true;
            bo.freeLens = pass && (rc->obs.size() >= 8 * rc->cams.size());
            bo.iterations = 60;
            bo.tolerance = 1e-8;
            rc->bundle(bo);
        }
    } else {
        rc->finish(true);
    }
    rc->write(io);
    io->ok = true;
    // how well the known points are met on the plate
    double worst = 0, sum = 0;
    int n = 0, worstTrack = 0;
    for (const Recon::Anchor& a : rc->anchors) {
        const Track& t = set.tracks[rc->trackIdx[a.ti]];
        sum += t.rmsError;
        ++n;
        if (t.rmsError > worst) {
            worst = t.rmsError;
            worstTrack = t.id;
        }
    }
    std::ostringstream ss;
    ss.precision(2);
    ss << std::fixed << "survey: " << how << ", " << io->cams.size() << (io->cams.size() == 1 ? " frame, " : " frames, ") << n << " known points, error "
       << (n ? sum / n : 0.) << " px (worst: track " << worstTrack << ", " << worst << " px), whole solve " << io->rms << " px";
    if (worst > std::max(3., 4. * sum / std::max(1, n)) ) {
        ss << " - check the position of track " << worstTrack;
    }
    io->message = ss.str();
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
    rc.triangulateAll(0.3);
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
