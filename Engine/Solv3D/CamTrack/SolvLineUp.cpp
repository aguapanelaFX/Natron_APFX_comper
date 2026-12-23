/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// Camera of one frame from known points and known lines (edges of a model). Many orientations are tried: for each one
// the position follows from linear equations (a point has to be on its ray, a line in the plane of its rays), the best
// ones are adjusted (pixels: point to point, ends of the drawn line to the projected edge).

#include "SolvSolve.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>
#include <vector>

#include <Eigen/Dense>

namespace SolvTrack {

namespace {

typedef Eigen::Vector3d Vec3;
typedef Eigen::Matrix3d Mat3;
typedef Eigen::Vector2d Vec2;

struct KnownPoint { Vec2 q; Vec3 X; };                  // q: plate, lens removed, from the middle (pixels)
struct KnownLine { Vec2 q[2]; Vec3 A, D; int number; };  // a point on the edge, its unit direction

struct Pose { Mat3 R; Vec3 C; double f; };              // world -> camera (x right, y down, z forward)

Mat3
turn(const Vec3& w)
{
    const double a = w.norm();

    return a < 1e-14 ? Mat3::Identity() : Eigen::AngleAxisd(a, w / a).toRotationMatrix();
}

class LineUp
{
public:
    std::vector<KnownPoint> points;
    std::vector<KnownLine> lines;
    bool freeFocal = false;
    double fMin = 1, fMax = 1e9;

    int residuals() const { return (int)(2 * points.size() + 2 * lines.size()); }

    // pixels; false when something is behind the camera
    bool errors(const Pose& p, Eigen::VectorXd* e) const
    {
        e->resize( residuals() );
        int k = 0;
        bool front = true;
        for (const KnownPoint& t : points) {
            const Vec3 c = p.R * (t.X - p.C);
            front = front && c.z() > 1e-9;
            const double z = std::max( 1e-9, std::fabs(c.z()) );
            (*e)[k++] = p.f * c.x() / z - t.q.x();
            (*e)[k++] = p.f * c.y() / z - t.q.y();
        }
        for (const KnownLine& l : lines) {
            const Vec3 a = p.R * (l.A - p.C), d = p.R * l.D;
            const Vec3 n = a.cross(d);                  // plane of the edge and the camera
            const double g = std::max( 1e-15, std::hypot(n.x(), n.y()) / p.f );
            for (int i = 0; i < 2; ++i) {
                const Vec3 ray(l.q[i].x() / p.f, l.q[i].y() / p.f, 1);
                (*e)[k++] = n.dot(ray) / g;
                // the place of the edge that is seen there has to be in front
                const Vec3 m = d.cross(ray);
                const double mm = m.squaredNorm();
                if (mm > 1e-12) {
                    const double depth = -a.cross(d).dot(m) / mm;   // along the ray
                    front = front && depth > 0;
                }
            }
        }

        return front;
    }

    static double cost(const Eigen::VectorXd& e)
    {
        double s = 0;
        const double c2 = 25;   // robust above about 5 pixels
        for (int i = 0; i < e.size(); ++i) {
            s += c2 * std::log1p(e[i] * e[i] / c2);
        }

        return std::isfinite(s) ? s : 1e18;
    }

    double adjust(Pose* p, int iterations) const
    {
        Eigen::VectorXd e, e2;
        errors(*p, &e);
        double cur = cost(e), lambda = 1e-3;
        const int n = freeFocal ? 7 : 6;
        for (int it = 0; it < iterations; ++it) {
            Eigen::MatrixXd J(e.size(), n);
            const double reach = std::max( 1e-6, scale(*p) );
            for (int k = 0; k < n; ++k) {
                const double h = k < 3 ? 1e-6 : (k < 6 ? 1e-6 * reach : 1e-5 * p->f);
                Eigen::VectorXd d = Eigen::VectorXd::Zero(7), a, b;
                d[k] = h;
                errors(moved(*p, d), &a);
                errors(moved(*p, -d), &b);
                J.col(k) = (a - b) / (2 * h);
            }
            Eigen::VectorXd w(e.size());
            for (int i = 0; i < e.size(); ++i) {
                w[i] = 1. / (1. + e[i] * e[i] / 25.);
            }
            const Eigen::MatrixXd H = J.transpose() * w.asDiagonal() * J;
            const Eigen::VectorXd g = J.transpose() * w.asDiagonal() * e;
            bool better = false;
            const double before = cur;
            for (int tries = 0; tries < 8 && !better; ++tries) {
                Eigen::MatrixXd A = H;
                A.diagonal() += lambda * H.diagonal() + Eigen::VectorXd::Constant(n, 1e-12);
                Eigen::VectorXd d = Eigen::VectorXd::Zero(7);
                d.head(n) = -A.ldlt().solve(g);
                const Pose q = moved(*p, d);
                errors(q, &e2);
                const double c = d.allFinite() ? cost(e2) : 1e18;
                if (c < cur) {
                    better = true;
                    *p = q;
                    e = e2;
                    cur = c;
                    lambda = std::max(1e-9, lambda * 0.2);
                } else {
                    lambda *= 8;
                }
            }
            if ( !better || (before - cur < 1e-9 * before) ) {
                break;
            }
        }

        return cur;
    }

    // position for an orientation and focal, from the linear equations
    bool place(Pose* p) const
    {
        Mat3 A = Mat3::Zero();
        Vec3 b = Vec3::Zero();
        for (const KnownPoint& t : points) {
            const Vec3 d = p->R.transpose() * Vec3(t.q.x() / p->f, t.q.y() / p->f, 1).normalized();
            const Mat3 M = Mat3::Identity() - d * d.transpose();
            A += M;
            b += M * t.X;
        }
        for (const KnownLine& l : lines) {
            for (int i = 0; i < 2; ++i) {
                const Vec3 d = p->R.transpose() * Vec3(l.q[i].x() / p->f, l.q[i].y() / p->f, 1).normalized();
                const Vec3 n = d.cross(l.D);
                A += n * n.transpose();
                b += n * n.dot(l.A);
            }
        }
        const Eigen::SelfAdjointEigenSolver<Mat3> es(A);
        if ( !(es.eigenvalues()[0] > 1e-9 * es.eigenvalues()[2]) ) {
            return false;
        }
        p->C = A.ldlt().solve(b);

        return p->C.allFinite();
    }

private:
    double scale(const Pose& p) const
    {
        double s = 0;
        for (const KnownPoint& t : points) {
            s += (t.X - p.C).norm();
        }
        for (const KnownLine& l : lines) {
            s += (l.A - p.C).norm();
        }

        return s / std::max<size_t>( 1, points.size() + lines.size() );
    }

    Pose moved(const Pose& p, const Eigen::VectorXd& d) const
    {
        Pose q;
        q.R = turn( Vec3(d[0], d[1], d[2]) ) * p.R;
        q.C = p.C + Vec3(d[3], d[4], d[5]);
        q.f = std::max( fMin, std::min(fMax, p.f + d[6]) );

        return q;
    }
};

} // namespace

bool
lineUpFrame(TrackSet& set, int frame, const std::vector<SurveyPoint>& survey, const std::vector<SurveyLine>& surveyLines,
            const SolveSettings& s, SolveResult* io)
{
    SolveResult r;
    r.width = set.width;
    r.height = set.height;
    if (s.lens == eLensKnown) {
        r.k1 = s.k1;
        r.k2 = s.k2;
        r.lensCx = s.lensCx;
        r.lensCy = s.lensCy;
    }
    const auto plate = [&r](double u, double v) {
        double x, y;
        undistortPoint(r, u, v, &x, &y);

        return Vec2(x - r.width * 0.5, y - r.height * 0.5);
    };
    LineUp up;
    std::vector<int> ids;
    for (const SurveyPoint& p : survey) {
        for (const Track& t : set.tracks) {
            const Marker* m = (t.id == p.track && t.enabled) ? t.at(frame) : nullptr;
            if (m) {
                KnownPoint k;
                k.q = plate(m->x, m->y);
                k.X = Vec3(p.X, -p.Y, -p.Z);
                up.points.push_back(k);
                ids.push_back(p.track);
            }
        }
    }
    int number = 0;
    for (const SurveyLine& l : surveyLines) {
        ++number;
        const Vec3 A(l.A[0], -l.A[1], -l.A[2]), B(l.B[0], -l.B[1], -l.B[2]);
        const double n = (B - A).norm();
        if ( !l.matched || (l.frame != frame) || !(n > 0) || ( std::hypot(l.u1 - l.u0, l.v1 - l.v0) < 2 ) ) {
            continue;
        }
        KnownLine k;
        k.q[0] = plate(l.u0, l.v0);
        k.q[1] = plate(l.u1, l.v1);
        k.A = A;
        k.D = (B - A) / n;
        k.number = number;
        up.lines.push_back(k);
    }
    const bool known = (s.focalMode == eFocalKnown || s.focalMode == eFocalApproximate) && (s.focalPx > 0);
    up.freeFocal = s.focalMode != eFocalKnown || !known;
    const int have = (int)(up.points.size() + up.lines.size()), need = known ? 4 : 6;
    if (have < need) {
        std::ostringstream m;
        m << "line up: " << have << " known points and lines on this frame, " << need << " are needed"
          << (known ? "" : " (4 when the focal length is given)");
        io->message = m.str();

        return false;
    }
    std::vector<double> focals;
    if (known) {
        focals.push_back(s.focalPx);
        if (s.focalMode == eFocalApproximate && s.focalTolPx > 0) {
            up.fMin = std::max(1., s.focalPx - s.focalTolPx);
            up.fMax = s.focalPx + s.focalTolPx;
        }
    } else {
        for (double q : { 0.5, 0.7, 1.0, 1.4, 2.0, 3.0, 5.0 }) {
            focals.push_back(q * r.width);
        }
        up.fMin = 0.2 * r.width;
        up.fMax = 40. * r.width;
    }
    // orientations: directions over the sphere x rolls
    struct Start { double e; Pose p; };
    std::vector<Start> starts;
    const int nd = 160, nr = 16;
    const double pi = 3.14159265358979323846;
    for (int i = 0; i < nd; ++i) {
        const double z = 1 - (2 * i + 1.) / nd, a = i * 2.39996322972865332, q = std::sqrt(1 - z * z);
        const Vec3 fwd(q * std::cos(a), q * std::sin(a), z);
        const Vec3 side = ( std::fabs(fwd.y()) < 0.9 ? Vec3(0, 1, 0) : Vec3(1, 0, 0) ).cross(fwd).normalized(), down = fwd.cross(side);
        for (int j = 0; j < nr; ++j) {
            const double g = 2 * pi * j / nr;
            Pose p;
            p.R.row(0) = std::cos(g) * side + std::sin(g) * down;
            p.R.row(1) = -std::sin(g) * side + std::cos(g) * down;
            p.R.row(2) = fwd;
            for (double f : focals) {
                p.f = f;
                if ( !up.place(&p) ) {
                    continue;
                }
                Eigen::VectorXd e;
                const bool front = up.errors(p, &e);
                double sum = front ? 0 : 1e5;
                for (int k = 0; k < e.size(); ++k) {
                    sum += std::min( 1e4, std::fabs(e[k]) );
                }
                if ( std::isfinite(sum) ) {
                    starts.push_back( Start{ sum, p } );
                }
            }
        }
    }
    const size_t keep = std::min<size_t>(starts.size(), 80);
    std::partial_sort( starts.begin(), starts.begin() + keep, starts.end(), [](const Start& a, const Start& b) { return a.e < b.e; } );
    double best = 1e17;
    Pose won;
    for (size_t i = 0; i < keep; ++i) {
        Pose p = starts[i].p;
        const double e = up.adjust(&p, 60);
        Eigen::VectorXd v;
        if ( (e < best) && up.errors(p, &v) ) {
            best = e;
            won = p;
        }
    }
    Eigen::VectorXd e;
    if (best < 1e17) {
        best = up.adjust(&won, 200);
        up.errors(won, &e);
    }
    const double rms = best < 1e17 ? std::sqrt( e.squaredNorm() / e.size() * 2. ) : 1e9;
    if (rms > 0.05 * r.width) {
        io->message = "line up: no camera fits these points and lines, check them";

        return false;
    }
    SolvedCamera c;
    const Eigen::AngleAxisd aa(won.R);
    for (int i = 0; i < 3; ++i) {
        c.aa[i] = aa.angle() * aa.axis()[i];
        c.C[i] = won.C[i];
    }
    c.f = won.f;
    r.ok = true;
    r.cams[frame] = c;
    for (Track& t : set.tracks) {
        t.solved = false;
        for (const SurveyPoint& p : survey) {
            if (p.track == t.id) {
                t.solved = true;
                t.X = p.X;
                t.Y = -p.Y;
                t.Z = -p.Z;
            }
        }
    }
    computeErrors(set, &r);
    r.nPoints = (int)ids.size();
    // the worst one, by name
    double worst = -1, lineSum = 0;
    std::string name;
    for (size_t i = 0; i < up.points.size(); ++i) {
        const double q = std::hypot(e[2 * i], e[2 * i + 1]);
        if (q > worst) {
            worst = q;
            name = "track " + std::to_string(ids[i]);
        }
    }
    for (size_t i = 0; i < up.lines.size(); ++i) {
        const size_t k = 2 * (up.points.size() + i);
        const double q = std::max( std::fabs(e[k]), std::fabs(e[k + 1]) );
        lineSum += q;
        if (q > worst) {
            worst = q;
            name = "line " + std::to_string(up.lines[i].number);
        }
    }
    if ( up.points.empty() ) {
        r.rms = lineSum / std::max<size_t>( 1, up.lines.size() );
    }
    std::ostringstream m;
    m.precision(2);
    m << std::fixed << "line up: " << up.points.size() << " points, " << up.lines.size() << " lines, error " << rms << " px (worst: " << name
      << ", " << worst << " px)";
    // hardly more equations than unknowns: several cameras can fit
    if (up.residuals() <= (up.freeFocal ? 7 : 6) + 2) {
        m << " - add one more to be sure";
    }
    r.message = m.str();
    *io = r;

    return true;
}

} // namespace SolvTrack
