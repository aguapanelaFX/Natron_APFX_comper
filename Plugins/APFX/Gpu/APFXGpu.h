/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Work on the graphics card for the heavy APFX nodes. OpenCL of the graphics driver, loaded when it is first needed: nothing
// to install, and without it (or when anything goes wrong) the nodes use the processor.
//
//   Task t(bytes, stop);                 waits for its turn; false when there is no card or not enough memory
//   Buffer a = t.upload(data, bytes), b = t.make(bytes);
//   t.run(source, "kernel", w, h, work, a, b, 3.f, 7);
//   if ( t.read(b, out, bytes) ) ...     false: something failed, do it on the processor

#ifndef APFX_GPU_H
#define APFX_GPU_H

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace APFXGpu {

// the card that is used, empty when there is none. Looks for it the first time
const std::string& deviceName();

struct Memory;
typedef std::shared_ptr<Memory> Buffer;

struct F2 { float x, y; };
struct F4 { float x, y, z, w; };

class Task
{
public:
    // bytes: about all it needs at the same time. stop: asked now and then, true = give up
    explicit Task(size_t bytes, const std::function<bool()>& stop = std::function<bool()>());
    ~Task();

    bool ok() const { return _ok; }
    bool stopped() const { return _stopped; }

    Buffer make(size_t bytes);
    Buffer upload(const void* data, size_t bytes);
    // rows of an image with a stride in bytes
    Buffer uploadRows(const void* data, size_t rowBytes, size_t stride, int rows);
    bool read(const Buffer& b, void* out, size_t bytes);

    // source: text of the program (a constant: it is compiled once). w x h work items; perItem: about how many reads each
    // one makes: long jobs are cut in parts so that the screen stays alive
    template <class ... A>
    bool run(const char* source, const char* kernel, int w, int h, double perItem, const A& ... args)
    {
        if ( !begin(source, kernel) ) {
            return false;
        }
        set(0, args ...);

        return launch(w, h, perItem);
    }

private:
    Task(const Task&);
    Task& operator=(const Task&);

    bool begin(const char* source, const char* kernel);
    bool launch(int w, int h, double perItem);
    void arg(int i, size_t size, const void* value);
    void arg(int i, const Buffer& b);
    void one(int i, int v) { arg(i, sizeof(v), &v); }
    void one(int i, float v) { arg(i, sizeof(v), &v); }
    void one(int i, const F2& v) { arg(i, sizeof(v), &v); }
    void one(int i, const F4& v) { arg(i, sizeof(v), &v); }
    void one(int i, const Buffer& b) { arg(i, b); }
    void set(int) {}
    template <class T, class ... A>
    void set(int i, const T& v, const A& ... rest) { one(i, v); set(i + 1, rest ...); }
    void fail(const char* what, int code);

    bool _ok, _stopped, _locked;
    std::function<bool()> _stop;
    double _since;              // reads started since the last look at the clock
    void* _kernel;
};
} // namespace APFXGpu

#endif // APFX_GPU_H
