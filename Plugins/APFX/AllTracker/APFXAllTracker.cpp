/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// APFX_AllTracker: follows a whole surface, not points: cloth, skin, a wall. Draw the area on one good frame,
// press track. An AI model (AllTracker, see the credits in the description) looks at the clip once, in a program of
// its own; then maths over all frames together makes it steady. The result is a file: no AI while comping.

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "APFXOfxCommon.h"

#include "APFXSteady.h"
#include "APFXTrackHelper.h"

using namespace OFX;
using APFXTrack::Mesh;
using APFXTrack::MeshPtr;
using APFXTrack::Vec;

namespace {

#define kPluginIdentifier "com.aguapanelafx.APFX.AllTracker"

const int kFixes = 4;
enum Output { eOutPlate = 0, eOutGrid, eOutTrust };

std::string
numbered(const char* n, int i)
{
    return n + std::to_string(i + 1);
}

// scene light -> what a screen shows, 0 .. 1.25: the model and the comparisons see the picture like we do
inline float
screen(float v)
{
    if ( !(v > 0.f) ) {
        return 0.f;
    }
    if (v > 1.f) {
        return std::min( 1.25f, 1.f + 0.1f * std::log(v) );
    }

    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
}

struct Stop
{
    std::string why;    // empty: by the user
};

// removes the work files at the end, whatever happens
struct WorkFolder
{
    std::string path;
    ~WorkFolder()
    {
        if ( path.empty() ) { return; }
        const char* all[] = { "job.txt", "rgb.raw", "grey.raw", "flow.atf", "progress", "steps.txt", "device.txt", "done.txt", "error.txt", "cancel" };
        for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) { APFXTrack::removeFile(path + "/" + all[i]); }
#ifdef _WIN32
        _wrmdir( APFXTrack::wide(path).c_str() );
#else
        rmdir( path.c_str() );
#endif
    }
};

struct Closer
{
    FILE* f;
    explicit Closer(FILE* p) : f(p) {}
    ~Closer() { close(); }
    bool close() { const bool ok = !f || fclose(f) == 0; f = NULL; return ok; }
};

int
seekTo(FILE* f, long long at)
{
#ifdef _WIN32
    return _fseeki64(f, at, SEEK_SET);
#else
    return fseeko(f, (off_t)at, SEEK_SET);
#endif
}

class APFXAllTrackerPlugin
    : public ImageEffect
{
public:
    APFXAllTrackerPlugin(OfxImageEffectHandle h)
        : ImageEffect(h)
        , _busy(false)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _area = fetchClip("Area");
        _ignore = fetchClip("Ignore");
        _ref = fetchIntParam("referenceFrame");
        _whole = fetchBooleanParam("wholeClip");
        _first = fetchIntParam("firstFrame");
        _last = fetchIntParam("lastFrame");
        _surface = fetchChoiceParam("surface");
        _steady = fetchDoubleParam("steady");
        _size = fetchChoiceParam("refineSize");
        _box1 = fetchDouble2DParam("box1");
        _box2 = fetchDouble2DParam("box2");
        _refine = fetchPushButtonParam("refine");
        _status = fetchStringParam("status");
        _count = fetchIntParam("fixes");
        for (int i = 0; i < kFixes; ++i) {
            _point[i] = fetchDouble2DParam( numbered("fixPoint", i) );
            _place[i] = fetchDouble2DParam( numbered("fixPlace", i) );
            _here[i] = fetchPushButtonParam( numbered("fixHere", i) );
            _clear[i] = fetchPushButtonParam( numbered("fixClear", i) );
        }
        _aiSize = fetchChoiceParam("aiSize");
        _device = fetchChoiceParam("device");
        _card = fetchIntParam("card");
        _pack = fetchStringParam("aiPack");
        _folder = fetchStringParam("folder");
        _file = fetchStringParam("trackFile");
        _aiFile = fetchStringParam("aiFile");
        _output = fetchChoiceParam("output");
        refresh();
    }

private:
    Clip *_dst, *_src, *_area, *_ignore;
    IntParam *_ref, *_first, *_last, *_count, *_card;
    BooleanParam* _whole;
    ChoiceParam *_surface, *_size, *_aiSize, *_device, *_output;
    DoubleParam* _steady;
    Double2DParam *_box1, *_box2, *_point[kFixes], *_place[kFixes];
    PushButtonParam *_refine, *_here[kFixes], *_clear[kFixes];
    StringParam *_status, *_pack, *_folder, *_file, *_aiFile;
    bool _busy;
    double _done, _part;     // of the bar

    void refresh()
    {
        const bool whole = _whole->getValue();
        _first->setEnabled(!whole); _last->setEnabled(!whole);
        const bool box = !_area->isConnected();
        _box1->setIsSecret(!box); _box2->setIsSecret(!box);
        const int n = _count->getValue();
        for (int i = 0; i < kFixes; ++i) {
            _point[i]->setIsSecret(i >= n); _place[i]->setIsSecret(i >= n); _here[i]->setIsSecret(i >= n); _clear[i]->setIsSecret(i >= n);
        }
        _card->setEnabled(_device->getValue() != 2);
        std::string a;
        _aiFile->getValue(a);
        _refine->setEnabled( !a.empty() );
    }

    MeshPtr mesh() const
    {
        std::string f;
        _file->getValue(f);

        return APFXTrack::loadMesh(f);
    }

    void changedClip(const InstanceChangedArgs& args, const std::string& name) OVERRIDE FINAL
    {
        (void)name;
        if (args.reason != eChangeTime) { refresh(); }
    }

    void changedParam(const InstanceChangedArgs& args, const std::string& name) OVERRIDE FINAL
    {
        const int now = (int)std::floor(args.time + 0.5);
        if (name == "setReference") {
            _ref->setValue(now);
        } else if ( (name == "track") || (name == "refine") ) {
            go(name == "track");
        }
        for (int i = 0; i < kFixes; ++i) {
            if ( name == numbered("fixHere", i) ) {
                // a key where the point is tracked now: then it only has to be dragged a little
                Vec p = value(_point[i], now);
                const MeshPtr m = mesh();
                if (m) {
                    std::vector<double> mv;
                    m->moveAt(now, &mv);
                    const Vec d = m->moveOf(mv, p.x, p.y);
                    p.x += d.x; p.y += d.y;
                }
                _place[i]->setValueAtTime( now, p.x * par(), p.y );
            } else if ( name == numbered("fixClear", i) ) {
                _place[i]->deleteAllKeys();
            }
        }
        if ( (args.reason == eChangeUserEdit) || (args.reason == eChangePluginEdit) ) { refresh(); }
    }

    double par() const { const double p = _src->getPixelAspectRatio(); return p > 0. ? p : 1.; }

    Vec value(Double2DParam* p, double t) const
    {
        Vec v;
        p->getValueAtTime(t, v.x, v.y);
        v.x /= par();

        return v;
    }

    // ---------------------------------------------------------------- the work
    void bar(double v)
    {
        if ( !progressUpdate( std::min(1., _done + _part * v) ) ) { throw Stop(); }
    }

    void go(bool ai)
    {
        // the bar lets the program go on: the button could be pressed twice
        if (_busy) {
            return;
        }
        struct Busy { bool& b; explicit Busy(bool& v) : b(v) { b = true; } ~Busy() { b = false; } } busy(_busy);
        progressStart(ai ? "AllTracker: tracking" : "AllTracker: refining", "");
        std::string error;
        try {
            work(ai);
        } catch (const Stop& s) {
            error = s.why.empty() ? "Stopped." : s.why;
            if ( !s.why.empty() ) { sendMessage(Message::eMessageError, "", s.why); }
        } catch (const std::bad_alloc&) {
            error = "Not enough memory: choose a smaller area, fewer frames or refine at half size.";
            sendMessage(Message::eMessageError, "", error);
        }
        progressEnd();
        if ( !error.empty() ) { _status->setValue(error); }
    }

    static void fail(const std::string& why) { Stop s; s.why = why; throw s; }

    std::string findPack()
    {
        std::string p;
        _pack->getValue(p);
        if ( APFXTrack::isPack(p) ) { return p; }
        p = APFXTrack::variable("APFX_ALLTRACKER_PACK");
        if ( APFXTrack::isPack(p) ) { return p; }
        p = getPluginFilePath() + "/Contents/Resources/alltracker";
        if ( APFXTrack::isPack(p) ) { return p; }
        p = APFXTrack::packHome();

        return APFXTrack::isPack(p) ? p : std::string();
    }

    std::string findProgram()
    {
        const std::string e = APFXTrack::variable("APFX_ALLTRACKER_RUN");
        if ( !e.empty() ) {
            return e;
        }
#ifdef _WIN32
        return getPluginFilePath() + "/Contents/Win64/apfx_alltracker_run.exe";
#else
        return getPluginFilePath() + "/Contents/Linux-x86-64/apfx_alltracker_run";
#endif
    }

    // a matte at a time, in pixels of the plate
    bool matte(Clip* c, double t, const OfxRectI& b, std::vector<float>* o)
    {
        const int w = b.x2 - b.x1, h = b.y2 - b.y1;
        o->assign( (size_t)w * h, 0.f );
        std::unique_ptr<Image> m( c->fetchImage(t) );
        if ( !m || (m->getPixelDepth() != eBitDepthFloat) ) {
            return false;
        }
        const OfxRectI r = m->getBounds();
        const int n = m->getPixelComponents() == ePixelComponentRGBA ? 4 : m->getPixelComponents() == ePixelComponentAlpha ? 1 : 3;
        for (int y = std::max(b.y1, r.y1); y < std::min(b.y2, r.y2); ++y) {
            const float* p = (const float*)m->getPixelAddress(std::max(b.x1, r.x1), y);
            for (int x = std::max(b.x1, r.x1); p && x < std::min(b.x2, r.x2); ++x, p += n) { (*o)[(size_t)(y - b.y1) * w + x - b.x1] = p[n == 4 ? 3 : 0]; }
        }

        return true;
    }

    static void shrink(const std::vector<float>& a, int w, int h, int k, std::vector<float>* o)
    {
        if (k == 1) {
            *o = a;

            return;
        }
        const int W = w / k, H = h / k;
        o->assign( (size_t)W * H, 0.f );
        for (int y = 0; y < H; ++y) { for (int x = 0; x < W; ++x) { float s = 0.f; for (int j = 0; j < k; ++j) { for (int i = 0; i < k; ++i) { s += a[(size_t)(y * k + j) * w + x * k + i]; } } (*o)[(size_t)y * W + x] = s / (k * k); } }
    }

    void work(bool ai)
    {
        const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
        if ( !_src->isConnected() ) { fail("Connect the plate first."); }
        const int ref = _ref->getValue();
        int first = _first->getValue(), last = _last->getValue();
        if ( _whole->getValue() ) {
            const OfxRangeD r = _src->getFrameRange();
            first = (int)std::floor(r.min + 0.5); last = (int)std::floor(r.max + 0.5);
        }
        if ( (ref < first) || (ref > last) ) { fail("The reference frame is not in the range of frames."); }
        const int n = last - first + 1;
        if (n < 2) { fail("At least 2 frames are needed."); }
        if (n > 20000) { fail("Too many frames: turn off \"whole clip\" and give a range."); }
        const std::string pack = ai ? findPack() : std::string(), program = findProgram();
        if ( ai && pack.empty() ) {
            fail("The AI pack is not installed.\nUnzip it into:\n" + APFXTrack::packHome() + "\nor choose its folder under \"AI\".");
        }
        if ( ai && !APFXTrack::exists(program) ) { fail("The helper program is missing: " + program); }
        // where the results go
        std::string folder, note;
        _folder->getValue(folder);
        const bool absolute = !folder.empty() && ( (folder[0] == '/') || (folder[0] == '\\') || ( (folder.size() > 1) && (folder[1] == ':') ) );
        if (!absolute) {
            folder = APFXTrack::tempFolder() + "/alltracker";
            note = " Kept in the temporary folder: save the project or choose a folder to keep it.";
        }
        if ( !APFXTrack::makeFolder(folder) ) { fail("The folder can not be written: " + folder); }
        const std::string name = APFXTrack::stamp();
        WorkFolder wf;
        const std::string temp = APFXTrack::tempFolder() + "/work_" + name + "_" + std::to_string( (unsigned long)( (size_t)this >> 4 & 0xffff ) );
        if ( !APFXTrack::makeFolder(temp) ) { fail("The temporary folder can not be written: " + temp); }
        wf.path = temp;

        // the size of the plate, from the reference frame
        OfxRectI b;
        {
            std::unique_ptr<Image> im( _src->fetchImage(ref) );
            if (!im) { fail("The reference frame could not be read."); }
            b = im->getBounds();
        }
        const int w = b.x2 - b.x1, h = b.y2 - b.y1;
        if ( (w < 64) || (h < 64) ) { fail("The plate is too small."); }
        const int sizes = _size->getValue(), k = sizes == 1 ? 1 : sizes == 2 ? 2 : std::max(w, h) > 2600 ? 2 : 1;
        const int gw = w / k, gh = h / k;
        // the area
        std::vector<float> area;
        if ( _area->isConnected() ) {
            if ( !matte(_area, ref, b, &area) ) { fail("The area could not be read on the reference frame."); }
        } else {
            const Vec p = value(_box1, ref), q = value(_box2, ref);
            area.assign( (size_t)w * h, 0.f );
            for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) { const double X = b.x1 + x + 0.5, Y = b.y1 + y + 0.5; if ( (X > std::min(p.x, q.x)) && (X < std::max(p.x, q.x)) && (Y > std::min(p.y, q.y)) && (Y < std::max(p.y, q.y)) ) { area[(size_t)y * w + x] = 1.f; } } }
        }
        // the frames
        const int longest = _aiSize->getValue() == 1 ? 768 : 512;
        const double f = std::min( 1., (double)longest / std::max(w, h) );
        const int aw = std::max( 16, (int)(w * f / 2. + 0.5) * 2 ), ah = std::max( 16, (int)(h * f / 2. + 0.5) * 2 );
        _done = 0.; _part = ai ? 0.12 : 0.3;
        {
            Closer g( APFXTrack::openFile(temp + "/grey.raw", "wb") ), c( ai ? APFXTrack::openFile(temp + "/rgb.raw", "wb") : NULL );
            if (!g.f || (ai && !c.f)) { fail("The temporary folder can not be written: " + temp); }
            for (int i = 0; i < n; ++i) {
                std::unique_ptr<Image> im( _src->fetchImage(first + i) );
                if (!im) { fail( "Frame " + std::to_string(first + i) + " could not be read." ); }
                if ( !writeFrame(*im, b, k, gw, gh, g.f, aw, ah, c.f) ) { fail("The disk is full: " + temp); }
                bar( (i + 1.) / n );
            }
            if ( !g.close() || !c.close() ) { fail("The disk is full: " + temp); }
        }
        const std::string base = folder + "/alltracker_" + name;
        std::string aiFile, device;
        if (ai) {
            _done = 0.12; _part = 0.5;
            device = runModel(temp, pack, program, aw, ah, n, ref - first, first);
            aiFile = base + ".ai";
            if ( !APFXTrack::moveFile(temp + "/flow.atf", aiFile) ) { fail("The result could not be saved: " + aiFile); }
        } else {
            _aiFile->getValue(aiFile);
        }
        // refining
        _done = ai ? 0.62 : 0.3; _part = 1. - _done;
        Closer flow( APFXTrack::openFile(aiFile, "rb") ), grey( APFXTrack::openFile(temp + "/grey.raw", "rb") );
        int32_t head[8];
        if ( !flow.f || (fread(head, sizeof(head), 1, flow.f) != 1) || (head[0] != 0x31465441) || (head[1] < 4) || (head[2] < 4) ) { fail("The AI file can not be read: press track."); }
        if ( (head[4] != ref - head[7]) || (first < head[7]) || (last >= head[7] + head[3]) ) { fail("The reference frame or the range of frames changed: press track."); }
        if (!grey.f) { fail("The temporary folder can not be read."); }
        const int fw = head[1], fh = head[2], skip = first - head[7];
        const float fx = (float)fw * 2.f / head[5], fy = (float)fh * 2.f / head[6];
        (void)fx; (void)fy;

        APFXTrack::SteadyJob j;
        std::mutex lock;
        j.w = gw; j.h = gh; j.frames = n; j.ref = ref - first; j.fw = fw; j.fh = fh;
        j.flat = _surface->getValue() == 1;
        j.steady = _steady->getValue();
        shrink(area, w, h, k, &j.area);
        j.pf = APFXOfx::hostParallelFor();
        const size_t P = (size_t)gw * gh;
        j.grey = [&](int i, float* o) {
            std::vector<uint16_t> v(P);
            {
                std::lock_guard<std::mutex> l(lock);
                if ( (seekTo(grey.f, (long long)P * 2 * i) != 0) || (fread(v.data(), 2, P, grey.f) != P) ) { return false; }
            }
            for (size_t q = 0; q < P; ++q) { o[q] = v[q] * (1.25f * 255.f / 65535.f); }

            return true;
        };
        bool flowOk = true;
        j.start = [&](int i, float* m, float* t) {
            const size_t F = (size_t)fw * fh;
            std::vector<int16_t> v(F * 2);
            std::vector<uint8_t> c(F);
            if ( (seekTo( flow.f, 32 + (long long)F * 5 * (i + skip) ) != 0) || (fread(v.data(), 2, F * 2, flow.f) != F * 2) || (fread(c.data(), 1, F, flow.f) != F) ) {
                flowOk = false; std::fill(m, m + F * 2, 0.f); std::fill(t, t + F, 0.f);

                return;
            }
            // half of the size of the model: half of the movement
            for (size_t q = 0; q < F; ++q) { m[q * 2] = v[q * 2] / 64.f; m[q * 2 + 1] = v[q * 2 + 1] / 64.f; t[q] = c[q] / 255.f; }
        };
        std::vector<std::vector<uint8_t> > hide;
        if ( _ignore->isConnected() ) {
            // kept small: a quarter in both directions
            hide.resize(n);
            const int hw = (gw + 3) / 4, hh = (gh + 3) / 4;
            for (int i = 0; i < n; ++i) {
                std::vector<float> a, s;
                matte(_ignore, first + i, b, &a);
                shrink(a, w, h, k, &s);
                hide[i].assign( (size_t)hw * hh, 0 );
                for (int y = 0; y < gh; ++y) { for (int x = 0; x < gw; ++x) { uint8_t& e = hide[i][(size_t)(y / 4) * hw + x / 4]; e = std::max( e, (uint8_t)std::max( 0.f, std::min(255.f, s[(size_t)y * gw + x] * 255.f) ) ); } }
                bar(0.);
            }
            j.ignore = [&hide, gw, gh, hw](int i, float* o) { for (int y = 0; y < gh; ++y) { for (int x = 0; x < gw; ++x) { o[(size_t)y * gw + x] = hide[i][(size_t)(y / 4) * hw + x / 4] / 255.f; } } return true; };
        }
        for (int i = 0; i < _count->getValue(); ++i) {
            APFXTrack::Fix x;
            const Vec p = value(_point[i], ref);
            x.x = (p.x - b.x1) / k - 0.5; x.y = (p.y - b.y1) / k - 0.5;
            const unsigned c = _place[i]->getNumKeys();
            for (unsigned q = 0; q < c; ++q) {
                const double t = _place[i]->getKeyTime(q);
                const int fr = (int)std::floor(t + 0.5);
                if ( (fr < first) || (fr > last) || (fr == ref) ) { continue; }
                const Vec v = value(_place[i], t), s = { (v.x - b.x1) / k - 0.5, (v.y - b.y1) / k - 0.5 };
                x.frame.push_back(fr - first); x.place.push_back(s);
            }
            if ( !x.frame.empty() ) { j.fixes.push_back(x); }
        }
        bool stopped = false;
        j.progress = [&](double v, const char*) { if ( !progressUpdate( std::min(1., _done + _part * v) ) ) { stopped = true; } return !stopped; };
        Mesh m;
        APFXTrack::Steady s(j);
        const bool ok = s.run(&m);
        if (stopped) { throw Stop(); }
        if (!flowOk) { fail("The AI file is not complete: press track."); }
        if (!ok) { fail(j.error.empty() ? "The refining failed." : j.error); }
        // to pixels of the plate
        m.width = w; m.height = h; m.left = b.x1; m.bottom = b.y1; m.reference = ref; m.first = first;
        m.x0 = m.x0 * k + b.x1; m.y0 = m.y0 * k + b.y1; m.step *= k;
        for (size_t i = 0; i < m.move.size(); ++i) { m.move[i] *= k; }
        const int ak = std::max( 1, (int)std::ceil(std::max(w, h) / 1024.) );
        std::vector<float> less;
        shrink(area, w, h, ak, &less);
        m.areaW = w / ak; m.areaH = h / ak;
        m.area.resize( less.size() );
        for (size_t i = 0; i < less.size(); ++i) { m.area[i] = (uint8_t)std::max( 0.f, std::min(255.f, less[i] * 255.f + 0.5f) ); }
        const std::string file = base + ".track";
        if ( !m.save(file) ) { fail("The result could not be saved: " + file); }
        double sure = 0., count = 0.;
        for (size_t i = 0; i < m.sure.size(); ++i) { if (m.inside[i % m.nodes()]) { sure += m.sure[i] > 102; ++count; } }
        const int seconds = (int)std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        char text[256];
        std::snprintf(text, sizeof(text), "%d frames in %d min %02d s. %d%% is sure.", n, seconds / 60, seconds % 60, (int)(100. * sure / std::max(1., count) + 0.5));
        beginEditBlock("alltracker");
        if (ai) { _aiFile->setValue(aiFile); }
        _file->setValue(file);
        if (_output->getValue() == eOutPlate) { _output->setValue(eOutGrid); }
        _status->setValue( text + (device.empty() ? std::string() : " " + device) + note );
        endEditBlock();
    }

    bool writeFrame(const Image& im, const OfxRectI& b, int k, int gw, int gh, FILE* g, int aw, int ah, FILE* c)
    {
        const int w = b.x2 - b.x1, h = b.y2 - b.y1;
        const OfxRectI r = im.getBounds();
        if (im.getPixelDepth() != eBitDepthFloat) { fail("The plate has to be float."); }
        const int n = im.getPixelComponents() == ePixelComponentRGBA ? 4 : im.getPixelComponents() == ePixelComponentRGB ? 3 : 1;
        std::vector<float> rgb( (size_t)w * h * 3, 0.f );
        const APFXOps::ParallelFor pf = APFXOfx::hostParallelFor();
        pf([&](int a, int e) {
            for (int y = a; y < e; ++y) {
                const int Y = b.y1 + y, x1 = std::max(b.x1, r.x1), x2 = std::min(b.x2, r.x2);
                if ( (Y < r.y1) || (Y >= r.y2) || (x1 >= x2) ) { continue; }
                const float* p = (const float*)im.getPixelAddress(x1, Y);
                float* o = &rgb[( (size_t)y * w + x1 - b.x1 ) * 3];
                for (int x = x1; p && x < x2; ++x, p += n, o += 3) { for (int i = 0; i < 3; ++i) { o[i] = screen(p[n == 1 ? 0 : i]); } }
            }
        }, h);
        std::vector<uint16_t> v( (size_t)gw * gh );
        pf([&](int a, int e) {
            for (int y = a; y < e; ++y) {
                for (int x = 0; x < gw; ++x) {
                    float s = 0.f;
                    for (int j = 0; j < k; ++j) { const float* p = &rgb[( (size_t)(y * k + j) * w + x * k ) * 3]; for (int i = 0; i < k; ++i, p += 3) { s += 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; } }
                    v[(size_t)y * gw + x] = (uint16_t)std::min(65535.f, s / (k * k) * (65535.f / 1.25f) + 0.5f);
                }
            }
        }, gh);
        if (fwrite(v.data(), 2, v.size(), g) != v.size()) {
            return false;
        }
        if (!c) {
            return true;
        }
        // for the model: every pixel is the mean of what it covers, first row at the top
        std::vector<uint8_t> q( (size_t)aw * ah * 3 );
        pf([&](int a, int e) {
            for (int y = a; y < e; ++y) {
                const double y1 = (double)(ah - 1 - y) * h / ah, y2 = (double)(ah - y) * h / ah;
                for (int x = 0; x < aw; ++x) {
                    const double x1 = (double)x * w / aw, x2 = (double)(x + 1) * w / aw;
                    double s[3] = { 0., 0., 0. }, t = 0.;
                    for (int Y = (int)y1; Y < std::min( h, (int)std::ceil(y2) ); ++Y) {
                        const double wy = std::min(y2, Y + 1.) - std::max(y1, (double)Y);
                        const float* p = &rgb[( (size_t)Y * w + (int)x1 ) * 3];
                        for (int X = (int)x1; X < std::min( w, (int)std::ceil(x2) ); ++X, p += 3) { const double z = wy * ( std::min(x2, X + 1.) - std::max(x1, (double)X) ); for (int i = 0; i < 3; ++i) { s[i] += z * std::min(1.f, p[i]); } t += z; }
                    }
                    for (int i = 0; i < 3; ++i) { q[( (size_t)y * aw + x ) * 3 + i] = (uint8_t)std::min(255., s[i] / t * 255. + 0.5); }
                }
            }
        }, ah);

        return fwrite(q.data(), 1, q.size(), c) == q.size();
    }

    // returns what it ran on
    std::string runModel(const std::string& temp, const std::string& pack, const std::string& program, int aw, int ah, int n, int ref, int first)
    {
        {
            Closer c( APFXTrack::openFile(temp + "/job.txt", "wb") );
            static const char* devices[3] = { "auto", "gpu", "cpu" };
            const std::string t = "width " + std::to_string(aw) + "\nheight " + std::to_string(ah) + "\nframes " + std::to_string(n) + "\nreference " + std::to_string(ref) + "\nfirst " + std::to_string(first) +
                                  "\npack " + pack + "\ndevice " + devices[std::max( 0, std::min( 2, _device->getValue() ) )] + "\ncard " + std::to_string( _card->getValue() ) + "\nthreads 0\n";
            if ( !c.f || (fwrite(t.data(), 1, t.size(), c.f) != t.size()) ) { fail("The temporary folder can not be written: " + temp); }
        }
        APFXTrack::Helper p;
        if ( !p.start(program, temp) ) { fail("The helper program could not be started: " + program); }
        while ( p.running() ) {
            std::this_thread::sleep_for( std::chrono::milliseconds(80) );
            const double all = std::atof( APFXTrack::readText(temp + "/steps.txt").c_str() );
            try {
                bar( all > 0. ? std::min(1., APFXTrack::sizeOf(temp + "/progress") / all) : 0. );
            } catch (const Stop&) {
                // it looks for this between two steps
                Closer c( APFXTrack::openFile(temp + "/cancel", "wb") );
                c.close();
                for (int i = 0; i < 30 && p.running(); ++i) { std::this_thread::sleep_for( std::chrono::milliseconds(100) ); }
                p.stop();
                throw;
            }
        }
        if ( !APFXTrack::exists(temp + "/done.txt") ) {
            const std::string why = APFXTrack::readText(temp + "/error.txt");
            fail( "The AI part failed: " + (why.empty() ? std::string("the helper program stopped. Too little memory on the graphics card? Try the smaller AI size.") : why) );
        }
        const std::string d = APFXTrack::readText(temp + "/device.txt");

        return d.compare(0, 3, "gpu") == 0 ? "AI on the graphics card." : "AI on the processor." + (d.size() > 4 ? " " + d.substr(4) : std::string());
    }

    // ---------------------------------------------------------------- the picture
    bool isIdentity(const IsIdentityArguments& args, Clip*& c, double& t
#ifdef OFX_EXTENSIONS_NUKE
                    , int& /*view*/, std::string& /*plane*/
#endif
                    ) OVERRIDE FINAL
    {
        if ( (_output->getValueAtTime(args.time) != eOutPlate) && mesh() ) {
            return false;
        }
        c = _src; t = args.time;

        return true;
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE FINAL
    {
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        if (_output->getValue() != eOutPlate) { cp.setOutputFrameVarying(true); }
    }

    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE FINAL
    {
        // the mattes are only read by the track button
        const OfxRangeD r = { args.time, args.time };
        frames.setFramesNeeded(*_src, r);
        // not on a frame: the host only makes them when they are asked for
        const OfxRangeD later = { args.time - 0.25, args.time + 0.25 };
        frames.setFramesNeeded(*_area, later);
        frames.setFramesNeeded(*_ignore, later);
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        std::unique_ptr<Image> dst( _dst->fetchImage(args.time) );
        if (!dst) { throwSuiteStatusException(kOfxStatFailed); return; }
        std::unique_ptr<Image> src( _src->isConnected() ? _src->fetchImage(args.time) : NULL );
        const MeshPtr m = mesh();
        const OfxRectI& W = args.renderWindow;
        const APFXOps::ParallelFor pf = APFXOfx::hostParallelFor();
        const bool grid = _output->getValueAtTime(args.time) == eOutGrid;
        APFXTrack::BackMap bm;
        if (m) { APFXTrack::backMap(*m, args.time, W.x1, W.y1, W.x2, W.y2, args.renderScale.x, 0, pf, &bm); }
        // red: not sure, yellow, green: sure
        static const float C[3][3] = { { 0.8f, 0.05f, 0.04f }, { 1.f, 0.65f, 0.1f }, { 0.12f, 0.6f, 0.18f } };
        pf([&](int a, int b) {
            for (int y = W.y1 + a; y < W.y1 + b; ++y) {
                float* o = (float*)dst->getPixelAddress(W.x1, y);
                for (int x = W.x1; o && x < W.x2; ++x, o += 4) {
                    const float* s = src ? (const float*)src->getPixelAddress(x, y) : NULL;
                    for (int i = 0; i < 4; ++i) { o[i] = s ? s[i] : 0.f; }
                    if ( !m || !bm.on(x, y) ) {
                        if (!grid) { o[0] = o[1] = o[2] = 0.f; o[3] = 1.f; }
                        continue;
                    }
                    const size_t at = (size_t)(y - W.y1) * bm.w + x - W.x1;
                    const float u = bm.uv[at * 2], v = bm.uv[at * 2 + 1], q = bm.sure[at];
                    const float in = (float)m->areaAt(u, v);
                    if (!grid) {
                        o[0] = o[1] = o[2] = in * q; o[3] = 1.f;
                        continue;
                    }
                    const double gu = (u - m->x0) / m->step, gv = (v - m->y0) / m->step, per = bm.scale[at] / m->step;
                    const double d = std::min( std::fabs( gu - std::floor(gu + 0.5) ), std::fabs( gv - std::floor(gv + 0.5) ) ) / std::max(1e-6, per);
                    const float line = (float)std::max( 0., std::min(1., 1.4 - d) ) * std::min(1.f, in * 2.f);
                    const float e = std::min(1.f, q / 0.7f) * 2.f;
                    const int i = e < 1.f ? 0 : 1;
                    for (int c = 0; c < 3; ++c) { const float col = C[i][c] + (C[i + 1][c] - C[i][c]) * (e - i); o[c] += (col - o[c]) * (line * 0.9f + 0.1f * in * (1.f - line)); }
                    o[3] = std::max(o[3], line);
                }
            }
        }, W.y2 - W.y1);
    }
};

mDeclarePluginFactory(APFXAllTrackerFactory, {}, {});

void
APFXAllTrackerFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "APFX_AllTracker",
                            "APFX_AllTracker: follows a whole surface: cloth, skin, a wall.\n"
                            "1. Go to a frame where the surface is seen well and press \"set\". 2. Draw the area there with a Roto and connect it to area (or use the box). "
                            "3. Press track. The AI looks at the clip once; then maths over all frames makes the track steady.\n"
                            "The grid shows the result: green is sure, red is not. Put a point right by hand where it slips and press \"refine only\".\n"
                            "Then connect APFX_AllTracker_Warp, _Transform or _CornerPin to it. They only read the saved track: no AI while comping.\n"
                            "For a flat surface choose \"flat\" and draw a bit over its edges: a bare wall has nothing to follow in its middle. Cut out screens and reflections.\n\n"
                            "Credits\n"
                            "Tracking model: AllTracker: Efficient Dense Point Tracking at High Resolution, ICCV 2025, by Adam W. Harley, Yang You, Xinglong Sun, Yang Zheng, "
                            "Nikhil Raghuraman, Yunqi Gu, Sheldon Liang, Wen-Hsuan Chu, Achal Dave, Pavel Tokmakov, Suya You, Rares Ambrus, Katerina Fragkiadaki and Leonidas J. Guibas. "
                            "Code and weights: MIT licence, github.com/aharley/alltracker.\n"
                            "Its authors trained it on Kubric, Dynamic Replica, PointOdyssey, FlyingChairs, FlyingThings3D, Monkaa, Driving, AutoFlow, Spring, VIPER, HD1K, KITTI and TartanAir.\n"
                            "It runs with ONNX Runtime (MIT licence) and DirectML, Microsoft.\n"
                            "The steady refining was written for SOLVFX by AGUAPANELA FX.");
    desc.setPluginGrouping("Transform/AllTracker");
    desc.setTemporalClipAccess(true);
}

void
APFXAllTrackerFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, false)->setTemporalClipAccess(true);
    const char* mattes[2][3] = { { "Area", "area", "What to follow: its alpha on the reference frame." }, { "Ignore", "ignore", "What passes in front (alpha, over time)." } };
    for (int i = 0; i < 2; ++i) {
        ClipDescriptor* c = desc.defineClip(mattes[i][0]);
        c->setLabel(mattes[i][1]);
        c->setHint(mattes[i][2]);
        c->addSupportedComponent(ePixelComponentAlpha);
        c->setTemporalClipAccess(true);
        c->setOptional(true);
        c->setSupportsTiles(false);
        c->setIsMask(true);
    }
    ClipDescriptor* d = desc.defineClip(kOfxImageEffectOutputClipName);
    d->addSupportedComponent(ePixelComponentRGBA);
    d->setSupportsTiles(false);

    PageParamDescriptor* page = desc.definePageParam("AllTracker");
    const auto button = [&](const char* n, const char* label, const char* hint, GroupParamDescriptor* g) {
        PushButtonParamDescriptor* p = desc.definePushButtonParam(n);
        p->setLabel(label); p->setHint(hint);
        if (g) { p->setParent(*g); }
        page->addChild(*p);

        return p;
    };
    const auto integer = [&](const char* n, const char* label, const char* hint, int v, int lo, int hi, GroupParamDescriptor* g) {
        IntParamDescriptor* p = desc.defineIntParam(n);
        p->setLabel(label); p->setHint(hint); p->setDefault(v); p->setRange(lo, hi); p->setDisplayRange( std::max(lo, 0), std::min(hi, 1000) ); p->setAnimates(false); p->setEvaluateOnChange(false);
        if (g) { p->setParent(*g); }
        page->addChild(*p);

        return p;
    };
    const auto choice = [&](const char* n, const char* label, const char* hint, const std::vector<std::string>& o, int v, bool evaluates, GroupParamDescriptor* g) {
        ChoiceParamDescriptor* p = desc.defineChoiceParam(n);
        p->setLabel(label); p->setHint(hint);
        for (size_t i = 0; i < o.size(); ++i) { p->appendOption(o[i]); }
        p->setDefault(v); p->setAnimates(false); p->setEvaluateOnChange(evaluates);
        if (g) { p->setParent(*g); }
        page->addChild(*p);

        return p;
    };
    const auto place = [&](const char* n, const char* label, const char* hint, double x, double y, bool moves, GroupParamDescriptor* g) {
        Double2DParamDescriptor* p = desc.defineDouble2DParam(n);
        p->setLabel(label); p->setHint(hint);
        p->setDoubleType(eDoubleTypeXYAbsolute); p->setDefaultCoordinateSystem(eCoordinatesNormalised); p->setDefault(x, y);
        p->setUseHostNativeOverlayHandle(true); p->setAnimates(moves); p->setEvaluateOnChange(false);
        if (g) { p->setParent(*g); }
        page->addChild(*p);

        return p;
    };
    const auto text = [&](const char* n, const char* label, const char* hint, StringTypeEnum t, const char* v, bool evaluates, GroupParamDescriptor* g) {
        StringParamDescriptor* p = desc.defineStringParam(n);
        p->setLabel(label); p->setHint(hint); p->setStringType(t); p->setDefault(v); p->setAnimates(false); p->setEvaluateOnChange(evaluates);
        if (t == eStringTypeFilePath) { p->setFilePathExists(false); }
        if (g) { p->setParent(*g); }
        page->addChild(*p);

        return p;
    };
    const auto group = [&](const char* n, const char* label, bool open) {
        GroupParamDescriptor* g = desc.defineGroupParam(n);
        g->setLabel(label); g->setOpen(open);
        page->addChild(*g);

        return g;
    };
    integer("referenceFrame", "reference frame", "The frame where the area is drawn. Choose one where the surface is seen well and sharp: textures are made for this frame.", 1, -1000000, 1000000, NULL)->setLayoutHint(eLayoutHintNoNewLine, 1);
    button("setReference", "set", "Uses the current frame.", NULL);
    choice("surface", "surface", "bends: cloth, skin, anything. flat: a wall, a screen, a sign: one plane, steadier.", { "bends", "flat" }, 0, false, NULL);
    place("box1", "box", "Without an area input this box is followed: two corners on the reference frame.", 0.35, 0.35, false, NULL);
    place("box2", "box", "The other corner.", 0.65, 0.65, false, NULL);
    {
        BooleanParamDescriptor* p = APFXOfx::defineBool(desc, page, "wholeClip", "whole clip", "Tracks all frames of the plate.", true);
        p->setAnimates(false); p->setEvaluateOnChange(false); p->setLayoutHint(eLayoutHintNoNewLine, 1);
        integer("firstFrame", "first", "First frame to track.", 1, -1000000, 1000000, NULL)->setLayoutHint(eLayoutHintNoNewLine, 1);
        APFXOfx::divider( integer("lastFrame", "last", "Last frame to track.", 100, -1000000, 1000000, NULL) );
    }
    button("track", "track", "The AI follows the area once, then the refining makes it steady.", NULL)->setLayoutHint(eLayoutHintNoNewLine, 1);
    button("refine", "refine only", "The maths again, without the AI: after a change of the area, steady, surface or the points put right by hand.", NULL);
    text("status", "", "What happened.", eStringTypeLabel, "", false, NULL)->setIsPersistent(true);
    {
        DoubleParamDescriptor* p = APFXOfx::defineDouble(desc, page, "steady", "steady", "Higher: calmer over time. Lower: follows quick small movements better. Used by refine.", 0.5, 0., 1., 0., 1.);
        p->setAnimates(false); p->setEvaluateOnChange(false);
    }
    choice("refineSize", "refine at", "auto: half size for plates larger than 2.6K. full: finest, slower.", { "auto", "full size", "half size" }, 0, false, NULL);
    APFXOfx::divider( choice("output", "show", "plate: as it came in. grid: the track over the plate, green where it is sure, red where not. trust: that as a matte.", { "plate", "grid", "trust" }, 0, true, NULL) );
    GroupParamDescriptor* g = group("fixGroup", "put right by hand", false);
    integer("fixes", "points", "How many points are put right by hand.", 0, 0, kFixes, g)->setDisplayRange(0, kFixes);
    for (int i = 0; i < kFixes; ++i) {
        const double x = 0.42 + 0.05 * i;
        place(numbered("fixPoint", i).c_str(), numbered("point ", i).c_str(), "A thing that is easy to see, on the reference frame.", x, 0.5, false, g);
        place(numbered("fixPlace", i).c_str(), numbered("is here ", i).c_str(), "Where that thing is on a frame that slips: go there, press key, drag it to the right place. Only frames with a key count.", x, 0.45, true, g)->setLayoutHint(eLayoutHintNoNewLine, 1);
        button(numbered("fixHere", i).c_str(), "key", "Sets a key on this frame, where the point is tracked now.", g)->setLayoutHint(eLayoutHintNoNewLine, 1);
        button(numbered("fixClear", i).c_str(), "clear", "Removes the keys of this point.", g);
    }
    g = group("aiGroup", "AI", false);
    choice("aiSize", "size", "512: fast. 768: finer, for small areas; needs more than twice the memory and time.", { "512", "768" }, 0, false, g);
    choice("device", "runs on", "auto: the graphics card, or the processor if that fails (much slower).", { "auto", "graphics card", "processor" }, 0, false, g);
    integer("card", "card", "With more than one graphics card: 0 is the first.", 0, 0, 16, g);
    text("aiPack", "AI pack", "Folder of the AI pack. Empty: the usual place.", eStringTypeDirectoryPath, "", false, g);
    g = group("fileGroup", "files", false);
    text("folder", "folder", "Where the tracks are saved. Every track is a new file; old ones stay.", eStringTypeDirectoryPath, "[Project]/alltracker", false, g);
    text("trackFile", "track", "The track that is used: choose an older one to go back.", eStringTypeFilePath, "", true, g);
    text("aiFile", "AI result", "What the AI saw: used by refine only.", eStringTypeFilePath, "", false, g);
}

ImageEffect*
APFXAllTrackerFactory::createInstance(OfxImageEffectHandle handle, ContextEnum)
{
    return new APFXAllTrackerPlugin(handle);
}

static APFXAllTrackerFactory p(kPluginIdentifier, 1, 0);
mRegisterPluginFactoryInstance(p)
} // anon
