// Unit tests for Siralim Ultimate accessibility proxy
// Tests pure-logic functions without game runtime dependencies
//
// Build: g++ -o tests.exe tests.cpp -static-libgcc -static-libstdc++
// Run:   ./tests.exe

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <wchar.h>
#include <string>
#include <vector>
#include "pathfinder.h"
#include "tutorial_data.h"
#include "god_data.h"
#include "realm_format.h"
#include "mod_config.h"

namespace realm_obj_test {
enum POICategory { CAT_NPC = 0, CAT_CHEST, CAT_SHRINE, CAT_PORTAL, CAT_BREAKABLE, CAT_OBJECT, CAT_QUEST, CAT_COUNT };
#include "realm_objects.h"
#include "quest_targets.h"
}

// ============================================================
// Test framework (minimal, no dependencies)
// ============================================================

static int g_testsRun = 0;
static int g_testsPassed = 0;
static int g_testsFailed = 0;

#define TEST(name) static void test_##name()
#define RUN_TEST(name) do { \
    g_testsRun++; \
    printf("  %-50s ", #name); \
    test_##name(); \
    printf("PASS\n"); \
    g_testsPassed++; \
} while(0)

// Assert macro that prints failure details and continues
#define ASSERT(cond) do { \
    if (!(cond)) { \
        printf("FAIL\n    Line %d: %s\n", __LINE__, #cond); \
        g_testsFailed++; \
        g_testsPassed--; \
        return; \
    } \
} while(0)

static bool CheckStrEq(const char* a, const char* b, int line) {
    if (a == NULL && b == NULL) return true;
    if (a == NULL || b == NULL || strcmp(a, b) != 0) {
        printf("FAIL\n    Line %d: \"%s\" != \"%s\"\n", line, a ? a : "(null)", b ? b : "(null)");
        return false;
    }
    return true;
}

#define ASSERT_STR_EQ(a, b) do { \
    if (!CheckStrEq((a), (b), __LINE__)) { \
        g_testsFailed++; \
        g_testsPassed--; \
        return; \
    } \
} while(0)

#define ASSERT_INT_EQ(a, b) do { \
    int _a = (a); int _b = (b); \
    if (_a != _b) { \
        printf("FAIL\n    Line %d: %d != %d\n", __LINE__, _a, _b); \
        g_testsFailed++; \
        g_testsPassed--; \
        return; \
    } \
} while(0)

#define ASSERT_DOUBLE_EQ(a, b, eps) do { \
    double _a = (a); double _b = (b); \
    if (fabs(_a - _b) > (eps)) { \
        printf("FAIL\n    Line %d: %.4f != %.4f\n", __LINE__, _a, _b); \
        g_testsFailed++; \
        g_testsPassed--; \
        return; \
    } \
} while(0)

#define ASSERT_NULL(a) do { \
    if ((a) != NULL) { \
        printf("FAIL\n    Line %d: expected NULL\n", __LINE__); \
        g_testsFailed++; \
        g_testsPassed--; \
        return; \
    } \
} while(0)

#define ASSERT_NOT_NULL(a) do { \
    if ((a) == NULL) { \
        printf("FAIL\n    Line %d: unexpected NULL\n", __LINE__); \
        g_testsFailed++; \
        g_testsPassed--; \
        return; \
    } \
} while(0)

// ============================================================
// Stubs for dependencies (so we can include production code)
// ============================================================

// Stub for DebugLog/LogMsg (used by included headers)
static bool g_debugMode = false;
static void LogMsg(const char* fmt, ...) { (void)fmt; }
static void DebugLog(const char* fmt, ...) { (void)fmt; }

// Stub SpeakText (called by UpdateBeacon on arrival)
static char g_lastSpoken[256] = "";
static void SpeakText(const char* text, bool interrupt = true) {
    if (text) strncpy(g_lastSpoken, text, sizeof(g_lastSpoken) - 1);
}

// Stub for IsReadablePtr (always returns true in test context)
static bool IsReadablePtr(void* ptr, size_t size = 8) {
    return ptr != NULL;
}

// ============================================================
// Types from version_proxy.cpp (minimal reproduction)
// ============================================================

#pragma pack(push, 4)
struct RValue {
    union {
        int i32;
        long long i64;
        double val;
        void* ptr;
    };
    unsigned int flags;
    unsigned int kind;
};
#pragma pack(pop)

#define KIND_REAL      0
#define KIND_STRING    1
#define KIND_ARRAY     2
#define KIND_PTR       3
#define KIND_UNDEFINED 5
#define KIND_INT32     7
#define KIND_INT64     10
#define KIND_BOOL      13
#define KIND_REF       15

struct RefString {
    const char* str;
    int refCount;
    int size;
};

struct CInstance;

// Stubs for GM functions (not called in tests)
typedef void (__cdecl *GM_BuiltinFunc)(RValue& result, CInstance* self, CInstance* other, int argc, RValue* args);
static GM_BuiltinFunc g_fn_variable_instance_get = NULL;
static GM_BuiltinFunc g_fn_variable_instance_exists = NULL;
static GM_BuiltinFunc g_fn_instance_find = NULL;
static GM_BuiltinFunc g_fn_instance_number = NULL;
static GM_BuiltinFunc g_fn_instance_exists = NULL;

// ============================================================
// Include spec_data.h (static const data, no dependencies)
// ============================================================

#include "spec_data.h"

// ============================================================
// Functions under test (copied from production, with stubs)
// ============================================================

// --- Class icon helpers (copy of version_proxy.cpp, English fallback in tests) ---
static const int CLASS_COUNT = 5;
static const char* const kClassNamesEn[CLASS_COUNT] = {
    "Chaos", "Death", "Life", "Nature", "Sorcery"
};

static int ClassIndexFromIconId(int iconId) {
    if (iconId >= 1859 && iconId <= 1863) return iconId - 1859;
    return -1;
}

static int ClassIndexFromName(const char* name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < CLASS_COUNT; i++) {
        if (_stricmp(name, kClassNamesEn[i]) == 0) return i;
    }
    return -1;
}

static const char* GetLocalizedClassName(int classIdx) {
    if (classIdx < 0 || classIdx >= CLASS_COUNT) return NULL;
    return kClassNamesEn[classIdx];
}

static int ParseClassIconTag(const char* tagStart, const char* tagEnd) {
    if (!tagStart || !tagEnd || tagEnd - tagStart < 7) return -1;
    if (strncmp(tagStart, "icons,", 6) != 0) return -1;
    const char* p = tagStart + 6;
    int val = 0;
    if (p >= tagEnd) return -1;
    for (; p < tagEnd; ++p) {
        if (*p < '0' || *p > '9') return -1;
        val = val * 10 + (*p - '0');
        if (val > 99999) return -1;
    }
    return ClassIndexFromIconId(val);
}

static bool StartsWithClassWord(const char* text, const char* word) {
    if (!text || !word || !word[0]) return false;
    size_t len = strlen(word);
    if (_strnicmp(text, word, len) != 0) return false;
    unsigned char next = (unsigned char)text[len];
    if (next == '\0') return true;
    if ((next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z') ||
        (next >= '0' && next <= '9') || next == '_')
        return false;
    return true;
}

static const char* ExpandInlineIconTag(const char* tagStart, const char* tagEnd) {
    size_t n = (size_t)(tagEnd - tagStart);
    if (n == 0 || n >= 36) return NULL;
    auto eq = [&](const char* lit) -> bool {
        return strlen(lit) == n && strncmp(tagStart, lit, n) == 0;
    };
    if (eq("stat_hlt"))           return "Health";
    if (eq("stat_atk"))           return "Attack";
    if (eq("stat_int"))           return "Intelligence";
    if (eq("stat_def"))           return "Defense";
    if (eq("stat_spd"))           return "Speed";
    if (eq("arrow_increase"))     return "increased";
    if (eq("arrow_decrease"))     return "decreased";
    if (eq("resource_brimstone")) return "Brimstone";
    if (eq("resource_crystal"))   return "Crystal";
    if (eq("resource_essence"))   return "Essence";
    if (eq("resource_granite"))   return "Granite";
    if (eq("resource_power"))     return "Power";
    if (eq("resource_dust"))      return "Dust";
    if (eq("resource_piety"))     return "Piety";
    if (eq("history_ally"))       return "Ally";
    if (eq("history_enemy"))      return "Enemy";
    return NULL;
}

// --- CleanTextForSpeech ---
static void CleanTextForSpeech(const char* text, char* out, int outSize) {
    if (!text || !text[0]) { out[0] = '\0'; return; }
    const char* src = text;
    char* dst = out;
    char* end = out + outSize - 1;
    while (*src && dst < end) {
        if (*src == '[') {
            const char* close = strchr(src, ']');
            if (close && (close - src) < 40) {
                int clsIdx = ParseClassIconTag(src + 1, close);
                if (clsIdx >= 0) {
                    const char* clsName = GetLocalizedClassName(clsIdx);
                    const char* clsEn   = kClassNamesEn[clsIdx];
                    const char* after   = close + 1;
                    if (*after == ' ') after++;
                    if (clsName && (StartsWithClassWord(after, clsName) || StartsWithClassWord(after, clsEn))) {
                        src = after;
                        continue;
                    }
                    if (clsName && dst == out && *after != '\0' && !(*after >= 'a' && *after <= 'z')) {
                        const char* lineEnd = after;
                        bool hasBadChar = false;
                        while (*lineEnd && *lineEnd != '\n' && *lineEnd != '\r' &&
                               !(*lineEnd == '\\' && *(lineEnd + 1) == 'n')) {
                            if (*lineEnd == '.' || *lineEnd == '!' || *lineEnd == '?' ||
                                *lineEnd == '[' || *lineEnd == '<') {
                                hasBadChar = true;
                                break;
                            }
                            lineEnd++;
                        }
                        const char* trimEnd = lineEnd;
                        while (trimEnd > after && *(trimEnd - 1) == ' ') trimEnd--;
                        size_t titleLen = (size_t)(trimEnd - after);
                        if (!hasBadChar && titleLen >= 1 && titleLen <= 60) {
                            for (const char* p = after; p < trimEnd && dst < end; ++p) *dst++ = *p;
                            if (dst + 2 < end) { *dst++ = ','; *dst++ = ' '; }
                            for (const char* p = clsName; *p && dst < end; ++p) *dst++ = *p;
                            src = lineEnd;
                            continue;
                        }
                    }
                    if (clsName) {
                        for (const char* p = clsName; *p && dst < end; ++p) *dst++ = *p;
                        if (*after && *after != ',' && *after != '.' && *after != '!' &&
                            *after != '?' && *after != ';' && *after != ':' && *after != ')' &&
                            *after != '\n' && *after != '\r' &&
                            !(*after == '\\' && *(after + 1) == 'n')) {
                            if (dst < end) *dst++ = ' ';
                        }
                    }
                    src = after;
                    continue;
                }
                const char* iconWord = ExpandInlineIconTag(src + 1, close);
                if (iconWord) {
                    const char* after = close + 1;
                    if (*after == ' ') after++;
                    if (StartsWithClassWord(after, iconWord)) {
                        src = after;
                        continue;
                    }
                    if (dst > out && *(dst - 1) != ' ' && *(dst - 1) != ',' && *(dst - 1) != '(') {
                        if (dst < end) *dst++ = ' ';
                    }
                    for (const char* p = iconWord; *p && dst < end; ++p) *dst++ = *p;
                    if (*after && *after != ',' && *after != '.' && *after != '!' &&
                        *after != '?' && *after != ';' && *after != ':' && *after != ')' &&
                        *after != '\n' && *after != '\r' &&
                        !(*after == '\\' && *(after + 1) == 'n')) {
                        if (dst < end) *dst++ = ' ';
                    }
                    src = after;
                    continue;
                }
                src = close + 1;
                if (*src == ' ') src++;
                continue;
            }
        }
        if (*src == '<') {
            const char* close = strchr(src, '>');
            if (close && (close - src) < 12) { src = close + 1; continue; }
        }
        if (*src == '\\' && *(src+1) == 'n') {
            src += 2;
            while (*src == '\\' && *(src+1) == 'n') src += 2;
            const char* peek = src;
            while (*peek == '[') { const char* c = strchr(peek, ']'); if (c && (c - peek) < 40) { peek = c + 1; if (*peek == ' ') peek++; } else break; }
            if (dst > out && *(dst-1) != ' ' && *(dst-1) != ',') {
                char prev = *(dst-1);
                bool noComma = (prev == ':' || prev == '.' || prev == '!' || prev == '?' || prev == ';' || *peek == '(');
                if (noComma) {
                    if (dst + 1 < end) *dst++ = ' ';
                } else {
                    if (dst + 2 < end) { *dst++ = ','; *dst++ = ' '; }
                }
            }
        } else if (*src == '\n') {
            src++;
            while (*src == '\n' || *src == '\r') src++;
            const char* peek = src;
            while (*peek == '[') { const char* c = strchr(peek, ']'); if (c && (c - peek) < 40) { peek = c + 1; if (*peek == ' ') peek++; } else break; }
            if (dst > out && *(dst-1) != ' ' && *(dst-1) != ',') {
                char prev = *(dst-1);
                bool noComma = (prev == ':' || prev == '.' || prev == '!' || prev == '?' || prev == ';' || *peek == '(');
                if (noComma) {
                    if (dst + 1 < end) *dst++ = ' ';
                } else {
                    if (dst + 2 < end) { *dst++ = ','; *dst++ = ' '; }
                }
            }
        } else if (*src == '\r') {
            src++;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
    if (out[0] == ':' && (out[1] == ' ' || out[1] == ',')) {
        char* p = out + 1;
        while (*p == ' ' || *p == ',') p++;
        memmove(out, p, strlen(p) + 1);
    }
}

// --- CleanKeyPlaceholders (copy of version_proxy.cpp) ---
static void CleanKeyPlaceholders(const char* in, char* out, int outSize) {
    if (!in) { out[0] = '\0'; return; }
    const char* s = in;
    char* d = out;
    char* end = out + outSize - 1;
    while (*s && d < end) {
        if (*s == '{') {
            const char* close = strchr(s, '}');
            if (close && (close - s) < 48) {
                if (strncmp(s + 1, "KEY", 3) == 0) {
                    for (const char* p = s + 4; p < close && d < end; ++p) *d++ = *p;
                } else {
                    const char* p = nullptr;
                    bool keepLower = false;
                    if (strncmp(s + 1, "CONDNAME_", 9) == 0) {
                        p = s + 1 + 9;
                        if      (strncmp(p, "BUFF_",   5) == 0) p += 5;
                        else if (strncmp(p, "DEBUFF_", 7) == 0) p += 7;
                        else if (strncmp(p, "MINION_", 7) == 0) p += 7;
                    } else if (strncmp(s + 1, "STAT_", 5) == 0) {
                        p = s + 1 + 5;
                    } else if (strncmp(s + 1, "ACTION_", 7) == 0) {
                        p = s + 1 + 7;
                        keepLower = true;
                    } else if (strncmp(s + 1, "CLASS_", 6) == 0) {
                        p = s + 1 + 6;
                    } else if (strncmp(s + 1, "RACE_", 5) == 0) {
                        p = s + 1 + 5;
                    } else if (strncmp(s + 1, "SPELL_", 6) == 0) {
                        p = s + 1 + 6;
                        keepLower = true;
                    } else if (strncmp(s + 1, "GODTI_", 6) == 0) {
                        p = s + 1 + 6;
                    } else if (strncmp(s + 1, "RES_", 4) == 0) {
                        p = s + 1 + 4;
                    } else if (close - (s + 1) == 8 && strncmp(s + 1, "TIMELINE", 8) == 0) {
                        p = s + 1;
                    }
                    if (p) {
                        bool wordStart = true;
                        for (; p < close && d < end; ++p) {
                            char c = *p;
                            if (c == '_') { *d++ = ' '; wordStart = true; }
                            else {
                                if (keepLower) { if (c >= 'A' && c <= 'Z') c += 32; }
                                else if (wordStart) { if (c >= 'a' && c <= 'z') c -= 32; }
                                else                { if (c >= 'A' && c <= 'Z') c += 32; }
                                *d++ = c; wordStart = false;
                            }
                        }
                    }
                }
                s = close + 1;
                continue;
            }
        }
        *d++ = *s++;
    }
    *d = '\0';

    char* r = out; char* w = out;
    while (*r) {
        if (*r == ' ' || *r == '\t') {
            while (r[1] == ' ' || r[1] == '\t') r++;
            char n = r[1];
            if (n == '\0' || n == ',' || n == '.' || n == '!' || n == '?' || n == ';' || n == ':') {
                r++; continue;
            }
            *w++ = ' '; r++;
        } else if (*r == ',') {
            *w++ = ','; r++;
            for (;;) { char* t = r; while (*t == ' ') t++; if (*t == ',') r = t + 1; else break; }
        } else if (*r == '.' && r[1] == '.' && r[2] != '.') {
            *w++ = '.'; r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';

    std::string spaced;
    spaced.reserve(strlen(out) + 8);
    for (const char* p = out; *p; ++p) {
        spaced.push_back(*p);
        if (*p == '.' && p > out && (p[-1] >= 'a' && p[-1] <= 'z') && (p[1] >= 'A' && p[1] <= 'Z')) {
            spaced.push_back(' ');
        }
    }
    strncpy(out, spaced.c_str(), outSize - 1);
    out[outSize - 1] = '\0';
}

// --- MenuIconCandidates (copy of version_proxy.cpp) — settings value global-name derivation ---
static void MenuIconCandidates(const std::string& raw, std::vector<std::string>& out) {
    out.clear();
    if (raw.empty() || raw[0] != '[') return;
    size_t close = raw.find(']');
    if (close == std::string::npos || close > 40) return;
    std::string key = raw.substr(1, close - 1);
    if (!key.empty() && key.back() == 'G') key.pop_back();
    if (key.empty()) return;
    out.push_back(key);
    static const char* kPrefixes[] = { "icon_", "menu_", "ui_", "option_", "opt_text_", "opt_" };
    for (const char* p : kPrefixes) {
        size_t n = strlen(p);
        if (key.size() > n && key.compare(0, n, p) == 0) out.push_back(key.substr(n));
    }
}

// --- StripColorCodes ---
static void StripColorCodes(const char* text, char* out, int outSize) {
    if (!text || !text[0]) { out[0] = '\0'; return; }
    const char* src = text;
    int di = 0;
    while (*src && di < outSize - 1) {
        if (*src == '[') {
            const char* close = strchr(src, ']');
            if (close) { src = close + 1; continue; }
        }
        out[di++] = *src++;
    }
    out[di] = '\0';
    while (di > 0 && out[di-1] == ' ') out[--di] = '\0';
}

// --- SubstitutePlaceholders ---
static char g_playerName[64] = "";
static const char* SubstitutePlaceholders(const char* text) {
    static char buf[1024];
    if (!text) return NULL;
    if (!strstr(text, "{PLAYERNAME}")) return text;
    buf[0] = '\0';
    const char* src = text;
    char* dst = buf;
    char* end = buf + sizeof(buf) - 1;
    while (*src && dst < end) {
        if (strncmp(src, "{PLAYERNAME}", 12) == 0) {
            const char* name = g_playerName[0] ? g_playerName : "Player";
            while (*name && dst < end) *dst++ = *name++;
            src += 12;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
    return buf;
}

// --- stristr ---
static const char* stristr(const char* haystack, const char* needle) {
    if (!haystack || !needle) return NULL;
    size_t nlen = strlen(needle);
    if (nlen == 0) return haystack;
    for (; *haystack; haystack++) {
        if (_strnicmp(haystack, needle, nlen) == 0) return haystack;
    }
    return NULL;
}

// --- Spec lookup functions ---
static const char* LookupSpecStyle(const char* name) {
    if (!name || !name[0]) return NULL;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, name) == 0) return g_specData[i].style;
    }
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (stristr(g_specData[i].style, name)) return g_specData[i].style;
    }
    return NULL;
}

static const char* LookupSpecClassName(const char* name) {
    if (!name || !name[0]) return NULL;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, name) == 0) return g_specData[i].className;
    }
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (stristr(g_specData[i].style, name)) return g_specData[i].className;
    }
    return NULL;
}

static const char* GetSpecStyle(const char* className) {
    if (!className) return NULL;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, className) == 0) return g_specData[i].style;
    }
    return NULL;
}

static const char* GetSpecDesc(const char* className) {
    if (!className) return NULL;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, className) == 0) return g_specData[i].desc;
    }
    return NULL;
}

static const char* LookupSpecByCreatureName(const char* creatureName) {
    if (!creatureName || !creatureName[0]) return NULL;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (stristr(g_specData[i].style, creatureName)) return g_specData[i].className;
    }
    return NULL;
}

// Spec class lookup by gameId — uses g_specData from spec_data.h
// g_specData order matches CSV file order = game internal spec IDs (1-based)
static const char* LookupSpecByGameId(int gameId) {
    if (gameId <= 0 || gameId > SPEC_COUNT) return NULL;
    return g_specData[gameId - 1].className;
}

// Reverse lookup: className -> gameId (1-based), returns 0 if not found
static int LookupGameIdByClassName(const char* className) {
    if (!className) return 0;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, className) == 0) return i + 1;
    }
    return 0;
}

// --- RValue helpers ---
static void MakeStringRValue(RValue* rv, RefString* ref, const char* str) {
    ref->str = str;
    ref->refCount = 1000000;
    ref->size = (int)strlen(str);
    rv->ptr = (void*)ref;
    rv->flags = 0;
    rv->kind = KIND_STRING;
}

static void MakeRealRValue(RValue* rv, double val) {
    rv->val = val;
    rv->flags = 0;
    rv->kind = KIND_REAL;
}

static double RValueToDouble(const RValue& rv) {
    switch (rv.kind) {
        case KIND_REAL: return rv.val;
        case KIND_INT32: return (double)rv.i32;
        case KIND_INT64: return (double)rv.i64;
        case KIND_BOOL: return (rv.val != 0.0 || rv.i32 != 0) ? 1.0 : 0.0;
        case KIND_REF: return (double)rv.i32;
        default: return rv.val;
    }
}

static const char* RValueToString(const RValue& rv) {
    if (rv.kind != KIND_STRING || !rv.ptr) return NULL;
    RefString* rs = (RefString*)rv.ptr;
    if (!IsReadablePtr(rs) || !IsReadablePtr((void*)rs->str, 1)) return NULL;
    return rs->str;
}

// --- WideStrEqualNoCase ---
static bool WideStrEqualNoCase(const wchar_t* a, const wchar_t* b) {
    while (*a && *b) {
        wchar_t ca = *a, cb = *b;
        if (ca >= L'A' && ca <= L'Z') ca += 32;
        if (cb >= L'A' && cb <= L'Z') cb += 32;
        if (ca != cb) return false;
        a++; b++;
    }
    return *a == *b;
}

// --- SwapTextBuffers ---
#define TEXT_BUF_SIZE 8192
static char g_textBufA[TEXT_BUF_SIZE];
static char g_textBufB[TEXT_BUF_SIZE];
static char* g_textWrite = g_textBufA;
static char* g_textRead  = g_textBufB;
static volatile bool g_textSwap = false;
static void SwapTextBuffers() {
    char* tmp = g_textWrite;
    g_textWrite = g_textRead;
    g_textRead = tmp;
    g_textSwap = true;
}

// ============================================================
// POI system functions (from poi_system.h)
// ============================================================

static int g_cellSize = 32;

static const char* MapSpeakerToNPC(const char* speaker) {
    if (!speaker) return NULL;
    if (_stricmp(speaker, "Sabon") == 0) return "Blacksmith";
    if (_stricmp(speaker, "Nortah") == 0) return "Menagerie";
    if (_stricmp(speaker, "Rhea") == 0) return "Enchanter";
    if (_stricmp(speaker, "Everett") == 0) return "Everett";
    if (_stricmp(speaker, "Caliban") == 0) return "Caliban";
    if (_stricmp(speaker, "Hebron") == 0) return "Hebron";
    if (_stricmp(speaker, "Damaos") == 0) return "Damaos";
    return speaker;
}

static const char* MapDecorationToNPCName(const char* decName) {
    if (!decName) return NULL;
    struct { const char* decoration; const char* npcName; } mappings[] = {
        { "Player Spawn Location",          "Everett" },
        { "Blacksmith",                     "Sabon, Blacksmith" },
        { "Enchanter",                      "Rhea, Enchanter" },
        { "Menagerie",                      "Nortah, Menagerie" },
        { "Fusion Lab",                     "Castor, Fusion Lab" },
        { "Summoning Brazier",              "Castor, Summoning Brazier" },
        { "Nether Shop",                    "Ned, Nether Shop" },
        { "Reliquary",                      "Elize, Reliquary" },
        { "Arena",                          "Reid, Arena" },
        { "Chaos Guild",                    "Riddle, Chaos Guild" },
        { "Death Guild",                    "Jahithber, Death Guild" },
        { "Life Guild",                     "Jerd, Life Guild" },
        { "Nature Guild",                   "Nettle, Nature Guild" },
        { "Sorcery Guild",                  "Brevik, Sorcery Guild" },
        { "Gambling Dwarf (Slot Machine)",  "Stinky, Slot Machine" },
        { "Gambling Dwarf (Scratch Card)",  "Frisky, Scratch Card" },
        { "Gambling Dwarf (Keno)",          "Sleezy, Keno" },
        { "Gambling Dwarf (Board Game)",    "Spicy, Board Game" },
    };
    for (int i = 0; i < (int)(sizeof(mappings) / sizeof(mappings[0])); i++) {
        if (_stricmp(decName, mappings[i].decoration) == 0) return mappings[i].npcName;
    }
    return NULL;
}

static void CleanObjName(const char* src, char* dst, int dstSize) {
    if (strncmp(src, "obj_", 4) == 0) src += 4;
    if (strncmp(src, "npc_", 4) == 0) src += 4;
    int j = 0;
    bool capNext = true;
    for (int k = 0; src[k] && j < dstSize - 1; k++) {
        if (src[k] == '_') {
            dst[j++] = ' ';
            capNext = true;
        } else if (capNext) {
            dst[j++] = (src[k] >= 'a' && src[k] <= 'z') ? src[k] - 32 : src[k];
            capNext = false;
        } else {
            dst[j++] = src[k];
        }
    }
    dst[j] = '\0';
}

static const char* ComputeDirection(double fromX, double fromY, double toX, double toY) {
    return ComputeCardinalDirection(fromX, fromY, toX, toY);
}

static int ComputeDistanceTiles(double fromX, double fromY, double toX, double toY) {
    double dx = toX - fromX;
    double dy = toY - fromY;
    double dist = sqrt(dx * dx + dy * dy);
    return (int)(dist / g_cellSize + 0.5);
}

// ============================================================
// 2D audio beacon mapping (copy of audio_beacon.h ComputeBeaconParams)
// ============================================================

#define BEACON_CENTER_FREQ 500.0
#define BEACON_NS_OCTAVES  1.0

static void ComputeBeaconParams(double dx, double dy, double distTiles,
                                double* outFreq, double* outPanL, double* outPanR,
                                int* outIntervalMs) {
    double dist = sqrt(dx * dx + dy * dy);
    double dirX = (dist > 1.0) ? (dx / dist) : 0.0;
    double nsNorm = (dist > 1.0) ? (-dy / dist) : 0.0;
    *outFreq = BEACON_CENTER_FREQ * pow(2.0, nsNorm * BEACON_NS_OCTAVES);
    double panL = 0.7 - dirX * 0.5;
    double panR = 0.7 + dirX * 0.5;
    if (panL < 0.1) panL = 0.1;
    if (panR < 0.1) panR = 0.1;
    if (panL > 1.0) panL = 1.0;
    if (panR > 1.0) panR = 1.0;
    *outPanL = panL;
    *outPanR = panR;
    double maxDist = 20.0;
    double t = (distTiles > maxDist) ? 1.0 : distTiles / maxDist;
    *outIntervalMs = (int)(150 + t * 450);
}

// Insertion sort by distance (mirrors BuildNavList's sort in poi_system.h)
static void SortByDistSq(double* dsq, int* idx, int n) {
    for (int a = 1; a < n; a++) {
        int key = idx[a];
        double kd = dsq[key];
        int b = a - 1;
        while (b >= 0 && dsq[idx[b]] > kd) { idx[b + 1] = idx[b]; b--; }
        idx[b + 1] = key;
    }
}

// ============================================================
// Navigation grid functions (from navigation_grid.h)
// ============================================================

#define MAX_GRID_DIM 256
#define GRID_UNKNOWN  0
#define GRID_WALL     1
#define GRID_WALKABLE 2

static int g_gridOriginX = 0, g_gridOriginY = 0;
static int g_gridWidth = 0, g_gridHeight = 0;
static bool g_gridBuilt = false;
static unsigned char g_gridWalkable[MAX_GRID_DIM * MAX_GRID_DIM];
static unsigned char g_gridVisited[MAX_GRID_DIM * MAX_GRID_DIM];

static inline int PixelToCellX(double px) { return (int)((px - g_gridOriginX) / g_cellSize); }
static inline int PixelToCellY(double py) { return (int)((py - g_gridOriginY) / g_cellSize); }
static inline double CellToPixelX(int cx) { return g_gridOriginX + cx * g_cellSize + g_cellSize * 0.5; }
static inline double CellToPixelY(int cy) { return g_gridOriginY + cy * g_cellSize + g_cellSize * 0.5; }
static inline bool CellInBounds(int cx, int cy) { return cx >= 0 && cx < g_gridWidth && cy >= 0 && cy < g_gridHeight; }
static inline int CellIdx(int cx, int cy) { return cy * g_gridWidth + cx; }

struct GridCell { int x, y; };
static GridCell g_bfsQueue[MAX_GRID_DIM * MAX_GRID_DIM];
static GridCell g_bfsParent[MAX_GRID_DIM * MAX_GRID_DIM];
static bool g_bfsVisited[MAX_GRID_DIM * MAX_GRID_DIM];

static bool FindNearestUnexplored(int startCX, int startCY, int* outCX, int* outCY) {
    if (!g_gridBuilt) return false;
    int totalCells = g_gridWidth * g_gridHeight;
    memset(g_bfsVisited, 0, totalCells * sizeof(bool));
    int head = 0, tail = 0;
    g_bfsQueue[tail++] = { startCX, startCY };
    g_bfsVisited[CellIdx(startCX, startCY)] = true;
    g_bfsParent[CellIdx(startCX, startCY)] = { -1, -1 };
    int dx[] = { 0, 0, -1, 1 };
    int dy[] = { -1, 1, 0, 0 };
    while (head < tail) {
        GridCell c = g_bfsQueue[head++];
        int idx = CellIdx(c.x, c.y);
        if (g_gridWalkable[idx] == GRID_WALKABLE && g_gridVisited[idx] == 0 &&
            !(c.x == startCX && c.y == startCY)) {
            *outCX = c.x;
            *outCY = c.y;
            return true;
        }
        for (int d = 0; d < 4; d++) {
            int nx = c.x + dx[d];
            int ny = c.y + dy[d];
            if (!CellInBounds(nx, ny)) continue;
            int nidx = CellIdx(nx, ny);
            if (g_bfsVisited[nidx]) continue;
            if (g_gridWalkable[nidx] != GRID_WALKABLE) continue;
            g_bfsVisited[nidx] = true;
            g_bfsParent[nidx] = c;
            g_bfsQueue[tail++] = { nx, ny };
        }
    }
    return false;
}

static const char* GetFirstStepDirection(int startCX, int startCY, int targetCX, int targetCY) {
    int cx = targetCX, cy = targetCY;
    for (int safety = 0; safety < MAX_GRID_DIM * MAX_GRID_DIM; safety++) {
        GridCell parent = g_bfsParent[CellIdx(cx, cy)];
        if (parent.x == -1 && parent.y == -1) break;
        if (parent.x == startCX && parent.y == startCY) break;
        cx = parent.x;
        cy = parent.y;
    }
    int ddx = cx - startCX;
    int ddy = cy - startCY;
    if (ddy < 0) return "north";
    if (ddy > 0) return "south";
    if (ddx < 0) return "west";
    if (ddx > 0) return "east";
    return "here";
}

// Wall distance / proximity (from navigation_grid.h)
static int WallDistanceInDir(int cx, int cy, int ddx, int ddy, int maxDist = 20) {
    if (!g_gridBuilt) return -1;
    for (int i = 1; i <= maxDist; i++) {
        int nx = cx + ddx * i;
        int ny = cy + ddy * i;
        if (!CellInBounds(nx, ny)) return i;
        if (g_gridWalkable[CellIdx(nx, ny)] != GRID_WALKABLE) return i;
    }
    return -1;
}

static unsigned char GetAdjacentWalkableMask(int cx, int cy) {
    unsigned char mask = 0;
    if (CellInBounds(cx, cy - 1) && g_gridWalkable[CellIdx(cx, cy - 1)] == GRID_WALKABLE) mask |= 1;
    if (CellInBounds(cx + 1, cy) && g_gridWalkable[CellIdx(cx + 1, cy)] == GRID_WALKABLE) mask |= 2;
    if (CellInBounds(cx, cy + 1) && g_gridWalkable[CellIdx(cx, cy + 1)] == GRID_WALKABLE) mask |= 4;
    if (CellInBounds(cx - 1, cy) && g_gridWalkable[CellIdx(cx - 1, cy)] == GRID_WALKABLE) mask |= 8;
    return mask;
}

// Audio beacon math (from audio_beacon.h)
#define BEACON_SAMPLE_RATE 44100
#define BEACON_BUF_SAMPLES 4410
static short g_beaconBuf[BEACON_BUF_SAMPLES * 2]; // stereo

static void GenerateBeepBuffer(double freq, double panLeft, double panRight) {
    double fadeLen = BEACON_BUF_SAMPLES * 0.05;
    for (int i = 0; i < BEACON_BUF_SAMPLES; i++) {
        double t = (double)i / BEACON_SAMPLE_RATE;
        double sample = sin(2.0 * 3.14159265358979 * freq * t);
        // Fade envelope
        double env = 1.0;
        if (i < (int)fadeLen) env = (double)i / fadeLen;
        if (i > BEACON_BUF_SAMPLES - (int)fadeLen) env = (double)(BEACON_BUF_SAMPLES - i) / fadeLen;
        sample *= env * 0.3; // volume
        g_beaconBuf[i * 2]     = (short)(sample * 32767.0 * panLeft);
        g_beaconBuf[i * 2 + 1] = (short)(sample * 32767.0 * panRight);
    }
}

// ============================================================
// Creature name lookup (test with pre-populated data)
// ============================================================

#define MAX_CREATURE_NAMES 1500
#define MAX_CREATURE_NAME_LEN 64
static char g_creatureNames[MAX_CREATURE_NAMES][MAX_CREATURE_NAME_LEN];
static int g_creatureNameCount = 0;
static bool g_creatureNamesLoaded = false;

static const char* GetCreatureName(int creatureId) {
    if (creatureId >= 0 && creatureId < g_creatureNameCount && g_creatureNames[creatureId][0]) {
        return g_creatureNames[creatureId];
    }
    return NULL;
}

// ============================================================
// TESTS
// ============================================================

// --- CleanTextForSpeech tests ---

TEST(clean_text_plain) {
    char buf[256];
    CleanTextForSpeech("Hello World", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Hello World");
}

TEST(clean_text_icon_tag) {
    char buf[256];
    CleanTextForSpeech("[menu_character] Character", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Character");
}

// --- CleanKeyPlaceholders tests ---

TEST(clean_key_single) {
    char buf[256];
    CleanKeyPlaceholders("Press {KEYE} to write.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Press E to write.");
}

TEST(clean_key_notebook_hint) {
    char buf[256];
    CleanKeyPlaceholders("This notebook page is blank. You can write something by pressing {KEYE}.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "This notebook page is blank. You can write something by pressing E.");
}

TEST(clean_key_no_placeholder) {
    char buf[256];
    CleanKeyPlaceholders("Plain text, no braces", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Plain text, no braces");
}

TEST(clean_key_drops_unknown_brace) {
    char buf[256];
    CleanKeyPlaceholders("Value {foo} here", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Value here");   // dropped token's double space is normalized away
}

TEST(clean_key_condname_buff) {
    char buf[256];
    CleanKeyPlaceholders("Target gains {CONDNAME_BUFF_ARCANE}.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Target gains Arcane.");
}

TEST(clean_key_condname_multiword) {
    char buf[256];
    CleanKeyPlaceholders("It has {CONDNAME_DEBUFF_MANA_DRAIN} now", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "It has Mana Drain now");
}

TEST(clean_key_condname_gap_fix) {
    // The exact Insight-spell garble: dropped tokens left "gains . If it already has ,".
    // Humanizing the CONDNAME tokens restores the words and tidies the punctuation.
    char buf[256];
    CleanKeyPlaceholders("gains {CONDNAME_BUFF_ARCANE}. If it already has {CONDNAME_BUFF_ARCANE}, it a permanent Spell Gem.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "gains Arcane. If it already has Arcane, it a permanent Spell Gem.");
}

TEST(clean_key_stat_token) {
    char buf[256];
    CleanKeyPlaceholders("Helmets increase a creature's {STAT_health}.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Helmets increase a creature's Health.");
}

TEST(clean_text_angle_token) {
    char buf[256];
    CleanTextForSpeech("gain <1> Ethereal Spell Gem(s)", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "gain  Ethereal Spell Gem(s)");   // <1> removed (double space normalized later in SpeakText)
}

// --- MenuIconCandidates tests (settings value global-name derivation) ---

TEST(icon_cand_simple) {
    std::vector<std::string> c;
    MenuIconCandidates("[musicvolG] Music Volume", c);
    ASSERT(c.size() == 1);
    ASSERT_STR_EQ(c[0].c_str(), "musicvol");
}

TEST(icon_cand_prefix_variant) {
    // "icon_chipmusicG" -> primary "icon_chipmusic" + prefix-stripped "chipmusic"
    std::vector<std::string> c;
    MenuIconCandidates("[icon_chipmusicG] Chiptune Music", c);
    ASSERT(c.size() == 2);
    ASSERT_STR_EQ(c[0].c_str(), "icon_chipmusic");
    ASSERT_STR_EQ(c[1].c_str(), "chipmusic");
}

TEST(icon_cand_menu_prefix) {
    std::vector<std::string> c;
    MenuIconCandidates("[menu_zoomG] Zoom", c);
    ASSERT(c.size() == 2);
    ASSERT_STR_EQ(c[0].c_str(), "menu_zoom");
    ASSERT_STR_EQ(c[1].c_str(), "zoom");
}

TEST(icon_cand_no_tag) {
    std::vector<std::string> c;
    MenuIconCandidates("Plain Item", c);
    ASSERT(c.empty());
}

TEST(icon_cand_gameplay_key) {
    std::vector<std::string> c;
    MenuIconCandidates("[godfavorG] God Favor HUD", c);
    ASSERT(c.size() == 1);
    ASSERT_STR_EQ(c[0].c_str(), "godfavor");
}

TEST(clean_text_multiple_tags) {
    char buf[256];
    CleanTextForSpeech("[icon1] Attack [icon2] Defense", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Attack Defense");
}

TEST(clean_text_literal_newline) {
    char buf[256];
    CleanTextForSpeech("Line one\\nLine two", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Line one, Line two");
}

TEST(clean_text_consecutive_literal_newlines) {
    char buf[256];
    CleanTextForSpeech("First\\n\\n\\nSecond", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "First, Second");
}

TEST(clean_text_real_newline) {
    char buf[256];
    CleanTextForSpeech("Line one\nLine two", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Line one, Line two");
}

TEST(clean_text_carriage_return) {
    char buf[256];
    CleanTextForSpeech("Hello\r\nWorld", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Hello, World");
}

TEST(clean_text_empty) {
    char buf[256];
    CleanTextForSpeech("", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "");
}

TEST(clean_text_null) {
    char buf[256];
    buf[0] = 'X';
    CleanTextForSpeech(NULL, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "");
}

TEST(clean_text_tag_and_newline) {
    char buf[256];
    CleanTextForSpeech("[battle_attack] Attack\\nDeals damage", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Attack, Deals damage");
}

TEST(clean_text_long_tag_not_stripped) {
    // Tags longer than 40 chars should NOT be stripped
    char buf[256];
    CleanTextForSpeech("[this_is_a_very_long_tag_name_that_exceeds_forty_characters] Text", buf, sizeof(buf));
    ASSERT(strstr(buf, "[this_is_a_very_long_tag_name_that_exceeds_forty_characters]") != NULL);
}

TEST(clean_text_spell_gem_class_all_five) {
    char buf[256];
    CleanTextForSpeech("[icons,1859] Fireball\n[stat_mna] Charges: 5 / 5", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Fireball, Chaos, Charges: 5 / 5");
    CleanTextForSpeech("[icons,1860] Corpse Explosion\n[stat_mna] Charges: 7 / 7", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Corpse Explosion, Death, Charges: 7 / 7");
    CleanTextForSpeech("[icons,1861] Breath of Life\n[stat_mna] Charges: 8 / 8", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Breath of Life, Life, Charges: 8 / 8");
    CleanTextForSpeech("[icons,1862] Acid Rain\n[stat_mna] Charges: 10 / 10", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Acid Rain, Nature, Charges: 10 / 10");
    CleanTextForSpeech("[icons,1863] Insight\n[stat_mna] Charges: 10 / 10\n\nTarget gains Arcane.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Insight, Sorcery, Charges: 10 / 10, Target gains Arcane.");
}

TEST(clean_text_spell_gem_class_leading_color_tag) {
    char buf[256];
    CleanTextForSpeech("[c_yellow][icons,1859] Aftermath\n[stat_mna] Charges: 5 / 5", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Aftermath, Chaos, Charges: 5 / 5");
}

TEST(clean_text_spell_gem_class_single_line_title) {
    char buf[128];
    CleanTextForSpeech("[icons,1862] Acid Rain", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Acid Rain, Nature");
}

TEST(clean_text_class_icon_no_duplicate) {
    char buf[128];
    CleanTextForSpeech("[icons,1861] Life", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Life");
    CleanTextForSpeech("[icons,1861] Life Cards", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Life Cards");
    CleanTextForSpeech("[icons,1863] Sorcery", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Sorcery");
}

TEST(clean_text_class_icon_inline_and_standalone) {
    char buf[256];
    CleanTextForSpeech("[icons,1860]", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Death");
    CleanTextForSpeech("Deals bonus damage to [icons,1863] creatures.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Deals bonus damage to Sorcery creatures.");
    CleanTextForSpeech("[icons,1863] creatures take more damage.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Sorcery creatures take more damage.");
}

TEST(clean_text_non_class_icons_still_stripped) {
    char buf[128];
    CleanTextForSpeech("[icons,1858] Foo", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Foo");
    CleanTextForSpeech("[icons,1864] Bar", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Bar");
}

TEST(class_index_helpers) {
    ASSERT_INT_EQ(ClassIndexFromIconId(1859), 0);
    ASSERT_INT_EQ(ClassIndexFromIconId(1863), 4);
    ASSERT_INT_EQ(ClassIndexFromIconId(1858), -1);
    ASSERT_INT_EQ(ClassIndexFromIconId(1864), -1);
    ASSERT_INT_EQ(ClassIndexFromName("chaos"), 0);
    ASSERT_INT_EQ(ClassIndexFromName("Sorcery"), 4);
    ASSERT_INT_EQ(ClassIndexFromName("Unknown"), -1);
}

// --- StripColorCodes tests ---

TEST(strip_color_simple) {
    char buf[64];
    StripColorCodes("[#00CB00]42", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "42");
}

TEST(strip_color_multiple) {
    char buf[64];
    StripColorCodes("[#FF0000]Red[#00FF00]Green", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "RedGreen");
}

TEST(strip_color_trailing_spaces) {
    char buf[64];
    StripColorCodes("[#AABB00]Value   ", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Value");
}

TEST(strip_color_empty) {
    char buf[64];
    StripColorCodes("", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "");
}

TEST(strip_color_null) {
    char buf[64];
    buf[0] = 'X';
    StripColorCodes(NULL, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "");
}

TEST(strip_color_no_codes) {
    char buf[64];
    StripColorCodes("Just plain text", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Just plain text");
}

// --- Bestiary Knowledge Formatting tests ---
static std::string FormatKnowledgeRank(const char* rankword) {
    if (!rankword || !rankword[0]) return std::string();
    const char* p = strstr(rankword, "knowledge_");
    if (!p) return std::string();
    char c = p[10];
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') return std::string(1, c);
    return std::string();
}

static std::string FormatKnowledgeText(const char* raw) {
    if (!raw || !raw[0]) return std::string();
    std::string expanded;
    const char* p = raw;
    while (*p) {
        if (strncmp(p, "[knowledge_", 11) == 0 && p[11] && p[12] == ']') {
            char c = p[11];
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            expanded += "Rank ";
            expanded += c;
            expanded += ":";
            p += 13;
        } else {
            expanded += *p++;
        }
    }
    char cleaned[1024];
    CleanTextForSpeech(expanded.c_str(), cleaned, sizeof(cleaned));
    std::string out(cleaned);
    const char* kp = "Knowledge Progress:, ";
    if (out.rfind(kp, 0) == 0) out.erase(0, strlen(kp));
    const char* kp2 = "Knowledge Progress:";
    if (out.rfind(kp2, 0) == 0) {
        out.erase(0, strlen(kp2));
        while (!out.empty() && (out[0] == ' ' || out[0] == ',')) out.erase(0, 1);
    }
    return out;
}

TEST(knowledge_rank_f) {
    std::string r = FormatKnowledgeRank("[knowledge_f]");
    ASSERT_STR_EQ(r.c_str(), "F");
}

TEST(knowledge_rank_s) {
    std::string r = FormatKnowledgeRank("[knowledge_s]");
    ASSERT_STR_EQ(r.c_str(), "S");
}

TEST(knowledge_rank_invalid) {
    std::string r1 = FormatKnowledgeRank("");
    std::string r2 = FormatKnowledgeRank("other");
    ASSERT_STR_EQ(r1.c_str(), "");
    ASSERT_STR_EQ(r2.c_str(), "");
}

TEST(knowledge_text_humanizes_tags) {
    std::string s = FormatKnowledgeText("Knowledge Progress:\n\n\n\nCurrent Bonuses:\n[knowledge_f] View creature's lore.");
    ASSERT_STR_EQ(s.c_str(), "Current Bonuses: Rank F: View creature's lore.");
}

TEST(clean_key_action_token) {
    char buf[256];
    CleanKeyPlaceholders("After this creature {ACTION_attacks}, it deals {STAT_attack} damage.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "After this creature attacks, it deals Attack damage.");
}

TEST(clean_key_race_class_token) {
    char buf[256];
    CleanKeyPlaceholders("Your {RACE_Djinn}s of {CLASS_Sorcery} class.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Your Djinns of Sorcery class.");
}

TEST(clean_key_timeline_res_token) {
    char buf[256];
    CleanKeyPlaceholders("Moves to top of {TIMELINE} for 100 {RES_ESSENCE}.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Moves to top of Timeline for 100 Essence.");
}

// --- SubstitutePlaceholders tests ---

TEST(substitute_no_placeholder) {
    g_playerName[0] = '\0';
    const char* result = SubstitutePlaceholders("Hello world");
    ASSERT_STR_EQ(result, "Hello world");
}

TEST(substitute_with_name) {
    strcpy(g_playerName, "Niki");
    const char* result = SubstitutePlaceholders("Welcome, {PLAYERNAME}!");
    ASSERT_STR_EQ(result, "Welcome, Niki!");
}

TEST(substitute_default_name) {
    g_playerName[0] = '\0';
    const char* result = SubstitutePlaceholders("Hello {PLAYERNAME}");
    ASSERT_STR_EQ(result, "Hello Player");
}

TEST(substitute_multiple) {
    strcpy(g_playerName, "Bob");
    const char* result = SubstitutePlaceholders("{PLAYERNAME} and {PLAYERNAME}");
    ASSERT_STR_EQ(result, "Bob and Bob");
}

TEST(substitute_null) {
    ASSERT_NULL(SubstitutePlaceholders(NULL));
}

// --- stristr tests ---

TEST(stristr_found) {
    const char* result = stristr("Hello World", "world");
    ASSERT_NOT_NULL(result);
    ASSERT_STR_EQ(result, "World");
}

TEST(stristr_not_found) {
    ASSERT_NULL(stristr("Hello", "xyz"));
}

TEST(stristr_empty_needle) {
    ASSERT_STR_EQ(stristr("Hello", ""), "Hello");
}

TEST(stristr_null) {
    ASSERT_NULL(stristr(NULL, "test"));
    ASSERT_NULL(stristr("test", NULL));
}

TEST(stristr_case_insensitive) {
    ASSERT_NOT_NULL(stristr("ANIMATUS", "animatus"));
    ASSERT_NOT_NULL(stristr("animatus", "ANIMATUS"));
}

// --- LookupSpecByGameId tests ---

TEST(spec_by_gameid_monk) {
    // ID 1 = Monk (CSV order, 1-based)
    ASSERT_STR_EQ(LookupSpecByGameId(1), "Monk");
}

TEST(spec_by_gameid_animator) {
    // ID 2 = Animator
    ASSERT_STR_EQ(LookupSpecByGameId(2), "Animator");
}

TEST(spec_by_gameid_windrunner) {
    // ID 29 = Windrunner
    ASSERT_STR_EQ(LookupSpecByGameId(29), "Windrunner");
}

TEST(spec_by_gameid_invalid) {
    ASSERT_NULL(LookupSpecByGameId(0));
    ASSERT_NULL(LookupSpecByGameId(-1));
    ASSERT_NULL(LookupSpecByGameId(999));
}

TEST(spec_by_gameid_all_43) {
    // Verify all 43 spec IDs resolve (CSV has 43 entries)
    for (int i = 1; i <= SPEC_COUNT; i++) {
        ASSERT_NOT_NULL(LookupSpecByGameId(i));
    }
}

// --- LookupSpecStyle / LookupSpecClassName tests ---

TEST(spec_style_by_classname) {
    const char* style = LookupSpecStyle("Monk");
    ASSERT_NOT_NULL(style);
    ASSERT(strstr(style, "Dodge") != NULL);
}

TEST(spec_style_case_insensitive) {
    ASSERT_NOT_NULL(LookupSpecStyle("monk"));
    ASSERT_NOT_NULL(LookupSpecStyle("MONK"));
}

TEST(spec_style_not_found) {
    ASSERT_NULL(LookupSpecStyle("NonexistentClass"));
}

TEST(spec_classname_exact) {
    ASSERT_STR_EQ(LookupSpecClassName("Cleric"), "Cleric");
}

TEST(spec_classname_by_creature) {
    // "Animatus" appears in Animator's style description
    const char* className = LookupSpecClassName("Animatus");
    ASSERT_STR_EQ(className, "Animator");
}

TEST(spec_classname_null) {
    ASSERT_NULL(LookupSpecClassName(NULL));
    ASSERT_NULL(LookupSpecClassName(""));
}

TEST(spec_style_null) {
    ASSERT_NULL(GetSpecStyle(NULL));
    ASSERT_NULL(GetSpecStyle("FakeClass"));
}

TEST(spec_by_creature_name) {
    // "Herbling" appears in Grovetender's style
    const char* cls = LookupSpecByCreatureName("Herbling");
    ASSERT_STR_EQ(cls, "Grovetender");
}

// --- RValue helper tests ---

TEST(rvalue_make_real) {
    RValue rv;
    MakeRealRValue(&rv, 42.5);
    ASSERT_INT_EQ(rv.kind, KIND_REAL);
    ASSERT_DOUBLE_EQ(rv.val, 42.5, 0.001);
}

TEST(rvalue_make_string) {
    RValue rv;
    RefString ref;
    MakeStringRValue(&rv, &ref, "Hello");
    ASSERT_INT_EQ(rv.kind, KIND_STRING);
    const char* str = RValueToString(rv);
    ASSERT_STR_EQ(str, "Hello");
}

TEST(rvalue_to_double_real) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_REAL;
    rv.val = 3.14;
    ASSERT_DOUBLE_EQ(RValueToDouble(rv), 3.14, 0.001);
}

TEST(rvalue_to_double_int32) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_INT32;
    rv.i32 = 99;
    ASSERT_DOUBLE_EQ(RValueToDouble(rv), 99.0, 0.001);
}

TEST(rvalue_to_double_int64) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_INT64;
    rv.i64 = 123456789LL;
    ASSERT_DOUBLE_EQ(RValueToDouble(rv), 123456789.0, 1.0);
}

TEST(rvalue_to_double_bool_true) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_BOOL;
    rv.i32 = 1;
    ASSERT_DOUBLE_EQ(RValueToDouble(rv), 1.0, 0.001);
}

TEST(rvalue_to_double_bool_false) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_BOOL;
    rv.val = 0.0;
    rv.i32 = 0;
    ASSERT_DOUBLE_EQ(RValueToDouble(rv), 0.0, 0.001);
}

TEST(rvalue_to_double_ref) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_REF;
    rv.i32 = 42;
    ASSERT_DOUBLE_EQ(RValueToDouble(rv), 42.0, 0.001);
}

TEST(rvalue_to_string_null) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_REAL;
    ASSERT_NULL(RValueToString(rv));
}

TEST(rvalue_to_string_null_ptr) {
    RValue rv;
    memset(&rv, 0, sizeof(rv));
    rv.kind = KIND_STRING;
    rv.ptr = NULL;
    ASSERT_NULL(RValueToString(rv));
}

// --- WideStrEqualNoCase tests ---

TEST(wide_eq_same) {
    ASSERT(WideStrEqualNoCase(L"Hello", L"Hello"));
}

TEST(wide_eq_case) {
    ASSERT(WideStrEqualNoCase(L"Hello", L"hello"));
    ASSERT(WideStrEqualNoCase(L"HELLO", L"hello"));
}

TEST(wide_eq_different) {
    ASSERT(!WideStrEqualNoCase(L"Hello", L"World"));
}

TEST(wide_eq_different_len) {
    ASSERT(!WideStrEqualNoCase(L"Hello", L"Hell"));
    ASSERT(!WideStrEqualNoCase(L"He", L"Hello"));
}

// --- SwapTextBuffers tests ---

TEST(swap_buffers) {
    g_textWrite = g_textBufA;
    g_textRead = g_textBufB;
    g_textSwap = false;
    SwapTextBuffers();
    ASSERT(g_textWrite == g_textBufB);
    ASSERT(g_textRead == g_textBufA);
    ASSERT(g_textSwap == true);
}

TEST(swap_buffers_double) {
    g_textWrite = g_textBufA;
    g_textRead = g_textBufB;
    SwapTextBuffers();
    SwapTextBuffers();
    ASSERT(g_textWrite == g_textBufA);
    ASSERT(g_textRead == g_textBufB);
}

// --- MapSpeakerToNPC tests ---

TEST(speaker_known) {
    ASSERT_STR_EQ(MapSpeakerToNPC("Sabon"), "Blacksmith");
    ASSERT_STR_EQ(MapSpeakerToNPC("Nortah"), "Menagerie");
    ASSERT_STR_EQ(MapSpeakerToNPC("Rhea"), "Enchanter");
}

TEST(speaker_story_npcs) {
    ASSERT_STR_EQ(MapSpeakerToNPC("Everett"), "Everett");
    ASSERT_STR_EQ(MapSpeakerToNPC("Caliban"), "Caliban");
    ASSERT_STR_EQ(MapSpeakerToNPC("Hebron"), "Hebron");
    ASSERT_STR_EQ(MapSpeakerToNPC("Damaos"), "Damaos");
}

TEST(speaker_unknown) {
    ASSERT_STR_EQ(MapSpeakerToNPC("UnknownNPC"), "UnknownNPC");
}

TEST(speaker_null) {
    ASSERT_NULL(MapSpeakerToNPC(NULL));
}

TEST(speaker_case_insensitive) {
    ASSERT_STR_EQ(MapSpeakerToNPC("sabon"), "Blacksmith");
    ASSERT_STR_EQ(MapSpeakerToNPC("SABON"), "Blacksmith");
}

// --- MapDecorationToNPCName tests ---

TEST(decoration_blacksmith) {
    ASSERT_STR_EQ(MapDecorationToNPCName("Blacksmith"), "Sabon, Blacksmith");
}

TEST(decoration_enchanter) {
    ASSERT_STR_EQ(MapDecorationToNPCName("Enchanter"), "Rhea, Enchanter");
}

TEST(decoration_guilds) {
    ASSERT_STR_EQ(MapDecorationToNPCName("Chaos Guild"), "Riddle, Chaos Guild");
    ASSERT_STR_EQ(MapDecorationToNPCName("Death Guild"), "Jahithber, Death Guild");
}

TEST(decoration_gambling) {
    ASSERT_STR_EQ(MapDecorationToNPCName("Gambling Dwarf (Slot Machine)"), "Stinky, Slot Machine");
}

TEST(decoration_unknown) {
    ASSERT_NULL(MapDecorationToNPCName("Random Decoration"));
}

TEST(decoration_null) {
    ASSERT_NULL(MapDecorationToNPCName(NULL));
}

// --- CleanObjName tests ---

TEST(clean_objname_basic) {
    char buf[64];
    CleanObjName("obj_treasurechest", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Treasurechest");
}

TEST(clean_objname_underscores) {
    char buf[64];
    CleanObjName("obj_treasure_chest", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Treasure Chest");
}

TEST(clean_objname_npc_prefix) {
    char buf[64];
    CleanObjName("obj_npc_breeding", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Breeding");
}

TEST(clean_objname_no_prefix) {
    char buf[64];
    CleanObjName("treasure", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Treasure");
}

// --- ComputeDirection tests ---

TEST(direction_east) {
    ASSERT_STR_EQ(ComputeDirection(0, 0, 100, 0), "east");
}

TEST(direction_west) {
    ASSERT_STR_EQ(ComputeDirection(100, 0, 0, 0), "west");
}

TEST(direction_north) {
    // GM: negative dy = north (Y-down coordinate system)
    ASSERT_STR_EQ(ComputeDirection(0, 100, 0, 0), "north");
}

TEST(direction_south) {
    ASSERT_STR_EQ(ComputeDirection(0, 0, 0, 100), "south");
}

TEST(direction_northeast) {
    // Strictly 4-cardinal: diagonal offsets never return "northeast", they resolve to dominant N/S/E/W
    ASSERT_STR_EQ(ComputeDirection(0, 100, 100, 0), "east");   // |dx| == |dy| -> horizontal dominant
    ASSERT_STR_EQ(ComputeDirection(0, 100, 40, 0), "north");   // |dy| > |dx| -> north
    ASSERT_STR_EQ(ComputeDirection(0, 100, 120, 60), "east");  // |dx| > |dy| -> east
}

TEST(direction_southwest) {
    // Strictly 4-cardinal: diagonal offsets never return "southwest", they resolve to dominant N/S/E/W
    ASSERT_STR_EQ(ComputeDirection(100, 0, 0, 100), "west");   // |dx| == |dy| -> horizontal dominant
    ASSERT_STR_EQ(ComputeDirection(100, 0, 60, 100), "south"); // |dy| > |dx| -> south
    ASSERT_STR_EQ(ComputeDirection(100, 0, 0, 40), "west");    // |dx| > |dy| -> west
    // Sweep all 360 degrees: NEVER returns any diagonal direction
    for (int deg = 0; deg < 360; deg += 5) {
        double rad = deg * 3.14159265358979 / 180.0;
        const char* d = ComputeDirection(0, 0, cos(rad) * 100.0, sin(rad) * 100.0);
        ASSERT(strcmp(d, "north") == 0 || strcmp(d, "south") == 0 ||
               strcmp(d, "east") == 0 || strcmp(d, "west") == 0);
    }
}

TEST(direction_here) {
    ASSERT_STR_EQ(ComputeDirection(50, 50, 50, 50), "here");
}

// --- ComputeDistanceTiles tests ---

TEST(distance_adjacent) {
    g_cellSize = 32;
    ASSERT_INT_EQ(ComputeDistanceTiles(0, 0, 32, 0), 1);
}

TEST(distance_zero) {
    g_cellSize = 32;
    ASSERT_INT_EQ(ComputeDistanceTiles(50, 50, 50, 50), 0);
}

TEST(distance_diagonal) {
    g_cellSize = 32;
    // sqrt(32^2 + 32^2) = ~45.25 / 32 = ~1.4 -> rounds to 1
    int d = ComputeDistanceTiles(0, 0, 32, 32);
    ASSERT(d == 1 || d == 2); // rounding
}

TEST(distance_multi) {
    g_cellSize = 32;
    ASSERT_INT_EQ(ComputeDistanceTiles(0, 0, 160, 0), 5);
}

// --- 2D beacon mapping tests ---
// dx = target.x - player.x, dy = target.y - player.y. GM: +y is south.

TEST(beacon_east_pans_right_center_pitch) {
    double f, pl, pr; int iv;
    ComputeBeaconParams(100, 0, 5, &f, &pl, &pr, &iv);
    ASSERT_DOUBLE_EQ(f, 500.0, 1.0);  // due east/west = center pitch
    ASSERT(pr > pl);                   // target on the right
}

TEST(beacon_west_pans_left_center_pitch) {
    double f, pl, pr; int iv;
    ComputeBeaconParams(-100, 0, 5, &f, &pl, &pr, &iv);
    ASSERT_DOUBLE_EQ(f, 500.0, 1.0);
    ASSERT(pl > pr);                   // target on the left
}

TEST(beacon_north_high_pitch_centered_pan) {
    double f, pl, pr; int iv;
    ComputeBeaconParams(0, -100, 5, &f, &pl, &pr, &iv);
    ASSERT_DOUBLE_EQ(f, 1000.0, 1.0);  // north = +1 octave
    ASSERT_DOUBLE_EQ(pl, pr, 0.001);   // no left/right bias
}

TEST(beacon_south_low_pitch_centered_pan) {
    double f, pl, pr; int iv;
    ComputeBeaconParams(0, 100, 5, &f, &pl, &pr, &iv);
    ASSERT_DOUBLE_EQ(f, 250.0, 1.0);   // south = -1 octave
    ASSERT_DOUBLE_EQ(pl, pr, 0.001);
}

TEST(beacon_northeast_high_and_right) {
    double f, pl, pr; int iv;
    ComputeBeaconParams(100, -100, 7, &f, &pl, &pr, &iv);
    ASSERT(f > 500.0 && f < 1000.0);   // between center and full north
    ASSERT(pr > pl);                    // and biased right (east)
}

TEST(beacon_tempo_closer_is_faster) {
    double f, pl, pr; int ivNear, ivFar;
    ComputeBeaconParams(0, 32, 1, &f, &pl, &pr, &ivNear);
    ComputeBeaconParams(0, 640, 30, &f, &pl, &pr, &ivFar);
    ASSERT(ivNear < ivFar);            // near beeps faster (shorter interval)
    ASSERT_INT_EQ(ivFar, 600);         // clamped at maxDist
}

// --- Unified nav list distance sort ---

TEST(navlist_sorts_nearest_first) {
    // Three POIs at squared distances 400, 100, 900 -> order should be 1,0,2
    double dsq[3] = { 400.0, 100.0, 900.0 };
    int idx[3] = { 0, 1, 2 };
    SortByDistSq(dsq, idx, 3);
    ASSERT_INT_EQ(idx[0], 1);
    ASSERT_INT_EQ(idx[1], 0);
    ASSERT_INT_EQ(idx[2], 2);
}

TEST(navlist_sort_stable_single) {
    double dsq[1] = { 42.0 };
    int idx[1] = { 0 };
    SortByDistSq(dsq, idx, 1);
    ASSERT_INT_EQ(idx[0], 0);
}

// --- Grid coordinate tests ---

TEST(pixel_to_cell) {
    g_cellSize = 32;
    g_gridOriginX = 100;
    g_gridOriginY = 200;
    ASSERT_INT_EQ(PixelToCellX(132), 1);
    ASSERT_INT_EQ(PixelToCellY(264), 2);
}

TEST(cell_to_pixel) {
    g_cellSize = 32;
    g_gridOriginX = 100;
    g_gridOriginY = 200;
    ASSERT_DOUBLE_EQ(CellToPixelX(0), 116.0, 0.001);  // 100 + 0*32 + 16
    ASSERT_DOUBLE_EQ(CellToPixelY(1), 248.0, 0.001);  // 200 + 1*32 + 16
}

TEST(cell_in_bounds) {
    g_gridWidth = 10;
    g_gridHeight = 8;
    ASSERT(CellInBounds(0, 0));
    ASSERT(CellInBounds(9, 7));
    ASSERT(!CellInBounds(-1, 0));
    ASSERT(!CellInBounds(0, -1));
    ASSERT(!CellInBounds(10, 0));
    ASSERT(!CellInBounds(0, 8));
}

TEST(cell_idx) {
    g_gridWidth = 10;
    ASSERT_INT_EQ(CellIdx(0, 0), 0);
    ASSERT_INT_EQ(CellIdx(5, 0), 5);
    ASSERT_INT_EQ(CellIdx(0, 1), 10);
    ASSERT_INT_EQ(CellIdx(3, 2), 23);
}

// --- BFS pathfinding tests ---

TEST(bfs_simple_corridor) {
    // Set up a simple 5x1 corridor: all walkable, player at 0, rest unvisited
    g_gridWidth = 5;
    g_gridHeight = 1;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 5);
    memset(g_gridVisited, 1, 5);  // mark all visited
    g_gridVisited[4] = 0;         // only cell 4 unvisited

    int outX, outY;
    bool found = FindNearestUnexplored(0, 0, &outX, &outY);
    ASSERT(found);
    // Cells 1,2,3 are visited, only cell 4 is unvisited
    ASSERT_INT_EQ(outX, 4);
    ASSERT_INT_EQ(outY, 0);
}

TEST(bfs_with_wall) {
    // 3x3 grid, wall in the middle column
    // W = wall, . = walkable
    // . W .
    // . W .
    // . . .
    g_gridWidth = 3;
    g_gridHeight = 3;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 9);
    g_gridWalkable[CellIdx(1, 0)] = GRID_WALL;
    g_gridWalkable[CellIdx(1, 1)] = GRID_WALL;
    // CellIdx(1,2) = walkable (gap)
    memset(g_gridVisited, 1, 9); // all visited
    g_gridVisited[CellIdx(2, 2)] = 0; // target: bottom-right

    int outX, outY;
    bool found = FindNearestUnexplored(0, 0, &outX, &outY);
    ASSERT(found);
    ASSERT_INT_EQ(outX, 2);
    ASSERT_INT_EQ(outY, 2);
}

TEST(bfs_no_unexplored) {
    g_gridWidth = 3;
    g_gridHeight = 3;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 9);
    memset(g_gridVisited, 1, 9); // all visited

    int outX, outY;
    bool found = FindNearestUnexplored(1, 1, &outX, &outY);
    ASSERT(!found);
}

TEST(bfs_not_built) {
    g_gridBuilt = false;
    int outX, outY;
    ASSERT(!FindNearestUnexplored(0, 0, &outX, &outY));
}

TEST(bfs_first_step_direction) {
    // 5x1 corridor, find path from 0 to 4
    g_gridWidth = 5;
    g_gridHeight = 1;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 5);
    memset(g_gridVisited, 1, 5);
    g_gridVisited[4] = 0;

    int outX, outY;
    FindNearestUnexplored(0, 0, &outX, &outY);
    const char* dir = GetFirstStepDirection(0, 0, outX, outY);
    ASSERT_STR_EQ(dir, "east");
}

TEST(bfs_first_step_south) {
    // 1x5 vertical corridor
    g_gridWidth = 1;
    g_gridHeight = 5;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 5);
    memset(g_gridVisited, 1, 5);
    g_gridVisited[4] = 0; // cell (0,4) unvisited

    int outX, outY;
    FindNearestUnexplored(0, 0, &outX, &outY);
    const char* dir = GetFirstStepDirection(0, 0, outX, outY);
    ASSERT_STR_EQ(dir, "south");
}

// --- Wall distance / proximity tests ---

TEST(wall_distance_simple) {
    // 5x1 corridor: [W][.][.][.][W]
    g_gridWidth = 5;
    g_gridHeight = 1;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 5);
    g_gridWalkable[0] = GRID_WALL;
    g_gridWalkable[4] = GRID_WALL;

    // From cell (2,0), wall to west at distance 2, wall to east at distance 2
    int dWest = WallDistanceInDir(2, 0, -1, 0);
    int dEast = WallDistanceInDir(2, 0, 1, 0);
    ASSERT_INT_EQ(dWest, 2);
    ASSERT_INT_EQ(dEast, 2);
}

TEST(wall_distance_adjacent) {
    // 3x1: [W][.][W]
    g_gridWidth = 3;
    g_gridHeight = 1;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 3);
    g_gridWalkable[0] = GRID_WALL;
    g_gridWalkable[2] = GRID_WALL;

    // From cell (1,0), walls adjacent (distance 1)
    ASSERT_INT_EQ(WallDistanceInDir(1, 0, -1, 0), 1);
    ASSERT_INT_EQ(WallDistanceInDir(1, 0, 1, 0), 1);
}

TEST(wall_distance_no_wall) {
    // 5x1 open corridor
    g_gridWidth = 5;
    g_gridHeight = 1;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 5);

    // From cell (0,0) going east — no wall within grid, returns edge distance
    // Actually hits the grid boundary at distance 5
    int d = WallDistanceInDir(0, 0, 1, 0, 20);
    // Should return boundary distance (5 cells from 0 to end)
    ASSERT(d > 0); // hits boundary
}

TEST(walkable_mask_open) {
    // 3x3 grid, all walkable
    g_gridWidth = 3;
    g_gridHeight = 3;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 9);

    unsigned char mask = GetAdjacentWalkableMask(1, 1);
    // All 4 directions open: bits 0-3 all set = 0x0F
    ASSERT_INT_EQ(mask, 0x0F);
}

TEST(walkable_mask_walls) {
    // 3x3 grid, walls north and east of center
    g_gridWidth = 3;
    g_gridHeight = 3;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 9);
    g_gridWalkable[CellIdx(1, 0)] = GRID_WALL; // north
    g_gridWalkable[CellIdx(2, 1)] = GRID_WALL; // east

    unsigned char mask = GetAdjacentWalkableMask(1, 1);
    // North blocked (bit 0 off), East blocked (bit 1 off), South open (bit 2), West open (bit 3)
    ASSERT_INT_EQ(mask, 0x0C); // 0b1100
}

TEST(walkable_mask_corner) {
    // 3x3 grid, check corner (0,0) — north and west out of bounds
    g_gridWidth = 3;
    g_gridHeight = 3;
    g_gridBuilt = true;
    memset(g_gridWalkable, GRID_WALKABLE, 9);

    unsigned char mask = GetAdjacentWalkableMask(0, 0);
    // North (0,-1) out of bounds → blocked, West (-1,0) out of bounds → blocked
    // East (1,0) open, South (0,1) open
    ASSERT_INT_EQ(mask, 0x06); // 0b0110 = east + south
}

// --- Audio beacon math tests ---

TEST(beacon_buffer_stereo) {
    GenerateBeepBuffer(440.0, 1.0, 1.0);
    // Check that buffer has non-zero values (sine wave was generated)
    bool hasNonZero = false;
    for (int i = 0; i < BEACON_BUF_SAMPLES * 2; i++) {
        if (g_beaconBuf[i] != 0) { hasNonZero = true; break; }
    }
    ASSERT(hasNonZero);
}

TEST(beacon_buffer_left_pan) {
    GenerateBeepBuffer(440.0, 1.0, 0.0);
    // Right channel should be all zeros (every odd index)
    bool rightSilent = true;
    for (int i = 0; i < BEACON_BUF_SAMPLES; i++) {
        if (g_beaconBuf[i * 2 + 1] != 0) { rightSilent = false; break; }
    }
    ASSERT(rightSilent);
    // Left channel should have non-zero
    bool leftActive = false;
    for (int i = 0; i < BEACON_BUF_SAMPLES; i++) {
        if (g_beaconBuf[i * 2] != 0) { leftActive = true; break; }
    }
    ASSERT(leftActive);
}

TEST(beacon_buffer_right_pan) {
    GenerateBeepBuffer(440.0, 0.0, 1.0);
    bool leftSilent = true;
    for (int i = 0; i < BEACON_BUF_SAMPLES; i++) {
        if (g_beaconBuf[i * 2] != 0) { leftSilent = false; break; }
    }
    ASSERT(leftSilent);
}

// --- Creature name lookup tests ---

TEST(creature_name_valid) {
    // Pre-populate test data
    g_creatureNamesLoaded = true;
    strcpy(g_creatureNames[0], "Amaranth");
    strcpy(g_creatureNames[1], "Volcanic Efreet");
    strcpy(g_creatureNames[2], "Magma Golem");
    g_creatureNameCount = 3;

    ASSERT_STR_EQ(GetCreatureName(0), "Amaranth");
    ASSERT_STR_EQ(GetCreatureName(1), "Volcanic Efreet");
    ASSERT_STR_EQ(GetCreatureName(2), "Magma Golem");
}

TEST(creature_name_invalid) {
    g_creatureNamesLoaded = true;
    g_creatureNameCount = 3;
    ASSERT_NULL(GetCreatureName(-1));
    ASSERT_NULL(GetCreatureName(999));
}

// --- All spec IDs have correct mapping ---

TEST(spec_id_coverage) {
    // CSV order (1-based) = game internal spec IDs
    ASSERT_STR_EQ(LookupSpecByGameId(1), "Monk");
    ASSERT_STR_EQ(LookupSpecByGameId(2), "Animator");
    ASSERT_STR_EQ(LookupSpecByGameId(3), "Trickster");
    ASSERT_STR_EQ(LookupSpecByGameId(4), "Hell Knight");
    ASSERT_STR_EQ(LookupSpecByGameId(5), "Reaver");
    ASSERT_STR_EQ(LookupSpecByGameId(6), "Inquisitor");
    ASSERT_STR_EQ(LookupSpecByGameId(7), "Cleric");
    ASSERT_STR_EQ(LookupSpecByGameId(8), "Defiler");
    ASSERT_STR_EQ(LookupSpecByGameId(9), "Paladin");
    ASSERT_STR_EQ(LookupSpecByGameId(10), "Druid");
    ASSERT_STR_EQ(LookupSpecByGameId(11), "Tribalist");
    ASSERT_STR_EQ(LookupSpecByGameId(12), "Sorcerer");
    ASSERT_STR_EQ(LookupSpecByGameId(13), "Cabalist");
    ASSERT_STR_EQ(LookupSpecByGameId(14), "Evoker");
    ASSERT_STR_EQ(LookupSpecByGameId(15), "Necromancer");
    ASSERT_STR_EQ(LookupSpecByGameId(16), "Bloodmage");
    ASSERT_STR_EQ(LookupSpecByGameId(17), "Fanatic");
    ASSERT_STR_EQ(LookupSpecByGameId(25), "Pyromancer");
    ASSERT_STR_EQ(LookupSpecByGameId(29), "Windrunner");
    ASSERT_STR_EQ(LookupSpecByGameId(43), "Antiquarian");
}

// --- LookupGameIdByClassName ---

TEST(gameid_by_classname_monk) {
    ASSERT_INT_EQ(LookupGameIdByClassName("Monk"), 1);
}

TEST(gameid_by_classname_animator) {
    ASSERT_INT_EQ(LookupGameIdByClassName("Animator"), 2);
}

TEST(gameid_by_classname_case_insensitive) {
    ASSERT_INT_EQ(LookupGameIdByClassName("monk"), 1);
}

TEST(gameid_by_classname_not_found) {
    ASSERT_INT_EQ(LookupGameIdByClassName("NonexistentClass"), 0);
}

TEST(gameid_by_classname_null) {
    ASSERT_INT_EQ(LookupGameIdByClassName(NULL), 0);
}

TEST(gameid_by_classname_roundtrip) {
    // Every gameId should round-trip through className lookup
    for (int i = 1; i <= SPEC_COUNT; i++) {
        const char* cn = LookupSpecByGameId(i);
        ASSERT_NOT_NULL(cn);
        ASSERT_INT_EQ(LookupGameIdByClassName(cn), i);
    }
}

// --- Spec data integrity (all 43 specs have data) ---

TEST(spec_data_count) {
    ASSERT_INT_EQ(SPEC_COUNT, 43);
}

TEST(spec_data_all_have_names) {
    for (int i = 0; i < SPEC_COUNT; i++) {
        ASSERT_NOT_NULL(g_specData[i].className);
        ASSERT(strlen(g_specData[i].className) > 0);
    }
}

TEST(spec_data_all_have_styles) {
    for (int i = 0; i < SPEC_COUNT; i++) {
        ASSERT_NOT_NULL(g_specData[i].style);
        ASSERT(strlen(g_specData[i].style) > 20); // style descriptions are long
    }
}

TEST(spec_data_all_have_descs) {
    for (int i = 0; i < SPEC_COUNT; i++) {
        ASSERT_NOT_NULL(g_specData[i].desc);
        ASSERT(strlen(g_specData[i].desc) > 20); // flavor descriptions are long
    }
}

TEST(spec_desc_lookup) {
    const char* desc = GetSpecDesc("Monk");
    ASSERT_NOT_NULL(desc);
    ASSERT(strstr(desc, "Monk") != NULL); // Monk desc mentions dodge
}

// ============================================================
// Language name lookup & global.language code mapping (from realm_format.h)
// Verified against obj_languagechoose_Step_0, scr_LanguageImport, and ui.csv.
// ============================================================

TEST(language_picker_order_all_15) {
    ASSERT_STR_EQ(GetLanguageName(1),  "English");
    ASSERT_STR_EQ(GetLanguageName(2),  "French");
    ASSERT_STR_EQ(GetLanguageName(3),  "Spanish");
    ASSERT_STR_EQ(GetLanguageName(4),  "German");
    ASSERT_STR_EQ(GetLanguageName(5),  "Italian");
    ASSERT_STR_EQ(GetLanguageName(6),  "Portuguese");
    ASSERT_STR_EQ(GetLanguageName(7),  "Dutch");
    ASSERT_STR_EQ(GetLanguageName(8),  "Polish");
    ASSERT_STR_EQ(GetLanguageName(9),  "Turkish");
    ASSERT_STR_EQ(GetLanguageName(10), "Russian");
    ASSERT_STR_EQ(GetLanguageName(11), "Ukrainian");
    ASSERT_STR_EQ(GetLanguageName(12), "Japanese");
    ASSERT_STR_EQ(GetLanguageName(13), "Korean");
    ASSERT_STR_EQ(GetLanguageName(14), "Chinese Traditional");
    ASSERT_STR_EQ(GetLanguageName(15), "Chinese Simplified");
}

TEST(language_code_to_name_and_csv_col) {
    ASSERT_STR_EQ(GetLanguageNameByCode("en"),      "English");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("en"),    2);
    ASSERT_STR_EQ(GetLanguageNameByCode("ja"),      "Japanese");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("ja"),    3);
    ASSERT_STR_EQ(GetLanguageNameByCode("de"),      "German");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("de"),    4);
    ASSERT_STR_EQ(GetLanguageNameByCode("fr"),      "French");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("fr"),    5);
    ASSERT_STR_EQ(GetLanguageNameByCode("es"),      "Spanish");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("es"),    6);
    ASSERT_STR_EQ(GetLanguageNameByCode("pt"),      "Portuguese");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("pt"),    7);
    ASSERT_STR_EQ(GetLanguageNameByCode("ru"),      "Russian");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("ru"),    8);
    ASSERT_STR_EQ(GetLanguageNameByCode("it"),      "Italian");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("it"),    9);
    ASSERT_STR_EQ(GetLanguageNameByCode("zh-Hant"), "Chinese Traditional");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("zh-Hant"), 10);
    ASSERT_STR_EQ(GetLanguageNameByCode("zh-Hans"), "Chinese Simplified");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("zh-Hans"), 11);
    ASSERT_STR_EQ(GetLanguageNameByCode("ko"),      "Korean");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("ko"),    12);
    ASSERT_STR_EQ(GetLanguageNameByCode("pl"),      "Polish");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("pl"),    13);
    ASSERT_STR_EQ(GetLanguageNameByCode("uk"),      "Ukrainian");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("uk"),    14);
    ASSERT_STR_EQ(GetLanguageNameByCode("nl"),      "Dutch");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("nl"),    15);
    ASSERT_STR_EQ(GetLanguageNameByCode("tr"),      "Turkish");
    ASSERT_INT_EQ(GetLanguageCsvColByCode("tr"),    16);
    // Unknown / null codes safely fall back to NULL name and col 2 (English)
    ASSERT_NULL(GetLanguageNameByCode(NULL));
    ASSERT_NULL(GetLanguageNameByCode(""));
    ASSERT_NULL(GetLanguageNameByCode("xx"));
    ASSERT_INT_EQ(GetLanguageCsvColByCode(NULL), 2);
    ASSERT_INT_EQ(GetLanguageCsvColByCode("xx"), 2);
}

TEST(language_name_zero) {
    ASSERT_NULL(GetLanguageName(0));
}

TEST(language_name_negative) {
    ASSERT_NULL(GetLanguageName(-1));
}

TEST(language_name_out_of_range) {
    ASSERT_NULL(GetLanguageName(16));
    ASSERT_NULL(GetLanguageName(100));
}

TEST(language_count) {
    ASSERT_INT_EQ(kLanguageCount, 15);
}

TEST(language_name_all_non_null) {
    bool seenCol[17] = {};
    for (int i = 1; i <= kLanguageCount; i++) {
        ASSERT_NOT_NULL(GetLanguageName(i));
        ASSERT(strlen(GetLanguageName(i)) > 0);
        ASSERT_INT_EQ(kLanguages[i - 1].pickerSlot, i);
        int col = kLanguages[i - 1].csvCol;
        ASSERT(col >= 2 && col <= 16);
        ASSERT(!seenCol[col]);
        seenCol[col] = true;
    }
}

// ============================================================
// Runtime spec ID cache
// ============================================================

#define MAX_SPEC_SLOTS 50
static int g_specIdMap[MAX_SPEC_SLOTS];
static char g_specNameMap[MAX_SPEC_SLOTS][64];
static int g_specMapCount = 0;

// Helper to add to runtime cache (mirrors production logic)
static void CacheSpecId(int gameId, const char* className) {
    if (gameId <= 0 || !className || g_specMapCount >= MAX_SPEC_SLOTS) return;
    // Check for duplicates
    for (int m = 0; m < g_specMapCount; m++) {
        if (g_specIdMap[m] == gameId) return;
    }
    g_specIdMap[g_specMapCount] = gameId;
    strncpy(g_specNameMap[g_specMapCount], className, 63);
    g_specNameMap[g_specMapCount][63] = '\0';
    g_specMapCount++;
}

// Lookup from runtime cache
static const char* LookupSpecFromCache(int gameId) {
    for (int m = 0; m < g_specMapCount; m++) {
        if (g_specIdMap[m] == gameId && g_specNameMap[m][0]) return g_specNameMap[m];
    }
    return NULL;
}

static void ResetSpecCache() {
    g_specMapCount = 0;
    memset(g_specIdMap, 0, sizeof(g_specIdMap));
    memset(g_specNameMap, 0, sizeof(g_specNameMap));
}

TEST(spec_cache_empty) {
    ResetSpecCache();
    ASSERT_NULL(LookupSpecFromCache(10));
    ASSERT_INT_EQ(g_specMapCount, 0);
}

TEST(spec_cache_add_and_lookup) {
    ResetSpecCache();
    CacheSpecId(10, "Druid");
    ASSERT_INT_EQ(g_specMapCount, 1);
    ASSERT_STR_EQ(LookupSpecFromCache(10), "Druid");
}

TEST(spec_cache_multiple) {
    ResetSpecCache();
    CacheSpecId(10, "Druid");
    CacheSpecId(24, "Pyromancer");
    CacheSpecId(33, "Mime");
    ASSERT_INT_EQ(g_specMapCount, 3);
    ASSERT_STR_EQ(LookupSpecFromCache(10), "Druid");
    ASSERT_STR_EQ(LookupSpecFromCache(24), "Pyromancer");
    ASSERT_STR_EQ(LookupSpecFromCache(33), "Mime");
}

TEST(spec_cache_no_duplicates) {
    ResetSpecCache();
    CacheSpecId(10, "Druid");
    CacheSpecId(10, "Druid");
    CacheSpecId(10, "SomethingElse");
    ASSERT_INT_EQ(g_specMapCount, 1); // only one entry
    ASSERT_STR_EQ(LookupSpecFromCache(10), "Druid"); // first one wins
}

TEST(spec_cache_invalid_gameid) {
    ResetSpecCache();
    CacheSpecId(0, "Invalid");
    CacheSpecId(-1, "Invalid");
    ASSERT_INT_EQ(g_specMapCount, 0);
}

TEST(spec_cache_miss) {
    ResetSpecCache();
    CacheSpecId(10, "Druid");
    ASSERT_NULL(LookupSpecFromCache(99));
}

TEST(spec_cache_name_truncation) {
    ResetSpecCache();
    // Name longer than 63 chars should be truncated, not crash
    const char* longName = "ThisIsAVeryLongSpecializationNameThatExceedsSixtyThreeCharactersInLength";
    CacheSpecId(50, longName);
    ASSERT_INT_EQ(g_specMapCount, 1);
    ASSERT(strlen(LookupSpecFromCache(50)) == 63);
}

// ============================================================
// Battle Floating Text & Portal Discovery Tests (mirrors version_proxy.cpp / poi_system.h)
// ============================================================

static bool IsHealingFloatingColor_Test(double colorVal, const char* rawText) {
    int col = (int)colorVal;
    if (col > 0) {
        int r = col & 0xFF;
        int g = (col >> 8) & 0xFF;
        int b = (col >> 16) & 0xFF;
        if (g >= 128 && r < 96 && b < 160) return true;
    }
    if (rawText) {
        if (strstr(rawText, "[c_lime]") || strstr(rawText, "[c_green]") ||
            strstr(rawText, "[#00FF") || strstr(rawText, "[#00ff") ||
            strstr(rawText, "[#00CB00]") || strstr(rawText, "[#00cb00]"))
            return true;
    }
    return false;
}

static bool FormatBattleFloatingText_Test(const char* rawText, char* out, int outSize, double colorVal = 16777215.0) {
    if (!rawText || !rawText[0] || !out || outSize < 2) {
        if (out && outSize > 0) out[0] = '\0';
        return false;
    }
    bool isHeal = IsHealingFloatingColor_Test(colorVal, rawText);
    int dmgMatchup = isHeal ? -1 : BattleFloatingDamageMatchup(rawText);
    const char* matchupLbl = BattleClassMatchupLabel(dmgMatchup);
    char cleaned[256];
    CleanTextForSpeech(rawText, cleaned, sizeof(cleaned));
    char* start = cleaned;
    while (*start == ' ' || *start == ',') start++;
    size_t len = strlen(start);
    while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == ',')) start[--len] = '\0';
    if (len == 0 || strcmp(start, "0") == 0) { out[0] = '\0'; return false; }
    size_t numEnd = 0;
    bool isCrit = false;
    if (start[0] >= '0' && start[0] <= '9') {
        size_t i = 0;
        while (i < len && ((start[i] >= '0' && start[i] <= '9') || start[i] == ',' || start[i] == '.')) i++;
        while (i > 0 && (start[i - 1] == ',' || start[i - 1] == '.')) i--;
        if (i < len && (start[i] == 'K' || start[i] == 'M' || start[i] == 'B' || start[i] == 'T' ||
                        start[i] == 'k' || start[i] == 'm' || start[i] == 'b' || start[i] == 't')) i++;
        if (i < len && start[i] == '!') { isCrit = true; i++; }
        numEnd = i;
    }
    const char* verb = isCrit ? (isHeal ? "critical healed" : "critical damage")
                              : (isHeal ? "healed" : "damage");
    if (numEnd > 0 && numEnd == len) {
        size_t cleanLen = isCrit ? (numEnd - 1) : numEnd;
        char numPart[64];
        size_t copyLen = cleanLen < sizeof(numPart) - 1 ? cleanLen : sizeof(numPart) - 1;
        memcpy(numPart, start, copyLen);
        numPart[copyLen] = '\0';
        if (matchupLbl && matchupLbl[0])
            snprintf(out, outSize, "%s %s, %s", numPart, verb, matchupLbl);
        else
            snprintf(out, outSize, "%s %s", numPart, verb);
        return true;
    }
    if (numEnd > 0 && numEnd < len) {
        const char* rest = start + numEnd;
        while (*rest == ',' || *rest == ' ') rest++;
        if (*rest == '(') {
            size_t cleanLen = isCrit ? (numEnd - 1) : numEnd;
            char numPart[64];
            size_t copyLen = cleanLen < sizeof(numPart) - 1 ? cleanLen : sizeof(numPart) - 1;
            memcpy(numPart, start, copyLen);
            numPart[copyLen] = '\0';
            if (matchupLbl && matchupLbl[0])
                snprintf(out, outSize, "%s %s %s, %s", numPart, verb, rest, matchupLbl);
            else
                snprintf(out, outSize, "%s %s %s", numPart, verb, rest);
            return true;
        }
    }
    snprintf(out, outSize, "%s", start);
    return true;
}

static void FormatPortalObjName_Test(const char* objName, char* dst, int dstSize) {
    if (!objName || !dst || dstSize < 2) { if (dst && dstSize > 0) dst[0] = '\0'; return; }
    if (strcmp(objName, "obj_returnportal") == 0)      { strncpy(dst, "Return Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_roomchanger") == 0)       { strncpy(dst, "Realm Exit", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_castleroomchanger") == 0) { strncpy(dst, "Castle Exit", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_warpgate") == 0)          { strncpy(dst, "Warp Gate", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_gateofgods") == 0)        { strncpy(dst, "Gate of the Gods", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_netherbossportal") == 0)  { strncpy(dst, "Nether Boss Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_falsegodportal") == 0)    { strncpy(dst, "False God Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_otherworldportal") == 0)  { strncpy(dst, "Otherworld Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    const char* p = strstr(objName, "portal");
    if (p && p > objName + 4 && p[-1] != '_' && strcmp(p, "portal") == 0) {
        char tmp[64];
        size_t prefixLen = (size_t)(p - objName);
        if (prefixLen < sizeof(tmp) - 8) {
            memcpy(tmp, objName, prefixLen);
            strcpy(tmp + prefixLen, "_portal");
            CleanObjName(tmp, dst, dstSize);
            return;
        }
    }
    CleanObjName(objName, dst, dstSize);
}

static bool IsDynamicPortalObjName_Test(const char* objName) {
    if (!objName || strncmp(objName, "obj_", 4) != 0) return false;
    if (strstr(objName, "portal") != NULL) return true;
    size_t len = strlen(objName);
    if (len > 5 && strcmp(objName + len - 5, "_warp") == 0) return true;
    return false;
}

TEST(floating_text_pure_damage_and_crit) {
    char buf[128];
    ASSERT(FormatBattleFloatingText_Test("[font_18]199", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "199 damage");
    ASSERT(FormatBattleFloatingText_Test("[font_18][battle_damageincreased]10!", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "10 critical damage, Increased damage");
    ASSERT(FormatBattleFloatingText_Test("[font_18][battle_damagedecreased]12\n[font_14](Attack)", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "12 damage (Attack), Reduced damage");
    ASSERT(FormatBattleFloatingText_Test("[font_18]9!\n[font_14](Bazooka)", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "9 critical damage (Bazooka)");
    ASSERT(FormatBattleFloatingText_Test("[font_18]6\n", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "6 damage");
    ASSERT(FormatBattleFloatingText_Test("[font_18]1.5K", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "1.5K damage");
}

TEST(floating_text_non_damage_not_suffixed) {
    char buf[128];
    ASSERT(FormatBattleFloatingText_Test("[font_18]Gained Gem:\\nCross-Pollination", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "Gained Gem: Cross-Pollination");
    ASSERT(FormatBattleFloatingText_Test("[font_18][#00FF77][stat_g_protect] Protected[c_white]", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "Protected");
    ASSERT(FormatBattleFloatingText_Test("[font_18]Provoke!", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "Provoke!");
    ASSERT(FormatBattleFloatingText_Test("[font_18][stat_def] +16", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "Defense +16");
    ASSERT(FormatBattleFloatingText_Test("[font_18]Buffs\\nRemoved", buf, sizeof(buf)));
    ASSERT_STR_EQ(buf, "Buffs, Removed");
}

TEST(floating_text_healing_vs_damage_color) {
    char buf[128];
    // c_lime (65280 = 0x00FF00) -> healed, never damage
    ASSERT(FormatBattleFloatingText_Test("[font_18]22", buf, sizeof(buf), 65280.0));
    ASSERT_STR_EQ(buf, "22 healed");
    // c_green (32768 = 0x008000) -> healed
    ASSERT(FormatBattleFloatingText_Test("[font_18]15", buf, sizeof(buf), 32768.0));
    ASSERT_STR_EQ(buf, "15 healed");
    // Healing with parenthesized source (e.g. Mend)
    ASSERT(FormatBattleFloatingText_Test("[font_18]1\n[font_14]({CONDNAME_BUFF_MEND})", buf, sizeof(buf), 65280.0));
    char finalBuf[128];
    CleanKeyPlaceholders(buf, finalBuf, sizeof(finalBuf));
    ASSERT_STR_EQ(finalBuf, "1 healed (Mend)");
    // White (16777215) & red (255) -> damage
    ASSERT(FormatBattleFloatingText_Test("[font_18]22", buf, sizeof(buf), 16777215.0));
    ASSERT_STR_EQ(buf, "22 damage");
    ASSERT(FormatBattleFloatingText_Test("[font_18]12", buf, sizeof(buf), 255.0));
    ASSERT_STR_EQ(buf, "12 damage");
}

TEST(inline_icons_and_minion_placeholder) {
    char buf[256];
    CleanTextForSpeech("[resource_crystal] +88", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Crystal +88");
    CleanTextForSpeech("[stat_hlt] Health", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Health");
    CleanTextForSpeech("[stat_atk] Attack [arrow_decrease]", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Attack decreased");
    CleanTextForSpeech("[history_ally]Djinn casts Planets.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Ally Djinn casts Planets.");
    CleanKeyPlaceholders("Each {CONDNAME_MINION_DIREWOLF} attacks.", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Each Direwolf attacks.");
}

TEST(floating_text_zero_and_empty_suppressed) {
    char buf[128];
    ASSERT(!FormatBattleFloatingText_Test("[font_18]0", buf, sizeof(buf)));
    ASSERT(!FormatBattleFloatingText_Test("[font_18]0\n", buf, sizeof(buf)));
    ASSERT(!FormatBattleFloatingText_Test("", buf, sizeof(buf)));
}

TEST(portal_discovery_and_naming) {
    char buf[64];
    ASSERT(IsDynamicPortalObjName_Test("obj_returnportal"));
    ASSERT(IsDynamicPortalObjName_Test("obj_netherportal"));
    ASSERT(IsDynamicPortalObjName_Test("obj_amalg_portal"));
    ASSERT(IsDynamicPortalObjName_Test("obj_riddle_warp"));
    ASSERT(!IsDynamicPortalObjName_Test("obj_treasurechest"));
    ASSERT(!IsDynamicPortalObjName_Test("obj_enemy"));

    FormatPortalObjName_Test("obj_returnportal", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Return Portal");
    FormatPortalObjName_Test("obj_netherportal", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Nether Portal");
    FormatPortalObjName_Test("obj_netherbossportal", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Nether Boss Portal");
    FormatPortalObjName_Test("obj_amalg_portal", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Amalg Portal");
    FormatPortalObjName_Test("obj_roomchanger", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Realm Exit");
}

// ============================================================
// A* Wall-Avoiding Pathfinder & Waypoint Tests (pathfinder.h)
// ============================================================

TEST(astar_open_line_of_sight) {
    // 10x10 completely open room: 4-cardinal A* produces a clean L-shaped path (no diagonals,
    // no stair-stepping) and ExtractNextWaypointIndex stops at the single 90-degree corner.
    auto open = [](int, int) { return true; };
    auto path = FindPathAStar(1, 1, 7, 4, 10, 10, open, NAV_ASTAR_MAX_EXPANSIONS, CardinalDirToIndex("east"));
    ASSERT_INT_EQ((int)path.size(), 10); // Manhattan distance 6 + 3 = 9 steps -> 10 tiles
    ASSERT_INT_EQ(path.front().x, 1);
    ASSERT_INT_EQ(path.front().y, 1);
    ASSERT_INT_EQ(path.back().x, 7);
    ASSERT_INT_EQ(path.back().y, 4);
    for (size_t i = 1; i < path.size(); i++) {
        // Every step is strictly 4-cardinal (Manhattan distance == 1)
        ASSERT_INT_EQ(abs(path[i].x - path[i-1].x) + abs(path[i].y - path[i-1].y), 1);
    }
    // With preferredFirstDir = east, first leg goes straight east to (7, 1) then south to (7, 4)
    int wp = ExtractNextWaypointIndex(path, open);
    ASSERT_INT_EQ(path[wp].x, 7);
    ASSERT_INT_EQ(path[wp].y, 1);
    ASSERT_STR_EQ(CardinalStepToDirection(path[1].x - path[0].x, path[1].y - path[0].y), "east");
}

TEST(astar_detours_around_wall) {
    // Vertical wall at x=4, y=0..6 with a doorway opening at y=7
    auto walk = [](int x, int y) {
        if (x == 4 && y >= 0 && y <= 6) return false;
        return true;
    };
    auto path = FindPathAStar(2, 2, 6, 2, 10, 10, walk);
    ASSERT(path.size() > 6);
    // Verify no tile on the path steps into the wall
    for (auto& t : path) {
        ASSERT(walk(t.x, t.y));
    }
    // First waypoint must steer south toward the opening (y > 2), NOT east into the wall
    int wpIdx = ExtractNextWaypointIndex(path, walk);
    ASSERT(wpIdx >= 1);
    ASSERT(path[wpIdx].y > 2);
    ASSERT(path[wpIdx].x <= 4);
}

TEST(astar_solid_target_stops_adjacent) {
    // Target at (6, 3) is solid (like a chest, firewood, or nomad)
    auto walk = [](int x, int y) {
        if (x == 6 && y == 3) return false;
        return true;
    };
    auto path = FindPathAStar(1, 3, 6, 3, 10, 10, walk);
    ASSERT(path.size() >= 2);
    int dist = abs(path.back().x - 6) + abs(path.back().y - 3);
    ASSERT_INT_EQ(dist, 1); // stopped directly adjacent
}

TEST(astar_no_diagonal_corner_cutting) {
    // Diagonal pinch: walls at (3, 2) and (2, 3) block (2,2)->(3,3).
    // Strictly 4-cardinal A* never takes any diagonal step anywhere.
    auto walk = [](int x, int y) {
        if (x == 3 && y == 2) return false;
        if (x == 2 && y == 3) return false;
        return true;
    };
    auto path = FindPathAStar(2, 2, 3, 3, 8, 8, walk);
    ASSERT(path.size() > 3); // must go around cardinally
    for (size_t i = 1; i < path.size(); i++) {
        int ddx = abs(path[i].x - path[i-1].x);
        int ddy = abs(path[i].y - path[i-1].y);
        ASSERT_INT_EQ(ddx + ddy, 1); // strictly cardinal, never diagonal
        ASSERT(walk(path[i].x, path[i].y));
    }
}

TEST(astar_unreachable_returns_empty) {
    // Complete wall divider at x=4 across entire 10x10 grid
    auto walk = [](int x, int) { return x != 4; };
    auto path = FindPathAStar(1, 5, 8, 5, 10, 10, walk);
    ASSERT(path.empty());
}

TEST(astar_detours_around_npcs_and_interactables) {
    // Castle-like layout: player at (12, 8) heading to solid NPC Nortah at (2, 3),
    // with solid NPCs/decorations/interactables directly across the straight line.
    auto walk = [](int x, int y) {
        if (x == 2 && y == 3) return false;                     // Nortah (solid NPC target)
        if (x >= 6 && x <= 8 && y >= 5 && y <= 6) return false; // 3x2 castle table/decoration
        if (x == 5 && y == 4) return false;                     // solid NPC in the corridor
        if (x == 4 && y == 4) return false;                     // solid interactable next to NPC
        return true;
    };
    auto path = FindPathAStar(12, 8, 2, 3, 16, 12, walk);
    ASSERT(path.size() >= 2);
    for (auto& t : path) {
        ASSERT(walk(t.x, t.y));
    }
    int dist = abs(path.back().x - 2) + abs(path.back().y - 3);
    ASSERT_INT_EQ(dist, 1); // arrives directly adjacent to Nortah
    // Supercover LOS to the extracted waypoint must be completely obstacle-free
    int wp = ExtractNextWaypointIndex(path, walk);
    ASSERT(wp >= 1);
    ASSERT(NavHasLineOfSight(path[0].x, path[0].y, path[wp].x, path[wp].y, walk));
}

TEST(astar_multitile_solid_target_stops_at_perimeter) {
    // 3x3 solid castle station centered at (8, 8) covering [7..9] x [7..9]:
    // all 8 immediate neighbors of (8, 8) are solid, so A* must route to the walkable perimeter.
    auto walk = [](int x, int y) {
        if (x >= 7 && x <= 9 && y >= 7 && y <= 9) return false;
        return true;
    };
    auto path = FindPathAStar(2, 8, 8, 8, 16, 16, walk);
    ASSERT(path.size() >= 2);
    for (auto& t : path) {
        ASSERT(walk(t.x, t.y));
    }
    // Nearest walkable perimeter tile from the west is (6, 8)
    ASSERT_INT_EQ(path.back().x, 6);
    ASSERT_INT_EQ(path.back().y, 8);
}

TEST(astar_narrow_corridor_between_npcs) {
    // Two solid NPCs at (5, 4) and (5, 6) leave a 1-tile gap at (5, 5); walls block above/below.
    auto walk = [](int x, int y) {
        if (x == 5 && y != 5) return false;
        return true;
    };
    auto path = FindPathAStar(2, 3, 8, 3, 12, 10, walk);
    ASSERT(path.size() >= 7);
    bool passedGap = false;
    for (size_t i = 0; i < path.size(); i++) {
        ASSERT(walk(path[i].x, path[i].y));
        if (path[i].x == 5 && path[i].y == 5) {
            passedGap = true;
            // Must enter and exit the 1-tile gap cardinally (no corner-cutting past NPCs)
            if (i > 0) ASSERT_INT_EQ(abs(path[i].x - path[i-1].x) + abs(path[i].y - path[i-1].y), 1);
            if (i + 1 < path.size()) ASSERT_INT_EQ(abs(path[i+1].x - path[i].x) + abs(path[i+1].y - path[i].y), 1);
        }
    }
    ASSERT(passedGap);
}

TEST(nav_heading_blocked_detection) {
    // Solid NPC directly east at (6, 5) — strictly 4-cardinal headings only
    auto walk = [](int x, int y) {
        return !(x == 6 && y == 5);
    };
    ASSERT(NavIsHeadingBlocked(5, 5, "east", walk));
    ASSERT(!NavIsHeadingBlocked(5, 5, "north", walk));
    ASSERT(!NavIsHeadingBlocked(5, 5, "south", walk));
    ASSERT(!NavIsHeadingBlocked(5, 5, "west", walk));
    ASSERT(!NavIsHeadingBlocked(5, 5, "here", walk));
    // Diagonal strings are rejected by NavDirectionToDelta
    int dx = 0, dy = 0;
    ASSERT(!NavDirectionToDelta("northeast", dx, dy));
    ASSERT(!NavDirectionToDelta("northwest", dx, dy));
    ASSERT(!NavDirectionToDelta("southeast", dx, dy));
    ASSERT(!NavDirectionToDelta("southwest", dx, dy));
}

TEST(player_dir_enum_decoding) {
    // Verified from scr_LoadPlayerSpriteDown/Up/Right/Left: 0=south, 2=north, 4=east, 6=west
    ASSERT_STR_EQ(DecodePlayerDir(0), "south");
    ASSERT_STR_EQ(DecodePlayerDir(2), "north");
    ASSERT_STR_EQ(DecodePlayerDir(4), "east");
    ASSERT_STR_EQ(DecodePlayerDir(6), "west");
    // Legacy degree fallback
    ASSERT_STR_EQ(DecodePlayerDir(90), "north");
    ASSERT_STR_EQ(DecodePlayerDir(180), "west");
    ASSERT_STR_EQ(DecodePlayerDir(270), "south");
    ASSERT_STR_EQ(DecodePlayerDir(360), "east");
    // Unknown/invalid returns NULL
    ASSERT(DecodePlayerDir(-1) == NULL);
    ASSERT(DecodePlayerDir(480) == NULL);
}

TEST(menagerie_stall_offsets_integrity) {
    // All 6 stalls verified from scr_PlayerIsFacingMe (did == 274), all face north (dir == 2)
    ASSERT_INT_EQ(kMenagerieStalls[0].standDx, 32);
    ASSERT_INT_EQ(kMenagerieStalls[0].standDy, 128);
    ASSERT_INT_EQ(kMenagerieStalls[1].standDx, 64);
    ASSERT_INT_EQ(kMenagerieStalls[1].standDy, 96);
    ASSERT_INT_EQ(kMenagerieStalls[2].standDx, 96);
    ASSERT_INT_EQ(kMenagerieStalls[2].standDy, 96);
    ASSERT_INT_EQ(kMenagerieStalls[3].standDx, 128);
    ASSERT_INT_EQ(kMenagerieStalls[3].standDy, 96);
    ASSERT_INT_EQ(kMenagerieStalls[4].standDx, 160);
    ASSERT_INT_EQ(kMenagerieStalls[4].standDy, 96);
    ASSERT_INT_EQ(kMenagerieStalls[5].standDx, 192);
    ASSERT_INT_EQ(kMenagerieStalls[5].standDy, 128);
    for (int i = 0; i < 6; i++) {
        ASSERT_STR_EQ(DecodePlayerDir(kMenagerieStalls[i].faceDir), "north");
    }
}

TEST(menagerie_and_reliquary_stand_spot_resolution) {
    // Menagerie (did == 274, Nortah) at (1504, 1184): primary (+160,+160) south, alternate (+128,+192) east
    double sx = 0, sy = 0;
    int face = -1;
    auto allOpen = [](int, int) { return true; };

    ASSERT(PickDecorationStandSpot(274, 1504.0, 1184.0, 32, allOpen, sx, sy, face));
    ASSERT_INT_EQ((int)sx, 1664);
    ASSERT_INT_EQ((int)sy, 1344);
    ASSERT_STR_EQ(DecodePlayerDir(face), "south");

    // Primary blocked (e.g. decoration placed at (1664, 1344) -> tile (52, 42)) -> falls back to alternate (+128,+192) east
    auto primaryBlocked = [](int tx, int ty) { return !(tx == 52 && ty == 42); };
    ASSERT(PickDecorationStandSpot(274, 1504.0, 1184.0, 32, primaryBlocked, sx, sy, face));
    ASSERT_INT_EQ((int)sx, 1632);
    ASSERT_INT_EQ((int)sy, 1376);
    ASSERT_STR_EQ(DecodePlayerDir(face), "east");

    // Player already standing on alternate spot (1632, 1376 -> tile (51, 43)) -> keeps alternate spot
    ASSERT(PickDecorationStandSpot(274, 1504.0, 1184.0, 32, allOpen, sx, sy, face, 51, 43));
    ASSERT_INT_EQ((int)sx, 1632);
    ASSERT_INT_EQ((int)sy, 1376);
    ASSERT_STR_EQ(DecodePlayerDir(face), "east");

    // Both spots temporarily blocked -> still returns primary spot (never collapses to exterior wall)
    auto allBlocked = [](int, int) { return false; };
    ASSERT(PickDecorationStandSpot(274, 1504.0, 1184.0, 32, allBlocked, sx, sy, face));
    ASSERT_INT_EQ((int)sx, 1664);
    ASSERT_INT_EQ((int)sy, 1344);
    ASSERT_STR_EQ(DecodePlayerDir(face), "south");

    // Reliquary (did == 271, Elize) at (1024, 640): primary (+128,+64) north, alternate (+96,+64) north
    ASSERT(PickDecorationStandSpot(271, 1024.0, 640.0, 32, allOpen, sx, sy, face));
    ASSERT_INT_EQ((int)sx, 1152);
    ASSERT_INT_EQ((int)sy, 704);
    ASSERT_STR_EQ(DecodePlayerDir(face), "north");

    auto relPrimaryBlocked = [](int tx, int ty) { return !(tx == 36 && ty == 22); };
    ASSERT(PickDecorationStandSpot(271, 1024.0, 640.0, 32, relPrimaryBlocked, sx, sy, face));
    ASSERT_INT_EQ((int)sx, 1120);
    ASSERT_INT_EQ((int)sy, 704);
    ASSERT_STR_EQ(DecodePlayerDir(face), "north");

    // Normal decorations return false
    ASSERT(!PickDecorationStandSpot(261, 1696.0, 800.0, 32, allOpen, sx, sy, face));
    ASSERT(!PickDecorationStandSpot(980, 2112.0, 1248.0, 32, allOpen, sx, sy, face));
}

TEST(astar_box_2x2_tome_of_credits_routes_cardinal_edge) {
    // 2x2 solid Tome of Credits at tiles [6..7] x [2..3], backed by a north wall at y=1.
    // Player approaches from south-west at (3, 7). Must stop cardinally adjacent to the 2x2 box
    // (NOT diagonal and NOT inside the box).
    auto walk = [](int x, int y) {
        if (y <= 1) return false;
        if (x >= 6 && x <= 7 && y >= 2 && y <= 3) return false;
        return true;
    };
    auto path = FindPathAStarBox(3, 7, 6, 2, 7, 3, 12, 10, walk);
    ASSERT(path.size() >= 2);
    for (auto& t : path) ASSERT(walk(t.x, t.y));
    int bdx = (path.back().x < 6) ? (6 - path.back().x) : (path.back().x > 7 ? (path.back().x - 7) : 0);
    int bdy = (path.back().y < 2) ? (2 - path.back().y) : (path.back().y > 3 ? (path.back().y - 3) : 0);
    ASSERT_INT_EQ(bdx + bdy, 1); // strictly cardinally adjacent to the 2x2 box

    // Starting already on a cardinal edge (e.g., (5, 3) west of bottom-left tile (6, 3)) returns size 1
    auto arrived = FindPathAStarBox(5, 3, 6, 2, 7, 3, 12, 10, walk);
    ASSERT_INT_EQ((int)arrived.size(), 1);
    ASSERT_INT_EQ(arrived[0].x, 5);
    ASSERT_INT_EQ(arrived[0].y, 3);
}

TEST(nav_clamp_to_box_multitile_wardrobe) {
    // 1x2 Wardrobe occupying world tile origins (2304, 1120) .. (2304, 1152)
    double nx = 0, ny = 0;
    // Standing directly south at (2304, 1184): closest point is (2304, 1152), 1 tile north
    NavClampToBox(2304.0, 1184.0, 2304.0, 1120.0, 2304.0, 1152.0, nx, ny);
    ASSERT_INT_EQ((int)nx, 2304);
    ASSERT_INT_EQ((int)ny, 1152);
    // Standing directly east of lower tile at (2336, 1152): closest point is (2304, 1152), 1 tile west
    NavClampToBox(2336.0, 1152.0, 2304.0, 1120.0, 2304.0, 1152.0, nx, ny);
    ASSERT_INT_EQ((int)nx, 2304);
    ASSERT_INT_EQ((int)ny, 1152);
}

// ============================================================
// Tutorial Lookup & Formatting Tests (tutorial_data.h)
// ============================================================

TEST(tutorial_lookup_known_tids) {
    ASSERT_INT_EQ(g_tutorialKeyCount, 57);
    const TutorialKeyEntry* e0 = LookupTutorialKeys(0);
    ASSERT(e0 != NULL);
    ASSERT_STR_EQ(e0->titleKey, "L_TUTORIAL_PROJECTS");
    ASSERT_STR_EQ(e0->bodyKey, "L_TUTORIAL_DESC_PROJECTS");

    const TutorialKeyEntry* e2 = LookupTutorialKeys(2);
    ASSERT(e2 != NULL);
    ASSERT_STR_EQ(e2->titleKey, "L_TUTORIAL_EQUIPPING_ARTIFACTS");
    ASSERT_STR_EQ(e2->bodyKey, "L_TUTORIAL_DESC_EQUIPPING_ARTIFACTS");

    const TutorialKeyEntry* e4 = LookupTutorialKeys(4);
    ASSERT(e4 != NULL);
    ASSERT_STR_EQ(e4->titleKey, "L_TUTORIAL_EQUIPPING_SPELL_GEMS");
    ASSERT_STR_EQ(e4->bodyKey, "L_TUTORIAL_DESC_EQUIPPING_SPELL_GEMS");

    const TutorialKeyEntry* e9 = LookupTutorialKeys(9);
    ASSERT(e9 != NULL);
    ASSERT_STR_EQ(e9->titleKey, "L_TUTORIAL_CODEX");
    ASSERT_STR_EQ(e9->bodyKey, "L_TUTORIAL_DESC_CODEX");

    const TutorialKeyEntry* e51 = LookupTutorialKeys(51);
    ASSERT(e51 != NULL);
    ASSERT_STR_EQ(e51->titleKey, "L_TUTORIAL_PROPHECIES");
    ASSERT_STR_EQ(e51->bodyKey, "L_TUTORIAL_DESC_PROPHECIES");

    const TutorialKeyEntry* e58 = LookupTutorialKeys(58);
    ASSERT(e58 != NULL);
    ASSERT_STR_EQ(e58->titleKey, "L_TUTORIAL_CODEX2");
    ASSERT_STR_EQ(e58->bodyKey, "L_TUTORIAL_DESC_CODEX");

    const TutorialKeyEntry* e59 = LookupTutorialKeys(59);
    ASSERT(e59 != NULL);
    ASSERT_STR_EQ(e59->titleKey, "L_TUTORIAL_GAME_DIFFICULTY");
    ASSERT_STR_EQ(e59->bodyKey, "L_TUTORIAL_DESC_GAME_DIFFICULTY");
}

TEST(tutorial_lookup_invalid_tids) {
    ASSERT(LookupTutorialKeys(-1) == NULL);
    ASSERT(LookupTutorialKeys(11) == NULL);
    ASSERT(LookupTutorialKeys(15) == NULL);
    ASSERT(LookupTutorialKeys(17) == NULL);
    ASSERT(LookupTutorialKeys(60) == NULL);
    ASSERT(LookupTutorialKeys(999) == NULL);
}

TEST(tutorial_table_integrity) {
    for (int i = 0; i < g_tutorialKeyCount; i++) {
        ASSERT(g_tutorialKeys[i].titleKey != NULL);
        ASSERT(g_tutorialKeys[i].bodyKey != NULL);
        ASSERT(strncmp(g_tutorialKeys[i].titleKey, "L_TUTORIAL_", 11) == 0);
        ASSERT(strncmp(g_tutorialKeys[i].bodyKey, "L_TUTORIAL_DESC_", 16) == 0);
        // Ensure strictly increasing unique tids
        if (i > 0) {
            ASSERT(g_tutorialKeys[i].tid > g_tutorialKeys[i - 1].tid);
        }
        // Round-trip lookup
        ASSERT(LookupTutorialKeys(g_tutorialKeys[i].tid) == &g_tutorialKeys[i]);
    }
}

TEST(tutorial_split_paragraphs_literal_and_real) {
    auto p1 = SplitTutorialParagraphs("First para.\\n\\nSecond para.\\n\\nThird para.");
    ASSERT_INT_EQ((int)p1.size(), 3);
    ASSERT_STR_EQ(p1[0].c_str(), "First para.");
    ASSERT_STR_EQ(p1[1].c_str(), "Second para.");
    ASSERT_STR_EQ(p1[2].c_str(), "Third para.");

    auto p2 = SplitTutorialParagraphs("Line one\nline two\r\n\r\n  Second block.  \n\n");
    ASSERT_INT_EQ((int)p2.size(), 2);
    ASSERT_STR_EQ(p2[0].c_str(), "Line one\nline two");
    ASSERT_STR_EQ(p2[1].c_str(), "Second block.");

    auto p3 = SplitTutorialParagraphs("");
    ASSERT_INT_EQ((int)p3.size(), 0);
}

TEST(tutorial_format_body_and_recall) {
    std::vector<std::string> paras = {
        "You should equip one of your creatures with the Sword you just Forged.",
        "Press Q to open the menu."
    };
    std::string body = FormatTutorialBodyForSpeech(paras, true);
    ASSERT_STR_EQ(body.c_str(),
        "You should equip one of your creatures with the Sword you just Forged. "
        "Press Q to open the menu. Press E or Q to close.");

    std::string recall1 = FormatTutorialRecall("Equipping Artifacts", paras);
    ASSERT_STR_EQ(recall1.c_str(),
        "Tutorial: Equipping Artifacts. "
        "You should equip one of your creatures with the Sword you just Forged. "
        "Press Q to open the menu.");

    // Question mark in title must not gain a trailing period
    std::vector<std::string> single = { "Spell Gems let you cast spells." };
    std::string recall2 = FormatTutorialRecall("What Are Spell Gems?", single);
    ASSERT_STR_EQ(recall2.c_str(),
        "Tutorial: What Are Spell Gems? Spell Gems let you cast spells.");

    std::string emptyHeading = FormatTutorialHeading("");
    ASSERT_STR_EQ(emptyHeading.c_str(), "Tutorial");
}

TEST(tutorial_clean_tokens_in_real_text) {
    const char* raw =
        "You should equip one of your creatures with the [sword_1] Sword you just Forged.\\n\\n"
        "Press {KEYQ} to open the menu. Then, choose [menu_creatures] Creatures and select [menu_equipartifact] Equip Artifact.";
    auto rawParas = SplitTutorialParagraphs(raw);
    ASSERT_INT_EQ((int)rawParas.size(), 2);

    std::vector<std::string> cleaned;
    for (const auto& p : rawParas) {
        char b1[512], b2[512];
        CleanTextForSpeech(p.c_str(), b1, sizeof(b1));
        CleanKeyPlaceholders(b1, b2, sizeof(b2));
        cleaned.push_back(b2);
    }
    ASSERT_STR_EQ(cleaned[0].c_str(),
        "You should equip one of your creatures with the Sword you just Forged.");
    ASSERT_STR_EQ(cleaned[1].c_str(),
        "Press Q to open the menu. Then, choose Creatures and select Equip Artifact.");
}

// ============================================================
// God ID Lookup Tests (god_data.h — authoritative scr_GodName 0..30)
// ============================================================

TEST(god_id_known_mappings) {
    ASSERT_INT_EQ(GOD_COUNT, 31);
    ASSERT_STR_EQ(GetGodNameEnglish(0), "Surathli, Goddess of Light");
    ASSERT_STR_EQ(GetGodNameEnglish(1), "Erebyss, Goddess of Darkness");
    ASSERT_STR_EQ(GetGodNameEnglish(4), "Vulcanar, God of Fire");
    ASSERT_STR_EQ(GetGodNameEnglish(17), "Apocranox, God of the Hunt");
    ASSERT_STR_EQ(GetGodNameEnglish(20), "Aurum, God of Vanity");
    ASSERT_STR_EQ(GetGodNameEnglish(29), "Shallan, Goddess of Prophecy");
    ASSERT_STR_EQ(GetGodNameEnglish(30), "T'mere M'rgo, God of Fusion");
}

TEST(god_id_bounds_and_integrity) {
    ASSERT(GetGodNameEnglish(-1) == NULL);
    ASSERT(GetGodNameEnglish(31) == NULL);
    for (int i = 0; i < GOD_COUNT; i++) {
        ASSERT(kGodExtTags[i] != NULL);
        ASSERT(strncmp(kGodExtTags[i], "L_", 2) == 0);
        ASSERT(GetGodNameEnglish(i) != NULL);
        ASSERT(GetGodNameEnglish(i)[0] != '\0');
    }
}

// ============================================================
// Realm Selector & Temporary Realm Effects Tests (realm_format.h)
// ============================================================

TEST(realm_selector_slot_index_mapping) {
    // Page 1, normal multi-realm depth (oldAlts != -1): slot 1 = Random Realm (-1), slot 2 = alts[2]
    ASSERT_INT_EQ(ResolveRealmSelectorSlotIndex(1, 10, 1, 5), -1);
    ASSERT_INT_EQ(ResolveRealmSelectorSlotIndex(1, 10, 2, 5), 2);
    ASSERT_INT_EQ(ResolveRealmSelectorSlotIndex(1, 10, 10, 5), 10);
    // Page 2, normal multi-realm depth: slot 1 = alts[11], slot 3 = alts[13]
    ASSERT_INT_EQ(ResolveRealmSelectorSlotIndex(2, 10, 1, 5), 11);
    ASSERT_INT_EQ(ResolveRealmSelectorSlotIndex(2, 10, 3, 5), 13);
    // Forced story depth (oldAlts == -1): always displays alts[2]
    ASSERT_INT_EQ(ResolveRealmSelectorSlotIndex(1, 10, 1, -1), 2);
    // Invalid selection
    ASSERT_INT_EQ(ResolveRealmSelectorSlotIndex(1, 10, 0, 5), -2);
}

TEST(realm_selector_format_choices) {
    std::string randChoice = FormatRealmSelectorChoice(true, "", "", false, 1, 10, 1, 3, true);
    ASSERT_STR_EQ(randChoice.c_str(), "Page 1 of 3. Random Realm, free, 1 of 10");

    std::string normalChoice = FormatRealmSelectorChoice(
        false, "Cutthroat Jungle", "Gonfurian, God of Wrath", false, 2, 10, 1, 3, false);
    ASSERT_STR_EQ(normalChoice.c_str(), "Cutthroat Jungle, God: Gonfurian, God of Wrath, 2 of 10");

    std::string page2Choice = FormatRealmSelectorChoice(
        false, "Blood Grove", "Regalis, God of the Damned", false, 1, 8, 2, 3, true);
    ASSERT_STR_EQ(page2Choice.c_str(), "Page 2 of 3. Blood Grove, God: Regalis, God of the Damned, 1 of 8");

    std::string storyChoice = FormatRealmSelectorChoice(
        false, "Sanctum Umbra", "Erebyss, Goddess of Darkness", true, 1, 1, 1, 1, false);
    ASSERT_STR_EQ(storyChoice.c_str(), "Sanctum Umbra, God: Erebyss, Goddess of Darkness, free, 1 of 1");
}

TEST(realm_selector_visible_property_count) {
    // At instability == 0, ZERO pre-rolled telerealmprops are shown or applied
    ASSERT_INT_EQ(CountVisibleTeleporterRealmProperties(5, 0), 0);
    ASSERT_INT_EQ(CountVisibleTeleporterRealmProperties(5, -1), 0);
    // At instability 1..5, cap at min(totalRolled, instability)
    ASSERT_INT_EQ(CountVisibleTeleporterRealmProperties(5, 1), 1);
    ASSERT_INT_EQ(CountVisibleTeleporterRealmProperties(5, 3), 3);
    ASSERT_INT_EQ(CountVisibleTeleporterRealmProperties(5, 5), 5);
    ASSERT_INT_EQ(CountVisibleTeleporterRealmProperties(3, 5), 3);
    // Empty pool
    ASSERT_INT_EQ(CountVisibleTeleporterRealmProperties(0, 3), 0);
}

TEST(realm_effects_empty_and_single) {
    std::vector<std::string> empty;
    auto g0 = GroupRealmEffects(empty);
    ASSERT(g0.empty());
    std::string s0 = FormatActiveRealmEffects(g0);
    ASSERT_STR_EQ(s0.c_str(), "No active temporary realm effects.");

    std::vector<std::string> one = { "+10% Health" };
    auto g1 = GroupRealmEffects(one);
    ASSERT_INT_EQ((int)g1.size(), 1);
    std::string s1 = FormatActiveRealmEffects(g1);
    ASSERT_STR_EQ(s1.c_str(), "1 active realm effect: +10% Health.");
}

TEST(realm_effects_grouped_stacks_preserve_order) {
    std::vector<std::string> raw = {
        "+10% Health",
        "",
        "Next battle, your creatures always deal critical damage",
        "+10% Health",
        "-5% Attack (Enemies)",
        "+10% Health"
    };
    auto grouped = GroupRealmEffects(raw);
    ASSERT_INT_EQ((int)grouped.size(), 3);
    ASSERT_STR_EQ(grouped[0].first.c_str(), "+10% Health");
    ASSERT_INT_EQ(grouped[0].second, 3);
    ASSERT_STR_EQ(grouped[1].first.c_str(), "Next battle, your creatures always deal critical damage");
    ASSERT_INT_EQ(grouped[1].second, 1);
    ASSERT_STR_EQ(grouped[2].first.c_str(), "-5% Attack (Enemies)");
    ASSERT_INT_EQ(grouped[2].second, 1);

    std::string formatted = FormatActiveRealmEffects(grouped);
    ASSERT_STR_EQ(formatted.c_str(),
        "3 active realm effects: +10% Health x3. Next battle, your creatures always deal critical damage. -5% Attack (Enemies).");
}

TEST(realm_effects_detailed_descriptions_and_duration) {
    ASSERT(IsConditionRealmBoostId(24));
    ASSERT(IsConditionRealmBoostId(25));
    ASSERT(IsConditionRealmBoostId(26));
    ASSERT(!IsConditionRealmBoostId(1));
    ASSERT(IsNextBattleBoostText("Next battle, your creatures always deal critical damage"));
    ASSERT(IsNextBattleBoostText("Next non-boss battle, a random enemy is killed"));
    ASSERT(!IsNextBattleBoostText("Berserk"));

    std::vector<RealmEffectEntry> entries = {
        { "Berserk", "Berserk creatures deal 50% more damage.", false },
        { "Next battle, your creatures always deal critical damage", "", true },
        { "Berserk", "Berserk creatures deal 50% more damage.", false },
        { "+10% Health", "", false }
    };
    auto g = GroupRealmEffectEntries(entries);
    ASSERT_INT_EQ((int)g.size(), 3);
    ASSERT_INT_EQ(g[0].count, 2);
    std::string out = FormatActiveRealmEffectsDetailed(g);
    ASSERT_STR_EQ(out.c_str(),
        "3 active realm effects: Berserk x2 (rest of this realm): Berserk creatures deal 50% more damage. "
        "Next battle, your creatures always deal critical damage. +10% Health (rest of this realm).");
}

TEST(creature_personality_formatting) {
    std::string p1 = FormatCreaturePersonality("Brave", "Attack", "Defense");
    ASSERT_STR_EQ(p1.c_str(),
        "Personality: Brave (increases Attack growth to 40%, decreases Defense growth to 20%)");
    std::string p2 = FormatCreaturePersonality("Analytical", "Intelligence", "Health");
    ASSERT_STR_EQ(p2.c_str(),
        "Personality: Analytical (increases Intelligence growth to 40%, decreases Health growth to 20%)");
    std::string p3 = FormatCreaturePersonality("Neutral", "", "");
    ASSERT_STR_EQ(p3.c_str(),
        "Personality: Neutral (balanced, 30% growth to all stats)");
    std::string p4 = FormatCreaturePersonality("", "Attack", "Defense");
    ASSERT_STR_EQ(p4.c_str(), "");
}

TEST(guild_reputation_panel_formatting) {
    long long reps[5] = { 0, 1250, 3000, 999, 5042 };
    std::string out = FormatGuildReputationPanel("Guild Reputation", reps);
    ASSERT_STR_EQ(out.c_str(),
        "Guild Reputation. Chaos Rank 0, 0 / 1000. Death Rank 1, 250 / 1000. "
        "Life Rank 3, 0 / 1000. Nature Rank 0, 999 / 1000. Sorcery Rank 5, 42 / 1000.");
}

TEST(achievement_summary_and_entry_formatting) {
    std::string s1 = FormatAchievementSummaryPanel("Achievements", 8, 1000, 15, 2500, false, true);
    ASSERT_STR_EQ(s1.c_str(),
        "Achievements. 8 of 1000 (0%). Achievement Points: 15 of 2500 (0%), Piety Bonus: +1.5%.");
    std::string s2 = FormatAchievementSummaryPanel("View All", 50, 100, 200, 1000, false, true);
    ASSERT_STR_EQ(s2.c_str(),
        "View All. 50 of 100 (50%). Achievement Points: 200 of 1000 (20%), Piety Bonus: +20%.");
    std::string s3 = FormatAchievementSummaryPanel("Recent", 8, 0, 0, 0, true, false);
    ASSERT_STR_EQ(s3.c_str(), "Recent. 8 earned.");
    std::string s4 = FormatAchievementSummaryPanel("Recent", 0, 0, 0, 0, true, false);
    ASSERT_STR_EQ(s4.c_str(), "Recent. None earned yet.");

    std::string e1 = FormatAchievementEntry("Beautiful Backdrop I", "Obtain 2 background for your castle.", 1, 2, 2, true);
    ASSERT_STR_EQ(e1.c_str(), "Beautiful Backdrop I, Completed, 1 point. Obtain 2 background for your castle.");
    std::string e2 = FormatAchievementEntry("Monster Hunter I", "Defeat 10 creatures.", 2, 3, 10, false);
    ASSERT_STR_EQ(e2.c_str(), "Monster Hunter I, 3 of 10, 2 points. Defeat 10 creatures.");
    std::string e3 = FormatAchievementEntry("Secret", "Find the secret", 5, 0, 1, false);
    ASSERT_STR_EQ(e3.c_str(), "Secret, Not completed, 5 points. Find the secret.");
}

TEST(mastery_rank_formatting) {
    std::string m1 = FormatMasteryRankText("Unicorn", 1);
    ASSERT_STR_EQ(m1.c_str(), "Unicorn, Mastery Rank 1, 1 kill.");
    std::string m2 = FormatMasteryRankText("Unicorn", 14);
    ASSERT_STR_EQ(m2.c_str(), "Unicorn, Mastery Rank 2, 14 kills.");
    std::string m3 = FormatMasteryRankText("Unicorn", 42);
    ASSERT_STR_EQ(m3.c_str(), "Unicorn, Mastery Rank 5, 42 kills.");
    std::string m4 = FormatMasteryRankText("Unicorn", 50);
    ASSERT_STR_EQ(m4.c_str(), "Unicorn, Mastered, 50 kills.");
}

TEST(play_time_without_seconds) {
    std::string t1 = FormatPlayTimeWithoutSeconds("2:35:23");
    std::string t2 = FormatPlayTimeWithoutSeconds("1:01:09");
    std::string t3 = FormatPlayTimeWithoutSeconds("0:05:12");
    std::string t4 = FormatPlayTimeWithoutSeconds("0:00:42");
    std::string t5 = FormatPlayTimeWithoutSeconds("5:00:00");
    ASSERT_STR_EQ(t1.c_str(), "2 hours 35 minutes");
    ASSERT_STR_EQ(t2.c_str(), "1 hour 1 minute");
    ASSERT_STR_EQ(t3.c_str(), "5 minutes");
    ASSERT_STR_EQ(t4.c_str(), "less than 1 minute");
    ASSERT_STR_EQ(t5.c_str(), "5 hours");
}

TEST(shop_item_readout_formatting) {
    std::string s1 = FormatShopItemReadout("Eft Howler", "10", "Emblems of Apocranox",
        "This is Mana for Eft Howler.", "Trait: Howl: Increases Attack.");
    ASSERT_STR_EQ(s1.c_str(),
        "Eft Howler. Cost: 10 Emblems of Apocranox. This is Mana for Eft Howler. Trait: Howl: Increases Attack.");
    std::string s2 = FormatShopItemReadout("Gift", "0", "Emblems", "A free gift.", "");
    ASSERT_STR_EQ(s2.c_str(), "Gift. Free. A free gift.");
}

TEST(notebook_line_formatting) {
    std::string n1 = FormatNotebookLine("", true, 1, 20, 1, 5);
    std::string n2 = FormatNotebookLine("", false, 2, 20, 1, 5);
    std::string n3 = FormatNotebookLine("Remember to farm Brimstone", false, 3, 20, 2, 5);
    ASSERT_STR_EQ(n1.c_str(), "Blank. Press E to write. Line 1 of 20, page 1 of 5");
    ASSERT_STR_EQ(n2.c_str(), "Blank. Line 2 of 20, page 1 of 5");
    ASSERT_STR_EQ(n3.c_str(), "Remember to farm Brimstone. Line 3 of 20, page 2 of 5");
}

TEST(compass_dir_step_distance) {
    ASSERT_INT_EQ(CompassDirStepDistance("north", "north"), 0);
    ASSERT_INT_EQ(CompassDirStepDistance("west", "northwest"), 1);
    ASSERT_INT_EQ(CompassDirStepDistance("north", "northwest"), 1);
    ASSERT_INT_EQ(CompassDirStepDistance("west", "north"), 2);
    ASSERT_INT_EQ(CompassDirStepDistance("east", "west"), 4);
    ASSERT_INT_EQ(CompassDirStepDistance("here", "north"), -1);
}

TEST(creature_personality_strips_arrow_words) {
    std::string p = FormatCreaturePersonality("Careful", "Intelligence increased", "Attack decreased");
    ASSERT_STR_EQ(p.c_str(),
        "Personality: Careful (increases Intelligence growth to 40%, decreases Attack growth to 20%)");
}

TEST(clean_text_and_placeholder_polish) {
    char buf[256], out[256];
    CleanTextForSpeech("Properties:\nnone", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Properties: none");
    CleanTextForSpeech("[#FF0033]Burning[c_white]\n[font_14](Cataclysm)", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Burning (Cataclysm)");
    CleanTextForSpeech(":\nYes, this is the right place!", buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "Yes, this is the right place!");
    CleanKeyPlaceholders("This trait does not stack.. Health 30", out, sizeof(out));
    ASSERT_STR_EQ(out, "This trait does not stack. Health 30");
    CleanKeyPlaceholders("deals damage with attacks or spells.Socket an Artifact's Trick Slot", out, sizeof(out));
    ASSERT_STR_EQ(out, "deals damage with attacks or spells. Socket an Artifact's Trick Slot");
}

TEST(options_on_off_and_inverted_toggles) {
    std::string s1 = FormatOptionOnOff(1.0, false, "ON", "OFF");
    std::string s2 = FormatOptionOnOff(0.0, false, "ON", "OFF");
    // Inverted toggles: bgaudio (Mute In Background) & disable_gamepads (Gamepad Support)
    std::string s3 = FormatOptionOnOff(1.0, true, "ON", "OFF");
    std::string s4 = FormatOptionOnOff(0.0, true, "ON", "OFF");
    // Non-English labels preserved verbatim
    std::string s5 = FormatOptionOnOff(1.0, false, "AN", "AUS");
    std::string s6 = FormatOptionOnOff(0.0, false, "AN", "AUS");
    ASSERT_STR_EQ(s1.c_str(), "On");
    ASSERT_STR_EQ(s2.c_str(), "Off");
    ASSERT_STR_EQ(s3.c_str(), "Off");
    ASSERT_STR_EQ(s4.c_str(), "On");
    ASSERT_STR_EQ(s5.c_str(), "AN");
    ASSERT_STR_EQ(s6.c_str(), "AUS");
}

TEST(options_percent_zoom_and_difficulty) {
    std::string v0   = FormatOptionPercent(0.0, false);
    std::string v80  = FormatOptionPercent(80.0, false);
    std::string v100 = FormatOptionPercent(100.0, false);
    std::string vf1  = FormatOptionPercent(0.75, true);
    std::string vf2  = FormatOptionPercent(1.25, true);
    std::string vneg = FormatOptionPercent(-5.0, false);
    ASSERT_STR_EQ(v0.c_str(),   "0%");
    ASSERT_STR_EQ(v80.c_str(),  "80%");
    ASSERT_STR_EQ(v100.c_str(), "100%");
    ASSERT_STR_EQ(vf1.c_str(),  "75%");
    ASSERT_STR_EQ(vf2.c_str(),  "125%");
    ASSERT_STR_EQ(vneg.c_str(), "0%");

    std::string z1 = FormatOptionZoom(1.0);
    std::string z2 = FormatOptionZoom(2.0);
    std::string z3 = FormatOptionZoom(1.5);
    std::string z0 = FormatOptionZoom(0.0);
    ASSERT_STR_EQ(z1.c_str(), "1x");
    ASSERT_STR_EQ(z2.c_str(), "2x");
    ASSERT_STR_EQ(z3.c_str(), "1.5x");
    ASSERT_STR_EQ(z0.c_str(), "");

    std::string d1 = FormatOptionDifficulty(1.0);
    std::string d9 = FormatOptionDifficulty(9.0);
    ASSERT_STR_EQ(d1.c_str(), "1");
    ASSERT_STR_EQ(d9.c_str(), "9");
}

TEST(options_enum_key_mappings) {
    // Display -> Colorblind/Effects (0..11)
    ASSERT_STR_EQ(OptionScreenEffectKey(0).lczKey,   "L_OPT_NOEFFECTS");
    ASSERT_STR_EQ(OptionScreenEffectKey(0).fallback, "No Effects");
    ASSERT_STR_EQ(OptionScreenEffectKey(1).fallback, "Protanopia");
    ASSERT_STR_EQ(OptionScreenEffectKey(11).fallback,"Inversion OW/UI");
    ASSERT_STR_EQ(OptionScreenEffectKey(12).fallback,"");

    // Audio -> Chiptune Music
    ASSERT_STR_EQ(OptionChiptuneKey(0).fallback, "Random");
    ASSERT_STR_EQ(OptionChiptuneKey(1).fallback, "Always");
    ASSERT_STR_EQ(OptionChiptuneKey(2).fallback, "Never");

    // Battle Text -> All/Nothing/Allies/Enemies
    ASSERT_STR_EQ(OptionBattleTextKey(0).fallback, "All");
    ASSERT_STR_EQ(OptionBattleTextKey(1).fallback, "Nothing");
    ASSERT_STR_EQ(OptionBattleTextKey(2).fallback, "Allies");
    ASSERT_STR_EQ(OptionBattleTextKey(3).fallback, "Enemies");
    ASSERT_STR_EQ(OptionBattleTextKey(4).fallback, "");

    // Gameplay -> Turbo Mode & Loot Filter
    ASSERT_STR_EQ(OptionTurboModeKey(0).fallback, "Off");
    ASSERT_STR_EQ(OptionTurboModeKey(1).fallback, "Turbo");
    ASSERT_STR_EQ(OptionTurboModeKey(2).fallback, "Ultra");
    ASSERT_STR_EQ(OptionLootFilterKey(0).fallback, "Nothing");
    ASSERT_STR_EQ(OptionLootFilterKey(1).fallback, "Normal");
    ASSERT_STR_EQ(OptionLootFilterKey(2).fallback, "Strict");

    // Controls (Mobile) -> Touch Color & Directional Pad
    ASSERT_STR_EQ(OptionTouchColorKey(0).fallback, "Light");
    ASSERT_STR_EQ(OptionTouchColorKey(1).fallback, "Dark");
    ASSERT_STR_EQ(OptionDpadModeKey(0).fallback, "Nowhere");
    ASSERT_STR_EQ(OptionDpadModeKey(1).fallback, "Everywhere");
    ASSERT_STR_EQ(OptionDpadModeKey(2).fallback, "Only Menus");
}

TEST(options_scr_key_formatting) {
    std::string k1 = FormatScrKeyString("[key_e]");
    std::string k2 = FormatScrKeyString("[key_0]");
    std::string k3 = FormatScrKeyString("[key_enter]");
    std::string k4 = FormatScrKeyString("[key_down_arrow]");
    std::string k5 = FormatScrKeyString("[key_ctrl]");
    std::string k6 = FormatScrKeyString("[key_sqbracketL]");
    std::string k7 = FormatScrKeyString("Space");
    std::string k8 = FormatScrKeyString("F12");
    std::string k9 = FormatScrKeyString("[key_apos_tilde]");
    ASSERT_STR_EQ(k1.c_str(), "E");
    ASSERT_STR_EQ(k2.c_str(), "0");
    ASSERT_STR_EQ(k3.c_str(), "Enter");
    ASSERT_STR_EQ(k4.c_str(), "Down Arrow");
    ASSERT_STR_EQ(k5.c_str(), "Control");
    ASSERT_STR_EQ(k6.c_str(), "Left Bracket");
    ASSERT_STR_EQ(k7.c_str(), "Space");
    ASSERT_STR_EQ(k8.c_str(), "F12");
    ASSERT_STR_EQ(k9.c_str(), "Tilde");
}

TEST(options_descriptions_and_difficulty_subst) {
    // Spot-check all 5 Options states
    ASSERT_STR_EQ(OptionDescKey(16, 1, 5).lczKey,  "L_MENU_DESC_ZOOM");
    ASSERT_STR_EQ(OptionDescKey(16, 3, 5).lczKey,  "L_MENU_DESC_LANGUAGE");
    ASSERT_STR_EQ(OptionDescKey(17, 1, 8).lczKey,  "L_MENU_DESC_MUSICVOLUME");
    ASSERT_STR_EQ(OptionDescKey(17, 8, 8).lczKey,  "L_MENU_DESC_BACKGROUNDAUDIO");
    ASSERT_STR_EQ(OptionDescKey(27, 1, 12).lczKey, "L_MENU_DESC_BTEXT_BUFFS");
    ASSERT_STR_EQ(OptionDescKey(27, 12, 12).lczKey,"L_MENU_DESC_BTEXT_TRAITS");
    ASSERT_STR_EQ(OptionDescKey(18, 2, 16).lczKey, "L_MENU_DESC_TURBOMODE");
    ASSERT_STR_EQ(OptionDescKey(18, 16, 16).lczKey,"L_MENU_DESC_DIFFICULTY");
    ASSERT_STR_EQ(OptionDescKey(19, 1, 9).lczKey,  "L_MENU_DESC_REBIND");
    ASSERT_STR_EQ(OptionDescKey(19, 8, 9).lczKey,  "L_HK_MENU_DESC");
    ASSERT_STR_EQ(OptionDescKey(19, 9, 9).lczKey,  "L_MENU_DESC_DISABLE_GAMEPADS");
    ASSERT_STR_EQ(OptionDescKey(19, 21, 21).lczKey,"L_MENU_DESC_JOYSTICK_CONTEXT");

    std::string diffDesc = FormatDifficultyDesc(
        "At your highest Realm Depth {1}, enemies at this difficulty rate will be level {2}.",
        42, 185);
    ASSERT_STR_EQ(diffDesc.c_str(),
        "At your highest Realm Depth 42, enemies at this difficulty rate will be level 185.");
}

TEST(advanced_options_mapping_and_descriptions) {
    // Non-sequential global.mode[] indices verified from obj_advancedoptions_Draw_64
    ASSERT_INT_EQ(AdvOptionModeIndex(1), 4); // Skip Story Mode
    ASSERT_INT_EQ(AdvOptionModeIndex(2), 0); // Difficulty
    ASSERT_INT_EQ(AdvOptionModeIndex(3), 3); // Calm Mode
    ASSERT_INT_EQ(AdvOptionModeIndex(4), 6); // Royal Mode
    ASSERT_INT_EQ(AdvOptionModeIndex(5), 1); // Ironman Mode
    ASSERT_INT_EQ(AdvOptionModeIndex(6), 5); // Random Creatures
    ASSERT_INT_EQ(AdvOptionModeIndex(7), 7); // Random Start
    ASSERT_INT_EQ(AdvOptionModeIndex(8), 2); // Sandbox Mode
    ASSERT_INT_EQ(AdvOptionModeIndex(9), -1);

    // Difficulty 3-way enum
    ASSERT_STR_EQ(AdvOptionDifficultyKey(0).fallback, "Relaxed");
    ASSERT_STR_EQ(AdvOptionDifficultyKey(1).fallback, "Normal");
    ASSERT_STR_EQ(AdvOptionDifficultyKey(2).fallback, "Ruthless");

    // Descriptions + Steam achievement warnings (only Skip Story and Sandbox)
    ASSERT_STR_EQ(AdvOptionDescInfo(1).lczKey, "L_MODE_SKIP_STORY_DESC");
    ASSERT(AdvOptionDescInfo(1).hasAchievementWarning);
    ASSERT_STR_EQ(AdvOptionDescInfo(2).lczKey, "L_MODE_DIFFICULTY_DESC");
    ASSERT(!AdvOptionDescInfo(2).hasAchievementWarning);
    ASSERT_STR_EQ(AdvOptionDescInfo(8).lczKey, "L_MODE_SANDBOX_DESC");
    ASSERT(AdvOptionDescInfo(8).hasAchievementWarning);
}

TEST(victory_screen_number_and_summary_formatting) {
    std::string n1 = FormatRewardNumber("32.0000");
    std::string n2 = FormatRewardNumber("000106");
    std::string n3 = FormatRewardNumber("12345678901234567890");
    std::string n4 = FormatRewardNumber("-5");
    ASSERT_STR_EQ(n1.c_str(), "32");
    ASSERT_STR_EQ(n2.c_str(), "106");
    ASSERT_STR_EQ(n3.c_str(), "12345678901234567890");
    ASSERT_STR_EQ(n4.c_str(), "0");
    ASSERT(IsNonZeroReward(n1));
    ASSERT(!IsNonZeroReward(n4));

    std::vector<VictoryCreatureInfo> crits = {
        { "Unicorn Vivifier", 4, 4, "32", "45", "120" },
        { "Firestarter",      3, 3, "32", "10", "80"  },
    };
    std::vector<VictoryResourceGain> res = {
        { "Brimstone", "45",  "1245" },
        { "Crystal",   "0",   "890"  },
        { "Power",     "18",  "318"  },
    };
    std::string sum = FormatVictorySummary(crits, res, false);
    ASSERT_STR_EQ(sum.c_str(),
        "Victory! Experience: 32 each. Resources: Brimstone +45, Power +18. Press E to apply, or Up and Down to review.");

    // After applying with a level up
    crits[0].curLvl = 5;
    crits[1].expGain = "48";
    std::string sumApplied = FormatVictorySummary(crits, res, true);
    ASSERT_STR_EQ(sumApplied.c_str(),
        "Rewards applied. Level up: Unicorn Vivifier reached level 5. Experience: 32 to 48. Resources: Brimstone +45, Power +18. Press E to continue.");

    std::string alert = FormatVictoryLevelUpAlert(crits);
    ASSERT_STR_EQ(alert.c_str(), "Level up! Unicorn Vivifier reached level 5. Press E to continue.");
}

TEST(victory_screen_creature_and_resource_rows) {
    VictoryCreatureInfo c1 = { "Unicorn Vivifier", 4, 4, "32", "45", "120" };
    VictoryCreatureInfo c2 = { "Unicorn Vivifier", 4, 5, "32", "12", "150" };
    std::string r1 = FormatVictoryCreatureRow(c1);
    std::string r2 = FormatVictoryCreatureRow(c2);
    ASSERT_STR_EQ(r1.c_str(), "Unicorn Vivifier: Level 4, +32 experience, 45 of 120 to next level");
    ASSERT_STR_EQ(r2.c_str(), "Unicorn Vivifier: Level 5, leveled up from 4, +32 experience, 12 of 150 to next level");

    VictoryResourceGain g1 = { "Brimstone", "45", "1245" };
    VictoryResourceGain g2 = { "Crystal",   "0",  "890"  };
    std::string rg1 = FormatVictoryResourceRow(g1);
    std::string rg2 = FormatVictoryResourceRow(g2);
    ASSERT_STR_EQ(rg1.c_str(), "Brimstone: +45, total 1245");
    ASSERT_STR_EQ(rg2.c_str(), "Crystal: total 890");
}

TEST(title_menu_state_mapping_and_slot_labels) {
    // State 0: main title menu
    TitleMenuStateInfo s0 = GetTitleMenuStateInfo(0);
    ASSERT_STR_EQ(s0.selVar, "menuSelected");
    ASSERT_STR_EQ(s0.textVar, "menuText");
    ASSERT(!s0.isSaveSlotList);
    ASSERT(!s0.isDigitEditor);

    // State 3: New Game -> Choose Save Slot
    TitleMenuStateInfo s3 = GetTitleMenuStateInfo(3);
    ASSERT_STR_EQ(s3.selVar, "menuSelected3");
    ASSERT_STR_EQ(s3.textVar, "menuText3");
    ASSERT_STR_EQ(s3.promptLczKey, "L_TITLEMENU_CHOOSE_SLOT");
    ASSERT(s3.isSaveSlotList);

    // State 1: Overwrite confirm
    TitleMenuStateInfo s1 = GetTitleMenuStateInfo(1);
    ASSERT_STR_EQ(s1.selVar, "menuSelected2");
    ASSERT_STR_EQ(s1.textVar, "menuText2");
    ASSERT_STR_EQ(s1.promptLczKey, "L_TITLEMENU_OVERWRITE");
    ASSERT(!s1.isSaveSlotList);

    // State 6: Continue -> Choose Save Slot
    TitleMenuStateInfo s6 = GetTitleMenuStateInfo(6);
    ASSERT_STR_EQ(s6.selVar, "menuSelected3");
    ASSERT_STR_EQ(s6.textVar, "menuText3");
    ASSERT_STR_EQ(s6.promptLczKey, "L_TITLEMENU_CHOOSE_SLOT2");
    ASSERT(s6.isSaveSlotList);

    // State 10 (Cloud Storage), 13 (Cloud ID digits), 19 (Cloud Import), 17 (wait info)
    ASSERT_STR_EQ(GetTitleMenuStateInfo(10).selVar, "menuSelected8");
    ASSERT(GetTitleMenuStateInfo(13).isDigitEditor);
    ASSERT_STR_EQ(GetTitleMenuStateInfo(19).textVar, "menuTextCloudImport");
    ASSERT_STR_EQ(GetTitleMenuStateInfo(17).selVar, "");

    // Save slot label formatting
    std::string sl1 = FormatTitleSaveSlotLabel(1, "(Unused Save Slot)");
    std::string sl2 = FormatTitleSaveSlotLabel(2, "Destranis - Animator (2:35:23)");
    std::string sl3 = FormatTitleSaveSlotLabel(3, "Slot 3: Already Prefixed");
    std::string sl4 = FormatTitleSaveSlotLabel(4, "   ");
    ASSERT_STR_EQ(sl1.c_str(), "Slot 1: (Unused Save Slot)");
    ASSERT_STR_EQ(sl2.c_str(), "Slot 2: Destranis - Animator (2:35:23)");
    ASSERT_STR_EQ(sl3.c_str(), "Slot 3: Already Prefixed");
    ASSERT_STR_EQ(sl4.c_str(), "Slot 4");
}

TEST(credits_screen_summary_and_sections) {
    CreditsLabels emptyLbl;
    auto rows = FormatCreditsSectionRows(emptyLbl);
    ASSERT_INT_EQ((int)rows.size(), 5);
    ASSERT_STR_EQ(rows[0].c_str(), "Designer/Programmer: Zack Bertok");
    ASSERT_STR_EQ(rows[1].c_str(), "Graphics: Nieve Frost, Oray Studios, Erin Maxson, JC Malapit, Rachel Briggs");
    ASSERT_STR_EQ(rows[2].c_str(), "Music/SFX: Joshua Queen");
    ASSERT_STR_EQ(rows[3].c_str(), "Creature Lore: Mario Diaz de Cerio, Sergio Cardona Munoz");
    ASSERT_STR_EQ(rows[4].c_str(), "Visit us at thylacinestudios.com!");

    std::string sum = FormatCreditsSummary(emptyLbl);
    ASSERT_STR_EQ(sum.c_str(),
        "Credits. Designer/Programmer: Zack Bertok. "
        "Graphics: Nieve Frost, Oray Studios, Erin Maxson, JC Malapit, Rachel Briggs. "
        "Music/SFX: Joshua Queen. "
        "Creature Lore: Mario Diaz de Cerio, Sergio Cardona Munoz. "
        "Visit us at thylacinestudios.com! "
        "Press E or Q to return, or Up and Down to review by section.");

    CreditsLabels deLbl = { "Designer/Programmierer", "Grafik", "Musik/SFX", "Kreaturenkunde", "Besucht uns auf thylacinestudios.com!" };
    auto deRows = FormatCreditsSectionRows(deLbl);
    ASSERT_STR_EQ(deRows[0].c_str(), "Designer/Programmierer: Zack Bertok");
    ASSERT_STR_EQ(deRows[4].c_str(), "Besucht uns auf thylacinestudios.com!");
}

TEST(splash_screen_ready_and_full_controls) {
    // English default (empty lcz fallback)
    std::string rEn = FormatSplashReadySummary("");
    ASSERT_STR_EQ(rEn.c_str(),
        "Loading complete. Welcome to Siralim Ultimate! Press E to continue. Press Down to read controls.");

    // Full controls flattens single newlines cleanly
    std::string fullEn = FormatSplashFullControls("");
    ASSERT(fullEn.find("Controls: Movement - WASD or Arrow Keys, Menu/Cancel - Q, Confirm Selection - E, Toggle Options - F.") != std::string::npos);
    ASSERT(fullEn.find("Press E to continue.") != std::string::npos);

    // Localized German L_INFO_CONTROLS
    std::string deRaw =
        "Willkommen bei Siralim Ultimate!\\n\\n"
        "Steuerung:\\nBewegung - WASD oder Pfeiltasten\\n\\n"
        "Du kannst diese Tastenbelegungen aendern.\\n\\n"
        "Controller werden ebenfalls unterstuetzt.\\n\\n"
        "Druecke E, um fortzufahren.\\n\\n"
        "Tritt unserer Community bei: discord.gg/thylacinestudios";
    std::string rDe = FormatSplashReadySummary(deRaw);
    ASSERT_STR_EQ(rDe.c_str(),
        "Loading complete. Willkommen bei Siralim Ultimate! Druecke E, um fortzufahren. Press Down to read controls.");
}

TEST(gate_of_the_gods_and_fame_formatting) {
    std::string gh = FormatGateGodHeader(7);
    ASSERT_STR_EQ(gh.c_str(), "Gate of the Gods. Select a God to summon and fight. Keys: 7.");

    std::string ge1 = FormatGateGodEntry("Surathli, Goddess of Light", "Light's Blessing: Heals allies.", 1, 3, true);
    ASSERT_STR_EQ(ge1.c_str(), "Page 1 of 3. Surathli, Goddess of Light. Light's Blessing: Heals allies.");
    std::string ge2 = FormatGateGodEntry("Erebyss", "", 1, 3, false);
    ASSERT_STR_EQ(ge2.c_str(), "Erebyss");

    std::string dh = FormatGateDifficultyHeader("Surathli", 12);
    ASSERT(dh.find("Select a difficulty level for Surathli.") != std::string::npos);
    ASSERT(dh.find("Maximum difficulty: 12.") != std::string::npos);

    std::string dd = FormatGateDifficultyDigit(10, 350, 2, 0);
    ASSERT_STR_EQ(dd.c_str(), "Difficulty 10, enemy level 350, Digit 2: 0");

    std::string f1 = FormatFameSummary(4, "250.0000", false, false);
    std::string f2 = FormatFameSummary(5, "250", true, true);
    std::string f3 = FormatFameSummary(4, "120", true, false);
    ASSERT_STR_EQ(f1.c_str(), "Fame. Current Fame Rank: 4. Fame Earned: 250. Press E to apply.");
    ASSERT_STR_EQ(f2.c_str(), "Fame Rank increased to 5! Press E to continue.");
    ASSERT_STR_EQ(f3.c_str(), "Fame applied. Current Fame Rank: 4. Press E to continue.");
}

TEST(minigames_keno_scratch_board_slots) {
    // Keno cell & result
    std::string kc1 = FormatKenoCell(2, 5, "Unicorn Vivifier", false, false, 14);
    std::string kc2 = FormatKenoCell(2, 5, "Unicorn Vivifier", true, true, 0);
    ASSERT_STR_EQ(kc1.c_str(), "Unicorn Vivifier, Row 2, Column 5. 14 choices remaining.");
    ASSERT_STR_EQ(kc2.c_str(), "Unicorn Vivifier, Row 2, Column 5, selected, winning match");

    std::string krWin  = FormatKenoResult(6, 500, 2);
    std::string krLose = FormatKenoResult(1, 0, 0);
    ASSERT_STR_EQ(krWin.c_str(), "Keno complete. 6 matches! You won 500 Notoriety and 2 treasure chests. Press E to collect your winnings.");
    ASSERT_STR_EQ(krLose.c_str(), "Keno complete. 1 match. Better luck next time! Press E to exit.");

    // Scratch Card
    std::string sc1 = FormatScratchCardCell(1, 3, false, 0, 5);
    std::string sc2 = FormatScratchCardCell(1, 3, true, 250, 4);
    ASSERT_STR_EQ(sc1.c_str(), "Row 1, Column 3, unscratched. 5 choices left.");
    ASSERT_STR_EQ(sc2.c_str(), "Row 1, Column 3, scratched: 250. 4 choices left.");

    // Board Game
    std::string bg1 = FormatBoardGameStatus(1, 5, false, false, 0);
    std::string bg2 = FormatBoardGameStatus(1, 5, true, false, 0);
    std::string bg3 = FormatBoardGameStatus(1, 4, false, true, 6);
    ASSERT_STR_EQ(bg1.c_str(), "Space 1 of 24. 5 turns remaining. Press E to roll.");
    ASSERT_STR_EQ(bg2.c_str(), "Rolling die. Press E to throw.");
    ASSERT_STR_EQ(bg3.c_str(), "You rolled a 6!");

    // Slot Machine
    std::string sm1 = FormatSlotMachineStatus(3, false, false);
    std::string sm2 = FormatSlotMachineStatus(3, true, false);
    std::string sm3 = FormatSlotMachineStatus(2, false, true);
    std::string sm4 = FormatSlotMachineStatus(0, false, false);
    ASSERT_STR_EQ(sm1.c_str(), "You have 3 spins remaining. Press E to spin.");
    ASSERT_STR_EQ(sm2.c_str(), "Spinning.");
    ASSERT_STR_EQ(sm3.c_str(), "No match. You have 2 spins remaining. Press E to spin.");
    ASSERT_STR_EQ(sm4.c_str(), "Out of spins.");
}

TEST(batch2_battle_turbo_and_party_summary) {
    std::string t0 = FormatBattleTurboModeName(0);
    std::string t1 = FormatBattleTurboModeName(1);
    std::string t2 = FormatBattleTurboModeName(2);
    std::string c1 = FormatBattleTurboModeChange(1);
    std::string c2 = FormatBattleTurboModeChange(2, "Ultra");
    ASSERT_STR_EQ(t0.c_str(), "Off");
    ASSERT_STR_EQ(t1.c_str(), "Turbo");
    ASSERT_STR_EQ(t2.c_str(), "Ultra");
    ASSERT_STR_EQ(c1.c_str(), "Turbo Mode: Turbo");
    ASSERT_STR_EQ(c2.c_str(), "Turbo Mode: Ultra");

    std::string p1 = FormatPartyCreatureSummary(1, "Magma Golem", 15, "Chaos", "Golem", false);
    std::string p2 = FormatPartyCreatureSummary(3, "Unicorn Vivifier", 20, "Life", "Unicorn", true);
    std::string p3 = FormatPartyCreatureSummary(0, "Animatus", 10, "Chaos", "Construct", false);
    ASSERT_STR_EQ(p1.c_str(), "Slot 1: Magma Golem, Level 15, Chaos, Golem");
    ASSERT_STR_EQ(p2.c_str(), "Slot 3: Unicorn Vivifier, Level 20, Life, Unicorn, selected to swap");
    ASSERT_STR_EQ(p3.c_str(), "Animatus, Level 10, Chaos, Construct");
}

TEST(batch2_reorder_formatting) {
    std::string h1 = FormatReorderHeader(false, "", "Choose the creature whose position you want to change.");
    std::string h2 = FormatReorderHeader(true, "Magma Golem", "Choose a creature to swap it with.");
    std::string h3 = FormatReorderHeader(false, "", "");
    ASSERT_STR_EQ(h1.c_str(), "Choose the creature whose position you want to change.");
    ASSERT_STR_EQ(h2.c_str(), "Selected: Magma Golem. Choose a creature to swap it with.");
    ASSERT_STR_EQ(h3.c_str(), "Choose the creature whose position you want to change.");

    std::string s1 = FormatReorderSwapDone("Magma Golem", "Unicorn Vivifier");
    std::string s2 = FormatReorderSwapDone("", "Unicorn");
    ASSERT_STR_EQ(s1.c_str(), "Swapped Magma Golem and Unicorn Vivifier.");
    ASSERT_STR_EQ(s2.c_str(), "Swapped creatures.");
}

TEST(batch2_levelmatch_formatting_and_affordability) {
    std::string lh = FormatLevelMatchHeader("Choose a creature to level up.", "Level", "15000.00", 120);
    ASSERT_STR_EQ(lh.c_str(), "Choose a creature to level up. Sorting by: Level. Press F to change sorting. Power: 15000. Max level: 120.");

    std::string lc = FormatLevelMatchCreatureEntry(
        "Magma Golem", 45, "Chaos", "Golem", "Brave (+Attack, -Defense)",
        "Trait: Blaze. Deals fire damage.", 300, 120, 40, 90, 55, 2, 4, true);
    ASSERT_STR_EQ(lc.c_str(),
        "Page 2 of 4. Magma Golem, Level 45, Chaos, Golem. Brave (+Attack, -Defense). "
        "Trait: Blaze. Deals fire damage. Health 300, Attack 120, Intelligence 40, Defense 90, Speed 55.");

    std::string dh = FormatLevelMatchDigitHeader("Magma Golem", 45, 120, "5000");
    ASSERT(dh.find("Choose the level for Magma Golem.") != std::string::npos);
    ASSERT(dh.find("Current level: 45.") != std::string::npos);
    ASSERT(dh.find("Maximum level: 120.") != std::string::npos);
    ASSERT(dh.find("Power: 5000.") != std::string::npos);

    std::string dLow = FormatLevelMatchDigit(40, 45, "0", true, 2, 4);
    std::string dOk  = FormatLevelMatchDigit(100, 45, "2500", true, 1, 1);
    std::string dBad = FormatLevelMatchDigit(120, 45, "99999", false, 1, 1);
    ASSERT_STR_EQ(dLow.c_str(), "Level 40. Choose a level higher than 45, Digit 2: 4");
    ASSERT_STR_EQ(dOk.c_str(), "Level 100. Cost: 2500 Power, Digit 1: 1");
    ASSERT_STR_EQ(dBad.c_str(), "Level 120. Cost: 99999 Power, not enough Power, Digit 1: 1");

    ASSERT(CanAffordNumericString("500", "500"));
    ASSERT(CanAffordNumericString("500", "1000"));
    ASSERT(!CanAffordNumericString("1000", "500"));
    ASSERT(CanAffordNumericString("999999999999999999999", "1000000000000000000000"));
    ASSERT(!CanAffordNumericString("1000000000000000000000", "999999999999999999999"));
}

TEST(batch2_specswitch_formatting) {
    std::string sh = FormatSpecSwitchHeader("Choose your desired specialization.", "Cleric");
    ASSERT_STR_EQ(sh.c_str(), "Choose your desired specialization. Current specialization: Cleric.");

    std::string se1 = FormatSpecSwitchEntry(
        "Cleric", true, true, "Masters of healing.", "Playstyle", "Defensive", 1, 3, true);
    std::string se2 = FormatSpecSwitchEntry(
        "Evoker", false, false, "Masters of spells.", "Playstyle", "Offensive", 1, 3, false);
    ASSERT_STR_EQ(se1.c_str(), "Page 1 of 3. Cleric, current, Ascended. Masters of healing. Playstyle: Defensive");
    ASSERT_STR_EQ(se2.c_str(), "Evoker. Masters of spells. Playstyle: Offensive");
}


// ============================================================
// Batch 3: Summoning, Fusion & Menagerie
// ============================================================
TEST(batch3_template_and_bracket_numbers) {
    { std::string _b3s1 = FormatTemplate1("Menagerie Group {1}", "7"); ASSERT_STR_EQ(_b3s1.c_str(),  "Menagerie Group 7"); }
    { std::string _b3s2 = FormatTemplate1("No placeholder", "7"); ASSERT_STR_EQ(_b3s2.c_str(),  "No placeholder"); }
    { std::string _b3s3 = FormatBracketNumbers("Summon [5] of these creatures."); ASSERT_STR_EQ(_b3s3.c_str(),  "Summon 5 of these creatures."); }
    { std::string _b3s4 = FormatBracketNumbers("[c_red]Keep [icon] tags["); ASSERT_STR_EQ(_b3s4.c_str(),  "[c_red]Keep [icon] tags["); }
    { std::string _b3s5 = FormatBracketNumbers("[12][3]"); ASSERT_STR_EQ(_b3s5.c_str(),  "123"); }
    { std::string _b3s6 = FormatSortedListHeader("Select a creature.", "Level"); ASSERT_STR_EQ(_b3s6.c_str(),  "Select a creature. Sorting by: Level. Press F to change sorting."); }
    { std::string _b3s7 = FormatSortedListHeader("Select a creature.", ""); ASSERT_STR_EQ(_b3s7.c_str(),  "Select a creature."); }
}

TEST(batch3_summon_core_entry_and_confirm) {
    std::string e1 = FormatSummonCoreEntry("Imp", "Imp", "Chaos", 3, true, -1, "Mischief", "Deals extra damage.",
                                           100, 20, 30, 40, 50, 1, 2, true);
    ASSERT_STR_EQ(e1.c_str(), "Page 1 of 2. Imp, Imp, Chaos, 3 cores, new. Trait: Mischief: Deals extra damage. "
                              "Health 100, Attack 20, Intelligence 30, Defense 40, Speed 50.");
    std::string e2 = FormatSummonCoreEntry("Golem", "Golem", "", 1, false, 2, "", "", -1, 0, 0, 0, 0, 1, 1, true);
    ASSERT_STR_EQ(e2.c_str(), "Golem, Golem, 1 core, owned 2.");
    { std::string _b3s8 = FormatSummonConfirmHeader("Imp", 3); ASSERT_STR_EQ(_b3s8.c_str(),  "Summon Imp? You have 3 cores."); }
    { std::string _b3s9 = FormatSummonConfirmHeader("", 1); ASSERT_STR_EQ(_b3s9.c_str(),  "Summon? You have 1 core."); }
}

TEST(batch3_stable_groups_formatting) {
    std::vector<std::string> members = { FormatStableGroupMember(45, "Bob", "Imp"),
                                         FormatStableGroupMember(12, "", "Golem") };
    ASSERT_STR_EQ(members[0].c_str(), "Level 45 Bob (Imp)");
    ASSERT_STR_EQ(members[1].c_str(), "Level 12 Golem");
    { std::string _b3s10 = FormatStableGroupMember(3, "Imp", "Imp"); ASSERT_STR_EQ(_b3s10.c_str(),  "Level 3 Imp"); }
    { std::string _b3s11 = FormatStableGroupEntry("Menagerie Group 1", members, "", 1, 10, true); ASSERT_STR_EQ(_b3s11.c_str(), 
                  "Page 1 of 10. Menagerie Group 1, 2 creatures: Level 45 Bob (Imp), Level 12 Golem."); }
    std::vector<std::string> none;
    { std::string _b3s12 = FormatStableGroupEntry("Arena Team", none, "No creatures are assigned to this group.", 2, 10, false); ASSERT_STR_EQ(_b3s12.c_str(), 
                  "Arena Team. No creatures are assigned to this group."); }
}

TEST(batch3_fusion_appearance_mappings) {
    // obj_fusecolorswap_KeyPress_69
    ASSERT_INT_EQ(FuseColorSwapSortForRow(1), 4);
    ASSERT_INT_EQ(FuseColorSwapSortForRow(2), 0);
    ASSERT_INT_EQ(FuseColorSwapSortForRow(3), 1);
    ASSERT_INT_EQ(FuseColorSwapSortForRow(4), 3);
    ASSERT_INT_EQ(FuseColorSwapSortForRow(5), 2);
    ASSERT_INT_EQ(FuseColorSwapSortForRow(6), -1);
    ASSERT_INT_EQ(FuseColorSwapSortForRow(0), -2);
    // obj_breeding_choose_KeyPress_69
    ASSERT_INT_EQ(BreedingAppearanceSortForSlot(1), 2);
    ASSERT_INT_EQ(BreedingAppearanceSortForSlot(2), 3);
    ASSERT_INT_EQ(BreedingAppearanceSortForSlot(3), 0);
    ASSERT_INT_EQ(BreedingAppearanceSortForSlot(4), 1);
    ASSERT_INT_EQ(BreedingAppearanceSortForSlot(5), 4);
    ASSERT_INT_EQ(BreedingAppearanceSortForSlot(6), -1);
    { std::string _b3s13 = FormatAppearanceOption("Imp", 2, 6, true); ASSERT_STR_EQ(_b3s13.c_str(),  "Imp, Option 2 of 6, current"); }
    { std::string _b3s14 = FormatAppearanceOption("", 6, 6, false); ASSERT_STR_EQ(_b3s14.c_str(),  "Option 6 of 6"); }
}

// ============================================================
// Main — run all tests
// ============================================================

// ============================================================
// Batch 4: Blacksmith, Enchanter & Nether Stones
// ============================================================
TEST(batch4_item_entries_and_properties) {
    { std::string r = EndWithPeriod("Tier: 3  "); ASSERT_STR_EQ(r.c_str(), "Tier: 3."); }
    { std::string r = EndWithPeriod("Properties:"); ASSERT_STR_EQ(r.c_str(), "Properties:"); }
    { std::string r = EndWithPeriod(""); ASSERT_STR_EQ(r.c_str(), ""); }
    std::vector<std::string> tags = { "Equipped to Bob", "", "locked" };
    { std::string r = FormatForgeItemEntry("Blade", tags, "Tier: 2. Attack +5", 2, 3, true);
      ASSERT_STR_EQ(r.c_str(), "Page 2 of 3. Blade, Equipped to Bob, locked. Tier: 2. Attack +5."); }
    std::vector<std::string> none;
    { std::string r = FormatForgeItemEntry("", none, "", 1, 1, true); ASSERT_STR_EQ(r.c_str(), "Item."); }
    std::vector<std::string> props = { "+10% Damage.", "", "Costs 5 less mana" };
    { std::string r = FormatGemProperties(props, "Properties:", "none");
      ASSERT_STR_EQ(r.c_str(), "Properties: +10% Damage, Costs 5 less mana."); }
    { std::string r = FormatGemProperties(none, "Properties:", "none"); ASSERT_STR_EQ(r.c_str(), "Properties: none."); }
    { std::string r = FormatGemCharges("Charges:", 3, 5); ASSERT_STR_EQ(r.c_str(), "Charges: 3 / 5."); }
    { std::string r = FormatGemCharges("Charges:", 3, 0); ASSERT_STR_EQ(r.c_str(), ""); }
}

TEST(batch4_mass_prompts_conversion_transmog) {
    { std::string r = FormatMassGrindPrompt("12", "6000");
      ASSERT_STR_EQ(r.c_str(), "Are you sure you wish to grind all of your extra Runes? In total, you will grind 12 Runes, which costs 6000 Essence."); }
    { std::string r = FormatMassTransmutePrompt("4");
      ASSERT_STR_EQ(r.c_str(), "Are you sure you wish to grind all your unlocked, unequipped Spell Gems? In total, you will grind 4 Spell Gems."); }
    { std::string r = FormatConversionResourceRow("Brimstone", "1,234", false); ASSERT_STR_EQ(r.c_str(), "Brimstone, you have 1,234"); }
    { std::string r = FormatConversionResourceRow("Crystal", "5", true); ASSERT_STR_EQ(r.c_str(), "Crystal, you have 5, converting from this"); }
    { std::string r = FormatConversionAmount("500", "Brimstone", "250", "Crystal", 2, 0);
      ASSERT_STR_EQ(r.c_str(), "Convert 500 Brimstone into 250 Crystal, Digit 2: 0"); }
    { std::string r = FormatConversionAmount("", "Essence", "", "Power", 1, 7);
      ASSERT_STR_EQ(r.c_str(), "Convert 0 Essence, Digit 1: 7"); }
    { std::string r = FormatTransmogEntry("Imp", "Imp", false, 1, 2, true); ASSERT_STR_EQ(r.c_str(), "Page 1 of 2. Imp, Imp"); }
    { std::string r = FormatTransmogEntry("Golden Imp", "", true, 1, 1, true); ASSERT_STR_EQ(r.c_str(), "Golden Imp, Skin"); }
    ASSERT_INT_EQ(TransmogSkinId("S42"), 42);
    ASSERT_INT_EQ(TransmogSkinId("S"), -1);
    ASSERT_INT_EQ(TransmogSkinId("42"), -1);
    ASSERT_INT_EQ(TransmogSkinId("S4x"), -1);
}

TEST(batch5_godforge_tables) {
    ASSERT_STR_EQ(GodforgeBonusKey(0), "L_GODFORGE_LIFE");
    ASSERT_STR_EQ(GodforgeBonusKey(4), "L_GODFORGE_CHAOS");
    ASSERT_STR_EQ(GodforgeBonusKey(1), "L_GODFORGE_DEATH");
    ASSERT_STR_EQ(GodforgeBonusKey(11), "L_GODFORGE_UNDERWATER");
    ASSERT_STR_EQ(GodforgeBonusKey(20), "L_GODFORGE_GEM");
    ASSERT_STR_EQ(GodforgeBonusKey(15), "L_GODFORGE_VOID");
    ASSERT_STR_EQ(GodforgeBonusKey(30), "L_GODFORGE_TMEREMRGO");
    ASSERT(GodforgeBonusKey(31) == nullptr);
    ASSERT(GodforgeBonusKey(-1) == nullptr);
    ASSERT_INT_EQ(GodforgeManaCreature(0), 726);
    ASSERT_INT_EQ(GodforgeManaCreature(4), 736);
    ASSERT_INT_EQ(GodforgeManaCreature(8), 734);
    ASSERT_INT_EQ(GodforgeManaCreature(11), 730);
    ASSERT_INT_EQ(GodforgeManaCreature(15), 952);
    ASSERT_INT_EQ(GodforgeManaCreature(21), -1);
    ASSERT_INT_EQ(GodforgeManaCreature(30), 1103);
}

TEST(batch5_format_helpers) {
    ASSERT_STR_EQ(KnowledgeRankLetter(6).c_str(), "S");
    ASSERT_STR_EQ(KnowledgeRankLetter(0).c_str(), "F");
    ASSERT_STR_EQ(KnowledgeRankLetter(7).c_str(), "");
    ASSERT_STR_EQ(ProjectMissionTitleKey(2), "L_PROJECTS_PILGRIMAGE_TITLE");
    ASSERT(ProjectMissionTitleKey(4) == nullptr);
    { std::string r = FormatTemplate2("Choose creature #{1} ({2} left).", "3", "2"); ASSERT_STR_EQ(r.c_str(), "Choose creature #3 (2 left)."); }
    { std::string r = StripLeadingName("Blacksmith. Construction Project", "Blacksmith"); ASSERT_STR_EQ(r.c_str(), "Construction Project"); }
    { std::string r = StripLeadingName("Other text", "Blacksmith"); ASSERT_STR_EQ(r.c_str(), "Other text"); }
    { std::string r = FormatB5Row("Imp, Imp", {"Knowledge Rank A", ""}, "Trait: X"); ASSERT_STR_EQ(r.c_str(), "Imp, Imp, Knowledge Rank A. Trait: X."); }
    { std::string r = FormatB5Row("Relic", {}, ""); ASSERT_STR_EQ(r.c_str(), "Relic."); }
}


TEST(batch6_helpers) {
    ASSERT(IsMacroCodeString("3,-1"));
    ASSERT(IsMacroCodeString("12,5"));
    ASSERT(!IsMacroCodeString("attack..."));
    ASSERT(!IsMacroCodeString("1,2,3"));
    ASSERT(!IsMacroCodeString(""));
    { auto v = SplitMacroLines("a;b;;c;"); ASSERT(v.size() == 3); ASSERT_STR_EQ(v[2].c_str(), "c"); }
    { auto v = SplitMacroLines(""); ASSERT(v.empty()); }
    ASSERT_STR_EQ(FormatMacroLine(2, "If this creature has > 50% Health, defend").c_str(),
                  "Line 2: If this creature has > 50% Health, defend.");
    ASSERT_STR_EQ(MdInfiniteHealthKey(0), "L_MD_NOBODY");
    ASSERT_STR_EQ(MdInfiniteHealthKey(3), "L_MD_BOTH");
    ASSERT_STR_EQ(MacroSelectKeyForAction(3), "L_MACRO_SELECT_COPY");
    ASSERT_STR_EQ(MacroLineKeyForAction(4), "L_MACRO_SELECT_MOVEDOWN_MACRO");
    ASSERT_STR_EQ(StripBrackets("[[Macro Editor]").c_str(), "Macro Editor");
}

TEST(batch7_helpers) {
    ASSERT(IsLczKeyString("L_ACC_BLAZINGAURA"));
    ASSERT(IsLczKeyString("L_DEC_LISTER'SBANNER"));
    ASSERT(!IsLczKeyString("Blazing Aura"));
    ASSERT(!IsLczKeyString("L_"));
    ASSERT_STR_EQ(CreditsBookCategoryVar(1), "spec");
    ASSERT_STR_EQ(CreditsBookCategoryVar(12), "addon");
    ASSERT(CreditsBookCategoryVar(0) == nullptr);
    ASSERT(CreditsBookCategoryVar(13) == nullptr);
    { std::vector<std::string> n = {"Ann", "Bob", "Cy", "Di", "Ed"};
      ASSERT_STR_EQ(FormatNamePage(n, 1, 2).c_str(), "Page 1 of 3. Ann, Bob.");
      ASSERT_STR_EQ(FormatNamePage(n, 3, 2).c_str(), "Page 3 of 3. Ed.");
      ASSERT_STR_EQ(FormatNamePage(n, 9, 2).c_str(), "Page 3 of 3. Ed.");
      ASSERT_STR_EQ(FormatNamePage(n, 1, 0).c_str(), "Ann, Bob, Cy, Di, Ed."); }
    ASSERT_STR_EQ(FormatNamePage({}, 1, 5).c_str(), "");
    ASSERT_STR_EQ(DecStylerTypeInfo(0).table, "wal");
    ASSERT_STR_EQ(DecStylerTypeInfo(3).current, "dec_music");
    ASSERT_STR_EQ(DecStylerTypeInfo(4).headerKey, "L_MENU_DEC_SETWEATHER");
    ASSERT_STR_EQ(AccessoryStepKey(0), "L_ACCESSORY_STEP1");
    ASSERT_STR_EQ(AccessoryStepKey(2), "L_ACCESSORY_STEP3");
}

TEST(batch8_helpers) {
    ASSERT_STR_EQ(NormalizeSpeakerMessage("Everett:\nGreetings!").c_str(), "Everett: Greetings!");
    ASSERT_STR_EQ(NormalizeSpeakerMessage("[u]Everett[/u]\nGreetings!").c_str(), "Everett: Greetings!");
    ASSERT_STR_EQ(NormalizeSpeakerMessage("Everett:\\nGreetings!").c_str(), "Everett: Greetings!");
    ASSERT_STR_EQ(NormalizeSpeakerMessage("Rest here? Time: 5").c_str(), "Rest here? Time: 5");
    ASSERT_STR_EQ(NormalizeSpeakerMessage("No speaker").c_str(), "No speaker");
    ASSERT_STR_EQ(NormalizeSpeakerMessage("[u]Nortah[/u]").c_str(), "Nortah");
    ASSERT_STR_EQ(StripButtonPromptSentence("WARNING: Corrupt. Press the X button to continue.").c_str(),
                  "WARNING: Corrupt.");
    ASSERT_STR_EQ(StripButtonPromptSentence("Press E to go.").c_str(), "Press E to go.");
    ASSERT_STR_EQ(CloudPanelForState(0).arr, "items");
    ASSERT(!CloudPanelForState(0).slots);
    ASSERT_STR_EQ(CloudPanelForState(1).selVar, "cloudselected");
    ASSERT_STR_EQ(CloudPanelForState(2).arr, "local");
    ASSERT_STR_EQ(CloudPanelForState(5).explainKey, "L_CLOUD_EXPORT_EXPLAIN2");
    ASSERT_STR_EQ(CloudPanelForState(4).selVar, "localselected");
}

// ============================================================
// 15-Language Mod Localization (mod_i18n) tests
// ============================================================

TEST(realm_objects_integrity_and_i18n_coverage) {
    using namespace realm_obj_test;
    ASSERT(NUM_STATIC_POI_DEFS >= 351);

    // Every entry must have non-empty objName & displayName, no duplicates, and valid category
    bool hasDivinationCandle = false, hasMeteor = false, hasKingOfNex = false;
    bool hasNetherChest1 = false, hasNetherValve = false, hasCatArya = false;
    bool hasPandShrine = false, hasWellDungeon = false, hasBookshelfSorcery = false;
    for (int i = 0; i < NUM_STATIC_POI_DEFS; i++) {
        ASSERT_NOT_NULL(g_staticPoiDefs[i].objName);
        ASSERT(g_staticPoiDefs[i].objName[0] != '\0');
        ASSERT_NOT_NULL(g_staticPoiDefs[i].displayName);
        ASSERT(g_staticPoiDefs[i].displayName[0] != '\0');
        ASSERT(g_staticPoiDefs[i].category >= CAT_NPC && g_staticPoiDefs[i].category < CAT_COUNT);
        for (int j = i + 1; j < NUM_STATIC_POI_DEFS; j++) {
            ASSERT(strcmp(g_staticPoiDefs[i].objName, g_staticPoiDefs[j].objName) != 0);
        }
        if (strcmp(g_staticPoiDefs[i].objName, "obj_divinationcandle") == 0) {
            ASSERT_INT_EQ((int)g_staticPoiDefs[i].category, (int)CAT_SHRINE);
            hasDivinationCandle = true;
        }
        if (strcmp(g_staticPoiDefs[i].objName, "obj_meteor") == 0) hasMeteor = true;
        if (strcmp(g_staticPoiDefs[i].objName, "obj_kingofnex") == 0) hasKingOfNex = true;
        if (strcmp(g_staticPoiDefs[i].objName, "obj_nether_chest1") == 0) hasNetherChest1 = true;
        if (strcmp(g_staticPoiDefs[i].objName, "obj_nether_valve") == 0) hasNetherValve = true;
        if (strcmp(g_staticPoiDefs[i].objName, "obj_cat_arya") == 0) hasCatArya = true;
        if (strcmp(g_staticPoiDefs[i].objName, "obj_nether_pandshrine") == 0) hasPandShrine = true;
        if (strcmp(g_staticPoiDefs[i].objName, "obj_well_dungeon") == 0) hasWellDungeon = true;
        if (strcmp(g_staticPoiDefs[i].objName, "obj_bookshelf_sorcery") == 0) hasBookshelfSorcery = true;

        // Every displayName must exist in kRealmObjTranslations or kNpcTranslations
        bool foundI18n = false;
        for (int k = 0; k < kRealmObjTranslationCount; k++) {
            if (ModAsciiEqI(kRealmObjTranslations[k].keyEn, g_staticPoiDefs[i].displayName)) {
                foundI18n = true;
                break;
            }
        }
        for (int k = 0; !foundI18n && k < kNpcTranslationCount; k++) {
            if (ModAsciiEqI(kNpcTranslations[k].keyEn, g_staticPoiDefs[i].displayName)) {
                foundI18n = true;
                break;
            }
        }
        ASSERT(foundI18n);
    }
    ASSERT(hasDivinationCandle);
    ASSERT(hasMeteor);
    ASSERT(hasKingOfNex);
    ASSERT(hasNetherChest1);
    ASSERT(hasNetherValve);
    ASSERT(hasCatArya);
    ASSERT(hasPandShrine);
    ASSERT(hasWellDungeon);
    ASSERT(hasBookshelfSorcery);

    SetModLanguageByCode("de");
    ASSERT_STR_EQ(TrRealmObject("Divination Candle"), "Wahrsagekerze");
    ASSERT_STR_EQ(TrRealmObject("King of Nex"), "K\xc3\xb6nig von Nex");
    ASSERT_STR_EQ(TrRealmObject("Pristine Chest"), "Makellose Truhe");
    SetModLanguageByCode("en");
}

TEST(quest_target_tables_are_consistent) {
    using namespace realm_obj_test;
    for (int i = 0; i < NUM_QUEST_TARGET_DEFS; i++) {
        const QuestTargetDef& def = g_questTargetDefs[i];
        ASSERT(def.questId >= 0);
        // Every target must be an object the scanner knows, or it could never be listed
        int known = 0;
        for (int k = 0; k < NUM_STATIC_POI_DEFS; k++) if (strcmp(g_staticPoiDefs[k].objName, def.objName) == 0) known++;
        for (int k = 0; k < NUM_QUEST_ONLY_OBJ_DEFS; k++) if (strcmp(g_questOnlyObjDefs[k].objName, def.objName) == 0) known++;
        if (known != 1) printf("%s ", def.objName);
        ASSERT_INT_EQ(known, 1);
        for (int j = i + 1; j < NUM_QUEST_TARGET_DEFS; j++) {
            ASSERT(def.questId != g_questTargetDefs[j].questId || strcmp(def.objName, g_questTargetDefs[j].objName) != 0);
        }
    }
    for (int i = 0; i < NUM_QUEST_ONLY_OBJ_DEFS; i++) {
        bool used = false, translated = false;
        for (int k = 0; k < NUM_QUEST_TARGET_DEFS; k++) {
            if (strcmp(g_questTargetDefs[k].objName, g_questOnlyObjDefs[i].objName) == 0) used = true;
        }
        for (int k = 0; k < kRealmObjTranslationCount; k++) {
            if (ModAsciiEqI(kRealmObjTranslations[k].keyEn, g_questOnlyObjDefs[i].displayName)) translated = true;
        }
        ASSERT(used);
        ASSERT(translated);
    }
}

TEST(quest_target_matching) {
    using namespace realm_obj_test;
    ResolveQuestObjIndex("obj_alchemy", 9001);
    ResolveQuestObjIndex("obj_enemy", 9002);
    ResolveQuestObjIndex("obj_resource", 9003);
    auto always = [](QuestTargetNeed) { return true; };
    auto never = [](QuestTargetNeed) { return false; };

    const int alchemy[] = { 26 };
    ASSERT_INT_EQ(FindQuestForObject(9001, alchemy, 1, never), 26);   // no condition to check
    ASSERT_INT_EQ(FindQuestForObject(9001, alchemy, 0, always), QUEST_NONE);   // no active quests
    ASSERT_INT_EQ(FindQuestForObject(9002, alchemy, 1, always), QUEST_NONE);   // other object
    ASSERT_INT_EQ(FindQuestForObject(-1, alchemy, 1, always), QUEST_NONE);     // unresolved table rows do not match

    const int mixed[] = { 26, 95 };
    ASSERT_INT_EQ(FindQuestForObject(9003, mixed, 2, never), 95);

    // Nemesis quest: only nemesis enemies. Kill quest: every enemy, also when both are active.
    const int nemesis[] = { 281 };
    auto isNemesis = [](QuestTargetNeed n) { return n == QT_NEMESIS; };
    ASSERT_INT_EQ(FindQuestForObject(9002, nemesis, 1, isNemesis), 281);
    ASSERT_INT_EQ(FindQuestForObject(9002, nemesis, 1, never), QUEST_NONE);
    const int both[] = { 281, 17 };
    ASSERT_INT_EQ(FindQuestForObject(9002, both, 2, never), 17);

    // Castle: Everett, and the Teleportation Shrine for travel, altar and boss quests
    const int everett[] = { 344 }, travel[] = { 358 }, altar[] = { 359 }, boss[] = { 360 };
    ASSERT_INT_EQ(FindQuestForDecoration(QUEST_DID_EVERETT, everett, 1), 344);
    ASSERT_INT_EQ(FindQuestForDecoration(QUEST_DID_TELESHRINE, everett, 1), QUEST_NONE);
    ASSERT_INT_EQ(FindQuestForDecoration(QUEST_DID_TELESHRINE, travel, 1), 358);
    ASSERT_INT_EQ(FindQuestForDecoration(QUEST_DID_TELESHRINE, altar, 1), 359);
    ASSERT_INT_EQ(FindQuestForDecoration(QUEST_DID_TELESHRINE, boss, 1), 360);

    ASSERT(QuestNeedsTargets(26, 2, 5));
    ASSERT(!QuestNeedsTargets(26, 5, 5));
    ASSERT(QuestNeedsTargets(344, 0, 0));    // story quests have no counter
    ASSERT(QuestNeedsTargets(0, 0, 5));      // quest 0 is a real quest
    ASSERT(!QuestNeedsTargets(QUEST_NONE, 0, 5));
    const int kill[] = { 0 };
    ASSERT_INT_EQ(FindQuestForObject(9002, kill, 1, never), 0);

    // obj_boss: the battle type decides between a story boss and the boss behind a portal
    ResolveQuestObjIndex("obj_boss", 9004);
    const int bosses[] = { 360, 459, 450, 451 };
    auto bossOfType = [](int btype) { return [btype](QuestTargetNeed n) { return QuestBossType(n) == btype; }; };
    ASSERT_INT_EQ(FindQuestForObject(9004, bosses, 4, bossOfType(36)), 360);
    ASSERT_INT_EQ(FindQuestForObject(9004, bosses, 4, bossOfType(16)), 459);
    ASSERT_INT_EQ(FindQuestForObject(9004, bosses, 4, bossOfType(38)), 450);
    ASSERT_INT_EQ(FindQuestForObject(9004, bosses, 4, bossOfType(88)), 451);
    ASSERT_INT_EQ(FindQuestForObject(9004, bosses, 4, bossOfType(93)), QUEST_NONE);

    SetModLanguageByCode("pl");
    ASSERT_STR_EQ(TrCategoryName(CAT_QUEST), "Cele zada\xc5\x84");
    SetModLanguageByCode("en");
    ASSERT_STR_EQ(TrCategoryName(CAT_QUEST), "Quest targets");
}

TEST(mod_i18n_all_tables_complete_15_langs) {
    ASSERT_INT_EQ(MOD_LANG_COUNT, 15);
    ASSERT(MSTR_COUNT >= 500);
    for (int id = 0; id < (int)MSTR_COUNT; id++) {
        for (int lang = 0; lang < MOD_LANG_COUNT; lang++) {
            const char* s = TrLang((ModStrId)id, lang);
            ASSERT_NOT_NULL(s);
            ASSERT(s[0] != '\0');
        }
    }
    ASSERT_INT_EQ(kNpcTranslationCount, 20);
    for (int i = 0; i < kNpcTranslationCount; i++) {
        ASSERT_NOT_NULL(kNpcTranslations[i].keyEn);
        for (int lang = 0; lang < MOD_LANG_COUNT; lang++) {
            ASSERT_NOT_NULL(kNpcTranslations[i].names[lang]);
            ASSERT(kNpcTranslations[i].names[lang][0] != '\0');
        }
    }
    ASSERT(kRealmObjTranslationCount >= 260);
    for (int i = 0; i < kRealmObjTranslationCount; i++) {
        ASSERT_NOT_NULL(kRealmObjTranslations[i].keyEn);
        for (int lang = 0; lang < MOD_LANG_COUNT; lang++) {
            ASSERT_NOT_NULL(kRealmObjTranslations[i].names[lang]);
            ASSERT(kRealmObjTranslations[i].names[lang][0] != '\0');
        }
    }
}

TEST(mod_i18n_language_switching_and_lookups) {
    // German (index 3)
    SetModLanguageByCode("de");
    ASSERT_INT_EQ(GetModLanguageIndex(), 3);
    ASSERT_STR_EQ(GetModLanguageCode(), "de");
    ASSERT_STR_EQ(Tr(MSTR_POI_NAV_CANCELLED), "Navigation abgebrochen");
    ASSERT_STR_EQ(TrDir("north"), "Norden");
    ASSERT_STR_EQ(TrNpcName("Riddle"), "R\xc3\xa4tsel");
    ASSERT_STR_EQ(TrRealmObject("Treasure Chest"), "Schatztruhe");
    ASSERT_STR_EQ(TrRealmObject("Realm Exit"), "Reichsausgang");
    ASSERT_STR_EQ(GetLanguageName(4), "Deutsch");
    ASSERT_STR_EQ(GetLanguageNameByCode("en"), "Englisch");

    // French (index 1)
    SetModLanguageByCode("fr");
    ASSERT_INT_EQ(GetModLanguageIndex(), 1);
    ASSERT_STR_EQ(TrNpcName("Stinky"), "Puant");
    ASSERT_STR_EQ(TrDir("east"), "est");

    // Russian (index 9)
    SetModLanguageByCode("ru");
    ASSERT_INT_EQ(GetModLanguageIndex(), 9);
    ASSERT(strcmp(TrNpcName("Riddle"), "Riddle") != 0);
    ASSERT(strcmp(TrNpcName("Sabon"), "Sabon") != 0);

    // Japanese (index 11)
    SetModLanguageByCode("ja");
    ASSERT_INT_EQ(GetModLanguageIndex(), 11);
    ASSERT(strcmp(TrNpcName("Sabon"), "Sabon") != 0);
    ASSERT(strcmp(TrRealmObject("Treasure Chest"), "Treasure Chest") != 0);

    // Simplified Chinese (14) & Traditional Chinese (13)
    SetModLanguageByCode("zh-Hans");
    ASSERT_INT_EQ(GetModLanguageIndex(), 14);
    ASSERT(strcmp(Tr(MSTR_MOD_LOADING), "Loading") != 0);
    SetModLanguageByCode("zh-Hant");
    ASSERT_INT_EQ(GetModLanguageIndex(), 13);
    ASSERT(strcmp(Tr(MSTR_MOD_LOADING), "Loading") != 0);

    // Unknown code falls back to English (0)
    SetModLanguageByCode("zz-unknown");
    ASSERT_INT_EQ(GetModLanguageIndex(), 0);
    ASSERT_STR_EQ(TrNpcName("Riddle"), "Riddle");
    ASSERT_STR_EQ(TrRealmObject("Treasure Chest"), "Treasure Chest");
}

TEST(mod_i18n_localized_realm_format_helpers) {
    // Test German formatting & language-independent [boost_*] detection
    SetModLanguageByCode("de");
    std::string sel = FormatRealmSelectorChoice(false, "Blutwald", "Regulus", true, 5, 1, 2, 12, true);
    ASSERT(sel.find("Seite 2 von 12") != std::string::npos);
    ASSERT(sel.find("Regulus") != std::string::npos);
    ASSERT(sel.find("Page") == std::string::npos);

    // Language-independent [boost_*] tag keeps single-battle boost from saying "rest of this realm"
    ASSERT(IsNextBattleBoostText("[boost_alwayscrit] Deine Kreaturen treffen im n\xc3\xa4" "chsten Kampf immer kritisch."));
    std::vector<GroupedRealmEffectEntry> fx;
    GroupedRealmEffectEntry e;
    e.name = "Krit-Boost";
    e.description = "[boost_alwayscrit] Immer kritisch im n\xc3\xa4" "chsten Kampf.";
    e.count = 1;
    e.nextBattleOnly = true;
    fx.push_back(e);
    std::string det = FormatActiveRealmEffectsDetailed(fx);
    ASSERT(det.find("Rest dieses Reichs") == std::string::npos);
    ASSERT(det.find("rest of this realm") == std::string::npos);

    // Guild reputation class names localized
    long long reps[5] = { 100, 200, 300, 400, 500 };
    std::string rep = FormatGuildReputationPanel("Gilden", reps);
    ASSERT(rep.find("Leben") != std::string::npos);
    ASSERT(rep.find("Tod") != std::string::npos);
    ASSERT(rep.find("Death") == std::string::npos);

    // Notebook & Shop in Japanese
    SetModLanguageByCode("ja");
    std::string nb = FormatNotebookLine("", false, 2, 20, 1, 5);
    ASSERT(nb.find("empty") == std::string::npos);
    std::string shop = FormatShopItemReadout("Test", "100", "Gold", "Desc", "");
    ASSERT(shop.find("Cost:") == std::string::npos);

    // Restore English cleanly for any subsequent tests
    SetModLanguageByCode("en");
    ASSERT_INT_EQ(GetModLanguageIndex(), 0);
}

TEST(blacksmith_socket_unsocket_and_upgrade_costs) {
    // Verified against gml_Object_obj_bsupgrade_Draw_64
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(1), 100);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(2), 100);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(3), 2500);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(4), 2500);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(5), 5000);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(6), 5000);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(7), 10000);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(8), 25000);
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(9), 0); // Nether slot varies by stone rarity * 250
    ASSERT_INT_EQ(BlacksmithSocketSlotCost(0), 0);

    // Unsocket: slot 1 and empty slots cannot be unsocketed; filled slots 2+ cost 1000
    ASSERT_INT_EQ(BlacksmithUnsocketSlotCost(1, false), 0);
    ASSERT_INT_EQ(BlacksmithUnsocketSlotCost(2, true), 0);
    ASSERT_INT_EQ(BlacksmithUnsocketSlotCost(2, false), 1000);
    ASSERT_INT_EQ(BlacksmithUnsocketSlotCost(7, false), 1000);

    // Upgrade tiers & awakened cap
    ASSERT_INT_EQ(BlacksmithUpgradeCost(1, false), 250);
    ASSERT_INT_EQ(BlacksmithUpgradeCost(9, false), 250);
    ASSERT_INT_EQ(BlacksmithUpgradeCost(10, false), 500);
    ASSERT_INT_EQ(BlacksmithUpgradeCost(20, false), 750);
    ASSERT_INT_EQ(BlacksmithUpgradeCost(30, false), 1000);
    ASSERT_INT_EQ(BlacksmithUpgradeCost(40, false), 5000);
    ASSERT_INT_EQ(BlacksmithUpgradeCost(50, false), 25000);
    ASSERT_INT_EQ(BlacksmithUpgradeCost(50, true), 0);
}

TEST(artifact_slot_extraction_empty_detection_and_formatting) {
    std::string raw = "[slot_stat] 12% Attack\n[slot_stat] (Empty Stat Slot)\n\n[slot_trick] (Empty Trick Slot)\n";
    ASSERT_STR_EQ(ExtractNthArtifactSlotLine(raw, 1).c_str(), "[slot_stat] 12% Attack");
    ASSERT_STR_EQ(ExtractNthArtifactSlotLine(raw, 2).c_str(), "[slot_stat] (Empty Stat Slot)");
    ASSERT_STR_EQ(ExtractNthArtifactSlotLine(raw, 3).c_str(), "[slot_trick] (Empty Trick Slot)");
    ASSERT_STR_EQ(ExtractNthArtifactSlotLine(raw, 4).c_str(), "");
    ASSERT_STR_EQ(ExtractNthArtifactSlotLine(raw, 0).c_str(), "");

    std::vector<std::string> emptyLabels = { "(Empty Stat Slot)", "(Leerer Wert-Platz)" };
    ASSERT(IsArtifactSlotEmptyText("(Empty Stat Slot)", emptyLabels));
    ASSERT(IsArtifactSlotEmptyText("(Leerer Wert-Platz)", emptyLabels));
    ASSERT(IsArtifactSlotEmptyText("(Empty Trait Slot)", emptyLabels)); // English fallback
    ASSERT(!IsArtifactSlotEmptyText("12% Attack", emptyLabels));
    ASSERT(!IsArtifactSlotEmptyText("", emptyLabels));

    ASSERT_STR_EQ(
        FormatArtifactReadout("Sword, Tier 3", "12% Attack, (Empty Stat Slot)", "").c_str(),
        "Sword, Tier 3. 12% Attack, (Empty Stat Slot)");
    ASSERT_STR_EQ(
        FormatArtifactReadout("Sword (Tier: 3).", "12% Attack, (Empty Stat Slot),", "Equipped to Fox").c_str(),
        "Sword (Tier: 3). 12% Attack, (Empty Stat Slot). Equipped to Fox");
    // Avoid duplicating stats already present in header
    ASSERT_STR_EQ(
        FormatArtifactReadout("Sword (Tier: 3). 12% Attack", "12% Attack", "").c_str(),
        "Sword (Tier: 3). 12% Attack");
}

TEST(battle_class_matchup_all_pairs) {
    // Verified against gml_Script_bc_ClassGetMatchup: Life > Death > Chaos > Sorcery > Nature > Life
    const char* classes[5] = { "Life", "Death", "Chaos", "Sorcery", "Nature" };
    for (int a = 0; a < 5; a++) {
        for (int d = 0; d < 5; d++) {
            int expected = -1;
            if ((a + 1) % 5 == d) expected = 1;
            else if ((d + 1) % 5 == a) expected = 0;
            ASSERT_INT_EQ(BattleClassMatchup(classes[a], classes[d]), expected);
        }
    }
    // Case-insensitive and invalid inputs
    ASSERT_INT_EQ(BattleClassMatchup("life", "DEATH"), 1);
    ASSERT_INT_EQ(BattleClassMatchup("DEATH", "life"), 0);
    ASSERT_INT_EQ(BattleClassMatchup("Chaos", "Life"), -1);
    ASSERT_INT_EQ(BattleClassMatchup("", "Life"), -1);
    ASSERT_INT_EQ(BattleClassMatchup(nullptr, "Life"), -1);
    ASSERT_STR_EQ(BattleClassMatchupLabel(1), "Increased damage");
    ASSERT_STR_EQ(BattleClassMatchupLabel(0), "Reduced damage");
    ASSERT_STR_EQ(BattleClassMatchupLabel(-1), "");
}

TEST(battle_health_bar_percent_and_resistant_debuffs) {
    ASSERT_INT_EQ(BattleHealthBarPercent(300, 300), 100);
    ASSERT_INT_EQ(BattleHealthBarPercent(350, 300), 100);
    ASSERT_INT_EQ(BattleHealthBarPercent(0, 300), 0);
    ASSERT_INT_EQ(BattleHealthBarPercent(150, 300), 50);
    ASSERT_INT_EQ(BattleHealthBarPercent(1, 1000), 1);    // living creature never rounds to 0%
    ASSERT_INT_EQ(BattleHealthBarPercent(999, 1000), 99); // damaged creature never rounds to 100%
    ASSERT_INT_EQ(BattleHealthBarPercent(-1, 300), -1);
    ASSERT_INT_EQ(BattleHealthBarPercent(100, 0), -1);

    ASSERT_INT_EQ(BattleFloatingDamageMatchup("[font_18][battle_damageincreased]42"), 1);
    ASSERT_INT_EQ(BattleFloatingDamageMatchup("[font_18][battle_damagedecreased]12"), 0);
    ASSERT_INT_EQ(BattleFloatingDamageMatchup("[font_18]25"), -1);

    ASSERT_STR_EQ(ResistantDebuffLczKey(21), "L_RESISTANT_FROZEN");
    ASSERT_STR_EQ(ResistantDebuffLczKey(23), "L_RESISTANT_SCORN");
    ASSERT_STR_EQ(ResistantDebuffLczKey(24), "L_RESISTANT_SILENCE");
    ASSERT_STR_EQ(ResistantDebuffLczKey(25), "L_RESISTANT_SLEEP");
    ASSERT_STR_EQ(ResistantDebuffLczKey(26), "L_RESISTANT_SNARED");
    ASSERT_STR_EQ(ResistantDebuffLczKey(27), "L_RESISTANT_STONE");
    ASSERT_STR_EQ(ResistantDebuffLczKey(33), "L_RESISTANT_BLEED");
    ASSERT(ResistantDebuffLczKey(1) == nullptr);
    ASSERT(ResistantDebuffLczKey(99) == nullptr);
}

TEST(battle_target_header_sighted_parity_and_knowledge_gate) {
    // 1. Enemy targeted for Attack, Knowledge LOCKED: no level, no HP, matchup shown
    std::string eAttackLocked = FormatBattleTargetHeader(
        true, "Direwolf", 12, "Death", "Hound", false, 225, 300,
        /*isInspectSheet=*/false, /*showEnemyLevel=*/false, /*enemyKnowledgeUnlocked=*/false, /*classMatchup=*/1);
    ASSERT_STR_EQ(eAttackLocked.c_str(), "Enemy Direwolf, Death. Increased damage.");

    // 2. Enemy targeted for Attack, Knowledge UNLOCKED: no level, Health Bar percentage (NOT exact HP), matchup shown
    std::string eAttackKnown = FormatBattleTargetHeader(
        true, "Direwolf", 12, "Death", "Hound", false, 225, 300,
        false, false, true, 1);
    ASSERT_STR_EQ(eAttackKnown.c_str(), "Enemy Direwolf, Death, HP 75%. Increased damage.");

    // 3. Enemy targeted for Cast, weak matchup, Knowledge LOCKED
    std::string eCastWeak = FormatBattleTargetHeader(
        true, "Dryad", 12, "Nature", "Dryad", false, 300, 300,
        false, false, false, 0);
    ASSERT_STR_EQ(eCastWeak.c_str(), "Enemy Dryad, Nature. Reduced damage.");

    // 4. Enemy targeted in Inspect mode, Knowledge LOCKED: level shown (L_B_ISLEVEL), HP still hidden, no matchup
    std::string eInspectTargetLocked = FormatBattleTargetHeader(
        true, "Direwolf", 12, "Death", "Hound", false, 150, 300,
        false, true, false, -1);
    ASSERT_STR_EQ(eInspectTargetLocked.c_str(), "Enemy Direwolf, Level 12, Death.");

    // 5. Enemy targeted in Inspect mode, Knowledge UNLOCKED: level + Health Bar percentage
    std::string eInspectTargetKnown = FormatBattleTargetHeader(
        true, "Direwolf", 12, "Death", "Hound", false, 150, 300,
        false, true, true, -1);
    ASSERT_STR_EQ(eInspectTargetKnown.c_str(), "Enemy Direwolf, Level 12, Death, HP 50%.");

    // 6. Enemy inside full Inspect sheet (obj_inspect): always shows Level, Class, Race, exact HP regardless of Knowledge
    std::string eInspectSheet = FormatBattleTargetHeader(
        true, "Direwolf", 12, "Death", "Hound", false, 150, 300,
        true, true, false, -1);
    ASSERT_STR_EQ(eInspectSheet.c_str(), "Enemy Direwolf, Level 12, Death, Hound, HP 150 of 300.");

    // 7. Ally targeted: always shows exact HP (always visible on party panels)
    std::string allyTarget = FormatBattleTargetHeader(
        false, "Unicorn", 10, "Life", "Unicorn", false, 80, 100,
        false, false, false, -1);
    ASSERT_STR_EQ(allyTarget.c_str(), "Ally Unicorn, Level 10, Life, HP 80 of 100.");

    // 8. Dead enemy: Dead shown, matchup suppressed
    std::string deadEnemy = FormatBattleTargetHeader(
        true, "Direwolf", 12, "Death", "Hound", true, 0, 300,
        false, false, false, 1);
    ASSERT_STR_EQ(deadEnemy.c_str(), "Enemy Direwolf, Death, Dead.");
}

TEST(game_token_validation_and_resolved_macro_cleaning) {
    // Token validation: standard tokens + multi-word race tokens + invalid inputs
    ASSERT(IsValidGameTokenKey("CONDNAME_DEBUFF_CURSED", 22));
    ASSERT(IsValidGameTokenKey("CONDNAME_MINION_GUARDIANOFSURATHLI", 34));
    ASSERT(IsValidGameTokenKey("RACE_Diabolic Horde", 19));
    ASSERT(IsValidGameTokenKey("L_EMPTY_STAT_SLOT", 17));
    ASSERT(!IsValidGameTokenKey("", 0));
    ASSERT(!IsValidGameTokenKey("   ", 3));
    ASSERT(!IsValidGameTokenKey("BAD{TOKEN}", 10));
    ASSERT(!IsValidGameTokenKey("12345678901234567890123456789012345678901234567", 47));

    // Resolved macro cleaning: strips Scribble color/icon tags cleanly without duplicating icon words
    ASSERT_STR_EQ(CleanResolvedMacroText("[#FF5555][stat_b_cursed] \xE8\xAF\x85\xE5\x92\x92[c_white]").c_str(),
                  "\xE8\xAF\x85\xE5\x92\x92"); // 诅咒 (zh-Hans Cursed)
    ASSERT_STR_EQ(CleanResolvedMacroText("[#FF5555][stat_b_cursed] \xE8\xA9\x9B\xE5\x92\x92[c_white]").c_str(),
                  "\xE8\xA9\x9B\xE5\x92\x92"); // 詛咒 (zh-Hant Cursed)
    ASSERT_STR_EQ(CleanResolvedMacroText("[c_gold][stat_atk] \xE6\x94\xBB\xE5\x87\xBB[c_white]").c_str(),
                  "\xE6\x94\xBB\xE5\x87\xBB"); // 攻击 (zh-Hans Attack, no duplicate)
    ASSERT_STR_EQ(CleanResolvedMacroText("[resource_brimstone] \xE7\xA1\xAB\xE7\xA3\xBA").c_str(),
                  "\xE7\xA1\xAB\xE7\xA3\xBA"); // 硫磺 (zh-Hans Brimstone, no duplicate)
    ASSERT_STR_EQ(CleanResolvedMacroText("[icons,1861] \xE7\x94\x9F\xE5\x91\xBD").c_str(),
                  "\xE7\x94\x9F\xE5\x91\xBD"); // 生命 (zh-Hans Life, no duplicate)
    ASSERT_STR_EQ(CleanResolvedMacroText("[c_lime][battle_attack] attacks[c_white]").c_str(),
                  "attacks");
    ASSERT_STR_EQ(CleanResolvedMacroText("  [stat_b_poison]  Poisoned  ").c_str(),
                  "Poisoned");

    // Rejects errors, sentinels, and unexpanded braces
    ASSERT_STR_EQ(CleanResolvedMacroText("ERROR_LANG_COND:BAD").c_str(), "");
    ASSERT_STR_EQ(CleanResolvedMacroText("undefined").c_str(), "");
    ASSERT_STR_EQ(CleanResolvedMacroText("0").c_str(), "");
    ASSERT_STR_EQ(CleanResolvedMacroText("{CONDNAME_DEBUFF_CURSED}").c_str(), "");
    ASSERT_STR_EQ(CleanResolvedMacroText("Still has {STAT_attack} unexpanded").c_str(), "");
    ASSERT_STR_EQ(CleanResolvedMacroText("[god_surathli]").c_str(), "");
}

TEST(mod_config_defaults_and_roundtrip_ini) {
    SetModLanguageByCode("en");
    ModConfig cfg;
    ASSERT(cfg.beaconVolume == 50);
    // All 20 default bindings must be valid and mutually distinct
    ASSERT_INT_EQ((int)MOD_ACT_COUNT, 20);
    for (int i = 0; i < MOD_ACT_COUNT; ++i) {
        ASSERT(!cfg.keys[i].IsUnbound());
        for (int j = i + 1; j < MOD_ACT_COUNT; ++j) {
            ASSERT(cfg.keys[i] != cfg.keys[j]);
        }
    }
    ASSERT(cfg.keys[MOD_ACT_MENU].vk == VK_F2);
    ASSERT(!cfg.keys[MOD_ACT_MENU].ctrl);
    ASSERT(cfg.keys[MOD_ACT_DETAIL_1].vk == '1' && cfg.keys[MOD_ACT_DETAIL_1].ctrl);
    ASSERT(cfg.keys[MOD_ACT_DETAIL_2].vk == '2' && cfg.keys[MOD_ACT_DETAIL_2].ctrl);
    ASSERT(cfg.keys[MOD_ACT_DETAIL_3].vk == '3' && cfg.keys[MOD_ACT_DETAIL_3].ctrl);
    ASSERT(cfg.keys[MOD_ACT_DETAIL_4].vk == '4' && cfg.keys[MOD_ACT_DETAIL_4].ctrl);
    ASSERT(cfg.keys[MOD_ACT_DETAIL_LIST].vk == '0' && cfg.keys[MOD_ACT_DETAIL_LIST].ctrl);

    // Modify volume & bindings, serialize, parse back, and verify exact roundtrip
    cfg.beaconVolume = 85;
    cfg.keys[MOD_ACT_MENU]       = { VK_F9, false, false, false };
    cfg.keys[MOD_ACT_POI_NEXT]   = { VK_NUMPAD6, true, true, false };
    cfg.keys[MOD_ACT_POI_PREV]   = { 0xE2, false, false, true };
    cfg.keys[MOD_ACT_MENU_INFO]  = KeyBinding{}; // unbound

    std::string ini = SerializeModConfig(cfg);
    ModConfig parsed;
    ParseModConfig(ini, parsed);
    ASSERT(parsed.beaconVolume == 85);
    ASSERT(parsed.keys[MOD_ACT_MENU]      == cfg.keys[MOD_ACT_MENU]);
    ASSERT(parsed.keys[MOD_ACT_POI_NEXT]  == cfg.keys[MOD_ACT_POI_NEXT]);
    ASSERT(parsed.keys[MOD_ACT_POI_PREV]  == cfg.keys[MOD_ACT_POI_PREV]);
    ASSERT(parsed.keys[MOD_ACT_MENU_INFO].IsUnbound());

    // Broken config with mod_menu=None and out-of-range volume clamps safely
    ModConfig clamped;
    ParseModConfig("[Audio]\nbeacon_volume=999\n[Keybindings]\nmod_menu=None\n", clamped);
    ASSERT(clamped.beaconVolume == 100);
    ASSERT(clamped.keys[MOD_ACT_MENU] == DefaultKeyBinding(MOD_ACT_MENU));

    ParseModConfig("beacon_volume=-40\n", clamped);
    ASSERT(clamped.beaconVolume == 0);
}

TEST(mod_config_conflict_resolution_and_matching) {
    SetModLanguageByCode("en");
    ModConfig cfg;

    // Exact modifier matching distinguishes ] vs Ctrl+]
    ASSERT((int)cfg.MatchPressed(VK_OEM_6, false, false, false) == (int)MOD_ACT_POI_NEXT);
    ASSERT((int)cfg.MatchPressed(VK_OEM_6, true,  false, false) == (int)MOD_ACT_CAT_NEXT);
    ASSERT((int)cfg.MatchPressed(VK_OEM_6, false, true,  false) == (int)MOD_ACT_COUNT);

    // Binding POI_NEXT onto POI_PREV's key unbinds POI_PREV
    bool swapped = false;
    int conflict = cfg.SetBinding(MOD_ACT_POI_NEXT, DefaultKeyBinding(MOD_ACT_POI_PREV), &swapped);
    ASSERT(conflict == (int)MOD_ACT_POI_PREV);
    ASSERT(!swapped);
    ASSERT(cfg.keys[MOD_ACT_POI_PREV].IsUnbound());
    ASSERT(cfg.keys[MOD_ACT_POI_NEXT] == DefaultKeyBinding(MOD_ACT_POI_PREV));

    // Binding HELP onto MOD_ACT_MENU's key (F2) SWAPS so Mod Menu never becomes unreachable
    conflict = cfg.SetBinding(MOD_ACT_HELP, DefaultKeyBinding(MOD_ACT_MENU), &swapped);
    ASSERT(conflict == (int)MOD_ACT_MENU);
    ASSERT(swapped);
    ASSERT(cfg.keys[MOD_ACT_HELP].vk == VK_F2);
    ASSERT(cfg.keys[MOD_ACT_MENU].vk == VK_F1);

    // Dynamic F1 help text reflects custom bindings and switches cleanly to zh-Hans
    std::string helpEn = FormatDynamicHelpText(cfg);
    ASSERT(helpEn.find("F1: Open Mod Settings") != std::string::npos);
    ASSERT(helpEn.find("F2: Speak Keybindings") != std::string::npos);

    SetModLanguageByCode("zh-Hans");
    std::string helpZh = FormatDynamicHelpText(cfg);
    ASSERT(helpZh.find("F1: \xE6\x89\x93\xE5\xBC\x80\xE6\xA8\xA1\xE7\xBB\x84\xE8\xAE\xBE\xE7\xBD\xAE") != std::string::npos);
    SetModLanguageByCode("en");
}

TEST(mod_config_beacon_volume_formatting) {
    SetModLanguageByCode("en");
    ASSERT_STR_EQ(FormatBeaconVolumeValue(0).c_str(), "Muted");
    ASSERT_STR_EQ(FormatBeaconVolumeValue(-5).c_str(), "Muted");
    ASSERT_STR_EQ(FormatBeaconVolumeValue(50).c_str(), "50%");
    ASSERT_STR_EQ(FormatBeaconVolumeValue(100).c_str(), "100%");
    ASSERT_STR_EQ(FormatBeaconVolumeValue(150).c_str(), "100%");

    SetModLanguageByCode("zh-Hans");
    ASSERT_STR_EQ(FormatBeaconVolumeValue(0).c_str(), "\xE9\x9D\x99\xE9\x9F\xB3"); // 静音
    SetModLanguageByCode("en");
}

TEST(summoning_brazier_newest_visible_instance_beyond_eight) {
    // Reproduces the 9th-open Summoning Brazier leak: 8 hidden instances (0..7) + 1 visible (8).
    int probes = 0;
    int idx9 = SelectNewestVisibleIndex(9, 512, [&](int n) { probes++; return n == 8; });
    ASSERT_INT_EQ(idx9, 8);
    ASSERT_INT_EQ(probes, 1); // Found on first probe scanning backwards from newest

    // Still works after 600 leaked instances (beyond maxScan=512), still O(1) for newest
    probes = 0;
    int idx600 = SelectNewestVisibleIndex(600, 512, [&](int n) { probes++; return n == 599; });
    ASSERT_INT_EQ(idx600, 599);
    ASSERT_INT_EQ(probes, 1);

    // Older visible instance (e.g. bookshelf obj_library at index 0 among 12 instances)
    int idxOld = SelectNewestVisibleIndex(12, 512, [](int n) { return n == 0; });
    ASSERT_INT_EQ(idxOld, 0);

    // Prefers newest visible if multiple ever have showme=1
    int idxBoth = SelectNewestVisibleIndex(15, 512, [](int n) { return n == 2 || n == 11; });
    ASSERT_INT_EQ(idxBoth, 11);

    // None visible -> -1
    ASSERT_INT_EQ(SelectNewestVisibleIndex(20, 512, [](int) { return false; }), -1);
    ASSERT_INT_EQ(SelectNewestVisibleIndex(0, 512, [](int) { return true; }), -1);
}

TEST(decoration_menu_state_subheaders_nodes_and_star) {
    // Verified state values: 0 = Main, 1 = Add Decoration, 3 = Reset Castle Layout
    ASSERT(DecMenuStateSubheaderKey(0) == nullptr);
    ASSERT_STR_EQ(DecMenuStateSubheaderKey(1), "L_MENU_DEC_ADD_DECORATION");
    ASSERT_STR_EQ(DecMenuStateSubheaderFallback(1), "Add Decoration");
    ASSERT(DecMenuStateSubheaderKey(2) == nullptr);
    ASSERT_STR_EQ(DecMenuStateSubheaderKey(3), "L_MENU_DEC_RESETCASTLE");
    ASSERT_STR_EQ(DecMenuStateSubheaderFallback(3), "Reset Castle Layout");

    // Distinct structural node IDs across state transitions even when both cursors are on slot 1
    std::string mainSlot1 = DecMenuNodeId("decm:", 0, 1, 1, 15);
    std::string addSlot1  = DecMenuNodeId("decm:", 1, 1, 1, 14);
    std::string rstSlot1  = DecMenuNodeId("decm:", 3, 1, 1, 2);
    ASSERT_STR_EQ(mainSlot1.c_str(), "decm:0:1:1");
    ASSERT_STR_EQ(addSlot1.c_str(),  "decm:1:1:1");
    ASSERT_STR_EQ(rstSlot1.c_str(),  "decm:3:1:1");
    ASSERT(mainSlot1 != addSlot1);
    ASSERT(mainSlot1 != rstSlot1);
    ASSERT_STR_EQ(DecMenuNodeId("decm:", 1, 1, 1, 0).c_str(), "decm:1:empty");

    // Walk-speed active indicator detection
    ASSERT(DecMenuRowHasCurrentStar("[decor_speedup] Double Walk Speed[yellowstar]"));
    ASSERT(!DecMenuRowHasCurrentStar("[decor_slowdownG] Normal Walk Speed"));
    ASSERT(!DecMenuRowHasCurrentStar(nullptr));
}

TEST(detail_sections_item_and_creature_formatting_and_rebind) {
    SetModLanguageByCode("en");

    // Unsupported screen
    DetailSections empty;
    ASSERT_STR_EQ(FormatDetailSectionSpoken(empty, 1).c_str(), "No detail sections on this screen.");
    std::string defKeys[4] = { "Ctrl + 1", "Ctrl + 2", "Ctrl + 3", "Ctrl + 4" };
    ASSERT_STR_EQ(FormatDetailSectionListSpoken(empty, defKeys).c_str(), "No detail sections on this screen.");

    // Blacksmith / item screen layout (1=Description, 2=Quantity, 3=Cost, 4=Name)
    DetailSections item;
    item.Set(1, Tr(MSTR_DSEC_DESCRIPTION), "Socket into an artifact to increase Attack by 15%.");
    item.Set(2, Tr(MSTR_DSEC_QUANTITY),    "Quantity 7");
    item.Set(3, Tr(MSTR_DSEC_COST),        "Cost: 100 Brimstone, you have 3734.");
    item.Set(4, Tr(MSTR_DSEC_NAME),        "Red Amber");
    ASSERT_STR_EQ(FormatDetailSectionSpoken(item, 1).c_str(), "Socket into an artifact to increase Attack by 15%.");
    ASSERT_STR_EQ(FormatDetailSectionSpoken(item, 2).c_str(), "Quantity 7");
    ASSERT_STR_EQ(FormatDetailSectionSpoken(item, 3).c_str(), "Cost: 100 Brimstone, you have 3734.");
    ASSERT_STR_EQ(FormatDetailSectionSpoken(item, 4).c_str(), "Red Amber");
    ASSERT_STR_EQ(FormatDetailSectionListSpoken(item, defKeys).c_str(),
                  "Ctrl + 1: Description, Ctrl + 2: Quantity, Ctrl + 3: Cost, Ctrl + 4: Name.");

    // Missing slot reports "<Label>: Not available here."
    DetailSections noCost;
    noCost.Set(1, Tr(MSTR_DSEC_DESCRIPTION), "Increases Defense.");
    noCost.Set(2, Tr(MSTR_DSEC_QUANTITY),    "Tier 3");
    noCost.Set(3, Tr(MSTR_DSEC_COST),        "");
    noCost.Set(4, Tr(MSTR_DSEC_NAME),        "Shield");
    ASSERT_STR_EQ(FormatDetailSectionSpoken(noCost, 3).c_str(), "Cost: Not available here.");

    // Creature sheet layout with rebound Alt+1..4 keys
    DetailSections crit;
    crit.Set(1, Tr(MSTR_DSEC_IDENTITY), "Dread Hound, Level 15, Death, Hound.");
    crit.Set(2, Tr(MSTR_DSEC_TRAITS),   "Innate Trait: Bloodlust: Attacks deal 30% more damage.");
    crit.Set(3, Tr(MSTR_DSEC_STATS),    "Health 420, Attack 210, Intelligence 90, Defense 150, Speed 180.");
    crit.Set(4, Tr(MSTR_DSEC_EXTRA),    "Artifact: Sword, Tier 5.");
    std::string altKeys[4] = { "Alt + 1", "Alt + 2", "Alt + 3", "Alt + 4" };
    ASSERT_STR_EQ(FormatDetailSectionListSpoken(crit, altKeys).c_str(),
                  "Alt + 1: Identity, Alt + 2: Traits, Alt + 3: Stats, Alt + 4: Extra info.");
    ASSERT_STR_EQ(FormatDetailSectionSpoken(crit, 3).c_str(),
                  "Health 420, Attack 210, Intelligence 90, Defense 150, Speed 180.");

    // Rebinding Detail Section 1..4 & List round-trips cleanly through INI
    ModConfig cfg;
    cfg.SetBinding(MOD_ACT_DETAIL_1,    { '1', false, false, true });
    cfg.SetBinding(MOD_ACT_DETAIL_LIST, { '0', false, false, true });
    std::string ini = SerializeModConfig(cfg);
    ModConfig loaded;
    ParseModConfig(ini, loaded);
    ASSERT(loaded.keys[MOD_ACT_DETAIL_1]    == KeyBinding({ '1', false, false, true }));
    ASSERT(loaded.keys[MOD_ACT_DETAIL_LIST] == KeyBinding({ '0', false, false, true }));
    ASSERT((int)loaded.MatchPressed('1', false, false, true) == (int)MOD_ACT_DETAIL_1);
    ASSERT((int)loaded.MatchPressed('0', false, false, true) == (int)MOD_ACT_DETAIL_LIST);
}

TEST(mono_beacon_mode_config_and_ini_roundtrip) {
    SetModLanguageByCode("en");

    ModConfig cfg;
    ASSERT_INT_EQ(cfg.beaconMode, BEACON_MODE_STEREO);
    ASSERT_STR_EQ(BeaconModeToIniToken(cfg.beaconMode), "stereo");
    ASSERT_STR_EQ(FormatBeaconModeValue(cfg.beaconMode).c_str(), "Stereo");
    ASSERT_STR_EQ(FormatBeaconModeValue(BEACON_MODE_MONO_TURNS).c_str(), "Mono, turn tones");

    // Round-trip mono mode through INI
    cfg.beaconMode = BEACON_MODE_MONO_TURNS;
    std::string ini = SerializeModConfig(cfg);
    ASSERT(ini.find("beacon_mode=mono") != std::string::npos);
    ModConfig loaded;
    ParseModConfig(ini, loaded);
    ASSERT_INT_EQ(loaded.beaconMode, BEACON_MODE_MONO_TURNS);

    // Token parser variants & fallback
    ASSERT_INT_EQ(ParseBeaconModeToken("mono"), BEACON_MODE_MONO_TURNS);
    ASSERT_INT_EQ(ParseBeaconModeToken("MONO"), BEACON_MODE_MONO_TURNS);
    ASSERT_INT_EQ(ParseBeaconModeToken("turn_tones"), BEACON_MODE_MONO_TURNS);
    ASSERT_INT_EQ(ParseBeaconModeToken("1"), BEACON_MODE_MONO_TURNS);
    ASSERT_INT_EQ(ParseBeaconModeToken("stereo"), BEACON_MODE_STEREO);
    ASSERT_INT_EQ(ParseBeaconModeToken("0"), BEACON_MODE_STEREO);
    ASSERT_INT_EQ(ParseBeaconModeToken("unknown"), BEACON_MODE_STEREO);

    // ResetDefaults restores Stereo
    loaded.ResetDefaults();
    ASSERT_INT_EQ(loaded.beaconMode, BEACON_MODE_STEREO);
}

TEST(mono_leg_steps_turn_tones_and_direction_formatting) {
    SetModLanguageByCode("en");

    // L-shaped path: 4 tiles south, then 2 tiles east (turn at index 4)
    std::vector<PathTile> lPath = {
        {0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 4}, {1, 4}, {2, 4}
    };
    int wpIdx = -1, legSteps = -1;
    bool hasNextTurn = false;
    ExtractLegInfo(lPath, wpIdx, legSteps, hasNextTurn);
    ASSERT_INT_EQ(wpIdx, 4);
    ASSERT_INT_EQ(legSteps, 4);
    ASSERT(hasNextTurn);

    // Final straight leg: 2 tiles east to destination (no turn after)
    std::vector<PathTile> finalLeg = { {0, 4}, {1, 4}, {2, 4} };
    ExtractLegInfo(finalLeg, wpIdx, legSteps, hasNextTurn);
    ASSERT_INT_EQ(wpIdx, 2);
    ASSERT_INT_EQ(legSteps, 2);
    ASSERT(!hasNextTurn);

    // Single-tile path (already arrived)
    std::vector<PathTile> arrived = { {2, 4} };
    ExtractLegInfo(arrived, wpIdx, legSteps, hasNextTurn);
    ASSERT_INT_EQ(wpIdx, 0);
    ASSERT_INT_EQ(legSteps, 0);
    ASSERT(!hasNextTurn);

    // Ascending turn warning tones at 3, 2, 1 steps strictly before a turn
    ASSERT(TurnWarningToneFreq(4, true) == 0.0);
    double f3 = TurnWarningToneFreq(3, true);
    double f2 = TurnWarningToneFreq(2, true);
    double f1 = TurnWarningToneFreq(1, true);
    ASSERT(f3 > 0.0 && f2 > f3 && f1 > f2);
    ASSERT(TurnWarningToneFreq(0, true) == 0.0);

    // Same 3-step ascending countdown tones play when approaching the final destination too
    ASSERT(TurnWarningToneFreq(4, false) == 0.0);
    ASSERT(TurnWarningToneFreq(3, false) == f3);
    ASSERT(TurnWarningToneFreq(2, false) == f2);
    ASSERT(TurnWarningToneFreq(1, false) == f1);
    ASSERT(TurnWarningToneFreq(0, false) == 0.0);

    // Arrival messages put "Face <direction>" at the beginning in both Stereo and Mono modes
    ASSERT_STR_EQ(TrFmt(MSTR_POI_ARRIVED_STAND_FACE, "Sabon", "north").c_str(),
                  "Face north and interact. Arrived at Sabon");
    ASSERT_STR_EQ(TrFmt(MSTR_POI_ARRIVED_FACE, "Sabon", "east").c_str(),
                  "Face east to interact. Arrived at Sabon");
    ASSERT_STR_EQ(TrFmt(MSTR_POI_ARRIVED_ONLY_FACE, "west").c_str(),
                  "Face west. Arrived");

    // Stereo vs Mono direction prompt formatting
    ASSERT_STR_EQ(FormatGuideDirectionSpoken("south", 4, false).c_str(), "Go south");
    ASSERT_STR_EQ(FormatGuideDirectionSpoken("south", 4, true).c_str(),  "south 4");
    ASSERT_STR_EQ(FormatGuideDirectionSpoken("east",  1, true).c_str(),  "east 1");
    ASSERT_STR_EQ(FormatGuideDirectionSpoken("west",  0, true).c_str(),  "west");
    ASSERT_STR_EQ(FormatGuideDirectionSpoken("here",  0, true).c_str(),  "");

    // Localized formatting (German)
    SetModLanguageByCode("de");
    ASSERT_STR_EQ(FormatGuideDirectionSpoken("south", 4, false).c_str(), "Geh nach Süden");
    ASSERT_STR_EQ(FormatGuideDirectionSpoken("south", 4, true).c_str(),  "Süden 4");
    SetModLanguageByCode("en");
}

TEST(astar_blocked_castle_long_detour_within_expanded_cap) {
    // 90x90 castle-scale room with a U-shaped barrier (simulating a blocked corridor forcing
    // a wide detour around a dead-end pocket) that exhausts the old 5000 state cap under
    // 4-direction A* but succeeds cleanly under NAV_ASTAR_MAX_EXPANSIONS (20000).
    auto walk = [](int x, int y) {
        if (x == 45 && y >= 5 && y <= 75) return false;   // long vertical wall/decoration barrier
        if (y == 5  && x >= 20 && x <= 45) return false;  // top lip of dead-end pocket
        if (y == 75 && x >= 20 && x <= 45) return false;  // bottom lip of dead-end pocket
        return true;
    };
    // Old 5000 cap fails on this detour
    auto oldCapPath = FindPathAStarBox(40, 40, 50, 40, 50, 40, 90, 90, walk, 5000);
    ASSERT(oldCapPath.empty());

    // Expanded default cap (20000) finds the valid detour around the barrier
    auto path = FindPathAStarBox(40, 40, 50, 40, 50, 40, 90, 90, walk);
    ASSERT(path.size() > 50);
    ASSERT_INT_EQ(path.front().x, 40);
    ASSERT_INT_EQ(path.front().y, 40);
    ASSERT_INT_EQ(path.back().x, 50);
    ASSERT_INT_EQ(path.back().y, 40);
    for (size_t i = 1; i < path.size(); i++) {
        ASSERT(walk(path[i].x, path[i].y));
        ASSERT_INT_EQ(abs(path[i].x - path[i-1].x) + abs(path[i].y - path[i-1].y), 1);
    }
}

TEST(astar_require_exact_goal_rejects_blocked_stand_spot) {
    // Fixed standing spot at (6, 4) blocked by a placed castle decoration
    auto blockedSpot = [](int x, int y) { return !(x == 6 && y == 4); };

    // requireExactGoal=true MUST return empty rather than routing to adjacent (5, 4)
    auto blockedPath = FindPathAStarBox(2, 4, 6, 4, 6, 4, 12, 10, blockedSpot,
                                        NAV_ASTAR_MAX_EXPANSIONS, -1, true, false);
    ASSERT(blockedPath.empty());

    // Even when starting 1 tile away from the blocked stand spot, requireExactGoal=true returns empty
    auto adjToBlocked = FindPathAStarBox(5, 4, 6, 4, 6, 4, 12, 10, blockedSpot,
                                         NAV_ASTAR_MAX_EXPANSIONS, -1, true, false);
    ASSERT(adjToBlocked.empty());

    // When player is already standing on the exact spot, returns size 1 (arrived)
    auto onSpot = FindPathAStarBox(6, 4, 6, 4, 6, 4, 12, 10, blockedSpot,
                                   NAV_ASTAR_MAX_EXPANSIONS, -1, true, false);
    ASSERT_INT_EQ((int)onSpot.size(), 1);
    ASSERT_INT_EQ(onSpot[0].x, 6);
    ASSERT_INT_EQ(onSpot[0].y, 4);

    // When the spot is walkable, routes directly onto (6, 4)
    auto openSpot = [](int, int) { return true; };
    auto validPath = FindPathAStarBox(2, 4, 6, 4, 6, 4, 12, 10, openSpot,
                                      NAV_ASTAR_MAX_EXPANSIONS, -1, true, false);
    ASSERT(validPath.size() == 5);
    ASSERT_INT_EQ(validPath.back().x, 6);
    ASSERT_INT_EQ(validPath.back().y, 4);
}

TEST(astar_exact_bbox_surrounded_by_decorations_returns_empty) {
    // 1x1 NPC at (6, 5) completely surrounded on all 4 cardinal sides by placed decorations
    auto surrounded1x1 = [](int x, int y) {
        if (x == 6 && y == 5) return false; // NPC itself
        if ((x == 5 && y == 5) || (x == 7 && y == 5) ||
            (x == 6 && y == 4) || (x == 6 && y == 6)) return false; // blocking decorations
        return true;
    };
    // With exact bbox known (allowSolidPerimeterFlood=false), must report unreachable (empty)
    auto p1 = FindPathAStarBox(2, 5, 6, 5, 6, 5, 12, 10, surrounded1x1,
                               NAV_ASTAR_MAX_EXPANSIONS, -1, false, false);
    ASSERT(p1.empty());

    // Opening one cardinal side (south at (6, 6)) makes it reachable again
    auto oneSideOpen = [](int x, int y) {
        if (x == 6 && y == 5) return false;
        if ((x == 5 && y == 5) || (x == 7 && y == 5) || (x == 6 && y == 4)) return false;
        return true;
    };
    auto p2 = FindPathAStarBox(2, 5, 6, 5, 6, 5, 12, 10, oneSideOpen,
                               NAV_ASTAR_MAX_EXPANSIONS, -1, false, false);
    ASSERT(p2.size() >= 2);
    ASSERT_INT_EQ(p2.back().x, 6);
    ASSERT_INT_EQ(p2.back().y, 6);

    // 2x2 solid station [6..7]x[4..5] with every cardinal edge blocked by decorations -> empty
    auto surrounded2x2 = [](int x, int y) {
        if (x >= 5 && x <= 8 && y >= 3 && y <= 6) return false;
        return true;
    };
    auto p3 = FindPathAStarBox(1, 5, 6, 4, 7, 5, 12, 10, surrounded2x2,
                               NAV_ASTAR_MAX_EXPANSIONS, -1, false, false);
    ASSERT(p3.empty());
}

TEST(path_blocked_i18n_all_languages) {
    for (int lang = 0; lang < MOD_LANG_COUNT; lang++) {
        const char* s = TrLang(MSTR_POI_PATH_BLOCKED, lang);
        ASSERT(s != NULL && s[0] != '\0');
    }
    SetModLanguageByCode("en");
    ASSERT_STR_EQ(Tr(MSTR_POI_PATH_BLOCKED), "Path blocked");
    SetModLanguageByCode("de");
    ASSERT_STR_EQ(Tr(MSTR_POI_PATH_BLOCKED), "Weg blockiert");
    SetModLanguageByCode("en");
}

// ============================================================
// Controller (gamepad) support — gamepad.h + controller bindings in mod_config.h
// ============================================================

TEST(gamepad_style_detection_all_controller_families) {
    // Xbox family / XInput / Steam Input / unknown pads -> Xbox naming
    ASSERT_INT_EQ(DetectGamepadStyle("XInput STANDARD GAMEPAD"), GP_STYLE_XBOX);
    ASSERT_INT_EQ(DetectGamepadStyle("Xbox 360 Controller"), GP_STYLE_XBOX);
    ASSERT_INT_EQ(DetectGamepadStyle("Xbox Wireless Controller"), GP_STYLE_XBOX);
    ASSERT_INT_EQ(DetectGamepadStyle("Controller (Xbox One For Windows)"), GP_STYLE_XBOX);
    ASSERT_INT_EQ(DetectGamepadStyle("Steam Virtual Gamepad"), GP_STYLE_XBOX);
    ASSERT_INT_EQ(DetectGamepadStyle("8BitDo SN30 Pro"), GP_STYLE_XBOX);
    ASSERT_INT_EQ(DetectGamepadStyle("Logitech Dual Action"), GP_STYLE_XBOX);
    ASSERT_INT_EQ(DetectGamepadStyle(""), GP_STYLE_XBOX);
    // PlayStation family (DirectInput product strings)
    ASSERT_INT_EQ(DetectGamepadStyle("Wireless Controller"), GP_STYLE_PLAYSTATION);
    ASSERT_INT_EQ(DetectGamepadStyle("DualSense Wireless Controller"), GP_STYLE_PLAYSTATION);
    ASSERT_INT_EQ(DetectGamepadStyle("DUALSHOCK 4 Wireless Controller"), GP_STYLE_PLAYSTATION);
    ASSERT_INT_EQ(DetectGamepadStyle("PS4 Controller"), GP_STYLE_PLAYSTATION);
    ASSERT_INT_EQ(DetectGamepadStyle("PS5 Controller"), GP_STYLE_PLAYSTATION);
    ASSERT_INT_EQ(DetectGamepadStyle("PLAYSTATION(R)3 Controller"), GP_STYLE_PLAYSTATION);
    ASSERT_INT_EQ(DetectGamepadStyle("Sony Interactive Entertainment Controller"), GP_STYLE_PLAYSTATION);
    // Nintendo family
    ASSERT_INT_EQ(DetectGamepadStyle("Nintendo Switch Pro Controller"), GP_STYLE_NINTENDO);
    ASSERT_INT_EQ(DetectGamepadStyle("Pro Controller"), GP_STYLE_NINTENDO);
    ASSERT_INT_EQ(DetectGamepadStyle("Joy-Con (L/R)"), GP_STYLE_NINTENDO);
    // An XInput wrapper naming the PS pad still behaves (and is labelled) like an Xbox pad
    ASSERT_INT_EQ(DetectGamepadStyle("XInput PS4 wrapper"), GP_STYLE_XBOX);
    ASSERT_STR_EQ(GpStyleName(GP_STYLE_XBOX), "Xbox");
    ASSERT_STR_EQ(GpStyleName(GP_STYLE_PLAYSTATION), "PlayStation");
    ASSERT_STR_EQ(GpStyleName(GP_STYLE_NINTENDO), "Nintendo");
}

TEST(gamepad_button_names_follow_controller_family) {
    SetModLanguageByCode("en");
    // Same physical position, label printed on each family's controller
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE1, GP_STYLE_XBOX).c_str(), "A");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE1, GP_STYLE_PLAYSTATION).c_str(), "Cross");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE1, GP_STYLE_NINTENDO).c_str(), "B");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE2, GP_STYLE_XBOX).c_str(), "B");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE2, GP_STYLE_PLAYSTATION).c_str(), "Circle");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE2, GP_STYLE_NINTENDO).c_str(), "A");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE3, GP_STYLE_PLAYSTATION).c_str(), "Square");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_FACE4, GP_STYLE_PLAYSTATION).c_str(), "Triangle");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_LT, GP_STYLE_XBOX).c_str(), "LT");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_LT, GP_STYLE_PLAYSTATION).c_str(), "L2");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_LT, GP_STYLE_NINTENDO).c_str(), "ZL");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_RB, GP_STYLE_PLAYSTATION).c_str(), "R1");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_START, GP_STYLE_XBOX).c_str(), "Menu");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_START, GP_STYLE_PLAYSTATION).c_str(), "Options");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_START, GP_STYLE_NINTENDO).c_str(), "Plus");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_BACK, GP_STYLE_NINTENDO).c_str(), "Minus");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_RS, GP_STYLE_PLAYSTATION).c_str(), "R3");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_RS, GP_STYLE_XBOX).c_str(), "Right stick click");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_DPAD_UP, GP_STYLE_NINTENDO).c_str(), "D-pad up");
    // Every button has a non-empty name in every family and every language
    for (int lang = 0; lang < MOD_LANG_COUNT; lang++) {
        SetModLanguageIndex(lang);
        for (int st = 0; st < GP_STYLE_COUNT; st++) {
            for (int b = 0; b < GP_BUTTON_COUNT; b++) {
                ASSERT(!GpButtonSpokenName(b, (GpStyle)st).empty());
            }
        }
    }
    SetModLanguageByCode("de");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_DPAD_LEFT, GP_STYLE_XBOX).c_str(), "Steuerkreuz links");
    SetModLanguageByCode("en");
    GamepadBinding combo; combo.button = GP_RB; combo.mod = true;
    ASSERT_STR_EQ(FormatGamepadBindingSpoken(combo, GP_STYLE_XBOX).c_str(), "LT + RB");
    ASSERT_STR_EQ(FormatGamepadBindingSpoken(combo, GP_STYLE_PLAYSTATION).c_str(), "L2 + R1");
    ASSERT_STR_EQ(FormatGamepadBindingSpoken(combo, GP_STYLE_NINTENDO).c_str(), "ZL + R");
    ASSERT_STR_EQ(FormatGamepadBindingSpoken(GamepadBinding{}, GP_STYLE_XBOX).c_str(), Tr(MSTR_MODMENU_NOT_BOUND));
}

TEST(gamepad_gm_constants_and_game_button_rules) {
    // GameMaker gp_* constants: gp_face1 = 32769 ... gp_padr = 32784
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_FACE1), 32769);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_FACE2), 32770);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_FACE4), 32772);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_LB), 32773);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_LT), 32775);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_BACK), 32777);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_START), 32778);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_RS), 32780);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_DPAD_UP), 32781);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_DPAD_DOWN), 32782);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_DPAD_LEFT), 32783);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_DPAD_RIGHT), 32784);
    ASSERT_INT_EQ(GpButtonToGmConstant(-1), -1);
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_RSTICK_UP), -1);      // virtual buttons have no gp_* constant
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_RSTICK_RIGHT), -1);
    ASSERT_INT_EQ(GM_GP_AXIS_RH, 32787);
    ASSERT_INT_EQ(GM_GP_AXIS_RV, 32788);
    for (int b = GP_RSTICK_UP; b <= GP_RSTICK_RIGHT; b++) ASSERT(!GpIsGameButton(b)); // hidden from the game
    ASSERT_INT_EQ(GpButtonToGmConstant(GP_BUTTON_COUNT), -1);
    ASSERT_INT_EQ(GM_GP_AXIS_LH, 32785);
    ASSERT_INT_EQ(GM_GP_AXIS_LV, 32786);
    // The buttons the game maps to W A S D E Q F (from obj_resolution_Step_0)
    for (int b = GP_FACE1; b <= GP_FACE4; b++) ASSERT(GpIsGameButton(b));
    for (int b = GP_DPAD_UP; b <= GP_DPAD_RIGHT; b++) ASSERT(GpIsGameButton(b));
    ASSERT(!GpIsGameButton(GP_LB));
    ASSERT(!GpIsGameButton(GP_RB));
    ASSERT(!GpIsGameButton(GP_LT));
    ASSERT(!GpIsGameButton(GP_RT));
    ASSERT(!GpIsGameButton(GP_BACK));
    ASSERT(!GpIsGameButton(GP_START));
    ASSERT(!GpIsGameButton(GP_LS));
    ASSERT(!GpIsGameButton(GP_RS));
    ASSERT_INT_EQ(kGpMappedGameKeys[0], 'W');
    ASSERT_INT_EQ(kGpMappedGameKeys[1], 'A');
    ASSERT_INT_EQ(kGpMappedGameKeys[2], 'S');
    ASSERT_INT_EQ(kGpMappedGameKeys[3], 'D');
    ASSERT_INT_EQ(kGpMappedGameKeys[4], 'E');
    ASSERT_INT_EQ(kGpMappedGameKeys[5], 'Q');
    ASSERT_INT_EQ(kGpMappedGameKeys[6], 'F');
    // Validity: bare game buttons need the modifier; the modifier itself is never a binding
    GamepadBinding b;
    b.button = GP_FACE1; b.mod = false; ASSERT(!GpBindingIsValid(b));
    b.mod = true;                        ASSERT(GpBindingIsValid(b));
    b.button = GP_RB; b.mod = false;     ASSERT(GpBindingIsValid(b));
    b.button = GP_LT; b.mod = false;     ASSERT(!GpBindingIsValid(b));
    b.button = GP_LT; b.mod = true;      ASSERT(!GpBindingIsValid(b));
    ASSERT(GpBindingIsValid(GamepadBinding{}));
}

TEST(gamepad_binding_ini_tokens_roundtrip_and_aliases) {
    for (int b = 0; b < GP_BUTTON_COUNT; b++) {
        for (int m = 0; m < 2; m++) {
            GamepadBinding in; in.button = b; in.mod = (m == 1);
            if (!GpBindingIsValid(in)) continue;
            std::string tok = SerializeGamepadBinding(in);
            GamepadBinding out;
            ASSERT(ParseGamepadBinding(tok, out));
            ASSERT(out == in);
        }
    }
    GamepadBinding g;
    ASSERT(ParseGamepadBinding("LT+RB", g));       ASSERT_INT_EQ(g.button, GP_RB); ASSERT(g.mod);
    ASSERT(ParseGamepadBinding(" lt + dpadup ", g)); ASSERT_INT_EQ(g.button, GP_DPAD_UP); ASSERT(g.mod);
    ASSERT(ParseGamepadBinding("L2+Cross", g));    ASSERT_INT_EQ(g.button, GP_FACE1); ASSERT(g.mod);
    ASSERT(ParseGamepadBinding("ZL+Plus", g));     ASSERT_INT_EQ(g.button, GP_START); ASSERT(g.mod);
    ASSERT(ParseGamepadBinding("R1", g));          ASSERT_INT_EQ(g.button, GP_RB); ASSERT(!g.mod);
    ASSERT(ParseGamepadBinding("Options", g));     ASSERT_INT_EQ(g.button, GP_START);
    ASSERT(ParseGamepadBinding("Share", g));       ASSERT_INT_EQ(g.button, GP_BACK);
    ASSERT(ParseGamepadBinding("R3", g));          ASSERT_INT_EQ(g.button, GP_RS);
    ASSERT(ParseGamepadBinding("None", g));        ASSERT(g.IsUnbound());
    ASSERT_STR_EQ(SerializeGamepadBinding(GamepadBinding{}).c_str(), "None");
    GamepadBinding keep; keep.button = GP_RT;
    g = keep;
    ASSERT(!ParseGamepadBinding("A", g));          // bare game button rejected
    ASSERT(!ParseGamepadBinding("DpadUp", g));
    ASSERT(!ParseGamepadBinding("LT", g));         // the modifier alone
    ASSERT(!ParseGamepadBinding("LT+LT", g));
    ASSERT(!ParseGamepadBinding("RB+A", g));       // only LT can be the modifier
    ASSERT(!ParseGamepadBinding("LT+RB+A", g));
    ASSERT(!ParseGamepadBinding("Banana", g));
    ASSERT(!ParseGamepadBinding("", g));
    ASSERT(g == keep);                             // failed parses leave the binding untouched
}

TEST(gamepad_default_bindings_valid_unique_and_free_of_game_buttons) {
    ModConfig cfg;
    ASSERT(cfg.controllerEnabled);
    int bound = 0;
    for (int i = 0; i < MOD_ACT_COUNT; i++) {
        const GamepadBinding& a = cfg.pads[i];
        ASSERT(GpBindingIsValid(a));
        if (a.IsUnbound()) continue;
        bound++;
        // A bare default never uses a button the game reacts to
        if (!a.mod) ASSERT(!GpIsGameButton(a.button));
        for (int j = i + 1; j < MOD_ACT_COUNT; j++) {
            if (!cfg.pads[j].IsUnbound()) ASSERT(!(cfg.pads[j] == a));
        }
    }
    ASSERT_INT_EQ(bound, MOD_ACT_COUNT - 1); // everything except the debug toggle
    ASSERT(cfg.pads[MOD_ACT_DEBUG_TOGGLE].IsUnbound());
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_MENU].button, GP_START);
    ASSERT(cfg.pads[MOD_ACT_MENU].mod);
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_POI_NEXT].button, GP_RB);
    ASSERT(!cfg.pads[MOD_ACT_POI_NEXT].mod);
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_POI_PREV].button, GP_LB);
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_CAT_NEXT].button, GP_RB);
    ASSERT(cfg.pads[MOD_ACT_CAT_NEXT].mod);
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_QUEST_INFO].button, GP_RSTICK_UP);
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_PARTY_STATS].button, GP_RSTICK_RIGHT);
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_REALM_EFFECTS].button, GP_RSTICK_DOWN);
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_MENU_INFO].button, GP_RSTICK_LEFT);
    // Walking controls (D-pad, left stick) are never bare mod buttons
    for (int i = 0; i < MOD_ACT_COUNT; i++) {
        const GamepadBinding& a = cfg.pads[i];
        if (a.IsUnbound()) continue;
        if (!a.mod) ASSERT(a.button < GP_DPAD_UP || a.button > GP_DPAD_RIGHT);
    }
    ASSERT_INT_EQ(cfg.pads[MOD_ACT_DETAIL_1].button, GP_DPAD_UP);
    ASSERT(cfg.pads[MOD_ACT_DETAIL_1].mod);
}

TEST(gamepad_matching_requires_exact_modifier_state) {
    ModConfig cfg;
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RB, false), MOD_ACT_POI_NEXT);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RB, true),  MOD_ACT_CAT_NEXT);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_LB, false), MOD_ACT_POI_PREV);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_LB, true),  MOD_ACT_CAT_PREV);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RSTICK_UP, false),    MOD_ACT_QUEST_INFO);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RSTICK_RIGHT, false), MOD_ACT_PARTY_STATS);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RSTICK_DOWN, false),  MOD_ACT_REALM_EFFECTS);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RSTICK_LEFT, false),  MOD_ACT_MENU_INFO);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RSTICK_RIGHT, true),  MOD_ACT_COUNT);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_START, true),  MOD_ACT_MENU);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_START, false), MOD_ACT_COUNT);   // free by default
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_BACK, false), MOD_ACT_COUNT);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_BACK, true),  MOD_ACT_HELP);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_DPAD_RIGHT, true), MOD_ACT_DETAIL_2);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_FACE1, true), MOD_ACT_DETAIL_LIST);
    // Bare game buttons never fire a mod action (the game owns them)
    for (int b = 0; b < GP_BUTTON_COUNT; b++) {
        if (GpIsGameButton(b)) ASSERT_INT_EQ(cfg.MatchGamepadPressed(b, false), MOD_ACT_COUNT);
    }
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_LT, false), MOD_ACT_COUNT);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_LT, true), MOD_ACT_COUNT);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(-1, false), MOD_ACT_COUNT);
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(99, false), MOD_ACT_COUNT);
}

TEST(gamepad_rebinding_conflicts_swaps_and_rejects) {
    ModConfig cfg;
    GamepadBinding rb; rb.button = GP_RB;
    // Move Previous POI onto RB: Next POI loses it
    bool swapped = true;
    int c = cfg.SetGamepadBinding(MOD_ACT_POI_PREV, rb, &swapped);
    ASSERT_INT_EQ(c, MOD_ACT_POI_NEXT);
    ASSERT(!swapped);
    ASSERT(cfg.pads[MOD_ACT_POI_NEXT].IsUnbound());
    ASSERT_INT_EQ(cfg.MatchGamepadPressed(GP_RB, false), MOD_ACT_POI_PREV);
    // Taking the Mod Settings combination swaps instead of leaving Mod Settings unreachable
    GamepadBinding menu = cfg.pads[MOD_ACT_MENU];
    GamepadBinding oldQuest = cfg.pads[MOD_ACT_QUEST_INFO];
    c = cfg.SetGamepadBinding(MOD_ACT_QUEST_INFO, menu, &swapped);
    ASSERT_INT_EQ(c, MOD_ACT_MENU);
    ASSERT(swapped);
    ASSERT(cfg.pads[MOD_ACT_MENU] == oldQuest);
    ASSERT(cfg.pads[MOD_ACT_QUEST_INFO] == menu);
    // Invalid bindings are refused without changing anything
    GamepadBinding bareA; bareA.button = GP_FACE1;
    GamepadBinding before = cfg.pads[MOD_ACT_HELP];
    ASSERT_INT_EQ(cfg.SetGamepadBinding(MOD_ACT_HELP, bareA), -2);
    ASSERT(cfg.pads[MOD_ACT_HELP] == before);
    GamepadBinding lt; lt.button = GP_LT;
    ASSERT_INT_EQ(cfg.SetGamepadBinding(MOD_ACT_HELP, lt), -2);
    // Reset brings defaults back; keyboard bindings are untouched by controller changes
    cfg.ResetGamepadBinding(MOD_ACT_POI_PREV);
    ASSERT(cfg.pads[MOD_ACT_POI_PREV] == DefaultGamepadBinding(MOD_ACT_POI_PREV));
    for (int i = 0; i < MOD_ACT_COUNT; i++) ASSERT(cfg.keys[i] == DefaultKeyBinding((ModAction)i));
}

TEST(gamepad_config_ini_roundtrip_and_old_config_compat) {
    ModConfig cfg;
    cfg.controllerEnabled = false;
    GamepadBinding x; x.button = GP_FACE3; x.mod = true;
    cfg.SetGamepadBinding(MOD_ACT_POI_INFO, x);
    GamepadBinding none;
    cfg.SetGamepadBinding(MOD_ACT_STOP_NAV, none);
    std::string ini = SerializeModConfig(cfg);
    ASSERT(ini.find("[Controller]") != std::string::npos);
    ASSERT(ini.find("controller=off") != std::string::npos);
    ASSERT(ini.find("[ControllerBindings]") != std::string::npos);
    ASSERT(ini.find("pad_poi_info=LT+X") != std::string::npos);
    ASSERT(ini.find("pad_stop_navigation=None") != std::string::npos);
    ASSERT(ini.find("pad_poi_next=RB") != std::string::npos);
    ModConfig back;
    ParseModConfig(ini, back);
    ASSERT(!back.controllerEnabled);
    for (int i = 0; i < MOD_ACT_COUNT; i++) {
        ASSERT(back.pads[i] == cfg.pads[i]);
        ASSERT(back.keys[i] == cfg.keys[i]);
    }
    // A config written before controller support (no pad_ keys) gets controller defaults
    ModConfig old;
    ParseModConfig("[Audio]\nbeacon_volume=70\n[Keybindings]\npoi_next=N\n", old);
    ASSERT(old.controllerEnabled);
    ASSERT_INT_EQ(old.keys[MOD_ACT_POI_NEXT].vk, 'N');
    for (int i = 0; i < MOD_ACT_COUNT; i++) ASSERT(old.pads[i] == DefaultGamepadBinding((ModAction)i));
    // Keyboard keys never collide with the pad_ keys when parsing
    ModConfig mix;
    ParseModConfig("poi_next=N\npad_poi_next=Start\ncontroller=on\n", mix);
    ASSERT_INT_EQ(mix.keys[MOD_ACT_POI_NEXT].vk, 'N');
    ASSERT_INT_EQ(mix.pads[MOD_ACT_POI_NEXT].button, GP_START);
    // Broken / hand-edited values: invalid lines keep defaults, Mod Settings is never unbound
    ModConfig broken;
    ParseModConfig("pad_poi_next=A\npad_mod_menu=None\ncontroller=0\n", broken);
    ASSERT(broken.pads[MOD_ACT_POI_NEXT] == DefaultGamepadBinding(MOD_ACT_POI_NEXT));
    ASSERT(broken.pads[MOD_ACT_MENU] == DefaultGamepadBinding(MOD_ACT_MENU));
    ASSERT(!broken.controllerEnabled);
}

TEST(gamepad_frame_direction_edges_and_repeat) {
    GamepadFrame f;
    ASSERT_INT_EQ(GpFrameDirection(f), 0);
    ASSERT(GpFrameIdle(f));
    f.ly = -0.9f;                                   ASSERT_INT_EQ(GpFrameDirection(f), GP_DPAD_UP);
    f.ly = 0.9f;                                    ASSERT_INT_EQ(GpFrameDirection(f), GP_DPAD_DOWN);
    f.ly = 0.0f; f.lx = -0.6f;                      ASSERT_INT_EQ(GpFrameDirection(f), GP_DPAD_LEFT);
    f.lx = 0.6f;                                    ASSERT_INT_EQ(GpFrameDirection(f), GP_DPAD_RIGHT);
    f.lx = 0.3f; f.ly = 0.2f;                       ASSERT_INT_EQ(GpFrameDirection(f), 0); // inside the deadzone
    ASSERT(GpFrameIdle(f));
    f.lx = 0.7f; f.ly = -0.8f;                      ASSERT_INT_EQ(GpFrameDirection(f), GP_DPAD_UP); // dominant axis
    f.down[GP_DPAD_LEFT] = true;                    ASSERT_INT_EQ(GpFrameDirection(f), GP_DPAD_LEFT); // D-pad wins
    ASSERT(!GpFrameIdle(f));

    GamepadEdges e;
    GamepadFrame a; a.connected = true; a.down[GP_RB] = true;
    e.Update(a);
    ASSERT(e.Pressed(GP_RB));
    ASSERT(e.Down(GP_RB));
    e.Update(a);
    ASSERT(!e.Pressed(GP_RB));                      // held: only one edge
    ASSERT(e.Down(GP_RB));
    GamepadFrame none; none.connected = true;
    e.Update(none);
    ASSERT(!e.Down(GP_RB));
    e.Update(a);
    ASSERT(e.Pressed(GP_RB));                       // pressed again
    e.Swallow();
    ASSERT(!e.Pressed(GP_RB));
    ASSERT(!e.Pressed(-1));
    ASSERT(!e.Pressed(GP_BUTTON_COUNT));

    GamepadNavRepeater r(24, 5);
    bool rep = true;
    ASSERT_INT_EQ(r.Tick(GP_DPAD_DOWN, &rep), GP_DPAD_DOWN); ASSERT(!rep);
    int fired = 0, firstRepeat = -1;
    for (int i = 1; i <= 40; i++) {
        if (r.Tick(GP_DPAD_DOWN, &rep)) { fired++; if (firstRepeat < 0) firstRepeat = i; ASSERT(rep); }
    }
    ASSERT_INT_EQ(firstRepeat, 24);                 // first auto-repeat after the initial delay
    ASSERT_INT_EQ(fired, 4);                        // frames 24, 29, 34, 39
    ASSERT_INT_EQ(r.Tick(GP_DPAD_UP, &rep), GP_DPAD_UP); ASSERT(!rep); // direction change fires at once
    ASSERT_INT_EQ(r.Tick(0), 0);
    ASSERT_INT_EQ(r.Tick(GP_DPAD_UP), GP_DPAD_UP);
    r.Latch(GP_DPAD_UP);                             // a direction held while capturing never repeats
    for (int i = 0; i < 100; i++) ASSERT_INT_EQ(r.Tick(GP_DPAD_UP), 0);
    ASSERT_INT_EQ(r.Tick(GP_DPAD_DOWN), GP_DPAD_DOWN);
}

TEST(gamepad_game_suppression_is_sticky_until_released) {
    GamepadFrame idle; idle.connected = true;
    GamepadFrame lt = idle; lt.down[GP_LT] = true;
    GamepadFrame ltA = lt; ltA.down[GP_FACE1] = true;
    GamepadFrame aOnly = idle; aOnly.down[GP_FACE1] = true;
    GamepadFrame stick = idle; stick.lx = 0.9f;
    ASSERT(!GpShouldSuppressGame(false, false, false, idle));
    ASSERT(GpShouldSuppressGame(true, false, false, idle));      // Mod Settings open
    ASSERT(GpShouldSuppressGame(false, true, false, lt));        // LT layer
    ASSERT(GpShouldSuppressGame(false, true, true, ltA));
    // LT released before A: keep the game deaf until A is released too (no stray confirm)
    ASSERT(GpShouldSuppressGame(false, false, true, aOnly));
    ASSERT(GpShouldSuppressGame(false, false, true, stick));
    ASSERT(!GpShouldSuppressGame(false, false, true, idle));
    // A press that started while the game owned the pad is not taken away
    ASSERT(!GpShouldSuppressGame(false, false, false, aOnly));
}

TEST(gamepad_help_text_and_i18n_placeholders) {
    SetModLanguageByCode("en");
    ModConfig cfg;
    std::string kb = FormatDynamicHelpText(cfg);
    ASSERT(kb.find("Controller buttons") == std::string::npos);
    std::string all = FormatDynamicHelpText(cfg, true, GP_STYLE_PLAYSTATION);
    ASSERT(all.find("Controller buttons") != std::string::npos);
    ASSERT(all.find(std::string("R1: ") + Tr(MSTR_ACT_POI_NEXT)) != std::string::npos);
    ASSERT(all.find("L2 + Options") != std::string::npos);
    cfg.controllerEnabled = false;
    ASSERT(FormatDynamicHelpText(cfg, true, GP_STYLE_XBOX).find("Controller buttons") == std::string::npos);
    // Every translation keeps the placeholders the code fills in
    struct { ModStrId id; int n; } fmts[] = {
        { MSTR_GP_CONNECTED, 1 }, { MSTR_GP_CAPTURE_PROMPT, 3 }, { MSTR_GP_RESERVED, 3 },
        { MSTR_GP_MENU_HINT, 3 }, { MSTR_GP_ROW, 1 }, { MSTR_GP_SPLASH_HINT, 2 },
    };
    for (auto& fm : fmts) {
        for (int lang = 0; lang < MOD_LANG_COUNT; lang++) {
            std::string s = TrLang(fm.id, lang);
            for (int k = 1; k <= fm.n; k++) {
                std::string ph = "{" + std::to_string(k) + "}";
                ASSERT(s.find(ph) != std::string::npos);
            }
            ASSERT(s.find("{" + std::to_string(fm.n + 1) + "}") == std::string::npos);
        }
    }
    std::string msg = TrFmt(MSTR_GP_CONNECTED, "PlayStation");
    ASSERT_STR_EQ(msg.c_str(), "Controller connected: PlayStation.");
    SetModLanguageByCode("en");
}

TEST(gamepad_menu_hold_paces_held_directions_only_in_menus) {
    ASSERT_INT_EQ(GpDirectionGameKey(GP_DPAD_UP), 'W');
    ASSERT_INT_EQ(GpDirectionGameKey(GP_DPAD_DOWN), 'S');
    ASSERT_INT_EQ(GpDirectionGameKey(GP_DPAD_LEFT), 'A');
    ASSERT_INT_EQ(GpDirectionGameKey(GP_DPAD_RIGHT), 'D');
    ASSERT_INT_EQ(GpDirectionGameKey(0), 0);

    // A short tap (shorter than the engage time) is left entirely to the game
    {
        GamepadMenuHold h(10, 40, 8);
        for (int i = 0; i < 9; i++) {
            GamepadMenuHold::Out o = h.Tick(GP_DPAD_DOWN, true);
            ASSERT(!o.suppress); ASSERT_INT_EQ(o.pressVk, 0); ASSERT_INT_EQ(o.releaseVk, 0);
        }
        GamepadMenuHold::Out o = h.Tick(0, true);
        ASSERT(!o.suppress);
        ASSERT(!h.Engaged());
    }
    // A long hold in a menu: taken from the game at frame 10, then one tap at 40, 48, 56 ...
    {
        GamepadMenuHold h(10, 40, 8);
        int firstSuppress = -1, presses = 0, releases = 0, firstPress = -1;
        for (int i = 0; i <= 60; i++) {
            GamepadMenuHold::Out o = h.Tick(GP_DPAD_DOWN, true);
            if (o.suppress && firstSuppress < 0) firstSuppress = i;
            if (o.pressVk) { ASSERT_INT_EQ(o.pressVk, 'S'); presses++; if (firstPress < 0) firstPress = i; }
            if (o.releaseVk) { ASSERT_INT_EQ(o.releaseVk, 'S'); releases++; }
        }
        ASSERT_INT_EQ(firstSuppress, 10);
        ASSERT_INT_EQ(firstPress, 40);
        ASSERT_INT_EQ(presses, 3);            // frames 40, 48, 56
        ASSERT_INT_EQ(releases, 3);           // each tap released on the following frame
        ASSERT_INT_EQ(h.PendingRelease(), 0);
        GamepadMenuHold::Out o = h.Tick(0, true);  // let go
        ASSERT(!o.suppress);
        ASSERT(!h.Engaged());
    }
    // A press of about 38 frames (the length seen in the user's log) gives exactly one move:
    // the game's own first press only — no racing through the menu
    {
        GamepadMenuHold h(10, 40, 8);
        int presses = 0;
        for (int i = 0; i < 38; i++) if (h.Tick(GP_DPAD_DOWN, true).pressVk) presses++;
        ASSERT_INT_EQ(presses, 0);
    }
    // Defaults: a d-pad tap shorter than 13 frames (the user taps were 9-11) never engages
    {
        GamepadMenuHold h;
        for (int i = 0; i < 13; i++) ASSERT(!h.Tick(GP_DPAD_DOWN, true).suppress);
        ASSERT(h.Tick(GP_DPAD_DOWN, true).suppress);   // 13 frames after the press it takes over (game repeat starts ~15)
    }
    // Pulses for the mod's own screens (GamepadNavRepeater 40/8): a 38-frame press is ONE pulse of one
    // frame, so a screen with keyboard-style repeat (22 frames) never repeats, e.g. no "Bottom" spam
    {
        GamepadNavRepeater pulse(40, 8);
        int on = 0, longestRun = 0, run = 0;
        for (int i = 0; i < 38; i++) {
            bool down = pulse.Tick(GP_DPAD_DOWN) == GP_DPAD_DOWN;
            if (down) { on++; run++; if (run > longestRun) longestRun = run; } else run = 0;
        }
        ASSERT_INT_EQ(on, 1);
        ASSERT_INT_EQ(longestRun, 1);
    }
    // Walking (not a menu context): never engages, the game keeps the direction
    {
        GamepadMenuHold h(10, 40, 8);
        for (int i = 0; i < 200; i++) {
            GamepadMenuHold::Out o = h.Tick(GP_DPAD_RIGHT, false);
            ASSERT(!o.suppress); ASSERT_INT_EQ(o.pressVk, 0);
        }
    }
    // Changing direction while engaged moves at once in the new direction
    {
        GamepadMenuHold h(10, 40, 8);
        for (int i = 0; i <= 15; i++) h.Tick(GP_DPAD_DOWN, true);
        ASSERT(h.Engaged());
        GamepadMenuHold::Out o = h.Tick(GP_DPAD_UP, true);
        ASSERT(o.suppress);
        ASSERT_INT_EQ(o.pressVk, 'W');
        o = h.Tick(GP_DPAD_UP, true);
        ASSERT_INT_EQ(o.releaseVk, 'W');
        ASSERT_INT_EQ(o.pressVk, 0);
        ASSERT(o.suppress);
    }
    // Releasing right after a tap still releases the tapped key
    {
        GamepadMenuHold h(10, 40, 8);
        for (int i = 0; i <= 40; i++) h.Tick(GP_DPAD_LEFT, true);
        ASSERT_INT_EQ(h.PendingRelease(), 'A');
        GamepadMenuHold::Out o = h.Tick(0, true);
        ASSERT_INT_EQ(o.releaseVk, 'A');
        ASSERT(!o.suppress);
    }
}

TEST(gamepad_right_stick_virtual_buttons) {
    GamepadFrame f;
    GpApplyRightStick(f, 0.0f, 0.0f);
    for (int b = GP_RSTICK_UP; b <= GP_RSTICK_RIGHT; b++) ASSERT(!f.down[b]);
    GpApplyRightStick(f, 0.9f, 0.1f);  ASSERT(f.down[GP_RSTICK_RIGHT]); ASSERT(!f.down[GP_RSTICK_UP]);
    GpApplyRightStick(f, -0.9f, 0.0f); ASSERT(f.down[GP_RSTICK_LEFT]);  ASSERT(!f.down[GP_RSTICK_RIGHT]);
    GpApplyRightStick(f, 0.2f, -0.8f); ASSERT(f.down[GP_RSTICK_UP]);
    GpApplyRightStick(f, 0.0f, 0.95f); ASSERT(f.down[GP_RSTICK_DOWN]);
    GpApplyRightStick(f, 0.7f, 0.75f); ASSERT(f.down[GP_RSTICK_DOWN]); ASSERT(!f.down[GP_RSTICK_RIGHT]); // one direction only
    GpApplyRightStick(f, 0.5f, 0.0f);  ASSERT(!f.down[GP_RSTICK_RIGHT]);  // below the threshold
    ASSERT(!f.down[GP_DPAD_RIGHT]);                                        // never touches the D-pad
    ASSERT_INT_EQ(GpFrameDirection(f), 0);                                 // and never counts as walking / menu direction
    // A right-stick push is a fresh "press" for hotkeys, and the pad is not idle while it is pushed
    GamepadEdges e;
    GamepadFrame a; a.connected = true; GpApplyRightStick(a, 1.0f, 0.0f);
    e.Update(a);
    ASSERT(e.Pressed(GP_RSTICK_RIGHT));
    e.Update(a);
    ASSERT(!e.Pressed(GP_RSTICK_RIGHT));
    ASSERT(!GpFrameIdle(a));
    // Names and INI tokens
    SetModLanguageByCode("en");
    ASSERT_STR_EQ(GpButtonSpokenName(GP_RSTICK_UP, GP_STYLE_PLAYSTATION).c_str(), "Right stick up");
    GamepadBinding g;
    ASSERT(ParseGamepadBinding("RStickLeft", g)); ASSERT_INT_EQ(g.button, GP_RSTICK_LEFT); ASSERT(!g.mod);
    ASSERT(ParseGamepadBinding("LT+RStickDown", g)); ASSERT_INT_EQ(g.button, GP_RSTICK_DOWN); ASSERT(g.mod);
}

TEST(macro_editor_count_at_zero_picker_and_line_nodes) {
    // Full spell list (747 spells) and trait list (2,168 traits) are not capped at 200.
    ASSERT_INT_EQ(ResolveCountAtZeroLength(748, true, 747.0), 747);
    ASSERT_INT_EQ(ResolveCountAtZeroLength(2169, true, 2168.0), 2168);
    // Cleared array (arr[0] = 0 while backing capacity remains 2169) returns 0, no stale tail.
    ASSERT_INT_EQ(ResolveCountAtZeroLength(2169, true, 0.0), 0);
    // Shrunk array (e.g. Health % 10 items reusing a 2169-element Trait array) returns 10.
    ASSERT_INT_EQ(ResolveCountAtZeroLength(2169, true, 10.0), 10);
    // Out-of-bounds arr[0] clamps to rawArrayLen - 1.
    ASSERT_INT_EQ(ResolveCountAtZeroLength(50, true, 999.0), 49);
    // 0-based non-numeric fallback returns rawArrayLen.
    ASSERT_INT_EQ(ResolveCountAtZeroLength(12, false, 0.0), 12);
    ASSERT_INT_EQ(ResolveCountAtZeroLength(0, true, 5.0), 0);

    // Picker row formatting: strips trailing condition comma and appends "i of N" when count > 1.
    ASSERT_STR_EQ(FormatMacroPickerRowText("cast Absolute Corruption on", 747, "1 of 747").c_str(),
                  "cast Absolute Corruption on., 1 of 747");
    ASSERT_STR_EQ(FormatMacroPickerRowText("has > X% Health,", 37, "1 of 37").c_str(),
                  "has > X% Health., 1 of 37");
    ASSERT_STR_EQ(FormatMacroPickerRowText("defend", 1, "1 of 1").c_str(),
                  "defend.");

    // Raw L_MACRO_HEADER Scribble escaped bracket unwrapping ("[[Macro Editor]" -> "Macro Editor").
    ASSERT_STR_EQ(StripBrackets("[[Macro Editor]").c_str(), "Macro Editor");
    ASSERT_STR_EQ(StripBrackets("Makro-Editor").c_str(), "Makro-Editor");

    // Mode 3 (Remove Line / Move Up / Move Down) uses 1-based lineSelected.
    ASSERT_STR_EQ(MacroLineNodeId("medit:", "m3:", 1, 0).c_str(), "medit:m3:empty");
    ASSERT_STR_EQ(MacroLineNodeId("medit:", "m3:", 1, 3).c_str(), "medit:m3:1");
    ASSERT_STR_EQ(MacroLineNodeId("medit:", "m3:", 3, 3).c_str(), "medit:m3:3");
    ASSERT_STR_EQ(MacroLineNodeId("medit:", "m3:", 9, 3).c_str(), "medit:m3:3");
    ASSERT_STR_EQ(MacroLineNodeId("medit:", "m3:", 0, 3).c_str(), "medit:m3:1");
}

TEST(sort_headers_clean_sortname_and_spec_chooser_f_hints) {
    // CleanSortNameText unwraps L_FILTER_SORTINGBY Scribble brackets and avoids double "Sorting by:" prefix.
    ASSERT_STR_EQ(CleanSortNameText("Name").c_str(), "Name");
    ASSERT_STR_EQ(CleanSortNameText("Sorting By: [[Class]").c_str(), "Class");
    ASSERT_STR_EQ(CleanSortNameText("sorting by: Tier.").c_str(), "Tier");
    ASSERT_STR_EQ(CleanSortNameText("").c_str(), "");

    // FormatSortedListHeader works with both bare names and raw L_FILTER_SORTINGBY strings.
    ASSERT_STR_EQ(FormatSortedListHeader("Shop.", "Sorting By: [[Cost]").c_str(),
                  "Shop. Sorting by: Cost. Press F to change sorting.");
    ASSERT_STR_EQ(FormatSortedListHeader("", "Race").c_str(),
                  "Sorting by: Race. Press F to change sorting.");

    // FormatSpecChooserHeader announces Basic vs Advanced list and the F toggle action.
    ASSERT_STR_EQ(FormatSpecChooserHeader(false, "F", "Show Advanced Specs").c_str(),
                  "Choose your specialization, Basic Specializations. Press F to Show Advanced Specs.");
    ASSERT_STR_EQ(FormatSpecChooserHeader(true, "F", "Show Basic Specs").c_str(),
                  "Choose your specialization, Advanced Specializations. Press F to Show Basic Specs.");

    // SpecPagedArrayIndex maps Page 1 (1..17) and Page 2 (18..26) of items_advanced accurately.
    ASSERT_INT_EQ(SpecPagedArrayIndex(1, 17, 1),  1);
    ASSERT_INT_EQ(SpecPagedArrayIndex(1, 17, 17), 17);
    ASSERT_INT_EQ(SpecPagedArrayIndex(2, 17, 1),  18);
    ASSERT_INT_EQ(SpecPagedArrayIndex(2, 17, 9),  26);

    // CodexFActionKind: Search only on cid 17/18, Sort only on cid 20, none elsewhere.
    ASSERT_INT_EQ(CodexFActionKind(17), 1);
    ASSERT_INT_EQ(CodexFActionKind(18), 1);
    ASSERT_INT_EQ(CodexFActionKind(20), 2);
    ASSERT_INT_EQ(CodexFActionKind(1),  0);
    ASSERT_INT_EQ(CodexFActionKind(19), 0);
    ASSERT_INT_EQ(CodexFActionKind(-1), 0);

    // CodexPageItemCount computes exact synchronous page counts from chaps[0] (0 => no results).
    ASSERT_INT_EQ(CodexPageItemCount(0,  1, 19), 0);
    ASSERT_INT_EQ(CodexPageItemCount(1,  1, 19), 1);
    ASSERT_INT_EQ(CodexPageItemCount(17, 1, 19), 17);
    ASSERT_INT_EQ(CodexPageItemCount(45, 1, 19), 19);
    ASSERT_INT_EQ(CodexPageItemCount(45, 2, 19), 19);
    ASSERT_INT_EQ(CodexPageItemCount(45, 3, 19), 7);
    ASSERT_INT_EQ(CodexPageItemCount(45, 4, 19), 0);

    // Verify all new F-key hints and fixed F cancel strings are populated across all 15 languages.
    const ModStrId kIds[] = {
        MSTR_SPEC_ADVANCED_LIST, MSTR_SPEC_BASIC_LIST,
        MSTR_HINT_F_UNATTUNE, MSTR_HINT_F_COPY_HIST, MSTR_HINT_F_REROLL_PROPS,
        MSTR_PRESS_E_CANCEL, MSTR_PRESS_E_CANCEL_P, MSTR_PRESS_E_CANCEL_B
    };
    for (int lang = 0; lang < MOD_LANG_COUNT; lang++) {
        SetModLanguageIndex(lang);
        for (ModStrId id : kIds) {
            const char* s = Tr(id);
            ASSERT(s && s[0]);
        }
    }
    SetModLanguageIndex(0);
    ASSERT(strstr(Tr(MSTR_PRESS_E_CANCEL), "F") != nullptr);
    ASSERT(strstr(Tr(MSTR_PRESS_E_CANCEL_P), "F") != nullptr);
    ASSERT(strstr(Tr(MSTR_PRESS_E_CANCEL_B), "F") != nullptr);
}

TEST(notifications_header_row_formatting_and_cursor) {
    // Header formatting: unread vs all read, localized templates, and fallbacks
    ASSERT_STR_EQ(FormatNotificationsHeader("Notifications", "Notifications ({1})", 0).c_str(),
                  "Notifications");
    ASSERT_STR_EQ(FormatNotificationsHeader("Notifications", "Notifications ({1})", 3).c_str(),
                  "Notifications (3)");
    ASSERT_STR_EQ(FormatNotificationsHeader("Benachrichtigungen", "Benachrichtigungen ({1})", 5).c_str(),
                  "Benachrichtigungen (5)");
    ASSERT_STR_EQ(FormatNotificationsHeader("", "", 2).c_str(),
                  "Notifications (2)");
    ASSERT_STR_EQ(FormatNotificationsHeader("", "", 0).c_str(),
                  "Notifications");

    // Row formatting: message body ahead of timestamp, unread tag, smart punctuation
    ASSERT_STR_EQ(
        FormatNotificationRow("Knowledge Increased: Abyssal Wisp (Rank E)", "12/31/2026 16:45", true, "New").c_str(),
        "New. Knowledge Increased: Abyssal Wisp (Rank E). 12/31/2026 16:45");
    ASSERT_STR_EQ(
        FormatNotificationRow("You completed a Prophecy task!", "12/31/2026 16:45", true, "New").c_str(),
        "New. You completed a Prophecy task! 12/31/2026 16:45");
    ASSERT_STR_EQ(
        FormatNotificationRow("Project Ready For Turn-In: Blacksmith", "12/31/2026 16:40", false, "New").c_str(),
        "Project Ready For Turn-In: Blacksmith. 12/31/2026 16:40");
    ASSERT_STR_EQ(
        FormatNotificationRow("Title Unlocked: Explorer", "", false, "New").c_str(),
        "Title Unlocked: Explorer");
    ASSERT_STR_EQ(
        FormatNotificationRow("  Title Unlocked: Explorer  ", "", true, "").c_str(),
        "New. Title Unlocked: Explorer");
    ASSERT_STR_EQ(
        FormatNotificationRow("", "", true, "New").c_str(),
        "");

    // Cursor stepping: 1 = newest (top), count = oldest (bottom)
    ASSERT(StepNotificationCursor(1, 0, 2) == 0);
    ASSERT(StepNotificationCursor(1, 12, 1) == 1);   // Up at top clamps to 1
    ASSERT(StepNotificationCursor(1, 12, 2) == 2);   // Down moves to 2
    ASSERT(StepNotificationCursor(12, 12, 2) == 12); // Down at bottom clamps to 12
    ASSERT(StepNotificationCursor(12, 12, 1) == 11); // Up moves to 11
    ASSERT(StepNotificationCursor(3, 12, 3) == 1);   // PageUp (-5) clamps to 1
    ASSERT(StepNotificationCursor(8, 12, 3) == 3);   // PageUp (-5) -> 3
    ASSERT(StepNotificationCursor(3, 12, 4) == 8);   // PageDown (+5) -> 8
    ASSERT(StepNotificationCursor(10, 12, 4) == 12); // PageDown (+5) clamps to 12
    ASSERT(StepNotificationCursor(7, 12, 5) == 1);   // Home -> 1 (newest)
    ASSERT(StepNotificationCursor(2, 12, 6) == 12);  // End -> 12 (oldest)
    ASSERT(kMaxNotificationsCap == 23);
}

TEST(achievements_browser_swallow_paging_cursor_and_line) {
    // WndProc Up/Down swallow guard: only bare Up/Down/W/S/mapW/mapS while obj_achievemenu is top
    ASSERT(!ShouldSwallowAchieveNavKey(false, VK_DOWN, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(false, 'W', false, false, false, 'I', 'K'));
    ASSERT(ShouldSwallowAchieveNavKey(true, VK_UP, false, false, false, 0, 0));
    ASSERT(ShouldSwallowAchieveNavKey(true, VK_DOWN, false, false, false, 0, 0));
    ASSERT(ShouldSwallowAchieveNavKey(true, 'W', false, false, false, 0, 0));
    ASSERT(ShouldSwallowAchieveNavKey(true, 'S', false, false, false, 0, 0));
    ASSERT(ShouldSwallowAchieveNavKey(true, 'I', false, false, false, 'I', 'K'));
    ASSERT(ShouldSwallowAchieveNavKey(true, 'K', false, false, false, 'I', 'K'));
    // Modifier combos and all non-Up/Down keys (Left/Right/A/D/Q/Esc/Space/PgUp/PgDn/Home/End) pass through
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_DOWN, true, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, 'W', false, true, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_UP, false, false, true, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_LEFT, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_RIGHT, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, 'A', false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, 'D', false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, 'Q', false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_ESCAPE, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_SPACE, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_HOME, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_END, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_PRIOR, false, false, false, 'I', 'K'));
    ASSERT(!ShouldSwallowAchieveNavKey(true, VK_NEXT, false, false, false, 'I', 'K'));

    // Visual page calculation (9 per page, matching obj_achievemenu_Draw_64)
    ASSERT(kAchieveItemsPerPage == 9);
    ASSERT(AchievePageForIndex(1, 0) == 1);
    ASSERT(AchievePageForIndex(1, 145) == 1);
    ASSERT(AchievePageForIndex(9, 145) == 1);
    ASSERT(AchievePageForIndex(10, 145) == 2);
    ASSERT(AchievePageForIndex(145, 145) == 17);
    ASSERT(AchievePageForIndex(613, 613) == 69);
    ASSERT(AchievePageForIndex(1675, 1675) == 187);

    // Cursor stepping across pages and bounds
    ASSERT(StepAchieveCursor(1, 0, 2) == 0);
    ASSERT(StepAchieveCursor(1, 25, 1) == 1);
    ASSERT(StepAchieveCursor(1, 25, 2) == 2);
    ASSERT(StepAchieveCursor(25, 25, 2) == 25);
    ASSERT(StepAchieveCursor(25, 25, 1) == 24);
    ASSERT(StepAchieveCursor(5, 25, 6) == 1);    // PageUp clamps at 1
    ASSERT(StepAchieveCursor(15, 25, 6) == 6);   // PageUp (-9)
    ASSERT(StepAchieveCursor(1, 25, 7) == 10);   // PageDown (+9)
    ASSERT(StepAchieveCursor(20, 25, 7) == 25);  // PageDown clamps at total
    ASSERT(StepAchieveCursor(12, 25, 4) == 1);   // Home
    ASSERT(StepAchieveCursor(12, 25, 5) == 25);  // End

    // Single uninterrupted spoken utterance (with and without page prefix)
    SetModLanguageIndex(0);
    ASSERT_STR_EQ(
        FormatAchieveBrowserLine("Attacker II, 3 of 250, 2 points. Attack 250 times.", 2, 613).c_str(),
        "Attacker II, 3 of 250, 2 points. Attack 250 times., 2 of 613");
    ASSERT_STR_EQ(
        FormatAchieveBrowserLine("Well Traveled X, 0 of 10000, 10 points. Visit 10,000 Realms.",
                                 145, 145, "Page 17 of 17").c_str(),
        "Page 17 of 17, Well Traveled X, 0 of 10000, 10 points. Visit 10,000 Realms., 145 of 145");
    ASSERT_STR_EQ(
        FormatAchieveBrowserLine("", 3, 5).c_str(),
        "Achievement 3, 3 of 5");
    ASSERT_STR_EQ(
        FormatAchieveBrowserLine("Only One, Completed, 1 point.", 1, 1).c_str(),
        "Only One, Completed, 1 point.");
}

int main() {
    printf("=== Siralim Ultimate Accessibility Proxy Tests ===\n\n");

    printf("[CleanTextForSpeech]\n");
    RUN_TEST(clean_text_plain);
    RUN_TEST(clean_text_icon_tag);
    RUN_TEST(clean_text_multiple_tags);
    RUN_TEST(clean_text_literal_newline);
    RUN_TEST(clean_text_consecutive_literal_newlines);
    RUN_TEST(clean_text_real_newline);
    RUN_TEST(clean_text_carriage_return);
    RUN_TEST(clean_text_empty);
    RUN_TEST(clean_text_null);
    RUN_TEST(clean_text_tag_and_newline);
    RUN_TEST(clean_text_long_tag_not_stripped);
    RUN_TEST(clean_text_spell_gem_class_all_five);
    RUN_TEST(clean_text_spell_gem_class_leading_color_tag);
    RUN_TEST(clean_text_spell_gem_class_single_line_title);
    RUN_TEST(clean_text_class_icon_no_duplicate);
    RUN_TEST(clean_text_class_icon_inline_and_standalone);
    RUN_TEST(clean_text_non_class_icons_still_stripped);
    RUN_TEST(class_index_helpers);
    RUN_TEST(clean_key_single);
    RUN_TEST(clean_key_notebook_hint);
    RUN_TEST(clean_key_no_placeholder);
    RUN_TEST(clean_key_drops_unknown_brace);
    RUN_TEST(clean_key_condname_buff);
    RUN_TEST(clean_key_condname_multiword);
    RUN_TEST(clean_key_condname_gap_fix);
    RUN_TEST(clean_key_stat_token);
    RUN_TEST(clean_text_angle_token);
    RUN_TEST(icon_cand_simple);
    RUN_TEST(icon_cand_prefix_variant);
    RUN_TEST(icon_cand_menu_prefix);
    RUN_TEST(icon_cand_no_tag);
    RUN_TEST(icon_cand_gameplay_key);

    printf("\n[StripColorCodes]\n");
    RUN_TEST(strip_color_simple);
    RUN_TEST(strip_color_multiple);
    RUN_TEST(strip_color_trailing_spaces);
    RUN_TEST(strip_color_empty);
    RUN_TEST(strip_color_null);
    RUN_TEST(strip_color_no_codes);

    printf("\n[Bestiary Knowledge]\n");
    RUN_TEST(knowledge_rank_f);
    RUN_TEST(knowledge_rank_s);
    RUN_TEST(knowledge_rank_invalid);
    RUN_TEST(knowledge_text_humanizes_tags);
    RUN_TEST(clean_key_action_token);
    RUN_TEST(clean_key_race_class_token);
    RUN_TEST(clean_key_timeline_res_token);

    printf("\n[SubstitutePlaceholders]\n");
    RUN_TEST(substitute_no_placeholder);
    RUN_TEST(substitute_with_name);
    RUN_TEST(substitute_default_name);
    RUN_TEST(substitute_multiple);
    RUN_TEST(substitute_null);

    printf("\n[stristr]\n");
    RUN_TEST(stristr_found);
    RUN_TEST(stristr_not_found);
    RUN_TEST(stristr_empty_needle);
    RUN_TEST(stristr_null);
    RUN_TEST(stristr_case_insensitive);

    printf("\n[LookupSpecByGameId]\n");
    RUN_TEST(spec_by_gameid_monk);
    RUN_TEST(spec_by_gameid_animator);
    RUN_TEST(spec_by_gameid_windrunner);
    RUN_TEST(spec_by_gameid_invalid);
    RUN_TEST(spec_by_gameid_all_43);
    RUN_TEST(spec_id_coverage);

    printf("\n[LookupGameIdByClassName]\n");
    RUN_TEST(gameid_by_classname_monk);
    RUN_TEST(gameid_by_classname_animator);
    RUN_TEST(gameid_by_classname_case_insensitive);
    RUN_TEST(gameid_by_classname_not_found);
    RUN_TEST(gameid_by_classname_null);
    RUN_TEST(gameid_by_classname_roundtrip);

    printf("\n[Spec Lookups]\n");
    RUN_TEST(spec_style_by_classname);
    RUN_TEST(spec_style_case_insensitive);
    RUN_TEST(spec_style_not_found);
    RUN_TEST(spec_classname_exact);
    RUN_TEST(spec_classname_by_creature);
    RUN_TEST(spec_classname_null);
    RUN_TEST(spec_style_null);
    RUN_TEST(spec_by_creature_name);

    printf("\n[Spec Data Integrity]\n");
    RUN_TEST(spec_data_count);
    RUN_TEST(spec_data_all_have_names);
    RUN_TEST(spec_data_all_have_styles);
    RUN_TEST(spec_data_all_have_descs);
    RUN_TEST(spec_desc_lookup);

    printf("\n[RValue Helpers]\n");
    RUN_TEST(rvalue_make_real);
    RUN_TEST(rvalue_make_string);
    RUN_TEST(rvalue_to_double_real);
    RUN_TEST(rvalue_to_double_int32);
    RUN_TEST(rvalue_to_double_int64);
    RUN_TEST(rvalue_to_double_bool_true);
    RUN_TEST(rvalue_to_double_bool_false);
    RUN_TEST(rvalue_to_double_ref);
    RUN_TEST(rvalue_to_string_null);
    RUN_TEST(rvalue_to_string_null_ptr);

    printf("\n[WideStrEqualNoCase]\n");
    RUN_TEST(wide_eq_same);
    RUN_TEST(wide_eq_case);
    RUN_TEST(wide_eq_different);
    RUN_TEST(wide_eq_different_len);

    printf("\n[SwapTextBuffers]\n");
    RUN_TEST(swap_buffers);
    RUN_TEST(swap_buffers_double);

    printf("\n[MapSpeakerToNPC]\n");
    RUN_TEST(speaker_known);
    RUN_TEST(speaker_story_npcs);
    RUN_TEST(speaker_unknown);
    RUN_TEST(speaker_null);
    RUN_TEST(speaker_case_insensitive);

    printf("\n[MapDecorationToNPCName]\n");
    RUN_TEST(decoration_blacksmith);
    RUN_TEST(decoration_enchanter);
    RUN_TEST(decoration_guilds);
    RUN_TEST(decoration_gambling);
    RUN_TEST(decoration_unknown);
    RUN_TEST(decoration_null);

    printf("\n[CleanObjName]\n");
    RUN_TEST(clean_objname_basic);
    RUN_TEST(clean_objname_underscores);
    RUN_TEST(clean_objname_npc_prefix);
    RUN_TEST(clean_objname_no_prefix);

    printf("\n[ComputeDirection]\n");
    RUN_TEST(direction_east);
    RUN_TEST(direction_west);
    RUN_TEST(direction_north);
    RUN_TEST(direction_south);
    RUN_TEST(direction_northeast);
    RUN_TEST(direction_southwest);
    RUN_TEST(direction_here);

    printf("\n[ComputeDistanceTiles]\n");
    RUN_TEST(distance_adjacent);
    RUN_TEST(distance_zero);
    RUN_TEST(distance_diagonal);
    RUN_TEST(distance_multi);

    printf("\n[2D Beacon Mapping]\n");
    RUN_TEST(beacon_east_pans_right_center_pitch);
    RUN_TEST(beacon_west_pans_left_center_pitch);
    RUN_TEST(beacon_north_high_pitch_centered_pan);
    RUN_TEST(beacon_south_low_pitch_centered_pan);
    RUN_TEST(beacon_northeast_high_and_right);
    RUN_TEST(beacon_tempo_closer_is_faster);

    printf("\n[Nav List Sort]\n");
    RUN_TEST(navlist_sorts_nearest_first);
    RUN_TEST(navlist_sort_stable_single);

    printf("\n[Grid Coordinates]\n");
    RUN_TEST(pixel_to_cell);
    RUN_TEST(cell_to_pixel);
    RUN_TEST(cell_in_bounds);
    RUN_TEST(cell_idx);

    printf("\n[BFS Pathfinding]\n");
    RUN_TEST(bfs_simple_corridor);
    RUN_TEST(bfs_with_wall);
    RUN_TEST(bfs_no_unexplored);
    RUN_TEST(bfs_not_built);
    RUN_TEST(bfs_first_step_direction);
    RUN_TEST(bfs_first_step_south);

    printf("\n[Wall Proximity]\n");
    RUN_TEST(wall_distance_simple);
    RUN_TEST(wall_distance_adjacent);
    RUN_TEST(wall_distance_no_wall);
    RUN_TEST(walkable_mask_open);
    RUN_TEST(walkable_mask_walls);
    RUN_TEST(walkable_mask_corner);

    printf("\n[Audio Beacon]\n");
    RUN_TEST(beacon_buffer_stereo);
    RUN_TEST(beacon_buffer_left_pan);
    RUN_TEST(beacon_buffer_right_pan);

    printf("\n[Creature Name Lookup]\n");
    RUN_TEST(creature_name_valid);
    RUN_TEST(creature_name_invalid);

    printf("\n[Language Name Lookup]\n");
    RUN_TEST(language_picker_order_all_15);
    RUN_TEST(language_code_to_name_and_csv_col);
    RUN_TEST(language_name_zero);
    RUN_TEST(language_name_negative);
    RUN_TEST(language_name_out_of_range);
    RUN_TEST(language_count);
    RUN_TEST(language_name_all_non_null);

    printf("\n[Runtime Spec Cache]\n");
    RUN_TEST(spec_cache_empty);
    RUN_TEST(spec_cache_add_and_lookup);
    RUN_TEST(spec_cache_multiple);
    RUN_TEST(spec_cache_no_duplicates);
    RUN_TEST(spec_cache_invalid_gameid);
    RUN_TEST(spec_cache_miss);
    RUN_TEST(spec_cache_name_truncation);

    printf("\n[Battle Floating Text & Portal Discovery]\n");
    RUN_TEST(floating_text_pure_damage_and_crit);
    RUN_TEST(floating_text_non_damage_not_suffixed);
    RUN_TEST(floating_text_healing_vs_damage_color);
    RUN_TEST(inline_icons_and_minion_placeholder);
    RUN_TEST(floating_text_zero_and_empty_suppressed);
    RUN_TEST(portal_discovery_and_naming);

    printf("\n[A* Wall-Avoiding Pathfinder]\n");
    RUN_TEST(astar_open_line_of_sight);
    RUN_TEST(astar_detours_around_wall);
    RUN_TEST(astar_solid_target_stops_adjacent);
    RUN_TEST(astar_no_diagonal_corner_cutting);
    RUN_TEST(astar_unreachable_returns_empty);
    RUN_TEST(astar_detours_around_npcs_and_interactables);
    RUN_TEST(astar_multitile_solid_target_stops_at_perimeter);
    RUN_TEST(astar_narrow_corridor_between_npcs);
    RUN_TEST(nav_heading_blocked_detection);
    RUN_TEST(player_dir_enum_decoding);
    RUN_TEST(menagerie_stall_offsets_integrity);
    RUN_TEST(menagerie_and_reliquary_stand_spot_resolution);
    RUN_TEST(astar_box_2x2_tome_of_credits_routes_cardinal_edge);
    RUN_TEST(nav_clamp_to_box_multitile_wardrobe);

    printf("\n[Tutorials]\n");
    RUN_TEST(tutorial_lookup_known_tids);
    RUN_TEST(tutorial_lookup_invalid_tids);
    RUN_TEST(tutorial_table_integrity);
    RUN_TEST(tutorial_split_paragraphs_literal_and_real);
    RUN_TEST(tutorial_format_body_and_recall);
    RUN_TEST(tutorial_clean_tokens_in_real_text);

    printf("\n[God ID Mapping (scr_GodName 0..30)]\n");
    RUN_TEST(god_id_known_mappings);
    RUN_TEST(god_id_bounds_and_integrity);

    printf("\n[Realm Selector & Temporary Realm Effects]\n");
    RUN_TEST(realm_selector_slot_index_mapping);
    RUN_TEST(realm_selector_format_choices);
    RUN_TEST(realm_selector_visible_property_count);
    RUN_TEST(realm_effects_empty_and_single);
    RUN_TEST(realm_effects_grouped_stacks_preserve_order);
    RUN_TEST(realm_effects_detailed_descriptions_and_duration);
    RUN_TEST(creature_personality_formatting);
    RUN_TEST(guild_reputation_panel_formatting);
    RUN_TEST(achievement_summary_and_entry_formatting);
    RUN_TEST(mastery_rank_formatting);
    RUN_TEST(play_time_without_seconds);
    RUN_TEST(shop_item_readout_formatting);
    RUN_TEST(notebook_line_formatting);
    RUN_TEST(compass_dir_step_distance);
    RUN_TEST(creature_personality_strips_arrow_words);
    RUN_TEST(clean_text_and_placeholder_polish);

    printf("\n[Options Menu Value Formatting]\n");
    RUN_TEST(options_on_off_and_inverted_toggles);
    RUN_TEST(options_percent_zoom_and_difficulty);
    RUN_TEST(options_enum_key_mappings);
    RUN_TEST(options_scr_key_formatting);
    RUN_TEST(options_descriptions_and_difficulty_subst);
    RUN_TEST(advanced_options_mapping_and_descriptions);

    printf("\n[Battle Rewards / Victory Screen]\n");
    RUN_TEST(victory_screen_number_and_summary_formatting);
    RUN_TEST(victory_screen_creature_and_resource_rows);

    printf("\n[Title Menu & Credits]\n");
    RUN_TEST(title_menu_state_mapping_and_slot_labels);
    RUN_TEST(credits_screen_summary_and_sections);
    RUN_TEST(splash_screen_ready_and_full_controls);

    printf("\n[Gate of the Gods, Fame & Minigames]\n");
    RUN_TEST(gate_of_the_gods_and_fame_formatting);
    RUN_TEST(minigames_keno_scratch_board_slots);

    printf("\n[Batch 2: Battle & Party Management]\n");
    RUN_TEST(batch2_battle_turbo_and_party_summary);
    RUN_TEST(batch2_reorder_formatting);
    RUN_TEST(batch2_levelmatch_formatting_and_affordability);
    RUN_TEST(batch2_specswitch_formatting);

    printf("\n[Batch 3: Summoning, Fusion & Menagerie]\n");
    RUN_TEST(batch3_template_and_bracket_numbers);
    RUN_TEST(batch3_summon_core_entry_and_confirm);
    RUN_TEST(batch3_stable_groups_formatting);
    RUN_TEST(batch3_fusion_appearance_mappings);

    printf("\n[Batch 4: Blacksmith, Enchanter & Nether Stones]\n");
    RUN_TEST(batch4_item_entries_and_properties);
    RUN_TEST(batch4_mass_prompts_conversion_transmog);
    RUN_TEST(batch5_godforge_tables);
    RUN_TEST(batch5_format_helpers);
    RUN_TEST(batch6_helpers);
    RUN_TEST(batch7_helpers);
    RUN_TEST(batch8_helpers);

    printf("\n[15-Language Mod Localization (mod_i18n)]\n");
    RUN_TEST(realm_objects_integrity_and_i18n_coverage);
    RUN_TEST(quest_target_tables_are_consistent);
    RUN_TEST(quest_target_matching);
    RUN_TEST(mod_i18n_all_tables_complete_15_langs);
    RUN_TEST(mod_i18n_language_switching_and_lookups);
    RUN_TEST(mod_i18n_localized_realm_format_helpers);

    printf("\n[Blacksmith Costs & Artifact Readouts]\n");
    RUN_TEST(blacksmith_socket_unsocket_and_upgrade_costs);
    RUN_TEST(artifact_slot_extraction_empty_detection_and_formatting);

    printf("\n[Combat Matchups, Knowledge Gate & Debuff Resistance]\n");
    RUN_TEST(battle_class_matchup_all_pairs);
    RUN_TEST(battle_health_bar_percent_and_resistant_debuffs);
    RUN_TEST(battle_target_header_sighted_parity_and_knowledge_gate);
    RUN_TEST(game_token_validation_and_resolved_macro_cleaning);

    printf("\n[In-Game Mod Settings, Rebindable Keys & Beacon Volume]\n");
    RUN_TEST(mod_config_defaults_and_roundtrip_ini);
    RUN_TEST(mod_config_conflict_resolution_and_matching);
    RUN_TEST(mod_config_beacon_volume_formatting);

    printf("\n[Summoning Brazier & Decorations Menu Fixes]\n");
    RUN_TEST(summoning_brazier_newest_visible_instance_beyond_eight);
    RUN_TEST(decoration_menu_state_subheaders_nodes_and_star);

    printf("\n[On-Demand Detail Sections (Ctrl+1..4, Ctrl+0)]\n");
    RUN_TEST(detail_sections_item_and_creature_formatting_and_rebind);

    printf("\n[Mono / Turn-Tones Beacon Mode & Leg-Step Prompts]\n");
    RUN_TEST(mono_beacon_mode_config_and_ini_roundtrip);
    RUN_TEST(mono_leg_steps_turn_tones_and_direction_formatting);

    printf("\n[Blocked Castle Pathfinding & Stand-Spot Validation]\n");
    RUN_TEST(astar_blocked_castle_long_detour_within_expanded_cap);
    RUN_TEST(astar_require_exact_goal_rejects_blocked_stand_spot);
    RUN_TEST(astar_exact_bbox_surrounded_by_decorations_returns_empty);
    RUN_TEST(path_blocked_i18n_all_languages);

    printf("\n[Controller Support (all controller families)]\n");
    RUN_TEST(gamepad_style_detection_all_controller_families);
    RUN_TEST(gamepad_button_names_follow_controller_family);
    RUN_TEST(gamepad_gm_constants_and_game_button_rules);
    RUN_TEST(gamepad_binding_ini_tokens_roundtrip_and_aliases);
    RUN_TEST(gamepad_default_bindings_valid_unique_and_free_of_game_buttons);
    RUN_TEST(gamepad_matching_requires_exact_modifier_state);
    RUN_TEST(gamepad_rebinding_conflicts_swaps_and_rejects);
    RUN_TEST(gamepad_config_ini_roundtrip_and_old_config_compat);
    RUN_TEST(gamepad_frame_direction_edges_and_repeat);
    RUN_TEST(gamepad_game_suppression_is_sticky_until_released);
    RUN_TEST(gamepad_help_text_and_i18n_placeholders);
    RUN_TEST(gamepad_menu_hold_paces_held_directions_only_in_menus);
    RUN_TEST(gamepad_right_stick_virtual_buttons);

    printf("\n[Macro Editor Picker Lists & 1-Based Lines]\n");
    RUN_TEST(macro_editor_count_at_zero_picker_and_line_nodes);

    printf("\n[Universal Sorting & F-Key Screen Hints]\n");
    RUN_TEST(sort_headers_clean_sortname_and_spec_chooser_f_hints);

    printf("\n[Notifications Screen (obj_notifications)]\n");
    RUN_TEST(notifications_header_row_formatting_and_cursor);

    printf("\n[Achievements Browser (obj_achievemenu)]\n");
    RUN_TEST(achievements_browser_swallow_paging_cursor_and_line);

    printf("\n=== Results: %d/%d passed", g_testsPassed, g_testsRun);
    if (g_testsFailed > 0) {
        printf(", %d FAILED", g_testsFailed);
    }
    printf(" ===\n");

    return g_testsFailed > 0 ? 1 : 0;
}
