// mod_config.h — User-configurable mod settings (rebindable hotkeys & beacon volume)
// Header-only, STL-only core with optional Win32 GetKeyNameTextW display fallback.
// Persists to siralim_access_config.ini next to the game executable.

#pragma once
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include "mod_i18n.h"
#include "gamepad.h"

// Virtual-key fallback constants so this header compiles cleanly even without <windows.h>
#ifndef VK_BACK
#define VK_BACK       0x08
#define VK_TAB        0x09
#define VK_RETURN     0x0D
#define VK_SHIFT      0x10
#define VK_CONTROL    0x11
#define VK_MENU       0x12
#define VK_PAUSE      0x13
#define VK_CAPITAL    0x14
#define VK_ESCAPE     0x1B
#define VK_SPACE      0x20
#define VK_PRIOR      0x21
#define VK_NEXT       0x22
#define VK_END        0x23
#define VK_HOME       0x24
#define VK_LEFT       0x25
#define VK_UP         0x26
#define VK_RIGHT      0x27
#define VK_DOWN       0x28
#define VK_INSERT     0x2D
#define VK_DELETE     0x2E
#define VK_LWIN       0x5B
#define VK_RWIN       0x5C
#define VK_NUMPAD0    0x60
#define VK_NUMPAD1    0x61
#define VK_NUMPAD2    0x62
#define VK_NUMPAD3    0x63
#define VK_NUMPAD4    0x64
#define VK_NUMPAD5    0x65
#define VK_NUMPAD6    0x66
#define VK_NUMPAD7    0x67
#define VK_NUMPAD8    0x68
#define VK_NUMPAD9    0x69
#define VK_MULTIPLY   0x6A
#define VK_ADD        0x6B
#define VK_SUBTRACT   0x6D
#define VK_DECIMAL    0x6E
#define VK_DIVIDE     0x6F
#define VK_F1         0x70
#define VK_F2         0x71
#define VK_F3         0x72
#define VK_F4         0x73
#define VK_F5         0x74
#define VK_F6         0x75
#define VK_F7         0x76
#define VK_F8         0x77
#define VK_F9         0x78
#define VK_F10        0x79
#define VK_F11        0x7A
#define VK_F12        0x7B
#define VK_F24        0x87
#define VK_LSHIFT     0xA0
#define VK_RSHIFT     0xA1
#define VK_LCONTROL   0xA2
#define VK_RCONTROL   0xA3
#define VK_LMENU      0xA4
#define VK_RMENU      0xA5
#define VK_OEM_1      0xBA
#define VK_OEM_PLUS   0xBB
#define VK_OEM_COMMA  0xBC
#define VK_OEM_MINUS  0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2      0xBF
#define VK_OEM_3      0xC0
#define VK_OEM_4      0xDB
#define VK_OEM_5      0xDC
#define VK_OEM_6      0xDD
#define VK_OEM_7      0xDE
#endif

// ============================================================
// Rebindable Mod Actions
// ============================================================

enum ModAction {
    MOD_ACT_MENU = 0,          // F2 — Open/close Mod Settings
    MOD_ACT_HELP,              // F1 — Speak all current keybindings
    MOD_ACT_POI_NEXT,          // ] — Next Point of Interest
    MOD_ACT_POI_PREV,          // [ — Previous Point of Interest
    MOD_ACT_POI_CLOSEST,       // - — Closest Point of Interest in category
    MOD_ACT_CAT_NEXT,          // Ctrl+] — Next Category
    MOD_ACT_CAT_PREV,          // Ctrl+[ — Previous Category
    MOD_ACT_POI_INFO,          // \ — Current POI Info and Facing
    MOD_ACT_STOP_NAV,          // Backspace — Stop Navigation
    MOD_ACT_PARTY_STATS,       // = — Read Party Stats
    MOD_ACT_REALM_EFFECTS,     // Ctrl+= — Read Realm Effects
    MOD_ACT_QUEST_INFO,        // ' — Read Current Quest
    MOD_ACT_TUTORIAL_RECALL,   // Ctrl+' — Re-read Last Tutorial
    MOD_ACT_MENU_INFO,         // ; — Read Active Menu Info
    MOD_ACT_DETAIL_1,          // Ctrl+1 — Detail section 1 (Description or Identity)
    MOD_ACT_DETAIL_2,          // Ctrl+2 — Detail section 2 (Quantity or Traits)
    MOD_ACT_DETAIL_3,          // Ctrl+3 — Detail section 3 (Cost or Stats)
    MOD_ACT_DETAIL_4,          // Ctrl+4 — Detail section 4 (Name or Extra info)
    MOD_ACT_DETAIL_LIST,       // Ctrl+0 — List available detail sections on screen
    MOD_ACT_DEBUG_TOGGLE,      // F12 — Toggle Debug Logging
    MOD_ACT_COUNT
};

struct KeyBinding {
    int  vk    = 0;
    bool ctrl  = false;
    bool shift = false;
    bool alt   = false;

    bool IsUnbound() const { return vk <= 0; }
    int  ModCount()  const { return (ctrl ? 1 : 0) + (shift ? 1 : 0) + (alt ? 1 : 0); }
    bool operator==(const KeyBinding& o) const {
        return vk == o.vk && ctrl == o.ctrl && shift == o.shift && alt == o.alt;
    }
    bool operator!=(const KeyBinding& o) const { return !(*this == o); }
};

static inline bool IsModifierVk(int vk) {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_LWIN || vk == VK_RWIN;
}

static inline const char* ModActionIniKey(ModAction act) {
    switch (act) {
        case MOD_ACT_MENU:            return "mod_menu";
        case MOD_ACT_HELP:            return "help";
        case MOD_ACT_POI_NEXT:        return "poi_next";
        case MOD_ACT_POI_PREV:        return "poi_prev";
        case MOD_ACT_POI_CLOSEST:     return "poi_closest";
        case MOD_ACT_CAT_NEXT:        return "category_next";
        case MOD_ACT_CAT_PREV:        return "category_prev";
        case MOD_ACT_POI_INFO:        return "poi_info";
        case MOD_ACT_STOP_NAV:        return "stop_navigation";
        case MOD_ACT_PARTY_STATS:     return "party_stats";
        case MOD_ACT_REALM_EFFECTS:   return "realm_effects";
        case MOD_ACT_QUEST_INFO:      return "quest_info";
        case MOD_ACT_TUTORIAL_RECALL: return "tutorial_recall";
        case MOD_ACT_MENU_INFO:       return "menu_info";
        case MOD_ACT_DETAIL_1:        return "detail_section_1";
        case MOD_ACT_DETAIL_2:        return "detail_section_2";
        case MOD_ACT_DETAIL_3:        return "detail_section_3";
        case MOD_ACT_DETAIL_4:        return "detail_section_4";
        case MOD_ACT_DETAIL_LIST:     return "detail_section_list";
        case MOD_ACT_DEBUG_TOGGLE:    return "debug_toggle";
        default:                      return "";
    }
}

static inline ModStrId ModActionNameId(ModAction act) {
    switch (act) {
        case MOD_ACT_MENU:            return MSTR_ACT_MENU;
        case MOD_ACT_HELP:            return MSTR_ACT_HELP;
        case MOD_ACT_POI_NEXT:        return MSTR_ACT_POI_NEXT;
        case MOD_ACT_POI_PREV:        return MSTR_ACT_POI_PREV;
        case MOD_ACT_POI_CLOSEST:     return MSTR_ACT_POI_CLOSEST;
        case MOD_ACT_CAT_NEXT:        return MSTR_ACT_CAT_NEXT;
        case MOD_ACT_CAT_PREV:        return MSTR_ACT_CAT_PREV;
        case MOD_ACT_POI_INFO:        return MSTR_ACT_POI_INFO;
        case MOD_ACT_STOP_NAV:        return MSTR_ACT_STOP_NAV;
        case MOD_ACT_PARTY_STATS:     return MSTR_ACT_PARTY_STATS;
        case MOD_ACT_REALM_EFFECTS:   return MSTR_ACT_REALM_EFFECTS;
        case MOD_ACT_QUEST_INFO:      return MSTR_ACT_QUEST_INFO;
        case MOD_ACT_TUTORIAL_RECALL: return MSTR_ACT_TUTORIAL_RECALL;
        case MOD_ACT_MENU_INFO:       return MSTR_ACT_MENU_INFO;
        case MOD_ACT_DETAIL_1:        return MSTR_ACT_DETAIL_1;
        case MOD_ACT_DETAIL_2:        return MSTR_ACT_DETAIL_2;
        case MOD_ACT_DETAIL_3:        return MSTR_ACT_DETAIL_3;
        case MOD_ACT_DETAIL_4:        return MSTR_ACT_DETAIL_4;
        case MOD_ACT_DETAIL_LIST:     return MSTR_ACT_DETAIL_LIST;
        case MOD_ACT_DEBUG_TOGGLE:    return MSTR_ACT_DEBUG_TOGGLE;
        default:                      return MSTR_ACT_MENU;
    }
}

static inline KeyBinding DefaultKeyBinding(ModAction act) {
    switch (act) {
        case MOD_ACT_MENU:            return { VK_F2,        false, false, false };
        case MOD_ACT_HELP:            return { VK_F1,        false, false, false };
        case MOD_ACT_POI_NEXT:        return { VK_OEM_6,     false, false, false }; // ]
        case MOD_ACT_POI_PREV:        return { VK_OEM_4,     false, false, false }; // [
        case MOD_ACT_POI_CLOSEST:     return { VK_OEM_MINUS, false, false, false }; // -
        case MOD_ACT_CAT_NEXT:        return { VK_OEM_6,     true,  false, false }; // Ctrl+]
        case MOD_ACT_CAT_PREV:        return { VK_OEM_4,     true,  false, false }; // Ctrl+[
        case MOD_ACT_POI_INFO:        return { VK_OEM_5,     false, false, false }; // backslash
        case MOD_ACT_STOP_NAV:        return { VK_BACK,      false, false, false }; // Backspace
        case MOD_ACT_PARTY_STATS:     return { VK_OEM_PLUS,  false, false, false }; // =
        case MOD_ACT_REALM_EFFECTS:   return { VK_OEM_PLUS,  true,  false, false }; // Ctrl+=
        case MOD_ACT_QUEST_INFO:      return { VK_OEM_7,     false, false, false }; // '
        case MOD_ACT_TUTORIAL_RECALL: return { VK_OEM_7,     true,  false, false }; // Ctrl+'
        case MOD_ACT_MENU_INFO:       return { VK_OEM_1,     false, false, false }; // ;
        case MOD_ACT_DETAIL_1:        return { '1',          true,  false, false }; // Ctrl+1
        case MOD_ACT_DETAIL_2:        return { '2',          true,  false, false }; // Ctrl+2
        case MOD_ACT_DETAIL_3:        return { '3',          true,  false, false }; // Ctrl+3
        case MOD_ACT_DETAIL_4:        return { '4',          true,  false, false }; // Ctrl+4
        case MOD_ACT_DETAIL_LIST:     return { '0',          true,  false, false }; // Ctrl+0
        case MOD_ACT_DEBUG_TOGGLE:    return { VK_F12,       false, false, false };
        default:                      return {};
    }
}

// Default controller bindings (layout chosen by the user 2026-12-30). Walking and menus keep the D-pad and
// left stick. Shoulders browse points of interest, the right stick (hidden from the game) reads info.
// Only buttons the game never reads are used bare; everything else goes through the LT mod layer.
static inline GamepadBinding DefaultGamepadBinding(ModAction act) {
    GamepadBinding b;
    switch (act) {
        case MOD_ACT_MENU:            b.button = GP_START;      b.mod = true;  break;
        case MOD_ACT_HELP:            b.button = GP_BACK;       b.mod = true;  break;
        case MOD_ACT_POI_NEXT:        b.button = GP_RB;         break;
        case MOD_ACT_POI_PREV:        b.button = GP_LB;         break;
        case MOD_ACT_POI_CLOSEST:     b.button = GP_RT;         break;
        case MOD_ACT_CAT_NEXT:        b.button = GP_RB;         b.mod = true;  break;
        case MOD_ACT_CAT_PREV:        b.button = GP_LB;         b.mod = true;  break;
        case MOD_ACT_POI_INFO:        b.button = GP_RS;         break;
        case MOD_ACT_STOP_NAV:        b.button = GP_LS;         break;
        case MOD_ACT_PARTY_STATS:     b.button = GP_RSTICK_RIGHT; break;
        case MOD_ACT_REALM_EFFECTS:   b.button = GP_RSTICK_DOWN;  break;
        case MOD_ACT_QUEST_INFO:      b.button = GP_RSTICK_UP;    break;
        case MOD_ACT_TUTORIAL_RECALL: b.button = GP_FACE2;      b.mod = true;  break;
        case MOD_ACT_MENU_INFO:       b.button = GP_RSTICK_LEFT;  break;
        case MOD_ACT_DETAIL_1:        b.button = GP_DPAD_UP;    b.mod = true;  break;
        case MOD_ACT_DETAIL_2:        b.button = GP_DPAD_RIGHT; b.mod = true;  break;
        case MOD_ACT_DETAIL_3:        b.button = GP_DPAD_DOWN;  b.mod = true;  break;
        case MOD_ACT_DETAIL_4:        b.button = GP_DPAD_LEFT;  b.mod = true;  break;
        case MOD_ACT_DETAIL_LIST:     b.button = GP_FACE1;      b.mod = true;  break;
        case MOD_ACT_DEBUG_TOGGLE:    break; // unbound on the controller
        default:                      break;
    }
    return b;
}

static inline std::string ModActionPadIniKey(ModAction act) {
    return std::string("pad_") + ModActionIniKey(act);
}

// ============================================================
// Virtual-Key Name Serialization & Spoken Display Formatting
// ============================================================

static inline std::string VkToIniToken(int vk) {
    if (vk <= 0) return "None";
    if (vk >= 'A' && vk <= 'Z') return std::string(1, (char)vk);
    if (vk >= '0' && vk <= '9') return std::string(1, (char)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Numpad" + std::to_string(vk - VK_NUMPAD0);
    switch (vk) {
        case VK_BACK:       return "Backspace";
        case VK_TAB:        return "Tab";
        case VK_RETURN:     return "Enter";
        case VK_PAUSE:      return "Pause";
        case VK_CAPITAL:    return "CapsLock";
        case VK_SPACE:      return "Space";
        case VK_PRIOR:      return "PageUp";
        case VK_NEXT:       return "PageDown";
        case VK_END:        return "End";
        case VK_HOME:       return "Home";
        case VK_LEFT:       return "Left";
        case VK_UP:         return "Up";
        case VK_RIGHT:      return "Right";
        case VK_DOWN:       return "Down";
        case VK_INSERT:     return "Insert";
        case VK_DELETE:     return "Delete";
        case VK_MULTIPLY:   return "NumpadMultiply";
        case VK_ADD:        return "NumpadAdd";
        case VK_SUBTRACT:   return "NumpadSubtract";
        case VK_DECIMAL:    return "NumpadDecimal";
        case VK_DIVIDE:     return "NumpadDivide";
        case VK_OEM_1:      return "Semicolon";
        case VK_OEM_PLUS:   return "Equals";
        case VK_OEM_COMMA:  return "Comma";
        case VK_OEM_MINUS:  return "Minus";
        case VK_OEM_PERIOD: return "Period";
        case VK_OEM_2:      return "Slash";
        case VK_OEM_3:      return "Grave";
        case VK_OEM_4:      return "LeftBracket";
        case VK_OEM_5:      return "Backslash";
        case VK_OEM_6:      return "RightBracket";
        case VK_OEM_7:      return "Apostrophe";
        default: {
            char buf[16];
            snprintf(buf, sizeof(buf), "VK_0x%02X", vk & 0xFF);
            return std::string(buf);
        }
    }
}

static inline int IniTokenToVk(const std::string& tok) {
    if (tok.empty()) return 0;
    auto eq = [&](const char* lit) -> bool {
        if (tok.size() != strlen(lit)) return false;
        for (size_t i = 0; i < tok.size(); ++i) {
            if (tolower((unsigned char)tok[i]) != tolower((unsigned char)lit[i])) return false;
        }
        return true;
    };
    if (eq("None") || eq("Unbound")) return 0;
    if (tok.size() == 1) {
        char c = tok[0];
        if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 'A');
        if (c >= 'A' && c <= 'Z') return (int)c;
        if (c >= '0' && c <= '9') return (int)c;
        if (c == '[') return VK_OEM_4;
        if (c == ']') return VK_OEM_6;
        if (c == '-') return VK_OEM_MINUS;
        if (c == '=') return VK_OEM_PLUS;
        if (c == '\\') return VK_OEM_5;
        if (c == '\'') return VK_OEM_7;
        if (c == ';') return VK_OEM_1;
        if (c == ',') return VK_OEM_COMMA;
        if (c == '.') return VK_OEM_PERIOD;
        if (c == '/') return VK_OEM_2;
        if (c == '`') return VK_OEM_3;
    }
    if ((tok[0] == 'F' || tok[0] == 'f') && tok.size() >= 2 && tok.size() <= 3) {
        bool allDigits = true;
        for (size_t i = 1; i < tok.size(); ++i) if (!isdigit((unsigned char)tok[i])) allDigits = false;
        if (allDigits) {
            int n = atoi(tok.c_str() + 1);
            if (n >= 1 && n <= 24) return VK_F1 + (n - 1);
        }
    }
    if (tok.size() == 7 && (tok[0] == 'N' || tok[0] == 'n')) {
        std::string pref = tok.substr(0, 6);
        if ((pref == "Numpad" || pref == "numpad" || pref == "NUMPAD") &&
            tok[6] >= '0' && tok[6] <= '9') {
            return VK_NUMPAD0 + (tok[6] - '0');
        }
    }
    if (eq("Backspace"))      return VK_BACK;
    if (eq("Tab"))            return VK_TAB;
    if (eq("Enter") || eq("Return")) return VK_RETURN;
    if (eq("Pause"))          return VK_PAUSE;
    if (eq("CapsLock"))       return VK_CAPITAL;
    if (eq("Space"))          return VK_SPACE;
    if (eq("PageUp"))         return VK_PRIOR;
    if (eq("PageDown"))       return VK_NEXT;
    if (eq("End"))            return VK_END;
    if (eq("Home"))           return VK_HOME;
    if (eq("Left"))           return VK_LEFT;
    if (eq("Up"))             return VK_UP;
    if (eq("Right"))          return VK_RIGHT;
    if (eq("Down"))           return VK_DOWN;
    if (eq("Insert"))         return VK_INSERT;
    if (eq("Delete"))         return VK_DELETE;
    if (eq("NumpadMultiply")) return VK_MULTIPLY;
    if (eq("NumpadAdd"))      return VK_ADD;
    if (eq("NumpadSubtract")) return VK_SUBTRACT;
    if (eq("NumpadDecimal"))  return VK_DECIMAL;
    if (eq("NumpadDivide"))   return VK_DIVIDE;
    if (eq("Semicolon"))      return VK_OEM_1;
    if (eq("Equals"))         return VK_OEM_PLUS;
    if (eq("Comma"))          return VK_OEM_COMMA;
    if (eq("Minus"))          return VK_OEM_MINUS;
    if (eq("Period"))         return VK_OEM_PERIOD;
    if (eq("Slash"))          return VK_OEM_2;
    if (eq("Grave"))          return VK_OEM_3;
    if (eq("LeftBracket"))    return VK_OEM_4;
    if (eq("Backslash"))      return VK_OEM_5;
    if (eq("RightBracket"))   return VK_OEM_6;
    if (eq("Apostrophe"))     return VK_OEM_7;
    if (tok.size() > 5 && (tok.rfind("VK_0x", 0) == 0 || tok.rfind("vk_0x", 0) == 0)) {
        int val = (int)strtol(tok.c_str() + 5, nullptr, 16);
        if (val >= 1 && val <= 254 && !IsModifierVk(val)) return val;
    }
    return 0;
}

static inline std::string SerializeKeyBinding(const KeyBinding& b) {
    if (b.IsUnbound()) return "None";
    std::string out;
    if (b.ctrl)  out += "Ctrl+";
    if (b.shift) out += "Shift+";
    if (b.alt)   out += "Alt+";
    out += VkToIniToken(b.vk);
    return out;
}

static inline bool ParseKeyBinding(const std::string& raw, KeyBinding& out) {
    // Trim whitespace
    size_t s = 0, e = raw.size();
    while (s < e && isspace((unsigned char)raw[s])) s++;
    while (e > s && isspace((unsigned char)raw[e - 1])) e--;
    std::string str = raw.substr(s, e - s);
    if (str.empty()) return false;

    KeyBinding b;
    // Check "None" / "Unbound"
    if (IniTokenToVk(str) == 0 && (str == "None" || str == "none" || str == "Unbound" || str == "unbound")) {
        out = b;
        return true;
    }

    // Split on '+' while preserving a bare '+' if present
    size_t pos = 0;
    std::vector<std::string> parts;
    while (pos < str.size()) {
        size_t plus = str.find('+', pos);
        if (plus == std::string::npos) {
            parts.push_back(str.substr(pos));
            break;
        }
        parts.push_back(str.substr(pos, plus - pos));
        pos = plus + 1;
    }
    if (parts.empty()) return false;

    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        std::string m = parts[i];
        for (char& c : m) c = (char)tolower((unsigned char)c);
        if (m == "ctrl" || m == "control") b.ctrl = true;
        else if (m == "shift")             b.shift = true;
        else if (m == "alt")               b.alt = true;
        else return false;
    }

    int vk = IniTokenToVk(parts.back());
    if (vk <= 0 || IsModifierVk(vk)) return false;
    b.vk = vk;
    out = b;
    return true;
}

static inline std::string VkToSpokenName(int vk) {
    if (vk <= 0) return std::string(Tr(MSTR_MODMENU_NOT_BOUND));
    if (vk >= 'A' && vk <= 'Z') return std::string(1, (char)vk);
    if (vk >= '0' && vk <= '9') return std::string(1, (char)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Numpad " + std::to_string(vk - VK_NUMPAD0);
    switch (vk) {
        case VK_BACK:       return "Backspace";
        case VK_TAB:        return "Tab";
        case VK_RETURN:     return "Enter";
        case VK_PAUSE:      return "Pause";
        case VK_CAPITAL:    return "Caps Lock";
        case VK_SPACE:      return "Space";
        case VK_PRIOR:      return "Page Up";
        case VK_NEXT:       return "Page Down";
        case VK_END:        return "End";
        case VK_HOME:       return "Home";
        case VK_LEFT:       return "Left Arrow";
        case VK_UP:         return "Up Arrow";
        case VK_RIGHT:      return "Right Arrow";
        case VK_DOWN:       return "Down Arrow";
        case VK_INSERT:     return "Insert";
        case VK_DELETE:     return "Delete";
        case VK_MULTIPLY:   return "Numpad Multiply";
        case VK_ADD:        return "Numpad Plus";
        case VK_SUBTRACT:   return "Numpad Minus";
        case VK_DECIMAL:    return "Numpad Dot";
        case VK_DIVIDE:     return "Numpad Divide";
        case VK_OEM_1:      return "Semicolon";
        case VK_OEM_PLUS:   return "Equals";
        case VK_OEM_COMMA:  return "Comma";
        case VK_OEM_MINUS:  return "Minus";
        case VK_OEM_PERIOD: return "Period";
        case VK_OEM_2:      return "Slash";
        case VK_OEM_3:      return "Grave";
        case VK_OEM_4:      return "Left bracket";
        case VK_OEM_5:      return "Backslash";
        case VK_OEM_6:      return "Right bracket";
        case VK_OEM_7:      return "Apostrophe";
        default: break;
    }
#ifdef MAPVK_VK_TO_VSC
    UINT scan = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    if (scan != 0) {
        wchar_t wbuf[64] = {};
        if (GetKeyNameTextW((LONG)(scan << 16), wbuf, 64) > 0) {
            char utf8[192] = {};
            if (WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, utf8, sizeof(utf8), NULL, NULL) > 0 && utf8[0]) {
                return std::string(utf8);
            }
        }
    }
#endif
    return VkToIniToken(vk);
}

static inline std::string FormatKeyBindingSpoken(const KeyBinding& b) {
    if (b.IsUnbound()) return std::string(Tr(MSTR_MODMENU_NOT_BOUND));
    std::string out;
    if (b.ctrl)  out += "Ctrl + ";
    if (b.shift) out += "Shift + ";
    if (b.alt)   out += "Alt + ";
    out += VkToSpokenName(b.vk);
    return out;
}

// ============================================================
// Mod Configuration State & INI Persistence
// ============================================================

enum BeaconMode {
    BEACON_MODE_STEREO = 0,      // Continuous 2D stereo beacon + "Go <dir>" prompts
    BEACON_MODE_MONO_TURNS = 1,  // Quiet straightaways, ascending tones before turns + "<dir> <steps>"
    BEACON_MODE_COUNT
};

static inline int ClampBeaconVolume(int pct) {
    if (pct < 0) return 0;
    if (pct > 100) return 100;
    return pct;
}

static inline int ClampBeaconMode(int mode) {
    if (mode == BEACON_MODE_MONO_TURNS) return BEACON_MODE_MONO_TURNS;
    return BEACON_MODE_STEREO;
}

static inline const char* BeaconModeToIniToken(int mode) {
    return (ClampBeaconMode(mode) == BEACON_MODE_MONO_TURNS) ? "mono" : "stereo";
}

static inline int ParseBeaconModeToken(const std::string& val) {
    std::string low = val;
    for (char& c : low) c = (char)tolower((unsigned char)c);
    if (low == "mono" || low == "turn_tones" || low == "turns" || low == "1") {
        return BEACON_MODE_MONO_TURNS;
    }
    return BEACON_MODE_STEREO;
}

struct ModConfig {
    int beaconVolume = 50;                 // 0..100 (0 = muted, 50 = original default volume, 100 = max)
    int beaconMode   = BEACON_MODE_STEREO; // BEACON_MODE_STEREO or BEACON_MODE_MONO_TURNS
    bool controllerEnabled = true;         // mod reacts to controller buttons
    KeyBinding keys[MOD_ACT_COUNT];
    GamepadBinding pads[MOD_ACT_COUNT];

    ModConfig() { ResetDefaults(); }

    void ResetDefaults() {
        beaconVolume = 50;
        beaconMode   = BEACON_MODE_STEREO;
        controllerEnabled = true;
        for (int i = 0; i < MOD_ACT_COUNT; ++i) {
            keys[i] = DefaultKeyBinding((ModAction)i);
            pads[i] = DefaultGamepadBinding((ModAction)i);
        }
    }

    // Bind `act` to `binding`. If another action already holds the exact same binding:
    //  - If that other action is MOD_ACT_MENU, swap the two bindings so MOD_ACT_MENU stays reachable.
    //  - Otherwise unbind the other action.
    // Returns the conflicting action index (or -1 if none), and sets outSwapped=true if swapped.
    int SetBinding(ModAction act, const KeyBinding& binding, bool* outSwapped = nullptr) {
        if (outSwapped) *outSwapped = false;
        if (act < 0 || act >= MOD_ACT_COUNT) return -1;
        KeyBinding prev = keys[act];
        int conflict = -1;
        if (!binding.IsUnbound()) {
            for (int i = 0; i < MOD_ACT_COUNT; ++i) {
                if (i == (int)act) continue;
                if (keys[i] == binding) {
                    conflict = i;
                    if (i == (int)MOD_ACT_MENU) {
                        keys[i] = prev.IsUnbound() ? DefaultKeyBinding(MOD_ACT_MENU) : prev;
                        if (outSwapped) *outSwapped = true;
                    } else {
                        keys[i] = KeyBinding{};
                    }
                    break;
                }
            }
        }
        keys[act] = binding;
        return conflict;
    }

    // Reset a single action to its default key (resolving any conflict cleanly).
    int ResetKey(ModAction act, bool* outSwapped = nullptr) {
        return SetBinding(act, DefaultKeyBinding(act), outSwapped);
    }

    // Controller counterpart of SetBinding (same conflict rules: the Mod Settings binding is swapped,
    // any other conflicting action is unbound). Invalid bindings (bare game button, the modifier
    // itself) are rejected and return -2 without changing anything.
    int SetGamepadBinding(ModAction act, const GamepadBinding& binding, bool* outSwapped = nullptr) {
        if (outSwapped) *outSwapped = false;
        if (act < 0 || act >= MOD_ACT_COUNT) return -1;
        if (!GpBindingIsValid(binding)) return -2;
        GamepadBinding prev = pads[act];
        int conflict = -1;
        if (!binding.IsUnbound()) {
            for (int i = 0; i < MOD_ACT_COUNT; ++i) {
                if (i == (int)act) continue;
                if (!pads[i].IsUnbound() && pads[i] == binding) {
                    conflict = i;
                    if (i == (int)MOD_ACT_MENU) {
                        pads[i] = prev.IsUnbound() ? DefaultGamepadBinding(MOD_ACT_MENU) : prev;
                        if (outSwapped) *outSwapped = true;
                    } else {
                        pads[i] = GamepadBinding{};
                    }
                    break;
                }
            }
        }
        pads[act] = binding;
        return conflict;
    }

    int ResetGamepadBinding(ModAction act, bool* outSwapped = nullptr) {
        return SetGamepadBinding(act, DefaultGamepadBinding(act), outSwapped);
    }

    // Match a freshly pressed controller button. `modHeld` = the LT modifier is down; the modifier
    // state must match exactly (a bare binding never fires while LT is held, and vice versa).
    ModAction MatchGamepadPressed(int button, bool modHeld) const {
        if (button < 0 || button >= GP_BUTTON_COUNT || button == GP_MODIFIER_BUTTON) return MOD_ACT_COUNT;
        for (int i = 0; i < MOD_ACT_COUNT; ++i) {
            const GamepadBinding& b = pads[i];
            if (b.IsUnbound()) continue;
            if (b.button == button && b.mod == modHeld) return (ModAction)i;
        }
        return MOD_ACT_COUNT;
    }

    // Match a pressed key + current modifier state against all configured bindings.
    // Exact modifier match is required, preferring higher modifier specificity if any overlap.
    // Returns MOD_ACT_COUNT if no binding matches.
    ModAction MatchPressed(int vk, bool ctrl, bool shift, bool alt) const {
        if (vk <= 0) return MOD_ACT_COUNT;
        ModAction best = MOD_ACT_COUNT;
        int bestMods = -1;
        for (int i = 0; i < MOD_ACT_COUNT; ++i) {
            const KeyBinding& b = keys[i];
            if (b.IsUnbound() || b.vk != vk) continue;
            if (b.ctrl == ctrl && b.shift == shift && b.alt == alt) {
                int mc = b.ModCount();
                if (mc > bestMods) {
                    bestMods = mc;
                    best = (ModAction)i;
                }
            }
        }
        return best;
    }
};

static inline std::string SerializeModConfig(const ModConfig& cfg) {
    std::string out;
    out += "; Siralim Ultimate Accessibility Mod settings\n";
    out += "[Audio]\n";
    out += "beacon_volume=" + std::to_string(ClampBeaconVolume(cfg.beaconVolume)) + "\n";
    out += "beacon_mode=" + std::string(BeaconModeToIniToken(cfg.beaconMode)) + "\n\n";
    out += "[Controller]\n";
    out += std::string("controller=") + (cfg.controllerEnabled ? "on" : "off") + "\n\n";
    out += "[Keybindings]\n";
    for (int i = 0; i < MOD_ACT_COUNT; ++i) {
        out += ModActionIniKey((ModAction)i);
        out += "=";
        out += SerializeKeyBinding(cfg.keys[i]);
        out += "\n";
    }
    out += "\n[ControllerBindings]\n";
    for (int i = 0; i < MOD_ACT_COUNT; ++i) {
        out += ModActionPadIniKey((ModAction)i);
        out += "=";
        out += SerializeGamepadBinding(cfg.pads[i]);
        out += "\n";
    }
    return out;
}

static inline void ParseModConfig(const std::string& text, ModConfig& cfg) {
    cfg.ResetDefaults();
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = (nl < text.size()) ? (nl + 1) : text.size();

        // Strip trailing CR/whitespace and leading whitespace
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        size_t start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) start++;
        if (start > 0) line.erase(0, start);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        size_t vs = 0;
        while (vs < val.size() && (val[vs] == ' ' || val[vs] == '\t')) vs++;
        if (vs > 0) val.erase(0, vs);

        if (key == "beacon_volume") {
            cfg.beaconVolume = ClampBeaconVolume(atoi(val.c_str()));
            continue;
        }
        if (key == "beacon_mode") {
            cfg.beaconMode = ParseBeaconModeToken(val);
            continue;
        }
        if (key == "controller") {
            std::string low = GpLower(val);
            cfg.controllerEnabled = !(low == "off" || low == "0" || low == "false" || low == "no");
            continue;
        }
        if (key.rfind("pad_", 0) == 0) {
            for (int i = 0; i < MOD_ACT_COUNT; ++i) {
                if (key == ModActionPadIniKey((ModAction)i)) {
                    GamepadBinding gb;
                    if (ParseGamepadBinding(val, gb)) {
                        if (i == (int)MOD_ACT_MENU && gb.IsUnbound()) gb = DefaultGamepadBinding(MOD_ACT_MENU);
                        cfg.pads[i] = gb;
                    }
                    break;
                }
            }
            continue;
        }
        for (int i = 0; i < MOD_ACT_COUNT; ++i) {
            if (key == ModActionIniKey((ModAction)i)) {
                KeyBinding kb;
                if (ParseKeyBinding(val, kb)) {
                    // Never allow MOD_ACT_MENU to load as unbound from a broken config
                    if (i == (int)MOD_ACT_MENU && kb.IsUnbound()) {
                        kb = DefaultKeyBinding(MOD_ACT_MENU);
                    }
                    cfg.keys[i] = kb;
                }
                break;
            }
        }
    }
}

static inline bool LoadModConfigFile(const char* path, ModConfig& cfg) {
    cfg.ResetDefaults();
    if (!path || !path[0]) return false;
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    std::string content;
    char buf[512];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        content.append(buf, n);
    }
    fclose(f);
    ParseModConfig(content, cfg);
    return true;
}

static inline bool SaveModConfigFile(const char* path, const ModConfig& cfg) {
    if (!path || !path[0]) return false;
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    std::string data = SerializeModConfig(cfg);
    size_t written = fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    return written == data.size();
}

static inline std::string FormatBeaconVolumeValue(int pct) {
    pct = ClampBeaconVolume(pct);
    if (pct <= 0) return std::string(Tr(MSTR_MODMENU_MUTED));
    return std::to_string(pct) + "%";
}

static inline std::string FormatBeaconModeValue(int mode) {
    if (ClampBeaconMode(mode) == BEACON_MODE_MONO_TURNS) {
        return std::string(Tr(MSTR_MODMENU_BEACON_MODE_MONO));
    }
    return std::string(Tr(MSTR_MODMENU_BEACON_MODE_STEREO));
}

// Build live F1 help text reflecting the user's currently bound keys (in the active language).
// With includeController, the controller bindings follow (named for the detected controller family).
static inline std::string FormatDynamicHelpText(const ModConfig& cfg, bool includeController = false,
                                                GpStyle padStyle = GP_STYLE_XBOX) {
    std::string out = std::string(Tr(MSTR_MODMENU_KEY_HEADER)) + ". ";
    bool first = true;
    for (int i = 0; i < MOD_ACT_COUNT; ++i) {
        const KeyBinding& b = cfg.keys[i];
        if (b.IsUnbound()) continue;
        if (!first) out += ", ";
        first = false;
        out += FormatKeyBindingSpoken(b) + ": " + Tr(ModActionNameId((ModAction)i));
    }
    out += ".";
    if (includeController && cfg.controllerEnabled) {
        out += " " + std::string(Tr(MSTR_GP_HELP_HEADER)) + ". ";
        bool firstPad = true;
        for (int i = 0; i < MOD_ACT_COUNT; ++i) {
            const GamepadBinding& g = cfg.pads[i];
            if (g.IsUnbound()) continue;
            if (!firstPad) out += ", ";
            firstPad = false;
            out += FormatGamepadBindingSpoken(g, padStyle) + ": " + Tr(ModActionNameId((ModAction)i));
        }
        out += ".";
    }
    return out;
}
