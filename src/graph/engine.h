// Graph A11y Kernel — KeyGraph engine (spec §5)
// Executes operations against a render callback and a GraphState. EVERY operation re-renders
// first, so it always acts on current reality. The kernel NEVER speaks — operations return
// what happened and the navigator composes speech.
#pragma once
#include <functional>
#include <memory>
#include <vector>
#include <unordered_set>
#include "graph_node.h"
#include "graph_state.h"
#include "result.h"

namespace graph {

// True if the node carries a non-empty "selected"-kind part (resolved live). Used by
// reconciliation so initial focus lands on the checked radio/current tab (§5.2).
inline bool NodeIsSelected(const GraphNode& n) {
    if (n.Vtable.Type) {
        for (const auto& p : n.Vtable.Type->Common)
            if (p.Kind == kind::Selected && p.Text) { std::string t = p.Text(); if (!t.empty()) return true; }
    }
    for (const auto& p : n.Vtable.Announcements)
        if (p.Kind == kind::Selected && p.Text) { std::string t = p.Text(); if (!t.empty()) return true; }
    return false;
}

class KeyGraph {
public:
    using RenderFn = std::function<std::unique_ptr<GraphRender>()>;

    KeyGraph(RenderFn render, GraphState* state)
        : renderFn_(std::move(render)), state_(state) {}

    // Rebuild the render and reconcile focus. Returns false when the screen declared nothing
    // (render is null) — focus state is left intact for the next good render (§4.7).
    bool Rerender() {
        std::unique_ptr<GraphRender> next = renderFn_();
        if (!next) return false;   // closed/empty; keep cursor state
        render_ = std::move(next);
        reconcile();
        return true;
    }

    const GraphRender* Render() const { return render_.get(); }
    const GraphNode* Current() const {
        if (!render_ || !state_->HasCur) return nullptr;
        return render_->Find(state_->CurKey);
    }

    // ---- Operations (§5.3) ------------------------------------------------
    MoveResult Move(Dir d) {
        if (!Rerender() || !state_->HasCur) return MoveResult::NotMoved(state_->CurKey);
        ControlId from = state_->CurKey;
        std::string label;
        if (stepInRender(d, label))
            return MoveResult::MovedTo(from, state_->CurKey, label);
        return MoveResult::NotMoved(from);
    }

    MoveResult MoveToEdge(Dir d) {
        if (!Rerender() || !state_->HasCur) return MoveResult::NotMoved(state_->CurKey);
        ControlId from = state_->CurKey;
        std::string label;
        while (stepInRender(d, label)) { /* keep going */ }
        return MoveResult::MovedTo(from, state_->CurKey, "");
    }

    MoveResult MoveStop(int delta, bool wrap) {
        if (!Rerender() || !state_->HasCur) return MoveResult::NotMoved(state_->CurKey);
        ControlId from = state_->CurKey;
        std::vector<std::string> stops = stopList();
        if (stops.empty()) return MoveResult::NotMoved(from);
        const GraphNode* cur = Current();
        std::string curStop = cur ? cur->StopKey : stops.front();
        int idx = indexOf(stops, curStop);
        if (idx < 0) idx = 0;
        int n = (int)stops.size();
        int ni = idx + delta;
        if (wrap) { ni = ((ni % n) + n) % n; }
        else if (ni < 0 || ni >= n) return MoveResult::NotMoved(from);
        ControlId landing = stopLanding(stops[ni]);
        if (landing.IsNull()) return MoveResult::NotMoved(from);
        setFocus(landing);
        return MoveResult::MovedTo(from, state_->CurKey, "");
    }

    MoveResult MoveRegion(int delta) {
        if (!Rerender() || !state_->HasCur) return MoveResult::NotMoved(state_->CurKey);
        ControlId from = state_->CurKey;
        const GraphNode* cur = Current();
        if (!cur) return MoveResult::NotMoved(from);
        std::string stop = cur->StopKey;
        std::vector<std::string> regions;
        for (const ControlId& id : render_->Order) {
            const GraphNode* n = render_->Find(id);
            if (!n || n->StopKey != stop || !n->HasRegion) continue;
            if (indexOf(regions, n->RegionKey) < 0) regions.push_back(n->RegionKey);
        }
        if (regions.empty()) return MoveResult::NotMoved(from);
        std::string curRegion = cur->HasRegion ? cur->RegionKey : std::string();
        int idx = indexOf(regions, curRegion);
        if (idx < 0) idx = 0;
        int ni = idx + delta;
        if (ni < 0 || ni >= (int)regions.size()) return MoveResult::NotMoved(from);
        ControlId landing = firstInRegion(stop, regions[ni]);
        if (landing.IsNull()) return MoveResult::NotMoved(from);
        setFocus(landing);
        return MoveResult::MovedTo(from, state_->CurKey, "");
    }

    MoveResult Focus(const ControlId& id) {
        if (!Rerender()) return MoveResult::NotMoved(state_->CurKey);
        ControlId from = state_->CurKey;
        if (render_->Find(id)) { setFocus(id); return MoveResult::MovedTo(from, state_->CurKey, ""); }
        return MoveResult::NotMoved(from);
    }

    // Tier-1 sync used when the game itself moves selection (§5.3).
    MoveResult FocusByReference(const void* ref) {
        if (!Rerender()) return MoveResult::NotMoved(state_->CurKey);
        ControlId from = state_->CurKey;
        for (const auto& kv : render_->Nodes) {
            if (kv.second.Id.Reference == ref && ref != nullptr) {
                setFocus(kv.second.Id);
                return MoveResult::MovedTo(from, state_->CurKey, "");
            }
        }
        return MoveResult::NotMoved(from);
    }

    // ---- Tree operations (§5.3) -------------------------------------------
    TreeResult TreeRight() {
        TreeResult res;
        if (!Rerender() || !state_->HasCur) { res.Outcome = TreeOutcome::NotMoved; return res; }
        res.From = state_->CurKey;
        const GraphNode* node = Current();
        if (!node) { res.Outcome = TreeOutcome::NotMoved; return res; }

        if (node->Expandable && !node->Expanded) {
            ControlId gid = node->Id;
            if (node->Vtable.OnExpand) node->Vtable.OnExpand();
            else state_->SetExpanded(gid, true);
            Rerender();
            if (!hasFocusableChild(gid)) {           // expansion yielded nothing
                const GraphNode* g2 = render_->Find(gid);
                if (g2 && g2->Vtable.OnCollapse) g2->Vtable.OnCollapse();
                else state_->SetExpanded(gid, false);
                Rerender();
                res.Outcome = TreeOutcome::EmptyGroup; res.To = state_->CurKey; return res;
            }
            res.Outcome = TreeOutcome::Expanded; res.To = state_->CurKey; return res;
        }
        if (node->Expandable && node->Expanded) {
            ControlId child = firstFocusableChild(node->Id);
            if (!child.IsNull()) { setFocus(child); res.Outcome = TreeOutcome::Moved; res.To = state_->CurKey; return res; }
            res.Outcome = TreeOutcome::Leaf; res.To = state_->CurKey; return res;
        }
        res.Outcome = TreeOutcome::Leaf; res.To = state_->CurKey;
        return res;
    }

    TreeResult TreeLeft() {
        TreeResult res;
        if (!Rerender() || !state_->HasCur) { res.Outcome = TreeOutcome::NotMoved; return res; }
        res.From = state_->CurKey;
        const GraphNode* node = Current();
        if (!node) { res.Outcome = TreeOutcome::NotMoved; return res; }

        if (node->Expandable && node->Expanded) {
            ControlId gid = node->Id;
            if (node->Vtable.OnCollapse) node->Vtable.OnCollapse();
            else state_->SetExpanded(gid, false);
            Rerender();   // focus stays on the header by identity via reconcile
            res.Outcome = TreeOutcome::Collapsed; res.To = state_->CurKey; return res;
        }
        // Ascend to the nearest focusable ancestor.
        const GraphNode* n = node;
        while (n && n->HasParent) {
            const GraphNode* p = render_->Find(n->Parent);
            if (!p) break;
            if (p->Focusable) { setFocus(p->Id); res.Outcome = TreeOutcome::Moved; res.To = state_->CurKey; return res; }
            n = p;
        }
        res.Outcome = TreeOutcome::NotMoved; res.To = state_->CurKey;
        return res;
    }

    MoveResult MoveToSiblingEdge(bool first) {
        if (!Rerender() || !state_->HasCur) return MoveResult::NotMoved(state_->CurKey);
        ControlId from = state_->CurKey;
        const GraphNode* cur = Current();
        if (!cur) return MoveResult::NotMoved(from);
        ControlId target; bool have = false;
        for (const ControlId& id : render_->Order) {
            const GraphNode* n = render_->Find(id);
            if (!n || !n->Focusable) continue;
            if (n->HasParent != cur->HasParent) continue;
            if (cur->HasParent && !(n->Parent == cur->Parent)) continue;
            if (!have || first == false) { target = id; have = true; if (first) break; }
        }
        if (!have) return MoveResult::NotMoved(from);
        setFocus(target);
        return MoveResult::MovedTo(from, state_->CurKey, "");
    }

    // ---- Behavior invokers (§5.3): false = the node has no such slot -------
    bool Activate()      { const GraphNode* n = act(); if (n && n->Vtable.OnActivate)      { n->Vtable.OnActivate(); return true; } return false; }
    bool Secondary()     { const GraphNode* n = act(); if (n && n->Vtable.OnSecondary)     { n->Vtable.OnSecondary(); return true; } return false; }
    bool ActivateShift() { const GraphNode* n = act(); if (n && n->Vtable.OnActivateShift) { n->Vtable.OnActivateShift(); return true; } return false; }
    bool ActivateCtrl()  { const GraphNode* n = act(); if (n && n->Vtable.OnActivateCtrl)  { n->Vtable.OnActivateCtrl(); return true; } return false; }
    bool Tooltip()       { const GraphNode* n = act(); if (n && n->Vtable.OnTooltip)       { n->Vtable.OnTooltip(); return true; } return false; }
    bool TryAdjust(int sign, bool large) {
        const GraphNode* n = act(); if (n && n->Vtable.OnAdjust) { n->Vtable.OnAdjust(sign, large); return true; } return false;
    }

    // ---- The down-right total order (§5.1). Exposed for tests. -------------
    static std::vector<ControlId> ComputeOrder(const GraphRender& r) {
        std::vector<ControlId> order;
        std::unordered_set<ControlId> seen;
        std::vector<ControlId> downFringe;
        if (r.HasStartKey) downFringe.push_back(r.StartKey);

        for (size_t fi = 0; fi < downFringe.size(); ++fi) {
            ControlId k = downFringe[fi];
            while (seen.find(k) == seen.end()) {
                seen.insert(k);
                order.push_back(k);
                const GraphNode* n = r.Find(k);
                if (!n) break;
                const Edge& down = n->Transition(Dir::Down);
                if (down.Present) downFringe.push_back(down.Dest);
                const Edge& right = n->Transition(Dir::Right);
                if (right.Present) k = right.Dest;
                else break;
            }
        }
        // Append every declared node not yet seen, in declaration order (keeps order total).
        for (const ControlId& id : r.Order)
            if (seen.find(id) == seen.end()) { seen.insert(id); order.push_back(id); }
        return order;
    }

private:
    RenderFn renderFn_;
    GraphState* state_;
    std::unique_ptr<GraphRender> render_;

    const GraphNode* act() { if (!Rerender() || !state_->HasCur) return nullptr; return Current(); }

    void setFocus(const ControlId& id) {
        const GraphNode* n = render_->Find(id);
        if (!n) return;
        state_->CurKey = n->Id;   // carries the Reference for tier-1 recovery
        state_->HasCur = true;
        state_->StopMemory[n->StopKey] = n->Id;
    }

    bool stepInRender(Dir d, std::string& labelOut) {
        const GraphNode* n = Current();
        if (!n) return false;
        const Edge& e = n->Transition(d);
        if (!e.Present || !render_->Find(e.Dest)) return false;
        labelOut = e.TransitionLabel;
        setFocus(e.Dest);
        return true;
    }

    // §5.2 focus reconciliation.
    void reconcile() {
        ControlId resolved; bool have = false;

        if (state_->HasNextSuggested) {
            if (render_->Find(state_->NextSuggestedMove)) { resolved = state_->NextSuggestedMove; have = true; }
            state_->HasNextSuggested = false;   // consumed either way
        }

        if (!have && state_->HasCur) {
            // Tier 1: an object that moved (structural key changed) — match by Reference.
            if (state_->CurKey.Reference != nullptr) {
                for (const auto& kv : render_->Nodes)
                    if (kv.second.Id.Reference == state_->CurKey.Reference) { resolved = kv.second.Id; have = true; break; }
            }
            // Tier 2: the same structural key (object rebuilt).
            if (!have && render_->Find(state_->CurKey)) { resolved = state_->CurKey; have = true; }
            // Fallback: nearest survivor walking backward through the previous order.
            if (!have) {
                int i = indexOf(state_->KeyOrder, state_->CurKey);
                for (int j = i; j >= 0; --j)
                    if (render_->Find(state_->KeyOrder[j])) { resolved = state_->KeyOrder[j]; have = true; break; }
            }
        }

        if (!have) {
            // First render / all gone: the selected member of the start node's stop, else start.
            if (render_->HasStartKey) {
                const GraphNode* start = render_->Find(render_->StartKey);
                std::string stop = start ? start->StopKey : std::string();
                ControlId sel = selectedInStop(stop);
                resolved = sel.IsNull() ? render_->StartKey : sel;
                have = true;
            }
        }

        if (have) {
            const GraphNode* n = render_->Find(resolved);
            if (n) {
                state_->CurKey = n->Id;
                state_->HasCur = true;
                state_->StopMemory[n->StopKey] = n->Id;
            }
        }
        state_->KeyOrder = ComputeOrder(*render_);
    }

    // ---- lookups ----------------------------------------------------------
    static int indexOf(const std::vector<std::string>& v, const std::string& s) {
        for (int i = 0; i < (int)v.size(); ++i) if (v[i] == s) return i;
        return -1;
    }
    static int indexOf(const std::vector<ControlId>& v, const ControlId& id) {
        for (int i = 0; i < (int)v.size(); ++i) if (v[i] == id) return i;
        return -1;
    }

    std::vector<std::string> stopList() const {
        std::vector<std::string> stops;
        for (const ControlId& id : render_->Order) {
            const GraphNode* n = render_->Find(id);
            if (n && indexOf(stops, n->StopKey) < 0) stops.push_back(n->StopKey);
        }
        return stops;
    }

    ControlId selectedInStop(const std::string& stop) const {
        for (const ControlId& id : render_->Order) {
            const GraphNode* n = render_->Find(id);
            if (n && n->StopKey == stop && NodeIsSelected(*n)) return id;
        }
        return ControlId();
    }
    ControlId firstInStop(const std::string& stop) const {
        for (const ControlId& id : render_->Order) {
            const GraphNode* n = render_->Find(id);
            if (n && n->StopKey == stop) return id;
        }
        return ControlId();
    }
    ControlId stopLanding(const std::string& stop) const {
        auto it = state_->StopMemory.find(stop);
        if (it != state_->StopMemory.end()) {
            const GraphNode* n = render_->Find(it->second);
            if (n && n->StopKey == stop) return it->second;
        }
        ControlId sel = selectedInStop(stop);
        if (!sel.IsNull()) return sel;
        return firstInStop(stop);
    }
    ControlId firstInRegion(const std::string& stop, const std::string& region) const {
        for (const ControlId& id : render_->Order) {
            const GraphNode* n = render_->Find(id);
            if (n && n->StopKey == stop && n->HasRegion && n->RegionKey == region) return id;
        }
        return ControlId();
    }

    bool hasFocusableChild(const ControlId& parent) const {
        for (const auto& kv : render_->Nodes)
            if (kv.second.Focusable && kv.second.HasParent && kv.second.Parent == parent) return true;
        return false;
    }
    ControlId firstFocusableChild(const ControlId& parent) const {
        for (const ControlId& id : render_->Order) {
            const GraphNode* n = render_->Find(id);
            if (n && n->Focusable && n->HasParent && n->Parent == parent) return id;
        }
        return ControlId();
    }
};

} // namespace graph
