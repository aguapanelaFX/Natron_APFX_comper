/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Runs the AllTracker model (Harley et al., ICCV 2025, MIT) with ONNX Runtime (Microsoft, MIT) on a folder
// of frames. A program of its own: when it ends all memory of the graphics card is free again, and if it
// fails SOLVFX goes on.
//
//   apfx_alltracker_run <folder>
//
// The folder has job.txt (one "name value" on every line) and rgb.raw (8 bit, first row at the top).
// Written: flow.atf, progress (one byte for every step), device.txt, and at the end done.txt or error.txt.
// A file with the name cancel stops it.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifdef __MINGW32__
// words of the Microsoft compiler that the header uses
#include <specstrings.h>
#ifndef _stdcall
#define _stdcall __stdcall
#endif
#ifndef _Frees_ptr_opt_
#define _Frees_ptr_opt_
#endif
#endif
#include "../third_party/onnxruntime/onnxruntime_c_api.h"

namespace {

#ifdef _WIN32
std::wstring
wide(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) { MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n); }

    return w;
}

FILE* openFile(const std::string& p, const char* m) { return _wfopen( wide(p).c_str(), wide(m).c_str() ); }
int seekTo(FILE* f, long long at) { return _fseeki64(f, at, SEEK_SET); }
#else
std::string wide(const std::string& s) { return s; }
FILE* openFile(const std::string& p, const char* m) { return fopen(p.c_str(), m); }
int seekTo(FILE* f, long long at) { return fseeko(f, (off_t)at, SEEK_SET); }
#endif

struct File
{
    FILE* f;
    File(const std::string& p, const char* m) : f( openFile(p, m) ) {}
    ~File() { if (f) { fclose(f); } }
};

void
writeText(const std::string& path, const std::string& text)
{
    File f(path, "wb");
    if (f.f) { fwrite(text.data(), 1, text.size(), f.f); }
}

struct Stopped {};

const OrtApi* A = NULL;

void
check(OrtStatus* s)
{
    if (s) {
        const std::string m = A->GetErrorMessage(s);
        A->ReleaseStatus(s);
        throw std::runtime_error(m);
    }
}

typedef std::vector<float> Data;

class Model
{
public:
    Model(OrtEnv* env, const std::string& path, OrtSessionOptions* o) : _s(NULL), _mem(NULL)
    {
        check( A->CreateSession(env, wide(path).c_str(), o, &_s) );
        check( A->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &_mem) );
    }

    ~Model() { if (_mem) { A->ReleaseMemoryInfo(_mem); } if (_s) { A->ReleaseSession(_s); } }

    void run(const std::vector<const char*>& in, const std::vector<Data*>& data, const std::vector<std::vector<int64_t> >& shapes,
             const std::vector<const char*>& out, const std::vector<Data*>& result)
    {
        std::vector<OrtValue*> v(in.size(), NULL), r(out.size(), NULL);
        OrtStatus* s = NULL;
        for (size_t i = 0; i < in.size() && !s; ++i) {
            s = A->CreateTensorWithDataAsOrtValue(_mem, data[i]->data(), data[i]->size() * 4, shapes[i].data(), shapes[i].size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &v[i]);
        }
        if (!s) { s = A->Run( _s, NULL, in.data(), v.data(), in.size(), out.data(), out.size(), r.data() ); }
        for (size_t i = 0; i < out.size() && !s; ++i) {
            OrtTensorTypeAndShapeInfo* t = NULL;
            size_t n = 0;
            void* p = NULL;
            s = A->GetTensorTypeAndShape(r[i], &t);
            if (!s) { s = A->GetTensorShapeElementCount(t, &n); }
            if (t) { A->ReleaseTensorTypeAndShapeInfo(t); }
            if (!s) { s = A->GetTensorMutableData(r[i], &p); }
            if (!s) { result[i]->assign( (const float*)p, (const float*)p + n ); }
        }
        for (size_t i = 0; i < v.size(); ++i) { if (v[i]) { A->ReleaseValue(v[i]); } }
        for (size_t i = 0; i < r.size(); ++i) { if (r[i]) { A->ReleaseValue(r[i]); } }
        check(s);
    }

private:
    OrtSession* _s;
    OrtMemoryInfo* _mem;
};

typedef OrtStatus* (ORT_API_CALL * AppendDML)(OrtSessionOptions*, int);
typedef const OrtApiBase* (ORT_API_CALL * GetBase)(void);

struct Library
{
    GetBase base;
    AppendDML dml;
};

Library
loadRuntime(const std::string& pack)
{
    Library l = { NULL, NULL };
#ifdef _WIN32
    // the one of the pack, with the DirectML next to it: Windows has older ones of both
    LoadLibraryExW(wide(pack + "\\DirectML.dll").c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    HMODULE h = LoadLibraryExW(wide(pack + "\\onnxruntime.dll").c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (h) {
        l.base = (GetBase)(void*)GetProcAddress(h, "OrtGetApiBase");
        l.dml = (AppendDML)(void*)GetProcAddress(h, "OrtSessionOptionsAppendExecutionProvider_DML");
    }
#else
    void* h = dlopen( (pack + "/libonnxruntime.so").c_str(), RTLD_NOW | RTLD_LOCAL );
    if (h) { l.base = (GetBase)dlsym(h, "OrtGetApiBase"); }
#endif
    if (!l.base) {
        throw std::runtime_error("The AI pack is not complete: onnxruntime could not be loaded.");
    }

    return l;
}

const int kWindow = 16, kStride = 8;

class Tracker
{
public:
    explicit Tracker(const std::string& folder) : _dir(folder), _env(NULL)
    {
        File f(folder + "/job.txt", "rb");
        if (!f.f) { throw std::runtime_error("job.txt is missing."); }
        char line[4096];
        while ( fgets(line, sizeof(line), f.f) ) {
            std::string s(line);
            while ( !s.empty() && ( (s[s.size() - 1] == '\n') || (s[s.size() - 1] == '\r') ) ) { s.erase(s.size() - 1); }
            const size_t c = s.find(' ');
            if (c != std::string::npos) { _job[s.substr(0, c)] = s.substr(c + 1); }
        }
        w = number("width"); h = number("height"); n = number("frames"); ref = number("reference");
        if ( (w < 16) || (h < 16) || (w > 4096) || (h > 4096) || (n < 1) || (ref < 0) || (ref >= n) ) { throw std::runtime_error("job.txt is not right."); }
        const int pw = (64 - w % 64) % 64, ph = (64 - h % 64) % 64;
        left = pw / 2; top = ph / 2; W = w + pw; H = h + ph; w8 = W / 8; h8 = H / 8;
    }

    ~Tracker() { _enc.clear(); _win.clear(); if (_env) { A->ReleaseEnv(_env); } }

    void run()
    {
        const Library l = loadRuntime(_job["pack"]);
        for (int v = ORT_API_VERSION; v >= 17 && !A; --v) { A = l.base()->GetApi(v); }
        if (!A) { throw std::runtime_error("The onnxruntime of the AI pack is too old."); }
        check( A->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "apfx", &_env) );
        _out = openFile(_dir + "/flow.atf", "wb+");
        _in = openFile(_dir + "/rgb.raw", "rb");
        _bar = openFile(_dir + "/progress", "wb");
        if (!_out || !_in || !_bar) { throw std::runtime_error("The work folder can not be used."); }
        const int32_t head[8] = { 0x31465441, w / 2, h / 2, n, ref, w, h, number("first") };
        fwrite(head, sizeof(head), 1, _out);
        const std::string want = _job["device"];
        std::string why;
        bool done = false;
        if ( (want != "cpu") && l.dml ) {
            try {
                open(l.dml, number("card"));
                writeText(_dir + "/device.txt", "gpu");
                all();
                done = true;
            } catch (const std::exception& e) {
                why = e.what();
                _enc.clear(); _win.clear();
                if (want == "gpu") { throw; }
            }
        } else if (want == "gpu") {
            throw std::runtime_error("This AI pack only works on the processor.");
        }
        if (!done) {
            writeText(_dir + "/device.txt", why.empty() ? "cpu" : "cpu The graphics card could not be used: " + why);
            open(NULL, 0);
            all();
        }
        const bool ok = fflush(_out) == 0 && !ferror(_out);
        fclose(_out); fclose(_in); fclose(_bar);
        if (!ok) { throw std::runtime_error("The disk is full."); }
    }

private:
    std::string _dir;
    std::map<std::string, std::string> _job;
    int w, h, n, ref, left, top, W, H, w8, h8;
    OrtEnv* _env;
    // one of each at most
    struct Slot { Model* m; Slot() : m(NULL) {} ~Slot() { clear(); } void clear() { delete m; m = NULL; } } _enc, _win;
    FILE *_out = NULL, *_in = NULL, *_bar = NULL;

    int number(const char* k) { return std::atoi( _job[k].c_str() ); }

    void open(AppendDML dml, int card)
    {
        OrtSessionOptions* o = NULL;
        check( A->CreateSessionOptions(&o) );
        struct Free { OrtSessionOptions* o; ~Free() { A->ReleaseSessionOptions(o); } } f = { o };
        check( A->SetSessionGraphOptimizationLevel(o, ORT_ENABLE_ALL) );
        check( A->SetSessionExecutionMode(o, ORT_SEQUENTIAL) );
        if (dml) {
            check( A->DisableMemPattern(o) );
            check( dml( o, std::max(0, card) ) );
        } else {
            check( A->SetIntraOpNumThreads( o, number("threads") ) );
        }
        _enc.m = new Model(_env, _job["pack"] + "/alltracker_encoder.onnx", o);
        _win.m = new Model(_env, _job["pack"] + "/alltracker_window.onnx", o);
    }

    void step()
    {
        fputc('.', _bar);
        fflush(_bar);
        File c(_dir + "/cancel", "rb");
        if (c.f) { throw Stopped(); }
    }

    // maps of frames, 4 at a time
    void encode(const std::vector<int>& frames, Data* maps)
    {
        const size_t P = (size_t)W * H, M = (size_t)w8 * h8 * 256;
        maps->resize(frames.size() * M);
        std::vector<uint8_t> px( (size_t)w * h * 3 );
        Data rgb(4 * 3 * P), out;
        for (size_t s = 0; s < frames.size(); s += 4) {
            const int c = (int)std::min( (size_t)4, frames.size() - s );
            for (int k = 0; k < 4; ++k) {
                // always 4: another size would be prepared again on the card
                if (k < c) {
                    if ( (seekTo( _in, (long long)px.size() * frames[s + k] ) != 0) || (fread(px.data(), 1, px.size(), _in) != px.size()) ) { throw std::runtime_error("The frames can not be read."); }
                }
                for (int y = 0; y < H; ++y) {
                    const uint8_t* q = &px[(size_t)std::max( 0, std::min(h - 1, y - top) ) * w * 3];
                    for (int x = 0; x < W; ++x) { const uint8_t* e = q + std::max( 0, std::min(w - 1, x - left) ) * 3; for (int i = 0; i < 3; ++i) { rgb[(k * 3 + i) * P + (size_t)y * W + x] = e[i]; } }
                }
            }
            _enc.m->run( { "rgb" }, { &rgb }, { { 4, 3, H, W } }, { "maps" }, { &out } );
            std::copy( out.begin(), out.begin() + c * M, maps->begin() + s * M );
            step();
        }
    }

    void all()
    {
        // the bar: steps of both directions
        long steps = 0;
        for (int d = 0; d < 2; ++d) { const int T = d ? ref + 1 : n - ref; if (T > 1) { const int k = windows(T); steps += 1 + 4 + (k - 1) * 2 + k * 6; } }
        rewind(_bar);
        writeText( _dir + "/steps.txt", std::to_string(steps) );
        Data zero( (size_t)w * h * 2, 0.f ), one( (size_t)w * h, 1.f );
        save(ref, zero.data(), one.data(), (size_t)w * h, w, 0, 0);
        for (int d = 0; d < 2; ++d) { way(d == 1); }
    }

    static int windows(int T)
    {
        int k = 1;
        for (int s = 0; s + kWindow < T; s += kStride) { ++k; }

        return k;
    }

    void way(bool back)
    {
        const int T = back ? ref + 1 : n - ref;
        if (T < 2) {
            return;
        }
        const auto frame = [&](int t) { const int k = std::min(t, T - 1); return back ? ref - k : ref + k; };
        const size_t M = (size_t)w8 * h8 * 256, S = (size_t)w8 * h8 * 2;
        Data anchor, maps, more, f8(kWindow * S, 0.f), c8(kWindow * S, 0.f), flow, conf, f8o, c8o;
        encode(std::vector<int>(1, ref), &anchor);
        int filled = 0;
        for (int k = 0; k < windows(T); ++k) {
            const int s = k * kStride;
            std::vector<int> fr;
            for (int i = k == 0 ? 0 : kWindow - kStride; i < kWindow; ++i) { fr.push_back( frame(s + i) ); }
            encode(fr, k == 0 ? &maps : &more);
            if (k > 0) {
                std::copy( maps.begin() + kStride * M, maps.end(), maps.begin() );
                std::copy( more.begin(), more.end(), maps.begin() + (kWindow - kStride) * M );
                // what is known goes on, the new ones start from the last
                for (int q = 0; q < 2; ++q) {
                    const Data& o = q ? c8o : f8o;
                    Data& i = q ? c8 : f8;
                    std::copy( o.begin() + kStride * S, o.end(), i.begin() );
                    for (int e = kWindow - kStride; e < kWindow; ++e) { std::copy( o.end() - S, o.end(), i.begin() + e * S ); }
                }
            }
            _win.m->run( { "anchor", "maps", "flow8", "conf8" }, { &anchor, &maps, &f8, &c8 }, { { 1, 256, h8, w8 }, { kWindow, 256, h8, w8 }, { kWindow, 2, h8, w8 }, { kWindow, 2, h8, w8 } },
                         { "flow", "conf", "flow8o", "conf8o" }, { &flow, &conf, &f8o, &c8o } );
            const size_t P = (size_t)W * H;
            for (int i = 0; i < kWindow; ++i) {
                const int t = s + i;
                if ( (t < filled) || (t >= T) || (t == 0) ) {
                    continue;
                }
                save(frame(t), &flow[i * 2 * P], &conf[i * P], P, W, left, top);
            }
            filled = s + kWindow;
            for (int i = 0; i < 6; ++i) { step(); }
        }
    }

    // half size, first row at the bottom, movement up is positive: 16 bit in 1/32 pixel, trust 8 bit
    void save(int f, const float* flow, const float* conf, size_t P, int stride, int x0, int y0)
    {
        const int a = w / 2, b = h / 2;
        std::vector<int16_t> v( (size_t)a * b * 2 );
        std::vector<uint8_t> c( (size_t)a * b );
        for (int y = 0; y < b; ++y) {
            for (int x = 0; x < a; ++x) {
                const size_t at = (size_t)( y0 + h - 2 - y * 2 - (h % 2) ) * stride + x0 + x * 2, o = (size_t)y * a + x;
                float s[3];
                for (int i = 0; i < 3; ++i) { const float* p = i < 2 ? flow + i * P : conf; s[i] = 0.25f * (p[at] + p[at + 1] + p[at + stride] + p[at + stride + 1]); }
                v[o * 2] = (int16_t)std::max( -32767.f, std::min( 32767.f, std::floor(s[0] * 32.f + 0.5f) ) );
                v[o * 2 + 1] = (int16_t)std::max( -32767.f, std::min( 32767.f, std::floor(-s[1] * 32.f + 0.5f) ) );
                c[o] = (uint8_t)std::max( 0.f, std::min(255.f, s[2] * 255.f + 0.5f) );
            }
        }
        const long long size = (long long)a * b * 5;
        if ( (seekTo(_out, 32 + size * f) != 0) || (fwrite(v.data(), 2, v.size(), _out) != v.size()) || (fwrite(c.data(), 1, c.size(), _out) != c.size()) ) { throw std::runtime_error("The disk is full."); }
    }
};

int
work(const std::string& dir)
{
    try {
        {
            Tracker t(dir);
            t.run();
        }
        writeText(dir + "/done.txt", "ok");

        return 0;
    } catch (const Stopped&) {
        writeText(dir + "/error.txt", "stopped");
    } catch (const std::bad_alloc&) {
        writeText(dir + "/error.txt", "Not enough memory.");
    } catch (const std::exception& e) {
        writeText(dir + "/error.txt", e.what());
    }

    return 1;
}
} // anon

#ifdef _WIN32
int
main()
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    int n = 0;
    LPWSTR* v = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!v || n < 2) {
        return 2;
    }
    const int c = WideCharToMultiByte(CP_UTF8, 0, v[1], -1, NULL, 0, NULL, NULL);
    std::string s(c > 0 ? c - 1 : 0, '\0');
    if (c > 1) { WideCharToMultiByte(CP_UTF8, 0, v[1], -1, &s[0], c, NULL, NULL); }

    return work(s);
}
#else
int
main(int c, char** v)
{
    return c < 2 ? 2 : work(v[1]);
}
#endif
