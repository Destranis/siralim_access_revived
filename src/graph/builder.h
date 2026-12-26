// Graph A11y Kernel — GraphBuilder (spec §4)
// Turns a screen's declarations into a GraphRender. Two construction styles, freely mixable:
// menu mode (rows wired automatically) and raw mode (arbitrary topologies).
#pragma once
#include <memory>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <stdexcept>
#include "graph_node.h"
#include "graph_state.h"

namespace graph {

class GraphBuilder {
public:
    // The state provides the persistent expansion set (group Expanded defaults) and nothing else.
    explicit GraphBuilder(const GraphState* state = nullptr) : state_(state) {}

    // ---- Tab-stops and regions (§4.3) -------------------------------------
    void BeginStop(const std::string& key = std::string()) {
        ++stopOrdinal_;
        curStopKey_ = key.empty() ? ("__stop" + std::to_string(stopOrdinal_)) : key;
        curRegionKey_.clear();
        curHasRegion_ = false;
        closeRow();
    }
    void SetRegion(const std::string& key) {
        curRegionKey_ = key;
        curHasRegion_ = true;
    }

    // ---- Parent stack: contexts and groups (§4.4) -------------------------
    // A non-focusable level of presentation hierarchy ("Difficulty settings, list").
    void PushContext(const std::string& label, const std::string& role = std::string()) {
        ensureStop();
        std::string parentPath = frames_.empty() ? std::string() : frames_.back().ctxPath;
        std::string path = parentPath + "/" + label;
        ControlId id = ControlId::Structural("ctx:" + path);

        NodeVtable vt;
        vt.Announcements.push_back(NodeAnnouncement::Fixed(label, kind::Label));
        if (!role.empty())
            vt.Announcements.push_back(NodeAnnouncement::Fixed(role, kind::Role));

        addDecl(id, vt, /*focusable*/false, /*expandable*/false, /*expanded*/false,
                /*isRaw*/false, /*rowId*/-1, /*col*/-1);

        Frame f;
        f.id = id; f.isGroup = false; f.blocks = false; f.ctxPath = path;
        frames_.push_back(f);
    }
    void PopContext() {
        if (frames_.empty() || frames_.back().isGroup)
            throw std::logic_error("PopContext without matching PushContext");
        popFrame();
    }

    // A focusable, expandable group header (a tree section). expanded: -1 = auto, 0/1 = explicit.
    void BeginGroup(const ControlId& id, const NodeVtable& vt, int expanded = -1) {
        ensureStop();
        bool exp;
        if (expanded >= 0)          exp = (expanded != 0);
        else if (state_)            exp = state_->IsExpanded(id);
        else                        exp = false;

        // The header itself is a single-item row at the current level.
        int rid = newRow(std::string());
        addDecl(id, vt, /*focusable*/true, /*expandable*/true, exp,
                /*isRaw*/false, rid, /*col*/0, /*expandedGroup*/true);
        rows_[rid].items.push_back(decls_.size() - 1);

        Frame f;
        f.id = id; f.isGroup = true; f.blocks = !exp;
        f.ctxPath = frames_.empty() ? id.StructuralKey : frames_.back().ctxPath;
        frames_.push_back(f);
        if (f.blocks) ++suppressCount_;
    }
    void EndGroup() {
        if (frames_.empty() || !frames_.back().isGroup)
            throw std::logic_error("EndGroup without matching BeginGroup");
        if (frames_.back().blocks) --suppressCount_;
        popFrame();
    }

    // ---- Menu mode (§4.1) -------------------------------------------------
    void BeginRow(const std::string& rowKey = std::string()) {
        ensureStop();   // must precede newRow so a lazy BeginStop can't later close this row
        closeRow();
        curRowId_ = newRow(rowKey);
        rowOpen_ = true;
    }
    void EndRow() {
        rowOpen_ = false;
        curRowId_ = -1;
    }
    // Add a control to the current row, or as a single-item row when no row is open.
    ControlId Add(const ControlId& id, const NodeVtable& vt) {
        ensureStop();
        int rid;
        if (rowOpen_) {
            rid = curRowId_;
        } else {
            rid = newRow(std::string());  // implicit single-item row
        }
        int col = (int)rows_[rid].items.size();
        addDecl(id, vt, /*focusable*/true, /*expandable*/false, /*expanded*/false,
                /*isRaw*/false, rid, col);
        rows_[rid].items.push_back(decls_.size() - 1);
        return id;
    }

    // ---- Raw mode (§4.2) --------------------------------------------------
    ControlId AddNode(const ControlId& id, const NodeVtable& vt) {
        ensureStop();
        addDecl(id, vt, /*focusable*/true, /*expandable*/false, /*expanded*/false,
                /*isRaw*/true, /*rowId*/-1, /*col*/-1);
        return id;
    }
    void Connect(const ControlId& from, Dir dir, const ControlId& to,
                 const std::string& label = std::string()) {
        RawEdge e; e.from = from; e.dir = dir; e.to = to; e.label = label;
        rawEdges_.push_back(e);
    }

    // The current parent suppresses child "n of m" positions (§4.6).
    void SuppressChildPositions() {
        if (!frames_.empty())
            suppressPos_.insert(frames_.back().id.StructuralKey);
    }

    // ---- Build (§4.7) -----------------------------------------------------
    // Returns null when the screen declared nothing (caller treats as closed/empty).
    // Throws std::logic_error on a structural error (duplicate id, empty announcements,
    // unclosed row/group). The navigator isolates the throw (§7.8).
    std::unique_ptr<GraphRender> Build() {
        if (rowOpen_)      throw std::logic_error("Build with an unclosed row");
        if (!frames_.empty()) throw std::logic_error("Build with an unclosed group/context");
        if (duplicateId_)  throw std::logic_error("Build with duplicate ControlId: " + dupKey_);
        if (decls_.empty()) return nullptr;

        auto render = std::make_unique<GraphRender>();

        // 1. Materialize emitted nodes.
        for (const Decl& d : decls_) {
            if (!d.emitted) continue;
            if (d.vt.Announcements.empty())
                throw std::logic_error("Node without an announcement part: " + d.id.StructuralKey);
            GraphNode n;
            n.Id = d.id;
            n.Vtable = d.vt;
            n.Parent = d.parent;
            n.HasParent = d.hasParent;
            n.Focusable = d.focusable;
            n.Expandable = d.expandable;
            n.Expanded = d.expanded;
            n.StopKey = d.stopKey;
            n.RegionKey = d.regionKey;
            n.HasRegion = d.hasRegion;
            render->Nodes[d.id] = n;
        }

        // 2. Declaration order (focusable emitted nodes), StartKey.
        for (const Decl& d : decls_) {
            if (d.emitted && d.focusable) {
                render->Order.push_back(d.id);
                if (!render->HasStartKey) { render->StartKey = d.id; render->HasStartKey = true; }
            }
        }

        // 3. Menu wiring.
        wireRows(*render);

        // 4. Raw edges (explicit Connect wins; edges to undeclared nodes silently dropped).
        for (const RawEdge& e : rawEdges_) {
            if (render->Find(e.from) && render->Find(e.to))
                setEdge(*render, e.from, e.dir, e.to, e.label);
        }

        // 5. Position stamping.
        stampPositions(*render);

        return render;
    }

private:
    struct Decl {
        ControlId id; NodeVtable vt;
        ControlId parent; bool hasParent = false;
        bool focusable = true;
        bool expandable = false, expanded = false;
        std::string stopKey; int stopOrdinal = 0;
        std::string regionKey; bool hasRegion = false;
        int rowId = -1, col = -1;
        bool emitted = true;
        bool isRaw = false;
    };
    struct RowRec {
        int id = -1;
        ControlId parent; bool hasParent = false;
        int stopOrdinal = 0;
        std::string rowKey;
        std::vector<size_t> items;  // indices into decls_
    };
    struct Frame {
        ControlId id;
        bool isGroup = false;
        bool blocks = false;      // a collapsed group suppresses its subtree
        std::string ctxPath;      // for label-pathed context ids
    };
    struct RawEdge { ControlId from; Dir dir; ControlId to; std::string label; };

    const GraphState* state_;
    std::vector<Decl> decls_;
    std::vector<RowRec> rows_;
    std::vector<Frame> frames_;
    std::vector<RawEdge> rawEdges_;
    std::unordered_map<std::string, int> idSeen_;   // dup detection
    std::unordered_set<std::string> suppressPos_;

    int stopOrdinal_ = -1;
    std::string curStopKey_;
    std::string curRegionKey_;
    bool curHasRegion_ = false;

    int  curRowId_ = -1;
    bool rowOpen_ = false;
    int  suppressCount_ = 0;
    bool duplicateId_ = false;
    std::string dupKey_;

    void ensureStop() { if (stopOrdinal_ < 0) BeginStop(); }
    void closeRow() { rowOpen_ = false; curRowId_ = -1; }

    int newRow(const std::string& rowKey) {
        RowRec r;
        r.id = (int)rows_.size();
        r.parent = frames_.empty() ? ControlId() : frames_.back().id;
        r.hasParent = !frames_.empty();
        r.stopOrdinal = stopOrdinal_;
        r.rowKey = rowKey;
        rows_.push_back(r);
        return r.id;
    }

    void popFrame() { frames_.pop_back(); }

    void addDecl(const ControlId& id, const NodeVtable& vt, bool focusable, bool expandable,
                 bool expanded, bool isRaw, int rowId, int col, bool /*expandedGroup*/ = false) {
        if (idSeen_.count(id.StructuralKey)) {
            if (!duplicateId_) { duplicateId_ = true; dupKey_ = id.StructuralKey; }
        } else {
            idSeen_[id.StructuralKey] = (int)decls_.size();
        }
        Decl d;
        d.id = id; d.vt = vt;
        d.hasParent = !frames_.empty();
        d.parent = d.hasParent ? frames_.back().id : ControlId();
        d.focusable = focusable;
        d.expandable = expandable;
        d.expanded = expanded;
        d.stopKey = curStopKey_;
        d.stopOrdinal = stopOrdinal_;
        d.regionKey = curRegionKey_;
        d.hasRegion = curHasRegion_;
        d.rowId = rowId; d.col = col;
        d.isRaw = isRaw;
        d.emitted = (suppressCount_ == 0);
        decls_.push_back(d);
    }

    static void setEdge(GraphRender& r, const ControlId& from, Dir dir,
                        const ControlId& to, const std::string& label) {
        GraphNode* n = r.Find(from);
        if (!n) return;
        Edge& e = n->Transition(dir);
        e.Present = true; e.Dest = to; e.TransitionLabel = label;
    }

    // Emitted focusable decl indices of a row, in column order.
    std::vector<size_t> rowItems(const RowRec& row) const {
        std::vector<size_t> out;
        for (size_t di : row.items)
            if (decls_[di].emitted && decls_[di].focusable) out.push_back(di);
        return out;
    }

    void wireRows(GraphRender& render) {
        // Left/Right within each row.
        for (const RowRec& row : rows_) {
            std::vector<size_t> items = rowItems(row);
            for (size_t i = 0; i + 1 < items.size(); ++i) {
                setEdge(render, decls_[items[i]].id,     Dir::Right, decls_[items[i + 1]].id, "");
                setEdge(render, decls_[items[i + 1]].id, Dir::Left,  decls_[items[i]].id,     "");
            }
        }
        // Up/Down between consecutive rows sharing (parent, stop).
        std::unordered_map<std::string, std::vector<int>> groups;  // key -> row ids in decl order
        std::vector<std::string> groupOrder;
        for (const RowRec& row : rows_) {
            if (rowItems(row).empty()) continue;
            std::string key = std::to_string(row.stopOrdinal) + "|" +
                              (row.hasParent ? row.parent.StructuralKey : std::string());
            if (!groups.count(key)) groupOrder.push_back(key);
            groups[key].push_back(row.id);
        }
        for (const std::string& key : groupOrder) {
            const std::vector<int>& rids = groups[key];
            for (size_t k = 0; k + 1 < rids.size(); ++k)
                chainRows(render, rows_[rids[k]], rows_[rids[k + 1]]);
        }
    }

    void chainRows(GraphRender& render, const RowRec& a, const RowRec& b) {
        std::vector<size_t> ai = rowItems(a);
        std::vector<size_t> bi = rowItems(b);
        if (ai.empty() || bi.empty()) return;
        bool sameKey = !a.rowKey.empty() && a.rowKey == b.rowKey;
        for (size_t i = 0; i < ai.size(); ++i) {
            size_t tgt = (sameKey && i < bi.size()) ? bi[i] : bi[0];
            setEdge(render, decls_[ai[i]].id, Dir::Down, decls_[tgt].id, "");
        }
        for (size_t j = 0; j < bi.size(); ++j) {
            size_t tgt = (sameKey && j < ai.size()) ? ai[j] : ai[0];
            setEdge(render, decls_[bi[j]].id, Dir::Up, decls_[tgt].id, "");
        }
    }

    void stampPositions(GraphRender& render) {
        // Multi-item rows: position within the row.
        for (const RowRec& row : rows_) {
            if (row.hasParent && suppressPos_.count(row.parent.StructuralKey)) continue;
            std::vector<size_t> items = rowItems(row);
            if (items.size() > 1) {
                for (size_t k = 0; k < items.size(); ++k) {
                    GraphNode* n = render.Find(decls_[items[k]].id);
                    if (n) { n->PositionIndex = (int)k + 1; n->PositionCount = (int)items.size(); }
                }
            }
        }
        // Single-item rows: position among the vertical siblings sharing (parent, stop).
        std::unordered_map<std::string, std::vector<size_t>> verticals;  // key -> decl indices
        std::vector<std::string> order;
        for (const RowRec& row : rows_) {
            std::vector<size_t> items = rowItems(row);
            if (items.size() != 1) continue;  // multi-item rows use horizontal positions
            if (row.hasParent && suppressPos_.count(row.parent.StructuralKey)) continue;
            std::string key = std::to_string(row.stopOrdinal) + "|" +
                              (row.hasParent ? row.parent.StructuralKey : std::string());
            if (!verticals.count(key)) order.push_back(key);
            verticals[key].push_back(items[0]);
        }
        for (const std::string& key : order) {
            const std::vector<size_t>& list = verticals[key];
            if (list.size() <= 1) continue;
            for (size_t k = 0; k < list.size(); ++k) {
                GraphNode* n = render.Find(decls_[list[k]].id);
                if (n) { n->PositionIndex = (int)k + 1; n->PositionCount = (int)list.size(); }
            }
        }
    }
};

} // namespace graph
