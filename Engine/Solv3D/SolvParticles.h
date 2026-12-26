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
    Bvh bvh;

    // of the visible surfaces of a scene. rays: for bouncing. Null when there are none
    static std::shared_ptr<const ParticleSurface> make(const Scene& scene, bool rays, int threads);
};
typedef std::shared_ptr<const ParticleSurface> ParticleSurfacePtr;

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
    enum Hit { eBounce = 0, eStick, eVanish };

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

    bool ground = false;                // hits the plane y = groundHeight
    double groundHeight = 0.;
    ParticleSurfacePtr walls;           // hits these
    int hit = eBounce;
    double bounce = 0.4, friction = 0.3;
    int threads = 0;
};

SplatsPtr makeParticles(const ParticleSettings& s, double time);
} // namespace Solv3D

#endif // SOLVFX_SOLVPARTICLES_H
