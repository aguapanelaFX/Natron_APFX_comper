/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */


// APFX MotionVectors: motion of every pixel to the next and from the previous frame, for MotionBlur and VectorWarp.
// Rendering it to files is optional: those nodes measure by themselves. Files make sense for long shots and farms.

#include "APFXVectorsOfx.h"

using namespace OFX;
using APFXOps::Plane;

namespace {

#define kPluginIdentifier "com.aguapanelafx.APFX.MotionVectors"

enum Output { eOutBoth = 0, eOutNext, eOutPrevious, eOutHidden };

class APFXMotionVectorsPlugin
    : public ImageEffect
{
public:
    APFXMotionVectorsPlugin(OfxImageEffectHandle h)
        : ImageEffect(h)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _gpu.fetch(*this);
        _matte = fetchClip("Matte");
        _detail = fetchDoubleParam("vectorDetail");
        _smooth = fetchDoubleParam("smoothness");
        _output = fetchChoiceParam("output");
    }

private:
    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE FINAL
    {
        const OfxRangeD c = _src->getFrameRange();
        OfxRangeD r = { std::max(c.min, args.time - 1.), std::min(c.max, args.time + 1.) };
        if (r.max < r.min) {
            r.min = r.max = args.time;
        }
        frames.setFramesNeeded(*_src, r);
        if ( _matte->isConnected() ) {
            frames.setFramesNeeded(*_matte, r);
        }
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL
    {
        const OfxRectD rod = _src->getRegionOfDefinition(args.time);
        rois.setRegionOfInterest(*_src, rod);
        if ( _matte->isConnected() ) {
            rois.setRegionOfInterest(*_matte, rod);
        }
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE FINAL
    {
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        cp.setOutputPremultiplication(eImageUnPreMultiplied);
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
        tr.plate = _src;
        tr.matte = _matte;
        tr.win = args.renderWindow;
        tr.scale = args.renderScale.x;
        tr.prm.detail = (float)_detail->getValueAtTime(t);
        tr.prm.smoothness = (float)_smooth->getValueAtTime(t);
        tr.prm.gpu = _gpu.on();
        tr.pf = APFXOfx::hostParallelFor();
        const OfxRangeD c = _src->getFrameRange();
        APFXFlow::Field f, b;
        std::vector<float> seen;
        APFXVectorsOfx::around(tr, t, c.min, c.max, &f, &b, &seen);
        const int W = tr.win.x2 - tr.win.x1, H = tr.win.y2 - tr.win.y1, output = _output->getValueAtTime(t);
        const float k = (float)(1. / args.renderScale.x);   // always pixels of the full size
        std::vector<float> s0, s1;
        if (output == eOutHidden) {
            s0.resize( f.u.size() );
            s1.resize( f.u.size() );
            for (size_t i = 0; i < s0.size(); ++i) {
                s0[i] = 1.f - seen[i * 2];
                s1[i] = 1.f - seen[i * 2 + 1];
            }
        }
        Plane o(W, H, 4);
        tr.pf([&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < W; ++x) {
                    float* d = o.px(x, y);
                    if (output == eOutHidden) {
                        const float gx = (x + 0.5f) / f.scale - 0.5f, gy = (y + 0.5f) / f.scale - 0.5f;
                        d[0] = APFXFlow::bilMap(s0, f.w, f.h, gx, gy);
                        d[1] = APFXFlow::bilMap(s1, f.w, f.h, gx, gy);
                        d[2] = 0.f;
                        d[3] = 1.f;
                        continue;
                    }
                    float v[4];
                    f.atImage( (float)x, (float)y, &v[0], &v[1] );
                    b.atImage( (float)x, (float)y, &v[2], &v[3] );
                    const int a = output == eOutPrevious ? 2 : 0;
                    d[0] = v[a] * k;
                    d[1] = v[a + 1] * k;
                    d[2] = output == eOutBoth ? v[2] * k : 0.f;
                    d[3] = output == eOutBoth ? v[3] * k : 1.f;
                }
            }
        }, H);
        APFXVectorsOfx::writePlane(dst.get(), args.renderWindow, o);
    }

    Clip* _dst;
    APFXOfx::GpuParam _gpu;
    Clip* _src;
    Clip* _matte;
    DoubleParam* _detail;
    DoubleParam* _smooth;
    ChoiceParam* _output;
};

mDeclarePluginFactory(APFXMotionVectorsFactory, {}, {});

void
APFXMotionVectorsFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "MotionVectors",
                            "APFX MotionVectors: measures how every pixel moves to the next frame (red, green) and to the previous one "
                            "(blue, alpha), in pixels. What is hidden in one of the two frames is completed from the other one. "
                            "MotionBlur and VectorWarp do this by themselves: write the vectors to files (.exr, 16 or 32 bit float, raw colours, rgba) "
                            "only to share them or to use them on a render farm. matte: measures only inside the matte.");
    desc.setPluginGrouping("Time");
    desc.setTemporalClipAccess(true);
}

void
APFXMotionVectorsFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, false, "The footage that is measured.")->setTemporalClipAccess(true);
    {
        ClipDescriptor* c = desc.defineClip("Matte");
        c->setHint("Only what is inside the matte is measured.");
        c->setLabel("matte");
        c->addSupportedComponent(ePixelComponentAlpha);
        c->addSupportedComponent(ePixelComponentRGBA);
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
    PageParamDescriptor* page = desc.definePageParam("MotionVectors");
    APFXOfx::defineGpu(desc, page);
    APFXOfx::defineDouble(desc, page, "vectorDetail", "vector detail",
                          "Resolution of the vectors: 1 = full (small details, slowest), 0.5 = half (default), 0.25 = quarter (fast).", 0.5, 0.1, 1., 0.05, 1.);
    APFXOfx::divider( APFXOfx::defineDouble(desc, page, "smoothness", "smoothness",
                                            "0 = vectors follow every detail, 1 = smooth (flat or noisy pictures).", 0.5, 0., 1., 0., 1.) );
    ChoiceParamDescriptor* p = desc.defineChoiceParam("output");
    p->setLabel("output");
    p->setHint("next + previous: what the other vector nodes read. hidden: red = not visible in the next frame, green = in the previous one.");
    p->appendOption("next + previous");
    p->appendOption("next");
    p->appendOption("previous");
    p->appendOption("hidden");
    p->setDefault(eOutBoth);
    p->setAnimates(false);
    page->addChild(*p);
}

ImageEffect*
APFXMotionVectorsFactory::createInstance(OfxImageEffectHandle h, ContextEnum)
{
    return new APFXMotionVectorsPlugin(h);
}
} // anon namespace

static APFXMotionVectorsFactory apfxMotionVectorsFactory(kPluginIdentifier, 1, 0);
mRegisterPluginFactoryInstance(apfxMotionVectorsFactory)
