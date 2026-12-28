// Small OpenFX host for tests: runs one node of a plug-in file on float images, CPU or OpenGL (textures).
#pragma once
#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxInteract.h"
#include "ofxMemory.h"
#include "ofxMessage.h"
#include "ofxMultiThread.h"
#include "ofxOpenGLRender.h"
#include "ofxProgress.h"
#include "ofxParam.h"
#include "ofxParametricParam.h"
#include "nuke/fnOfxExtensions.h"
#include <algorithm>
#include "ofxProperty.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
namespace mini {
struct Val { std::string s; double d = 0; int i = 0; void* p = nullptr; };
struct Props { std::map<std::string, std::vector<Val>> m; Val& at(const std::string& n, int i) { auto& v = m[n]; if ((int)v.size() <= i) v.resize(i + 1); return v[i]; }
    void S(const char* n, const std::string& v, int i = 0) { at(n, i).s = v; } void I(const char* n, int v, int i = 0) { at(n, i).i = v; } void D(const char* n, double v, int i = 0) { at(n, i).d = v; } void P(const char* n, void* v, int i = 0) { at(n, i).p = v; } };
struct Img { int x1 = 0, y1 = 0, x2 = 0, y2 = 0, c = 4; std::vector<float> d; unsigned tex = 0; Img() {} Img(int w, int h, int comps = 4) : x2(w), y2(h), c(comps), d((size_t)w * h * comps) {} float* px(int x, int y) { return &d[((size_t)(y - y1) * (x2 - x1) + x - x1) * c]; } };
struct Param { std::string type; Props props; std::vector<double> v; std::string s; std::map<int, std::map<double, double>> curves; std::map<int, std::function<double(double)>> moves; /* over time */ std::map<double, std::vector<double>> keys; };
struct Clip { Props props; Img* img = nullptr; std::map<std::string, Img*> layers; std::function<Img*(double)> at; /* sequences */ int fetched = 0; };
struct Effect { Props props, params; std::map<std::string, std::unique_ptr<Param>> p; std::map<std::string, std::unique_ptr<Clip>> clips; std::vector<std::string> order; };
inline int& threads() { static int n = std::max(1u, std::thread::hardware_concurrency()); return n; }
inline thread_local int tIndex = -1;
inline Props* PS(OfxPropertySetHandle h) { return (Props*)h; }
inline bool& glOn() { static bool b = false; return b; }
inline OfxPropertySetHandle H(Props& p) { return (OfxPropertySetHandle)&p; }
// ---- suites
inline std::recursive_mutex& pm() { static std::recursive_mutex m; return m; }
#define MINI_LOCK std::lock_guard<std::recursive_mutex> g(pm())
#define MINI_PROP(NAME, T, G, F, CONV) \
    static OfxStatus set##NAME(OfxPropertySetHandle h, const char* n, int i, T v) { MINI_LOCK; PS(h)->at(n, i).F = CONV; return 0; } \
    static OfxStatus set##NAME##s(OfxPropertySetHandle h, const char* n, int c, G vs) { for (int i = 0; i < c; ++i) set##NAME(h, n, i, vs[i]); return 0; }
MINI_PROP(Ptr, void*, void* const*, p, v)
MINI_PROP(Str, const char*, const char* const*, s, v ? v : "")
MINI_PROP(Dbl, double, const double*, d, v)
MINI_PROP(Int, int, const int*, i, v)
#define MINI_GET(NAME, T, F) \
    static OfxStatus get##NAME(OfxPropertySetHandle h, const char* n, int i, T* v) { MINI_LOCK; *v = (T)PS(h)->at(n, i).F; return 0; } \
    static OfxStatus get##NAME##s(OfxPropertySetHandle h, const char* n, int c, T* v) { for (int i = 0; i < c; ++i) get##NAME(h, n, i, v + i); return 0; }
MINI_GET(Ptr, void*, p)
MINI_GET(Str, const char*, s.c_str())
MINI_GET(Dbl, double, d)
MINI_GET(Int, int, i)
static OfxStatus propReset(OfxPropertySetHandle h, const char* n) { MINI_LOCK; PS(h)->m.erase(n); return 0; }
static OfxStatus propDim(OfxPropertySetHandle h, const char* n, int* c) { MINI_LOCK; auto it = PS(h)->m.find(n); *c = it == PS(h)->m.end() ? 0 : (int)it->second.size(); return 0; }
static OfxPropertySuiteV1 propSuite = { setPtr, setStr, setDbl, setInt, setPtrs, setStrs, setDbls, setInts, getPtr, getStr, getDbl, getInt, getPtrs, getStrs, getDbls, getInts, propReset, propDim };

inline Effect* FX(const void* h) { return (Effect*)h; }
static OfxStatus fxProps(OfxImageEffectHandle h, OfxPropertySetHandle* p) { *p = H(FX(h)->props); return 0; }
static OfxStatus fxParams(OfxImageEffectHandle h, OfxParamSetHandle* p) { *p = (OfxParamSetHandle)h; return 0; }
static OfxStatus clipDefine(OfxImageEffectHandle h, const char* n, OfxPropertySetHandle* p) { auto& c = FX(h)->clips[n]; c.reset(new Clip); c->props.S(kOfxPropName, n); c->props.S(kOfxPropType, kOfxTypeClip); if (p) *p = H(c->props); return 0; }
static OfxStatus clipHandle(OfxImageEffectHandle h, const char* n, OfxImageClipHandle* c, OfxPropertySetHandle* p) { auto it = FX(h)->clips.find(n); if (it == FX(h)->clips.end()) return kOfxStatErrBadHandle; if (c) *c = (OfxImageClipHandle)it->second.get(); if (p) *p = H(it->second->props); return 0; }
static OfxStatus clipProps(OfxImageClipHandle c, OfxPropertySetHandle* p) { *p = H(((Clip*)c)->props); return 0; }
inline Props* imageProps(Clip* c, bool texture, double t = 0)
{
    Img* im = c->at ? c->at(t) : c->img; ++c->fetched; Props* p = new Props; const int b[4] = { im->x1, im->y1, im->x2, im->y2 };
    for (int i = 0; i < 4; ++i) { p->I(kOfxImagePropBounds, b[i], i); p->I(kOfxImagePropRegionOfDefinition, b[i], i); }
    p->S(kOfxPropType, kOfxTypeImage); p->S(kOfxImageEffectPropPixelDepth, kOfxBitDepthFloat); p->S(kOfxImageEffectPropComponents, im->c == 4 ? kOfxImageComponentRGBA : kOfxImageComponentAlpha);
    p->S(kOfxImageEffectPropPreMultiplication, kOfxImagePreMultiplied); p->D(kOfxImageEffectPropRenderScale, 1, 0); p->D(kOfxImageEffectPropRenderScale, 1, 1); p->D(kOfxImagePropPixelAspectRatio, 1);
    p->I(kOfxImagePropRowBytes, (im->x2 - im->x1) * im->c * 4); p->S(kOfxImagePropField, kOfxImageFieldNone); p->S(kOfxImagePropUniqueIdentifier, "x");
    if (texture) { p->I(kOfxImageEffectPropOpenGLTextureIndex, (int)im->tex); p->I(kOfxImageEffectPropOpenGLTextureTarget, 0x0DE1); } else p->P(kOfxImagePropData, im->d.data());
    return p;
}
static OfxStatus clipImage(OfxImageClipHandle c, OfxTime t, const OfxRectD*, OfxPropertySetHandle* p) { if (!((Clip*)c)->img) return kOfxStatFailed; *p = (OfxPropertySetHandle)imageProps((Clip*)c, false, t); return 0; }
static OfxStatus clipTexture(OfxImageClipHandle c, OfxTime, const char*, const OfxRectD*, OfxPropertySetHandle* p) { if (!((Clip*)c)->img) return kOfxStatFailed; *p = (OfxPropertySetHandle)imageProps((Clip*)c, true); return 0; }
static OfxStatus clipLayer(OfxImageClipHandle c, OfxTime t, const char* plane, const OfxRectD*, OfxPropertySetHandle* p)
{
    Clip* k = (Clip*)c; if (std::string(plane) == kFnOfxImagePlaneColour) return clipImage(c, t, nullptr, p);
    if (!k->layers.count(plane)) return kOfxStatFailed; Clip l; l.img = k->layers[plane]; Props* r = imageProps(&l, false, t); r->S(kOfxImageEffectPropComponents, plane); *p = (OfxPropertySetHandle)r; return 0;
}
static FnOfxImageEffectPlaneSuiteV1 planeSuite = { clipLayer };
static OfxStatus clipFree(OfxPropertySetHandle p) { delete (Props*)p; return 0; }
static OfxStatus clipRod(OfxImageClipHandle c, OfxTime, OfxRectD* r) { Img* i = ((Clip*)c)->img; if (!i) return kOfxStatFailed; r->x1 = i->x1; r->y1 = i->y1; r->x2 = i->x2; r->y2 = i->y2; return 0; }
static int fxAbort(OfxImageEffectHandle) { return 0; }
static OfxStatus memA(OfxImageEffectHandle, size_t n, OfxImageMemoryHandle* m) { *m = (OfxImageMemoryHandle)malloc(n); return 0; }
static OfxStatus memF(OfxImageMemoryHandle m) { free(m); return 0; }
static OfxStatus memL(OfxImageMemoryHandle m, void** p) { *p = m; return 0; }
static OfxStatus memU(OfxImageMemoryHandle) { return 0; }
static OfxImageEffectSuiteV1 fxSuite = { fxProps, fxParams, clipDefine, clipHandle, clipProps, clipImage, clipFree, clipRod, fxAbort, memA, memF, memL, memU };

static OfxStatus parDefine(OfxParamSetHandle h, const char* type, const char* n, OfxPropertySetHandle* p) { auto& q = FX(h)->p[n]; q.reset(new Param); q->type = type; q->props.S(kOfxPropName, n); q->props.S(kOfxParamPropType, type); q->props.S(kOfxPropType, kOfxTypeParameter); FX(h)->order.push_back(n); if (p) *p = H(q->props); return 0; }
static OfxStatus parHandle(OfxParamSetHandle h, const char* n, OfxParamHandle* q, OfxPropertySetHandle* p) { auto it = FX(h)->p.find(n); if (it == FX(h)->p.end()) return kOfxStatErrUnknown; if (q) *q = (OfxParamHandle)it->second.get(); if (p) *p = H(it->second->props); return 0; }
static OfxStatus parSetProps(OfxParamSetHandle h, OfxPropertySetHandle* p) { *p = H(FX(h)->params); return 0; }
static OfxStatus parProps(OfxParamHandle h, OfxPropertySetHandle* p) { *p = H(((Param*)h)->props); return 0; }
inline int dims(const std::string& t) { return t == kOfxParamTypeRGB || t == kOfxParamTypeDouble3D || t == kOfxParamTypeInteger3D ? 3 : t == kOfxParamTypeRGBA ? 4 : t == kOfxParamTypeDouble2D || t == kOfxParamTypeInteger2D ? 2 : 1; }
inline bool isInt(const std::string& t) { return t == kOfxParamTypeInteger || t == kOfxParamTypeInteger2D || t == kOfxParamTypeInteger3D || t == kOfxParamTypeChoice || t == kOfxParamTypeBoolean; }
inline bool isStr(const std::string& t) { return t == kOfxParamTypeString || t == kOfxParamTypeCustom || t == "OfxParamTypeStrChoice"; }
inline OfxStatus parGet(OfxParamHandle h, va_list a) { MINI_LOCK; Param* p = (Param*)h; if (isStr(p->type)) { *va_arg(a, const char**) = p->s.c_str(); return 0; } p->v.resize(4); for (int i = 0; i < dims(p->type); ++i) { if (isInt(p->type)) *va_arg(a, int*) = (int)p->v[i]; else *va_arg(a, double*) = p->v[i]; } return 0; }
inline OfxStatus parSet(OfxParamHandle h, va_list a) { MINI_LOCK; Param* p = (Param*)h; if (isStr(p->type)) { p->s = va_arg(a, const char*); return 0; } p->v.resize(4); for (int i = 0; i < dims(p->type); ++i) p->v[i] = isInt(p->type) ? va_arg(a, int) : va_arg(a, double); return 0; }
static OfxStatus parGetV(OfxParamHandle h, ...) { va_list a; va_start(a, h); OfxStatus s = parGet(h, a); va_end(a); return s; }
static OfxStatus parGetT(OfxParamHandle h, OfxTime t, ...) { va_list a; va_start(a, t); { MINI_LOCK; Param* p = (Param*)h; p->v.resize(4); for (auto& m : p->moves) { p->v[m.first] = m.second(t); } if (!p->keys.empty()) { auto b = p->keys.lower_bound(t); if (b == p->keys.end()) p->v = p->keys.rbegin()->second; else if (b == p->keys.begin() || b->first == t) p->v = b->second; else { auto a = std::prev(b); const double k = (t - a->first) / (b->first - a->first); for (int i = 0; i < 4; ++i) p->v[i] = a->second[i] + (b->second[i] - a->second[i]) * k; } } } OfxStatus s = parGet(h, a); va_end(a); return s; }
static OfxStatus parDer(OfxParamHandle, OfxTime, ...) { return kOfxStatFailed; }
static OfxStatus parInt(OfxParamHandle, OfxTime, OfxTime, ...) { return kOfxStatFailed; }
static OfxStatus parSetV(OfxParamHandle h, ...) { va_list a; va_start(a, h); OfxStatus s = parSet(h, a); va_end(a); return s; }
static OfxStatus parSetT(OfxParamHandle h, OfxTime t, ...) { va_list a; va_start(a, t); OfxStatus s = parSet(h, a); { MINI_LOCK; if (!isStr(((Param*)h)->type)) ((Param*)h)->keys[t] = ((Param*)h)->v; } va_end(a); return s; }
static OfxStatus parKeys(OfxParamHandle h, unsigned* n) { MINI_LOCK; *n = (unsigned)((Param*)h)->keys.size(); return 0; }
static OfxStatus parKeyT(OfxParamHandle h, unsigned i, OfxTime* t) { MINI_LOCK; auto& k = ((Param*)h)->keys; if (i >= k.size()) return kOfxStatErrBadIndex; *t = std::next(k.begin(), i)->first; return 0; }
static OfxStatus parKeyI(OfxParamHandle, OfxTime, int, int*) { return kOfxStatFailed; }
static OfxStatus parDel(OfxParamHandle, OfxTime) { return 0; }
static OfxStatus parDelA(OfxParamHandle h) { MINI_LOCK; ((Param*)h)->keys.clear(); return 0; }
static OfxStatus parCopy(OfxParamHandle, OfxParamHandle, OfxTime, const OfxRangeD*) { return 0; }
static OfxStatus parEdB(OfxParamSetHandle, const char*) { return 0; }
static OfxStatus parEdE(OfxParamSetHandle) { return 0; }
static OfxParameterSuiteV1 parSuite = { parDefine, parHandle, parSetProps, parProps, parGetV, parGetT, parDer, parInt, parSetV, parSetT, parKeys, parKeyT, parKeyI, parDel, parDelA, parCopy, parEdB, parEdE };

// curves: straight lines between the points
static OfxStatus curGet(OfxParamHandle h, int c, OfxTime, double x, double* v) { MINI_LOCK; auto& m = ((Param*)h)->curves[c]; *v = 0; if (m.empty()) return 0; auto b = m.lower_bound(x); if (b == m.end()) { *v = m.rbegin()->second; return 0; } if (b == m.begin()) { *v = b->second; return 0; } auto a = std::prev(b); *v = a->second + (b->second - a->second) * (x - a->first) / (b->first - a->first); return 0; }
static OfxStatus curN(OfxParamHandle h, int c, double, int* n) { MINI_LOCK; *n = (int)((Param*)h)->curves[c].size(); return 0; }
static OfxStatus curNth(OfxParamHandle h, int c, double, int n, double* k, double* v) { MINI_LOCK; auto& m = ((Param*)h)->curves[c]; if (n >= (int)m.size()) return kOfxStatErrBadIndex; auto i = std::next(m.begin(), n); *k = i->first; *v = i->second; return 0; }
static OfxStatus curSet(OfxParamHandle h, int c, double, int n, double k, double v, bool) { MINI_LOCK; auto& m = ((Param*)h)->curves[c]; if (n >= (int)m.size()) return kOfxStatErrBadIndex; m.erase(std::next(m.begin(), n)); m[k] = v; return 0; }
static OfxStatus curAdd(OfxParamHandle h, int c, double, double k, double v, bool) { MINI_LOCK; ((Param*)h)->curves[c][k] = v; return 0; }
static OfxStatus curDel(OfxParamHandle h, int c, int n) { MINI_LOCK; auto& m = ((Param*)h)->curves[c]; if (n >= (int)m.size()) return kOfxStatErrBadIndex; m.erase(std::next(m.begin(), n)); return 0; }
static OfxStatus curDelA(OfxParamHandle h, int c) { MINI_LOCK; ((Param*)h)->curves[c].clear(); return 0; }
static OfxParametricParameterSuiteV1 curSuite = { curGet, curN, curNth, curSet, curAdd, curDel, curDelA };

static OfxStatus mAlloc(void*, size_t n, void** p) { *p = malloc(n); return 0; }
static OfxStatus mFree(void* p) { free(p); return 0; }
static OfxMemorySuiteV1 memSuite = { mAlloc, mFree };
static OfxStatus mt(OfxThreadFunctionV1 f, unsigned n, void* a) { if (!n) n = threads(); if (n == 1) { f(0, 1, a); return 0; } std::vector<std::thread> t; for (unsigned i = 0; i < n; ++i) t.emplace_back([=] { tIndex = (int)i; f(i, n, a); }); for (auto& x : t) x.join(); return 0; }
static OfxStatus mtN(unsigned* n) { *n = threads(); return 0; }
static OfxStatus mtI(unsigned* n) { *n = std::max(0, tIndex); return 0; }
static int mtS() { return tIndex >= 0; }
static OfxStatus mxC(OfxMutexHandle* m, int) { *m = (OfxMutexHandle) new std::recursive_mutex; return 0; }
static OfxStatus mxD(const OfxMutexHandle m) { delete (std::recursive_mutex*)m; return 0; }
static OfxStatus mxL(const OfxMutexHandle m) { ((std::recursive_mutex*)m)->lock(); return 0; }
static OfxStatus mxU(const OfxMutexHandle m) { ((std::recursive_mutex*)m)->unlock(); return 0; }
static OfxStatus mxT(const OfxMutexHandle m) { return ((std::recursive_mutex*)m)->try_lock() ? 0 : kOfxStatFailed; }
static OfxMultiThreadSuiteV1 mtSuite = { mt, mtN, mtI, mtS, mxC, mxD, mxL, mxU, mxT };
static OfxStatus msg(void*, const char* t, const char*, const char* f, ...) { va_list a; va_start(a, f); printf("[%s] ", t); vprintf(f, a); printf("\n"); va_end(a); return 0; }
static OfxStatus msgC(void*) { return 0; }
static OfxMessageSuiteV1 msg1 = { msg };
static OfxMessageSuiteV2 msg2 = { msg, msg, msgC };
// the bar of long work: stopAt < 1 presses stop there
inline double& stopAt() { static double v = 2; return v; }
inline double& barAt() { static double v = 0; return v; }
static OfxStatus prS(void*, const char*) { barAt() = 0; return 0; }
static OfxStatus prU(void*, double v) { barAt() = v; return v >= stopAt() ? kOfxStatReplyNo : kOfxStatOK; }
static OfxStatus prE(void*) { return 0; }
static OfxProgressSuiteV1 prSuite = { prS, prU, prE };
static OfxStatus glFlush_() { return 0; }
static OfxImageEffectOpenGLRenderSuiteV1 glSuite = { clipTexture, clipFree, glFlush_ };
static char dummySuite[4096];
static const void* fetch(OfxPropertySetHandle, const char* n, int v)
{
    const std::string s = n;
    if (s == kOfxImageEffectSuite) return &fxSuite; if (s == kOfxPropertySuite) return &propSuite; if (s == kOfxParameterSuite) return &parSuite; if (s == kOfxMemorySuite) return &memSuite; if (s == kOfxParametricParameterSuite && v == 1) return &curSuite; if (s == kFnOfxImageEffectPlaneSuite && v == 1) return &planeSuite;
    if (s == kOfxMultiThreadSuite) return &mtSuite; if (s == kOfxMessageSuite) return v == 1 ? (void*)&msg1 : (void*)&msg2; if (s == kOfxOpenGLRenderSuite) return &glSuite; if (s == kOfxProgressSuite && v == 1) return &prSuite; if (s == kOfxInteractSuite) return dummySuite;
    return nullptr;
}

class Plugin
{
public:
    Plugin(const std::string& file, const std::string& id)
    {
        void* so = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL); if (!so) { printf("%s\n", dlerror()); exit(2); }
        auto num = (int (*)())dlsym(so, "OfxGetNumberOfPlugins"); auto get = (OfxPlugin * (*)(int))dlsym(so, "OfxGetPlugin");
        for (int i = 0; i < num(); ++i) if (id == get(i)->pluginIdentifier) pl = get(i);
        if (!pl) { printf("no %s\n", id.c_str()); exit(2); }
        Props& h = *new Props; h.S(kOfxPropType, kOfxTypeImageEffectHost); h.S(kOfxPropName, "mini"); h.S(kOfxPropLabel, "mini"); h.I(kOfxPropAPIVersion, 1, 0); h.I(kOfxPropAPIVersion, 3, 1);
        h.I(kOfxImageEffectPropSupportsMultiResolution, 1); h.S(kOfxImageEffectPropSupportedComponents, kOfxImageComponentRGBA, 0); h.S(kOfxImageEffectPropSupportedComponents, kOfxImageComponentAlpha, 1);
        h.S(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextFilter, 0); h.S(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGeneral, 1); h.S(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthFloat);
        h.S(kOfxImageEffectPropOpenGLRenderSupported, "true"); h.I(kOfxParamHostPropMaxParameters, -1); h.I(kOfxParamHostPropMaxPages, 0); h.I(kOfxParamHostPropPageRowColumnCount, 0, 1);
        static OfxHost host; host.host = H(h); host.fetchSuite = fetch; pl->setHost(&host);
        // like in an application: described by one thread only
        static std::mutex once; std::lock_guard<std::mutex> l(once);
        call(kOfxActionLoad, nullptr, nullptr, nullptr);
        call(kOfxActionDescribe, &desc, nullptr, nullptr);
        Props in; in.S(kOfxImageEffectPropContext, kOfxImageEffectContextGeneral); call(kOfxImageEffectActionDescribeInContext, &desc, &in, nullptr);
        for (auto& kv : desc.p) { Param* a = kv.second.get(); a->v.resize(4); auto it = a->props.m.find(kOfxParamPropDefault); if (it != a->props.m.end()) for (size_t i = 0; i < it->second.size() && i < 4; ++i) { a->v[i] = isInt(a->type) ? it->second[i].i : it->second[i].d; if (!i) a->s = it->second[i].s; } }
        for (auto& kv : desc.clips) { kv.second->props.S(kOfxImageEffectPropPixelDepth, kOfxBitDepthFloat); kv.second->props.D(kOfxImagePropPixelAspectRatio, 1); kv.second->props.S(kOfxImageEffectPropPreMultiplication, kOfxImagePreMultiplied); }
        desc.props.S(kOfxPropType, kOfxTypeImageEffectInstance); desc.props.S(kOfxImageEffectPropContext, kOfxImageEffectContextGeneral);
    }
    void set(const std::string& n, double a, double b = 0, double c = 0) { auto it = desc.p.find(n); if (it == desc.p.end()) { printf("no param %s\n", n.c_str()); exit(2); } it->second->v = { a, b, c, 0 }; }
    void setText(const std::string& n, const std::string& t) { desc.p.at(n)->s = t; }
    void image(const std::string& clip, Img* i) { if (!desc.clips.count(clip)) { printf("no clip %s\n", clip.c_str()); exit(2); } Clip& c = *desc.clips[clip]; c.img = i; c.props.I(kOfxImageClipPropConnected, i != nullptr); if (i) c.props.S(kOfxImageEffectPropComponents, i->c == 4 ? kOfxImageComponentRGBA : kOfxImageComponentAlpha); }
    void sequence(const std::string& clip, Img* any, double first, double last, const std::function<Img*(double)>& at, const std::string& key = "") { image(clip, any); Clip& c = *desc.clips[clip]; c.at = at; c.props.D(kOfxImageEffectPropFrameRange, first, 0); c.props.D(kOfxImageEffectPropFrameRange, last, 1); c.props.S("SolvfxClipPropContentKey", key); }
    void create() { if (made) call(kOfxActionDestroyInstance, &desc, nullptr, nullptr); call(kOfxActionCreateInstance, &desc, nullptr, nullptr); made = true; }
    void project(double w, double h) { for (const char* n : { kOfxImageEffectPropProjectSize, kOfxImageEffectPropProjectExtent }) { desc.props.D(n, w, 0); desc.props.D(n, h, 1); } desc.props.D(kOfxImageEffectPropProjectPixelAspectRatio, 1); }
    int render(double t, int x1, int y1, int x2, int y2, bool gl = false, double scale = 1)
    {
        Props in, out; in.D(kOfxPropTime, t); in.S(kOfxImageEffectPropFieldToRender, kOfxImageFieldNone); const int r[4] = { x1, y1, x2, y2 }; for (int i = 0; i < 4; ++i) in.I(kOfxImageEffectPropRenderWindow, r[i], i);
        in.D(kOfxImageEffectPropRenderScale, scale, 0); in.D(kOfxImageEffectPropRenderScale, scale, 1); in.I(kOfxImageEffectPropOpenGLEnabled, gl); in.I(kOfxImageEffectPropSequentialRenderStatus, 0); in.I(kOfxImageEffectPropInteractiveRenderStatus, 0);
        for (size_t i = 0; i < planes.size(); ++i) in.S(kOfxImageEffectPropRenderPlanes, planes[i], (int)i);
        return pl->mainEntry(kOfxImageEffectActionRender, &desc, H(in), H(out));
    }
    // as if the user had changed a value ("OfxTypeParameter") or an input ("OfxTypeClip")
    void curve(const std::string& name, int dim, const std::function<double(double)>& f) { desc.p.at(name)->moves[dim] = f; }
    // frames of a clip that it says it needs
    std::vector<double> needs(double t, const std::string& clip)
    {
        Props in, out; in.D(kOfxPropTime, t); call(kOfxImageEffectActionGetFramesNeeded, &desc, &in, &out);
        std::vector<double> r; for (auto& v : out.m["OfxImageClipPropFrameRange_" + clip]) r.push_back(v.d); return r;
    }
    void changed(const std::string& name, const char* type = kOfxTypeParameter, double time = 1)
    {
        Props in; in.S(kOfxPropType, type); in.S(kOfxPropName, name); in.S(kOfxPropChangeReason, kOfxChangeUserEdited); in.D(kOfxPropTime, time); in.D(kOfxImageEffectPropRenderScale, 1, 0); in.D(kOfxImageEffectPropRenderScale, 1, 1);
        call(kOfxActionInstanceChanged, &desc, &in, nullptr);
    }
    int glAttach(bool on) { Props a, b; return pl->mainEntry(on ? kOfxActionOpenGLContextAttached : kOfxActionOpenGLContextDetached, &desc, H(a), H(b)); }
    // a layer of the output, asked for by the next renders. comps: its channels, like "XYZ"
    std::string layer(const std::string& name, const std::string& comps, Img* i) { std::string p = "NatronOfxImageComponentsPlaneName_" + name + "_PlaneLabel_" + name; for (char c : comps) p += std::string("_Channel_") + c; desc.clips.at("Output")->layers[p] = i; planes.push_back(p); return p; }
    std::vector<std::string> planes;
    Effect desc;
private:
    void call(const char* a, void* h, Props* in, Props* out) { const int s = pl->mainEntry(a, h, (OfxPropertySetHandle)in, (OfxPropertySetHandle)out); if (s != kOfxStatOK && s != kOfxStatReplyDefault) printf("%s: status %d\n", a, s); }
    OfxPlugin* pl = nullptr; bool made = false;
};
} // namespace mini
