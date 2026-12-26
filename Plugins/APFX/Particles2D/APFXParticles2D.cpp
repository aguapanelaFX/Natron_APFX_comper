/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of the APFX tools for SOLVFX <https://github.com/aguapanelaFX/Natron_APFX_comper>,
 * Copyright (C) AGUAPANELA FX
 *
 * This is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */


// APFX Particles2D: particles straight on a plate. See APFXParticles.h.

#include <map>

#include "APFXFlowOfx.h"
#include "APFXOfxCommon.h"
#include "APFXParticles.h"

using namespace OFX;
using APFXOps::Plane;
namespace P = APFXParticles;

namespace {

#define kPluginIdentifier "com.aguapanelafx.APFX.Particles2D"

enum From { eFromFrame = 0, eFromPoint, eFromMatte, eFromEdges };
enum Output { eOutOver = 0, eOutParticles };

// where in a matte particles are born: more where it is stronger
struct Where
{
    int w, h;
    double x0, y0, cell;            // canonical
    std::vector<double> sum;
    Where() : w(0), h(0), x0(0.), y0(0.), cell(1.) {}

    bool pick(P::Rng& r, double* o) const
    {
        if ( sum.empty() || !(sum.back() > 0.) ) {
            return false;
        }
        const size_t i = std::min( sum.size() - 1, (size_t)( std::upper_bound(sum.begin(), sum.end(), r.next() * sum.back()) - sum.begin() ) );
        o[0] = x0 + ( (double)(i % w) + r.next() ) * cell;
        o[1] = y0 + ( (double)(i / w) + r.next() ) * cell;

        return true;
    }
};

class APFXParticles2DPlugin
    : public ImageEffect
{
public:
    APFXParticles2DPlugin(OfxImageEffectHandle h)
        : ImageEffect(h)
    {
        _dst = fetchClip(kOfxImageEffectOutputClipName);
        _src = fetchClip(kOfxImageEffectSimpleSourceClipName);
        _matte = fetchClip("Matte");
        _image = fetchClip("Image");
        _preset = fetchChoiceParam("preset");
        _from = fetchChoiceParam("from");
        _point = fetchDouble2DParam("point");
        _area = fetchDoubleParam("area");
        _move = fetchDouble2DParam("move");
        const char* names[eCount] = { "amount", "life", "lifeVary", "angle", "spread", "speed", "speedVary", "gravity", "drag", "turbulence", "turbulenceSize", "turbulenceSpeed",
                                      "size", "sizeVary", "sizeEnd", "colourVary", "opacity", "fadeIn", "fadeOut", "flicker", "spin", "glow", "streak", "shutter", "parallax", "defocus", "focus",
                                      "start" };
        for (int i = 0; i < eCount; ++i) { _d[i] = fetchDoubleParam(names[i]); }
        _wind = fetchDouble2DParam("wind");
        _shape = fetchChoiceParam("shape");
        _colour = fetchRGBParam("colour");
        _colourEnd = fetchRGBParam("colourEnd");
        _seed = fetchIntParam("seed");
        _burst = fetchIntParam("burst");
        _before = fetchBooleanParam("before");
        _output = fetchChoiceParam("output");
        _std.fetch(*this, true, false);
        refresh();
    }

private:
    enum Number { eAmount = 0, eLife, eLifeVary, eAngle, eSpread, eSpeed, eSpeedVary, eGravity, eDrag, eTurbulence, eTurbulenceSize, eTurbulenceSpeed, eSize, eSizeVary, eSizeEnd,
                  eColourVary, eOpacity, eFadeIn, eFadeOut, eFlicker, eSpin, eGlow, eStreak, eShutter, eParallax, eDefocus, eFocus, eStart, eCount };

    double at(Number n, double t) const { return _d[n]->getValueAtTime(t); }

    void refresh()
    {
        const int from = _from->getValue();
        const bool frame = from == eFromFrame;
        _point->setEnabled(from == eFromPoint);
        _area->setEnabled(from == eFromPoint);
        const Number born[6] = { eLife, eLifeVary, eSizeEnd, eGravity, eFadeIn, eFadeOut };
        for (int i = 0; i < 6; ++i) { _d[born[i]]->setEnabled(!frame); }
        _d[eDrag]->setEnabled(!frame);
        _burst->setEnabled(!frame);
        _colourEnd->setEnabled(!frame);
        _d[eParallax]->setEnabled(frame);
        _d[eFocus]->setEnabled(frame);
    }

    void usePreset(int i)
    {
        const P::Preset& p = P::preset(false, i);
        const double k = getProjectSize().y > 0. ? getProjectSize().y / 1080. : 1.;
        beginEditBlock("particles preset");
        if (p.from == 0) {
            _from->setValue(eFromFrame);
        } else if (_from->getValue() == eFromFrame) {
            _from->setValue(_matte->isConnected() ? eFromMatte : eFromPoint);
        }
        const double v[eCount] = { p.amount, p.life, p.lifeVary, std::atan2(p.direction[1], p.direction[0]) * 360. / P::kPi2, p.spread, p.speed * k, p.speedVary, p.gravity * k, p.drag,
                                   p.turbulence * k, p.turbulenceSize * k, p.turbulenceSpeed, p.size * k, p.sizeVary, p.sizeEnd, p.colourVary, p.opacity, p.fadeIn, p.fadeOut, p.flicker,
                                   p.spin, p.glow, p.streak, 0., p.from == 0 ? 0.6 : 0., p.defocus * 20. * k, 0. };
        for (int q = 0; q < eShutter; ++q) { _d[q]->setValue(v[q]); }
        _d[eParallax]->setValue(v[eParallax]);
        _d[eDefocus]->setValue(v[eDefocus]);
        _wind->setValue(0., 0.);
        _area->setValue(p.area * k);
        if ( !_image->isConnected() ) {
            _shape->setValue(p.shape);
        }
        _colour->setValue(p.colour[0], p.colour[1], p.colour[2]);
        _colourEnd->setValue(p.colourEnd[0], p.colourEnd[1], p.colourEnd[2]);
        // weather is there already, hits begin
        _before->setValue(p.from == 0 || p.gravity <= 0.);
        endEditBlock();
        refresh();
    }

    void changedParam(const InstanceChangedArgs& args, const std::string& n) OVERRIDE FINAL
    {
        if ( (n == "preset") && (args.reason == eChangeUserEdit) ) {
            if (_preset->getValue() > 0) {
                usePreset(_preset->getValue() - 1);
            }
        } else if (n == "from") {
            refresh();
        }
    }

    void changedClip(const InstanceChangedArgs& args, const std::string& n) OVERRIDE FINAL
    {
        if (args.reason != eChangeUserEdit) {
            return;
        }
        if ( (n == "Matte") && _matte->isConnected() ) {
            _from->setValue(eFromMatte);
            refresh();
        } else if (n == "Image") {
            _shape->setValue(_image->isConnected() ? (int)P::eImage : (int)P::eSoft);
        }
    }

    // frames at which the matte is looked at: at most 16 in a life
    double matteStep(double t) const { return std::max( 1., std::ceil( std::max(1., at(eLife, t)) * ( 1. + at(eLifeVary, t) ) / 16. ) ); }
    bool usesMatte() const { const int f = _from->getValue(); return ( (f == eFromMatte) || (f == eFromEdges) ) && _matte->isConnected(); }

    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE FINAL
    {
        const double t = args.time;
        const OfxRangeD one = { t, t };
        if ( _src->isConnected() ) { frames.setFramesNeeded(*_src, one); }
        if ( _image->isConnected() ) { frames.setFramesNeeded(*_image, one); }
        if ( _matte->isConnected() ) {
            if ( !usesMatte() ) {
                frames.setFramesNeeded(*_matte, one);
            } else {
                const double s = matteStep(t), life = std::max( 1., at(eLife, t) ) * ( 1. + at(eLifeVary, t) );
                double a = std::floor( std::floor(t - life) / s ) * s;
                if ( !_before->getValueAtTime(t) ) { a = std::max( a, std::floor( std::floor( at(eStart, t) ) / s ) * s ); }
                for (double f = std::min( a, std::floor(t / s) * s ); f <= t; f += s) {
                    const OfxRangeD r = { f, f };
                    frames.setFramesNeeded(*_matte, r);
                }
            }
        }
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL
    {
        if ( _src->isConnected() ) { rois.setRegionOfInterest(*_src, args.regionOfInterest); }
        if ( _matte->isConnected() ) { rois.setRegionOfInterest( *_matte, _matte->getRegionOfDefinition(args.time) ); }
        if ( _image->isConnected() ) { rois.setRegionOfInterest( *_image, _image->getRegionOfDefinition(args.time) ); }
        if ( _std.maskClip && _std.maskClip->isConnected() ) { rois.setRegionOfInterest(*_std.maskClip, args.regionOfInterest); }
    }

    OfxRectD frame() const
    {
        const OfxPointD o = getProjectOffset(), s = getProjectSize();
        const OfxRectD r = { o.x, o.y, o.x + s.x, o.y + s.y };

        return r;
    }

    bool getRegionOfDefinition(const RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE FINAL
    {
        rod = frame();
        if ( _src->isConnected() ) {
            const OfxRectD s = _src->getRegionOfDefinition(args.time);
            rod.x1 = std::min(rod.x1, s.x1);
            rod.y1 = std::min(rod.y1, s.y1);
            rod.x2 = std::max(rod.x2, s.x2);
            rod.y2 = std::max(rod.y2, s.y2);
        }

        return true;
    }

    void getClipPreferences(ClipPreferencesSetter& cp) OVERRIDE FINAL
    {
        cp.setClipComponents(*_dst, ePixelComponentRGBA);
        cp.setClipComponents(*_src, ePixelComponentRGBA);
        cp.setOutputPremultiplication(eImagePreMultiplied);
        cp.setOutputFrameVarying(true);
        cp.setOutputHasContinuousSamples(true);
    }

    Where look(double f, double scale, bool edges)
    {
        Where w;
        std::unique_ptr<Image> img( _matte->fetchImage(f) );
        if ( !img || (img->getPixelDepth() != eBitDepthFloat) ) {
            return w;
        }
        const OfxRectI b = img->getBounds();
        const int W = b.x2 - b.x1, H = b.y2 - b.y1, nc = img->getPixelComponentCount(), ch = nc == 4 ? 3 : 0;
        if ( (W < 1) || (H < 1) ) {
            return w;
        }
        const int step = std::max( 1, (int)std::ceil(std::max(W, H) / 640.) );
        w.w = (W + step - 1) / step;
        w.h = (H + step - 1) / step;
        w.cell = step / scale;
        w.x0 = b.x1 / scale;
        w.y0 = b.y1 / scale;
        std::vector<double> a( (size_t)w.w * w.h, 0. );
        for (int y = 0; y < H; ++y) {
            const float* p = (const float*)img->getPixelAddress(b.x1, b.y1 + y);
            for (int x = 0; p && x < W; ++x) {
                const float v = p[x * nc + ch];
                if (v > 0.f) { a[(size_t)(y / step) * w.w + x / step] += v < 1e6f ? v : 1e6f; }
            }
        }
        w.sum.resize( a.size() );
        double s = 0.;
        for (int y = 0; y < w.h; ++y) {
            for (int x = 0; x < w.w; ++x) {
                const size_t i = (size_t)y * w.w + x;
                double v = a[i];
                if (edges) {
                    const double l = x > 0 ? a[i - 1] : a[i], r = x + 1 < w.w ? a[i + 1] : a[i], d = y > 0 ? a[i - w.w] : a[i], u = y + 1 < w.h ? a[i + w.w] : a[i];
                    v = std::sqrt( (r - l) * (r - l) + (u - d) * (u - d) );
                }
                s += v;
                w.sum[i] = s;
            }
        }

        return w;
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        std::unique_ptr<Image> dst( _dst->fetchImage(args.time) );
        if (!dst) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        const double t = args.time, scale = args.renderScale.x;
        const OfxRectI win = args.renderWindow;
        const int W = win.x2 - win.x1, H = win.y2 - win.y1;
        const APFXOps::ParallelFor pf = APFXOfx::hostParallelFor();
        const bool over = (_output->getValueAtTime(t) == eOutOver) && _src->isConnected();
        Plane src(W, H, 4, 0.f), res(W, H, 4, 0.f);
        if ( _src->isConnected() ) {
            APFXFlowOfx::fetchPlane(_src, t, win, 4, src);
        }
        if (over) {
            res = src;
        }
        // ---- settings
        P::Air air;
        air.gravity = at(eGravity, t);
        air.drag = at(eDrag, t);
        air.turbulence = at(eTurbulence, t);
        air.turbulenceSize = at(eTurbulenceSize, t);
        air.turbulenceSpeed = at(eTurbulenceSpeed, t);
        P::Look look_;
        look_.shape = _shape->getValueAtTime(t);
        look_.size = at(eSize, t);
        look_.sizeVary = at(eSizeVary, t);
        look_.sizeEnd = at(eSizeEnd, t);
        _colour->getValueAtTime(t, look_.colour[0], look_.colour[1], look_.colour[2]);
        _colourEnd->getValueAtTime(t, look_.colourEnd[0], look_.colourEnd[1], look_.colourEnd[2]);
        look_.colourVary = at(eColourVary, t);
        look_.opacity = at(eOpacity, t);
        look_.fadeIn = at(eFadeIn, t);
        look_.fadeOut = at(eFadeOut, t);
        look_.flicker = at(eFlicker, t);
        look_.spin = at(eSpin, t);
        look_.glow = std::max( 0., std::min( 1., at(eGlow, t) ) );
        const int from = _from->getValueAtTime(t), seed = _seed->getValueAtTime(t);
        const double shut = std::max( 0., at(eShutter, t) ), streak = std::max( 0., at(eStreak, t) ), open = shut + streak, blur = std::max( 0., at(eDefocus, t) ), focus = at(eFocus, t);
        const double start = at(eStart, t);
        const bool before = _before->getValueAtTime(t);
        const OfxRectD full = frame();
        const double fw = full.x2 - full.x1, fh = full.y2 - full.y1;
        double mx, my;
        _move->getValueAtTime(t, mx, my);
        {
            const double life = 2. * std::max( 1., at(eLife, t) ) + 2.;
            air.wind.make( from == eFromFrame ? start : t - life, t, [this](double f, double* w) { _wind->getValueAtTime(f, w[0], w[1]); w[2] = 0.; } );
        }
        // when they leave
        const auto velocity = [&](P::Rng& r, double f, double* v) {
            const double angle = at(eAngle, f) * P::kPi2 / 360., spread = at(eSpread, f) * P::kPi2 / 360., speed = at(eSpeed, f), vary = at(eSpeedVary, f);
            const double a = angle + r.both() * spread, s = speed * std::max( 0., 1. + vary * r.both() );
            v[0] = std::cos(a) * s;
            v[1] = std::sin(a) * s;
            v[2] = 0.;
        };
        std::vector<P::Dot> dots;
        // a: where it is, b: half a frame later
        const auto add = [&](const double* a, const double* b, const P::Seen& s, double small_, double depth) {
            const double out = blur * (from == eFromFrame ? std::fabs(depth - focus) : 1.);
            const double r = s.size * small_, r2 = std::sqrt(r * r + out * out);
            P::Dot d;
            d.x = (float)(a[0] * scale);
            d.y = (float)(a[1] * scale);
            d.mx = (float)( (b[0] - a[0]) * 2. * open * scale );
            d.my = (float)( (b[1] - a[1]) * 2. * open * scale );
            d.r = (float)(r2 * scale);
            for (int c = 0; c < 3; ++c) { d.rgb[c] = (float)s.rgb[c]; }
            const double way = 2. * std::sqrt( (b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) );
            d.alpha = (float)( s.alpha * (r2 > 0. ? r * r / (r2 * r2) : 0.) * P::streakGain(r2, way * shut, way * streak) );
            d.glow = (float)look_.glow;
            d.roll = (float)s.roll;
            d.variant = s.variant;
            d.depth = (float)depth;
            dots.push_back(d);
        };
        if (from == eFromFrame) {
            // always there: what leaves the frame on one side comes back on the other
            const int n = (int)std::min( 2e6, std::max( 0., at(eAmount, t) ) );
            const double parallax = std::max( 0., at(eParallax, t) ), life = std::max( 1., at(eLife, t) );
            const double edge = 0.04 * fh + 1.6 * std::fabs(air.turbulence) + 3. * std::fabs(look_.size) + 2. * blur;
            const double w = fw + 2. * edge, h = fh + 2. * edge, cx = (full.x1 + full.x2) * 0.5, cy = (full.y1 + full.y2) * 0.5;
            dots.reserve(n);
            for (int i = 0; i < n; ++i) {
                P::Rng g(seed, i, 555);
                const double p[3] = { g.next() * w, g.next() * h, g.next() * 1000. }, depth = g.next(), k = 1. / (1. + parallax * 3. * depth);
                double v[3];
                velocity(g, start, v);
                double appear = 1.;
                if (!before) {
                    appear = P::ease( (t - start - g.next() * life) / 6. );
                }
                P::Seen s = P::lookAt( look_, -1., t + g.next() * 1000., P::Rng(seed, i, 777) );
                s.alpha *= appear;
                if (s.alpha <= 0.) {
                    continue;
                }
                double q[2][3];
                double jump[2] = { 0., 0. };
                for (int e = 0; e < 2; ++e) {
                    const double T = t + e * 0.5;
                    const double x = p[0] + (v[0] * T + air.wind(T, 0) + mx) * k, y = p[1] + (v[1] * T + air.wind(T, 1) + my) * k;
                    if (e == 0) {
                        q[0][0] = P::wrapInto(x, cx, w);
                        q[0][1] = P::wrapInto(y, cy, h);
                        jump[0] = q[0][0] - x;
                        jump[1] = q[0][1] - y;
                    } else {
                        q[1][0] = x + jump[0];
                        q[1][1] = y + jump[1];
                    }
                    if (air.turbulence != 0.) {
                        const double z = 1. / std::max(1e-6, air.turbulenceSize), a[3] = { q[e][0] * z, q[e][1] * z, p[2] * 0.01 };
                        double o[3];
                        P::swirl(a, T * air.turbulenceSpeed, o);
                        q[e][0] += o[0] * air.turbulence * k;
                        q[e][1] += o[1] * air.turbulence * k;
                    }
                }
                add(q[0], q[1], s, k, depth);
            }
            // far first
            std::sort( dots.begin(), dots.end(), [](const P::Dot& a, const P::Dot& b) { return a.depth > b.depth; } );
        } else {
            P::Emission e;
            e.amount = [this](double f) { return at(eAmount, f); };
            e.life = at(eLife, t);
            e.lifeVary = at(eLifeVary, t);
            e.start = start;
            e.before = before;
            e.burst = _burst->getValueAtTime(t);
            e.seed = seed;
            const std::vector<P::Birth> all = P::births(e, t);
            std::map<double, Where> mattes;
            const double step = matteStep(t);
            const bool matte = usesMatte();
            if ( ( (from == eFromMatte) || (from == eFromEdges) ) && !matte ) {
                setPersistentMessage(Message::eMessageError, "", "Connect the matte input, or choose another 'emit from'.");
                throwSuiteStatusException(kOfxStatFailed);

                return;
            }
            clearPersistentMessage();
            const double area = std::max( 0., _area->getValueAtTime(t) );
            dots.reserve( all.size() );
            for (size_t i = 0; i < all.size(); ++i) {
                const P::Birth& b = all[i];
                P::Rng g(seed, b.frame, (long long)b.index + 100000000LL);
                double p[3] = { 0., 0., g.next() * air.turbulenceSize * 4. }, v[3];
                if (matte) {
                    const double f = std::floor( std::floor(b.time) / step ) * step;
                    std::map<double, Where>::iterator m = mattes.find(f);
                    if ( m == mattes.end() ) {
                        if ( abort() ) {
                            return;
                        }
                        m = mattes.insert( std::make_pair( f, look(f, scale, from == eFromEdges) ) ).first;
                    }
                    if ( !m->second.pick(g, p) ) {
                        continue;
                    }
                } else {
                    _point->getValueAtTime(b.time, p[0], p[1]);
                    const double r = area * std::sqrt( g.next() ), a = g.next() * P::kPi2;
                    p[0] += r * std::cos(a);
                    p[1] += r * std::sin(a);
                }
                velocity(g, b.time, v);
                double m0, m1;
                _move->getValueAtTime(b.time, m0, m1);
                const double age = t - b.time;
                double q[2][3];
                for (int k = 0; k < 2; ++k) {
                    P::travel(air, p, v, age + k * 0.5, t + k * 0.5, q[k]);
                    q[k][0] += mx - m0;
                    q[k][1] += my - m1;
                }
                add(q[0], q[1], P::lookAt( look_, age / b.life, age, P::Rng(seed, b.frame, (long long)b.index + 200000000LL) ), 1., 0.);
            }
        }
        if ( abort() ) {
            return;
        }
        // ---- picture of the particles
        P::SpritePtr sprite;
        if ( (look_.shape == P::eImage) && _image->isConnected() ) {
            std::unique_ptr<Image> img( _image->fetchImage(t) );
            if ( img && (img->getPixelDepth() == eBitDepthFloat) ) {
                const OfxRectI b = img->getBounds();
                const int nc = img->getPixelComponentCount();
                const Image* im = img.get();
                sprite = P::spriteFrom(b.x2 - b.x1, b.y2 - b.y1, [im, b, nc](int x, int y, float* o) {
                    const float* p = (const float*)im->getPixelAddress(b.x1 + x, b.y1 + y);
                    if (!p) {
                        o[0] = o[1] = o[2] = o[3] = 0.f;
                    } else if (nc == 1) {
                        o[0] = o[1] = o[2] = o[3] = p[0];
                    } else {
                        for (int c = 0; c < 3; ++c) { o[c] = p[c]; }
                        o[3] = nc == 4 ? p[3] : 1.f;
                    }
                });
            }
        } else if ( (look_.shape != P::eSoft) && (look_.shape != P::eImage) ) {
            sprite = P::spriteOf(look_.shape);
        }
        P::drawDots(dots, sprite.get(), res.d.data(), W, H, win.x1, win.y1, pf);
        APFXOfx::OutputArgs o;
        std::unique_ptr<Image> mask( _std.get(t, o) );
        const Plane none(W, H, 4, 0.f);
        APFXOfx::writeOutput(*this, dst.get(), win, res, win, over ? &src : &none, win, o);
    }

    Clip* _dst;
    Clip* _src;
    Clip* _matte;
    Clip* _image;
    ChoiceParam* _preset;
    ChoiceParam* _from;
    Double2DParam* _point;
    DoubleParam* _area;
    Double2DParam* _move;
    DoubleParam* _d[eCount];
    Double2DParam* _wind;
    ChoiceParam* _shape;
    RGBParam* _colour;
    RGBParam* _colourEnd;
    IntParam* _seed;
    IntParam* _burst;
    BooleanParam* _before;
    ChoiceParam* _output;
    APFXOfx::StdParams _std;
};

mDeclarePluginFactory(APFXParticles2DFactory, {}, {});

void
APFXParticles2DFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "Particles2D",
                            "APFX Particles2D: dust, snow, rain, sparks, embers, ash, smoke puffs and debris straight on a plate. Choose a preset, then change it. "
                            "They fill the whole frame, or come out of a point, a matte or the edges of a matte. Nothing has to be calculated beforehand: every frame is made on its own.\n"
                            "To stick them to a shot link 'move' to a tracker: near ones move more than far ones.\n"
                            "matte: where they are born (alpha). image: your own picture for the particles. "
                            "For particles between 3D objects or with a tracked 3D camera use Particles3D.");
    desc.setPluginGrouping("Draw");
    desc.setTemporalClipAccess(true);
}

static ChoiceParamDescriptor*
choice(ImageEffectDescriptor& desc, PageParamDescriptor* page, const char* name, const char* label, const char* hint, const std::vector<std::string>& options, int def = 0)
{
    ChoiceParamDescriptor* p = desc.defineChoiceParam(name);
    p->setLabel(label);
    p->setHint(hint);
    for (size_t i = 0; i < options.size(); ++i) { p->appendOption(options[i]); }
    p->setDefault(def);
    p->setAnimates(false);
    page->addChild(*p);

    return p;
}

static Double2DParamDescriptor*
pair(ImageEffectDescriptor& desc, PageParamDescriptor* page, const char* name, const char* label, const char* hint, double range)
{
    Double2DParamDescriptor* p = desc.defineDouble2DParam(name);
    p->setLabel(label);
    p->setHint(hint);
    p->setDefault(0., 0.);
    p->setRange(-1e9, -1e9, 1e9, 1e9);
    p->setDisplayRange(-range, -range, range, range);
    page->addChild(*p);

    return p;
}

static GroupParamDescriptor*
group(ImageEffectDescriptor& desc, PageParamDescriptor* page, const char* name, const char* label, bool open)
{
    GroupParamDescriptor* g = desc.defineGroupParam(name);
    g->setLabel(label);
    g->setOpen(open);
    page->addChild(*g);

    return g;
}

void
APFXParticles2DFactory::describeInContext(ImageEffectDescriptor& desc, ContextEnum)
{
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, true);
    const char* clips[2][2] = { { "Matte", "matte" }, { "Image", "image" } };
    for (int i = 0; i < 2; ++i) {
        ClipDescriptor* c = desc.defineClip(clips[i][0]);
        c->setLabel(clips[i][1]);
        if (i == 0) { c->addSupportedComponent(ePixelComponentAlpha); }
        c->addSupportedComponent(ePixelComponentRGBA);
        c->setTemporalClipAccess(true);
        c->setSupportsTiles(false);
        c->setOptional(true);
        c->setIsMask(false);
    }
    APFXOfx::defineMaskClip(desc);
    {
        ClipDescriptor* c = desc.defineClip(kOfxImageEffectOutputClipName);
        c->addSupportedComponent(ePixelComponentRGBA);
        c->setSupportsTiles(false);
    }
    const P::Preset& d = P::preset(false, 0);
    PageParamDescriptor* page = desc.definePageParam("Particles2D");
    std::vector<std::string> names(1, "choose a preset");
    for (int i = 0; i < P::kPresets; ++i) { names.push_back(P::preset(false, i).name); }
    choice(desc, page, "preset", "preset", "Sets everything below for this kind of particles. Change what you like afterwards.", names)->setEvaluateOnChange(false);
    choice(desc, page, "from", "emit from", "whole frame: always there, everywhere (dust, snow, rain). point: from the handle in the viewer. matte: from the alpha of the matte input, "
           "matte edges: only from its borders.", { "whole frame", "point", "matte", "matte edges" });
    {
        Double2DParamDescriptor* p = desc.defineDouble2DParam("point");
        p->setLabel("point");
        p->setHint("Where they come out. Animate it or link it to a tracker: the particles that are out already stay behind.");
        p->setDoubleType(eDoubleTypeXYAbsolute);
        p->setDefaultCoordinateSystem(eCoordinatesNormalised);
        p->setDefault(0.5, 0.5);
        p->setUseHostNativeOverlayHandle(true);
        page->addChild(*p);
    }
    APFXOfx::defineDouble(desc, page, "area", "point size", "Radius around the point (pixels).", 0., 0., 300., 0., 1e6);
    pair(desc, page, "move", "move", "Moves all of them with the shot: link it to the translate of a tracker. With parallax the near ones move more. Particles that come out of a matte "
         "or a point keep the place on the plate where they were born.", 500.);
    APFXOfx::defineDouble(desc, page, "amount", "amount", "How many are seen at the same time (about).", d.amount, 0., 3000., 0., 2e6);
    APFXOfx::defineDouble(desc, page, "size", "size", "Radius in pixels.", d.size, 0., 60., 0., 1e5);
    APFXOfx::defineDouble(desc, page, "sizeVary", "size variation", "0 = all the same.", d.sizeVary, 0., 1., 0., 1.);
    APFXOfx::divider( APFXOfx::defineDouble(desc, page, "opacity", "opacity", "", d.opacity, 0., 1., 0., 100.) );
    APFXOfx::divider( choice(desc, page, "output", "output", "particles only: on black with alpha, to merge or grade them.", { "over the source", "particles only" }) );

    GroupParamDescriptor* g = group(desc, page, "motionGroup", "motion", true);
    const auto num = [&](const char* n, const char* label, const char* hint, double def, double lo, double hi, double rlo, double rhi) {
        DoubleParamDescriptor* p = APFXOfx::defineDouble(desc, page, n, label, hint, def, lo, hi, rlo, rhi);
        p->setParent(*g);
        // these hold for the whole life of a particle
        for (const char* k : { "gravity", "drag", "turbulenceSize", "turbulenceSpeed", "life", "lifeVary", "start", "parallax" }) {
            if (std::string(n) == k) { p->setAnimates(false); }
        }

        return p;
    };
    num("angle", "direction", "Degrees: 0 right, 90 up, -90 down.", 0., -180., 180., -1e6, 1e6);
    num("spread", "spread", "Degrees to both sides of the direction.", d.spread, 0., 180., 0., 180.);
    num("speed", "speed", "Pixels per frame, when they come out. Whole frame: animate the wind instead.", d.speed, 0., 60., 0., 1e6);
    num("speedVary", "speed variation", "0 = all the same.", d.speedVary, 0., 1., 0., 1.);
    num("gravity", "gravity", "Pulls them down (pixels per frame, more every frame). Below 0: they rise.", d.gravity, -1., 2., -1e6, 1e6);
    num("drag", "air drag", "Slows them down. 0.03 = light, 0.2 = they stop soon.", d.drag, 0., 0.3, 0., 10.);
    pair(desc, page, "wind", "wind", "Pixels per frame. Can be animated: gusts.", 20.)->setParent(*g);
    num("turbulence", "turbulence", "How far the air pushes them around (pixels).", d.turbulence, 0., 200., 0., 1e6);
    num("turbulenceSize", "turbulence size", "Size of the swirls (pixels).", d.turbulenceSize, 10., 1000., 0.01, 1e6);
    num("turbulenceSpeed", "turbulence speed", "How fast the swirls change.", d.turbulenceSpeed, 0., 0.1, 0., 10.);
    num("parallax", "parallax", "Whole frame: far ones are smaller and slower. 0 = all at the same distance.", 0.6, 0., 2., 0., 100.);

    g = group(desc, page, "lifeGroup", "life", false);
    num("life", "life", "Frames that a particle lives.", d.life, 1., 200., 1., 1e5);
    num("lifeVary", "life variation", "0 = all the same.", d.lifeVary, 0., 1., 0., 1.);
    num("start", "first frame", "Frame of the first particle.", 1., 1., 200., -1e6, 1e6);
    APFXOfx::defineBool(desc, page, "before", "already going", "They were there before the first frame.", true)->setParent(*g);
    {
        IntParamDescriptor* p = desc.defineIntParam("burst");
        p->setLabel("burst");
        p->setHint("That many at once at the first frame: hits, explosions. Set the amount to 0 for only the burst.");
        p->setDefault(0);
        p->setRange(0, 1000000);
        p->setDisplayRange(0, 1000);
        p->setParent(*g);
        page->addChild(*p);
    }
    num("fadeIn", "fade in", "Part of the life.", d.fadeIn, 0., 1., 0., 1.);
    num("fadeOut", "fade out", "Part of the life.", d.fadeOut, 0., 1., 0., 1.);
    num("sizeEnd", "size at the end", "Times the size at birth. Smoke grows, sparks shrink.", d.sizeEnd, 0., 5., 0., 1000.);

    g = group(desc, page, "lookGroup", "look", true);
    choice(desc, page, "shape", "shape", "image: the image input.", { "soft dot", "disc", "bokeh", "flake", "smoke", "debris", "image" })->setParent(*g);
    const char* cn[2][3] = { { "colour", "colour", "Linear. Above 1 = bright enough to glow." }, { "colourEnd", "colour at the end", "It changes to this one along the life." } };
    for (int i = 0; i < 2; ++i) {
        RGBParamDescriptor* p = desc.defineRGBParam(cn[i][0]);
        p->setLabel(cn[i][1]);
        p->setHint(cn[i][2]);
        p->setDefault(d.colour[0], d.colour[1], d.colour[2]);
        p->setParent(*g);
        page->addChild(*p);
    }
    num("colourVary", "brightness variation", "0 = all the same.", d.colourVary, 0., 1., 0., 1.);
    num("glow", "glow", "0 = they cover what is behind them (ash, snow). 1 = they only add light (sparks).", d.glow, 0., 1., 0., 1.);
    num("flicker", "flicker", "", d.flicker, 0., 1., 0., 1.);
    num("spin", "spin", "Degrees per frame, at most.", d.spin, 0., 45., 0., 1e5);
    num("defocus", "defocus", "Out of focus blur (pixels). Whole frame: grows with the distance from the focus.", d.defocus * 20., 0., 60., 0., 1e5);
    num("focus", "focus", "Whole frame: what is sharp. 0 = near, 1 = far.", 0., 0., 1., 0., 1.);
    num("shutter", "motion blur", "How long the shutter is open, in frames. 0.5 = 180 degrees.", 0.5, 0., 2., 0., 100.);
    num("streak", "streak", "Makes them longer the way they fly (frames), without getting weaker: rain, sparks.", d.streak, 0., 2., 0., 100.);
    {
        IntParamDescriptor* p = desc.defineIntParam("seed");
        p->setLabel("seed");
        p->setHint("Another number, other particles.");
        p->setDefault(1);
        p->setRange(0, 1000000);
        p->setDisplayRange(0, 100);
        page->addChild(*p);
    }
    APFXOfx::defineMaskMix(desc, page);
}

ImageEffect*
APFXParticles2DFactory::createInstance(OfxImageEffectHandle h, ContextEnum)
{
    return new APFXParticles2DPlugin(h);
}
} // anon namespace

static APFXParticles2DFactory apfxParticles2DFactory(kPluginIdentifier, 1, 0);
mRegisterPluginFactoryInstance(apfxParticles2DFactory)
