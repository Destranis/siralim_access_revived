// Graph A11y Kernel — NodeVtable (spec §3.4): all of a control's behaviors as optional slots.
#pragma once
#include <vector>
#include <functional>
#include "announcement.h"

namespace graph {

using ActionFn = std::function<void()>;              // a behavior invocation
using AdjustFn = std::function<void(int sign, bool large)>; // horizontal value adjust

// A null slot means "doesn't have this behavior" — the navigator speaks its "nothing there"
// feedback instead of guessing (spec §3.4).
struct NodeVtable {
    // Required: the spoken focus readout (>= 1 part; enforced at build time, §4.7).
    std::vector<NodeAnnouncement> Announcements;

    // Optional control type (role word, kind ordering, per-type settings key).
    const ControlType* Type = nullptr;

    // Behaviors (each optional). Left null = the control lacks that behavior.
    ActionFn OnActivate;        // primary activation   (Enter / left-click)
    ActionFn OnSecondary;       // secondary activation (Backspace / right-click)
    ActionFn OnActivateShift;   // Shift+Enter / shift-drag
    ActionFn OnActivateCtrl;    // Ctrl+Enter  / ctrl-drag
    ActionFn OnTooltip;         // read/open detail (Space / F1); owns the whole behavior
    AdjustFn OnAdjust;          // horizontal adjust (sliders). WHEN SET, Left/Right do not navigate.

    // The control's state line, spoken immediately (interrupting) after an activation/adjust
    // that changes state — the SYNCHRONOUS feedback path (survives rapid key repeats, §7.4).
    TextFn StateText;

    // Type-ahead matching (spec §3.4 / §7.7). Default (null SearchText) = the label.
    TextFn SearchText;
    bool   ExcludeFromSearch = false;

    // Themed sounds played at navigator chokepoints. Host-typed but stored opaque so the
    // kernel stays dependency-free (spec §3.4).
    const void* HoverSound    = nullptr;
    const void* ClickSound    = nullptr;
    const void* ActivateSound = nullptr;

    // Optional overrides for how an expandable group's state changes. Default: the kernel
    // mutates the persistent expansion set.
    ActionFn OnExpand;
    ActionFn OnCollapse;

    // Set when the node's own parts already include that information, so the announcer does
    // not append it twice (spec §3.4).
    bool SpeaksOwnExpansion = false;
    bool SpeaksOwnPosition  = false;
};

} // namespace graph
