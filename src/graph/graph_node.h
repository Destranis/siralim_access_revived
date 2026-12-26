// Graph A11y Kernel — GraphNode, edges, and the render (spec §3.5)
#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include "control_id.h"
#include "vtable.h"

namespace graph {

// Directional edges. Order matters: used to index GraphNode::Transitions.
enum class Dir { Up = 0, Right = 1, Down = 2, Left = 3 };

inline Dir Opposite(Dir d) {
    switch (d) {
        case Dir::Up:    return Dir::Down;
        case Dir::Down:  return Dir::Up;
        case Dir::Left:  return Dir::Right;
        case Dir::Right: return Dir::Left;
    }
    return Dir::Up;
}

// An edge to a ControlId destination with an optional spoken transition label
// (a "lane change" line, spec §3.5).
struct Edge {
    bool        Present = false;
    ControlId   Dest;
    std::string TransitionLabel;
};

struct GraphNode {
    ControlId Id;
    NodeVtable Vtable;

    // Four directional transitions, indexed by (int)Dir.
    Edge Transitions[4];

    // Structural metadata (spec §3.5).
    ControlId Parent;                 // structural parent WITHIN THIS RENDER (see HasParent)
    bool      HasParent = false;      // false = top level
    bool      Focusable = true;       // false for pure-structure parents (labeled panels)

    bool      Expandable = false;     // tree group header
    bool      Expanded   = false;     // stamped at build time from the persistent expansion set

    std::string StopKey;              // the Tab-stop this node belongs to (§4.3)
    std::string RegionKey;            // optional sub-stop region for coarse jumps
    bool        HasRegion = false;

    int PositionIndex = 0;            // auto-stamped "n of m" (0 = none), §4.6
    int PositionCount = 0;

    const Edge& Transition(Dir d) const { return Transitions[(int)d]; }
    Edge&       Transition(Dir d)       { return Transitions[(int)d]; }
};

// One built snapshot. Rebuilt per operation and thrown away (spec §3.5, axiom A2).
struct GraphRender {
    std::unordered_map<ControlId, GraphNode> Nodes;  // keyed by ControlId (StructuralKey)
    std::vector<ControlId> Order;                    // declaration order (stop/region/search scan)
    ControlId StartKey;                              // where focus starts absent any prior position
    bool HasStartKey = false;

    const GraphNode* Find(const ControlId& id) const {
        auto it = Nodes.find(id);
        return it == Nodes.end() ? nullptr : &it->second;
    }
    GraphNode* Find(const ControlId& id) {
        auto it = Nodes.find(id);
        return it == Nodes.end() ? nullptr : &it->second;
    }
    bool Empty() const { return Nodes.empty(); }
};

} // namespace graph
