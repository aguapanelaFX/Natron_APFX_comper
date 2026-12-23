/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX: background thread that packs the least recently used images of the node cache (see SolvfxHalf.h) when the
// cache gets full, before images have to be thrown away.
#ifndef SOLVFX_CACHEPACKER_H
#define SOLVFX_CACHEPACKER_H

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

#include <QtCore/QThread>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

template <typename EntryType> class Cache;

class SolvfxCachePacker
    : public QThread
{
public:
    explicit SolvfxCachePacker(const std::shared_ptr<Cache<Image> >& cache) : _cache(cache), _on(true), _quit(false) {}
    virtual ~SolvfxCachePacker() { stop(); }

    void setEnabled(bool on) { _on = on; }
    void stop();

    static double startAt() { return 0.75; }    // part of the cache that is full
    static double stopAt() { return 0.65; }

protected:
    virtual void run() OVERRIDE FINAL;

private:
    std::shared_ptr<Cache<Image> > _cache;
    std::atomic<bool> _on;
    std::mutex _lock;
    std::condition_variable _wake;
    bool _quit;
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_CACHEPACKER_H
