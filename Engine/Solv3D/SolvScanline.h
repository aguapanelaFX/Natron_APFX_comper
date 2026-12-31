/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX 3D: ScanlineRender core (game-engine style, CPU, multithreaded, no platform code).
//  1. raster pass per sample: triangle id + perspective-correct barycentrics + depth (z-buffer)
//  2. shading pass (deferred): texture / projections, lighting, environment reflections
//     (split-sum style: the lat-long environment is prefiltered into mip levels picked by roughness)
//  3. supersampling (sample grid) accumulates rgba -> anti-aliased edges
// Outputs rgba or a data pass (depth, world position, world normal, uv).

#ifndef SOLVFX_SOLVSCANLINE_H
#define SOLVFX_SOLVSCANLINE_H

#include <functional>
#include <memory>
#include <vector>

#include "Plugins/APFX/Common/APFXParticles.h"
#include "SolvScene.h"
#include "Engine/Solv3D/Deep/SolvDeepOps.h"

namespace Solv3D {

// a float RGBA image (rows bottom to top, like Natron); x1, y1 = pixel coordinates of the first pixel
struct TexImage
{
    int x1 = 0, y1 = 0, w = 0, h = 0;
    std::vector<float> data;               // w * h * 4, owned copy (render thread safe)
    // the texture's format in pixels (uv 0..1 maps onto it)
    double fx1 = 0, fy1 = 0, fx2 = 1, fy2 = 1;

    void sample(double px, double py, float* out) const; // bilinear, transparent outside

    // mip-mapped (trilinear) lookup: lod 0 = full resolution; build the mips once before rendering
    void buildMips();
    void sampleLod(double px, double py, double lod, float* out) const;
    std::vector<TexImage> mips;            // level 1, 2, ... (half size each)
};

// reconstruction filter applied to the samples (anti-aliasing of edges)
enum class ScanlineFilter { Box = 0, Triangle, Gaussian, Mitchell, BlackmanHarris };

enum class ScanlineOutput { RGBA = 0, Depth, Position, Normal, UV };

struct ScanlineSettings
{
    int width = 0, height = 0;               // output size in pixels (render window = whole format)
    int originX = 0, originY = 0;            // pixel coordinate of the first output pixel
    double formatX1 = 0, formatY1 = 0, formatX2 = 1, formatY2 = 1; // format in pixels (projection maps onto it)
    double pixelAspect = 1.;
    int samples = 16;                         // per pixel, stratified square grid (1 .. 64)
    ScanlineFilter filter = ScanlineFilter::BlackmanHarris;
    double filterWidth = 2.;                  // filter diameter in pixels (1 = within the pixel)
    bool textureFiltering = true;             // mip-mapped textures (no shimmering when small)
    ScanlineOutput output = ScanlineOutput::RGBA;
    double ambient = 0.15;                    // headlight shading floor for lit materials (no lights in the scene)
    bool transparency = true;                 // keep the texture alpha (off: every surface is opaque)
    bool zBuffer = true;                      // off: no depth test, later prims draw over earlier ones
    // 0 render camera, 1 perspective, 2 orthographic (forced on the camera), 3 uv (unwrap: the uv square
    // fills the format), 4 spherical (lat-long around the camera position)
    int projectionMode = 0;
    int threads = 0;                          // 0 = hardware concurrency
    int timeSamples = 1;                      // motion blur: time samples (passes are max(samples, timeSamples))
    // rays (SolvBvh)
    bool sceneReflections = true;             // reflective surfaces show the scene (off: only the environment)
    int reflectionBounces = 1;                // reflections seen inside reflections
    int reflectionSamples = 4;                // rays per pixel on rough surfaces
    int aoSamples = 16;                       // ambient occlusion: rays per pixel
    double aoDistance = 0.;                   // ambient occlusion: longest ray (scene units), 0 = from the scene size
    double displacementEdge = 3.;             // displaced surfaces: size of the added triangles (pixels)
    // depth of field from the camera (focus distance, f-stop, focal length; 1 unit = 1 cm). Surfaces need many samples,
    // splats do not
    bool depthOfField = false;
    bool splatSortPixels = false;             // splats: see SplatSettings
    // draws triangles faster than this code (graphics card), null or a failure = done here
    class RasterBackend* raster = nullptr;
};

// Visibility and depth maps from outside (see SolvGpuRaster). Always called from the thread that renders.
// The functions return false when they cannot do it: ScanlineRender then uses its own code.
class RasterBackend
{
public:
    virtual ~RasterBackend() {}

    // xyzw: 3 vertices per triangle: x, y in pixels, depth -1..1 and w (clip space). The pixel (x, y) is sampled at
    // (x + ox, y + oy). upload: the triangles changed since the last call.
    // triId: -1 = nothing; bary: perspective-correct weights of the first two vertices
    virtual bool visibility(const std::vector<float>& xyzw, bool upload, int w, int h, double ox, double oy, bool zTest,
                            std::vector<int>* triId, std::vector<float>* depth, std::vector<float>* bary) = 0;

    // xyz: 3 world points per triangle. z: distance along the view axis (perspective) or n + (0..1) * (f - n)
    // (orthographic) of the closest surface, the largest float where there is none
    virtual bool depthMap(const std::vector<float>& xyz, bool upload, const float* viewProj, int size, bool orthographic,
                          double n, double f, double farthest, std::vector<float>* z) = 0;
};

typedef std::function<const TexImage*(const std::shared_ptr<void>&)> TextureResolver;

// extra outputs (each width * height floats, optional)
struct ScanlineAOV
{
    std::vector<float>* depth = nullptr;  // closest surface: 1/z (far = 0) or distance along the view axis
    bool depthInverse = true;
    std::vector<float>* shadow = nullptr; // 0 lit .. 1 fully in shadow (anti-aliased)
    std::vector<float>* ao = nullptr;     // ambient occlusion: 1 open .. 0 fully closed in (anti-aliased)
    // data passes of the closest surface (not filtered, so values stay exact)
    std::vector<float>* position = nullptr; // world position, 3 per pixel
    std::vector<float>* normal = nullptr;   // world normal (facing the camera), 3 per pixel
    std::vector<float>* uv = nullptr;       // texture uv, 2 per pixel
    std::vector<float>* motion = nullptr;   // screen motion in pixels to the next frame, 2 per pixel
    const Scene* motionNext = nullptr;      // the scene one frame later (motion vectors)
    // shading passes (rgb, premultiplied, filtered like rgba): base + specular + reflection + coat + emission = rgba
    std::vector<float>* pass[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    APFXParticles::InfoImage* particles = nullptr;  // values and ID mattes of the particles (see Pass)
    std::vector<float>* material = nullptr; // closest surface: roughness, metalness, specular weight (data)
    // deep samples: rows of the picture (row 0 = originY), what every surface adds to its pixels. x from originX,
    // id = number of the mesh in the scene, from 1. When set, nothing else is rendered.
    std::vector<std::vector<SolvDeep::Fragment> >* deep = nullptr;
    // banks of fog as volumes, next to the samples in 'deep'. Stays empty when there is none
    SolvDeep::MutablePtr* fogDeep = nullptr;
    // light on the splats (see splatLighting). When set, nothing is rendered
    std::vector<struct SplatLighting>* splatLight = nullptr;
};

enum ScanlinePass
{
    eScanlinePassBase = 0,      // diffuse light of the base layer (+ unlit part)
    eScanlinePassSpecular,      // highlights of the lights
    eScanlinePassReflection,    // reflection of the scene and of the environment
    eScanlinePassCoat,          // coat highlights + reflection
    eScanlinePassEmission,
    eScanlinePassAlbedo,        // base colour x texture (not part of the sum)
    eScanlinePassCount
};

// motion blur: 'steps' are the scene at sub-frame times across the shutter (one = no blur). Samples are
// shared between the steps (each step gets its own sub-pixel positions), so blur costs about
// max(samples, steps) passes instead of samples * steps.
void scanlineRenderSteps(const std::vector<const Scene*>& steps,
                         const std::string& cameraPath,
                         const ScanlineSettings& s,
                         const TextureResolver& textures,
                         const TexImage* environment,
                         std::vector<float>* out,
                         const ScanlineAOV& aov);

// renders 'scene' through the camera prim 'cameraPath' (or a default camera when empty / missing)
// into out (width * height * 4, premultiplied rgba)
void scanlineRender(const Scene& scene,
                    const std::string& cameraPath,
                    const ScanlineSettings& s,
                    const TextureResolver& textures,
                    const TexImage* environment,
                    std::vector<float>* out);

// what the lights and shadows of the scene do to the splats: factors for the linear colour of every splat, as the
// renderer uses them. For the 3D viewer: smaller shadow maps. Splats without light on them are not in the list
struct SplatLighting
{
    const Splats* splats;                       // of the scene, only to compare
    Mat4 world;
    std::shared_ptr<std::vector<float> > rgb;   // 3 per splat
};
void splatLighting(const Scene& scene, const Vec3& eye, const TextureResolver& textures, int threads, std::vector<SplatLighting>* out);
} // namespace Solv3D

#endif // SOLVFX_SOLVSCANLINE_H
