// Graph A11y — navigator/manager (host-layer) tests, driven by a mock screen reader.
// Build:  g++ -std=c++17 -O2 -o nav_tests.exe nav_tests.cpp && ./nav_tests.exe
#include <cstdio>
#include <string>
#include <vector>
#include <stdexcept>
#include "nav/manager.h"

using namespace graph;
using namespace nav;

static int g_tests = 0, g_fails = 0;
#define CHECK(cond) do { ++g_tests; if (!(cond)) { ++g_fails; \
    std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ_STR(a, b) do { ++g_tests; std::string _a=(a), _b=(b); if (_a!=_b) { ++g_fails; \
    std::printf("  FAIL %s:%d  \"%s\" != \"%s\"\n", __FILE__, __LINE__, _a.c_str(), _b.c_str()); } } while (0)

static NodeVtable label(const std::string& t) {
    NodeVtable vt; vt.Announcements.push_back(NodeAnnouncement::Fixed(t, kind::Label)); return vt;
}
static ControlId sid(const std::string& k) { return ControlId::Structural(k); }

struct Rec { std::string text; bool interrupt; };
struct MockSpeech : ISpeech {
    std::vector<Rec> recs;
    void Speak(const std::string& t, bool i) override { recs.push_back({t, i}); }
    std::string last() const { return recs.empty() ? "" : recs.back().text; }
    bool lastInterrupt() const { return !recs.empty() && recs.back().interrupt; }
};
struct MockLog : ILog { std::vector<std::string> lines; void Log(const std::string& l) override { lines.push_back(l); } };

// ---------------------------------------------------------------------------
// §7.2 The frame differ — announce exactly once
// ---------------------------------------------------------------------------
static void test_differ_announce_once() {
    MockSpeech sp;
    Screen s;
    s.ScreenName = "Menu";
    s.IsActive = [] { return true; };
    s.Build = [](GraphBuilder& b) {
        b.Add(sid("a"), label("A")); b.Add(sid("b"), label("B")); b.Add(sid("c"), label("C"));
    };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();
    CHECK(sp.recs.size() == 1);
    CHECK_EQ_STR(sp.last(), "A, 1 of 3");    // start landing (position stamped)
    CHECK(!sp.lastInterrupt());              // via differ = queued
    nav.Tick();
    CHECK(sp.recs.size() == 1);              // same focus => silent
}

// ---------------------------------------------------------------------------
// §7.5 Live watch — a settings value changing under a STILL cursor (left/right adjust) re-announces
// the focused node once. Also covers the single-item screen (position not spoken at "1 of 1").
// ---------------------------------------------------------------------------
static void test_live_watch() {
    MockSpeech sp;
    std::string val = "Off";
    Screen s;
    s.LiveWatch = true;
    s.IsActive = [] { return true; };
    s.Build = [&val](GraphBuilder& b) {
        NodeVtable vt;
        vt.Announcements.push_back(NodeAnnouncement(
            [&val]() { return std::string("Turbo Mode: ") + val; }, kind::Label));
        b.Add(sid("t"), vt);
    };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();
    CHECK_EQ_STR(sp.last(), "Turbo Mode: Off");   // single item -> no "1 of 1"
    CHECK(sp.recs.size() == 1);
    nav.Tick();
    CHECK(sp.recs.size() == 1);                    // value unchanged => silent
    val = "On";                                    // e.g. user pressed right to toggle
    nav.Tick();
    CHECK_EQ_STR(sp.last(), "Turbo Mode: On");
    CHECK(sp.recs.size() == 2);
    CHECK(!sp.lastInterrupt());                     // queued, non-interrupting
}

// Without LiveWatch, a live text change under a still cursor stays SILENT (default policy).
static void test_no_live_watch_by_default() {
    MockSpeech sp;
    std::string val = "Off";
    Screen s;
    s.IsActive = [] { return true; };
    s.Build = [&val](GraphBuilder& b) {
        NodeVtable vt;
        vt.Announcements.push_back(NodeAnnouncement(
            [&val]() { return std::string("X: ") + val; }, kind::Label));
        b.Add(sid("t"), vt);
    };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();
    CHECK(sp.recs.size() == 1);
    val = "On";
    nav.Tick();
    CHECK(sp.recs.size() == 1);                    // no live watch => not re-announced
}

// ---------------------------------------------------------------------------
// A4 — game-driven selection change is announced once through the same differ
// ---------------------------------------------------------------------------
static void test_game_selection_sync() {
    MockSpeech sp;
    Screen s;
    s.IsActive = [] { return true; };
    s.Build = [](GraphBuilder& b) { b.Add(sid("a"), label("A")); b.Add(sid("b"), label("B")); };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();                              // "A"
    nav.SyncToStructural(sid("b"));          // the game moved menuSelected to b
    nav.Tick();
    CHECK_EQ_STR(sp.last(), "B, 2 of 2");
    CHECK(!sp.lastInterrupt());              // passive/game event = queued
    CHECK(sp.recs.size() == 2);
}

// ---------------------------------------------------------------------------
// §7.1 Direct input path interrupts and updates the differ memory
// ---------------------------------------------------------------------------
static void test_direct_input() {
    MockSpeech sp;
    Screen s;
    s.IsActive = [] { return true; };
    s.Build = [](GraphBuilder& b) { b.Add(sid("a"), label("A")); b.Add(sid("b"), label("B")); };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();                              // "A"
    CHECK(nav.OnArrow(Dir::Down));           // a -> b
    CHECK_EQ_STR(sp.last(), "B, 2 of 2");
    CHECK(sp.lastInterrupt());               // keypress response interrupts
    nav.Tick();
    CHECK(sp.recs.size() == 2);              // differ stays silent for the same landing
    CHECK(!nav.OnArrow(Dir::Down));          // b is the last item -> edge, no move, no speech
    CHECK(sp.recs.size() == 2);
}

// ---------------------------------------------------------------------------
// §7.4 Synchronous state feedback after activation
// ---------------------------------------------------------------------------
static void test_state_feedback() {
    MockSpeech sp;
    bool on = false;
    Screen s;
    s.IsActive = [] { return true; };
    s.Build = [&](GraphBuilder& b) {
        NodeVtable v = label("Sound");
        v.OnActivate = [&] { on = !on; };
        v.StateText = [&] { return on ? std::string("on") : std::string("off"); };
        b.Add(sid("t"), v);
    };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();                              // "Sound"
    CHECK(nav.OnActivate());
    CHECK_EQ_STR(sp.last(), "on");           // state line, interrupting
    CHECK(sp.lastInterrupt());
}

// ---------------------------------------------------------------------------
// §9 Screen manager — stacking, screen name, per-screen state drop on pop
// ---------------------------------------------------------------------------
static void test_manager_stack() {
    MockSpeech sp;
    Navigator nav(&sp);
    ScreenManager mgr(&nav);
    bool aActive = true, bActive = false;
    Screen A; A.ScreenName = "A"; A.Layer = 0; A.IsActive = [&] { return aActive; };
    A.Build = [](GraphBuilder& b) { b.Add(sid("a1"), label("A1")); };
    Screen B; B.ScreenName = "B"; B.Layer = 10; B.IsActive = [&] { return bActive; };
    B.Build = [](GraphBuilder& b) { b.Add(sid("b1"), label("B1")); };
    mgr.Register(&A); mgr.Register(&B);

    mgr.Tick();
    CHECK(mgr.Top() == &A);
    CHECK(sp.recs.size() == 2);
    CHECK_EQ_STR(sp.recs[0].text, "A");      // screen name first
    CHECK_EQ_STR(sp.recs[1].text, "A1");     // then the landing

    bActive = true;                          // a modal opens on top
    mgr.Tick();
    CHECK(mgr.Top() == &B);
    CHECK_EQ_STR(sp.recs[2].text, "B");
    CHECK_EQ_STR(sp.recs[3].text, "B1");

    bActive = false;                         // modal closes
    mgr.Tick();
    CHECK(mgr.Top() == &A);
    CHECK_EQ_STR(sp.recs[4].text, "A");      // A refocused, name re-announced
    CHECK_EQ_STR(sp.recs[5].text, "A1");
}

// ---------------------------------------------------------------------------
// §7.8 Build isolation — a throw inside Build never escapes the tick
// ---------------------------------------------------------------------------
static void test_build_isolation() {
    MockSpeech sp;
    MockLog log;
    bool boom = true;
    Screen s;
    s.ScreenName = "X";
    s.IsActive = [] { return true; };
    s.Build = [&](GraphBuilder& b) {
        if (boom) throw std::runtime_error("torn down mid-transition");
        b.Add(sid("ok"), label("OK"));
    };
    Navigator nav(&sp, AnnouncerConfig(), &log);
    nav.Attach(&s);
    nav.Tick();                              // Build throws -> render null -> silent, no crash
    CHECK(sp.recs.empty());
    CHECK(log.lines.size() == 1);            // logged once
    nav.Tick();
    CHECK(log.lines.size() == 1);            // NOT re-logged (once per screen+type)
    boom = false;
    nav.Tick();                              // good render recovers
    CHECK_EQ_STR(sp.last(), "OK");
}

// Popping the last active screen must detach the navigator immediately so no ghost Build ticks
// fire while the stack is empty (regression: obj_battlespellbook stale previous-turn readout).
static void test_manager_pop_detaches() {
    MockSpeech sp;
    Navigator nav(&sp);
    ScreenManager mgr(&nav);
    bool active = true;
    int buildCount = 0;
    Screen s;
    s.ScreenName = "";
    s.IsActive = [&] { return active; };
    s.Build = [&](GraphBuilder& b) {
        buildCount++;
        b.Add(sid("only"), label("Hello"));
    };
    mgr.Register(&s);

    mgr.Tick();
    CHECK(mgr.Top() == &s);
    CHECK(nav.Attached());
    CHECK(sp.recs.size() == 1);

    active = false;
    mgr.Tick();
    CHECK(mgr.Top() == nullptr);
    CHECK(!nav.Attached());
    int buildsAfterPop = buildCount;
    mgr.Tick();
    CHECK(buildCount == buildsAfterPop);     // no ghost Build after pop
    CHECK(sp.recs.size() == 1);
}

// Mixed Live=true (value) + Live=false (description): focus speaks BOTH + position,
// while LiveWatch adjustment speaks ONLY the Live=true part (no repeated description).
static void test_live_watch_mixed_live_and_static_desc() {
    MockSpeech sp;
    std::string val = "80%";
    Screen s;
    s.LiveWatch = true;
    s.IsActive = [] { return true; };
    s.Build = [&val](GraphBuilder& b) {
        b.PushContext("Options - Audio");
        NodeVtable vt1;
        vt1.Announcements.push_back(NodeAnnouncement(
            [&val]() { return std::string("Music Volume: ") + val; }, kind::Label, /*live=*/true));
        vt1.Announcements.push_back(NodeAnnouncement(
            []() { return std::string("Adjusts music volume."); }, kind::Tooltip, /*live=*/false));
        b.Add(sid("a1"), vt1);
        b.Add(sid("a2"), label("Sound Volume"));
        b.PopContext();
    };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();
    CHECK(sp.recs.size() == 1);
    CHECK_EQ_STR(sp.last(), "Options - Audio, Music Volume: 80%, Adjusts music volume., 1 of 2");

    // Toggling value under still focus speaks ONLY the live value part
    val = "75%";
    nav.Tick();
    CHECK(sp.recs.size() == 2);
    CHECK_EQ_STR(sp.last(), "Music Volume: 75%");
    CHECK(!sp.recs.back().interrupt);

    // Steady value stays silent
    nav.Tick();
    CHECK(sp.recs.size() == 2);
}

// ReannounceIfSingleItem re-speaks (interrupting) ONLY when the focused menu has 1 item.
static void test_reannounce_single_item() {
    MockSpeech sp;
    bool twoItems = false;
    Screen s;
    s.IsActive = [] { return true; };
    s.Build = [&twoItems](GraphBuilder& b) {
        b.PushContext("Solo Menu");
        b.Add(sid("i1"), label("Only Choice"));
        if (twoItems) b.Add(sid("i2"), label("Second Choice"));
        b.PopContext();
    };
    Navigator nav(&sp);
    nav.Attach(&s);
    nav.Tick();
    CHECK(sp.recs.size() == 1);

    // Single item: Up/Down re-announces the item, interrupting
    CHECK(nav.ReannounceIfSingleItem(true));
    CHECK(sp.recs.size() == 2);
    CHECK_EQ_STR(sp.last(), "Only Choice");
    CHECK(sp.recs.back().interrupt);

    // Two items: must NOT fire
    twoItems = true;
    nav.Tick();
    size_t before = sp.recs.size();
    CHECK(!nav.ReannounceIfSingleItem(true));
    CHECK(sp.recs.size() == before);
}

int main() {
    std::printf("Graph A11y navigator/manager suite\n");
    test_differ_announce_once();
    test_live_watch();
    test_no_live_watch_by_default();
    test_game_selection_sync();
    test_direct_input();
    test_state_feedback();
    test_manager_stack();
    test_build_isolation();
    test_manager_pop_detaches();
    test_live_watch_mixed_live_and_static_desc();
    test_reannounce_single_item();
    std::printf("\n%d checks, %d failures\n", g_tests, g_fails);
    return g_fails == 0 ? 0 : 1;
}
