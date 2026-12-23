/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX: which nodes keep their image in the node cache, from the measured render times.
//  - chain = time to rebuild a node's full image = its own time + the chains of its inputs that are not kept.
//  - a node is kept when its chain is slow enough. The chain of what comes after it then starts at 0 again, so a
//    slow node, or the last of many quick ones, becomes a checkpoint and the quick nodes in between cost no memory.
#ifndef SOLVFX_CACHEPOLICY_H
#define SOLVFX_CACHEPOLICY_H

#include <atomic>

struct SolvfxCachePolicy
{
    std::atomic<float> own{-1.f};    // seconds for the full image, < 0: never measured
    std::atomic<float> chain{-1.f};
    std::atomic<bool> kept{false};

    static float keepAbove() { return 0.04f; }  // start keeping
    static float dropBelow() { return 0.02f; }  // stop keeping (gap: no flicker between the two)
    static float cheapBelow() { return 0.01f; } // still images quicker than this are made again when needed

    // seconds: this render, scaled to the full image. inputsChain: sum over the inputs of 'toRebuild()'
    void measured(float seconds, float inputsChain)
    {
        const float before = own;
        // smoothed: other work on the computer makes single measures unreliable
        own = before < 0.f ? seconds : before * 0.6f + seconds * 0.4f;
        chain = own + inputsChain;
        if (kept) {
            kept = chain > dropBelow();
        } else {
            kept = chain > keepAbove();
        }
    }

    float toRebuild() const { return (kept || chain < 0.f) ? 0.f : chain.load(); }
    bool isCheap() const { return chain >= 0.f && chain < cheapBelow(); }
};

#endif // SOLVFX_CACHEPOLICY_H
