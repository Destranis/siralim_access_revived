// gamepad.h — Controller (gamepad) support core for the Siralim accessibility mod.
// Header-only, STL-only (no Win32 / GameMaker dependencies) so tests.cpp can cover all of it.
//
// HOW THE GAME USES A CONTROLLER (verified from obj_resolution_Step_0 in SiralimUltimate.exe):
// the game never acts on gamepad buttons directly. Each frame obj_resolution polls ONE pad with
// gamepad_button_check / gamepad_axis_value and turns it into simulated keyboard presses:
//   D-pad or either stick -> W A S D,  A (face1) or X (face3) -> E,  B (face2) -> Q,  Y (face4) -> F.
// That block only runs while global.disable_gamepads == 0. Shoulders, triggers, Back, Start and
// both stick clicks are never read by the game, so they are free for mod hotkeys. The game also walks
// with the RIGHT stick (same W A S D as the D-pad and left stick); the host hides the right stick from
// the game (gamepad_axis_value hook) and uses its four directions as extra mod buttons instead.
//
// The mod reads the pad through the SAME GameMaker gamepad functions the game uses, so every
// controller the game understands (XInput: Xbox and Steam Input; DirectInput through GameMaker's
// SDL mapping database: PlayStation, Switch Pro, generic pads) works with the mod too.
//
// Buttons are stored by POSITION (GameMaker gp_* order), not by label: "face1" is the bottom face
// button on every controller (A on Xbox, Cross on PlayStation, B on Nintendo). Spoken names follow
// the detected controller family so the user hears the label printed on their own controller.
//
// The modifier button (LT / L2 / ZL) opens a "mod layer": while it is held the host tells the
// game to ignore the controller, so any button (including face buttons and the D-pad) can be part
// of a mod combination without the game reacting to it.

#pragma once
#include <string>
#include <cstring>
#include <cctype>
#include "mod_i18n.h"

enum GpButton {
    GP_FACE1 = 0,   // bottom face: Xbox A, PlayStation Cross, Nintendo B
    GP_FACE2,       // right face:  Xbox B, PlayStation Circle, Nintendo A
    GP_FACE3,       // left face:   Xbox X, PlayStation Square, Nintendo Y
    GP_FACE4,       // top face:    Xbox Y, PlayStation Triangle, Nintendo X
    GP_LB,          // left shoulder
    GP_RB,          // right shoulder
    GP_LT,          // left trigger (the mod-layer modifier)
    GP_RT,          // right trigger
    GP_BACK,        // View / Share / Minus
    GP_START,       // Menu / Options / Plus
    GP_LS,          // left stick click
    GP_RS,          // right stick click
    GP_DPAD_UP,
    GP_DPAD_DOWN,
    GP_DPAD_LEFT,
    GP_DPAD_RIGHT,
    GP_RSTICK_UP,   // virtual buttons: right stick pushed past GP_RSTICK_THRESHOLD
    GP_RSTICK_DOWN,
    GP_RSTICK_LEFT,
    GP_RSTICK_RIGHT,
    GP_BUTTON_COUNT
};

static const int GP_PHYSICAL_BUTTON_COUNT = GP_RSTICK_UP; // real gp_* buttons (face1 .. padr)

// GameMaker constants: gp_face1 = 32769 ... gp_padr = 32784, gp_axislh = 32785, gp_axislv = 32786.
static const int GM_GP_FIRST_BUTTON = 32769;
static const int GM_GP_AXIS_LH      = 32785;
static const int GM_GP_AXIS_LV      = 32786;
static const int GM_GP_AXIS_RH      = 32787;
static const int GM_GP_AXIS_RV      = 32788;

static const int GP_MODIFIER_BUTTON = GP_LT;

static inline int GpButtonToGmConstant(int btn) {
    return (btn >= 0 && btn < GP_PHYSICAL_BUTTON_COUNT) ? GM_GP_FIRST_BUTTON + btn : -1;
}

// Buttons the GAME reacts to (through its simulated W/A/S/D/E/Q/F keys). A bare press of one of
// these would also trigger the game, so a mod binding may only use them together with the modifier.
static inline bool GpIsGameButton(int btn) {
    return btn == GP_FACE1 || btn == GP_FACE2 || btn == GP_FACE3 || btn == GP_FACE4 ||
           btn == GP_DPAD_UP || btn == GP_DPAD_DOWN || btn == GP_DPAD_LEFT || btn == GP_DPAD_RIGHT;
}

// ============================================================
// Controller family detection & spoken button names
// ============================================================

enum GpStyle {
    GP_STYLE_XBOX = 0,      // also the generic fallback (XInput, Steam Input, unknown pads)
    GP_STYLE_PLAYSTATION,
    GP_STYLE_NINTENDO,
    GP_STYLE_COUNT
};

static inline std::string GpLower(const std::string& s) {
    std::string o = s;
    for (char& c : o) c = (char)tolower((unsigned char)c);
    return o;
}

// Classify gamepad_get_description(). Examples GameMaker reports: "XInput STANDARD GAMEPAD",
// "Xbox 360 Controller", "Wireless Controller" (DualShock 4 over DirectInput),
// "DualSense Wireless Controller", "PS4 Controller", "Nintendo Switch Pro Controller", "Pro Controller".
static inline GpStyle DetectGamepadStyle(const std::string& description) {
    std::string d = GpLower(description);
    if (d.empty()) return GP_STYLE_XBOX;
    if (d.find("xinput") != std::string::npos || d.find("xbox") != std::string::npos ||
        d.find("x-box") != std::string::npos) {
        return GP_STYLE_XBOX;
    }
    static const char* const kPs[] = { "dualsense", "dualshock", "playstation", "ps3", "ps4", "ps5",
                                       "sony", "ps controller" };
    for (const char* k : kPs) if (d.find(k) != std::string::npos) return GP_STYLE_PLAYSTATION;
    if (d == "wireless controller") return GP_STYLE_PLAYSTATION; // DS4/DualSense product string
    static const char* const kNin[] = { "nintendo", "switch", "pro controller", "joy-con", "joycon" };
    for (const char* k : kNin) if (d.find(k) != std::string::npos) return GP_STYLE_NINTENDO;
    return GP_STYLE_XBOX;
}

static inline const char* GpStyleName(GpStyle style) {
    switch (style) {
        case GP_STYLE_PLAYSTATION: return "PlayStation";
        case GP_STYLE_NINTENDO:    return "Nintendo";
        default:                   return "Xbox";
    }
}

static inline std::string GpButtonSpokenName(int btn, GpStyle style) {
    switch (btn) {
        case GP_DPAD_UP:    return Tr(MSTR_GP_DPAD_UP);
        case GP_DPAD_DOWN:  return Tr(MSTR_GP_DPAD_DOWN);
        case GP_DPAD_LEFT:  return Tr(MSTR_GP_DPAD_LEFT);
        case GP_DPAD_RIGHT: return Tr(MSTR_GP_DPAD_RIGHT);
        case GP_RSTICK_UP:    return Tr(MSTR_GP_RSTICK_UP);
        case GP_RSTICK_DOWN:  return Tr(MSTR_GP_RSTICK_DOWN);
        case GP_RSTICK_LEFT:  return Tr(MSTR_GP_RSTICK_LEFT);
        case GP_RSTICK_RIGHT: return Tr(MSTR_GP_RSTICK_RIGHT);
        default: break;
    }
    if (style == GP_STYLE_PLAYSTATION) {
        switch (btn) {
            case GP_FACE1: return "Cross";
            case GP_FACE2: return "Circle";
            case GP_FACE3: return "Square";
            case GP_FACE4: return "Triangle";
            case GP_LB:    return "L1";
            case GP_RB:    return "R1";
            case GP_LT:    return "L2";
            case GP_RT:    return "R2";
            case GP_BACK:  return "Share";
            case GP_START: return "Options";
            case GP_LS:    return "L3";
            case GP_RS:    return "R3";
            default:       return "";
        }
    }
    if (style == GP_STYLE_NINTENDO) {
        switch (btn) {
            case GP_FACE1: return "B";
            case GP_FACE2: return "A";
            case GP_FACE3: return "Y";
            case GP_FACE4: return "X";
            case GP_LB:    return "L";
            case GP_RB:    return "R";
            case GP_LT:    return "ZL";
            case GP_RT:    return "ZR";
            case GP_BACK:  return "Minus";
            case GP_START: return "Plus";
            case GP_LS:    return Tr(MSTR_GP_LSTICK);
            case GP_RS:    return Tr(MSTR_GP_RSTICK);
            default:       return "";
        }
    }
    switch (btn) {
        case GP_FACE1: return "A";
        case GP_FACE2: return "B";
        case GP_FACE3: return "X";
        case GP_FACE4: return "Y";
        case GP_LB:    return "LB";
        case GP_RB:    return "RB";
        case GP_LT:    return "LT";
        case GP_RT:    return "RT";
        case GP_BACK:  return "View";
        case GP_START: return "Menu";
        case GP_LS:    return Tr(MSTR_GP_LSTICK);
        case GP_RS:    return Tr(MSTR_GP_RSTICK);
        default:       return "";
    }
}

// ============================================================
// Bindings
// ============================================================

struct GamepadBinding {
    int  button = -1;     // GpButton, -1 = unbound
    bool mod    = false;  // true = the modifier (LT) must be held

    bool IsUnbound() const { return button < 0 || button >= GP_BUTTON_COUNT; }
    bool operator==(const GamepadBinding& o) const {
        if (IsUnbound() && o.IsUnbound()) return true;
        return button == o.button && mod == o.mod;
    }
    bool operator!=(const GamepadBinding& o) const { return !(*this == o); }
};

// A binding the host can actually fire: never the modifier itself, and game buttons only with it.
static inline bool GpBindingIsValid(const GamepadBinding& b) {
    if (b.IsUnbound()) return true;
    if (b.button == GP_MODIFIER_BUTTON) return false;
    if (!b.mod && GpIsGameButton(b.button)) return false;
    return true;
}

static inline std::string FormatGamepadBindingSpoken(const GamepadBinding& b, GpStyle style) {
    if (b.IsUnbound()) return std::string(Tr(MSTR_MODMENU_NOT_BOUND));
    std::string out;
    if (b.mod) out += GpButtonSpokenName(GP_MODIFIER_BUTTON, style) + " + ";
    out += GpButtonSpokenName(b.button, style);
    return out;
}

// INI tokens are position-based (Xbox labels) so a config works with any controller.
static inline const char* GpButtonIniToken(int btn) {
    switch (btn) {
        case GP_FACE1:      return "A";
        case GP_FACE2:      return "B";
        case GP_FACE3:      return "X";
        case GP_FACE4:      return "Y";
        case GP_LB:         return "LB";
        case GP_RB:         return "RB";
        case GP_LT:         return "LT";
        case GP_RT:         return "RT";
        case GP_BACK:       return "Back";
        case GP_START:      return "Start";
        case GP_LS:         return "LS";
        case GP_RS:         return "RS";
        case GP_DPAD_UP:    return "DpadUp";
        case GP_DPAD_DOWN:  return "DpadDown";
        case GP_DPAD_LEFT:  return "DpadLeft";
        case GP_DPAD_RIGHT: return "DpadRight";
        case GP_RSTICK_UP:    return "RStickUp";
        case GP_RSTICK_DOWN:  return "RStickDown";
        case GP_RSTICK_LEFT:  return "RStickLeft";
        case GP_RSTICK_RIGHT: return "RStickRight";
        default:            return "None";
    }
}

static inline int GpIniTokenToButton(const std::string& tok) {
    std::string t = GpLower(tok);
    for (int b = 0; b < GP_BUTTON_COUNT; ++b) {
        if (t == GpLower(GpButtonIniToken(b))) return b;
    }
    // Friendly aliases (PlayStation / Nintendo / long names)
    if (t == "cross")                       return GP_FACE1;
    if (t == "circle")                      return GP_FACE2;
    if (t == "square")                      return GP_FACE3;
    if (t == "triangle")                    return GP_FACE4;
    if (t == "l1")                          return GP_LB;
    if (t == "r1")                          return GP_RB;
    if (t == "l2" || t == "zl")             return GP_LT;
    if (t == "r2" || t == "zr")             return GP_RT;
    if (t == "select" || t == "view" || t == "share" || t == "minus") return GP_BACK;
    if (t == "menu" || t == "options" || t == "plus")                 return GP_START;
    if (t == "l3")                          return GP_LS;
    if (t == "r3")                          return GP_RS;
    if (t == "up")                          return GP_DPAD_UP;
    if (t == "down")                        return GP_DPAD_DOWN;
    if (t == "left")                        return GP_DPAD_LEFT;
    if (t == "right")                       return GP_DPAD_RIGHT;
    return -1;
}

static inline std::string SerializeGamepadBinding(const GamepadBinding& b) {
    if (b.IsUnbound()) return "None";
    std::string out;
    if (b.mod) out += std::string(GpButtonIniToken(GP_MODIFIER_BUTTON)) + "+";
    out += GpButtonIniToken(b.button);
    return out;
}

static inline bool ParseGamepadBinding(const std::string& raw, GamepadBinding& out) {
    size_t s = 0, e = raw.size();
    while (s < e && isspace((unsigned char)raw[s])) s++;
    while (e > s && isspace((unsigned char)raw[e - 1])) e--;
    std::string str = raw.substr(s, e - s);
    if (str.empty()) return false;
    std::string low = GpLower(str);
    if (low == "none" || low == "unbound") { out = GamepadBinding{}; return true; }

    GamepadBinding b;
    size_t plus = str.find('+');
    std::string last = str;
    if (plus != std::string::npos) {
        std::string first = str.substr(0, plus);
        last = str.substr(plus + 1);
        while (!first.empty() && isspace((unsigned char)first.back())) first.pop_back();
        size_t ls = 0;
        while (ls < last.size() && isspace((unsigned char)last[ls])) ls++;
        last.erase(0, ls);
        if (GpIniTokenToButton(first) != GP_MODIFIER_BUTTON) return false;
        if (last.find('+') != std::string::npos) return false;
        b.mod = true;
    }
    int btn = GpIniTokenToButton(last);
    if (btn < 0) return false;
    b.button = btn;
    if (!GpBindingIsValid(b)) return false;
    out = b;
    return true;
}

// ============================================================
// Per-frame state, edge detection & menu auto-repeat
// ============================================================

struct GamepadFrame {
    bool  down[GP_BUTTON_COUNT] = {};
    float lx = 0.0f;   // left stick, -1 (left) .. 1 (right)
    float ly = 0.0f;   // left stick, -1 (up) .. 1 (down) — GameMaker axis convention
    float rx = 0.0f;   // right stick (also exposed as the GP_RSTICK_* virtual buttons)
    float ry = 0.0f;
    bool  connected = false;

    bool AnyDown() const {
        for (int i = 0; i < GP_BUTTON_COUNT; ++i) if (down[i]) return true;
        return false;
    }
};

static const float GP_STICK_THRESHOLD = 0.5f;
static const float GP_RSTICK_THRESHOLD = 0.6f;

// Turn the right stick into four virtual buttons (dominant axis only, so a diagonal is one direction).
static inline void GpApplyRightStick(GamepadFrame& f, float rx, float ry) {
    f.rx = rx;
    f.ry = ry;
    f.down[GP_RSTICK_UP] = f.down[GP_RSTICK_DOWN] = f.down[GP_RSTICK_LEFT] = f.down[GP_RSTICK_RIGHT] = false;
    float ax = rx < 0 ? -rx : rx;
    float ay = ry < 0 ? -ry : ry;
    if (ax < GP_RSTICK_THRESHOLD && ay < GP_RSTICK_THRESHOLD) return;
    if (ay >= ax) f.down[ry < 0 ? GP_RSTICK_UP : GP_RSTICK_DOWN] = true;
    else          f.down[rx < 0 ? GP_RSTICK_LEFT : GP_RSTICK_RIGHT] = true;
}

// Direction (0 none, else GP_DPAD_*) from the D-pad, falling back to the left stick.
static inline int GpFrameDirection(const GamepadFrame& f) {
    if (f.down[GP_DPAD_UP])    return GP_DPAD_UP;
    if (f.down[GP_DPAD_DOWN])  return GP_DPAD_DOWN;
    if (f.down[GP_DPAD_LEFT])  return GP_DPAD_LEFT;
    if (f.down[GP_DPAD_RIGHT]) return GP_DPAD_RIGHT;
    float ax = f.lx < 0 ? -f.lx : f.lx;
    float ay = f.ly < 0 ? -f.ly : f.ly;
    if (ax < GP_STICK_THRESHOLD && ay < GP_STICK_THRESHOLD) return 0;
    if (ay >= ax) return f.ly < 0 ? GP_DPAD_UP : GP_DPAD_DOWN;
    return f.lx < 0 ? GP_DPAD_LEFT : GP_DPAD_RIGHT;
}

// True when nothing on the pad is active (no button and the stick is centred).
static inline bool GpFrameIdle(const GamepadFrame& f) {
    return !f.AnyDown() && GpFrameDirection(f) == 0;
}

class GamepadEdges {
public:
    void Update(const GamepadFrame& f) {
        prev_ = cur_;
        cur_  = f;
    }
    bool Down(int b) const    { return b >= 0 && b < GP_BUTTON_COUNT && cur_.down[b]; }
    bool Pressed(int b) const { return Down(b) && !prev_.down[b]; }
    const GamepadFrame& Current() const { return cur_; }
    void Reset() { prev_ = GamepadFrame{}; cur_ = GamepadFrame{}; }
    // Treat everything currently held as "already pressed" (no edges until released).
    void Swallow() { prev_ = cur_; }
private:
    GamepadFrame prev_;
    GamepadFrame cur_;
};

// Menu-style auto-repeat for D-pad / stick navigation: fires on the first frame a direction is
// held, then after `initialDelay` frames, then every `interval` frames while still held.
class GamepadNavRepeater {
public:
    GamepadNavRepeater(int initialDelay = 24, int interval = 5)
        : initialDelay_(initialDelay), interval_(interval) {}
    // Returns the direction to act on this frame (GP_DPAD_*), or 0. `isRepeat` reports auto-repeat.
    int Tick(int dir, bool* isRepeat = nullptr) {
        if (isRepeat) *isRepeat = false;
        if (dir == 0) { dir_ = 0; held_ = 0; return 0; }
        if (dir != dir_) { dir_ = dir; held_ = 0; return dir; }
        held_++;
        if (held_ >= initialDelay_ && ((held_ - initialDelay_) % interval_) == 0) {
            if (isRepeat) *isRepeat = true;
            return dir;
        }
        return 0;
    }
    void Reset() { dir_ = 0; held_ = 0; }
    // Ignore a direction that is already held (e.g. right after the menu opens).
    void Latch(int dir) { dir_ = dir; held_ = -1000000; }
private:
    int initialDelay_;
    int interval_;
    int dir_  = 0;
    int held_ = 0;
};

// When the host must make the game ignore the controller ("mod layer"):
//  - while Mod Settings is open (it reads the pad itself),
//  - while the modifier is held (combinations must not leak into the game),
//  - and afterwards until every button is released and the stick is centred, so the release of a
//    combination (e.g. letting go of LT before A) never reaches the game as a fresh press.
static inline bool GpShouldSuppressGame(bool menuOpen, bool modifierHeld, bool wasSuppressing,
                                        const GamepadFrame& f) {
    if (menuOpen || modifierHeld) return true;
    if (wasSuppressing && !GpFrameIdle(f)) return true;
    return false;
}

// The game key a direction maps to (obj_resolution: up W, down S, left A, right D).
static inline int GpDirectionGameKey(int dir) {
    switch (dir) {
        case GP_DPAD_UP:    return 87;
        case GP_DPAD_DOWN:  return 83;
        case GP_DPAD_LEFT:  return 65;
        case GP_DPAD_RIGHT: return 68;
        default:            return 0;
    }
}

// Held-direction control in MENUS. The game's mapper keeps the direction key pressed every frame while
// the D-pad / stick is held, and the game's menus auto-repeat a held key very fast (first repeat after
// ~15 frames, then every ~5 frames). With a screen reader every new item interrupts the previous one, so
// a normal-length controller press races through the menu and almost nothing is heard.
//
// Once a direction has been held for `engageFrames` in a menu context, the host takes that direction
// away from the game (suppress = true) and generates its own calm repeat: one simulated tap of the
// direction key after `initialDelay` frames from the press, then every `interval` frames. A tap is
// pressVk on one frame and releaseVk on the next. Short presses (< engageFrames) are untouched, and
// outside menus (walking) the class never engages.
class GamepadMenuHold {
public:
    struct Out {
        bool suppress  = false;
        int  pressVk   = 0;
        int  releaseVk = 0;
    };
    GamepadMenuHold(int engageFrames = 13, int initialDelay = 40, int interval = 8)
        : engage_(engageFrames), delay_(initialDelay), interval_(interval) {}

    // dir: current direction (GP_DPAD_* or 0). menuContext: a menu/dialog/battle owns the directions
    // and the player is not walking.
    Out Tick(int dir, bool menuContext) {
        Out o;
        if (pendingRelease_) { o.releaseVk = pendingRelease_; pendingRelease_ = 0; }
        if (dir != dir_) {
            bool wasEngaged = engaged_ && dir != 0;
            dir_  = dir;
            held_ = 0;
            engaged_ = wasEngaged;
            if (wasEngaged) {
                // Direction changed without letting go: the game cannot see it (suppressed), so tap now.
                o.suppress = true;
                Tap(o);
                return o;
            }
        } else if (dir != 0) {
            held_++;
        }
        if (dir == 0) { engaged_ = false; return o; }
        if (!engaged_ && menuContext && held_ >= engage_) engaged_ = true;
        if (engaged_) {
            o.suppress = true;
            if (held_ >= delay_ && ((held_ - delay_) % interval_) == 0) Tap(o);
        }
        return o;
    }
    bool Engaged() const { return engaged_; }
    // Key still pressed by a tap that has not been released yet (released when suppression ends).
    int PendingRelease() const { return pendingRelease_; }
    void Reset() { dir_ = 0; held_ = 0; engaged_ = false; pendingRelease_ = 0; }

private:
    void Tap(Out& o) {
        int vk = GpDirectionGameKey(dir_);
        if (!vk) return;
        o.pressVk = vk;   // the host applies releaseVk before pressVk
        pendingRelease_ = vk;
    }
    int  engage_, delay_, interval_;
    int  dir_ = 0;
    int  held_ = 0;
    bool engaged_ = false;
    int  pendingRelease_ = 0;
};

// GameMaker key codes the game's gamepad mapper presses (W A S D E Q F). Released by the host when
// suppression starts so a direction held at that moment does not keep the player walking.
static const int kGpMappedGameKeys[7] = { 87, 65, 83, 68, 69, 81, 70 };
