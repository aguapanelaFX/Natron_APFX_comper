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
