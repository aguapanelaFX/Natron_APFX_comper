/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// Gaussian splats in the 3D viewer (OpenGL 2: one point per splat, its ellipse is made by the shader). They are sorted
// in the background while the camera moves. No Qt: tools/splat_test uses it.

#ifndef SOLVFX_SOLVSPLATGL_H
#define SOLVFX_SOLVSPLATGL_H

#include <atomic>
#include <map>
#include <memory>
#include <vector>

#include "Engine/Solv3D/SolvSplats.h"

namespace Solv3D {

class SplatGL
{
public:
    struct Look
    {
        double size = 1., opacity = 1.;
        Vec3 tint = Vec3(1, 1, 1);
        int degree = 3;                 // colour that changes with the direction
        bool linear = false;            // colours of the file are linear: shown as sRGB
        bool selected = false;
        bool light = false;             // the camera moves: large sets are drawn with fewer splats
        std::shared_ptr<const std::vector<float> > lit; // factors for the linear colour of every splat (null = as it is)
        bool wait = false;              // sort here instead of in the background (tests)
    };

    ~SplatGL() {}                       // buffers: release() while the context is current
    // view: the splats' own space -> camera; proj: camera -> clip; w, h: pixels. False: not possible here (points then)
    bool draw(const SplatsPtr& s, const Mat4& view, const Mat4& proj, int w, int h, const Look& look);
    // a new order is ready: draw again
    bool ready();
    // call after each picture: frees what was not drawn for a while
    void endFrame();
    void release();

private:
    struct Job
    {
        SplatsPtr splats;
        double row[4];                  // depth along the view, or
        double eye[3];                  // camera (distance)
        bool ortho = false;
        int degree = 3;
        std::vector<unsigned int> order;
        std::vector<unsigned char> color;   // from this side: rgb + strength
        std::atomic<bool> done;
        Job() : done(false) {}
    };
    static void sort(Job* j);
    struct Set
    {
        SplatsPtr splats;
        unsigned int vbo = 0, ibo = 0, cbo = 0, lbo = 0;
        std::shared_ptr<const std::vector<float> > lit;     // what lbo holds
        size_t inOrder = 0;
        std::vector<unsigned int> order, few;   // large sets: the order, and the part drawn while the camera moves
        double key[4] = { 0, 0, 0, 0 }; // what it is sorted for
        std::shared_ptr<Job> job;
        int lastUse = 0;
    };
    bool program();

    std::map<const Splats*, Set> _sets;
    unsigned int _prog = 0;
    bool _failed = false;
    int _uMv = -1, _uProj = -1, _uScreen = -1, _uLook = -1, _uTint = -1, _uMost = -1, _uKeep = -1;
    float _most = 64.f;
    int _frame = 0;
};
} // namespace Solv3D

#endif // SOLVFX_SOLVSPLATGL_H
