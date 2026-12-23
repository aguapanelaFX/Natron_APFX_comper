/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: draws the triangles of ScanlineRender on the graphics card: which triangle each pixel sees, and the
// shadow maps. The shading stays in ScanlineRender, so the picture is the same with and without it.
// Needs a current OpenGL context (2.1 with framebuffers and float textures) on the calling thread.
#ifndef SOLVFX_SOLVGPURASTER_H
#define SOLVFX_SOLVGPURASTER_H

#include <string>

#include "SolvScanline.h"

namespace Solv3D {

class GpuRaster
    : public RasterBackend
{
public:
    GpuRaster() {}
    virtual ~GpuRaster() {}   // GL objects: release() while the context is current

    virtual bool visibility(const std::vector<float>& xyzw, bool upload, int w, int h, double ox, double oy, bool zTest,
                            std::vector<int>* triId, std::vector<float>* depth, std::vector<float>* bary) override;
    virtual bool depthMap(const std::vector<float>& xyz, bool upload, const float* viewProj, int size, bool orthographic,
                          double n, double f, double farthest, std::vector<float>* z) override;
    void release();
    const std::string& error() const { return _error; }

private:
    bool prepare();
    bool target(int w, int h);
    bool fail(const char* what);
    unsigned int program(const char* vertex, const char* fragment, const char* const* attributes);

    std::string _error;
    bool _ready = false, _broken = false;
    int _w = 0, _h = 0, _maxSize = 0;
    unsigned int _seeProgram = 0, _depthProgram = 0, _fbo = 0, _color = 0, _z = 0;
    unsigned int _seeBuffer = 0, _depthBuffer = 0;
    size_t _seeCount = 0, _depthCount = 0;
    std::vector<float> _read;
};
} // namespace Solv3D

#endif // SOLVFX_SOLVGPURASTER_H
