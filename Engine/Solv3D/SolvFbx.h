/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// FBX import (binary and text files, version 3 to 7): meshes, skinned and morphed characters, geometry caches,
// cameras, lights, materials with their colour texture. Pure standard C++17, on top of ufbx (MIT, in ufbx/).
// Scenes are converted to SOLVFX scale (1 unit = 1 cm) and Y up.

#ifndef SOLVFX_SOLVFBX_H
#define SOLVFX_SOLVFBX_H

#include <string>
#include <vector>

#include "SolvScene.h"

namespace Solv3D {

struct FbxInfo
{
    double first = 0., last = 0., fps = 24.;    // frames of the take
    bool animated = false;                      // something moves in the take
    double metersPerUnit = 0.01;                // of the file, before the conversion
    char up = 'Y';
    std::vector<std::string> takes;
    std::string notes;                          // what is in the file but not read
};

bool isFbxName(const std::string& filename);

// the scene at a frame of the file. take: empty = the active one. keepUnits: no cm / Y up conversion.
// The last files stay in memory; meshes that do not deform are made once
bool readFbx(const std::string& file, double frame, const std::string& take, const std::string& root, Scene* scene, std::string* error, bool keepUnits = false);
bool fbxInfo(const std::string& file, const std::string& take, FbxInfo* info, std::string* error);
} // namespace Solv3D

#endif // SOLVFX_SOLVFBX_H
