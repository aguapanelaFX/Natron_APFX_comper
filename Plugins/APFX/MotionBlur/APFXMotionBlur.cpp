/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */


// APFX MotionBlur: motion blur from motion vectors. See APFXMotionBlur.h.

#include "APFXVectorsOfx.h"
#include "APFXMotionBlur.h"

using namespace OFX;
using APFXOps::Plane;

namespace {

#define kPluginIdentifier "com.aguapanelafx.APFX.MotionBlur"

enum From { eFromFootage = 0, eFromVectors };
enum Holds { eHoldsNext = 0, eHoldsPrevious, eHoldsNextPrevious, eHoldsPreviousNext };
enum Units { ePixels = 0, eCentred, eFraction };
enum Offset { eCentre = 0, eStart, eEnd };
enum Front { eFrontAuto = 0, eFrontFast, eFrontSlow, eFrontDepthInverse, eFrontDepth };
enum Picture { ePictureAuto = 0, ePictureClosed, ePictureElement };
enum Output { eOutResult = 0, eOutVectors };

class APFXMotionBlurPlugin
    : public ImageEffect
{
public:
    APFXMotionBlurPlugin(OfxImageEffectHandle h)
        : ImageEffect(h)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _gpu.fetch(*this);
        _vec = fetchClip("Vectors");
        _plate = fetchClip("Plate");
        _depth = fetchClip("Depth");
        _from = fetchChoiceParam("from");
        _holds = fetchChoiceParam("vectorChannels");
        _units = fetchChoiceParam("vectorUnits");
        _scale = fetchDouble2DParam("vectorScale");
        _detail = fetchDoubleParam("vectorDetail");
        _smooth = fetchDoubleParam("smoothness");
        _shutter = fetchDoubleParam("shutter");
        _offset = fetchChoiceParam("shutterOffset");
        _samples = fetchIntParam("maxSamples");
        _curved = fetchBooleanParam("curved");
        _front = fetchChoiceParam("front");
        _picture = fetchChoiceParam("picture");
        _edges = fetchBooleanParam("fixEdges");
        _output = fetchChoiceParam("output");
        _std.fetch(*this, true, false);
        refresh();
    }

private:
    bool footage() const { return (_from->getValue() == eFromFootage) || !_vec->isConnected(); }

    void refresh()
    {
        const bool f = _from->getValue() == eFromFootage;
        _holds->setEnabled(!f);
        _units->setEnabled(!f);
        _scale->setEnabled(!f);
        _detail->setEnabled(f);
        _smooth->setEnabled(f);
    }

    void changedParam(const InstanceChangedArgs&, const std::string& n) OVERRIDE FINAL
    {
        if (n == "from") {
            refresh();
        }
    }

    void changedClip(const InstanceChangedArgs& args, const std::string& n) OVERRIDE FINAL
    {
        if ( (n == "Vectors") && (args.reason == eChangeUserEdit) ) {
            _from->setValue(_vec->isConnected() ? eFromVectors : eFromFootage);
            refresh();
        }
    }

    Clip* watched() const { return _plate->isConnected() ? _plate : _src; }

    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE FINAL
    {
        const double t = args.time;
        OfxRangeD one = { t, t };
        frames.setFramesNeeded(*_src, one);
        if ( _depth->isConnected() ) {
            frames.setFramesNeeded(*_depth, one);
        }
        if ( _vec->isConnected() ) {
            frames.setFramesNeeded(*_vec, one);
        }
        if ( footage() ) {
            const OfxRangeD c = watched()->getFrameRange();
            OfxRangeD r = { std::min( t, std::max(c.min, t - 1.) ), std::max( t, std::min(c.max, t + 1.) ) };
            frames.setFramesNeeded(*watched(), r);
        }
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL
    {
        const OfxRectD rod = _src->getRegionOfDefinition(args.time);
        Clip* all[4] = { _src, _vec, _plate, _depth };
        for (int i = 0; i < 4; ++i) {
            if ( all[i]->isConnected() ) {
                rois.setRegionOfInterest(*all[i], rod);
            }
        }
        if ( _std.maskClip && _std.maskClip->isConnected() ) {
            rois.setRegionOfInterest(*_std.maskClip, args.regionOfInterest);
        }
    }

    bool getRegionOfDefinition(const RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE FINAL
    {
        if ( !_src->isConnected() ) {
            return false;
        }
        rod = _src->getRegionOfDefinition(args.time);

        return true;
    }

    bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime
#ifdef OFX_EXTENSIONS_NATRON
                    , int& /*view*/, std::string& /*plane*/
#endif
                    ) OVERRIDE FINAL
    {
        if ( (_output->getValueAtTime(args.time) == eOutResult) &&
             ( (_shutter->getValueAtTime(args.time) <= 0.) || (_std.mix->getValueAtTime(args.time) <= 0.) ) ) {
            identityClip = _src;
            identityTime = args.time;

            return true;
        }

        return false;
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE FINAL
    {
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        cp.setOutputPremultiplication( _src->getPreMultiplication() );
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        std::unique_ptr<Image> dst( _dst->fetchImage(args.time) );
        if (!dst) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        const double t = args.time;
        const OfxRectI win = args.renderWindow;
        const int W = win.x2 - win.x1, H = win.y2 - win.y1;
        const size_t n = (size_t)W * H;
        const APFXOps::ParallelFor pf = APFXOfx::hostParallelFor();
        Plane src;
        APFXFlowOfx::fetchPlane(_src, t, win, 4, src);
        std::vector<APFXMotion::Vel> vel(n);
        const bool measure = footage(), curved = _curved->getValueAtTime(t);
        APFXVectorsOfx::Tracker tr;
        APFXVectorsOfx::Tracker::FramePtr now, next, previous;
        const auto put = [curved](APFXMotion::Vel* v, float fu, float fv, float bu, float bv) {
            v->au = 0.5f * (fu - bu);
            v->av = 0.5f * (fv - bv);
            v->cu = curved ? 0.5f * (fu + bu) : 0.f;
            v->cv = curved ? 0.5f * (fv + bv) : 0.f;
        };
        if (measure) {
            tr.plate = watched();
            tr.win = win;
            tr.scale = args.renderScale.x;
            tr.prm.detail = (float)_detail->getValueAtTime(t);
            tr.prm.smoothness = (float)_smooth->getValueAtTime(t);
        tr.prm.gpu = _gpu.on();
            tr.pf = pf;
            const OfxRangeD c = watched()->getFrameRange();
            APFXFlow::Field f, b;
            APFXVectorsOfx::around(tr, t, c.min, c.max, &f, &b, NULL);
            pf([&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    for (int x = 0; x < W; ++x) {
                        float fu, fv, bu, bv;
                        f.atImage( (float)x, (float)y, &fu, &fv );
                        b.atImage( (float)x, (float)y, &bu, &bv );
                        put(&vel[(size_t)y * W + x], fu, fv, bu, bv);
                    }
                }
            }, H);
            now = tr.frame(t);
            if (t + 1. <= c.max) { next = tr.frame(t + 1.); }
            if (t - 1. >= c.min) { previous = tr.frame(t - 1.); }
        } else {
            Plane v;
            APFXFlowOfx::fetchPlane(_vec, t, win, 4, v);
            const int holds = _holds->getValueAtTime(t), units = _units->getValueAtTime(t);
            double sx, sy;
            _scale->getValueAtTime(t, sx, sy);
            float kx = (float)sx, ky = (float)sy, zero = 0.f;
            if (units == ePixels) {
                kx *= (float)args.renderScale.x;
                ky *= (float)args.renderScale.y;
            } else {
                kx *= W;
                ky *= H;
                zero = units == eCentred ? 0.5f : 0.f;
            }
            pf([&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    for (int x = 0; x < W; ++x) {
                        const float* p = v.px(x, y);
                        float a[4];
                        for (int c = 0; c < 4; ++c) {
                            a[c] = (p[c] - zero) * (c & 1 ? ky : kx);
                            if ( !(std::fabs(a[c]) < 1e5f) ) { a[c] = 0.f; }    // not a number, no motion
                        }
                        APFXMotion::Vel* o = &vel[(size_t)y * W + x];
                        switch (holds) {
                        case eHoldsNext: put(o, a[0], a[1], -a[0], -a[1]); break;
                        case eHoldsPrevious: put(o, -a[0], -a[1], a[0], a[1]); break;
                        case eHoldsNextPrevious: put(o, a[0], a[1], a[2], a[3]); break;
                        default: put(o, a[2], a[3], a[0], a[1]); break;
                        }
                    }
                }
            }, H);
        }
        if ( abort() ) {
            return;
        }
        // element or closed picture
        float amax = 0.f, amin = 1.f;
        for (size_t i = 3; i < src.d.size(); i += 4) {
            amax = std::max(amax, src.d[i]);
            amin = std::min(amin, src.d[i]);
        }
        const int picture = _picture->getValueAtTime(t);
        const bool element = (picture == ePictureElement) || ( (picture == ePictureAuto) && (amax > 0.f) && (amin < 0.5f) );
        APFXMotion::Settings st;
        const float sh = (float)std::max( 0., _shutter->getValueAtTime(t) );
        const int off = _offset->getValueAtTime(t);
        st.open = off == eStart ? 0.f : (off == eEnd ? -sh : -0.5f * sh);
        st.close = st.open + sh;
        st.maxSamples = std::max( 3, _samples->getValueAtTime(t) );
        st.transparent = element;
        st.gpu = _gpu.on();
        if ( element && _edges->getValueAtTime(t) ) {
            APFXMotion::solidEdges(vel, src, 3, pf);
        }
        Plane res;
        if (_output->getValueAtTime(t) == eOutVectors) {
            res.resize(W, H, 4);
            const float k = (float)(1. / args.renderScale.x);
            for (size_t i = 0; i < n; ++i) {
                res.d[i * 4] = (vel[i].au + vel[i].cu) * k;
                res.d[i * 4 + 1] = (vel[i].av + vel[i].cv) * k;
                res.d[i * 4 + 2] = (vel[i].cu - vel[i].au) * k;
                res.d[i * 4 + 3] = (vel[i].cv - vel[i].av) * k;
            }
            APFXVectorsOfx::writePlane(dst.get(), win, res);

            return;
        }
        APFXMotion::Input in;
        in.color = &src;
        in.vel = &vel;
        std::vector<float> front;
        const int order = _front->getValueAtTime(t);
        if ( (order >= eFrontDepthInverse) && _depth->isConnected() ) {
            Plane d;
            APFXFlowOfx::fetchPlane(_depth, t, win, 4, d);
            front.resize(n);
            for (size_t i = 0; i < n; ++i) {
                const float z = d.d[i * 4];
                front[i] = order == eFrontDepthInverse ? z : (z > 0.f && z < 1e30f ? 1.f / z : 0.f);
            }
            in.front = &front;
        }
        if (measure) {
            in.now = &now->gray;
            in.next = next ? &next->gray : NULL;
            in.previous = previous ? &previous->gray : NULL;
            st.sharpen = true;
        }
        st.order = order == eFrontFast ? 1.f : (order == eFrontSlow ? -1.f : 0.f);
        APFXMotion::motionBlur(in, st, res, pf);
        APFXOfx::OutputArgs o;
        std::unique_ptr<Image> mask( _std.get(t, o) );
        APFXOfx::writeOutput(*this, dst.get(), win, res, win, &src, win, o);
    }

    Clip* _dst;
    APFXOfx::GpuParam _gpu;
    Clip* _src;
    Clip* _vec;
    Clip* _plate;
    Clip* _depth;
    ChoiceParam* _from;
    ChoiceParam* _holds;
    ChoiceParam* _units;
    Double2DParam* _scale;
    DoubleParam* _detail;
    DoubleParam* _smooth;
    DoubleParam* _shutter;
    ChoiceParam* _offset;
    IntParam* _samples;
    BooleanParam* _curved;
    ChoiceParam* _front;
    ChoiceParam* _picture;
    BooleanParam* _edges;
    ChoiceParam* _output;
    APFXOfx::StdParams _std;
};

mDeclarePluginFactory(APFXMotionBlurFactory, {}, {});

void
APFXMotionBlurFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "MotionBlur",
                            "APFX MotionBlur: motion blur for footage and renders. Without vectors it measures the motion of the picture itself. Moving things blur "
                            "over their borders, the background behind them is rebuilt, and paths are curved when the motion before and after is known.\n"
                            "Vectors: a motion pass of a 3D render (choose its layer), or files of MotionVectors.\n"
                            "Plate: measures the motion there instead: a still patch or element gets the blur of the shot.\n"
                            "Depth: what is in front, for renders.");
    desc.setPluginGrouping("Time");
    desc.setTemporalClipAccess(true);
}

static void
optionalClip(ImageEffectDescriptor& desc, const char* name, const char* label, const char* hint)
{
    ClipDescriptor* c = desc.defineClip(name);
    c->setLabel(label);
    c->setHint(hint);
    c->addSupportedComponent(ePixelComponentRGBA);
    c->addSupportedComponent(ePixelComponentRGB);
    c->addSupportedComponent(ePixelComponentAlpha);
    c->setTemporalClipAccess(true);
    c->setSupportsTiles(false);
    c->setOptional(true);
    c->setIsMask(false);
}

static ChoiceParamDescriptor*
choice(ImageEffectDescriptor& desc, PageParamDescriptor* page, const char* name, const char* label, const char* hint, const std::vector<std::string>& options)
{
    ChoiceParamDescriptor* p = desc.defineChoiceParam(name);
    p->setLabel(label);
    p->setHint(hint);
    for (size_t i = 0; i < options.size(); ++i) {
        p->appendOption(options[i]);
    }
    p->setDefault(0);
    p->setAnimates(false);
    page->addChild(*p);

    return p;
}

void
APFXMotionBlurFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, false, "The picture that gets the blur.")->setTemporalClipAccess(true);
    optionalClip(desc, "Vectors", "vectors", "A motion pass of a render, or files written from MotionVectors (motion from: vectors input).");
    optionalClip(desc, "Plate", "plate", "The motion is measured here instead: a still element gets the blur of the shot.");
    optionalClip(desc, "Depth", "depth", "What is in front where two motions meet, for renders (in front: depth input).");
    APFXOfx::defineMaskClip(desc);
    {
        ClipDescriptor* c = desc.defineClip(kOfxImageEffectOutputClipName);
        c->addSupportedComponent(ePixelComponentRGBA);
        c->setSupportsTiles(false);
    }
    PageParamDescriptor* page = desc.definePageParam("MotionBlur");
    APFXOfx::defineGpu(desc, page);
    APFXOfx::defineDouble(desc, page, "shutter", "shutter", "How long the shutter is open, in frames. 0.5 = 180 degrees, 1 = 360 degrees.", 0.5, 0., 2., 0., 10.);
    choice(desc, page, "shutterOffset", "shutter offset", "centred: around the frame. start: opens at the frame. end: closes at the frame.", { "centred", "start", "end" });
    {
        IntParamDescriptor* p = desc.defineIntParam("maxSamples");
        p->setLabel("max samples");
        p->setHint("Only as many as the length of the blur needs are used, at most this many. More for very long blurs.");
        p->setDefault(64);
        p->setRange(3, 1024);
        p->setDisplayRange(8, 256);
        page->addChild(*p);
    }
    APFXOfx::divider( APFXOfx::defineBool(desc, page, "curved", "curved paths", "Uses the motion before and after the frame: turning and accelerating things blur along a curve.", true) );
    choice(desc, page, "from", "motion from", "footage: measured in the picture (or in the plate input). vectors input: a motion pass or files.", { "footage", "vectors input" });
    choice(desc, page, "vectorChannels", "channels", "What the vectors input holds. MotionVectors files: rg next, ba previous.",
           { "rg = to the next frame", "rg = to the previous frame", "rg next, ba previous", "rg previous, ba next" });
    choice(desc, page, "vectorUnits", "units", "pixels: ScanlineRender, MotionVectors and most renderers. 0 to 1: normalised, 0.5 = still. fraction: part of the picture size.",
           { "pixels", "0 to 1 (0.5 = still)", "fraction of the picture" });
    {
        Double2DParamDescriptor* p = desc.defineDouble2DParam("vectorScale");
        p->setLabel("multiply");
        p->setHint("Multiplies the vectors. -1 turns a direction around: some renderers write y (or both) the other way.");
        p->setDefault(1., 1.);
        p->setRange(-1e6, -1e6, 1e6, 1e6);
        p->setDisplayRange(-2., -2., 2., 2.);
        page->addChild(*p);
    }
    APFXOfx::defineDouble(desc, page, "vectorDetail", "vector detail", "footage: resolution of the vectors. 1 = full, 0.5 = half (default), 0.25 = quarter (fast).", 0.5, 0.1, 1., 0.05, 1.);
    APFXOfx::divider( APFXOfx::defineDouble(desc, page, "smoothness", "smoothness", "footage: 0 = vectors follow every detail, 1 = smooth.", 0.5, 0., 1., 0., 1.) );
    choice(desc, page, "front", "in front", "Which one hides the other where two motions meet. automatic: footage: found out from the frames before and after; "
           "vectors: the faster one. depth: from the red channel of the depth input.",
           { "automatic", "the faster one", "the slower one", "depth input, 1/z", "depth input, distance" });
    choice(desc, page, "picture", "picture", "closed: footage, blur never opens holes. element: outside of the alpha is empty. automatic: element when the alpha has empty parts.",
           { "automatic", "closed", "element with alpha" });
    APFXOfx::divider( APFXOfx::defineBool(desc, page, "fixEdges", "clean vector edges", "Elements: soft pixels of the border take the vector of the solid ones next to them.", true) );
    APFXOfx::divider( choice(desc, page, "output", "output", "vectors: the motion that is used, to check it (rg next, ba previous, pixels).", { "result", "vectors" }) );
    APFXOfx::defineMaskMix(desc, page);
}

ImageEffect*
APFXMotionBlurFactory::createInstance(OfxImageEffectHandle h, ContextEnum)
{
    return new APFXMotionBlurPlugin(h);
}
} // anon namespace

static APFXMotionBlurFactory apfxMotionBlurFactory(kPluginIdentifier, 1, 0);
mRegisterPluginFactoryInstance(apfxMotionBlurFactory)
