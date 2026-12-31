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

#include <array>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <set>

#include "ofxNatron.h"
#include "nuke/fnOfxExtensions.h"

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
        _solid = fetchClip("Collide");
        for (int i = 0; i < P::kSprites; ++i) { _image[i] = fetchClip(numbered("Image", i)); }
        _preset = fetchChoiceParam("preset");
        _from = fetchChoiceParam("from");
        _point = fetchDouble2DParam("point");
        _area = fetchDoubleParam("area");
        _move = fetchDouble2DParam("move");
        const char* names[eCount] = { "amount", "life", "angle", "spread", "speed", "gravity", "drag", "turbulence", "turbulenceSize", "turbulenceSpeed", "size", "width", "height", "opacity",
                                      "hue", "saturation", "value", "flicker", "rotation", "spin", "glow", "streak", "shutter", "parallax", "defocus", "focus", "start", "rampFrames",
                                      "groundHeight", "bounce", "friction", "share", "splash", "splashSpeed", "splashSize", "splashLife", "splashGravity" };
        const char* spans[eSpans] = { "sizeRandom", "widthRandom", "heightRandom", "opacityRandom", "lifeRandom", "speedRandom", "turbulenceRandom", "rotationRandom", "spinRandom", "hueRandom",
                                      "saturationRandom", "valueRandom" };
        for (int i = 0; i < eSpans; ++i) { _span[i] = fetchDouble2DParam(spans[i]); }
        for (int i = 0; i < P::kSprites; ++i) { _weight[i] = fetchDoubleParam(numbered("weight", i)); }
        _offset = fetchDouble2DParam("offset");
        _offsetRandom = fetchDouble2DParam("offsetRandom");
        _pivot = fetchDouble2DParam("pivot");
        _align = fetchBooleanParam("align");
        _flipH = fetchBooleanParam("flipH");
        _flipV = fetchBooleanParam("flipV");
        _play = fetchChoiceParam("play");
        _firstImage = fetchIntParam("firstImage");
        _lastImage = fetchIntParam("lastImage");
        _loop = fetchBooleanParam("loop");
        _rampOf = fetchChoiceParam("rampOf");
        _rampShape = fetchChoiceParam("rampShape");
        _rampLife = fetchParametricParam("rampLife");
        _rampAge = fetchParametricParam("rampAge");
        for (int i = 0; i < P::ePasses; ++i) { _pass[i] = fetchBooleanParam(P::passKind(i).name); }
        for (int i = 0; i < eCount; ++i) { _d[i] = fetchDoubleParam(names[i]); }
        _wind = fetchDouble2DParam("wind");
        _shape = fetchChoiceParam("shape");
        _collide = fetchChoiceParam("collide");
        _hit = fetchChoiceParam("onHit");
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
    enum Number { eAmount = 0, eLife, eAngle, eSpread, eSpeed, eGravity, eDrag, eTurbulence, eTurbulenceSize, eTurbulenceSpeed, eSize, eWidth, eHeight, eOpacity, eHue, eSaturation, eValue,
                  eFlicker, eRotation, eSpin, eGlow, eStreak, eShutter, eParallax, eDefocus, eFocus, eStart, eRampFrames, eGround, eBounce, eFriction, eShare, eSplash, eSplashSpeed, eSplashSize,
                  eSplashLife, eSplashGravity, eCount };
    enum Spans { eSizeSpan = 0, eWidthSpan, eHeightSpan, eOpacitySpan, eLifeSpan, eSpeedSpan, eTurbulenceSpan, eRotationSpan, eSpinSpan, eHueSpan, eSaturationSpan, eValueSpan, eSpans };

    static std::string numbered(const char* n, int i) { return std::string(n) + (char)('1' + i); }
    P::Span span(Spans s, double t) const
    {
        P::Span r;
        _span[s]->getValueAtTime(t, r.lo, r.hi);

        return r;
    }
    bool images() const
    {
        for (int i = 0; i < P::kSprites; ++i) { if ( _image[i]->isConnected() ) { return true; } }

        return false;
    }

    static void setCurve(ParametricParam* c, int ramp, P::Points p)
    {
        if ( p.empty() ) { p = P::readyRamp(0, ramp); }
        c->deleteControlPoint(ramp);
        for (size_t i = 0; i < p.size(); ++i) { c->addControlPoint(ramp, 0., p[i].first, p[i].second, false); }
    }

    double at(Number n, double t) const { return _d[n]->getValueAtTime(t); }

    void refresh()
    {
        const int from = _from->getValue();
        const bool frame = from == eFromFrame;
        _point->setEnabled(from == eFromPoint);
        _area->setEnabled(from == eFromPoint);
        _d[eGravity]->setEnabled(!frame);
        _d[eDrag]->setEnabled(!frame);
        _burst->setEnabled(!frame);
        _offset->setEnabled(!frame);
        _offsetRandom->setEnabled(!frame);
        _d[eParallax]->setEnabled(frame);
        _d[eFocus]->setEnabled(frame);
        const bool image = _shape->getValue() == P::eImage, film = image && (_play->getValue() != P::ePlayNow);
        for (int i = 0; i < P::kSprites; ++i) { _weight[i]->setEnabled(image); }
        _play->setEnabled(image);
        _firstImage->setEnabled(film);
        _lastImage->setEnabled(film);
        _loop->setEnabled(film && (_play->getValue() != P::ePlayStill));
        const int with = _collide->getValue(), how = _hit->getValue();
        const bool splash = with && (_d[eSplash]->getValue() > 0.);
        _hit->setEnabled(with != 0);
        _d[eGround]->setEnabled(with & 1);
        _d[eBounce]->setEnabled( with && (how == P::eHitBounce) );
        _d[eFriction]->setEnabled( with && ( (how == P::eHitBounce) || (how == P::eHitSlide) ) );
        _d[eShare]->setEnabled(with != 0);
        _d[eSplash]->setEnabled(with != 0);
        for (int i = eSplashSpeed; i <= eSplashGravity; ++i) { _d[i]->setEnabled(splash); }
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
        const std::pair<Number, double> v[] = { { eAmount, p.amount }, { eLife, p.life }, { eAngle, std::atan2(p.direction[1], p.direction[0]) * 360. / P::kPi2 }, { eSpread, p.spread },
                                                { eSpeed, p.speed * k }, { eGravity, p.gravity * k }, { eDrag, p.drag }, { eTurbulence, p.turbulence * k }, { eTurbulenceSize, p.turbulenceSize * k },
                                                { eTurbulenceSpeed, p.turbulenceSpeed }, { eSize, p.size * k }, { eWidth, 1. }, { eHeight, 1. }, { eOpacity, p.opacity }, { eHue, 0. }, { eSaturation, 1. },
                                                { eValue, 1. }, { eFlicker, p.flicker }, { eRotation, 0. }, { eSpin, p.spin }, { eGlow, p.glow }, { eStreak, p.streak },
                                                { eParallax, p.from == 0 ? 0.6 : 0. }, { eDefocus, p.defocus * 20. * k } };
        for (size_t q = 0; q < sizeof(v) / sizeof(v[0]); ++q) { _d[v[q].first]->setValue(v[q].second); }
        const std::pair<Spans, P::Span> r[] = { { eSizeSpan, P::Span(1. - p.sizeVary, 1. + p.sizeVary) }, { eWidthSpan, P::Span() }, { eHeightSpan, P::Span() }, { eOpacitySpan, P::Span() },
                                                { eLifeSpan, P::Span(1. - p.lifeVary, 1. + p.lifeVary) }, { eSpeedSpan, P::Span(1. - p.speedVary, 1. + p.speedVary) }, { eTurbulenceSpan, P::Span() },
                                                { eRotationSpan, P::Span(0., 360.) }, { eSpinSpan, P::Span(-1., 1.) }, { eHueSpan, P::Span(0., 0.) }, { eSaturationSpan, P::Span() },
                                                { eValueSpan, P::Span(1. - p.colourVary, 1. + p.colourVary) } };
        for (size_t q = 0; q < sizeof(r) / sizeof(r[0]); ++q) { _span[r[q].first]->setValue(r[q].second.lo, r[q].second.hi); }
        for (int q = 0; q < P::eRamps; ++q) {
            setCurve( _rampLife, q, P::presetRamp(p, q) );
            setCurve( _rampAge, q, P::Points() );
        }
        _wind->setValue(0., 0.);
        _area->setValue(p.area * k);
        if ( !images() ) {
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
        } else if ( (n == "from") || (n == "shape") || (n == "play") || (n == "collide") || (n == "onHit") || (n == "splash") ) {
            if ( (n == "from") && (args.reason == eChangeUserEdit) && (_from->getValue() != eFromFrame) ) {
                // they are born and die now: softly, when nothing else was set
                bool flat = true;
                for (int i = 0; i <= 8; ++i) { flat = flat && (_rampLife->getValue(P::eRampOpacity, 0., i / 8.) == 1.); }
                if (flat) { setCurve( _rampLife, P::eRampOpacity, P::readyRamp(4, P::eRampOpacity) ); }
            }
            refresh();
        } else if (n == "rampSet") {
            setCurve( _rampLife, _rampOf->getValue(), P::readyRamp(_rampShape->getValue(), _rampOf->getValue()) );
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
        } else if (n == "Collide") {
            _collide->setValue( _solid->isConnected() ? _collide->getValue() | 2 : _collide->getValue() & 1 );
            refresh();
        } else if (n.compare(0, 5, "Image") == 0) {
            _shape->setValue(images() ? (int)P::eImage : (int)P::eSoft);
            refresh();
        }
    }

    double longest(double t) const { const P::Span l = span(eLifeSpan, t); return std::max( 0.01, std::max(l.lo, l.hi) ); }

    // frames at which the matte is looked at: at most 16 in a life
    double matteStep(double t) const { return std::max( 1., std::ceil( std::max(1., at(eLife, t)) * longest(t) / 16. ) ); }

    // ---- what they hit
    int collideWith(double t) const { const int c = _collide->getValueAtTime(t); return _solid->isConnected() ? c : c & 1; }
    P::Splash splashOf(double t) const
    {
        P::Splash s;
        s.amount = collideWith(t) ? std::max( 0., at(eSplash, t) ) : 0.;
        s.speed = at(eSplashSpeed, t);
        s.size = at(eSplashSize, t);
        s.life = at(eSplashLife, t);
        s.gravity = at(eSplashGravity, t);

        return s;
    }
    // frames at which the collide matte is looked at: from the oldest birth that matters to one after now, about 30
    void solidFrames(double t, std::vector<double>* f, double* step) const
    {
        double a = std::floor( t - std::max( 1., at(eLife, t) ) * longest(t) - splashOf(t).longest() );
        if ( (_from->getValueAtTime(t) != eFromFrame) && !_before->getValueAtTime(t) ) { a = std::max( a, std::floor( std::min( t, at(eStart, t) ) ) ); }
        const double s = *step = std::max( 1., std::ceil( (t + 1. - a) / 30. ) );
        for (double x = std::floor(a / s) * s; ; x += s) {
            f->push_back(x);
            if (x >= t + 1.) {
                break;
            }
        }
    }
    bool usesMatte() const { const int f = _from->getValue(); return ( (f == eFromMatte) || (f == eFromEdges) ) && _matte->isConnected(); }

    void getFramesNeeded(const FramesNeededArguments& args, FramesNeededSetter& frames) OVERRIDE FINAL
    {
        const double t = args.time;
        const OfxRangeD one = { t, t };
        if ( _src->isConnected() ) { frames.setFramesNeeded(*_src, one); }
        if ( images() && (_shape->getValue() == P::eImage) ) {
            std::set<std::pair<int, int> > used;
            if (_play->getValue() == P::ePlayNow) {
                for (int i = 0; i < P::kSprites; ++i) { if ( _image[i]->isConnected() ) { frames.setFramesNeeded(*_image[i], one); } }
            } else {
                imagesUsed(t, &used);
                for (std::set<std::pair<int, int> >::const_iterator i = used.begin(); i != used.end(); ++i) {
                    const OfxRangeD r = { (double)i->second, (double)i->second };
                    frames.setFramesNeeded(*_image[i->first], r);
                }
            }
        }
        if ( _matte->isConnected() ) {
            if ( !usesMatte() ) {
                frames.setFramesNeeded(*_matte, one);
            } else {
                const double s = matteStep(t), life = std::max( 1., at(eLife, t) ) * longest(t) + splashOf(t).longest();
                double a = std::floor( std::floor(t - life) / s ) * s;
                if ( !_before->getValueAtTime(t) ) { a = std::max( a, std::floor( std::floor( at(eStart, t) ) / s ) * s ); }
                for (double f = std::min( a, std::floor(t / s) * s ); f <= t; f += s) {
                    const OfxRangeD r = { f, f };
                    frames.setFramesNeeded(*_matte, r);
                }
            }
        }
        if ( _solid->isConnected() ) {
            if ( !(collideWith(t) & 2) ) {
                frames.setFramesNeeded(*_solid, one);
            } else {
                std::vector<double> f;
                double step;
                solidFrames(t, &f, &step);
                for (size_t i = 0; i < f.size(); ++i) {
                    const OfxRangeD r = { f[i], f[i] };
                    frames.setFramesNeeded(*_solid, r);
                }
            }
        }
    }

    void getRegionsOfInterest(const RegionsOfInterestArguments& args, RegionOfInterestSetter& rois) OVERRIDE FINAL
    {
        if ( _src->isConnected() ) { rois.setRegionOfInterest(*_src, args.regionOfInterest); }
        if ( _matte->isConnected() ) { rois.setRegionOfInterest( *_matte, _matte->getRegionOfDefinition(args.time) ); }
        if ( _solid->isConnected() ) { rois.setRegionOfInterest( *_solid, _solid->getRegionOfDefinition(args.time) ); }
        for (int i = 0; i < P::kSprites; ++i) { if ( _image[i]->isConnected() ) { rois.setRegionOfInterest( *_image[i], _image[i]->getRegionOfDefinition(args.time) ); } }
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

#ifdef OFX_EXTENSIONS_NUKE
    static std::string planeOf(int pass, int part)
    {
        const P::PassKind& k = P::passKind(pass);
        const std::string n = P::passPlane(pass, part);
        std::string r = std::string(kNatronOfxImageComponentsPlaneName) + n + kNatronOfxImageComponentsPlaneLabel + n;
        for (int c = 0; c < k.channels; ++c) { r += std::string(kNatronOfxImageComponentsPlaneChannel) + k.channel[c]; }

        return r;
    }

    OfxStatus getClipComponents(const ClipComponentsArguments& args, ClipComponentsSetter& cs) OVERRIDE FINAL
    {
        cs.addClipPlane(*_dst, kFnOfxImagePlaneColour);
        for (int i = 0; i < P::ePasses; ++i) {
            for (int k = 0; _pass[i]->getValue() && (k < P::passParts(i)); ++k) { cs.addClipPlane( *_dst, planeOf(i, k) ); }
        }
        cs.addClipPlane(*_src, kFnOfxImagePlaneColour);
        cs.addClipPlane(*_matte, kFnOfxImagePlaneColour);
        cs.addClipPlane(*_solid, kFnOfxImagePlaneColour);
        for (int i = 0; i < P::kSprites; ++i) { cs.addClipPlane(*_image[i], kFnOfxImagePlaneColour); }
        if (_std.maskClip) { cs.addClipPlane(*_std.maskClip, kFnOfxImagePlaneColour); }
        cs.setPassThroughClip(_src, args.time, args.view);

        return kOfxStatOK;
    }
#endif

    // how they look, live and are born
    struct Rules { P::Look look; P::Ramps ramps; P::Emission born; int from; bool lives; };

    void rules(double t, Rules* r)
    {
        P::Look& l = r->look;
        l.shape = _shape->getValueAtTime(t);
        if ( (l.shape == P::eImage) && !images() ) { l.shape = P::eSoft; }
        l.size = at(eSize, t);
        l.sizeRandom = span(eSizeSpan, t);
        l.width = at(eWidth, t);
        l.height = at(eHeight, t);
        l.widthRandom = span(eWidthSpan, t);
        l.heightRandom = span(eHeightSpan, t);
        l.opacity = at(eOpacity, t);
        l.opacityRandom = span(eOpacitySpan, t);
        _colour->getValueAtTime(t, l.colour[0], l.colour[1], l.colour[2]);
        _colourEnd->getValueAtTime(t, l.colourEnd[0], l.colourEnd[1], l.colourEnd[2]);
        l.hue = at(eHue, t);
        l.hueRandom = span(eHueSpan, t);
        l.saturation = at(eSaturation, t);
        l.saturationRandom = span(eSaturationSpan, t);
        l.value = at(eValue, t);
        l.valueRandom = span(eValueSpan, t);
        l.flicker = at(eFlicker, t);
        l.rotation = at(eRotation, t);
        l.rotationRandom = span(eRotationSpan, t);
        l.spin = at(eSpin, t);
        l.spinRandom = span(eSpinSpan, t);
        l.flipH = _flipH->getValueAtTime(t);
        l.flipV = _flipV->getValueAtTime(t);
        l.glow = std::max( 0., std::min( 1., at(eGlow, t) ) );
        for (int i = 0; i < P::kSprites; ++i) { l.weight[i] = _image[i]->isConnected() ? _weight[i]->getValueAtTime(t) : 0.; }
        l.play = _play->getValueAtTime(t);
        l.first = _firstImage->getValueAtTime(t);
        l.last = _lastImage->getValueAtTime(t);
        l.loop = _loop->getValueAtTime(t);
        for (int i = 0; i < P::eRamps; ++i) {
            r->ramps.set( false, i, [&](double x) { return _rampLife->getValue(i, t, x); } );
            r->ramps.set( true, i, [&](double x) { return _rampAge->getValue(i, t, x); } );
        }
        r->ramps.ageSpan = std::max( 1., at(eRampFrames, t) );
        P::Emission& e = r->born;
        e.amount = [this](double f) { return at(eAmount, f); };
        e.life = std::max( 1., at(eLife, t) );
        e.lifeRandom = span(eLifeSpan, t);
        e.start = at(eStart, t);
        e.before = _before->getValueAtTime(t);
        e.burst = _burst->getValueAtTime(t);
        e.seed = _seed->getValueAtTime(t);
        r->from = _from->getValueAtTime(t);
        double c[3] = { l.colour[0] - l.colourEnd[0], l.colour[1] - l.colourEnd[1], l.colour[2] - l.colourEnd[2] };
        r->lives = r->ramps.any() || (c[0] != 0.) || (c[1] != 0.) || (c[2] != 0.) || ( (l.shape == P::eImage) && (l.play == P::ePlayBirth) ) || collideWith(t);
    }

    static P::Seen seen(const Rules& r, const P::Birth& b, double t)
    {
        return P::lookAt( r.look, r.ramps, (t - b.time) / b.life, t - b.time, b.life, -1., t, P::Rng(r.born.seed, b.frame, (long long)b.index + 200000000LL) );
    }
    // whole frame: number i. born: the lives of a particle look different
    static P::Seen seen(const Rules& r, int i, double t, P::Cycle* c)
    {
        if (r.lives) {
            *c = P::cycleOf(r.born, i, t);

            return P::lookAt( r.look, r.ramps, c->u, c->age, c->life, -1., t, P::Rng(r.born.seed, i, 777 + 1000 * c->number) );
        }
        c->age = t + P::Rng(r.born.seed, i, 556).next() * 1000.;
        c->life = 1.;
        c->u = -1.;
        c->number = 0;

        return P::lookAt( r.look, r.ramps, -1., c->age, 1., -1., t, P::Rng(r.born.seed, i, 777) );
    }

    // the picture of a particle that is gone, for its drops
    static P::Seen last(const Rules& r, const P::Birth& b, double t) { return seen( r, b, std::min(t, b.time + b.life * 0.999) ); }
    static P::Seen last(const Rules& r, int i, double t, const P::Cycle& c)
    {
        return P::lookAt( r.look, r.ramps, 0.999, c.life * 0.999, c.life, -1., t, P::Rng(r.born.seed, i, 777 + 1000 * c.number) );
    }
    static P::Cycle lifeBefore(P::Cycle c)
    {
        c.number -= 1;
        c.age += c.life;
        c.u = 1.;

        return c;
    }

    int howMany(double t) const { return (int)std::min( 2e6, std::max( 0., at(eAmount, t) ) ); }

    // images and their frames that are seen at a time
    void imagesUsed(double t, std::set<std::pair<int, int> >* used)
    {
        Rules r;
        rules(t, &r);
        const double after = splashOf(t).longest();
        if (r.from == eFromFrame) {
            const int n = howMany(t);
            for (int i = 0; i < n; ++i) {
                P::Cycle c;
                const P::Seen s = seen(r, i, t, &c);
                if (s.sprite >= 0) { used->insert( std::make_pair(s.sprite, s.frame) ); }
                if (c.age < after) {
                    const P::Seen o = last( r, i, t, lifeBefore(c) );
                    if (o.sprite >= 0) { used->insert( std::make_pair(o.sprite, o.frame) ); }
                }
            }
        } else {
            const std::vector<P::Birth> all = P::births(r.born, t, after);
            for (size_t i = 0; i < all.size(); ++i) {
                const P::Seen s = last(r, all[i], t);
                if (s.sprite >= 0) { used->insert( std::make_pair(s.sprite, s.frame) ); }
            }
        }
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

    // the collide matte at a frame, as distance to its edge. Null: no picture there
    P::DistancePtr solidAt(double f, double scale)
    {
        std::unique_ptr<Image> img( _solid->fetchImage(f) );
        if ( !img || (img->getPixelDepth() != eBitDepthFloat) ) {
            return P::DistancePtr();
        }
        const OfxRectI b = img->getBounds();
        const int W = b.x2 - b.x1, H = b.y2 - b.y1, nc = img->getPixelComponentCount(), ch = nc == 4 ? 3 : 0;
        if ( (W < 1) || (H < 1) ) {
            return P::DistancePtr();
        }
        const int step = std::max( 1, (int)std::ceil(std::max(W, H) / 640.) );
        std::shared_ptr<P::Distance> d(new P::Distance);
        // one empty cell around it: outside of the picture there is nothing
        d->w = (W + step - 1) / step;
        d->h = (H + step - 1) / step;
        d->cell = step / scale;
        d->x0 = b.x1 / scale + 0.5 * d->cell;
        d->y0 = b.y1 / scale + 0.5 * d->cell;
        std::vector<float> m( (size_t)d->w * d->h, 0.f );
        for (int y = 0; y < H; ++y) {
            const float* p = (const float*)img->getPixelAddress(b.x1, b.y1 + y);
            float* o = &m[(size_t)(y / step) * d->w];
            for (int x = 0; p && x < W; ++x) { const float v = p[x * nc + ch]; o[x / step] += v > 0.f ? (v < 1.f ? v : 1.f) : 0.f; }
        }
        P::U64 key = 1469598103934665603ULL;
        for (int y = 0; y < d->h; ++y) {
            for (int x = 0; x < d->w; ++x) {
                float& v = m[(size_t)y * d->w + x];
                v /= (float)( std::min( step, W - x * step ) * std::min( step, H - y * step ) );
                unsigned bits;
                std::memcpy( &bits, &v, sizeof(bits) );
                key = (key ^ bits) * 1099511628211ULL;
            }
        }
        const double at_[5] = { d->x0, d->y0, d->cell, (double)d->w, (double)d->h };
        for (int i = 0; i < 5; ++i) {
            P::U64 bits;
            std::memcpy( &bits, &at_[i], sizeof(bits) );
            key = P::mixBits(key ^ bits);
        }
        {
            std::lock_guard<std::mutex> l(_solidMutex);
            for (std::list<std::pair<P::U64, P::DistancePtr> >::iterator i = _solids.begin(); i != _solids.end(); ++i) {
                if (i->first == key) {
                    _solids.splice(_solids.begin(), _solids, i);

                    return _solids.front().second;
                }
            }
        }
        d->make(m);
        std::lock_guard<std::mutex> l(_solidMutex);
        _solids.push_front( std::make_pair(key, d) );
        if (_solids.size() > 80) { _solids.pop_back(); }

        return d;
    }

    // everything they can hit around t. false: stopped
    bool wallsAt(double t, double scale, const APFXOps::ParallelFor& pf, P::FlatWalls* w)
    {
        const int with = collideWith(t);
        w->ground = with & 1;
        w->height = at(eGround, t);
        std::vector<double> f;
        solidFrames(t, &f, &w->step);
        w->first = f[0];
        w->movedFrom = f[0] - 1.;
        for (double x = w->movedFrom; x <= f.back() + 1.; x += 1.) {
            std::array<double, 2> m = { { 0., 0. } };
            _move->getValueAtTime(x, m[0], m[1]);
            w->moved.push_back(m);
        }
        if ( !(with & 2) ) {
            return true;
        }
        P::DistancePtr some;
        for (size_t i = 0; i < f.size(); ++i) {
            if ( abort() ) {
                return false;
            }
            w->frames.push_back( solidAt(f[i], scale) );
            if ( !some && w->frames.back() ) { some = w->frames.back(); }
        }
        if (!some) {
            w->frames.clear();

            return true;
        }
        // frames without a picture: like the one before
        for (size_t i = 0; i < f.size(); ++i) { if (w->frames[i]) { some = w->frames[i]; } else { w->frames[i] = some; } }
        w->ways.assign( f.size() - 1, P::Ways() );
        pf([&](int a, int b) {
            for (int i = a; i < b; ++i) {
                const P::DistancePtr &p = w->frames[i], &q = w->frames[i + 1];
                if (p == q) {
                    continue;
                }
                bool found = false;
                {
                    std::lock_guard<std::mutex> l(_solidMutex);
                    for (std::list<Drift>::const_iterator k = _drifts.begin(); !found && k != _drifts.end(); ++k) {
                        if ( (k->a == p) && (k->b == q) ) { w->ways[i] = k->ways; found = true; }
                    }
                }
                if (found) {
                    continue;
                }
                w->ways[i] = P::waysOf(*p, *q);
                std::lock_guard<std::mutex> l(_solidMutex);
                const Drift k = { p, q, w->ways[i] };
                _drifts.push_front(k);
                if (_drifts.size() > 80) { _drifts.pop_back(); }
            }
        }, (int)f.size() - 1);

        return true;
    }

    // one that can hit something: known before it flies
    struct Flying
    {
        double p[3], v[3], birth, until, life, turb;    // until: now, or its end
        double part;                                    // of the move of the plate (parallax)
        double small_, depth, appear;
        long long key;                                  // for its drops
        float id;
        P::Seen look, end;                              // now, and for its drops
        bool drawn, copy, around;
        double free_[2];                                // around: where it would be now
    };

    typedef std::function<void (const double*, const double*, const P::Seen&, double, double, P::Info&)> Add;

    // follows them from their birth, and adds them and their drops
    void fly(const P::Air& air, const P::Ramps& ramps, const P::FlatWalls& walls, const P::Splash& splash, const std::vector<Flying>& all, double t, int seed, double w, double h, double cx, double cy,
             const APFXOps::ParallelFor& pf, const Add& add)
    {
        if ( all.empty() ) {
            return;
        }
        const int how = _hit->getValueAtTime(t);
        const double bounce = at(eBounce, t), friction = at(eFriction, t);
        struct Done { P::Body b; double at[2]; std::vector<P::Drop> drops; };
        std::vector<Done> done( all.size() );
        const int part = 64;
        pf([&](int ja, int jb) {
            for (int i = ja * part; i < std::min( (int)all.size(), jb * part ); ++i) {
                const Flying& f = all[i];
                double zero[2];
                walls.move(f.birth, zero);
                const P::FlatView view(walls, f.part, zero[0], zero[1]);
                P::Air calm = air;
                P::Flight z;
                z.air = &calm;
                z.ramps = &ramps;
                z.walls = &view;
                z.how = how;
                z.bounce = bounce;
                z.friction = friction;
                z.windPart = f.part;
                if (f.around) {
                    calm.gravity = calm.drag = 0.;
                    z.home = 0.12;
                }
                Done& o = done[i];
                o.b = z.fly(f.p, f.v, f.birth, f.until, f.life, f.turb);
                P::Splash far_ = splash;
                far_.speed *= f.small_;
                far_.gravity *= f.small_;
                P::splash(far_, o.b, &view, t, seed, f.key, true, &o.drops);
                view.shift(t, o.at);
            }
        }, ( (int)all.size() + part - 1 ) / part);
        const auto side = [&](double x, double y) { return P::ease( std::min( ( 0.5 - std::fabs(x - cx) / w ) * w, ( 0.5 - std::fabs(y - cy) / h ) * h ) / (0.04 * h) ); };
        for (size_t i = 0; i < all.size(); ++i) {
            const Flying& f = all[i];
            const Done& o = done[i];
            for (size_t k = 0; k < o.drops.size(); ++k) {
                const P::Drop& d = o.drops[k];
                P::Seen s = f.end;
                s.size *= d.size;
                s.alpha *= d.alpha * f.appear;
                const double a[2] = { d.p[0] + o.at[0], d.p[1] + o.at[1] }, b[2] = { a[0] + d.v[0] * 0.5, a[1] + d.v[1] * 0.5 };
                if (s.alpha <= 0.) {
                    continue;
                }
                P::Info info;
                info.id = P::particleId(seed, 100, f.key, d.number);
                info.life = (float)(d.age / d.life);
                info.age = (float)d.age;
                add(a, b, s, f.small_, f.depth, info);
            }
            if ( !f.drawn || o.b.gone || (f.copy && !o.b.hit) ) {
                continue;
            }
            P::Seen s = f.look;
            const double a[2] = { o.b.p[0] + o.at[0], o.b.p[1] + o.at[1] }, b[2] = { a[0] + o.b.v[0] * 0.5, a[1] + o.b.v[1] * 0.5 };
            const double u = o.b.age / f.life;
            if (f.around) {
                // softly over the borders, also those of the place where it would be
                s.alpha *= f.appear * P::cycleFade(u) * side(a[0], a[1]) * ( o.b.hit ? 1. : side(f.free_[0], f.free_[1]) );
            }
            if (s.alpha <= 0.) {
                continue;
            }
            P::Info info;
            info.id = f.id;
            info.life = (float)u;
            info.age = (float)o.b.age;
            for (int k = 0; k < 2; ++k) { info.push[k] = (float)o.b.push[k]; }
            add(a, b, s, f.small_, f.depth, info);
        }
    }

    void render(const RenderArguments& args) OVERRIDE FINAL
    {
        // which pictures are asked for
        bool colour = true;
        std::vector<std::pair<int, int> > passes;
#ifdef OFX_EXTENSIONS_NUKE
        colour = args.planes.empty();
        for (std::list<std::string>::const_iterator p = args.planes.begin(); p != args.planes.end(); ++p) {
            colour = colour || (*p == kFnOfxImagePlaneColour);
            for (int i = 0; i < P::ePasses; ++i) { for (int k = 0; k < P::passParts(i); ++k) { if ( *p == planeOf(i, k) ) { passes.push_back( std::make_pair(i, k) ); } } }
        }
#endif
        std::unique_ptr<Image> dst( colour ? _dst->fetchImage(args.time) : NULL );
        if (colour && !dst) {
            throwSuiteStatusException(kOfxStatFailed);

            return;
        }
        const double t = args.time, scale = args.renderScale.x;
        const OfxRectI win = args.renderWindow;
        const int W = win.x2 - win.x1, H = win.y2 - win.y1;
        const APFXOps::ParallelFor pf = APFXOfx::hostParallelFor();
        const bool over = (_output->getValueAtTime(t) == eOutOver) && _src->isConnected();
        Plane src(W, H, 4, 0.f), res(W, H, 4, 0.f);
        if ( colour && _src->isConnected() ) {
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
        Rules rule;
        rules(t, &rule);
        const P::Look& look_ = rule.look;
        const P::Ramps& ramps = rule.ramps;
        const P::Span turbulent = span(eTurbulenceSpan, t);
        const int from = rule.from, seed = rule.born.seed;
        const double shut = std::max( 0., at(eShutter, t) ), streak = std::max( 0., at(eStreak, t) ), open = shut + streak, blur = std::max( 0., at(eDefocus, t) ), focus = at(eFocus, t);
        const double start = at(eStart, t);
        const bool before = rule.born.before, align = _align->getValueAtTime(t), stretched = look_.stretched() || ramps.on(P::eRampWidth) || ramps.on(P::eRampHeight);
        const OfxRectD full = frame();
        const P::Splash splash = splashOf(t);
        const double fw = full.x2 - full.x1, fh = full.y2 - full.y1;
        double mx, my;
        _move->getValueAtTime(t, mx, my);
        {
            const double life = 2. * std::max( 1., at(eLife, t) ) * longest(t) + splash.longest() + 2.;
            air.wind.make( from == eFromFrame ? start : t - life, t, [this](double f, double* w) { _wind->getValueAtTime(f, w[0], w[1]); w[2] = 0.; } );
        }
        // when they leave
        const auto velocity = [&](P::Rng& r, double f, double* v) {
            const double angle = at(eAngle, f) * P::kPi2 / 360., spread = at(eSpread, f) * P::kPi2 / 360.;
            const double a = angle + r.both() * spread, s = at(eSpeed, f) * span(eSpeedSpan, f).at( r.next() );
            v[0] = std::cos(a) * s;
            v[1] = std::sin(a) * s;
            v[2] = 0.;
        };
        // what they hit
        const int with = collideWith(t);
        P::FlatWalls walls;
        const double share = std::max( 0., std::min( 1., at(eShare, t) ) );
        if ( with && !wallsAt(t, scale, pf, &walls) ) {
            return;
        }
        std::vector<Flying> flying;
        P::Drawing drawing;
        std::vector<P::Dot>& dots = drawing.dots;
        {
            double px, py;
            _pivot->getValueAtTime(t, px, py);
            drawing.pivot[0] = (float)px;
            drawing.pivot[1] = (float)py;
        }
        // pictures: image and its frame -> place in the list. A soft dot that is stretched is a picture too
        std::map<std::pair<int, int>, int> places;
        double largest = 0.;
        const bool shaped = (look_.shape != P::eImage) && ( (look_.shape != P::eSoft) || stretched || (drawing.pivot[0] != 0.f) || (drawing.pivot[1] != 0.f) );
        if (shaped) { drawing.sprites.push_back( P::spriteOf(look_.shape) ); }
        // a: where it is, b: half a frame later
        const auto add = [&](const double* a, const double* b, const P::Seen& s, double small_, double depth, P::Info& info) {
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
            if ( align && (way > 1e-9) ) { d.roll += (float)( std::atan2(b[1] - a[1], b[0] - a[0]) - P::kPi2 * 0.25 ); }
            d.variant = s.variant;
            d.depth = (float)depth;
            d.sx = (float)s.width;
            d.sy = (float)s.height;
            if ( !(d.alpha > 0.f) || !(d.r > 0.f) || (d.sx == 0.f) || (d.sy == 0.f) ) {
                return;
            }
            if (s.sprite >= 0) {
                const std::pair<int, int> key(s.sprite, s.frame);
                std::map<std::pair<int, int>, int>::iterator i = places.find(key);
                if ( i == places.end() ) { i = places.insert( std::make_pair( key, (int)places.size() ) ).first; }
                d.sprite = i->second;
                d.variant = 0;
                largest = std::max( largest, (double)d.r * std::max( std::fabs(d.sx), std::fabs(d.sy) ) );
                if (s.tinted) {
                    std::array<float, 9> m;
                    std::copy( s.tint, s.tint + 9, m.begin() );
                    d.tint = (int)drawing.tints.size();
                    drawing.tints.push_back(m);
                }
            } else if (shaped) {
                d.sprite = 0;
            }
            if ( !passes.empty() ) {
                info.speed = (float)way;
                info.motion[0] = (float)( (b[0] - a[0]) * 2. * scale );
                info.motion[1] = (float)( (b[1] - a[1]) * 2. * scale );
                info.size = (float)r;
                const double turn = d.roll * 360. / P::kPi2;
                info.rotation = (float)( turn - std::floor(turn / 360.) * 360. );
                info.random = (float)s.random;
                info.sprite = s.sprite + 1;
                d.info = (int)drawing.infos.size();
                drawing.infos.push_back(info);
            }
            dots.push_back(d);
        };
        if (from == eFromFrame) {
            // always there: what leaves the frame on one side comes back on the other
            const int n = howMany(t);
            const double parallax = std::max( 0., at(eParallax, t) ), life = std::max( 1., at(eLife, t) );
            const double edge = 0.04 * fh + 1.6 * std::fabs(air.turbulence) + 3. * std::fabs(look_.size * look_.sizeRandom.hi * std::max(look_.width, look_.height)) + 2. * blur;
            const double w = fw + 2. * edge, h = fh + 2. * edge, cx = (full.x1 + full.x2) * 0.5, cy = (full.y1 + full.y2) * 0.5;
            dots.reserve(n);
            const auto begin = [&](int i, const P::Cycle& c, const P::Seen& s, const P::Seen& end, bool drawn) {
                P::Rng g(seed, i, 555 + 1000 * c.number);
                const double p[3] = { g.next() * w, g.next() * h, g.next() * 1000. }, depth = g.next(), k = 1. / (1. + parallax * 3. * depth), box[2] = { w, h }, middle[2] = { cx, cy };
                Flying f;
                double v[3];
                velocity(g, start, v);
                f.appear = before ? 1. : P::ease( (t - start - g.next() * life) / 6. );
                f.birth = t - c.age;
                f.until = drawn ? t : f.birth + c.life;
                f.life = c.life;
                f.part = k;
                f.small_ = k;
                f.depth = depth;
                f.turb = turbulent.at( P::Rng(seed, i, 888 + 1000 * c.number).next() ) * k;
                f.look = s;
                f.end = end;
                f.drawn = drawn;
                f.around = true;
                double m0[2], m1[2], all[2], most = 0.;
                walls.move(f.birth, m0);
                walls.move(t, m1);
                const double go = ramps.way(P::eRampSpeed, c.age, c.life, 0.);
                const double now_[2] = { p[0] + (v[0] * go + air.wind(t, 0) + mx) * k, p[1] + (v[1] * go + air.wind(t, 1) + my) * k };
                int axis = 1;
                for (int e = 0; e < 2; ++e) {
                    f.free_[e] = P::wrapInto(now_[e], middle[e], box[e]);
                    all[e] = ( v[e] * go + air.wind(t, e) - air.wind(f.birth, e) + m1[e] - m0[e] ) * k;
                    f.p[e] = f.free_[e] - all[e];
                    f.v[e] = v[e] * k;
                    if (std::fabs(all[e]) / box[e] > most) { most = std::fabs(all[e]) / box[e]; axis = e; }
                }
                f.p[2] = p[2] * 0.01 * air.turbulenceSize;
                f.v[2] = 0.;
                // the ones that would be out of the frame by now can lie in it: the same one, one frame further
                const int copies = std::min( 6, (int)std::ceil(most) );
                for (int copy = 0; copy <= copies; ++copy) {
                    Flying o = f;
                    o.p[axis] += (all[axis] > 0. ? box[axis] : -box[axis]) * copy;
                    if (most > 0.) {
                        // under a roof, or in something: it would never have come here
                        const double far_[3] = { o.p[0] - all[0] / most * 2., o.p[1] - all[1] / most * 2., 0. };
                        P::Contact roof;
                        if ( P::FlatView(walls, k, m0[0], m0[1]).meets(far_, o.p, f.birth, f.birth, &roof) ) {
                            continue;
                        }
                    }
                    o.copy = copy > 0;
                    o.id = P::particleId(seed, copy, i, c.number);
                    o.key = (long long)( P::mixBits( ( (P::U64)i << 24 ) ^ (P::U64)c.number ^ ( (P::U64)copy << 60 ) ) >> 2 );
                    flying.push_back(o);
                }
            };
            for (int i = 0; i < n; ++i) {
                P::Cycle c;
                P::Seen s = seen(rule, i, t, &c);
                if ( with && (P::Rng(seed, i, 999 + 1000 * c.number).next() < share) ) {
                    begin(i, c, s, s, true);
                    if (c.age < splash.longest()) {
                        const P::Cycle o = lifeBefore(c);
                        const P::Seen z = last(rule, i, t, o);
                        begin(i, o, z, z, false);
                    }
                    continue;
                }
                P::Rng g(seed, i, 555 + 1000 * c.number);
                const double p[3] = { g.next() * w, g.next() * h, g.next() * 1000. }, depth = g.next(), k = 1. / (1. + parallax * 3. * depth);
                double v[3];
                velocity(g, start, v);
                double appear = 1.;
                if (!before) {
                    appear = P::ease( (t - start - g.next() * life) / 6. );
                }
                s.alpha *= appear * (rule.lives ? P::cycleFade(c.u) : 1.);
                const double push = air.turbulence * turbulent.at( P::Rng(seed, i, 888 + 1000 * c.number).next() ) * ramps.at(P::eRampTurbulence, std::max(0., c.u), c.age);
                P::Info info;
                if (s.alpha <= 0.) {
                    continue;
                }
                double q[2][3];
                double jump[2] = { 0., 0. };
                for (int e = 0; e < 2; ++e) {
                    const double T = t + e * 0.5;
                    const double go = rule.lives ? ramps.way(P::eRampSpeed, c.age + e * 0.5, c.life, 0.) : T;
                    const double x = p[0] + (v[0] * go + air.wind(T, 0) + mx) * k, y = p[1] + (v[1] * go + air.wind(T, 1) + my) * k;
                    if (e == 0) {
                        q[0][0] = P::wrapInto(x, cx, w);
                        q[0][1] = P::wrapInto(y, cy, h);
                        jump[0] = q[0][0] - x;
                        jump[1] = q[0][1] - y;
                    } else {
                        q[1][0] = x + jump[0];
                        q[1][1] = y + jump[1];
                    }
                    if (push != 0.) {
                        const double z = 1. / std::max(1e-6, air.turbulenceSize), a[3] = { q[e][0] * z, q[e][1] * z, p[2] * 0.01 };
                        double o[3];
                        P::swirl(a, T * air.turbulenceSpeed, o);
                        q[e][0] += o[0] * push * k;
                        q[e][1] += o[1] * push * k;
                        if (e == 0) { info.push[0] = (float)(o[0] * push * k); info.push[1] = (float)(o[1] * push * k); }
                    }
                }
                info.id = P::particleId(seed, 0, i, c.number);
                info.life = (float)std::max(0., c.u);
                info.age = (float)(rule.lives ? c.age : t - start);
                add(q[0], q[1], s, k, depth, info);
            }
            fly(air, ramps, walls, splash, flying, t, seed, w, h, cx, cy, pf, add);
            // far first
            std::sort( dots.begin(), dots.end(), [](const P::Dot& a, const P::Dot& b) { return a.depth > b.depth; } );
        } else {
            const std::vector<P::Birth> all = P::births( rule.born, t, splash.longest() );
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
            double shift[2], shake[2];
            _offset->getValueAtTime(t, shift[0], shift[1]);
            _offsetRandom->getValueAtTime(t, shake[0], shake[1]);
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
                P::Rng more(seed, b.frame, (long long)b.index + 300000000LL);
                const double turb = turbulent.at( more.next() );
                p[0] += shift[0] + shake[0] * more.both();
                p[1] += shift[1] + shake[1] * more.both();
                const bool dead = age >= b.life;
                if ( with && (more.next() < share) ) {
                    Flying f;
                    for (int k = 0; k < 3; ++k) { f.p[k] = p[k]; f.v[k] = v[k]; }
                    f.birth = b.time;
                    f.until = std::min(t, b.time + b.life);
                    f.life = b.life;
                    f.turb = turb;
                    f.part = f.small_ = f.appear = 1.;
                    f.depth = 0.;
                    f.end = last(rule, b, t);
                    f.look = f.end;
                    f.drawn = !dead;
                    f.copy = f.around = false;
                    f.free_[0] = f.free_[1] = 0.;
                    f.id = P::particleId(seed, 0, b.frame, b.index);
                    f.key = (long long)( P::mixBits( ( (P::U64)b.frame << 32 ) ^ (P::U64)(unsigned)b.index ) >> 2 );
                    flying.push_back(f);
                    continue;
                }
                if (dead) {
                    continue;
                }
                double q[2][3], pushed[3] = { 0., 0., 0. };
                for (int k = 0; k < 2; ++k) {
                    const double a = age + k * 0.5;
                    P::travel(air, p, v, a, t + k * 0.5, q[k], ramps.on(P::eRampSpeed) ? ramps.way(P::eRampSpeed, a, b.life, air.drag) : -1., turb * ramps.at(P::eRampTurbulence, a / b.life, a), k ? 0 : pushed);
                    q[k][0] += mx - m0;
                    q[k][1] += my - m1;
                }
                P::Info info;
                info.id = P::particleId(seed, 0, b.frame, b.index);
                info.life = (float)(age / b.life);
                info.age = (float)age;
                for (int k = 0; k < 3; ++k) { info.push[k] = (float)pushed[k]; }
                add(q[0], q[1], seen(rule, b, t), 1., 0., info);
            }
            fly(air, ramps, walls, splash, flying, t, seed, fw, fh, 0., 0., pf, add);
        }
        if ( abort() ) {
            return;
        }
        // ---- pictures of the particles, not larger than they are seen
        if ( !places.empty() ) {
            drawing.sprites.assign( places.size(), P::SpritePtr() );
            const int limit = std::max( 32, (int)std::min(512., largest * 2.) );
            for (std::map<std::pair<int, int>, int>::const_iterator p = places.begin(); p != places.end(); ++p) {
                if ( abort() ) {
                    return;
                }
                std::unique_ptr<Image> img( _image[p->first.first]->fetchImage(p->first.second) );
                if ( !img || (img->getPixelDepth() != eBitDepthFloat) ) {
                    continue;
                }
                const OfxRectI b = img->getBounds();
                const int nc = img->getPixelComponentCount();
                const Image* im = img.get();
                drawing.sprites[p->second] = P::spriteFrom(b.x2 - b.x1, b.y2 - b.y1, [im, b, nc](int x, int y, float* o) {
                    const float* c = (const float*)im->getPixelAddress(b.x1 + x, b.y1 + y);
                    if (!c) {
                        o[0] = o[1] = o[2] = o[3] = 0.f;
                    } else if (nc == 1) {
                        o[0] = o[1] = o[2] = o[3] = c[0];
                    } else {
                        for (int k = 0; k < 3; ++k) { o[k] = c[k]; }
                        o[3] = nc == 4 ? c[3] : 1.f;
                    }
                }, limit);
            }
            for (size_t i = 0; i < dots.size(); ++i) {
                // a missing frame shows nothing
                if ( (dots[i].sprite >= 0) && !drawing.sprites[dots[i].sprite] ) { dots[i].alpha = 0.f; }
            }
        }
        P::InfoImage infos;
        P::drawDots(drawing, colour ? res.d.data() : 0, W, H, win.x1, win.y1, pf, passes.empty() ? 0 : &infos);
#ifdef OFX_EXTENSIONS_NUKE
        for (size_t i = 0; i < passes.size(); ++i) {
            std::unique_ptr<Image> img( _dst->fetchImagePlane( t, planeOf(passes[i].first, passes[i].second).c_str() ) );
            if (!img) {
                continue;
            }
            const int nc = P::passKind(passes[i].first).channels;
            for (int y = win.y1; y < win.y2; ++y) {
                float* d = (float*)img->getPixelAddress(win.x1, y);
                for (int x = win.x1; d && (x < win.x2); ++x, d += nc) {
                    float v[4];
                    P::passValue(passes[i].first, passes[i].second, infos.at(x - win.x1, y - win.y1), v);
                    std::copy(v, v + nc, d);
                }
            }
        }
#endif
        if (!colour) {
            return;
        }
        APFXOfx::OutputArgs o;
        std::unique_ptr<Image> mask( _std.get(t, o) );
        const Plane none(W, H, 4, 0.f);
        APFXOfx::writeOutput(*this, dst.get(), win, res, win, over ? &src : &none, win, o);
    }

    Clip* _dst;
    Clip* _src;
    Clip* _matte;
    Clip* _solid;
    Clip* _image[P::kSprites];
    ChoiceParam* _preset;
    ChoiceParam* _from;
    Double2DParam* _point;
    DoubleParam* _area;
    Double2DParam* _move;
    DoubleParam* _d[eCount];
    Double2DParam* _span[eSpans];
    DoubleParam* _weight[P::kSprites];
    Double2DParam *_offset, *_offsetRandom, *_pivot;
    BooleanParam *_align, *_flipH, *_flipV, *_loop, *_pass[P::ePasses];
    ChoiceParam *_play, *_rampOf, *_rampShape;
    IntParam *_firstImage, *_lastImage;
    ParametricParam *_rampLife, *_rampAge;
    Double2DParam* _wind;
    ChoiceParam* _shape;
    ChoiceParam *_collide, *_hit;
    RGBParam* _colour;
    RGBParam* _colourEnd;
    IntParam* _seed;
    IntParam* _burst;
    BooleanParam* _before;
    ChoiceParam* _output;
    APFXOfx::StdParams _std;

    // the last collide mattes, and how they moved
    struct Drift { P::DistancePtr a, b; P::Ways ways; };
    std::mutex _solidMutex;
    std::list<std::pair<P::U64, P::DistancePtr> > _solids;
    std::list<Drift> _drifts;
};

mDeclarePluginFactory(APFXParticles2DFactory, {}, {});

void
APFXParticles2DFactory::describe(ImageEffectDescriptor& desc)
{
    APFXOfx::describeCommon(desc, "Particles2D",
                            "APFX Particles2D: dust, snow, rain, sparks, embers, ash, smoke puffs and debris straight on a plate. Choose a preset, then change it. "
                            "They fill the whole frame, or come out of a point, a matte or the edges of a matte. Nothing has to be calculated beforehand: every frame is made on its own.\n"
                            "To stick them to a shot link 'move' to a tracker: near ones move more than far ones.\n"
                            "matte: where they are born (alpha). collide: a matte that they hit, moving or not (roto of a person, a car, an umbrella): they bounce, slide, stick or splash. img1 to img8: your own pictures, every particle takes one of them.\n"
                            "Values are: the value, times something random between two numbers, times a ramp over the life. "
                            "For particles between 3D objects or with a tracked 3D camera use Particles3D.");
    desc.setPluginGrouping("Draw");
    desc.setTemporalClipAccess(true);
#ifdef OFX_EXTENSIONS_NUKE
    desc.setIsMultiPlanar(true);
    desc.setPassThroughForNotProcessedPlanes(ePassThroughLevelPassThroughNonRenderedPlanes);
#endif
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
    APFXOfx::defineRGBAClip(desc, kOfxImageEffectSimpleSourceClipName, true, "The plate they are put over. Without it: on black.");
    for (int i = -1; i <= P::kSprites; ++i) {
        const std::string number( 1, (char)( '0' + std::max(0, i) ) );
        ClipDescriptor* c = desc.defineClip(i < 0 ? std::string("Matte") : i == 0 ? std::string("Collide") : "Image" + number);
        c->setLabel(i < 0 ? std::string("matte") : i == 0 ? std::string("collide") : "img" + number);
        c->setHint(i < 0 ? "Where they are born: its alpha (emit from: matte or matte edges)." : i == 0 ? "What they hit: its alpha, moving or not (collide with)." : "Your own picture for the particles (shape: image). Every particle takes one of the connected ones.");
        if (i <= 0) { c->addSupportedComponent(ePixelComponentAlpha); }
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
    // a value and its random part
    const auto random = [&](GroupParamDescriptor* g, const char* n, const char* label, const char* hint, double a, double b, double lo, double hi) {
        Double2DParamDescriptor* p = desc.defineDouble2DParam(n);
        p->setLabel(label);
        p->setHint(std::string(hint) + " Every particle keeps its own.");
        p->setDefault(a, b);
        p->setRange(-1e6, -1e6, 1e6, 1e6);
        p->setDisplayRange(lo, lo, hi, hi);
        p->setDimensionLabels("min", "max");
        if (g) { p->setParent(*g); }
        page->addChild(*p);

        return p;
    };
    const char* times = "Times something between these two.";
    APFXOfx::defineDouble(desc, page, "size", "size", "Radius in pixels.", d.size, 0., 60., 0., 1e5);
    random(0, "sizeRandom", "size random", times, 1. - d.sizeVary, 1. + d.sizeVary, 0., 3.);
    APFXOfx::defineDouble(desc, page, "opacity", "opacity", "How much they cover. 0 = not seen.", d.opacity, 0., 1., 0., 100.);
    random(0, "opacityRandom", "opacity random", times, 1., 1., 0., 1.);
    APFXOfx::divider( choice(desc, page, "output", "output", "particles only: on black with alpha, to merge or grade them.", { "over the source", "particles only" }) );

    GroupParamDescriptor* g = group(desc, page, "motionGroup", "motion", true);
    const auto num = [&](const char* n, const char* label, const char* hint, double def, double lo, double hi, double rlo, double rhi) {
        DoubleParamDescriptor* p = APFXOfx::defineDouble(desc, page, n, label, hint, def, lo, hi, rlo, rhi);
        p->setParent(*g);
        // these hold for the whole life of a particle
        for (const char* k : { "gravity", "drag", "turbulenceSize", "turbulenceSpeed", "life", "start", "parallax", "groundHeight", "bounce", "friction", "share", "splash", "splashSpeed", "splashSize", "splashLife",
                               "splashGravity" }) {
            if (std::string(n) == k) { p->setAnimates(false); }
        }

        return p;
    };
    num("angle", "direction", "Degrees: 0 right, 90 up, -90 down.", 0., -180., 180., -1e6, 1e6);
    num("spread", "spread", "Degrees to both sides of the direction.", d.spread, 0., 180., 0., 180.);
    num("speed", "speed", "Pixels per frame, when they come out. Whole frame: animate the wind instead.", d.speed, 0., 60., 0., 1e6);
    random(g, "speedRandom", "speed random", times, 1. - d.speedVary, 1. + d.speedVary, 0., 3.);
    num("gravity", "gravity", "Pulls them down (pixels per frame, more every frame). Below 0: they rise.", d.gravity, -1., 2., -1e6, 1e6);
    num("drag", "air drag", "Slows them down. 0.03 = light, 0.2 = they stop soon.", d.drag, 0., 0.3, 0., 10.);
    pair(desc, page, "wind", "wind", "Pixels per frame. Can be animated: gusts.", 20.)->setParent(*g);
    num("turbulence", "turbulence", "How far the air pushes them around (pixels).", d.turbulence, 0., 200., 0., 1e6);
    random(g, "turbulenceRandom", "turbulence random", times, 1., 1., 0., 3.);
    num("turbulenceSize", "turbulence size", "Size of the swirls (pixels).", d.turbulenceSize, 10., 1000., 0.01, 1e6);
    num("turbulenceSpeed", "turbulence speed", "How fast the swirls change.", d.turbulenceSpeed, 0., 0.1, 0., 10.);
    num("parallax", "parallax", "Whole frame: far ones are smaller and slower. 0 = all at the same distance.", 0.6, 0., 2., 0., 100.);

    g = group(desc, page, "lifeGroup", "life", false);
    num("life", "life", "Frames that a particle lives.", d.life, 1., 200., 1., 1e5);
    random(g, "lifeRandom", "life random", times, 1. - d.lifeVary, 1. + d.lifeVary, 0., 3.)->setAnimates(false);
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
    g = group(desc, page, "lookGroup", "look", true);
    choice(desc, page, "shape", "shape", "image: the img inputs.", { "soft dot", "disc", "bokeh", "flake", "smoke", "debris", "image" })->setParent(*g);
    const char* cn[2][3] = { { "colour", "colour", "Linear. Above 1 = bright enough to glow." }, { "colourEnd", "colour at the end", "It changes to this one along the life. The same as the colour: no change." } };
    for (int i = 0; i < 2; ++i) {
        RGBParamDescriptor* p = desc.defineRGBParam(cn[i][0]);
        p->setLabel(cn[i][1]);
        p->setHint(cn[i][2]);
        p->setDefault(d.colour[0], d.colour[1], d.colour[2]);
        p->setParent(*g);
        page->addChild(*p);
    }
    num("hue", "hue", "Turns the colours, of images too (degrees).", 0., -180., 180., -1e6, 1e6);
    random(g, "hueRandom", "hue random", "Adds something between these two (degrees).", 0., 0., -180., 180.);
    num("saturation", "saturation", "0 = grey.", 1., 0., 2., 0., 100.);
    random(g, "saturationRandom", "saturation random", times, 1., 1., 0., 2.);
    num("value", "value", "Brightness.", 1., 0., 2., 0., 1e6);
    random(g, "valueRandom", "value random", times, 1. - d.colourVary, 1. + d.colourVary, 0., 2.);
    num("glow", "glow", "0 = they cover what is behind them (ash, snow). 1 = they only add light (sparks).", d.glow, 0., 1., 0., 1.);
    num("flicker", "flicker", "How much their brightness goes up and down. 0 = steady.", d.flicker, 0., 1., 0., 1.);
    num("defocus", "defocus", "Out of focus blur (pixels). Whole frame: grows with the distance from the focus.", d.defocus * 20., 0., 60., 0., 1e5);
    num("focus", "focus", "Whole frame: what is sharp. 0 = near, 1 = far.", 0., 0., 1., 0., 1.);
    num("shutter", "motion blur", "How long the shutter is open, in frames. 0.5 = 180 degrees.", 0.5, 0., 2., 0., 100.);
    num("streak", "streak", "Makes them longer the way they fly (frames), without getting weaker: rain, sparks.", d.streak, 0., 2., 0., 100.);

    g = group(desc, page, "spriteGroup", "sprites", false);
    const auto flag = [&](const char* n, const char* label, const char* hint, bool def) { APFXOfx::defineBool(desc, page, n, label, hint, def)->setParent(*g); };
    const auto whole = [&](const char* n, const char* label, const char* hint, int def) {
        IntParamDescriptor* p = desc.defineIntParam(n);
        p->setLabel(label);
        p->setHint(hint);
        p->setDefault(def);
        p->setRange(-1000000, 1000000);
        p->setDisplayRange(0, 200);
        p->setAnimates(false);
        p->setParent(*g);
        page->addChild(*p);
    };
    for (int i = 0; i < P::kSprites; ++i) {
        const std::string n(1, (char)('1' + i));
        num( ("weight" + n).c_str(), ("img" + n + " amount").c_str(), "How many particles show this image, compared with the others. 0 = none.", 1., 0., 5., 0., 1e6 )->setIsSecret(true);  // shown when the input is connected
    }
    choice(desc, page, "play", "play", "For image sequences. timeline: all show the frame of the timeline. from birth: every particle plays it from its first frame. "
           "from a random frame: every one begins somewhere else. one random frame: a still, another one for every particle.",
           { "timeline", "from birth", "from a random frame", "one random frame" })->setParent(*g);
    whole("firstImage", "first image frame", "Frames of the sequences.", 1);
    whole("lastImage", "last image frame", "Frames of the sequences.", 50);
    flag("loop", "loop", "Begins again after the last frame. Off: it stays on it.", true);
    num("width", "width", "Times the size.", 1., 0., 3., 0., 1e4);
    random(g, "widthRandom", "width random", times, 1., 1., 0., 3.);
    num("height", "height", "Times the size.", 1., 0., 3., 0., 1e4);
    random(g, "heightRandom", "height random", times, 1., 1., 0., 3.);
    flag("flipH", "random flip", "Mirrors half of them.", false);
    flag("flipV", "random flop", "Turns half of them upside down.", false);
    num("rotation", "rotation", "Degrees.", 0., -180., 180., -1e6, 1e6);
    random(g, "rotationRandom", "rotation random", "Adds something between these two (degrees).", 0., 360., -360., 360.);
    num("spin", "spin", "Degrees per frame.", d.spin, 0., 45., -1e5, 1e5);
    random(g, "spinRandom", "spin random", times, -1., 1., -1., 1.);
    flag("align", "align with the motion", "The top of the picture points to where it flies. The rotation is added.", false);
    pair(desc, page, "pivot", "pivot", "Point of the picture that sits on the particle and that it turns around: 0, 0 = the middle, 0, -1 = the middle of its lower side.", 1.)->setParent(*g);
    pair(desc, page, "offset", "position", "Moves the place where they are born (pixels).", 200.)->setParent(*g);
    pair(desc, page, "offsetRandom", "position random", "Up to this far away from there, to both sides (pixels).", 200.)->setParent(*g);

    g = group(desc, page, "rampGroup", "ramps", false);
    {
        std::vector<std::string> values, shapes;
        for (int i = 0; i < P::eRamps; ++i) { values.push_back( P::rampName(i) ); }
        for (int i = 0; i < P::kReadyRamps; ++i) { shapes.push_back( P::readyRampName(i) ); }
        ChoiceParamDescriptor* of = choice(desc, page, "rampOf", "ready ramp for", "Which value gets it.", values);
        of->setParent(*g);
        of->setEvaluateOnChange(false);
        of->setLayoutHint(eLayoutHintNoNewLine, 1);
        ChoiceParamDescriptor* sh = choice(desc, page, "rampShape", "", "The ramp.", shapes, 1);
        sh->setParent(*g);
        sh->setEvaluateOnChange(false);
        sh->setLayoutHint(eLayoutHintNoNewLine, 1);
        PushButtonParamDescriptor* b = desc.definePushButtonParam("rampSet");
        b->setLabel("set");
        b->setHint("Puts the ready ramp on the curve 'over life' of that value.");
        b->setParent(*g);
        page->addChild(*b);
    }
    const OfxRGBColourD tones[P::eRamps] = { { .9, .9, .9 }, { .9, .6, .3 }, { .9, .8, .3 }, { .6, .6, .6 }, { .3, .8, .9 }, { .5, .6, 1. }, { .4, .85, .5 }, { 1., .4, .8 }, { .8, .4, 1. }, { 1., 1., .6 } };
    for (int k = 0; k < 2; ++k) {
        if (k == 1) { num("rampFrames", "age ramp length", "Frames from the left to the right side of the curve 'over age'.", 100., 1., 200., 1., 1e6); }
        ParametricParamDescriptor* p = desc.defineParametricParam(k ? "rampAge" : "rampLife");
        p->setLabel(k ? "over age" : "over life");
        p->setHint( std::string(k ? "The same, but over the frames since the birth: all particles change at the same age, however long they live."
                                  : "Left = birth, right = end of the life. Every value is multiplied by its curve; hue is added (1 = once around the colour wheel).")
                    + " Flat curves change nothing. Whole frame: with a ramp the particles live, fade out and come back somewhere else." );
        p->setDimension(P::eRamps);
        p->setRange(0., 1.);
        for (int i = 0; i < P::eRamps; ++i) {
            p->setDimensionLabel(P::rampName(i), i);
            p->setUIColour(i, tones[i]);
            p->setDimensionRange(i == P::eRampHue ? -1e6 : 0., 1e6, i);
            p->setDimensionDisplayRange(i == P::eRampHue ? -1. : 0., 2., i);
            p->addControlPoint(i, 0., 0., P::rampRest(i), false);
            p->addControlPoint(i, 0., 1., P::rampRest(i), false);
        }
        p->setParent(*g);
        page->addChild(*p);
    }

    g = group(desc, page, "collideGroup", "collide", false);
    choice(desc, page, "collide", "collide with", "collide input: the alpha of a matte, moving or not. Nothing falls below or behind it. Heavy with many particles and a long life.",
           { "nothing", "ground", "collide input", "ground and collide input" })->setParent(*g);
    choice(desc, page, "onHit", "on hit", "What they do. stick: they go along with what they lie on (snow). disappear: for rain, with a splash.", { "bounce", "slide", "stick", "disappear" })->setParent(*g);
    num("groundHeight", "ground height", "Pixels from the bottom. It goes along with 'move'.", 0., 0., 1080., -1e6, 1e6);
    num("bounce", "bounce", "Part of the speed that is left.", 0.4, 0., 1., 0., 10.);
    num("friction", "friction", "How much the surface slows them down.", 0.3, 0., 1., 0., 1.);
    num("share", "part that collides", "The others pass in front. 1 = all of them.", 1., 0., 1., 0., 1.);
    num("splash", "splash", "How many drops fly off where a particle hits something for the first time. 0 = none. They look like the particle.", 0., 0., 20., 0., 200.);
    num("splashSpeed", "splash speed", "Pixels per frame.", 6., 0., 40., 0., 1e6);
    num("splashSize", "splash size", "Times the size of the particle.", 0.4, 0., 2., 0., 1e4);
    num("splashLife", "splash life", "Frames.", 8., 1., 50., 1., 1e4);
    num("splashGravity", "splash gravity", "Pulls the drops down.", 1., 0., 3., -1e6, 1e6);

    g = group(desc, page, "passGroup", "passes", false);
    for (int i = 0; i < P::ePasses; ++i) {
        const P::PassKind& k = P::passKind(i);
        const std::string hint = std::string(k.hint) + " Layer: " + k.plane + (k.parts ? "00 ..." : "") + ". Where particles overlap: the front one that is really seen.";
        BooleanParamDescriptor* b = APFXOfx::defineBool(desc, page, k.name, k.label, hint.c_str(), false);
        b->setParent(*g);
        b->setAnimates(false);
    }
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
