/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: work on Gaussian splats: crop, clean up, grade, put sets together, write files. Nothing changes the
// incoming set: every function gives a new one. Pure standard C++17.

#ifndef SOLVFX_SOLVSPLATOPS_H
#define SOLVFX_SOLVSPLATOPS_H

#include <string>
#include <vector>

#include "SolvSplats.h"

namespace Solv3D {

// a part of the world: 1 inside, 0 outside, in between at a soft border (inside of the shape)
struct SplatRegion
{
    enum Shape { eAll = 0, eBox, eSphere };
    int shape = eAll;
    Mat4 place;                     // of the shape: a box or a sphere of size 1 around the origin
    double soft = 0.;               // 0..1: part of the way to the middle that is soft
    bool invert = false;
};

// a rectangle drawn in the 3D view: everything seen through it
struct SplatCut
{
    enum Kind { eRemove = 0, eKeep, eRestore };
    int kind = eRemove;
    Mat4 clip;                      // world -> clip space of that view
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // -1..1
};
std::string cutsToText(const std::vector<SplatCut>& c);
std::vector<SplatCut> cutsFromText(const std::string& t);

struct SplatCrop
{
    int region = 0;                 // 0 not used, 1 keep what is inside, 2 remove what is inside
    SplatRegion where;
    std::vector<SplatCut> cuts;
    int looseBelow = 0;             // groups that touch nothing else and have fewer splats than this go away (0 = off)
    double largest = 0.;            // splats larger than this (units) go away (0 = off)
    double faintest = 0.;           // splats weaker than this go away
};
SplatsPtr cropSplats(const SplatsPtr& s, const Mat4& world, const SplatCrop& c);

struct SplatGrade
{
    SplatRegion where;
    double saturation = 1., contrast = 1.;
    Vec3 gain = Vec3(1, 1, 1), offset, gamma = Vec3(1, 1, 1);
    double opacity = 1., size = 1., shine = 1.;
};
// the colours are graded in linear light. linearFile: the colours of the set are linear already
SplatsPtr gradeSplats(const SplatsPtr& s, const Mat4& world, const SplatGrade& g, bool linearFile);

struct SplatPart
{
    SplatsPtr splats;
    Mat4 world;
    double size = 1., opacity = 1.;
    int degree = 3;
};
// one set in world space (turned colours included)
std::shared_ptr<Splats> joinSplats(const std::vector<SplatPart>& parts);

// .ply, .splat or .spz by the ending. The set is in the Y up world; .ply and .splat are written Y down as usual
bool writeSplats(const std::string& filename, const Splats& s, std::string* error);

// direction every splat faces (its thin side, evened out with its neighbours): xyz of unit length, its sign
// means nothing, and how flat the surface is there (0 = no surface). 4 per splat. Kept in memory for the last sets
std::shared_ptr<const std::vector<float> > splatNormals(const Splats& s);
} // namespace Solv3D

#endif // SOLVFX_SOLVSPLATOPS_H
