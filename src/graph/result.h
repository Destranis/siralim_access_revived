// Graph A11y Kernel — operation results (spec §5.3)
#pragma once
#include <string>
#include "control_id.h"

namespace graph {

// Every navigation operation returns what happened; the navigator composes speech.
// "Not moved" (at an edge / empty graph) returns To == From.
struct MoveResult {
    bool        Moved = false;
    ControlId   From;
    ControlId   To;
    std::string TransitionLabel;  // the crossed edge's spoken label, if any

    static MoveResult NotMoved(const ControlId& at) {
        MoveResult r; r.Moved = false; r.From = at; r.To = at; return r;
    }
    static MoveResult MovedTo(const ControlId& from, const ControlId& to, std::string label = std::string()) {
        MoveResult r; r.Moved = (from != to); r.From = from; r.To = to; r.TransitionLabel = std::move(label); return r;
    }
};

// Tree operations (Right/Left semantics for expandable groups, spec §5.3).
enum class TreeOutcome {
    Moved,       // descended / ascended / moved to sibling
    Expanded,    // a collapsed group was expanded
    Collapsed,   // an expanded group was collapsed
    EmptyGroup,  // expansion yielded no children; auto-recollapsed
    Leaf,        // nothing to descend (consume)
    NotMoved     // no applicable action
};

struct TreeResult {
    TreeOutcome Outcome = TreeOutcome::NotMoved;
    ControlId   From;
    ControlId   To;
    std::string TransitionLabel;
};

} // namespace graph
