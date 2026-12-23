/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: the model survey points are taken from. Snapping to its vertices, edges and faces from a view (the
// 3D viewer or a solved camera), and its wireframe through a camera. No host code: tools/camtrack_test uses it.
#ifndef SOLVFX_SOLVSURVEYGEO_H
#define SOLVFX_SOLVSURVEYGEO_H

#include <functional>
#include <memory>
#include <vector>

#include "Engine/Solv3D/SolvBvh.h"
#include "Engine/Solv3D/SolvScene.h"

namespace Solv3D {

class SurveyGeo
{
public:
    enum Snap { eSnapVertex = 0, eSnapEdge, eSnapFace, eSnapFaceCentre };

    // world point -> picture (pixels); false when behind the camera
    typedef std::function<bool (const Vec3&, double*, double*)> ScreenFn;

    // a point of view: where every vertex is in the picture
    struct View
    {
        ScreenFn screen;
        Vec3 eye;                   // perspective
        bool parallel = false;      // orthographic: everything is seen along 'dir'
        Vec3 dir;
        std::vector<float> x, y;
        std::vector<char> front;
    };

    struct Hit
    {
        Vec3 pos;
        Vec3 normal;                // of the face (unit), zero when there is none
        int face = -1;
        Vec3 a, b;                  // ends of the edge (eSnapEdge)
    };

    // visible meshes of the scene (points without faces too: scans). False when there is nothing.
    bool build(const Scene& scene, int threads);
    // true when 'scene' has the same meshes at the same place (then there is nothing to build again)
    bool same(const Scene& scene) const;

    const std::vector<Vec3>& points() const { return _points; }
    size_t edgeCount() const { return _edges.size(); }

    void setView(View* v) const;    // fills x, y, front from v->screen

    // what is under x, y in the picture; o, d: the same place as a ray (d of length 1). radius: how far a vertex or
    // an edge may be (pixels). Hidden vertices and edges are not taken.
    bool snap(Snap mode, const View& v, const Vec3& o, const Vec3& d, double x, double y, double radius, Hit* out) const;
    bool raycast(const Vec3& o, const Vec3& d, Hit* out) const;
    bool seen(const View& v, const Vec3& p) const;

    // line segments of the wireframe in the picture (x0 y0 x1 y1 ...). hidden: leaves out what is behind faces.
    // Above maxEdges only the borders, the corners over 25 degrees and the outline are used.
    void wireframe(const View& v, bool hidden, size_t maxEdges, std::vector<float>* lines) const;

private:
    struct Edge { int a, b; bool sharp; int f0, f1; };
    struct Part { std::shared_ptr<Mesh> mesh; Mat4 world; };
    static void collect(const Scene& scene, std::vector<Part>* parts);

    std::vector<Part> _parts;       // kept: tells when the scene is still the same
    std::vector<Vec3> _points;
    std::vector<Edge> _edges;
    std::vector<int> _faceStart, _faceIndex;    // corners of the faces
    std::vector<Vec3> _normal;                  // of the faces
    std::vector<int> _triFace;
    Bvh _bvh;
    double _size = 1;
};

} // namespace Solv3D

#endif // SOLVFX_SOLVSURVEYGEO_H
