/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// Gaussian splats seen along a ray (reflections). The same picture as the renderer gives for a camera there, only that
// the order is the place where the ray passes the middle of each splat. Pure standard C++17.

#ifndef SOLVFX_SOLVSPLATTRACE_H
#define SOLVFX_SOLVSPLATTRACE_H

#include <memory>
#include <vector>

#include "SolvSplatRender.h"

namespace Solv3D {

struct SplatTree;                   // boxes around the splats of a set, kept in memory for the last sets

class SplatRays
{
public:
    // light of the items: worked out for every splat once
    SplatRays(const std::vector<SplatItem>& items, int threads);
    bool empty() const { return _sets.empty(); }
    // what is seen between from + d * t0 and from + d * t1 (d: unit length): premultiplied, linear.
    // coarse: faster, for rays that are mixed with many others (rough surfaces)
    void along(const Vec3& from, const Vec3& d, double t0, double t1, float rgba[4], bool coarse = false) const;

private:
    struct Set
    {
        const Splats* splats;
        std::shared_ptr<const SplatTree> tree;
        Mat4 inverse;
        int space, degree;
        float opacity, keep, tint[3];
        std::shared_ptr<std::vector<float> > light;
    };
    std::vector<Set> _sets;
    bool _mixed = false;            // colours in different spaces: linear first
};
} // namespace Solv3D

#endif // SOLVFX_SOLVSPLATTRACE_H
