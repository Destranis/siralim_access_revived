// Graph A11y Kernel — ControlId (spec §3.1)
// Two-tier identity so focus can be followed across rebuilds even when the world shifts.
//
// This header is part of the ENGINE-NEUTRAL kernel: it depends on the C++ standard
// library only. The kernel/host boundary is enforced by compiling graph/** standalone.
#pragma once
#include <string>
#include <cstdio>
#include <functional>

namespace graph {

// The identity of a control.
//   Reference     (optional): the domain object the node was derived from. Compared by
//                             REFERENCE IDENTITY (pointer equality). In a native GameMaker
//                             host, a stable per-instance token (e.g. the GM instance id
//                             cast to a pointer) plays the role of the domain object.
//   StructuralKey (required): a VALUE-EQUATABLE key. A plain string here; composite keys
//                             such as (pane,row,col) are encoded into the string.
//
// Equality and hashing are defined on StructuralKey ALONE (so a ControlId is a stable map
// key). The Reference tier is metadata applied explicitly during reconciliation (§5.2).
struct ControlId {
    const void* Reference = nullptr;
    std::string StructuralKey;

    ControlId() = default;
    ControlId(const void* ref, std::string key)
        : Reference(ref), StructuralKey(std::move(key)) {}

    // A null / unset id. An empty structural key with no reference means "nothing focused".
    bool IsNull() const { return StructuralKey.empty() && Reference == nullptr; }

    // Equality on StructuralKey alone (§3.1).
    bool operator==(const ControlId& o) const { return StructuralKey == o.StructuralKey; }
    bool operator!=(const ControlId& o) const { return StructuralKey != o.StructuralKey; }

    // Constructors (§3.1).
    static ControlId Structural(std::string key) {
        return ControlId(nullptr, std::move(key));
    }
    static ControlId Referenced(const void* ref, std::string key) {
        return ControlId(ref, std::move(key));
    }
    // The object doubles as its own structural key.
    static ControlId ForObject(const void* ref) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "obj@%p", ref);
        return ControlId(ref, std::string(buf));
    }
};

} // namespace graph

// Hash on StructuralKey alone — matches operator==.
namespace std {
template <>
struct hash<graph::ControlId> {
    size_t operator()(const graph::ControlId& c) const {
        return std::hash<std::string>()(c.StructuralKey);
    }
};
} // namespace std
