/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// from <https://docs.python.org/3/c-api/intro.html#include-files>:
#include <Python.h>

#include "Engine/Solv3D/Solv3DDeepNodes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>

#include <QtCore/QDateTime>
#include <QtCore/QFileInfo>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/NoOpBase.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderScale.h"
#include "Engine/RenderStats.h"
#include "Engine/Solv3D/Solv3DKnobHelpers.h"
#include "Engine/TimeLine.h"

#include <SequenceParsing.h>

NATRON_NAMESPACE_ENTER

using SolvDeep::Flat;
using SolvDeep::threadedRows;

namespace {
typedef SolvDeep::ImagePtr DeepPtr;

const std::vector<std::string>
list(std::initializer_list<const char*> l)
{
    return std::vector<std::string>( l.begin(), l.end() );
}

template <class C>
KnobIntPtr
makeInt(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label, int dims, int def, const char* hint = "")
{
    KnobIntPtr k = AppManager::createKnob<KnobInt>( fx, std::string(label), dims );
    k->setName(name);
    for (int d = 0; d < dims; ++d) {
        k->setDefaultValue(def, d);
    }
    k->disableSlider();
    if (*hint) {
        k->setHintToolTip( std::string(hint) );
    }
    parent->addKnob(k);

    return k;
}

template <class C>
KnobColorPtr
makeColor(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label, int dims, double def, const char* hint)
{
    KnobColorPtr k = AppManager::createKnob<KnobColor>( fx, std::string(label), dims );
    k->setName(name);
    for (int d = 0; d < dims; ++d) {
        k->setDefaultValue(def, d);
    }
    k->setHintToolTip( std::string(hint) );
    parent->addKnob(k);

    return k;
}

template <class C>
KnobStringPtr
makeString(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label, const char* def, const char* hint)
{
    KnobStringPtr k = AppManager::createKnob<KnobString>( fx, std::string(label) );
    k->setName(name);
    k->setDefaultValue( std::string(def) );
    k->setAnimationEnabled(false);
    k->setHintToolTip( std::string(hint) );
    parent->addKnob(k);

    return k;
}

template <class C>
KnobStringPtr
makeStatus(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name)
{
    KnobStringPtr k = AppManager::createKnob<KnobString>( fx, std::string("") );
    k->setName(name);
    k->setAsLabel();
    k->setIsPersistent(false);
    k->setEvaluateOnChange(false);
    parent->addKnob(k);

    return k;
}

template <class C>
KnobButtonPtr
makeButton(EffectInstance* fx, const std::shared_ptr<C>& parent, const char* name, const char* label, const char* hint)
{
    KnobButtonPtr k = AppManager::createKnob<KnobButton>( fx, std::string(label) );
    k->setName(name);
    k->setHintToolTip( std::string(hint) );
    parent->addKnob(k);

    return k;
}

std::string
lowerCase(std::string s)
{
    std::transform( s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); } );

    return s;
}

std::vector<std::string>
words(const std::string& s)
{
    std::vector<std::string> r;
    std::string w;
    for (size_t i = 0; i <= s.size(); ++i) {
        if ( (i == s.size()) || (s[i] == ',') || (s[i] == ' ') || (s[i] == ';') || (s[i] == '\n') || (s[i] == '\t') ) {
            if ( !w.empty() ) {
                r.push_back(w);
            }
            w.clear();
        } else {
            w += s[i];
        }
    }

    return r;
}

// ---- deep pixels kept in memory
struct Kept
{
    std::mutex busy;            // held by the thread that makes it
    DeepPtr image;
    std::string error;
    bool done = false;
    size_t bytes = 0;
    U64 used = 0;
};
typedef std::shared_ptr<Kept> KeptPtr;

std::mutex gKeptLock;
std::map<std::string, KeptPtr> gKept;
U64 gUse = 0;

size_t
keptLimit()
{
    static const size_t limit = (size_t)std::max( (double)( sizeof(size_t) > 4 ? 1ull << 30 : 1ull << 28 ), getSystemTotalRAM() * 0.2 );

    return limit;
}

// lets the oldest ones go (called with gKeptLock held)
void
trim()
{
    size_t total = 0;
    for (const auto& kv : gKept) {
        total += kv.second->bytes;
    }
    while (total > keptLimit()) {
        std::map<std::string, KeptPtr>::iterator oldest = gKept.end();
        for (std::map<std::string, KeptPtr>::iterator it = gKept.begin(); it != gKept.end(); ++it) {
            if ( (it->second->bytes > 0) && ( (oldest == gKept.end()) || (it->second->used < oldest->second->used) ) ) {
                oldest = it;
            }
        }
        if ( oldest == gKept.end() ) {
            break;
        }
        total -= oldest->second->bytes;
        gKept.erase(oldest);
    }
    // failures and shared results have no size: they must not pile up
    if (gKept.size() > 4000) {
        gKept.clear();
    }
}

bool
toFlat(const ImagePtr& img, const RectI& area, Flat* out)
{
    if ( !img || (img->getBitDepth() != eImageBitDepthFloat) ) {
        return false;
    }
    out->reset(area.x1, area.y1, area.x2, area.y2);
    const RectI b = area.intersect( img->getBounds() );
    if ( b.isNull() ) {
        return true;
    }
    const int nc = (int)img->getComponentsCount();
    Image::ReadAccess acc( img.get() );
    for (int y = b.y1; y < b.y2; ++y) {
        const float* p = (const float*)acc.pixelAt(b.x1, y);
        if (!p) {
            continue;
        }
        float* d = out->px(b.x1, y);
        for (int x = b.x1; x < b.x2; ++x, p += nc, d += 4) {
            if (nc == 1) {
                d[0] = d[1] = d[2] = d[3] = p[0];
            } else {
                for (int c = 0; c < 4; ++c) {
                    d[c] = c < nc ? p[c] : (c == 3 ? 1.f : 0.f);
                }
            }
        }
    }

    return true;
}
} // anon

// ============================================================================ base

SolvDeepSource*
SolvDeepNode::findSource(const EffectInstancePtr& start, double* time, EffectInstancePtr* owner)
{
    EffectInstancePtr in = start;
    for (int guard = 0; in && guard < 256; ++guard) {
        SolvDeepSource* s = dynamic_cast<SolvDeepSource*>( in.get() );
        const bool off = in->getNode() && in->getNode()->isNodeDisabled();
        if ( s && !off && s->givesDeep() ) {
            *owner = in;

            return s;
        }
        if ( !off && !frameHoldTime(in.get(), time) && !dynamic_cast<NoOpBase*>( in.get() ) ) {
            return 0;
        }
        // a disabled image or 3D node in between has no deep pixels to pass on: the search ends at the first real node
        in = in->getInput(0);
    }

    return 0;
}

void
SolvDeepNode::forgetAll()
{
    std::lock_guard<std::mutex> l(gKeptLock);
    gKept.clear();
}

SolvDeep::ImagePtr
SolvDeepNode::deepOf(const EffectInstancePtr& in, double time, ViewIdx view, std::string* error, bool onlyIfReady)
{
    EffectInstancePtr owner;
    SolvDeepSource* s = findSource(in, &time, &owner);
    if (!s) {
        *error = "the input has no deep pixels (use DeepRead, DeepFromImage or ScanlineRender)";

        return DeepPtr();
    }
    if ( !onlyIfReady && !owner->getParallelRenderArgsTLS() ) {
        // the 3D viewer asks at every redraw: first what is already there
        if ( DeepPtr r = deepOf(owner, time, view, error, true) ) {
            return r;
        }
    }
    // outside of a render (buttons, 3D viewer): what the nodes above need to fetch images
    std::unique_ptr<ParallelRenderArgsSetter> setter;
    AbortableRenderInfoPtr abortInfo;
    if ( !onlyIfReady && !owner->getParallelRenderArgsTLS() ) {
        abortInfo = AbortableRenderInfo::create(false, 0);
        setter.reset( new ParallelRenderArgsSetter( time, view, true, false, abortInfo, owner->getNode(), 0,
                                                    owner->getApp()->getTimeLine().get(), NodePtr(), true, false, RenderStatsPtr() ) );
    }
    std::ostringstream key;
    {
        Format f;
        owner->getApp()->getProject()->getProjectDefaultFormat(&f);
        key.precision(12);
        key << owner->getNode()->getFullyQualifiedName() << '|' << owner->getApp()->getAppID() << '|' << owner->getRenderHash() << '|' << (int)view << '|' << f.x1 << ',' << f.y1 << ','
            << f.x2 << ',' << f.y2 << '|';
        if ( owner->isFrameVaryingOrAnimated_Recursive() ) {
            key << time;
        }
    }
    KeptPtr k;
    {
        std::lock_guard<std::mutex> l(gKeptLock);
        if (onlyIfReady) {
            std::map<std::string, KeptPtr>::iterator it = gKept.find( key.str() );
            if ( it == gKept.end() ) {
                return DeepPtr();
            }
            k = it->second;
        } else {
            KeptPtr& e = gKept[ key.str() ];
            if (!e) {
                e = std::make_shared<Kept>();
            }
            k = e;
        }
        k->used = ++gUse;
    }
    if (onlyIfReady) {
        std::unique_lock<std::mutex> b(k->busy, std::try_to_lock);

        return b.owns_lock() && k->done ? k->image : DeepPtr();
    }
    std::lock_guard<std::mutex> b(k->busy);
    if (!k->done) {
        std::string err;
        DeepPtr r;
        try {
            r = s->buildDeep(time, view, &err);
        } catch (const std::bad_alloc&) {
            r.reset();
            err = "not enough memory for the deep pixels: use DeepSimplify or DeepCrop higher up";
        }
        if ( owner->aborted() || ( !r && err.empty() ) ) {
            // stopped: the next one starts again
            return DeepPtr();
        }
        const bool shared = r.use_count() > 1; // the node passed its input on
        k->image = r;
        k->error = err;
        k->done = true;
        std::lock_guard<std::mutex> l(gKeptLock);
        k->bytes = (r && !shared) ? r->bytes() : 0;
        trim();
    }
    if (!k->image) {
        *error = k->error;
    }

    return k->image;
}

bool
SolvDeepNode::regionOf(const EffectInstancePtr& in, double time, ViewIdx view, RectI* region)
{
    EffectInstancePtr owner;
    SolvDeepSource* s = findSource(in, &time, &owner);

    return s && s->deepRegion(time, view, region);
}

SolvDeep::ImagePtr
SolvDeepNode::deepInput(int i, double time, ViewIdx view, std::string* error, bool mayBeEmpty)
{
    EffectInstancePtr in = getInput(i);
    if (!in) {
        if (!mayBeEmpty) {
            *error = "nothing is connected to " + getInputLabel(i);
        }

        return DeepPtr();
    }
    std::string e;
    DeepPtr r = deepOf(in, time, view, &e);
    if ( !r && !e.empty() ) {
        *error = getNInputs() > 1 ? getInputLabel(i) + ": " + e : e;
    }

    return r;
}

bool
SolvDeepNode::imageInput(int i, double time, ViewIdx view, const std::string& plane, Flat* out)
{
    EffectInstancePtr e = getInput(i);
    if (!e) {
        return false;
    }
    ImagePlaneDesc desc = ImagePlaneDesc::getRGBAComponents();
    if ( !plane.empty() ) {
        std::list<ImagePlaneDesc> layers;
        e->getAvailableLayers(time, view, -1, &layers);
        bool found = false;
        for (const ImagePlaneDesc& l : layers) {
            const std::string id = lowerCase( l.getPlaneID() ), label = lowerCase( l.getPlaneLabel() );
            if ( (id.find(plane) != std::string::npos) || (label.find(plane) != std::string::npos) || ( (plane == "depth") && ( (label == "z") || (id == "z") ) ) ) {
                desc = l;
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    const RenderScale one;
    RectD rod;
    bool isProjectFormat = false;
    if ( (e->getRegionOfDefinition_public(e->getRenderHash(), time, one, view, &rod, &isProjectFormat) == eStatusFailed) || rod.isNull() ) {
        return false;
    }
    RectI roiPixel;
    solvfxSetInputOverride(e);
    ImagePtr img = getImage(i, time, one, view, &rod, &desc, false, true, eStorageModeRAM, 0, &roiPixel);
    solvfxSetInputOverride( EffectInstancePtr() );
    if (!img) {
        return false;
    }

    return toFlat(img, roiPixel.isNull() ? img->getBounds() : roiPixel, out);
}

void
SolvDeepNode::projectPixels(RectI* r) const
{
    Format f;
    getApp()->getProject()->getProjectDefaultFormat(&f);
    r->x1 = f.x1; r->y1 = f.y1; r->x2 = f.x2; r->y2 = f.y2;
}

bool
SolvDeepNode::deepRegion(double time, ViewIdx view, RectI* region)
{
    bool any = false;
    for (int i = 0; i < getNInputs(); ++i) {
        RectI r;
        if ( _deepInfo.inputs[i].deep && regionOf(getInput(i), time, view, &r) ) {
            if (any) {
                region->merge(r);
            } else {
                *region = r;
            }
            any = true;
        }
    }

    return any;
}

StatusEnum
SolvDeepNode::getRegionOfDefinition(U64, double time, const RenderScale &, ViewIdx view, RectD* rod)
{
    RectI r;
    if ( !deepRegion(time, view, &r) || r.isNull() ) {
        projectPixels(&r);
    }
    const double par = std::max( 1e-3, getAspectRatio(-1) );
    rod->x1 = r.x1 * par; rod->x2 = r.x2 * par;
    rod->y1 = r.y1; rod->y2 = r.y2;

    return eStatusOK;
}

bool
SolvDeepNode::makePicture(double time, ViewIdx view, Flat* rgba, std::vector<float>* depth, std::string* error)
{
    // through deepOf: this node's own pixels are kept for the nodes below
    DeepPtr d = deepOf(shared_from_this(), time, view, error);
    if (!d) {
        return false;
    }
    SolvDeep::flattenImage(*d, rgba, depth, SolvDeep::eDepthFront, threadedRows);

    return true;
}

StatusEnum
SolvDeepNode::render(const RenderActionArgs& args)
{
    // deep pixels are always at full resolution: smaller pictures are the average of whole blocks of pixels
    const double s = args.originalScale.toOfxPointD().x;
    const int f = std::max( 1, (int)std::lround( 1. / std::max(1e-3, s) ) );
    Flat full;
    full.reset(args.roi.x1 * f, args.roi.y1 * f, args.roi.x2 * f, args.roi.y2 * f);
    std::vector<float> depth;
    bool wantDepth = false;
    for (std::list<std::pair<ImagePlaneDesc, ImagePtr> >::const_iterator it = args.outputPlanes.begin(); it != args.outputPlanes.end(); ++it) {
        wantDepth = wantDepth || ( it->first.getPlaneID() == Solv3DScanline::depthPlane().getPlaneID() );
    }
    std::string error;
    bool ok = false;
    try {
        ok = makePicture(args.time, args.view, &full, wantDepth ? &depth : 0, &error);
    } catch (const std::bad_alloc&) {
        error = "not enough memory for the deep pixels";
    }
    if (!ok) {
        for (std::list<std::pair<ImagePlaneDesc, ImagePtr> >::const_iterator it = args.outputPlanes.begin(); it != args.outputPlanes.end(); ++it) {
            it->second->fillZero(args.roi);
        }
        if ( aborted() || error.empty() ) {
            return eStatusOK;
        }
        setPersistentMessage(eMessageTypeError, error);
        _failed = true;

        return eStatusFailed;
    }
    if (_failed) {
        clearPersistentMessage(false);
        _failed = false;
    }
    const int w = full.x2 - full.x1;
    const float share = 1.f / (f * f);
    for (std::list<std::pair<ImagePlaneDesc, ImagePtr> >::const_iterator it = args.outputPlanes.begin(); it != args.outputPlanes.end(); ++it) {
        const bool isDepth = it->first.getPlaneID() == Solv3DScanline::depthPlane().getPlaneID();
        const int nc = (int)it->second->getComponentsCount();
        Image::WriteAccess wa( it->second.get() );
        for (int y = args.roi.y1; y < args.roi.y2; ++y) {
            float* o = (float*)wa.pixelAt(args.roi.x1, y);
            if (!o) {
                continue;
            }
            for (int x = args.roi.x1; x < args.roi.x2; ++x, o += nc) {
                const size_t first = (size_t)(y - args.roi.y1) * f * w + (size_t)(x - args.roi.x1) * f;
                if (isDepth) {
                    // one of them: depths can not be blended
                    const float v = first < depth.size() ? depth[first] : 0.f;
                    for (int c = 0; c < nc; ++c) {
                        o[c] = v;
                    }
                    continue;
                }
                float a[4] = { 0, 0, 0, 0 };
                for (int j = 0; j < f; ++j) {
                    const float* p = &full.d[(first + (size_t)j * w) * 4];
                    for (int i = 0; i < f; ++i, p += 4) {
                        for (int c = 0; c < 4; ++c) {
                            a[c] += p[c];
                        }
                    }
                }
                for (int c = 0; c < nc; ++c) {
                    o[c] = (nc == 1 ? a[3] : a[std::min(c, 3)]) * share;
                }
            }
        }
    }

    return eStatusOK;
}

bool
SolvDeepNode::cameraRays(int i, double time, const RectI& format, SolvDeep::RayFn* rays)
{
    Solv3D::Scene s;
    if ( !inputScene(this, i, time, &s) ) {
        return false;
    }
    const std::string path = s.firstCamera();
    const Solv3D::Prim* p = s.find(path);
    if ( !p || !p->camera ) {
        return false;
    }
    Format pf;
    getApp()->getProject()->getProjectDefaultFormat(&pf);
    const double w = std::max(1, format.x2 - format.x1), h = std::max(1, format.y2 - format.y1);
    const Solv3D::Mat4 view = s.worldMatrix(path).inverse();
    const Solv3D::Mat4 back = ( p->camera->projection(w * pf.getPixelAspectRatio() / h) * view ).inverse();
    const double x0 = format.x1, y0 = format.y1;
    *rays = [=](double x, double y) {
        const double nx = (x - x0) / w * 2. - 1., ny = (y - y0) / h * 2. - 1.;
        const Solv3D::Vec3 a = back.point( Solv3D::Vec3(nx, ny, -1.) ), b = back.point( Solv3D::Vec3(nx, ny, 0.) );
        const double za = -view.point(a).z, zb = -view.point(b).z;
        const Solv3D::Vec3 d = (b - a) * ( 1. / (std::fabs(zb - za) > 1e-12 ? zb - za : 1e-12) );
        const Solv3D::Vec3 o = a - d * za;
        SolvDeep::Ray r;
        for (int c = 0; c < 3; ++c) {
            r.o[c] = o[c];
            r.d[c] = d[c];
        }

        return r;
    };

    return true;
}

// ============================================================================ DeepRead
static const SolvDeepNode::Info&
readInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_READ, "DeepRead",
        "Reads deep OpenEXR files (scanline or tiled, one or many parts, with or without back depths). Files that hold only the beauty "
        "in deep: put the other passes on the samples with DeepRecolor. Very heavy files: DeepSimplify right after this node.", {}
    };

    return i;
}

SolvDeepRead::SolvDeepRead(NodePtr n)
    : SolvDeepNode( n, readInfo() )
{
}

void
SolvDeepRead::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepRead");
    KnobFilePtr f = AppManager::createKnob<KnobFile>( this, std::string("file") );
    f->setName("file");
    f->setAsInputImage();
    f->setAnimationEnabled(false);
    f->setHintToolTip( std::string("Deep .exr file or sequence.") );
    page->addKnob(f);
    _file = f;
    _reload = makeButton(this, page, "reload", "reload", "Reads the files again (after they changed on disk).");
    makeDivider(this, page, "file_divider");
    _layer = makeChoice(this, page, "layer", "layer", list( { "rgba" } ), 0, "Layer of the file that goes to the colour of the samples.");
    _extras = makeString(this, page, "extra_channels", "extra channels", "id",
                         "Other channels to keep on the samples, by name (the end of the name is enough), with commas. * = all. "
                         "DeepMatte can make a matte from an id channel. The channels of the file are listed below.");
    _premultiplied = makeBool(this, page, "premultiplied", "premultiplied", true,
                              "The colours of the samples are already multiplied by their alpha (the rule for deep files). "
                              "Off: they get multiplied here.");
    _range = makeInt(this, page, "frame_range", "frame range", 2, 1, "Frames found on disk.");
    _range.lock()->setAnimationEnabled(false);
    _offset = makeInt(this, page, "frame_offset", "frame offset", 1, 0, "Frame of the file = frame + offset.");
    _missing = makeChoice(this, page, "on_missing", "missing frames", list( { "error", "black" } ), 0, "What to show when there is no file for a frame.");
    _status = makeStatus(this, page, "status");
}

std::string
SolvDeepRead::fileAt(double time, ViewIdx view) const
{
    return _file.lock()->getFileName( (int)std::floor(time + 0.5) + _offset.lock()->getValueAtTime(time), view );
}

bool
SolvDeepRead::isContentTimeVarying() const
{
    KnobFilePtr f = _file.lock();
    if (!f) {
        return false;
    }
    const std::string v = f->getValue();

    return (v.find('#') != std::string::npos) || (v.find('%') != std::string::npos);
}

void
SolvDeepRead::getFrameRange(double* first, double* last)
{
    KnobIntPtr r = _range.lock();
    if ( isContentTimeVarying() && ( r->getValue(1) >= r->getValue(0) ) ) {
        const int o = _offset.lock()->getValue();
        *first = r->getValue(0) - o;
        *last = r->getValue(1) - o;
    } else {
        EffectInstance::getFrameRange(first, last);
    }
}

void
SolvDeepRead::refreshFile(bool changed)
{
    const std::string pattern = _file.lock()->getValue();
    KnobStringPtr status = _status.lock();
    if ( pattern.empty() ) {
        status->setValue( std::string() );

        return;
    }
    std::string file = fileAt(getApp()->getTimeLine()->currentFrame(), ViewIdx(0) );
    if ( isContentTimeVarying() ) {
        SequenceParsing::SequenceFromPattern seq;
        if ( SequenceParsing::filesListFromPattern_slow(pattern, &seq) && !seq.empty() ) {
            if (changed) {
                _range.lock()->setValue( seq.begin()->first, ViewSpec::all(), 0 );
                _range.lock()->setValue( seq.rbegin()->first, ViewSpec::all(), 1 );
            }
            if ( !QFileInfo( QString::fromUtf8( file.c_str() ) ).exists() && !seq.begin()->second.empty() ) {
                file = seq.begin()->second.begin()->second;
                if ( !QFileInfo( QString::fromUtf8( file.c_str() ) ).exists() ) {
                    file = _file.lock()->getFileName( seq.begin()->first, ViewIdx(0) );
                }
            }
        }
    }
    SolvDeep::FileInfo info;
    std::string err;
    if ( !SolvDeep::readDeepInfo(file, &info, &err) ) {
        status->setValue("error: " + err);

        return;
    }
    KnobChoicePtr layer = _layer.lock();
    std::vector<ChoiceOption> o;
    for (const std::string& l : info.layers) {
        const std::string n = l.empty() ? std::string("rgba") : l;
        o.push_back( ChoiceOption(n, n, "") );
    }
    if ( o.empty() ) {
        o.push_back( ChoiceOption("rgba", "rgba", "") );
    }
    layer->populateChoices(o);
    if (changed) {
        const std::string now = layer->getActiveEntry().id;
        bool there = false;
        for (const ChoiceOption& c : o) {
            there = there || (c.id == now);
        }
        if (!there) {
            layer->setValue(0);
        }
    }
    std::string s = std::to_string(info.displayX2 - info.displayX1) + " x " + std::to_string(info.displayY2 - info.displayY1) +
                    (info.volumes ? ", surfaces and volumes" : ", surfaces only");
    if ( !info.channels.empty() ) {
        s += ", other channels:";
        for (size_t i = 0; (i < info.channels.size()) && (i < 12); ++i) {
            s += " " + info.channels[i];
        }
        if (info.channels.size() > 12) {
            s += " ...";
        }
    }
    if ( !info.note.empty() ) {
        s += ". " + info.note;
    }
    status->setValue(s);
}

bool
SolvDeepRead::knobChanged(KnobI* k, ValueChangedReasonEnum, ViewSpec, double, bool)
{
    if ( k == _file.lock().get() ) {
        refreshFile(true);

        return true;
    }
    if ( k == _reload.lock().get() ) {
        forgetAll();
        refreshFile(true);
        _file.lock()->reloadFile();

        return true;
    }

    return false;
}

bool
SolvDeepRead::deepRegion(double time, ViewIdx view, RectI* region)
{
    // the head of a file is small, but this is asked very often
    struct Head { qint64 stamp; bool ok; RectI r; };
    static std::mutex lock;
    static std::map<std::string, Head> heads;
    const std::string file = fileAt(time, view);
    const QFileInfo fi( QString::fromUtf8( file.c_str() ) );
    if ( file.empty() || !fi.exists() ) {
        return false;
    }
    const qint64 stamp = fi.lastModified().toMSecsSinceEpoch() ^ (fi.size() << 20);
    std::lock_guard<std::mutex> l(lock);
    std::map<std::string, Head>::iterator it = heads.find(file);
    if ( ( it == heads.end() ) || (it->second.stamp != stamp) ) {
        if (heads.size() > 5000) {
            heads.clear();
        }
        SolvDeep::FileInfo info;
        std::string err;
        Head h;
        h.stamp = stamp;
        h.ok = SolvDeep::readDeepInfo(file, &info, &err);
        h.r = RectI(info.displayX1, info.displayY1, info.displayX2, info.displayY2);
        it = heads.insert( std::make_pair(file, h) ).first;
        it->second = h;
    }
    *region = it->second.r;

    return it->second.ok;
}

SolvDeep::ImagePtr
SolvDeepRead::buildDeep(double time, ViewIdx view, std::string* error)
{
    const std::string file = fileAt(time, view);
    if ( file.empty() ) {
        *error = "no file";

        return DeepPtr();
    }
    if ( !QFileInfo( QString::fromUtf8( file.c_str() ) ).exists() ) {
        if (_missing.lock()->getValue() == 1) {
            RectI r;
            projectPixels(&r);

            return SolvDeep::make(r.x1, r.y1, r.x2, r.y2, std::vector<std::string>(),
                                  [](int, int, std::vector<SolvDeep::Sample>*, std::vector<float>*) {}, threadedRows);
        }
        *error = "no such file: " + file;

        return DeepPtr();
    }
    SolvDeep::FileInfo info;
    if ( !SolvDeep::readDeepInfo(file, &info, error) ) {
        return DeepPtr();
    }
    SolvDeep::ReadOptions o;
    o.layer = _layer.lock()->getActiveEntry().id;
    if (o.layer == "rgba") {
        o.layer.clear();
    }
    const std::vector<std::string> want = words( lowerCase( _extras.lock()->getValue() ) );
    for (const std::string& c : info.channels) {
        const std::string l = lowerCase(c);
        for (const std::string& w : want) {
            if ( (w == "*") || ( (l.size() >= w.size()) && (l.compare(l.size() - w.size(), w.size(), w) == 0) ) ) {
                o.extras.push_back(c);
                break;
            }
        }
    }
    DeepPtr r = SolvDeep::readDeep(file, o, &info, error, threadedRows);
    if ( r && !_premultiplied.lock()->getValue() ) {
        SolvDeep::MutablePtr m = std::make_shared<SolvDeep::Image>(*r);
        for (SolvDeep::Sample& s : m->samples) {
            for (int c = 0; c < 3; ++c) {
                s.c[c] *= s.c[3];
            }
        }

        return m;
    }

    return r;
}

// ============================================================================ DeepWrite
static const SolvDeepNode::Info&
writeInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_WRITE, "DeepWrite",
        "Writes the deep pixels to OpenEXR files (scanline, ZIPS), extra channels included. Press 'write'.", { { "deep", false, true } }
    };

    return i;
}

SolvDeepWrite::SolvDeepWrite(NodePtr n)
    : SolvDeepNode( n, writeInfo() )
{
}

void
SolvDeepWrite::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepWrite");
    KnobOutputFilePtr f = AppManager::createKnob<KnobOutputFile>( this, std::string("file") );
    f->setName("file");
    f->setAsOutputImageFile();
    f->setAnimationEnabled(false);
    f->setEvaluateOnChange(false);
    f->setHintToolTip( std::string("deep .exr file. Sequences: name.####.exr") );
    page->addKnob(f);
    _file = f;
    _precision = makeChoice(this, page, "precision", "colour", list( { "16 bit half", "32 bit float" } ), 0, "Depths are always 32 bit.");
    _range = makeChoice(this, page, "frame_range", "frame range", list( { "current frame", "project range", "custom" } ), 0, "Frames to write.");
    _first = makeInt(this, page, "first_frame", "first", 1, 1, "First frame to write (custom).");
    _first.lock()->setAddNewLine(false);
    _last = makeInt(this, page, "last_frame", "last", 1, 100, "Last frame to write (custom).");
    _write = makeButton(this, page, "write", "write", "Writes the frames now. Files that exist are replaced.");
    KnobHelper* quiet[4] = { _precision.lock().get(), _range.lock().get(), _first.lock().get(), _last.lock().get() };
    for (KnobHelper* q : quiet) {
        q->setEvaluateOnChange(false);
    }
    _write.lock()->setEvaluateOnChange(false);
}

bool
SolvDeepWrite::knobChanged(KnobI* k, ValueChangedReasonEnum, ViewSpec, double time, bool)
{
    if ( k != _write.lock().get() ) {
        return false;
    }
    const std::string pattern = _file.lock()->getValue();
    double first = time, last = time;
    const int range = _range.lock()->getValue();
    if (range == 1) {
        getApp()->getProject()->getFrameRange(&first, &last);
    } else if (range == 2) {
        first = _first.lock()->getValue();
        last = std::max( first, (double)_last.lock()->getValue() );
    }
    const bool numbered = (pattern.find('#') != std::string::npos) || (pattern.find('%') != std::string::npos);
    if ( pattern.empty() || ( (last > first) && !numbered ) ) {
        setPersistentMessage( eMessageTypeError, pattern.empty() ? "Set the output file first." : "Several frames: put #### in the file name." );

        return true;
    }
    const std::vector<std::string> views = getApp()->getProject()->getProjectViewNames();
    const NodePtr node = getNode();
    const int count = (int)std::floor(last - first + 1e-6) + 1;
    std::string err;
    Format pf;
    getApp()->getProject()->getProjectDefaultFormat(&pf);
    if (count > 1) {
        getApp()->progressStart(node, "Writing deep files", "", true);
    }
    for (int i = 0; i < count && err.empty(); ++i) {
        const double t = first + i;
        const DeepPtr d = deepInput(0, t, ViewIdx(0), &err);
        if (!d) {
            err = err.empty() ? "stopped" : err;
            break;
        }
        RectI r;
        if ( !deepRegion(t, ViewIdx(0), &r) || (r.x1 != 0) || (r.y1 != 0) ) {
            projectPixels(&r);
        }
        const std::string file = SequenceParsing::generateFileNameFromPattern(pattern, views, (int)std::floor(t + 0.5), 0);
        SolvDeep::writeDeep(file, *d, r.x2 - r.x1, r.y2 - r.y1, pf.getPixelAspectRatio(), _precision.lock()->getValue() == 0, &err, threadedRows);
        if ( (count > 1) && !getApp()->progressUpdate(node, (i + 1.) / count) ) {
            break;
        }
    }
    if (count > 1) {
        getApp()->progressEnd(node);
    }
    if ( err.empty() ) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeError, err);
    }

    return true;
}

// ============================================================================ DeepMerge
static const SolvDeepNode::Info&
mergeInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_MERGE, "DeepMerge",
        "combine: puts the samples of all the inputs together, each at its depth: they go in front of, behind and through each other "
        "without mattes.\nholdout: B without what A hides. The colours of A are not in the result. Merged over A it gives the same "
        "picture as combine, so each element can be treated on its own in 2D.",
        { { "B", false, true }, { "A", true, true }, { "A2", true, true }, { "A3", true, true }, { "A4", true, true }, { "A5", true, true },
          { "A6", true, true }, { "A7", true, true }, { "A8", true, true } }
    };

    return i;
}

SolvDeepMerge::SolvDeepMerge(NodePtr n)
    : SolvDeepNode( n, mergeInfo() )
{
}

void
SolvDeepMerge::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepMerge");
    _operation = makeChoice(this, page, "operation", "operation", list( { "combine", "holdout" } ), 0,
                            "combine: all the inputs in one deep image. holdout: B cut by A (and A2, A3...).");
    _soften = makeDouble(this, page, "soften", "soften holdout", 1, 0., 0., 10.,
                         "Depth over which a surface of A fades B, instead of a hard cut. For jagged lines where two objects cross and the "
                         "files have few samples. 0 = exact.");
}

SolvDeep::ImagePtr
SolvDeepMerge::buildDeep(double time, ViewIdx view, std::string* error)
{
    std::vector<DeepPtr> in;
    DeepPtr b;
    for (int i = 0; i < getNInputs(); ++i) {
        DeepPtr d = deepInput(i, time, view, error, true);
        if ( !d && ( !error->empty() || aborted() ) ) {
            return DeepPtr();
        }
        if (i == 0) {
            b = d;
        }
        if (d) {
            in.push_back(d);
        }
    }
    if ( in.empty() ) {
        *error = "nothing is connected";

        return DeepPtr();
    }
    if (_operation.lock()->getValue() == 0) {
        return in.size() == 1 ? in[0] : DeepPtr( SolvDeep::combine(in, threadedRows) );
    }
    if (!b) {
        *error = "holdout: connect the element to cut to B";

        return DeepPtr();
    }
    in.erase( in.begin() );
    if ( in.empty() ) {
        return b;
    }
    const DeepPtr a = in.size() == 1 ? in[0] : DeepPtr( SolvDeep::combine(in, threadedRows) );

    return SolvDeep::holdout(*b, *a, _soften.lock()->getValueAtTime(time), threadedRows);
}

// ============================================================================ DeepToImage
static const SolvDeepNode::Info&
toImageInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_TOIMAGE, "DeepToImage",
        "Flat picture of the deep pixels, plus a depth layer (depth.Z).", { { "deep", false, true } }
    };

    return i;
}

SolvDeepToImage::SolvDeepToImage(NodePtr n)
    : SolvDeepNode( n, toImageInfo() )
{
}

void
SolvDeepToImage::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepToImage");
    _which = makeChoice(this, page, "depth_of", "depth of", list( { "front", "average", "back" } ), 0,
                        "front: the closest sample. average: weighted by how much each one is seen. back: the farthest.");
    _units = makeChoice(this, page, "depth_mode", "depth", list( { "1/z (far = 0)", "distance" } ), 0,
                        "1/z: 0 at infinity, the usual convention for defocus. distance: along the camera axis (0 = nothing there).");
}

void
SolvDeepToImage::getComponentsNeededAndProduced(double time, ViewIdx view, EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime, int* passThroughView, int* passThroughInput)
{
    *passThroughTime = time;
    *passThroughView = view;
    *passThroughInput = -1;
    std::list<ImagePlaneDesc>& o = (*comps)[-1];
    o.push_back( ImagePlaneDesc::getRGBAComponents() );
    o.push_back( Solv3DScanline::depthPlane() );
    (*comps)[0].push_back( ImagePlaneDesc::getRGBAComponents() );
}

bool
SolvDeepToImage::makePicture(double time, ViewIdx view, Flat* rgba, std::vector<float>* depth, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    if (!d) {
        return false;
    }
    SolvDeep::flattenImage(*d, rgba, depth, (SolvDeep::DepthMode)_which.lock()->getValue(), threadedRows);
    if ( depth && (_units.lock()->getValue() == 0) ) {
        for (float& z : *depth) {
            z = z > 0.f ? 1.f / z : 0.f;
        }
    }

    return true;
}

// ============================================================================ DeepFromImage
static const SolvDeepNode::Info&
fromImageInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_FROMIMAGE, "DeepFromImage",
        "Makes a deep image from a flat one: every pixel gets one sample at its depth (from a depth layer or image), or all at the same "
        "distance (a plate, a card, an element filmed on black). With a thickness it becomes a volume.",
        { { "img", false, false }, { "depth", true, false } }
    };

    return i;
}

SolvDeepFromImage::SolvDeepFromImage(NodePtr n)
    : SolvDeepNode( n, fromImageInfo() )
{
}

void
SolvDeepFromImage::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepFromImage");
    _from = makeChoice(this, page, "depth_from", "depth from", list( { "depth layer of img", "depth input (red)", "one distance" } ), 0,
                       "Where the depth of each pixel comes from.");
    _units = makeChoice(this, page, "depth_mode", "depth is", list( { "1/z (far = 0)", "distance" } ), 0,
                        "How the depth is written. 1/z: what ScanlineRender and DeepToImage give by default. distance: what most 3D renderers write.");
    _distance = makeDouble(this, page, "distance", "distance", 1, 100., 0., 1000., "With 'one distance': depth of the whole picture.");
    _scale = makeDouble(this, page, "depth_scale", "depth scale", 1, 1., 0., 10., "Multiplies the depth (units of another 3D program).");
    _offset = makeDouble(this, page, "depth_offset", "depth offset", 1, 0., -100., 100., "Added to the depth.");
    _thickness = makeDouble(this, page, "thickness", "thickness", 1, 0., 0., 100.,
                            "Depth of every pixel, from its distance backwards. 0 = a surface. More = a volume, for smoke and fog on a flat picture.");
}

SolvDeep::ImagePtr
SolvDeepFromImage::buildDeep(double time, ViewIdx view, std::string* error)
{
    Flat img, z;
    if ( !imageInput(0, time, view, "", &img) ) {
        *error = getInput(0) ? "img could not be rendered" : "nothing is connected to img";

        return DeepPtr();
    }
    const int from = _from.lock()->getValue();
    if ( (from == 0) && !imageInput(0, time, view, "depth", &z) ) {
        *error = "img has no layer called depth: choose another 'depth from'";

        return DeepPtr();
    }
    if ( (from == 1) && !imageInput(1, time, view, "", &z) ) {
        *error = "nothing is connected to depth";

        return DeepPtr();
    }

    return SolvDeep::fromFlat(img, from == 2 ? 0 : &z, 0, from == 2 ? 2 : (_units.lock()->getValue() == 0 ? 1 : 0),
                              _distance.lock()->getValueAtTime(time), _scale.lock()->getValueAtTime(time),
                              _offset.lock()->getValueAtTime(time), _thickness.lock()->getValueAtTime(time), threadedRows);
}

// ============================================================================ DeepRecolor
static const SolvDeepNode::Info&
recolorInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_RECOLOR, "DeepRecolor",
        "Puts the colours of a flat picture on the deep samples: the graded beauty, or any pass that the deep file does not have. The usual way "
        "to work: render the deep file with depth and alpha only, grade the flat render, recolor.",
        { { "deep", false, true }, { "color", false, false } }
    };

    return i;
}

SolvDeepRecolor::SolvDeepRecolor(NodePtr n)
    : SolvDeepNode( n, recolorInfo() )
{
}

void
SolvDeepRecolor::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepRecolor");
    _mode = makeChoice(this, page, "mode", "samples", list( { "all the same colour", "keep their differences" } ), 0,
                       "all the same colour: every sample of a pixel gets the colour of the picture. keep their differences: the samples keep "
                       "their own colours, changed as much as the picture is (for deep files that have colour).");
    _alpha = makeBool(this, page, "target_alpha", "use the alpha of color", false,
                      "The samples change so that the flat alpha is the one of the picture too. Off: the alpha of the deep file stays.");
}

SolvDeep::ImagePtr
SolvDeepRecolor::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    if (!d) {
        return DeepPtr();
    }
    Flat c;
    if ( !imageInput(1, time, view, "", &c) ) {
        *error = getInput(1) ? "color could not be rendered" : "nothing is connected to color";

        return DeepPtr();
    }

    return SolvDeep::recolor(*d, c, _mode.lock()->getValue() == 1, _alpha.lock()->getValueAtTime(time), threadedRows);
}

// ============================================================================ DeepTransform
static const SolvDeepNode::Info&
transformInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_TRANSFORM, "DeepTransform",
        "Moves the deep pixels by whole pixels, and in depth.", { { "deep", false, true } }
    };

    return i;
}

SolvDeepTransform::SolvDeepTransform(NodePtr n)
    : SolvDeepNode( n, transformInfo() )
{
}

void
SolvDeepTransform::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepTransform");
    _translate = makeInt(this, page, "translate", "translate", 2, 0, "Pixels, x and y.");
    _zOffset = makeDouble(this, page, "depth_offset", "depth offset", 1, 0., -100., 100., "Added to the depth: + goes away from the camera.");
    _zScale = makeDouble(this, page, "depth_scale", "depth scale", 1, 1., 0., 10.,
                         "Multiplies the depth, before the offset (to match files in other units, 0.01: centimetres to metres).");
}

SolvDeep::ImagePtr
SolvDeepTransform::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    const int x = _translate.lock()->getValueAtTime(time, 0), y = _translate.lock()->getValueAtTime(time, 1);
    const double zs = _zScale.lock()->getValueAtTime(time), zo = _zOffset.lock()->getValueAtTime(time);
    if ( !d || ( (x == 0) && (y == 0) && (zs == 1.) && (zo == 0.) ) ) {
        return d;
    }

    return SolvDeep::transform(*d, x, y, zs, zo, threadedRows);
}

// ============================================================================ DeepReformat
static const SolvDeepNode::Info&
reformatInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_REFORMAT, "DeepReformat",
        "Changes the size of the deep image. Samples can not be blended: every new pixel takes the samples of the nearest one.",
        { { "deep", false, true } }
    };

    return i;
}

SolvDeepReformat::SolvDeepReformat(NodePtr n)
    : SolvDeepNode( n, reformatInfo() )
{
}

void
SolvDeepReformat::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepReformat");
    _format = makeChoice(this, page, "to", "to", list( { "project format", "size" } ), 0, "New size: the format of the comp, or the width and height next to it.", false);
    _size = makeInt(this, page, "size", "", 2, 1920, "Width and height, with 'size'.");
    _size.lock()->setDefaultValue(1080, 1);
    _resize = makeChoice(this, page, "resize", "resize", list( { "none", "width", "height", "fit", "fill", "distort" } ), 1,
                         "none: pixels stay as they are. width / height: that side fits. fit: all of it is seen. fill: nothing stays empty. "
                         "distort: both sides fit.");
    _centre = makeBool(this, page, "center", "center", true, "Puts the picture in the middle of the new format. Off: at the bottom left.", false);
    _flip = makeBool(this, page, "flip", "flip", false, "Upside down.", false);
    _flop = makeBool(this, page, "flop", "flop", false, "Left to right.");
}

bool
SolvDeepReformat::deepRegion(double time, ViewIdx, RectI* region)
{
    if (_format.lock()->getValue() == 0) {
        projectPixels(region);
    } else {
        *region = RectI( 0, 0, std::max( 1, _size.lock()->getValueAtTime(time, 0) ), std::max( 1, _size.lock()->getValueAtTime(time, 1) ) );
    }

    return true;
}

SolvDeep::ImagePtr
SolvDeepReformat::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    RectI to, from;
    if ( !d || !deepRegion(time, view, &to) ) {
        return DeepPtr();
    }
    if ( !regionOf(getInput(0), time, view, &from) || from.isNull() ) {
        from = RectI(d->x1, d->y1, d->x2, d->y2);
    }
    const double fw = from.width(), fh = from.height(), tw = to.width(), th = to.height();
    double sx = tw / fw, sy = th / fh;
    switch ( _resize.lock()->getValue() ) {
    case 0: sx = sy = 1.; break;
    case 1: sy = sx; break;
    case 2: sx = sy; break;
    case 3: sx = sy = std::min(sx, sy); break;
    case 4: sx = sy = std::max(sx, sy); break;
    default: break;
    }
    // corner of the resized picture
    const bool centre = _centre.lock()->getValue();
    double ox = to.x1 + ( centre ? std::floor( (tw - fw * sx) * 0.5 ) : 0. ) - from.x1 * sx;
    double oy = to.y1 + ( centre ? std::floor( (th - fh * sy) * 0.5 ) : 0. ) - from.y1 * sy;
    if ( _flop.lock()->getValue() ) {
        ox += (from.x1 + from.x2) * sx;
        sx = -sx;
    }
    if ( _flip.lock()->getValue() ) {
        oy += (from.y1 + from.y2) * sy;
        sy = -sy;
    }

    return SolvDeep::resample(*d, sx, sy, ox, oy, to.x1, to.y1, to.x2, to.y2, threadedRows);
}

// ============================================================================ DeepCrop
static const SolvDeepNode::Info&
cropInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_CROP, "DeepCrop",
        "Keeps the samples between two depths and / or inside a box. Volumes are cut at the limits.", { { "deep", false, true } }
    };

    return i;
}

SolvDeepCrop::SolvDeepCrop(NodePtr n)
    : SolvDeepNode( n, cropInfo() )
{
}

void
SolvDeepCrop::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepCrop");
    _useFront = makeBool(this, page, "use_near", "near", true, "Takes away what is closer than this depth.", false);
    _front = makeDouble(this, page, "near", "", 1, 0., 0., 1000., "Depth, in the units of the file.");
    _useBack = makeBool(this, page, "use_far", "far", false, "Takes away what is farther than this depth.", false);
    _back = makeDouble(this, page, "far", "", 1, 1000., 0., 1000., "Depth, in the units of the file.");
    _soft = makeDouble(this, page, "falloff", "falloff", 1, 0., 0., 100., "Depth over which the samples fade out past the limits, instead of a hard cut.");
    makeDivider(this, page, "box_divider");
    _useBox = makeBool(this, page, "use_box", "box", false, "Keeps only the pixels in the box: left, bottom, right, top.", false);
    _box = makeInt(this, page, "box", "", 4, 0, "Left, bottom, right, top (pixels).");
    _box.lock()->setDefaultValue(1920, 2);
    _box.lock()->setDefaultValue(1080, 3);
    makeDivider(this, page, "outside_divider");
    _outside = makeBool(this, page, "keep_outside", "keep outside", false, "The other way round: keeps what would be taken away.");
}

SolvDeep::ImagePtr
SolvDeepCrop::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    if (!d) {
        return d;
    }
    SolvDeep::CropBox b;
    KnobIntPtr k = _box.lock();
    b.x1 = k->getValueAtTime(time, 0); b.y1 = k->getValueAtTime(time, 1); b.x2 = k->getValueAtTime(time, 2); b.y2 = k->getValueAtTime(time, 3);

    return SolvDeep::crop(*d, _useBox.lock()->getValueAtTime(time) ? &b : 0, _useFront.lock()->getValueAtTime(time), _front.lock()->getValueAtTime(time),
                          _useBack.lock()->getValueAtTime(time), _back.lock()->getValueAtTime(time), _soft.lock()->getValueAtTime(time),
                          _outside.lock()->getValueAtTime(time), threadedRows);
}

// ============================================================================ DeepSimplify
static const SolvDeepNode::Info&
simplifyInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_SIMPLIFY, "DeepSimplify",
        "Fewer samples: the ones that are close together in depth become one, and what is behind an opaque sample goes away. The flat picture stays "
        "the same. Put it after a heavy DeepRead: all the nodes below get faster and use less memory.", { { "deep", false, true } }
    };

    return i;
}

SolvDeepSimplify::SolvDeepSimplify(NodePtr n)
    : SolvDeepNode( n, simplifyInfo() )
{
}

void
SolvDeepSimplify::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepSimplify");
    _distance = makeDouble(this, page, "distance", "distance", 1, 0.1, 0., 10.,
                           "Samples closer than this in depth become one. Smaller than the smallest gap between things that must stay apart.");
    _most = makeInt(this, page, "max_samples", "max samples", 1, 0, "Samples per pixel, at most. 0 = no limit. Over it, the distance grows for that pixel.");
}

SolvDeep::ImagePtr
SolvDeepSimplify::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);

    return !d ? d : DeepPtr( SolvDeep::simplify(*d, std::max( 0., _distance.lock()->getValueAtTime(time) ), _most.lock()->getValueAtTime(time), threadedRows) );
}

// ============================================================================ DeepGrade
static const SolvDeepNode::Info&
gradeInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_GRADE, "DeepGrade",
        "Grades the samples (unpremultiplied): gain, offset, gamma, saturation. Limited by a flat mask, and in depth by the matte of a DeepMatte above: "
        "only one object, or only what is inside a shape in 3D.", { { "deep", false, true }, { "mask", true, false } }
    };

    return i;
}

SolvDeepGrade::SolvDeepGrade(NodePtr n)
    : SolvDeepNode( n, gradeInfo() )
{
}

void
SolvDeepGrade::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepGrade");
    _gain = makeColor(this, page, "gain", "gain", 4, 1., "Multiplies the colour. Alpha: makes the samples more or less see-through.");
    _offset = makeColor(this, page, "offset", "offset", 4, 0., "Added to the colour.");
    _gamma = makeColor(this, page, "gamma", "gamma", 4, 1., "Above 1 brightens the midtones, below 1 darkens them.");
    _saturation = makeDouble(this, page, "saturation", "saturation", 1, 1., 0., 4., "0 = grey, 1 = unchanged.");
    makeDivider(this, page, "mask_divider");
    _useMatte = makeBool(this, page, "use_matte", "deep matte", false, "Grades only the samples in this channel (made by DeepMatte).", false);
    _matte = makeString(this, page, "matte_channel", "", "matte", "Name of the channel.");
    _maskChannel = makeChoice(this, page, "mask_channel", "mask", list( { "red", "green", "blue", "alpha" } ), 3, "Channel of the mask input.");
    _mix = makeDouble(this, page, "mix", "mix", 1, 1., 0., 1., "0 = the samples as they came in, 1 = graded.");
}

SolvDeep::ImagePtr
SolvDeepGrade::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    if (!d) {
        return d;
    }
    SolvDeep::Grade g;
    for (int c = 0; c < 4; ++c) {
        g.gain[c] = _gain.lock()->getValueAtTime(time, c);
        g.offset[c] = _offset.lock()->getValueAtTime(time, c);
        g.gamma[c] = _gamma.lock()->getValueAtTime(time, c);
    }
    g.saturation = _saturation.lock()->getValueAtTime(time);
    g.mix = _mix.lock()->getValueAtTime(time);
    std::string matte;
    if ( _useMatte.lock()->getValueAtTime(time) ) {
        matte = _matte.lock()->getValue();
        if ( matte.empty() || (d->extra(matte) < 0) ) {
            *error = "no channel called '" + matte + "' on the samples: add a DeepMatte above";

            return DeepPtr();
        }
    }
    Flat mask;
    const bool masked = getInput(1) && imageInput(1, time, view, "", &mask);

    return SolvDeep::grade(*d, g, masked ? &mask : 0, _maskChannel.lock()->getValue(), matte, threadedRows);
}

// ============================================================================ DeepMatte
static const SolvDeepNode::Info&
matteInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_MATTE, "DeepMatte",
        "Makes a matte on the samples, for DeepGrade: a sphere or a cube in the 3D scene (needs the camera of the render), a range of depths, or "
        "object ids of the renderer. It is a channel of the samples: the picture does not change. The position is worked out from the depth "
        "and the camera, so no position pass is needed. axis moves the shape with something else in the scene.",
        { { "deep", false, true }, { "cam", true, false }, { "axis", true, false } }
    };

    return i;
}

SolvDeepMatte::SolvDeepMatte(NodePtr n)
    : SolvDeepNode( n, matteInfo() )
{
}

void
SolvDeepMatte::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepMatte");
    _shape = makeChoice(this, page, "shape", "shape", list( { "sphere", "cube", "depth range", "object id" } ), 0,
                        "sphere, cube: placed with the transform below, 1 unit in every direction before the scale.");
    _falloff = makeDouble(this, page, "falloff", "falloff", 1, 0.5, 0., 1., "Soft part of the shape, from its border inwards. 0 = hard, 1 = down to the centre.");
    _invert = makeBool(this, page, "invert", "invert", false, "The matte is outside of the shape.");
    _name = makeString(this, page, "channel", "channel", "matte", "Name of the channel that holds the matte.");
    _with = makeChoice(this, page, "with", "when it exists", list( { "replace", "add", "multiply" } ), 1,
                       "Several DeepMatte with the same channel: add = both shapes, multiply = only where they overlap.");
    _show = makeBool(this, page, "show_matte", "show the matte", false, "Shows it in the viewer in gray. The deep output stays the same.");
    makeDivider(this, page, "range_divider");
    _near = makeDouble(this, page, "near", "near", 1, 0., 0., 1000., "Depth range: start.");
    _far = makeDouble(this, page, "far", "far", 1, 100., 0., 1000., "Depth range: end. The falloff is a part of the range at both ends.");
    makeDivider(this, page, "id_divider");
    _idChannel = makeString(this, page, "id_channel", "id channel", "id", "Channel of the file with the object ids, the end of its name is enough (keep it in DeepRead > extra channels).");
    _ids = makeString(this, page, "ids", "ids", "", "Numbers, with commas; ranges with a dash: 3, 8, 20-25. DeepSample shows the ids under a point.");
    makeDivider(this, page, "xform_divider");
    _xf.create(this, page);
    registerXform(&_xf);
}

SolvDeep::ImagePtr
SolvDeepMatte::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    if (!d) {
        return d;
    }
    const int shape = _shape.lock()->getValue();
    const double soft = std::max( 0., std::min( 1., _falloff.lock()->getValueAtTime(time) ) );
    const bool invert = _invert.lock()->getValueAtTime(time);
    const std::string name = _name.lock()->getValue();
    const int with = _with.lock()->getValue();
    if ( name.empty() ) {
        *error = "the channel needs a name";

        return DeepPtr();
    }
    const int before = d->extra(name);
    // distance inside the shape: 0 at the border, 1 at the centre
    const auto edge = [soft](double in) {
        if (in <= 0.) {
            return 0.;
        }
        const double t = soft > 0. ? std::min(1., in / soft) : 1.;

        return t * t * (3. - 2. * t);
    };
    const auto finish = [&](double v, size_t i) {
        v = invert ? 1. - v : v;
        if ( (before >= 0) && (with > 0) ) {
            const double o = d->extras[before].v[i];
            v = with == 1 ? std::max(o, v) : o * v;
        }

        return (float)v;
    };
    SolvDeep::MatteFn fn;
    if (shape <= 1) {
        RectI format;
        SolvDeep::RayFn rays;
        if ( !deepRegion(time, view, &format) || !cameraRays(1, time, format, &rays) ) {
            *error = "sphere and cube need the camera of the render: connect it to cam";

            return DeepPtr();
        }
        Solv3D::Mat4 world = _xf.matrix(time);
        double t = time;
        if ( Solv3DNode* a = upstream3D(getInput(2), &t) ) {
            Solv3D::Scene s;
            a->buildScene(t, &s);
            const std::string p = a->primPath();
            if ( s.find(p) ) {
                world = s.worldMatrix(p) * world;
            }
        }
        const Solv3D::Mat4 inv = world.inverse();
        fn = [=](int x, int y, const SolvDeep::Sample& s, size_t i) {
            const SolvDeep::Ray r = rays(x + 0.5, y + 0.5);
            const double z = 0.5 * ( (double)s.z + s.zb );
            const Solv3D::Vec3 q = inv.point( Solv3D::Vec3(r.o[0] + r.d[0] * z, r.o[1] + r.d[1] * z, r.o[2] + r.d[2] * z) );
            const double far1 = shape == 0 ? std::sqrt( Solv3D::dot(q, q) ) : std::max( std::fabs(q.x), std::max( std::fabs(q.y), std::fabs(q.z) ) );

            return finish(edge(1. - far1), i);
        };
    } else if (shape == 2) {
        const double a = _near.lock()->getValueAtTime(time), b = std::max( a, _far.lock()->getValueAtTime(time) );
        fn = [=](int, int, const SolvDeep::Sample& s, size_t i) {
            const double z = 0.5 * ( (double)s.z + s.zb ), half = std::max( 1e-9, (b - a) * 0.5 );

            return finish(edge( (half - std::fabs(z - (a + b) * 0.5) ) / half + 1e-9 ), i);
        };
    } else {
        std::string channel = _idChannel.lock()->getValue();
        int e = d->extra(channel);
        for (size_t i = 0; (e < 0) && (i < d->extras.size()); ++i) {
            // "ObjectID", "object.id"...
            const std::string a = lowerCase(d->extras[i].name), b = lowerCase(channel);
            if ( !b.empty() && (a.size() >= b.size()) && (a.compare(a.size() - b.size(), b.size(), b) == 0) ) {
                e = (int)i;
            }
        }
        if (e < 0) {
            *error = "no channel called '" + channel + "' on the samples: add it to 'extra channels' in DeepRead";

            return DeepPtr();
        }
        std::vector<std::pair<double, double> > ranges;
        for ( const std::string& w : words( _ids.lock()->getValue() ) ) {
            double a = 0., b = 0.;
            const int n = std::sscanf(w.c_str(), "%lf-%lf", &a, &b);
            if (n >= 1) {
                ranges.push_back( std::make_pair( a, n == 2 ? b : a ) );
            }
        }
        const std::vector<float>& ids = d->extras[e].v;
        fn = [=, &ids](int, int, const SolvDeep::Sample&, size_t i) {
            bool in = false;
            for (const std::pair<double, double>& r : ranges) {
                in = in || ( (ids[i] >= r.first - 0.5) && (ids[i] <= r.second + 0.5) );
            }

            return finish(in ? 1. : 0., i);
        };
    }

    return SolvDeep::addExtra(*d, name, fn, threadedRows);
}

bool
SolvDeepMatte::makePicture(double time, ViewIdx view, Flat* rgba, std::vector<float>* depth, std::string* error)
{
    if ( !_show.lock()->getValue() ) {
        return SolvDeepNode::makePicture(time, view, rgba, depth, error);
    }
    const DeepPtr d = deepOf(shared_from_this(), time, view, error);
    if (!d) {
        return false;
    }
    const int e = d->extra( _name.lock()->getValue() );
    SolvDeep::MutablePtr m = std::make_shared<SolvDeep::Image>(*d);
    for (size_t i = 0; (e >= 0) && (i < m->samples.size()); ++i) {
        SolvDeep::Sample& s = m->samples[i];
        s.c[0] = s.c[1] = s.c[2] = s.c[3] * d->extras[e].v[i];
    }
    SolvDeep::flattenImage(*m, rgba, depth, SolvDeep::eDepthFront, threadedRows);

    return true;
}

// ============================================================================ noise in 3D space
void
SolvDeepNoiseKnobs::create(EffectInstance* fx, const KnobPagePtr& page, double startAmount, const std::string& prefix)
{
    const auto id = [&prefix](const char* n) { return prefix + n; };
    amount = makeDouble(fx, page, id("_amount").c_str(), "amount", 1, startAmount, 0., 1., "0 = no noise, 1 = empty places are completely empty.");
    look = makeChoice(fx, page, id("_look").c_str(), "look", list( { "clouds", "billows", "wisps" } ), 0,
                      "clouds: soft patches. billows: round shapes with dark gaps. wisps: thin bright threads.");
    size = makeDouble(fx, page, id("_size").c_str(), "size", 3, 200., 1., 1000., "Size of the largest shapes in the scene, along x, y and z (1 unit = 1 cm). Low y: flat layers.");
    detail = makeInt(fx, page, id("_detail").c_str(), "detail", 1, 4, "Smaller and smaller shapes on top. 1 = only the large ones. More is slower.");
    roughness = makeDouble(fx, page, id("_roughness").c_str(), "roughness", 1, 0.5, 0., 1., "How strong the small shapes are.");
    coverage = makeDouble(fx, page, id("_coverage").c_str(), "coverage", 1, 0.5, 0., 1., "How much of the space is filled. Low: single patches.");
    softness = makeDouble(fx, page, id("_softness").c_str(), "softness", 1, 0.6, 0., 1., "Soft or clear borders between full and empty.");
    makeDivider(fx, page, id("_divider").c_str());
    offset = makeDouble(fx, page, id("_move").c_str(), "move", 3, 0., -1000., 1000., "Moves the noise in the scene.");
    wind = makeDouble(fx, page, id("_wind").c_str(), "wind", 3, 0., -10., 10., "Drift for each frame, in scene units. No keys needed.");
    evolution = makeDouble(fx, page, id("_evolution").c_str(), "evolution", 1, 0., 0., 10., "Changes the shapes in place. Another whole number = another pattern.");
    evolve = makeDouble(fx, page, id("_evolve").c_str(), "evolve", 1, 0., 0., 0.1, "Change of the shapes for each frame. 0.01 = slow fog. No keys needed. Takes twice as long as a noise that only drifts.");
}

SolvDeep::Noise
SolvDeepNoiseKnobs::at(double time) const
{
    SolvDeep::Noise n;
    n.amount = std::max( 0., std::min( 1., amount.lock()->getValueAtTime(time) ) );
    n.look = look.lock()->getValue();
    n.detail = detail.lock()->getValueAtTime(time);
    n.roughness = roughness.lock()->getValueAtTime(time);
    n.coverage = coverage.lock()->getValueAtTime(time);
    n.softness = softness.lock()->getValueAtTime(time);
    for (int i = 0; i < 3; ++i) {
        n.size[i] = std::max( 1e-3, size.lock()->getValueAtTime(time, i) );
        n.offset[i] = offset.lock()->getValueAtTime(time, i) + wind.lock()->getValueAtTime(time, i) * time;
    }
    n.evolution = evolution.lock()->getValueAtTime(time) + evolve.lock()->getValueAtTime(time) * time;

    return n;
}

bool
SolvDeepNoiseKnobs::moves() const
{
    KnobDoublePtr a = amount.lock(), w = wind.lock(), e = evolve.lock();

    return a && w && e && (a->getValue() > 0.) && ( (w->getValue(0) != 0.) || (w->getValue(1) != 0.) || (w->getValue(2) != 0.) || (e->getValue() != 0.) );
}

// ============================================================================ DeepFog
static const SolvDeepNode::Info&
fogInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_FOG, "DeepFog",
        "A layer of haze between two depths. With a deep input it goes through the objects at the right depth, soft edges and "
        "see-through things included.\nmask: a roto limits it. Noise page: drifting patches of fog in the 3D space of the scene. They stay in place when "
        "the camera moves, so the camera of the shot has to be connected to cam.", { { "deep", true, true }, { "mask", true, false }, { "cam", true, false } }
    };

    return i;
}

SolvDeepFog::SolvDeepFog(NodePtr n)
    : SolvDeepNode( n, fogInfo() )
{
}

void
SolvDeepFog::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepFog");
    _color = makeColor(this, page, "color", "color", 3, 0.5, "Colour of the haze.");
    _near = makeDouble(this, page, "near", "near", 1, 10., 0., 1000., "Depth where it starts.");
    _far = makeDouble(this, page, "far", "far", 1, 500., 0., 1000., "Depth where it ends.");
    _opacity = makeDouble(this, page, "opacity", "opacity", 1, 0.5, 0., 1., "How much it hides of what is behind all of it. With noise: where it is full.");
    _ramp = makeDouble(this, page, "ramp", "ramp", 1, 0., 0., 1., "0: the same everywhere. 1: starts from nothing and gets denser with the distance. The opacity stays the same.");
    _maskChannel = makeChoice(this, page, "mask_channel", "mask", list( { "red", "green", "blue", "alpha" } ), 3, "Channel of the mask input.");
    KnobPagePtr noise = makePage(this, "Noise");
    _noise.create(this, noise, 0.);
    _slices = makeInt(this, noise, "slices", "slices", 1, 6,
                      "Pieces of fog in the depth, for every pixel. More = finer in the depth, more memory. 6 is enough for haze, 16 for thick patches with things inside.");
}

SolvDeep::ImagePtr
SolvDeepFog::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error, true);
    if ( !d && ( !error->empty() || aborted() ) ) {
        return DeepPtr();
    }
    RectI r;
    if ( !deepRegion(time, view, &r) ) {
        projectPixels(&r);
    }
    Flat mask;
    const bool masked = getInput(1) && imageInput(1, time, view, "", &mask);
    float c[3];
    for (int i = 0; i < 3; ++i) {
        c[i] = (float)_color.lock()->getValueAtTime(time, i);
    }
    const double ramp = std::max( 0., std::min( 1., _ramp.lock()->getValueAtTime(time) ) );
    const SolvDeep::Noise noise = _noise.at(time);
    if (noise.amount > 0.) {
        SolvDeep::RayFn rays;
        if ( !cameraRays(2, time, r, &rays) ) {
            *error = "the noise is in the 3D scene: connect the camera of the shot to cam";

            return DeepPtr();
        }
        const DeepPtr f = SolvDeep::noisyFog(r.x1, r.y1, r.x2, r.y2, _near.lock()->getValueAtTime(time), _far.lock()->getValueAtTime(time),
                                             _opacity.lock()->getValueAtTime(time), c, ramp, masked ? &mask : 0, _maskChannel.lock()->getValue(),
                                             noise, rays, _slices.lock()->getValueAtTime(time), d.get(), threadedRows);

        return d ? DeepPtr( SolvDeep::combine({ d, f }, threadedRows) ) : f;
    }
    const DeepPtr f = SolvDeep::fog(r.x1, r.y1, r.x2, r.y2, _near.lock()->getValueAtTime(time), _far.lock()->getValueAtTime(time),
                                    _opacity.lock()->getValueAtTime(time), c, ramp,
                                    masked ? &mask : 0, _maskChannel.lock()->getValue(), threadedRows);
    if (!d) {
        return f;
    }

    return SolvDeep::combine({ d, f }, threadedRows);
}

// ============================================================================ DeepNoise
static const SolvDeepNode::Info&
noiseInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_NOISE, "DeepNoise",
        "Noise in the 3D space of the scene, on deep pixels. It stays in place when the camera moves.\ndensity: breaks up smoke, fog and clouds, "
        "right through their depth. Solid surfaces fade.\nmatte: only writes a channel, for DeepGrade.\nNeeds the camera of the render. axis "
        "moves the noise with something else in the scene.",
        { { "deep", false, true }, { "cam", false, false }, { "axis", true, false } }
    };

    return i;
}

SolvDeepNoise::SolvDeepNoise(NodePtr n)
    : SolvDeepNode( n, noiseInfo() )
{
}

void
SolvDeepNoise::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepNoise");
    _mode = makeChoice(this, page, "mode", "mode", list( { "density", "matte" } ), 0,
                       "density: the element gets thinner where the noise is empty. matte: the noise becomes a channel of the samples, the picture does not change.");
    _useMatte = makeBool(this, page, "use_matte", "only in deep matte", false, "density: works only on the samples in this channel (made by DeepMatte).", false);
    _matte = makeString(this, page, "matte_channel", "", "matte", "Name of the channel.");
    _name = makeString(this, page, "channel", "channel", "matte", "matte: name of the channel that is written.");
    _with = makeChoice(this, page, "with", "when it exists", list( { "replace", "add", "multiply" } ), 2,
                       "matte: what happens to a DeepMatte with the same channel. multiply = noise inside of its shape.");
    makeDivider(this, page, "mode_divider");
    _noise.create(this, page, 1.);
}

SolvDeep::ImagePtr
SolvDeepNoise::buildDeep(double time, ViewIdx view, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    if (!d) {
        return d;
    }
    const SolvDeep::Noise n = _noise.at(time);
    RectI format;
    SolvDeep::RayFn rays;
    if ( !deepRegion(time, view, &format) || !cameraRays(1, time, format, &rays) ) {
        *error = "the noise is in the 3D scene: connect the camera of the render to cam";

        return DeepPtr();
    }
    double t = time;
    if ( Solv3DNode* a = upstream3D(getInput(2), &t) ) {
        Solv3D::Scene s;
        a->buildScene(t, &s);
        const std::string p = a->primPath();
        if ( s.find(p) ) {
            const Solv3D::Mat4 inv = s.worldMatrix(p).inverse();
            const SolvDeep::RayFn world = rays;
            rays = [=](double x, double y) {
                const SolvDeep::Ray r = world(x, y);
                const Solv3D::Vec3 o = inv.point( Solv3D::Vec3(r.o[0], r.o[1], r.o[2]) );
                const Solv3D::Vec3 e = inv.point( Solv3D::Vec3(r.o[0] + r.d[0], r.o[1] + r.d[1], r.o[2] + r.d[2]) );
                SolvDeep::Ray q;
                for (int c = 0; c < 3; ++c) {
                    q.o[c] = o[c];
                    q.d[c] = e[c] - o[c];
                }

                return q;
            };
        }
    }
    if (_mode.lock()->getValue() == 0) {
        std::string matte;
        if ( _useMatte.lock()->getValueAtTime(time) ) {
            matte = _matte.lock()->getValue();
            if ( matte.empty() || (d->extra(matte) < 0) ) {
                *error = "no channel called '" + matte + "' on the samples: add a DeepMatte above";

                return DeepPtr();
            }
        }

        return n.amount > 0. ? DeepPtr( SolvDeep::thin(*d, n, rays, matte, threadedRows) ) : d;
    }
    const std::string name = _name.lock()->getValue();
    if ( name.empty() ) {
        *error = "the channel needs a name";

        return DeepPtr();
    }
    const int with = _with.lock()->getValue(), before = d->extra(name);

    return SolvDeep::addExtra(*d, name, [&](int x, int y, const SolvDeep::Sample& s, size_t i) {
        const SolvDeep::Ray r = rays(x + 0.5, y + 0.5);
        const double z = 0.5 * ( (double)s.z + s.zb ), p[3] = { r.o[0] + r.d[0] * z, r.o[1] + r.d[1] * z, r.o[2] + r.d[2] * z };
        double v = SolvDeep::noiseAt(n, p);
        if ( (before >= 0) && (with > 0) ) {
            const double o = d->extras[before].v[i];
            v = with == 1 ? std::max(o, v) : o * v;
        }

        return (float)v;
    }, threadedRows);
}

// ============================================================================ DeepKeymix
static const SolvDeepNode::Info&
keymixInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_KEYMIX, "DeepKeymix",
        "A where the mask is white, B where it is black, in deep: for a fix, a grade or another version of a render in one part of the picture. In "
        "between both are mixed, and the flat picture is exactly the mix of the two flat pictures. Without A or B the other one fades out.",
        { { "B", true, true }, { "A", true, true }, { "mask", true, false } }
    };

    return i;
}

SolvDeepKeymix::SolvDeepKeymix(NodePtr n)
    : SolvDeepNode( n, keymixInfo() )
{
}

void
SolvDeepKeymix::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepKeymix");
    _maskChannel = makeChoice(this, page, "mask_channel", "mask", list( { "red", "green", "blue", "alpha" } ), 3, "Channel of the mask input. Nothing connected: A everywhere.");
    _invert = makeBool(this, page, "invert", "invert", false, "A where the mask is black.");
    _mix = makeDouble(this, page, "mix", "mix", 1, 1., 0., 1., "0 = only B, 1 = A as far as the mask says.");
}

SolvDeep::ImagePtr
SolvDeepKeymix::buildDeep(double time, ViewIdx view, std::string* error)
{
    DeepPtr in[2];
    for (int i = 0; i < 2; ++i) {
        in[i] = deepInput(i, time, view, error, true);
        if ( !in[i] && ( !error->empty() || aborted() ) ) {
            return DeepPtr();
        }
    }
    if (!in[0] && !in[1]) {
        *error = "nothing is connected";

        return DeepPtr();
    }
    const double mix = _mix.lock()->getValueAtTime(time);
    if ( in[0] && (mix <= 0.) ) {
        return in[0];
    }
    Flat mask;
    const bool masked = getInput(2) && imageInput(2, time, view, "", &mask);

    return SolvDeep::keymix(in[1].get(), in[0].get(), masked ? &mask : 0, _maskChannel.lock()->getValue(), _invert.lock()->getValueAtTime(time), mix, threadedRows);
}

// ============================================================================ DeepDefocus
static const SolvDeepNode::Info&
defocusInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_DEFOCUS, "DeepDefocus",
        "Depth of field from deep pixels: every sample is blurred for its own depth, so hair, glass, smoke and object edges come out right, and what "
        "is behind a blurred front object shows through (when the file has it). The result is a flat picture.",
        { { "deep", false, true }, { "cam", true, false } }
    };

    return i;
}

SolvDeepDefocus::SolvDeepDefocus(NodePtr n)
    : SolvDeepNode( n, defocusInfo() )
{
}

void
SolvDeepDefocus::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepDefocus");
    _focus = makeDouble(this, page, "focus", "focus distance", 1, 100., 0., 1000., "Depth that is sharp.");
    _size = makeDouble(this, page, "size", "size", 1, 10., 0., 100., "Blur of the far distance: radius in pixels. Closer things follow the law of a real lens.");
    _most = makeDouble(this, page, "maximum", "maximum", 1, 60., 1., 200., "Largest blur, radius in pixels.");
    _fill = makeBool(this, page, "fill", "fill behind edges", true,
                     "Many files have nothing behind opaque objects. On: the picture stays closed there (and at the border of the frame) instead of getting "
                     "see-through edges.");
    _quality = makeDouble(this, page, "quality", "quality", 1, 1., 0.25, 4., "Number of depth layers. 1 is enough for most shots.");
    makeDivider(this, page, "camera_divider");
    _useCamera = makeBool(this, page, "use_camera", "use camera", true,
                          "With a camera connected: focus distance and size come from it (focal length, f-stop, focus distance, film back).");
    _multiply = makeDouble(this, page, "camera_multiply", "multiply size", 1, 1., 0., 4., "Changes the size that comes from the camera.");
    _unit = makeDouble(this, page, "unit_mm", "1 unit is (mm)", 1, 10., 1., 1000., "Size of a scene unit, for the camera: 10 = centimetres, 1000 = metres.");
    makeDivider(this, page, "shape_divider");
    _blades = makeInt(this, page, "blades", "blades", 1, 0, "0 = round, 5 to 9 = shape of a lens iris.");
    _roundness = makeDouble(this, page, "roundness", "roundness", 1, 0., 0., 1., "Curved blades.");
    _rotation = makeDouble(this, page, "rotation", "rotation", 1, 0., -180., 180., "Turns the blades (degrees).");
    _aspect = makeDouble(this, page, "aspect", "aspect", 1, 1., 0.25, 2., "Width of the blur against its height: 0.5 = anamorphic.");
}

bool
SolvDeepDefocus::makePicture(double time, ViewIdx view, Flat* rgba, std::vector<float>* /*depth*/, std::string* error)
{
    const DeepPtr d = deepInput(0, time, view, error);
    if (!d) {
        return false;
    }
    SolvDeep::Defocus o;
    o.focus = std::max( 1e-6, _focus.lock()->getValueAtTime(time) );
    o.size = std::max( 0., _size.lock()->getValueAtTime(time) );
    o.maxSize = std::max( 0.5, _most.lock()->getValueAtTime(time) );
    o.aspect = _aspect.lock()->getValueAtTime(time);
    o.blades = _blades.lock()->getValueAtTime(time);
    o.rotation = _rotation.lock()->getValueAtTime(time);
    o.roundness = _roundness.lock()->getValueAtTime(time);
    o.fill = _fill.lock()->getValueAtTime(time);
    o.quality = _quality.lock()->getValueAtTime(time);
    if ( _useCamera.lock()->getValueAtTime(time) && getInput(1) ) {
        Solv3D::Scene s;
        const Solv3D::Prim* p = inputScene(this, 1, time, &s) ? s.find( s.firstCamera() ) : 0;
        if ( !p || !p->camera ) {
            *error = "cam: no camera there";

            return false;
        }
        const Solv3D::Camera& c = *p->camera;
        RectI r;
        deepRegion(time, view, &r);
        const double f = c.focalLength;
        o.focus = std::max(1e-6, c.focusDistance);
        const double dist = std::max( f * 1.01, o.focus * std::max( 1e-6, _unit.lock()->getValueAtTime(time) ) );   // mm
        // diameter of the blur of the far distance on the film: f * f / (N * (dist - f))
        o.size = 0.5 * f * f / ( std::max(0.1, c.fStop) * (dist - f) ) / std::max(1e-3, c.horizontalAperture) * r.width() *
                 std::max( 0., _multiply.lock()->getValueAtTime(time) );
    }
    if (o.size <= 0.) {
        SolvDeep::flattenImage(*d, rgba, 0, SolvDeep::eDepthFront, threadedRows);

        return true;
    }

    return SolvDeep::defocus(*d, o, rgba, [this]() { return aborted(); }, threadedRows);
}

// ============================================================================ DeepSample
static const SolvDeepNode::Info&
sampleInfo()
{
    static const SolvDeepNode::Info i = {
        PLUGINID_SOLVDEEP_SAMPLE, "DeepSample",
        "Lists the samples of one pixel: drag the point in the viewer. Depth, colour, alpha and the extra channels (ids). The picture goes "
        "through unchanged.", { { "deep", false, true } }
    };

    return i;
}

SolvDeepSample::SolvDeepSample(NodePtr n)
    : SolvDeepNode( n, sampleInfo() )
    , _shownX(0)
    , _shownY(0)
{
}

void
SolvDeepSample::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepSample");
    KnobDoublePtr p = makeDouble(this, page, "position", "position", 2, 200., 0., 2000., "The pixel to look at.");
    p->setSpatial(true);
    p->setEvaluateOnChange(false);
    p->setHasHostOverlayHandle(true);
    _position = p;
    _update = makeButton(this, page, "update", "update", "Reads the values again.");
    _update.lock()->setEvaluateOnChange(false);
    KnobStringPtr v = AppManager::createKnob<KnobString>( this, std::string("samples") );
    v->setName("samples");
    v->setAsMultiLine();
    v->setIsPersistent(false);
    v->setEvaluateOnChange(false);
    v->setAnimationEnabled(false);
    page->addKnob(v);
    _values = v;
}

void
SolvDeepSample::refreshValues(double time, ViewIdx view, bool onlyIfReady)
{
    std::string err;
    const DeepPtr d = deepOf(getInput(0), time, view, &err, onlyIfReady);
    const double par = std::max( 1e-3, getAspectRatio(-1) );
    const double px = _position.lock()->getValueAtTime(time, 0) / par, py = _position.lock()->getValueAtTime(time, 1);
    if (!d) {
        if (!onlyIfReady) {
            _values.lock()->setValue( err.empty() ? std::string("nothing") : err );
        }

        return;
    }
    if ( onlyIfReady && (_shown.lock() == d) && (px == _shownX) && (py == _shownY) ) {
        return;
    }
    _shown = d;
    _shownX = px;
    _shownY = py;
    const int x = (int)std::floor(px), y = (int)std::floor(py);
    std::string s;
    char b[256];
    if ( !d->inside(x, y) || (d->start[d->index(x, y)] == d->start[d->index(x, y) + 1]) ) {
        s = "no samples here";
    } else {
        const size_t k = d->index(x, y), n = d->start[k + 1] - d->start[k];
        std::snprintf(b, sizeof(b), "%d samples at %d, %d\n", (int)n, x, y);
        s = b;
        for (size_t i = d->start[k]; i < d->start[k + 1]; ++i) {
            if (i - d->start[k] == 200) {
                s += "...\n";
                break;
            }
            const SolvDeep::Sample& q = d->samples[i];
            if (q.zb > q.z) {
                std::snprintf(b, sizeof(b), "%g to %g", q.z, q.zb);
            } else {
                std::snprintf(b, sizeof(b), "%g", q.z);
            }
            s += b;
            std::snprintf(b, sizeof(b), "   rgb %.4f %.4f %.4f   alpha %.4f", q.c[0], q.c[1], q.c[2], q.c[3]);
            s += b;
            for (const SolvDeep::Extra& e : d->extras) {
                std::snprintf(b, sizeof(b), "   %s %.8g", e.name.c_str(), e.v[i]);
                s += b;
            }
            s += "\n";
        }
    }
    _values.lock()->setValue(s);
}

bool
SolvDeepSample::knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec, double time, bool)
{
    if ( k == _update.lock().get() ) {
        refreshValues(time, ViewIdx(0), false);

        return true;
    }
    if ( ( k == _position.lock().get() ) && (reason != eValueChangedReasonTimeChanged) ) {
        refreshValues(time, ViewIdx(0), true);

        return true;
    }

    return false;
}

void
SolvDeepSample::drawOverlay(double time, const RenderScale &, ViewIdx view)
{
    refreshValues(time, view, true);
}

// ============================================================================ DeepToPoints
std::string
SolvDeepToPoints::getPluginDescription() const
{
    return "Shows the deep pixels as points in the 3D viewer, where they are in the scene: to check that renders and cameras fit together, "
           "and to place cards, lights and DeepMatte shapes. Needs the camera of the render.";
}

void
SolvDeepToPoints::initializeKnobs()
{
    KnobPagePtr page = makePage(this, "DeepToPoints");
    _prim.create(this, page, 2 /* subcomponent */);
    makeDivider(this, page, "points_divider");
    _detail = makeInt(this, page, "every", "every ... pixels", 1, 4, "1 = all the pixels. Larger = fewer points, faster.");
    _most = makeInt(this, page, "max_points", "max points", 1, 1000000, "Never more than this.");
    _firstOnly = makeBool(this, page, "first_only", "first surface only", false, "Only the closest sample of every pixel.");
    _minAlpha = makeDouble(this, page, "min_alpha", "min alpha", 1, 0.05, 0., 1., "Leaves out samples that are nearly invisible.");
    _pointSize = makeDouble(this, page, "point_size", "point size", 1, 2., 1., 10., "Size of the points in the 3D viewer (pixels).");
    _pointSize.lock()->setAnimationEnabled(false);
    _xf.create(this, page);
    _geo.create(this, page);
    _geo.createDisplay(this);
}

void
SolvDeepToPoints::buildScene(double t, Solv3D::Scene* scene)
{
    std::string err;
    const ViewIdx view(0);
    const DeepPtr d = SolvDeepNode::deepOf(getInput(0), t, view, &err);
    Solv3D::Scene cs;
    const bool cam = inputScene(this, 1, t, &cs);
    const std::string cp = cam ? cs.firstCamera() : std::string();
    const Solv3D::Prim* c = cam ? cs.find(cp) : 0;
    if ( !d || !c || !c->camera ) {
        return;
    }
    RectI r;
    if ( !SolvDeepNode::regionOf(getInput(0), t, view, &r) || r.isNull() ) {
        r = RectI(d->x1, d->y1, d->x2, d->y2);
    }
    Format pf;
    getApp()->getProject()->getProjectDefaultFormat(&pf);
    const Solv3D::Mat4 toView = cs.worldMatrix(cp).inverse();
    const Solv3D::Mat4 vp = c->camera->projection(r.width() * pf.getPixelAspectRatio() / r.height() ) * toView;
    const int every = _detail.lock()->getValueAtTime(t), most = std::max( 1, _most.lock()->getValueAtTime(t) );
    const bool one = _firstOnly.lock()->getValueAtTime(t);
    const double low = _minAlpha.lock()->getValueAtTime(t);
    std::ostringstream key;
    key.precision(12);
    key << every << ' ' << most << ' ' << one << ' ' << low;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            key << ' ' << vp.m[i][j];
        }
    }
    std::shared_ptr<Solv3D::Mesh> m;
    {
        std::lock_guard<std::mutex> l(_keptLock);
        if ( !_kept || ( key.str() != _keptKey ) || (_keptFrom.lock() != d) ) {
            const Solv3D::Mat4 back = vp.inverse();
            const std::vector<SolvDeep::Point> pts = SolvDeep::toPoints(*d, [&](double x, double y) {
                const double nx = (x - r.x1) / r.width() * 2. - 1., ny = (y - r.y1) / r.height() * 2. - 1.;
                const Solv3D::Vec3 a = back.point( Solv3D::Vec3(nx, ny, -1.) ), b = back.point( Solv3D::Vec3(nx, ny, 0.) );
                const double za = -toView.point(a).z, zb = -toView.point(b).z;
                const Solv3D::Vec3 dir = (b - a) * ( 1. / (std::fabs(zb - za) > 1e-12 ? zb - za : 1e-12) ), o = a - dir * za;
                SolvDeep::Ray q;
                for (int k = 0; k < 3; ++k) {
                    q.o[k] = o[k];
                    q.d[k] = dir[k];
                }

                return q;
            }, every, low, one, most);
            std::shared_ptr<Solv3D::Mesh> n = std::make_shared<Solv3D::Mesh>();
            n->points.reserve( pts.size() );
            n->pointColors.reserve( pts.size() );
            for (const SolvDeep::Point& p : pts) {
                n->points.push_back( Solv3D::Vec3(p.p[0], p.p[1], p.p[2]) );
                n->pointColors.push_back( Solv3D::Vec3(p.c[0], p.c[1], p.c[2]) );
            }
            _kept = n;
            _keptKey = key.str();
            _keptFrom = d;
        }
        m = std::make_shared<Solv3D::Mesh>(*_kept);
    }
    m->pointSize = _pointSize.lock()->getValue();
    const std::string pp = primPath();
    Solv3D::Prim& p = scene->define(pp, Solv3D::PrimType::Mesh);
    p.mesh = m;
    p.local = _xf.matrix(t);
    _geo.apply( scene, t, nodeName(), pp );
    _prim.apply(scene, t, pp);
}

NATRON_NAMESPACE_EXIT
