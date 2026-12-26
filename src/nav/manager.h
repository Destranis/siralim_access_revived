// Graph A11y — the screen manager (spec §9). Poll-and-diff (not event subscription) is what
// makes the stack robust to the application recreating its UI objects at will.
#pragma once
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include "host.h"
#include "screen.h"
#include "navigator.h"

namespace nav {

class ScreenManager {
public:
    ScreenManager(Navigator* navigator, ILog* log = nullptr)
        : nav_(navigator), log_(log) {}

    void Register(Screen* s) { registry_.push_back(s); }

    // Run once per host tick.
    void Tick() {
        // 1. Poll every registered screen's IsActive (exception-isolated).
        std::unordered_set<Screen*> nowActive;
        for (Screen* s : registry_) {
            bool active = false;
            try { active = s->IsActive && s->IsActive(); } catch (...) { active = false; }
            if (active) nowActive.insert(s);
        }

        // 2. Diff against the persistent active set: push newly-active, pop newly-inactive.
        for (Screen* s : registry_) {
            bool was = active_.count(s) > 0;
            bool now = nowActive.count(s) > 0;
            if (now && !was) {
                activatedSeq_[s] = ++seqCounter_;
                safeCall(s->OnPush);
            } else if (!now && was) {
                safeCall(s->OnPop);
                if (s == top_) {
                    safeCall(s->OnUnfocus);
                    top_ = nullptr;
                    nav_->Detach();   // stop ghost ticks when the last screen pops
                }
                if (!s->KeepStateOnPop) s->state = graph::GraphState();  // drop cursor; reopen fresh
                activatedSeq_.erase(s);
            }
        }
        active_ = nowActive;

        // 3. Choose the top screen: highest Layer, tie broken by most-recent activation.
        Screen* newTop = nullptr;
        for (Screen* s : registry_) {
            if (!active_.count(s)) continue;
            if (!newTop) { newTop = s; continue; }
            if (s->Layer > newTop->Layer ||
                (s->Layer == newTop->Layer && activatedSeq_[s] > activatedSeq_[newTop]))
                newTop = s;
        }

        // 4. Attach the navigator to the top screen on change.
        if (newTop != top_) {
            if (top_) safeCall(top_->OnUnfocus);
            top_ = newTop;
            if (top_) {
                nav_->Attach(top_);
                safeCall(top_->OnFocus);
                nav_->AnnounceScreenName();     // queued; the differ landing follows in Tick()
            } else {
                nav_->Detach();
            }
        }

        // 5. Per-tick update for the focused screen, then the frame differ.
        if (top_) safeCall(top_->OnUpdate);
        nav_->Tick();
    }

    Screen* Top() const { return top_; }

private:
    Navigator* nav_;
    ILog* log_;
    std::vector<Screen*> registry_;
    std::unordered_set<Screen*> active_;
    std::unordered_map<Screen*, size_t> activatedSeq_;
    size_t seqCounter_ = 0;
    Screen* top_ = nullptr;

    void safeCall(const std::function<void()>& fn) {
        if (!fn) return;
        try { fn(); } catch (...) { if (log_) log_->Log("screen hook threw"); }
    }
};

} // namespace nav
