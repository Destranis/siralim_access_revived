// Graph A11y Kernel — conformance suite.
// Compiles graph/** STANDALONE (kernel/host boundary enforcement, spec §0/§10.4).
// Build:  g++ -std=c++17 -O2 -o graph_tests.exe graph_tests.cpp && ./graph_tests.exe
#include <cstdio>
#include <string>
#include <vector>
#include "graph/kernel.h"

using namespace graph;

static int g_tests = 0;
static int g_fails = 0;

#define CHECK(cond) do { \
    ++g_tests; \
    if (!(cond)) { ++g_fails; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_EQ_STR(a, b) do { \
    ++g_tests; \
    std::string _a = (a), _b = (b); \
    if (_a != _b) { ++g_fails; std::printf("  FAIL %s:%d  \"%s\" != \"%s\"\n", __FILE__, __LINE__, _a.c_str(), _b.c_str()); } \
} while (0)

// ---------------------------------------------------------------------------
// §3.1 ControlId — two-tier identity
// ---------------------------------------------------------------------------
static void test_control_id() {
    int objA = 1, objB = 2;

    // Equality is on StructuralKey ALONE.
    ControlId a = ControlId::Referenced(&objA, "row0");
    ControlId b = ControlId::Referenced(&objB, "row0");  // different ref, same key
    CHECK(a == b);   // same structural key => equal for map purposes

    ControlId c = ControlId::Structural("row1");
    CHECK(a != c);

    // ForObject encodes the pointer as its own structural key and keeps the reference.
    ControlId o = ControlId::ForObject(&objA);
    CHECK(o.Reference == &objA);
    CHECK(!o.StructuralKey.empty());

    // Null id.
    ControlId nil;
    CHECK(nil.IsNull());
    CHECK(!a.IsNull());

    // Hashable & usable as a map key.
    std::unordered_map<ControlId, int> m;
    m[a] = 7;
    CHECK(m.find(b) != m.end());  // b hashes/compares equal to a
    CHECK(m[b] == 7);
}

// ---------------------------------------------------------------------------
// §3.2 NodeAnnouncement — live parts
// ---------------------------------------------------------------------------
static void test_announcement() {
    int counter = 0;
    NodeAnnouncement live([&counter]() { return std::to_string(++counter); }, kind::Value, true);
    CHECK_EQ_STR(live.Text(), "1");
    CHECK_EQ_STR(live.Text(), "2");   // resolved live every time
    CHECK(live.Live);
    CHECK_EQ_STR(live.Kind, "value");

    NodeAnnouncement fixed = NodeAnnouncement::Fixed("Normal", kind::Label);
    CHECK_EQ_STR(fixed.Text(), "Normal");
    CHECK_EQ_STR(fixed.Kind, "label");
}

// ---------------------------------------------------------------------------
// §3.6 GraphState — expansion set
// ---------------------------------------------------------------------------
static void test_state_expansion() {
    GraphState st;
    ControlId g = ControlId::Structural("group1");
    CHECK(!st.IsExpanded(g));
    st.SetExpanded(g, true);
    CHECK(st.IsExpanded(g));
    st.SetExpanded(g, false);
    CHECK(!st.IsExpanded(g));
}

// A minimal vtable carrying just a label part.
static NodeVtable label(const std::string& text) {
    NodeVtable vt;
    vt.Announcements.push_back(NodeAnnouncement::Fixed(text, kind::Label));
    return vt;
}
static ControlId sid(const std::string& k) { return ControlId::Structural(k); }

// ---------------------------------------------------------------------------
// §4.1 Menu mode — a horizontal row wires Left/Right and stamps positions
// ---------------------------------------------------------------------------
static void test_builder_menu_row() {
    GraphBuilder b;
    b.BeginRow();
    b.Add(sid("a"), label("A"));
    b.Add(sid("b"), label("B"));
    b.Add(sid("c"), label("C"));
    b.EndRow();
    auto r = b.Build();
    CHECK(r != nullptr);
    const GraphNode* a = r->Find(sid("a"));
    const GraphNode* c = r->Find(sid("c"));
    CHECK(a && a->Transition(Dir::Right).Present);
    CHECK(a && a->Transition(Dir::Right).Dest == sid("b"));
    CHECK(a && !a->Transition(Dir::Left).Present);   // left edge is a hard stop
    CHECK(c && c->Transition(Dir::Left).Dest == sid("b"));
    CHECK(a && a->PositionIndex == 1 && a->PositionCount == 3);
    CHECK(c && c->PositionIndex == 3);
    CHECK_EQ_STR(r->StartKey.StructuralKey, "a");
}

// ---------------------------------------------------------------------------
// §4.1 Single-item rows chain vertically; §4.6 vertical positions
// ---------------------------------------------------------------------------
static void test_builder_vertical() {
    GraphBuilder b;
    b.Add(sid("x"), label("X"));
    b.Add(sid("y"), label("Y"));
    b.Add(sid("z"), label("Z"));
    auto r = b.Build();
    const GraphNode* x = r->Find(sid("x"));
    const GraphNode* y = r->Find(sid("y"));
    CHECK(x && x->Transition(Dir::Down).Dest == sid("y"));
    CHECK(y && y->Transition(Dir::Up).Dest == sid("x"));
    CHECK(y && y->Transition(Dir::Down).Dest == sid("z"));
    CHECK(x && x->PositionIndex == 1 && x->PositionCount == 3);
    CHECK(y && y->PositionIndex == 2);
    // No horizontal edges on a single-item row.
    CHECK(x && !x->Transition(Dir::Right).Present);
}

// ---------------------------------------------------------------------------
// §4.1 Column-preserving vertical navigation across rows sharing a row key
// ---------------------------------------------------------------------------
static void test_builder_column_preserving() {
    GraphBuilder b;
    b.BeginRow("grid"); b.Add(sid("r0c0"), label("00")); b.Add(sid("r0c1"), label("01")); b.EndRow();
    b.BeginRow("grid"); b.Add(sid("r1c0"), label("10")); b.Add(sid("r1c1"), label("11")); b.EndRow();
    auto r = b.Build();
    const GraphNode* c1 = r->Find(sid("r0c1"));
    CHECK(c1 && c1->Transition(Dir::Down).Dest == sid("r1c1"));  // column preserved

    // Without a shared row key, Down lands on the row's first item.
    GraphBuilder b2;
    b2.BeginRow("");  b2.Add(sid("p0"), label("p0")); b2.Add(sid("p1"), label("p1")); b2.EndRow();
    b2.BeginRow("");  b2.Add(sid("q0"), label("q0")); b2.Add(sid("q1"), label("q1")); b2.EndRow();
    auto r2 = b2.Build();
    const GraphNode* p1 = r2->Find(sid("p1"));
    CHECK(p1 && p1->Transition(Dir::Down).Dest == sid("q0"));    // lands on first item
}

// ---------------------------------------------------------------------------
// §4.4 Expandable groups — collapsed suppresses the subtree
// ---------------------------------------------------------------------------
static void test_builder_group() {
    // Collapsed (default): children are not emitted.
    GraphBuilder b;
    b.Add(sid("top"), label("Top"));
    b.BeginGroup(sid("grp"), label("Group"));
    b.Add(sid("child1"), label("C1"));
    b.Add(sid("child2"), label("C2"));
    b.EndGroup();
    auto r = b.Build();
    CHECK(r->Find(sid("grp")) != nullptr);        // header present
    CHECK(r->Find(sid("child1")) == nullptr);     // subtree suppressed
    const GraphNode* g = r->Find(sid("grp"));
    CHECK(g && g->Expandable && !g->Expanded);

    // Explicitly expanded: children emitted with the group as parent.
    GraphBuilder b2;
    b2.BeginGroup(sid("grp"), label("Group"), /*expanded*/1);
    b2.Add(sid("child1"), label("C1"));
    b2.EndGroup();
    auto r2 = b2.Build();
    const GraphNode* ch = r2->Find(sid("child1"));
    CHECK(ch != nullptr);
    CHECK(ch && ch->HasParent && ch->Parent == sid("grp"));
}

// ---------------------------------------------------------------------------
// §4.7 Build-time validation
// ---------------------------------------------------------------------------
static bool throws_logic(const std::function<void()>& fn) {
    try { fn(); } catch (const std::logic_error&) { return true; } catch (...) { return false; }
    return false;
}
static void test_builder_validation() {
    // Nothing declared => null.
    { GraphBuilder b; CHECK(b.Build() == nullptr); }
    // Duplicate id => throws.
    CHECK(throws_logic([] {
        GraphBuilder b; b.Add(sid("dup"), label("A")); b.Add(sid("dup"), label("B")); b.Build();
    }));
    // Node without announcement part => throws.
    CHECK(throws_logic([] {
        GraphBuilder b; NodeVtable empty; b.AddNode(sid("e"), empty); b.Build();
    }));
    // Unclosed row => throws.
    CHECK(throws_logic([] {
        GraphBuilder b; b.BeginRow(); b.Add(sid("a"), label("A")); b.Build();
    }));
    // Unclosed group => throws.
    CHECK(throws_logic([] {
        GraphBuilder b; b.BeginGroup(sid("g"), label("G"), 1); b.Build();
    }));
}

// ---------------------------------------------------------------------------
// §5.1 The down-right total order — reading order over a planar grid
// ---------------------------------------------------------------------------
static void test_engine_order() {
    GraphBuilder b;
    b.BeginRow("g"); b.Add(sid("a"), label("A")); b.Add(sid("b"), label("B")); b.EndRow();
    b.BeginRow("g"); b.Add(sid("c"), label("C")); b.Add(sid("d"), label("D")); b.EndRow();
    auto r = b.Build();
    auto order = KeyGraph::ComputeOrder(*r);
    CHECK(order.size() == 4);
    CHECK_EQ_STR(order[0].StructuralKey, "a");
    CHECK_EQ_STR(order[1].StructuralKey, "b");
    CHECK_EQ_STR(order[2].StructuralKey, "c");
    CHECK_EQ_STR(order[3].StructuralKey, "d");
}

// ---------------------------------------------------------------------------
// §5.2 Reconciliation tier 2 (structural) + nearest-survivor fallback
// ---------------------------------------------------------------------------
static void test_engine_reconcile_structural() {
    std::vector<std::string> keys = {"x", "y", "z"};
    GraphState st;
    auto renderFn = [&keys, &st]() {
        GraphBuilder b(&st);
        for (auto& k : keys) b.Add(sid(k), label(k));
        return b.Build();
    };
    KeyGraph kg(renderFn, &st);
    kg.Rerender();
    CHECK_EQ_STR(st.CurKey.StructuralKey, "x");     // first render lands on start
    kg.Move(Dir::Down);
    CHECK_EQ_STR(st.CurKey.StructuralKey, "y");
    kg.Rerender();
    CHECK_EQ_STR(st.CurKey.StructuralKey, "y");      // tier 2: same key survives rebuild
    keys = {"x", "z"};                               // y removed
    kg.Rerender();
    CHECK_EQ_STR(st.CurKey.StructuralKey, "x");      // nearest survivor walking backward
}

// ---------------------------------------------------------------------------
// §5.2 Reconciliation tier 1 (reference) — focus follows an object that MOVED
// ---------------------------------------------------------------------------
static void test_engine_reconcile_reference() {
    int objY = 0;
    std::string yKey = "y1";
    GraphState st;
    auto renderFn = [&]() {
        GraphBuilder b(&st);
        b.Add(sid("x"), label("X"));
        b.Add(ControlId::Referenced(&objY, yKey), label("Y"));
        b.Add(sid("z"), label("Z"));
        return b.Build();
    };
    KeyGraph kg(renderFn, &st);
    kg.Rerender();
    kg.Move(Dir::Down);
    CHECK_EQ_STR(st.CurKey.StructuralKey, "y1");
    CHECK(st.CurKey.Reference == &objY);
    yKey = "y2";                                     // same object, new structural key
    kg.Rerender();
    CHECK_EQ_STR(st.CurKey.StructuralKey, "y2");      // tier 1 followed the reference
}

// ---------------------------------------------------------------------------
// §5.2 Initial focus lands on the selected member of the stop
// ---------------------------------------------------------------------------
static void test_engine_selected() {
    GraphState st;
    auto renderFn = [&]() {
        GraphBuilder b(&st);
        b.Add(sid("r1"), label("R1"));
        NodeVtable v2 = label("R2");
        v2.Announcements.push_back(NodeAnnouncement::Fixed("selected", kind::Selected));
        b.Add(sid("r2"), v2);
        b.Add(sid("r3"), label("R3"));
        return b.Build();
    };
    KeyGraph kg(renderFn, &st);
    kg.Rerender();
    CHECK_EQ_STR(st.CurKey.StructuralKey, "r2");      // not r1
}

// ---------------------------------------------------------------------------
// §5.3 MoveStop cycles Tab-stops
// ---------------------------------------------------------------------------
static void test_engine_movestop() {
    GraphState st;
    auto renderFn = [&]() {
        GraphBuilder b(&st);
        b.BeginStop("s1"); b.Add(sid("a"), label("A"));
        b.BeginStop("s2"); b.Add(sid("b"), label("B"));
        return b.Build();
    };
    KeyGraph kg(renderFn, &st);
    kg.Rerender();
    CHECK_EQ_STR(st.CurKey.StructuralKey, "a");
    kg.MoveStop(+1, true);
    CHECK_EQ_STR(st.CurKey.StructuralKey, "b");
    kg.MoveStop(+1, true);                            // wraps back to s1
    CHECK_EQ_STR(st.CurKey.StructuralKey, "a");
}

// ---------------------------------------------------------------------------
// §5.3 Tree operations — expand, descend, ascend, collapse
// ---------------------------------------------------------------------------
static void test_engine_tree() {
    GraphState st;
    auto renderFn = [&]() {
        GraphBuilder b(&st);
        b.Add(sid("top"), label("Top"));
        b.BeginGroup(sid("grp"), label("Group"));
        b.Add(sid("c1"), label("C1"));
        b.EndGroup();
        return b.Build();
    };
    KeyGraph kg(renderFn, &st);
    kg.Rerender();
    kg.Move(Dir::Down);                              // top -> grp
    CHECK_EQ_STR(st.CurKey.StructuralKey, "grp");
    TreeResult tr = kg.TreeRight();                 // collapsed -> expand
    CHECK(tr.Outcome == TreeOutcome::Expanded);
    CHECK(st.IsExpanded(sid("grp")));
    tr = kg.TreeRight();                            // expanded -> descend
    CHECK(tr.Outcome == TreeOutcome::Moved);
    CHECK_EQ_STR(st.CurKey.StructuralKey, "c1");
    tr = kg.TreeLeft();                             // ascend to header
    CHECK(tr.Outcome == TreeOutcome::Moved);
    CHECK_EQ_STR(st.CurKey.StructuralKey, "grp");
    tr = kg.TreeLeft();                            // collapse
    CHECK(tr.Outcome == TreeOutcome::Collapsed);
    CHECK(!st.IsExpanded(sid("grp")));
}

// ---------------------------------------------------------------------------
// §5.3 Behavior invokers drive the node's vtable slot
// ---------------------------------------------------------------------------
static void test_engine_behavior() {
    GraphState st;
    bool activated = false;
    auto renderFn = [&]() {
        GraphBuilder b(&st);
        NodeVtable v = label("Btn");
        v.OnActivate = [&]() { activated = true; };
        b.Add(sid("btn"), v);
        return b.Build();
    };
    KeyGraph kg(renderFn, &st);
    kg.Rerender();
    CHECK(kg.Activate());
    CHECK(activated);
    CHECK(!kg.Secondary());                          // no OnSecondary slot
}

// A radio-button control type: label, then role, then selected.
static const ControlType g_radio = {
    "radio",
    { kind::Label, kind::Role, kind::Selected },
    { NodeAnnouncement::Fixed("radio button", kind::Role) }
};

// ---------------------------------------------------------------------------
// §6.1 Effective announcements — common role word, kind ordering, override
// ---------------------------------------------------------------------------
static void test_announcer_effective() {
    Announcer a;
    GraphNode n;
    n.Vtable = label("Normal");
    n.Vtable.Type = &g_radio;
    auto eff = a.Effective(n);
    CHECK(eff.size() == 2);
    CHECK_EQ_STR(eff[0].Text(), "Normal");        // label first
    CHECK_EQ_STR(eff[1].Text(), "radio button");  // then the common role word
    CHECK_EQ_STR(a.LeafReadout(n), "Normal, radio button");

    // A node part overrides a common part of the same kind.
    GraphNode n2;
    n2.Vtable = label("Custom");
    n2.Vtable.Type = &g_radio;
    n2.Vtable.Announcements.push_back(NodeAnnouncement::Fixed("toggle", kind::Role));
    CHECK_EQ_STR(a.LeafReadout(n2), "Custom, toggle");
}

// ---------------------------------------------------------------------------
// §6.3 Leaf readout — position and expansion state
// ---------------------------------------------------------------------------
static void test_announcer_leaf() {
    Announcer a;
    GraphNode n;
    n.Vtable = label("Item");
    n.PositionIndex = 2; n.PositionCount = 5;
    CHECK_EQ_STR(a.LeafReadout(n), "Item, 2 of 5");

    GraphNode g;
    g.Vtable = label("Group");
    g.Expandable = true; g.Expanded = false;
    CHECK_EQ_STR(a.LeafReadout(g), "Group, collapsed");
    g.Expanded = true;
    CHECK_EQ_STR(a.LeafReadout(g), "Group, expanded");
}

// ---------------------------------------------------------------------------
// §6.2 Path diffing — entering a context, sibling move, transition label
// ---------------------------------------------------------------------------
static void test_announcer_pathdiff() {
    GraphState st;
    GraphBuilder b(&st);
    b.PushContext("Difficulty settings", "list");
    NodeVtable v1 = label("Normal"); v1.Type = &g_radio;
    b.Add(sid("normal"), v1);
    NodeVtable v2 = label("Hard"); v2.Type = &g_radio;
    b.Add(sid("hard"), v2);
    b.PopContext();
    auto r = b.Build();

    Announcer a;
    const GraphNode* normal = r->Find(sid("normal"));
    const GraphNode* hard   = r->Find(sid("hard"));

    // Entering the subtree from outside reads the context outermost-first, then the control.
    CHECK_EQ_STR(a.PathDiff(*r, nullptr, normal),
                 "Difficulty settings, list, Normal, radio button, 1 of 2");

    // Sibling move shares the whole prefix and reads just the control.
    CHECK_EQ_STR(a.PathDiff(*r, normal, hard),
                 "Hard, radio button, 2 of 2");

    // A crossed edge's transition label is prepended.
    CHECK_EQ_STR(a.PathDiff(*r, normal, hard, "Column 2"),
                 "Column 2, Hard, radio button, 2 of 2");
}

int main() {
    std::printf("Graph A11y kernel conformance suite\n");
    test_control_id();
    test_announcement();
    test_state_expansion();
    test_builder_menu_row();
    test_builder_vertical();
    test_builder_column_preserving();
    test_builder_group();
    test_builder_validation();
    test_engine_order();
    test_engine_reconcile_structural();
    test_engine_reconcile_reference();
    test_engine_selected();
    test_engine_movestop();
    test_engine_tree();
    test_engine_behavior();
    test_announcer_effective();
    test_announcer_leaf();
    test_announcer_pathdiff();

    std::printf("\n%d checks, %d failures\n", g_tests, g_fails);
    return g_fails == 0 ? 0 : 1;
}
