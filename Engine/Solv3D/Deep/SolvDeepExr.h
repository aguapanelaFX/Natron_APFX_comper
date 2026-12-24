/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// Deep OpenEXR files: own reader (scanline and tiled, single and multi-part, none / RLE / ZIPS / ZIP compression, half,
// float and integer channels) and writer (scanline, ZIPS).
#ifndef SOLVFX_SOLVDEEPEXR_H
#define SOLVFX_SOLVDEEPEXR_H

#include <string>
#include <vector>

#include "Engine/Solv3D/Deep/SolvDeep.h"

namespace SolvDeep {

struct FileInfo
{
    int displayX1 = 0, displayY1 = 0, displayX2 = 0, displayY2 = 0; // display window, y up from its bottom, end excluded
    double pixelAspect = 1;
    std::vector<std::string> layers;    // with r, g, b or alpha: "" = the plain rgba. "part: layer" in multi-part files
    std::vector<std::string> channels;  // everything else ("id", "P.X"...)
    bool volumes = false;               // the file has back depths
    std::string note;                   // what was unusual ("no alpha: ...")
};

struct ReadOptions
{
    std::string layer;                  // one of FileInfo::layers; not found: the first one
    std::vector<std::string> extras;    // channels to keep on the samples
};

bool readDeepInfo(const std::string& file, FileInfo* info, std::string* error);
ImagePtr readDeep(const std::string& file, const ReadOptions& o, FileInfo* info, std::string* error, const ParallelRows& rows);
// displayW, displayH: format of the picture (its corner at 0, 0)
bool writeDeep(const std::string& file, const Image& image, int displayW, int displayH, double pixelAspect, bool halfColour,
               std::string* error, const ParallelRows& rows);

} // namespace SolvDeep

#endif // SOLVFX_SOLVDEEPEXR_H
