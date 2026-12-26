// Graph A11y Kernel — NodeAnnouncement & ControlType (spec §3.2, §3.3)
#pragma once
#include <string>
#include <vector>
#include <functional>

namespace graph {

// A closure that resolves a piece of text LIVE at speak time (spec axiom A2).
using TextFn = std::function<std::string()>;

// Well-known announcement kinds (spec §3.2). Kinds are open/extensible strings; these
// constants are provided for convenience and to avoid typos.
namespace kind {
    constexpr const char* Label    = "label";
    constexpr const char* Role     = "role";
    constexpr const char* Value    = "value";
    constexpr const char* Selected = "selected";
    constexpr const char* Enabled  = "enabled";
    constexpr const char* Tooltip  = "tooltip";
    constexpr const char* Position = "position";
    constexpr const char* Reason   = "reason";
}

// One part of a spoken readout, resolved live at speak time (spec §3.2).
struct NodeAnnouncement {
    TextFn      Text;          // () -> string; null/empty at speak time = the part stays silent
    std::string Kind;          // optional well-known kind tag (see namespace kind)
    bool        Live = false;  // watched while focused; a change speaks just this part (§7.5)

    NodeAnnouncement() = default;
    NodeAnnouncement(TextFn text, std::string k = std::string(), bool live = false)
        : Text(std::move(text)), Kind(std::move(k)), Live(live) {}

    // Convenience: a constant-text part.
    static NodeAnnouncement Fixed(std::string text, std::string k = std::string()) {
        std::string captured = std::move(text);
        return NodeAnnouncement([captured]() { return captured; }, std::move(k));
    }
};

// A control type ("button", "toggle", "slider") is DATA, not a class (spec §3.3).
struct ControlType {
    std::string                   Key;     // stable settings/registry key
    std::vector<std::string>      Order;   // announcement kinds in speak order
    std::vector<NodeAnnouncement> Common;  // parts every control of the type shares (role word)
};

} // namespace graph
