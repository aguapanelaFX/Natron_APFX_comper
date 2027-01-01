/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */


// APFX VectorWarp: paint and patches from a reference frame stick to the moving surface of a shot; or the shot is held
// still on the surface; or the warp goes out as an STMap. See APFXVectors.h.

#include "APFXVectorsOfx.h"

using namespace OFX;
using APFXOps::Plane;

namespace {

#define kPluginIdentifier "com.aguapanelafx.APFX.VectorWarp"

enum Mode { eModeStick = 0, eModeStill };
enum Output { eOutResult = 0, eOutSTMap, eOutSTMapInverse, eOutVectors, eOutTrust };

class APFXVectorWarpPlugin
    : public ImageEffect
{
public:
    APFXVectorWarpPlugin(OfxImageEffectHandle h)
        : ImageEffect(h)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _gpu.fetch(*this);
        _plate = fetchClip("Plate");
        _vec = fetchClip("Vectors");
        _matte = fetchClip("Matte");
        _ref = fetchIntParam("referenceFrame");
        _more = fetchStringParam("moreFrames");
        _mode = fetchChoiceParam("mode");
        _hold = fetchBooleanParam("holdFrame");
        _lock = fetchBooleanParam("lock");
        _detail = fetchDoubleParam("vectorDetail");
        _smooth = fetchDoubleParam("smoothness");
        _blur = fetchDoubleParam("blurVectors");
        _hide = fetchDoubleParam("hide");
        _light = fetchDoubleParam("matchLight");
        _lightSize = fetchDoubleParam("lightSize");
        _filter = fetchChoiceParam("filter");
        _output = fetchChoiceParam("output");
        _sublabel = paramExists(kNatronOfxParamStringSublabelName) ? fetchStringParam(kNatronOfxParamStringSublabelName) : NULL;
        refresh();
    }

private:
    Clip* watched() const { return _plate->isConnected() ? _plate : _src; }

    std::vector<double> references() const
    {
        std::vector<double> r( 1, (double)_ref->getValue() );
        std::string s;
        _more->getValue(s);
        const char* p = s.c_str();
        while (*p) {
            char* e = NULL;
            const double v = std::strtod(p, &e);
            if (e == p) {
                ++p;
                continue;
            }
            r.push_back( std::floor(std::fabs(v) + 0.5) );
            p = (*e == '-') ? e + 1 : e;
        }
        std::sort( r.begin(), r.end() );
        r.erase( std::unique( r.begin(), r.end() ), r.end() );

        return r;
    }

    // the reference frames before and after t, and how much the second one counts
    double nearest(double t, double* a, double* b) const
    {
        const std::vector<double> r = references();
        *a = r.front();
        *b = r.front();
        if (t <= r.front()) {
            return 0.;
        }
        if (t >= r.back()) {
            *a = *b = r.back();

            return 0.;
        }
        for (size_t i = 0; i + 1 < r.size(); ++i) {
            if ( (t >= r[i]) && (t < r[i + 1]) ) {
                *a = r[i];
                *b = r[i + 1];
                const double k = (t - r[i]) / (r[i + 1] - r[i]);

                return k * k * (3. - 2. * k);
            }
        }

        return 0.;
    }

    void refresh()
    {
        if (_sublabel) {
            const std::vector<double> r = references();
            std::string s = "ref";
            char b[32];
            for (size_t i = 0; (i < r.size()) && (i < 4); ++i) {
                std::snprintf(b, sizeof(b), " %d", (int)r[i]);
                s += b;
            }
            if (r.size() > 4) {
                s += " ...";
            }
            std::string cur;
            _sublabel->getValue(cur);
            if (cur != s) {
                _sublabel->setValue(s);
            }
        }
        const bool stick = _mode->getValue() == eModeStick;
        _hold->setEnabled(stick);
        _hide->setEnabled(stick);
        _light->setEnabled(stick);
        _lightSize->setEnabled( stick && (_light->getValue() > 0.) );
    }

    void changedParam(const InstanceChangedArgs& args, const std::string& n) OVERRIDE FINAL
    {
        if (n == "setToCurrent") {
            _ref->setValue( (int)std::floor(args.time + 0.5) );
        }
        if (args.reason != eChangeTime) {
            refresh();
        }
    }

    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE FINAL
    {
        const double t = args.time;
        double a, b;
        nearest(t, &a, &b);
        const bool held = (_mode->getValue() == eModeStick) && _hold->getValueAtTime(t);
        OfxRangeD s = { held ? a : t, held ? a : t };
        frames.setFramesNeeded(*_src, s);
        // The frames between the reference and this one are only read when their vectors are not in memory: a range that does
        // not start on a frame tells the host to wait until they are asked for
        OfxRangeD r = { std::min( std::min(a, b), t ) - 0.25, std::max( std::max(a, b), t ) + 0.25 };
        if ( _plate->isConnected() ) {
            frames.setFramesNeeded(*_plate, r);
        } else {
            frames.setFramesNeeded(*_src, r);
        }
        if ( _vec->isConnected() ) {
            frames.setFramesNeeded(*_vec, r);
        }
        if ( _matte->isConnected() ) {
            frames.setFramesNeeded(*_matte, r);
        }
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL
    {
        const OfxRectD rod = watched()->getRegionOfDefinition(args.time);
        Clip* all[4] = { _src, _plate, _vec, _matte };
        for (int i = 0; i < 4; ++i) {
            if ( all[i]->isConnected() ) {
                rois.setRegionOfInterest(*all[i], rod);
            }
        }
    }

    bool getRegionOfDefinition(const RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE FINAL
    {
        if ( !watched()->isConnected() ) {
            return false;
        }
        rod = watched()->getRegionOfDefinition(args.time);

        return true;
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE FINAL
    {
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        cp.setOutputFrameVarying(true);
        cp.setOutputPremultiplication( _output->getValue() == eOutResult ? _src->getPreMultiplication() : eImageUnPreMultiplied );
    }

    // how much brighter each place is now than in the reference frame: rgb factors on a grid 8 times smaller
    void light(double t, double ref, const APFXVectors::Map& m, APFXVectorsOfx::Tracker& tr, double size, Plane* out)
    {
        Plane now, then;
        APFXFlowOfx::fetchPlane(watched(), t, tr.win, 4, now);
        APFXFlowOfx::fetchPlane(watched(), ref, tr.win, 4, then);
        const int S = 8, w = (now.w + S - 1) / S, h = (now.h + S - 1) / S;
        const size_t n = (size_t)w * h;
        std::vector<float> a[7];
        for (int i = 0; i < 7; ++i) { a[i].assign(n, 0.f); }
        const float is = 1.f / m.f.scale;
        tr.pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < w; ++x) {
                    const size_t i = (size_t)y * w + x;
                    for (int j = 1; j < S; j += 2) {
                        for (int k = 1; k < S; k += 2) {
                            const int X = x * S + k, Y = y * S + j;
                            if ( (X >= now.w) || (Y >= now.h) ) {
                                continue;
                            }
                            float u, v;
                            m.f.atImage( (float)X, (float)Y, &u, &v );
                            const float g = APFXVectors::ramp( 0.4f, 0.8f, APFXFlow::bilMap(m.trust, m.f.w, m.f.h, (X + 0.5f) * is - 0.5f, (Y + 0.5f) * is - 0.5f) );
                            float c[4];
                            APFXFlow::samplePlane(then, X + u, Y + v, 0, c);
                            const float* p = now.px(X, Y);
                            for (int q = 0; q < 3; ++q) {
                                a[q][i] += g * std::max(0.f, p[q]);
                                a[q + 3][i] += g * std::max(0.f, c[q]);
                            }
                            a[6][i] += g;
                        }
                    }
                }
            }
        }, h);
        const int r = std::max( 1, (int)std::lround(size * tr.scale / S / 2.) );
        for (int i = 0; i < 7; ++i) { APFXVectors::blur(a[i], w, h, r, 2, tr.pf); }
        out->resize(w, h, 3);
        for (size_t i = 0; i < n; ++i) {
            for (int q = 0; q < 3; ++q) {
                const float e = 0.002f * a[6][i] + 1e-7f;
                out->d[i * 3 + q] = std::max( 0.1f, std::min( 10.f, (a[q][i] + e) / (a[q + 3][i] + e) ) );
            }
        }
    }

    // one reference frame -> window
    void renderReference(double t, double ref, APFXVectorsOfx::Tracker& tr, int output, Plane& out)
    {
        const int W = tr.win.x2 - tr.win.x1, H = tr.win.y2 - tr.win.y1;
        const bool stick = _mode->getValueAtTime(t) == eModeStick;
        const MapPtr m = tr.map(t, ref);
        // still: the frame is seen from the reference
        const bool inverse = output == eOutSTMapInverse ? stick : !stick;
        APFXFlow::Field f = inverse ? APFXVectors::invert(*m, tr.pf) : m->f;
        const double b = _blur->getValueAtTime(t) * tr.scale / f.scale;
        if (b >= 0.5) {
            APFXFlow::blurField(f, (float)(b * 0.5), tr.pf);
        }
        Plane src, gain;
        const float hide = (float)_hide->getValueAtTime(t), amount = (float)_light->getValueAtTime(t);
        if (output == eOutResult) {
            const bool held = stick && _hold->getValueAtTime(t);
            APFXFlowOfx::fetchPlane(_src, held ? ref : t, tr.win, 4, src);
            if ( stick && (amount > 0.f) && (t != ref) ) {
                light(t, ref, *m, tr, _lightSize->getValueAtTime(t), &gain);
            }
        }
        const int filter = _filter->getValueAtTime(t) == 0 ? 1 : 0;
        const float is = 1.f / f.scale, k = (float)(1. / tr.scale);
        out.resize(W, H, 4);
        tr.pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < W; ++x) {
                    float* o = out.px(x, y);
                    float u, v;
                    f.atImage( (float)x, (float)y, &u, &v );
                    const float X = x + u, Y = y + v;
                    if ( (output == eOutSTMap) || (output == eOutSTMapInverse) ) {
                        o[0] = (X + 0.5f) / W;
                        o[1] = (Y + 0.5f) / H;
                        o[2] = 0.f;
                        o[3] = 1.f;
                        continue;
                    }
                    if (output == eOutVectors) {
                        o[0] = u * k;
                        o[1] = v * k;
                        o[2] = 0.f;
                        o[3] = 1.f;
                        continue;
                    }
                    const float tx = (x + 0.5f) * is - 0.5f, ty = (y + 0.5f) * is - 0.5f;
                    if (output == eOutTrust) {
                        o[0] = o[1] = o[2] = APFXFlow::bilMap(m->trust, f.w, f.h, tx, ty);
                        o[3] = 1.f;
                        continue;
                    }
                    if ( (X <= -1.f) || (Y <= -1.f) || (X >= W) || (Y >= H) ) {
                        o[0] = o[1] = o[2] = o[3] = 0.f;
                        continue;
                    }
                    APFXFlow::samplePlane(src, X, Y, filter, o);
                    // soft border of the picture
                    float g = std::min(1.f, X + 1.f) * std::min(1.f, Y + 1.f) * std::min(1.f, W - X) * std::min(1.f, H - Y);
                    if (stick && (hide > 0.f)) {
                        g *= 1.f - hide * ( 1.f - APFXVectors::ramp( 0.25f, 0.6f, APFXFlow::bilMap(m->trust, f.w, f.h, tx, ty) ) );
                    }
                    if ( !gain.d.empty() ) {
                        float c[3];
                        APFXFlow::samplePlane(gain, (x + 0.5f) / 8.f - 0.5f, (y + 0.5f) / 8.f - 0.5f, 0, c);
                        for (int q = 0; q < 3; ++q) { o[q] *= 1.f + (c[q] - 1.f) * amount; }
                    }
                    for (int q = 0; q < 4; ++q) { o[q] *= g; }
                }
            }
        }, H);
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        std::unique_ptr<Image> dst( _dst->fetchImage(args.time) );
        if (!dst) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        const double t = std::floor(args.time + 0.5);
        APFXVectorsOfx::Tracker tr;
        tr.plate = watched();
        tr.matte = _matte;
        tr.vectors = _vec;
        tr.win = args.renderWindow;
        tr.scale = args.renderScale.x;
        tr.prm.detail = (float)_detail->getValueAtTime(t);
        tr.prm.smoothness = (float)_smooth->getValueAtTime(t);
        tr.prm.gpu = _gpu.on();
        tr.lock = _lock->getValueAtTime(t);
        tr.pf = APFXOfx::hostParallelFor();
        tr.stop = [this]() { return abort(); };
        const int output = _output->getValueAtTime(t);
        double a, b;
        const double k = nearest(t, &a, &b);
        try {
            Plane o;
            renderReference(t, k > 0.5 && output != eOutResult ? b : a, tr, output, o);
            if ( (output == eOutResult) && (k > 0.) && (a != b) ) {
                // between two painted frames: one goes into the other
                Plane q;
                renderReference(t, b, tr, output, q);
                const float g = (float)k;
                for (size_t i = 0; i < o.d.size(); ++i) { o.d[i] += (q.d[i] - o.d[i]) * g; }
            }
            APFXVectorsOfx::writePlane(dst.get(), args.renderWindow, o);
        } catch (const APFXVectors::Aborted&) {
            // the host stopped the render: the picture is not used
        }
    }

    typedef APFXVectors::MapPtr MapPtr;

    Clip* _dst;
    APFXOfx::GpuParam _gpu;
    Clip* _src;
    Clip* _plate;
    Clip* _vec;
    Clip* _matte;
    IntParam* _ref;
    StringParam* _more;
    ChoiceParam* _mode;
    BooleanParam* _hold;
    BooleanParam* _lock;
    DoubleParam* _detail;
    DoubleParam* _smooth;
    DoubleParam* _blur;
    DoubleParam* _hide;
    DoubleParam* _light;
    DoubleParam* _lightSize;
    ChoiceParam* _filter;
    ChoiceParam* _output;
    StringParam* _sublabel;
};

mDeclarePluginFactory(APFXVectorWarpFactory, {}, {});

void
APFXVectorWarpFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "VectorWarp",
                            "APFX VectorWarp: paint or patch one frame, and it follows the surface through the shot: skin, cloth, anything that bends.\n"
                            "1. Hold the plate on one frame and paint it (only the paint, with alpha). 2. Connect the paint to Source and the plate to plate. "
                            "3. Set the reference frame to the painted one. 4. Merge the result over the plate.\n"
                            "No vectors have to be rendered first: they are measured when a frame is needed and kept in memory. Every frame is compared with "
                            "the reference frame and corrected, so the patch does not drift, and it comes back after something passed in front.\n"
                            "Results can go out as an STMap.");
    desc.setPluginGrouping("Transform");
    desc.setTemporalClipAccess(true);
}

void
APFXVectorWarpFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, false, "The paint or patch, with alpha, as it lies on the reference frame.")->setTemporalClipAccess(true);
    const char* names[3][3] = { { "Plate", "plate", "The shot whose surface is followed." }, { "Vectors", "vectors", "Files written from MotionVectors. Not needed: without them the plate is measured." }, { "Matte", "matte", "Limits where the motion is measured, to keep other things out." } };
    for (int i = 0; i < 3; ++i) {
        ClipDescriptor* c = desc.defineClip(names[i][0]);
        c->setLabel(names[i][1]);
        c->setHint(names[i][2]);
        c->addSupportedComponent(ePixelComponentRGBA);
        c->addSupportedComponent(ePixelComponentRGB);
        c->addSupportedComponent(ePixelComponentAlpha);
        c->setTemporalClipAccess(true);
        c->setSupportsTiles(false);
        c->setOptional(true);
        c->setIsMask(false);
    }
    {
        ClipDescriptor* c = desc.defineClip(kOfxImageEffectOutputClipName);
        c->addSupportedComponent(ePixelComponentRGBA);
        c->setSupportsTiles(false);
    }
    PageParamDescriptor* page = desc.definePageParam("VectorWarp");
    APFXOfx::defineGpu(desc, page);
#ifdef OFX_EXTENSIONS_NATRON
    {
        StringParamDescriptor* p = desc.defineStringParam(kNatronOfxParamStringSublabelName);
        p->setIsSecretAndDisabled(true);
        p->setEvaluateOnChange(false);
        p->setAnimates(false);
        page->addChild(*p);
    }
#endif
    {
        IntParamDescriptor* p = desc.defineIntParam("referenceFrame");
        p->setLabel("reference frame");
        p->setHint("The painted frame.");
        p->setDefault(1);
        p->setRange(-10000000, 10000000);
        p->setDisplayRange(1, 200);
        p->setAnimates(false);
        p->setLayoutHint(eLayoutHintNoNewLine, 8);
        page->addChild(*p);
    }
    {
        PushButtonParamDescriptor* p = desc.definePushButtonParam("setToCurrent");
        p->setLabel("set to current frame");
        p->setHint("The reference frame is the frame of the viewer.");
        page->addChild(*p);
    }
    {
        StringParamDescriptor* p = desc.defineStringParam("moreFrames");
        p->setLabel("more frames");
        p->setHint("Other painted frames, with spaces: 1040 1085. Source has to show the paint of each one at that frame. In between, one goes softly into the other.");
        p->setDefault("");
        p->setAnimates(false);
        page->addChild(*p);
    }
    {
        ChoiceParamDescriptor* p = desc.defineChoiceParam("mode");
        p->setLabel("mode");
        p->setHint("stick to the surface: the reference frame moves with the shot. hold the surface still: the shot is unwrapped onto the reference frame, "
                   "to paint or clean it there; bring it back with a second VectorWarp ('hold frame' off) or the inverse STMap.");
        p->appendOption("stick to the surface");
        p->appendOption("hold the surface still");
        p->setDefault(eModeStick);
        p->setAnimates(false);
        page->addChild(*p);
    }
    APFXOfx::divider( APFXOfx::defineBool(desc, page, "holdFrame", "hold frame", "Source is read at the reference frame. Off: at the current frame (a source that is already on "
                                          "the reference frame and changes: animated graphics, the cleaned result of 'hold the surface still').", true) );
    APFXOfx::defineBool(desc, page, "lock", "lock to the reference", "Compares every frame with the reference frame and corrects what is off. Off: the vectors are only added up (when the "
                        "surface changes its look completely).", true);
    APFXOfx::defineDouble(desc, page, "vectorDetail", "vector detail", "Resolution of the vectors: 1 = full (small areas, slowest), 0.5 = half (default), 0.25 = quarter (fast).", 0.5, 0.1, 1., 0.05, 1.);
    APFXOfx::defineDouble(desc, page, "smoothness", "smoothness", "0 = vectors follow every detail, 1 = smooth.", 0.5, 0., 1., 0., 1.);
    APFXOfx::divider( APFXOfx::defineDouble(desc, page, "blurVectors", "blur vectors", "Blurs the warp, in pixels: against small wobbles in the patch.", 0., 0., 100., 0., 1000.) );
    APFXOfx::defineDouble(desc, page, "hide", "hide when covered", "The patch goes away where something is in front of the surface (where it does not look like the reference frame). "
                          "0 = off, 1 = completely. 'output: trust' shows where.", 0., 0., 1., 0., 1.);
    APFXOfx::defineDouble(desc, page, "matchLight", "match light", "Changes of light and colour on the plate since the reference frame are put on the patch. 0 = off, 1 = all of it.", 0., 0., 1., 0., 1.);
    APFXOfx::divider( APFXOfx::defineDouble(desc, page, "lightSize", "light size", "Size of the light changes, in pixels: smaller follows small shadows, larger is calmer.", 150., 16., 600., 8., 10000.) );
    {
        ChoiceParamDescriptor* p = desc.defineChoiceParam("filter");
        p->setLabel("filter");
        p->setHint("cubic: sharp, without halos. linear: soft.");
        p->appendOption("cubic");
        p->appendOption("linear");
        p->setDefault(0);
        p->setAnimates(false);
        page->addChild(*p);
    }
    {
        ChoiceParamDescriptor* p = desc.defineChoiceParam("output");
        p->setLabel("output");
        p->setHint("STMap: the warp as a map for the STMap node (32 bit, raw colours; pixel centres, like STMapGradient). STMap inverse: the way back. "
                   "vectors: the same in pixels (rg). trust: white where the surface is found, black where it is covered or lost. "
                   "With several reference frames the maps are those of the nearest one.");
        p->appendOption("result");
        p->appendOption("STMap");
        p->appendOption("STMap inverse");
        p->appendOption("vectors");
        p->appendOption("trust");
        p->setDefault(eOutResult);
        p->setAnimates(false);
        page->addChild(*p);
    }
}

ImageEffect*
APFXVectorWarpFactory::createInstance(OfxImageEffectHandle h, ContextEnum)
{
    return new APFXVectorWarpPlugin(h);
}
} // anon namespace

static APFXVectorWarpFactory apfxVectorWarpFactory(kPluginIdentifier, 1, 0);
mRegisterPluginFactoryInstance(apfxVectorWarpFactory)
