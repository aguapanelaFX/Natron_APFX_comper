/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (a Natron fork by AGUAPANELA FX), GPL v2 like Natron.
 * ***** END LICENSE BLOCK ***** */

#ifndef SOLVFX_KNOBORDER_H
#define SOLVFX_KNOBORDER_H

// SOLVFX: reorders the parameters of a page into a given order (names), keeping parameters that share a row
// together. Parameters not in the list keep their order after the listed ones; keepLast (if any) goes last.

#include <algorithm>
#include <string>
#include <vector>

#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

inline void
solvfxOrderKnobsInPage(KnobPage* page,
                       const char* const* order,
                       int nOrder,
                       const KnobIPtr& keepLast = KnobIPtr())
{
    if (!page) {
        return;
    }
    KnobsVec children = page->getChildren();
    std::vector<KnobsVec> rows;
    std::vector<int> rank;
    KnobsVec cur;
    for (std::size_t i = 0; i < children.size(); ++i) {
        if ( keepLast && (children[i] == keepLast) ) {
            continue;
        }
        cur.push_back(children[i]);
        if ( children[i]->isNewLineActivated() || (i + 1 == children.size()) ) {
            int r = nOrder;
            for (std::size_t j = 0; j < cur.size(); ++j) {
                for (int k = 0; k < nOrder; ++k) {
                    if (cur[j]->getName() == order[k]) {
                        r = std::min(r, k);
                        break;
                    }
                }
            }
            rows.push_back(cur);
            rank.push_back(r);
            cur.clear();
        }
    }
    if ( !cur.empty() ) {
        rows.push_back(cur);
        rank.push_back(nOrder);
    }
    std::vector<std::size_t> idx( rows.size() );
    for (std::size_t i = 0; i < idx.size(); ++i) {
        idx[i] = i;
    }
    std::stable_sort( idx.begin(), idx.end(), [&rank](std::size_t a, std::size_t b) { return rank[a] < rank[b]; } );
    for (std::size_t i = 0; i < children.size(); ++i) {
        page->removeKnob( children[i].get() );
    }
    for (std::size_t i = 0; i < idx.size(); ++i) {
        const KnobsVec& row = rows[ idx[i] ];
        for (std::size_t j = 0; j < row.size(); ++j) {
            row[j]->setParentKnob( KnobIPtr() );
            page->addKnob(row[j]);
        }
    }
    if (keepLast) {
        keepLast->setParentKnob( KnobIPtr() );
        page->addKnob(keepLast);
    }
}

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_KNOBORDER_H
