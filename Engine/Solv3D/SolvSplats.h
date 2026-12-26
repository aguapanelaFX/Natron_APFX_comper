/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: Gaussian splats. A splat is a soft ellipsoid with a colour that may change with the direction it is seen
// from (spherical harmonics). Pure standard C++17.
//  - readers: .ply (plain and compressed), .splat, .spz (all versions), .gltf / .glb. USD: SolvUsd.h
//  - renderer: SolvSplatRender.h

#ifndef SOLVFX_SOLVSPLATS_H
#define SOLVFX_SOLVSPLATS_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Plugins/APFX/Common/APFXParticles.h"
#include "SolvScene.h"

namespace Solv3D {

struct Splats
{
    size_t count = 0;
    std::vector<float> pos;         // xyz
    std::vector<float> rot;         // quaternion wxyz, unit length
    std::vector<float> scale;       // xyz, standard deviations (not logarithmic)
    std::vector<float> alpha;       // 0..1
    std::vector<float> color;       // rgb seen from everywhere, in the space the file was trained in (mostly sRGB)
    int degree = 0;                 // of the direction part, 0..3
    std::vector<std::int16_t> sh;   // direction part: count * terms() * rgb, times shScale
    float shScale = 0.f;
    bool antialiased = false;       // trained with a filter for small splats
    bool linear = false;            // the file says that its colours are linear
    bool yDown = false;             // the usual .ply / .splat world: x right, y down, z forward
    // particles (SolvParticles.h) only: another set at every time. Empty / 0 for everything else
    std::vector<float> vel;         // xyz, units per frame
    std::vector<APFXParticles::PartLook> looks;     // pictures, stretching, values for the passes
    std::shared_ptr<const APFXParticles::Sprite> sprite;    // the shape, null = soft balls
    std::vector<std::pair<int, int> > pictures;     // image input and its frame; the mesh has the images
    float pivot[2] = { 0.f, 0.f };  // point of the pictures that sits on the particle, -1..1
    bool align = false;             // the top of the picture points to where it flies
    float glow = 0.f;               // 0 = they cover what is behind them, 1 = they only add light
    double frame = 0.;              // the time the set was made for
    double shutter = 0.;            // motion blur (frames) when the renderer has none
    Vec3 lo, hi;                    // where nearly all of them are (stray ones far away are left out)
    std::uint64_t id = 0;           // different for every set that is made

    static int termsOf(int degree) { return (degree + 1) * (degree + 1) - 1; }
    int terms() const { return termsOf(degree); }
    size_t bytes() const;
    void resize(size_t n, int degree);
    void setSh(const std::vector<float>& v);    // count * terms() * rgb
    // drops broken splats, makes the quaternions unit length, finds the bounds, gives an id. Call when it is filled
    void finish();
};

typedef std::shared_ptr<const Splats> SplatsPtr;

// true when the file is a .splat / .spz or a .ply that holds splats
bool isSplatFile(const std::string& filename);
bool isSplatName(const std::string& filename);      // by its ending only (.ply, .gltf and .glb too)
bool isGltfName(const std::string& filename);
bool canWriteSplats(const std::string& filename);   // .ply, .splat, .spz

// one file. progress: may be null
std::shared_ptr<Splats> readSplats(const std::string& filename, std::string* error);
std::shared_ptr<Splats> readSplatData(const unsigned char* d, size_t n, const std::string& name, std::string* error);

// all the splats of a glTF file: prims root/splats, root/splats_1 ...
bool readGltfSplats(const std::string& filename, const std::string& root, Scene* scene, std::string* error);

// a .ply without splats: points (with colours) or a surface
std::shared_ptr<Mesh> readPlyMesh(const std::string& filename, std::string* error);

// mesh prim that holds the splats (its points are the corners of the bounds: framing, snapping)
std::shared_ptr<Mesh> makeSplatMesh(const SplatsPtr& s);

// numbered files: "name.0012.ply", "name.####.ply", "name.%04d.ply". pattern: printf style, empty when the name has no
// number
std::string sequencePattern(const std::string& filename);
std::string sequenceFile(const std::string& pattern, int frame);
} // namespace Solv3D

#endif // SOLVFX_SOLVSPLATS_H
