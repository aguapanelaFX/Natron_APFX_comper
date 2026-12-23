/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// Python.h before any standard header
#include <Python.h>

#include "Engine/SolvfxCachePacker.h"

#include <chrono>

#include "Engine/Cache.h"
#include "Engine/Image.h"

NATRON_NAMESPACE_ENTER

void
SolvfxCachePacker::stop()
{
    {
        std::lock_guard<std::mutex> g(_lock);
        _quit = true;
    }
    _wake.notify_all();
    wait();
}

void
SolvfxCachePacker::run()
{
    bool busy = false;
    for (;;) {
        {
            std::unique_lock<std::mutex> g(_lock);
            if (!busy) {
                _wake.wait_for( g, std::chrono::milliseconds(200) );
            }
            if (_quit) {
                return;
            }
        }
        const double limit = (double)_cache->getMaximumMemorySize();
        const double used = limit > 0 ? _cache->getMemoryCacheSize() / limit : 0.;
        if ( !_on || ( used < (busy ? stopAt() : startAt()) ) ) {
            busy = false;
            continue;
        }
        // one image at a time: 'begin' keeps it from being used until it is packed
        ImagePtr image = _cache->solvfxFindIdle();
        busy = (bool)image;
        if (image) {
            image->solvfxPack();
        }
    }
}

NATRON_NAMESPACE_EXIT
