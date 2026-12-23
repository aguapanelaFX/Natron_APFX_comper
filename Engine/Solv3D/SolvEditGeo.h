/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: the edits of the EditGeo node, a list of steps applied in order to the incoming meshes.
// Text, one step per line (kept in the comp):
//   move <path> <soft radius> <12 numbers: 3x4 matrix, rows> <points>
//   extrude <path> <faces>       the faces get their own rim: they keep their numbers, the sides come after the others
//   subdivide <path> <faces>     every face in quads around its centre; the first quad keeps the number
//   delete <path> <faces>        the faces after them move up
// Points and faces: "0-5,8". Numbers that do not exist (the input changed) are ignored.
#ifndef SOLVFX_SOLVEDITGEO_H
#define SOLVFX_SOLVEDITGEO_H

#include <string>
#include <vector>

#include "SolvScene.h"

namespace Solv3D {

struct GeoEdit
{
    enum Kind { eMove = 0, eExtrude, eSubdivide, eDelete };
    Kind kind = eMove;
    std::string path;          // prim
    std::vector<int> ids;      // sorted: points (move) or faces
    double m[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    double soft = 0.;          // move: the points around follow, less and less up to this distance
};

std::string idsToText(const std::vector<int>& ids);        // ids sorted
std::vector<int> idsFromText(const std::string& text);     // sorted, without doubles
std::string editsToText(const std::vector<GeoEdit>& edits);
std::vector<GeoEdit> editsFromText(const std::string& text); // lines that make no sense are left out

// b after a, as one step (moves of the same points)
bool mergeMoves(const GeoEdit& a, const GeoEdit& b, GeoEdit* out);

// true when the mesh changed
bool applyEdit(const GeoEdit& e, Mesh* mesh);

// points of the faces (sorted, without doubles)
std::vector<int> pointsOfFaces(const Mesh& mesh, const std::vector<int>& faces);
} // namespace Solv3D

#endif // SOLVFX_SOLVEDITGEO_H
