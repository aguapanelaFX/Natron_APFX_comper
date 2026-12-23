// off-screen OpenGL for the test bench (Linux, software driver)
#include <EGL/egl.h>
#include <cstdio>
#include "Global/GLIncludes.h"
inline bool makeContext()
{
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); EGLint a, b, n; if (!eglInitialize(d, &a, &b)) return false;
    eglBindAPI(EGL_OPENGL_API); const EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    EGLConfig c; if (!eglChooseConfig(d, at, &c, 1, &n) || !n) return false;
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, NULL); const EGLint pb[] = { EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE };
    if (!eglMakeCurrent(d, eglCreatePbufferSurface(d, c, pb), eglCreatePbufferSurface(d, c, pb), x) && !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, x)) return false;
    if (!gladLoadGLLoader((GLADloadproc)eglGetProcAddress)) return false;
    printf("%s / %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER)); return true;
}
