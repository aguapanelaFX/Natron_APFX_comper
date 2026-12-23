/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvBundle.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>

#include <Eigen/Dense>

#include "SolvTrack2D.h"

namespace SolvTrack {

namespace {

typedef Eigen::Vector3d Vec3;
typedef Eigen::Matrix3d Mat3;
typedef Eigen::MatrixXd MatX;
typedef Eigen::VectorXd VecX;
const int kMaxCam = 7;          // values per camera
const int kG = eBASharedCount;  // shared values
const int kNb = 48;             // block of the band factorisation

struct CamCache
{
    Mat3 R, Jr;         // rotation, right Jacobian of the rotation
};

Mat3 skew(const Vec3& v)
{
    Mat3 m;
    m << 0, -v.z(), v.y(), v.z(), 0, -v.x(), -v.y(), v.x(), 0;

    return m;
}

void rotation(const double* aa, Mat3* R, Mat3* Jr)
{
    const Vec3 w(aa[0], aa[1], aa[2]);
    const double t2 = w.squaredNorm(), t = std::sqrt(t2);
    const Mat3 K = skew(w), K2 = K * K;
    double a, b, c;     // sin t / t, (1 - cos t) / t^2, (t - sin t) / t^3
    if (t < 1e-4) {
        a = 1 - t2 / 6;
        b = 0.5 - t2 / 24;
        c = 1. / 6 - t2 / 120;
    } else {
        a = std::sin(t) / t;
        b = (1 - std::cos(t)) / t2;
        c = (t - std::sin(t)) / (t2 * t);
    }
    *R = Mat3::Identity() + a * K + b * K2;
    if (Jr) {
        *Jr = Mat3::Identity() - b * K + c * K2;
    }
}

struct Jac
{
    double r[2];
    Eigen::Matrix<double, 2, kMaxCam, Eigen::RowMajor> cam;     // own camera
    Eigen::Matrix<double, 2, kMaxCam, Eigen::RowMajor> cam1;    // neighbour (rolling shutter)
    Eigen::Matrix<double, 2, 3, Eigen::RowMajor> pt;
    Eigen::Matrix<double, 2, kG, Eigen::RowMajor> sh;
};

// lens: undistorted point (relative to the distortion centre) -> distorted one, by Newton from a start
// close to the answer; M = inverse of d undistorted / d distorted. False when the lens folds there.
bool distortNewton(double xu, double yu, double k1, double k2, double* x, double* y, double M[4])
{
    for (int it = 0; it < 12; ++it) {
        const double r2 = *x * *x + *y * *y, d = 1 + k1 * r2 + k2 * r2 * r2;
        if (d < 0.05) {
            return false;
        }
        const double id = 1 / d, s = -2 * (k1 + 2 * k2 * r2) * id * id;     // d (1/d) / d x = s * x
        const double a = id + s * *x * *x, b = s * *x * *y, c = id + s * *y * *y;
        const double det = a * c - b * b;
        if (det < 1e-3) {
            return false;
        }
        M[0] = c / det;
        M[1] = M[2] = -b / det;
        M[3] = a / det;
        const double ex = xu - *x * id, ey = yu - *y * id;
        const double sx = M[0] * ex + M[1] * ey, sy = M[2] * ex + M[3] * ey;
        *x += sx;
        *y += sy;
        if (std::fabs(sx) + std::fabs(sy) < 1e-9) {
            return true;
        }
    }

    return false;
}

class Eval
{
public:
    explicit Eval(const BAProblem& p) : pb(p)
    {
        hwn = std::max(1, std::max(p.width, p.height) ) * 0.5;
    }

    // residual (plate pixels) and, when j is given, all derivatives
    void operator()(const BAObs& o, const std::vector<BACamera>& cams, const std::vector<CamCache>& cc,
                    const double* sh, const Vec3& X, double* r, Jac* j) const
    {
        const BACamera& c0 = cams[o.cam];
        const double f = pb.perFrameFocal ? c0.p[6] : sh[eBAFocal];
        Mat3 Rt, Jt;
        const Mat3* R = &cc[o.cam].R;
        const Mat3* Jr = &cc[o.cam].Jr;
        Vec3 C(c0.p[3], c0.p[4], c0.p[5]);
        double tau = 0;
        if (o.cam1 >= 0) {
            const BACamera& c1 = cams[o.cam1];
            tau = sh[eBAReadout] * o.frac;
            double aa[3];
            for (int i = 0; i < 3; ++i) {
                aa[i] = c0.p[i] + tau * (c1.p[i] - c0.p[i]);
                C[i] = c0.p[3 + i] + tau * (c1.p[3 + i] - c0.p[3 + i]);
            }
            rotation(aa, &Rt, j ? &Jt : nullptr);
            R = &Rt;
            Jr = &Jt;
        }
        const Vec3 p = X - C;
        const Vec3 q = (*R) * p;
        if (q.z() < 1e-6 * p.norm() + 1e-12) {
            invalid(r, j);

            return;
        }
        const double iz = 1. / q.z(), px = q.x() * iz, py = q.y() * iz;
        // the error is measured on the plate (where the noise of the tracks is): the projection goes
        // through the lens; the search starts at the marker, so 2-3 steps are enough
        const double xo = (o.u - pb.width * 0.5) / hwn - sh[eBACx], yo = (o.v - pb.height * 0.5) / hwn - sh[eBACy];
        double x = xo, y = yo, M[4] = { 1, 0, 0, 1 };
        const double xu = f * px / hwn - sh[eBACx], yu = f * py / hwn - sh[eBACy];
        if ( (sh[eBAK1] == 0) && (sh[eBAK2] == 0) ) {
            x = xu;
            y = yu;
        } else if ( !distortNewton(xu, yu, sh[eBAK1], sh[eBAK2], &x, &y, M) ) {
            invalid(r, j);

            return;
        }
        r[0] = (x - xo) * hwn;
        r[1] = (y - yo) * hwn;
        if (!j) {
            return;
        }
        const double r2 = x * x + y * y, d = 1 + sh[eBAK1] * r2 + sh[eBAK2] * r2 * r2;
        j->r[0] = r[0];
        j->r[1] = r[1];
        Eigen::Matrix<double, 2, 3, Eigen::RowMajor> dq;    // d r / d q
        const double s = f * iz;
        dq << s * M[0], s * M[1], -s * (M[0] * px + M[1] * py), s * M[2], s * M[3], -s * (M[2] * px + M[3] * py);
        j->pt.noalias() = dq * (*R);
        Eigen::Matrix<double, 2, 6, Eigen::RowMajor> pose;
        pose.leftCols<3>().noalias() = -(j->pt * skew(p)) * (*Jr);
        pose.rightCols<3>() = -j->pt;
        j->cam.leftCols<6>() = (1 - tau) * pose;
        j->sh.setZero();
        if (o.cam1 >= 0) {
            j->cam1.leftCols<6>() = tau * pose;
            j->cam1.col(6).setZero();
            Eigen::Matrix<double, 6, 1> dp;
            for (int i = 0; i < 6; ++i) {
                dp[i] = cams[o.cam1].p[i] - c0.p[i];
            }
            j->sh.col(eBAReadout) = o.frac * (pose * dp);
        }
        const double fx = M[0] * px + M[1] * py, fy = M[2] * px + M[3] * py;
        j->cam(0, 6) = pb.perFrameFocal ? fx : 0;
        j->cam(1, 6) = pb.perFrameFocal ? fy : 0;
        if (!pb.perFrameFocal) {
            j->sh(0, eBAFocal) = fx;
            j->sh(1, eBAFocal) = fy;
        }
        // x / d(x) = xu: a lens change moves x by M * (x r^2 / d^2)
        const double gx = hwn * (M[0] * x + M[1] * y) * r2 / (d * d), gy = hwn * (M[2] * x + M[3] * y) * r2 / (d * d);
        j->sh(0, eBAK1) = gx;
        j->sh(1, eBAK1) = gy;
        j->sh(0, eBAK2) = gx * r2;
        j->sh(1, eBAK2) = gy * r2;
        j->sh(0, eBACx) = hwn * (1 - M[0]);
        j->sh(1, eBACx) = -hwn * M[2];
        j->sh(0, eBACy) = -hwn * M[1];
        j->sh(1, eBACy) = hwn * (1 - M[3]);
    }

    // residual and point derivative only
    void point(const BAObs& o, const std::vector<BACamera>& cams, const std::vector<CamCache>& cc, const double* sh, const Vec3& X,
               double* r, Eigen::Matrix<double, 2, 3, Eigen::RowMajor>* J) const
    {
        Jac j;
        if (o.cam1 >= 0) {
            (*this)(o, cams, cc, sh, X, r, &j);
            *J = j.pt;

            return;
        }
        const BACamera& c = cams[o.cam];
        const Mat3& R = cc[o.cam].R;
        const double f = pb.perFrameFocal ? c.p[6] : sh[eBAFocal];
        const Vec3 p(X.x() - c.p[3], X.y() - c.p[4], X.z() - c.p[5]);
        const Vec3 q = R * p;
        J->setZero();
        if (q.z() < 1e-6 * p.norm() + 1e-12) {
            invalid(r, nullptr);

            return;
        }
        const double iz = 1. / q.z(), px = q.x() * iz, py = q.y() * iz, s = f * iz;
        const double xo = (o.u - pb.width * 0.5) / hwn - sh[eBACx], yo = (o.v - pb.height * 0.5) / hwn - sh[eBACy];
        double x = xo, y = yo, M[4] = { 1, 0, 0, 1 };
        const double xu = f * px / hwn - sh[eBACx], yu = f * py / hwn - sh[eBACy];
        if ( (sh[eBAK1] == 0) && (sh[eBAK2] == 0) ) {
            x = xu;
            y = yu;
        } else if ( !distortNewton(xu, yu, sh[eBAK1], sh[eBAK2], &x, &y, M) ) {
            invalid(r, nullptr);

            return;
        }
        r[0] = (x - xo) * hwn;
        r[1] = (y - yo) * hwn;
        for (int i = 0; i < 3; ++i) {
            const double a = s * ( R(0, i) - px * R(2, i) ), b = s * ( R(1, i) - py * R(2, i) );
            (*J)(0, i) = M[0] * a + M[1] * b;
            (*J)(1, i) = M[2] * a + M[3] * b;
        }
    }

    // behind the camera or outside the lens model: a big constant error
    static void invalid(double* r, Jac* j)
    {
        r[0] = r[1] = 1e3;
        if (j) {
            j->r[0] = j->r[1] = 1e3;
            j->cam.setZero();
            j->cam1.setZero();
            j->pt.setZero();
            j->sh.setZero();
        }
    }

private:
    const BAProblem& pb;
    double hwn;
};

void cacheCams(const std::vector<BACamera>& cams, std::vector<CamCache>* cc)
{
    cc->resize( cams.size() );
    for (size_t i = 0; i < cams.size(); ++i) {
        rotation(cams[i].p, &(*cc)[i].R, &(*cc)[i].Jr);
    }
}

// n work items over the cores, in chunks
template <typename F>
void forChunks(int n, int chunk, int threads, const F& fn)
{
    const int nc = (n + chunk - 1) / chunk;
    auto run = [&](int c) { fn( c * chunk, std::min(n, (c + 1) * chunk) ); };
    if (threads == 1) {
        for (int c = 0; c < nc; ++c) {
            run(c);
        }
    } else {
        parallelFor(nc, run, 2);
    }
}

// symmetric band matrix + dense border, factorised in place (blocked Cholesky)
class BandSystem
{
public:
    void init(int n_, int bw_, int ng_)
    {
        n = n_;
        bw = bw_;
        ng = ng_;
        ld = bw + kNb + 1;
        ab.assign( (size_t)ld * n, 0. );
        G.setZero(ng, n);
        Cc.setZero(ng, ng);
    }

    double& at(int i, int j) { return ab[(size_t)j * ld + (i - j)]; }   // i >= j, i - j <= bw

    typedef Eigen::Map<MatX, 0, Eigen::OuterStride<> > Block;
    Block block(int i, int j, int r, int c)
    {
        return Block( &ab[(size_t)j * ld + (i - j)], r, c, Eigen::OuterStride<>(ld - 1) );
    }

    bool factor()
    {
        MatX L11, A21, G1;
        for (int k = 0; k < n; k += kNb) {
            const int kb = std::min(kNb, n - k);
            L11.setZero(kb, kb);
            for (int j = 0; j < kb; ++j) {
                for (int i = j; i < kb && i - j <= bw; ++i) {
                    L11(i, j) = at(k + i, k + j);
                }
            }
            Eigen::LLT<MatX> llt(L11);
            if (llt.info() != Eigen::Success) {
                return false;
            }
            L11 = llt.matrixL();
            for (int j = 0; j < kb; ++j) {
                for (int i = j; i < kb && i - j <= bw; ++i) {
                    at(k + i, k + j) = L11(i, j);
                }
            }
            const int m = std::min(n - k - kb, bw);
            if (m > 0) {
                A21 = block(k + kb, k, m, kb);
                L11.triangularView<Eigen::Lower>().transpose().solveInPlace<Eigen::OnTheRight>(A21);
                block(k + kb, k, m, kb) = A21;
                block(k + kb, k + kb, m, m).selfadjointView<Eigen::Lower>().rankUpdate(A21, -1.);
            }
            if (ng > 0) {
                G1 = G.middleCols(k, kb);
                L11.triangularView<Eigen::Lower>().transpose().solveInPlace<Eigen::OnTheRight>(G1);
                G.middleCols(k, kb) = G1;
                if (m > 0) {
                    G.middleCols(k + kb, m).noalias() -= G1 * A21.transpose();
                }
                Cc.noalias() -= G1 * G1.transpose();
            }
        }
        if (ng > 0) {
            cLLT.compute(Cc);

            return cLLT.info() == Eigen::Success;
        }

        return true;
    }

    // after factor(): solves in place
    void solve(VecX& x, VecX& xg)
    {
        for (int k = 0; k < n; k += kNb) {
            const int kb = std::min(kNb, n - k), m = std::min(n - k - kb, bw);
            for (int j = k; j < k + kb; ++j) {
                x[j] /= at(j, j);
                for (int i = j + 1; i < k + kb && i - j <= bw; ++i) {
                    x[i] -= at(i, j) * x[j];
                }
            }
            if (m > 0) {
                x.segment(k + kb, m).noalias() -= block(k + kb, k, m, kb) * x.segment(k, kb);
            }
        }
        if (ng > 0) {
            xg.noalias() -= G * x;
            xg = cLLT.solve(xg);
            x.noalias() -= G.transpose() * xg;
        }
        for (int k = ( (n - 1) / kNb ) * kNb; k >= 0; k -= kNb) {
            const int kb = std::min(kNb, n - k), m = std::min(n - k - kb, bw);
            if (m > 0) {
                x.segment(k, kb).noalias() -= block(k + kb, k, m, kb).transpose() * x.segment(k + kb, m);
            }
            for (int j = k + kb - 1; j >= k; --j) {
                double s = x[j];
                for (int i = j + 1; i < k + kb && i - j <= bw; ++i) {
                    s -= at(i, j) * x[i];
                }
                x[j] = s / at(j, j);
            }
        }
    }

    MatX borderInverse() const { return cLLT.solve( MatX::Identity(ng, ng) ); }

    int n = 0, bw = 0, ng = 0, ld = 0;
    std::vector<double> ab;
    MatX G, Cc;

private:
    Eigen::LLT<MatX> cLLT;
};

} // anonymous namespace

bool
solveBundle(BAProblem& pb)
{
    const int nc = (int)pb.cams.size(), np = (int)pb.pts.size(), no = (int)pb.obs.size();
    if ( (nc == 0) || (np == 0) || (no == 0) ) {
        return false;
    }
    const int cs = pb.perFrameFocal ? 7 : 6;
    bool anyRS = false;
    for (const BAObs& o : pb.obs) {
        anyRS = anyRS || (o.cam1 >= 0);
    }
    const Eval eval(pb);
    const double c2 = pb.lossScale * pb.lossScale;
    const bool anchored = ( (int)pb.anchor.size() == np ) && ( (int)pb.anchorWeight.size() == np );

    // observations of each point
    std::vector<int> start(np + 1, 0);
    for (const BAObs& o : pb.obs) {
        start[o.pt + 1]++;
    }
    for (int i = 0; i < np; ++i) {
        start[i + 1] += start[i];
    }
    // band width: how far apart two cameras linked by a point (or a term) are
    int span = pb.perFrameFocal ? 1 : 0;
    for (int i = 0; i < np; ++i) {
        int lo = nc, hi = -1;
        for (int k = start[i]; k < start[i + 1]; ++k) {
            const BAObs& o = pb.obs[k];
            lo = std::min(lo, o.cam);
            hi = std::max(hi, o.cam);
            if (o.cam1 >= 0) {
                lo = std::min(lo, o.cam1);
                hi = std::max(hi, o.cam1);
            }
        }
        if (hi >= 0) {
            span = std::max(span, hi - lo);
        }
    }
    if ( (pb.scaleA >= 0) && (pb.scaleB >= 0) ) {
        span = std::max( span, std::abs(pb.scaleA - pb.scaleB) );
    }
    const int n = nc * cs, bw = std::min(n - 1, (span + 1) * cs - 1);

    std::vector<char> camFree(n, 1);
    for (int i = 0; i < nc; ++i) {
        for (int d = 0; d < 3; ++d) {
            camFree[i * cs + d] = !pb.cams[i].fixedR;
            camFree[i * cs + 3 + d] = !pb.cams[i].fixedC;
        }
        if (cs == 7) {
            camFree[i * cs + 6] = pb.freeFrameFocal;
        }
    }
    bool gFree[kG];
    for (int g = 0; g < kG; ++g) {
        gFree[g] = pb.sharedFree[g];
    }
    if (pb.perFrameFocal) {
        gFree[eBAFocal] = false;
    }

    std::vector<CamCache> cc;
    std::vector<double> sh(pb.shared, pb.shared + kG);

    // robust cost of a state, extra terms included
    auto cost = [&](const std::vector<BACamera>& cams, const std::vector<CamCache>& cache, const double* s, const std::vector<Vec3>& pts) {
        std::vector<double> part( (np + 255) / 256, 0. );
        forChunks(np, 256, pb.threads, [&](int a, int b) {
            double sum = 0;
            for (int i = a; i < b; ++i) {
                for (int k = start[i]; k < start[i + 1]; ++k) {
                    double r[2];
                    eval(pb.obs[k], cams, cache, s, pts[i], r, nullptr);
                    sum += pb.obs[k].weight * c2 * std::log1p( (r[0] * r[0] + r[1] * r[1]) / c2 );
                }
                if (pb.pointDistance > 0) {
                    const double e = 10 * (pts[i].norm() - pb.pointDistance) / pb.pointDistance;
                    sum += e * e;
                }
                if (anchored) {
                    sum += pb.anchorWeight[i] * (pts[i] - pb.anchor[i]).squaredNorm();
                }
            }
            part[a / 256] = sum;
        });
        double sum = 0;
        for (double p : part) {
            sum += p;
        }
        if ( (pb.focalPriorTol > 0) && !pb.perFrameFocal ) {
            const double e = (s[eBAFocal] - pb.focalPrior) / pb.focalPriorTol;
            sum += e * e;
        }
        if ( pb.perFrameFocal && (pb.focalSmooth > 0) ) {
            for (int i = 1; i < nc; ++i) {
                if (pb.camFrame[i] == pb.camFrame[i - 1] + 1) {
                    const double e = 100 * pb.focalSmooth * (cams[i].p[6] / cams[i - 1].p[6] - 1);
                    sum += e * e;
                }
            }
        }
        if ( (pb.scaleA >= 0) && (pb.scaleB >= 0) ) {
            const Vec3 a(cams[pb.scaleA].p + 3), b(cams[pb.scaleB].p + 3);
            const double e = 100 * ( (b - a).norm() - pb.scaleDist ) / pb.scaleDist;
            sum += e * e;
        }

        return sum;
    };

    // Gauss-Newton on one point, cameras fixed; keeps the best position
    auto refitPoint = [&](int i, const std::vector<BACamera>& cams, const std::vector<CamCache>& cache, const double* s, Vec3* X, int iters) {
        Vec3 best = *X, x = *X;
        double bestCost = -1;
        for (int q = 0; q <= iters; ++q) {
            Mat3 V = Mat3::Zero();
            Vec3 b = Vec3::Zero();
            double sum = 0;
            for (int k = start[i]; k < start[i + 1]; ++k) {
                double r[2];
                Eigen::Matrix<double, 2, 3, Eigen::RowMajor> J;
                eval.point(pb.obs[k], cams, cache, s, x, r, &J);
                const double e2 = r[0] * r[0] + r[1] * r[1], w = pb.obs[k].weight / (1 + e2 / c2);
                sum += pb.obs[k].weight * c2 * std::log1p(e2 / c2);
                V.noalias() += w * J.transpose() * J;
                b.noalias() -= w * J.transpose() * Eigen::Map<const Eigen::Vector2d>(r);
            }
            if (pb.pointDistance > 0) {
                const double nr = std::max( 1e-9, x.norm() ), e = 10 * (nr - pb.pointDistance) / pb.pointDistance;
                const Vec3 g = 10 / (pb.pointDistance * nr) * x;
                sum += e * e;
                V.noalias() += g * g.transpose();
                b.noalias() -= g * e;
            }
            if ( anchored && (pb.anchorWeight[i] > 0) ) {
                const Vec3 e = x - pb.anchor[i];
                sum += pb.anchorWeight[i] * e.squaredNorm();
                V.diagonal().array() += pb.anchorWeight[i];
                b.noalias() -= pb.anchorWeight[i] * e;
            }
            if ( (bestCost >= 0) && !(sum < bestCost) ) {
                break;
            }
            best = x;
            bestCost = sum;
            if (q == iters) {
                break;
            }
            V.diagonal() += 1e-8 * V.diagonal() + Vec3::Constant(1e-12);
            const Vec3 d = V.inverse() * b;
            if ( !d.allFinite() ) {
                break;
            }
            x += d;
        }
        *X = best;
    };

    cacheCams(pb.cams, &cc);
    double cur = cost(pb.cams, cc, sh.data(), pb.pts);
    pb.initialCost = cur;
    double lambda = 1e-4;
    BandSystem S;
    std::unique_ptr<std::mutex[]> rowLock( new std::mutex[nc + 1] );
    std::vector<double> diagC(n);
    std::vector<Mat3> Vinv(np);
    std::vector<Vec3> bp(np);
    struct Slot { int cam; Eigen::Matrix<double, kMaxCam, 3> W; };
    std::vector<std::vector<Slot> > slots(np);
    std::vector<Eigen::Matrix<double, kG, 3> > Wg(np);
    VecX dx(n), dg(kG);
    bool factorOK = false;
    int it = 0;
    int badSteps = 0;
    for (; it < pb.maxIterations; ++it) {
        S.init(n, bw, kG);
        VecX bc = VecX::Zero(n), bg = VecX::Zero(kG);
        std::vector<double> dC(n, 0.);      // diagonal before the points are eliminated (damping)
        VecX dG = VecX::Zero(kG);
        forChunks(np, 32, pb.threads, [&](int a, int b) {
            Jac j;
            typedef Eigen::Matrix<double, kMaxCam, kMaxCam> CC;
            std::vector<int> ids;
            std::vector<CC, Eigen::aligned_allocator<CC> > U;
            std::vector<CC, Eigen::aligned_allocator<CC> > U1;      // own camera x neighbour (rolling shutter)
            std::vector<Eigen::Matrix<double, kMaxCam, kG>, Eigen::aligned_allocator<Eigen::Matrix<double, kMaxCam, kG> > > Ug;
            std::vector<Eigen::Matrix<double, kMaxCam, 1> > b0;
            Eigen::Matrix<double, kG, kG> Cl = Eigen::Matrix<double, kG, kG>::Zero();
            Eigen::Matrix<double, kG, 1> bgl = Eigen::Matrix<double, kG, 1>::Zero(), dgl = bgl;
            for (int i = a; i < b; ++i) {
                const Vec3& X = pb.pts[i];
                Mat3 V = Mat3::Zero();
                Vec3 bV = Vec3::Zero();
                std::vector<Slot>& sl = slots[i];
                // cameras of this point, in time order
                ids.clear();
                for (int k = start[i]; k < start[i + 1]; ++k) {
                    ids.push_back(pb.obs[k].cam);
                    if (pb.obs[k].cam1 >= 0) {
                        ids.push_back(pb.obs[k].cam1);
                    }
                }
                std::sort( ids.begin(), ids.end() );
                ids.erase( std::unique( ids.begin(), ids.end() ), ids.end() );
                const int m = (int)ids.size();
                sl.resize(m);
                U.assign( m, CC::Zero() );
                U1.assign( m, CC::Zero() );
                Ug.assign( m, Eigen::Matrix<double, kMaxCam, kG>::Zero() );
                b0.assign( m, Eigen::Matrix<double, kMaxCam, 1>::Zero() );
                for (int q = 0; q < m; ++q) {
                    sl[q].cam = ids[q];
                    sl[q].W.setZero();
                }
                Eigen::Matrix<double, kG, 3> Wgi = Eigen::Matrix<double, kG, 3>::Zero();
                for (int k = start[i]; k < start[i + 1]; ++k) {
                    const BAObs& o = pb.obs[k];
                    double r[2];
                    eval(o, pb.cams, cc, sh.data(), X, r, &j);
                    const double w = o.weight / ( 1 + (r[0] * r[0] + r[1] * r[1]) / c2 );
                    const Eigen::Map<const Eigen::Vector2d> rv(j.r);
                    for (int g = 0; g < kG; ++g) {
                        if (!gFree[g]) {
                            j.sh.col(g).setZero();
                        }
                    }
                    for (int d = 0; d < cs; ++d) {
                        if (!camFree[o.cam * cs + d]) {
                            j.cam.col(d).setZero();
                        }
                        if ( (o.cam1 >= 0) && !camFree[o.cam1 * cs + d] ) {
                            j.cam1.col(d).setZero();
                        }
                    }
                    V.noalias() += w * j.pt.transpose() * j.pt;
                    bV.noalias() -= w * j.pt.transpose() * rv;
                    Wgi.noalias() += w * j.sh.transpose() * j.pt;
                    Cl.noalias() += w * j.sh.transpose() * j.sh;
                    bgl.noalias() -= w * j.sh.transpose() * rv;
                    const int q0 = (int)( std::lower_bound(ids.begin(), ids.end(), o.cam) - ids.begin() );
                    U[q0].noalias() += w * j.cam.transpose() * j.cam;
                    b0[q0].noalias() -= w * j.cam.transpose() * rv;
                    Ug[q0].noalias() += w * j.cam.transpose() * j.sh;
                    sl[q0].W.noalias() += w * j.cam.transpose() * j.pt;
                    if (o.cam1 >= 0) {
                        const int q1 = (int)( std::lower_bound(ids.begin(), ids.end(), o.cam1) - ids.begin() );
                        U[q1].noalias() += w * j.cam1.transpose() * j.cam1;
                        b0[q1].noalias() -= w * j.cam1.transpose() * rv;
                        Ug[q1].noalias() += w * j.cam1.transpose() * j.sh;
                        sl[q1].W.noalias() += w * j.cam1.transpose() * j.pt;
                        // neighbours are next to each other in time: stored on the later one
                        if (q1 > q0) {
                            U1[q1].noalias() += w * j.cam1.transpose() * j.cam;
                        } else {
                            U1[q0].noalias() += w * j.cam.transpose() * j.cam1;
                        }
                    }
                }
                if (pb.pointDistance > 0) {
                    const double nr = std::max( 1e-9, X.norm() ), e = 10 * (nr - pb.pointDistance) / pb.pointDistance;
                    const Vec3 g = 10 / (pb.pointDistance * nr) * X;
                    V.noalias() += g * g.transpose();
                    bV.noalias() -= g * e;
                }
                if ( anchored && (pb.anchorWeight[i] > 0) ) {
                    V.diagonal().array() += pb.anchorWeight[i];
                    bV.noalias() -= pb.anchorWeight[i] * (X - pb.anchor[i]);
                }
                for (int d = 0; d < 3; ++d) {
                    V(d, d) += lambda * V(d, d) + 1e-12;
                }
                const Mat3 Vi = V.inverse();
                Vinv[i] = Vi;
                bp[i] = bV;
                Wg[i] = Wgi;
                dgl += Cl.diagonal();
                Cl.noalias() -= Wgi * Vi * Wgi.transpose();
                bgl.noalias() -= Wgi * (Vi * bV);
                {
                    // border: dgl must keep the undamped diagonal, so it is accumulated per point
                    std::lock_guard<std::mutex> lk(rowLock[nc]);
                    S.Cc += Cl;
                    bg += bgl;
                    dG += dgl;
                }
                Cl.setZero();
                bgl.setZero();
                dgl.setZero();
                for (int q = 0; q < m; ++q) {
                    const int row = ids[q] * cs;
                    const Eigen::Matrix<double, kMaxCam, 3> Y = sl[q].W * Vi;
                    const Eigen::Matrix<double, kMaxCam, 1> bq = b0[q] - Y * bV;
                    const Eigen::Matrix<double, kMaxCam, kG> gq = Ug[q] - Y * Wgi.transpose();
                    std::lock_guard<std::mutex> lk(rowLock[ids[q]]);
                    for (int d = 0; d < cs; ++d) {
                        dC[row + d] += U[q](d, d);
                        bc[row + d] += bq[d];
                        for (int g = 0; g < kG; ++g) {
                            S.G(g, row + d) += gq(d, g);
                        }
                    }
                    for (int p = 0; p <= q; ++p) {
                        const int col = ids[p] * cs;
                        const Eigen::Matrix<double, kMaxCam, 3>& Wp = sl[p].W;
                        const bool nb = (p == q - 1) && (ids[p] == ids[q] - 1) && anyRS;
                        for (int dc = 0; dc < cs; ++dc) {
                            double* dst = &S.ab[(size_t)(col + dc) * S.ld + (row - col - dc)];
                            const double w0 = Wp(dc, 0), w1 = Wp(dc, 1), w2 = Wp(dc, 2);
                            const double* y0 = Y.data();
                            for (int dr = (p == q) ? dc : 0; dr < cs; ++dr) {
                                dst[dr] -= y0[dr] * w0 + y0[dr + kMaxCam] * w1 + y0[dr + 2 * kMaxCam] * w2;
                            }
                            if (p == q) {
                                for (int dr = dc; dr < cs; ++dr) {
                                    dst[dr] += U[q](dr, dc);
                                }
                            } else if (nb) {
                                for (int dr = 0; dr < cs; ++dr) {
                                    dst[dr] += U1[q](dr, dc);
                                }
                            }
                        }
                    }
                }
            }
        });
        // extra terms
        if ( (pb.focalPriorTol > 0) && gFree[eBAFocal] ) {
            const double g = 1 / pb.focalPriorTol;
            S.Cc(eBAFocal, eBAFocal) += g * g;
            dG[eBAFocal] += g * g;
            bg[eBAFocal] -= g * (sh[eBAFocal] - pb.focalPrior) * g;
        }
        if ( pb.perFrameFocal && pb.freeFrameFocal && (pb.focalSmooth > 0) ) {
            for (int i = 1; i < nc; ++i) {
                if (pb.camFrame[i] != pb.camFrame[i - 1] + 1) {
                    continue;
                }
                const double fa = pb.cams[i - 1].p[6], fb = pb.cams[i].p[6], k = 100 * pb.focalSmooth;
                const double e = k * (fb / fa - 1), ga = -k * fb / (fa * fa), gb = k / fa;
                const int ra = (i - 1) * cs + 6, rb = i * cs + 6;
                S.at(ra, ra) += ga * ga;
                S.at(rb, rb) += gb * gb;
                S.at(rb, ra) += ga * gb;
                dC[ra] += ga * ga;
                dC[rb] += gb * gb;
                bc[ra] -= ga * e;
                bc[rb] -= gb * e;
            }
        }
        if ( (pb.scaleA >= 0) && (pb.scaleB >= 0) ) {
            const Vec3 a(pb.cams[pb.scaleA].p + 3), b(pb.cams[pb.scaleB].p + 3);
            const double dist = std::max( 1e-12, (b - a).norm() ), e = 100 * (dist - pb.scaleDist) / pb.scaleDist;
            const Vec3 g = 100 / (pb.scaleDist * dist) * (b - a);
            const int c[2] = { pb.scaleA, pb.scaleB };
            const double sg[2] = { -1, 1 };
            for (int p = 0; p < 2; ++p) {
                for (int d = 0; d < 3; ++d) {
                    const int rp = c[p] * cs + 3 + d;
                    if (!camFree[rp]) {
                        continue;
                    }
                    bc[rp] -= sg[p] * g[d] * e;
                    dC[rp] += g[d] * g[d];
                    for (int q = 0; q < 2; ++q) {
                        for (int d2 = 0; d2 < 3; ++d2) {
                            const int rq = c[q] * cs + 3 + d2;
                            if ( camFree[rq] && (rp >= rq) ) {
                                S.at(rp, rq) += sg[p] * sg[q] * g[d] * g[d2];
                            }
                        }
                    }
                }
            }
        }
        // damping; fixed values get a plain 1 on the diagonal (their row is empty)
        for (int i = 0; i < n; ++i) {
            S.at(i, i) += camFree[i] ? lambda * dC[i] + 1e-12 : 1.;
        }
        for (int g = 0; g < kG; ++g) {
            S.Cc(g, g) += gFree[g] ? lambda * dG[g] + 1e-12 : 1.;
        }
        factorOK = S.factor();
        if (!factorOK) {
            lambda = std::max(lambda * 10, 1e-6);
            if (lambda > 1e8) {
                break;
            }
            continue;
        }
        dx = bc;
        dg = bg;
        S.solve(dx, dg);
        // trial state
        std::vector<BACamera> cams2 = pb.cams;
        for (int i = 0; i < nc; ++i) {
            for (int d = 0; d < cs; ++d) {
                if (camFree[i * cs + d]) {
                    cams2[i].p[d] += dx[i * cs + d];
                }
            }
            if (cs == 7) {
                cams2[i].p[6] = std::min( std::max(cams2[i].p[6], pb.sharedMin[eBAFocal]), pb.sharedMax[eBAFocal] );
            }
        }
        std::vector<double> sh2 = sh;
        for (int g = 0; g < kG; ++g) {
            if (gFree[g]) {
                sh2[g] = std::min( std::max(sh[g] + dg[g], pb.sharedMin[g]), pb.sharedMax[g] );
            }
        }
        std::vector<Vec3> pts2(np);
        forChunks(np, 256, pb.threads, [&](int a, int b) {
            for (int i = a; i < b; ++i) {
                Vec3 r = bp[i] - Wg[i].transpose() * dg;
                for (const Slot& sl : slots[i]) {
                    for (int d = 0; d < cs; ++d) {
                        r -= sl.W.row(d).transpose() * dx[sl.cam * cs + d];
                    }
                }
                pts2[i] = pb.pts[i] + Vinv[i] * r;
            }
        });
        std::vector<CamCache> cc2;
        cacheCams(cams2, &cc2);
        // the points follow the new cameras (depth and focal are tied in a non-linear way): a small
        // refit of each point makes the big focal / lens steps valid instead of zigzagging
        forChunks(np, 64, pb.threads, [&](int a, int b) {
            for (int i = a; i < b; ++i) {
                refitPoint(i, cams2, cc2, sh2.data(), &pts2[i], 2);
            }
        });
        const double next = cost(cams2, cc2, sh2.data(), pts2);
        if ( std::isfinite(next) && (next < cur) ) {
            const double drop = (cur - next) / std::max(1e-30, cur);
            pb.cams.swap(cams2);
            pb.pts.swap(pts2);
            cc.swap(cc2);
            sh.swap(sh2);
            cur = next;
            lambda = std::max(lambda * 0.1, 1e-10);
            badSteps = 0;
            if (drop < pb.tolerance) {
                ++it;
                break;
            }
        } else {
            lambda = std::max(lambda * 10, 1e-6);
            if ( (++badSteps > 6) || (lambda > 1e8) ) {
                break;
            }
        }
    }
    pb.iterations = it;
    pb.finalCost = cur;
    for (int g = 0; g < kG; ++g) {
        pb.shared[g] = sh[g];
        pb.sharedSigma[g] = 0;
    }
    if (factorOK) {
        const MatX inv = S.borderInverse();
        const double dof = std::max(1., 2. * no - 3. * np - n);
        for (int g = 0; g < kG; ++g) {
            if (gFree[g]) {
                pb.sharedSigma[g] = std::sqrt( std::max(0., inv(g, g) ) * cur / dof );
            }
        }
    }

    return true;
}

double
solvePose(BAProblem& pb, int cam, const std::vector<int>& obsIds, bool freeFocal, int maxIterations)
{
    const Eval eval(pb);
    const double c2 = pb.lossScale * pb.lossScale;
    std::vector<CamCache> cc( pb.cams.size() );
    const int n = freeFocal ? 7 : 6;
    BACamera& c = pb.cams[cam];
    auto cost = [&]() {
        rotation(c.p, &cc[cam].R, &cc[cam].Jr);
        double s = 0;
        for (int k : obsIds) {
            double r[2];
            eval(pb.obs[k], pb.cams, cc, pb.shared, pb.pts[pb.obs[k].pt], r, nullptr);
            s += pb.obs[k].weight * c2 * std::log1p( (r[0] * r[0] + r[1] * r[1]) / c2 );
        }

        return s;
    };
    double cur = cost(), lambda = 1e-4;
    Jac j;
    for (int it = 0; it < maxIterations; ++it) {
        Eigen::Matrix<double, 7, 7> H = Eigen::Matrix<double, 7, 7>::Zero();
        Eigen::Matrix<double, 7, 1> b = Eigen::Matrix<double, 7, 1>::Zero();
        for (int k : obsIds) {
            double r[2];
            eval(pb.obs[k], pb.cams, cc, pb.shared, pb.pts[pb.obs[k].pt], r, &j);
            const double w = pb.obs[k].weight / ( 1 + (r[0] * r[0] + r[1] * r[1]) / c2 );
            H.noalias() += w * j.cam.transpose() * j.cam;
            b.noalias() -= w * j.cam.transpose() * Eigen::Map<const Eigen::Vector2d>(j.r);
        }
        for (int d = 0; d < 7; ++d) {
            const bool fr = (d < 3) ? !c.fixedR : ( (d < 6) ? !c.fixedC : n == 7 );
            if (!fr) {
                H.row(d).setZero();
                H.col(d).setZero();
                H(d, d) = 1;
                b[d] = 0;
            }
        }
        bool done = false, moved = false;
        for (int tries = 0; tries < 8; ++tries) {
            Eigen::Matrix<double, 7, 7> A = H;
            A.diagonal() += lambda * H.diagonal() + Eigen::Matrix<double, 7, 1>::Constant(1e-12);
            const Eigen::Matrix<double, 7, 1> d = A.ldlt().solve(b);
            const BACamera keep = c;
            for (int i = 0; i < n; ++i) {
                c.p[i] += d[i];
            }
            if (n == 7) {
                c.p[6] = std::min( std::max(c.p[6], pb.sharedMin[eBAFocal]), pb.sharedMax[eBAFocal] );
            }
            const double next = cost();
            if ( std::isfinite(next) && (next < cur) ) {
                done = (cur - next) < 1e-6 * cur;
                cur = next;
                lambda = std::max(lambda * 0.1, 1e-10);
                moved = true;
                break;
            }
            c = keep;
            lambda = std::max(lambda * 10, 1e-6);
        }
        if (done || !moved) {
            break;
        }
    }
    cost();

    return cur;
}

} // namespace SolvTrack
