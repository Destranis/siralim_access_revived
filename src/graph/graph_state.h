// Graph A11y Kernel — GraphState (spec §3.6): the ONLY persistent thing.
// The cursor that survives between renders. One per live screen.
#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include "control_id.h"

namespace graph {

struct GraphState {
    // The focused control's id (carrying its Reference for tier-1 recovery).
    ControlId CurKey;
    bool      HasCur = false;

    // The total traversal order computed from the previous render (nearest-survivor recovery).
    std::vector<ControlId> KeyOrder;

    // A one-shot "focus here next render if present" request (consumed either way).
    ControlId NextSuggestedMove;
    bool      HasNextSuggested = false;

    // Remembered position per Tab-stop (where Tab lands when cycling back in), keyed by StopKey.
    std::unordered_map<std::string, ControlId> StopMemory;

    // The set of expanded group ids. Screens hold no tree state of their own.
    std::unordered_set<ControlId> Expanded;

    void Clear() {
        CurKey = ControlId();
        HasCur = false;
        KeyOrder.clear();
        NextSuggestedMove = ControlId();
        HasNextSuggested = false;
        // StopMemory and Expanded persist across a blur; the navigator decides when to reset.
    }

    bool IsExpanded(const ControlId& id) const {
        return Expanded.find(id) != Expanded.end();
    }
    void SetExpanded(const ControlId& id, bool expanded) {
        if (expanded) Expanded.insert(id);
        else          Expanded.erase(id);
    }
};

} // namespace graph
