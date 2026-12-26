/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Global/GLIncludes.h"

#include "SolvSplatGL.h"
#include "Engine/Solv3D/SolvSplatRender.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

namespace Solv3D {

// attributes: 0 position, 1 + 2 the six values of the shape (covariance), 3 colour + strength, 4 light
static const char* kVertex =
    "#version 120\n"
    "attribute vec3 aPos; attribute vec3 aDiag; attribute vec3 aSide; attribute vec4 aColor; attribute vec3 aLight;\n"
    "uniform mat4 uMv; uniform mat4 uProj; uniform vec2 uScreen; uniform vec4 uLook; uniform vec3 uTint; uniform float uMost;\n"
    "varying vec4 vColor; varying vec3 vInv; varying float vSize;\n"
    "vec3 toLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }\n"
    "vec3 toScreen(vec3 c) { return mix(c * 12.92, 1.055 * pow(max(c, vec3(0.0001)), vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c)); }\n"
    "void main() {\n"
    "  vec4 c = uMv * vec4(aPos, 1.0);\n"
    "  vec4 p = uProj * c;\n"
    "  gl_Position = vec4(0.0, 0.0, 2.0, 1.0); gl_PointSize = 1.0; vColor = vec4(0.0); vInv = vec3(1.0, 0.0, 1.0); vSize = 1.0;\n"
    "  if (p.w <= 0.0 || p.z < -p.w) return;\n"
    "  vec2 n = p.xy / p.w;\n"
    "  if (abs(n.x) > 1.6 || abs(n.y) > 1.6) return;\n"
    "  vec2 q = clamp(n, -1.3, 1.3);\n"
    "  mat3 S = mat3(aDiag.x, aSide.x, aSide.y, aSide.x, aDiag.y, aSide.z, aSide.y, aSide.z, aDiag.z);\n"
    "  mat3 M = mat3(uMv[0].xyz, uMv[1].xyz, uMv[2].xyz);\n"
    // rows of the first order of the projection, in pixels
    "  vec3 px = vec3(uProj[0][0], uProj[1][0], uProj[2][0]), py = vec3(uProj[0][1], uProj[1][1], uProj[2][1]), pw = vec3(uProj[0][3], uProj[1][3], uProj[2][3]);\n"
    "  vec3 jx = (px - q.x * pw) / p.w * uScreen.x * 0.5 * M, jy = (py - q.y * pw) / p.w * uScreen.y * 0.5 * M;\n"
    "  float k = uLook.x * uLook.x;\n"
    "  vec3 sx = S * jx, sy = S * jy;\n"
    "  float a = dot(jx, sx) * k + 0.3, b = dot(jx, sy) * k, d = dot(jy, sy) * k + 0.3;\n"
    "  float r = 2.8284 * sqrt(max(a, d));\n"
    // larger than the driver can draw: smaller
    "  float lim = min(1.0, uMost * 0.5 / r); a *= lim * lim; b *= lim * lim; d *= lim * lim; r *= lim;\n"
    "  float det = a * d - b * b;\n"
    "  if (det <= 0.0) return;\n"
    "  vInv = vec3(d, -b, a) / det;\n"
    "  vSize = 2.0 * ceil(r) + 1.0;\n"
    "  gl_PointSize = vSize;\n"
    "  gl_Position = p;\n"
    "  vec3 col = aColor.rgb * uTint;\n"
    "  bool lit = aLight != vec3(1.0);\n"
    "  if (lit) col = (uLook.z > 0.5 ? max(col, vec3(0.0)) : toLinear(col)) * aLight;\n"
    "  if (lit) col = toScreen(col); else if (uLook.z > 0.5) col = pow(max(col, vec3(0.0)), vec3(1.0 / 2.2));\n"
    "  if (uLook.w > 0.5) col = mix(col, vec3(1.0, 0.82, 0.34), 0.35);\n"
    "  vColor = vec4(col, aColor.a * uLook.y);\n"
    "}\n";
static const char* kFragment =
    "#version 120\n"
    "varying vec4 vColor; varying vec3 vInv; varying float vSize; uniform float uKeep;\n"
    "void main() {\n"
    "  vec2 d = (gl_PointCoord - 0.5) * vSize; d.y = -d.y;\n"
    "  float e = vInv.x * d.x * d.x + 2.0 * vInv.y * d.x * d.y + vInv.z * d.y * d.y;\n"
    "  if (e > 8.0) discard;\n"
    "  float a = vColor.a * exp(-0.5 * e);\n"
    "  gl_FragColor = vec4(vColor.rgb * a, a * uKeep);\n"
    "}\n";

bool
SplatGL::program()
{
    if (_prog || _failed) {
        return _prog != 0;
    }
    _failed = true;
    if (!glCreateShader || !glUseProgram || !glBindBuffer || !glVertexAttribPointer) {
        return false;
    }
    const GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(v, 1, &kVertex, NULL);
    glShaderSource(f, 1, &kFragment, NULL);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aDiag");
    glBindAttribLocation(p, 2, "aSide");
    glBindAttribLocation(p, 3, "aColor");
    glBindAttribLocation(p, 4, "aLight");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glDeleteShader(v);
    glDeleteShader(f);
    if (!ok) {
        char log[1024] = { 0 };
        glGetProgramInfoLog(p, sizeof(log) - 1, NULL, log);
        std::fprintf(stderr, "[SOLVFX] splats in the 3D viewer: %s\n", log);
        glDeleteProgram(p);

        return false;
    }
    _prog = p;
    _uMv = glGetUniformLocation(p, "uMv");
    _uProj = glGetUniformLocation(p, "uProj");
    _uScreen = glGetUniformLocation(p, "uScreen");
    _uLook = glGetUniformLocation(p, "uLook");
    _uTint = glGetUniformLocation(p, "uTint");
    _uMost = glGetUniformLocation(p, "uMost");
    _uKeep = glGetUniformLocation(p, "uKeep");
    GLfloat range[2] = { 1.f, 64.f };
    glGetFloatv(GL_ALIASED_POINT_SIZE_RANGE, range);
    _most = std::max(8.f, range[1]);
    _failed = false;

    return true;
}

static const size_t kMany = 1200000;

// far first
void
SplatGL::sort(Job* j)
{
    const Splats& s = *j->splats;
    const size_t n = s.count;
    std::vector<unsigned int> key(n), k2(n), o2(n);
    j->order.resize(n);
    j->color.resize(n * 4);
    float lo = 1e30f, hi = -1e30f;
    std::vector<float> d(n);
    for (size_t i = 0; i < n; ++i) {
        const float* p = &s.pos[i * 3];
        if (j->ortho) {
            d[i] = (float)(j->row[0] * p[0] + j->row[1] * p[1] + j->row[2] * p[2]);
        } else {
            const double x = p[0] - j->eye[0], y = p[1] - j->eye[1], z = p[2] - j->eye[2];
            d[i] = (float)std::sqrt(x * x + y * y + z * z);
        }
        // colour from here
        float c[3] = { s.color[i * 3], s.color[i * 3 + 1], s.color[i * 3 + 2] };
        if ( (j->degree > 0) && (s.degree > 0) ) {
            double v[3];
            for (int k = 0; k < 3; ++k) { v[k] = j->ortho ? j->row[k] : p[k] - j->eye[k]; }
            const double l = 1. / std::max( 1e-12, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) );
            for (int k = 0; k < 3; ++k) { v[k] *= l; }
            splatDirectionColor(s, i, j->degree, v, c);
        }
        if ( !s.vel.empty() ) {
            // bright particles keep their colour
            const float most = std::max( c[0], std::max(c[1], c[2]) );
            if (most > 1.f) { for (int k = 0; k < 3; ++k) { c[k] /= most; } }
        }
        for (int k = 0; k < 3; ++k) { j->color[i * 4 + k] = (unsigned char)std::max( 0.f, std::min(255.f, c[k] * 255.f + 0.5f) ); }
        j->color[i * 4 + 3] = (unsigned char)std::max( 0.f, std::min(255.f, s.alpha[i] * 255.f + 0.5f) );
        lo = std::min(lo, d[i]);
        hi = std::max(hi, d[i]);
    }
    // near splats need fine steps: square root
    const float k = 4194303.f / std::sqrt( std::max(1e-20f, hi - lo) );
    for (size_t i = 0; i < n; ++i) {
        key[i] = 4194303u - std::min( 4194303u, (unsigned int)(std::sqrt( std::max(0.f, d[i] - lo) ) * k) );
        j->order[i] = (unsigned int)i;
    }
    for (int pass = 0; pass < 2; ++pass) {
        const int sh = pass * 11;
        std::vector<size_t> c(2049, 0);
        for (size_t i = 0; i < n; ++i) { ++c[( (key[i] >> sh) & 2047u ) + 1]; }
        for (int i = 0; i < 2048; ++i) { c[i + 1] += c[i]; }
        for (size_t i = 0; i < n; ++i) {
            const size_t t = c[(key[i] >> sh) & 2047u]++;
            k2[t] = key[i];
            o2[t] = j->order[i];
        }
        key.swap(k2);
        j->order.swap(o2);
    }
    j->done = true;
}

bool
SplatGL::ready()
{
    for (std::map<const Splats*, Set>::const_iterator it = _sets.begin(); it != _sets.end(); ++it) {
        if (it->second.job && it->second.job->done) {
            return true;
        }
    }

    return false;
}

bool
SplatGL::draw(const SplatsPtr& s, const Mat4& view, const Mat4& proj, int w, int h, const Look& look)
{
    if ( !s || !s->count || !program() ) {
        return false;
    }
    Set& q = _sets[s.get()];
    q.lastUse = _frame;
    if (!q.vbo) {
        q.splats = s;
        struct Vertex { float p[3], d[3], o[3]; };
        std::vector<Vertex> v(s->count);
        for (size_t i = 0; i < s->count; ++i) {
            const float* r = &s->rot[i * 4];
            const float a = r[0], b = r[1], c = r[2], e = r[3];
            const float R[3][3] = { { 1 - 2 * (c * c + e * e), 2 * (b * c - a * e), 2 * (b * e + a * c) }, { 2 * (b * c + a * e), 1 - 2 * (b * b + e * e), 2 * (c * e - a * b) },
                                    { 2 * (b * e - a * c), 2 * (c * e + a * b), 1 - 2 * (b * b + c * c) } };
            float S[3][3];
            for (int y = 0; y < 3; ++y) {
                for (int x = 0; x < 3; ++x) {
                    S[y][x] = 0.f;
                    for (int k = 0; k < 3; ++k) { S[y][x] += R[y][k] * R[x][k] * s->scale[i * 3 + k] * s->scale[i * 3 + k]; }
                }
            }
            Vertex& o = v[i];
            for (int k = 0; k < 3; ++k) {
                o.p[k] = s->pos[i * 3 + k];
                o.d[k] = S[k][k];
            }
            o.o[0] = S[0][1]; o.o[1] = S[0][2]; o.o[2] = S[1][2];
        }
        GLuint b[4];
        glGenBuffers(4, b);
        q.vbo = b[0];
        q.ibo = b[1];
        q.cbo = b[2];
        q.lbo = b[3];
        glBindBuffer(GL_ARRAY_BUFFER, q.vbo);
        glBufferData( GL_ARRAY_BUFFER, v.size() * sizeof(Vertex), v.data(), GL_STATIC_DRAW );
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    // the order: a new one in the background when the camera is somewhere else
    const Mat4 back = view.inverse();
    const bool ortho = std::fabs(proj.m[3][3]) > 0.5;
    const Vec3 eye = back.point( Vec3() );
    const double now[4] = { ortho ? view.m[2][0] : eye.x, ortho ? view.m[2][1] : eye.y, ortho ? view.m[2][2] : eye.z, ortho ? 1. : 0. };
    if (q.job && q.job->done) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, q.ibo);
        glBufferData( GL_ELEMENT_ARRAY_BUFFER, q.job->order.size() * sizeof(unsigned int), q.job->order.data(), GL_STREAM_DRAW );
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ARRAY_BUFFER, q.cbo);
        glBufferData( GL_ARRAY_BUFFER, q.job->color.size(), q.job->color.data(), GL_STREAM_DRAW );
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        q.inOrder = q.job->order.size();
        q.few.clear();
        if (q.inOrder > kMany) {
            q.order.swap(q.job->order);
        }
        q.job.reset();
    }
    bool same = q.inOrder != 0;
    for (int k = 0; k < 4; ++k) { same = same && ( std::fabs(now[k] - q.key[k]) <= 1e-9 * (1. + std::fabs(now[k])) ); }
    if (!same && !q.job) {
        std::shared_ptr<Job> j = std::make_shared<Job>();
        j->splats = s;
        j->ortho = ortho;
        j->degree = look.degree;
        for (int k = 0; k < 3; ++k) { j->eye[k] = now[k]; j->row[k] = -now[k]; }
        for (int k = 0; k < 4; ++k) { q.key[k] = now[k]; }
        q.job = j;
        if (look.wait || !q.inOrder) {
            sort( j.get() );

            return draw(s, view, proj, w, h, look);
        }
        std::thread( [j]() { sort( j.get() ); } ).detach();
    }
    // fewer splats, each a little larger
    const int step = look.light ? (int)( (q.inOrder + kMany - 1) / kMany ) : 1;
    glUseProgram(_prog);
    float m[16], p[16];
    for (int c = 0; c < 4; ++c) { for (int r = 0; r < 4; ++r) { m[c * 4 + r] = (float)view.m[r][c]; p[c * 4 + r] = (float)proj.m[r][c]; } }
    glUniformMatrix4fv(_uMv, 1, GL_FALSE, m);
    glUniformMatrix4fv(_uProj, 1, GL_FALSE, p);
    glUniform2f(_uScreen, (float)w, (float)h);
    glUniform4f(_uLook, (float)(look.size * std::sqrt( (double)step )), (float)look.opacity, look.linear ? 1.f : 0.f, look.selected ? 1.f : 0.f);
    glUniform3f(_uTint, (float)look.tint.x, (float)look.tint.y, (float)look.tint.z);
    glUniform1f(_uMost, _most);
    glUniform1f( _uKeep, 1.f - std::max( 0.f, std::min(1.f, s->glow) ) );
    glEnable(GL_VERTEX_PROGRAM_POINT_SIZE);
    glEnable(GL_POINT_SPRITE);
    glTexEnvi(GL_POINT_SPRITE, GL_COORD_REPLACE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    glBindBuffer(GL_ARRAY_BUFFER, q.vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, q.ibo);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 36, (void*)0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 36, (void*)12);
    glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 36, (void*)24);
    glBindBuffer(GL_ARRAY_BUFFER, q.cbo);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4, (void*)0);
    for (int k = 0; k < 4; ++k) { glEnableVertexAttribArray(k); }
    const bool lit = look.lit && (look.lit->size() == s->count * 3);
    if (lit) {
        glBindBuffer(GL_ARRAY_BUFFER, q.lbo);
        if (q.lit != look.lit) {
            glBufferData( GL_ARRAY_BUFFER, look.lit->size() * sizeof(float), look.lit->data(), GL_STREAM_DRAW );
            q.lit = look.lit;
        }
        glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, 0, (void*)0);
        glEnableVertexAttribArray(4);
    } else {
        glVertexAttrib3f(4, 1.f, 1.f, 1.f);
    }
    if (step > 1) {
        // always the same ones, still in order
        if ( q.few.empty() ) {
            q.few.reserve(q.order.size() / step + 1);
            for (size_t i = 0; i < q.order.size(); ++i) { if (q.order[i] % step == 0) { q.few.push_back(q.order[i]); } }
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDrawElements( GL_POINTS, (GLsizei)q.few.size(), GL_UNSIGNED_INT, q.few.data() );
    } else {
        glDrawElements(GL_POINTS, (GLsizei)q.inOrder, GL_UNSIGNED_INT, (void*)0);
    }
    for (int k = 0; k < (lit ? 5 : 4); ++k) { glDisableVertexAttribArray(k); }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDepthMask(GL_TRUE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_POINT_SPRITE);
    glDisable(GL_VERTEX_PROGRAM_POINT_SIZE);
    glUseProgram(0);

    return true;
}

void
SplatGL::endFrame()
{
    ++_frame;
    for (std::map<const Splats*, Set>::iterator it = _sets.begin(); it != _sets.end(); ) {
        if (_frame - it->second.lastUse > 30) {
            GLuint b[4] = { it->second.vbo, it->second.ibo, it->second.cbo, it->second.lbo };
            glDeleteBuffers(4, b);
            it = _sets.erase(it);
        } else {
            ++it;
        }
    }
}

void
SplatGL::release()
{
    for (std::map<const Splats*, Set>::iterator it = _sets.begin(); it != _sets.end(); ++it) {
        GLuint b[4] = { it->second.vbo, it->second.ibo, it->second.cbo, it->second.lbo };
        glDeleteBuffers(4, b);
    }
    _sets.clear();
    if (_prog) {
        glDeleteProgram(_prog);
        _prog = 0;
    }
}
} // namespace Solv3D
