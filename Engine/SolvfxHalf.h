/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX: cached images that are not in use are kept as half floats (2 bytes per value instead of 4), so the node
// cache holds about twice as much. They are made float again when a node asks for them.
//  - pictures that come from half files lose nothing. Others are rounded to 11 bits (0.05 %), like a half EXR.
//  - pictures with values a half can not hold (over 65504, or the tiny numbers of ID passes) stay float.
// Needs the half conversion instructions of the processor (all since about 2012); without them nothing is packed.
#ifndef SOLVFX_HALF_H
#define SOLVFX_HALF_H

#include <cstddef>
#include <cstdint>

namespace SolvfxHalf {

bool available();

// false when a value does not fit: 'dst' is not usable then. *exact: every value comes back bit by bit.
bool pack(const float* src, std::uint16_t* dst, std::size_t n, bool* exact);
void unpack(const std::uint16_t* src, float* dst, std::size_t n);
// the same on up to 'threads' threads
void unpack(const std::uint16_t* src, float* dst, std::size_t n, int threads);

} // namespace SolvfxHalf

#endif // SOLVFX_HALF_H
