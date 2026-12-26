// Graph A11y Kernel — the announcer (spec §6)
// Turns focus changes into spoken lines: effective announcements, leaf readout, and the
// path-diff algorithm. Localized wording (P7) and per-part verbosity (P8) are pluggable.
#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <functional>
#include <unordered_set>
#include "graph_node.h"

namespace graph {

struct AnnouncerConfig {
    bool SpeakPositions = true;                                  // user toggle (P8)
    std::string ExpandedWord  = "expanded";                     // localized (P7)
    std::string CollapsedWord = "collapsed";
    std::function<std::string(int index, int count)> Position =  // "n of m", localized (P7)
        [](int i, int n) { return std::to_string(i) + " of " + std::to_string(n); };
    // Per-part verbosity filter (P8): return false to drop a part. Null = keep all.
    std::function<bool(const GraphNode&, const NodeAnnouncement&)> Keep;
};

class Announcer {
public:
    explicit Announcer(AnnouncerConfig cfg = AnnouncerConfig()) : cfg_(std::move(cfg)) {}
    const AnnouncerConfig& Config() const { return cfg_; }

    // §6.1 Effective announcements: common parts merged with the node's own (node overrides a
    // common part of the same kind), sorted by the type's kind order (stable), then filtered.
    std::vector<NodeAnnouncement> Effective(const GraphNode& n) const {
        const ControlType* t = n.Vtable.Type;
        std::unordered_set<std::string> nodeKinds;
        for (const auto& p : n.Vtable.Announcements)
            if (!p.Kind.empty()) nodeKinds.insert(p.Kind);

        std::vector<NodeAnnouncement> merged;
        if (t) {
            for (const auto& c : t->Common)
                if (c.Kind.empty() || nodeKinds.find(c.Kind) == nodeKinds.end())
                    merged.push_back(c);   // kept unless the node overrides this kind
        }
        for (const auto& p : n.Vtable.Announcements) merged.push_back(p);

        // Stable sort by the type's kind order; unknown/absent kinds sort AFTER, keeping
        // their declaration order.
        const int BIG = 1 << 20;
        auto orderIndex = [&](const std::string& k) -> int {
            if (t && !k.empty()) {
                for (int i = 0; i < (int)t->Order.size(); ++i)
                    if (t->Order[i] == k) return i;
            }
            return BIG;
        };
        std::stable_sort(merged.begin(), merged.end(),
            [&](const NodeAnnouncement& a, const NodeAnnouncement& b) {
                return orderIndex(a.Kind) < orderIndex(b.Kind);
            });

        if (cfg_.Keep) {
            std::vector<NodeAnnouncement> filtered;
            for (const auto& p : merged) if (cfg_.Keep(n, p)) filtered.push_back(p);
            return filtered;
        }
        return merged;
    }

    // §6.3 A node's own readout (leaf text): effective parts resolved live, non-empty joined
    // with ", ", plus expansion state word and "n of m" position where applicable.
    std::string LeafReadout(const GraphNode& n) const {
        std::vector<std::string> segs;
        for (const auto& p : Effective(n)) {
            if (!p.Text) continue;
            std::string s = p.Text();
            if (!s.empty()) segs.push_back(s);
        }
        if (n.Expandable && !n.Vtable.SpeaksOwnExpansion)
            segs.push_back(n.Expanded ? cfg_.ExpandedWord : cfg_.CollapsedWord);
        if (cfg_.SpeakPositions && !n.Vtable.SpeaksOwnPosition && n.PositionCount > 1)
            segs.push_back(cfg_.Position(n.PositionIndex, n.PositionCount));
        return join(segs, ", ");
    }

    // §6.2 Path diffing — the spoken line for a focus change from `from` to `to`.
    // `transitionLabel` is the crossed edge's spoken label (from MoveResult), prepended.
    std::string PathDiff(const GraphRender& r, const GraphNode* from, const GraphNode* to,
                         const std::string& transitionLabel = std::string()) const {
        if (!to) return std::string();
        std::vector<const GraphNode*> toPath = pathOf(r, to);
        std::vector<const GraphNode*> fromPath = from ? pathOf(r, from) : std::vector<const GraphNode*>();

        // Common prefix length, comparing node identity level by level.
        size_t i = 0;
        while (i < toPath.size() && i < fromPath.size() && toPath[i]->Id == fromPath[i]->Id) ++i;

        std::vector<std::string> segs;
        if (i >= toPath.size()) {
            segs.push_back(LeafReadout(*to));                    // ascended, or same node
        } else {
            for (size_t j = i; j < toPath.size(); ++j) {
                // Skip a level whose label merely duplicates the next level down.
                if (j + 1 < toPath.size()) {
                    std::string lbl = labelOf(*toPath[j]);
                    if (!lbl.empty()) {
                        std::string nextLbl = labelOf(*toPath[j + 1]);
                        std::string nextReadout = LeafReadout(*toPath[j + 1]);
                        if (lbl == nextLbl || startsWith(nextReadout, lbl + ","))
                            continue;
                    }
                }
                segs.push_back(LeafReadout(*toPath[j]));
            }
        }
        std::string line = join(segs, ", ");
        if (!transitionLabel.empty())
            line = line.empty() ? transitionLabel : (transitionLabel + ", " + line);
        return line;
    }

private:
    AnnouncerConfig cfg_;

    // Ancestors of `node` (outermost first) followed by the node itself, via Parent pointers.
    static std::vector<const GraphNode*> pathOf(const GraphRender& r, const GraphNode* node) {
        std::vector<const GraphNode*> stack;
        const GraphNode* n = node;
        while (n) {
            stack.push_back(n);
            if (!n->HasParent) break;
            n = r.Find(n->Parent);
        }
        std::reverse(stack.begin(), stack.end());
        return stack;
    }

    // The node's label: the first "label"-kind part, else the first effective part.
    std::string labelOf(const GraphNode& n) const {
        std::vector<NodeAnnouncement> parts = Effective(n);
        for (const auto& p : parts)
            if (p.Kind == kind::Label && p.Text) { std::string s = p.Text(); if (!s.empty()) return s; }
        for (const auto& p : parts)
            if (p.Text) { std::string s = p.Text(); if (!s.empty()) return s; }
        return std::string();
    }

    static bool startsWith(const std::string& s, const std::string& prefix) {
        return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
    }
    static std::string join(const std::vector<std::string>& v, const std::string& sep) {
        std::string out;
        for (size_t i = 0; i < v.size(); ++i) { if (i) out += sep; out += v[i]; }
        return out;
    }
};

} // namespace graph
