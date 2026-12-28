// mod_i18n.h — Runtime 15-language localization engine for Siralim Access Revived.
// Header-only, STL-only (zero Win32 / GameMaker dependencies) so realm_format.h,
// poi_system.h, audio_beacon.h, version_proxy.cpp, and tests.cpp all share one
// single source of truth.
//
// Language index order (0..14) matches kLanguages[15] in realm_format.h:
//   0=en, 1=fr, 2=es, 3=de, 4=it, 5=pt, 6=nl, 7=pl, 8=tr,
//   9=ru, 10=uk, 11=ja, 12=ko, 13=zh-Hant, 14=zh-Hans

#pragma once
#include <cctype>
#include <cstring>
#include <string>
#include "mod_i18n_data.h"

static const char* const kModLangCodes[MOD_LANG_COUNT] = {
    "en", "fr", "es", "de", "it", "pt", "nl", "pl",
    "tr", "ru", "uk", "ja", "ko", "zh-Hant", "zh-Hans"
};

// Active language index (0 = English default so unit tests default to English).
// Inline function-local static ensures one shared instance across all headers in a TU.
static inline int& ModLangIndexStorage() {
    static int g_modLangIdx = 0;
    return g_modLangIdx;
}

static inline int GetModLanguageIndex() {
    int idx = ModLangIndexStorage();
    return (idx >= 0 && idx < MOD_LANG_COUNT) ? idx : 0;
}

static inline const char* GetModLanguageCode() {
    return kModLangCodes[GetModLanguageIndex()];
}

static inline void SetModLanguageIndex(int idx) {
    ModLangIndexStorage() = (idx >= 0 && idx < MOD_LANG_COUNT) ? idx : 0;
}

static inline int FindModLanguageIndexByCode(const char* code) {
    if (!code || !code[0]) return 0;
    for (int i = 0; i < MOD_LANG_COUNT; i++) {
        if (std::strcmp(kModLangCodes[i], code) == 0) return i;
    }
    return 0;
}

static inline void SetModLanguageByCode(const char* code) {
    SetModLanguageIndex(FindModLanguageIndexByCode(code));
}

// Look up a ModStrId in an explicit language (falls back to English).
static inline const char* TrLang(ModStrId id, int langIdx) {
    if ((int)id < 0 || (int)id >= MSTR_COUNT) return "";
    if (langIdx < 0 || langIdx >= MOD_LANG_COUNT) langIdx = 0;
    const char* s = kModStrings[(int)id][langIdx];
    if (s && s[0]) return s;
    const char* en = kModStrings[(int)id][0];
    return en ? en : "";
}

// Look up a ModStrId in the currently active game language.
static inline const char* Tr(ModStrId id) {
    return TrLang(id, GetModLanguageIndex());
}

// Single-pass positional placeholder substitution for {1}..{6}.
// Safe when substituted arguments themselves contain braces or digits.
static inline std::string TrFmtRaw(
    const char* tmpl,
    const std::string& a1 = std::string(),
    const std::string& a2 = std::string(),
    const std::string& a3 = std::string(),
    const std::string& a4 = std::string(),
    const std::string& a5 = std::string(),
    const std::string& a6 = std::string())
{
    if (!tmpl || !tmpl[0]) return std::string();
    const std::string* args[6] = { &a1, &a2, &a3, &a4, &a5, &a6 };
    std::string out;
    out.reserve(std::strlen(tmpl) + a1.size() + a2.size() + 16);
    for (const char* p = tmpl; *p; ++p) {
        if (*p == '{' && p[1] >= '1' && p[1] <= '6' && p[2] == '}') {
            int idx = p[1] - '1';
            out += *args[idx];
            p += 2;
        } else {
            out.push_back(*p);
        }
    }
    return out;
}

static inline std::string TrFmt(
    ModStrId id,
    const std::string& a1 = std::string(),
    const std::string& a2 = std::string(),
    const std::string& a3 = std::string(),
    const std::string& a4 = std::string(),
    const std::string& a5 = std::string(),
    const std::string& a6 = std::string())
{
    return TrFmtRaw(Tr(id), a1, a2, a3, a4, a5, a6);
}

static inline const char* TrPlural(long long n, ModStrId singular, ModStrId plural) {
    return Tr((n == 1) ? singular : plural);
}

// Localized "N of M" position string (used by Graph AnnouncerConfig & POI lists).
static inline std::string TrPosOf(int index, int count) {
    return TrFmt(MSTR_NAV_POS_OF, std::to_string(index), std::to_string(count));
}

// Localized "Page X of Y" string.
static inline std::string TrPageOf(int page, int totalPages) {
    return TrFmt(MSTR_PAGE_OF, std::to_string(page), std::to_string(totalPages));
}

// Localized language display name for 1-based obj_languagechoose slot (1..15) in current game language.
static inline const char* TrLanguageDisplayName(int pickerSlot) {
    if (pickerSlot < 1 || pickerSlot > MOD_LANG_COUNT) return nullptr;
    return Tr((ModStrId)((int)MSTR_LANG_EN + (pickerSlot - 1)));
}

// Localized 5-class name (0=Chaos, 1=Death, 2=Life, 3=Nature, 4=Sorcery).
static inline const char* TrClassName(int classIdx) {
    switch (classIdx) {
        case 0: return Tr(MSTR_CLASS_CHAOS);
        case 1: return Tr(MSTR_CLASS_DEATH);
        case 2: return Tr(MSTR_CLASS_LIFE);
        case 3: return Tr(MSTR_CLASS_NATURE);
        case 4: return Tr(MSTR_CLASS_SORCERY);
        default: return "";
    }
}

// Localized POI category name (0..5 = NPCs..Objects, 6 = Quest targets, <0 = All).
static inline const char* TrCategoryName(int catIdx) {
    switch (catIdx) {
        case 0: return Tr(MSTR_CAT_NPCS);
        case 1: return Tr(MSTR_CAT_CHESTS);
        case 2: return Tr(MSTR_CAT_SHRINES);
        case 3: return Tr(MSTR_CAT_EXITS);
        case 4: return Tr(MSTR_CAT_BREAKABLES);
        case 5: return Tr(MSTR_CAT_OBJECTS);
        case 6: return Tr(MSTR_CAT_QUEST_TARGETS);
        default: return Tr(MSTR_CAT_ALL);
    }
}

// Portable ASCII case-insensitive equality.
static inline bool ModAsciiEqI(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        if (ca != cb) return false;
    }
    return *a == '\0' && *b == '\0';
}

// Localize a canonical English compass direction ("north".."northwest", "here", "unknown").
static inline const char* TrDir(const char* enDir) {
    if (!enDir || !enDir[0]) return "";
    if (ModAsciiEqI(enDir, "north"))     return Tr(MSTR_DIR_NORTH);
    if (ModAsciiEqI(enDir, "northeast")) return Tr(MSTR_DIR_NORTHEAST);
    if (ModAsciiEqI(enDir, "east"))      return Tr(MSTR_DIR_EAST);
    if (ModAsciiEqI(enDir, "southeast")) return Tr(MSTR_DIR_SOUTHEAST);
    if (ModAsciiEqI(enDir, "south"))     return Tr(MSTR_DIR_SOUTH);
    if (ModAsciiEqI(enDir, "southwest")) return Tr(MSTR_DIR_SOUTHWEST);
    if (ModAsciiEqI(enDir, "west"))      return Tr(MSTR_DIR_WEST);
    if (ModAsciiEqI(enDir, "northwest")) return Tr(MSTR_DIR_NORTHWEST);
    if (ModAsciiEqI(enDir, "here"))      return Tr(MSTR_DIR_HERE);
    if (ModAsciiEqI(enDir, "unknown"))   return Tr(MSTR_DIR_UNKNOWN);
    return enDir;
}

// Localize a castle/story NPC character name ("Sabon", "Rhea", "Riddle", "Stinky", ...).
static inline const char* TrNpcName(const char* enNpc) {
    if (!enNpc || !enNpc[0]) return "";
    int lang = GetModLanguageIndex();
    for (int i = 0; i < kNpcTranslationCount; i++) {
        if (ModAsciiEqI(kNpcTranslations[i].keyEn, enNpc)) {
            const char* s = kNpcTranslations[i].names[lang];
            return (s && s[0]) ? s : kNpcTranslations[i].names[0];
        }
    }
    return enNpc;
}

// Localize a realm object or portal display name ("Treasure Chest", "Return Portal", ...).
// Also checks NPC names so dynamic/story NPCs localize seamlessly.
static inline const char* TrRealmObject(const char* enName) {
    if (!enName || !enName[0]) return "";
    int lang = GetModLanguageIndex();
    for (int i = 0; i < kRealmObjTranslationCount; i++) {
        if (ModAsciiEqI(kRealmObjTranslations[i].keyEn, enName)) {
            const char* s = kRealmObjTranslations[i].names[lang];
            return (s && s[0]) ? s : kRealmObjTranslations[i].names[0];
        }
    }
    for (int i = 0; i < kNpcTranslationCount; i++) {
        if (ModAsciiEqI(kNpcTranslations[i].keyEn, enName)) {
            const char* s = kNpcTranslations[i].names[lang];
            return (s && s[0]) ? s : kNpcTranslations[i].names[0];
        }
    }
    return enName;
}
