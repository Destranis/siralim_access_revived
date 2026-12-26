// Graph A11y — the navigator (host-side policies, spec §7). Wires input to kernel operations
// and OWNS ALL SPEECH. Announce-once is enforced by a single frame differ (A4).
#pragma once
#include <memory>
#include <string>
#include <unordered_set>
#include <typeinfo>
#include <exception>
#include "host.h"
#include "screen.h"

namespace nav {

using graph::Dir;
using graph::ControlId;
using graph::GraphNode;
using graph::GraphRender;
using graph::MoveResult;
using graph::TreeResult;
using graph::TreeOutcome;
using graph::KeyGraph;
using graph::Announcer;

class Navigator {
public:
    explicit Navigator(ISpeech* speech, graph::AnnouncerConfig cfg = graph::AnnouncerConfig(),
                       ILog* log = nullptr)
        : speech_(speech), announcer_(std::move(cfg)), log_(log) {}

    // Localized navigator vocabulary (P7). Settable by the host.
    std::string NoTooltipText = "no tooltip";
    std::string EmptyGroupText = "empty";

    const Announcer& GetAnnouncer() const { return announcer_; }
    void SetAnnouncer(graph::AnnouncerConfig cfg) { announcer_ = Announcer(std::move(cfg)); }

    bool Attached() const { return screen_ != nullptr; }
    Screen* CurrentScreen() const { return screen_; }
    bool HasFocus() const { return screen_ && screen_->state.HasCur; }

    // Bind the navigator to a screen; rebuilds the engine over the screen's Build + state.
    void Attach(Screen* s) {
        screen_ = s;
        Screen* sc = s;
        auto renderFn = [this, sc]() -> std::unique_ptr<GraphRender> {
            // §7.8 build isolation: a throw inside Build must not escape the frame tick.
            try {
                graph::GraphBuilder b(&sc->state);
                if (sc->Build) sc->Build(b);
                return b.Build();
            } catch (const std::exception& e) {
                logBuildError(sc->ScreenName, typeid(e).name(), e.what());
                return nullptr;
            } catch (...) {
                logBuildError(sc->ScreenName, "unknown", "non-standard exception");
                return nullptr;
            }
        };
        engine_.reset(new KeyGraph(renderFn, &s->state));
        resetDiffer();   // restored/first landing re-announces itself (§9)
    }

    void Detach() { screen_ = nullptr; engine_.reset(); resetDiffer(); }

    // Speak the screen's name (queued), then let the differ announce the landing (§9).
    void AnnounceScreenName() {
        if (screen_ && !screen_->ScreenName.empty())
            speech_->Speak(screen_->ScreenName, /*interrupt*/false);
    }

    // ---- Direct input paths (interrupting, spec §7.1) ---------------------
    bool OnArrow(Dir d)  { return moveAndSpeak(engine_ ? engine_->Move(d) : MoveResult()); }
    bool OnEdge(Dir d)   { return moveAndSpeak(engine_ ? engine_->MoveToEdge(d) : MoveResult()); }  // Home/End
    bool OnTab(int dir, bool wrap = true) { return moveAndSpeak(engine_ ? engine_->MoveStop(dir, wrap) : MoveResult()); }
    bool OnRegion(int dir){ return moveAndSpeak(engine_ ? engine_->MoveRegion(dir) : MoveResult()); }

    bool OnTreeRight() {
        if (!engine_) return false;
        TreeResult tr = engine_->TreeRight();
        return announceTree(tr);
    }
    bool OnTreeLeft() {
        if (!engine_) return false;
        TreeResult tr = engine_->TreeLeft();
        return announceTree(tr);
    }

    // Activation verbs. false = the node has no such slot (caller announces its fallback).
    bool OnActivate()      { if (!engine_) return false; bool ok = engine_->Activate();      afterActivate(); return ok; }
    bool OnSecondary()     { if (!engine_) return false; bool ok = engine_->Secondary();     afterActivate(); return ok; }
    bool OnActivateShift() { if (!engine_) return false; bool ok = engine_->ActivateShift(); afterActivate(); return ok; }
    bool OnActivateCtrl()  { if (!engine_) return false; bool ok = engine_->ActivateCtrl();  afterActivate(); return ok; }
    bool OnAdjust(int sign, bool large) { if (!engine_) return false; bool ok = engine_->TryAdjust(sign, large); afterActivate(); return ok; }
    bool OnTooltip() {
        if (!engine_) return false;
        if (engine_->Tooltip()) return true;
        speech_->Speak(NoTooltipText, /*interrupt*/true);   // localized "no tooltip"
        return false;
    }

    // ---- Sync to game-owned selection (native host, spec §5.3/A4) ---------
    // The game moved its own selection; mirror it. The differ (Tick) speaks the delta ONCE,
    // queued — so game-driven and key-driven landings share one announce path.
    void SyncToReference(const void* ref) { if (engine_) engine_->FocusByReference(ref); }
    void SyncToStructural(const ControlId& id) { if (engine_) engine_->Focus(id); }

    // ---- The frame differ (announce-once, queued, spec §7.2) --------------
    void Tick() {
        if (!engine_) return;
        if (!engine_->Rerender()) return;         // screen built nothing; keep state
        const GraphNode* cur = engine_->Current();
        if (!cur) return;
        if (!hasLastSpoken_ || lastSpokenId_ != cur->Id) {
            const GraphNode* from = hasLastSpoken_ ? engine_->Render()->Find(lastSpokenId_) : nullptr;
            std::string line = announcer_.PathDiff(*engine_->Render(), from, cur);
            if (!line.empty()) speech_->Speak(line, /*interrupt*/false);
            rememberSpokenNode(cur);
        } else if (screen_ && screen_->LiveWatch) {
            // §7.5 live watch: focus is unchanged, but the focused node's live readout changed
            // (e.g. a settings value adjusted with left/right) — re-announce it once, queued.
            // When a node mixes Live=true parts (value) with Live=false parts (static description),
            // speak ONLY the Live=true parts so toggling a setting does not repeat its description.
            std::string now = liveWatchText(*cur);
            if (now != lastSpokenText_) {
                lastSpokenText_ = now;
                if (!now.empty()) speech_->Speak(now, /*interrupt*/false);
            }
        }
    }

    // Re-announce the currently focused node if it is the ONLY item in its vertical list/menu
    // (no Up/Down transitions and PositionCount <= 1). Used when the player presses Up or Down
    // inside a 1-item menu where the game's selection index cannot change.
    bool ReannounceIfSingleItem(bool interrupt = true) {
        if (!engine_) return false;
        const GraphNode* cur = engine_->Current();
        if (!cur) return false;
        if (cur->PositionCount > 1) return false;
        if (cur->Transition(Dir::Up).Present || cur->Transition(Dir::Down).Present) return false;
        std::string line = announcer_.LeafReadout(*cur);
        if (line.empty()) return false;
        speech_->Speak(line, interrupt);
        return true;
    }

    const KeyGraph* Engine() const { return engine_.get(); }

private:
    ISpeech* speech_;
    Announcer announcer_;
    ILog* log_;
    Screen* screen_ = nullptr;
    std::unique_ptr<KeyGraph> engine_;

    ControlId lastSpokenId_;
    std::string lastSpokenText_;   // last-spoken readout of the focused node (for the live watch)
    bool hasLastSpoken_ = false;
    std::unordered_set<std::string> loggedBuildErrors_;

    void resetDiffer() { hasLastSpoken_ = false; lastSpokenId_ = ControlId(); lastSpokenText_.clear(); }
    void rememberSpoken(const ControlId& id) { lastSpokenId_ = id; hasLastSpoken_ = true; }
    // Text watched by §7.5 LiveWatch: if the node mixes Live=true and Live=false parts,
    // watch & speak only the Live=true parts (so adjusting a setting doesn't repeat its static
    // description); otherwise fall back to the full LeafReadout for backwards compatibility.
    std::string liveWatchText(const GraphNode& n) const {
        auto parts = announcer_.Effective(n);
        bool hasLive = false, hasStatic = false;
        for (const auto& p : parts) {
            if (p.Live) hasLive = true;
            else        hasStatic = true;
        }
        if (hasLive && hasStatic) {
            std::string out;
            for (const auto& p : parts) {
                if (!p.Live || !p.Text) continue;
                std::string s = p.Text();
                if (s.empty()) continue;
                if (!out.empty()) out += ", ";
                out += s;
            }
            return out;
        }
        return announcer_.LeafReadout(n);
    }

    // Remember the focused node AND baseline its live readout, so the §7.5 watch only fires on a
    // subsequent change.
    void rememberSpokenNode(const GraphNode* n) {
        if (!n) return;
        lastSpokenId_ = n->Id; hasLastSpoken_ = true;
        lastSpokenText_ = liveWatchText(*n);
    }

    // Direct-path move: speak the path-diffed landing INTERRUPTING and update differ memory
    // (so the differ stays silent for this same landing, A4/A7).
    bool moveAndSpeak(const MoveResult& r) {
        if (!engine_ || !r.Moved) return false;
        const GraphNode* to = engine_->Current();
        if (!to) return false;
        const GraphNode* from = engine_->Render()->Find(r.From);
        std::string line = announcer_.PathDiff(*engine_->Render(), from, to, r.TransitionLabel);
        if (!line.empty()) speech_->Speak(line, /*interrupt*/true);
        rememberSpokenNode(to);
        return true;
    }

    bool announceTree(const TreeResult& tr) {
        const GraphNode* to = engine_ ? engine_->Current() : nullptr;
        switch (tr.Outcome) {
            case TreeOutcome::NotMoved:
                return false;
            case TreeOutcome::Leaf:
                return true;   // consumed; nothing to descend
            case TreeOutcome::EmptyGroup: {
                if (to) {
                    std::string line = announcer_.LeafReadout(*to) + ", " + EmptyGroupText;
                    speech_->Speak(line, /*interrupt*/true);
                    rememberSpokenNode(to);
                }
                return true;
            }
            default: {  // Moved / Expanded / Collapsed
                if (!to) return true;
                const GraphNode* from = engine_->Render()->Find(tr.From);
                std::string line = announcer_.PathDiff(*engine_->Render(), from, to, tr.TransitionLabel);
                if (!line.empty()) speech_->Speak(line, /*interrupt*/true);
                rememberSpokenNode(to);
                return true;
            }
        }
    }

    // §7.4 synchronous state feedback: speak StateText interrupting, rebaseline the differ.
    void afterActivate() {
        if (!engine_) return;
        const GraphNode* n = engine_->Current();
        if (n && n->Vtable.StateText) {
            std::string s = n->Vtable.StateText();
            if (!s.empty()) speech_->Speak(s, /*interrupt*/true);
        }
        if (n) rememberSpokenNode(n);   // same change isn't spoken twice by the differ / watch
    }

    // §7.8: log once per (screen, exception type) — not per message, which varying data defeats.
    void logBuildError(const std::string& screen, const std::string& type, const std::string& what) {
        if (!log_) return;
        std::string key = screen + "|" + type;
        if (loggedBuildErrors_.count(key)) return;
        loggedBuildErrors_.insert(key);
        log_->Log("Build threw in screen '" + screen + "' [" + type + "]: " + what);
    }
};

} // namespace nav
