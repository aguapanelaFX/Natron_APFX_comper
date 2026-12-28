/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// The nodes that use a track of APFX_AllTracker. They only read its file.
//  Warp:      a texture painted on the reference frame sticks to the surface, or the surface is held still. STMap out.
//  Transform: one movement for the whole area: matchmove or stabilize.
//  CornerPin: four corners that go with the surface.

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "APFXOfxCommon.h"
#include "APFXTrackMesh.h"

using namespace OFX;
using APFXTrack::BackMap;
using APFXTrack::Mesh;
using APFXTrack::MeshPtr;
using APFXTrack::Vec;

namespace {

const char* const kCredits = "\n\nThe track comes from APFX_AllTracker: credits there.";

// ---------------------------------------------------------------- reading a picture between its pixels
class Reader
{
public:
    Reader(const Image* im, bool sharp) : _im(im), _sharp(sharp)
    {
        if (im) { _b = im->getBounds(); } else { _b.x1 = _b.y1 = _b.x2 = _b.y2 = 0; }
    }

    // place in pixels, the middle of the first is 0.5; black and see-through outside
    void at(double x, double y, float* o) const
    {
        x -= 0.5; y -= 0.5;
        o[0] = o[1] = o[2] = o[3] = 0.f;
        if ( !(x > _b.x1 - 2.) || !(y > _b.y1 - 2.) || !(x < _b.x2 + 1.) || !(y < _b.y2 + 1.) ) {
            return;
        }
        const int i = (int)std::floor(x), j = (int)std::floor(y);
        double a[4], b[4];
        if (_sharp) {
            APFXTrack::catmull(x - i, a); APFXTrack::catmull(y - j, b);
        } else {
            a[0] = a[3] = b[0] = b[3] = 0.; a[2] = x - i; a[1] = 1. - a[2]; b[2] = y - j; b[1] = 1. - b[2];
        }
        for (int q = _sharp ? 0 : 1; q < (_sharp ? 4 : 3); ++q) {
            if (b[q] == 0.) { continue; }
            const int Y = j + q - 1;
            if ( (Y < _b.y1) || (Y >= _b.y2) ) { continue; }
            for (int p = _sharp ? 0 : 1; p < (_sharp ? 4 : 3); ++p) {
                const int X = i + p - 1;
                if ( (X < _b.x1) || (X >= _b.x2) || (a[p] == 0.) ) { continue; }
                const float w = (float)(a[p] * b[q]);
                const float* s = (const float*)_im->getPixelAddress(X, Y);
                if (!s) { continue; }
                for (int c = 0; c < 4; ++c) { o[c] += w * s[c]; }
            }
        }
    }

    // as one pixel that is "size" wide sees it
    void soft(double x, double y, double size, float* o) const
    {
        const int n = std::max( 1, std::min( 8, (int)std::ceil(size - 0.25) ) );
        if (n == 1) { at(x, y, o); return; }
        float s[4] = { 0.f, 0.f, 0.f, 0.f };
        for (int j = 0; j < n; ++j) { for (int i = 0; i < n; ++i) { float c[4]; at(x + ( (i + 0.5) / n - 0.5 ) * size, y + ( (j + 0.5) / n - 0.5 ) * size, c); for (int k = 0; k < 4; ++k) { s[k] += c[k]; } } }
        for (int k = 0; k < 4; ++k) { o[k] = s[k] / (n * n); }
    }

private:
    const Image* _im;
    bool _sharp;
    OfxRectI _b;
};

// ---------------------------------------------------------------- what all of them share
class TrackUser
    : public ImageEffect
{
public:
    TrackUser(OfxImageEffectHandle h)
        : ImageEffect(h)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _track = fetchClip("Track");
        _file = fetchStringParam("trackFile");
        _filter = fetchChoiceParam("filter");
        _blur = fetchBooleanParam("motionBlur");
        _shutter = fetchDoubleParam("shutter");
        _samples = fetchIntParam("samples");
    }

protected:
    Clip *_dst, *_src, *_track;
    StringParam* _file;
    ChoiceParam* _filter;
    BooleanParam* _blur;
    DoubleParam* _shutter;
    IntParam* _samples;

    MeshPtr mesh() const
    {
        std::string f;
        _file->getValue(f);

        return APFXTrack::loadMesh(f);
    }

    double par() const { const double p = _src->getPixelAspectRatio(); return p > 0. ? p : 1.; }

    void refreshBlur()
    {
        const bool b = _blur->getValue();
        _shutter->setEnabled(b); _samples->setEnabled(b);
    }

    std::vector<double> times(double t) const
    {
        std::vector<double> r;
        if ( !_blur->getValueAtTime(t) ) {
            r.push_back(t);

            return r;
        }
        const int n = std::max( 2, std::min( 64, _samples->getValueAtTime(t) ) );
        const double s = _shutter->getValueAtTime(t);
        for (int i = 0; i < n; ++i) { r.push_back( t + s * ( (i + 0.5) / n - 0.5 ) ); }

        return r;
    }

    bool isIdentity(const IsIdentityArguments& args, Clip*& c, double& t
#ifdef OFX_EXTENSIONS_NUKE
                    , int& /*view*/, std::string& /*plane*/
#endif
                    ) OVERRIDE
    {
        if ( mesh() ) {
            return false;
        }
        c = _src; t = args.time;

        return true;
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE
    {
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        cp.setOutputFrameVarying(true);
        cp.setOutputPremultiplication(eImagePreMultiplied);
    }

    // the picture that was tracked
    bool getRegionOfDefinition(const RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE
    {
        (void)args;
        const MeshPtr m = mesh();
        if (!m) {
            return false;
        }
        rod.x1 = m->left * par(); rod.x2 = (m->left + m->width) * par(); rod.y1 = m->bottom; rod.y2 = m->bottom + m->height;

        return true;
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE
    {
        if ( _src->isConnected() ) { rois.setRegionOfInterest( *_src, _src->getRegionOfDefinition(args.time) ); }
    }

    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE
    {
        const OfxRangeD r = { args.time, args.time };
        frames.setFramesNeeded(*_src, r);
        // only its file is read: a range that is not on a frame is not rendered before
        const OfxRangeD later = { args.time - 0.25, args.time + 0.25 };
        frames.setFramesNeeded(*_track, later);
    }

    // one perspective: frame -> picture
    void drawFlat(const RenderArguments& args, Image* dst, const Image* src, const std::vector<std::vector<double> >& back)
    {
        const OfxRectI& W = args.renderWindow;
        const Reader rd(src, _filter->getValueAtTime(args.time) == 0);
        const double rs = args.renderScale.x;
        APFXOfx::hostParallelFor()([&](int a, int b) {
            for (int y = W.y1 + a; y < W.y1 + b && !abort(); ++y) {
                float* o = (float*)dst->getPixelAddress(W.x1, y);
                for (int x = W.x1; o && x < W.x2; ++x, o += 4) {
                    float s[4] = { 0.f, 0.f, 0.f, 0.f };
                    for (size_t k = 0; k < back.size(); ++k) {
                        const double* h = back[k].data();
                        const double X = (x + 0.5) / rs, Y = (y + 0.5) / rs, z = h[6] * X + h[7] * Y + h[8];
                        if ( !(z > 1e-9) ) { continue; }
                        const double u = (h[0] * X + h[1] * Y + h[2]) / z, v = (h[3] * X + h[4] * Y + h[5]) / z;
                        const double p = (h[0] - u * h[6]) / z, q = (h[1] - u * h[7]) / z, r = (h[3] - v * h[6]) / z, t = (h[4] - v * h[7]) / z;
                        float c[4];
                        rd.soft(u * rs, v * rs, std::sqrt( std::fabs(p * t - q * r) ), c);
                        for (int i = 0; i < 4; ++i) { s[i] += c[i]; }
                    }
                    for (int i = 0; i < 4; ++i) { o[i] = s[i] / back.size(); }
                }
            }
        }, W.y2 - W.y1);
    }
};

void
defineCommon(ImageEffectDescriptor& desc, PageParamDescriptor** page, const char* sourceHint)
{
    ClipDescriptor* s = APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, false);
    s->setHint(sourceHint);
    ClipDescriptor* t = APFXOfx::defineRGBAClip(desc, "Track", true);
    t->setLabel("track");
    t->setHint("Connect APFX_AllTracker: its track is used. No picture is read from here.");
    ClipDescriptor* d = desc.defineClip(kOfxImageEffectOutputClipName);
    d->addSupportedComponent(ePixelComponentRGBA);
    d->setSupportsTiles(false);
    *page = desc.definePageParam("Controls");
}

ChoiceParamDescriptor*
defineChoice(ImageEffectDescriptor& desc, PageParamDescriptor* page, const char* n, const char* label, const char* hint, const std::vector<std::string>& o, int v)
{
    ChoiceParamDescriptor* p = desc.defineChoiceParam(n);
    p->setLabel(label); p->setHint(hint);
    for (size_t i = 0; i < o.size(); ++i) { p->appendOption(o[i]); }
    p->setDefault(v);
    p->setAnimates(false);
    page->addChild(*p);

    return p;
}

void
defineEnd(ImageEffectDescriptor& desc, PageParamDescriptor* page)
{
    APFXOfx::divider( defineChoice(desc, page, "filter", "filter", "sharp keeps the detail of the texture, soft is smoother.", { "sharp", "soft" }, 0) );
    APFXOfx::defineBool(desc, page, "motionBlur", "motion blur", "Blurs along the movement of the track. Off: the texture stays as sharp as it was painted.", false);
    APFXOfx::defineDouble(desc, page, "shutter", "shutter", "Part of a frame the shutter is open.", 0.5, 0., 1., 0., 4.);
    {
        IntParamDescriptor* p = desc.defineIntParam("samples");
        p->setLabel("samples"); p->setHint("More: smoother blur, slower."); p->setDefault(8); p->setRange(2, 64); p->setDisplayRange(2, 32);
        page->addChild(*p);
        APFXOfx::divider(p);
    }
    StringParamDescriptor* p = desc.defineStringParam("trackFile");
    p->setLabel("track file"); p->setHint("Follows the connected APFX_AllTracker. Without one a saved track can be chosen here.");
    p->setStringType(eStringTypeFilePath); p->setFilePathExists(false); p->setDefault(""); p->setAnimates(false);
    page->addChild(*p);
}

// ================================================================ warp
#define kWarp "com.aguapanelafx.APFX.AllTrackerWarp"

class WarpPlugin
    : public TrackUser
{
public:
    WarpPlugin(OfxImageEffectHandle h)
        : TrackUser(h)
    {
        _mode = fetchChoiceParam("mode");
        _fit = fetchChoiceParam("fit");
        _inArea = fetchBooleanParam("onlyArea");
        _hide = fetchDoubleParam("hide");
        _output = fetchChoiceParam("output");
        refresh();
    }

private:
    ChoiceParam *_mode, *_fit, *_output;
    BooleanParam* _inArea;
    DoubleParam* _hide;

    void refresh()
    {
        const bool stick = _mode->getValue() == 0;
        _fit->setEnabled(stick); _hide->setEnabled(stick);
        refreshBlur();
    }

    void changedParam(const InstanceChangedArgs& args, const std::string&) OVERRIDE FINAL
    {
        if (args.reason != eChangeTime) { refresh(); }
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        const double t = args.time, rs = args.renderScale.x;
        std::unique_ptr<Image> dst( _dst->fetchImage(t) );
        const MeshPtr m = mesh();
        if (!dst || !m) { throwSuiteStatusException(kOfxStatFailed); return; }
        const bool map = _output->getValueAtTime(t) == 1, stick = _mode->getValueAtTime(t) == 0, inArea = _inArea->getValueAtTime(t);
        std::unique_ptr<Image> src( !map && _src->isConnected() ? _src->fetchImage(t) : NULL );
        const OfxRectI& W = args.renderWindow;
        const int w = W.x2 - W.x1, h = W.y2 - W.y1;
        const APFXOps::ParallelFor pf = APFXOfx::hostParallelFor();
        const Reader rd(src.get(), _filter->getValueAtTime(t) == 0);
        const float hide = (float)_hide->getValueAtTime(t);
        // the texture over the whole plate, or into the box of the area
        double ox = 0., oy = 0., sx = 1., sy = 1.;
        double tw = m->width, th = m->height, tl = m->left, tb = m->bottom;
        if ( _src->isConnected() ) { const OfxRectD r = _src->getRegionOfDefinition(t); if ( (r.x2 > r.x1) && (r.y2 > r.y1) ) { tl = r.x1 / par(); tb = r.y1; tw = (r.x2 - r.x1) / par(); th = r.y2 - r.y1; } }
        if ( stick && (_fit->getValueAtTime(t) > 0) ) {
            int x1 = m->areaW, y1 = m->areaH, x2 = 0, y2 = 0;
            for (int y = 0; y < m->areaH; ++y) { for (int x = 0; x < m->areaW; ++x) { if (m->area[(size_t)y * m->areaW + x] > 127) { x1 = std::min(x1, x); x2 = std::max(x2, x + 1); y1 = std::min(y1, y); y2 = std::max(y2, y + 1); } } }
            if ( (x2 > x1) && (y2 > y1) ) {
                const double kx = (double)m->width / m->areaW, ky = (double)m->height / m->areaH;
                const double bx = m->left + x1 * kx, by = m->bottom + y1 * ky, bw = (x2 - x1) * kx, bh = (y2 - y1) * ky;
                sx = tw / bw; sy = th / bh;
                if (_fit->getValueAtTime(t) == 2) { sx = sy = std::max(sx, sy); }      // keeps its shape
                ox = tl + tw / 2. - (bx + bw / 2.) * sx; oy = tb + th / 2. - (by + bh / 2.) * sy;
            }
        }
        const double grow = std::sqrt(sx * sy);
        std::vector<double> ts = times(t);
        if (map) { ts.assign(1, t); }
        std::vector<float> sum( (size_t)w * h * 4, 0.f );
        for (size_t k = 0; k < ts.size() && !abort(); ++k) {
            BackMap bm;
            std::vector<double> mv;
            if (stick) {
                APFXTrack::backMap(*m, ts[k], W.x1, W.y1, W.x2, W.y2, rs, m->flat ? 4 : 1, pf, &bm);
            } else {
                m->moveAt(ts[k], &mv);
            }
            pf([&](int a, int b) {
                for (int y = a; y < b; ++y) {
                    for (int x = 0; x < w; ++x) {
                        const size_t at = (size_t)y * w + x;
                        float* o = &sum[at * 4];
                        double u, v, size = 1., g = 1.;
                        if (stick) {
                            if (bm.sure[at] < 0.f) { continue; }
                            u = bm.uv[at * 2]; v = bm.uv[at * 2 + 1];
                            size = bm.scale[at] * grow;
                            if (inArea) { g = m->areaAt(u, v); }
                            if (hide > 0.f) { g *= 1.f - hide * ( 1.f - std::min(1.f, bm.sure[at] / 0.5f) ); }
                            u = u * sx + ox; v = v * sy + oy;
                        } else {
                            u = (x + W.x1 + 0.5) / rs; v = (y + W.y1 + 0.5) / rs;
                            if (inArea) { g = m->areaAt(u, v); }
                            const Vec d = m->moveOf(mv, u, v);
                            u += d.x; v += d.y;
                        }
                        if (map) {
                            // 0 .. 1 over the picture that is read
                            o[0] = (float)( (u - tl) / tw ); o[1] = (float)( (v - tb) / th ); o[3] = (float)g;
                            continue;
                        }
                        if ( (g <= 0.) || !src ) { continue; }
                        float c[4];
                        rd.soft(u * rs, v * rs, size, c);
                        for (int i = 0; i < 4; ++i) { o[i] += c[i] * (float)g; }
                    }
                }
            }, h);
        }
        const float n = 1.f / ts.size();
        pf([&](int a, int b) { for (int y = a; y < b; ++y) { float* o = (float*)dst->getPixelAddress(W.x1, W.y1 + y); const float* s = &sum[(size_t)y * w * 4]; for (int i = 0; o && i < w * 4; ++i) { o[i] = s[i] * n; } } }, h);
    }
};

mDeclarePluginFactory(WarpFactory, {}, {});

void
WarpFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "APFX_AllTracker_Warp",
                            (std::string("APFX_AllTracker_Warp: a texture that sticks to a tracked surface and bends with it.\n"
                            "1. Paint or place the texture over the reference frame of APFX_AllTracker (with alpha). 2. Connect it to Source and APFX_AllTracker to track. "
                            "3. Merge the result over the plate.\n"
                            "\"hold still\" does the opposite: the surface stands as on the reference frame, to paint or clean it; \"stick\" then puts the work back.\n"
                            "The STMap can be used by other nodes.") + kCredits).c_str());
    desc.setPluginGrouping("Transform/AllTracker");
}

void
WarpFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    PageParamDescriptor* page;
    defineCommon(desc, &page, "The texture, as it lies on the reference frame. For \"hold still\": the plate.");
    defineChoice(desc, page, "mode", "mode", "stick: the texture goes with the surface. hold still: the surface stands as on the reference frame.", { "stick", "hold still" }, 0);
    defineChoice(desc, page, "fit", "texture", "as placed: it already lies where it belongs on the reference frame. fill area: stretched into the box of the area. fit area: into it, keeping its shape.", { "as placed", "fill area", "fit area" }, 0);
    APFXOfx::defineBool(desc, page, "onlyArea", "only on the area", "Cut by the area that was tracked. Off: goes on a little around it.", true)->setAnimates(false);
    APFXOfx::defineDouble(desc, page, "hide", "hide when not sure", "Fades the texture where the surface was not seen, like behind a hand. For clean edges use a matte.", 0., 0., 1., 0., 1.);
    defineChoice(desc, page, "output", "output", "result, or an STMap: red and green say where every pixel comes from (0 to 1), alpha is the area.", { "result", "STMap" }, 0);
    defineEnd(desc, page);
}

ImageEffect*
WarpFactory::createInstance(OfxImageEffectHandle handle, ContextEnum)
{
    return new WarpPlugin(handle);
}

// ================================================================ transform
#define kTransform "com.aguapanelafx.APFX.AllTrackerTransform"

class TransformPlugin
    : public TrackUser
{
public:
    TransformPlugin(OfxImageEffectHandle h)
        : TrackUser(h)
    {
        _mode = fetchChoiceParam("mode");
        _kind = fetchChoiceParam("kind");
        _use[0] = fetchBooleanParam("useTranslate");
        _use[1] = fetchBooleanParam("useRotate");
        _use[2] = fetchBooleanParam("useScale");
        _translate = fetchDouble2DParam("translate");
        _rotate = fetchDoubleParam("rotate");
        _scale = fetchDoubleParam("scale");
        _centre = fetchDouble2DParam("center");
        refresh();
    }

private:
    ChoiceParam *_mode, *_kind;
    BooleanParam* _use[3];
    Double2DParam *_translate, *_centre;
    DoubleParam *_rotate, *_scale;

    void refresh()
    {
        const bool simple = _kind->getValue() == 0;
        for (int i = 0; i < 3; ++i) { _use[i]->setEnabled(simple); }
        refreshBlur();
    }

    // reference -> frame
    void forward(const Mesh& m, double t, double* h) const
    {
        APFXTrack::Whole w;
        const double one[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
        std::copy(one, one + 9, h);
        if ( !APFXTrack::wholeMove(m, t, &w) ) {
            return;
        }
        if (_kind->getValue() == 1) {
            std::copy(w.h, w.h + 9, h);

            return;
        }
        const double a = _use[1]->getValue() ? w.rotate / 57.29577951308232 : 0., s = _use[2]->getValue() ? w.scale : 1., C = std::cos(a) * s, S = std::sin(a) * s;
        const double x = w.centre[0], y = w.centre[1], tx = _use[0]->getValue() ? w.translate[0] : 0., ty = _use[0]->getValue() ? w.translate[1] : 0.;
        h[0] = C; h[1] = -S; h[2] = x + tx - C * x + S * y; h[3] = S; h[4] = C; h[5] = y + ty - S * x - C * y;
    }

    void changedParam(const InstanceChangedArgs& args, const std::string& name) OVERRIDE FINAL
    {
        if (name == "bake") {
            const MeshPtr m = mesh();
            if (!m) {
                sendMessage(Message::eMessageError, "", "There is no track yet.");

                return;
            }
            beginEditBlock("bake");
            _translate->deleteAllKeys(); _rotate->deleteAllKeys(); _scale->deleteAllKeys();
            double before = 0.;
            const bool still = _mode->getValue() == 1;
            for (int f = 0; f < m->frames; ++f) {
                APFXTrack::Whole w;
                if ( !APFXTrack::wholeMove(*m, m->first + f, &w) ) { continue; }
                if (f == 0) { _centre->setValue( w.centre[0] * par(), w.centre[1] ); }
                double a = w.rotate;
                a += 360. * std::floor( (before - a) / 360. + 0.5 );
                before = a;
                double tx = w.translate[0], ty = w.translate[1], s = w.scale;
                if (still) {
                    // the opposite, about the same centre
                    const double r = -a / 57.29577951308232, C = std::cos(r) / s, S = std::sin(r) / s, x = -(C * tx - S * ty), y = -(S * tx + C * ty);
                    tx = x; ty = y; a = -a; s = 1. / s;
                }
                const double t = m->first + f;
                _translate->setValueAtTime(t, tx * par(), ty); _rotate->setValueAtTime(t, a); _scale->setValueAtTime(t, s);
            }
            endEditBlock();
        }
        if (args.reason != eChangeTime) { refresh(); }
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        std::unique_ptr<Image> dst( _dst->fetchImage(args.time) );
        const MeshPtr m = mesh();
        if (!dst || !m) { throwSuiteStatusException(kOfxStatFailed); return; }
        std::unique_ptr<Image> src( _src->isConnected() ? _src->fetchImage(args.time) : NULL );
        const bool still = _mode->getValueAtTime(args.time) == 1;
        std::vector<std::vector<double> > back;
        const std::vector<double> ts = times(args.time);
        for (size_t k = 0; k < ts.size(); ++k) {
            double h[9], b[9];
            forward(*m, ts[k], h);
            if (still) { std::copy(h, h + 9, b); } else if ( !APFXTrack::invert3(h, b) ) { continue; }
            // positive in the middle of the picture
            const double z = b[6] * (m->left + m->width * 0.5) + b[7] * (m->bottom + m->height * 0.5) + b[8];
            if (z < 0.) { for (int i = 0; i < 9; ++i) { b[i] = -b[i]; } }
            back.push_back( std::vector<double>(b, b + 9) );
        }
        if ( back.empty() ) { throwSuiteStatusException(kOfxStatFailed); return; }
        drawFlat(args, dst.get(), src.get(), back);
    }
};

mDeclarePluginFactory(TransformFactory, {}, {});

void
TransformFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "APFX_AllTracker_Transform",
                            (std::string("APFX_AllTracker_Transform: one movement for the whole tracked area. The whole surface votes, so it is calmer than a point track.\n"
                            "matchmove: an element placed on the reference frame goes with the area. stabilize: the area stands still.\n"
                            "\"bake\" writes the movement as keys, to copy or link them to other nodes.") + kCredits).c_str());
    desc.setPluginGrouping("Transform/AllTracker");
}

void
TransformFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    PageParamDescriptor* page;
    defineCommon(desc, &page, "matchmove: the element, as placed on the reference frame. stabilize: the plate.");
    defineChoice(desc, page, "mode", "mode", "matchmove: the element goes with the area. stabilize: the area stands still.", { "matchmove", "stabilize" }, 0);
    defineChoice(desc, page, "kind", "with", "translate, rotate, scale: for most things. perspective: for flat surfaces that turn.", { "translate, rotate, scale", "perspective" }, 0);
    const char* names[3][3] = { { "useTranslate", "translate", "Uses the position." }, { "useRotate", "rotate", "Uses the rotation." }, { "useScale", "scale", "Uses the size." } };
    for (int i = 0; i < 3; ++i) {
        BooleanParamDescriptor* b = APFXOfx::defineBool(desc, page, names[i][0], names[i][1], names[i][2], true);
        b->setAnimates(false);
        if (i < 2) { b->setLayoutHint(eLayoutHintNoNewLine, 1); } else { APFXOfx::divider(b); }
    }
    defineEnd(desc, page);
    GroupParamDescriptor* g = desc.defineGroupParam("bakeGroup");
    g->setLabel("keys"); g->setOpen(false);
    page->addChild(*g);
    PushButtonParamDescriptor* k = desc.definePushButtonParam("bake");
    k->setLabel("bake"); k->setHint("Writes the movement of the area as keys below (matchmove or stabilize, as chosen). They do not change this node."); k->setParent(*g);
    page->addChild(*k);
    Double2DParamDescriptor* t = desc.defineDouble2DParam("translate");
    t->setLabel("translate"); t->setHint("Baked position."); t->setDefault(0., 0.); t->setDisplayRange(-500., -500., 500., 500.); t->setEvaluateOnChange(false); t->setParent(*g);
    page->addChild(*t);
    DoubleParamDescriptor* d = APFXOfx::defineDouble(desc, page, "rotate", "rotate", "Baked rotation.", 0., -180., 180.);
    d->setEvaluateOnChange(false); d->setParent(*g);
    d = APFXOfx::defineDouble(desc, page, "scale", "scale", "Baked size.", 1., 0., 4.);
    d->setEvaluateOnChange(false); d->setParent(*g);
    t = desc.defineDouble2DParam("center");
    t->setLabel("center"); t->setHint("The middle of the area on the reference frame: rotate and scale are about it."); t->setDefault(0., 0.); t->setDisplayRange(0., 0., 4096., 4096.); t->setEvaluateOnChange(false); t->setParent(*g);
    page->addChild(*t);
}

ImageEffect*
TransformFactory::createInstance(OfxImageEffectHandle handle, ContextEnum)
{
    return new TransformPlugin(handle);
}

// ================================================================ corner pin
#define kPin "com.aguapanelafx.APFX.AllTrackerCornerPin"

class PinPlugin
    : public TrackUser
{
public:
    PinPlugin(OfxImageEffectHandle h)
        : TrackUser(h)
    {
        for (int i = 0; i < 4; ++i) {
            _corner[i] = fetchDouble2DParam("corner" + std::to_string(i + 1));
            _to[i] = fetchDouble2DParam("to" + std::to_string(i + 1));
        }
        refreshBlur();
    }

private:
    Double2DParam *_corner[4], *_to[4];

    Vec corner(const Mesh& m, int i, const std::vector<double>& mv, double t) const
    {
        Vec p;
        _corner[i]->getValueAtTime(t, p.x, p.y);
        p.x /= par();
        const Vec d = m.moveOf(mv, p.x, p.y);
        p.x += d.x; p.y += d.y;

        return p;
    }

    void changedParam(const InstanceChangedArgs& args, const std::string& name) OVERRIDE FINAL
    {
        const MeshPtr m = mesh();
        if ( ( (name == "bake") || (name == "fromArea") ) && !m ) {
            sendMessage(Message::eMessageError, "", "There is no track yet.");

            return;
        }
        if (name == "fromArea") {
            // the outermost places of the area along the diagonals
            Vec best[4] = { { 0., 0. }, { 0., 0. }, { 0., 0. }, { 0., 0. } };
            double most[4] = { -1e30, -1e30, -1e30, -1e30 };
            static const int s[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
            for (int y = 0; y < m->areaH; ++y) {
                for (int x = 0; x < m->areaW; ++x) {
                    if (m->area[(size_t)y * m->areaW + x] <= 127) { continue; }
                    for (int c = 0; c < 4; ++c) {
                        const Vec p = { m->left + (x + (s[c][0] > 0)) * (double)m->width / m->areaW, m->bottom + (y + (s[c][1] > 0)) * (double)m->height / m->areaH };
                        const double v = p.x * s[c][0] + p.y * s[c][1];
                        if (v > most[c]) { most[c] = v; best[c] = p; }
                    }
                }
            }
            beginEditBlock("corners");
            for (int c = 0; c < 4; ++c) { if (most[c] > -1e30) { _corner[c]->setValue(best[c].x * par(), best[c].y); } }
            endEditBlock();
        } else if (name == "bake") {
            beginEditBlock("bake");
            for (int c = 0; c < 4; ++c) { _to[c]->deleteAllKeys(); }
            for (int f = 0; f < m->frames; ++f) {
                const double t = m->first + f;
                std::vector<double> mv;
                m->moveAt(t, &mv);
                for (int c = 0; c < 4; ++c) { const Vec p = corner(*m, c, mv, t); _to[c]->setValueAtTime(t, p.x * par(), p.y); }
            }
            endEditBlock();
        }
        if (args.reason != eChangeTime) { refreshBlur(); }
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        std::unique_ptr<Image> dst( _dst->fetchImage(args.time) );
        const MeshPtr m = mesh();
        if (!dst || !m) { throwSuiteStatusException(kOfxStatFailed); return; }
        std::unique_ptr<Image> src( _src->isConnected() ? _src->fetchImage(args.time) : NULL );
        const OfxRectD r = _src->getRegionOfDefinition(args.time);
        const double x1 = r.x1 / par(), x2 = r.x2 / par();
        std::vector<Vec> from(4);
        from[0].x = x1; from[0].y = r.y1; from[1].x = x2; from[1].y = r.y1; from[2].x = x2; from[2].y = r.y2; from[3].x = x1; from[3].y = r.y2;
        std::vector<std::vector<double> > back;
        const std::vector<double> ts = times(args.time);
        for (size_t k = 0; k < ts.size(); ++k) {
            std::vector<double> mv;
            m->moveAt(ts[k], &mv);
            std::vector<Vec> to(4);
            for (int c = 0; c < 4; ++c) { to[c] = corner(*m, c, mv, args.time); }
            double h[9];
            if ( !APFXTrack::fitPerspective(to, from, std::vector<double>(4, 1.), h) ) { continue; }
            // positive inside of the corners
            const double cx = (to[0].x + to[1].x + to[2].x + to[3].x) / 4., cy = (to[0].y + to[1].y + to[2].y + to[3].y) / 4.;
            if (h[6] * cx + h[7] * cy + h[8] < 0.) { for (int i = 0; i < 9; ++i) { h[i] = -h[i]; } }
            back.push_back( std::vector<double>(h, h + 9) );
        }
        if ( back.empty() ) {
            const OfxRectI& W = args.renderWindow;
            for (int y = W.y1; y < W.y2; ++y) { float* o = (float*)dst->getPixelAddress(W.x1, y); if (o) { std::fill(o, o + (size_t)(W.x2 - W.x1) * 4, 0.f); } }

            return;
        }
        drawFlat(args, dst.get(), src.get(), back);
    }
};

mDeclarePluginFactory(PinFactory, {}, {});

void
PinFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "APFX_AllTracker_CornerPin",
                            (std::string("APFX_AllTracker_CornerPin: puts a picture on four corners that go with the tracked surface: screens, signs, labels.\n"
                            "Go to the reference frame of APFX_AllTracker and drag the corners there, or press \"from area\". They do not have to lie on the area.\n"
                            "\"bake\" writes the corners as keys, for other corner pins.") + kCredits).c_str());
    desc.setPluginGrouping("Transform/AllTracker");
}

void
PinFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    PageParamDescriptor* page;
    defineCommon(desc, &page, "The picture that is put on.");
    static const double d[4][2] = { { 0.35, 0.35 }, { 0.65, 0.35 }, { 0.65, 0.65 }, { 0.35, 0.65 } };
    static const char* where[4] = { "Bottom left", "Bottom right", "Top right", "Top left" };
    for (int i = 0; i < 4; ++i) {
        Double2DParamDescriptor* p = desc.defineDouble2DParam("corner" + std::to_string(i + 1));
        p->setLabel("corner " + std::to_string(i + 1)); p->setHint(std::string(where[i]) + " of the picture, on the reference frame. Keys are possible, to correct it by hand.");
        p->setDoubleType(eDoubleTypeXYAbsolute); p->setDefaultCoordinateSystem(eCoordinatesNormalised); p->setDefault(d[i][0], d[i][1]);
        p->setUseHostNativeOverlayHandle(true);
        page->addChild(*p);
    }
    PushButtonParamDescriptor* b = desc.definePushButtonParam("fromArea");
    b->setLabel("from area"); b->setHint("Puts the corners on the corners of the tracked area.");
    page->addChild(*b);
    APFXOfx::divider(b);
    defineEnd(desc, page);
    GroupParamDescriptor* g = desc.defineGroupParam("bakeGroup");
    g->setLabel("keys"); g->setOpen(false);
    page->addChild(*g);
    b = desc.definePushButtonParam("bake");
    b->setLabel("bake"); b->setHint("Writes the corners of every frame as keys below. They do not change this node."); b->setParent(*g);
    page->addChild(*b);
    for (int i = 0; i < 4; ++i) {
        Double2DParamDescriptor* p = desc.defineDouble2DParam("to" + std::to_string(i + 1));
        p->setLabel("to " + std::to_string(i + 1)); p->setHint("Baked corner."); p->setDefault(0., 0.); p->setDisplayRange(0., 0., 4096., 4096.); p->setEvaluateOnChange(false); p->setParent(*g);
        page->addChild(*p);
    }
}

ImageEffect*
PinFactory::createInstance(OfxImageEffectHandle handle, ContextEnum)
{
    return new PinPlugin(handle);
}

static WarpFactory p1(kWarp, 1, 0);
mRegisterPluginFactoryInstance(p1)
static TransformFactory p2(kTransform, 1, 0);
mRegisterPluginFactoryInstance(p2)
static PinFactory p3(kPin, 1, 0);
mRegisterPluginFactoryInstance(p3)
} // anon
