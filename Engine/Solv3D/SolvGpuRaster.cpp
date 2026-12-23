/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvGpuRaster.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>

#include "Global/GLIncludes.h"

// (not in the OpenGL 2 headers)
#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
#ifndef GL_DEPTH_COMPONENT32F
#define GL_DEPTH_COMPONENT32F 0x8CAC
#endif

namespace Solv3D {

// The triangle number does not fit in one float with room to spare: it travels in two halves of 12 bits, as the
// place of the vertex in the buffer is not known to old GLSL.
static const char* const kSeeVertex =
    "#version 120\n"
    "attribute vec4 pos;\n"           // pixel x, y, depth -1..1, w
    "attribute vec4 info;\n"          // weights of the vertices 1 and 2, triangle number (high, low)
    "uniform vec4 frame;\n"           // 2 / width, 2 / height, offset of the samples
    "varying vec4 v;\n"
    "void main() {\n"
    "    vec2 p = (pos.xy + frame.zw) * frame.xy - 1.0;\n"
    "    gl_Position = vec4(p, pos.z, 1.0) * pos.w;\n"
    "    v = info;\n"
    "}\n";
static const char* const kSeeFragment =
    "#version 120\n"
    "varying vec4 v;\n"
    "void main() {\n"
    "    gl_FragColor = vec4(floor(v.z + 0.5) * 4096.0 + floor(v.w + 0.5) + 1.0, gl_FragCoord.z * 2.0 - 1.0, v.x, v.y);\n"
    "}\n";
// distance along the axis of the light, also as the depth: the depth of a projection is too coarse far away
static const char* const kDepthVertex =
    "#version 120\n"
    "attribute vec3 pos;\n"
    "uniform mat4 m;\n"
    "uniform vec4 range;\n"           // orthographic, near, far - near, 1 / farthest
    "varying float d;\n"
    "void main() {\n"
    "    gl_Position = m * vec4(pos, 1.0);\n"
    "    d = range.x > 0.5 ? (gl_Position.z * 0.5 + 0.5) * range.z + range.y : gl_Position.w;\n"
    "}\n";
static const char* const kDepthFragment =
    "#version 120\n"
    "uniform vec4 range;\n"
    "varying float d;\n"
    "void main() {\n"
    "    gl_FragColor = vec4(d, 0.0, 0.0, 1.0);\n"
    "    gl_FragDepth = clamp(d * range.w, 0.0, 1.0);\n"
    "}\n";

bool
GpuRaster::fail(const char* what)
{
    _error = what;
    _broken = true;

    return false;
}

unsigned int
GpuRaster::program(const char* vertex,
                   const char* fragment,
                   const char* const* attributes)
{
    const GLuint p = glCreateProgram();
    const char* const src[2] = { vertex, fragment };
    const GLenum kind[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
    for (int i = 0; i < 2; ++i) {
        const GLuint sh = glCreateShader(kind[i]);
        glShaderSource(sh, 1, &src[i], NULL);
        glCompileShader(sh);
        glAttachShader(p, sh);
        glDeleteShader(sh); // goes with the program
    }
    for (int i = 0; attributes[i]; ++i) {
        glBindAttribLocation(p, i, attributes[i]);
    }
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(p);

        return 0;
    }

    return p;
}

bool
GpuRaster::prepare()
{
    if (_broken) {
        return false;
    }
    if (_ready) {
        return true;
    }
    while (glGetError() != GL_NO_ERROR) {}
    const char* version = (const char*)glGetString(GL_VERSION);
    int major = 0, minor = 0;
    if ( !version || (std::sscanf(version, "%d.%d", &major, &minor) != 2) || (major * 10 + minor < 30) ) {
        return fail("OpenGL 3.0 or newer is needed");
    }
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &_maxSize);
    const char* const see[] = { "pos", "info", 0 };
    const char* const dep[] = { "pos", 0 };
    _seeProgram = program(kSeeVertex, kSeeFragment, see);
    _depthProgram = program(kDepthVertex, kDepthFragment, dep);
    if (!_seeProgram || !_depthProgram) {
        return fail("the shaders do not compile");
    }
    glGenBuffers(1, &_seeBuffer);
    glGenBuffers(1, &_depthBuffer);
    glGenFramebuffers(1, &_fbo);
    _ready = true;

    return true;
}

bool
GpuRaster::target(int w,
                  int h)
{
    if ( (w > _maxSize) || (h > _maxSize) ) {
        _error = "larger than the graphics card can draw";

        return false; // this size only
    }
    glBindFramebuffer(GL_FRAMEBUFFER, _fbo);
    if ( (w != _w) || (h != _h) ) {
        if (_color) {
            glDeleteTextures(1, &_color);
            glDeleteRenderbuffers(1, &_z);
        }
        glGenTextures(1, &_color);
        glBindTexture(GL_TEXTURE_2D, _color);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, NULL);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenRenderbuffers(1, &_z);
        glBindRenderbuffer(GL_RENDERBUFFER, _z);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, _color, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, _z);
        _w = w;
        _h = h;
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        _w = _h = 0;
        while (glGetError() != GL_NO_ERROR) {}

        return fail("float images cannot be drawn into");
    }
    glViewport(0, 0, w, h);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_MULTISAMPLE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glDepthRange(0., 1.);
    glClearDepth(1.);
    glEnable(GL_DEPTH_TEST);

    return true;
}

bool
GpuRaster::visibility(const std::vector<float>& xyzw,
                      bool upload,
                      int w,
                      int h,
                      double ox,
                      double oy,
                      bool zTest,
                      std::vector<int>* triId,
                      std::vector<float>* depth,
                      std::vector<float>* bary)
{
    const size_t tris = xyzw.size() / 12;
    if ( (tris > (1u << 23)) || !prepare() || !target(w, h) ) {
        return false;
    }
    glBindBuffer(GL_ARRAY_BUFFER, _seeBuffer);
    if ( upload || (_seeCount != tris) ) {
        // position (from the caller) then weights + number
        std::vector<float> info(tris * 12);
        for (size_t i = 0; i < tris; ++i) {
            float* o = &info[i * 12];
            const float hi = (float)(i >> 12), lo = (float)(i & 4095);
            o[0] = 1.f; o[1] = 0.f; o[2] = hi; o[3] = lo;
            o[4] = 0.f; o[5] = 1.f; o[6] = hi; o[7] = lo;
            o[8] = 0.f; o[9] = 0.f; o[10] = hi; o[11] = lo;
        }
        const size_t bytes = xyzw.size() * sizeof(float);
        glBufferData(GL_ARRAY_BUFFER, bytes * 2, NULL, GL_DYNAMIC_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, xyzw.data());
        glBufferSubData( GL_ARRAY_BUFFER, bytes, bytes, info.data() );
        _seeCount = tris;
    }
    glClearColor(0.f, 0.f, 0.f, 0.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDepthFunc(zTest ? GL_LESS : GL_ALWAYS);
    glUseProgram(_seeProgram);
    // OpenGL looks at the middle of the pixels, the renderer at (ox, oy) in them
    glUniform4f( glGetUniformLocation(_seeProgram, "frame"), 2.f / w, 2.f / h, (float)(0.5 - ox), (float)(0.5 - oy) );
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, (const void*)0);
    glVertexAttribPointer( 1, 4, GL_FLOAT, GL_FALSE, 0, (const void*)(tris * 12 * sizeof(float)) );
    glDrawArrays( GL_TRIANGLES, 0, (GLsizei)(tris * 3) );
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glUseProgram(0);
    const size_t n = (size_t)w * h;
    _read.resize(n * 4);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels( 0, 0, w, h, GL_RGBA, GL_FLOAT, _read.data() );
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (glGetError() != GL_NO_ERROR) {
        while (glGetError() != GL_NO_ERROR) {}
        _seeCount = 0;

        return fail("the graphics card could not draw the scene");
    }
    for (size_t k = 0; k < n; ++k) {
        const float* p = &_read[k * 4];
        const int id = (int)(p[0] + 0.5f) - 1;
        if ( (id >= 0) && ( (size_t)id < tris ) ) {
            (*triId)[k] = id;
            (*depth)[k] = p[1];
            (*bary)[k * 2] = std::max( 0.f, std::min(1.f, p[2]) );
            (*bary)[k * 2 + 1] = std::max( 0.f, std::min(1.f - (*bary)[k * 2], p[3]) );
        }
    }

    return true;
} // GpuRaster::visibility

bool
GpuRaster::depthMap(const std::vector<float>& xyz,
                    bool upload,
                    const float* viewProj,
                    int size,
                    bool orthographic,
                    double n,
                    double f,
                    double farthest,
                    std::vector<float>* z)
{
    const size_t tris = xyz.size() / 9;
    if ( !prepare() || !target(size, size) ) {
        return false;
    }
    glBindBuffer(GL_ARRAY_BUFFER, _depthBuffer);
    if ( upload || (_depthCount != tris) ) {
        glBufferData(GL_ARRAY_BUFFER, xyz.size() * sizeof(float), xyz.data(), GL_DYNAMIC_DRAW);
        _depthCount = tris;
    }
    glClearColor(0.f, 0.f, 0.f, 0.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDepthFunc(GL_LESS);
    glUseProgram(_depthProgram);
    glUniformMatrix4fv(glGetUniformLocation(_depthProgram, "m"), 1, GL_TRUE, viewProj);
    glUniform4f( glGetUniformLocation(_depthProgram, "range"), orthographic ? 1.f : 0.f, (float)n, (float)(f - n), (float)( 0.999 / std::max(1e-9, orthographic ? f : farthest) ) );
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (const void*)0);
    glDrawArrays( GL_TRIANGLES, 0, (GLsizei)(tris * 3) );
    glDisableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glUseProgram(0);
    const size_t count = (size_t)size * size;
    _read.resize(count * 4);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels( 0, 0, size, size, GL_RGBA, GL_FLOAT, _read.data() );
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (glGetError() != GL_NO_ERROR) {
        while (glGetError() != GL_NO_ERROR) {}
        _depthCount = 0;

        return fail("the graphics card could not draw the shadow maps");
    }
    z->resize(count);
    for (size_t k = 0; k < count; ++k) {
        (*z)[k] = _read[k * 4 + 3] > 0.5f ? _read[k * 4] : std::numeric_limits<float>::max();
    }

    return true;
} // GpuRaster::depthMap

void
GpuRaster::release()
{
    if (_seeProgram) { glDeleteProgram(_seeProgram); }
    if (_depthProgram) { glDeleteProgram(_depthProgram); }
    if (_seeBuffer) { glDeleteBuffers(1, &_seeBuffer); }
    if (_depthBuffer) { glDeleteBuffers(1, &_depthBuffer); }
    if (_color) { glDeleteTextures(1, &_color); }
    if (_z) { glDeleteRenderbuffers(1, &_z); }
    if (_fbo) { glDeleteFramebuffers(1, &_fbo); }
    _seeProgram = _depthProgram = _seeBuffer = _depthBuffer = _color = _z = _fbo = 0;
    _seeCount = _depthCount = 0;
    _w = _h = 0;
    _ready = false;
}
} // namespace Solv3D
