/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// APFX Convolve: convolves the Source with any image (Filter input) through FFT, like Nuke's
// Convolve: image bokeh, streaks, custom glows. The filter is centred on its format centre,
// optionally normalised (energy kept), per channel (rgb), by luminance or by alpha.

#include <cfloat>
#include <cmath>

#include "APFXOfxCommon.h"
#include "APFXFFT.h"
#include "APFXGpuImage.h"

using namespace OFX;

namespace {

#define kPluginIdentifier "com.aguapanelafx.APFX.Convolve"

enum FilterChanEnum { eFilterRGB = 0, eFilterLuminance, eFilterAlpha };

class APFXConvolvePlugin
    : public ImageEffect
{
public:
    APFXConvolvePlugin(OfxImageEffectHandle h)
        : ImageEffect(h)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _gpu.fetch(*this);
        _flt = fetchClip("Filter");
        _std.fetch(*this, true, true);
        _chan = fetchChoiceParam("filterChannel");
        _normalize = fetchBooleanParam("normalize");
        _gain = fetchDoubleParam("gain");
        _grow = fetchBooleanParam("growBBox");
    }

private:
    bool kernelSize(double t, const OfxPointD& rs, int* kw, int* kh)
    {
        if ( !_flt->isConnected() ) {
            return false;
        }
        const OfxRectD r = _flt->getRegionOfDefinition(t);
        *kw = (int)std::ceil( (r.x2 - r.x1) * rs.x );
        *kh = (int)std::ceil( (r.y2 - r.y1) * rs.y );

        return (*kw > 0) && (*kh > 0);
    }

    bool getRegionOfDefinition(const RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE FINAL
    {
        if ( !_src->isConnected() ) {
            return false;
        }
        rod = _src->getRegionOfDefinition(args.time);
        if ( _grow->getValueAtTime(args.time) && _flt->isConnected() ) {
            const OfxRectD f = _flt->getRegionOfDefinition(args.time);
            const double hw = 0.5 * (f.x2 - f.x1), hh = 0.5 * (f.y2 - f.y1);
            rod.x1 -= hw; rod.x2 += hw; rod.y1 -= hh; rod.y2 += hh;
        }

        return true;
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL
    {
        // the whole source and the whole filter (FFT works on full images)
        if ( _src->isConnected() ) {
            rois.setRegionOfInterest( *_src, _src->getRegionOfDefinition(args.time) );
        }
        if ( _flt->isConnected() ) {
            rois.setRegionOfInterest( *_flt, _flt->getRegionOfDefinition(args.time) );
        }
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE FINAL
    {
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        cp.setClipComponents(*_flt, ePixelComponentRGBA);
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        const double t = args.time;
        Image* dst = _dst->fetchImage(t);
        Image* src = _src->isConnected() ? _src->fetchImage(t) : NULL;
        Image* flt = _flt->isConnected() ? _flt->fetchImage(t) : NULL;
        if ( !dst || !src || (src->getPixelComponents() != ePixelComponentRGBA) || (src->getPixelDepth() != eBitDepthFloat) ) {
            delete flt;
            delete src;
            delete dst;
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        if ( flt && ( (flt->getPixelComponents() != ePixelComponentRGBA) || (flt->getPixelDepth() != eBitDepthFloat) ) ) {
            delete flt;
            flt = NULL;
        }
        APFXOps::Plane sp;
        const OfxRectI sb = APFXOfx::imageToPlane(src, sp);
        APFXOps::Plane res = sp;
        const OfxRectI win = args.renderWindow;
        APFXOfx::OutputArgs o;
        Image* mask = _std.get(t, o);
        if (flt) {
            APFXOps::Plane fp;
            const OfxRectI fb = APFXOfx::imageToPlane(flt, fp);
            const int kw = fb.x2 - fb.x1, kh = fb.y2 - fb.y1;
            // the kernel centre = centre of the filter's region of definition
            const OfxRectD fr = _flt->getRegionOfDefinition(t);
            const int kcx = (int)std::floor( (fr.x1 + fr.x2) * 0.5 * args.renderScale.x ) - fb.x1;
            const int kcy = (int)std::floor( (fr.y1 + fr.y2) * 0.5 * args.renderScale.y ) - fb.y1;
            const int chanMode = _chan->getValueAtTime(t);
            const bool norm = _normalize->getValueAtTime(t);
            const float gain = (float)_gain->getValueAtTime(t);
            const int W = win.x2 - win.x1, H = win.y2 - win.y1;
            res.resize(W, H, 4);
            APFXFFT::PF pf = APFXOfx::hostParallelFor();
            // filter of each channel (one shared by all with luminance / alpha), and its scale
            std::vector<float> k[4];
            float scale[4] = { 0.f, 0.f, 0.f, 0.f };
            const bool shared = chanMode != eFilterRGB;
            for (int c = 0; c < (shared ? 1 : 4); ++c) {
                if ( !shared && !o.proc[c] ) {
                    continue;
                }
                k[c].resize( (size_t)kw * kh );
                double sum = 0.;
                for (size_t i = 0; i < k[c].size(); ++i) {
                    const float* p = &fp.d[i * 4];
                    const float v = (chanMode == eFilterLuminance) ? 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2] :
                                    ( (chanMode == eFilterAlpha) ? p[3] : p[c] );
                    k[c][i] = v;
                    sum += v;
                }
                scale[c] = gain * (float)( norm && std::fabs(sum) > 1e-12 ? 1. / sum : 1. );
            }
            // the channels go in pairs
            std::vector<int> todo;
            for (int c = 0; c < 4; ++c) {
                if (o.proc[c]) {
                    todo.push_back(c);
                }
            }
            if ( _gpu.on() && (kw > 0) && (kh > 0) && !todo.empty() ) {
                const float* each[4];
                float gains[4];
                for (int c = 0; c < 4; ++c) {
                    each[c] = o.proc[c] ? k[shared ? 0 : c].data() : NULL;
                    gains[c] = scale[shared ? 0 : c];
                }
                if ( APFXGpu::convolve(sp.d, sp.w, sp.h, win.x1 - sb.x1, win.y1 - sb.y1, each, gains, kw, kh, kcx, kcy, W, H, [this]() { return abort(); }, res.d) ) {
                    todo.clear();
                }
            }
            for (size_t q = 0; q < todo.size() && kw > 0 && kh > 0 && W > 0 && H > 0; q += 2) {
                if ( abort() ) {
                    break;
                }
                const int ca = todo[q], cb = q + 1 < todo.size() ? todo[q + 1] : -1;
                const int fa = shared ? 0 : ca, fb = (shared || cb < 0) ? fa : cb;
                const APFXFFT::GetFn get = [&](int x, int y, int n, float* a, float* b) -> bool {
                    std::fill(a, a + n, 0.f);
                    std::fill(b, b + n, 0.f);
                    x += win.x1 - sb.x1;
                    y += win.y1 - sb.y1;
                    const int x1 = std::max(0, -x), x2 = std::min(n, sp.w - x);
                    if ( (y < 0) || (y >= sp.h) || (x1 >= x2) ) {
                        return false;
                    }
                    const float* s = sp.px(x + x1, y);
                    float any = 0.f;
                    for (int i = x1; i < x2; ++i, s += 4) {
                        a[i] = s[ca];
                        b[i] = cb >= 0 ? s[cb] : 0.f;
                        any += std::fabs(a[i]) + std::fabs(b[i]);
                    }

                    return !(any == 0.f);
                };
                const APFXFFT::PutFn put = [&](int x, int y, int n, const float* a, const float* b) {
                    float* d = res.px(x, y);
                    for (int i = 0; i < n; ++i, d += 4) {
                        d[ca] = a[i];
                        if (cb >= 0) {
                            d[cb] = b[i];
                        }
                    }
                };
                APFXFFT::convolve2(W, H, k[fa].data(), k[fb].data(), scale[fa], scale[fb], kw, kh, kcx, kcy, get, put,
                                   (int)MultiThread::getNumCPUs(), pf);
            }
            APFXOfx::writeOutput(*this, dst, win, res, win, &sp, sb, o);
        } else {
            APFXOfx::writeOutput(*this, dst, win, sp, sb, &sp, sb, o);
        }
        delete mask;
        delete flt;
        delete src;
        delete dst;
    }

    Clip* _dst;
    APFXOfx::GpuParam _gpu;
    Clip* _src;
    Clip* _flt;
    APFXOfx::StdParams _std;
    ChoiceParam* _chan;
    BooleanParam* _normalize;
    DoubleParam* _gain;
    BooleanParam* _grow;
};

mDeclarePluginFactory(APFXConvolveFactory, {}, {});

void
APFXConvolveFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "Convolve",
                            "APFX Convolve: convolves the Source with the Filter image (FFT). Use any image "
                            "as the kernel: image bokeh, streaks, custom glows. The filter is centred on its format centre; "
                            "normalize keeps the brightness. Works on premultiplied images.");
    desc.setPluginGrouping("Filter");
}

void
APFXConvolveFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, false, "The picture that is blurred with the filter.");
    APFXOfx::defineRGBAClip(desc, "Filter", true, "The picture used as the blur shape: a bokeh, a star, a streak. Its centre is the centre of its format.");
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectOutputClipName, false);
    APFXOfx::defineMaskClip(desc);
    PageParamDescriptor* page = desc.definePageParam("Convolve");
    APFXOfx::defineGpu(desc, page);
    APFXOfx::defineChannels(desc, page, true);
    {
        ChoiceParamDescriptor* p = desc.defineChoiceParam("filterChannel");
        p->setLabel("filter channel");
        p->appendOption("rgb", "Each channel uses the matching filter channel (coloured bokeh).");
        p->appendOption("luminance", "All channels use the filter luminance.");
        p->appendOption("alpha", "All channels use the filter alpha.");
        p->setDefault(eFilterRGB);
        page->addChild(*p);
    }
    APFXOfx::defineBool(desc, page, "normalize", "normalize", "Divide the filter by its sum so the image keeps its brightness.", true);
    APFXOfx::defineDouble(desc, page, "gain", "gain", "Multiplies the result.", 1., 0., 4., 0., 1000.);
    APFXOfx::divider( APFXOfx::defineBool(desc, page, "growBBox", "grow bbox", "Grow the bounding box by half the filter size.", false) );
    APFXOfx::defineMaskMix(desc, page);
}

ImageEffect*
APFXConvolveFactory::createInstance(OfxImageEffectHandle h, ContextEnum)
{
    return new APFXConvolvePlugin(h);
}
} // anon namespace

static APFXConvolveFactory apfxConvolveFactory(kPluginIdentifier, 1, 0);
mRegisterPluginFactoryInstance(apfxConvolveFactory)
