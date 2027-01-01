/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Defocus, ZDefocus, Convolve and ChromaticAberration on the graphics card. The same picture as on the processor;
// false = the processor has to do it

#ifndef APFX_GPUIMAGE_H
#define APFX_GPUIMAGE_H

#include <functional>
#include <vector>

#include "APFXDefocusMath.h"

namespace APFXGpu {

typedef std::function<bool()> Stop;

// a part of an rgba float image: data = its first pixel, stride in bytes, (x, y) = where it is
struct Region { const float* data; size_t stride; int x, y, w, h; };
struct Window { int x, y, w, h; };

// out: rgba of the window
struct DefocusLook { bool extend; float threshold, boost, gamma; };
bool defocus(const Region& src, const Window& win, const APFXDefocus::Kernel& K, const DefocusLook& look, const Stop& stop, std::vector<float>& out);

// layer: -(n - 1) .. n - 1 of every pixel of src; from, to: columns of each layer (+ n - 1) and row. order: back to front
bool layeredDefocus(const Region& src, const Window& win, const std::vector<signed char>& layer, const std::vector<int>& from, const std::vector<int>& to,
                    int n, double step, const std::vector<int>& order, APFXDefocus::ShapeParams shape, const Stop& stop, std::vector<float>& out);

// src: rgba w x h, seen from (x0, y0) of the output. filters: kw x kh, one for every channel (or the same pointer), with their scale
// (null: this channel is not wanted). out: rgba W x H, only the wanted channels are changed
bool convolve(const std::vector<float>& src, int w, int h, int x0, int y0, const float* const filters[4], const float scale[4], int kw, int kh, int kcx, int kcy,
              int W, int H, const Stop& stop, std::vector<float>& out);

// Colour fringes. channels: r, g, b (w x h each). xf: a b c d tx ty for every channel. samples: n x (shift, weight r, g, b), n = 0: plain
struct Fringes { float cx, cy, halfDiag, lateral, k2, edge; float xf[3][6]; std::vector<float> samples; };
bool fringes(const float* const channels[3], int w, int h, const Fringes& f, const Stop& stop, std::vector<float>& rgba);
} // namespace APFXGpu

#endif // APFX_GPUIMAGE_H
