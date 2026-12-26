// Graph A11y — host ports (spec §2). The navigator/manager (§7–§9) depend on these small
// abstract interfaces; each game implements them. This layer includes the pure kernel but the
// kernel never includes this layer (the kernel/host boundary, spec §0).
#pragma once
#include <string>
#include "../graph/kernel.h"

namespace nav {

// P5 — Speech. interrupt=true cuts current speech; false queues (spec §2, A7).
struct ISpeech {
    virtual ~ISpeech() {}
    virtual void Speak(const std::string& text, bool interrupt) = 0;
};

// P9 — Logging (optional but strongly recommended). Used for build-isolation diagnostics (§7.8)
// and the speech/focus trace.
struct ILog {
    virtual ~ILog() {}
    virtual void Log(const std::string& line) = 0;
};

// P6 — Sound (optional). Themed hover/click/activate cues played at navigator chokepoints.
// Sound handles are host-typed; the kernel stores them opaque (const void*).
struct ISound {
    virtual ~ISound() {}
    virtual void Play(const void* soundHandle) = 0;
};

} // namespace nav
