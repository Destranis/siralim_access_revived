// Graph A11y — a screen (spec §9): an IsActive predicate over application state + a Build recipe
// + lifecycle hooks + policy flags. Each live screen keeps its own GraphState (the cursor).
#pragma once
#include <string>
#include <functional>
#include "../graph/kernel.h"

namespace nav {

using graph::GraphBuilder;
using graph::GraphState;

struct Screen {
    // Identity / presentation.
    std::string ScreenName;                       // spoken on focus change (§9)
    int         Layer = 0;                         // stacking order; higher = on top

    // Required behavior.
    std::function<bool()>              IsActive;   // predicate over application state
    std::function<void(GraphBuilder&)> Build;      // declares nodes fresh from live state (A2)

    // Lifecycle hooks (all optional).
    std::function<void()> OnPush;
    std::function<void()> OnFocus;
    std::function<void()> OnUnfocus;
    std::function<void()> OnPop;
    std::function<void()> OnUpdate;

    // Policy flags (spec §9).
    bool StartUnfocused   = false;   // exploration overlay: no cursor until Tab seats one
    bool Exclusive        = false;   // modal: owns the whole keyboard while focused (§8.4)
    bool CapturesRawInput = false;   // key-binding dialog: the layer stands down (§8)
    bool KeepStateOnPop   = false;   // resume the cursor where the user was, on reopen (§9)
    bool LiveWatch        = false;   // re-announce the focused node when its readout changes (§7.5)
    std::string InitialFocusStop;    // stop to seat focus in first

    // Per-screen cursor state — the only thing that survives a render (§3.6).
    GraphState state;
};

} // namespace nav
