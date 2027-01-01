/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "APFXGpu.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#define APFX_CL __stdcall
#else
#include <dlfcn.h>
#define APFX_CL
#endif

namespace APFXGpu {
namespace {

// ---------------------------------------------------------------- the part of the OpenCL 1.2 interface that is used
typedef int32_t cl_int;
typedef uint32_t cl_uint;
typedef uint64_t cl_ulong;
typedef cl_ulong cl_flags;
typedef intptr_t cl_props;
typedef void* cl_handle;
typedef void (APFX_CL * NotifyContext)(const char*, const void*, size_t, void*);
typedef void (APFX_CL * NotifyProgram)(cl_handle, void*);

const cl_uint CL_PLATFORM_NAME_ = 0x0902;
const cl_flags CL_TYPE_CPU = 2, CL_TYPE_GPU = 4, CL_TYPE_ALL = 0xFFFFFFFFu;
const cl_uint CL_DEV_TYPE = 0x1000, CL_DEV_UNITS = 0x1002, CL_DEV_CLOCK = 0x100C, CL_DEV_MAX_ALLOC = 0x1010, CL_DEV_MEMORY = 0x101F,
              CL_DEV_AVAILABLE = 0x1027, CL_DEV_COMPILER = 0x1028, CL_DEV_NAME = 0x102B, CL_DEV_VERSION = 0x102F, CL_DEV_UNIFIED = 0x1035,
              CL_DEV_LITTLE = 0x1026, CL_DEV_BOARD_NAME_AMD = 0x4038;
const cl_props CL_CONTEXT_PLATFORM_ = 0x1084;
const cl_uint CL_BUILD_LOG = 0x1183;
const cl_flags CL_MEM_RW = 1;

struct Api
{
#define APFX_CL_FN(R, N, A) R (APFX_CL * N) A
    APFX_CL_FN(cl_int, GetPlatformIDs, (cl_uint, cl_handle*, cl_uint*));
    APFX_CL_FN(cl_int, GetPlatformInfo, (cl_handle, cl_uint, size_t, void*, size_t*));
    APFX_CL_FN(cl_int, GetDeviceIDs, (cl_handle, cl_flags, cl_uint, cl_handle*, cl_uint*));
    APFX_CL_FN(cl_int, GetDeviceInfo, (cl_handle, cl_uint, size_t, void*, size_t*));
    APFX_CL_FN(cl_handle, CreateContext, (const cl_props*, cl_uint, const cl_handle*, NotifyContext, void*, cl_int*));
    APFX_CL_FN(cl_handle, CreateCommandQueue, (cl_handle, cl_handle, cl_flags, cl_int*));
    APFX_CL_FN(cl_handle, CreateBuffer, (cl_handle, cl_flags, size_t, void*, cl_int*));
    APFX_CL_FN(cl_int, ReleaseMemObject, (cl_handle));
    APFX_CL_FN(cl_handle, CreateProgramWithSource, (cl_handle, cl_uint, const char**, const size_t*, cl_int*));
    APFX_CL_FN(cl_int, BuildProgram, (cl_handle, cl_uint, const cl_handle*, const char*, NotifyProgram, void*));
    APFX_CL_FN(cl_int, GetProgramBuildInfo, (cl_handle, cl_handle, cl_uint, size_t, void*, size_t*));
    APFX_CL_FN(cl_handle, CreateKernel, (cl_handle, const char*, cl_int*));
    APFX_CL_FN(cl_int, SetKernelArg, (cl_handle, cl_uint, size_t, const void*));
    APFX_CL_FN(cl_int, EnqueueNDRangeKernel, (cl_handle, cl_handle, cl_uint, const size_t*, const size_t*, const size_t*, cl_uint, const cl_handle*, cl_handle*));
    APFX_CL_FN(cl_int, EnqueueReadBuffer, (cl_handle, cl_handle, cl_uint, size_t, size_t, void*, cl_uint, const cl_handle*, cl_handle*));
    APFX_CL_FN(cl_int, EnqueueWriteBuffer, (cl_handle, cl_handle, cl_uint, size_t, size_t, const void*, cl_uint, const cl_handle*, cl_handle*));
    APFX_CL_FN(cl_int, EnqueueWriteBufferRect, (cl_handle, cl_handle, cl_uint, const size_t*, const size_t*, const size_t*, size_t, size_t, size_t, size_t,
                                                const void*, cl_uint, const cl_handle*, cl_handle*));
    APFX_CL_FN(cl_int, Flush, (cl_handle));
    APFX_CL_FN(cl_int, Finish, (cl_handle));
#undef APFX_CL_FN
};

const char* kSelfTest = "__kernel void check(__global const float* a, __global float* b, float k) { int i = get_global_id(0); b[i] = a[i] * k + sqrt((float)i); }";

struct Card
{
    Api cl;
    std::string name;
    cl_handle device = NULL, context = NULL, queue = NULL;
    size_t memory = 0, largest = 0;
    bool good = false;
    int failures = 0;
    std::timed_mutex turn;                                  // one node at a time
    std::map<const char*, cl_handle> programs;              // NULL: does not compile here
    std::map<std::pair<const char*, std::string>, cl_handle> kernels;
    std::multimap<size_t, cl_handle> spare;                 // buffers to use again
    size_t spareBytes = 0, used = 0;

    Card();
    bool load();
    bool check();
    template <class T>
    T info(cl_handle d, cl_uint what, T def) const
    {
        T v = def;

        return cl.GetDeviceInfo(d, what, sizeof(v), &v, NULL) == 0 ? v : def;
    }
    std::string text(cl_handle d, cl_uint what) const
    {
        char b[512] = { 0 };

        return cl.GetDeviceInfo(d, what, sizeof(b) - 1, b, NULL) == 0 ? std::string(b) : std::string();
    }
    void dropSpare(size_t keep)
    {
        while ( (spareBytes > keep) && !spare.empty() ) {
            std::multimap<size_t, cl_handle>::iterator it = spare.begin();
            spareBytes -= it->first;
            cl.ReleaseMemObject(it->second);
            spare.erase(it);
        }
    }
};

bool
Card::load()
{
#ifdef _WIN32
    // only the one of the system, not a file next to a project
    wchar_t dir[MAX_PATH + 16];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if ( (n == 0) || (n >= MAX_PATH) ) {
        return false;
    }
    wcscpy(dir + n, L"\\OpenCL.dll");
    HMODULE lib = LoadLibraryW(dir);
    const auto get = [lib](const char* f) { return reinterpret_cast<void*>( GetProcAddress(lib, f) ); };
#else
    void* lib = dlopen("libOpenCL.so.1", RTLD_NOW | RTLD_LOCAL);
    const auto get = [lib](const char* f) { return dlsym(lib, f); };
#endif
    if (!lib) {
        return false;
    }
    bool all = true;
#define APFX_CL_GET(N) { void* f = get("cl" #N); all = all && f; std::memcpy( &cl.N, &f, sizeof(f) ); }
    APFX_CL_GET(GetPlatformIDs) APFX_CL_GET(GetPlatformInfo) APFX_CL_GET(GetDeviceIDs) APFX_CL_GET(GetDeviceInfo) APFX_CL_GET(CreateContext)
    APFX_CL_GET(CreateCommandQueue) APFX_CL_GET(CreateBuffer) APFX_CL_GET(ReleaseMemObject) APFX_CL_GET(CreateProgramWithSource)
    APFX_CL_GET(BuildProgram) APFX_CL_GET(GetProgramBuildInfo) APFX_CL_GET(CreateKernel) APFX_CL_GET(SetKernelArg) APFX_CL_GET(EnqueueNDRangeKernel)
    APFX_CL_GET(EnqueueReadBuffer) APFX_CL_GET(EnqueueWriteBuffer) APFX_CL_GET(EnqueueWriteBufferRect) APFX_CL_GET(Flush) APFX_CL_GET(Finish)
#undef APFX_CL_GET

    return all;
}

Card::Card()
{
    std::memset( &cl, 0, sizeof(cl) );
    // SOLVFX_GPU: off, cpu (the processor through a driver, for tests), or a part of the name of the card to use
    const char* env = std::getenv("SOLVFX_GPU");
    const std::string want = env ? env : "";
    if ( (want == "off") || (want == "0") || !load() ) {
        return;
    }
    cl_uint np = 0;
    if ( (cl.GetPlatformIDs(0, NULL, &np) != 0) || (np == 0) ) {
        return;
    }
    std::vector<cl_handle> platforms(np);
    cl.GetPlatformIDs(np, platforms.data(), NULL);
    double best = -1.;
    cl_handle platform = NULL;
    for (size_t p = 0; p < platforms.size(); ++p) {
        char pn[256] = { 0 };
        cl.GetPlatformInfo(platforms[p], CL_PLATFORM_NAME_, sizeof(pn) - 1, pn, NULL);
        cl_uint nd = 0;
        if ( (cl.GetDeviceIDs(platforms[p], CL_TYPE_ALL, 0, NULL, &nd) != 0) || (nd == 0) ) {
            continue;
        }
        std::vector<cl_handle> devices(nd);
        cl.GetDeviceIDs(platforms[p], CL_TYPE_ALL, nd, devices.data(), NULL);
        for (size_t i = 0; i < devices.size(); ++i) {
            const cl_handle d = devices[i];
            const cl_flags type = info<cl_flags>(d, CL_DEV_TYPE, 0);
            const bool cpu = (type & CL_TYPE_CPU) != 0;
            // one inside of the processor shares its memory and is not faster than the processor: only when asked for
            const std::string id = text(d, CL_DEV_NAME);
            if ( !cpu && info<cl_uint>(d, CL_DEV_UNIFIED, 0) && ( want.empty() || (id.find(want) == std::string::npos) ) ) {
                continue;
            }
            if ( ( cpu ? want != "cpu" : !(type & CL_TYPE_GPU) ) || !info<cl_uint>(d, CL_DEV_AVAILABLE, 0) || !info<cl_uint>(d, CL_DEV_COMPILER, 0) ||
                 !info<cl_uint>(d, CL_DEV_LITTLE, 0) ) {
                continue;
            }
            int major = 1, minor = 0;
            const std::string version = text(d, CL_DEV_VERSION);
            if ( (std::sscanf(version.c_str(), "OpenCL %d.%d", &major, &minor) != 2) || (major * 10 + minor < 12) ) {
                continue;
            }
            std::string n = text(d, CL_DEV_BOARD_NAME_AMD);
            if ( n.empty() ) {
                n = id;
            }
            // the driver of the maker before a translation layer
            double score = (double)info<cl_uint>(d, CL_DEV_UNITS, 1) * info<cl_uint>(d, CL_DEV_CLOCK, 1);
            if ( std::strstr(pn, "OpenCLOn12") ) {
                score *= 1e-6;
            }
            if ( !want.empty() && ( (n.find(want) != std::string::npos) || (id.find(want) != std::string::npos) ) ) {
                score += 1e12;
            }
            if (score > best) {
                best = score;
                device = d;
                platform = platforms[p];
                name = n;
            }
        }
    }
    if (!device) {
        return;
    }
    memory = (size_t)info<cl_ulong>(device, CL_DEV_MEMORY, 0);
    largest = (size_t)info<cl_ulong>(device, CL_DEV_MAX_ALLOC, 0);
    cl_int e = 0;
    const cl_props props[3] = { CL_CONTEXT_PLATFORM_, (cl_props)platform, 0 };
    context = cl.CreateContext(props, 1, &device, NULL, NULL, &e);
    if (!context || e) {
        return;
    }
    queue = cl.CreateCommandQueue(context, device, 0, &e);
    good = queue && !e && check();
}

// does it count right?
bool
Card::check()
{
    const size_t n = 1000;
    std::vector<float> a(n), b(n, 0.f);
    for (size_t i = 0; i < n; ++i) { a[i] = (float)i * 0.5f; }
    cl_int e = 0;
    const cl_handle x = cl.CreateBuffer(context, CL_MEM_RW, n * 4, NULL, &e), y = cl.CreateBuffer(context, CL_MEM_RW, n * 4, NULL, &e);
    const cl_handle p = cl.CreateProgramWithSource(context, 1, &kSelfTest, NULL, &e);
    if ( !x || !y || !p || (cl.BuildProgram(p, 1, &device, "", NULL, NULL) != 0) ) {
        return false;
    }
    const cl_handle k = cl.CreateKernel(p, "check", &e);
    const float three = 3.f;
    bool right = k && (cl.SetKernelArg(k, 0, sizeof(x), &x) == 0) && (cl.SetKernelArg(k, 1, sizeof(y), &y) == 0) && (cl.SetKernelArg(k, 2, 4, &three) == 0) &&
                 (cl.EnqueueWriteBuffer(queue, x, 1, 0, n * 4, a.data(), 0, NULL, NULL) == 0) && (cl.EnqueueNDRangeKernel(queue, k, 1, NULL, &n, NULL, 0, NULL, NULL) == 0) &&
                 (cl.EnqueueReadBuffer(queue, y, 1, 0, n * 4, b.data(), 0, NULL, NULL) == 0);
    for (size_t i = 0; right && (i < n); ++i) {
        const float w = a[i] * 3.f + std::sqrt( (float)i );
        right = std::fabs(b[i] - w) <= 1e-4f * (1.f + w);
    }
    cl.ReleaseMemObject(x);
    cl.ReleaseMemObject(y);

    return right;
}

Card&
card()
{
    // never destroyed: the driver may be gone before the plug-in is
    static Card* c = new Card;

    return *c;
}
} // namespace

struct Memory
{
    Card* c;
    cl_handle h;
    size_t bytes;

    ~Memory()
    {
        // only inside of a task
        c->used -= bytes;
        c->spare.insert( std::make_pair(bytes, h) );
        c->spareBytes += bytes;
    }
};

const std::string&
deviceName()
{
    static const std::string none;
    const Card& c = card();

    return c.good ? c.name : none;
}

Task::Task(size_t bytes, const std::function<bool()>& stop)
    : _ok(false), _stopped(false), _locked(false), _stop(stop), _since(0.), _kernel(NULL)
{
    Card& c = card();
    if ( !c.good || (bytes > c.memory / 10 * 7) ) {
        return;
    }
    while ( !c.turn.try_lock_for( std::chrono::milliseconds(20) ) ) {
        if ( _stop && _stop() ) {
            _stopped = true;

            return;
        }
    }
    _locked = true;
    _ok = c.good;
    if (_ok && (bytes + c.spareBytes > c.memory / 10 * 7) ) {
        c.dropSpare(0);
    }
}

Task::~Task()
{
    if (!_locked) {
        return;
    }
    Card& c = card();
    if (!_ok) {
        c.cl.Finish(c.queue);
    }
    c.dropSpare(c.memory / 4);
    c.turn.unlock();
}

void
Task::fail(const char* what, int code)
{
    if (!_ok) {
        return;
    }
    _ok = false;
    Card& c = card();
    std::fprintf(stderr, "APFX: %s failed on %s (%d), this picture is made by the processor\n", what, c.name.c_str(), code);
    if (++c.failures >= 3) {
        std::fprintf( stderr, "APFX: %s is not used any more until the next start\n", c.name.c_str() );
        c.good = false;
    }
}

Buffer
Task::make(size_t bytes)
{
    Buffer b;
    if (!_ok) {
        return b;
    }
    Card& c = card();
    bytes = std::max<size_t>(16, bytes);
    cl_handle h = NULL;
    const std::multimap<size_t, cl_handle>::iterator it = c.spare.find(bytes);
    if ( it != c.spare.end() ) {
        h = it->second;
        c.spare.erase(it);
        c.spareBytes -= bytes;
    } else {
        if (bytes > c.largest) {
            _ok = false;    // too large for this card: nothing is broken

            return b;
        }
        cl_int e = 0;
        h = c.cl.CreateBuffer(c.context, CL_MEM_RW, bytes, NULL, &e);
        if (!h || e) {
            c.dropSpare(0);
            h = c.cl.CreateBuffer(c.context, CL_MEM_RW, bytes, NULL, &e);
        }
        if (!h || e) {
            _ok = false;

            return b;
        }
    }
    b = std::make_shared<Memory>();
    b->c = &c;
    b->h = h;
    b->bytes = bytes;
    c.used += bytes;

    return b;
}

Buffer
Task::upload(const void* data, size_t bytes)
{
    Buffer b = make(bytes);
    if (b && bytes) {
        Card& c = card();
        const cl_int e = c.cl.EnqueueWriteBuffer(c.queue, b->h, 1, 0, bytes, data, 0, NULL, NULL);
        if (e) {
            fail("upload", e);
        }
    }

    return b;
}

Buffer
Task::uploadRows(const void* data, size_t rowBytes, size_t stride, int rows)
{
    if (stride == rowBytes) {
        return upload(data, rowBytes * rows);
    }
    Buffer b = make(rowBytes * rows);
    if (b) {
        Card& c = card();
        const size_t zero[3] = { 0, 0, 0 }, region[3] = { rowBytes, (size_t)rows, 1 };
        const cl_int e = c.cl.EnqueueWriteBufferRect(c.queue, b->h, 1, zero, zero, region, rowBytes, 0, stride, 0, data, 0, NULL, NULL);
        if (e) {
            fail("upload", e);
        }
    }

    return b;
}

bool
Task::read(const Buffer& b, void* out, size_t bytes)
{
    if (!_ok || !b) {
        return false;
    }
    if ( _stop && _stop() ) {
        _stopped = true;
        _ok = false;

        return false;
    }
    Card& c = card();
    const cl_int e = c.cl.EnqueueReadBuffer(c.queue, b->h, 1, 0, bytes, out, 0, NULL, NULL);
    if (e) {
        fail("render", e);

        return false;
    }
    c.failures = 0;

    return true;
}

bool
Task::begin(const char* source, const char* kernel)
{
    if (!_ok) {
        return false;
    }
    Card& c = card();
    cl_int e = 0;
    std::map<const char*, cl_handle>::iterator p = c.programs.find(source);
    if ( p == c.programs.end() ) {
        cl_handle h = c.cl.CreateProgramWithSource(c.context, 1, &source, NULL, &e);
        if (h) {
            e = c.cl.BuildProgram(h, 1, &c.device, "-cl-mad-enable -cl-single-precision-constant", NULL, NULL);
            if (e) {
                std::vector<char> log(20000, 0);
                c.cl.GetProgramBuildInfo(h, c.device, CL_BUILD_LOG, log.size() - 1, log.data(), NULL);
                std::fprintf( stderr, "APFX: %s can not compile '%s' (%d), the node uses the processor\n%s\n", c.name.c_str(), kernel, e, log.data() );
                h = NULL;
            }
        }
        p = c.programs.insert( std::make_pair(source, h) ).first;
    }
    if (!p->second) {
        _ok = false;

        return false;
    }
    cl_handle& k = c.kernels[std::make_pair( source, std::string(kernel) )];
    if (!k) {
        k = c.cl.CreateKernel(p->second, kernel, &e);
        if (!k) {
            fail(kernel, e);

            return false;
        }
    }
    _kernel = k;

    return true;
}

void
Task::arg(int i, size_t size, const void* value)
{
    if (_ok) {
        const cl_int e = card().cl.SetKernelArg(_kernel, (cl_uint)i, size, value);
        if (e) {
            fail("argument", e);
        }
    }
}

void
Task::arg(int i, const Buffer& b)
{
    const cl_handle h = b ? b->h : NULL;
    arg(i, sizeof(h), &h);
}

bool
Task::launch(int w, int h, double perItem)
{
    if (!_ok) {
        return false;
    }
    if ( (w <= 0) || (h <= 0) ) {
        return true;
    }
    Card& c = card();
    // groups of 64. A size that does not fit into them goes in parts: left alone, some drivers then run every pixel by itself
    const size_t lx = w >= 16 ? 16 : 1, ly = 64 / lx, group[2] = { lx, ly };
    const double perRow = (double)w * std::max(1., perItem), part = 268435456.;
    int rows = (int)std::max( 1., std::min( (double)h, std::floor(part / perRow) ) );
    rows = (int)std::max( ly, rows / ly * ly );
    for (int y = 0; y < h; y += rows) {
        const size_t size[2] = { (size_t)w, (size_t)std::min(rows, h - y) };
        const size_t mw = size[0] / lx * lx, mh = size[1] / ly * ly;
        cl_int e = 0;
        for (int q = 0; (q < 3) && !e; ++q) {
            // the main part, what is left on the right of it, and above
            const size_t from[2] = { q == 1 ? mw : 0, (size_t)y + (q == 2 ? mh : 0) };
            const size_t some[2] = { q == 1 ? size[0] - mw : (q == 0 ? mw : size[0]), q == 2 ? size[1] - mh : mh };
            if ( (some[0] == 0) || (some[1] == 0) ) {
                continue;
            }
            const cl_int tooLarge = -54, notHere = -55;     // the size of the group
            e = q == 0 ? c.cl.EnqueueNDRangeKernel(c.queue, _kernel, 2, from, some, group, 0, NULL, NULL) : tooLarge;
            if ( (e == tooLarge) || (e == notHere) ) {
                e = c.cl.EnqueueNDRangeKernel(c.queue, _kernel, 2, from, some, NULL, 0, NULL, NULL);
            }
        }
        if (e) {
            fail("render", e);

            return false;
        }
        _since += perRow * size[1];
        if (_since > part / 2) {
            c.cl.Flush(c.queue);
        }
        if (_since > part * 4) {
            _since = 0.;
            const cl_int f = c.cl.Finish(c.queue);
            if (f) {
                fail("render", f);

                return false;
            }
            if ( _stop && _stop() ) {
                _stopped = true;
                _ok = false;

                return false;
            }
        }
    }

    return true;
}
} // namespace APFXGpu
