/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: particles for comp. Every frame is made on its own (see APFXParticles.h), as a set of soft splats: the
// renderer and the viewer treat them like all others. Pure standard C++17.

#ifndef SOLVFX_SOLVPARTICLES_H
#define SOLVFX_SOLVPARTICLES_H

#include <functional>
#include <memory>

#include "Plugins/APFX/Common/APFXParticles.h"
#include "SolvBvh.h"
#include "SolvSplats.h"

namespace Solv3D {

// surfaces in the world: particles come out of them, or bounce on them
struct ParticleSurface
{
    std::vector<Bvh::Triangle> tris;
    std::vector<double> area;           // added up

    // of the visible surfaces of a scene. all: empty triangles too, so that the numbers are the same at every frame.
    // Null when there are none
    static std::shared_ptr<const ParticleSurface> make(const Scene& scene, bool all);
};
typedef std::shared_ptr<const ParticleSurface> ParticleSurfacePtr;

// the way of a surface between two times: what flies through it hits it, also when it is the surface that moves
class MovingSurface
{
public:
    // with another number of triangles 'b' can not be followed: then 'a' stands still
    MovingSurface(const ParticleSurfacePtr& a, const ParticleSurfacePtr& b);

    // s0, s1: 0 .. 1 between the two times
    bool meets(const double* a, const double* b, double s0, double s1, APFXParticles::Contact* c) const;
    // place and normal (not length 1 only when empty) of a triangle
    void spot(int tri, double u, double v, double s, double* p, double* n) const;
    // in one of the closed things that move
    bool inside(const double* p, double s) const;
    size_t count() const { return _a->tris.size(); }
    bool moves() const { return _a != _b; }

private:
    struct Node { float lo[3], hi[3]; int first, count; };     // count 0: children at first, first + 1
    void corners(int tri, double s, double (*v)[3]) const;
    ParticleSurfacePtr _a, _b;
    std::vector<Node> _nodes;
    std::vector<int> _order;
};
typedef std::shared_ptr<const MovingSurface> MovingSurfacePtr;

// all that particles hit
struct ParticleWalls
    : public APFXParticles::Walls
{
    bool ground = false;                // the plane y = height
    double height = 0.;
    std::vector<MovingSurfacePtr> parts;    // from first on, each for 'step' frames. One part: it stands still
    double first = 0., step = 1.;

    bool meets(const double* a, const double* b, double t0, double t1, APFXParticles::Contact* c) const override;
    bool follow(const APFXParticles::Contact& c, double from, double t, double* p, double* lost) const override;
    // only of things that move: a room is something to stay in
    bool inside(const double* p, double t) const override;

private:
    int partAt(double t) const;
};

// pushes the particles that fly through its area
struct ForceField
{
    enum Kind { eAttract = 0, eVortex, eWind, eTurbulence, eDrag, eKinds };
    enum Area { ePoint = 0, eSphere, eBox, eEverywhere };   // point: weaker with the distance, half of it at the radius

    int kind = eAttract, area = ePoint;
    double amount = 1., softness = 0.5; // softness: part of the way from the border to the middle where it fades in
    double strength = 0.;               // attract, turbulence: more speed per frame. vortex, wind: speed. drag: like the air drag
    double response = 0.1;              // vortex, wind: how fast they take the speed
    double pull = 0., lift = 0.;        // vortex: speed to the axis and along it
    Vec3 direction = Vec3(1, 0, 0);     // wind, turns with the area
    double swirlSize = 80., swirlSpeed = 0.02;

    // shapes of size 1 around 0 -> world. Has to be called before the use
    void setPlace(const Mat4& m);
    double weight(const double* p) const;
    // change of the speed 'v' (way per frame) of something at p in h frames, added to dv
    void push(const double* p, const double* v, double time, double h, double* dv) const;

private:
    Mat4 _in;
    double _centre[3] = { 0., 0., 0. }, _axis[3] = { 0., 1., 0. }, _wind[3] = { 1., 0., 0. }, _radius = 0.5;
};
typedef std::shared_ptr<const std::vector<ForceField> > ForceFields;

struct ParticleSettings
{
    enum From { eAround = 0, ePoint, eBox, eSphere, eSurface };

    int from = eAround;
    // around: always there, in a box around 'centre'. What leaves it on one side comes back on the other
    Vec3 centre, eye;
    bool hasEye = false;                // fades right in front of the camera
    double width = 600.;
    std::function<Mat4(double)> place;  // shapes of size 1 (point: size 0) -> world, at a frame
    std::function<ParticleSurfacePtr(double)> surface;  // at a frame
    double inherit = 0.;                // part of the speed of the shape that they take along
    bool fromSurface = false;           // they leave along the normal of the surface, 'direction' does not count

    struct Leave { double speed = 0., spread = 0.; APFXParticles::Span speedRandom; Vec3 direction = Vec3(0, 1, 0); };
    std::function<Leave(double)> leave; // at a frame

    APFXParticles::Emission emission;
    APFXParticles::Air air;
    APFXParticles::Look look;
    APFXParticles::Ramps ramps;
    APFXParticles::Span turbulenceRandom;
    Vec3 offset, offsetRandom;          // of the place where they are born (not around)
    double pivot[2] = { 0., 0. };       // of the pictures
    bool align = false;                 // their top points to where they fly
    unsigned long long node = 0;        // different for every node: the ID mattes keep them apart
    double streak = 0., shutter = 0.;   // frames

    // forces at a frame, or empty. With forces the way is followed in steps of half a frame, from the birth of each particle
    std::function<ForceFields(double)> forces;

    std::shared_ptr<const ParticleWalls> walls; // or null
    int hit = APFXParticles::eHitBounce;        // see Hit
    double bounce = 0.4, friction = 0.3;
    APFXParticles::Splash splash;
    int threads = 0;
};

SplatsPtr makeParticles(const ParticleSettings& s, double time);
} // namespace Solv3D

#endif // SOLVFX_SOLVPARTICLES_H
