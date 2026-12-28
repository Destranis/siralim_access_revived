// version.dll proxy for Siralim Ultimate accessibility
//
// Phase 3: Main-thread execution via steam_gml_update hook
//
// Flow:
// 1. Game loads our version.dll (proxy, in the import table)
// 2. We register for DLL load notifications via LdrRegisterDllNotification
// 3. When Steamworks_x64.dll loads, we hook YYExtensionInitialise AND
//    save the address of steam_gml_update for later
// 4. YYExtensionInitialise hook captures the YYRunnerInterface pointer
// 5. We then hook steam_gml_update (called every frame on the main thread)
// 6. Per-frame hook probes interface functions, reads game state, and
//    passes text to the background thread via a lock-free buffer
// 7. Background thread writes text to named pipe for TTS companion app

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifdef _MSC_VER
#define VER_H
#endif
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#include <math.h>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>
// Release version, injected by the build (-DMOD_VERSION=\"1.0\"); "dev" for local builds.
#ifndef MOD_VERSION
#define MOD_VERSION "dev"
#endif
#include "spec_data.h"
#include "tutorial_data.h"
#include "realm_format.h"
#include "mod_config.h"
#include "speech.h"
#include "nav/manager.h"   // Graph A11y kernel + navigator (Phase 4 rearchitecture)

// ============================================================
// Localization — game language detection and CSV column mapping
// ============================================================

// CSV column layout: Tag(0), Notes(1), English(2), Japanese(3), German(4), French(5), Spanish(6),
// Portuguese(7), Russian(8), Italian(9), Chinese(Trad)(10), Chinese(Simp)(11), Korean(12), Polish(13),
// Ukrainian(14), Dutch(15), Turkish(16).
// global.language holds the string code ("en", "de", "zh-Hant", ...); see kLanguages in realm_format.h.

static int  g_gameLanguageId = 0;       // 0 = not yet detected, 1-15 = picker slot
static int  g_gameLanguageCol = 2;      // CSV column index for current language (default = English)
static char g_gameLanguageCode[16] = ""; // current global.language string code
static bool g_languageDetected = false;

// Get the CSV column index to read for the current game language
static int GetLanguageColumn() {
    return g_gameLanguageCol;
}

// Helper: extract a specific CSV column value from a line (handles quotes)
static bool ExtractCsvColumn(const char* line, int colIdx, char* out, int outSize) {
    const char* p = line;
    int col = 0;
    while (col < colIdx && *p) {
        if (*p == '"') {
            p++;
            while (*p && !(*p == '"' && (*(p+1) == ',' || *(p+1) == '\0' || *(p+1) == '\n' || *(p+1) == '\r'))) p++;
            if (*p == '"') p++;
        }
        if (*p == ',') { p++; col++; }
        else if (*p) p++;
    }
    if (col != colIdx) { out[0] = '\0'; return false; }

    // Now p points to the start of the target column
    const char* start = p;
    const char* end = NULL;
    if (*p == '"') {
        // Quoted field
        start = p + 1;
        end = strchr(start, '"');
        if (!end) { out[0] = '\0'; return false; }
    } else {
        // Unquoted field — find next comma or end of line
        end = p;
        while (*end && *end != ',' && *end != '\n' && *end != '\r') end++;
    }

    int len = (int)(end - start);
    if (len >= outSize) len = outSize - 1;
    if (len > 0) {
        strncpy(out, start, len);
        out[len] = '\0';
    } else {
        out[0] = '\0';
    }
    return len > 0;
}

// ============================================================
// Creature name lookup — maps creature IDs to names from CSV
// ============================================================

#define MAX_CREATURE_NAMES 1500
#define MAX_CREATURE_NAME_LEN 64

static char g_creatureNames[MAX_CREATURE_NAMES][MAX_CREATURE_NAME_LEN];
static int  g_creatureNameCount = 0;
static bool g_creatureNamesLoaded = false;
static int  g_creatureNamesLangCol = -1; // which language column was loaded

// Load creature names from localization/creatures.csv using current language column
static void LoadCreatureNames() {
    int langCol = GetLanguageColumn();
    if (g_creatureNamesLoaded && g_creatureNamesLangCol == langCol) return;
    g_creatureNamesLoaded = true;
    g_creatureNamesLangCol = langCol;
    g_creatureNameCount = 0;

    char csvPath[MAX_PATH];
    GetModuleFileNameA(NULL, csvPath, MAX_PATH);
    char* lastSlash = strrchr(csvPath, '\\');
    if (lastSlash) {
        strcpy(lastSlash + 1, "localization\\creatures.csv");
    }

    FILE* f = fopen(csvPath, "r");
    if (!f) return;

    char line[4096];
    int lineNum = 0;
    while (fgets(line, sizeof(line), f) && g_creatureNameCount < MAX_CREATURE_NAMES) {
        lineNum++;
        if (lineNum == 1) continue; // skip header

        // Only count L_CRIT_ entries (creature names)
        if (strncmp(line, "L_CRIT_", 7) != 0) continue;

        // Try the target language column first, fall back to English (col 2)
        char nameBuf[MAX_CREATURE_NAME_LEN];
        if (!ExtractCsvColumn(line, langCol, nameBuf, sizeof(nameBuf)) || nameBuf[0] == '\0') {
            ExtractCsvColumn(line, 2, nameBuf, sizeof(nameBuf)); // fallback to English
        }
        strncpy(g_creatureNames[g_creatureNameCount], nameBuf, MAX_CREATURE_NAME_LEN - 1);
        g_creatureNames[g_creatureNameCount][MAX_CREATURE_NAME_LEN - 1] = '\0';
        g_creatureNameCount++;
    }

    fclose(f);
}

// Look up creature name by ID (0-based index into L_CRIT_ entries)
static const char* GetCreatureName(int creatureId) {
    if (!g_creatureNamesLoaded || g_creatureNamesLangCol != GetLanguageColumn()) LoadCreatureNames();
    if (creatureId >= 0 && creatureId < g_creatureNameCount && g_creatureNames[creatureId][0]) {
        return g_creatureNames[creatureId];
    }
    return NULL;
}

// ============================================================
// Localized god names — loaded at runtime from vocabulary.csv
// ============================================================
#include "god_data.h"
static char g_godNames[GOD_COUNT][128];
static bool g_godNamesLoaded = false;
static int  g_godNamesLangCol = -1;

static void LoadGodNames() {
    int langCol = GetLanguageColumn();
    if (g_godNamesLoaded && g_godNamesLangCol == langCol) return;
    g_godNamesLoaded = true;
    g_godNamesLangCol = langCol;
    for (int i = 0; i < GOD_COUNT; i++) {
        strncpy(g_godNames[i], kGodNamesEn[i], sizeof(g_godNames[i]) - 1);
        g_godNames[i][sizeof(g_godNames[i]) - 1] = '\0';
    }
    char csvPath[MAX_PATH];
    GetModuleFileNameA(NULL, csvPath, MAX_PATH);
    char* lastSlash = strrchr(csvPath, '\\');
    if (lastSlash) strcpy(lastSlash + 1, "localization\\vocabulary.csv");
    FILE* f = fopen(csvPath, "r");
    if (!f) return;
    char line[4096];
    int lineNum = 0;
    while (fgets(line, sizeof(line), f)) {
        lineNum++;
        if (lineNum == 1) continue;
        if (line[0] != 'L' || line[1] != '_') continue;
        char* comma = strchr(line, ',');
        if (!comma) continue;
        size_t tagLen = (size_t)(comma - line);
        for (int i = 0; i < GOD_COUNT; i++) {
            if (strlen(kGodExtTags[i]) == tagLen && strncmp(line, kGodExtTags[i], tagLen) == 0) {
                char buf[128];
                if (ExtractCsvColumn(line, langCol, buf, sizeof(buf)) && buf[0]) {
                    strncpy(g_godNames[i], buf, sizeof(g_godNames[i]) - 1);
                    g_godNames[i][sizeof(g_godNames[i]) - 1] = '\0';
                }
                break;
            }
        }
    }
    fclose(f);
}

static const char* GetGodName(int godId) {
    if (godId < 0 || godId >= GOD_COUNT) return NULL;
    if (!g_godNamesLoaded || g_godNamesLangCol != GetLanguageColumn()) LoadGodNames();
    return g_godNames[godId];
}

// ============================================================
// Localized class names — loaded at runtime from vocabulary.csv
// ============================================================
// Authoritative [icons,1859..1863] mapping verified from gml_Script_scr_LangClass:
//   1859 = Chaos, 1860 = Death, 1861 = Life, 1862 = Nature, 1863 = Sorcery.

static const int CLASS_COUNT = 5;
static const char* const kClassTags[CLASS_COUNT] = {
    "L_CHAOS", "L_DEATH", "L_LIFE", "L_NATURE", "L_SORCERY"
};
static const char* const kClassNamesEn[CLASS_COUNT] = {
    "Chaos", "Death", "Life", "Nature", "Sorcery"
};
static char g_classNames[CLASS_COUNT][64];
static bool g_classNamesLoaded = false;
static int  g_classNamesLangCol = -1;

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

static void LoadClassNames() {
    int langCol = GetLanguageColumn();
    if (g_classNamesLoaded && g_classNamesLangCol == langCol) return;
    g_classNamesLoaded = true;
    g_classNamesLangCol = langCol;
    for (int i = 0; i < CLASS_COUNT; i++) {
        strncpy(g_classNames[i], kClassNamesEn[i], sizeof(g_classNames[i]) - 1);
        g_classNames[i][sizeof(g_classNames[i]) - 1] = '\0';
    }
    char csvPath[MAX_PATH];
    GetModuleFileNameA(NULL, csvPath, MAX_PATH);
    char* lastSlash = strrchr(csvPath, '\\');
    if (lastSlash) strcpy(lastSlash + 1, "localization\\vocabulary.csv");
    FILE* f = fopen(csvPath, "r");
    if (!f) return;
    char line[4096];
    int lineNum = 0;
    while (fgets(line, sizeof(line), f)) {
        lineNum++;
        if (lineNum == 1) continue;
        if (line[0] != 'L' || line[1] != '_') continue;
        char* comma = strchr(line, ',');
        if (!comma) continue;
        size_t tagLen = (size_t)(comma - line);
        for (int i = 0; i < CLASS_COUNT; i++) {
            if (strlen(kClassTags[i]) == tagLen && strncmp(line, kClassTags[i], tagLen) == 0) {
                char buf[64];
                if (ExtractCsvColumn(line, langCol, buf, sizeof(buf)) && buf[0]) {
                    strncpy(g_classNames[i], buf, sizeof(g_classNames[i]) - 1);
                    g_classNames[i][sizeof(g_classNames[i]) - 1] = '\0';
                }
                break;
            }
        }
    }
    fclose(f);
}

static const char* GetLocalizedClassName(int classIdx) {
    if (classIdx < 0 || classIdx >= CLASS_COUNT) return NULL;
    if (!g_classNamesLoaded || g_classNamesLangCol != GetLanguageColumn()) LoadClassNames();
    return g_classNames[classIdx];
}

// Parse an icon tag body (between '[' and ']') like "icons,1863" into a class index 0..4, or -1.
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

// True if `text` starts with `word` (case-insensitive) followed by a word boundary.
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

// ============================================================
// Localized spec data — loaded at runtime from ui.csv
// ============================================================

#define MAX_SPEC_STYLE_LEN 1024
#define MAX_SPEC_DESC_LEN 1024
#define MAX_SPEC_NAME_LEN 64

static char g_localSpecStyles[43][MAX_SPEC_STYLE_LEN];
static char g_localSpecDescs[43][MAX_SPEC_DESC_LEN];
static char g_localSpecNames[43][MAX_SPEC_NAME_LEN]; // extracted from "As a ClassName, ..."
static bool g_localSpecLoaded = false;
static int  g_localSpecLangCol = -1;

// Extract class name from style text: "As a ClassName, ..." or "As an ClassName, ..."
static void ExtractClassName(const char* style, char* out, int outSize) {
    out[0] = '\0';
    if (!style) return;
    // Match "As a " or "As an "
    const char* p = style;
    if (strncmp(p, "As a ", 5) == 0) p += 5;
    else if (strncmp(p, "As an ", 6) == 0) p += 6;
    else return;
    const char* comma = strchr(p, ',');
    if (!comma) return;
    int len = (int)(comma - p);
    if (len >= outSize) len = outSize - 1;
    strncpy(out, p, len);
    out[len] = '\0';
}

static void LoadLocalizedSpecData() {
    int langCol = GetLanguageColumn();
    if (g_localSpecLoaded && g_localSpecLangCol == langCol) return;
    g_localSpecLoaded = true;
    g_localSpecLangCol = langCol;

    // Zero out
    memset(g_localSpecStyles, 0, sizeof(g_localSpecStyles));
    memset(g_localSpecDescs, 0, sizeof(g_localSpecDescs));
    memset(g_localSpecNames, 0, sizeof(g_localSpecNames));

    char csvPath[MAX_PATH];
    GetModuleFileNameA(NULL, csvPath, MAX_PATH);
    char* lastSlash = strrchr(csvPath, '\\');
    if (lastSlash) {
        strcpy(lastSlash + 1, "localization\\ui.csv");
    }

    FILE* f = fopen(csvPath, "r");
    if (!f) return;

    // We need to match the order in spec_data.h (which matches CSV order of L_SPEC_DESC_ entries)
    // First pass: collect L_SPEC_DESC_ keys in order, then match L_SPEC_STYLE_ by key
    // Since the CSV order is the same for DESC and STYLE, we track desc index

    // Ordered key list from spec_data.h generation
    char descKeys[43][32];
    int descCount = 0;
    int styleCount = 0;

    char line[8192];
    int lineNum = 0;
    while (fgets(line, sizeof(line), f)) {
        lineNum++;
        if (lineNum == 1) continue;

        if (strncmp(line, "L_SPEC_DESC_", 12) == 0 && descCount < 43) {
            // Extract key (between L_SPEC_DESC_ and first comma)
            const char* keyStart = line + 12;
            const char* keyEnd = strchr(keyStart, ',');
            if (keyEnd) {
                int klen = (int)(keyEnd - keyStart);
                if (klen >= 32) klen = 31;
                strncpy(descKeys[descCount], keyStart, klen);
                descKeys[descCount][klen] = '\0';
            }
            // Extract localized desc text
            char buf[MAX_SPEC_DESC_LEN];
            if (ExtractCsvColumn(line, langCol, buf, sizeof(buf)) && buf[0]) {
                strncpy(g_localSpecDescs[descCount], buf, MAX_SPEC_DESC_LEN - 1);
            } else if (ExtractCsvColumn(line, 2, buf, sizeof(buf))) {
                strncpy(g_localSpecDescs[descCount], buf, MAX_SPEC_DESC_LEN - 1); // English fallback
            }
            descCount++;
        } else if (strncmp(line, "L_SPEC_STYLE_", 13) == 0) {
            // Match key to find the right index
            const char* keyStart = line + 13;
            const char* keyEnd = strchr(keyStart, ',');
            if (!keyEnd) continue;
            int klen = (int)(keyEnd - keyStart);
            char key[32];
            if (klen >= 32) klen = 31;
            strncpy(key, keyStart, klen);
            key[klen] = '\0';

            // Find matching desc index
            int idx = -1;
            for (int i = 0; i < descCount; i++) {
                if (strcmp(descKeys[i], key) == 0) { idx = i; break; }
            }
            if (idx < 0 || idx >= 43) continue;

            char buf[MAX_SPEC_STYLE_LEN];
            if (ExtractCsvColumn(line, langCol, buf, sizeof(buf)) && buf[0]) {
                strncpy(g_localSpecStyles[idx], buf, MAX_SPEC_STYLE_LEN - 1);
            } else if (ExtractCsvColumn(line, 2, buf, sizeof(buf))) {
                strncpy(g_localSpecStyles[idx], buf, MAX_SPEC_STYLE_LEN - 1); // English fallback
            }

            // Extract class name from style text (fallback if vocabulary.csv lookup misses)
            char engBuf[MAX_SPEC_STYLE_LEN];
            if (ExtractCsvColumn(line, 2, engBuf, sizeof(engBuf))) {
                ExtractClassName(engBuf, g_localSpecNames[idx], MAX_SPEC_NAME_LEN);
            }
        }
    }
    fclose(f);

    // Load localized specialization names from vocabulary.csv (matches g_specData[i].className in col 2)
    char vocabPath[MAX_PATH];
    GetModuleFileNameA(NULL, vocabPath, MAX_PATH);
    char* vSlash = strrchr(vocabPath, '\\');
    if (vSlash) {
        strcpy(vSlash + 1, "localization\\vocabulary.csv");
        FILE* vf = fopen(vocabPath, "r");
        if (vf) {
            char vline[4096];
            int vnum = 0;
            while (fgets(vline, sizeof(vline), vf)) {
                vnum++;
                if (vnum == 1) continue;
                char enVal[64];
                if (!ExtractCsvColumn(vline, 2, enVal, sizeof(enVal)) || !enVal[0]) continue;
                for (int i = 0; i < SPEC_COUNT && i < 43; i++) {
                    if (_stricmp(enVal, g_specData[i].className) == 0) {
                        char locVal[MAX_SPEC_NAME_LEN];
                        if (ExtractCsvColumn(vline, langCol, locVal, sizeof(locVal)) && locVal[0]) {
                            strncpy(g_localSpecNames[i], locVal, MAX_SPEC_NAME_LEN - 1);
                            g_localSpecNames[i][MAX_SPEC_NAME_LEN - 1] = '\0';
                        }
                        break;
                    }
                }
            }
            fclose(vf);
        }
    }
}

// Get localized style text for a spec (by gameId, 1-based)
static const char* GetLocalizedSpecStyle(int gameId) {
    if (!g_localSpecLoaded || g_localSpecLangCol != GetLanguageColumn()) LoadLocalizedSpecData();
    if (gameId >= 1 && gameId <= 43 && g_localSpecStyles[gameId - 1][0]) {
        return g_localSpecStyles[gameId - 1];
    }
    // Fallback to hardcoded English
    if (gameId >= 1 && gameId <= SPEC_COUNT) return g_specData[gameId - 1].style;
    return NULL;
}

// Get localized desc text for a spec (by gameId, 1-based)
static const char* GetLocalizedSpecDesc(int gameId) {
    if (!g_localSpecLoaded || g_localSpecLangCol != GetLanguageColumn()) LoadLocalizedSpecData();
    if (gameId >= 1 && gameId <= 43 && g_localSpecDescs[gameId - 1][0]) {
        return g_localSpecDescs[gameId - 1];
    }
    // Fallback to hardcoded English
    if (gameId >= 1 && gameId <= SPEC_COUNT) return g_specData[gameId - 1].desc;
    return NULL;
}

// Authoritative game-internal spec id -> CSV row index (into g_specData / the localized arrays).
// Derived from the [SPECDUMP] diagnostic run (2026-08-28): obj_specchoose.items_basic stores
// these INTERNAL ids, which are DISTINCT from CSV order (the old spec_data.h header comment that
// claimed "CSV order == game internal ids" was wrong — that was the root spec-chooser bug).
// Index 0 of items_basic is a COUNT, so the 1-based selection indexes the array directly.
// The localized style/desc getters take a (csvRow + 1) pseudo-id because they index g_specData
// by (id - 1); passing csvRow+1 yields the correct localized text for that row.
static int SpecCsvRowByGameId(int gameId) {
    switch (gameId) {
        case 1:  return 1;   // Animator
        case 2:  return 6;   // Cleric
        case 3:  return 12;  // Cabalist
        case 4:  return 13;  // Evoker
        case 5:  return 3;   // Hell Knight
        case 6:  return 5;   // Inquisitor
        case 7:  return 0;   // Monk
        case 8:  return 14;  // Necromancer
        case 9:  return 7;   // Defiler
        case 11: return 4;   // Reaver
        case 12: return 11;  // Sorcerer
        case 16: return 15;  // Bloodmage
        case 17: return 8;   // Paladin
        case 25: return 17;  // Warden (Priest Vizier + Roost Watcher)
        case 29: return 25;  // Witch Doctor (Gimp Mummy + Goldblight Angel)
        default: return -1;  // advanced specs not yet mapped (need an advanced-mode SPECDUMP run)
    }
}

// Localized specialization name for a game-internal spec id, or NULL if unmapped.
static const char* SpecClassByGameId(int gameId) {
    int row = SpecCsvRowByGameId(gameId);
    if (row < 0 || row >= SPEC_COUNT) return NULL;
    if (!g_localSpecLoaded || g_localSpecLangCol != GetLanguageColumn()) LoadLocalizedSpecData();
    if (row < 43 && g_localSpecNames[row][0]) return g_localSpecNames[row];
    return g_specData[row].className;
}

// ============================================================
// Logging
// ============================================================

static FILE* g_logFile = NULL;
static bool g_debugMode = false;  // Toggled by F12 — verbose logging when on

// Writes the whole line in one call, so lines from different threads do not mix.
static void WriteLogLine(const char* fmt, va_list args) {
    va_list measure;
    va_copy(measure, args);
    const int len = vsnprintf(NULL, 0, fmt, measure);
    va_end(measure);
    if (len < 0) return;
    std::string line((size_t)len + 1, '\0');
    vsnprintf(&line[0], line.size(), fmt, args);
    time_t now = time(NULL);
    struct tm* t = localtime(&now);
    fprintf(g_logFile, "[%02d:%02d:%02d] %s\n", t->tm_hour, t->tm_min, t->tm_sec, line.c_str());
    fflush(g_logFile);
}

static void LogMsg(const char* fmt, ...) {
    if (!g_logFile) {
        char logPath[MAX_PATH];
        GetModuleFileNameA(NULL, logPath, MAX_PATH);
        char* lastSlash = strrchr(logPath, '\\');
        if (lastSlash) {
            strcpy(lastSlash + 1, "accessibility_proxy.log");
        }
        g_logFile = fopen(logPath, "a");
    }
    if (g_logFile) {
        va_list args;
        va_start(args, fmt);
        WriteLogLine(fmt, args);
        va_end(args);
    }
}

// Debug-only logging — only writes when g_debugMode is true (F12 toggle)
static void DebugLog(const char* fmt, ...) {
    if (!g_debugMode) return;
    if (!g_logFile) return;
    va_list args;
    va_start(args, fmt);
    WriteLogLine(fmt, args);
    va_end(args);
}

// ============================================================
// Speech (NVDA, ZDSR, JAWS, ... or a Windows voice, via Prism)
// ============================================================

static speech::Worker* g_speech = nullptr;   // never deleted, see speech.h

// Starts the speech thread. prism.dll is expected next to the game exe, like version.dll.
static void InitSpeech() {
    if (g_speech) return;
    wchar_t path[MAX_PATH];
    const DWORD len = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        LogMsg("Speech: could not find the game folder (error %lu)", GetLastError());
        return;
    }
    std::wstring dll(path, len);
    dll.resize(dll.find_last_of(L'\\') + 1);
    dll += L"prism.dll";

    speech::Log log;
    log.info  = [](const char* line) { LogMsg("%s", line); };
    log.debug = [](const char* line) { DebugLog("%s", line); };
    speech::Worker* worker = new speech::Worker();
    if (!worker->Start(dll, log)) {
        LogMsg("Speech: could not start the speech thread (error %lu)", GetLastError());
        delete worker;
        return;
    }
    g_speech = worker;
}

// Expand common Siralim inline icon tags into localized readable words (stats, arrows, resources, history).
// Returns NULL if the tag should simply be stripped.
static const char* ExpandInlineIconTag(const char* tagStart, const char* tagEnd) {
    size_t n = (size_t)(tagEnd - tagStart);
    if (n == 0 || n >= 36) return NULL;
    auto eq = [&](const char* lit) -> bool {
        return strlen(lit) == n && strncmp(tagStart, lit, n) == 0;
    };
    if (eq("stat_hlt"))           return Tr(MSTR_STAT_HEALTH);
    if (eq("stat_atk"))           return Tr(MSTR_STAT_ATTACK);
    if (eq("stat_int"))           return Tr(MSTR_STAT_INTELLIGENCE);
    if (eq("stat_def"))           return Tr(MSTR_STAT_DEFENSE);
    if (eq("stat_spd"))           return Tr(MSTR_STAT_SPEED);
    if (eq("arrow_increase"))     return Tr(MSTR_WORD_INCREASED);
    if (eq("arrow_decrease"))     return Tr(MSTR_WORD_DECREASED);
    if (eq("resource_brimstone")) return Tr(MSTR_RES_BRIMSTONE);
    if (eq("resource_crystal"))   return Tr(MSTR_RES_CRYSTAL);
    if (eq("resource_essence"))   return Tr(MSTR_RES_ESSENCE);
    if (eq("resource_granite"))   return Tr(MSTR_RES_GRANITE);
    if (eq("resource_power"))     return Tr(MSTR_RES_POWER);
    if (eq("resource_dust"))      return Tr(MSTR_WORD_DUST);
    if (eq("resource_piety"))     return Tr(MSTR_RES_PIETY);
    if (eq("history_ally"))       return Tr(MSTR_WORD_ALLY);
    if (eq("history_enemy"))      return Tr(MSTR_WORD_ENEMY);
    return NULL;
}

// Clean text for speech: strip [tags] (expanding class, stat, resource, and ally/enemy icons),
// replace literal \n and real newlines with ", "
static void CleanTextForSpeech(const char* text, char* out, int outSize) {
    if (!text || !text[0]) { out[0] = '\0'; return; }
    const char* src = text;
    char* dst = out;
    char* end = out + outSize - 1;
    while (*src && dst < end) {
        // Handle [icon_tag] formatting (e.g. "[menu_character] Character" -> "Character")
        if (*src == '[') {
            const char* close = strchr(src, ']');
            if (close && (close - src) < 40) {
                int clsIdx = ParseClassIconTag(src + 1, close);
                if (clsIdx >= 0) {
                    const char* clsName = GetLocalizedClassName(clsIdx);
                    const char* clsEn   = kClassNamesEn[clsIdx];
                    const char* after   = close + 1;
                    if (*after == ' ') after++;
                    // Avoid duplicating the class name when scr_LangClass(cls, 1) or card filters
                    // already print "[icons,1861] Life" or "[icons,1861] Life Cards".
                    if (clsName && (StartsWithClassWord(after, clsName) || StartsWithClassWord(after, clsEn))) {
                        src = after;
                        continue;
                    }
                    // Leading class icon before a short spell/item title (e.g. "[icons,1863] Insight\nCharges..."):
                    // reorder to "Insight, Sorcery, Charges..." so the spell name is spoken first.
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
                    // Inline or standalone class icon (e.g. "Deals bonus damage to [icons,1863] creatures.")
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
                    // Avoid duplicating when the word already follows (e.g. "[stat_hlt] Health" -> "Health")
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
                if (*src == ' ') src++; // skip space after tag
                continue;
            }
        }
        // Strip Scribble inline tokens like "<1>" (color/scale markers, e.g. perks "gain <1> Gem(s)").
        if (*src == '<') {
            const char* close = strchr(src, '>');
            if (close && (close - src) < 12) {
                src = close + 1;
                continue;
            }
        }
        if (*src == '\\' && *(src+1) == 'n') {
            // Literal \n (two characters) — replace with pause (space after punctuation or before '(')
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
            // Real newline (0x0A)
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
    // Strip leading stray ":" / ": " / ":," when an empty or stripped speaker tag preceded ":\n"
    if (out[0] == ':' && (out[1] == ' ' || out[1] == ',')) {
        char* p = out + 1;
        while (*p == ' ' || *p == ',') p++;
        memmove(out, p, strlen(p) + 1);
    }
}

// Replace GameMaker placeholders in a spoken string, then tidy the artifacts a dropped token leaves:
//  - "{KEYx}"                 -> the key letter(s)            ("{KEYE}"            -> "E")
//  - "{CONDNAME_BUFF_ARCANE}" -> the condition name, humanized ("{CONDNAME_...}"   -> "Arcane")
//        These are the buff/debuff word-sprites the game draws at runtime. Dropping them (the old
//        behavior) left empty gaps like "Target gains . If it already has ," — the exact garble the
//        Insight spell / gem descriptions showed. Humanizing them restores the words.
//  - any other "{...}"        -> dropped
// A final normalization pass then collapses whitespace runs, removes spaces before punctuation, and
// collapses comma runs — so a still-dropped token doesn't leave "it  a" or "has , it".
static bool ResolveGameTokenCached(const char* tok, size_t len, std::string& out);
static void ClearGameTokenCache();
static const char* LookupLocalizedSimpleToken(const char* tok, size_t len) {
    auto eq = [&](const char* lit) -> bool {
        size_t n = strlen(lit);
        return n == len && _strnicmp(tok, lit, n) == 0;
    };
    if (eq("STAT_health"))       return Tr(MSTR_STAT_HEALTH);
    if (eq("STAT_attack"))       return Tr(MSTR_STAT_ATTACK);
    if (eq("STAT_intelligence")) return Tr(MSTR_STAT_INTELLIGENCE);
    if (eq("STAT_defense"))      return Tr(MSTR_STAT_DEFENSE);
    if (eq("STAT_speed"))        return Tr(MSTR_STAT_SPEED);
    if (eq("RES_BRIMSTONE"))     return Tr(MSTR_RES_BRIMSTONE);
    if (eq("RES_CRYSTAL"))       return Tr(MSTR_RES_CRYSTAL);
    if (eq("RES_ESSENCE"))       return Tr(MSTR_RES_ESSENCE);
    if (eq("RES_GRANITE"))       return Tr(MSTR_RES_GRANITE);
    if (eq("RES_POWER"))         return Tr(MSTR_RES_POWER);
    if (eq("RES_PIETY"))         return Tr(MSTR_RES_PIETY);
    if (eq("RES_DUST"))          return Tr(MSTR_WORD_DUST);
    if (eq("CLASS_CHAOS"))       return Tr(MSTR_CLASS_CHAOS);
    if (eq("CLASS_DEATH"))       return Tr(MSTR_CLASS_DEATH);
    if (eq("CLASS_LIFE"))        return Tr(MSTR_CLASS_LIFE);
    if (eq("CLASS_NATURE"))      return Tr(MSTR_CLASS_NATURE);
    if (eq("CLASS_SORCERY"))     return Tr(MSTR_CLASS_SORCERY);
    return nullptr;
}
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
                    // Emit the key letter(s) after "KEY"
                    for (const char* p = s + 4; p < close && d < end; ++p) *d++ = *p;
                } else {
                    const char* tokStart = s + 1;
                    size_t tokLen = (size_t)(close - tokStart);
                    // 1. Try the game's live lcz() dictionary FIRST so conditions, actions, races,
                    //    gods, specs, and relics speak in the currently selected game language.
                    std::string rep;
                    if (ResolveGameTokenCached(tokStart, tokLen, rep)) {
                        for (const char* q = rep.c_str(); *q && d < end; ++q) *d++ = *q;
                    } else if (const char* simpleLoc = LookupLocalizedSimpleToken(tokStart, tokLen)) {
                        // 2. Built-in localized stat/resource/class table (works in tests & fallback).
                        for (const char* q = simpleLoc; *q && d < end; ++q) *d++ = *q;
                    } else {
                        // 3. Last-resort humanizer when lcz() has no entry (e.g. unit tests / unknown token).
                        const char* p = nullptr;
                        bool keepLower = false;
                        if (strncmp(tokStart, "CONDNAME_", 9) == 0) {
                            p = tokStart + 9;
                            if      (strncmp(p, "BUFF_",   5) == 0) p += 5;
                            else if (strncmp(p, "DEBUFF_", 7) == 0) p += 7;
                            else if (strncmp(p, "MINION_", 7) == 0) p += 7;
                        } else if (strncmp(tokStart, "STAT_", 5) == 0) {
                            p = tokStart + 5;
                        } else if (strncmp(tokStart, "ACTION_", 7) == 0) {
                            p = tokStart + 7;
                            keepLower = true;
                        } else if (strncmp(tokStart, "CLASS_", 6) == 0) {
                            p = tokStart + 6;
                        } else if (strncmp(tokStart, "RACE_", 5) == 0) {
                            p = tokStart + 5;
                        } else if (strncmp(tokStart, "SPELL_", 6) == 0) {
                            p = tokStart + 6;
                            keepLower = true;
                        } else if (strncmp(tokStart, "GODTI_", 6) == 0) {
                            p = tokStart + 6;
                        } else if (strncmp(tokStart, "RES_", 4) == 0) {
                            p = tokStart + 4;
                        } else if (tokLen == 8 && strncmp(tokStart, "TIMELINE", 8) == 0) {
                            p = tokStart;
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
                }
                s = close + 1;
                continue;
            }
        }
        *d++ = *s++;
    }
    *d = '\0';

    // Normalize whitespace/punctuation artifacts (collapse space runs, drop space-before-punct,
    // collapse comma runs, collapse double periods "..", and split missing space in "word.Word").
    char* r = out; char* w = out;
    while (*r) {
        if (*r == ' ' || *r == '\t') {
            while (r[1] == ' ' || r[1] == '\t') r++;
            char n = r[1];
            if (n == '\0' || n == ',' || n == '.' || n == '!' || n == '?' || n == ';' || n == ':') {
                r++; continue;                 // drop space before punctuation / at end
            }
            *w++ = ' '; r++;
        } else if (*r == ',') {
            *w++ = ','; r++;
            for (;;) { char* t = r; while (*t == ' ') t++; if (*t == ',') r = t + 1; else break; }
        } else if (*r == '.' && r[1] == '.' && r[2] != '.') {
            // Collapse accidental double period ("..") without touching ellipsis ("...")
            *w++ = '.'; r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';

    // Insert missing space after sentence-ending period before uppercase letter (e.g. "...spells.Socket...")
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

// Strip color codes like [#00CB00] and trim trailing spaces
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

// Forward declaration: substitute runtime placeholders ({PLAYERNAME}, {CASTLENAME}, {REALMGODNAME})
static const char* SubstitutePlaceholders(const char* text);

// True if a GameMaker BGR color integer (or inline green Scribble tag) indicates healing
// (e.g. c_lime = 65280 = 0x00FF00, c_green = 32768 = 0x008000, [#00FF77]).
static bool IsHealingFloatingColor(double colorVal, const char* rawText) {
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

// Format battle obj_floatingtext for speech:
// - Cleans Scribble tags, color codes, and newlines (expanding stat/resource icons).
// - Suppresses empty or zero ("0") floating text.
// - Distinguishes green healing numbers ("<N> healed" / "<N> healed (Mend)") from white/red
//   damage numbers ("<N> damage" / "<N> damage (Burn)") using obj_floatingtext.color.
// - NEVER appends damage/healed to status/buff/gem/stat strings ("Protected", "Defense +35", etc.).
static bool FormatBattleFloatingText(const char* rawText, char* out, int outSize, double colorVal = 16777215.0) {
    if (!rawText || !rawText[0] || !out || outSize < 2) {
        if (out && outSize > 0) out[0] = '\0';
        return false;
    }
    bool isHeal = IsHealingFloatingColor(colorVal, rawText);
    int dmgMatchup = isHeal ? -1 : BattleFloatingDamageMatchup(rawText);
    const char* matchupLbl = BattleClassMatchupLabel(dmgMatchup);

    char cleaned[256];
    CleanTextForSpeech(rawText, cleaned, sizeof(cleaned));
    // Trim leading/trailing spaces and trailing commas left by newline replacement
    char* start = cleaned;
    while (*start == ' ' || *start == ',') start++;
    size_t len = strlen(start);
    while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == ',')) start[--len] = '\0';
    if (len == 0 || strcmp(start, "0") == 0) {
        out[0] = '\0';
        return false;
    }

    // Parse leading number: digits/','/'.', optional single magnitude suffix (K/M/B/T), optional '!'.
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

    const char* verb = isCrit ? (isHeal ? Tr(MSTR_FLOAT_CRIT_HEALED) : Tr(MSTR_FLOAT_CRIT_DAMAGE))
                              : (isHeal ? Tr(MSTR_FLOAT_HEALED)      : Tr(MSTR_FLOAT_DAMAGE));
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
    // Leading number followed by parenthesized source, e.g. "1, ({CONDNAME_BUFF_MEND})" or "9! (Bazooka)"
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

static void SpeakText(const char* text, bool interrupt = true) {
    if (!text || !text[0]) return;

    static char cleaned[2048];
    static char tagsClean[2048];
    const char* subbed = SubstitutePlaceholders(text);
    CleanTextForSpeech(subbed ? subbed : text, tagsClean, sizeof(tagsClean));
    // Humanize "{KEYx}" keybinding placeholders (e.g. notebook "press {KEYE}" -> "press E")
    CleanKeyPlaceholders(tagsClean, cleaned, sizeof(cleaned));

    // Don't speak if cleaning removed all content (e.g. icon-only tags like [lanhl1])
    if (cleaned[0] == '\0') return;

    if (!g_speech) return;

    // Prism refuses invalid UTF-8, and the game's text buffers can cut a character in half.
    // Going through UTF-16 replaces such leftovers instead of losing the whole message.
    static wchar_t wide[sizeof(cleaned)];
    static char utf8[sizeof(cleaned) * 3];
    if (MultiByteToWideChar(CP_UTF8, 0, cleaned, -1, wide, (int)(sizeof(wide) / sizeof(wide[0]))) <= 0) return;
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, (int)sizeof(utf8), NULL, NULL) <= 0) return;
    g_speech->Say(utf8, interrupt);
}

// ============================================================
// Graph A11y host adapter (Phase 4). DORMANT until the first Build recipe is
// registered and g_navEnabled is flipped on — the shipping mod is unchanged.
// ============================================================
struct SiralimSpeech : nav::ISpeech {
    void Speak(const std::string& text, bool interrupt) override {
        SpeakText(text.c_str(), interrupt);
    }
};
struct SiralimLog : nav::ILog {
    void Log(const std::string& line) override { DebugLog("[NAV] %s", line.c_str()); }
};

static SiralimSpeech       g_navSpeech;
static SiralimLog          g_navLog;
static nav::Navigator*     g_navigator = nullptr;
static nav::ScreenManager* g_screenMgr = nullptr;
static bool                g_navEnabled = true;   // Phase 4: spec chooser ported onto the kernel

// Defined further down (needs the game-reading helpers); register the ported screens.
static void RegisterSpecChooserScreen(nav::ScreenManager& mgr);
static void RegisterLanguageScreen(nav::ScreenManager& mgr);
static void RegisterMenuScreen(nav::ScreenManager& mgr);
static void RegisterListScreens(nav::ScreenManager& mgr);   // Phase 4: generic list-screen bridges
static void RegisterModMenuScreen(nav::ScreenManager& mgr); // Layer 30: in-game Mod Settings (F2)
static void RefreshModMenuTitle();

static graph::AnnouncerConfig MakeLocalizedAnnouncerConfig() {
    graph::AnnouncerConfig cfg;
    cfg.ExpandedWord  = Tr(MSTR_NAV_EXPANDED);
    cfg.CollapsedWord = Tr(MSTR_NAV_COLLAPSED);
    cfg.Position = [](int i, int n) { return TrPosOf(i, n); };
    return cfg;
}

static void SyncNavigatorLanguage() {
    if (g_navigator) {
        g_navigator->SetAnnouncer(MakeLocalizedAnnouncerConfig());
        g_navigator->NoTooltipText  = Tr(MSTR_NAV_NO_TOOLTIP);
        g_navigator->EmptyGroupText = Tr(MSTR_NAV_EMPTY);
    }
}

// Lazily construct the navigator + manager; screens get registered here as they are ported.
static nav::ScreenManager& GetScreenManager() {
    if (!g_screenMgr) {
        g_navigator = new nav::Navigator(&g_navSpeech, MakeLocalizedAnnouncerConfig(), &g_navLog);
        g_navigator->NoTooltipText  = Tr(MSTR_NAV_NO_TOOLTIP);
        g_navigator->EmptyGroupText = Tr(MSTR_NAV_EMPTY);
        g_screenMgr = new nav::ScreenManager(g_navigator, &g_navLog);
        RegisterSpecChooserScreen(*g_screenMgr);   // Phase 4: first ported screen
        RegisterLanguageScreen(*g_screenMgr);      // Phase 4: language picker
        RegisterMenuScreen(*g_screenMgr);          // Phase 4: main / escape menu + Options submenus
        RegisterListScreens(*g_screenMgr);         // Phase 4: perks / spell-gem craft / bestiary
        RegisterModMenuScreen(*g_screenMgr);       // Layer 30: in-game Mod Settings (F2)
    }
    return *g_screenMgr;
}

// True when a graph-a11y kernel screen (spec chooser / language picker) is currently focused on top
// of the stack. While one is up it OWNS all speech, so the legacy heuristic menu handler must stay
// quiet — otherwise the menu layered BEHIND the kernel screen keeps announcing (e.g. the Options
// "Language" item re-spoken every second while the language picker has focus).
static inline bool KernelScreenActive() {
    return g_navEnabled && g_screenMgr && g_screenMgr->Top() != nullptr;
}

// ============================================================
// Original version.dll forwarding
// ============================================================

static HMODULE g_origVersion = NULL;

static bool LoadOriginalVersion() {
    if (g_origVersion) return true;

    char sysDir[MAX_PATH];
    GetSystemDirectoryA(sysDir, MAX_PATH);
    char dllPath[MAX_PATH];
    snprintf(dllPath, MAX_PATH, "%s\\version.dll", sysDir);

    g_origVersion = LoadLibraryA(dllPath);
    if (!g_origVersion) {
        LogMsg("ERROR: Could not load system version.dll from %s (error %lu)", dllPath, GetLastError());
        return false;
    }
    LogMsg("Loaded system version.dll from %s", dllPath);
    return true;
}

#define FORWARD_FUNC(name, rettype, ...) \
    typedef rettype (WINAPI *name##_t)(__VA_ARGS__); \
    static name##_t orig_##name = NULL; \
    extern "C" __declspec(dllexport) rettype WINAPI name(__VA_ARGS__)

FORWARD_FUNC(GetFileVersionInfoA, BOOL, LPCSTR lptstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
    if (!orig_GetFileVersionInfoA) orig_GetFileVersionInfoA = (GetFileVersionInfoA_t)GetProcAddress(g_origVersion, "GetFileVersionInfoA");
    return orig_GetFileVersionInfoA(lptstrFilename, dwHandle, dwLen, lpData);
}

FORWARD_FUNC(GetFileVersionInfoByHandle, int, int a, int b, int c, int d) {
    if (!orig_GetFileVersionInfoByHandle) orig_GetFileVersionInfoByHandle = (GetFileVersionInfoByHandle_t)GetProcAddress(g_origVersion, "GetFileVersionInfoByHandle");
    return orig_GetFileVersionInfoByHandle(a, b, c, d);
}

FORWARD_FUNC(GetFileVersionInfoExA, BOOL, DWORD dwFlags, LPCSTR lpwstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
    if (!orig_GetFileVersionInfoExA) orig_GetFileVersionInfoExA = (GetFileVersionInfoExA_t)GetProcAddress(g_origVersion, "GetFileVersionInfoExA");
    return orig_GetFileVersionInfoExA(dwFlags, lpwstrFilename, dwHandle, dwLen, lpData);
}

FORWARD_FUNC(GetFileVersionInfoExW, BOOL, DWORD dwFlags, LPCWSTR lpwstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
    if (!orig_GetFileVersionInfoExW) orig_GetFileVersionInfoExW = (GetFileVersionInfoExW_t)GetProcAddress(g_origVersion, "GetFileVersionInfoExW");
    return orig_GetFileVersionInfoExW(dwFlags, lpwstrFilename, dwHandle, dwLen, lpData);
}

FORWARD_FUNC(GetFileVersionInfoSizeA, DWORD, LPCSTR lptstrFilename, LPDWORD lpdwHandle) {
    if (!orig_GetFileVersionInfoSizeA) orig_GetFileVersionInfoSizeA = (GetFileVersionInfoSizeA_t)GetProcAddress(g_origVersion, "GetFileVersionInfoSizeA");
    return orig_GetFileVersionInfoSizeA(lptstrFilename, lpdwHandle);
}

FORWARD_FUNC(GetFileVersionInfoSizeExA, DWORD, DWORD dwFlags, LPCSTR lpwstrFilename, LPDWORD lpdwHandle) {
    if (!orig_GetFileVersionInfoSizeExA) orig_GetFileVersionInfoSizeExA = (GetFileVersionInfoSizeExA_t)GetProcAddress(g_origVersion, "GetFileVersionInfoSizeExA");
    return orig_GetFileVersionInfoSizeExA(dwFlags, lpwstrFilename, lpdwHandle);
}

FORWARD_FUNC(GetFileVersionInfoSizeExW, DWORD, DWORD dwFlags, LPCWSTR lpwstrFilename, LPDWORD lpdwHandle) {
    if (!orig_GetFileVersionInfoSizeExW) orig_GetFileVersionInfoSizeExW = (GetFileVersionInfoSizeExW_t)GetProcAddress(g_origVersion, "GetFileVersionInfoSizeExW");
    return orig_GetFileVersionInfoSizeExW(dwFlags, lpwstrFilename, lpdwHandle);
}

FORWARD_FUNC(GetFileVersionInfoSizeW, DWORD, LPCWSTR lptstrFilename, LPDWORD lpdwHandle) {
    if (!orig_GetFileVersionInfoSizeW) orig_GetFileVersionInfoSizeW = (GetFileVersionInfoSizeW_t)GetProcAddress(g_origVersion, "GetFileVersionInfoSizeW");
    return orig_GetFileVersionInfoSizeW(lptstrFilename, lpdwHandle);
}

FORWARD_FUNC(GetFileVersionInfoW, BOOL, LPCWSTR lptstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
    if (!orig_GetFileVersionInfoW) orig_GetFileVersionInfoW = (GetFileVersionInfoW_t)GetProcAddress(g_origVersion, "GetFileVersionInfoW");
    return orig_GetFileVersionInfoW(lptstrFilename, dwHandle, dwLen, lpData);
}

FORWARD_FUNC(VerFindFileA, DWORD, DWORD uFlags, LPSTR szFileName, LPSTR szWinDir, LPSTR szAppDir, LPSTR szCurDir, PUINT puCurDirLen, LPSTR szDestDir, PUINT puDestDirLen) {
    if (!orig_VerFindFileA) orig_VerFindFileA = (VerFindFileA_t)GetProcAddress(g_origVersion, "VerFindFileA");
    return orig_VerFindFileA(uFlags, szFileName, szWinDir, szAppDir, szCurDir, puCurDirLen, szDestDir, puDestDirLen);
}

FORWARD_FUNC(VerFindFileW, DWORD, DWORD uFlags, LPWSTR szFileName, LPWSTR szWinDir, LPWSTR szAppDir, LPWSTR szCurDir, PUINT puCurDirLen, LPWSTR szDestDir, PUINT puDestDirLen) {
    if (!orig_VerFindFileW) orig_VerFindFileW = (VerFindFileW_t)GetProcAddress(g_origVersion, "VerFindFileW");
    return orig_VerFindFileW(uFlags, szFileName, szWinDir, szAppDir, szCurDir, puCurDirLen, szDestDir, puDestDirLen);
}

FORWARD_FUNC(VerInstallFileA, DWORD, DWORD uFlags, LPSTR szSrcFileName, LPSTR szDestFileName, LPSTR szSrcDir, LPSTR szDestDir, LPSTR szCurDir, LPSTR szTmpFile, PUINT puTmpFileLen) {
    if (!orig_VerInstallFileA) orig_VerInstallFileA = (VerInstallFileA_t)GetProcAddress(g_origVersion, "VerInstallFileA");
    return orig_VerInstallFileA(uFlags, szSrcFileName, szDestFileName, szSrcDir, szDestDir, szCurDir, szTmpFile, puTmpFileLen);
}

FORWARD_FUNC(VerInstallFileW, DWORD, DWORD uFlags, LPWSTR szSrcFileName, LPWSTR szDestFileName, LPWSTR szSrcDir, LPWSTR szDestDir, LPWSTR szCurDir, LPWSTR szTmpFile, PUINT puTmpFileLen) {
    if (!orig_VerInstallFileW) orig_VerInstallFileW = (VerInstallFileW_t)GetProcAddress(g_origVersion, "VerInstallFileW");
    return orig_VerInstallFileW(uFlags, szSrcFileName, szDestFileName, szSrcDir, szDestDir, szCurDir, szTmpFile, puTmpFileLen);
}

FORWARD_FUNC(VerLanguageNameA, DWORD, DWORD wLang, LPSTR szLang, DWORD cchLang) {
    if (!orig_VerLanguageNameA) orig_VerLanguageNameA = (VerLanguageNameA_t)GetProcAddress(g_origVersion, "VerLanguageNameA");
    return orig_VerLanguageNameA(wLang, szLang, cchLang);
}

FORWARD_FUNC(VerLanguageNameW, DWORD, DWORD wLang, LPWSTR szLang, DWORD cchLang) {
    if (!orig_VerLanguageNameW) orig_VerLanguageNameW = (VerLanguageNameW_t)GetProcAddress(g_origVersion, "VerLanguageNameW");
    return orig_VerLanguageNameW(wLang, szLang, cchLang);
}

FORWARD_FUNC(VerQueryValueA, BOOL, LPCVOID pBlock, LPCSTR lpSubBlock, LPVOID* lplpBuffer, PUINT puLen) {
    if (!orig_VerQueryValueA) orig_VerQueryValueA = (VerQueryValueA_t)GetProcAddress(g_origVersion, "VerQueryValueA");
    return orig_VerQueryValueA(pBlock, lpSubBlock, lplpBuffer, puLen);
}

FORWARD_FUNC(VerQueryValueW, BOOL, LPCVOID pBlock, LPCWSTR lpSubBlock, LPVOID* lplpBuffer, PUINT puLen) {
    if (!orig_VerQueryValueW) orig_VerQueryValueW = (VerQueryValueW_t)GetProcAddress(g_origVersion, "VerQueryValueW");
    return orig_VerQueryValueW(pBlock, lpSubBlock, lplpBuffer, puLen);
}

// ============================================================
// NT types for LdrRegisterDllNotification
// ============================================================

typedef struct _MY_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
} MY_UNICODE_STRING;

typedef struct _LDR_DLL_LOADED_NOTIFICATION_DATA {
    ULONG Flags;
    const MY_UNICODE_STRING* FullDllName;
    const MY_UNICODE_STRING* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
} LDR_DLL_LOADED_NOTIFICATION_DATA;

typedef union _LDR_DLL_NOTIFICATION_DATA {
    LDR_DLL_LOADED_NOTIFICATION_DATA Loaded;
    LDR_DLL_LOADED_NOTIFICATION_DATA Unloaded;
} LDR_DLL_NOTIFICATION_DATA;

#define LDR_DLL_NOTIFICATION_REASON_LOADED 1

typedef VOID (CALLBACK *LDR_DLL_NOTIFICATION_FUNCTION)(
    ULONG NotificationReason,
    const LDR_DLL_NOTIFICATION_DATA* NotificationData,
    PVOID Context
);

typedef LONG (NTAPI *LdrRegisterDllNotification_t)(
    ULONG Flags,
    LDR_DLL_NOTIFICATION_FUNCTION NotificationFunction,
    PVOID Context,
    PVOID* Cookie
);

// ============================================================
// GameMaker types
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
#define KIND_REF       15  // GM instance reference (instance ID in i32)

// CInstance forward declaration (opaque to us)
struct CInstance;

// Steam extension function signature (all steam_* exports use this)
typedef void (__cdecl *SteamExtFunc)(RValue& result, CInstance* self, CInstance* other, int argc, RValue* args);

// YYExtensionInitialise signature
typedef void (__cdecl *YYExtInitFunc)(const void* pFuncs, unsigned long long size);

// YYRunnerInterface: stored as raw array of function pointers
static void** g_yyInterface = NULL;
static unsigned long long g_yyInterfaceSize = 0;
static volatile bool g_interfaceCaptured = false;

// ============================================================
// Reusable inline hook (x64, 14-byte absolute jump)
// ============================================================
//
// Uses: FF 25 00 00 00 00 [8-byte address]
// = jmp qword ptr [rip+0], followed by the target address
//
// Each hook slot stores its own saved bytes so multiple hooks
// can coexist independently.

struct InlineHook {
    BYTE savedBytes[14];
    BYTE* target;
    void* detour;

    void Install(BYTE* t, void* d) {
        target = t;
        detour = d;
        DWORD oldProtect;
        VirtualProtect(target, 14, PAGE_EXECUTE_READWRITE, &oldProtect);
        memcpy(savedBytes, target, 14);
        WriteJump();
        VirtualProtect(target, 14, oldProtect, &oldProtect);
        FlushInstructionCache(GetCurrentProcess(), target, 14);
    }

    void Remove() {
        DWORD oldProtect;
        VirtualProtect(target, 14, PAGE_EXECUTE_READWRITE, &oldProtect);
        memcpy(target, savedBytes, 14);
        VirtualProtect(target, 14, oldProtect, &oldProtect);
        FlushInstructionCache(GetCurrentProcess(), target, 14);
    }

    void Reinstall() {
        DWORD oldProtect;
        VirtualProtect(target, 14, PAGE_EXECUTE_READWRITE, &oldProtect);
        WriteJump();
        VirtualProtect(target, 14, oldProtect, &oldProtect);
        FlushInstructionCache(GetCurrentProcess(), target, 14);
    }

private:
    void WriteJump() {
        target[0] = 0xFF;
        target[1] = 0x25;
        *(DWORD*)(target + 2) = 0;
        *(void**)(target + 6) = detour;
    }
};

// Hook slot for YYExtensionInitialise (one-shot, removed after capture)
static InlineHook g_hookExtInit = {};

// Hook slot for steam_gml_update (permanent, per-frame)
static InlineHook g_hookSteamUpdate = {};
static BYTE* g_steamUpdateAddr = NULL; // saved during DLL load notification

// ============================================================
// YYRunnerInterface function types and cached pointers
// ============================================================
//
// These indices are from the GameMaker GMS2.3+ YYRunnerInterface.
// We probe them cautiously — if an index is wrong, we log and skip.

// Index 0: void DebugConsoleOutput(const char* fmt, ...)
typedef void (__cdecl *FN_DebugConsoleOutput)(const char* fmt, ...);

// Index 4: void* YYAlloc(int size)
typedef void* (__cdecl *FN_YYAlloc)(int size);

// Index 6: void YYFree(void* ptr)
typedef void (__cdecl *FN_YYFree)(void* ptr);

// Index 8: void YYCreateString(RValue* result, const char* str)
typedef void (__cdecl *FN_YYCreateString)(RValue* result, const char* str);

// Index 30: int Script_Find_Id(const char* name)
typedef int (__cdecl *FN_ScriptFindId)(const char* name);

// Index 37: bool Code_Function_Find(const char* name, int* index)
typedef bool (__cdecl *FN_CodeFunctionFind)(const char* name, int* index);

// Cached pointers (set during probing, used every frame after)
static FN_DebugConsoleOutput YY_DebugConsoleOutput = NULL;
static FN_ScriptFindId YY_ScriptFindId = NULL;
static FN_CodeFunctionFind YY_CodeFunctionFind = NULL;
static FN_YYCreateString YY_CreateString = NULL;

// ============================================================
// Thread-safe text buffer (main thread -> background thread)
// ============================================================
//
// Double-buffered: main thread writes to g_textWrite, then sets
// g_textSwap. Background thread copies from g_textRead when swap
// is signalled. No locks needed — only one writer, one reader.

#define TEXT_BUF_SIZE 8192

static char g_textBufA[TEXT_BUF_SIZE];
static char g_textBufB[TEXT_BUF_SIZE];
static char* g_textWrite = g_textBufA;  // main thread writes here
static char* g_textRead  = g_textBufB;  // background thread reads here
static volatile bool g_textSwap = false; // signal: new data available

static void SwapTextBuffers() {
    // Swap pointers (only main thread calls this)
    char* tmp = g_textWrite;
    g_textWrite = g_textRead;
    g_textRead = tmp;
    g_textSwap = true;
}

// ============================================================
// Pointer validation (replaces SEH which MinGW doesn't support)
// ============================================================

// Check if a pointer is in committed, readable memory
static bool IsReadablePtr(void* ptr, size_t size = 8) {
    if (!ptr) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    DWORD badFlags = PAGE_NOACCESS | PAGE_GUARD;
    return (mbi.Protect & badFlags) == 0;
}

// Check if a pointer is in committed, executable memory
static bool IsValidCodePtr(void* ptr) {
    if (!ptr) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    DWORD execFlags = PAGE_EXECUTE | PAGE_EXECUTE_READ |
                      PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & execFlags) != 0;
}

// Get the module that contains a given address
static HMODULE GetModuleForAddr(void* addr) {
    HMODULE hMod = NULL;
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)addr, &hMod);
    return hMod;
}

// ============================================================
// Probing state machine (v2 — empirical interface discovery)
// ============================================================
//
// The interface layout differs from the standard GMS2.3 SDK.
// We probe empirically: classify entries, explore self/other
// CInstance pointers, and scan the exe for GM runtime functions.

enum ProbePhase {
    PROBE_WAIT = 0,
    PROBE_SETUP,                // set up function pointers from hardcoded offsets
    PROBE_EXPLORE_INSTANCES,    // find game objects and read their variables
    PROBE_ACTIVE,               // probing complete, actively reading game state
};

static volatile int g_probePhase = PROBE_WAIT;
static int g_frameCount = 0;
static int g_probeFrame = 0;

// Saved pointers from the hooked function for probing
static CInstance* g_savedSelf = NULL;
static CInstance* g_savedOther = NULL;

// Game exe info
static BYTE* g_exeBase = NULL;
static size_t g_exeSize = 0;

// Discovered GM built-in function pointers (populated by scanning)
// Signature: void func(RValue& result, CInstance* self, CInstance* other, int argc, RValue* args)
typedef void (__cdecl *GM_BuiltinFunc)(RValue& result, CInstance* self, CInstance* other, int argc, RValue* args);

static GM_BuiltinFunc g_fn_show_debug_message = NULL;
static GM_BuiltinFunc g_fn_variable_global_get = NULL;
static GM_BuiltinFunc g_fn_variable_global_set = NULL;
static GM_BuiltinFunc g_fn_variable_global_exists = NULL;
static GM_BuiltinFunc g_fn_variable_global_get_names = NULL;
static GM_BuiltinFunc g_fn_variable_instance_get = NULL;
static GM_BuiltinFunc g_fn_variable_instance_exists = NULL;
static GM_BuiltinFunc g_fn_variable_instance_get_names = NULL;
static GM_BuiltinFunc g_fn_instance_find = NULL;
static GM_BuiltinFunc g_fn_instance_number = NULL;
static GM_BuiltinFunc g_fn_instance_exists = NULL;
static GM_BuiltinFunc g_fn_object_get_name = NULL;
static GM_BuiltinFunc g_fn_object_is_ancestor = NULL;
static GM_BuiltinFunc g_fn_room_get_name = NULL;
static GM_BuiltinFunc g_fn_ds_map_find_value = NULL;
static GM_BuiltinFunc g_fn_ds_list_size = NULL;
static GM_BuiltinFunc g_fn_ds_list_find_value = NULL;
static GM_BuiltinFunc g_fn_ds_list_find_index = NULL;  // exe + 0x78fa960
static GM_BuiltinFunc g_fn_position_meeting = NULL;
static GM_BuiltinFunc g_fn_instance_position = NULL;
static GM_BuiltinFunc g_fn_place_free = NULL;
static GM_BuiltinFunc g_fn_io_clear = NULL;
static GM_BuiltinFunc g_fn_window_handle = NULL;

// Compiled YYC script & context helpers (verified from obj_artifactbox_Draw_64 in SiralimUltimate.exe)
typedef RValue* (__cdecl *YYGML_ScriptFn)(CInstance* self, CInstance* other, RValue& result, int argc, RValue** argv);
typedef void    (__cdecl *YYGML_PushCtxFn)(CInstance* self);
typedef void    (__cdecl *YYGML_PopCtxFn)(int count);
typedef void    (__cdecl *YYGML_FreeRVFn)(RValue* rv);
typedef void*   (__cdecl *YYGML_InstIterInitFn)(void* iterBuf, int idOrObj, CInstance* self, CInstance* other, bool flag);
typedef CInstance* (__cdecl *YYGML_InstIterFirstFn)(void* iterBuf);

static YYGML_ScriptFn  g_fn_inv_ItemGetName        = NULL; // exe + 0x1d388f0
static YYGML_ScriptFn  g_fn_inv_ItemGetDescription = NULL; // exe + 0x1d323d0
static YYGML_ScriptFn  g_fn_inv_ArtifactStatString = NULL; // exe + 0x1ceab70 (1 arg: artifact)
static YYGML_ScriptFn  g_fn_inv_NetherStoneStatString = NULL; // exe + 0x1d9b7e0 (1 arg: stone)
static YYGML_ScriptFn  g_fn_scr_RawConditionName   = NULL; // exe + 0x66285d0
static YYGML_ScriptFn  g_fn_scr_ConditionDesc      = NULL; // exe + 0x1fa33b0
static YYGML_ScriptFn  g_fn_lcz                    = NULL; // exe + 0x1dc5060
static YYGML_ScriptFn  g_fn_process_all_macros     = NULL; // exe + 0x6847c30
static YYGML_ScriptFn  g_fn_process_complex_macros = NULL; // exe + 0x6848590
static YYGML_ScriptFn  g_fn_scr_BiomeName          = NULL; // exe + 0x1f22140
static YYGML_ScriptFn  g_fn_scr_BiomeGod           = NULL; // exe + 0x1f21450
static YYGML_ScriptFn  g_fn_scr_RealmBoostName     = NULL; // exe + 0x6630710
static YYGML_ScriptFn  g_fn_scr_RealmPropertyName      = NULL; // exe + 0x663b6e0
static YYGML_ScriptFn  g_fn_scr_GetEnemyLevel          = NULL; // exe + 0x6146740
static YYGML_ScriptFn  g_fn_scr_PersonalityString      = NULL; // exe + 0x6516f80
static YYGML_ScriptFn  g_fn_scr_PersonalityStatInc     = NULL; // exe + 0x65134c0
static YYGML_ScriptFn  g_fn_scr_PersonalityStatDec     = NULL; // exe + 0x6512410
static YYGML_ScriptFn  g_fn_scr_GetPlayTimeAsString    = NULL; // exe + 0x6162ba0
static YYGML_ScriptFn  g_fn_scr_PlayerName             = NULL; // exe + 0x6538f20
static YYGML_ScriptFn  g_fn_scr_LangSpec               = NULL; // exe + 0x63ae9f0
static YYGML_ScriptFn  g_fn_scr_SpecializationDesc     = NULL; // exe + 0x66cb410
static YYGML_ScriptFn  g_fn_scr_ProjectGetName         = NULL; // exe + 0x6556250
static YYGML_ScriptFn  g_fn_scr_ProjectItemName        = NULL; // exe + 0x655ca00
static YYGML_ScriptFn  g_fn_scr_ProjectRequiredParts   = NULL; // exe + 0x657a530
static YYGML_ScriptFn  g_fn_scr_ProjectRequiredDust    = NULL; // exe + 0x6577910
static YYGML_ScriptFn  g_fn_scr_GodLevel               = NULL; // exe + 0x619e020
static YYGML_ScriptFn  g_fn_scr_NotificationText       = NULL; // exe + 0x64cbc10 (obj_knowtext popup text)
static YYGML_ScriptFn  g_fn_scr_GodExpReq              = NULL; // exe + 0x619c7e0
static YYGML_ScriptFn  g_fn_scr_FalseGodName           = NULL; // exe + 0x60a1c00
static YYGML_ScriptFn  g_fn_scr_RuneName               = NULL; // exe + 0x666c8a0
static YYGML_ScriptFn  g_fn_scr_RuneBonusRep           = NULL; // exe + 0x666bbf0
static YYGML_ScriptFn  g_fn_scr_AchievementPoints      = NULL; // exe + 0x1ef14d0
static YYGML_ScriptFn  g_fn_scr_AchievementPointsMax   = NULL; // exe + 0x1ef1730
static YYGML_ScriptFn  g_fn_scr_AchievementDone        = NULL; // exe + 0x1ef0790
static YYGML_ScriptFn  g_fn_scr_LangRace               = NULL; // exe + 0x63a74c0
static YYGML_ScriptFn  g_fn_scr_MasterKills            = NULL; // exe + 0x64998a0
static YYGML_ScriptFn  g_fn_inv_SpellGemPropertyString    = NULL; // exe + 0x1db0bc0
static YYGML_ScriptFn  g_fn_inv_SpellGemCanHaveProperty   = NULL; // exe + 0x1da8360
static YYGML_ScriptFn  g_fn_inv_SpellGemGetMaterialByStat = NULL; // exe + 0x1dacef0
static YYGML_ScriptFn  g_fn_scr_Key                       = NULL; // exe + 0x6390040
static YYGML_ScriptFn  g_fn_scr_GodBossName               = NULL; // exe + 0x6196e30
static YYGML_ScriptFn  g_fn_scr_GodBattleLevel            = NULL; // exe + 0x61945f0
static YYGML_ScriptFn  g_fn_scr_FameLevel                 = NULL; // exe + 0x60a3280
static YYGML_ScriptFn  g_fn_scr_SpecializationPlaystyle   = NULL; // exe + 0x66d06b0
static YYGML_ScriptFn  g_fn_scr_SpecIsAscended            = NULL; // exe + 0x66d57f0
static YYGML_ScriptFn  g_fn_scr_CreatureLevel             = NULL; // exe + 0x1fc9290
static YYGML_ScriptFn  g_fn_scr_CreatureClass             = NULL; // exe + 0x1fc6a00
// Batch 5
static YYGML_ScriptFn  g_fn_scr_CritHasGodforge         = NULL; // exe + 0x202be50 (crit, god)
static YYGML_ScriptFn  g_fn_scr_RelicName               = NULL; // exe + 0x6650ce0 (relic id)
static YYGML_ScriptFn  g_fn_scr_FalseGodLore            = NULL; // exe + 0x60a1200 (false god id)
static YYGML_ScriptFn  g_fn_scr_ProjectMaxAmount        = NULL; // exe + 0x656e960 (no args)
static YYGML_ScriptFn  g_fn_scr_KnowledgeGetRank2       = NULL; // exe + 0x639a400 (creature id) -> 0=F..6=S
static YYGML_ScriptFn  g_fn_inv_CardOwned               = NULL; // exe + 0x1cf34a0 (creature id)
static YYGML_ScriptFn  g_fn_scr_TavernRuleDescription   = NULL; // exe + 0x670b800 (global.tavernrule)
static YYGML_ScriptFn  g_fn_scr_MacroGetEnglishLine    = NULL; // exe + 0x646a730 (macro line string)
static YYGML_ScriptFn  g_fn_scr_WardrobeName          = NULL; // exe + 0x672af60 (costume id -> name)
static YYGML_ScriptFn  g_fn_inv_CardsInSet            = NULL; // exe + 0x1cf8e40 (race, 0 owned / 1 total)
static YYGML_ScriptFn  g_fn_scr_DecorationName        = NULL; // exe + 0x6067500 (decoration id -> name)
static YYGML_ScriptFn  g_fn_scr_DecorationCatName     = NULL; // exe + 0x5f4c830 (category -> name)
static YYGML_PushCtxFn g_fn_push_ctx                   = NULL; // exe + 0x7895860
static YYGML_PopCtxFn  g_fn_pop_ctx                = NULL; // exe + 0x78957b0
static YYGML_FreeRVFn  g_fn_free_rvalue            = NULL; // exe + 0x28c140
static YYGML_InstIterInitFn  g_fn_inst_iter_init   = NULL; // exe + 0x7940290
static YYGML_InstIterFirstFn g_fn_inst_iter_first  = NULL; // exe + 0x79404d0

// GameMaker RefString structure (for constructing string RValues)
struct RefString {
    const char* str;
    int refCount;
    int size;
};

// Helper: construct a string RValue on the stack (not GC-managed)
static void MakeStringRValue(RValue* rv, RefString* ref, const char* str) {
    ref->str = str;
    ref->refCount = 1000000; // large refcount so GM won't free it
    ref->size = (int)strlen(str);
    rv->ptr = (void*)ref;
    rv->flags = 0;
    rv->kind = KIND_STRING;
}

// Helper: construct a real number RValue
static void MakeRealRValue(RValue* rv, double val) {
    rv->val = val;
    rv->flags = 0;
    rv->kind = KIND_REAL;
}

// Helper: log an RValue's content (debug-only, used during probing)
static void LogRValue(const char* prefix, const char* name, const RValue& val) {
    if (!g_debugMode) return;
    switch (val.kind) {
        case KIND_STRING:
            if (val.ptr) {
                RefString* rs = (RefString*)val.ptr;
                if (IsReadablePtr(rs) && IsReadablePtr((void*)rs->str, 1)) {
                    int len = (int)strlen(rs->str);
                    if (len > 120) {
                        DebugLog("%s%s = \"%.120s...\" (string, len=%d)", prefix, name, rs->str, len);
                    } else {
                        DebugLog("%s%s = \"%s\" (string)", prefix, name, rs->str);
                    }
                } else {
                    DebugLog("%s%s = string(unreadable ptr)", prefix, name);
                }
            } else {
                DebugLog("%s%s = string(null)", prefix, name);
            }
            break;
        case KIND_REAL:
            DebugLog("%s%s = %.4f (real)", prefix, name, val.val);
            break;
        case KIND_INT32:
            DebugLog("%s%s = %d (int32)", prefix, name, val.i32);
            break;
        case KIND_INT64:
            DebugLog("%s%s = %lld (int64)", prefix, name, val.i64);
            break;
        case KIND_BOOL:
            DebugLog("%s%s = %s (bool)", prefix, name,
                (val.val != 0.0 || val.i32 != 0) ? "true" : "false");
            break;
        case KIND_ARRAY:
            DebugLog("%s%s = [array] ptr=%p", prefix, name, val.ptr);
            break;
        case KIND_UNDEFINED:
            DebugLog("%s%s = undefined", prefix, name);
            break;
        case KIND_PTR:
            DebugLog("%s%s = ptr(%p)", prefix, name, val.ptr);
            break;
        case KIND_REF:
            DebugLog("%s%s = ref(id=%d)", prefix, name, val.i32);
            break;
        default:
            DebugLog("%s%s = kind=%u val=%.4f i32=%d ptr=%p", prefix, name,
                val.kind, val.val, val.i32, val.ptr);
            break;
    }
}

// Helper: extract a double from an RValue regardless of kind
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

// Helper: extract a string from an RValue (returns NULL if not a string)
static const char* RValueToString(const RValue& rv) {
    if (rv.kind != KIND_STRING || !rv.ptr) return NULL;
    RefString* rs = (RefString*)rv.ptr;
    if (!IsReadablePtr(rs) || !IsReadablePtr((void*)rs->str, 1)) return NULL;
    return rs->str;
}

// Helper: read an element from a GM array RValue by index
// GM arrays: RValue(kind=ARRAY) -> ptr to RefDynamicArrayOfRValue -> offset+8 is RValue* data
// Helper: read element at index from a GM array RValue (bounds-checked via RefDynamicArrayOfRValue::length at +0x24,
// verified from array_length at exe+0x78abae0).
static bool ReadArrayElement(const RValue& arrVal, int index, RValue& out) {
    memset(&out, 0, sizeof(out));
    if (arrVal.kind != KIND_ARRAY || !arrVal.ptr) return false;
    if (!IsReadablePtr(arrVal.ptr, 0x28)) return false;
    unsigned char* arrStruct = (unsigned char*)arrVal.ptr;
    int arrLen = *(const int*)(arrStruct + 0x24);
    if (index < 0 || arrLen <= 0 || index >= arrLen) return false;
    RValue* data = *(RValue**)(arrStruct + 8);
    if (!data) return false;
    if (!IsReadablePtr(&data[index], sizeof(RValue))) return false;
    out = data[index];
    return true;
}

// Helper: get GM array length directly from RefDynamicArrayOfRValue::length (+0x24, verified from array_length)
static int GetArrayLength(const RValue& arrVal, int maxScan = 100) {
    if (arrVal.kind != KIND_ARRAY || !arrVal.ptr) return 0;
    if (!IsReadablePtr(arrVal.ptr, 0x28)) return 0;
    unsigned char* arrStruct = (unsigned char*)arrVal.ptr;
    int arrLen = *(const int*)(arrStruct + 0x24);
    if (arrLen <= 0) return 0;
    return (arrLen < maxScan) ? arrLen : maxScan;
}

// Instance scan state (spread across frames)
static int g_scanObjIdx = 0;           // current object index being scanned
static int g_scanMaxObj = 1160;        // total objects to scan
static int g_liveObjCount = 0;         // how many live objects found
#define MAX_LIVE_OBJECTS 200
static int g_liveObjIndices[MAX_LIVE_OBJECTS];  // object indices with instances
static int g_liveObjCounts[MAX_LIVE_OBJECTS];   // instance counts
static int g_varScanIdx = 0;           // current live object being var-scanned
static int g_scanPass = 0;             // which scan pass (0=first, 1=rescan after delay)

// ============================================================
// Active speech state — tracks what was last spoken to avoid repeats
// ============================================================
static int g_lastRoomIdx = -999;             // last spoken room index
static char g_lastMenuTitle[256] = "";       // last spoken menu title
static char g_lastDialogText[512] = "";      // last spoken dialog text
static int g_lastMenuSelection = -999;       // last spoken menu selection index
static char g_lastSelectionText[256] = "";   // last spoken selection text
static int g_activeFrameInterval = 5;        // check every N frames (60fps -> ~12 times/sec)

// Key GM object indices (populated during PROBE_EXPLORE_INSTANCES)
static int g_objIdx_menu = -1;
static int g_objIdx_controller = -1;
static int g_objIdx_textManager = -1;
static int g_objIdx_menuContext = -1;
static int g_objIdx_titleMenu = -1;
static int g_objIdx_credits = -1;
static int g_objIdx_cloudhandling = -1;
static int g_objIdx_loading = -1;
static int g_objIdx_warncorruptdata = -1;
static int g_objIdx_saveconfirm = -1;
static int g_objIdx_splashhelper = -1;
static int g_objIdx_gatemenu = -1;
static int g_objIdx_famescreen = -1;
static int g_objIdx_keno = -1;
static int g_objIdx_boardgame = -1;
static int g_objIdx_scratchcard = -1;
static int g_objIdx_slot1 = -1;
static int g_objIdx_slotparent = -1;
static int g_objIdx_optionmessage = -1;
static int g_objIdx_creaturebattlemenu = -1;
static int g_objIdx_confirmflee = -1;
static int g_objIdx_reorder = -1;
static int g_objIdx_creatureselector = -1;
static int g_objIdx_levelmatch = -1;
static int g_objIdx_renameselect = -1;
static int g_objIdx_specswitch = -1;
// Batch 3: Summoning, Fusion & Menagerie
static int g_objIdx_summoncreature = -1;
static int g_objIdx_summonconfirm = -1;
static int g_objIdx_breeding_choose = -1;
static int g_objIdx_fusecolorswap = -1;
static int g_objIdx_stabledeposit = -1;
static int g_objIdx_stablewithdraw = -1;
static int g_objIdx_stablegroups = -1;
static int g_objIdx_stablerelease = -1;
static int g_objIdx_stablerelease2 = -1;
static int g_objIdx_stablelock = -1;
static int g_objIdx_mdmenu = -1;
// Batch 4: Blacksmith, Enchanter & Nether Stones
static int g_objIdx_bsbrand = -1;
static int g_objIdx_bsbrand_new = -1;
static int g_objIdx_bssalvage = -1;
static int g_objIdx_bssalvage2 = -1;
static int g_objIdx_bssalvagemass = -1;
static int g_objIdx_etch = -1;
static int g_objIdx_spelltransmute = -1;
static int g_objIdx_masstransmute = -1;
static int g_objIdx_spellenchant = -1;
static int g_objIdx_spelldisenchant = -1;
static int g_objIdx_grindnetherstone = -1;
static int g_objIdx_massgrind = -1;
static int g_objIdx_netherstoneview = -1;
static int g_objIdx_conversion = -1;
static int g_objIdx_transmogrify = -1;
// Batch 5: Endgame (Godforge, Reliquary, Anointments, Guilds, Projects, Arena)
static int g_objIdx_godforge = -1;
static int g_objIdx_godforge_choose = -1;
static int g_objIdx_reliquary = -1;
static int g_objIdx_relicmeta = -1;
static int g_objIdx_unattune = -1;
static int g_objIdx_anointpicker = -1;
static int g_objIdx_charmcandle = -1;
static int g_objIdx_bounty = -1;
static int g_objIdx_runepicker = -1;
static int g_objIdx_projectlist = -1;
static int g_objIdx_draft = -1;
static int g_objIdx_arenareplace = -1;
static int g_objIdx_banlist = -1;
static int g_objIdx_questlog = -1;
static int g_objIdx_hkmenu = -1;
static int g_objIdx_immenu = -1;
static int g_objIdx_disableeffects = -1;
static int g_objIdx_itemsetcontext = -1;
static int g_objIdx_itemgroups = -1;
static int g_objIdx_itemconfirmuse = -1;
static int g_objIdx_macroassign = -1;
static int g_objIdx_macroeditor = -1;
// Batch 7: Cosmetics, Card Album, Credits Book, Library, Vendor & Decoration mode
static int g_objIdx_applyskin = -1;
static int g_objIdx_doskin = -1;
static int g_objIdx_unskin = -1;
static int g_objIdx_wardrobe = -1;
static int g_objIdx_accessory = -1;
static int g_objIdx_accessory_choose = -1;
static int g_objIdx_titles = -1;
static int g_objIdx_cardalbum = -1;
static int g_objIdx_creditsbook = -1;
static int g_objIdx_library = -1;
static int g_objIdx_vendorshop = -1;
static int g_objIdx_decorationmenu = -1;
static int g_objIdx_declist = -1;
static int g_objIdx_decstyler = -1;
static int g_objIdx_decshoplist = -1;
static int g_objIdx_decinteract = -1;
static int g_objIdx_decinteract2 = -1;

// ============================================================
// General object scanner — tracks all alive objects and auto-reads menus
// ============================================================

// Track which objects were alive last scan (bitfield would be better but simple array works)
#define MAX_TRACKED_OBJ 1200
static bool g_wasAlive[MAX_TRACKED_OBJ];       // was this object alive last scan?
static bool g_objectScanInit = false;           // have we done the first scan?
static int g_lastScanFrame = 0;                 // frame of last full scan
#define SCAN_INTERVAL 120                        // full scan every 120 frames (~2 sec)

// Currently active menu object tracking
static int g_activeMenuObjIdx = -1;             // object index of the current menu-like object
static double g_activeMenuInstId = -1;          // instance ID
static double g_activeMenuSel = -999;           // last selection value
static double g_activeMenuState = -999;         // last menu state value
static char g_activeMenuSelVar[32] = "menuSelected"; // variable name for selection
static char g_activeMenuTextVar[32] = "menuText";   // variable name for text array
static char g_activeMenuLastStr[256] = "";           // last .str value (description tracking for obj_bsupgrade etc.)
static int g_lastForceReannounceFrame = 0;           // cooldown for forceReannounce to prevent spam

// Currently active message/dialog object tracking (objects with text but no menuSelected)
static int g_activeMessageObjIdx = -1;          // object index of the current message object
static double g_activeMessageInstId = -1;       // instance ID
static char g_lastMessageText[1024] = "";       // last spoken message text (to detect changes)
static int g_messageObjIndex = -1;              // cached object index for obj_message (found during scan)

// Currently active input field tracking
static int g_activeInputObjIdx = -1;            // object index of obj_input
static double g_activeInputInstId = -1;         // instance ID
static char g_lastInputText[256] = "";          // last spoken input text

// Currently active text input field tracking (obj_input_text — per-character)
static int g_activeInputTextObjIdx = -1;        // object index of obj_input_text
static double g_activeInputTextInstId = -1;     // instance ID
static char g_lastInputFieldText[256] = "";     // last text content (for char-by-char diff)

// Confirmation dialog tracking (cmenu/cSelected/mode in spec chooser, etc.)
static double g_activeConfirmSel = -999;        // last spoken confirm selection
static int g_activeConfirmMode = 0;             // last known mode value

// Prompt cooldown — suppress initial selection noise right after a prompt speaks
// Keep short (12 frames = ~0.2s) so the player's first arrow press on obj_optionmessage isn't eaten.
static int g_promptSpokenFrame = -999;
#define PROMPT_COOLDOWN_FRAMES 12

// State-change cooldown — suppress first selection read after state change (stale menu array)
static int g_stateChangeFrame = -999;           // frame when state last changed
#define STATE_CHANGE_COOLDOWN 15                // suppress for ~0.25 seconds at 60fps

// Last spoken menu item (for submenu title announcement on state change)
static char g_lastSpokenMenuItem[128] = "";

// Last spoken spec class name (for "Play as X?" prompt)
static char g_lastSpokenSpecName[64] = "";

// Runtime spec ID -> class name map (discovered at runtime)
#define MAX_SPEC_SLOTS 50
static int g_specIdMap[MAX_SPEC_SLOTS];         // game spec ID for each slot
static char g_specNameMap[MAX_SPEC_SLOTS][64];   // class name for each slot (empty = unknown)
static int g_specMapCount = 0;                   // number of entries populated

// Page tracking for multi-page menus
static double g_activeMenuPage = -999;  // last known page number

// Cached state-specific variable names (resolved on state change, reused every frame)
static char g_cachedSelVar[32] = "";
static char g_cachedTextVar[32] = "";
static double g_cachedForState = -999;  // the state these were resolved for
static int g_cachedForMenuObj = -1;     // the menu object index these were resolved for

// Multi-watch: track all suffixed selection variables to detect which one the game actually uses
static const int MAX_WATCH_SUFFIXES = 11; // 0 (base) + 1..10
static double g_watchSelValues[MAX_WATCH_SUFFIXES]; // last known values for menuSelected, menuSelected1..10
static bool g_watchSelExists[MAX_WATCH_SUFFIXES];   // whether each suffixed var exists
static bool g_suffixConfirmed = false;              // true once we've seen a selection change
static int g_confirmedSuffix = -1;                  // the suffix that actually changed

// Battle object tracking — these objects can appear and die within one scan interval
static int g_objIdx_floatingtext = -1;          // obj_floatingtext object index (battle damage/status popups)
static int g_objIdx_floatingtextow = -1;        // obj_floatingtextow object index (overworld pickup/interact popups)
static int g_objIdx_battlemessage = -1;         // obj_battlemessage object index
static int g_objIdx_battlecontroller = -1;      // obj_battlecontroller object index
static int g_objIdx_victoryscreen = -1;         // obj_victoryscreen object index
static int g_objIdx_specchoose = -1;            // obj_specchoose object index
static int g_objIdx_languagechoose = -1;        // obj_languagechoose object index (first-run language picker)
static int g_objIdx_advancedoptions = -1;       // obj_advancedoptions (New Game toggles: story mode, ironman)
static int g_objIdx_advancedoptionsPrompt = -1; // obj_advancedoptions_prompt
static int g_objIdx_input = -1;                 // obj_input (name entry field)
static int g_objIdx_inputBig = -1;              // obj_input_big (multiline note editor wrapper)
static int g_objIdx_inputText = -1;             // obj_input_text (per-character text widget)
static int g_objIdx_quest = -1;                 // obj_quest object index
static int g_objIdx_notebook = -1;              // obj_notebook (player's freeform notes: 5 pages x 20 lines)
static int g_objIdx_royaltysheet = -1;          // obj_royaltysheet (perks screen: menuSelected + selstr)
static int g_objIdx_gemcraft = -1;              // obj_gemcraft (spell gem crafting: menuText + rstr)
static int g_objIdx_gemmod = -1;                // obj_gemmod (spell gem enchant/disenchant/upgrade)
static int g_objIdx_shop = -1;                  // obj_shop (god/merchant/NPC shops)
static int g_objIdx_blessings = -1;             // obj_blessings (god altar blessings list)
static int g_objIdx_savetext = -1;              // obj_savetext ("Game Saved!" toast)
static int g_objIdx_beastiary = -1;             // obj_library_beastiary (bestiary: itemselected + matname)
static int g_objIdx_battlespellbook = -1;       // obj_battlespellbook (battle cast: menuSelected + .str + spellsonpage)
static int g_objIdx_libraryparent = -1;         // obj_libraryparent (shares instId with obj_library_beastiary)
static int g_objIdx_codex = -1;                 // obj_codex (codex reference lists: itemselected + chaps/chaptext + itemsonpage)
static int g_objIdx_blessinglist = -1;          // obj_blessinglist (Blessings of the Gods: itemselected + items + itemsonpage)
static int g_objIdx_artifact = -1;              // obj_artifact (artifact item instances)
static int g_objIdx_artifactview = -1;          // obj_artifactview (View Artifact detail popup)
static int g_objIdx_artifactbox = -1;           // obj_artifactbox (artifact/gem detail & reward popup)
static int g_objIdx_bsforge = -1;               // obj_bsforge (blacksmith forge: menuText types + .rstr)
static int g_objIdx_bsupgrade = -1;             // obj_bsupgrade (blacksmith upgrade/socket/unsocket: stages 0/1/2)
static int g_objIdx_itemmenu = -1;              // obj_itemmenu (inventory & equip artifact/items: menuSelected + .str)
static int g_objIdx_equipspellgems = -1;        // obj_equipspellgems (creature spell gem slots: spells/menuSelected + stage)
static int g_objIdx_critsheet = -1;             // obj_critsheet (creature sheet & traits pages: crit + page/pages)
static int g_objIdx_achievemenu = -1;           // obj_achievemenu (Achievements detail browser: page/pages/onpage/ach)
static int g_objIdx_achievefilter = -1;         // obj_achievefilter (Achievements filter selector)
static int g_objIdx_anointments = -1;           // obj_anointments (Character -> Anointments: selstr + itemsonpage)
static int g_objIdx_mastery = -1;               // obj_mastery (Character -> Mastery: race kills + itemsonpage)
static int g_objIdx_lasthistory = -1;           // obj_lasthistory (Main Menu -> Battle History: global.last_history ds_list)
static int g_objIdx_history = -1;               // obj_history (In-Battle Combat History: obj_battlecontroller.history_list ds_list)
static int g_objIdx_inspect = -1;               // obj_inspect (In-Battle creature inspection sheet)
static int g_objIdx_battletargetselector = -1;  // obj_battletargetselector (In-Battle target/inspect selector)
static int g_objIdx_Control = -1;               // obj_Control (Realm controller — holds realm god .name)
static int g_lastQuestPollFrame = 0;            // last frame we polled quest data

// Language tables & lookup helpers (kLanguages, GetLanguageName, FindLanguageByCode,
// GetLanguageNameByCode, GetLanguageCsvColByCode) live in realm_format.h.
static char g_lastFloatingText[256] = "";       // last spoken floating text (deduplicate on cleaned text)
static int g_lastFloatingTextFrame = 0;         // frame when last floating text was spoken
static double g_lastFloatingInstId = -1;        // legacy last spoken obj_floatingtext instId
static double g_seenBattleFloatIds[32] = {};    // ring buffer of spoken obj_floatingtext instIds (battle)
static int g_seenBattleFloatWrite = 0;
static double g_seenOwFloatIds[16] = {};         // ring buffer of spoken obj_floatingtextow instIds
static int    g_seenOwFloatWrite = 0;            // next write slot in g_seenOwFloatIds
static bool g_inBattle = false;                 // true when obj_battlecontroller has live instances
static int g_lastBattleCheckFrame = 0;          // frame of last battle state check

// Quest tracking — persistent session set (never wiped on battle transitions) + cached summary
#define MAX_TRACKED_QUESTS 64
static char g_questName[256] = "";    // latest/active quest name (fallback)
static char g_questDesc[512] = "";    // latest/active quest desc (fallback)
static char g_cachedQuestSummary[1536] = ""; // full active quest list snapshot (used during battle)
static char g_knownQuestNames[MAX_TRACKED_QUESTS][256]; // session-persistent announced quest names
static int g_knownQuestCount = 0;
static bool g_questsBaselineDone = false;       // true after first non-empty overworld quest poll

static int g_objIdx_tutorialmsg = -1;  // obj_tutorialmsg object index

// Realm selector tracking (obj_realmselector — teleportation shrine / dungeon entry)
static int g_objIdx_realmselector = -1;         // object index
static int g_realmSelActive = 0;                // 1 = realm selector is alive and tracked
static double g_realmSelInstId = -1;            // instance ID
static double g_realmSelState = -999;           // last state value
static double g_realmSelAltSel = -999;          // last altselected value
static double g_realmSelLastPage = -999;        // last page value
static double g_realmSelLastInstab = -999;      // last instability value
static double g_realmSelDigitSel = -999;        // last digitSelected value
static char g_realmSelLastStr[64] = "";         // last depth string

// ============================================================
// Navigation system — POI, audio beacon, pathfinding
// ============================================================

// Key GM object indices for navigation and battle (populated during PROBE_EXPLORE_INSTANCES)
static int g_objIdx_player = -1;
static int g_objIdx_wall = -1;
static int g_objIdx_ground = -1;
static int g_objIdx_interact = -1;
static int g_objIdx_collision = -1;
static int g_objIdx_castledebris = -1;
static int g_objIdx_decoration = -1;
static int g_objIdx_debris = -1;
static int g_objIdx_npc = -1;
static int g_objIdx_npc_ngp = -1;
static int g_objIdx_divinationcandle = -1;
static int g_objIdx_creature = -1;  // obj_creature — party/enemy creatures in battle

// Player position (updated every 3 frames during PROBE_ACTIVE)
static double g_playerX = 0.0, g_playerY = 0.0;
static double g_prevPlayerX = 0.0, g_prevPlayerY = 0.0;
static bool g_playerPosValid = false;

// Keyboard input state
static bool g_keyPrev[256] = {};
static int g_keyLastFrame[256] = {};  // frame when key was last accepted
#define KEY_DEBOUNCE_FRAMES 10

// Runtime caches for {PLAYERNAME}, {CASTLENAME}, {REALMGODNAME} placeholder substitution
static char g_playerName[64] = "";
static char g_castleName[64] = "";
static char g_realmGodName[128] = "";

// Player interaction tracking
static double g_playerInteracting = 0.0;
static bool g_playerInteractingTracked = false;

// Helper: read a global variable as a double, returns 0 if not found
static double ReadGlobalReal(CInstance* self, CInstance* other, const char* name) {
    if (!g_fn_variable_global_exists || !g_fn_variable_global_get) return 0;
    RefString ref;
    RValue arg;
    MakeStringRValue(&arg, &ref, name);
    RValue r;
    memset(&r, 0, sizeof(r));
    g_fn_variable_global_exists(r, self, other, 1, &arg);
    bool exists = (r.kind == KIND_BOOL || r.kind == KIND_REAL) && (r.val != 0.0 || r.i32 != 0);
    if (!exists) return 0;
    RefString ref2;
    RValue arg2;
    MakeStringRValue(&arg2, &ref2, name);
    RValue val;
    memset(&val, 0, sizeof(val));
    g_fn_variable_global_get(val, self, other, 1, &arg2);
    return RValueToDouble(val);
}

// Helper: read a global variable as a string, returns NULL if not found
static const char* ReadGlobalString(CInstance* self, CInstance* other, const char* name) {
    if (!g_fn_variable_global_exists || !g_fn_variable_global_get) return NULL;
    RefString ref;
    RValue arg;
    MakeStringRValue(&arg, &ref, name);
    RValue r;
    memset(&r, 0, sizeof(r));
    g_fn_variable_global_exists(r, self, other, 1, &arg);
    bool exists = (r.kind == KIND_BOOL || r.kind == KIND_REAL) && (r.val != 0.0 || r.i32 != 0);
    if (!exists) return NULL;
    RefString ref2;
    RValue arg2;
    MakeStringRValue(&arg2, &ref2, name);
    RValue val;
    memset(&val, 0, sizeof(val));
    g_fn_variable_global_get(val, self, other, 1, &arg2);
    return RValueToString(val);
}

// Helper: get first instance ID for an object index, returns -1 if none
static double GetInstanceId(CInstance* self, CInstance* other, int objIdx) {
    if (!g_fn_instance_number || !g_fn_instance_find || objIdx < 0) return -1;
    RValue argObj;
    MakeRealRValue(&argObj, (double)objIdx);
    RValue r;
    memset(&r, 0, sizeof(r));
    g_fn_instance_number(r, self, other, 1, &argObj);
    if (RValueToDouble(r) <= 0) return -1;
    int count = (int)RValueToDouble(r);
    RValue findArgs[2];
    MakeRealRValue(&findArgs[0], (double)objIdx);
    MakeRealRValue(&findArgs[1], 0.0);
    RValue instR;
    memset(&instR, 0, sizeof(instR));
    g_fn_instance_find(instR, self, other, 2, findArgs);
    double first = RValueToDouble(instR);
    // obj_library_beastiary and obj_library can exist more than once with showme=0:
    // scr_DecorationInteract creates a new obj_library_beastiary on every Summoning Brazier open
    // without destroying previous hidden instances, and rooms can hold multiple obj_library
    // bookshelves. Scan backwards from newest (count-1) so a freshly opened Brazier is found
    // immediately even after 8+ opens, while still finding older toggled instances.
    if (count > 1 && (objIdx == g_objIdx_beastiary || objIdx == g_objIdx_library) && g_fn_variable_instance_get) {
        double visibleCand = -1;
        int found = SelectNewestVisibleIndex(count, 512, [&](int n) -> bool {
            MakeRealRValue(&findArgs[1], (double)n);
            memset(&instR, 0, sizeof(instR));
            g_fn_instance_find(instR, self, other, 2, findArgs);
            double cand = RValueToDouble(instR);
            if (cand <= 0) return false;
            RValue ga[2]; MakeRealRValue(&ga[0], cand);
            RefString ref; MakeStringRValue(&ga[1], &ref, "showme");
            RValue v; memset(&v, 0, sizeof(v));
            g_fn_variable_instance_get(v, self, other, 2, ga);
            int k = v.kind & 0x1F;
            if ((k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64 || k == KIND_BOOL) && RValueToDouble(v) > 0) {
                visibleCand = cand;
                return true;
            }
            return false;
        });
        if (found >= 0 && visibleCand > 0) return visibleCand;
    }
    return first;
}

// Helper: read an instance variable as string, returns NULL if not found/not string
static const char* ReadInstanceString(CInstance* self, CInstance* other, double instId, const char* varName) {
    if (!g_fn_variable_instance_get || instId <= 0) return NULL;
    RValue getArgs[2];
    MakeRealRValue(&getArgs[0], instId);
    RefString ref;
    MakeStringRValue(&getArgs[1], &ref, varName);
    RValue val;
    memset(&val, 0, sizeof(val));
    g_fn_variable_instance_get(val, self, other, 2, getArgs);
    return RValueToString(val);
}

// Helper: read an instance variable as double, returns defaultVal if not found
static double ReadInstanceReal(CInstance* self, CInstance* other, double instId, const char* varName, double defaultVal = 0.0) {
    if (!g_fn_variable_instance_get || instId <= 0) return defaultVal;
    RValue getArgs[2];
    MakeRealRValue(&getArgs[0], instId);
    RefString ref;
    MakeStringRValue(&getArgs[1], &ref, varName);
    RValue val;
    memset(&val, 0, sizeof(val));
    g_fn_variable_instance_get(val, self, other, 2, getArgs);
    if (val.kind == KIND_UNDEFINED) return defaultVal;
    return RValueToDouble(val);
}

// Helper: check if an instance variable exists
static bool InstanceVarExists(CInstance* self, CInstance* other, double instId, const char* varName) {
    if (!g_fn_variable_instance_exists || instId <= 0) return false;
    RValue getArgs[2];
    MakeRealRValue(&getArgs[0], instId);
    RefString ref;
    MakeStringRValue(&getArgs[1], &ref, varName);
    RValue r;
    memset(&r, 0, sizeof(r));
    g_fn_variable_instance_exists(r, self, other, 2, getArgs);
    return (r.kind == KIND_BOOL || r.kind == KIND_REAL) && (r.val != 0.0 || r.i32 != 0);
}

// Helper: substitute {PLAYERNAME}, {CASTLENAME}, and {REALMGODNAME} in spoken text.
// Reads live globals / obj_Control when available and caches them for battle/menus.
// Returns a static buffer — only valid until next call.
static const char* SubstitutePlaceholders(const char* text) {
    static char buf[2048];
    if (!text) return NULL;
    if (!strstr(text, "{PLAYERNAME}") && !strstr(text, "{CASTLENAME}") && !strstr(text, "{REALMGODNAME}")) {
        return text;
    }

    // Refresh caches lazily from live game state when running in PROBE_ACTIVE
    if (g_savedSelf && g_fn_variable_global_get) {
        const char* pn = ReadGlobalString(g_savedSelf, g_savedOther, "playername");
        if (pn && pn[0]) {
            strncpy(g_playerName, pn, sizeof(g_playerName) - 1);
            g_playerName[sizeof(g_playerName) - 1] = '\0';
        }
        const char* cn = ReadGlobalString(g_savedSelf, g_savedOther, "castlename");
        if (cn && cn[0]) {
            strncpy(g_castleName, cn, sizeof(g_castleName) - 1);
            g_castleName[sizeof(g_castleName) - 1] = '\0';
        }
    }
    if (g_savedSelf && g_objIdx_Control >= 0) {
        double ctrlId = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_Control);
        if (ctrlId > 0) {
            const char* gn = ReadInstanceString(g_savedSelf, g_savedOther, ctrlId, "name");
            if (gn && gn[0]) {
                strncpy(g_realmGodName, gn, sizeof(g_realmGodName) - 1);
                g_realmGodName[sizeof(g_realmGodName) - 1] = '\0';
            }
        }
    }

    buf[0] = '\0';
    const char* src = text;
    char* dst = buf;
    char* end = buf + sizeof(buf) - 1;
    while (*src && dst < end) {
        if (strncmp(src, "{PLAYERNAME}", 12) == 0) {
            const char* rep = g_playerName[0] ? g_playerName : Tr(MSTR_WORD_PLAYER);
            while (*rep && dst < end) *dst++ = *rep++;
            src += 12;
        } else if (strncmp(src, "{CASTLENAME}", 12) == 0) {
            const char* rep = g_castleName[0] ? g_castleName : Tr(MSTR_WORD_CASTLE);
            while (*rep && dst < end) *dst++ = *rep++;
            src += 12;
        } else if (strncmp(src, "{REALMGODNAME}", 14) == 0) {
            const char* rep = g_realmGodName[0] ? g_realmGodName : Tr(MSTR_WORD_REALM_GOD);
            while (*rep && dst < end) *dst++ = *rep++;
            src += 14;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
    return buf;
}

// ============================================================
// Graph A11y — Screen: obj_specchoose (spec chooser). First screen ported to the kernel (Phase 4).
// The native GameMaker host owns arrow navigation, so we MIRROR the game's selection into the
// kernel cursor (SyncToStructural) and let the announce-once differ speak the landing. Class /
// flavor / playstyle come from the authoritative gameId->CSV-row table; starting creatures are
// read LIVE from .name/.name2. Handles both the spec LIST (mode 0) and the "Play as X?" confirm
// dialog (mode > 0) so all spec-chooser speech has a single owner (no legacy double-announce).
// ============================================================

// When the navigator owns the spec chooser, the legacy heuristic menu paths must not adopt it
// (otherwise both would speak). Gated by g_navEnabled + a resolved object index.
static inline bool NavOwnsSpecChooser() {
    return g_navEnabled && g_objIdx_specchoose >= 0;
}

// Live instance id of the (single) obj_specchoose, or <= 0 when absent.
static double SpecInstId() {
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_specchoose);
}

// "items_advanced" when the advanced-spec list is toggled on, else "items_basic".
static const char* SpecArrayName(double instId) {
    double adv = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "advanced", 0);
    return (adv > 0) ? "items_advanced" : "items_basic";
}

// Fetch an instance array RValue by name. Returns false (out zeroed) on any failure.
static bool ReadInstanceArray(double instId, const char* arrName, RValue& out) {
    memset(&out, 0, sizeof(out));
    if (instId <= 0 || !arrName) return false;
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, arrName)) return false;
    RValue args[2];
    MakeRealRValue(&args[0], instId);
    RefString ref;
    MakeStringRValue(&args[1], &ref, arrName);
    g_fn_variable_instance_get(out, g_savedSelf, g_savedOther, 2, args);
    return out.kind == KIND_ARRAY;
}

// gameId stored at 1-based slot `idx` of the spec array (index 0 is a count). -1 on failure.
static int SpecGameIdAt(double instId, const char* arrName, int idx) {
    if (idx < 1) return -1;
    RValue arr;
    if (!ReadInstanceArray(instId, arrName, arr)) return -1;
    RValue elem;
    if (!ReadArrayElement(arr, idx, elem)) return -1;
    return (int)RValueToDouble(elem);
}

// The combined spoken line for one spec: "ClassName. Flavor. Playstyle. Starting creatures: X and Y."
// Creatures are read live from the instance, so this is only correct for the FOCUSED (== selected)
// spec — which is the only node the differ ever reads out.
static std::string BuildSpecLine(int gameId) {
    std::string out;
    const char* cls = SpecClassByGameId(gameId);
    if (cls && cls[0]) { out += cls; out += "."; }
    int row = SpecCsvRowByGameId(gameId);
    if (row >= 0) {
        const char* desc  = GetLocalizedSpecDesc(row + 1);
        const char* style = GetLocalizedSpecStyle(row + 1);
        if (desc && desc[0])   { out += " "; out += desc; }
        if (style && style[0]) { out += " "; out += style; }
    }
    double instId = SpecInstId();
    // ReadInstanceString shares one static buffer — copy the first creature before reading the second.
    const char* c1 = ReadInstanceString(g_savedSelf, g_savedOther, instId, "name");
    std::string first = (c1 && c1[0]) ? c1 : std::string();
    const char* c2 = ReadInstanceString(g_savedSelf, g_savedOther, instId, "name2");
    std::string second = (c2 && c2[0]) ? c2 : std::string();
    if (!first.empty() && !second.empty())
        out += " " + TrFmt(MSTR_STARTING_CRITS, first, second) + ".";
    else if (!first.empty())
        out += " " + TrFmt(MSTR_STARTING_CRIT, first) + ".";
    if (out.empty()) out = TrFmt(MSTR_SPEC_NUM, std::to_string(gameId));
    return out;
}

// The "Play as X?" prompt for confirm mode: the game's own localized message/desc if present,
// else synthesized from the selected spec's class name.
static std::string BuildConfirmPrompt(double instId) {
    const char* m = ReadInstanceString(g_savedSelf, g_savedOther, instId, "message");
    std::string s = (m && m[0]) ? m : std::string();
    if (s.empty()) {
        const char* d = ReadInstanceString(g_savedSelf, g_savedOther, instId, "desc");
        if (d && d[0]) s = d;
    }
    if (!s.empty()) {
        const char* sub = SubstitutePlaceholders(s.c_str());
        return sub ? std::string(sub) : s;
    }
    int selInt = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", -1);
    const char* cls = SpecClassByGameId(SpecGameIdAt(instId, SpecArrayName(instId), selInt));
    if (cls && cls[0]) return TrFmt(MSTR_PLAY_AS_Q, cls);
    return Tr(MSTR_CONFIRM_Q);
}

static nav::Screen g_specScreen;
static int g_specSyncedSel = -999;  // last selection mirrored into the kernel cursor
static int g_specRawSel    = -999;  // last raw selection value seen (settle debounce)
static int g_specSettle    = 0;     // frames the raw selection has held steady
static int g_specLastMode  = -1;    // last confirm mode (detects list<->confirm transitions)
static const int SPEC_SETTLE_FRAMES = 10;  // let .name/.name2 catch up + avoid fast-scroll spam

static void SpecResetSync() { g_specSyncedSel = -999; g_specRawSel = -999; g_specSettle = 0; }

// Immediate-mode Build recipe: declares the current spec list, or the Yes/No confirm dialog.
static void SpecBuild(graph::GraphBuilder& b) {
    double instId = SpecInstId();
    if (instId <= 0) return;   // nothing to declare -> treated as empty this frame

    int mode = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0);

    if (mode > 0) {
        // Confirm dialog: a "Play as X?" context over the real Yes/No options read from cmenu.
        // cmenu is a fixed-capacity array (slot 0 = count) padded with blank slots, so we stop at
        // the first empty entry rather than declaring the padding (which inflated "n of m").
        b.PushContext(BuildConfirmPrompt(instId));
        RValue arr;
        if (ReadInstanceArray(instId, "cmenu", arr)) {
            int len = GetArrayLength(arr, 20);
            for (int i = 1; i < len; i++) {   // slot 0 is a count
                RValue elem;
                if (!ReadArrayElement(arr, i, elem)) break;
                const char* t = RValueToString(elem);
                if (!t || !t[0]) break;       // trailing slots are padding — stop here
                std::string txt = t;
                graph::NodeVtable vt;
                vt.Announcements.push_back(graph::NodeAnnouncement(
                    [txt]() { return txt; }, graph::kind::Label));
                b.Add(graph::ControlId::Structural("cmenu:" + std::to_string(i)), vt);
            }
        }
        b.PopContext();
        return;
    }

    // List mode: one node per basic (or advanced) spec.
    RValue arr;
    if (!ReadInstanceArray(instId, SpecArrayName(instId), arr)) return;
    int len = GetArrayLength(arr, 60);
    for (int i = 1; i < len; i++) {   // slot 0 is a count
        RValue elem;
        if (!ReadArrayElement(arr, i, elem)) continue;
        int gameId = (int)RValueToDouble(elem);
        if (gameId <= 0) continue;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [gameId]() { return BuildSpecLine(gameId); }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("spec:" + std::to_string(gameId)), vt);
    }
}

// Mirror the game's current selection into the kernel cursor. List mode is debounced so the
// lagging .name/.name2 settle and fast scrolling doesn't queue a line per step; the Yes/No confirm
// has no such lag and syncs immediately. `immediate` forces a list-mode sync on first landing.
static void SpecSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = SpecInstId();
    if (instId <= 0) return;

    int mode = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0);
    if (mode != g_specLastMode) { g_specLastMode = mode; SpecResetSync(); }

    if (mode > 0) {
        int cSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "cSelected", -999);
        if (cSel < 0 || cSel == g_specSyncedSel) return;
        g_specSyncedSel = cSel;
        g_navigator->SyncToStructural(graph::ControlId::Structural("cmenu:" + std::to_string(cSel)));
        return;
    }

    int raw = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", -1);
    if (raw < 1) return;
    if (!immediate) {
        if (raw != g_specRawSel) { g_specRawSel = raw; g_specSettle = 0; return; }
        if (g_specSettle < SPEC_SETTLE_FRAMES) { g_specSettle++; return; }
    } else {
        g_specRawSel = raw; g_specSettle = SPEC_SETTLE_FRAMES;
    }
    if (raw == g_specSyncedSel) return;
    int gameId = SpecGameIdAt(instId, SpecArrayName(instId), raw);
    if (gameId < 0) return;
    g_specSyncedSel = raw;
    g_navigator->SyncToStructural(graph::ControlId::Structural("spec:" + std::to_string(gameId)));
}

// Wire the spec chooser screen into the manager (called once from GetScreenManager).
static void RegisterSpecChooserScreen(nav::ScreenManager& mgr) {
    g_specScreen.ScreenName = Tr(MSTR_CHOOSE_SPEC);
    g_specScreen.Layer      = 10;
    g_specScreen.IsActive   = []() -> bool { return NavOwnsSpecChooser() && SpecInstId() > 0; };
    g_specScreen.Build      = [](graph::GraphBuilder& b) { SpecBuild(b); };
    g_specScreen.OnPush     = []() { g_specScreen.ScreenName = Tr(MSTR_CHOOSE_SPEC); g_specLastMode = -1; SpecResetSync(); };
    g_specScreen.OnFocus    = []() { SpecSyncSelection(true); };
    g_specScreen.OnUpdate   = []() { SpecSyncSelection(false); };
    mgr.Register(&g_specScreen);
}

// ============================================================
// Language picker (obj_languagechoose) — graph-a11y kernel port.
// The game owns the arrows (menuSelected). We read the LIVE `items` array (Scribble tokens
// "[lanI]") and label each slot from the authoritative id table, so the reading order is correct
// BY CONSTRUCTION — no hardcoded reordered name list (the old jumble bug). Selection is mirrored
// into the kernel cursor and the announce-once differ speaks each landing.
// ============================================================
static inline bool NavOwnsLanguage() {
    return g_navEnabled && g_objIdx_languagechoose >= 0;
}
static double LangInstId() {
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_languagechoose);
}

// Parse the language id out of a Scribble token like "[lan2]" / "[lanhl1]" (hl = highlighted):
// the first digit run IS the id. -1 if none.
static int LangIdFromToken(const char* tok) {
    if (!tok) return -1;
    for (const char* p = tok; *p; p++)
        if (*p >= '0' && *p <= '9') return atoi(p);
    return -1;
}

static nav::Screen g_langScreen;
static int g_langSyncedSel = -999;

// Immediate-mode Build: one node per language slot, labelled from the live token -> id -> name.
static void LangBuild(graph::GraphBuilder& b) {
    double instId = LangInstId();
    if (instId <= 0) return;
    RValue arr;
    if (!ReadInstanceArray(instId, "items", arr)) return;
    int len = GetArrayLength(arr, 40);
    for (int i = 1; i < len; i++) {   // slot 0 is a count
        RValue elem;
        if (!ReadArrayElement(arr, i, elem)) break;
        const char* tok = RValueToString(elem);
        if (!tok || !tok[0]) break;   // trailing slots are padding — stop
        int id = LangIdFromToken(tok);
        const char* nm = GetLanguageName(id);
        std::string name = (nm && nm[0]) ? std::string(nm)
                                         : TrFmt(MSTR_LANG_NUM, std::to_string(id));
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [name]() { return name; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("lang:" + std::to_string(i)), vt);
    }
}

// Mirror the game's current selection into the kernel cursor. Language names are static strings
// (no lagging live field like the spec chooser's .name), so no settle debounce is needed.
static void LangSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = LangInstId();
    if (instId <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", -1);
    if (sel < 1) return;
    if (!immediate && sel == g_langSyncedSel) return;
    g_langSyncedSel = sel;
    g_navigator->SyncToStructural(graph::ControlId::Structural("lang:" + std::to_string(sel)));
}

static void RegisterLanguageScreen(nav::ScreenManager& mgr) {
    g_langScreen.ScreenName = Tr(MSTR_CHOOSE_LANG);
    g_langScreen.Layer      = 10;
    g_langScreen.IsActive   = []() -> bool { return NavOwnsLanguage() && LangInstId() > 0; };
    g_langScreen.Build      = [](graph::GraphBuilder& b) { LangBuild(b); };
    g_langScreen.OnPush     = []() { g_langScreen.ScreenName = Tr(MSTR_CHOOSE_LANG); g_langSyncedSel = -999; };
    g_langScreen.OnFocus    = []() { LangSyncSelection(true); };
    g_langScreen.OnUpdate   = []() { LangSyncSelection(false); };
    mgr.Register(&g_langScreen);
}

// ============================================================
// obj_menu (main / escape menu + Options submenus) — graph-a11y kernel port.
// obj_menu is a MEGA-object: ONE instance renders every sub-screen (Character / Creatures / Items /
// Options / Options - Display / Save ... are `.state` values on it, not separate objects — verified
// from the [MENUDUMP] runs). `.title` is the LIVE heading and `.menu` is the game's OWN currently-
// displayed list (it copies the active sub-screen's items into `menu` each frame). So we need NO
// state->array map: read `.title` as a graph CONTEXT and `.menu` as the items, and the path-diff
// announces the heading automatically whenever the title changes (drill in / out). The one-frame lag
// while `.menu` / `.title` re-populate on a screen change is absorbed by a settle debounce (like the
// spec chooser's lagging `.name`). Toggle VALUES (e.g. "Music Volume: 80%") are NOT stored in `menu`
// and stay a follow-up (the long-standing "inner menu values" gap).
// ============================================================
static inline bool NavOwnsMenu() {
    return g_navEnabled && g_objIdx_menu >= 0;
}
static double MenuInstId() {
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_menu);
}

static double ReadGlobalReal(const char* name, double fallback = 0.0);
static double PartyCreatureInst(int slot);
static int    PartyCreatureCount();
static std::string PartyCreatureName(int slot);
static std::string MenuCreaturePanelText(double instId, int slotIndex, const std::string& label);
static std::string MenuCharacterPanelText(double instId, int slotIndex, const std::string& label, const std::string& raw);
static std::string MenuAchievementCatPanelText(double instId, int slotIndex, const std::string& label);
static std::string ReadGlobalNumericText(const char* name);
static std::string MenuCurrencyPanelText(const std::string& label);

// obj_menu's live heading ("Main Menu" / "Options" / "Options - Display" / ...), trailing-trimmed.
static std::string g_menuTitleCache;   // last non-empty obj_menu title (survives the empty-title frame)
static std::string MenuTitle(double instId) {
    const char* t = ReadInstanceString(g_savedSelf, g_savedOther, instId, "title");
    std::string s = (t && t[0]) ? t : std::string();
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    // obj_menu's .title is empty for ~1 frame right after the menu (re)opens; the immediate first
    // landing would then announce the "Menu" fallback before the real "Main Menu" settles in — the
    // double read the user reported. Reuse the last known title across that gap (Build + Sync both
    // call this, so node ids and the heading stay consistent).
    if (s.empty()) return g_menuTitleCache;
    g_menuTitleCache = s;
    return s;
}

static std::string LczOptionLabel(const char* lczKey, const char* fallback);

static bool MenuTitleMatches(const std::string& title, const char* lczKey, const char* enFallback) {
    if (title.empty()) return false;
    if (enFallback && title == enFallback) return true;
    if (lczKey && lczKey[0]) {
        std::string loc = LczOptionLabel(lczKey, "");
        while (!loc.empty() && (loc.back() == ' ' || loc.back() == '\t')) loc.pop_back();
        if (!loc.empty() && title == loc) return true;
    }
    return false;
}

// Effective heading for obj_menu: on the Creatures screen, appends the selected party creature's
// name ("Creatures - Djinn Dreamweaver, 1 of 2") so switching creatures with Left/Right
// immediately announces which creature is focused.
static std::string MenuHeading(double instId) {
    std::string title = MenuTitle(instId);
    if (MenuTitleMatches(title, "L_MENU_TITLE_CREATURES", "Creatures")) {
        int csel = (int)ReadGlobalReal("critselected", 0.0);
        if (csel >= 1) {
            std::string cname = PartyCreatureName(csel);
            int pcount = PartyCreatureCount();
            if (!cname.empty()) {
                title += " - " + cname;
                if (pcount > 1)
                    title += ", " + TrPosOf(csel, pcount);
            }
        }
    }
    return title;
}

// Icon-tag-cleaned label of menu[i] (e.g. "[menu_audioG] Audio" -> "Audio"). Empty if not a string.
static std::string MenuItemLabel(const RValue& arr, int i) {
    RValue elem;
    if (!ReadArrayElement(arr, i, elem)) return std::string();
    const char* s = RValueToString(elem);
    if (!s || !s[0]) return std::string();
    char cleaned[512];
    CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

// Raw (uncleaned) menu[i] string — needed to recover the Scribble icon key for value lookup.
static std::string MenuItemRaw(const RValue& arr, int i) {
    RValue elem;
    if (!ReadArrayElement(arr, i, elem)) return std::string();
    const char* s = RValueToString(elem);
    return (s && s[0]) ? std::string(s) : std::string();
}

// --- Settings VALUE reading (Options submenus) -----------------------------
// A settings item's VALUE (e.g. "Music Volume: 80", "Turbo Mode: On") is NOT in the `menu` label
// array — it lives in a GLOBAL variable. We can't enumerate globals (variable_global_get_names is
// unresolved), so we derive candidate names from the item's Scribble icon key
// ("[musicvolG] Music Volume" -> "musicvol") and read the one that EXISTS. Existence-gating means a
// wrong guess shows NO value (just the label), never a wrong one — safe by construction (the
// spec-chooser lesson). We only do this on a real settings SCREEN (title starts "Options - ") so
// navigation menus (Main Menu / Character / ...) never get a spurious value, and we SKIP items whose
// icon key repeats on the screen (e.g. two "[soundvolG]") since the icon can't disambiguate them.
static bool GlobalExists(const char* name) {
    if (!g_fn_variable_global_exists || !name || !name[0]) return false;
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, name);
    RValue r; memset(&r, 0, sizeof(r));
    g_fn_variable_global_exists(r, g_savedSelf, g_savedOther, 1, &arg);
    return (r.kind == KIND_BOOL || r.kind == KIND_REAL) && (r.val != 0.0 || r.i32 != 0);
}

// Instance ids of the current quests (obj_quest) from global.quests, without completed ones.
static std::vector<double> ReadActiveQuestInstances(CInstance* self, CInstance* other) {
    std::vector<double> ids;
    if (!g_fn_variable_global_get || !GlobalExists("quests")) return ids;
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, "quests");
    RValue arr; memset(&arr, 0, sizeof(arr));
    g_fn_variable_global_get(arr, self, other, 1, &arg);
    if (arr.kind != KIND_ARRAY) return ids;
    int len = GetArrayLength(arr, 64);
    for (int i = 0; i < len; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el)) break;
        double id = RValueToDouble(el);
        if (id <= 100000.0) continue; // skip slot 0 count or empty slots
        bool dup = false;
        for (double prev : ids) if (prev == id) { dup = true; break; }
        if (!dup) ids.push_back(id);
    }
    return ids;
}

static double ReadGlobalReal(const char* name, double fallback) {
    if (!g_fn_variable_global_get || !GlobalExists(name)) return fallback;
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, name);
    RValue val; memset(&val, 0, sizeof(val));
    g_fn_variable_global_get(val, g_savedSelf, g_savedOther, 1, &arg);
    if (val.kind == KIND_UNDEFINED || val.kind == KIND_STRING || val.kind == KIND_ARRAY) return fallback;
    return RValueToDouble(val);
}

// Read a numeric global that may be stored as EITHER a big-number string (big_add/big_sub) OR a real/int.
static std::string ReadGlobalNumericText(const char* name) {
    if (!g_fn_variable_global_get || !GlobalExists(name)) return std::string();
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, name);
    RValue val; memset(&val, 0, sizeof(val));
    g_fn_variable_global_get(val, g_savedSelf, g_savedOther, 1, &arg);
    if (val.kind == KIND_STRING) {
        const char* s = RValueToString(val);
        return (s && s[0]) ? std::string(s) : std::string("0");
    }
    if (val.kind == KIND_UNDEFINED || val.kind == KIND_ARRAY) return std::string();
    double d = RValueToDouble(val);
    char buf[64];
    if (d == (double)(long long)d) snprintf(buf, sizeof(buf), "%lld", (long long)d);
    else                            snprintf(buf, sizeof(buf), "%.2f", d);
    return std::string(buf);
}

// Live right-hand Currency panel readout on Main Menu (mirrors obj_menu_Draw_64 +0x257d9..+0x3d0db).
// Reads the 5 basic resources (brimstone, crystal, essence, granite, ppower), the 5 special
// currencies (glamour, glory, notoriety, piety, stardust), and any non-zero God Emblems.
static std::string MenuCurrencyPanelText(const std::string& label) {
    static const struct { const char* global; ModStrId displayId; } kBasicRes[] = {
        { "brimstone", MSTR_RES_BRIMSTONE },
        { "crystal",   MSTR_RES_CRYSTAL   },
        { "essence",   MSTR_RES_ESSENCE   },
        { "granite",   MSTR_RES_GRANITE   },
        { "ppower",    MSTR_RES_POWER     },
    };
    static const struct { const char* global; ModStrId displayId; } kSpecialCur[] = {
        { "glamour",   MSTR_GLAMOUR_WORD  },
        { "glory",     MSTR_GLORY_WORD    },
        { "notoriety", MSTR_RES_NOTORIETY },
        { "piety",     MSTR_RES_PIETY     },
        { "stardust",  MSTR_STARDUST_WORD },
    };

    std::string out = label + ".";
    bool anyBasic = false;
    for (const auto& r : kBasicRes) {
        std::string v = ReadGlobalNumericText(r.global);
        if (v.empty()) continue;
        out += anyBasic ? ", " : " ";
        out += Tr(r.displayId);
        out += " ";
        out += v;
        anyBasic = true;
    }
    if (anyBasic) out += ".";

    bool anySpec = false;
    for (const auto& c : kSpecialCur) {
        std::string v = ReadGlobalNumericText(c.global);
        if (v.empty()) continue;
        out += anySpec ? ", " : " ";
        out += Tr(c.displayId);
        out += " ";
        out += v;
        anySpec = true;
    }
    if (anySpec) out += ".";

    // Owned God Emblems (global.emblems[0..30]): only announce non-zero counts
    if (g_fn_variable_global_get && GlobalExists("emblems")) {
        RefString eRef; RValue eArg; MakeStringRValue(&eArg, &eRef, "emblems");
        RValue eArr; memset(&eArr, 0, sizeof(eArr));
        g_fn_variable_global_get(eArr, g_savedSelf, g_savedOther, 1, &eArg);
        if (eArr.kind == KIND_ARRAY) {
            std::string embList;
            for (int g = 0; g < GOD_COUNT; g++) {
                RValue el;
                if (!ReadArrayElement(eArr, g, el)) continue;
                std::string vs;
                bool nonZero = false;
                if (el.kind == KIND_STRING) {
                    const char* s = RValueToString(el);
                    if (s && s[0] && strcmp(s, "0") != 0) { vs = s; nonZero = true; }
                } else if (el.kind == KIND_REAL || el.kind == KIND_INT32 || el.kind == KIND_INT64) {
                    long long n = (long long)RValueToDouble(el);
                    if (n > 0) { vs = std::to_string(n); nonZero = true; }
                }
                if (nonZero) {
                    const char* gname = GetGodName(g);
                    if (!embList.empty()) embList += ", ";
                    embList += std::string(gname ? gname : TrFmt(MSTR_GOD_NUM, std::to_string(g))) + " " + vs;
                }
            }
            if (!embList.empty()) {
                out += " " + TrFmt(MSTR_EMBLEMS_LBL, embList) + ".";
            }
        }
    }
    return out;
}

// Forward declarations for helpers defined further down.
static std::string CallLczRaw(const char* key);
static double CallYYCScriptReal2(YYGML_ScriptFn fn, const RValue& a0, const RValue& a1, double defVal);

// Resolve a localized option label via lcz(), falling back to English if unavailable,
// and normalizing all-caps "ON"/"OFF" to "On"/"Off" for natural TTS pronunciation.
static std::string LczOptionLabel(const char* lczKey, const char* fallback) {
    if (lczKey && lczKey[0]) {
        std::string raw = CallLczRaw(lczKey);
        if (!raw.empty()) {
            char cleaned[256];
            CleanTextForSpeech(raw.c_str(), cleaned, sizeof(cleaned));
            if (cleaned[0]) return NormalizeOptionLabel(std::string(cleaned));
        }
    }
    return fallback ? NormalizeOptionLabel(std::string(fallback)) : std::string();
}

static std::string LczOptionChoice(const OptionChoiceKey& choice) {
    if (!choice.lczKey[0] && !choice.fallback[0]) return std::string();
    return LczOptionLabel(choice.lczKey, choice.fallback);
}

// Safely invoke gml_Script_scr_Key(vkCode) (exe + 0x6390040) to convert a mapped keycode
// (global.mapE, mapQ, mapF, mapS, mapA, mapD, mapW) into its human-readable key name.
static std::string CallScrKey(double vkCode) {
    if (!g_fn_scr_Key || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return std::string();
    RValue arg;
    memset(&arg, 0, sizeof(arg));
    arg.val  = vkCode;
    arg.kind = KIND_REAL;
    RValue* argPtr = &arg;
    RValue res;
    memset(&res, 0, sizeof(res));
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = g_fn_scr_Key(g_savedSelf, g_savedOther, res, 1, &argPtr);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) return std::string();
    const RValue& src = ret ? *ret : res;
    std::string out;
    if ((src.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(src);
        if (s && s[0]) {
            out = FormatScrKeyString(std::string(s));
        }
    }
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Exact live value string for any Options submenu item, verified directly from
// obj_menu_Step_0, obj_menu_Draw_64, and obj_menu_KeyPress_68 in SiralimUltimate.exe:
//   state 16 = Display (5 slots)
//   state 17 = Audio (8 slots)
//   state 18 = Gameplay (16 slots)
//   state 19 = Controls (PC: 9 slots; Mobile: 21 slots)
//   state 27 = Battle Text (12 slots)
static std::string MenuOptionValueText(double instId, int menuState, int slotIdx, int count) {
    if (!g_fn_variable_global_get) return std::string();

    auto readOnOff = [](const char* gname, bool inverted) -> std::string {
        if (!GlobalExists(gname)) return std::string();
        double v = ReadGlobalReal(gname, -1.0);
        if (v < 0.0) return std::string();
        std::string onLbl  = LczOptionLabel("L_MENU_OPTION_ON",  Tr(MSTR_WORD_ON));
        std::string offLbl = LczOptionLabel("L_MENU_OPTION_OFF", Tr(MSTR_WORD_OFF));
        return FormatOptionOnOff(v, inverted, onLbl, offLbl);
    };

    switch (menuState) {
        case 16: { // Options - Display
            switch (slotIdx) {
                case 1: { // Zoom
                    if (!GlobalExists("zoom")) return std::string();
                    return FormatOptionZoom(ReadGlobalReal("zoom", 0.0));
                }
                case 2: // Alternative Font
                    return readOnOff("smooth_font", false);
                case 3: { // Language
                    if (!GlobalExists("language")) return std::string();
                    const char* code = ReadGlobalString(g_savedSelf, g_savedOther, "language");
                    const char* ln = GetLanguageNameByCode(code);
                    return (ln && ln[0]) ? std::string(ln) : std::string();
                }
                case 4: // Weather Effects
                    return readOnOff("weather_enabled", false);
                case 5: { // Colorblind/Effects
                    if (!GlobalExists("screeneffect")) return std::string();
                    int eff = (int)ReadGlobalReal("screeneffect", -1.0);
                    return LczOptionChoice(OptionScreenEffectKey(eff));
                }
                default: return std::string();
            }
        }
        case 17: { // Options - Audio
            switch (slotIdx) {
                case 1: // Music Volume (0..100)
                    return GlobalExists("music")
                        ? FormatOptionPercent(ReadGlobalReal("music", 0.0), false) : std::string();
                case 2: // Sound Volume (0..100)
                    return GlobalExists("sound")
                        ? FormatOptionPercent(ReadGlobalReal("sound", 0.0), false) : std::string();
                case 3: // Battle Sound Volume (0..100)
                    return GlobalExists("sound_battle")
                        ? FormatOptionPercent(ReadGlobalReal("sound_battle", 0.0), false) : std::string();
                case 4: // Battle Music
                    return readOnOff("battle_music", false);
                case 5: { // Chiptune Music (0=Random, 1=Always, else=Never)
                    if (!GlobalExists("chiptune_mode")) return std::string();
                    return LczOptionChoice(OptionChiptuneKey((int)ReadGlobalReal("chiptune_mode", -1.0)));
                }
                case 6: // Menu Sounds
                    return readOnOff("menusounds", false);
                case 7: // Casting Sound Effect
                    return readOnOff("spellcast_sound", false);
                case 8: // Mute In Background (INVERTED: bgaudio==1 -> Off, bgaudio==0 -> On)
                    return readOnOff("bgaudio", true);
                default: return std::string();
            }
        }
        case 27: { // Options - Battle Text (12 items, all 0=All, 1=Nothing, 2=Allies, 3=Enemies)
            static const char* const kBTextGlobals[12] = {
                "text_buffs",    "text_damage",  "text_debuffs",  "text_gems",
                "text_heal",     "text_minion",  "text_misc",     "text_ohko",
                "text_resurrect","text_statgain","text_statloss", "text_trait"
            };
            if (slotIdx < 1 || slotIdx > 12) return std::string();
            const char* gn = kBTextGlobals[slotIdx - 1];
            if (!GlobalExists(gn)) return std::string();
            return LczOptionChoice(OptionBattleTextKey((int)ReadGlobalReal(gn, -1.0)));
        }
        case 18: { // Options - Gameplay (16 items)
            switch (slotIdx) {
                case 1:  return readOnOff("favor_hud", false);
                case 2: { // Turbo Mode (0=Off, 1=Turbo, 2=Ultra)
                    if (!GlobalExists("turbomode")) return std::string();
                    return LczOptionChoice(OptionTurboModeKey((int)ReadGlobalReal("turbomode", -1.0)));
                }
                case 3:  return readOnOff("macrodebug", false);
                case 4:  return readOnOff("movespeed", false);
                case 5:  return readOnOff("blindmode", false);
                case 6:  return readOnOff("hidenotifications", false);
                case 7:  return readOnOff("show_noti_knowledge", false);
                case 8:  return readOnOff("show_noti_summon", false);
                case 9:  return readOnOff("enemyfusepalette", false);
                case 10: { // Loot Display Filter (0=Nothing, 1=Normal, 2=Strict)
                    if (!GlobalExists("lootfilter")) return std::string();
                    return LczOptionChoice(OptionLootFilterKey((int)ReadGlobalReal("lootfilter", -1.0)));
                }
                case 11: return readOnOff("animations", false);
                case 12: return readOnOff("eyecandy", false);
                case 13: return readOnOff("zerotext", false);
                case 14: return readOnOff("autopickup", false);
                case 15: return readOnOff("skipfloating", false);
                case 16: { // Game Difficulty (1..9)
                    if (!GlobalExists("difficultylevel")) return std::string();
                    std::string out = FormatOptionDifficulty(ReadGlobalReal("difficultylevel", 1.0));
                    if (g_fn_scr_GetEnemyLevel) {
                        int deepest = (int)ReadGlobalReal("deepestfloor", 1.0);
                        if (deepest < 1) deepest = 1;
                        RValue a0, a1;
                        MakeRealRValue(&a0, (double)deepest);
                        MakeRealRValue(&a1, 1.0);
                        int elvl = (int)CallYYCScriptReal2(g_fn_scr_GetEnemyLevel, a0, a1, -1.0);
                        if (elvl >= 1) out += ", " + TrFmt(MSTR_RS_DEPTH, std::to_string(deepest)) + ", " + TrFmt(MSTR_RS_ENEMY_LEVEL, std::to_string(elvl));
                    }
                    return out;
                }
                default: return std::string();
            }
        }
        case 19: { // Options - Controls
            if (count <= 12) { // PC layout (9 slots)
                static const char* const kKeyGlobals[7] = {
                    "mapE", "mapQ", "mapF", "mapS", "mapA", "mapD", "mapW"
                };
                if (slotIdx >= 1 && slotIdx <= 7) {
                    if (instId > 0) {
                        int remapping = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "remapping", 0);
                        int curSel    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", -1);
                        if (remapping != 0 && curSel == slotIdx) {
                            return LczOptionLabel("L_MENU_DESC_REBIND2", Tr(MSTR_PRESS_ANY_BIND));
                        }
                    }
                    const char* gn = kKeyGlobals[slotIdx - 1];
                    if (!GlobalExists(gn)) return std::string();
                    double vk = ReadGlobalReal(gn, -1.0);
                    return (vk >= 0.0) ? CallScrKey(vk) : std::string();
                }
                if (slotIdx == 9) { // Gamepad Support (INVERTED: disable_gamepads==0 -> On, 1 -> Off)
                    return readOnOff("disable_gamepads", true);
                }
                return std::string();
            } else { // Mobile layout (21 slots)
                switch (slotIdx) {
                    case 1: return readOnOff("showtouch", false);
                    case 2: return GlobalExists("touchopacity_new")
                        ? FormatOptionPercent(ReadGlobalReal("touchopacity_new", 0.0), true) : std::string();
                    case 3: return GlobalExists("touchscale_new")
                        ? FormatOptionPercent(ReadGlobalReal("touchscale_new", 0.0), true) : std::string();
                    case 4: {
                        if (!GlobalExists("touchcolor")) return std::string();
                        return LczOptionChoice(OptionTouchColorKey((int)ReadGlobalReal("touchcolor", 0.0)));
                    }
                    case 21: {
                        if (!GlobalExists("dpadmode")) return std::string();
                        return LczOptionChoice(OptionDpadModeKey((int)ReadGlobalReal("dpadmode", 0.0)));
                    }
                    default: return std::string();
                }
            }
        }
        default:
            return std::string();
    }
}

// Clean localized description text for an Options submenu item (mirrors obj_menu_Draw_64 L101530..L122110).
static std::string MenuOptionDescText(int menuState, int slotIdx, int count) {
    OptionChoiceKey dk = OptionDescKey(menuState, slotIdx, count);
    if (!dk.lczKey[0] && !dk.fallback[0]) return std::string();
    std::string raw = (dk.lczKey[0]) ? CallLczRaw(dk.lczKey) : std::string();
    if (raw.empty() && dk.fallback[0]) raw = dk.fallback;
    if (raw.empty()) return std::string();
    if (menuState == 18 && slotIdx == 16) {
        int deepest = (int)ReadGlobalReal("deepestfloor", 1.0);
        if (deepest < 1) deepest = 1;
        int elvl = -1;
        if (g_fn_scr_GetEnemyLevel) {
            RValue a0, a1;
            MakeRealRValue(&a0, (double)deepest);
            MakeRealRValue(&a1, 1.0);
            elvl = (int)CallYYCScriptReal2(g_fn_scr_GetEnemyLevel, a0, a1, -1.0);
        }
        raw = FormatDifficultyDesc(raw, deepest, elvl);
    }
    char tagsClean[2048];
    char finalBuf[2048];
    CleanTextForSpeech(raw.c_str(), tagsClean, sizeof(tagsClean));
    CleanKeyPlaceholders(tagsClean, finalBuf, sizeof(finalBuf));
    return std::string(finalBuf);
}

static nav::Screen g_menuScreen;
static std::string g_menuSyncedId;   // last node id mirrored into the kernel cursor
static std::string g_menuLastSig;    // last (title|count|firstItem) signature seen
static int g_menuSettle = 0;         // frames the signature has held steady
static const int MENU_SETTLE_FRAMES = 4;  // let title/menu re-populate on a screen change

static void MenuResetSync() { g_menuSyncedId.clear(); g_menuLastSig.clear(); g_menuSettle = 0; }

// Node id for slot `sel` on screen `title` — title-qualified so the SAME slot number on two screens
// (Main Menu's 1 = Character, Options' 1 = Audio) are DISTINCT ids the differ will re-announce.
static std::string MenuNodeId(const std::string& title, int sel) {
    return "mi:" + title + ":" + std::to_string(sel);
}

// Read the live `menu` array + its count (element [0]). Returns false when absent / empty / garbage.
static bool MenuReadArray(double instId, RValue& arr, int& count) {
    if (!ReadInstanceArray(instId, "menu", arr)) return false;
    RValue cntElem;
    if (!ReadArrayElement(arr, 0, cntElem)) return false;
    count = (int)RValueToDouble(cntElem);
    return (count >= 1 && count <= 50);   // real menus are small; reject padding/garbage counts
}

// Immediate-mode Build: a context labelled with the live title, holding one node per menu item.
// On a settings screen (title "Options - ...") each item's live value is appended ("Turbo Mode: On").
static void MenuBuild(graph::GraphBuilder& b) {
    double instId = MenuInstId();
    if (instId <= 0) return;               // nothing to declare -> treated as empty this frame
    RValue arr; int count;
    if (!MenuReadArray(instId, arr, count)) return;

    std::string rawTitle = MenuTitle(instId);
    bool isMainMenu   = MenuTitleMatches(rawTitle, "L_MENU_TITLE_MAINMENU",     "Main Menu");
    bool creatures    = MenuTitleMatches(rawTitle, "L_MENU_TITLE_CREATURES",    "Creatures");
    bool character    = MenuTitleMatches(rawTitle, "L_MENU_TITLE_CHARACTER",    "Character");
    bool achievements = MenuTitleMatches(rawTitle, "L_MENU_TITLE_ACHIEVEMENTS", "Achievements");
    // Guard against the 1-frame half-transition when entering Creatures/Character from Main Menu
    // (title has already flipped to "Creatures" while menu[] still holds Main Menu's 11-14 items).
    if (creatures && count > 10) {
        std::string firstRaw = MenuItemRaw(arr, 1);
        std::string firstItem = MenuItemLabel(arr, 1);
        if (firstItem == "Map" || firstItem == "Character" ||
            firstRaw.find("menu_map") != std::string::npos ||
            firstRaw.find("menu_character") != std::string::npos ||
            MenuTitleMatches(firstItem, "L_MENU_TITLE_CHARACTER", "Character")) {
            rawTitle = LczOptionLabel("L_MENU_TITLE_MAINMENU", Tr(MSTR_SCR_MAIN_MENU));
            isMainMenu = true;
            creatures = false;
        }
    }
    std::string title    = isMainMenu ? rawTitle : MenuHeading(instId);
    int menuState        = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "state", -1);
    bool settings        = (menuState == 16 || menuState == 17 || menuState == 18 ||
                            menuState == 19 || menuState == 27);   // exact Options submenus (all languages)

    std::vector<std::string> raws(count + 1);
    for (int i = 1; i <= count; i++) {
        raws[i] = MenuItemRaw(arr, i);
    }

    b.PushContext(title.empty() ? std::string(Tr(MSTR_SCR_MENU)) : title);
    for (int i = 1; i <= count; i++) {
        char cleaned[512]; CleanTextForSpeech(raws[i].c_str(), cleaned, sizeof(cleaned));
        std::string label = cleaned[0] ? std::string(cleaned)
                                       : TrFmt(MSTR_ITEM_NUM, std::to_string(i));   // keep slot<->id alignment
        std::string raw = raws[i];
        bool isCurrency = (!settings && !creatures && !character && !achievements &&
            (_stricmp(label.c_str(), "Currency") == 0 ||
             _stricmp(label.c_str(), Tr(MSTR_SCR_CURRENCY)) == 0 ||
             raw.find("currency") != std::string::npos));
        graph::NodeVtable vt;
        if (settings) {
            int slotIdx = i;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [label, menuState, slotIdx, count]() {
                    double id = MenuInstId();
                    std::string v = MenuOptionValueText(id, menuState, slotIdx, count);
                    return v.empty() ? label : (label + ": " + v);
                }, graph::kind::Label, /*live=*/true));
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [menuState, slotIdx, count]() {
                    return MenuOptionDescText(menuState, slotIdx, count);
                }, graph::kind::Tooltip, /*live=*/false));
        } else if (creatures) {
            int slotIdx = i;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [label, slotIdx]() {
                    double id = MenuInstId();
                    return (id > 0) ? MenuCreaturePanelText(id, slotIdx, label) : label;
                }, graph::kind::Label, /*live=*/true));
        } else if (character) {
            int slotIdx = i;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [label, raw, slotIdx]() {
                    double id = MenuInstId();
                    return (id > 0) ? MenuCharacterPanelText(id, slotIdx, label, raw) : label;
                }, graph::kind::Label, /*live=*/true));
        } else if (achievements) {
            int slotIdx = i;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [label, slotIdx]() {
                    double id = MenuInstId();
                    return (id > 0) ? MenuAchievementCatPanelText(id, slotIdx, label) : label;
                }, graph::kind::Label, /*live=*/true));
        } else if (isCurrency) {
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [label]() { return MenuCurrencyPanelText(label); },
                graph::kind::Label, /*live=*/true));
        } else {
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [label]() { return label; }, graph::kind::Label));
        }
        b.Add(graph::ControlId::Structural(MenuNodeId(title, i)), vt);
    }
    b.PopContext();
}

// Mirror menuSelected into the kernel cursor. A screen change (title/count/first-item signature)
// resets a settle timer so the lagging `menu`/`title` re-populate before we land + speak; within one
// screen, arrowing changes only menuSelected (signature stable) and syncs immediately.
static void MenuSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = MenuInstId();
    if (instId <= 0) return;
    RValue arr; int count;
    if (!MenuReadArray(instId, arr, count)) return;

    std::string title = MenuHeading(instId);
    std::string first = MenuItemLabel(arr, 1);
    std::string sig   = title + "|" + std::to_string(count) + "|" + first;

    if (sig != g_menuLastSig) {
        g_menuLastSig = sig;
        if (!immediate) { g_menuSettle = MENU_SETTLE_FRAMES; return; }
        g_menuSettle = 0;
    } else if (g_menuSettle > 0) {
        if (--g_menuSettle > 0) return;
    }

    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", -1);
    if (sel < 1 || sel > count) return;
    std::string id = MenuNodeId(title, sel);
    if (id == g_menuSyncedId) return;
    g_menuSyncedId = id;
    g_navigator->SyncToStructural(graph::ControlId::Structural(id));
}

static void RegisterMenuScreen(nav::ScreenManager& mgr) {
    // Heading is announced by the title CONTEXT via path-diff, so ScreenName stays empty (no dup).
    g_menuScreen.ScreenName = "";
    g_menuScreen.Layer      = 5;   // below the language picker (10), which can open over Options
    g_menuScreen.LiveWatch  = true; // re-announce the focused item when its value changes (left/right)
    g_menuScreen.IsActive   = []() -> bool { return NavOwnsMenu() && MenuInstId() > 0; };
    g_menuScreen.Build      = [](graph::GraphBuilder& b) { MenuBuild(b); };
    g_menuScreen.OnPush     = []() { MenuResetSync(); };
    g_menuScreen.OnFocus    = []() { MenuResetSync(); MenuSyncSelection(true); };
    g_menuScreen.OnUpdate   = []() { MenuSyncSelection(false); };
    mgr.Register(&g_menuScreen);
}

// ============================================================
// Generic legacy list-screen -> graph-a11y kernel bridge.
// Many secondary screens share ONE shape: a single-selection list plus a live description string
// (perks = obj_royaltysheet.selstr, spell-gem craft = obj_gemcraft.rstr, bestiary =
// obj_library_beastiary.matname, ...). Rather than a bespoke port each, a descriptor drives them all
// through the kernel's announce-once differ + live-watch, reusing the PROVEN legacy read logic
// (selection-var probe, text-array probe with RUNTIME base detection, description-var fallback) — so
// there is no guessing and the readout matches the heuristic reader, only cleaner (the kernel becomes
// the sole speaker; legacy A1 is silenced by KernelScreenActive()).
//
// SAFE BY CONSTRUCTION: a screen only CLAIMS its object when it can actually resolve a string list
// (`ListTextVar` != null). If it can't, IsActive stays false, the B-scan skip is bypassed, and the
// legacy reader keeps handling that object exactly as before — so this can never regress a screen to
// silence; worst case is "no change".
// ============================================================

// Same candidate sets the legacy B-scan uses (kept intentionally in sync so behavior matches).
static const char* const kListSelVars[] = {
    "menuSelected", "itemSelected", "itemselected", "mSelected", "selected", "sel",
    "cursor", "selection", "pos", "index", "choice"
};
static const char* const kListTextVars[] = {
    "menuText", "options", "items", "choices", "spells", "beastiary_list", "menu", "owned",
    "languages", "list", "names", "perks", "traits"
};
static const char* const kListDescVars[] = {
    "selstr", "rstr", "matname", "desc", "description", "info", "sortname", "txt", "title", "text"
};

// First selection var that exists on the instance (NULL if none).
static const char* ListSelVar(double instId) {
    for (const char* v : kListSelVars)
        if (InstanceVarExists(g_savedSelf, g_savedOther, instId, v)) return v;
    return nullptr;
}

// Resolve the text array + its base: base 1 if slot 0 is a count (slot 1 is the first string), base 0
// if slot 0 is already a string entry — the SAME runtime detection the legacy reader uses (this is
// what avoids the spec-chooser off-by-one: we measure the base, never assume it). NULL if none.
static const char* ListTextVar(double instId, int& base) {
    for (const char* v : kListTextVars) {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, v)) continue;
        RValue arr;
        if (!ReadInstanceArray(instId, v, arr) || arr.kind != KIND_ARRAY) continue;
        RValue elem;
        if (ReadArrayElement(arr, 1, elem) && elem.kind == KIND_STRING) { base = 1; return v; }
        if (ReadArrayElement(arr, 0, elem) && elem.kind == KIND_STRING) { base = 0; return v; }
    }
    return nullptr;
}

// The current selection's description, cleaned. If `overrideVar` is set, read ONLY that var;
// otherwise the first non-empty of kListDescVars. Empty if none.
static std::string ListDesc(double instId, const char* overrideVar = nullptr) {
    if (overrideVar) {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, overrideVar)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, overrideVar);
        if (!s || !s[0]) return std::string();
        char cleaned[1024];
        CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    }
    for (const char* v : kListDescVars) {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, v)) continue;
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, v);
        if (s && s[0]) {
            char cleaned[1024];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            if (cleaned[0]) return std::string(cleaned);
        }
    }
    return std::string();
}

// Per-screen descriptor: presentation + which cached object index it wraps + its own kernel cursor.
struct ListScreenDesc {
    const char* screenName;   // spoken on focus ("" = none)
    int*        objIdx;       // &g_objIdx_xxx (cached in PROBE_EXPLORE)
    const char* idPrefix;     // structural node-id prefix (unique per screen)
    int         layer;
    bool        descMode;     // true = the screen has NO per-item label array; a live node reads the
                              // current selection's description var (perks = selstr, ...). false = a
                              // proper string list (gemcraft menuText, ...).
    const char* descVar;      // descMode: read ONLY this desc var (NULL = the kListDescVars fallback).
                              // Lets a screen whose text lives in a normally-noisy field opt in
                              // (spellbook = "str", which elsewhere holds raw stat numbers).
    const char* countVar;     // descMode: a REAL var holding the item count (perks = "itemsonpage",
                              // spellbook = "spellsonpage"). When set (>1), the screen builds indexed
                              // nodes (1..N) each reading the desc live — so navigating re-announces
                              // each item with "N of M". NULL = a single fixed node (read-once + watch).
    std::string (*descFn)(double instId);  // descMode: a CUSTOM readout builder (bestiary: name + class
                              // + labeled stats + source). Overrides descVar when set. NULL = read descVar.
    std::string (*headerFn)(double instId); // optional dynamic context heading (e.g. cost + owned resource)
    nav::Screen screen;
    int         syncedSel;
    int         rawSel;
    int         settle;
    std::string lastDesc;
    // descMode + countVar: per-row readout builder (row idx 1..count). For screens whose game object
    // has NO up/down selection (obj_blessings only pages with A/D, itemSelected stays 1), so reading
    // "the current selection" would repeat item 1 on every row. Overrides descFn for indexed nodes.
    std::string (*itemFn)(double instId, int idx) = nullptr;
};

// True when descriptor d can actually take over its object right now (object alive + readable). In
// list mode that means a string text array resolves (and if descVar is set, that desc has settled);
// in desc mode that means a non-empty description var exists. Used by BOTH IsActive and the B-scan
// skip so the two never disagree; if it can't read, IsActive stays false and legacy keeps handling it.
static bool ListClaims(ListScreenDesc* d) {
    if (!g_navEnabled || !d || *d->objIdx < 0) return false;
    double id = GetInstanceId(g_savedSelf, g_savedOther, *d->objIdx);
    if (id <= 0) return false;
    // Persistent screens like obj_library_beastiary stay alive with showme=false after closing —
    // never keep them active on the kernel stack once hidden, or they silence NPC/legacy menus.
    if (InstanceVarExists(g_savedSelf, g_savedOther, id, "showme") &&
        ReadInstanceReal(g_savedSelf, g_savedOther, id, "showme", 1) <= 0)
        return false;
    if (d->descMode && d->countVar) {
        // The item count (itemsonpage/onpage/...) is computed by the object's Draw_64, so on the
        // very first frame(s) it is still the Create value (0). Claiming then built ONE fixed node,
        // read it without a position, and a frame later re-read it as "…, 1 of N" (double read).
        // Give a freshly opened instance up to 3 frames to report a real count.
        static std::map<const ListScreenDesc*, std::pair<double, int>> s_open;
        auto& o = s_open[d];
        if (o.first != id) { o.first = id; o.second = g_frameCount; }
        if (g_frameCount - o.second < 3 &&
            (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, d->countVar, 0) < 1)
            return false;
    }
    if (d->descMode) {
        // Wait 2 frames on initial open for obj_artifactbox and obj_itemmenu so Draw_64 populates
        // itemsonpage, .title, and .str before claiming (kills frame-0 double-reads on chest/inventory open).
        if (strcmp(d->idPrefix, "abox") == 0) {
            static double s_aboxOpenInst = -1;
            static int    s_aboxOpenFrame = 0;
            if (id != s_aboxOpenInst) { s_aboxOpenInst = id; s_aboxOpenFrame = g_frameCount; }
            if (g_frameCount - s_aboxOpenFrame < 2) return false;
            if (d->countVar && (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, d->countVar, 0) < 1)
                return false;
        } else if (strcmp(d->idPrefix, "imenu") == 0) {
            static double s_imenuOpenInst = -1;
            static int    s_imenuOpenFrame = 0;
            if (id != s_imenuOpenInst) { s_imenuOpenInst = id; s_imenuOpenFrame = g_frameCount; }
            if (g_frameCount - s_imenuOpenFrame < 2) return false;
        }
        return !(d->descFn ? d->descFn(id) : ListDesc(id, d->descVar)).empty();
    }
    int base;
    if (ListTextVar(id, base) == nullptr) return false;
    if (d->descVar && ListDesc(id, d->descVar).empty()) return false;
    return true;
}

// descMode item count: from countVar (a real) if set, else 1 (single fixed node). Clamped >= 1.
static int ListDescCount(ListScreenDesc* d, double instId) {
    if (!d->countVar) return 1;
    int n = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, d->countVar, 1);
    return n > 0 ? n : 1;
}

// Immediate-mode Build: one node per list item, labelled from the live text array (icon tags
// stripped). Each node also carries a LIVE description part that reads the CURRENT selection's desc
// field — since only the focused node is spoken, that reflects the focused item, and Live=true lets
// the differ re-speak just the description if it settles/changes a frame later (self-correcting, so
// no settle debounce is needed).
static void ListBuild(ListScreenDesc* d, graph::GraphBuilder& b) {
    double instId = GetInstanceId(g_savedSelf, g_savedOther, *d->objIdx);
    if (instId <= 0) return;
    std::string prefix = d->idPrefix;
    int* objIdx = d->objIdx;

    std::string hdr = d->headerFn ? d->headerFn(instId) : std::string();
    if (!hdr.empty()) b.PushContext(hdr);

    if (d->descMode) {
        // Description screen (perks, spellbook, codex, bestiary, ...): no per-item string label array —
        // the readout is the CURRENT selection's description, built by descFn if set (bestiary custom
        // formatter) else read from descVar.
        const char* dvar = d->descVar;
        auto descFn = d->descFn;
        auto readout = [objIdx, dvar, descFn]() -> std::string {
            double id = GetInstanceId(g_savedSelf, g_savedOther, *objIdx);
            if (id <= 0) return std::string();
            return descFn ? descFn(id) : ListDesc(id, dvar);
        };
        int count = ListDescCount(d, instId);
        if (count <= 1) {
            // Single fixed node: read-once, then LiveWatch re-speaks when the description changes
            // (also kills the legacy "re-read the same item every second" spam).
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(readout, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural(prefix + ":cur"), vt);
        } else {
            // Indexed: one node per item (1..count). Only the focused node speaks, so each reads the
            // current selection's desc — navigating to a new index re-announces it, and "N of M" comes
            // free from the graph. Fixes screens that read once then went silent on navigation.
            auto itemFn = d->itemFn;
            for (int i = 1; i <= count; i++) {
                graph::NodeVtable vt;
                if (itemFn) {
                    auto rowReadout = [objIdx, itemFn, i]() -> std::string {
                        double id = GetInstanceId(g_savedSelf, g_savedOther, *objIdx);
                        return (id > 0) ? itemFn(id, i) : std::string();
                    };
                    vt.Announcements.push_back(graph::NodeAnnouncement(rowReadout, graph::kind::Label, /*live=*/true));
                } else
                vt.Announcements.push_back(graph::NodeAnnouncement(readout, graph::kind::Label, /*live=*/true));
                b.Add(graph::ControlId::Structural(prefix + ":" + std::to_string(i)), vt);
            }
        }
        if (!hdr.empty()) b.PopContext();
        return;
    }

    int base = 1;
    const char* tv = ListTextVar(instId, base);
    if (!tv) { if (!hdr.empty()) b.PopContext(); return; }
    RValue arr;
    if (!ReadInstanceArray(instId, tv, arr)) { if (!hdr.empty()) b.PopContext(); return; }
    int len = GetArrayLength(arr, 400);
    for (int i = base; i < len; i++) {
        RValue elem;
        if (!ReadArrayElement(arr, i, elem)) break;
        const char* s = RValueToString(elem);
        if (!s || !s[0]) break;   // trailing padding -> end of the real list
        char label[512];
        CleanTextForSpeech(s, label, sizeof(label));
        std::string lbl = label;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [lbl]() { return lbl; }, graph::kind::Label));
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [d, lbl]() -> std::string {
                // Hold the last settled description while waiting for .rstr to update on a move.
                if (d->rawSel != d->syncedSel) return d->lastDesc;
                double id = GetInstanceId(g_savedSelf, g_savedOther, *d->objIdx);
                std::string now = (id > 0) ? ListDesc(id, d->descVar) : std::string();
                // Avoid "Insight, Insight, Charges..." when .rstr begins with "<lbl>," or "<lbl>:".
                // Do NOT strip when followed by a plain space (e.g. "Boots increase a creature's Speed.").
                if (!lbl.empty() && now.size() > lbl.size() && now.rfind(lbl, 0) == 0 &&
                    (now[lbl.size()] == ',' || now[lbl.size()] == ':')) {
                    size_t pos = lbl.size();
                    while (pos < now.size() && (now[pos] == ',' || now[pos] == ':' || now[pos] == ' ')) pos++;
                    now.erase(0, pos);
                }
                d->lastDesc = now;
                return now;
            }, graph::kind::Value, /*live=*/true));
        b.Add(graph::ControlId::Structural(prefix + ":" + std::to_string(i)), vt);
    }
    if (!hdr.empty()) b.PopContext();
}

// Mirror the game's current selection (it owns the arrows) into the kernel cursor; the announce-once
// differ speaks the delta. The selection var indexes the array in the same base the nodes use, so
// the node id is simply "<prefix>:<sel>".
static void ListSync(ListScreenDesc* d, bool immediate) {
    if (!g_navigator) return;
    double instId = GetInstanceId(g_savedSelf, g_savedOther, *d->objIdx);
    if (instId <= 0) return;
    if (d->descMode) {
        int count = ListDescCount(d, instId);
        if (count <= 1) {
            // Single fixed node — seat focus once; LiveWatch handles selection-change readouts.
            if (immediate)
                g_navigator->SyncToStructural(graph::ControlId::Structural(std::string(d->idPrefix) + ":cur"));
            return;
        }
        // Indexed: mirror the game's selection (menuSelected, 1-based) onto node prefix:sel.
        const char* sv = ListSelVar(instId);
        if (!sv) return;
        int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, sv, -1);
        if (sel < 1) return;
        if (sel > count) sel = count;
        if (!immediate) {
            if (sel != d->rawSel) { d->rawSel = sel; d->settle = 0; }
            if (sel == d->syncedSel) return;
            if (++d->settle < 2) return;   // wait 2 frames (~33ms) for .creature/.str/.selstr to update
        }
        d->rawSel = sel;
        d->syncedSel = sel;
        g_navigator->SyncToStructural(
            graph::ControlId::Structural(std::string(d->idPrefix) + ":" + std::to_string(sel)));
        return;
    }
    const char* sv = ListSelVar(instId);
    if (!sv) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, sv, -1);
    if (sel < 0) return;
    if (!immediate) {
        if (sel != d->rawSel) { d->rawSel = sel; d->settle = 0; }
        if (sel == d->syncedSel) return;
        if (++d->settle < 2) return;       // wait 2 frames (~33ms) for .rstr to catch up to menuSelected
    }
    d->rawSel = sel;
    d->syncedSel = sel;
    g_navigator->SyncToStructural(
        graph::ControlId::Structural(std::string(d->idPrefix) + ":" + std::to_string(sel)));
}

static void RegisterListScreen(nav::ScreenManager& mgr, ListScreenDesc* d) {
    d->syncedSel = -999;
    d->rawSel = -999;
    d->settle = 0;
    d->lastDesc.clear();
    d->screen.ScreenName = d->screenName ? d->screenName : "";
    d->screen.Layer      = d->layer;
    d->screen.LiveWatch  = true;
    d->screen.IsActive   = [d]() -> bool { return ListClaims(d); };
    d->screen.Build      = [d](graph::GraphBuilder& b) { ListBuild(d, b); };
    d->screen.OnPush     = [d]() { d->syncedSel = -999; d->rawSel = -999; d->settle = 0; d->lastDesc.clear(); };
    d->screen.OnFocus    = [d]() { ListSync(d, true); };
    d->screen.OnUpdate   = [d]() { ListSync(d, false); };
    mgr.Register(&d->screen);
}

// Extract the uppercase rank letter from a Bestiary rankword tag like "[knowledge_f]" -> "F".
static std::string FormatKnowledgeRank(const char* rankword) {
    if (!rankword || !rankword[0]) return std::string();
    const char* p = strstr(rankword, "knowledge_");
    if (!p) return std::string();
    char c = p[10];
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') return std::string(1, c);
    return std::string();
}

// Humanize Bestiary Knowledge text (e.g. "[knowledge_f] View creature's lore." -> "Rank F: View creature's lore.")
// and strip redundant blank "Knowledge Progress:" header before CleanTextForSpeech runs.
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
    // Drop leading "Knowledge Progress:," when we already announce "Knowledge Rank X, N%."
    const char* kp = "Knowledge Progress:, ";
    if (out.rfind(kp, 0) == 0) out.erase(0, strlen(kp));
    const char* kp2 = "Knowledge Progress:";
    if (out.rfind(kp2, 0) == 0) {
        out.erase(0, strlen(kp2));
        while (!out.empty() && (out[0] == ' ' || out[0] == ',')) out.erase(0, 1);
    }
    return out;
}

// Look up a trait (passive) name and description by passiveId from global.passive[pid][0..1].
static bool ReadPassiveById(int pid, std::string& outName, std::string& outDesc) {
    outName.clear(); outDesc.clear();
    if (pid <= 0 || !g_fn_variable_global_get || !GlobalExists("passive")) return false;
    RefString pRef; RValue pArg; MakeStringRValue(&pArg, &pRef, "passive");
    RValue pArr; memset(&pArr, 0, sizeof(pArr));
    g_fn_variable_global_get(pArr, g_savedSelf, g_savedOther, 1, &pArg);
    if (pArr.kind != KIND_ARRAY) return false;
    RValue pRow;
    if (!ReadArrayElement(pArr, pid, pRow) || pRow.kind != KIND_ARRAY) return false;
    RValue nElem, dElem;
    if (ReadArrayElement(pRow, 0, nElem) && nElem.kind == KIND_STRING) {
        const char* s = RValueToString(nElem);
        if (s && s[0]) outName = s;
    }
    if (ReadArrayElement(pRow, 1, dElem) && dElem.kind == KIND_STRING) {
        const char* s = RValueToString(dElem);
        if (s && s[0]) {
            char cleaned[1024];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            outDesc = cleaned;
        }
    }
    return !outName.empty() || !outDesc.empty();
}

// Look up a creature's innate trait (passive) name and description directly from the game's
// own database globals (verified from obj_library_beastiary_Draw_64):
//   pid  = global.creature[cid][10]
//   name = global.passive[pid][0]
//   desc = global.passive[pid][1]
static bool ReadCreatureTrait(int cid, std::string& outName, std::string& outDesc) {
    outName.clear(); outDesc.clear();
    if (cid < 0 || !g_fn_variable_global_get) return false;
    if (!GlobalExists("creature") || !GlobalExists("passive")) return false;

    RefString crRef; RValue crArg; MakeStringRValue(&crArg, &crRef, "creature");
    RValue crArr; memset(&crArr, 0, sizeof(crArr));
    g_fn_variable_global_get(crArr, g_savedSelf, g_savedOther, 1, &crArg);
    if (crArr.kind != KIND_ARRAY) return false;

    RValue critRow;
    if (!ReadArrayElement(crArr, cid, critRow) || critRow.kind != KIND_ARRAY) return false;
    RValue pidElem;
    if (!ReadArrayElement(critRow, 10, pidElem)) return false;
    int pid = (int)RValueToDouble(pidElem);
    return ReadPassiveById(pid, outName, outDesc);
}

// Look up a creature's true class directly from global.creature[cid][2] (verified from
// obj_library_beastiary_Draw_64 — obj_library_beastiary.class is overwritten on every row of
// Draw_64's loop and therefore always holds the LAST creature on the page!).
static std::string ReadCreatureClass(int cid) {
    if (cid < 0 || !g_fn_variable_global_get || !GlobalExists("creature")) return std::string();
    RefString crRef; RValue crArg; MakeStringRValue(&crArg, &crRef, "creature");
    RValue crArr; memset(&crArr, 0, sizeof(crArr));
    g_fn_variable_global_get(crArr, g_savedSelf, g_savedOther, 1, &crArg);
    if (crArr.kind != KIND_ARRAY) return std::string();
    RValue critRow;
    if (!ReadArrayElement(crArr, cid, critRow) || critRow.kind != KIND_ARRAY) return std::string();
    RValue clsElem;
    if (!ReadArrayElement(critRow, 2, clsElem) || clsElem.kind != KIND_STRING) return std::string();
    const char* s = RValueToString(clsElem);
    if (!s || !s[0]) return std::string();
    int clsIdx = ClassIndexFromName(s);
    if (clsIdx >= 0) {
        const char* loc = GetLocalizedClassName(clsIdx);
        if (loc && loc[0]) return std::string(loc);
    }
    char cleaned[64]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

// Forward check for Bestiary move settle (defined after g_bestiaryScreen below)
static bool BestiaryIsSettling(int liveSel);

// Custom readout for obj_library_beastiary — used by BOTH the Bestiary screen and the Summoning
// Brazier (same object, `.summon` distinguishes). Supports all three E-key views:
//   subpage 0 = Stats (name, true class from global.creature[cid][2], trait, 5 labeled stats, source)
//   subpage 1 = Lore (creature lore text from .lore)
//   subpage 2 = Knowledge (rank from .rankword, progress %, bonuses from .str)
// ---- Knowledge / Mana per creature (verified from obj_library_beastiary_Draw_64,
// scr_KnowledgeGetRank2, scr_CreatureManaAdd and scr_SummonRequired) ----
//   global.know[cid]       = knowledge rank 0..6 (0 = F ... 5 = A, 6 = S)
//   global.knowledge[i]    = [cid, points, ...] rows (searched by cid)
//   global.summon[cid]     = Mana percent (scr_SummonRequired always returns 100; 100 = ready)
static bool GlobalArrayRv(const char* name, RValue& out) {
    memset(&out, 0, sizeof(out));
    if (!g_fn_variable_global_get || !GlobalExists(name)) return false;
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, name);
    g_fn_variable_global_get(out, g_savedSelf, g_savedOther, 1, &arg);
    return out.kind == KIND_ARRAY;
}

static double RvNumber(const RValue& v, double def) {
    int k = v.kind & 0x1F;
    if (k == KIND_STRING) { const char* s = RValueToString(v); return (s && s[0]) ? atof(s) : def; }
    if (k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64 || k == KIND_BOOL) return RValueToDouble(v);
    return def;
}

static int KnowledgeRankOf(int cid) {
    RValue arr, el;
    if (cid < 0 || !GlobalArrayRv("know", arr) || !ReadArrayElement(arr, cid, el)) return -1;
    int r = (int)RvNumber(el, -1.0);
    return (r >= 0 && r <= 6) ? r : -1;
}

static double KnowledgePointsOf(int cid) {
    RValue arr;
    if (cid < 0 || !GlobalArrayRv("knowledge", arr)) return -1.0;
    int len = GetArrayLength(arr, 4000);
    for (int i = 0; i < len; i++) {
        RValue row, c0, c1;
        if (!ReadArrayElement(arr, i, row) || row.kind != KIND_ARRAY) continue;
        if (!ReadArrayElement(row, 0, c0) || (int)RvNumber(c0, -1.0) != cid) continue;
        if (!ReadArrayElement(row, 1, c1)) return 0.0;
        return RvNumber(c1, 0.0);
    }
    return 0.0;   // never met: no row yet
}

static double CreatureManaOf(int cid) {
    RValue arr, el;
    if (cid < 0 || !GlobalArrayRv("summon", arr) || !ReadArrayElement(arr, cid, el)) return -1.0;
    return RvNumber(el, -1.0);
}

// Points needed for the next rank (Draw_64 switch on global.know); -1 when already rank S.
static int KnowledgeNextRankPoints(int rank) {
    static const int kNext[6] = { 100, 500, 1000, 2500, 5000, 10000 };
    return (rank >= 0 && rank < 6) ? kNext[rank] : -1;
}

// "Knowledge Rank E, 120 of 500 points" / "Knowledge Rank S, 10500 points, maximum rank".
static std::string FormatKnowledgeProgress(int cid) {
    int rank = KnowledgeRankOf(cid);
    if (rank < 0) return std::string();
    long long pts = (long long)KnowledgePointsOf(cid);
    if (pts < 0) pts = 0;
    std::string out = TrFmt(MSTR_KNOWLEDGE_RANK, KnowledgeRankLetter(rank));
    int next = KnowledgeNextRankPoints(rank);
    if (next > 0) out += ", " + TrPosOf((int)pts, next) + " " + std::string(Tr(MSTR_POINT_MANY));
    else          out += ", " + TrFmt(MSTR_POINTS_MAX_RANK, std::to_string(pts));
    return out;
}

// "Mana 45 percent" / "Mana 100 percent, ready to summon".
static std::string FormatManaProgress(int cid) {
    double m = CreatureManaOf(cid);
    if (m < 0) return std::string();
    int p = (int)floor(m);
    if (p > 100) p = 100;
    std::string out = std::string(Tr(MSTR_MANA_WORD)) + " " + std::to_string(p) + " " + std::string(Tr(MSTR_PERCENT_WORD));
    if (p >= 100) out += Tr(MSTR_READY_TO_SUMMON);
    return out;
}

// ---- Per-battle Knowledge / Mana gains (scr_CreatureManaAdd adds both during battle). ----
// Snapshot both tables when a battle starts; the victory screen reports the differences.
static std::vector<double>   g_snapMana;        // global.summon[cid] at battle start
static std::map<int, double> g_snapKnow;        // cid -> knowledge points at battle start
static bool                  g_snapValid = false;

static void SnapshotKnowledgeMana() {
    g_snapMana.clear();
    g_snapKnow.clear();
    g_snapValid = false;
    RValue arr;
    if (GlobalArrayRv("summon", arr)) {
        int len = GetArrayLength(arr, 5000);
        g_snapMana.resize(len, 0.0);
        for (int i = 0; i < len; i++) {
            RValue el;
            if (ReadArrayElement(arr, i, el)) g_snapMana[i] = RvNumber(el, 0.0);
        }
    }
    if (GlobalArrayRv("knowledge", arr)) {
        int len = GetArrayLength(arr, 5000);
        for (int i = 0; i < len; i++) {
            RValue row, c0, c1;
            if (!ReadArrayElement(arr, i, row) || row.kind != KIND_ARRAY) continue;
            if (!ReadArrayElement(row, 0, c0)) continue;
            int cid = (int)RvNumber(c0, -1.0);
            if (cid < 0) continue;
            g_snapKnow[cid] = ReadArrayElement(row, 1, c1) ? RvNumber(c1, 0.0) : 0.0;
        }
    }
    g_snapValid = true;
    DebugLog("[KM] battle snapshot: %d mana slots, %d knowledge rows", (int)g_snapMana.size(), (int)g_snapKnow.size());
}

static std::string KmCreatureName(int cid) {
    const char* n = GetCreatureName(cid);
    return (n && n[0]) ? std::string(n) : TrFmt(MSTR_CREATURE_NUM, std::to_string(cid));
}

// "Knowledge gained: Bard Balladeer +10 points, Rank F, 40 of 100 points. Mana gained: Bard
// Balladeer +12 percent, now 36 percent." Empty when nothing changed (or no snapshot).
static std::string FormatBattleKnowledgeManaGains() {
    if (!g_snapValid) return std::string();
    std::string know, mana;
    RValue arr;
    if (GlobalArrayRv("knowledge", arr)) {
        int len = GetArrayLength(arr, 5000);
        for (int i = 0; i < len; i++) {
            RValue row, c0, c1;
            if (!ReadArrayElement(arr, i, row) || row.kind != KIND_ARRAY) continue;
            if (!ReadArrayElement(row, 0, c0)) continue;
            int cid = (int)RvNumber(c0, -1.0);
            if (cid < 0) continue;
            double now = ReadArrayElement(row, 1, c1) ? RvNumber(c1, 0.0) : 0.0;
            auto it = g_snapKnow.find(cid);
            double before = (it != g_snapKnow.end()) ? it->second : 0.0;
            long long d = (long long)(now - before + 0.5);
            if (d <= 0) continue;
            if (!know.empty()) know += "; ";
            know += KmCreatureName(cid) + " +" + std::to_string(d) + " " + TrPlural(d, MSTR_POINT_ONE, MSTR_POINT_MANY);
            std::string prog = FormatKnowledgeProgress(cid);
            if (!prog.empty()) know += ", " + prog;
        }
    }
    if (GlobalArrayRv("summon", arr)) {
        int len = GetArrayLength(arr, 5000);
        for (int cid = 0; cid < len; cid++) {
            RValue el;
            if (!ReadArrayElement(arr, cid, el)) continue;
            double now = RvNumber(el, 0.0);
            double before = (cid < (int)g_snapMana.size()) ? g_snapMana[cid] : 0.0;
            int d = (int)floor(now) - (int)floor(before);
            if (d <= 0) continue;
            int p = (int)floor(now); if (p > 100) p = 100;
            if (!mana.empty()) mana += "; ";
            mana += KmCreatureName(cid) + " +" + TrFmt(MSTR_PERCENT_NOW, std::to_string(d), std::to_string(p) + " " + std::string(Tr(MSTR_PERCENT_WORD)));
            if (p >= 100) mana += Tr(MSTR_READY_TO_SUMMON);
        }
    }
    std::string out;
    if (!know.empty()) out += TrFmt(MSTR_KNOWLEDGE_GAINED, know) + ".";
    if (!mana.empty()) { if (!out.empty()) out += " "; out += TrFmt(MSTR_MANA_GAINED, mana) + "."; }
    return out;
}

// Summoning Brazier heading (obj_library_beastiary with summon=1): the game's own
// L_BESTIARY_INSTRUCTIONS ("Select a creature to summon. Cost: [resource_essence] 1000") + owned Essence.
static std::string BestiaryHeader(double instId) {
    if (instId <= 0 || ReadInstanceReal(g_savedSelf, g_savedOther, instId, "summon", 0) <= 0)
        return std::string();
    std::string raw = CallLczRaw("L_BESTIARY_INSTRUCTIONS");
    if (raw.empty()) raw = "Select a creature to summon. Cost: [resource_essence] 1000";
    // Put the localized resource name after the amount: "Cost: 1000 Essence".
    size_t tag = raw.find("[resource_essence]");
    if (tag != std::string::npos) {
        raw.erase(tag, strlen("[resource_essence]"));
        while (tag < raw.size() && raw[tag] == ' ') raw.erase(tag, 1);
        size_t numEnd = tag;
        while (numEnd < raw.size() && (isdigit((unsigned char)raw[numEnd]) || raw[numEnd] == ',')) numEnd++;
        raw.insert(numEnd, std::string(" ") + Tr(MSTR_RES_ESSENCE));
    }
    char cleaned[512];
    CleanTextForSpeech(raw.c_str(), cleaned, sizeof(cleaned));
    std::string out(cleaned);
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    out += ".";
    std::string ess = ReadGlobalNumericText("essence");
    if (!ess.empty()) out += " " + TrFmt(MSTR_YOU_HAVE_CORES, ess + " " + std::string(Tr(MSTR_RES_ESSENCE)));
    return out;
}

static std::string BestiaryReadout(double instId) {
    static double      s_lastInstId  = -1;
    static int         s_lastSubpage = -999;
    static int         s_subSettle   = 0;
    static std::string s_lastReadout;

    if (instId != s_lastInstId) {
        s_lastInstId  = instId;
        s_lastSubpage = -999;
        s_subSettle   = 0;
        s_lastReadout.clear();
    }

    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemselected", 1);
    if (BestiaryIsSettling(sel) && !s_lastReadout.empty())
        return s_lastReadout;

    int cid = -1;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "creature"))
        cid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "creature", -1);
    if (cid < 0) return std::string();   // wait for obj_library_beastiary to finish init frame

    // Only apply an extra 2-frame settle on E-key subpage toggles (ListSync already settled arrow moves).
    int subpage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "subpage", 0);
    if (s_lastSubpage != -999 && subpage != s_lastSubpage) {
        s_lastSubpage = subpage;
        s_subSettle   = 0;
        if (!s_lastReadout.empty()) return s_lastReadout;
    } else if (s_lastSubpage == -999) {
        s_lastSubpage = subpage;
        s_subSettle   = 2;
    } else if (!s_lastReadout.empty() && s_subSettle < 2) {
        s_subSettle++;
        if (s_subSettle < 2) return s_lastReadout;
    }

    const char* nm = GetCreatureName(cid);
    std::string name = (nm && nm[0]) ? std::string(nm) : std::string();

    // ReadInstanceString shares one static buffer — copy each string before reading the next.
    auto sget = [&](const char* k) -> std::string {
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, k);
        return (s && s[0]) ? std::string(s) : std::string();
    };

    std::string out;
    if (subpage == 1) {
        // Lore view
        std::string lore = sget("lore");
        if (!name.empty()) out = name + ", " + std::string(Tr(MSTR_LORE_WORD)) + ". ";
        else out = std::string(Tr(MSTR_LORE_WORD)) + ". ";
        if (!lore.empty()) {
            char cleaned[2048];
            CleanTextForSpeech(lore.c_str(), cleaned, sizeof(cleaned));
            out += cleaned;
        } else {
            out += Tr(MSTR_NOT_UNLOCKED);
        }
    } else if (subpage == 2) {
        // Knowledge view
        // .rankword / .perc are Draw_64 list-loop scratch vars (they hold the LAST row drawn, which is
        // why every creature used to read "Rank F, 0 percent"), so read the game's globals instead.
        std::string kstr = sget("str");
        out = name;
        if (!out.empty()) out += ", ";
        std::string prog = FormatKnowledgeProgress(cid);
        out += prog.empty() ? std::string(Tr(MSTR_KNOWLEDGE_WORD)) : prog;
        std::string mana = FormatManaProgress(cid);
        if (!mana.empty()) out += ". " + mana;
        out += ".";
        // Only append kstr if it has switched away from the 5-line stat numbers
        if (!kstr.empty() && !(kstr[0] >= '0' && kstr[0] <= '9')) {
            std::string kt = FormatKnowledgeText(kstr.c_str());
            if (!kt.empty()) { out += " "; out += kt; }
        }
    } else {
        // Stats view (subpage == 0)
        out = name;
        std::string cls = ReadCreatureClass(cid);
        if (cls.empty()) cls = sget("class");
        if (!cls.empty()) { if (!out.empty()) out += ", "; out += cls; }
        // The list row shows the Mana bar in summon mode (Summoning Brazier) — say it first there,
        // since it decides whether the creature can be summoned. The rank letter is on every row.
        bool summonMode = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "summon", 0) > 0;
        std::string mana = FormatManaProgress(cid);
        if (summonMode && !mana.empty()) out += ". " + mana;
        int krank = KnowledgeRankOf(cid);
        if (krank >= 0) { out += ". "; out += TrFmt(MSTR_KNOWLEDGE_RANK, KnowledgeRankLetter(krank)); }
        if (!summonMode && !mana.empty() && CreatureManaOf(cid) > 0) out += ". " + mana;
        std::string traitName, traitDesc;
        if (ReadCreatureTrait(cid, traitName, traitDesc)) {
            out += ". " + std::string(Tr(MSTR_WORD_TRAIT)) + ": ";
            if (!traitName.empty()) out += traitName;
            if (!traitDesc.empty()) {
                if (!traitName.empty()) out += ": ";
                out += traitDesc;
            }
        }
        std::string st = sget("str");
        if (!st.empty() && ((st[0] >= '0' && st[0] <= '9') || st[0] == '-')) {
            static const ModStrId kStatIds[5] = {
                MSTR_STAT_HEALTH, MSTR_STAT_ATTACK, MSTR_STAT_INTELLIGENCE, MSTR_STAT_DEFENSE, MSTR_STAT_SPEED
            };
            std::string stats;
            const char* p = st.c_str();
            for (int idx = 0; idx < 5 && *p; ) {
                while (*p && !((*p >= '0' && *p <= '9') || *p == '-')) p++;
                if (!*p) break;
                const char* start = p;
                if (*p == '-') p++;
                while (*p >= '0' && *p <= '9') p++;
                if (p == start || (p == start + 1 && start[0] == '-')) continue;
                if (!stats.empty()) stats += ", ";
                stats += Tr(kStatIds[idx]);
                stats += " ";
                stats.append(start, p - start);
                idx++;
            }
            if (!stats.empty()) { out += ". "; out += stats; }
        }
        std::string src = sget("src");
        if (!src.empty()) { out += ". "; out += TrFmt(MSTR_SOURCE_LABEL, src); }
    }

    if (!out.empty()) s_lastReadout = out;
    return out;
}

// Read a cleaned string entry from a paged GM array (`arr[idx]`) where `idx` accounts for
// `(page - 1) * perPage + sel` and auto-detects 0-based vs 1-based storage (slot 0 non-string => 1-based).
// Supports both 1D string arrays and 2D arrays of strings (joins up to 4 non-empty string cells).
static std::string ReadPagedArrayEntry(double instId, const char* arrName, int page, int perPage, int sel) {
    if (instId <= 0 || !arrName || sel < 1) return std::string();
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, arrName)) return std::string();
    RValue arr;
    if (!ReadInstanceArray(instId, arrName, arr) || arr.kind != KIND_ARRAY) return std::string();
    RValue e0;
    // Empty string "" at slot 0 (e.g. obj_codex.chaps[0], obj_bsupgrade.slots[0]) is 1-based padding,
    // NOT a real 0-based entry — require a non-empty string at slot 0 to treat the array as 0-based.
    const char* s0 = (ReadArrayElement(arr, 0, e0) && e0.kind == KIND_STRING) ? RValueToString(e0) : nullptr;
    int base = (s0 && s0[0]) ? 0 : 1;
    int idx = (page - 1) * perPage + (sel - 1) + base;
    RValue elem;
    if (!ReadArrayElement(arr, idx, elem)) return std::string();
    if (elem.kind == KIND_STRING) {
        const char* s = RValueToString(elem);
        if (!s || !s[0]) return std::string();
        char cleaned[2048];
        CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    }
    if (elem.kind == KIND_ARRAY) {
        std::string joined;
        for (int j = 0; j < 4; j++) {
            RValue cell;
            if (!ReadArrayElement(elem, j, cell)) break;
            if (cell.kind != KIND_STRING) continue;
            const char* s = RValueToString(cell);
            if (!s || !s[0]) continue;
            char cleaned[1024];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            if (!cleaned[0]) continue;
            if (!joined.empty()) joined += ". ";
            joined += cleaned;
        }
        return joined;
    }
    return std::string();
}

// Custom readout for obj_codex (all 8 Reference Lists + Game Information).
// Verified from obj_codex_Draw_64: item titles live in .chaps[idx] and bodies in .chaptext[idx]
// (with .text array holding wrapped/split lines when needed), where idx = (page-1)*itemsperpage + itemselected.
// Never uses .str (which was only a scratch variable stuck on the first entry).
static bool CodexIsSettling(int liveSel);
static std::string CodexReadout(double instId) {
    static double      s_pgInst      = -1;
    static int         s_pgNum       = -1;
    static int         s_pgSel       = -1;
    static double      s_lastInst    = -1;
    static std::string s_lastReadout;

    if (instId != s_lastInst) {
        s_lastInst = instId;
        s_lastReadout.clear();
    }

    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemselected", -1);
    if (sel < 1) return std::string();
    if (CodexIsSettling(sel) && !s_lastReadout.empty())
        return s_lastReadout;
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 19);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 19;

    std::string title = ReadPagedArrayEntry(instId, "chaps", page, perPage, sel);
    std::string body  = ReadPagedArrayEntry(instId, "chaptext", page, perPage, sel);

    // Fallback: if chaptext was empty, join string entries from .text (multi-line body array).
    if (body.empty() && InstanceVarExists(g_savedSelf, g_savedOther, instId, "text")) {
        RValue tarr;
        if (ReadInstanceArray(instId, "text", tarr) && tarr.kind == KIND_ARRAY) {
            RValue t0;
            int tbase = (ReadArrayElement(tarr, 0, t0) && t0.kind == KIND_STRING) ? 0 : 1;
            int tlen = GetArrayLength(tarr, 30);
            for (int i = tbase; i < tlen; i++) {
                RValue te;
                if (!ReadArrayElement(tarr, i, te) || te.kind != KIND_STRING) continue;
                const char* s = RValueToString(te);
                if (!s || !s[0]) continue;
                char cleaned[1024];
                CleanTextForSpeech(s, cleaned, sizeof(cleaned));
                if (!cleaned[0]) continue;
                if (!body.empty()) body += " ";
                body += cleaned;
            }
        }
    }

    std::string out;
    if (!title.empty() && !body.empty()) {
        if (body.rfind(title, 0) == 0) out = body;
        else out = title + ". " + body;
    } else if (!body.empty()) {
        out = body;
    } else {
        out = title;
    }

    // Traits list (cid=18) also exposes live .crit ("Creature: ...") and .mat ("... Owned: 0").
    if (!out.empty()) {
        auto sgetClean = [&](const char* k) -> std::string {
            if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, k)) return std::string();
            const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, k);
            if (!s || !s[0]) return std::string();
            char cleaned[512];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            return std::string(cleaned);
        };
        std::string crit = sgetClean("crit");
        std::string mat  = sgetClean("mat");
        if (!crit.empty() && out.find(crit) == std::string::npos) { out += ". "; out += crit; }
        if (!mat.empty()  && out.find(mat)  == std::string::npos) { out += ". "; out += mat; }
    }

    if (out.empty()) return out;

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId;
            s_pgNum  = page;
            s_pgSel  = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = "Page " + std::to_string(page) + " of " + std::to_string(pages) + ". " + out;
    }
    s_lastReadout = out;
    return out;
}

// Custom readout for obj_blessinglist (Codex -> Blessings of the Gods).
// Verified from obj_blessinglist_Draw_64: items[0] = total count (30), items[1..30] = numeric God IDs
// (1..30) resolved via scr_LangGod / scr_GodName, paged by page/itemsperpage.
static std::string BlessingReadout(double instId) {
    static double s_pgInst = -1;
    static int    s_pgNum  = -1;
    static int    s_pgSel  = -1;

    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemselected", -1);
    if (sel < 1) return std::string();
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;

    std::string out = ReadPagedArrayEntry(instId, "items", page, perPage, sel);
    if (out.empty() && InstanceVarExists(g_savedSelf, g_savedOther, instId, "items")) {
        RValue arr;
        if (ReadInstanceArray(instId, "items", arr) && arr.kind == KIND_ARRAY) {
            int idx = (page - 1) * perPage + sel;   // items[0] = count (30), items[1..30] = God IDs
            RValue elem;
            if (ReadArrayElement(arr, idx, elem)) {
                int gid = (int)RValueToDouble(elem);
                const char* nm = GetGodName(gid);
                if (nm && nm[0]) out = nm;
            }
        }
    }
    if (out.empty()) return out;

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId;
            s_pgNum  = page;
            s_pgSel  = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = "Page " + std::to_string(page) + " of " + std::to_string(pages) + ". " + out;
    }
    return out;
}

static double CallYYCScriptReal1(YYGML_ScriptFn fn, const RValue& a0, double defVal);
// Per-row readout for obj_blessinglist: row idx on the CURRENT page reads its own god (so the label
// never runs ahead of the cursor), with the god's favor rank, and how to open its blessings.
static std::string BlessingItem(double instId, int idx) {
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;
    std::string out;
    int gid = -1;
    RValue arr;
    if (ReadInstanceArray(instId, "items", arr) && arr.kind == KIND_ARRAY) {
        RValue elem;
        if (ReadArrayElement(arr, (page - 1) * perPage + idx, elem)) {
            if (elem.kind == KIND_ARRAY) {
                RValue c0;
                if (ReadArrayElement(elem, 0, c0)) gid = (int)RValueToDouble(c0);
            } else if (elem.kind != KIND_STRING) {
                gid = (int)RValueToDouble(elem);
            }
        }
    }
    if (gid >= 0) {
        const char* nm = GetGodName(gid);
        if (nm && nm[0]) out = nm;
        if (g_fn_scr_GodLevel) {
            RValue gidRv; MakeRealRValue(&gidRv, (double)gid);
            int rank = (int)CallYYCScriptReal1(g_fn_scr_GodLevel, gidRv, -1.0);
            if (rank >= 0) out += ", " + TrFmt(MSTR_FAVOR_RANK, std::to_string(rank));
        }
    }
    if (out.empty()) out = ReadPagedArrayEntry(instId, "items", page, perPage, idx);
    if (!out.empty() && idx == 1 && pages > 1)
        out = TrPageOf(page, pages) + ". " + out;
    return out;
}

// Dynamic headers for Enchanter Craft Spell Gem (2000 Crystal) and Blacksmith Forge (1000 Brimstone).
static std::string GemCraftHeader(double) {
    std::string crys = ReadGlobalNumericText("crystal");
    std::string hdr = TrFmt(MSTR_CRAFT_GEM_HDR, Tr(MSTR_RES_CRYSTAL));
    if (!crys.empty()) hdr += TrFmt(MSTR_CONV_HAVE, crys);
    return hdr;
}

static std::string GemCraftReadout(double instId);

static std::string ForgeHeader(double) {
    std::string brim = ReadGlobalNumericText("brimstone");
    std::string hdr = TrFmt(MSTR_FORGE_HDR, Tr(MSTR_RES_BRIMSTONE));
    if (!brim.empty()) hdr += TrFmt(MSTR_CONV_HAVE, brim);
    return hdr;
}

// Dynamic header for Perks (obj_royaltysheet): announces unspent Perk Points.
// obj_royaltysheet_Draw_64 draws L_PERK_POINTS_UNSPENT from the INSTANCE variable `unspent`
// (self.unspent, not a global), so read it from the instance first; global as a fallback.
static std::string PerksHeader(double instId) {
    std::string pts;
    if (instId > 0 && InstanceVarExists(g_savedSelf, g_savedOther, instId, "unspent")) {
        double v = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "unspent", -1.0);
        if (v >= 0) pts = std::to_string((long long)v);
    }
    if (pts.empty()) pts = ReadGlobalNumericText("unspent");
    if (!pts.empty()) {
        return (pts == "1") ? std::string(Tr(MSTR_PERK_POINTS_1)) : TrFmt(MSTR_PERK_POINTS_N, pts);
    }
    return Tr(MSTR_PERKS_WORD);
}

//                                  name          objIdx                   prefix  layer descMode descVar      countVar       descFn           headerFn
static ListScreenDesc g_perksScreen     = { "",           &g_objIdx_royaltysheet,  "perk",  15, true,  "selstr", "itemsonpage", nullptr, PerksHeader };
static ListScreenDesc g_gemcraftScreen  = { "",           &g_objIdx_gemcraft,      "gem",   15, true,  nullptr,  "itemsonpage", GemCraftReadout, GemCraftHeader };

// Custom readout for Enchanter Craft Spell Gem (obj_gemcraft):
// Reads .rstr (which starts with scr_LangClass icon + spell name + charges + effect + owned count),
// holds settled text during the 2-frame move window, announces Page X of Y on multi-page lists,
// and announces sort mode changes when pressing F.
static std::string GemCraftReadout(double instId) {
    static double      s_lastInst = -1;
    static std::string s_lastReadout;
    static double      s_pgInst   = -1;
    static int         s_pgNum    = -1;
    static int         s_pgSel    = -1;
    static double      s_sortInst = -1;
    static std::string s_sortName;
    static int         s_sortPage = -1;
    static int         s_sortSel  = -1;

    if (instId != s_lastInst) {
        s_lastInst = instId;
        s_lastReadout.clear();
    }
    int sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int page  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);

    // Hold last settled readout while waiting for ListSync + Draw_64 to update .rstr after a move.
    // Check live `sel != syncedSel` because Build runs BEFORE OnUpdate (ListSync) in Navigator::Tick.
    if (g_gemcraftScreen.syncedSel > 0 && sel != g_gemcraftScreen.syncedSel && !s_lastReadout.empty())
        return s_lastReadout;

    std::string out = ListDesc(instId, "rstr");
    if (out.empty()) return out;

    // Announce sort mode change (F key toggles sorting) once when .sortname changes after open.
    std::string sortPrefix;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "sortname")) {
        const char* sn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "sortname");
        if (sn && sn[0]) {
            char cleaned[128]; CleanTextForSpeech(sn, cleaned, sizeof(cleaned));
            std::string curSort(cleaned);
            if (instId != s_sortInst) {
                s_sortInst = instId;
                s_sortName = curSort;
                s_sortPage = -1;
                s_sortSel  = -1;
            } else if (!curSort.empty() && curSort != s_sortName) {
                s_sortName = curSort;
                s_sortPage = page;
                s_sortSel  = sel;
            }
            if (instId == s_sortInst && page == s_sortPage && sel == s_sortSel && !s_sortName.empty())
                sortPrefix = TrFmt(MSTR_SORTING_BY, s_sortName) + " ";
        }
    }

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId;
            s_pgNum  = page;
            s_pgSel  = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = TrPageOf(page, pages) + ". " + out;
    }
    if (!sortPrefix.empty()) out = sortPrefix + out;
    s_lastReadout = out;
    return out;
}
// Bestiary + Summoning Brazier (obj_library_beastiary): custom creature readout, indexed by itemselected.
static ListScreenDesc g_bestiaryScreen  = { "",           &g_objIdx_beastiary,     "beast", 15, true,  nullptr,  "itemsonpage", BestiaryReadout, BestiaryHeader };
static bool BestiaryIsSettling(int liveSel) { return g_bestiaryScreen.syncedSel > 0 && liveSel != g_bestiaryScreen.syncedSel; }
// Codex (obj_codex): all 8 Reference Lists + Game Information via .chaps + .chaptext (+ .text/.crit/.mat).
static ListScreenDesc g_codexScreen     = { "",           &g_objIdx_codex,         "cdx",   15, true,  nullptr,  "itemsonpage", CodexReadout };
static bool CodexIsSettling(int liveSel) { return g_codexScreen.syncedSel > 0 && liveSel != g_codexScreen.syncedSel; }
// Blessings of the Gods (obj_blessinglist): paged .items array.
static ListScreenDesc g_blessingScreen  = { "",           &g_objIdx_blessinglist,  "bless", 15, true,  nullptr,  "itemsonpage", BlessingReadout };
// Look up a localized spell name from global.spell[spellid][3] (verified from inv_ItemGetName).
static std::string ReadSpellName(int spellid) {
    if (spellid < 0 || !g_fn_variable_global_get || !GlobalExists("spell")) return std::string();
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, "spell");
    RValue arr; memset(&arr, 0, sizeof(arr));
    g_fn_variable_global_get(arr, g_savedSelf, g_savedOther, 1, &arg);
    if (arr.kind != KIND_ARRAY) return std::string();
    RValue row;
    if (!ReadArrayElement(arr, spellid, row) || row.kind != KIND_ARRAY) return std::string();
    RValue elem;
    if (!ReadArrayElement(row, 3, elem) || elem.kind != KIND_STRING) return std::string();
    const char* s = RValueToString(elem);
    if (!s || !s[0]) return std::string();
    char cleaned[256]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

// Look up a spell's base class from global.spell[spellid][0] (verified from inv_SpellGemClass),
// returned localized via vocabulary.csv when recognized.
static std::string ReadSpellClass(int spellid) {
    if (spellid < 0 || !g_fn_variable_global_get || !GlobalExists("spell")) return std::string();
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, "spell");
    RValue arr; memset(&arr, 0, sizeof(arr));
    g_fn_variable_global_get(arr, g_savedSelf, g_savedOther, 1, &arg);
    if (arr.kind != KIND_ARRAY) return std::string();
    RValue row;
    if (!ReadArrayElement(arr, spellid, row) || row.kind != KIND_ARRAY) return std::string();
    RValue elem;
    if (!ReadArrayElement(row, 0, elem) || elem.kind != KIND_STRING) return std::string();
    const char* s = RValueToString(elem);
    if (!s || !s[0]) return std::string();
    int clsIdx = ClassIndexFromName(s);
    if (clsIdx >= 0) {
        const char* loc = GetLocalizedClassName(clsIdx);
        if (loc && loc[0]) return std::string(loc);
    }
    char cleaned[64]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

// Resolve a Spell Gem instance's effective class (mirrors gml_Script_inv_SpellGemClass):
// checks properties_type[1..10] for Class Swap overrides (10=Chaos, 11=Death, 12=Life, 13=Sorcery, 14=Nature),
// otherwise falls back to global.spell[spellid][0].
static std::string ResolveSpellGemClass(double gemInst) {
    if (gemInst <= 100000.0) return std::string();
    if (InstanceVarExists(g_savedSelf, g_savedOther, gemInst, "properties_type")) {
        RValue ptArr;
        if (ReadInstanceArray(gemInst, "properties_type", ptArr) && ptArr.kind == KIND_ARRAY) {
            for (int i = 1; i <= 10; i++) {
                RValue el;
                if (!ReadArrayElement(ptArr, i, el)) break;
                int prop = (int)RValueToDouble(el);
                int clsIdx = -1;
                if      (prop == 10) clsIdx = 0; // Chaos
                else if (prop == 11) clsIdx = 1; // Death
                else if (prop == 12) clsIdx = 2; // Life
                else if (prop == 14) clsIdx = 3; // Nature
                else if (prop == 13) clsIdx = 4; // Sorcery
                if (clsIdx >= 0) {
                    const char* loc = GetLocalizedClassName(clsIdx);
                    return (loc && loc[0]) ? std::string(loc) : std::string(kClassNamesEn[clsIdx]);
                }
            }
        }
    }
    if (InstanceVarExists(g_savedSelf, g_savedOther, gemInst, "spellid")) {
        int sid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "spellid", -1);
        return ReadSpellClass(sid);
    }
    return std::string();
}

// Look up a localized material name from global.mat[matid][0] (verified from inv_ItemGetName).
static std::string ReadMaterialName(int matid) {
    if (matid < 0 || !g_fn_variable_global_get || !GlobalExists("mat")) return std::string();
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, "mat");
    RValue arr; memset(&arr, 0, sizeof(arr));
    g_fn_variable_global_get(arr, g_savedSelf, g_savedOther, 1, &arg);
    if (arr.kind != KIND_ARRAY) return std::string();
    RValue row;
    if (!ReadArrayElement(arr, matid, row) || row.kind != KIND_ARRAY) return std::string();
    RValue elem;
    if (!ReadArrayElement(row, 0, elem) || elem.kind != KIND_STRING) return std::string();
    const char* s = RValueToString(elem);
    if (!s || !s[0]) return std::string();
    char cleaned[256]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

// Resolve a human-readable item name from an item instance ref (artifact, spell gem, or material).
static std::string ResolveItemInstanceName(double itemInst) {
    if (itemInst <= 100000.0) return std::string();
    auto sget = [&](const char* k) -> std::string {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, itemInst, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, itemInst, k);
        if (!s || !s[0]) return std::string();
        char cleaned[256]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };
    std::string nm = sget("nickname");
    if (!nm.empty()) return nm;
    nm = sget("name");
    if (!nm.empty()) return nm;
    if (InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "matid")) {
        int mid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "matid", -1);
        nm = ReadMaterialName(mid);
        if (!nm.empty()) return nm;
    }
    if (InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "spellid")) {
        int sid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "spellid", -1);
        nm = ReadSpellName(sid);
        if (!nm.empty()) return nm;
    }
    return std::string();
}

// Helper: read a party creature's instance ID from global.crits[slot] (1-based party slot 1..6).
static double PartyCreatureInst(int slot) {
    if (slot < 1 || slot > 6 || !g_fn_variable_global_get || !GlobalExists("crits")) return -1;
    RefString crRef; RValue crArg; MakeStringRValue(&crArg, &crRef, "crits");
    RValue crArr; memset(&crArr, 0, sizeof(crArr));
    g_fn_variable_global_get(crArr, g_savedSelf, g_savedOther, 1, &crArg);
    if (crArr.kind != KIND_ARRAY) return -1;
    RValue elem;
    if (!ReadArrayElement(crArr, slot, elem)) return -1;
    double cinst = RValueToDouble(elem);
    return (cinst > 100000.0) ? cinst : -1;
}

static int PartyCreatureCount() {
    if (!g_fn_variable_global_get || !GlobalExists("crits")) return 0;
    RefString crRef; RValue crArg; MakeStringRValue(&crArg, &crRef, "crits");
    RValue crArr; memset(&crArr, 0, sizeof(crArr));
    g_fn_variable_global_get(crArr, g_savedSelf, g_savedOther, 1, &crArg);
    if (crArr.kind != KIND_ARRAY) return 0;
    int n = 0;
    for (int s = 1; s <= 6; s++) {
        RValue elem;
        if (ReadArrayElement(crArr, s, elem) && RValueToDouble(elem) > 100000.0) n++;
    }
    return n;
}

// Helper: read a party creature's display name from global.crits[slot] (1-based party slot).
static std::string PartyCreatureName(int slot) {
    double cinst = PartyCreatureInst(slot);
    if (cinst <= 0) return std::string();
    const char* nm = ReadInstanceString(g_savedSelf, g_savedOther, cinst, "nickname");
    if (!nm || !nm[0]) nm = ReadInstanceString(g_savedSelf, g_savedOther, cinst, "name");
    if (!nm || !nm[0]) return std::string();
    char cleaned[256]; CleanTextForSpeech(nm, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

static std::string ReadCreaturePersonalityText(double critInst);

// Forward declaration for live artifact stat readout used in Creature View, Item Menu, and Blacksmith.
static std::string ReadArtifactStatsText(double artInst);

// Live right-hand panel readout for obj_menu's Creatures submenu (slots 1..8).
// In Siralim Ultimate, Creature Sheet, Traits, Artifact, Relic, Spell Gems, and Macro are drawn
// directly in obj_menu_Draw_64 for global.crits[global.critselected].
static std::string MenuCreaturePanelText(double instId, int slotIndex, const std::string& label) {
    int csel = (int)ReadGlobalReal("critselected", 1.0);
    if (csel < 1) csel = 1;
    double critInst = PartyCreatureInst(csel);
    if (critInst <= 0) return label;

    auto sget = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[512]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    if (g_debugMode && slotIndex == 1) {
        static double s_lastDbgCrit = -1;
        if (critInst != s_lastDbgCrit) {
            s_lastDbgCrit = critInst;
            DebugLog("[CRITMENU] csel=%d need=%d inst=%.0f name=\"%s\" cls=\"%s\" hp=%.0f atk=%.0f int=%.0f def=%.0f spd=%.0f xp=%.0f pas=%.0f",
                csel, (int)ReadGlobalReal("needcritselect", 0), critInst,
                sget(critInst, "name").c_str(), sget(critInst, "class").c_str(),
                ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hpmax", -1),
                ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "attack", -1),
                ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "intelligence", -1),
                ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "defense", -1),
                ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "realspeed", -1),
                ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "xp", -1),
                ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive", -1));
        }
    }

    // Slot 1: Creature Sheet (Name, Level, Class, Race, 5 Stats)
    if (slotIndex == 1) {
        std::string name = sget(critInst, "nickname");
        std::string base = sget(critInst, "name");
        if (name.empty()) name = base;
        else if (!base.empty() && name != base) name += " (" + base + ")";

        int lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "level", -1);
        if (lvl < 1) lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "lvl", -1);
        if (lvl < 1 && InstanceVarExists(g_savedSelf, g_savedOther, critInst, "xp")) {
            double xp = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "xp", -1);
            if (xp >= 0) lvl = std::max(1, (int)floor(sqrt(xp / 20.0)));
        }

        std::string cls  = sget(critInst, "class");
        std::string race = sget(critInst, "race");

        int hp    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hpmax", -1);
        int atk   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "attack", -1);
        int intel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "intelligence", -1);
        int def   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "defense", -1);
        int spd   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "realspeed", -1);
        if (spd < 0) spd = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "speed", -1);

        std::string out = label + ".";
        if (!name.empty()) out += " " + name;
        if (lvl >= 1)      out += ", " + std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(lvl);
        if (!cls.empty())  out += ", " + cls;
        if (!race.empty()) out += ", " + race;
        std::string persText = ReadCreaturePersonalityText(critInst);
        if (!persText.empty()) {
            out += ". " + persText;
        }
        if (hp >= 0 || atk >= 0) {
            out += ".";
            if (hp >= 0)    out += " " + std::string(Tr(MSTR_STAT_HEALTH)) + " " + std::to_string(hp);
            if (atk >= 0)   out += ", " + std::string(Tr(MSTR_STAT_ATTACK)) + " " + std::to_string(atk);
            if (intel >= 0) out += ", " + std::string(Tr(MSTR_STAT_INTELLIGENCE)) + " " + std::to_string(intel);
            if (def >= 0)   out += ", " + std::string(Tr(MSTR_STAT_DEFENSE)) + " " + std::to_string(def);
            if (spd >= 0)   out += ", " + std::string(Tr(MSTR_STAT_SPEED)) + " " + std::to_string(spd);
            out += ".";
        } else if (!persText.empty()) {
            out += ".";
        }
        return out;
    }

    // Slot 2: Traits (Innate, Fused, Artifact, and extra Artifact traits with full descriptions)
    if (slotIndex == 2) {
        std::string out = label + ".";
        int pid1 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive", -1);
        int pid2 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive2", -1);
        double artInst = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "item", -1);
        int pidArt = (artInst > 100000.0)
            ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "trait", -1) : -1;

        std::vector<int> seen;
        auto appendTrait = [&](const char* kind, int pid) {
            if (pid <= 0) return;
            for (int x : seen) if (x == pid) return;
            std::string tn, td;
            if (!ReadPassiveById(pid, tn, td)) return;
            seen.push_back(pid);
            out += " ";
            out += kind;
            out += ": ";
            if (!tn.empty()) out += tn;
            if (!td.empty()) {
                if (!tn.empty()) out += ": ";
                out += td;
            }
            if (!out.empty() && out.back() != '.') out += ".";
        };

        appendTrait(Tr(MSTR_INNATE_TRAIT), pid1);
        if (pid2 > 0) appendTrait(Tr(MSTR_FUSED_TRAIT), pid2);
        if (pidArt > 0) appendTrait(Tr(MSTR_ARTIFACT_TRAIT), pidArt);

        if (artInst > 100000.0 && InstanceVarExists(g_savedSelf, g_savedOther, artInst, "traits")) {
            RValue tArr;
            if (ReadInstanceArray(artInst, "traits", tArr) && tArr.kind == KIND_ARRAY) {
                for (int k = 1; k <= 8; k++) {
                    RValue el;
                    if (!ReadArrayElement(tArr, k, el)) break;
                    int ep = (int)RValueToDouble(el);
                    if (ep > 0) appendTrait(Tr(MSTR_BONUS_TRAIT), ep);
                }
            }
        }

        if (seen.empty()) out += " " + std::string(Tr(MSTR_NO_TRAITS));
        int tpage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "traitpage", 1);
        if (tpage > 1) out += " " + TrFmt(MSTR_PAGE_NUM, std::to_string(tpage)) + ".";
        return out;
    }

    // Slot 3: View/Unequip Artifact (or Equip Artifact)
    if (slotIndex == 3) {
        double artInst = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "item", -1);
        if (artInst <= 100000.0) return label + ". " + std::string(Tr(MSTR_WORD_NONE_EQUIPPED));
        std::string aname = ResolveItemInstanceName(artInst);
        int atier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
        int pidArt = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "trait", -1);
        std::string out = label + ". " + (!aname.empty() ? aname : std::string(Tr(MSTR_WORD_ARTIFACT)));
        if (atier >= 1) out += ", " + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(atier);
        std::string stats = ReadArtifactStatsText(artInst);
        if (!stats.empty()) out += ". " + stats;
        std::string tn, td;
        if (pidArt > 0 && ReadPassiveById(pidArt, tn, td) && !tn.empty()) {
            if (out.find(tn) == std::string::npos) {
                out += ". " + std::string(Tr(MSTR_WORD_TRAIT)) + ": " + tn;
            }
            if (!td.empty() && out.find(td) == std::string::npos) out += ": " + td;
        }
        if (!out.empty() && out.back() != '.') out += ".";
        return out;
    }

    // Slot 4: Relic
    if (slotIndex == 4) {
        double rel = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "relic", -1);
        if (rel <= 0) return label + ". " + std::string(Tr(MSTR_WORD_NONE_EQUIPPED));
        if (rel > 100000.0) {
            std::string rn = ResolveItemInstanceName(rel);
            if (!rn.empty()) return label + ". " + rn + ".";
        }
        return label + ". " + std::string(Tr(MSTR_EQUIPPED_WORD));
    }

    // Slot 5: Manage Spell Gems
    if (slotIndex == 5) {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, critInst, "spellgems"))
            return label;
        RValue sgArr;
        if (!ReadInstanceArray(critInst, "spellgems", sgArr) || sgArr.kind != KIND_ARRAY)
            return label;
        std::vector<std::string> names;
        for (int k = 1; k <= 18; k++) {
            RValue el;
            if (!ReadArrayElement(sgArr, k, el)) break;
            double gid = RValueToDouble(el);
            if (gid > 100000.0) {
                std::string gn = ResolveItemInstanceName(gid);
                std::string gc = ResolveSpellGemClass(gid);
                std::string entry = !gn.empty() ? gn : std::string(Tr(MSTR_SPELL_GEM_WORD));
                if (!gc.empty()) entry += " (" + gc + ")";
                names.push_back(entry);
            }
        }
        if (names.empty()) return label + ". " + std::string(Tr(MSTR_WORD_NONE_EQUIPPED));
        std::string joined;
        for (size_t idx = 0; idx < names.size(); idx++) {
            if (idx > 0) joined += ", ";
            joined += names[idx];
        }
        return label + ". " + TrFmt(MSTR_N_EQUIPPED, std::to_string(names.size()), joined) + ".";
    }

    // Slot 8: Assign Macro
    if (slotIndex == 8) {
        std::string mac = sget(critInst, "macro_name");
        return label + ": " + (!mac.empty() ? mac : std::string(Tr(MSTR_WORD_NONE)));
    }

    return label;
}

// Helper: safely invoke a 1-arg compiled YYC item/condition helper on the main thread,
// mirroring obj_artifactbox_Draw_64's PushContextStack / call / PopContextStack.
// Guards against YYGMLException so a script throw never leaks the context stack or silences a screen.
static std::string CallInvItemScriptImpl(YYGML_ScriptFn fn, const RValue& itemElem, bool cleanForSpeech) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return std::string();
    int ek = itemElem.kind & 0x1F;
    if (ek == KIND_UNDEFINED || itemElem.kind == 0x00FFFFFF) return std::string();
    // For item scripts (inv_ItemGetName / inv_ItemGetDescription / inv_ArtifactStatString), verify the target instance is still alive
    if ((fn == g_fn_inv_ItemGetName || fn == g_fn_inv_ItemGetDescription || fn == g_fn_inv_ArtifactStatString) && g_fn_instance_exists) {
        double id = RValueToDouble(itemElem);
        if (id <= 100000.0) return std::string();
        RValue exArg; MakeRealRValue(&exArg, id);
        RValue exRes; memset(&exRes, 0, sizeof(exRes));
        g_fn_instance_exists(exRes, g_savedSelf, g_savedOther, 1, &exArg);
        if (RValueToDouble(exRes) <= 0.0) return std::string();
    }
    RValue arg = itemElem;
    RValue* argPtr = &arg;
    RValue res;
    memset(&res, 0, sizeof(res));
    std::string out;
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 1, &argPtr);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) {
        DebugLog("CallInvItemScript: YYC helper threw (kind=%d)", ek);
        return std::string();
    }
    const RValue& src = ret ? *ret : res;
    if ((src.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(src);
        if (s && s[0]) {
            if (cleanForSpeech) {
                char cleaned[1024];
                CleanTextForSpeech(s, cleaned, sizeof(cleaned));
                out = cleaned;
            } else {
                out = s;
            }
        }
    }
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

static std::string CallInvItemScript(YYGML_ScriptFn fn, const RValue& itemElem) {
    return CallInvItemScriptImpl(fn, itemElem, true);
}

static std::string CallInvItemScriptRaw(YYGML_ScriptFn fn, const RValue& itemElem) {
    return CallInvItemScriptImpl(fn, itemElem, false);
}

static bool IsArtifactInstance(double itemInst) {
    if (itemInst <= 100000.0) return false;
    if (g_objIdx_artifact >= 0 && InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "object_index")) {
        if ((int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "object_index", -1.0) == g_objIdx_artifact)
            return true;
    }
    return InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "tier") &&
           InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "stat1");
}

static std::string ReadArtifactStatsText(double artInst) {
    if (artInst <= 100000.0 || !g_fn_inv_ArtifactStatString) return std::string();
    RValue rv; MakeRealRValue(&rv, artInst);
    std::string stats = CallInvItemScript(g_fn_inv_ArtifactStatString, rv);
    while (!stats.empty() && (stats.back() == ',' || stats.back() == ' ')) stats.pop_back();
    return stats;
}

static std::string ReadArtifactOwnerText(double artInst) {
    if (artInst <= 100000.0) return std::string();
    for (int s = 1; s <= 6; s++) {
        double c = PartyCreatureInst(s);
        if (c <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, c, "item")) continue;
        if (ReadInstanceReal(g_savedSelf, g_savedOther, c, "item", -1.0) == artInst) {
            const char* nick = InstanceVarExists(g_savedSelf, g_savedOther, c, "nickname")
                             ? ReadInstanceString(g_savedSelf, g_savedOther, c, "nickname") : NULL;
            if (nick && nick[0]) {
                char cleaned[256];
                CleanTextForSpeech(nick, cleaned, sizeof(cleaned));
                if (cleaned[0]) {
                    std::string tpl;
                    if (!ResolveGameTokenCached("L_ARTIFACT_OWNER", 16, tpl) || tpl.empty())
                        tpl = "Equipped to {1}";
                    size_t p = tpl.find("{1}");
                    if (p != std::string::npos) tpl.replace(p, 3, cleaned);
                    return tpl;
                }
            }
        }
    }
    return std::string();
}

static std::vector<std::string> ReadArtifactEmptySlotLabels() {
    static const char* kKeys[5] = {
        "L_EMPTY_STAT_SLOT", "L_EMPTY_TRICK_SLOT", "L_EMPTY_TRAIT_SLOT",
        "L_EMPTY_SPELL_SLOT", "L_EMPTY_NETHER_SLOT"
    };
    static const char* kFallback[5] = {
        "(Empty Stat Slot)", "(Empty Trick Slot)", "(Empty Trait Slot)",
        "(Empty Spell Slot)", "(Empty Nether Slot)"
    };
    std::vector<std::string> out;
    out.reserve(5);
    for (int i = 0; i < 5; i++) {
        std::string s;
        if (!ResolveGameTokenCached(kKeys[i], strlen(kKeys[i]), s) || s.empty())
            s = kFallback[i];
        char cleaned[256];
        CleanTextForSpeech(s.c_str(), cleaned, sizeof(cleaned));
        if (cleaned[0]) out.push_back(cleaned);
    }
    return out;
}

// Read a creature's localized personality name and stat-growth description via
// scr_PersonalityString, scr_PersonalityStatIncrease, and scr_PersonalityStatDecrease.
static std::string ReadCreaturePersonalityText(double critInst) {
    if (critInst <= 0 || !g_fn_scr_PersonalityString) return std::string();
    if (!InstanceVarExists(g_savedSelf, g_savedOther, critInst, "personality")) return std::string();
    int pers = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "personality", -1.0);
    if (pers < 0) return std::string();

    RValue persRv;
    MakeRealRValue(&persRv, (double)pers);
    std::string pname = CallInvItemScript(g_fn_scr_PersonalityString, persRv);
    if (pname.empty()) return std::string();

    std::string incStat, decStat;
    if (g_fn_scr_PersonalityStatInc) incStat = CallInvItemScript(g_fn_scr_PersonalityStatInc, persRv);
    if (g_fn_scr_PersonalityStatDec) decStat = CallInvItemScript(g_fn_scr_PersonalityStatDec, persRv);
    return FormatCreaturePersonality(pname, incStat, decStat);
}

// Safely invoke a 1-arg compiled YYC script returning a numeric RValue (e.g. scr_BiomeGod).
static double CallYYCScriptReal1(YYGML_ScriptFn fn, const RValue& a0, double defVal) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return defVal;
    int ek = a0.kind & 0x1F;
    if (ek == KIND_UNDEFINED || a0.kind == 0x00FFFFFF) return defVal;
    RValue arg0 = a0;
    RValue* argPtr = &arg0;
    RValue res;
    memset(&res, 0, sizeof(res));
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 1, &argPtr);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) {
        DebugLog("CallYYCScriptReal1: YYC helper threw (kind=%d)", ek);
        return defVal;
    }
    const RValue& src = ret ? *ret : res;
    int rk = src.kind & 0x1F;
    double out = (rk == KIND_REAL || rk == KIND_INT32 || rk == KIND_INT64 || rk == KIND_BOOL)
        ? RValueToDouble(src) : defVal;
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Safely invoke a 2-arg compiled YYC script returning a numeric RValue (e.g. scr_GetEnemyLevelByRealmLevel).
static double CallYYCScriptReal2(YYGML_ScriptFn fn, const RValue& a0, const RValue& a1, double defVal) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return defVal;
    RValue args[2] = { a0, a1 };
    RValue* argPtrs[2] = { &args[0], &args[1] };
    RValue res;
    memset(&res, 0, sizeof(res));
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 2, argPtrs);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) {
        DebugLog("CallYYCScriptReal2: YYC helper threw");
        return defVal;
    }
    const RValue& src = ret ? *ret : res;
    int rk = src.kind & 0x1F;
    double out = (rk == KIND_REAL || rk == KIND_INT32 || rk == KIND_INT64 || rk == KIND_BOOL)
        ? RValueToDouble(src) : defVal;
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Safely invoke a 0-arg compiled YYC script returning a speech-cleaned string
// (e.g. scr_GetPlayTimeAsString, scr_PlayerName).
static std::string CallYYCScriptString0(YYGML_ScriptFn fn) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return std::string();
    RValue res;
    memset(&res, 0, sizeof(res));
    std::string out;
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 0, nullptr);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) return std::string();
    const RValue& src = ret ? *ret : res;
    if ((src.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(src);
        if (s && s[0]) {
            char cleaned[1024];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            out = cleaned;
        }
    }
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Safely invoke a 0-arg compiled YYC script returning a numeric RValue
// (e.g. scr_AchievementPoints, scr_AchievementPointsMax).
static double CallYYCScriptReal0(YYGML_ScriptFn fn, double defVal) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return defVal;
    RValue res;
    memset(&res, 0, sizeof(res));
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 0, nullptr);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) return defVal;
    const RValue& src = ret ? *ret : res;
    int rk = src.kind & 0x1F;
    double out = (rk == KIND_REAL || rk == KIND_INT32 || rk == KIND_INT64 || rk == KIND_BOOL)
        ? RValueToDouble(src) : defVal;
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Helper: read a numeric element from a 1D global array (supports both real and string numbers).
static double ReadGlobalArrayReal(const char* globalName, int idx, double defVal = 0.0) {
    if (!g_fn_variable_global_get || !GlobalExists(globalName)) return defVal;
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, globalName);
    RValue arr; memset(&arr, 0, sizeof(arr));
    g_fn_variable_global_get(arr, g_savedSelf, g_savedOther, 1, &arg);
    if (arr.kind != KIND_ARRAY) return defVal;
    RValue el;
    if (!ReadArrayElement(arr, idx, el)) return defVal;
    if ((el.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(el);
        return (s && s[0]) ? atof(s) : defVal;
    }
    if ((el.kind & 0x1F) == KIND_UNDEFINED) return defVal;
    return RValueToDouble(el);
}

// Helper: read a numeric element from a 1D global array as a clean integer string (supports big-number strings & reals).
static std::string ReadGlobalArrayNumericText(const char* globalName, int idx) {
    if (!g_fn_variable_global_get || !GlobalExists(globalName) || idx < 0) return std::string();
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, globalName);
    RValue arr; memset(&arr, 0, sizeof(arr));
    g_fn_variable_global_get(arr, g_savedSelf, g_savedOther, 1, &arg);
    if (arr.kind != KIND_ARRAY) return std::string();
    RValue el;
    if (!ReadArrayElement(arr, idx, el)) return std::string();
    if ((el.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(el);
        return (s && s[0]) ? FormatRewardNumber(std::string(s)) : std::string("0");
    }
    if ((el.kind & 0x1F) == KIND_UNDEFINED || (el.kind & 0x1F) == KIND_ARRAY) return std::string();
    char buf[64];
    snprintf(buf, sizeof(buf), "%.0f", RValueToDouble(el));
    return FormatRewardNumber(std::string(buf));
}

// Helper: read a numeric element from a 1D instance array (e.g. obj_menu.cnt_done[i]).
static int ReadInstanceArrayInt(double instId, const char* arrName, int idx, int defVal = -1) {
    if (instId <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, instId, arrName)) return defVal;
    RValue arr;
    if (!ReadInstanceArray(instId, arrName, arr) || arr.kind != KIND_ARRAY) return defVal;
    RValue el;
    if (!ReadArrayElement(arr, idx, el)) return defVal;
    if ((el.kind & 0x1F) == KIND_UNDEFINED) return defVal;
    return (int)RValueToDouble(el);
}

// Forward declarations (defined below MenuAchievementCatPanelText).
static std::string CallYYCScriptString2(YYGML_ScriptFn fn, const RValue& a0, const RValue& a1);

// Safely invoke a 3-arg compiled YYC script returning a speech-cleaned string
// (e.g. scr_LangSpec(playertype, true, false)).
static std::string CallYYCScriptString3(YYGML_ScriptFn fn, const RValue& a0, const RValue& a1, const RValue& a2) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return std::string();
    int k0 = a0.kind & 0x1F;
    if (k0 == KIND_UNDEFINED || a0.kind == 0x00FFFFFF) return std::string();
    RValue args[3] = { a0, a1, a2 };
    RValue* argPtrs[3] = { &args[0], &args[1], &args[2] };
    RValue res;
    memset(&res, 0, sizeof(res));
    std::string out;
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 3, argPtrs);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) return std::string();
    const RValue& src = ret ? *ret : res;
    if ((src.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(src);
        if (s && s[0]) {
            char cleaned[1024];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            out = cleaned;
        }
    }
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Live right-hand panel readout for obj_menu's Character submenu (slots 1..9).
// Mirrors obj_menu_Draw_64 for Status, Projects, Gods/Favor, Bounties, Guild Reputation, and Achievements.
static std::string MenuCharacterPanelText(double instId, int slotIndex, const std::string& label, const std::string& raw) {
    // 1. Status (slot 1): Play time, player name, specialization + description, fortune, realm item bonus
    if (slotIndex == 1 || _stricmp(label.c_str(), "Status") == 0) {
        std::string out = label + ".";
        RValue trueRv;  memset(&trueRv, 0, sizeof(trueRv));   trueRv.kind  = KIND_BOOL; trueRv.val  = 1.0;
        RValue falseRv; memset(&falseRv, 0, sizeof(falseRv)); falseRv.kind = KIND_BOOL; falseRv.val = 0.0;
        std::string pname = CallInvItemScript(g_fn_scr_PlayerName, trueRv);
        double ptype = ReadGlobalReal("playertype", -1.0);
        std::string specName, specDesc;
        if (ptype >= 0.0) {
            RValue ptRv; MakeRealRValue(&ptRv, ptype);
            if (g_fn_scr_LangSpec) specName = CallYYCScriptString3(g_fn_scr_LangSpec, ptRv, trueRv, falseRv);
            if (g_fn_scr_SpecializationDesc) specDesc = CallInvItemScript(g_fn_scr_SpecializationDesc, ptRv);
        }
        if (!pname.empty()) {
            out += " " + pname;
            if (!specName.empty()) out += ", " + specName;
            out += ".";
        } else if (!specName.empty()) {
            out += " " + specName + ".";
        }
        if (!specDesc.empty()) {
            out += " " + specDesc;
            if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
        }
        std::string playTime = CallYYCScriptString0(g_fn_scr_GetPlayTimeAsString);
        if (!playTime.empty()) {
            // Omit seconds so LiveWatch doesn't re-announce the entire Status panel every second.
            out += " " + TrFmt(MSTR_PLAY_TIME_LBL, FormatPlayTimeWithoutSeconds(playTime)) + ".";
        }
        std::string fortuneStr = ReadGlobalNumericText("fortune");
        if (!fortuneStr.empty()) {
            out += " " + TrFmt(MSTR_FORTUNE_LBL, fortuneStr) + ".";
        }
        double rbonus = ReadGlobalReal("realmbonus", 0.0);
        if (rbonus > 0.0) {
            long long rbInt = (long long)(rbonus + 0.5);
            out += " " + TrFmt(MSTR_REALM_ITEM_BONUS, std::to_string(rbInt) + "%") + ".";
        }
        return out;
    }

    // 4. Projects (slot 4): active project details, required items/parts/dust, cancel confirm
    if (slotIndex == 4 || label.rfind("Projects", 0) == 0 || raw.find("project") != std::string::npos) {
        std::string out = label + ".";
        int pCount = (int)ReadGlobalArrayReal("projects", 0, 0.0);
        if (pCount <= 0) {
            out += " " + std::string(Tr(MSTR_NO_ACTIVE_PROJ));
            return out;
        }
        int psel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "projselected", 1.0);
        if (psel < 1) psel = 1;
        if (psel > pCount) psel = pCount;
        if (pCount > 1) {
            out += " " + TrFmt(MSTR_PROJECT_NUM, TrPosOf(psel, pCount)) + ".";
        }
        double pInst = ReadGlobalArrayReal("projects", psel, -1.0);
        if (pInst > 0 && InstanceVarExists(g_savedSelf, g_savedOther, pInst, "pid")) {
            int pid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, pInst, "pid", -1.0);
            RValue paramRv; memset(&paramRv, 0, sizeof(paramRv));
            if (InstanceVarExists(g_savedSelf, g_savedOther, pInst, "param")) {
                RefString pk; RValue pkArg; MakeStringRValue(&pkArg, &pk, "param");
                RValue idArg; MakeRealRValue(&idArg, pInst);
                RValue args[2] = { idArg, pkArg };
                g_fn_variable_instance_get(paramRv, g_savedSelf, g_savedOther, 2, args);
            } else {
                MakeRealRValue(&paramRv, 0.0);
            }
            if (pid >= 0) {
                RValue pidRv; MakeRealRValue(&pidRv, (double)pid);
                std::string projName = CallYYCScriptString2(g_fn_scr_ProjectGetName, pidRv, paramRv);
                if (!projName.empty()) {
                    out += " " + projName + ".";
                }
                // Required items (global.proj[pid][2..7] = item IDs, [8..13] = needed qtys, pInst.iq1..iq6 = cur)
                if (g_fn_variable_global_get && GlobalExists("proj")) {
                    RefString prRef; RValue prArg; MakeStringRValue(&prArg, &prRef, "proj");
                    RValue projTbl; memset(&projTbl, 0, sizeof(projTbl));
                    g_fn_variable_global_get(projTbl, g_savedSelf, g_savedOther, 1, &prArg);
                    RValue row;
                    if (projTbl.kind == KIND_ARRAY && ReadArrayElement(projTbl, pid, row) && row.kind == KIND_ARRAY) {
                        static const char* const kIqNames[6] = { "iq1", "iq2", "iq3", "iq4", "iq5", "iq6" };
                        std::string reqList;
                        for (int k = 0; k < 6; k++) {
                            RValue idEl, needEl;
                            if (!ReadArrayElement(row, 2 + k, idEl)) continue;
                            int itemId = (int)RValueToDouble(idEl);
                            if (itemId <= 0) continue;
                            int need = ReadArrayElement(row, 8 + k, needEl) ? (int)RValueToDouble(needEl) : 0;
                            int cur = (int)ReadInstanceReal(g_savedSelf, g_savedOther, pInst, kIqNames[k], 0.0);
                            RValue itRv; MakeRealRValue(&itRv, (double)itemId);
                            std::string itName = CallInvItemScript(g_fn_scr_ProjectItemName, itRv);
                            if (itName.empty()) itName = TrFmt(MSTR_ITEM_NUM, std::to_string(itemId));
                            if (!reqList.empty()) reqList += ", ";
                            reqList += itName + " " + std::to_string(cur) + " / " + std::to_string(need);
                        }
                        if (!reqList.empty()) {
                            out += " " + TrFmt(MSTR_REQUIRED_ITEMS, reqList) + ".";
                        }
                    }
                }
                // Creature parts & Arcane dust requirements
                int reqParts = (int)CallYYCScriptReal1(g_fn_scr_ProjectRequiredParts, pidRv, 0.0);
                if (reqParts > 0) {
                    int curParts = (int)ReadInstanceReal(g_savedSelf, g_savedOther, pInst, "parts", 0.0);
                    out += " " + std::string(Tr(MSTR_CREATURE_PARTS)) + ": " + std::to_string(curParts) + " / " + std::to_string(reqParts) + ".";
                }
                int reqDust = (int)CallYYCScriptReal1(g_fn_scr_ProjectRequiredDust, pidRv, 0.0);
                if (reqDust > 0) {
                    int curDust = (int)ReadInstanceReal(g_savedSelf, g_savedOther, pInst, "dust", 0.0);
                    out += " " + std::string(Tr(MSTR_RES_ARCANE_DUST)) + ": " + std::to_string(curDust) + " / " + std::to_string(reqDust) + ".";
                }
            }
        }
        int pcancel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "projcancel", 0.0);
        if (pcancel > 0) {
            out += " " + std::string(Tr(MSTR_PRESS_E_CANCEL_P));
        } else {
            out += " " + std::string(Tr(MSTR_PRESS_E_CANCEL));
        }
        return out;
    }

    // 5. Gods/Favor (slot 5): met gods (self.gods), current godpage (9 per page), favor rank & progress
    if (slotIndex == 5 || _stricmp(label.c_str(), "Gods/Favor") == 0 || raw.find("god") != std::string::npos) {
        std::string out = label + ".";
        int gCount = ReadInstanceArrayInt(instId, "gods", 0, 0);
        if (gCount <= 0) {
            out += " " + std::string(Tr(MSTR_NO_GODS_MET));
            return out;
        }
        int gpage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "godpage", 1.0);
        if (gpage < 1) gpage = 1;
        int maxPages = (gCount > 9) ? ((gCount + 8) / 9) : 1;
        if (gpage > maxPages) gpage = maxPages;
        if (maxPages > 1) {
            out += " " + TrPageOf(gpage, maxPages) + ".";
        }
        int start = (gpage - 1) * 9 + 1;
        int end   = start + 8;
        if (end > gCount) end = gCount;
        for (int i = start; i <= end; i++) {
            int gid = ReadInstanceArrayInt(instId, "gods", i, -1);
            if (gid < 0) continue;
            const char* gn = GetGodName(gid);
            std::string gname = (gn && gn[0]) ? std::string(gn) : TrFmt(MSTR_GOD_NUM, std::to_string(gid));
            double fav = ReadGlobalArrayReal("favor", gid, 0.0);
            // Verified from scr_GodLevel (0x14619e020) and obj_blessings_Draw_64 (0x146a14960):
            // scr_GodLevel takes the god ID (gid), NOT favor XP!
            RValue gidRv; MakeRealRValue(&gidRv, (double)gid);
            int rank = (int)CallYYCScriptReal1(g_fn_scr_GodLevel, gidRv, 0.0);
            RValue rRv; MakeRealRValue(&rRv, (double)rank);
            RValue nrRv; MakeRealRValue(&nrRv, (double)(rank + 1));
            double baseXp = CallYYCScriptReal1(g_fn_scr_GodExpReq, rRv, 0.0);
            double nextXp = CallYYCScriptReal1(g_fn_scr_GodExpReq, nrRv, 0.0);
            long long curXp = (long long)(fav - baseXp);
            if (curXp < 0) curXp = 0;
            long long reqXp = (long long)(nextXp - baseXp);
            out += " " + gname + " " + TrFmt(MSTR_RANK_NUM, std::to_string(rank));
            if (reqXp > 0) {
                out += ", " + std::to_string(curXp) + " / " + std::to_string(reqXp);
            }
            out += ".";
        }
        return out;
    }

    // 7. Bounties (slot 7): active False God bounty target, depth, guild, active runes, cancel confirm
    if (slotIndex == 7 || _stricmp(label.c_str(), "Bounties") == 0 || raw.find("bounty") != std::string::npos) {
        std::string out = label + ".";
        int wb = (int)ReadGlobalReal("worldboss", -1.0);
        if (wb < 0) {
            out += " " + std::string(Tr(MSTR_NO_ACTIVE_BOUNTY));
            return out;
        }
        RValue wbRv; MakeRealRValue(&wbRv, (double)wb);
        RValue fRv; memset(&fRv, 0, sizeof(fRv)); fRv.kind = KIND_BOOL; fRv.val = 0.0;
        std::string target = CallYYCScriptString2(g_fn_scr_FalseGodName, wbRv, fRv);
        int depth = (int)ReadGlobalReal("worldbossdepth", 0.0);
        int tguild = (int)ReadGlobalReal("targetguild", -1.0);
        if (!target.empty()) out += " " + TrFmt(MSTR_TARGET_LBL, target) + ".";
        if (depth > 0) out += " " + TrFmt(MSTR_RS_DEPTH, std::to_string(depth)) + ".";
        if (tguild >= 0 && tguild < 5) out += " " + TrFmt(MSTR_GUILD_LBL, TrClassName(tguild)) + ".";
        int runeCount = (int)ReadGlobalArrayReal("bossrunes_props", 0, 0.0);
        if (runeCount > 0) {
            int bonusRep = 0;
            std::string runeNames;
            for (int r = 1; r <= runeCount && r <= 20; r++) {
                int rid = (int)ReadGlobalArrayReal("bossrunes_props", r, -1.0);
                if (rid < 0) continue;
                RValue ridRv; MakeRealRValue(&ridRv, (double)rid);
                bonusRep += (int)CallYYCScriptReal1(g_fn_scr_RuneBonusRep, ridRv, 0.0);
                std::string rn = CallInvItemScript(g_fn_scr_RuneName, ridRv);
                if (!rn.empty()) {
                    if (!runeNames.empty()) runeNames += ", ";
                    runeNames += rn;
                }
            }
            out += " " + std::string(Tr(MSTR_RUNES_WORD));
            if (bonusRep > 0) out += " (+" + std::to_string(bonusRep) + "%)";
            out += ": " + (runeNames.empty() ? std::string(Tr(MSTR_WORD_NONE)) : runeNames) + ".";
        } else {
            out += " " + std::string(Tr(MSTR_RUNES_WORD)) + ": " + std::string(Tr(MSTR_WORD_NONE)) + ".";
        }
        int pcancel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "projcancel", 0.0);
        if (pcancel > 0) {
            out += " " + std::string(Tr(MSTR_PRESS_E_CANCEL_B));
        } else {
            out += " " + std::string(Tr(MSTR_PRESS_E_CANCEL));
        }
        return out;
    }

    // 8. Guild Reputation (slot 8): Chaos, Death, Life, Nature, Sorcery ranks & XP
    if (slotIndex == 8 || _stricmp(label.c_str(), "Guild Reputation") == 0 || raw.find("guild") != std::string::npos) {
        long long reps[5];
        reps[0] = (long long)ReadGlobalReal("guildrep_chaos",   0.0);
        reps[1] = (long long)ReadGlobalReal("guildrep_death",   0.0);
        reps[2] = (long long)ReadGlobalReal("guildrep_life",    0.0);
        reps[3] = (long long)ReadGlobalReal("guildrep_nature",  0.0);
        reps[4] = (long long)ReadGlobalReal("guildrep_sorcery", 0.0);
        return FormatGuildReputationPanel(label, reps);
    }

    // 9. Achievements (slot 9): overall earned / total, Achievement Points, Piety Bonus
    if (slotIndex == 9 || _stricmp(label.c_str(), "Achievements") == 0 || raw.find("achieve") != std::string::npos) {
        int done  = ReadInstanceArrayInt(instId, "cnt_done", 1, -1);
        int total = ReadInstanceArrayInt(instId, "cnt2",     1, -1);
        if (done < 0)  done  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "cnt_all_done", 0.0);
        if (total < 0) total = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "cnt_all", 0.0);
        int pts    = (int)CallYYCScriptReal0(g_fn_scr_AchievementPoints, 0.0);
        int maxPts = (int)CallYYCScriptReal0(g_fn_scr_AchievementPointsMax, 0.0);
        return FormatAchievementSummaryPanel(label, done, total, pts, maxPts, /*isRecent=*/false, /*includePoints=*/true);
    }

    return label;
}

// Live right-hand panel readout for obj_menu's Achievements category list (11 categories).
static std::string MenuAchievementCatPanelText(double instId, int slotIndex, const std::string& label) {
    // Slot 2 is "Recent" (skipped in cnt2/cnt_done loop; uses ds_list_size(global.achievements))
    if (slotIndex == 2 || _stricmp(label.c_str(), "Recent") == 0) {
        int earned = 0;
        if (g_fn_ds_list_size && g_fn_variable_global_get && GlobalExists("achievements")) {
            RefString ref; RValue arg; MakeStringRValue(&arg, &ref, "achievements");
            RValue lst; memset(&lst, 0, sizeof(lst));
            g_fn_variable_global_get(lst, g_savedSelf, g_savedOther, 1, &arg);
            RValue szRes; memset(&szRes, 0, sizeof(szRes));
            g_fn_ds_list_size(szRes, g_savedSelf, g_savedOther, 1, &lst);
            earned = (int)RValueToDouble(szRes);
        }
        return FormatAchievementSummaryPanel(label, earned, 0, 0, 0, /*isRecent=*/true, /*includePoints=*/false);
    }
    int done  = ReadInstanceArrayInt(instId, "cnt_done", slotIndex, -1);
    int total = ReadInstanceArrayInt(instId, "cnt2",     slotIndex, -1);
    if (total <= 0) return label;
    bool isAll = (slotIndex == 1);
    int pts    = isAll ? (int)CallYYCScriptReal0(g_fn_scr_AchievementPoints, 0.0) : 0;
    int maxPts = isAll ? (int)CallYYCScriptReal0(g_fn_scr_AchievementPointsMax, 0.0) : 0;
    return FormatAchievementSummaryPanel(label, done < 0 ? 0 : done, total, pts, maxPts, /*isRecent=*/false, isAll);
}

// Safely invoke a 2-arg compiled YYC script returning a speech-cleaned string
// (e.g. scr_RealmBoostName(boostId, param), scr_RealmPropertyName(propId, val)).
static std::string CallYYCScriptString2(YYGML_ScriptFn fn, const RValue& a0, const RValue& a1) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return std::string();
    int k0 = a0.kind & 0x1F;
    if (k0 == KIND_UNDEFINED || a0.kind == 0x00FFFFFF) return std::string();
    RValue args[2] = { a0, a1 };
    RValue* argPtrs[2] = { &args[0], &args[1] };
    RValue res;
    memset(&res, 0, sizeof(res));
    std::string out;
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 2, argPtrs);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) {
        DebugLog("CallYYCScriptString2: YYC helper threw (k0=%d)", k0);
        return std::string();
    }
    const RValue& src = ret ? *ret : res;
    if ((src.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(src);
        if (s && s[0]) {
            char cleaned[1024];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            out = cleaned;
            while (!out.empty() && (out.front() == ' ' || out.front() == '\t')) out.erase(out.begin());
            while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
        }
    }
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Read and format active temporary realm effects (mushrooms, shrines, etc.) from
// global.realmboosts[1..count] and global.realmboosts_param[1..count], mirroring
// obj_minimap_Draw_64 (0x14721c600..0x14721c950).
static std::string ReadActiveRealmEffects() {
    if (!g_fn_variable_global_get || !g_fn_scr_RealmBoostName || !GlobalExists("realmboosts")) {
        return Tr(MSTR_RE_NONE);
    }
    RefString rbRef; RValue rbArg; MakeStringRValue(&rbArg, &rbRef, "realmboosts");
    RValue rbArr; memset(&rbArr, 0, sizeof(rbArr));
    g_fn_variable_global_get(rbArr, g_savedSelf, g_savedOther, 1, &rbArg);
    if (rbArr.kind != KIND_ARRAY) return Tr(MSTR_RE_NONE);

    int arrLen = GetArrayLength(rbArr, 256);
    if (arrLen <= 1) return Tr(MSTR_RE_NONE);

    RValue cntElem;
    if (!ReadArrayElement(rbArr, 0, cntElem)) return Tr(MSTR_RE_NONE);
    int count = (int)RValueToDouble(cntElem);
    if (count <= 0) return Tr(MSTR_RE_NONE);
    if (count > arrLen - 1) count = arrLen - 1;

    RValue paramArr; memset(&paramArr, 0, sizeof(paramArr));
    bool hasParams = false;
    if (GlobalExists("realmboosts_param")) {
        RefString pRef; RValue pArg; MakeStringRValue(&pArg, &pRef, "realmboosts_param");
        g_fn_variable_global_get(paramArr, g_savedSelf, g_savedOther, 1, &pArg);
        hasParams = (paramArr.kind == KIND_ARRAY);
    }

    std::vector<RealmEffectEntry> rawEffects;
    rawEffects.reserve((size_t)count);
    for (int i = 1; i <= count; i++) {
        RValue boostRv;
        if (!ReadArrayElement(rbArr, i, boostRv)) continue;
        int boostId = (int)RValueToDouble(boostRv);
        RValue paramRv;
        MakeRealRValue(&paramRv, 0.0);
        if (hasParams) {
            RValue tmp;
            if (ReadArrayElement(paramArr, i, tmp)) paramRv = tmp;
        }
        std::string txt = CallYYCScriptString2(g_fn_scr_RealmBoostName, boostRv, paramRv);
        if (!txt.empty()) {
            RealmEffectEntry entry;
            entry.name = txt;
            entry.nextBattleOnly = IsNextBattleBoostText(txt);
            // Condition boosts (IDs 24=Buff, 25=Debuff, 26=Minion) store conditionId in realmboosts_param[i]
            if (IsConditionRealmBoostId(boostId) && g_fn_scr_ConditionDesc) {
                std::string cdesc = CallInvItemScript(g_fn_scr_ConditionDesc, paramRv);
                if (!cdesc.empty()) {
                    char cleanDesc[512];
                    CleanKeyPlaceholders(cdesc.c_str(), cleanDesc, sizeof(cleanDesc));
                    entry.description = cleanDesc[0] ? std::string(cleanDesc) : cdesc;
                }
            }
            rawEffects.push_back(entry);
        }
    }
    auto grouped = GroupRealmEffectEntries(rawEffects);
    std::string msg = FormatActiveRealmEffectsDetailed(grouped);
    DebugLog("[BOOSTS] count=%d unique=%zu -> %s", count, grouped.size(), msg.c_str());
    return msg;
}

// Build a speech summary of the currently highlighted realm choice on obj_realmselector.
// Returns false if .alts hasn't been populated by Draw_64 yet (frame-0 race guard).
static bool ReadRealmSelectorChoiceText(double instId, bool announcePage, std::string& outText) {
    outText.clear();
    if (instId <= 0) return false;

    int altSel      = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "altselected", 1);
    int page        = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1);
    int altsPerPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "altsperpage", 10);
    int altCount    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "altcount", 0);
    int onPage      = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "onpage", 0);
    int oldAlts     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "oldalts", -1);
    if (page < 1) page = 1;
    if (altsPerPage < 1) altsPerPage = 10;

    int slotIdx = ResolveRealmSelectorSlotIndex(page, altsPerPage, altSel, oldAlts);
    if (slotIdx == -2) return false;

    int totalPages = (altCount > 0) ? ((altCount + altsPerPage - 1) / altsPerPage) : 1;
    if (totalPages < 1) totalPages = 1;

    if (slotIdx == -1) {
        outText = FormatRealmSelectorChoice(
            true, "", "", false, altSel, onPage, page, totalPages, announcePage);
        return true;
    }

    RValue altsArr;
    if (!ReadInstanceArray(instId, "alts", altsArr) || altsArr.kind != KIND_ARRAY) {
        return false; // Draw_64 hasn't populated .alts yet
    }
    int altsLen = GetArrayLength(altsArr, 256);
    if (slotIdx >= altsLen) return false;

    RValue biomeRv;
    if (!ReadArrayElement(altsArr, slotIdx, biomeRv)) return false;

    std::string biomeName;
    if ((biomeRv.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(biomeRv);
        if (s && s[0]) {
            char cleaned[256];
            CleanTextForSpeech(s, cleaned, sizeof(cleaned));
            biomeName = cleaned;
        }
    } else if (g_fn_scr_BiomeName) {
        biomeName = CallInvItemScript(g_fn_scr_BiomeName, biomeRv);
    }

    std::string godName;
    if (g_fn_scr_BiomeGod && (biomeRv.kind & 0x1F) != KIND_STRING) {
        int godId = (int)CallYYCScriptReal1(g_fn_scr_BiomeGod, biomeRv, -1.0);
        if (godId >= 0) {
            godName = GetGodName(godId);
        }
    }

    bool isStoryFixed = (oldAlts == -1);
    outText = FormatRealmSelectorChoice(
        false, biomeName, godName, isStoryFixed, altSel, onPage, page, totalPages, announcePage);
    return true;
}

// Build an on-demand info panel readout for obj_realmselector (triggered by ';').
static std::string FormatRealmSelectorInfoPanel(double instId) {
    if (instId <= 0) return std::string();
    int realnum = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "realnum", 1);
    int maxDepth = (int)ReadGlobalReal("deepestfloor", 0);
    if (maxDepth <= 0) maxDepth = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "def", 0);
    int instab = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "instability", 0);
    int oldAlts = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "oldalts", -1);
    int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1);
    int altSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "altselected", 1);

    std::string out = TrFmt(MSTR_RS_DEPTH, std::to_string(realnum));
    if (g_fn_scr_GetEnemyLevel) {
        RValue a0, a1;
        MakeRealRValue(&a0, (double)realnum);
        MakeRealRValue(&a1, 1.0);
        int elvl = (int)CallYYCScriptReal2(g_fn_scr_GetEnemyLevel, a0, a1, -1.0);
        if (elvl >= 1) out += ", " + TrFmt(MSTR_RS_ENEMY_LEVEL, std::to_string(elvl));
    }
    if (maxDepth >= 1) out += ", " + TrFmt(MSTR_RS_MAX_DEPTH, std::to_string(maxDepth));
    out += ".";

    if (instab > 0) {
        out += " " + TrFmt(MSTR_RS_INSTABILITY_OF, std::to_string(instab));
    }

    // Read ONLY the active/visible teleporter realm properties (1..min(count, instability)),
    // matching obj_realmselector_Draw_64 (0x14743d015) and KeyPress_69 (0x14744cd8b).
    // global.telerealmprops always holds 5 pre-rolled candidates even when instability == 0.
    if (instab > 0 && g_fn_scr_RealmPropertyName && g_fn_variable_global_get &&
        GlobalExists("telerealmprops") && GlobalExists("telerealmvalues")) {
        RefString prRef; RValue prArg; MakeStringRValue(&prArg, &prRef, "telerealmprops");
        RValue prArr; memset(&prArr, 0, sizeof(prArr));
        g_fn_variable_global_get(prArr, g_savedSelf, g_savedOther, 1, &prArg);

        RefString vlRef; RValue vlArg; MakeStringRValue(&vlArg, &vlRef, "telerealmvalues");
        RValue vlArr; memset(&vlArr, 0, sizeof(vlArr));
        g_fn_variable_global_get(vlArr, g_savedSelf, g_savedOther, 1, &vlArg);

        if (prArr.kind == KIND_ARRAY && vlArr.kind == KIND_ARRAY) {
            int pLen = GetArrayLength(prArr, 64);
            RValue pCntRv;
            int pCount = (pLen > 1 && ReadArrayElement(prArr, 0, pCntRv)) ? (int)RValueToDouble(pCntRv) : 0;
            if (pCount > pLen - 1) pCount = pLen - 1;
            int visibleProps = CountVisibleTeleporterRealmProperties(pCount, instab);
            std::vector<std::string> props;
            for (int i = 1; i <= visibleProps; i++) {
                RValue pRv, vRv;
                if (!ReadArrayElement(prArr, i, pRv)) continue;
                MakeRealRValue(&vRv, 0.0);
                ReadArrayElement(vlArr, i, vRv);
                std::string pn = CallYYCScriptString2(g_fn_scr_RealmPropertyName, pRv, vRv);
                if (!pn.empty()) props.push_back(pn);
            }
            if (!props.empty()) {
                std::string joined;
                for (size_t i = 0; i < props.size(); i++) {
                    if (i > 0) joined += "; ";
                    joined += props[i];
                }
                out += " " + TrFmt(MSTR_RS_REALM_PROPS, joined);
                if (out.back() != '.') out += ".";
            }
        }
    }

    bool freeChoice = (oldAlts == -1) || (page <= 1 && altSel == 1);
    out += " ";
    out += freeChoice ? std::string(Tr(MSTR_RS_TRAVEL_FREE)) : TrFmt(MSTR_RS_TRAVEL_COST, Tr(MSTR_RES_POWER));
    std::string pwr = ReadGlobalNumericText("ppower");
    if (!pwr.empty()) out += " " + TrFmt(MSTR_YOU_HAVE_CORES, pwr + " " + std::string(Tr(MSTR_RES_POWER)));
    return out;
}

// Helper: read the raw RValue for the selected item from a paged GM array (`items` / `spells`),
// auto-detecting 0-based vs 1-based storage (slot 0 is usually a count, items live at 1..N).
static bool ReadPagedItemRValue(double instId, const char* arrName, int page, int perPage, int sel, RValue& outElem) {
    memset(&outElem, 0, sizeof(outElem));
    if (instId <= 0 || !arrName || sel < 1) return false;
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, arrName)) return false;
    RValue arr;
    if (!ReadInstanceArray(instId, arrName, arr) || arr.kind != KIND_ARRAY) return false;
    RValue e0;
    int base = (ReadArrayElement(arr, 0, e0) && RValueToDouble(e0) > 100000.0) ? 0 : 1;
    int idx = (page - 1) * perPage + (sel - 1) + base;
    if (!ReadArrayElement(arr, idx, outElem)) return false;
    return RValueToDouble(outElem) > 100000.0;
}

// Helper: resolve the selected item instance ID from an object's `items` array (paged, 1-based).
static double ReadPagedItemRef(double instId, const char* arrName, int page, int perPage, int sel) {
    RValue elem;
    if (!ReadPagedItemRValue(instId, arrName, page, perPage, sel, elem)) return -1;
    return RValueToDouble(elem);
}

// Forward check for obj_artifactbox settle state (defined after g_artboxScreen below)
static bool ArtboxIsSettling(int liveSel);

// Custom readout for obj_artifactbox (treasure chests, realm quest rewards, artifact/gem detail popup).
// CRITICAL: obj_artifactbox_Draw_64 loops k=1..itemsonpage and overwrites self.item, self.name, and
// self.quantity on EVERY iteration — so after Draw_64 finishes, self.name and self.quantity ALWAYS
// hold the LAST item on the page, NOT itemselected! We therefore resolve the exact selected item from
// self.items[(pageSelected-1)*itemsperpage + itemselected] via inv_ItemGetName / inv_ItemGetDescription,
// and only fall back to self.name/self.quantity when no items[] entry exists.
static std::string ArtifactBoxReadout(double instId) {
    static double      s_pgInst      = -1;
    static int         s_pgNum       = -1;
    static int         s_pgSel       = -1;
    static double      s_cacheBox    = -1;
    static double      s_cacheItem   = -1;
    static std::string s_cacheName;
    static std::string s_cacheDesc;
    static double      s_lastBox     = -1;
    static std::string s_lastReadout;

    if (instId != s_lastBox) {
        s_lastBox = instId;
        s_lastReadout.clear();
    }

    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemselected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 10);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 10;

    // Hold last settled readout while ListSync waits 2 frames after itemselected changes,
    // preventing LiveWatch from speaking the new item under the old "X of N" index first.
    if (ArtboxIsSettling(sel) && !s_lastReadout.empty())
        return s_lastReadout;

    auto sgetClean = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[1024];
        CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    RValue itemElem;
    double itemInst = -1;
    bool hasPagedItem = ReadPagedItemRValue(instId, "items", page, perPage, sel, itemElem);
    if (hasPagedItem) {
        itemInst = RValueToDouble(itemElem);
    }

    std::string name, desc, gemCls;
    int qty = 0, tier = 0, chg = -1, chgMax = -1;

    if (itemInst > 100000.0) {
        if (instId != s_cacheBox || itemInst != s_cacheItem) {
            s_cacheBox  = instId;
            s_cacheItem = itemInst;
            s_cacheName = CallInvItemScript(g_fn_inv_ItemGetName, itemElem);
            if (s_cacheName.empty()) s_cacheName = ResolveItemInstanceName(itemInst);
            s_cacheDesc = CallInvItemScript(g_fn_inv_ItemGetDescription, itemElem);
        }
        name = s_cacheName;
        desc = s_cacheDesc;
        if (desc.empty()) desc = sgetClean(instId, "desc");

        if (InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "quantity"))
            qty = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "quantity", 0);
        if (InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "tier"))
            tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "tier", 0);
        if (InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "spellid")) {
            gemCls = ResolveSpellGemClass(itemInst);
            chg    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "charges", -1);
            chgMax = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "charges_max", -1);
        }
    } else {
        // Fallback when items[] isn't populated yet (single-item popup)
        name = sgetClean(instId, "name");
        desc = sgetClean(instId, "desc");
        if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "quantity"))
            qty = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "quantity", 0);
    }

    if (name.empty() && desc.empty()) return std::string();

    std::string out;
    if (!name.empty()) {
        out = name;
        if (!gemCls.empty() && out.find(gemCls) == std::string::npos)
            out += ", " + gemCls;
        if (tier >= 1 && out.find("Tier") == std::string::npos)
            out += ", Tier " + std::to_string(tier);
    }
    if (qty > 1) {
        if (!out.empty()) out += ", quantity " + std::to_string(qty);
        else out = "Quantity " + std::to_string(qty);
    }
    if (chg >= 0 && chgMax > 0 && desc.find("Charges") == std::string::npos) {
        if (!out.empty()) out += ", ";
        out += "Charges: " + std::to_string(chg) + " / " + std::to_string(chgMax);
    }
    if (!desc.empty()) {
        // Avoid repeating "<name>, " when desc begins with the spell/item name.
        if (!name.empty() && desc.size() > name.size() && desc.rfind(name, 0) == 0 &&
            (desc[name.size()] == ',' || desc[name.size()] == ':')) {
            size_t pos = name.size();
            while (pos < desc.size() && (desc[pos] == ',' || desc[pos] == ':' || desc[pos] == ' ')) pos++;
            desc.erase(0, pos);
        }
        if (!desc.empty()) {
            if (!out.empty()) out += ". ";
            out += desc;
        }
    }

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId; s_pgNum = page; s_pgSel = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = "Page " + std::to_string(page) + " of " + std::to_string(pages) + ". " + out;
    }
    s_lastReadout = out;
    return out;
}

// Header for obj_itemmenu: shows .title or "Equip to <Creature>" when equipping from Creatures.
static std::string ItemMenuHeader(double instId) {
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "title")) {
        const char* t = ReadInstanceString(g_savedSelf, g_savedOther, instId, "title");
        if (t && t[0]) {
            char cleaned[256]; CleanTextForSpeech(t, cleaned, sizeof(cleaned));
            if (cleaned[0]) return std::string(cleaned);
        }
    }
    if (ReadGlobalReal("needcritselect", 0.0) > 0.0) {
        int csel = (int)ReadGlobalReal("critselected", 0.0);
        std::string cname = (csel >= 1) ? PartyCreatureName(csel) : std::string();
        if (!cname.empty()) return "Equip to " + cname;
    }
    return std::string();
}

// Forward check for obj_itemmenu settle state
static bool ItemMenuIsSettling(int liveSel);

// Custom readout for obj_itemmenu (Equip Artifact, Artifacts, Materials, Spell Gems, Field Items).
// Reads item name (from .item / .items[] via inv_ItemGetName when .str omits the name, e.g.
// Materials), plus .str (properties/description), .quant, .str2, and empty .msg.
static std::string ItemMenuReadout(double instId) {
    static double      s_pgInst      = -1;
    static int         s_pgNum       = -1;
    static int         s_pgSel       = -1;
    static double      s_lastInst    = -1;
    static std::string s_lastReadout;

    if (instId != s_lastInst) {
        s_lastInst = instId;
        s_lastReadout.clear();
    }

    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;

    if (ItemMenuIsSettling(sel) && !s_lastReadout.empty())
        return s_lastReadout;

    auto sgetClean = [&](const char* k) -> std::string {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, k);
        if (!s || !s[0]) return std::string();
        char cleaned[1024];
        CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    int count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "count", -1);
    if (count == 0) {
        std::string msg = sgetClean("msg");
        if (!msg.empty()) { s_lastReadout = msg; return msg; }
    }

    std::string str   = sgetClean("str");
    std::string quant = sgetClean("quant");
    std::string str2  = sgetClean("str2");
    std::string cmpTxt = sgetClean("txt");

    // Resolve item name from selected item ref (Materials/Nether Stones only put description in .str,
    // and Equip Artifact writes comparison to .txt while skipping .str).
    std::string itemName;
    double itemInst = -1;
    RValue itemRv; memset(&itemRv, 0, sizeof(itemRv));
    bool hasItemRv = ReadPagedItemRValue(instId, "items", page, perPage, sel, itemRv);
    if (!hasItemRv && InstanceVarExists(g_savedSelf, g_savedOther, instId, "item")) {
        RValue args[2]; RefString kref;
        MakeRealRValue(&args[0], instId);
        MakeStringRValue(&args[1], &kref, "item");
        g_fn_variable_instance_get(itemRv, g_savedSelf, g_savedOther, 2, args);
        hasItemRv = (RValueToDouble(itemRv) > 100000.0);
    }
    if (hasItemRv) {
        itemInst = RValueToDouble(itemRv);
        itemName = CallInvItemScript(g_fn_inv_ItemGetName, itemRv);
        if (itemName.empty()) itemName = ResolveItemInstanceName(itemInst);
        if (!itemName.empty() && InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "spellid")) {
            std::string gc = ResolveSpellGemClass(itemInst);
            if (!gc.empty() && itemName.find(gc) == std::string::npos) itemName += ", " + gc;
        }
    }

    std::string out;
    if (hasItemRv && IsArtifactInstance(itemInst)) {
        // Always include live tier + stats/slots (inv_ArtifactStatString) for Artifacts view and
        // Equip Artifact (where obj_itemmenu_Draw_64 writes comparison to .txt and skips .str).
        std::string hdr = !itemName.empty() ? itemName : str;
        int tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "tier", 0);
        if (tier >= 1 && hdr.find(Tr(MSTR_TIER_WORD)) == std::string::npos &&
            hdr.find("Tier") == std::string::npos) {
            hdr += ", " + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
        }
        std::string stats = ReadArtifactStatsText(itemInst);
        std::string owner = ReadArtifactOwnerText(itemInst);
        if (!str.empty() && !stats.empty() && str.find(stats) != std::string::npos) {
            out = str;
            if (!itemName.empty() && out.find(itemName) == std::string::npos)
                out = itemName + ". " + out;
            out = FormatArtifactReadout(out, "", owner);
        } else {
            out = FormatArtifactReadout(hdr, stats, owner);
        }
        if (!cmpTxt.empty() && out.find(cmpTxt) == std::string::npos) {
            out = FormatArtifactReadout(out, "", cmpTxt);
        }
    } else if (!itemName.empty() && (str.empty() || str.find(itemName) == std::string::npos)) {
        out = itemName;
        if (!str.empty()) out += ". " + str;
    } else {
        out = str;
    }
    if (out.empty()) return std::string();

    if (!quant.empty() && out.find(quant) == std::string::npos) { out += ", "; out += quant; }
    if (!str2.empty()  && out.find(str2)  == std::string::npos) { out += ". "; out += str2; }

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId;
            s_pgNum  = page;
            s_pgSel  = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = "Page " + std::to_string(page) + " of " + std::to_string(pages) + ". " + out;
    }
    s_lastReadout = out;
    return out;
}

// --- Blacksmith Upgrade / Socket / Unsocket (obj_bsupgrade) ----------------
// Multi-stage screen:
//   stage 0: select Artifact (itemSelected / itemsonpage, .str + .equipped + .cost)
//   stage 1: select Slot     (slotSelected / .slots array)
//   stage 2: select Material/Gem/Stone (itemSelected2/3/4 / itemsonpage2/3/4)
static nav::Screen g_bsupgradeScreen;
static int g_bsuLastStage = -1;
static int g_bsuSyncedSel = -999;
static int g_bsuRawSel    = -999;
static int g_bsuSettle    = 0;
static std::string g_bsuLastReadout;
static double g_bsuOpenInst = -1;
static int g_bsuOpenFrame   = 0;
static std::string g_bsuLastBrim;
static int g_bsuBrimChangeFrame  = -999;
static int g_bsuStageChangeFrame = -999;

static double BsuInstId() {
    if (!g_navEnabled || g_objIdx_bsupgrade < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_bsupgrade);
}

static bool NavOwnsBsUpgrade() {
    double id = BsuInstId();
    if (id <= 0) { g_bsuOpenInst = -1; g_bsuOpenFrame = 0; return false; }
    if (InstanceVarExists(g_savedSelf, g_savedOther, id, "showme") &&
        ReadInstanceReal(g_savedSelf, g_savedOther, id, "showme", 1) <= 0) {
        g_bsuOpenInst = -1; g_bsuOpenFrame = 0;
        return false;
    }
    if (id != g_bsuOpenInst) { g_bsuOpenInst = id; g_bsuOpenFrame = g_frameCount; }
    // Wait 3 frames (~50ms) on initial open so Step_0 (.str) and Draw_64 (.cost) both settle
    // before the screen pushes and announces (prevents Create_0's default cost=1000 from speaking).
    if (g_frameCount - g_bsuOpenFrame < 3) return false;
    return true;
}

static int BsuSlotCount(double instId) {
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, "slots")) return 0;
    RValue arr;
    if (!ReadInstanceArray(instId, "slots", arr) || arr.kind != KIND_ARRAY) return 0;
    RValue e0;
    if (ReadArrayElement(arr, 0, e0) && e0.kind != KIND_STRING) {
        int c = (int)RValueToDouble(e0);
        if (c > 0 && c <= 20) return c;
    }
    int n = 0;
    for (int i = 1; i <= 15; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el)) break;
        if (el.kind == KIND_STRING) {
            const char* s = RValueToString(el);
            if (s && s[0]) n = i;
        } else if (el.kind == KIND_REAL || el.kind == KIND_INT32) {
            if (RValueToDouble(el) >= 0) n = i;
        }
    }
    return n > 0 ? n : 1;
}

// Which stage-2 list suffix ("2"=mats, "3"=gems, "4"=stones) is active.
static int BsuStage2Kind(double instId) {
    if ((int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage2", 0) > 0) return 2;
    if ((int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage3", 0) > 0) return 3;
    if ((int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage4", 0) > 0) return 4;
    return 2;
}

static double BsuSelectedArtifact(double instId) {
    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;
    double artInst = ReadPagedItemRef(instId, "arts", page, perPage, sel);
    if (artInst > 100000.0) return artInst;
    artInst = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "art", -1);
    return (artInst > 100000.0) ? artInst : -1.0;
}

static std::string BsuReadout(double instId, int stage) {
    // Check live selection against syncedSel within the same stage so arrowing settles cleanly.
    int liveSel = 1;
    if (stage == 0) liveSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", 1);
    else if (stage == 1) liveSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "slotSelected", 1);
    else {
        int k = BsuStage2Kind(instId);
        const char* sv = (k == 2) ? "itemSelected2" : (k == 3) ? "itemSelected3" : "itemSelected4";
        liveSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, sv, 1);
    }
    if (stage == g_bsuLastStage && g_bsuSyncedSel > 0 && liveSel != g_bsuSyncedSel && !g_bsuLastReadout.empty())
        return g_bsuLastReadout;

    int mode = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0);

    // Wait 2 frames after Brimstone changes on Upgrade stage 0 (pressing E to upgrade an artifact)
    // so global.brimstone, tier, stats, and cost settle together before LiveWatch speaks once.
    std::string curBrim = ReadGlobalNumericText("brimstone");
    if (!g_bsuLastBrim.empty() && curBrim != g_bsuLastBrim) {
        g_bsuLastBrim = curBrim;
        g_bsuBrimChangeFrame = g_frameCount;
    } else if (g_bsuLastBrim.empty()) {
        g_bsuLastBrim = curBrim;
    }
    if (stage == 0 && mode == 2 && g_frameCount - g_bsuBrimChangeFrame < 2 && !g_bsuLastReadout.empty())
        return g_bsuLastReadout;

    auto sgetClean = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[1024];
        CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    auto readLiveCostNum = [&]() -> long long {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, "cost")) return 0;
        RValue getArgs[2];
        MakeRealRValue(&getArgs[0], instId);
        RefString ref; MakeStringRValue(&getArgs[1], &ref, "cost");
        RValue val; memset(&val, 0, sizeof(val));
        g_fn_variable_instance_get(val, g_savedSelf, g_savedOther, 2, getArgs);
        if (val.kind == KIND_STRING) {
            const char* s = RValueToString(val);
            return (s && s[0]) ? strtoll(s, NULL, 10) : 0;
        }
        return (long long)RValueToDouble(val);
    };
    auto trimTrailingPunct = [](std::string& s) {
        while (!s.empty() && (s.back() == ',' || s.back() == '.' || s.back() == ' '))
            s.pop_back();
    };
    auto appendBrimstoneAmount = [&](std::string& out, long long costVal) {
        if (costVal <= 0) return;
        trimTrailingPunct(out);
        std::string brim = ReadGlobalNumericText("brimstone");
        out += ". " + TrFmt(MSTR_COST_RES, std::to_string(costVal), Tr(MSTR_RES_BRIMSTONE));
        if (!brim.empty()) out += TrFmt(MSTR_YOU_HAVE_COMMA, brim);
    };

    if (stage == 1) {
        int ssel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "slotSelected", 1);
        if (ssel < 1) ssel = 1;
        // Read live slot text directly from inv_ArtifactStatString(art) so returning from Stage 2
        // after socketing or entering Stage 1 immediately reflects the real slot (no Draw_64 lag).
        std::string slotTxt;
        double artInst = BsuSelectedArtifact(instId);
        if (artInst > 100000.0 && g_fn_inv_ArtifactStatString) {
            RValue artRv; MakeRealRValue(&artRv, artInst);
            std::string rawStats = CallInvItemScriptRaw(g_fn_inv_ArtifactStatString, artRv);
            std::string rawLine = ExtractNthArtifactSlotLine(rawStats, ssel);
            if (!rawLine.empty()) {
                char cleaned[512];
                CleanTextForSpeech(rawLine.c_str(), cleaned, sizeof(cleaned));
                slotTxt = cleaned;
            }
        }
        if (slotTxt.empty()) {
            slotTxt = ReadPagedArrayEntry(instId, "slots", 1, 20, ssel);
        }
        if (g_debugMode) {
            static int s_lastDbgSlot = -999;
            if (ssel != s_lastDbgSlot) {
                s_lastDbgSlot = ssel;
                DebugLog("[BSU] stage=1 mode=%d slotSel=%d slotTxt=\"%s\" str=\"%.80s\"",
                    mode, ssel, slotTxt.c_str(), sgetClean(instId, "str").c_str());
            }
        }
        std::string out;
        if (!slotTxt.empty()) {
            out = slotTxt;
        } else {
            std::string str = sgetClean(instId, "str");
            out = TrFmt(MSTR_SLOT_NUM, std::to_string(ssel));
            if (!str.empty()) { out += ". "; out += str; }
        }
        bool isEmpty = IsArtifactSlotEmptyText(slotTxt, ReadArtifactEmptySlotLabels());
        if (mode == 0) {
            // Socket: show exact Brimstone cost on empty slots (Draw_64 never updates .cost in stage 1,
            // and leaves stale .cost after returning from stage 2 onto a filled slot).
            if (isEmpty) appendBrimstoneAmount(out, BlacksmithSocketSlotCost(ssel));
        } else if (mode == 1) {
            // Unsocket: Draw_64 hardcodes "1000" in L_UNSOCKET_COST without setting self.cost.
            appendBrimstoneAmount(out, BlacksmithUnsocketSlotCost(ssel, isEmpty));
        }
        g_bsuLastReadout = out;
        return out;
    }

    if (stage >= 2) {
        int k = BsuStage2Kind(instId);
        const char* selVar  = (k == 2) ? "itemSelected2" : (k == 3) ? "itemSelected3" : "itemSelected4";
        const char* pageVar = (k == 2) ? "pageSelected2" : (k == 3) ? "pageSelected3" : "pageSelected4";
        const char* arrVar  = (k == 2) ? "mats"          : (k == 3) ? "gems"          : "stones";
        int sel  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, selVar, 1);
        int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, pageVar, 1);
        int ssel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "slotSelected", 1);
        if (page < 1) page = 1;
        std::string str = sgetClean(instId, "str");
        std::string entry = ReadPagedArrayEntry(instId, arrVar, page, 18, sel);
        double itemRef = ReadPagedItemRef(instId, arrVar, page, 18, sel);
        if (entry.empty() && itemRef > 0) entry = ResolveItemInstanceName(itemRef);
        int qty = (itemRef > 0 && InstanceVarExists(g_savedSelf, g_savedOther, itemRef, "quantity"))
                  ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemRef, "quantity", 0) : 0;
        if (g_debugMode) {
            static int s_lastDbg2 = -999;
            if (sel != s_lastDbg2) {
                s_lastDbg2 = sel;
                DebugLog("[BSU] stage=%d k=%d sel=%d slotSel=%d entry=\"%s\" qty=%d str=\"%.80s\"",
                    stage, k, sel, ssel, entry.c_str(), qty, str.c_str());
            }
        }
        // Speak name + quantity + Brimstone cost FIRST (before the long material description)
        // so the player always hears the socketing cost immediately.
        std::string out = !entry.empty() ? entry : TrFmt(MSTR_MATERIAL_NUM, std::to_string(sel));
        if (qty > 0 && out.find("Owned") == std::string::npos &&
            out.find(Tr(MSTR_WORD_OWNED)) == std::string::npos)
            out += ", " + TrFmt(MSTR_QUANTITY_LBL, std::to_string(qty));

        long long stage2Cost = readLiveCostNum();
        if (stage2Cost <= 0 || (k != 4 && BlacksmithSocketSlotCost(ssel) > 0)) {
            int fixedCost = BlacksmithSocketSlotCost(ssel);
            if (fixedCost > 0) stage2Cost = fixedCost;
        }
        appendBrimstoneAmount(out, stage2Cost);

        if (itemRef > 0 && g_fn_inv_ItemGetDescription) {
            RValue refRv; MakeRealRValue(&refRv, itemRef);
            std::string desc = CallInvItemScript(g_fn_inv_ItemGetDescription, refRv);
            if (!desc.empty()) {
                // Drop a leading repeat of the item name ("Red Amber. Socket ...").
                if (!entry.empty() && desc.rfind(entry, 0) == 0) {
                    size_t p = entry.size();
                    while (p < desc.size() && (desc[p] == '.' || desc[p] == ',' || desc[p] == ':' || desc[p] == ' ')) p++;
                    desc.erase(0, p);
                }
                if (!desc.empty()) {
                    trimTrailingPunct(out);
                    out += ". " + desc;
                }
            }
        }
        g_bsuLastReadout = out;
        return out;
    }

    // stage == 0: Artifact selection (Upgrade, Socket, Unsocket)
    // Read live artifact name, tier, stats/slots, and owner directly from the selected artifact
    // so players hear what's inside the artifact (e.g. "Sword, Tier 3. 12% Attack, (Empty Stat Slot)")
    // before upgrading or socketing, with zero Draw_64 lag.
    double artInst = BsuSelectedArtifact(instId);
    std::string hdr;
    int artTier = 0;
    bool artAwakened = false;
    if (artInst > 100000.0) {
        RValue artRv; MakeRealRValue(&artRv, artInst);
        std::string aname = CallInvItemScript(g_fn_inv_ItemGetName, artRv);
        if (aname.empty()) aname = sgetClean(artInst, "nickname");
        artTier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
        artAwakened = ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "awakened", 0.0) > 0.0;
        if (!aname.empty()) {
            hdr = aname;
            if (artTier >= 1) hdr += ", " + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(artTier);
        }
    }
    if (hdr.empty()) hdr = sgetClean(instId, "str");
    if (hdr.empty()) return std::string();

    std::string stats = (artInst > 100000.0) ? ReadArtifactStatsText(artInst) : std::string();
    std::string eq = (artInst > 100000.0) ? ReadArtifactOwnerText(artInst) : std::string();
    if (eq.empty()) eq = sgetClean(instId, "equipped");

    std::string out = FormatArtifactReadout(hdr, stats, eq);
    if (mode == 2) {
        long long upgCost = (artInst > 100000.0)
            ? (long long)BlacksmithUpgradeCost(artTier, artAwakened)
            : readLiveCostNum();
        appendBrimstoneAmount(out, upgCost);
    }
    g_bsuLastReadout = out;
    return out;
}

static void BsuBuild(graph::GraphBuilder& b) {
    double instId = BsuInstId();
    if (instId <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0);
    int mode  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0);
    std::string ctx = (stage == 1) ? std::string(Tr(MSTR_SCR_SELECT_SLOT))
                    : (stage >= 2) ? std::string(Tr(MSTR_SCR_SELECT_MAT))
                    : (mode == 2)  ? std::string(Tr(MSTR_SCR_UPG_ART))
                    : (mode == 1)  ? std::string(Tr(MSTR_SCR_UNSOCK_ART))
                                   : std::string(Tr(MSTR_SCR_SOCK_ART));
    // Include owned Brimstone in the heading when items don't carry a per-item cost line
    // (Socket/Unsocket stage 0 & stage 1). On Upgrade stage 0 and Socket stage 2, every item
    // already announces "Cost: X Brimstone, you have Y".
    bool headingShowsBrim = (stage == 0 && mode != 2) || (stage == 1);
    if (headingShowsBrim) {
        std::string brim = ReadGlobalNumericText("brimstone");
        if (!brim.empty()) ctx += TrFmt(MSTR_YOU_HAVE_RES_C, brim, Tr(MSTR_RES_BRIMSTONE));
    }
    int count = 1;
    if (stage == 0) {
        count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 1);
    } else if (stage == 1) {
        count = BsuSlotCount(instId);
    } else {
        int k = BsuStage2Kind(instId);
        const char* cntVar = (k == 2) ? "itemsonpage2" : (k == 3) ? "itemsonpage3" : "itemsonpage4";
        count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, cntVar, 1);
    }
    if (count < 1) count = 1;

    b.PushContext(ctx);
    for (int i = 1; i <= count; i++) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [stage]() -> std::string {
                double id = BsuInstId();
                return (id > 0) ? BsuReadout(id, stage) : std::string();
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("bsu:" + std::to_string(stage) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void BsuSync(bool immediate) {
    if (!g_navigator) return;
    double instId = BsuInstId();
    if (instId <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0);
    bool stageChanged = (stage != g_bsuLastStage);
    if (stageChanged) {
        g_bsuLastStage = stage;
        g_bsuSyncedSel = -999;
        g_bsuRawSel    = -999;
        g_bsuSettle    = 0;
        g_bsuStageChangeFrame = g_frameCount;
        g_bsuLastReadout.clear();
        if (g_debugMode) DebugLog("[BSU] stage changed -> %d", stage);
    }
    int sel = 1, count = 1;
    if (stage == 0) {
        sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", 1);
        count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 1);
    } else if (stage == 1) {
        sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "slotSelected", 1);
        count = BsuSlotCount(instId);
    } else {
        int k = BsuStage2Kind(instId);
        const char* selVar = (k == 2) ? "itemSelected2" : (k == 3) ? "itemSelected3" : "itemSelected4";
        const char* cntVar = (k == 2) ? "itemsonpage2"  : (k == 3) ? "itemsonpage3"  : "itemsonpage4";
        sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, selVar, 1);
        count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, cntVar, 1);
    }
    if (count < 1) count = 1;
    if (sel < 1) sel = 1;
    if (sel > count) sel = count;
    if (!immediate && !stageChanged) {
        if (sel != g_bsuRawSel) { g_bsuRawSel = sel; g_bsuSettle = 0; }
        if (sel == g_bsuSyncedSel) return;
        if (++g_bsuSettle < 3) return;   // wait 3 frames (~50ms) when scrolling within a stage
    }
    g_bsuRawSel = sel;
    g_bsuSyncedSel = sel;
    g_navigator->SyncToStructural(
        graph::ControlId::Structural("bsu:" + std::to_string(stage) + ":" + std::to_string(sel)));
}

static void RegisterBsUpgradeScreen(nav::ScreenManager& mgr) {
    g_bsupgradeScreen.ScreenName = "";
    g_bsupgradeScreen.Layer      = 15;
    g_bsupgradeScreen.LiveWatch  = true;
    g_bsupgradeScreen.IsActive   = []() -> bool { return NavOwnsBsUpgrade(); };
    g_bsupgradeScreen.Build      = BsuBuild;
    g_bsupgradeScreen.OnPush     = []() { g_bsuLastStage = -1; g_bsuSyncedSel = -999; g_bsuRawSel = -999; g_bsuSettle = 0; g_bsuLastReadout.clear(); g_bsuLastBrim.clear(); g_bsuBrimChangeFrame = -999; g_bsuStageChangeFrame = -999; };
    g_bsupgradeScreen.OnFocus    = []() { BsuSync(true); };
    g_bsupgradeScreen.OnUpdate   = []() { BsuSync(false); };
    mgr.Register(&g_bsupgradeScreen);
}

// --- View Artifact popup (obj_artifactview) --------------------------------
// Opened from Creature -> View/Unequip Artifact -> View Artifact. Draws self.art's
// name + inv_ArtifactStatString(self.art); dismissed with E or Q.
static nav::Screen g_artifactViewScreen;

static double ArtifactViewInstId() {
    if (!g_navEnabled || g_objIdx_artifactview < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_artifactview);
}

static std::string ArtifactViewReadout(double instId) {
    double artInst = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "art", -1.0);
    if (artInst <= 100000.0) return std::string();
    RValue artRv; MakeRealRValue(&artRv, artInst);
    std::string name = CallInvItemScript(g_fn_inv_ItemGetName, artRv);
    if (name.empty()) name = ResolveItemInstanceName(artInst);
    int tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
    std::string hdr = !name.empty() ? name : std::string(Tr(MSTR_WORD_ARTIFACT));
    if (tier >= 1) hdr += ", " + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
    std::string stats = ReadArtifactStatsText(artInst);
    std::string owner = ReadArtifactOwnerText(artInst);
    return FormatArtifactReadout(hdr, stats, owner);
}

static void RegisterArtifactViewScreen(nav::ScreenManager& mgr) {
    g_artifactViewScreen.ScreenName = "";
    g_artifactViewScreen.Layer      = 20;
    g_artifactViewScreen.LiveWatch  = true;
    g_artifactViewScreen.IsActive   = []() -> bool {
        double id = ArtifactViewInstId();
        return id > 0 && ReadInstanceReal(g_savedSelf, g_savedOther, id, "art", -1.0) > 100000.0;
    };
    g_artifactViewScreen.Build      = [](graph::GraphBuilder& b) {
        double id = ArtifactViewInstId();
        if (id <= 0) return;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            []() -> std::string {
                double cur = ArtifactViewInstId();
                return (cur > 0) ? ArtifactViewReadout(cur) : std::string();
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("artview:1"), vt);
    };
    g_artifactViewScreen.OnFocus    = []() {
        if (g_navigator) g_navigator->SyncToStructural(graph::ControlId::Structural("artview:1"));
    };
    mgr.Register(&g_artifactViewScreen);
}

// --- Manage Spell Gems (obj_equipspellgems) --------------------------------
// stage 0: creature's Spell Gem slots (menuSelected 1..spellsonpage, .spells[idx] = -1 or obj_spellgem ref)
// stage > 0: action submenu on selected slot (menuSelected2 / menuText2)
static nav::Screen g_equipGemsScreen;
static int g_egLastStage = -1;
static int g_egSyncedSel = -999;
static int g_egRawSel    = -999;
static int g_egSettle    = 0;
static std::string g_egLastReadout;
static double g_egOpenInst  = -1;
static int    g_egOpenFrame = 0;

static double EgInstId() {
    if (!g_navEnabled || g_objIdx_equipspellgems < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_equipspellgems);
}

static bool NavOwnsEquipGems() {
    double id = EgInstId();
    if (id <= 0) { g_egOpenInst = -1; g_egOpenFrame = 0; return false; }
    if (InstanceVarExists(g_savedSelf, g_savedOther, id, "showme") &&
        ReadInstanceReal(g_savedSelf, g_savedOther, id, "showme", 1) <= 0) {
        g_egOpenInst = -1; g_egOpenFrame = 0;
        return false;
    }
    if (id != g_egOpenInst) { g_egOpenInst = id; g_egOpenFrame = g_frameCount; }
    // Wait 2 frames for Draw_64 to populate .str and spellsonpage before claiming (kills frame-0 double-read).
    if (g_frameCount - g_egOpenFrame < 2) return false;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0);
    if (stage == 0 && (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "spellsonpage", 0) <= 0)
        return false;
    return true;
}

static int EgSubmenuCount(double instId) {
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, "menuText2")) return 0;
    RValue arr;
    if (!ReadInstanceArray(instId, "menuText2", arr) || arr.kind != KIND_ARRAY) return 0;
    RValue e0;
    // Empty string "" at slot 0 (e.g. obj_codex.chaps[0], obj_bsupgrade.slots[0]) is 1-based padding,
    // NOT a real 0-based entry — require a non-empty string at slot 0 to treat the array as 0-based.
    const char* s0 = (ReadArrayElement(arr, 0, e0) && e0.kind == KIND_STRING) ? RValueToString(e0) : nullptr;
    int base = (s0 && s0[0]) ? 0 : 1;
    int count = 0;
    for (int i = base; i < base + 12; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el) || el.kind != KIND_STRING) break;
        const char* s = RValueToString(el);
        if (!s || !s[0]) break;
        count++;
    }
    return count;
}

static std::string EgReadout(double instId, int stage) {
    // Hold the last settled readout during the 2-frame settle window so LiveWatch never speaks
    // the new slot's content while focus is still on the previous slot number.
    int liveSel = (stage > 0)
        ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected2", 1)
        : (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    if (g_egSyncedSel > 0 && liveSel != g_egSyncedSel && !g_egLastReadout.empty())
        return g_egLastReadout;

    if (stage > 0) {
        int sel2 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected2", 1);
        std::string opt = ReadPagedArrayEntry(instId, "menuText2", 1, 20, sel2);
        std::string out = !opt.empty() ? opt : TrFmt(MSTR_OPTION_NUM, std::to_string(sel2));
        g_egLastReadout = out;
        return out;
    }

    static double s_pgInst = -1;
    static int    s_pgNum  = -1;
    static int    s_pgSel  = -1;

    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsperpage", 18);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;

    double gemInst = ReadPagedItemRef(instId, "spells", page, perPage, sel);
    std::string out;
    if (gemInst <= 0) {
        out = Tr(MSTR_EMPTY_SLOT);
    } else {
        std::string nm = ResolveItemInstanceName(gemInst);
        std::string gc = ResolveSpellGemClass(gemInst);
        out = !nm.empty() ? nm : std::string(Tr(MSTR_SPELL_GEM_WORD));
        if (!gc.empty()) out += ", " + gc;
        int chg  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "charges", -1);
        int chgM = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "charges_max", -1);
        if (chg >= 0 && chgM > 0)
            out += ", " + std::string(Tr(MSTR_WORD_CHARGES)) + ": " + TrPosOf(chg, chgM);
        int tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "tier", 0);
        if (tier >= 1)
            out += ", " + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
        if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "str")) {
            const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, "str");
            if (s && s[0]) {
                char cleaned[1024]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
                if (cleaned[0]) {
                    std::string desc(cleaned);
                    if (!nm.empty() && desc.find(nm) != std::string::npos && desc.size() > out.size()) out = desc;
                    else if (out.find(desc) == std::string::npos) { out += ". "; out += desc; }
                }
            }
        }
    }

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId; s_pgNum = page; s_pgSel = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = TrPageOf(page, pages) + ". " + out;
    }
    g_egLastReadout = out;
    return out;
}

static void EgBuild(graph::GraphBuilder& b) {
    double instId = EgInstId();
    if (instId <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0);
    int count = (stage > 0)
        ? EgSubmenuCount(instId)
        : (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsonpage", 1);
    if (count < 1) count = 1;

    b.PushContext(stage > 0 ? Tr(MSTR_SCR_SLOT_ACTIONS) : Tr(MSTR_SCR_GEM_SLOTS));
    for (int i = 1; i <= count; i++) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [stage]() -> std::string {
                double id = EgInstId();
                return (id > 0) ? EgReadout(id, stage) : std::string();
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("eg:" + std::to_string(stage) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void EgSync(bool immediate) {
    if (!g_navigator) return;
    double instId = EgInstId();
    if (instId <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0);
    if (stage != g_egLastStage) {
        g_egLastStage = stage;
        g_egSyncedSel = -999;
        g_egRawSel    = -999;
        g_egSettle    = 0;
    }
    int sel   = (stage > 0)
        ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected2", 1)
        : (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int count = (stage > 0)
        ? EgSubmenuCount(instId)
        : (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsonpage", 1);
    if (count < 1) count = 1;
    if (sel < 1) sel = 1;
    if (sel > count) sel = count;
    if (!immediate) {
        if (sel != g_egRawSel) { g_egRawSel = sel; g_egSettle = 0; }
        if (sel == g_egSyncedSel) return;
        if (++g_egSettle < 2) return;
    }
    g_egRawSel = sel;
    g_egSyncedSel = sel;
    g_navigator->SyncToStructural(
        graph::ControlId::Structural("eg:" + std::to_string(stage) + ":" + std::to_string(sel)));
}

static void RegisterEquipGemsScreen(nav::ScreenManager& mgr) {
    g_equipGemsScreen.ScreenName = "";
    g_equipGemsScreen.Layer      = 15;
    g_equipGemsScreen.LiveWatch  = true;
    g_equipGemsScreen.IsActive   = []() -> bool { return NavOwnsEquipGems(); };
    g_equipGemsScreen.Build      = EgBuild;
    g_equipGemsScreen.OnPush     = []() { g_egLastStage = -1; g_egSyncedSel = -999; g_egRawSel = -999; g_egSettle = 0; g_egLastReadout.clear(); };
    g_equipGemsScreen.OnFocus    = []() { EgSync(true); };
    g_equipGemsScreen.OnUpdate   = []() { EgSync(false); };
    mgr.Register(&g_equipGemsScreen);
}

// --- Creature Sheet & Traits (obj_critsheet) -------------------------------
// Opened from Creatures -> Creature Sheet (page 1) and Creatures -> Traits (page 2).
// Left/Right flips pages (Stats vs Traits vs extra pages); Up/Down switches party creatures.
static std::string CritSheetReadout(double instId) {
    double critInst = -1;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "crit")) {
        double d = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "crit", -1);
        if (d > 100000.0) critInst = d;
    }
    if (critInst <= 0 && InstanceVarExists(g_savedSelf, g_savedOther, instId, "cur")) {
        double d = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "cur", -1);
        if (d > 100000.0) critInst = d;
    }
    if (critInst <= 0) {
        int csel = (int)ReadGlobalReal("critselected", 0.0);
        if (csel >= 1) critInst = PartyCreatureInst(csel);
    }
    if (critInst <= 0) return std::string();

    auto sget = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[512]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    std::string name = sget(critInst, "nickname");
    std::string baseName = sget(critInst, "name");
    if (name.empty()) name = baseName;
    else if (!baseName.empty() && name != baseName) name += " (" + baseName + ")";
    if (name.empty()) name = "Creature";

    int page  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1);
    int pages = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    if (page < 1) page = 1;

    std::string out = name;

    if (page == 2) {
        // Traits view
        out += ", Traits.";
        int pid1 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive", -1);
        int pid2 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive2", -1);
        int pidArt = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "artifactability", -1);
        if (pidArt <= 0) {
            double artInst = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "item", -1);
            if (artInst > 100000.0)
                pidArt = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "trait", -1);
        }
        bool anyTrait = false;
        auto appendTrait = [&](const char* label, int pid) {
            std::string tn, td;
            if (ReadPassiveById(pid, tn, td)) {
                anyTrait = true;
                out += " ";
                out += label;
                out += ": ";
                if (!tn.empty()) out += tn;
                if (!td.empty()) {
                    if (!tn.empty()) out += ": ";
                    out += td;
                }
                if (out.back() != '.') out += ".";
            }
        };
        appendTrait("Innate Trait", pid1);
        appendTrait("Fused Trait", pid2);
        appendTrait("Artifact Trait", pidArt);
        if (!anyTrait) out += " No traits.";
    } else {
        // Page 1 (Stats / Creature Sheet) or other pages
        int lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "lvl", -1);
        if (lvl < 0) lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "lvl", -1);
        if (lvl >= 1) out += ", Level " + std::to_string(lvl);

        std::string cls = sget(critInst, "class");
        if (!cls.empty()) { out += ", "; out += cls; }
        std::string persText = ReadCreaturePersonalityText(critInst);
        if (!persText.empty()) { out += ". "; out += persText; }

        int hp  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hpmax", -1);
        int atk = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "attack", -1);
        int intel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "intelligence", -1);
        int def = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "defense", -1);
        int spd = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "realspeed", -1);
        if (spd < 0) spd = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "speed", -1);

        if (hp >= 0 || atk >= 0) {
            out += ".";
            if (hp >= 0)    out += " Health " + std::to_string(hp);
            if (atk >= 0)   out += ", Attack " + std::to_string(atk);
            if (intel >= 0) out += ", Intelligence " + std::to_string(intel);
            if (def >= 0)   out += ", Defense " + std::to_string(def);
            if (spd >= 0)   out += ", Speed " + std::to_string(spd);
            out += ".";
        }

        double artInst = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "item", -1);
        if (artInst > 100000.0) {
            std::string aname = ResolveItemInstanceName(artInst);
            int atier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
            if (!aname.empty()) {
                out += " Artifact: " + aname;
                if (atier >= 1) out += ", Tier " + std::to_string(atier);
                out += ".";
            }
        }
        // Also include Innate Trait name briefly on page 1 so player gets a quick summary
        int pid1 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive", -1);
        std::string tn, td;
        if (ReadPassiveById(pid1, tn, td) && !tn.empty()) {
            out += " Trait: " + tn + ".";
        }
    }

    if (pages > 1)
        out += " Page " + std::to_string(page) + " of " + std::to_string(pages) + ".";
    return out;
}

static ListScreenDesc g_critSheetScreen = { "",           &g_objIdx_critsheet,     "csht",  15, true,  nullptr,  nullptr, CritSheetReadout };

// Artifact / spell-gem / material reward & detail popup (obj_artifactbox): reads name, quantity, tier, and .desc.
static ListScreenDesc g_artboxScreen    = { "",           &g_objIdx_artifactbox,   "abox",  20, true,  nullptr,  "itemsonpage", ArtifactBoxReadout };
static bool ArtboxIsSettling(int liveSel) { return g_artboxScreen.syncedSel > 0 && liveSel != g_artboxScreen.syncedSel; }
// Inventory & Equip menus (obj_itemmenu): layer 18 (above obj_equipspellgems's 15 when equipping a gem).
static ListScreenDesc g_itemMenuScreen  = { "",           &g_objIdx_itemmenu,      "imenu", 18, true,  nullptr,  "itemsonpage", ItemMenuReadout, ItemMenuHeader };
static bool ItemMenuIsSettling(int liveSel) { return g_itemMenuScreen.syncedSel > 0 && liveSel != g_itemMenuScreen.syncedSel; }
// Blacksmith Forge (obj_bsforge): menuText = artifact types (strings), .rstr = the type's description.
static ListScreenDesc g_forgeScreen     = { "",           &g_objIdx_bsforge,       "forge", 15, false, "rstr",   nullptr,       nullptr,  ForgeHeader };

// --- Battle Spell Book (obj_battlespellbook) -------------------------------
// Bespoke kernel screen fixing three realm-test issues:
//  1. Frame-0 race: obj_battlespellbook_Create_0 does not set .str (Draw_64 sets it), so we
//     wait 2 frames before focusing (while NavOwnsObject immediately blocks legacy B-scan from
//     reading ".spells" as "50") and fall back to reading the gem ref directly if .str is empty.
//  2. Non-interrupting prompt: A2 queues "Select a spell..." while obj_battlespellbook is alive
//     so it never cuts off the spell readout on entry.
//  3. Single-spell creatures (spellsonpage == 1): announces ", 1 of 1" on entry AND re-reads
//     the spell whenever the user presses Up/Down/Left/Right (or W/S/A/D), since menuSelected
//     cannot change when only 1 spell exists.
static nav::Screen g_battleSpellScreen;
static double      g_sbOpenInst    = -1;
static int         g_sbOpenFrame   = 0;
static int         g_sbSyncedSel   = -999;
static int         g_sbRawSel      = -999;
static int         g_sbSettle      = 0;
static std::string g_sbLastReadout;
static bool        g_sbPrevNavDown = false;

static double SpellBookInstId() {
    if (!g_navEnabled || g_objIdx_battlespellbook < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_battlespellbook);
}

static bool SpellBookHasData(double instId) {
    if (instId <= 0) return false;
    if (!ListDesc(instId, "str").empty()) return true;
    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsperpage", 11);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 11;
    RValue el;
    return ReadPagedItemRValue(instId, "spells", page, perPage, sel, el);
}

static bool NavOwnsSpellBook() {
    double id = SpellBookInstId();
    if (id <= 0) { g_sbOpenInst = -1; return false; }
    if (id != g_sbOpenInst) {
        g_sbOpenInst  = id;
        g_sbOpenFrame = g_frameCount;
    }
    // Wait for Draw_64 to populate .str cleanly (up to 4 frames before allowing fallback readout),
    // eliminating the frame-2 fallback -> frame-3 full .str double-speak on entry.
    int age = g_frameCount - g_sbOpenFrame;
    if (age < 2) return false;
    if (!ListDesc(id, "str").empty()) return true;
    if (age < 4) return false;
    return SpellBookHasData(id);
}

static int SpellBookCount(double instId) {
    int n = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsonpage", 0);
    if (n >= 1) return n;
    // Fallback: count entries on current page in .spells if spellsonpage hasn't been set yet
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsperpage", 11);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 11;
    int cnt = 0;
    for (int k = 1; k <= perPage; k++) {
        RValue el;
        if (ReadPagedItemRValue(instId, "spells", page, perPage, k, el)) cnt++;
        else break;
    }
    return cnt > 0 ? cnt : 1;
}

static std::string SpellBookReadout(double instId) {
    static double s_lastInst = -1;
    static double s_pgInst   = -1;
    static int    s_pgNum    = -1;
    static int    s_pgSel    = -1;

    if (instId != s_lastInst) {
        s_lastInst = instId;
        g_sbLastReadout.clear();
    }

    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsperpage", 11);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 11;

    // Hold last settled readout while waiting for SpellBookSync to move focus after an arrow press
    // (Build runs BEFORE OnUpdate in Navigator::Tick, so compare live `sel` against `g_sbSyncedSel`).
    if (g_sbSyncedSel > 0 && sel != g_sbSyncedSel && !g_sbLastReadout.empty())
        return g_sbLastReadout;

    std::string out = ListDesc(instId, "str");
    if (out.empty()) {
        // Fallback: build directly from the selected spell gem ref
        RValue gemElem;
        if (ReadPagedItemRValue(instId, "spells", page, perPage, sel, gemElem)) {
            double gemInst = RValueToDouble(gemElem);
            std::string nm = CallInvItemScript(g_fn_inv_ItemGetName, gemElem);
            if (nm.empty()) nm = ResolveItemInstanceName(gemInst);
            std::string gc = ResolveSpellGemClass(gemInst);
            std::string gd = CallInvItemScript(g_fn_inv_ItemGetDescription, gemElem);
            out = !nm.empty() ? nm : "Spell";
            if (!gc.empty() && out.find(gc) == std::string::npos) out += ", " + gc;
            int chg  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "charges", -1);
            int chgM = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "charges_max", -1);
            if (chg >= 0 && chgM > 0)
                out += ", Charges: " + std::to_string(chg) + " / " + std::to_string(chgM);
            if (!gd.empty()) out += ", " + gd;
        }
    }
    if (out.empty()) return out;

    int count = SpellBookCount(instId);
    if (count == 1) out += ", 1 of 1";

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId; s_pgNum = page; s_pgSel = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = "Page " + std::to_string(page) + " of " + std::to_string(pages) + ". " + out;
    }
    g_sbLastReadout = out;
    return out;
}

static void SpellBookBuild(graph::GraphBuilder& b) {
    double instId = SpellBookInstId();
    if (instId <= 0) return;
    int count = SpellBookCount(instId);
    if (count <= 1) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
            double id = SpellBookInstId();
            return (id > 0) ? SpellBookReadout(id) : std::string();
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("sbook:1"), vt);
    } else {
        for (int i = 1; i <= count; i++) {
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
                double id = SpellBookInstId();
                return (id > 0) ? SpellBookReadout(id) : std::string();
            }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("sbook:" + std::to_string(i)), vt);
        }
    }
}

static void SpellBookSync(bool immediate) {
    if (!g_navigator) return;
    double instId = SpellBookInstId();
    if (instId <= 0) return;
    int count = SpellBookCount(instId);
    if (count <= 1) {
        if (immediate) {
            g_sbRawSel = 1;
            g_sbSyncedSel = 1;
            g_sbPrevNavDown = ((GetAsyncKeyState(VK_UP) & 0x8000) || (GetAsyncKeyState(VK_DOWN) & 0x8000) ||
                               (GetAsyncKeyState(VK_LEFT) & 0x8000) || (GetAsyncKeyState(VK_RIGHT) & 0x8000) ||
                               (GetAsyncKeyState('W') & 0x8000) || (GetAsyncKeyState('S') & 0x8000) ||
                               (GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState('D') & 0x8000));
            g_navigator->SyncToStructural(graph::ControlId::Structural("sbook:1"));
            return;
        }
        // Single-spell creature: re-read the spell whenever the user presses an arrow / WASD key
        bool navDown = ((GetAsyncKeyState(VK_UP) & 0x8000) || (GetAsyncKeyState(VK_DOWN) & 0x8000) ||
                        (GetAsyncKeyState(VK_LEFT) & 0x8000) || (GetAsyncKeyState(VK_RIGHT) & 0x8000) ||
                        (GetAsyncKeyState('W') & 0x8000) || (GetAsyncKeyState('S') & 0x8000) ||
                        (GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState('D') & 0x8000));
        if (navDown && !g_sbPrevNavDown) {
            std::string cur = SpellBookReadout(instId);
            if (!cur.empty()) SpeakText(cur.c_str(), true);
        }
        g_sbPrevNavDown = navDown;
        return;
    }

    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    if (sel < 1) sel = 1;
    if (sel > count) sel = count;
    if (!immediate) {
        if (sel != g_sbRawSel) { g_sbRawSel = sel; g_sbSettle = 0; }
        if (sel == g_sbSyncedSel) return;
        if (++g_sbSettle < 2) return;
    }
    g_sbRawSel = sel;
    g_sbSyncedSel = sel;
    g_navigator->SyncToStructural(graph::ControlId::Structural("sbook:" + std::to_string(sel)));
}

static void RegisterSpellBookScreen(nav::ScreenManager& mgr) {
    g_battleSpellScreen.ScreenName = "";
    g_battleSpellScreen.Layer      = 15;
    g_battleSpellScreen.LiveWatch  = true;
    g_battleSpellScreen.IsActive   = []() -> bool { return NavOwnsSpellBook(); };
    g_battleSpellScreen.Build      = SpellBookBuild;
    g_battleSpellScreen.OnPush     = []() { g_sbSyncedSel = -999; g_sbRawSel = -999; g_sbSettle = 0; g_sbLastReadout.clear(); g_sbPrevNavDown = false; };
    g_battleSpellScreen.OnPop      = []() { g_sbSyncedSel = -999; g_sbRawSel = -999; g_sbSettle = 0; g_sbLastReadout.clear(); g_sbPrevNavDown = false; };
    g_battleSpellScreen.OnFocus    = []() { SpellBookSync(true); };
    g_battleSpellScreen.OnUpdate   = []() { SpellBookSync(false); };
    mgr.Register(&g_battleSpellScreen);
}

// --- Combat History (obj_lasthistory & obj_history) ------------------------
// Verified from obj_lasthistory_Draw_64 & obj_history_Draw_64 in SiralimUltimate.exe:
//  - obj_lasthistory (Main Menu -> Battle History) reads global.last_history (ds_list of strings).
//  - obj_history (In-Battle History) reads obj_battlecontroller.history_list (ds_list of strings).
// Because the game's .caret only scrolls a 12-line viewport (never stepping individual lines when
// size <= 12 or inside the newest 12 lines), we provide a full 1..N line-by-line cursor starting
// at the newest entry (N), with Up/W = older, Down/S = newer, Left/A/PgUp = -10, Right/D/PgDn = +10,
// Home = oldest (1), End = newest (N).
static nav::Screen g_historyScreen;
static int         g_histCurIdx       = 0;
static int         g_histLastSize     = -1;
static int         g_histHeldKey      = 0;
static int         g_histHoldFrames   = 0;

static bool ReadHistoryDsList(RValue& outListRv) {
    memset(&outListRv, 0, sizeof(outListRv));
    if (!g_navEnabled || !g_fn_ds_list_size || !g_fn_ds_list_find_value) return false;
    // 1. In-battle combat history (obj_history -> obj_battlecontroller.history_list)
    if (g_objIdx_history >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_history) > 0) {
        double bcId = (g_objIdx_battlecontroller >= 0)
            ? GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_battlecontroller) : -1;
        if (bcId > 0 && InstanceVarExists(g_savedSelf, g_savedOther, bcId, "history_list")) {
            RValue args[2]; RefString kref;
            MakeRealRValue(&args[0], bcId);
            MakeStringRValue(&args[1], &kref, "history_list");
            g_fn_variable_instance_get(outListRv, g_savedSelf, g_savedOther, 2, args);
            return (outListRv.kind != KIND_UNDEFINED && RValueToDouble(outListRv) >= 0);
        }
        return false;
    }
    // 2. Main Menu -> Battle History (obj_lasthistory -> global.last_history)
    if (g_objIdx_lasthistory >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_lasthistory) > 0) {
        if (g_fn_variable_global_get && GlobalExists("last_history")) {
            RefString kref; RValue arg;
            MakeStringRValue(&arg, &kref, "last_history");
            g_fn_variable_global_get(outListRv, g_savedSelf, g_savedOther, 1, &arg);
            return (outListRv.kind != KIND_UNDEFINED && RValueToDouble(outListRv) >= 0);
        }
        return false;
    }
    return false;
}

static int HistoryListSize() {
    RValue listRv;
    if (!ReadHistoryDsList(listRv)) return 0;
    RValue szRes; memset(&szRes, 0, sizeof(szRes));
    g_fn_ds_list_size(szRes, g_savedSelf, g_savedOther, 1, &listRv);
    int n = (int)RValueToDouble(szRes);
    return (n > 0 && n < 100000) ? n : 0;
}

static bool NavOwnsHistory() {
    if (!g_navEnabled) return false;
    bool alive = (g_objIdx_history >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_history) > 0) ||
                 (g_objIdx_lasthistory >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_lasthistory) > 0);
    if (!alive) return false;
    // When obj_history is closing, battlecontroller.history_list can clear 1 frame before
    // obj_history dies — pop silently instead of flashing "No battle history recorded."
    if (g_histLastSize > 0 && HistoryListSize() == 0) return false;
    return true;
}

static std::string HistoryReadEntry(int idx1Based) {
    if (idx1Based < 1) return std::string();
    RValue listRv;
    if (!ReadHistoryDsList(listRv)) return std::string();
    RValue args[2];
    args[0] = listRv;
    MakeRealRValue(&args[1], (double)(idx1Based - 1));
    RValue valRes; memset(&valRes, 0, sizeof(valRes));
    g_fn_ds_list_find_value(valRes, g_savedSelf, g_savedOther, 2, args);
    const char* s = RValueToString(valRes);
    if (!s || !s[0]) return std::string();
    char cleaned[1024];
    CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

static void HistoryBuild(graph::GraphBuilder& b) {
    int n = HistoryListSize();
    // If history was non-empty and just dropped to 0 on the closing frame, skip emitting
    // "No battle history recorded." so closing obj_history never flashes an empty message.
    if (n <= 0 && g_histLastSize > 0) return;
    b.PushContext(Tr(MSTR_BATTLE_HISTORY));
    if (n <= 0) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
            return Tr(MSTR_NO_BATTLE_HISTORY);
        }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("hist:empty"), vt);
    } else {
        for (int i = 1; i <= n; i++) {
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement([i]() -> std::string {
                std::string s = HistoryReadEntry(i);
                return s.empty() ? TrFmt(MSTR_ENTRY_NUM, std::to_string(i)) : s;
            }, graph::kind::Label));
            b.Add(graph::ControlId::Structural("hist:" + std::to_string(i)), vt);
        }
    }
    b.PopContext();
}

static void HistorySync(bool immediate) {
    if (!g_navigator) return;
    int n = HistoryListSize();
    if (n <= 0) {
        if (immediate)
            g_navigator->SyncToStructural(graph::ControlId::Structural("hist:empty"));
        return;
    }
    if (immediate || g_histCurIdx < 1 || g_histCurIdx > n) {
        g_histCurIdx = n; // Start at newest entry (bottom of log), matching game UI
        g_histLastSize = n;
        g_histHeldKey = 0;
        g_histHoldFrames = 0;
        g_navigator->SyncToStructural(graph::ControlId::Structural("hist:" + std::to_string(g_histCurIdx)));
        return;
    }
    g_histLastSize = n;

    // Poll Up/Down/Left/Right + W/S/A/D + PgUp/PgDn/Home/End with edge + smooth hold-repeat
    int curKey = 0;
    if      ((GetAsyncKeyState(VK_UP) & 0x8000)    || (GetAsyncKeyState('W') & 0x8000)) curKey = 1;
    else if ((GetAsyncKeyState(VK_DOWN) & 0x8000)  || (GetAsyncKeyState('S') & 0x8000)) curKey = 2;
    else if ((GetAsyncKeyState(VK_LEFT) & 0x8000)  || (GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState(VK_PRIOR) & 0x8000)) curKey = 3;
    else if ((GetAsyncKeyState(VK_RIGHT) & 0x8000) || (GetAsyncKeyState('D') & 0x8000) || (GetAsyncKeyState(VK_NEXT) & 0x8000))  curKey = 4;
    else if (GetAsyncKeyState(VK_HOME) & 0x8000) curKey = 5;
    else if (GetAsyncKeyState(VK_END) & 0x8000)  curKey = 6;

    bool fire = false;
    if (curKey == 0) {
        g_histHeldKey = 0;
        g_histHoldFrames = 0;
    } else if (curKey != g_histHeldKey) {
        g_histHeldKey = curKey;
        g_histHoldFrames = 0;
        fire = true;
    } else {
        g_histHoldFrames++;
        if (g_histHoldFrames >= 18 && (g_histHoldFrames - 18) % 4 == 0)
            fire = true;
    }

    if (!fire) return;

    int prevIdx = g_histCurIdx;
    if      (curKey == 1) g_histCurIdx = std::max(1, g_histCurIdx - 1);
    else if (curKey == 2) g_histCurIdx = std::min(n, g_histCurIdx + 1);
    else if (curKey == 3) g_histCurIdx = std::max(1, g_histCurIdx - 10);
    else if (curKey == 4) g_histCurIdx = std::min(n, g_histCurIdx + 10);
    else if (curKey == 5) g_histCurIdx = 1;
    else if (curKey == 6) g_histCurIdx = n;

    if (g_histCurIdx != prevIdx) {
        g_navigator->SyncToStructural(graph::ControlId::Structural("hist:" + std::to_string(g_histCurIdx)));
    } else {
        // Boundary feedback: re-read entry with Top/Bottom cue so arrowing at ends isn't silent
        std::string entry = HistoryReadEntry(g_histCurIdx);
        std::string msg = std::string(Tr(g_histCurIdx == 1 ? MSTR_TOP : MSTR_BOTTOM)) + ". " + entry +
                          ", " + TrPosOf(g_histCurIdx, n);
        SpeakText(msg.c_str(), true);
    }
}

static void RegisterHistoryScreen(nav::ScreenManager& mgr) {
    g_historyScreen.ScreenName = "";
    g_historyScreen.Layer      = 15;
    g_historyScreen.LiveWatch  = false;
    g_historyScreen.IsActive   = []() -> bool { return NavOwnsHistory(); };
    g_historyScreen.Build      = HistoryBuild;
    g_historyScreen.OnPush     = []() { g_histCurIdx = 0; g_histLastSize = -1; g_histHeldKey = 0; g_histHoldFrames = 0; };
    g_historyScreen.OnFocus    = []() { HistorySync(true); };
    g_historyScreen.OnUpdate   = []() { HistorySync(false); };
    mgr.Register(&g_historyScreen);
}

// --- Battle Creature Inspection (obj_inspect + obj_battletargetselector) ---
// Verified from obj_inspect_Step_0, obj_inspect_Draw_64, obj_battletargetselector_Draw_64,
// and live battle logs:
//  - Target selection (obj_battletargetselector / global.needselector > 0):
//    global.selectedcreature (or global.crits/enemies[selectedtarget]) holds the highlighted creature.
//  - Detailed inspection sheet (obj_inspect):
//    .crit = inspected creature ref (Up/Down switches .crit in .list)
//    .page / .pages = current page (Left/Right flips pages)
//    .ptxt[1..pages] = page tags ("TRAITS", "ARTIFACT", "SPELLGEMS", "BUFFS", "DEBUFS",
//                      "MINIONS", "MACRO", "RELIC", "1RELIC", "2RELIC", or direct trait text)
//    .atk/.int/.def/.spd + .rstr = live battle stats & stat-change arrows
//    .str = rendered Buffs / Debuffs / Minions text from Draw_64
//    .str2 = rendered Traits / Relic text
//    .gems = array of spell gem refs on SPELLGEMS page

static bool BattleCreatureIsEnemy(double critInst) {
    if (critInst <= 100000.0) return false;
    if (g_fn_variable_global_get && GlobalExists("enemies")) {
        RefString eRef; RValue eArg; MakeStringRValue(&eArg, &eRef, "enemies");
        RValue eArr; memset(&eArr, 0, sizeof(eArr));
        g_fn_variable_global_get(eArr, g_savedSelf, g_savedOther, 1, &eArg);
        if (eArr.kind == KIND_ARRAY) {
            for (int s = 1; s <= 6; s++) {
                RValue el;
                if (ReadArrayElement(eArr, s, el) && RValueToDouble(el) == critInst) return true;
            }
        }
    }
    if (g_fn_variable_global_get && GlobalExists("crits")) {
        RefString cRef; RValue cArg; MakeStringRValue(&cArg, &cRef, "crits");
        RValue cArr; memset(&cArr, 0, sizeof(cArr));
        g_fn_variable_global_get(cArr, g_savedSelf, g_savedOther, 1, &cArg);
        if (cArr.kind == KIND_ARRAY) {
            for (int s = 1; s <= 6; s++) {
                RValue el;
                if (ReadArrayElement(cArr, s, el) && RValueToDouble(el) == critInst) return false;
            }
        }
    }
    double slot = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "slot", 1);
    return (slot > 6);
}

static std::string FormatBattleCreatureBrief(double critInst, bool includeStats, double inspectInstId = -1) {
    if (critInst <= 100000.0) return std::string();
    auto sget = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[512]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    bool isEnemy = BattleCreatureIsEnemy(critInst);
    std::string name = sget(critInst, "nickname");
    std::string base = sget(critInst, "name");
    if (name.empty()) name = base;
    else if (!base.empty() && name != base) name += " (" + base + ")";
    if (name.empty()) name = "Creature";

    int lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "level", -1);
    if (lvl < 1) lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "lvl", -1);
    if (lvl < 1 && InstanceVarExists(g_savedSelf, g_savedOther, critInst, "xp")) {
        double xp = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "xp", -1);
        if (xp >= 0) lvl = std::max(1, (int)floor(sqrt(xp / 20.0)));
    }

    std::string rawCls;
    if (InstanceVarExists(g_savedSelf, g_savedOther, critInst, "class")) {
        const char* rc = ReadInstanceString(g_savedSelf, g_savedOther, critInst, "class");
        if (rc && rc[0]) rawCls = rc;
    }
    std::string cls = rawCls;
    if (!cls.empty()) {
        int cidx = ClassIndexFromName(cls.c_str());
        const char* locCls = (cidx >= 0) ? GetLocalizedClassName(cidx) : NULL;
        if (locCls && locCls[0]) cls = locCls;
    }
    std::string race = sget(critInst, "race");

    // For enemy battlefield Health Bar (target selection), obj_creature_Draw_64 renders shown_hp / hpmax
    // ONLY when self.knowledge is true (Rank E+ Knowledge, identifycreature, or biome == 21).
    double hp = (isEnemy && !includeStats)
        ? ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "shown_hp", -1)
        : ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hp", -1);
    if (hp < 0) {
        hp = (isEnemy && !includeStats)
            ? ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hp", -1)
            : ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "shown_hp", -1);
    }
    double hpmax = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hpmax", -1);
    if (hpmax < 0) hpmax = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "maxhp", -1);
    bool dead = (ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "dead", 0) > 0) || (hpmax > 0 && hp <= 0);

    bool showEnemyLevel = false;
    bool enemyKnowledgeUnlocked = false;
    int classMatchup = -1;
    if (isEnemy && !includeStats) {
        std::string action;
        const char* pa = ReadGlobalString(g_savedSelf, g_savedOther, "playeraction");
        if (pa && pa[0]) action = pa;
        showEnemyLevel = (action == "inspect");
        enemyKnowledgeUnlocked = (ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "knowledge", 0.0) > 0.5);
        if ((action == "attack" || action == "cast") && !dead && !rawCls.empty()) {
            double turnCrit = ReadGlobalReal(g_savedSelf, g_savedOther, "creatureturn");
            if (turnCrit > 100000.0 && InstanceVarExists(g_savedSelf, g_savedOther, turnCrit, "class")) {
                const char* atkCls = ReadInstanceString(g_savedSelf, g_savedOther, turnCrit, "class");
                if (atkCls && atkCls[0]) {
                    classMatchup = BattleClassMatchup(atkCls, rawCls.c_str());
                }
            }
        }
    }

    std::string out = FormatBattleTargetHeader(
        isEnemy, name, lvl, cls, race, dead, hp, hpmax,
        includeStats, showEnemyLevel, enemyKnowledgeUnlocked, classMatchup);

    if (includeStats) {
        std::string persText = ReadCreaturePersonalityText(critInst);
        if (!persText.empty()) {
            out += " " + persText + ".";
        }
        long long atk = -1, intel = -1, def = -1, spd = -1;
        if (inspectInstId > 0) {
            atk   = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, inspectInstId, "atk", -1);
            intel = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, inspectInstId, "int", -1);
            def   = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, inspectInstId, "def", -1);
            spd   = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, inspectInstId, "spd", -1);
        }
        if (atk < 0)   atk   = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "shown_att",
                                          ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "attack", -1));
        if (intel < 0) intel = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "shown_int",
                                          ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "intelligence", -1));
        if (def < 0)   def   = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "shown_def",
                                          ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "defense", -1));
        if (spd < 0)   spd   = (long long)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "shown_spd",
                                          ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "realspeed", -1));

        // Parse stat change arrows ([arrow_increase] / [arrow_decrease]) from obj_inspect.rstr
        std::string rstrRaw;
        if (inspectInstId > 0 && InstanceVarExists(g_savedSelf, g_savedOther, inspectInstId, "rstr")) {
            const char* rs = ReadInstanceString(g_savedSelf, g_savedOther, inspectInstId, "rstr");
            if (rs) rstrRaw = rs;
        }
        auto statTrend = [&](const char* statTag) -> std::string {
            if (rstrRaw.empty()) return std::string();
            size_t p = rstrRaw.find(statTag);
            if (p == std::string::npos) return std::string();
            size_t nl = rstrRaw.find('\n', p);
            std::string line = (nl == std::string::npos) ? rstrRaw.substr(p) : rstrRaw.substr(p, nl - p);
            if (line.find("arrow_increase") != std::string::npos) return std::string(" ") + Tr(MSTR_WORD_INCREASED);
            if (line.find("arrow_decrease") != std::string::npos) return std::string(" ") + Tr(MSTR_WORD_DECREASED);
            return std::string();
        };

        if (atk >= 0 || intel >= 0 || def >= 0 || spd >= 0) {
            std::string stats;
            if (atk >= 0)   stats += std::string(Tr(MSTR_STAT_ATTACK)) + " " + std::to_string(atk) + statTrend("stat_atk");
            if (intel >= 0) { if (!stats.empty()) stats += ", "; stats += std::string(Tr(MSTR_STAT_INTELLIGENCE)) + " " + std::to_string(intel) + statTrend("stat_int"); }
            if (def >= 0)   { if (!stats.empty()) stats += ", "; stats += std::string(Tr(MSTR_STAT_DEFENSE)) + " " + std::to_string(def) + statTrend("stat_def"); }
            if (spd >= 0)   { if (!stats.empty()) stats += ", "; stats += std::string(Tr(MSTR_STAT_SPEED)) + " " + std::to_string(spd) + statTrend("stat_spd"); }
            out += " " + stats + ".";
        }
    }
    return out;
}

static std::string ReadInspectPageTag(double instId, int page) {
    if (instId <= 0 || page < 1) return std::string();
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, "ptxt")) return std::string();
    RValue arr;
    if (!ReadInstanceArray(instId, "ptxt", arr) || arr.kind != KIND_ARRAY) return std::string();
    RValue e0;
    int base = (ReadArrayElement(arr, 0, e0) && e0.kind == KIND_STRING && RValueToString(e0) && RValueToString(e0)[0]) ? 0 : 1;
    RValue elem;
    if (!ReadArrayElement(arr, (page - 1) + base, elem) || elem.kind != KIND_STRING) return std::string();
    const char* s = RValueToString(elem);
    return (s && s[0]) ? std::string(s) : std::string();
}

// Format a Buffs, Debuffs, or Minions page in obj_inspect with each condition's name
// (scr_RawConditionName), remaining turns or stacks (from crit.conditions[]), and full effect
// description (scr_ConditionDesc).
static std::string FormatInspectConditionsPage(double instId, double critInst, const char* arrName,
                                               const char* heading, int subPage, bool isMinion) {
    auto sgetClean = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[2048]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    // Helper: find matching obj_condition instance on crit.conditions[] by .cid
    auto findConditionInfo = [&](int cid, bool& found, int& outDur, int& outStacks) {
        found = false; outDur = 0; outStacks = 0;
        if (critInst <= 100000.0 || !InstanceVarExists(g_savedSelf, g_savedOther, critInst, "conditions")) return;
        RValue cArr;
        if (!ReadInstanceArray(critInst, "conditions", cArr) || cArr.kind != KIND_ARRAY) return;
        int clen = GetArrayLength(cArr, 64);
        for (int i = 0; i < clen; i++) {
            RValue el;
            if (!ReadArrayElement(cArr, i, el)) break;
            double cInst = RValueToDouble(el);
            if (cInst <= 100000.0) continue;
            int ecid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cInst, "cid", -1);
            if (ecid == cid) {
                found = true;
                outDur    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cInst, "duration", -1);
                outStacks = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cInst, "param1", 0);
                return;
            }
        }
    };

    std::vector<std::string> items;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, arrName)) {
        RValue arr;
        if (ReadInstanceArray(instId, arrName, arr) && arr.kind == KIND_ARRAY) {
            int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "condsperpage", 4);
            if (perPage < 1) perPage = 4;
            if (subPage < 1) subPage = 1;
            // obj_inspect stores count in arr[0] and condition IDs in arr[1..count]
            RValue e0;
            int total = ReadArrayElement(arr, 0, e0) ? (int)RValueToDouble(e0) : 0;
            int startIdx = (subPage - 1) * perPage + 1;
            int endIdx = startIdx + perPage - 1;
            if (total > 0 && endIdx > total) endIdx = total;
            bool isDebuffsPage = (!isMinion && arrName && strcmp(arrName, "debuffs") == 0);
            bool critResistant = isDebuffsPage && (critInst > 100000.0) &&
                                 (ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "resistant", 0.0) > 0.5);
            for (int k = startIdx; k <= endIdx; k++) {
                RValue el;
                if (!ReadArrayElement(arr, k, el)) break;
                int cid = (int)RValueToDouble(el);
                if (cid <= 0) continue;

                RValue cidRv; MakeRealRValue(&cidRv, (double)cid);
                std::string cname = CallInvItemScript(g_fn_scr_RawConditionName, cidRv);
                std::string cdesc;
                // Exact parity with obj_inspect_Draw_64: resistant creatures replace the normal
                // description for the 7 resistible debuffs with "(Resistant) <L_RESISTANT_*>".
                const char* resKey = critResistant ? ResistantDebuffLczKey(cid) : nullptr;
                if (resKey) {
                    std::string rawTag  = CallLczRaw("L_INSPECT_RESISTANT");
                    std::string rawDesc = CallLczRaw(resKey);
                    char cleanTag[128] = {0}, cleanDesc[1024] = {0};
                    if (!rawTag.empty())  CleanTextForSpeech(SubstitutePlaceholders(rawTag.c_str()), cleanTag, sizeof(cleanTag));
                    if (!rawDesc.empty()) CleanTextForSpeech(SubstitutePlaceholders(rawDesc.c_str()), cleanDesc, sizeof(cleanDesc));
                    if (cleanTag[0] && cleanDesc[0]) cdesc = std::string(cleanTag) + " " + cleanDesc;
                    else if (cleanDesc[0])           cdesc = cleanDesc;
                }
                if (cdesc.empty()) {
                    cdesc = CallInvItemScript(g_fn_scr_ConditionDesc, cidRv);
                }

                bool hasInst = false; int dur = 0, stacks = 0;
                findConditionInfo(cid, hasInst, dur, stacks);

                std::string durPart;
                if (hasInst) {
                    if (isMinion) {
                        if (stacks > 0)
                            durPart = (stacks == 1) ? std::string(Tr(MSTR_STACK_ONE)) : TrFmt(MSTR_STACK_MANY, std::to_string(stacks));
                    } else {
                        if (dur == 1)      durPart = Tr(MSTR_TURN_ONE);
                        else if (dur > 1)  durPart = TrFmt(MSTR_TURN_MANY, std::to_string(dur));
                        else if (dur < 0)  durPart = Tr(MSTR_PERMANENT);
                    }
                }

                std::string entry;
                if (!cname.empty()) {
                    entry = cname;
                    if (!durPart.empty()) entry += " (" + durPart + ")";
                    if (!cdesc.empty())   entry += ": " + cdesc;
                } else if (!cdesc.empty()) {
                    if (!durPart.empty()) entry = "(" + durPart + ") " + cdesc;
                    else                  entry = cdesc;
                }
                if (!entry.empty()) items.push_back(entry);
            }
        }
    }

    if (!items.empty()) {
        std::string out = std::string(heading) + ". ";
        for (size_t i = 0; i < items.size(); i++) {
            if (i > 0) out += " ";
            out += items[i];
            if (!out.empty() && out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
        }
        return out;
    }

    // Fallback to Draw_64's .str if array/scripts yielded nothing
    std::string s = sgetClean(instId, "str");
    return std::string(heading) + ". " + (!s.empty() ? s : (std::string(Tr(MSTR_WORD_NONE)) + "."));
}

static std::string InspectPageContent(double instId, double critInst, int page, int pages) {
    auto sgetClean = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[2048]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    std::string tag = ReadInspectPageTag(instId, page);
    std::string body;

    auto trimTrailComma = [](std::string& s) {
        while (!s.empty() && (s.back() == ',' || s.back() == ' ')) s.pop_back();
    };

    // obj_inspect appends sub-page numbers to ptxt tags (e.g. "BUFFS1", "DEBUFS1", "MINIONS1",
    // "SPELLGEMS1", "1RELIC", "2RELIC") — always match by prefix/substring!
    if (tag.rfind("TRAITS", 0) == 0) {
        std::string s2 = sgetClean(instId, "str2");
        if (!s2.empty()) {
            body = std::string(Tr(MSTR_TRAITS_WORD)) + ". " + s2;
        } else {
            body = std::string(Tr(MSTR_TRAITS_WORD)) + ".";
            int pid1 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive", -1);
            int pid2 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive2", -1);
            double artInst = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "item", -1);
            int pidArt = (artInst > 100000.0) ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "trait", -1) : -1;
            int cnt = 0;
            auto addT = [&](int pid) {
                std::string tn, td;
                if (pid > 0 && ReadPassiveById(pid, tn, td)) {
                    body += " " + tn;
                    if (!td.empty()) body += ": " + td;
                    if (!body.empty() && body.back() != '.') body += ".";
                    cnt++;
                }
            };
            addT(pid1);
            if (pid2 > 0 && pid2 != pid1) addT(pid2);
            if (pidArt > 0) addT(pidArt);
            if (cnt == 0) body += " " + std::string(Tr(MSTR_WORD_NONE)) + ".";
        }
    } else if (tag.rfind("ARTIFACT", 0) == 0) {
        RValue itemRv; memset(&itemRv, 0, sizeof(itemRv));
        if (InstanceVarExists(g_savedSelf, g_savedOther, critInst, "item")) {
            RValue args[2]; RefString kref;
            MakeRealRValue(&args[0], critInst);
            MakeStringRValue(&args[1], &kref, "item");
            g_fn_variable_instance_get(itemRv, g_savedSelf, g_savedOther, 2, args);
        }
        double artInst = RValueToDouble(itemRv);
        if (artInst > 100000.0) {
            std::string aname = CallInvItemScript(g_fn_inv_ItemGetName, itemRv);
            if (aname.empty()) aname = ResolveItemInstanceName(artInst);
            std::string adesc = CallInvItemScript(g_fn_inv_ItemGetDescription, itemRv);
            trimTrailComma(adesc);
            int tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
            body = std::string(Tr(MSTR_WORD_ARTIFACT)) + ": " + (!aname.empty() ? aname : std::string(Tr(MSTR_WORD_EQUIPPED)));
            if (tier >= 1 && body.find(Tr(MSTR_TIER_WORD)) == std::string::npos)
                body += ", " + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
            if (!adesc.empty()) body += ". " + adesc;
        } else {
            body = std::string(Tr(MSTR_WORD_ARTIFACT)) + ": " + std::string(Tr(MSTR_WORD_NONE_EQUIPPED));
        }
    } else if (tag.rfind("SPELLGEMS", 0) == 0) {
        body = std::string(Tr(MSTR_WORD_SPELL_GEMS)) + ": ";
        std::vector<std::string> gemList;
        if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "gems")) {
            RValue gArr;
            if (ReadInstanceArray(instId, "gems", gArr) && gArr.kind == KIND_ARRAY) {
                int spage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellpage", 0);
                if (tag.size() > 9 && tag[9] >= '1' && tag[9] <= '9') spage = atoi(tag.c_str() + 9);
                int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "spellsperpage", 19);
                if (perPage < 1) perPage = 19;
                RValue e0;
                int base = (ReadArrayElement(gArr, 0, e0) && RValueToDouble(e0) > 100000.0) ? 0 : 1;
                int startIdx = (spage > 0 ? (spage - 1) * perPage : 0) + base;
                for (int k = 0; k < perPage; k++) {
                    RValue el;
                    if (!ReadArrayElement(gArr, startIdx + k, el)) break;
                    double gid = RValueToDouble(el);
                    if (gid <= 100000.0) continue;
                    std::string gn = CallInvItemScript(g_fn_inv_ItemGetName, el);
                    if (gn.empty()) gn = ResolveItemInstanceName(gid);
                    if (gn.empty()) continue;
                    std::string gc = ResolveSpellGemClass(gid);
                    std::string entry = gn;
                    if (!gc.empty() && entry.find(gc) == std::string::npos) entry += " (" + gc + ")";
                    int chg  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gid, "charges", -1);
                    int chgM = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gid, "charges_max", -1);
                    if (chg >= 0 && chgM > 0)
                        entry += ", " + TrPosOf(chg, chgM) + " " + std::string(Tr(MSTR_WORD_CHARGES));
                    if (ReadInstanceReal(g_savedSelf, g_savedOther, gid, "temp", 0) > 0) entry += ", " + std::string(Tr(MSTR_WORD_TEMPORARY));
                    if (ReadInstanceReal(g_savedSelf, g_savedOther, gid, "sealed", 0) > 0) entry += ", " + std::string(Tr(MSTR_WORD_SEALED));
                    gemList.push_back(entry);
                }
            }
        }
        if (gemList.empty()) {
            body += std::string(Tr(MSTR_WORD_NONE)) + ".";
        } else {
            for (size_t i = 0; i < gemList.size(); i++) {
                if (i > 0) body += "; ";
                body += gemList[i];
            }
            body += ".";
        }
    } else if (tag.rfind("BUFFS", 0) == 0) {
        int cp = (tag.size() > 5 && tag[5] >= '1' && tag[5] <= '9') ? atoi(tag.c_str() + 5) : 1;
        body = FormatInspectConditionsPage(instId, critInst, "buffs", Tr(MSTR_BUFFS_WORD), cp, false);
    } else if (tag.rfind("DEBUFS", 0) == 0) {
        int cp = (tag.size() > 6 && tag[6] >= '1' && tag[6] <= '9') ? atoi(tag.c_str() + 6) : 1;
        body = FormatInspectConditionsPage(instId, critInst, "debuffs", Tr(MSTR_DEBUFFS_WORD), cp, false);
    } else if (tag.rfind("MINIONS", 0) == 0) {
        int cp = (tag.size() > 7 && tag[7] >= '1' && tag[7] <= '9') ? atoi(tag.c_str() + 7) : 1;
        body = FormatInspectConditionsPage(instId, critInst, "minions", Tr(MSTR_MINIONS_WORD), cp, true);
    } else if (tag.rfind("MACRO", 0) == 0) {
        std::string mac = sgetClean(critInst, "macro_name");
        std::string s   = sgetClean(instId, "str");
        body = std::string(Tr(MSTR_MACRO_WORD)) + ": " + (!mac.empty() ? mac : (!s.empty() ? s : (std::string(Tr(MSTR_WORD_NONE)) + ".")));
    } else if (tag.find("RELIC") != std::string::npos) {
        std::string s2 = sgetClean(instId, "str2");
        std::string s  = sgetClean(instId, "str");
        if (!s2.empty()) body = std::string(Tr(MSTR_RELIC_WORD)) + ". " + s2;
        else if (!s.empty()) body = std::string(Tr(MSTR_RELIC_WORD)) + ". " + s;
        else body = std::string(Tr(MSTR_RELIC_WORD)) + ".";
    } else if (!tag.empty()) {
        // Direct trait / text page stored right in ptxt[page]
        char cleaned[2048]; CleanTextForSpeech(tag.c_str(), cleaned, sizeof(cleaned));
        body = cleaned;
        if (body.empty()) body = sgetClean(instId, "str2");
    } else {
        body = sgetClean(instId, "str2");
        if (body.empty()) body = sgetClean(instId, "str");
    }

    trimTrailComma(body);
    if (body.empty()) body = Tr(MSTR_NO_DETAILS);
    if (pages > 1) {
        return TrPageOf(page, pages) + ". " + body;
    }
    return body;
}

static nav::Screen g_inspectScreen;
static double      g_inspOpenInst     = -1;
static int         g_inspOpenFrame    = 0;
static double      g_inspSyncedCrit   = -1;
static int         g_inspSyncedPage   = -1;
static double      g_inspRawCrit      = -1;
static int         g_inspRawPage      = -1;
static int         g_inspSettle       = 0;
static bool        g_inspPendingSync  = false;
static bool        g_inspPrevLRDown   = false;

static double InspectInstId() {
    if (!g_navEnabled || g_objIdx_inspect < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_inspect);
}

static bool NavOwnsInspect() {
    double id = InspectInstId();
    if (id <= 0) { g_inspOpenInst = -1; return false; }
    if (id != g_inspOpenInst) {
        g_inspOpenInst  = id;
        g_inspOpenFrame = g_frameCount;
    }
    if (g_frameCount - g_inspOpenFrame < 2) return false;
    double crit = ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1);
    return (crit > 100000.0);
}

static void InspectBuild(graph::GraphBuilder& b) {
    double instId = InspectInstId();
    if (instId <= 0) return;
    double crit = (g_inspSyncedCrit > 100000.0)
        ? g_inspSyncedCrit
        : ReadInstanceReal(g_savedSelf, g_savedOther, instId, "crit", -1);
    int pages = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    if (crit <= 100000.0) return;
    if (pages < 1) pages = 1;
    if (pages > 30) pages = 30;

    // Declare ALL pages 1..pages under ONE creature context so flipping pages (Left/Right) on the
    // SAME creature keeps the context unchanged (path-diff speaks ONLY "Page X of Y. <content>"),
    // while switching creatures (Up/Down) changes the context and speaks full stats + Page 1!
    std::string ctx = FormatBattleCreatureBrief(crit, true, instId);
    b.PushContext(ctx.empty() ? std::string(Tr(MSTR_INSPECT_CREATURE)) : ctx);
    for (int p = 1; p <= pages; p++) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([instId, crit, p, pages]() -> std::string {
            return InspectPageContent(instId, crit, p, pages);
        }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("insp:" + std::to_string((long long)crit) + ":" + std::to_string(p)), vt);
    }
    b.PopContext();
}

static void InspectSync(bool immediate) {
    if (!g_navigator) return;
    double instId = InspectInstId();
    if (instId <= 0) return;

    if (g_inspPendingSync && g_inspSyncedCrit > 100000.0 && g_inspSyncedPage >= 1) {
        g_inspPendingSync = false;
        g_navigator->SyncToStructural(graph::ControlId::Structural(
            "insp:" + std::to_string((long long)g_inspSyncedCrit) + ":" + std::to_string(g_inspSyncedPage)));
        return;
    }

    double liveCrit = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "crit", -1);
    int livePage    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1);
    int pages       = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    if (liveCrit <= 100000.0) return;
    if (livePage < 1) livePage = 1;
    if (pages < 1) pages = 1;
    if (livePage > pages) livePage = pages;

    if (immediate) {
        g_inspRawCrit     = liveCrit;
        g_inspRawPage     = livePage;
        g_inspSyncedCrit  = liveCrit;
        g_inspSyncedPage  = livePage;
        g_inspSettle      = 0;
        g_inspPendingSync = false;
        g_inspPrevLRDown  = ((GetAsyncKeyState(VK_LEFT) & 0x8000) || (GetAsyncKeyState(VK_RIGHT) & 0x8000) ||
                             (GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState('D') & 0x8000));
        g_navigator->SyncToStructural(graph::ControlId::Structural(
            "insp:" + std::to_string((long long)liveCrit) + ":" + std::to_string(livePage)));
        return;
    }

    if (liveCrit != g_inspRawCrit || livePage != g_inspRawPage) {
        g_inspRawCrit = liveCrit;
        g_inspRawPage = livePage;
        g_inspSettle  = 0;
    }

    if (liveCrit != g_inspSyncedCrit || livePage != g_inspSyncedPage) {
        if (++g_inspSettle < 2) return; // wait 2 frames for Step_0 & Draw_64 to populate .str/.str2/stats
        bool sameCrit = (liveCrit == g_inspSyncedCrit);
        g_inspSyncedCrit = liveCrit;
        g_inspSyncedPage = livePage;
        if (sameCrit) {
            // Same creature: all 1..pages nodes already exist in the current context -> sync immediately
            // so path-diff keeps the creature context and speaks ONLY the new page!
            g_navigator->SyncToStructural(graph::ControlId::Structural(
                "insp:" + std::to_string((long long)liveCrit) + ":" + std::to_string(livePage)));
        } else {
            // New creature: rebuild context + pages next frame, then land on it
            g_inspPendingSync = true;
        }
        return;
    }

    // Single-page creature: re-read the page if user presses Left/Right so it isn't silent
    if (pages <= 1) {
        bool lrDown = ((GetAsyncKeyState(VK_LEFT) & 0x8000) || (GetAsyncKeyState(VK_RIGHT) & 0x8000) ||
                       (GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState('D') & 0x8000));
        if (lrDown && !g_inspPrevLRDown) {
            std::string cur = InspectPageContent(instId, liveCrit, livePage, pages);
            if (!cur.empty()) SpeakText(cur.c_str(), true);
        }
        g_inspPrevLRDown = lrDown;
    }
}

static void RegisterInspectScreen(nav::ScreenManager& mgr) {
    g_inspectScreen.ScreenName = "";
    g_inspectScreen.Layer      = 18;
    g_inspectScreen.LiveWatch  = false;
    g_inspectScreen.IsActive   = []() -> bool { return NavOwnsInspect(); };
    g_inspectScreen.Build      = InspectBuild;
    g_inspectScreen.OnPush     = []() {
        g_inspSyncedCrit = -1; g_inspSyncedPage = -1;
        g_inspRawCrit = -1; g_inspRawPage = -1;
        g_inspSettle = 0; g_inspPendingSync = false; g_inspPrevLRDown = false;
    };
    g_inspectScreen.OnFocus    = []() { InspectSync(true); };
    g_inspectScreen.OnUpdate   = []() { InspectSync(false); };
    mgr.Register(&g_inspectScreen);
}

// --- Tutorial Popups (obj_tutorialmsg) -------------------------------------
// Verified from gml_Object_obj_tutorialmsg_Draw_64 in SiralimUltimate.exe:
//  - obj_tutorialmsg only stores .tid (real, initialized to -1 in Create_0) and .title (populated
//    in Draw_64 via gml_Script_lcz). The body text is NOT stored on the instance; Draw_64 switches
//    on .tid and passes L_TUTORIAL_DESC_* keys directly to gml_Script_lcz (exe+0x1dc5060).
//  - KeyPress_69 (E) and KeyPress_81 (Q -> triggers KeyPress_69) close the modal once countdown <= 0.
//  - Step_0 freezes player movement while open and ignores Up/Down/Left/Right/Home/Space.
// Layer 25 (topmost modal) silences any menu underneath while the tutorial is open.
static nav::Screen g_tutorialScreen;
static double      g_tutCachedInst    = -1;
static int         g_tutCachedTid     = -999;
static std::string g_tutCachedTitle;
static std::vector<std::string> g_tutCachedParas;
static double      g_tutSyncedInst    = -1;
static int         g_tutCurIdx        = 0;   // 0 = full tutorial, 1..N = paragraph i
static int         g_tutHeldKey       = 0;
static int         g_tutHoldFrames    = 0;
static bool        g_tutIgnoreHeld    = false;

// Last seen tutorial (persists after dismissal for Ctrl+' recall)
static std::string g_lastTutorialTitle;
static std::vector<std::string> g_lastTutorialParas;

// CSV fallback cache for L_TUTORIAL_* rows in localization\ui.csv (handles 12KB+ rows safely)
static bool g_tutCsvLoaded = false;
static int  g_tutCsvLangCol = -1;
static std::unordered_map<std::string, std::string> g_tutCsvMap;

static void LoadTutorialCsvFallback() {
    int langCol = GetLanguageColumn();
    if (g_tutCsvLoaded && g_tutCsvLangCol == langCol) return;
    g_tutCsvLoaded = true;
    g_tutCsvLangCol = langCol;
    g_tutCsvMap.clear();

    char csvPath[MAX_PATH];
    GetModuleFileNameA(NULL, csvPath, MAX_PATH);
    char* lastSlash = strrchr(csvPath, '\\');
    if (!lastSlash) return;
    strcpy(lastSlash + 1, "localization\\ui.csv");

    std::ifstream f(csvPath, std::ios::in);
    if (!f.is_open()) return;

    std::string line;
    bool first = true;
    while (std::getline(f, line)) {
        if (first) { first = false; continue; }
        if (line.compare(0, 10, "L_TUTORIAL") != 0) continue;
        size_t comma = line.find(',');
        if (comma == std::string::npos) continue;
        std::string key = line.substr(0, comma);
        char buf[2048];
        if (ExtractCsvColumn(line.c_str(), langCol, buf, sizeof(buf)) && buf[0]) {
            g_tutCsvMap[key] = buf;
        } else if (ExtractCsvColumn(line.c_str(), 2, buf, sizeof(buf)) && buf[0]) {
            g_tutCsvMap[key] = buf;
        }
    }
}

static std::string LookupTutorialUiCsv(const char* key) {
    if (!key || !key[0]) return std::string();
    LoadTutorialCsvFallback();
    auto it = g_tutCsvMap.find(key);
    return (it != g_tutCsvMap.end()) ? it->second : std::string();
}

// Safely invoke gml_Script_lcz(key) on the main thread, returning the raw UTF-8 string
// (preserving \n\n paragraph breaks). Returns empty if lcz fails or returns the literal key.
static std::string CallLczRaw(const char* key) {
    if (!key || !key[0] || !g_fn_lcz || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return std::string();
    RefString ref;
    RValue arg;
    MakeStringRValue(&arg, &ref, key);
    RValue* argPtr = &arg;
    RValue res;
    memset(&res, 0, sizeof(res));
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = g_fn_lcz(g_savedSelf, g_savedOther, res, 1, &argPtr);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) {
        DebugLog("CallLczRaw: lcz threw for key '%s'", key);
        return std::string();
    }
    const RValue& src = ret ? *ret : res;
    std::string out;
    if ((src.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(src);
        if (s && s[0] && strcmp(s, key) != 0 && strncmp(s, "L_TUTORIAL_", 11) != 0) {
            out = s;
        }
    }
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && res.ptr != (void*)&ref && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

// Safely invoke gml_Script_process_all_macros / process_complex_macros on the main thread
// to expand GameMaker Scribble/localization macros ({CONDNAME_*}, {CONDDESC_*}, {ACTION_*},
// {RACE_*}, {GOD_*}, {SPEC_*}, {SPECX_*}, {RELIC_*}, {CNAME_*}, {STAT_*}, {RES_*}, {CLASS_*},
// {SPELL_*}, {TIMELINE}) in the currently active game language.
static std::string CallProcessMacrosOnce(YYGML_ScriptFn fn, const char* text) {
    if (!fn || !text || !text[0] || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf || !g_savedOther)
        return std::string();
    RefString ref;
    RValue arg;
    MakeStringRValue(&arg, &ref, text);
    RValue* argPtr = &arg;
    RValue res;
    memset(&res, 0, sizeof(res));
    g_fn_push_ctx(g_savedSelf);
    RValue* ret = nullptr;
    bool threw = false;
    try {
        ret = fn(g_savedSelf, g_savedOther, res, 1, &argPtr);
    } catch (...) {
        threw = true;
    }
    g_fn_pop_ctx(1);
    if (threw) {
        DebugLog("CallProcessMacrosOnce: macro script threw for '%s'", text);
        return std::string();
    }
    const RValue& src = ret ? *ret : res;
    std::string out;
    if ((src.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(src);
        if (s && s[0]) out = s;
    }
    int k = res.kind & 0x1F;
    if (g_fn_free_rvalue && res.ptr != (void*)&ref && (k == KIND_STRING || k == KIND_ARRAY || k == 6)) {
        g_fn_free_rvalue(&res);
    }
    return out;
}

static std::string CallProcessMacrosRaw(const char* input) {
    if (!input || !input[0]) return std::string();
    YYGML_ScriptFn fn = NULL;
    if (g_fn_process_all_macros && GlobalExists("macro_replacements")) {
        fn = g_fn_process_all_macros;
    } else if (g_fn_process_complex_macros) {
        fn = g_fn_process_complex_macros;
    }
    if (!fn) return std::string();

    std::string cur(input);
    // Run up to 2 passes so macros like {CONDDESC_DEBUFF_CURSED} that expand into text
    // containing nested {CONDNAME_*} / {STAT_*} macros are fully resolved too.
    for (int pass = 0; pass < 2; ++pass) {
        std::string next = CallProcessMacrosOnce(fn, cur.c_str());
        if (next.empty() || next == cur) break;
        cur = next;
        if (cur.find('{') == std::string::npos) break;
    }
    if (cur == input || cur == "undefined" || cur == "0") return std::string();
    if (cur.rfind("ERROR_LANG_", 0) == 0) return std::string();
    return cur;
}

// Resolve a bare game token (e.g. "GOD_LIFE", "SPECX_MONK", "CONDNAME_DEBUFF_CURSED", "STAT_health")
// to its localized display text via the game's lcz() dictionary and process_all_macros() pipeline.
// Cached per token; cache is cleared whenever the game language changes. Main game thread only.
static DWORD g_gameThreadId = 0;
static std::unordered_map<std::string, std::string> g_gameTokenCache;
static std::mutex g_gameTokenCacheMx;

static void ClearGameTokenCache() {
    std::lock_guard<std::mutex> lk(g_gameTokenCacheMx);
    g_gameTokenCache.clear();
}

static bool ResolveGameTokenCached(const char* tok, size_t len, std::string& out) {
    if (!IsValidGameTokenKey(tok, len)) return false;
    std::string key(tok, len);
    bool dynamicToken = (key == "CURRENTSPEC");
    if (!dynamicToken) {
        std::lock_guard<std::mutex> lk(g_gameTokenCacheMx);
        auto it = g_gameTokenCache.find(key);
        if (it != g_gameTokenCache.end()) { out = it->second; return !out.empty(); }
    }
    if (g_gameThreadId == 0 || GetCurrentThreadId() != g_gameThreadId) return false;
    if (!g_fn_lcz && !g_fn_process_all_macros && !g_fn_process_complex_macros) return false;

    // 1. Direct lcz() dictionary lookup (e.g. L_EMPTY_STAT_SLOT or any direct CSV key).
    std::string raw = CallLczRaw(key.c_str());
    if (!raw.empty() && raw.find('{') != std::string::npos) {
        std::string expanded = CallProcessMacrosRaw(raw.c_str());
        if (!expanded.empty()) raw = expanded;
    }
    // 2. Game macro expansion ({CONDNAME_*}, {CONDDESC_*}, {ACTION_*}, {RACE_*}, {GOD_*},
    //    {SPEC_*}, {RELIC_*}, {CNAME_*}, {STAT_*}, {RES_*}, {CLASS_*}, {SPELL_*}, {TIMELINE}).
    //    None of these are keys in lcz(); SiralimUltimate.exe expands them in process_all_macros().
    if (raw.empty() || raw == "undefined" || raw == "0" || raw.find('{') != std::string::npos) {
        std::string wrapped = "{" + key + "}";
        raw = CallProcessMacrosRaw(wrapped.c_str());
    }

    std::string val = CleanResolvedMacroText(raw.c_str());
    if (val.empty() && !raw.empty() && raw.find('{') == std::string::npos &&
        raw != "undefined" && raw != "0" && raw.rfind("ERROR_LANG_", 0) != 0) {
        // Fallback for icon-only macros where stripping [...] left no plain text.
        char c[1024];
        CleanTextForSpeech(raw.c_str(), c, sizeof(c));
        val = c;
    }
    if (!dynamicToken) {
        std::lock_guard<std::mutex> lk(g_gameTokenCacheMx);
        g_gameTokenCache[key] = val;
    }
    out = val;
    return !out.empty();
}

static std::string ResolveTutorialString(const char* key) {
    if (!key || !key[0]) return std::string();
    std::string s = CallLczRaw(key);
    if (s.empty()) s = LookupTutorialUiCsv(key);
    return s;
}

static std::string CleanTutorialPiece(const std::string& raw) {
    if (raw.empty()) return std::string();
    char tagsClean[2048];
    char finalBuf[2048];
    const char* subbed = SubstitutePlaceholders(raw.c_str());
    CleanTextForSpeech(subbed ? subbed : raw.c_str(), tagsClean, sizeof(tagsClean));
    CleanKeyPlaceholders(tagsClean, finalBuf, sizeof(finalBuf));
    return TrimTutorialWhitespace(finalBuf);
}

static double TutorialInstId() {
    if (g_objIdx_tutorialmsg < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_tutorialmsg);
}

static bool EnsureTutorialCached(double instId) {
    if (instId <= 0) return false;
    int tid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "tid", -1);
    if (instId == g_tutCachedInst && tid == g_tutCachedTid &&
        (!g_tutCachedTitle.empty() || !g_tutCachedParas.empty())) {
        return true;
    }

    const TutorialKeyEntry* entry = LookupTutorialKeys(tid);
    std::string rawTitle;
    const char* liveTitle = ReadInstanceString(g_savedSelf, g_savedOther, instId, "title");
    if (liveTitle && liveTitle[0] && strncmp(liveTitle, "L_TUTORIAL_", 11) != 0) {
        rawTitle = liveTitle;
    } else if (entry && entry->titleKey) {
        rawTitle = ResolveTutorialString(entry->titleKey);
        if (rawTitle.empty() && tid == 58) {
            // SiralimUltimate.exe uses L_TUTORIAL_CODEX2 for tid=58, which is missing from ui.csv
            rawTitle = ResolveTutorialString("L_TUTORIAL_CODEX");
        }
    }

    std::string rawBody;
    if (entry && entry->bodyKey) {
        rawBody = ResolveTutorialString(entry->bodyKey);
    }

    std::string cleanTitle = CleanTutorialPiece(rawTitle);
    std::vector<std::string> rawParas = SplitTutorialParagraphs(rawBody);
    std::vector<std::string> cleanParas;
    cleanParas.reserve(rawParas.size());
    for (const std::string& p : rawParas) {
        std::string cp = CleanTutorialPiece(p);
        if (!cp.empty()) cleanParas.push_back(cp);
    }

    g_tutCachedInst  = instId;
    g_tutCachedTid   = tid;
    g_tutCachedTitle = cleanTitle;
    g_tutCachedParas = cleanParas;

    if (!cleanTitle.empty() || !cleanParas.empty()) {
        g_lastTutorialTitle = cleanTitle;
        g_lastTutorialParas = cleanParas;
        DebugLog("[TUTORIAL] Cached inst=%.0f tid=%d title=\"%s\" paras=%d",
                 instId, tid, cleanTitle.c_str(), (int)cleanParas.size());
        return true;
    }
    return false;
}

static bool NavOwnsTutorial() {
    if (!g_navEnabled) return false;
    double id = TutorialInstId();
    if (id <= 0) return false;
    int tid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "tid", -1);
    if (tid >= 0) return true;
    const char* liveTitle = ReadInstanceString(g_savedSelf, g_savedOther, id, "title");
    return (liveTitle && liveTitle[0] != '\0');
}

static std::string TutorialNodeId(double instId, int idx) {
    std::string base = "tut:" + std::to_string((long long)instId) + ":";
    if (idx <= 0) return base + "full";
    return base + "p" + std::to_string(idx);
}

static void TutorialBuild(graph::GraphBuilder& b) {
    double instId = TutorialInstId();
    if (instId <= 0) return;
    EnsureTutorialCached(instId);

    std::string heading = FormatTutorialHeading(g_tutCachedTitle);
    std::string fullBody = FormatTutorialBodyForSpeech(g_tutCachedParas, /*includeCloseHint=*/true);
    int paraCount = (int)g_tutCachedParas.size();

    b.PushContext(heading);
    b.SuppressChildPositions();

    // Node 0: Full tutorial body (spoken automatically on open)
    {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement::Fixed(fullBody, graph::kind::Label));
        b.Add(graph::ControlId::Structural(TutorialNodeId(instId, 0)), vt);
    }

    // Nodes 1..N: Individual paragraphs for optional Up/Down review on multi-paragraph tutorials
    if (paraCount > 1) {
        for (int i = 1; i <= paraCount; i++) {
            std::string pText = TrFmt(MSTR_PARAGRAPH_NUM, TrPosOf(i, paraCount)) +
                                ". " + g_tutCachedParas[i - 1];
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement::Fixed(pText, graph::kind::Label));
            b.Add(graph::ControlId::Structural(TutorialNodeId(instId, i)), vt);
        }
    }

    b.PopContext();
}

static int PollTutorialKey() {
    if      ((GetAsyncKeyState(VK_UP) & 0x8000)    || (GetAsyncKeyState('W') & 0x8000)) return 1;
    else if ((GetAsyncKeyState(VK_DOWN) & 0x8000)  || (GetAsyncKeyState('S') & 0x8000)) return 2;
    else if ((GetAsyncKeyState(VK_HOME) & 0x8000)  || (GetAsyncKeyState(VK_LEFT) & 0x8000) || (GetAsyncKeyState('A') & 0x8000)) return 3;
    else if ((GetAsyncKeyState(VK_SPACE) & 0x8000) || (GetAsyncKeyState(VK_RIGHT) & 0x8000) || (GetAsyncKeyState('D') & 0x8000)) return 4;
    return 0;
}

static void TutorialSync(bool immediate) {
    if (!g_navigator) return;
    double instId = TutorialInstId();
    if (instId <= 0) return;
    EnsureTutorialCached(instId);

    // Immediate open OR back-to-back tutorial swap without an empty frame in between
    if (immediate || instId != g_tutSyncedInst) {
        g_tutSyncedInst = instId;
        g_tutCurIdx     = 0;
        g_tutHeldKey    = PollTutorialKey();
        g_tutHoldFrames = 0;
        // If player was holding a movement key when the tutorial appeared, ignore until released
        // so walking into a tutorial trigger never cuts off the announcement.
        g_tutIgnoreHeld = (g_tutHeldKey != 0);
        g_navigator->SyncToStructural(graph::ControlId::Structural(TutorialNodeId(instId, 0)));
        return;
    }

    int curKey = PollTutorialKey();
    if (g_tutIgnoreHeld) {
        if (curKey == 0) {
            g_tutIgnoreHeld = false;
            g_tutHeldKey = 0;
            g_tutHoldFrames = 0;
        }
        return;
    }

    bool fire = false;
    if (curKey == 0) {
        g_tutHeldKey = 0;
        g_tutHoldFrames = 0;
    } else if (curKey != g_tutHeldKey) {
        g_tutHeldKey = curKey;
        g_tutHoldFrames = 0;
        fire = true;
    } else {
        g_tutHoldFrames++;
        if (g_tutHoldFrames >= 22 && (g_tutHoldFrames - 22) % 6 == 0)
            fire = true;
    }
    if (!fire) return;

    int paraCount = (int)g_tutCachedParas.size();
    int maxIdx = (paraCount > 1) ? paraCount : 0;

    if (curKey == 3) {
        // Home / Left / A: jump back to full tutorial (syncing kernel cursor if needed)
        if (g_tutCurIdx != 0) {
            g_tutCurIdx = 0;
            g_navigator->SyncToStructural(graph::ControlId::Structural(TutorialNodeId(instId, 0)));
        } else {
            std::string full = FormatTutorialHeading(g_tutCachedTitle);
            if (!full.empty() && full.back() != '.' && full.back() != '!' && full.back() != '?') full.push_back('.');
            full += " " + FormatTutorialBodyForSpeech(g_tutCachedParas, /*includeCloseHint=*/true);
            SpeakText(full.c_str(), true);
        }
        return;
    }

    if (curKey == 4) {
        // Space / Right / D: re-read current node
        if (g_tutCurIdx <= 0 || paraCount <= 1) {
            std::string full = FormatTutorialHeading(g_tutCachedTitle);
            if (!full.empty() && full.back() != '.' && full.back() != '!' && full.back() != '?') full.push_back('.');
            full += " " + FormatTutorialBodyForSpeech(g_tutCachedParas, /*includeCloseHint=*/true);
            SpeakText(full.c_str(), true);
        } else {
            std::string pText = TrFmt(MSTR_PARAGRAPH_NUM, TrPosOf(g_tutCurIdx, paraCount)) +
                                ". " + g_tutCachedParas[g_tutCurIdx - 1];
            SpeakText(pText.c_str(), true);
        }
        return;
    }

    if (maxIdx == 0) {
        // Single-paragraph tutorial: Up/Down simply re-reads the full tutorial cleanly
        std::string full = FormatTutorialHeading(g_tutCachedTitle);
        if (!full.empty() && full.back() != '.' && full.back() != '!' && full.back() != '?') full.push_back('.');
        full += " " + FormatTutorialBodyForSpeech(g_tutCachedParas, /*includeCloseHint=*/true);
        SpeakText(full.c_str(), true);
        return;
    }

    int nextIdx = g_tutCurIdx;
    if (curKey == 1) { // Up / W
        if (g_tutCurIdx <= 0) { SpeakText(Tr(MSTR_TOP), true); return; }
        nextIdx = g_tutCurIdx - 1;
    } else if (curKey == 2) { // Down / S
        if (g_tutCurIdx >= maxIdx) { SpeakText(Tr(MSTR_BOTTOM), true); return; }
        nextIdx = g_tutCurIdx + 1;
    }

    if (nextIdx != g_tutCurIdx) {
        g_tutCurIdx = nextIdx;
        g_navigator->SyncToStructural(graph::ControlId::Structural(TutorialNodeId(instId, g_tutCurIdx)));
    }
}

static void RegisterTutorialScreen(nav::ScreenManager& mgr) {
    g_tutorialScreen.ScreenName = "";
    g_tutorialScreen.Layer      = 25;   // Topmost modal above menus, item lists, and artifact boxes
    g_tutorialScreen.LiveWatch  = false;
    g_tutorialScreen.IsActive   = []() -> bool { return NavOwnsTutorial(); };
    g_tutorialScreen.Build      = TutorialBuild;
    g_tutorialScreen.OnPush     = []() {
        g_tutCachedInst = -1; g_tutCachedTid = -999;
        g_tutSyncedInst = -1; g_tutCurIdx = 0;
        g_tutHeldKey = 0; g_tutHoldFrames = 0; g_tutIgnoreHeld = false;
    };
    g_tutorialScreen.OnPop      = []() {
        g_tutSyncedInst = -1; g_tutCurIdx = 0;
        g_tutHeldKey = 0; g_tutHoldFrames = 0; g_tutIgnoreHeld = false;
    };
    g_tutorialScreen.OnFocus    = []() { TutorialSync(true); };
    g_tutorialScreen.OnUpdate   = []() { TutorialSync(false); };
    mgr.Register(&g_tutorialScreen);
}

// ============================================================
// Achievements Browser (obj_achievemenu) — graph-a11y kernel port (reworked 2026-12-26).
// The game's list lives in `ach` (1-based, ach[0] = count; Draw shows 9 per page:
// focus = (page-1)*9 + i) and the game itself only pages with Left/Right (A/D).
// For a screen reader that paging is awkward, so the mod presents the WHOLE category as one
// continuous list: Up/Down (W/S) step through every achievement ("N of total") across page
// boundaries, Space re-reads, Home/End jump to first/last. Left/Right still flip the game's page;
// the cursor then jumps to that page's first achievement and the page number is spoken.
// One node is declared per frame (the focused achievement) with its own position text and no
// live-watch, so each move is spoken exactly once (the old per-page build double-read every item).
// ============================================================
static nav::Screen g_achieveMenuScreen;
static double g_achSyncedInst  = -1;
static int    g_achSyncedPage  = -1;
static int    g_achCurIdx      = 1;     // 1-based index into `ach` (whole category)
static int    g_achHeldKey     = 0;
static int    g_achHoldFrames  = 0;
static bool   g_achIgnoreHeld  = false;

static double AchieveMenuInstId() {
    if (!g_navEnabled || g_objIdx_achievemenu < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_achievemenu);
}
static bool NavOwnsAchieveMenu() { return AchieveMenuInstId() > 0; }

static std::string AchieveMenuCategoryName(double instId) {
    if (g_fn_variable_global_get && GlobalExists("filter")) {
        RefString ref; RValue arg; MakeStringRValue(&arg, &ref, "filter");
        RValue val; memset(&val, 0, sizeof(val));
        g_fn_variable_global_get(val, g_savedSelf, g_savedOther, 1, &arg);
        if ((val.kind & 0x1F) == KIND_STRING) {
            const char* s = RValueToString(val);
            if (s && s[0]) {
                char cleaned[256]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
                if (cleaned[0]) return std::string(cleaned);
            }
        }
    }
    int cat = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "cat", 0.0);
    static const ModStrId kCats[11] = {
        MSTR_ACH_CAT_ALL, MSTR_SCR_CHARACTER, MSTR_WORD_CREATURES, MSTR_ACH_CAT_ITEMS, MSTR_GODS_FAVOR,
        MSTR_ACH_CAT_BATTLES, MSTR_ACH_CAT_REALMS, MSTR_WORD_CASTLE, MSTR_ACH_CAT_STORY, MSTR_ACH_CAT_MASTERS, MSTR_ACH_HDR
    };
    if (cat >= 0 && cat < 11) return std::string(Tr(kCats[cat]));
    return Tr(MSTR_ACH_HDR);
}

// Total achievements in the open category (ach[0]).
static int AchieveMenuTotal(double instId) {
    int n = ReadInstanceArrayInt(instId, "ach", 0, 0);
    return (n < 0 || n > 100000) ? 0 : n;
}

// Read the achievement at 1-based category index `focus` (independent of the game's page).
static std::string AchieveMenuReadItem(double instId, int focus) {
    int achieveId = ReadInstanceArrayInt(instId, "ach", focus, -1);
    if (achieveId < 0) return std::string();

    std::string name, desc;
    int reward = 0;
    long long cur = 0, goal = 0;
    if (g_fn_variable_global_get && GlobalExists("achieve")) {
        RefString ref; RValue arg; MakeStringRValue(&arg, &ref, "achieve");
        RValue tbl; memset(&tbl, 0, sizeof(tbl));
        g_fn_variable_global_get(tbl, g_savedSelf, g_savedOther, 1, &arg);
        RValue row;
        if (tbl.kind == KIND_ARRAY && ReadArrayElement(tbl, achieveId, row) && row.kind == KIND_ARRAY) {
            RValue e0, e1, e2, e4, e5;
            if (ReadArrayElement(row, 0, e0) && (e0.kind & 0x1F) == KIND_STRING) {
                const char* s = RValueToString(e0);
                if (s && s[0]) { char c[256]; CleanTextForSpeech(s, c, sizeof(c)); name = c; }
            }
            if (ReadArrayElement(row, 1, e1) && (e1.kind & 0x1F) == KIND_STRING) {
                const char* s = RValueToString(e1);
                if (s && s[0]) { char c[1024]; CleanTextForSpeech(s, c, sizeof(c)); desc = c; }
            }
            if (ReadArrayElement(row, 2, e2)) reward = (int)RValueToDouble(e2);
            if (ReadArrayElement(row, 4, e4)) cur    = (long long)RValueToDouble(e4);
            if (ReadArrayElement(row, 5, e5)) goal   = (long long)RValueToDouble(e5);
        }
    }
    RValue aidRv; MakeRealRValue(&aidRv, (double)achieveId);
    bool done = CallYYCScriptReal1(g_fn_scr_AchievementDone, aidRv, 0.0) > 0.5;
    if (!done && goal > 0 && cur >= goal) done = true;
    return FormatAchievementEntry(name, desc, reward, cur, goal, done);
}

static std::string AchieveMenuLine(double instId, int focus, int total) {
    std::string s = AchieveMenuReadItem(instId, focus);
    if (s.empty()) s = TrFmt(MSTR_ACHIEVEMENT_NUM, std::to_string(focus));
    if (total > 1) s += ", " + TrPosOf(focus, total);
    return s;
}

static void AchieveMenuBuild(graph::GraphBuilder& b) {
    double instId = AchieveMenuInstId();
    if (instId <= 0) return;
    int total = AchieveMenuTotal(instId);

    b.PushContext(AchieveMenuCategoryName(instId));
    graph::NodeVtable vt;
    vt.SpeaksOwnPosition = true;
    if (total <= 0) {
        vt.Announcements.push_back(graph::NodeAnnouncement::Fixed(
            Tr(MSTR_NO_ACH_CAT), graph::kind::Label));
        b.Add(graph::ControlId::Structural("ach:none"), vt);
    } else {
        int idx = g_achCurIdx;
        if (idx < 1) idx = 1;
        if (idx > total) idx = total;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [idx]() -> std::string {
                double id = AchieveMenuInstId();
                if (id <= 0) return std::string();
                return AchieveMenuLine(id, idx, AchieveMenuTotal(id));
            }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("ach:" + std::to_string(idx)), vt);
    }
    b.PopContext();
}

// 1 = up, 2 = down, 3 = re-read, 4 = home, 5 = end
static int PollAchieveMenuKey() {
    if      ((GetAsyncKeyState(VK_UP) & 0x8000)    || (GetAsyncKeyState('W') & 0x8000)) return 1;
    else if ((GetAsyncKeyState(VK_DOWN) & 0x8000)  || (GetAsyncKeyState('S') & 0x8000)) return 2;
    else if (GetAsyncKeyState(VK_SPACE) & 0x8000) return 3;
    else if (GetAsyncKeyState(VK_HOME) & 0x8000)  return 4;
    else if (GetAsyncKeyState(VK_END) & 0x8000)   return 5;
    return 0;
}

static void AchieveMenuFocus(int idx) {
    g_achCurIdx = idx;
    g_navigator->SyncToStructural(graph::ControlId::Structural("ach:" + std::to_string(idx)));
}

static void AchieveMenuSync(bool immediate) {
    if (!g_navigator) return;
    double instId = AchieveMenuInstId();
    if (instId <= 0) return;

    int page  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "page", 1.0);
    int pages = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1.0);
    int total = AchieveMenuTotal(instId);
    if (page < 1) page = 1;
    int pageFirst = (page - 1) * 9 + 1;
    if (pageFirst > total) pageFirst = 1;

    if (immediate || instId != g_achSyncedInst) {
        g_achSyncedInst = instId;
        g_achSyncedPage = page;
        g_achHeldKey    = PollAchieveMenuKey();
        g_achHoldFrames = 0;
        g_achIgnoreHeld = (g_achHeldKey != 0);
        AchieveMenuFocus(pageFirst);
        return;
    }
    if (page != g_achSyncedPage) {
        // The game flipped the page (Left/Right): land on that page's first achievement.
        g_achSyncedPage = page;
        if (total > 0) {
            if (pages > 1)
                SpeakText(TrPageOf(page, pages).c_str(), true);
            AchieveMenuFocus(pageFirst);
        }
        return;
    }

    int curKey = PollAchieveMenuKey();
    if (g_achIgnoreHeld) {
        if (curKey == 0) { g_achIgnoreHeld = false; g_achHeldKey = 0; g_achHoldFrames = 0; }
        return;
    }

    bool fire = false;
    if (curKey == 0) {
        g_achHeldKey = 0;
        g_achHoldFrames = 0;
    } else if (curKey != g_achHeldKey) {
        g_achHeldKey = curKey;
        g_achHoldFrames = 0;
        fire = true;
    } else {
        g_achHoldFrames++;
        if (curKey <= 2 && g_achHoldFrames >= 22 && (g_achHoldFrames - 22) % 6 == 0)
            fire = true;
    }
    if (!fire || total <= 0) return;
    if (g_achCurIdx > total) g_achCurIdx = total;

    if (curKey == 3) {
        SpeakText(AchieveMenuLine(instId, g_achCurIdx, total).c_str(), true);
        return;
    }
    int nextIdx = g_achCurIdx;
    if (curKey == 1) {
        if (g_achCurIdx <= 1) { SpeakText(Tr(MSTR_TOP), true); return; }
        nextIdx = g_achCurIdx - 1;
    } else if (curKey == 2) {
        if (g_achCurIdx >= total) { SpeakText(Tr(MSTR_BOTTOM), true); return; }
        nextIdx = g_achCurIdx + 1;
    } else if (curKey == 4) {
        nextIdx = 1;
    } else if (curKey == 5) {
        nextIdx = total;
    }
    if (nextIdx != g_achCurIdx) AchieveMenuFocus(nextIdx);
}

static void RegisterAchieveMenuScreen(nav::ScreenManager& mgr) {
    g_achieveMenuScreen.ScreenName = "";
    g_achieveMenuScreen.Layer      = 15;
    g_achieveMenuScreen.LiveWatch  = false;   // own position text; no live re-reads (caused repeats)
    g_achieveMenuScreen.IsActive   = []() -> bool { return NavOwnsAchieveMenu(); };
    g_achieveMenuScreen.Build      = AchieveMenuBuild;
    g_achieveMenuScreen.OnPush     = []() {
        g_achSyncedInst = -1; g_achSyncedPage = -1; g_achCurIdx = 1;
        g_achHeldKey = 0; g_achHoldFrames = 0; g_achIgnoreHeld = false;
    };
    g_achieveMenuScreen.OnPop      = []() {
        g_achSyncedInst = -1; g_achSyncedPage = -1; g_achCurIdx = 1;
        g_achHeldKey = 0; g_achHoldFrames = 0; g_achIgnoreHeld = false;
    };
    g_achieveMenuScreen.OnFocus    = []() { AchieveMenuSync(true); };
    g_achieveMenuScreen.OnUpdate   = []() { AchieveMenuSync(false); };
    mgr.Register(&g_achieveMenuScreen);
}

// Page header helper shared by obj_anointments and obj_mastery
static std::string PagedScreenHeader(double instId, const char* title) {
    int page  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    int pages = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1.0);
    if (pages > 1) {
        return std::string(title) + ", " + TrPageOf(page, pages);
    }
    return std::string(title);
}

static std::string AnointmentsHeader(double instId) { return PagedScreenHeader(instId, Tr(MSTR_SCR_ANOINTMENTS)); }
static std::string MasteryHeader(double instId)     { return PagedScreenHeader(instId, Tr(MSTR_SCR_MASTERY)); }

// Custom readout for obj_mastery: reads items[(pageSelected-1)*itemsperpage + itemSelected] -> race + kills
static std::string MasteryReadout(double instId) {
    int sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", 1.0);
    int page  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    int perPg = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 12.0);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPg < 1) perPg = 12;
    int idx = (page - 1) * perPg + sel;
    RValue arr;
    if (!ReadInstanceArray(instId, "items", arr) || arr.kind != KIND_ARRAY) return std::string();
    RValue el;
    if (!ReadArrayElement(arr, idx, el) || (el.kind & 0x1F) == KIND_UNDEFINED) return std::string();

    std::string rname;
    if ((el.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(el);
        if (s && s[0]) { char c[256]; CleanTextForSpeech(s, c, sizeof(c)); rname = c; }
    } else {
        RValue trueRv;  memset(&trueRv, 0, sizeof(trueRv));   trueRv.kind  = KIND_BOOL; trueRv.val  = 1.0;
        RValue falseRv; memset(&falseRv, 0, sizeof(falseRv)); falseRv.kind = KIND_BOOL; falseRv.val = 0.0;
        if (g_fn_scr_LangRace) rname = CallYYCScriptString3(g_fn_scr_LangRace, el, trueRv, falseRv);
        if (rname.empty()) {
            const char* art = ReadInstanceString(g_savedSelf, g_savedOther, instId, "art");
            if (art && art[0]) { char c[256]; CleanTextForSpeech(art, c, sizeof(c)); rname = c; }
        }
        if (rname.empty()) rname = TrFmt(MSTR_RACE_NUM, std::to_string((int)RValueToDouble(el)));
    }
    int kills = (int)CallYYCScriptReal1(g_fn_scr_MasterKills, el, 0.0);
    return FormatMasteryRankText(rname, kills);
}

static std::string AchieveFilterHeader(double) { return Tr(MSTR_SCR_ACH_FILTER); }

static ListScreenDesc g_anointmentsScreen   = { "", &g_objIdx_anointments,   "anoint", 15, true,  "selstr", "itemsonpage", nullptr,        AnointmentsHeader   };
static ListScreenDesc g_masteryScreen       = { "", &g_objIdx_mastery,       "mast",   15, true,  nullptr,  "itemsonpage", MasteryReadout, MasteryHeader       };
static ListScreenDesc g_achieveFilterScreen = { "", &g_objIdx_achievefilter, "achflt", 16, false, nullptr,  nullptr,       nullptr,        AchieveFilterHeader };

// --- Shop (obj_shop: God Shops, Everett, Merchants, Tavern, etc.) ----------
// Verified from obj_shop_Draw_64 (0x1475c5e50):
//   - .cur_name / .cur_amt: shop currency name & owned amount
//   - .items[1..N], .names[1..N], .cost[1..N], .desc[1..N]: 1-based parallel arrays
//   - .itemselected (1..itemsonpage), .pageSelected (1..pages), .itemsperpage (18)
//   - .name / .costs / .cstr / .item are loop scratch vars (always stuck on the last item drawn!)
//     so we ALWAYS index directly by idx = (pageSelected - 1) * itemsperpage + itemselected.
static ListScreenDesc g_shopScreen;
static double g_shopOpenInst  = -1;
static int    g_shopOpenFrame = 0;

// Castle NPC shops (Nortah, ...) price items in "all resources": Step_0 sets
// cur_name = "[menu_allresources] " + lcz("L_RESOURCES") and cur_amt = the LOWEST of the five basic
// resources; a purchase needs cost of EACH resource. The cleaned name is just "Resources" (the icon
// that tells sighted players "all five" is stripped), so detect the raw icon tag.
static bool ShopUsesAllResources(double instId) {
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, "cur_name")) return false;
    const char* cn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "cur_name");
    return cn && strstr(cn, "menu_allresources") != nullptr;
}

static std::string ShopAllResourcesHeader() {
    static const struct { const char* global; ModStrId displayId; } kRes[] = {
        { "brimstone", MSTR_RES_BRIMSTONE }, { "crystal", MSTR_RES_CRYSTAL }, { "essence", MSTR_RES_ESSENCE },
        { "granite",   MSTR_RES_GRANITE   }, { "ppower",  MSTR_RES_POWER   },
    };
    std::string out = Tr(MSTR_SCR_SHOP_5RES);
    std::string have;
    for (const auto& r : kRes) {
        std::string v = ReadGlobalNumericText(r.global);
        if (v.empty()) continue;
        if (!have.empty()) have += ", ";
        have += std::string(Tr(r.displayId)) + " " + v;
    }
    if (!have.empty()) out += " " + TrFmt(MSTR_YOU_HAVE_CORES, have);
    return out;
}

static std::string ShopHeader(double instId) {
    if (ShopUsesAllResources(instId)) return ShopAllResourcesHeader();
    std::string curName;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "cur_name")) {
        const char* cn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "cur_name");
        if (cn && cn[0]) {
            char cleaned[256]; CleanTextForSpeech(cn, cleaned, sizeof(cleaned));
            curName = cleaned;
        }
    }
    std::string curAmt;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "cur_amt")) {
        RValue getArgs[2]; RefString kref;
        MakeRealRValue(&getArgs[0], instId);
        MakeStringRValue(&getArgs[1], &kref, "cur_amt");
        RValue val; memset(&val, 0, sizeof(val));
        g_fn_variable_instance_get(val, g_savedSelf, g_savedOther, 2, getArgs);
        if (val.kind == KIND_STRING) {
            const char* s = RValueToString(val);
            if (s && s[0]) curAmt = s;
        } else if (val.kind != KIND_UNDEFINED && val.kind != KIND_ARRAY) {
            curAmt = std::to_string((long long)RValueToDouble(val));
        }
    }
    if (!curName.empty() && !curAmt.empty()) return std::string(Tr(MSTR_SCR_SHOP)) + ". " + curName + ": " + curAmt;
    if (!curName.empty()) return std::string(Tr(MSTR_SCR_SHOP)) + ". " + curName;
    return Tr(MSTR_SCR_SHOP);
}

static std::string ShopReadout(double instId) {
    static double      s_lastInst    = -1;
    static std::string s_lastReadout;
    static double      s_descInst    = -1;
    static int         s_descIdx     = -1;
    static std::string s_descCached;
    static std::string s_traitCached;
    static double      s_pgInst      = -1;
    static int         s_pgNum       = -1;
    static int         s_pgSel       = -1;
    static double      s_sortInst    = -1;
    static std::string s_sortName;
    static int         s_sortPage    = -1;
    static int         s_sortSel     = -1;

    if (instId != s_lastInst) {
        s_lastInst = instId;
        s_lastReadout.clear();
        s_descInst = -1;
        s_descIdx  = -1;
        s_descCached.clear();
        s_traitCached.clear();
    }

    int onPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 0);
    if (onPage <= 0) {
        s_lastReadout = Tr(MSTR_SCR_SHOP_EMPTY);
        return s_lastReadout;
    }

    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemselected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (sel < 1) sel = 1;
    if (sel > onPage) sel = onPage;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;

    if (g_shopScreen.syncedSel > 0 && sel != g_shopScreen.syncedSel && !s_lastReadout.empty())
        return s_lastReadout;

    int idx = (page - 1) * perPage + sel;

    // 1. Item name from names[idx] (fallback: inv_ItemGetName(items[idx]))
    std::string itemName = ReadPagedArrayEntry(instId, "names", page, perPage, sel);
    RValue itemRv; memset(&itemRv, 0, sizeof(itemRv));
    bool hasItem = ReadPagedItemRValue(instId, "items", page, perPage, sel, itemRv);
    double itemInst = hasItem ? RValueToDouble(itemRv) : -1.0;
    if (itemName.empty() && hasItem) {
        itemName = CallInvItemScript(g_fn_inv_ItemGetName, itemRv);
        if (itemName.empty() && itemInst > 100000.0) itemName = ResolveItemInstanceName(itemInst);
    }
    if (!itemName.empty() && itemInst > 100000.0 && InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "spellid")) {
        std::string gc = ResolveSpellGemClass(itemInst);
        if (!gc.empty() && itemName.find(gc) == std::string::npos) itemName += ", " + gc;
    }

    // 2. Price from cost[idx] + currency name
    std::string costStr;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "cost")) {
        RValue cArr;
        if (ReadInstanceArray(instId, "cost", cArr) && cArr.kind == KIND_ARRAY) {
            RValue cEl;
            if (ReadArrayElement(cArr, idx, cEl)) {
                if (cEl.kind == KIND_STRING) {
                    const char* s = RValueToString(cEl);
                    if (s && s[0]) costStr = s;
                } else if (cEl.kind != KIND_UNDEFINED && cEl.kind != KIND_ARRAY) {
                    costStr = std::to_string((long long)RValueToDouble(cEl));
                }
            }
        }
    }
    std::string curName;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "cur_name")) {
        const char* cn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "cur_name");
        if (cn && cn[0]) {
            char cleaned[256]; CleanTextForSpeech(cn, cleaned, sizeof(cleaned));
            curName = cleaned;
        }
    }
    if (ShopUsesAllResources(instId)) curName = Tr(MSTR_OF_EACH_RES);

    // 3. Description (cached per (instId, idx) to avoid redundant YYC script calls)
    if (instId != s_descInst || idx != s_descIdx) {
        s_descInst = instId;
        s_descIdx  = idx;
        s_descCached.clear();
        s_traitCached.clear();
        if (hasItem) {
            s_descCached = CallInvItemScript(g_fn_inv_ItemGetDescription, itemRv);
        }
        if (s_descCached.empty()) {
            s_descCached = ReadPagedArrayEntry(instId, "desc", page, perPage, sel);
        }
        // For Creature Mana items, also include the creature's trait (mirrors obj_shop_Draw_64)
        if (itemInst > 100000.0 &&
            (s_descCached.find("Mana") != std::string::npos ||
             s_descCached.find(Tr(MSTR_MANA_WORD)) != std::string::npos) &&
            InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "param")) {
            int cid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "param", -1);
            if (cid >= 0) {
                std::string tn, td;
                if (ReadCreatureTrait(cid, tn, td)) {
                    s_traitCached = std::string(Tr(MSTR_WORD_TRAIT)) + ": " + tn;
                    if (!td.empty()) {
                        if (!tn.empty()) s_traitCached += ": ";
                        s_traitCached += td;
                    }
                }
            }
        }
    }

    std::string out = FormatShopItemReadout(itemName, costStr, curName, s_descCached, s_traitCached);

    // 4. Sort mode change announcement (F key)
    std::string sortPrefix;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "sortname")) {
        const char* sn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "sortname");
        if (sn && sn[0]) {
            char cleaned[128]; CleanTextForSpeech(sn, cleaned, sizeof(cleaned));
            std::string curSort(cleaned);
            if (instId != s_sortInst) {
                s_sortInst = instId; s_sortName = curSort; s_sortPage = -1; s_sortSel = -1;
            } else if (!curSort.empty() && curSort != s_sortName) {
                s_sortName = curSort; s_sortPage = page; s_sortSel = sel;
            }
            if (instId == s_sortInst && page == s_sortPage && sel == s_sortSel && !s_sortName.empty())
                sortPrefix = "Sorted by " + s_sortName + ". ";
        }
    }

    if (pages > 1) {
        if (instId != s_pgInst || page != s_pgNum) {
            s_pgInst = instId; s_pgNum = page; s_pgSel = sel;
        }
        if (instId == s_pgInst && page == s_pgNum && sel == s_pgSel)
            out = "Page " + std::to_string(page) + " of " + std::to_string(pages) + ". " + out;
    }
    if (!sortPrefix.empty()) out = sortPrefix + out;
    s_lastReadout = out;
    return out;
}

static bool NavOwnsShop() {
    if (!g_navEnabled || g_objIdx_shop < 0) return false;
    double id = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_shop);
    if (id <= 0) { g_shopOpenInst = -1; g_shopOpenFrame = 0; return false; }
    if (id != g_shopOpenInst) { g_shopOpenInst = id; g_shopOpenFrame = g_frameCount; }
    // Wait 2 frames for Draw_64 to populate itemsonpage, names, cost, cur_name/cur_amt.
    if (g_frameCount - g_shopOpenFrame < 2) return false;
    return true;
}

static void RegisterShopScreen(nav::ScreenManager& mgr) {
    g_shopScreen.screenName = "";
    g_shopScreen.objIdx     = &g_objIdx_shop;
    g_shopScreen.idPrefix   = "shop";
    g_shopScreen.layer      = 15;
    g_shopScreen.descMode   = true;
    g_shopScreen.descVar    = nullptr;
    g_shopScreen.countVar   = "itemsonpage";
    g_shopScreen.descFn     = ShopReadout;
    g_shopScreen.headerFn   = ShopHeader;
    RegisterListScreen(mgr, &g_shopScreen);
    g_shopScreen.screen.IsActive = []() -> bool { return NavOwnsShop(); };
}

// --- Spell Gem Modification (obj_gemmod: Enchant / Disenchant / Upgrade) ---
// Verified from obj_gemmod_Draw_64 (0x146e76eb0):
//   - mode 0 = Enchant (stage 0: gems[menuSelected], stage 1: props[menuSelected2])
//   - mode 1 = Disenchant (stage 0: gems[menuSelected], stage 1: gem properties via propselected)
//   - mode 2 = Upgrade (stage 0: gems[menuSelected], .cost Crystal)
static nav::Screen g_gemmodScreen;
static int g_gmLastStage   = -1;
static int g_gmSyncedSel   = -999;
static int g_gmRawSel      = -999;
static int g_gmSettle      = 0;
static double g_gmOpenInst = -1;
static int g_gmOpenFrame   = 0;
static std::string g_gmLastReadout;
static std::string g_gmLastCrystal;
static int g_gmCrystalChangeFrame = -999;

static double GemModInstId() {
    if (!g_navEnabled || g_objIdx_gemmod < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_gemmod);
}

static bool NavOwnsGemMod() {
    double id = GemModInstId();
    if (id <= 0) { g_gmOpenInst = -1; g_gmOpenFrame = 0; return false; }
    if (id != g_gmOpenInst) { g_gmOpenInst = id; g_gmOpenFrame = g_frameCount; }
    if (g_frameCount - g_gmOpenFrame < 2) return false;
    return true;
}

static int GemModDisenchantPropCount(double instId) {
    double gemInst = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "gem", -1);
    if (gemInst <= 100000.0 || !InstanceVarExists(g_savedSelf, g_savedOther, gemInst, "properties_type"))
        return 1;
    RValue arr;
    if (!ReadInstanceArray(gemInst, "properties_type", arr) || arr.kind != KIND_ARRAY) return 1;
    int cnt = 0;
    for (int i = 1; i <= 10; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el)) break;
        if ((int)RValueToDouble(el) >= 0) cnt++;
    }
    return cnt > 0 ? cnt : 1;
}

static std::string GemModReadout(double instId, int mode, int stage) {
    static double      s_pgInst   = -1;
    static int         s_pgNum    = -1;
    static int         s_pgSel    = -1;
    static int         s_pgStage  = -1;
    static double      s_sortInst = -1;
    static std::string s_sortName;
    static int         s_sortPage = -1;
    static int         s_sortSel  = -1;

    int liveSel = 1;
    if (stage == 0) {
        liveSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    } else if (mode == 0) {
        liveSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected2", 1);
    } else {
        liveSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "propselected", 1);
    }
    if (g_gmSyncedSel > 0 && liveSel != g_gmSyncedSel && !g_gmLastReadout.empty())
        return g_gmLastReadout;

    // Hold 2 frames when Crystal changes (e.g. after upgrading a gem) so .rstr and crystal settle together.
    std::string curCrys = ReadGlobalNumericText("crystal");
    if (!g_gmLastCrystal.empty() && curCrys != g_gmLastCrystal) {
        g_gmLastCrystal = curCrys;
        g_gmCrystalChangeFrame = g_frameCount;
    } else if (g_gmLastCrystal.empty()) {
        g_gmLastCrystal = curCrys;
    }
    if (g_frameCount - g_gmCrystalChangeFrame < 2 && !g_gmLastReadout.empty())
        return g_gmLastReadout;

    auto sgetClean = [&](const char* k) -> std::string {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, k);
        if (!s || !s[0]) return std::string();
        char cleaned[1024]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    auto readCostStr = [&]() -> std::string {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, "cost")) return std::string();
        RValue getArgs[2]; RefString kref;
        MakeRealRValue(&getArgs[0], instId);
        MakeStringRValue(&getArgs[1], &kref, "cost");
        RValue val; memset(&val, 0, sizeof(val));
        g_fn_variable_instance_get(val, g_savedSelf, g_savedOther, 2, getArgs);
        if (val.kind == KIND_STRING) {
            const char* s = RValueToString(val);
            if (s && s[0] && strcmp(s, "0") != 0) return std::string(s);
            return std::string();
        }
        long long n = (long long)RValueToDouble(val);
        return (n > 0) ? std::to_string(n) : std::string();
    };

    int pages = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (perPage < 1) perPage = 18;

    if (stage == 0) {
        int onPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 0);
        if (onPage <= 0) {
            g_gmLastReadout = Tr(MSTR_NO_SPELL_GEMS);
            return g_gmLastReadout;
        }
        int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
        if (page < 1) page = 1;

        std::string out = sgetClean("rstr");
        if (out.empty()) {
            double gemInst = ReadPagedItemRef(instId, "gems", page, perPage, liveSel);
            if (gemInst > 100000.0) out = ResolveItemInstanceName(gemInst);
        }
        if (out.empty()) return std::string();

        std::string pstr = sgetClean("pstr");
        if (!pstr.empty() && _stricmp(pstr.c_str(), "none") != 0 && out.find(pstr) == std::string::npos) {
            if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
            out += " " + std::string(Tr(MSTR_WORD_PROPERTIES)) + " " + pstr;
        }

        std::string costStr = readCostStr();
        if (!costStr.empty()) {
            if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
            out += " " + TrFmt(MSTR_COST_LABEL, costStr + " " + std::string(Tr(MSTR_RES_CRYSTAL)));
            if (!curCrys.empty()) out += TrFmt(MSTR_CONV_HAVE, curCrys);
        }

        // Sort mode announcement (F key)
        std::string sortPrefix;
        if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "sortname")) {
            const char* sn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "sortname");
            if (sn && sn[0]) {
                char cleaned[128]; CleanTextForSpeech(sn, cleaned, sizeof(cleaned));
                std::string curSort(cleaned);
                if (instId != s_sortInst) {
                    s_sortInst = instId; s_sortName = curSort; s_sortPage = -1; s_sortSel = -1;
                } else if (!curSort.empty() && curSort != s_sortName) {
                    s_sortName = curSort; s_sortPage = page; s_sortSel = liveSel;
                }
                if (instId == s_sortInst && page == s_sortPage && liveSel == s_sortSel && !s_sortName.empty())
                    sortPrefix = TrFmt(MSTR_SORTING_BY, s_sortName) + " ";
            }
        }

        if (pages > 1) {
            if (instId != s_pgInst || stage != s_pgStage || page != s_pgNum) {
                s_pgInst = instId; s_pgStage = stage; s_pgNum = page; s_pgSel = liveSel;
            }
            if (instId == s_pgInst && stage == s_pgStage && page == s_pgNum && liveSel == s_pgSel)
                out = TrPageOf(page, pages) + ". " + out;
        }
        if (!sortPrefix.empty()) out = sortPrefix + out;
        g_gmLastReadout = out;
        return out;
    }

    // stage >= 1, mode == 0 (Enchant: selecting a property from props[])
    if (mode == 0) {
        int page2 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected2", 1);
        if (page2 < 1) page2 = 1;
        int idx = (page2 - 1) * perPage + liveSel;
        int propId = ReadInstanceArrayInt(instId, "props", idx, -1);
        if (propId < 0) propId = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "prop", -1);

        std::string out;
        if (propId >= 0 && g_fn_inv_SpellGemPropertyString) {
            RValue pRv, neg1Rv;
            MakeRealRValue(&pRv, (double)propId);
            MakeRealRValue(&neg1Rv, -1.0);
            out = CallYYCScriptString2(g_fn_inv_SpellGemPropertyString, pRv, neg1Rv);
        }
        if (out.empty()) out = TrFmt(MSTR_PROPERTY_NUM, std::to_string(liveSel));

        // Check whether this gem can accept the selected property
        double gemInst = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "gem", -1);
        if (propId >= 0 && gemInst > 100000.0 && g_fn_inv_SpellGemCanHaveProperty) {
            RValue gRv, pRv;
            MakeRealRValue(&gRv, gemInst);
            MakeRealRValue(&pRv, (double)propId);
            double canHave = CallYYCScriptReal2(g_fn_inv_SpellGemCanHaveProperty, gRv, pRv, 1.0);
            if (canHave <= 0.0) out += Tr(MSTR_CANNOT_APPLY_GEM);
        }

        // Owned required dust / material count (Draw_64 updates self.have for the selected prop)
        if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "have")) {
            int have = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "have", -1);
            if (have >= 0) {
                std::string matName;
                if (propId >= 0 && g_fn_inv_SpellGemGetMaterialByStat) {
                    RValue pRv; MakeRealRValue(&pRv, (double)propId);
                    int matId = (int)CallYYCScriptReal1(g_fn_inv_SpellGemGetMaterialByStat, pRv, -1.0);
                    if (matId >= 0) matName = ReadMaterialName(matId);
                }
                if (!matName.empty()) {
                    out += TrFmt(MSTR_REQUIRES_X, matName) + TrFmt(MSTR_CONV_HAVE, std::to_string(have));
                } else {
                    out += TrFmt(MSTR_YOU_HAVE_DUST, std::to_string(have));
                }
            }
        }

        if (pages > 1) {
            if (instId != s_pgInst || stage != s_pgStage || page2 != s_pgNum) {
                s_pgInst = instId; s_pgStage = stage; s_pgNum = page2; s_pgSel = liveSel;
            }
            if (instId == s_pgInst && stage == s_pgStage && page2 == s_pgNum && liveSel == s_pgSel)
                out = TrPageOf(page2, pages) + ". " + out;
        }
        g_gmLastReadout = out;
        return out;
    }

    // stage >= 1, mode == 1 (Disenchant: selecting an existing property on gem via propselected)
    double gemInst = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "gem", -1);
    std::string out;
    if (gemInst > 100000.0 && g_fn_inv_SpellGemPropertyString) {
        RValue gRv, slotRv;
        MakeRealRValue(&gRv, gemInst);
        MakeRealRValue(&slotRv, (double)liveSel);
        out = CallYYCScriptString2(g_fn_inv_SpellGemPropertyString, gRv, slotRv);
    }
    if (out.empty()) out = sgetClean("pstr");
    if (out.empty()) out = TrFmt(MSTR_PROPERTY_NUM, std::to_string(liveSel));
    std::string costStr = readCostStr();
    if (!costStr.empty()) {
        if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
        out += " " + TrFmt(MSTR_COST_LABEL, costStr + " " + std::string(Tr(MSTR_RES_CRYSTAL)));
        if (!curCrys.empty()) out += TrFmt(MSTR_CONV_HAVE, curCrys);
    }
    g_gmLastReadout = out;
    return out;
}

static void GemModBuild(graph::GraphBuilder& b) {
    double instId = GemModInstId();
    if (instId <= 0) return;
    int mode  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0);
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0);
    std::string ctx;
    if (stage == 0) {
        ctx = (mode == 1) ? Tr(MSTR_SCR_DISENCHANT_GEM)
            : (mode == 2) ? Tr(MSTR_SCR_UPGRADE_GEM)
                          : Tr(MSTR_SCR_ENCHANT_GEM);
        std::string crys = ReadGlobalNumericText("crystal");
        if (!crys.empty() && mode == 2) ctx += TrFmt(MSTR_CONV_HAVE, crys + " " + std::string(Tr(MSTR_RES_CRYSTAL)));
    } else if (mode == 0) {
        ctx = Tr(MSTR_SCR_SEL_ENCH_PROP);
    } else {
        ctx = Tr(MSTR_SCR_SEL_REM_PROP);
    }

    int count = 1;
    if (stage == 0 || mode == 0) {
        count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 1);
    } else {
        count = GemModDisenchantPropCount(instId);
    }
    if (count < 1) count = 1;

    b.PushContext(ctx);
    for (int i = 1; i <= count; i++) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [mode, stage]() -> std::string {
                double id = GemModInstId();
                return (id > 0) ? GemModReadout(id, mode, stage) : std::string();
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("gm:" + std::to_string(stage) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void GemModSync(bool immediate) {
    if (!g_navigator) return;
    double instId = GemModInstId();
    if (instId <= 0) return;
    int mode  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0);
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0);
    if (stage != g_gmLastStage) {
        g_gmLastStage = stage;
        g_gmSyncedSel = -999;
        g_gmRawSel    = -999;
        g_gmSettle    = 0;
        g_gmLastReadout.clear();
    }
    int sel = 1, count = 1;
    if (stage == 0) {
        sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
        count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 1);
    } else if (mode == 0) {
        sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected2", 1);
        count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 1);
    } else {
        sel   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "propselected", 1);
        count = GemModDisenchantPropCount(instId);
    }
    if (count < 1) count = 1;
    if (sel < 1) sel = 1;
    if (sel > count) sel = count;
    if (!immediate) {
        if (sel != g_gmRawSel) { g_gmRawSel = sel; g_gmSettle = 0; }
        if (sel == g_gmSyncedSel) return;
        if (++g_gmSettle < 2) return;
    }
    g_gmRawSel = sel;
    g_gmSyncedSel = sel;
    g_navigator->SyncToStructural(
        graph::ControlId::Structural("gm:" + std::to_string(stage) + ":" + std::to_string(sel)));
}

static void RegisterGemModScreen(nav::ScreenManager& mgr) {
    g_gemmodScreen.ScreenName = "";
    g_gemmodScreen.Layer      = 15;
    g_gemmodScreen.LiveWatch  = true;
    g_gemmodScreen.IsActive   = []() -> bool { return NavOwnsGemMod(); };
    g_gemmodScreen.Build      = GemModBuild;
    g_gemmodScreen.OnPush     = []() {
        g_gmLastStage = -1; g_gmSyncedSel = -999; g_gmRawSel = -999; g_gmSettle = 0;
        g_gmLastReadout.clear(); g_gmLastCrystal.clear(); g_gmCrystalChangeFrame = -999;
    };
    g_gemmodScreen.OnFocus    = []() { GemModSync(true); };
    g_gemmodScreen.OnUpdate   = []() { GemModSync(false); };
    mgr.Register(&g_gemmodScreen);
}

// --- God Altar Blessings (obj_blessings) -----------------------------------
// Verified from obj_blessings_Draw_64 (0x146a145d0):
//   - .god = god ID, scr_GodLevel(.god) = favor rank
//   - .items[1..N] = blessing strings, paged by pageSelected / pages / itemsperpage, selected by itemSelected
static std::string AltarBlessingsHeader(double instId) {
    int gid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "god", -1);
    const char* gn = (gid >= 0) ? GetGodName(gid) : nullptr;
    std::string out = (gn && gn[0]) ? (std::string(gn) + ", " + std::string(Tr(MSTR_SCR_BLESSINGS))) : std::string(Tr(MSTR_SCR_BLESSINGS));
    if (gid >= 0 && g_fn_scr_GodLevel) {
        RValue gidRv; MakeRealRValue(&gidRv, (double)gid);
        int rank = (int)CallYYCScriptReal1(g_fn_scr_GodLevel, gidRv, -1.0);
        if (rank >= 0) out += ". " + TrFmt(MSTR_FAVOR_RANK, std::to_string(rank));
    }
    return out;
}

// obj_blessings (God Altar "Blessings", or E on a god in Codex -> Blessings of the Gods) has NO
// Up/Down in the game: items[0] = count, items[1..N] = unlocked blessing names (scr_BlessingName),
// shown 20 per page and paged with A/D. Like the achievements browser, the mod owns a cursor over the
// whole list: Up/Down (W/S) read each blessing "N of total", Space re-reads, Home/End jump; A/D still
// page the game and land on that page's first blessing. Layer 17 so it sits above the codex god list
// (obj_blessinglist, layer 15) that stays alive underneath.
static nav::Screen g_altarBlessScreen;
static double g_abSyncedInst = -1;
static int    g_abSyncedPage = -1;
static int    g_abCurIdx     = 1;
static int    g_abHeldKey    = 0;
static int    g_abHoldFrames = 0;
static bool   g_abIgnoreHeld = false;
static int    g_abOpenFrame  = 0;

static double AltarBlessInstId() {
    if (!g_navEnabled || g_objIdx_blessings < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_blessings);
}
static int AltarBlessTotal(double instId) {
    int n = ReadInstanceArrayInt(instId, "items", 0, 0);
    return (n < 0 || n > 1000) ? 0 : n;
}
static std::string AltarBlessLine(double instId, int idx, int total) {
    std::string s = ReadPagedArrayEntry(instId, "items", 1, 1000, idx);   // flat 1-based read
    if (s.empty()) s = TrFmt(MSTR_BLESSING_NUM, std::to_string(idx));
    if (total > 1) s += ", " + TrPosOf(idx, total);
    return s;
}
static void AltarBlessBuild(graph::GraphBuilder& b) {
    double instId = AltarBlessInstId();
    if (instId <= 0) return;
    int total = AltarBlessTotal(instId);
    b.PushContext(AltarBlessingsHeader(instId));
    graph::NodeVtable vt;
    vt.SpeaksOwnPosition = true;
    if (total <= 0) {
        vt.Announcements.push_back(graph::NodeAnnouncement::Fixed(
            Tr(MSTR_NO_BLESSINGS), graph::kind::Label));
        b.Add(graph::ControlId::Structural("abl:none"), vt);
    } else {
        int idx = g_abCurIdx < 1 ? 1 : (g_abCurIdx > total ? total : g_abCurIdx);
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [idx]() -> std::string {
                double id = AltarBlessInstId();
                return (id > 0) ? AltarBlessLine(id, idx, AltarBlessTotal(id)) : std::string();
            }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("abl:" + std::to_string(idx)), vt);
    }
    b.PopContext();
}
static void AltarBlessFocus(int idx) {
    g_abCurIdx = idx;
    g_navigator->SyncToStructural(graph::ControlId::Structural("abl:" + std::to_string(idx)));
}
static void AltarBlessSync(bool immediate) {
    if (!g_navigator) return;
    double instId = AltarBlessInstId();
    if (instId <= 0) return;
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 20);
    int total   = AltarBlessTotal(instId);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 20;
    int pageFirst = (page - 1) * perPage + 1;
    if (pageFirst > total) pageFirst = 1;

    if (immediate || instId != g_abSyncedInst) {
        g_abSyncedInst = instId; g_abSyncedPage = page;
        g_abHeldKey = PollAchieveMenuKey(); g_abHoldFrames = 0; g_abIgnoreHeld = (g_abHeldKey != 0);
        AltarBlessFocus(pageFirst);
        return;
    }
    if (page != g_abSyncedPage) {
        g_abSyncedPage = page;
        if (total > 0) {
            if (pages > 1)
                SpeakText(TrPageOf(page, pages).c_str(), true);
            AltarBlessFocus(pageFirst);
        }
        return;
    }
    int curKey = PollAchieveMenuKey();
    if (g_abIgnoreHeld) {
        if (curKey == 0) { g_abIgnoreHeld = false; g_abHeldKey = 0; g_abHoldFrames = 0; }
        return;
    }
    bool fire = false;
    if (curKey == 0) { g_abHeldKey = 0; g_abHoldFrames = 0; }
    else if (curKey != g_abHeldKey) { g_abHeldKey = curKey; g_abHoldFrames = 0; fire = true; }
    else {
        g_abHoldFrames++;
        if (curKey <= 2 && g_abHoldFrames >= 22 && (g_abHoldFrames - 22) % 6 == 0) fire = true;
    }
    if (!fire) return;
    if (total <= 0) {
        if (curKey <= 3) SpeakText(Tr(MSTR_NO_BLESSINGS), true);
        return;
    }
    if (g_abCurIdx > total) g_abCurIdx = total;
    if (curKey == 3) { SpeakText(AltarBlessLine(instId, g_abCurIdx, total).c_str(), true); return; }
    int next = g_abCurIdx;
    if (curKey == 1) {
        if (g_abCurIdx <= 1) { SpeakText(total == 1 ? AltarBlessLine(instId, 1, total).c_str() : Tr(MSTR_TOP), true); return; }
        next = g_abCurIdx - 1;
    } else if (curKey == 2) {
        if (g_abCurIdx >= total) { SpeakText(total == 1 ? AltarBlessLine(instId, 1, total).c_str() : Tr(MSTR_BOTTOM), true); return; }
        next = g_abCurIdx + 1;
    } else if (curKey == 4) next = 1;
    else if (curKey == 5) next = total;
    if (next != g_abCurIdx) AltarBlessFocus(next);
}

static void RegisterAltarBlessingsScreen(nav::ScreenManager& mgr) {
    g_altarBlessScreen.ScreenName = "";
    g_altarBlessScreen.Layer      = 17;
    g_altarBlessScreen.LiveWatch  = false;
    g_altarBlessScreen.IsActive   = []() -> bool {
        double id = AltarBlessInstId();
        if (id <= 0) return false;
        // Step_0 fills items[] on its first frame; wait briefly so we don't announce an empty list.
        static double s_inst = -1;
        if (id != s_inst) { s_inst = id; g_abOpenFrame = g_frameCount; }
        return AltarBlessTotal(id) > 0 || g_frameCount - g_abOpenFrame >= 3;
    };
    g_altarBlessScreen.Build      = AltarBlessBuild;
    auto reset = []() {
        g_abSyncedInst = -1; g_abSyncedPage = -1; g_abCurIdx = 1;
        g_abHeldKey = 0; g_abHoldFrames = 0; g_abIgnoreHeld = false;
    };
    g_altarBlessScreen.OnPush     = reset;
    g_altarBlessScreen.OnPop      = reset;
    g_altarBlessScreen.OnFocus    = []() { AltarBlessSync(true); };
    g_altarBlessScreen.OnUpdate   = []() { AltarBlessSync(false); };
    mgr.Register(&g_altarBlessScreen);
}

// --- Notebook (obj_notebook: 5 pages x 20 entries in global.notebook[1..100]) ---
static ListScreenDesc g_notebookScreen;

static bool InputWidgetAlive() {
    if (g_objIdx_inputBig  >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_inputBig)  > 0) return true;
    if (g_objIdx_inputText >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_inputText) > 0) return true;
    return false;
}

static std::string NotebookReadout(double instId) {
    static double s_openInst = -1;
    static int    s_openSel  = -1;
    static int    s_openPage = -1;

    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 5);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 20);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 20;

    if (instId != s_openInst) {
        s_openInst = instId;
        s_openSel  = sel;
        s_openPage = page;
    }

    int idx = (page - 1) * perPage + sel;
    std::string noteText;
    if (g_fn_variable_global_get && GlobalExists("notebook")) {
        RefString nRef; RValue nArg; MakeStringRValue(&nArg, &nRef, "notebook");
        RValue nArr; memset(&nArr, 0, sizeof(nArr));
        g_fn_variable_global_get(nArr, g_savedSelf, g_savedOther, 1, &nArg);
        if (nArr.kind == KIND_ARRAY) {
            RValue el;
            if (ReadArrayElement(nArr, idx, el) && el.kind == KIND_STRING) {
                const char* s = RValueToString(el);
                if (s && s[0]) {
                    char tmp[1024], cln[1024];
                    CleanTextForSpeech(s, tmp, sizeof(tmp));
                    CleanKeyPlaceholders(tmp, cln, sizeof(cln));
                    noteText = cln;
                }
            }
        }
    }
    bool firstLanding = (instId == s_openInst && sel == s_openSel && page == s_openPage);
    return FormatNotebookLine(noteText, firstLanding, sel, perPage, page, pages);
}

static std::string NotebookHeader(double) { return Tr(MSTR_SCR_NOTEBOOK); }

static void RegisterNotebookScreen(nav::ScreenManager& mgr) {
    g_notebookScreen.screenName = "";
    g_notebookScreen.objIdx     = &g_objIdx_notebook;
    g_notebookScreen.idPrefix   = "nbook";
    g_notebookScreen.layer      = 15;
    g_notebookScreen.descMode   = true;
    g_notebookScreen.descVar    = nullptr;
    g_notebookScreen.countVar   = "itemsonpage";
    g_notebookScreen.descFn     = NotebookReadout;
    g_notebookScreen.headerFn   = NotebookHeader;
    RegisterListScreen(mgr, &g_notebookScreen);
    g_notebookScreen.screen.IsActive = []() -> bool {
        if (InputWidgetAlive()) return false; // yield cleanly while obj_input_big is editing a note
        return ListClaims(&g_notebookScreen);
    };
}

// ============================================================
// Advanced New Game Options (`obj_advancedoptions`) — Graph A11y kernel port.
// Reads live values from global.mode[AdvOptionModeIndex(slot)] instead of the
// Draw_64 loop scratch var `.str`, and announces localized descriptions + Steam
// achievement warnings on focus while speaking only Name + Value on Left/Right.
// ============================================================
static nav::Screen g_advOptionsScreen;
static double      g_advOpenInst = -1;
static int         g_advOpenFrame = 0;
static int         g_advSyncedSel = -1;

static double AdvOptionsInstId() {
    if (g_objIdx_advancedoptions < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_advancedoptions);
}

static std::string AdvOptionValueText(int slotIdx) {
    int modeIdx = AdvOptionModeIndex(slotIdx);
    if (modeIdx < 0) return std::string();
    double v = ReadGlobalArrayReal("mode", modeIdx, -1.0);
    if (v < 0.0) return std::string();
    if (slotIdx == 2) {
        return LczOptionChoice(AdvOptionDifficultyKey((int)v));
    }
    if (v == 0.0) return LczOptionLabel("L_TOGGLE_DISABLED", Tr(MSTR_WORD_DISABLED));
    return LczOptionLabel("L_TOGGLE_ENABLED", Tr(MSTR_WORD_ENABLED));
}

static std::string AdvOptionDescText(int slotIdx) {
    AdvOptionDescEntry info = AdvOptionDescInfo(slotIdx);
    if (!info.lczKey[0] && !info.fallback[0]) return std::string();
    std::string raw = info.lczKey[0] ? CallLczRaw(info.lczKey) : std::string();
    if (raw.empty() && info.fallback[0]) raw = info.fallback;
    if (info.hasAchievementWarning) {
        std::string warn = CallLczRaw("L_MODE_WARNING");
        if (warn.empty()) warn = "Note that enabling this mode will prevent Steam achievements from unlocking on this save file.";
        if (!raw.empty()) raw += " ";
        raw += warn;
    }
    char tagsClean[2048];
    char finalBuf[2048];
    CleanTextForSpeech(raw.c_str(), tagsClean, sizeof(tagsClean));
    CleanKeyPlaceholders(tagsClean, finalBuf, sizeof(finalBuf));
    return std::string(finalBuf);
}

static void AdvOptionsBuild(graph::GraphBuilder& b) {
    double instId = AdvOptionsInstId();
    if (instId <= 0) return;
    RValue arr;
    if (!ReadInstanceArray(instId, "items", arr) || arr.kind != KIND_ARRAY) return;
    int count = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 0);
    if (count < 1 || count > 20) {
        RValue c0;
        if (ReadArrayElement(arr, 0, c0)) count = (int)RValueToDouble(c0);
    }
    if (count < 1 || count > 20) return;

    std::string titleRaw = CallLczRaw("L_ADVANCED_TITLE");
    if (titleRaw.empty()) titleRaw = "Choose your Advanced New Game options.";
    std::string ctrlRaw = CallLczRaw("L_ADVANCED_CONTROLS");
    if (ctrlRaw.empty()) ctrlRaw = "{KEYF} Reset to Default, {KEYE} Confirm";
    std::string headerRaw = titleRaw + " " + ctrlRaw;
    char hdrClean[512], hdrFinal[512];
    CleanTextForSpeech(headerRaw.c_str(), hdrClean, sizeof(hdrClean));
    CleanKeyPlaceholders(hdrClean, hdrFinal, sizeof(hdrFinal));

    b.PushContext(hdrFinal[0] ? std::string(hdrFinal) : std::string(Tr(MSTR_SCR_ADV_OPTIONS)));
    for (int i = 1; i <= count; i++) {
        RValue elem;
        std::string label;
        if (ReadArrayElement(arr, i, elem) && elem.kind == KIND_STRING) {
            const char* s = RValueToString(elem);
            if (s && s[0]) {
                char cbuf[256];
                CleanTextForSpeech(s, cbuf, sizeof(cbuf));
                label = cbuf;
            }
        }
        if (label.empty()) label = TrFmt(MSTR_OPTION_NUM, std::to_string(i));
        int slotIdx = i;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [label, slotIdx]() {
                std::string v = AdvOptionValueText(slotIdx);
                return v.empty() ? label : (label + ": " + v);
            }, graph::kind::Label, /*live=*/true));
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [slotIdx]() {
                return AdvOptionDescText(slotIdx);
            }, graph::kind::Tooltip, /*live=*/false));
        b.Add(graph::ControlId::Structural("advopt:" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void AdvOptionsSyncSelection() {
    if (!g_navigator) return;
    double instId = AdvOptionsInstId();
    if (instId <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", -1);
    if (sel < 1 || sel == g_advSyncedSel) return;
    g_advSyncedSel = sel;
    g_navigator->SyncToStructural(graph::ControlId::Structural("advopt:" + std::to_string(sel)));
}

static void RegisterAdvOptionsScreen(nav::ScreenManager& mgr) {
    g_advOptionsScreen.ScreenName = "";
    g_advOptionsScreen.Layer      = 15;
    g_advOptionsScreen.LiveWatch  = true;
    g_advOptionsScreen.IsActive   = []() -> bool {
        double id = AdvOptionsInstId();
        if (id <= 0) { g_advOpenInst = -1; return false; }
        if (id != g_advOpenInst) { g_advOpenInst = id; g_advOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_advOpenFrame) >= 2;
    };
    g_advOptionsScreen.Build    = [](graph::GraphBuilder& b) { AdvOptionsBuild(b); };
    g_advOptionsScreen.OnPush   = []() { g_advSyncedSel = -1; };
    g_advOptionsScreen.OnFocus  = []() { g_advSyncedSel = -1; AdvOptionsSyncSelection(); };
    g_advOptionsScreen.OnUpdate = []() { AdvOptionsSyncSelection(); };
    mgr.Register(&g_advOptionsScreen);
}

// ============================================================
// Battle Rewards / Victory Screen (`obj_victoryscreen`) — Graph A11y kernel port.
// Verified from obj_victoryscreen_Create_0, Draw_64, KeyPress_69:
//   - Party creatures live in global.crits[1..6] with total XP gained in global.exp_earned_crit[1..6],
//     live level in self.clvl[1..6], and XP bounds in self.ccur[1..6] / self.cnxt[1..6].
//   - 5 basic resource gains live in global.brimgain / crysgain / essgain / grangain / powergain
//     (totals in brimstone / crystal / essence / granite / ppower).
//   - stage=0 waits for E; stage=1 animates fillticks 0..75 (E skips to 75); E at 75 closes screen.
//   - Up/Down arrows and W/S are unused by the game here, so we expose a navigable review list
//     (Summary, each party creature with level-ups & XP bar, and each gained resource).
// ============================================================
static nav::Screen g_victoryScreen;
static double      g_vicOpenInst        = -1;
static int         g_vicOpenFrame       = 0;
static double      g_vicSyncedInst      = -1;
static int         g_vicStartLvls[7]    = { 0 };
static bool        g_vicAppliedAnnounced = false;
static int         g_vicCurIdx          = 1;
static int         g_vicHeldKey         = 0;
static int         g_vicHoldFrames      = 0;
static bool        g_vicIgnoreHeld      = false;

static double VictoryInstId() {
    if (g_objIdx_victoryscreen < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_victoryscreen);
}

static int PollVictoryKey() {
    bool up = ((GetAsyncKeyState(VK_UP) & 0x8000) != 0) || ((GetAsyncKeyState('W') & 0x8000) != 0);
    bool dn = ((GetAsyncKeyState(VK_DOWN) & 0x8000) != 0) || ((GetAsyncKeyState('S') & 0x8000) != 0);
    if (!up && !dn && g_fn_variable_global_get) {
        int vkW = (int)ReadGlobalReal("mapW", 0.0);
        int vkS = (int)ReadGlobalReal("mapS", 0.0);
        if (vkW >= 8 && vkW <= 254 && (GetAsyncKeyState(vkW) & 0x8000) != 0) up = true;
        if (vkS >= 8 && vkS <= 254 && (GetAsyncKeyState(vkS) & 0x8000) != 0) dn = true;
    }
    if (up) return 1;
    if (dn) return 2;
    return 0;
}

static bool VictoryReadInstArrayDouble(double instId, const char* varName, int idx, double& outVal) {
    RValue arr;
    if (!ReadInstanceArray(instId, varName, arr) || arr.kind != KIND_ARRAY) return false;
    RValue el;
    if (!ReadArrayElement(arr, idx, el)) return false;
    if ((el.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(el);
        if (!s || !s[0]) return false;
        outVal = atof(s);
        return true;
    }
    if ((el.kind & 0x1F) == KIND_UNDEFINED || (el.kind & 0x1F) == KIND_ARRAY) return false;
    outVal = RValueToDouble(el);
    return true;
}

static void VictoryCollectData(
    double instId,
    std::vector<VictoryCreatureInfo>& outCrits,
    std::vector<VictoryResourceGain>& outRes,
    bool& outApplied)
{
    outCrits.clear();
    outRes.clear();
    int stage     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0.0);
    int fillticks = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "fillticks", 0.0);
    outApplied    = (stage >= 1 && fillticks >= 75);

    // 1. Party creatures (1..6)
    for (int i = 1; i <= 6; i++) {
        double critId = ReadGlobalArrayReal("crits", i, -1.0);
        if (critId <= 0) continue;
        VictoryCreatureInfo info;
        const char* nick = ReadInstanceString(g_savedSelf, g_savedOther, critId, "nickname");
        if (nick && nick[0]) {
            char cleaned[128];
            CleanTextForSpeech(nick, cleaned, sizeof(cleaned));
            info.name = cleaned[0] ? std::string(cleaned) : ("Creature " + std::to_string(i));
        } else {
            info.name = "Creature " + std::to_string(i);
        }
        double clvlD = 1.0;
        if (VictoryReadInstArrayDouble(instId, "clvl", i, clvlD) && clvlD >= 1.0) {
            info.curLvl = (int)clvlD;
        } else {
            info.curLvl = (g_vicStartLvls[i] > 0) ? g_vicStartLvls[i] : 1;
        }
        info.startLvl = (g_vicStartLvls[i] > 0) ? g_vicStartLvls[i] : info.curLvl;
        info.expGain  = ReadGlobalArrayNumericText("exp_earned_crit", i);

        // Compute XP bar progress when values fit cleanly in double precision
        double ccur = 0.0, cnxt = 0.0;
        bool hasBounds = VictoryReadInstArrayDouble(instId, "ccur", i, ccur) &&
                         VictoryReadInstArrayDouble(instId, "cnxt", i, cnxt);
        if (hasBounds && cnxt > ccur && cnxt < 9e14) {
            double cxp = 0.0;
            RValue getArgs[2]; RefString kref;
            MakeRealRValue(&getArgs[0], critId);
            MakeStringRValue(&getArgs[1], &kref, "xp");
            RValue xpRv; memset(&xpRv, 0, sizeof(xpRv));
            g_fn_variable_instance_get(xpRv, g_savedSelf, g_savedOther, 2, getArgs);
            bool hasXp = false;
            if ((xpRv.kind & 0x1F) == KIND_STRING) {
                const char* xs = RValueToString(xpRv);
                if (xs && xs[0]) { cxp = atof(xs); hasXp = true; }
            } else if ((xpRv.kind & 0x1F) != KIND_UNDEFINED && (xpRv.kind & 0x1F) != KIND_ARRAY) {
                cxp = RValueToDouble(xpRv);
                hasXp = true;
            }
            if (hasXp && cxp >= 0.0 && cxp < 9e14) {
                double into = cxp - ccur;
                if (into < 0.0) into = 0.0;
                double need = cnxt - ccur;
                if (need > 0.0) {
                    if (into > need) into = need;
                    info.xpIntoLvl = std::to_string((long long)(into + 0.5));
                    info.xpForLvl  = std::to_string((long long)(need + 0.5));
                }
            }
        }
        outCrits.push_back(info);
    }

    // 2. Five basic resources
    static const struct { const char* gainVar; const char* totalVar; const char* label; } kRes[5] = {
        { "brimgain",  "brimstone", "Brimstone" },
        { "crysgain",  "crystal",   "Crystal"   },
        { "essgain",   "essence",   "Essence"   },
        { "grangain",  "granite",   "Granite"   },
        { "powergain", "ppower",    "Power"     },
    };
    std::vector<VictoryResourceGain> allRes;
    for (const auto& r : kRes) {
        VictoryResourceGain g;
        g.name  = r.label;
        g.gain  = FormatRewardNumber(ReadGlobalNumericText(r.gainVar));
        g.total = FormatRewardNumber(ReadGlobalNumericText(r.totalVar));
        allRes.push_back(g);
        if (IsNonZeroReward(g.gain)) outRes.push_back(g);
    }
    if (outRes.empty()) outRes = allRes;
}

static int VictoryRowCount(double instId) {
    std::vector<VictoryCreatureInfo> crits;
    std::vector<VictoryResourceGain> res;
    bool applied = false;
    VictoryCollectData(instId, crits, res, applied);
    int km = FormatBattleKnowledgeManaGains().empty() ? 0 : 1;
    return 1 + km + (int)crits.size() + (int)res.size();
}

static void VictoryBuild(graph::GraphBuilder& b) {
    double instId = VictoryInstId();
    if (instId <= 0) return;

    std::vector<VictoryCreatureInfo> crits;
    std::vector<VictoryResourceGain> res;
    bool applied = false;
    VictoryCollectData(instId, crits, res, applied);

    int rowIdx = 1;
    // Row 1: Summary
    {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            []() {
                double id = VictoryInstId();
                if (id <= 0) return std::string();
                std::vector<VictoryCreatureInfo> c;
                std::vector<VictoryResourceGain> r;
                bool app = false;
                VictoryCollectData(id, c, r, app);
                std::string s = FormatVictorySummary(c, r, app);
                std::string km = FormatBattleKnowledgeManaGains();
                if (!km.empty()) s += " " + km;
                return s;
            }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("vic:" + std::to_string(rowIdx++)), vt);
    }
    // Knowledge / Mana gained this battle (only when something changed)
    if (!FormatBattleKnowledgeManaGains().empty()) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            []() { return FormatBattleKnowledgeManaGains(); }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("vic:" + std::to_string(rowIdx++)), vt);
    }
    // Party creatures
    for (size_t k = 0; k < crits.size(); k++) {
        size_t cIdx = k;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [cIdx]() {
                double id = VictoryInstId();
                if (id <= 0) return std::string();
                std::vector<VictoryCreatureInfo> c;
                std::vector<VictoryResourceGain> r;
                bool app = false;
                VictoryCollectData(id, c, r, app);
                return (cIdx < c.size()) ? FormatVictoryCreatureRow(c[cIdx]) : std::string();
            }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("vic:" + std::to_string(rowIdx++)), vt);
    }
    // Gained resources
    for (size_t k = 0; k < res.size(); k++) {
        size_t rIdx = k;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [rIdx]() {
                double id = VictoryInstId();
                if (id <= 0) return std::string();
                std::vector<VictoryCreatureInfo> c;
                std::vector<VictoryResourceGain> r;
                bool app = false;
                VictoryCollectData(id, c, r, app);
                return (rIdx < r.size()) ? FormatVictoryResourceRow(r[rIdx]) : std::string();
            }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("vic:" + std::to_string(rowIdx++)), vt);
    }
}

static void VictorySync(bool immediate) {
    if (!g_navigator) return;
    double instId = VictoryInstId();
    if (instId <= 0) return;

    if (immediate || instId != g_vicSyncedInst) {
        g_vicSyncedInst = instId;
        g_vicAppliedAnnounced = false;
        g_vicCurIdx = 1;
        memset(g_vicStartLvls, 0, sizeof(g_vicStartLvls));
        for (int i = 1; i <= 6; i++) {
            double lv = 0.0;
            if (VictoryReadInstArrayDouble(instId, "clvl", i, lv) && lv >= 1.0) {
                g_vicStartLvls[i] = (int)lv;
            }
        }
        g_vicHeldKey = PollVictoryKey();
        g_vicHoldFrames = 0;
        g_vicIgnoreHeld = (g_vicHeldKey != 0);
        g_navigator->SyncToStructural(graph::ControlId::Structural("vic:1"));
        return;
    }

    // One-shot alert when XP & resources finish applying (stage >= 1 && fillticks >= 75)
    int stage     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0.0);
    int fillticks = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "fillticks", 0.0);
    if (!g_vicAppliedAnnounced && stage >= 1 && fillticks >= 75) {
        g_vicAppliedAnnounced = true;
        std::vector<VictoryCreatureInfo> crits;
        std::vector<VictoryResourceGain> res;
        bool app = true;
        VictoryCollectData(instId, crits, res, app);
        std::string alert = FormatVictoryLevelUpAlert(crits);
        if (!alert.empty()) SpeakText(alert.c_str(), /*interrupt=*/false);
    }

    // Keyboard Up/Down review across Summary, Creatures, and Resources
    int curKey = PollVictoryKey();
    if (g_vicIgnoreHeld) {
        if (curKey == 0) {
            g_vicIgnoreHeld = false;
            g_vicHeldKey = 0;
            g_vicHoldFrames = 0;
        }
        return;
    }

    bool fire = false;
    if (curKey == 0) {
        g_vicHeldKey = 0;
        g_vicHoldFrames = 0;
    } else if (curKey != g_vicHeldKey) {
        g_vicHeldKey = curKey;
        g_vicHoldFrames = 0;
        fire = true;
    } else {
        g_vicHoldFrames++;
        if (g_vicHoldFrames >= 22 && (g_vicHoldFrames - 22) % 6 == 0)
            fire = true;
    }
    if (!fire) return;

    int totalRows = VictoryRowCount(instId);
    if (totalRows <= 0) return;

    int nextIdx = g_vicCurIdx;
    if (curKey == 1) {
        if (g_vicCurIdx <= 1) { SpeakText(Tr(MSTR_TOP), true); return; }
        nextIdx = g_vicCurIdx - 1;
    } else if (curKey == 2) {
        if (g_vicCurIdx >= totalRows) { SpeakText(Tr(MSTR_BOTTOM), true); return; }
        nextIdx = g_vicCurIdx + 1;
    }
    if (nextIdx != g_vicCurIdx) {
        g_vicCurIdx = nextIdx;
        g_navigator->SyncToStructural(graph::ControlId::Structural("vic:" + std::to_string(g_vicCurIdx)));
    }
}

static void RegisterVictoryScreen(nav::ScreenManager& mgr) {
    g_victoryScreen.ScreenName = "";
    g_victoryScreen.Layer      = 20;  // above battle/overworld menus, below tutorials (25)
    g_victoryScreen.LiveWatch  = false; // avoid 75-frame animation spam; level-up alert handled in VictorySync
    g_victoryScreen.IsActive   = []() -> bool {
        double id = VictoryInstId();
        if (id <= 0) { g_vicOpenInst = -1; return false; }
        if (id != g_vicOpenInst) { g_vicOpenInst = id; g_vicOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_vicOpenFrame) >= 3;
    };
    g_victoryScreen.Build    = [](graph::GraphBuilder& b) { VictoryBuild(b); };
    g_victoryScreen.OnPush   = []() { g_vicSyncedInst = -1; g_vicAppliedAnnounced = false; g_vicCurIdx = 1; };
    g_victoryScreen.OnPop    = []() { g_vicSyncedInst = -1; g_vicAppliedAnnounced = false; g_vicCurIdx = 1; };
    g_victoryScreen.OnFocus  = []() { VictorySync(true); };
    g_victoryScreen.OnUpdate = []() { VictorySync(false); };
    mgr.Register(&g_victoryScreen);
}

// ============================================================
// Title Menu (`obj_titlemenu`) — Graph A11y kernel port.
// Verified from obj_titlemenu_Create_0/Step_0/Draw_64/KeyPress_87/69:
//   - state 0: Main title menu (menuSelected / menuText: Continue, New Game, Cloud Storage, Show Credits, Exit)
//   - state 3: New Game -> Choose Save Slot (menuSelected3 / menuText3, warning = L_TITLEMENU_CHOOSE_SLOT)
//   - state 1: Overwrite Save Slot confirm (menuSelected2 / menuText2, warning = L_TITLEMENU_OVERWRITE)
//   - state 6: Continue -> Choose Save Slot (menuSelected3 / menuText3, warning = L_TITLEMENU_CHOOSE_SLOT2)
//   - Also supports Cloud Storage / legacy states (4,5,7,8,9,10,13,14,16,19,20,22,23,24 + info states).
//   - Yields to overlays obj_cloudhandling, obj_loading, obj_warncorruptdata (matching KeyPress_87),
//     and sits at Layer 5 so obj_languagechoose (Layer 10) naturally stacks above it.
// ============================================================
static nav::Screen g_titleMenuScreen;
static double      g_titleOpenInst      = -1;
static int         g_titleOpenFrame     = 0;
static int         g_titleLastState     = -999;
static int         g_titleStateSettle   = 0;
static std::string g_titleSyncedId;

static double TitleMenuInstId() {
    if (g_objIdx_titleMenu < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_titleMenu);
}

static double CreditsInstId() {
    if (g_objIdx_credits < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_credits);
}

static bool TitleMenuYieldsToOverlay() {
    if (g_objIdx_cloudhandling >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_cloudhandling) > 0) return true;
    if (g_objIdx_loading >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_loading) > 0) return true;
    if (g_objIdx_warncorruptdata >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_warncorruptdata) > 0) return true;
    return false;
}

static std::string TitleMenuPromptText(double instId, int state) {
    TitleMenuStateInfo info = GetTitleMenuStateInfo(state);
    if (state == 0) return Tr(MSTR_SCR_TITLE_MENU);

    std::string raw;
    // Prefer authoritative lcz key for states 1 (Overwrite), 3 (New Game slot), 6 (Continue slot)
    // so we never read a 1-frame stale self.warning before Draw_64 updates it.
    if (info.promptLczKey[0]) {
        raw = CallLczRaw(info.promptLczKey);
    }
    if (raw.empty() && instId > 0) {
        const char* warn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "warning");
        if (warn && warn[0]) raw = warn;
    }
    if (raw.empty() && info.promptFallback[0]) {
        raw = info.promptFallback;
    }
    if (raw.empty()) return Tr(MSTR_SCR_TITLE_MENU);

    char clean1[1024], clean2[1024];
    CleanTextForSpeech(raw.c_str(), clean1, sizeof(clean1));
    CleanKeyPlaceholders(clean1, clean2, sizeof(clean2));
    return clean2[0] ? std::string(clean2) : std::string(Tr(MSTR_SCR_TITLE_MENU));
}

static std::string TitleMenuReadItemText(double instId, const TitleMenuStateInfo& info, int idx) {
    if (instId <= 0 || !info.textVar[0]) return std::string();
    RValue arr;
    if (!ReadInstanceArray(instId, info.textVar, arr) || arr.kind != KIND_ARRAY) return std::string();
    RValue elem;
    if (!ReadArrayElement(arr, idx, elem)) return std::string();

    if (info.isDigitEditor) {
        int d = (int)RValueToDouble(elem);
        return TrFmt(MSTR_DIGIT_VAL, std::to_string(idx), std::to_string(d));
    }

    std::string text;
    if ((elem.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(elem);
        if (s && s[0]) {
            char c1[512], c2[512];
            CleanTextForSpeech(s, c1, sizeof(c1));
            CleanKeyPlaceholders(c1, c2, sizeof(c2));
            text = c2;
        }
    }
    if (info.isSaveSlotList) {
        return FormatTitleSaveSlotLabel(idx, text);
    }
    return text.empty() ? TrFmt(MSTR_ITEM_NUM, std::to_string(idx)) : text;
}

static int TitleMenuItemCount(double instId, const TitleMenuStateInfo& info) {
    if (instId <= 0 || !info.textVar[0]) return 0;
    if (info.isDigitEditor) {
        int len = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "length", 12.0);
        if (len < 1 || len > 24) len = 12;
        return len;
    }
    RValue arr;
    if (!ReadInstanceArray(instId, info.textVar, arr) || arr.kind != KIND_ARRAY) return 0;
    RValue c0;
    if (!ReadArrayElement(arr, 0, c0)) return 0;
    int count = (int)RValueToDouble(c0);
    if (count < 1 || count > 20) return 0;
    return count;
}

static std::string TitleMenuNodeId(int state, int idx) {
    return "title:" + std::to_string(state) + ":" + std::to_string(idx);
}

static void TitleMenuResetSync() {
    g_titleLastState   = -999;
    g_titleStateSettle = 0;
    g_titleSyncedId.clear();
}

static void TitleMenuBuild(graph::GraphBuilder& b) {
    double instId = TitleMenuInstId();
    if (instId <= 0) return;

    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "state", 0.0);
    TitleMenuStateInfo info = GetTitleMenuStateInfo(state);
    std::string header = TitleMenuPromptText(instId, state);

    b.PushContext(header);
    int count = TitleMenuItemCount(instId, info);
    if (count > 0) {
        for (int i = 1; i <= count; i++) {
            int slotIdx = i;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [state, slotIdx]() {
                    double id = TitleMenuInstId();
                    if (id <= 0) return std::string();
                    TitleMenuStateInfo stInfo = GetTitleMenuStateInfo(state);
                    return TitleMenuReadItemText(id, stInfo, slotIdx);
                }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural(TitleMenuNodeId(state, i)), vt);
        }
    } else {
        // Info / wait state: single live node reading the prompt
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [state]() {
                double id = TitleMenuInstId();
                return (id > 0) ? TitleMenuPromptText(id, state) : std::string();
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural(TitleMenuNodeId(state, 1)), vt);
    }
    b.PopContext();
}

static void TitleMenuSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = TitleMenuInstId();
    if (instId <= 0) return;

    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "state", 0.0);
    TitleMenuStateInfo info = GetTitleMenuStateInfo(state);

    if (state != g_titleLastState) {
        g_titleLastState = state;
        g_titleSyncedId.clear();
        // States 0, 1, 3, 6 have authoritative localized headers and synchronously populated lists,
        // so they can sync immediately without waiting for Draw_64. Other states wait 2 frames
        // for Draw_64 to populate self.warning.
        bool needsSettle = (!immediate && state != 0 && info.promptLczKey[0] == '\0');
        g_titleStateSettle = needsSettle ? 2 : 0;
        if (g_titleStateSettle > 0) return;
    } else if (g_titleStateSettle > 0) {
        if (--g_titleStateSettle > 0) return;
    }

    int count = TitleMenuItemCount(instId, info);
    int sel = 1;
    if (count > 0 && info.selVar[0]) {
        sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, info.selVar, 1.0);
        if (sel < 1) sel = 1;
        if (sel > count) sel = count;
    }
    std::string nodeId = TitleMenuNodeId(state, sel);
    if (nodeId == g_titleSyncedId) return;
    g_titleSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
}

static void RegisterTitleMenuScreen(nav::ScreenManager& mgr) {
    g_titleMenuScreen.ScreenName = "";
    g_titleMenuScreen.Layer      = 5;   // below obj_languagechoose (10)
    g_titleMenuScreen.LiveWatch  = true;
    g_titleMenuScreen.IsActive   = []() -> bool {
        double id = TitleMenuInstId();
        if (id <= 0) { g_titleOpenInst = -1; return false; }
        if (TitleMenuYieldsToOverlay()) return false;
        if (id != g_titleOpenInst) { g_titleOpenInst = id; g_titleOpenFrame = g_frameCount; return false; }
        // Wait for the ~0.5s title fade-in (intro=true ignores arrows/E), with a 180-frame cap
        double introVal = ReadInstanceReal(g_savedSelf, g_savedOther, id, "intro", 0.0);
        if (introVal != 0.0 && (g_frameCount - g_titleOpenFrame) < 180) return false;
        return (g_frameCount - g_titleOpenFrame) >= 2;
    };
    g_titleMenuScreen.Build    = [](graph::GraphBuilder& b) { TitleMenuBuild(b); };
    g_titleMenuScreen.OnPush   = []() { TitleMenuResetSync(); };
    g_titleMenuScreen.OnFocus  = []() { TitleMenuResetSync(); TitleMenuSyncSelection(true); };
    g_titleMenuScreen.OnUpdate = []() { TitleMenuSyncSelection(false); };
    g_titleMenuScreen.OnPop    = []() { TitleMenuResetSync(); };
    mgr.Register(&g_titleMenuScreen);
}

// ============================================================
// Credits Screen (`obj_credits`) — Graph A11y kernel port.
// Verified from obj_credits_Create_0/Step_0/Draw_64/KeyPress_69/81:
//   - Displays 4 localized headings (Designer/Programmer, Graphics, Music/SFX, Creature Lore),
//     the hardcoded staff names, and L_CREDITS_VISIT_US ("Visit us at thylacinestudios.com!").
//   - E or Q returns to titlemain; Up/Down are unused by the game so we expose Row 1 (full
//     credits auto-read on open) and Rows 2..6 (individual sections) for keyboard review.
// ============================================================
static nav::Screen g_creditsScreen;
static double      g_creditsOpenInst   = -1;
static int         g_creditsOpenFrame  = 0;
static double      g_creditsSyncedInst = -1;
static int         g_creditsCurIdx     = 1;
static int         g_creditsHeldKey    = 0;
static int         g_creditsHoldFrames = 0;
static bool        g_creditsIgnoreHeld = false;

static CreditsLabels CollectCreditsLabels() {
    CreditsLabels lbl;
    auto cleanLcz = [](const char* key) -> std::string {
        std::string raw = CallLczRaw(key);
        if (raw.empty()) return std::string();
        char c1[256], c2[256];
        CleanTextForSpeech(raw.c_str(), c1, sizeof(c1));
        CleanKeyPlaceholders(c1, c2, sizeof(c2));
        return std::string(c2);
    };
    lbl.designerTitle = cleanLcz("L_CREDITS_TITLE_DESIGNER");
    lbl.graphicsTitle = cleanLcz("L_CREDITS_TITLE_GRAPHICS");
    lbl.musicTitle    = cleanLcz("L_CREDITS_TITLE_MUSIC");
    lbl.loreTitle     = cleanLcz("L_CREDITS_TITLE_LORE");
    lbl.visitUs       = cleanLcz("L_CREDITS_VISIT_US");
    return lbl;
}

static void CreditsBuild(graph::GraphBuilder& b) {
    if (CreditsInstId() <= 0) return;
    CreditsLabels lbl = CollectCreditsLabels();
    std::string summary = FormatCreditsSummary(lbl);
    std::vector<std::string> sections = FormatCreditsSectionRows(lbl);

    // Row 1: full summary (auto-read on open)
    {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [summary]() { return summary; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("cred:1"), vt);
    }
    // Rows 2..6: individual sections
    for (size_t i = 0; i < sections.size(); i++) {
        std::string text = sections[i];
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [text]() { return text; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("cred:" + std::to_string(i + 2)), vt);
    }
}

static void CreditsSync(bool immediate) {
    if (!g_navigator) return;
    double instId = CreditsInstId();
    if (instId <= 0) return;

    if (immediate || instId != g_creditsSyncedInst) {
        g_creditsSyncedInst = instId;
        g_creditsCurIdx     = 1;
        g_creditsHeldKey    = PollVictoryKey();
        g_creditsHoldFrames = 0;
        g_creditsIgnoreHeld = (g_creditsHeldKey != 0);
        g_navigator->SyncToStructural(graph::ControlId::Structural("cred:1"));
        return;
    }

    int curKey = PollVictoryKey();
    if (g_creditsIgnoreHeld) {
        if (curKey == 0) {
            g_creditsIgnoreHeld = false;
            g_creditsHeldKey    = 0;
            g_creditsHoldFrames = 0;
        }
        return;
    }

    bool fire = false;
    if (curKey == 0) {
        g_creditsHeldKey    = 0;
        g_creditsHoldFrames = 0;
    } else if (curKey != g_creditsHeldKey) {
        g_creditsHeldKey    = curKey;
        g_creditsHoldFrames = 0;
        fire = true;
    } else {
        g_creditsHoldFrames++;
        if (g_creditsHoldFrames >= 22 && (g_creditsHoldFrames - 22) % 6 == 0)
            fire = true;
    }
    if (!fire) return;

    const int totalRows = 6; // 1 summary + 5 sections
    int nextIdx = g_creditsCurIdx;
    if (curKey == 1) {
        if (g_creditsCurIdx <= 1) { SpeakText(Tr(MSTR_TOP), true); return; }
        nextIdx = g_creditsCurIdx - 1;
    } else if (curKey == 2) {
        if (g_creditsCurIdx >= totalRows) { SpeakText(Tr(MSTR_BOTTOM), true); return; }
        nextIdx = g_creditsCurIdx + 1;
    }
    if (nextIdx != g_creditsCurIdx) {
        g_creditsCurIdx = nextIdx;
        g_navigator->SyncToStructural(graph::ControlId::Structural("cred:" + std::to_string(g_creditsCurIdx)));
    }
}

static void RegisterCreditsScreen(nav::ScreenManager& mgr) {
    g_creditsScreen.ScreenName = "";
    g_creditsScreen.Layer      = 15;
    g_creditsScreen.LiveWatch  = false;
    g_creditsScreen.IsActive   = []() -> bool {
        double id = CreditsInstId();
        if (id <= 0) { g_creditsOpenInst = -1; return false; }
        if (id != g_creditsOpenInst) { g_creditsOpenInst = id; g_creditsOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_creditsOpenFrame) >= 2;
    };
    g_creditsScreen.Build    = [](graph::GraphBuilder& b) { CreditsBuild(b); };
    g_creditsScreen.OnPush   = []() { g_creditsSyncedInst = -1; g_creditsCurIdx = 1; };
    g_creditsScreen.OnPop    = []() { g_creditsSyncedInst = -1; g_creditsCurIdx = 1; };
    g_creditsScreen.OnFocus  = []() { CreditsSync(true); };
    g_creditsScreen.OnUpdate = []() { CreditsSync(false); };
    mgr.Register(&g_creditsScreen);
}

// ============================================================
// Startup Splash Screen (`obj_splashhelper`) — Graph A11y kernel port.
// Verified from obj_splashhelper_Draw_64 and KeyPress_69/81:
//   - Displays L_INFO_CONTROLS ("Welcome to Siralim Ultimate! ... Press E to continue.")
//     and waits for E or Q to advance to titlemain.
//   - Yields while obj_languagechoose (Layer 10) is open on first launch.
//   - Row 1 (auto-read as soon as loading finishes): concise "Loading complete. Welcome... Press E to continue."
//   - Row 2 (Down arrow): full on-screen controls and community info.
// ============================================================
static nav::Screen g_splashScreen;
static double      g_splashOpenInst   = -1;
static int         g_splashOpenFrame  = 0;
static double      g_splashSyncedInst = -1;
static int         g_splashCurIdx     = 1;
static int         g_splashHeldKey    = 0;
static int         g_splashHoldFrames = 0;
static bool        g_splashIgnoreHeld = false;

static double SplashInstId() {
    if (g_objIdx_splashhelper < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_splashhelper);
}

static bool SplashYieldsToLanguage() {
    return g_objIdx_languagechoose >= 0 &&
           GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_languagechoose) > 0;
}

static std::string ReadSplashLczCleaned() {
    std::string raw = CallLczRaw("L_INFO_CONTROLS");
    if (raw.empty()) return std::string();
    char c1[2048];
    CleanKeyPlaceholders(raw.c_str(), c1, sizeof(c1));
    return std::string(c1);
}

static void SplashBuild(graph::GraphBuilder& b) {
    if (SplashInstId() <= 0) return;
    b.SuppressChildPositions();
    std::string raw = ReadSplashLczCleaned();
    std::string readyText = FormatSplashReadySummary(raw);
    std::string fullText  = FormatSplashFullControls(raw);

    {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [readyText]() { return readyText; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("splash:1"), vt);
    }
    {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [fullText]() { return fullText; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("splash:2"), vt);
    }
}

static void SplashSync(bool immediate) {
    if (!g_navigator) return;
    double instId = SplashInstId();
    if (instId <= 0) return;

    if (immediate || instId != g_splashSyncedInst) {
        g_splashSyncedInst = instId;
        g_splashCurIdx     = 1;
        g_splashHeldKey    = PollVictoryKey();
        g_splashHoldFrames = 0;
        g_splashIgnoreHeld = (g_splashHeldKey != 0);
        g_navigator->SyncToStructural(graph::ControlId::Structural("splash:1"));
        return;
    }

    int curKey = PollVictoryKey();
    if (g_splashIgnoreHeld) {
        if (curKey == 0) {
            g_splashIgnoreHeld = false;
            g_splashHeldKey    = 0;
            g_splashHoldFrames = 0;
        }
        return;
    }

    bool fire = false;
    if (curKey == 0) {
        g_splashHeldKey    = 0;
        g_splashHoldFrames = 0;
    } else if (curKey != g_splashHeldKey) {
        g_splashHeldKey    = curKey;
        g_splashHoldFrames = 0;
        fire = true;
    } else {
        g_splashHoldFrames++;
        if (g_splashHoldFrames >= 22 && (g_splashHoldFrames - 22) % 6 == 0)
            fire = true;
    }
    if (!fire) return;

    int nextIdx = g_splashCurIdx;
    if (curKey == 1) {
        if (g_splashCurIdx <= 1) { SpeakText(Tr(MSTR_TOP), true); return; }
        nextIdx = g_splashCurIdx - 1;
    } else if (curKey == 2) {
        if (g_splashCurIdx >= 2) { SpeakText(Tr(MSTR_BOTTOM), true); return; }
        nextIdx = g_splashCurIdx + 1;
    }
    if (nextIdx != g_splashCurIdx) {
        g_splashCurIdx = nextIdx;
        g_navigator->SyncToStructural(graph::ControlId::Structural("splash:" + std::to_string(g_splashCurIdx)));
    }
}

static void RegisterSplashScreen(nav::ScreenManager& mgr) {
    g_splashScreen.ScreenName = "";
    g_splashScreen.Layer      = 5;  // below obj_languagechoose (Layer 10)
    g_splashScreen.LiveWatch  = false;
    g_splashScreen.IsActive   = []() -> bool {
        double id = SplashInstId();
        if (id <= 0) { g_splashOpenInst = -1; return false; }
        if (SplashYieldsToLanguage()) return false;
        if (id != g_splashOpenInst) { g_splashOpenInst = id; g_splashOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_splashOpenFrame) >= 2;
    };
    g_splashScreen.Build    = [](graph::GraphBuilder& b) { SplashBuild(b); };
    g_splashScreen.OnPush   = []() { g_splashSyncedInst = -1; g_splashCurIdx = 1; };
    g_splashScreen.OnPop    = []() { g_splashSyncedInst = -1; g_splashCurIdx = 1; };
    g_splashScreen.OnFocus  = []() { SplashSync(true); };
    g_splashScreen.OnUpdate = []() { SplashSync(false); };
    mgr.Register(&g_splashScreen);
}

// Helper: safely read element [x][y] from a 2D GM nested array as double.
static double ReadArray2DReal(const RValue& arr2d, int x, int y, double fallback) {
    RValue row;
    if (!ReadArrayElement(arr2d, x, row) || (row.kind & 0x1F) != KIND_ARRAY) return fallback;
    RValue cell;
    if (!ReadArrayElement(row, y, cell)) return fallback;
    return RValueToDouble(cell);
}

// Helper: call a 0-arg compiled YYC script returning a numeric real.
static double CallYycScriptReal0(YYGML_ScriptFn fn, double fallback) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf) return fallback;
    RValue res; memset(&res, 0, sizeof(res));
    RValue* argPtrs[1] = { nullptr };
    double out = fallback;
    g_fn_push_ctx(g_savedSelf);
    try {
        fn(g_savedSelf, g_savedOther, res, 0, argPtrs);
        if ((res.kind & 0x1F) != KIND_UNDEFINED) out = RValueToDouble(res);
    } catch (...) {}
    if (g_fn_free_rvalue && ((res.kind & 0x1F) == KIND_STRING || (res.kind & 0x1F) == KIND_ARRAY)) {
        try { g_fn_free_rvalue(&res); } catch (...) {}
    }
    g_fn_pop_ctx(1);
    return out;
}

// Helper: call a 1-arg compiled YYC script taking a real and returning a real.
static double CallYycScriptReal1(YYGML_ScriptFn fn, double argVal, double fallback) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf) return fallback;
    RValue arg; MakeRealRValue(&arg, argVal);
    RValue* argPtrs[1] = { &arg };
    RValue res; memset(&res, 0, sizeof(res));
    double out = fallback;
    g_fn_push_ctx(g_savedSelf);
    try {
        fn(g_savedSelf, g_savedOther, res, 1, argPtrs);
        if ((res.kind & 0x1F) != KIND_UNDEFINED) out = RValueToDouble(res);
    } catch (...) {}
    if (g_fn_free_rvalue && ((res.kind & 0x1F) == KIND_STRING || (res.kind & 0x1F) == KIND_ARRAY)) {
        try { g_fn_free_rvalue(&res); } catch (...) {}
    }
    g_fn_pop_ctx(1);
    return out;
}

// Helper: call a 1-arg compiled YYC script taking a real and returning a cleaned string.
static std::string CallYycScriptString1(YYGML_ScriptFn fn, double argVal) {
    if (!fn || !g_fn_push_ctx || !g_fn_pop_ctx || !g_savedSelf) return std::string();
    RValue arg; MakeRealRValue(&arg, argVal);
    RValue* argPtrs[1] = { &arg };
    RValue res; memset(&res, 0, sizeof(res));
    std::string out;
    g_fn_push_ctx(g_savedSelf);
    try {
        fn(g_savedSelf, g_savedOther, res, 1, argPtrs);
        if ((res.kind & 0x1F) == KIND_STRING) {
            const char* s = RValueToString(res);
            if (s && s[0]) {
                char c1[512], c2[512];
                CleanTextForSpeech(s, c1, sizeof(c1));
                CleanKeyPlaceholders(c1, c2, sizeof(c2));
                out = c2;
            }
        }
    } catch (...) {}
    if (g_fn_free_rvalue && ((res.kind & 0x1F) == KIND_STRING || (res.kind & 0x1F) == KIND_ARRAY)) {
        try { g_fn_free_rvalue(&res); } catch (...) {}
    }
    g_fn_pop_ctx(1);
    return out;
}

// Helper: true when a modal message or loot popup is currently on top of a minigame/station.
static bool ModalPopupAlive() {
    if (g_messageObjIndex >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_messageObjIndex) > 0) return true;
    if (g_objIdx_optionmessage >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_optionmessage) > 0) return true;
    if (g_objIdx_artifactbox >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_artifactbox) > 0) return true;
    return false;
}

// ============================================================
// Gate of the Gods (`obj_gatemenu`) — Graph A11y kernel port (Layer 15).
// Mode 0: paged god boss list (`bosses[]`, `pageSelected`, `itemsperpage`, `itemsonpage`,
//         `itemSelected`, `quant` keys, live trait description in `self.str`).
// Mode 1: difficulty digit editor (`digits[1..length]`, `digitSelected`, `realnum`, `val` max).
// ============================================================
static nav::Screen g_gateMenuScreen;
static double      g_gateOpenInst   = -1;
static int         g_gateOpenFrame  = 0;
static int         g_gateLastPage   = -1;
static std::string g_gateSyncedId;

static double GateMenuInstId() {
    if (g_objIdx_gatemenu < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_gatemenu);
}

static std::string GateBossNameForSlot(double instId, int page, int perPage, int slot) {
    RValue arr;
    if (!ReadInstanceArray(instId, "bosses", arr) || (arr.kind & 0x1F) != KIND_ARRAY) return std::string();
    int idx = (page - 1) * perPage + slot;
    RValue elem;
    if (!ReadArrayElement(arr, idx, elem)) return std::string();
    int bossId = (int)RValueToDouble(elem);
    std::string nm = CallYycScriptString1(g_fn_scr_GodBossName, (double)bossId);
    if (!nm.empty()) return nm;
    const char* fallback = GetGodName(bossId);
    return (fallback && fallback[0]) ? std::string(fallback) : ("God " + std::to_string(slot));
}

static void GateMenuBuild(graph::GraphBuilder& b) {
    double instId = GateMenuInstId();
    if (instId <= 0) return;

    int mode = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0.0);
    int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    int pages = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1.0);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 10.0);
    int onPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 0.0);
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", 1.0);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 10;

    if (mode == 0) {
        if (onPage < 1 || onPage > 30) return;
        int keys = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "quant", 0.0);
        b.PushContext(FormatGateGodHeader(keys));
        for (int i = 1; i <= onPage; i++) {
            int slot = i;
            std::string godName = GateBossNameForSlot(instId, page, perPage, slot);
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [godName, page, pages, slot]() {
                    double id = GateMenuInstId();
                    std::string trait;
                    if (id > 0) {
                        int curSel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "itemSelected", 1.0);
                        if (curSel == slot) {
                            const char* rawStr = ReadInstanceString(g_savedSelf, g_savedOther, id, "str");
                            if (rawStr && rawStr[0]) {
                                char c1[1024], c2[1024];
                                CleanTextForSpeech(rawStr, c1, sizeof(c1));
                                CleanKeyPlaceholders(c1, c2, sizeof(c2));
                                trait = c2;
                            }
                        }
                    }
                    bool showPage = (page != g_gateLastPage);
                    return FormatGateGodEntry(godName, trait, page, pages, showPage);
                }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("gate:0:" + std::to_string(page) + ":" + std::to_string(i)), vt);
        }
        b.PopContext();
    } else {
        int maxDiff = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "val", 1.0);
        std::string godName = GateBossNameForSlot(instId, page, perPage, sel);
        int len = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "length", 3.0);
        if (len < 1 || len > 12) len = 3;
        b.PushContext(FormatGateDifficultyHeader(godName, maxDiff));
        for (int i = 1; i <= len; i++) {
            int pos = i;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [pos]() {
                    double id = GateMenuInstId();
                    if (id <= 0) return std::string();
                    int diff = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "realnum", 1.0);
                    int elvl = (int)CallYycScriptReal1(g_fn_scr_GodBattleLevel, (double)diff, 0.0);
                    int dval = 0;
                    RValue dArr;
                    if (ReadInstanceArray(id, "digits", dArr) && (dArr.kind & 0x1F) == KIND_ARRAY) {
                        RValue el;
                        if (ReadArrayElement(dArr, pos, el)) dval = (int)RValueToDouble(el);
                    }
                    return FormatGateDifficultyDigit(diff, elvl, pos, dval);
                }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("gate:1:" + std::to_string(i)), vt);
        }
        b.PopContext();
    }
}

static void GateMenuSyncSelection() {
    if (!g_navigator) return;
    double instId = GateMenuInstId();
    if (instId <= 0) return;

    int mode = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0.0);
    std::string nodeId;
    int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    if (mode == 0) {
        int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", 1.0);
        if (sel < 1) sel = 1;
        nodeId = "gate:0:" + std::to_string(page) + ":" + std::to_string(sel);
    } else {
        int dsel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "digitSelected", 1.0);
        if (dsel < 1) dsel = 1;
        nodeId = "gate:1:" + std::to_string(dsel);
    }
    if (nodeId == g_gateSyncedId) return;
    g_gateSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
    if (mode == 0) g_gateLastPage = page;
}

static void RegisterGateMenuScreen(nav::ScreenManager& mgr) {
    g_gateMenuScreen.ScreenName = "";
    g_gateMenuScreen.Layer      = 15;
    g_gateMenuScreen.LiveWatch  = true;
    g_gateMenuScreen.IsActive   = []() -> bool {
        double id = GateMenuInstId();
        if (id <= 0) { g_gateOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_gateOpenInst) { g_gateOpenInst = id; g_gateOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_gateOpenFrame) >= 2;
    };
    g_gateMenuScreen.Build    = [](graph::GraphBuilder& b) { GateMenuBuild(b); };
    g_gateMenuScreen.OnPush   = []() { g_gateSyncedId.clear(); g_gateLastPage = -1; };
    g_gateMenuScreen.OnFocus  = []() { g_gateSyncedId.clear(); GateMenuSyncSelection(); };
    g_gateMenuScreen.OnUpdate = []() { GateMenuSyncSelection(); };
    mgr.Register(&g_gateMenuScreen);
}

// ============================================================
// Fame Rewards Screen (`obj_famescreen`) — Graph A11y kernel port (Layer 20).
// Sister to obj_victoryscreen: announces Current Fame Rank + Fame Earned on open,
// and speaks a one-shot rank-up / applied alert when stage >= 2 or fillticks >= 75.
// ============================================================
static nav::Screen g_fameScreen;
static double      g_fameOpenInst   = -1;
static int         g_fameOpenFrame  = 0;
static double      g_fameSyncedInst = -1;
static bool        g_fameAppliedAnn = false;

static double FameScreenInstId() {
    if (g_objIdx_famescreen < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_famescreen);
}

static std::string ReadFameStatusText(double instId, bool applied) {
    int rank = (int)CallYycScriptReal0(g_fn_scr_FameLevel, -1.0);
    if (rank < 0) rank = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "lvl", 0.0);
    std::string earned = ReadGlobalNumericText("fame_earned");
    bool rankGained = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "rank_gained", 0.0) > 0.0;
    return FormatFameSummary(rank, earned, applied, rankGained);
}

static void FameBuild(graph::GraphBuilder& b) {
    double instId = FameScreenInstId();
    if (instId <= 0) return;
    b.SuppressChildPositions();
    graph::NodeVtable vt;
    vt.Announcements.push_back(graph::NodeAnnouncement(
        []() {
            double id = FameScreenInstId();
            if (id <= 0) return std::string();
            int st = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0.0);
            int ft = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "fillticks", 0.0);
            return ReadFameStatusText(id, st >= 2 || (st >= 1 && ft >= 75));
        }, graph::kind::Label));
    b.Add(graph::ControlId::Structural("fame:1"), vt);
}

static void FameSync(bool immediate) {
    if (!g_navigator) return;
    double instId = FameScreenInstId();
    if (instId <= 0) return;

    if (immediate || instId != g_fameSyncedInst) {
        g_fameSyncedInst = instId;
        g_fameAppliedAnn = false;
        g_navigator->SyncToStructural(graph::ControlId::Structural("fame:1"));
        return;
    }

    int st = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0.0);
    int ft = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "fillticks", 0.0);
    if (!g_fameAppliedAnn && (st >= 2 || (st >= 1 && ft >= 75))) {
        g_fameAppliedAnn = true;
        std::string msg = ReadFameStatusText(instId, true);
        if (!msg.empty()) SpeakText(msg.c_str(), false);
    }
}

static void RegisterFameScreen(nav::ScreenManager& mgr) {
    g_fameScreen.ScreenName = "";
    g_fameScreen.Layer      = 20;
    g_fameScreen.LiveWatch  = false;
    g_fameScreen.IsActive   = []() -> bool {
        double id = FameScreenInstId();
        if (id <= 0) { g_fameOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_fameOpenInst) { g_fameOpenInst = id; g_fameOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_fameOpenFrame) >= 3;
    };
    g_fameScreen.Build    = [](graph::GraphBuilder& b) { FameBuild(b); };
    g_fameScreen.OnPush   = []() { g_fameSyncedInst = -1; g_fameAppliedAnn = false; };
    g_fameScreen.OnFocus  = []() { FameSync(true); };
    g_fameScreen.OnUpdate = []() { FameSync(false); };
    mgr.Register(&g_fameScreen);
}

// ============================================================
// Gambling Dwarf Minigame 1: Keno (`obj_keno`, Layer 15).
// 10x8 grid of creatures (`selectx` 1..10, `selecty` 1..8, `creatures[x][y]`,
// `selection[x][y]`, `correct[x][y]`, `choices` 15..0, F quick-picks remaining).
// ============================================================
static nav::Screen g_kenoScreen;
static double      g_kenoOpenInst     = -1;
static int         g_kenoOpenFrame    = 0;
static int         g_kenoLastChoices  = -1;
static bool        g_kenoResultSpoken = false;
static std::string g_kenoSyncedId;

static double KenoInstId() {
    if (g_objIdx_keno < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_keno);
}

static void KenoBuild(graph::GraphBuilder& b) {
    double instId = KenoInstId();
    if (instId <= 0) return;

    int choices = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "choices", 15.0);
    b.SuppressChildPositions();
    b.PushContext(TrFmt(MSTR_SCR_KENO_HDR, std::to_string(choices > 0 ? choices : 15)));
    for (int y = 1; y <= 8; y++) {
        for (int x = 1; x <= 10; x++) {
            int cx = x, cy = y;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [cx, cy]() {
                    double id = KenoInstId();
                    if (id <= 0) return std::string();
                    RValue cArr, sArr, wArr;
                    std::string cname = "Creature";
                    if (ReadInstanceArray(id, "creatures", cArr)) {
                        int cid = (int)ReadArray2DReal(cArr, cx, cy, -1.0);
                        if (cid >= 0) {
                            const char* n = GetCreatureName(cid);
                            if (n && n[0]) cname = n;
                        }
                    }
                    bool sel = ReadInstanceArray(id, "selection", sArr) && ReadArray2DReal(sArr, cx, cy, 0.0) > 0.0;
                    bool win = ReadInstanceArray(id, "correct", wArr) && ReadArray2DReal(wArr, cx, cy, 0.0) > 0.0;
                    int rem = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "choices", 0.0);
                    return FormatKenoCell(cy, cx, cname, sel, win, rem);
                }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("keno:" + std::to_string(y) + ":" + std::to_string(x)), vt);
        }
    }
    b.PopContext();
}

static void KenoSync(bool immediate) {
    if (!g_navigator) return;
    double instId = KenoInstId();
    if (instId <= 0) return;

    int choices = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "choices", 0.0);
    int showPrize = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "show_prize", 0.0);
    int shown = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "shown", 0.0);

    if (immediate) {
        g_kenoLastChoices  = choices;
        g_kenoResultSpoken = false;
        g_kenoSyncedId.clear();
    }

    // Announce drawing start when all 15 creatures have been picked
    if (g_kenoLastChoices > 0 && choices <= 0) {
        SpeakText(Tr(MSTR_SCR_KENO_DRAWING), false);
    }
    g_kenoLastChoices = choices;

    // Announce final payout once all 15 winning creatures finish revealing
    if (!g_kenoResultSpoken && (showPrize > 0 || shown >= 15)) {
        g_kenoResultSpoken = true;
        int matches = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "right", 0.0);
        double winBase = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "win", 0.0);
        double tickets = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "tickets", 1.0);
        int chests = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "chests", 0.0);
        long long totalNotoriety = (long long)(winBase * (tickets > 0 ? tickets : 1.0) + 0.5);
        std::string res = FormatKenoResult(matches, totalNotoriety, chests);
        SpeakText(res.c_str(), true);
        return;
    }

    if (choices > 0 || immediate) {
        int sx = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "selectx", 1.0);
        int sy = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "selecty", 1.0);
        if (sx < 1) sx = 1; if (sx > 10) sx = 10;
        if (sy < 1) sy = 1; if (sy > 8) sy = 8;
        std::string nid = "keno:" + std::to_string(sy) + ":" + std::to_string(sx);
        if (nid != g_kenoSyncedId) {
            g_kenoSyncedId = nid;
            g_navigator->SyncToStructural(graph::ControlId::Structural(nid));
        }
    }
}

static void RegisterKenoScreen(nav::ScreenManager& mgr) {
    g_kenoScreen.ScreenName = "";
    g_kenoScreen.Layer      = 15;
    g_kenoScreen.LiveWatch  = true;
    g_kenoScreen.IsActive   = []() -> bool {
        double id = KenoInstId();
        if (id <= 0) { g_kenoOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_kenoOpenInst) { g_kenoOpenInst = id; g_kenoOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_kenoOpenFrame) >= 2;
    };
    g_kenoScreen.Build    = [](graph::GraphBuilder& b) { KenoBuild(b); };
    g_kenoScreen.OnPush   = []() { g_kenoSyncedId.clear(); g_kenoLastChoices = -1; g_kenoResultSpoken = false; };
    g_kenoScreen.OnFocus  = []() { KenoSync(true); };
    g_kenoScreen.OnUpdate = []() { KenoSync(false); };
    mgr.Register(&g_kenoScreen);
}

// ============================================================
// Gambling Dwarf Minigame 2: Scratch Card (`obj_scratchcard`, Layer 15).
// 3x3 grid (`selectx` 1..3, `selecty` 1..3, `choices` 5..0, `uncoveredx/y`, `prize[1..9]`).
// ============================================================
static nav::Screen g_scratchCardScreen;
static double      g_scratchOpenInst  = -1;
static int         g_scratchOpenFrame = 0;
static std::string g_scratchSyncedId;

static double ScratchCardInstId() {
    if (g_objIdx_scratchcard < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_scratchcard);
}

static bool IsScratchCellUncovered(double instId, int cx, int cy) {
    RValue ux, uy;
    if (!ReadInstanceArray(instId, "uncoveredx", ux) || !ReadInstanceArray(instId, "uncoveredy", uy))
        return false;
    for (int i = 1; i <= 9; i++) {
        RValue ex, ey;
        if (!ReadArrayElement(ux, i, ex) || !ReadArrayElement(uy, i, ey)) break;
        if ((int)RValueToDouble(ex) == cx && (int)RValueToDouble(ey) == cy) return true;
    }
    return false;
}

static void ScratchCardBuild(graph::GraphBuilder& b) {
    double instId = ScratchCardInstId();
    if (instId <= 0) return;

    int choices = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "choices", 5.0);
    b.SuppressChildPositions();
    b.PushContext(TrFmt(MSTR_SCR_SCRATCH_HDR, std::to_string(choices > 0 ? choices : 5)));
    for (int y = 1; y <= 3; y++) {
        for (int x = 1; x <= 3; x++) {
            int cx = x, cy = y;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [cx, cy]() {
                    double id = ScratchCardInstId();
                    if (id <= 0) return std::string();
                    bool uncov = IsScratchCellUncovered(id, cx, cy);
                    int pval = 0;
                    if (uncov) {
                        RValue pArr;
                        if (ReadInstanceArray(id, "prize", pArr)) {
                            int k = (cy - 1) * 3 + cx;
                            RValue el;
                            if (ReadArrayElement(pArr, k, el)) pval = (int)RValueToDouble(el);
                        }
                    }
                    int rem = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "choices", 0.0);
                    return FormatScratchCardCell(cy, cx, uncov, pval, rem);
                }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("scratch:" + std::to_string(y) + ":" + std::to_string(x)), vt);
        }
    }
    b.PopContext();
}

static void ScratchCardSync(bool immediate) {
    if (!g_navigator) return;
    double instId = ScratchCardInstId();
    if (instId <= 0) return;

    if (immediate) g_scratchSyncedId.clear();
    int sx = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "selectx", 1.0);
    int sy = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "selecty", 1.0);
    if (sx < 1) sx = 1; if (sx > 3) sx = 3;
    if (sy < 1) sy = 1; if (sy > 3) sy = 3;
    std::string nid = "scratch:" + std::to_string(sy) + ":" + std::to_string(sx);
    if (nid != g_scratchSyncedId) {
        g_scratchSyncedId = nid;
        g_navigator->SyncToStructural(graph::ControlId::Structural(nid));
    }
}

static void RegisterScratchCardScreen(nav::ScreenManager& mgr) {
    g_scratchCardScreen.ScreenName = "";
    g_scratchCardScreen.Layer      = 15;
    g_scratchCardScreen.LiveWatch  = true;
    g_scratchCardScreen.IsActive   = []() -> bool {
        double id = ScratchCardInstId();
        if (id <= 0) { g_scratchOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_scratchOpenInst) { g_scratchOpenInst = id; g_scratchOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_scratchOpenFrame) >= 2;
    };
    g_scratchCardScreen.Build    = [](graph::GraphBuilder& b) { ScratchCardBuild(b); };
    g_scratchCardScreen.OnPush   = []() { g_scratchSyncedId.clear(); };
    g_scratchCardScreen.OnFocus  = []() { ScratchCardSync(true); };
    g_scratchCardScreen.OnUpdate = []() { ScratchCardSync(false); };
    mgr.Register(&g_scratchCardScreen);
}

// ============================================================
// Gambling Dwarf Minigame 3: Board Game (`obj_boardgame`, Layer 15).
// Turn-based die roll (`turns`, `rolling`, `moving`, `d`, `pos_cur` 1..24).
// Space rewards & messages speak via obj_message / obj_artifactbox; this screen
// announces state transitions (ready to roll, rolling die, rolled N, next turn).
// ============================================================
static nav::Screen g_boardGameScreen;
static double      g_boardOpenInst  = -1;
static int         g_boardOpenFrame = 0;

static double BoardGameInstId() {
    if (g_objIdx_boardgame < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_boardgame);
}

static void BoardGameBuild(graph::GraphBuilder& b) {
    if (BoardGameInstId() <= 0) return;
    b.SuppressChildPositions();
    b.PushContext(Tr(MSTR_SCR_BOARD_GAME));
    graph::NodeVtable vt;
    vt.Announcements.push_back(graph::NodeAnnouncement(
        []() {
            double id = BoardGameInstId();
            if (id <= 0) return std::string();
            int pos   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pos_cur", 1.0);
            int turns = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "turns", 0.0);
            bool roll = ReadInstanceReal(g_savedSelf, g_savedOther, id, "rolling", 0.0) > 0.0;
            bool mov  = ReadInstanceReal(g_savedSelf, g_savedOther, id, "moving", 0.0) > 0.0;
            int die   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "d", 0.0);
            return FormatBoardGameStatus(pos, turns, roll, mov, die);
        }, graph::kind::Label, /*live=*/true));
    b.Add(graph::ControlId::Structural("board:1"), vt);
    b.PopContext();
}

static void RegisterBoardGameScreen(nav::ScreenManager& mgr) {
    g_boardGameScreen.ScreenName = "";
    g_boardGameScreen.Layer      = 15;
    g_boardGameScreen.LiveWatch  = true;
    g_boardGameScreen.IsActive   = []() -> bool {
        double id = BoardGameInstId();
        if (id <= 0) { g_boardOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_boardOpenInst) { g_boardOpenInst = id; g_boardOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_boardOpenFrame) >= 2;
    };
    g_boardGameScreen.Build   = [](graph::GraphBuilder& b) { BoardGameBuild(b); };
    g_boardGameScreen.OnFocus = []() {
        if (g_navigator) g_navigator->SyncToStructural(graph::ControlId::Structural("board:1"));
    };
    mgr.Register(&g_boardGameScreen);
}

// ============================================================
// Gambling Dwarf Minigame 4: Slot Machines (`obj_slot1` / `obj_slotparent`, Layer 15).
// Master reel `obj_slot1` tracks `spins`, `running`, `wins`, `quit`.
// Win/jackpot/out-of-spins popups speak via obj_message / obj_artifactbox; this
// screen announces spins remaining, "Spinning.", and "No match." when a spin misses.
// ============================================================
static nav::Screen g_slotMachineScreen;
static double      g_slotOpenInst   = -1;
static int         g_slotOpenFrame  = 0;
static bool        g_slotWasRunning = false;
static int         g_slotPrevWins   = 0;
static bool        g_slotLastNoMatch = false;

static double SlotMachineInstId() {
    if (g_objIdx_slot1 >= 0) {
        double id = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_slot1);
        if (id > 0) return id;
    }
    if (g_objIdx_slotparent >= 0) {
        return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_slotparent);
    }
    return -1;
}

static void SlotMachineBuild(graph::GraphBuilder& b) {
    if (SlotMachineInstId() <= 0) return;
    b.SuppressChildPositions();
    b.PushContext(Tr(MSTR_SCR_SLOT_MACHINE));
    graph::NodeVtable vt;
    vt.Announcements.push_back(graph::NodeAnnouncement(
        []() {
            double id = SlotMachineInstId();
            if (id <= 0) return std::string();
            int spins = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "spins", 0.0);
            bool run  = ReadInstanceReal(g_savedSelf, g_savedOther, id, "running", 0.0) > 0.0;
            return FormatSlotMachineStatus(spins, run, g_slotLastNoMatch);
        }, graph::kind::Label, /*live=*/true));
    b.Add(graph::ControlId::Structural("slot:1"), vt);
    b.PopContext();
}

static void SlotMachineSync(bool immediate) {
    double id = SlotMachineInstId();
    if (id <= 0) return;
    bool run = ReadInstanceReal(g_savedSelf, g_savedOther, id, "running", 0.0) > 0.0;
    int wins = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "wins", 0.0);
    if (immediate) {
        g_slotWasRunning  = run;
        g_slotPrevWins    = wins;
        g_slotLastNoMatch = false;
        if (g_navigator) g_navigator->SyncToStructural(graph::ControlId::Structural("slot:1"));
        return;
    }
    if (run && !g_slotWasRunning) {
        g_slotPrevWins    = wins;
        g_slotLastNoMatch = false;
    } else if (!run && g_slotWasRunning) {
        g_slotLastNoMatch = (wins == g_slotPrevWins);
    }
    g_slotWasRunning = run;
}

static void RegisterSlotMachineScreen(nav::ScreenManager& mgr) {
    g_slotMachineScreen.ScreenName = "";
    g_slotMachineScreen.Layer      = 15;
    g_slotMachineScreen.LiveWatch  = true;
    g_slotMachineScreen.IsActive   = []() -> bool {
        double id = SlotMachineInstId();
        if (id <= 0) { g_slotOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_slotOpenInst) { g_slotOpenInst = id; g_slotOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_slotOpenFrame) >= 2;
    };
    g_slotMachineScreen.Build    = [](graph::GraphBuilder& b) { SlotMachineBuild(b); };
    g_slotMachineScreen.OnPush   = []() { g_slotWasRunning = false; g_slotLastNoMatch = false; };
    g_slotMachineScreen.OnFocus  = []() { SlotMachineSync(true); };
    g_slotMachineScreen.OnUpdate = []() { SlotMachineSync(false); };
    mgr.Register(&g_slotMachineScreen);
}

// ============================================================
// Batch 2 Shared Helpers — exact creature level, summary fields, numeric text
// ============================================================
static std::string ReadInstanceNumericText(double instId, const char* varName) {
    if (instId <= 0 || !varName || !g_fn_variable_instance_get) return "0";
    if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, varName)) return "0";
    RValue args[2], res;
    MakeRealRValue(&args[0], instId);
    RefString ref;
    MakeStringRValue(&args[1], &ref, varName);
    memset(&res, 0, sizeof(res));
    g_fn_variable_instance_get(res, g_savedSelf, g_savedOther, 2, args);
    std::string out = "0";
    int k = res.kind & 0x1F;
    if (k == KIND_STRING) {
        const char* s = RValueToString(res);
        if (s && s[0]) out = FormatRewardNumber(std::string(s));
    } else if (k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64 || k == KIND_BOOL) {
        double v = RValueToDouble(res);
        char buf[64];
        snprintf(buf, sizeof(buf), "%.0f", v);
        out = FormatRewardNumber(std::string(buf));
    }
    if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY)) {
        try { g_fn_free_rvalue(&res); } catch (...) {}
    }
    return out;
}

static int ReadCreatureLevelExact(double critInst) {
    if (critInst <= 0) return -1;
    // Prefer exact YYC scr_CreatureLevel(crit.xp) (handles big-number strings too)
    if (g_fn_scr_CreatureLevel && g_fn_variable_instance_get &&
        InstanceVarExists(g_savedSelf, g_savedOther, critInst, "xp")) {
        RValue args[2], xpVal;
        MakeRealRValue(&args[0], critInst);
        RefString ref;
        MakeStringRValue(&args[1], &ref, "xp");
        memset(&xpVal, 0, sizeof(xpVal));
        g_fn_variable_instance_get(xpVal, g_savedSelf, g_savedOther, 2, args);
        int k = xpVal.kind & 0x1F;
        if (k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64 || k == KIND_STRING) {
            double lv = CallYYCScriptReal1(g_fn_scr_CreatureLevel, xpVal, -1.0);
            if (g_fn_free_rvalue && (k == KIND_STRING || k == KIND_ARRAY)) {
                try { g_fn_free_rvalue(&xpVal); } catch (...) {}
            }
            if (lv >= 1.0) return (int)lv;
        }
    }
    int lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "level", -1);
    if (lvl < 1) lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "lvl", -1);
    if (lvl < 1 && InstanceVarExists(g_savedSelf, g_savedOther, critInst, "xp")) {
        double xp = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "xp", -1);
        if (xp >= 0) lvl = std::max(1, (int)floor(sqrt(xp / 20.0)));
    }
    return lvl;
}

static void ReadCreatureBriefInfo(
    double critInst,
    std::string& outName,
    int& outLvl,
    std::string& outCls,
    std::string& outRace)
{
    outName.clear();
    outLvl = -1;
    outCls.clear();
    outRace.clear();
    if (critInst <= 0) return;

    auto cleanField = [&](const char* key) -> std::string {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, critInst, key)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, critInst, key);
        if (!s || !s[0]) return std::string();
        char c1[256], c2[256];
        CleanTextForSpeech(s, c1, sizeof(c1));
        CleanKeyPlaceholders(c1, c2, sizeof(c2));
        return std::string(c2);
    };

    std::string nick = cleanField("nickname");
    std::string base = cleanField("name");
    if (!nick.empty()) {
        outName = nick;
        if (!base.empty() && base != nick) outName += " (" + base + ")";
    } else {
        outName = base;
    }

    outLvl = ReadCreatureLevelExact(critInst);
    outCls = cleanField("class");
    if (outCls.empty() && g_fn_scr_CreatureClass) {
        int cid = (int)CallYycScriptReal1(g_fn_scr_CreatureClass, critInst, -1.0);
        if (cid >= 0 && cid < CLASS_COUNT) {
            const char* cn = GetLocalizedClassName(cid);
            if (cn && cn[0]) outCls = cn;
        }
    }
    outRace = cleanField("race");
}

// ============================================================
// Creature Battle Menu (`obj_creaturebattlemenu`) — Graph A11y kernel port (Layer 10).
// Sits below obj_battlespellbook (15), obj_history (15), obj_inspect (18),
// obj_confirmflee (20), obj_victoryscreen (20), and obj_tutorialmsg (25).
// Waits briefly for A2 to queue the creature turn message before speaking the
// focused action, and announces Turbo Mode changes on Left/Right (A/D).
// ============================================================
static nav::Screen g_battleMenuScreen;
static double      g_battleMenuOpenInst   = -1;
static int         g_battleMenuOpenFrame  = 0;
static std::string g_battleMenuSyncedId;
static int         g_battleMenuLastTurbo  = -1;

static double BattleMenuInstId() {
    if (g_objIdx_creaturebattlemenu < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_creaturebattlemenu);
}

static bool BattleMenuPendingTurnMsg() {
    if (!g_inBattle || g_objIdx_battlemessage < 0) return false;
    double msgId = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_battlemessage);
    if (msgId <= 0) return false;
    const char* text = ReadInstanceString(g_savedSelf, g_savedOther, msgId, "msg");
    if (!text || !text[0]) text = ReadInstanceString(g_savedSelf, g_savedOther, msgId, "message");
    if (!text || !text[0]) return false;
    const char* sub = SubstitutePlaceholders(text);
    return (sub && sub[0] && strcmp(sub, g_lastMessageText) != 0);
}

static void BattleMenuBuild(graph::GraphBuilder& b) {
    double instId = BattleMenuInstId();
    if (instId <= 0) return;

    RValue arr;
    if (!ReadInstanceArray(instId, "menuText", arr) || (arr.kind & 0x1F) != KIND_ARRAY) return;
    int len = GetArrayLength(arr, 32);
    for (int i = 1; i < len; i++) {
        RValue elem;
        if (!ReadArrayElement(arr, i, elem)) break;
        const char* s = RValueToString(elem);
        if (!s || !s[0]) break;
        char c1[256], c2[256];
        CleanTextForSpeech(s, c1, sizeof(c1));
        CleanKeyPlaceholders(c1, c2, sizeof(c2));
        std::string lbl(c2);
        if (lbl.empty()) continue;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([lbl]() { return lbl; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("bmenu:" + std::to_string(i)), vt);
    }
}

static void BattleMenuSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = BattleMenuInstId();
    if (instId <= 0) return;

    // Live watch for Turbo Mode toggle via Left/Right (A/D) while in battle menu
    int turbo = (int)ReadGlobalReal("turbomode", 0.0);
    if (immediate || g_battleMenuLastTurbo < 0) {
        g_battleMenuLastTurbo = turbo;
    } else if (turbo != g_battleMenuLastTurbo) {
        g_battleMenuLastTurbo = turbo;
        const char* key = (turbo == 1) ? "L_B_TURBOMODE_TURBO"
                        : (turbo == 2) ? "L_B_TURBOMODE_ULTRA"
                                       : "L_B_TURBOMODE_OFF";
        std::string locName = LczOptionLabel(key, FormatBattleTurboModeName(turbo).c_str());
        std::string msg = FormatBattleTurboModeChange(turbo, locName);
        SpeakText(msg.c_str(), /*interrupt=*/true);
    }

    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1.0);
    if (sel < 1) sel = 1;
    std::string nodeId = "bmenu:" + std::to_string(sel);
    if (!immediate && nodeId == g_battleMenuSyncedId) return;
    g_battleMenuSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
}

static void RegisterBattleMenuScreen(nav::ScreenManager& mgr) {
    g_battleMenuScreen.ScreenName = "";
    g_battleMenuScreen.Layer      = 10;
    g_battleMenuScreen.LiveWatch  = false;
    g_battleMenuScreen.IsActive   = []() -> bool {
        double id = BattleMenuInstId();
        if (id <= 0) { g_battleMenuOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (ReadGlobalReal("show_history", 0.0) > 0.0) return false;
        if (ReadGlobalReal("needselector", 0.0) > 0.0) return false;
        if (id != g_battleMenuOpenInst) {
            g_battleMenuOpenInst  = id;
            g_battleMenuOpenFrame = g_frameCount;
            return false;
        }
        int age = g_frameCount - g_battleMenuOpenFrame;
        if (age < 2) return false;
        if (age < 12 && BattleMenuPendingTurnMsg()) return false;
        return true;
    };
    g_battleMenuScreen.Build    = [](graph::GraphBuilder& b) { BattleMenuBuild(b); };
    g_battleMenuScreen.OnPush   = []() { g_battleMenuSyncedId.clear(); g_battleMenuLastTurbo = -1; };
    g_battleMenuScreen.OnFocus  = []() { g_battleMenuSyncedId.clear(); BattleMenuSyncSelection(true); };
    g_battleMenuScreen.OnUpdate = []() { BattleMenuSyncSelection(false); };
    mgr.Register(&g_battleMenuScreen);
}

// ============================================================
// Confirm Forfeit / Flee Battle (`obj_confirmflee`) — Graph A11y kernel port (Layer 20).
// Prompt: L_B_FLEE_HEADER ("Forfeit?"), Options: menuText[1..2] (Yes / No), default menuSelected=2.
// ============================================================
static nav::Screen g_confirmFleeScreen;
static double      g_confirmFleeOpenInst  = -1;
static int         g_confirmFleeOpenFrame = 0;
static std::string g_confirmFleeSyncedId;

static double ConfirmFleeInstId() {
    if (g_objIdx_confirmflee < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_confirmflee);
}

static void ConfirmFleeBuild(graph::GraphBuilder& b) {
    double instId = ConfirmFleeInstId();
    if (instId <= 0) return;

    std::string header = LczOptionLabel("L_B_FLEE_HEADER", "Forfeit?");
    b.PushContext(header);

    RValue arr;
    bool hasArr = ReadInstanceArray(instId, "menuText", arr) && (arr.kind & 0x1F) == KIND_ARRAY;
    int added = 0;
    if (hasArr) {
        int len = GetArrayLength(arr, 10);
        for (int i = 1; i < len; i++) {
            RValue elem;
            if (!ReadArrayElement(arr, i, elem)) break;
            const char* s = RValueToString(elem);
            if (!s || !s[0]) break;
            char c1[128], c2[128];
            CleanTextForSpeech(s, c1, sizeof(c1));
            CleanKeyPlaceholders(c1, c2, sizeof(c2));
            std::string lbl(c2);
            if (lbl.empty()) continue;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement([lbl]() { return lbl; }, graph::kind::Label));
            b.Add(graph::ControlId::Structural("flee:" + std::to_string(i)), vt);
            added++;
        }
    }
    if (added == 0) {
        std::string yesLbl = LczOptionLabel("L_B_FLEE_YES", "Yes");
        std::string noLbl  = LczOptionLabel("L_B_FLEE_NO", "No");
        graph::NodeVtable vt1, vt2;
        vt1.Announcements.push_back(graph::NodeAnnouncement([yesLbl]() { return yesLbl; }, graph::kind::Label));
        vt2.Announcements.push_back(graph::NodeAnnouncement([noLbl]()  { return noLbl;  }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("flee:1"), vt1);
        b.Add(graph::ControlId::Structural("flee:2"), vt2);
    }
    b.PopContext();
}

static void ConfirmFleeSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = ConfirmFleeInstId();
    if (instId <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 2.0);
    if (sel < 1) sel = 1;
    std::string nodeId = "flee:" + std::to_string(sel);
    if (!immediate && nodeId == g_confirmFleeSyncedId) return;
    g_confirmFleeSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
}

static void RegisterConfirmFleeScreen(nav::ScreenManager& mgr) {
    g_confirmFleeScreen.ScreenName = "";
    g_confirmFleeScreen.Layer      = 20;
    g_confirmFleeScreen.LiveWatch  = false;
    g_confirmFleeScreen.IsActive   = []() -> bool {
        double id = ConfirmFleeInstId();
        if (id <= 0) { g_confirmFleeOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_confirmFleeOpenInst) { g_confirmFleeOpenInst = id; g_confirmFleeOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_confirmFleeOpenFrame) >= 2;
    };
    g_confirmFleeScreen.Build    = [](graph::GraphBuilder& b) { ConfirmFleeBuild(b); };
    g_confirmFleeScreen.OnPush   = []() { g_confirmFleeSyncedId.clear(); };
    g_confirmFleeScreen.OnFocus  = []() { g_confirmFleeSyncedId.clear(); ConfirmFleeSyncSelection(true); };
    g_confirmFleeScreen.OnUpdate = []() { ConfirmFleeSyncSelection(false); };
    mgr.Register(&g_confirmFleeScreen);
}

// ============================================================
// Reorder Party (`obj_reorder`) — Graph A11y kernel port (Layer 15).
// Uses global.needcritselect, global.critselected (1..6), global.sorting (0/1),
// and global.sortselect (first chosen slot). Announces chosen creature, swap prompt,
// and swap confirmation when global.sorting transitions 1 -> 0.
// ============================================================
static nav::Screen g_reorderScreen;
static double      g_reorderOpenInst      = -1;
static int         g_reorderOpenFrame     = 0;
static std::string g_reorderSyncedId;
static int         g_reorderLastSorting   = 0;
static int         g_reorderLastSortSlot  = -1;
static double      g_reorderPrevInsts[7]  = {0};

static double ReorderInstId() {
    if (g_objIdx_reorder < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_reorder);
}

static void ReorderSnapshotParty() {
    for (int i = 1; i <= 6; i++) g_reorderPrevInsts[i] = PartyCreatureInst(i);
}

static void ReorderBuild(graph::GraphBuilder& b) {
    if (ReorderInstId() <= 0) return;
    int count = PartyCreatureCount();
    if (count < 1) return;

    int sorting  = (int)ReadGlobalReal("sorting", 0.0);
    int sortSlot = (int)ReadGlobalReal("sortselect", -1.0);
    std::string pickedName = (sorting > 0 && sortSlot >= 1 && sortSlot <= count)
                           ? PartyCreatureName(sortSlot) : std::string();
    std::string prompt = sorting > 0
        ? LczOptionLabel("L_REORDER_SWAP", "Choose a creature to swap it with.")
        : LczOptionLabel("L_REORDER_CHOOSE", "Choose the creature whose position you want to change.");

    b.PushContext(FormatReorderHeader(sorting > 0, pickedName, prompt));
    for (int i = 1; i <= count; i++) {
        int slot = i;
        bool isPicked = (sorting > 0 && slot == sortSlot);
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [slot, isPicked]() -> std::string {
                double cinst = PartyCreatureInst(slot);
                std::string nm, cls, race;
                int lvl = -1;
                ReadCreatureBriefInfo(cinst, nm, lvl, cls, race);
                return FormatPartyCreatureSummary(slot, nm, lvl, cls, race, isPicked);
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("reorder:" + std::to_string(sorting > 0 ? 1 : 0) + ":" + std::to_string(slot)), vt);
    }
    b.PopContext();
}

static void ReorderSyncSelection(bool immediate) {
    if (!g_navigator) return;
    if (ReorderInstId() <= 0) return;
    int count = PartyCreatureCount();
    if (count < 1) return;

    int sorting  = (int)ReadGlobalReal("sorting", 0.0) > 0 ? 1 : 0;
    int sortSlot = (int)ReadGlobalReal("sortselect", -1.0);
    int csel     = (int)ReadGlobalReal("critselected", 1.0);
    if (csel < 1) csel = 1;
    if (csel > count) csel = count;

    if (!immediate && g_reorderLastSorting == 1 && sorting == 0) {
        // Detect if a swap actually occurred (vs cancelled with Q)
        int changedA = -1, changedB = -1;
        for (int i = 1; i <= count; i++) {
            double cur = PartyCreatureInst(i);
            if (cur != g_reorderPrevInsts[i]) {
                if (changedA < 0) changedA = i;
                else if (changedB < 0) changedB = i;
            }
        }
        if (changedA > 0 && changedB > 0) {
            std::string nA = PartyCreatureName(changedA);
            std::string nB = PartyCreatureName(changedB);
            std::string msg = FormatReorderSwapDone(nA, nB);
            SpeakText(msg.c_str(), /*interrupt=*/false);
        }
    }
    if (immediate || sorting != g_reorderLastSorting) {
        ReorderSnapshotParty();
        g_reorderLastSorting  = sorting;
        g_reorderLastSortSlot = sortSlot;
    }

    std::string nodeId = "reorder:" + std::to_string(sorting) + ":" + std::to_string(csel);
    if (!immediate && nodeId == g_reorderSyncedId) return;
    g_reorderSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
}

static void RegisterReorderScreen(nav::ScreenManager& mgr) {
    g_reorderScreen.ScreenName = "";
    g_reorderScreen.Layer      = 15;
    g_reorderScreen.LiveWatch  = true;
    g_reorderScreen.IsActive   = []() -> bool {
        double id = ReorderInstId();
        if (id <= 0) { g_reorderOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_reorderOpenInst) { g_reorderOpenInst = id; g_reorderOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_reorderOpenFrame) >= 2;
    };
    g_reorderScreen.Build    = [](graph::GraphBuilder& b) { ReorderBuild(b); };
    g_reorderScreen.OnPush   = []() { g_reorderSyncedId.clear(); g_reorderLastSorting = 0; g_reorderLastSortSlot = -1; ReorderSnapshotParty(); };
    g_reorderScreen.OnFocus  = []() { g_reorderSyncedId.clear(); ReorderSyncSelection(true); };
    g_reorderScreen.OnUpdate = []() { ReorderSyncSelection(false); };
    mgr.Register(&g_reorderScreen);
}

// ============================================================
// Shared Party Creature Selector (`obj_creatureselector`) — Graph A11y kernel port (Layer 12).
// Always alive in overworld/castle rooms, dormant when global.needcritselect <= 0.
// Layer 12 sits above obj_menu (Layer 5) so standalone creature selection from Strategy,
// Backup Strategy, Item Sets, Blacksmith, Stable, etc. speaks cleanly, while yielding
// automatically to obj_menu's Creatures submenu (which already handles critselected) and
// sitting below Layer 15+ screens (obj_reorder, obj_itemmenu, obj_equipspellgems,
// obj_bsupgrade, obj_critsheet).
// ============================================================
static nav::Screen g_creatureSelectorScreen;
static bool        g_cselWasNeed     = false;
static int         g_cselNeedFrame   = 0;
static std::string g_cselSyncedId;

static std::string Batch5CreatureSelectPrompt();   // Batch 5 (defined with the Batch 5 screens)

static double CreatureSelectorInstId() {
    if (g_objIdx_creatureselector < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_creatureselector);
}

static bool MenuOwnsCreatureSelect() {
    double menuId = MenuInstId();
    if (menuId <= 0 || !NavOwnsMenu()) return false;
    std::string title = MenuTitle(menuId);
    if (title == "Creatures") return true;
    std::string locTitle = LczOptionLabel("L_MENU_TITLE_CREATURES", "Creatures");
    return (!locTitle.empty() && title == locTitle);
}

static void CreatureSelectorBuild(graph::GraphBuilder& b) {
    int count = PartyCreatureCount();
    if (count < 1) return;
    std::string b5Prompt = Batch5CreatureSelectPrompt();
    b.PushContext(b5Prompt.empty() ? std::string(Tr(MSTR_SELECT_CREATURE)) : b5Prompt);
    for (int i = 1; i <= count; i++) {
        int slot = i;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [slot]() -> std::string {
                double cinst = PartyCreatureInst(slot);
                std::string nm, cls, race;
                int lvl = -1;
                ReadCreatureBriefInfo(cinst, nm, lvl, cls, race);
                return FormatPartyCreatureSummary(slot, nm, lvl, cls, race, false);
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("csel:" + std::to_string(slot)), vt);
    }
    b.PopContext();
}

static void CreatureSelectorSyncSelection(bool immediate) {
    if (!g_navigator) return;
    int count = PartyCreatureCount();
    if (count < 1) return;
    int csel = (int)ReadGlobalReal("critselected", 1.0);
    if (csel < 1) csel = 1;
    if (csel > count) csel = count;
    std::string nodeId = "csel:" + std::to_string(csel);
    if (!immediate && nodeId == g_cselSyncedId) return;
    g_cselSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
}

static void RegisterCreatureSelectorScreen(nav::ScreenManager& mgr) {
    g_creatureSelectorScreen.ScreenName = "";
    g_creatureSelectorScreen.Layer      = 12;
    g_creatureSelectorScreen.LiveWatch  = true;
    g_creatureSelectorScreen.IsActive   = []() -> bool {
        if (g_inBattle) { g_cselWasNeed = false; return false; }
        if (CreatureSelectorInstId() <= 0) { g_cselWasNeed = false; return false; }
        bool need = (ReadGlobalReal("needcritselect", 0.0) > 0.0);
        if (!need) { g_cselWasNeed = false; return false; }
        if (ModalPopupAlive() || InputWidgetAlive()) return false;
        if (MenuOwnsCreatureSelect()) return false;
        if (!g_cselWasNeed) {
            g_cselWasNeed   = true;
            g_cselNeedFrame = g_frameCount;
            return false;
        }
        return (g_frameCount - g_cselNeedFrame) >= 2 && PartyCreatureCount() > 0;
    };
    g_creatureSelectorScreen.Build    = [](graph::GraphBuilder& b) { CreatureSelectorBuild(b); };
    g_creatureSelectorScreen.OnPush   = []() { g_cselSyncedId.clear(); };
    g_creatureSelectorScreen.OnFocus  = []() { g_cselSyncedId.clear(); CreatureSelectorSyncSelection(true); };
    g_creatureSelectorScreen.OnUpdate = []() { CreatureSelectorSyncSelection(false); };
    mgr.Register(&g_creatureSelectorScreen);
}

// ============================================================
// Level Match (`obj_levelmatch`) — Graph A11y kernel port (Layer 15).
// State 0: paged creature list (`crits[]`, `pageSelected`, `pages`, `critsperpage`,
//          `critsonpage`, `menuSelected`, F cycles `sorting`/`sortname`, `highest`).
// State 1: target level digit editor (`digits[1..length]`, `digitSelected`, `realnum`,
//          `cost`, `global.ppower`).
// ============================================================
static nav::Screen g_levelMatchScreen;
static double      g_lmOpenInst      = -1;
static int         g_lmOpenFrame     = 0;
static int         g_lmLastPage      = -1;
static int         g_lmLastSorting   = -1;
static int         g_lmLastState     = -1;
static std::string g_lmSyncedId;

static double LevelMatchInstId() {
    if (g_objIdx_levelmatch < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_levelmatch);
}

static double LevelMatchCritForSlot(double instId, int page, int perPage, int slot) {
    RValue arr;
    if (!ReadInstanceArray(instId, "crits", arr) || (arr.kind & 0x1F) != KIND_ARRAY) return -1;
    int idx = (page - 1) * perPage + slot;
    RValue elem;
    if (!ReadArrayElement(arr, idx, elem)) return -1;
    return RValueToDouble(elem);
}

static std::string LevelMatchTraitsText(double critInst) {
    if (critInst <= 0) return std::string();
    std::string out;
    int pid1 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive", -1);
    int pid2 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive2", -1);
    auto appendT = [&](const char* prefix, int pid) {
        if (pid <= 0) return;
        std::string tn, td;
        if (!ReadPassiveById(pid, tn, td) || tn.empty()) return;
        if (!out.empty()) out += " ";
        out += prefix;
        out += ": ";
        out += tn;
        if (!td.empty()) { out += ". "; out += td; }
    };
    appendT(Tr(MSTR_WORD_TRAIT), pid1);
    if (pid2 > 0 && pid2 != pid1) appendT(Tr(MSTR_FUSED_TRAIT), pid2);
    return out;
}

static std::string LevelMatchSortLabel(int sorting) {
    if (sorting == 1) return LczOptionLabel("L_FILTER_CLASS", Tr(MSTR_SORT_CLASS));
    if (sorting == 2) return LczOptionLabel("L_FILTER_RACE",  Tr(MSTR_RACE_FALLBACK));
    if (sorting == 3) return LczOptionLabel("L_FILTER_LEVEL", Tr(MSTR_WORD_LEVEL));
    return LczOptionLabel("L_FILTER_NAME", Tr(MSTR_SORT_NAME));
}

static void LevelMatchBuild(graph::GraphBuilder& b) {
    double instId = LevelMatchInstId();
    if (instId <= 0) return;

    int state   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "state", 0.0);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1.0);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "critsperpage", 10.0);
    int onPage  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "critsonpage", 0.0);
    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1.0);
    int highest = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "highest", 1.0);
    int sorting = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "sorting", 0.0);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 10;
    std::string powerStr = ReadGlobalNumericText("ppower");

    if (state == 0) {
        if (onPage < 1 || onPage > 30) return;
        std::string title = LczOptionLabel("L_LEVELMATCH_TITLE", "Choose a creature to level up.");
        std::string sortName = LevelMatchSortLabel(sorting);
        b.PushContext(FormatLevelMatchHeader(title, sortName, powerStr, highest));
        for (int i = 1; i <= onPage; i++) {
            int slot = i;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [page, pages, perPage, slot]() -> std::string {
                    double id = LevelMatchInstId();
                    if (id <= 0) return std::string();
                    double cinst = LevelMatchCritForSlot(id, page, perPage, slot);
                    std::string nm, cls, race;
                    int lvl = -1;
                    ReadCreatureBriefInfo(cinst, nm, lvl, cls, race);
                    std::string pers   = ReadCreaturePersonalityText(cinst);
                    std::string traits = LevelMatchTraitsText(cinst);
                    int hp    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "hpmax", -1);
                    int atk   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "attack", -1);
                    int intel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "intelligence", -1);
                    int def   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "defense", -1);
                    int spd   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "realspeed", -1);
                    if (spd < 0) spd = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "speed", -1);
                    bool showPage = (page != g_lmLastPage);
                    return FormatLevelMatchCreatureEntry(
                        nm, lvl, cls, race, pers, traits, hp, atk, intel, def, spd,
                        page, pages, showPage);
                }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("lmatch:0:" + std::to_string(page) + ":" + std::to_string(i)), vt);
        }
        b.PopContext();
    } else {
        double cinst = LevelMatchCritForSlot(instId, page, perPage, sel);
        std::string nm, cls, race;
        int curLvl = -1;
        ReadCreatureBriefInfo(cinst, nm, curLvl, cls, race);
        int len = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "length", 3.0);
        if (len < 1 || len > 12) len = 3;
        b.PushContext(FormatLevelMatchDigitHeader(nm, curLvl, highest, powerStr));
        for (int i = 1; i <= len; i++) {
            int pos = i;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement(
                [pos, curLvl]() -> std::string {
                    double id = LevelMatchInstId();
                    if (id <= 0) return std::string();
                    int targetLvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "realnum", 1.0);
                    std::string costStr  = ReadInstanceNumericText(id, "cost");
                    std::string haveStr  = ReadGlobalNumericText("ppower");
                    bool canAfford = CanAffordNumericString(costStr, haveStr);
                    int dval = 0;
                    RValue dArr;
                    if (ReadInstanceArray(id, "digits", dArr) && (dArr.kind & 0x1F) == KIND_ARRAY) {
                        RValue el;
                        if (ReadArrayElement(dArr, pos, el)) dval = (int)RValueToDouble(el);
                    }
                    return FormatLevelMatchDigit(targetLvl, curLvl, costStr, canAfford, pos, dval);
                }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("lmatch:1:" + std::to_string(i)), vt);
        }
        b.PopContext();
    }
}

static void LevelMatchSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = LevelMatchInstId();
    if (instId <= 0) return;

    int state   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "state", 0.0);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    int sorting = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "sorting", 0.0);
    if (page < 1) page = 1;

    if (!immediate && state == 0 && g_lmLastSorting >= 0 && sorting != g_lmLastSorting) {
        std::string sName = LevelMatchSortLabel(sorting);
        if (!sName.empty()) {
            std::string msg = TrFmt(MSTR_SORTING_BY, sName);
            SpeakText(msg.c_str(), /*interrupt=*/true);
        }
    }
    g_lmLastSorting = sorting;
    g_lmLastState   = state;

    std::string nodeId;
    if (state == 0) {
        int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1.0);
        if (sel < 1) sel = 1;
        nodeId = "lmatch:0:" + std::to_string(page) + ":" + std::to_string(sel);
    } else {
        int dsel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "digitSelected", 1.0);
        if (dsel < 1) dsel = 1;
        nodeId = "lmatch:1:" + std::to_string(dsel);
    }
    if (!immediate && nodeId == g_lmSyncedId) return;
    g_lmSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
    if (state == 0) g_lmLastPage = page;
}

static void RegisterLevelMatchScreen(nav::ScreenManager& mgr) {
    g_levelMatchScreen.ScreenName = "";
    g_levelMatchScreen.Layer      = 15;
    g_levelMatchScreen.LiveWatch  = true;
    g_levelMatchScreen.IsActive   = []() -> bool {
        double id = LevelMatchInstId();
        if (id <= 0) { g_lmOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_lmOpenInst) { g_lmOpenInst = id; g_lmOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_lmOpenFrame) >= 2;
    };
    g_levelMatchScreen.Build    = [](graph::GraphBuilder& b) { LevelMatchBuild(b); };
    g_levelMatchScreen.OnPush   = []() { g_lmSyncedId.clear(); g_lmLastPage = -1; g_lmLastSorting = -1; g_lmLastState = -1; };
    g_levelMatchScreen.OnFocus  = []() { g_lmSyncedId.clear(); LevelMatchSyncSelection(true); };
    g_levelMatchScreen.OnUpdate = []() { LevelMatchSyncSelection(false); };
    mgr.Register(&g_levelMatchScreen);
}

// ============================================================
// Rename Creature (`obj_renameselect`) — Graph A11y kernel port (Layer 15).
// Header: L_STABLE_RENAME_HEADER ("Select a creature to rename.").
// List: self.nethers[1..N] (party creature instance IDs), self.menuSelected.
// Yields cleanly while obj_input_text is open (or self.rest > 0).
// ============================================================
static nav::Screen g_renameSelectScreen;
static double      g_renameOpenInst  = -1;
static int         g_renameOpenFrame = 0;
static std::string g_renameSyncedId;

static double RenameSelectInstId() {
    if (g_objIdx_renameselect < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_renameselect);
}

static int RenameSelectCount(double instId) {
    RValue arr;
    if (ReadInstanceArray(instId, "nethers", arr) && (arr.kind & 0x1F) == KIND_ARRAY) {
        RValue el0;
        if (ReadArrayElement(arr, 0, el0)) {
            int n = (int)RValueToDouble(el0);
            if (n >= 1 && n <= 30) return n;
        }
        int len = GetArrayLength(arr, 32);
        if (len > 1) return len - 1;
    }
    return PartyCreatureCount();
}

static double RenameSelectCritAt(double instId, int slot) {
    RValue arr;
    if (ReadInstanceArray(instId, "nethers", arr) && (arr.kind & 0x1F) == KIND_ARRAY) {
        RValue el;
        if (ReadArrayElement(arr, slot, el)) {
            double c = RValueToDouble(el);
            if (c > 0) return c;
        }
    }
    return PartyCreatureInst(slot);
}

static void RenameSelectBuild(graph::GraphBuilder& b) {
    double instId = RenameSelectInstId();
    if (instId <= 0) return;
    int count = RenameSelectCount(instId);
    if (count < 1) return;

    std::string header = LczOptionLabel("L_STABLE_RENAME_HEADER", "Select a creature to rename.");
    b.PushContext(header);
    for (int i = 1; i <= count; i++) {
        int slot = i;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [slot]() -> std::string {
                double id = RenameSelectInstId();
                if (id <= 0) return std::string();
                double cinst = RenameSelectCritAt(id, slot);
                std::string nm, cls, race;
                int lvl = -1;
                ReadCreatureBriefInfo(cinst, nm, lvl, cls, race);
                return FormatPartyCreatureSummary(0, nm, lvl, cls, race, false);
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("rename:" + std::to_string(slot)), vt);
    }
    b.PopContext();
}

static void RenameSelectSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = RenameSelectInstId();
    if (instId <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1.0);
    if (sel < 1) sel = 1;
    std::string nodeId = "rename:" + std::to_string(sel);
    if (!immediate && nodeId == g_renameSyncedId) return;
    g_renameSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
}

static void RegisterRenameSelectScreen(nav::ScreenManager& mgr) {
    g_renameSelectScreen.ScreenName = "";
    g_renameSelectScreen.Layer      = 15;
    g_renameSelectScreen.LiveWatch  = true;
    g_renameSelectScreen.IsActive   = []() -> bool {
        double id = RenameSelectInstId();
        if (id <= 0) { g_renameOpenInst = -1; return false; }
        if (ModalPopupAlive() || InputWidgetAlive()) return false;
        if (ReadInstanceReal(g_savedSelf, g_savedOther, id, "rest", 0.0) > 0.0) return false;
        if (id != g_renameOpenInst) { g_renameOpenInst = id; g_renameOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_renameOpenFrame) >= 2;
    };
    g_renameSelectScreen.Build    = [](graph::GraphBuilder& b) { RenameSelectBuild(b); };
    g_renameSelectScreen.OnPush   = []() { g_renameSyncedId.clear(); };
    g_renameSelectScreen.OnFocus  = []() { g_renameSyncedId.clear(); RenameSelectSyncSelection(true); };
    g_renameSelectScreen.OnUpdate = []() { RenameSelectSyncSelection(false); };
    mgr.Register(&g_renameSelectScreen);
}

// ============================================================
// Specialization Switch (`obj_specswitch`) — Graph A11y kernel port (Layer 15).
// Paged list of unlocked specializations (`items[1..N]`, `itemSelected`,
// `pageSelected`, `pages`, `itemsperpage`, `itemsonpage`).
// Reads exact localized name (`scr_LangSpec`), Ascended badge (`scr_SpecIsAscended`),
// current spec indicator (`global.playertype`), description (`scr_SpecializationDesc`),
// and playstyle (`scr_SpecializationPlaystyle`).
// ============================================================
static nav::Screen g_specSwitchScreen;
static double      g_specSwOpenInst  = -1;
static int         g_specSwOpenFrame = 0;
static int         g_specSwLastPage  = -1;
static std::string g_specSwSyncedId;

static double SpecSwitchInstId() {
    if (g_objIdx_specswitch < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_specswitch);
}

static int SpecSwitchIdForSlot(double instId, int page, int perPage, int slot) {
    RValue arr;
    if (!ReadInstanceArray(instId, "items", arr) || (arr.kind & 0x1F) != KIND_ARRAY) return -1;
    int idx = (page - 1) * perPage + slot;
    RValue elem;
    if (!ReadArrayElement(arr, idx, elem)) return -1;
    return (int)RValueToDouble(elem);
}

static void SpecSwitchBuild(graph::GraphBuilder& b) {
    double instId = SpecSwitchInstId();
    if (instId <= 0) return;

    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pages", 1.0);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 10.0);
    int onPage  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 0.0);
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 10;
    if (onPage < 1 || onPage > 30) return;

    int curSpecId = (int)ReadGlobalReal("playertype", -1.0);
    std::string curSpecName = (curSpecId >= 0) ? CallYycScriptString1(g_fn_scr_LangSpec, (double)curSpecId) : std::string();
    std::string prompt = LczOptionLabel("L_CHOOSE_SPECIALIZATION", "Choose your desired specialization.");
    std::string psLabel = LczOptionLabel("L_SPEC_PLAYSTYLE", "Playstyle");

    b.PushContext(FormatSpecSwitchHeader(prompt, curSpecName));
    for (int i = 1; i <= onPage; i++) {
        int slot = i;
        int specId = SpecSwitchIdForSlot(instId, page, perPage, slot);
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [specId, curSpecId, psLabel, page, pages]() -> std::string {
                std::string nm = CallYycScriptString1(g_fn_scr_LangSpec, (double)specId);
                if (nm.empty()) {
                    const char* fb = SpecClassByGameId(specId);
                    if (fb && fb[0]) nm = fb;
                }
                bool isCur = (specId >= 0 && specId == curSpecId);
                bool isAsc = (specId >= 0 && CallYycScriptReal1(g_fn_scr_SpecIsAscended, (double)specId, 0.0) > 0.5);
                std::string desc = CallYycScriptString1(g_fn_scr_SpecializationDesc, (double)specId);
                std::string ps   = CallYycScriptString1(g_fn_scr_SpecializationPlaystyle, (double)specId);
                bool showPage = (page != g_specSwLastPage);
                return FormatSpecSwitchEntry(nm, isCur, isAsc, desc, psLabel, ps, page, pages, showPage);
            }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("specsw:" + std::to_string(page) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void SpecSwitchSyncSelection(bool immediate) {
    if (!g_navigator) return;
    double instId = SpecSwitchInstId();
    if (instId <= 0) return;

    int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1.0);
    int sel  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemSelected", 1.0);
    if (page < 1) page = 1;
    if (sel < 1) sel = 1;
    std::string nodeId = "specsw:" + std::to_string(page) + ":" + std::to_string(sel);
    if (!immediate && nodeId == g_specSwSyncedId) return;
    g_specSwSyncedId = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
    g_specSwLastPage = page;
}

static void RegisterSpecSwitchScreen(nav::ScreenManager& mgr) {
    g_specSwitchScreen.ScreenName = "";
    g_specSwitchScreen.Layer      = 15;
    g_specSwitchScreen.LiveWatch  = true;
    g_specSwitchScreen.IsActive   = []() -> bool {
        double id = SpecSwitchInstId();
        if (id <= 0) { g_specSwOpenInst = -1; return false; }
        if (ModalPopupAlive()) return false;
        if (id != g_specSwOpenInst) { g_specSwOpenInst = id; g_specSwOpenFrame = g_frameCount; return false; }
        return (g_frameCount - g_specSwOpenFrame) >= 2;
    };
    g_specSwitchScreen.Build    = [](graph::GraphBuilder& b) { SpecSwitchBuild(b); };
    g_specSwitchScreen.OnPush   = []() { g_specSwSyncedId.clear(); g_specSwLastPage = -1; };
    g_specSwitchScreen.OnFocus  = []() { g_specSwSyncedId.clear(); SpecSwitchSyncSelection(true); };
    g_specSwitchScreen.OnUpdate = []() { SpecSwitchSyncSelection(false); };
    mgr.Register(&g_specSwitchScreen);
}

// ============================================================
// Batch 3: Summoning, Fusion & Menagerie (Stable) — Graph A11y kernel ports.
// Verified from Create_0 / Draw_64 / KeyPress_* of obj_summoncreature, obj_summonconfirm,
// obj_breeding_choose, obj_fusecolorswap, obj_stabledeposit, obj_stablewithdraw,
// obj_stablegroups, obj_stablerelease, obj_stablerelease2 and obj_stablelock.
// ============================================================

// lcz(key) with "{1}" substituted, cleaned for speech; falls back to English.
static std::string LczTemplate1(const char* key, const char* fallback, const std::string& val) {
    std::string raw = CallLczRaw(key);
    if (raw.empty() && fallback) raw = fallback;
    raw = FormatTemplate1(raw, val);
    char cleaned[1024];
    CleanTextForSpeech(raw.c_str(), cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

// Read global.<name> as an array RValue.
static bool ReadGlobalArrayRv(const char* name, RValue& out) {
    memset(&out, 0, sizeof(out));
    if (!g_fn_variable_global_get || !GlobalExists(name)) return false;
    RefString ref; RValue arg; MakeStringRValue(&arg, &ref, name);
    g_fn_variable_global_get(out, g_savedSelf, g_savedOther, 1, &arg);
    return out.kind == KIND_ARRAY;
}

// Element idx of an array as a creature instance id (> 100000), else -1.
static double ArrayInstAt(const RValue& arr, int idx) {
    RValue el;
    if (!ReadArrayElement(arr, idx, el)) return -1;
    int k = el.kind & 0x1F;
    if (k != KIND_REAL && k != KIND_INT32 && k != KIND_INT64 && k != KIND_REF) return -1;
    double v = RValueToDouble(el);
    return (v > 100000.0) ? v : -1;
}

static double GlobalStableCritAt(int idx) {
    RValue arr;
    if (!ReadGlobalArrayRv("stable", arr)) return -1;
    return ArrayInstAt(arr, idx);
}

static double InstArrayCritAt(double instId, const char* arrName, int idx) {
    RValue arr;
    if (!ReadInstanceArray(instId, arrName, arr)) return -1;
    return ArrayInstAt(arr, idx);
}

// Read a field of a struct (kind 6) or instance id held in an RValue. variable_struct_get and
// variable_instance_get are the same runtime function (exe+0x78f3540), so both work here.
static bool ReadRvField(const RValue& obj, const char* field, RValue& out) {
    memset(&out, 0, sizeof(out));
    if (!g_fn_variable_instance_get || !field) return false;
    RValue args[2];
    int k = obj.kind & 0x1F;
    if (k == 6) {
        if (!obj.ptr) return false;
        args[0] = obj;
    } else if (k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64 || k == KIND_REF) {
        double v = RValueToDouble(obj);
        if (v <= 0) return false;
        MakeRealRValue(&args[0], v);
    } else {
        return false;
    }
    RefString ref; MakeStringRValue(&args[1], &ref, field);
    g_fn_variable_instance_get(out, g_savedSelf, g_savedOther, 2, args);
    return (out.kind & 0x1F) != KIND_UNDEFINED;
}

static double ReadRvFieldReal(const RValue& obj, const char* field, double def) {
    RValue v;
    if (!ReadRvField(obj, field, v)) return def;
    int k = v.kind & 0x1F;
    if (k == KIND_STRING) { const char* s = RValueToString(v); return (s && s[0]) ? atof(s) : def; }
    if (k == KIND_ARRAY || k == 6) return def;
    return RValueToDouble(v);
}

// global.creature[cid][col] as a cleaned string (col 7 = name, 11 = race) or number (-1 if absent).
static bool ReadCreatureDbCell(int cid, int col, RValue& out) {
    memset(&out, 0, sizeof(out));
    if (cid < 0) return false;
    RValue crArr;
    if (!ReadGlobalArrayRv("creature", crArr)) return false;
    RValue row;
    if (!ReadArrayElement(crArr, cid, row) || row.kind != KIND_ARRAY) return false;
    return ReadArrayElement(row, col, out);
}

static std::string CreatureDbString(int cid, int col) {
    RValue v;
    if (!ReadCreatureDbCell(cid, col, v) || (v.kind & 0x1F) != KIND_STRING) return std::string();
    const char* s = RValueToString(v);
    if (!s || !s[0]) return std::string();
    char cleaned[256]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

static int CreatureDbInt(int cid, int col) {
    RValue v;
    if (!ReadCreatureDbCell(cid, col, v)) return -1;
    int k = v.kind & 0x1F;
    if (k == KIND_STRING || k == KIND_ARRAY || k == KIND_UNDEFINED) return -1;
    return (int)RValueToDouble(v);
}

// Full creature readout (name, level, class, race, extra tags, personality, traits, stats) used by
// every Menagerie list. Mirrors the right-hand panel of obj_stablewithdraw_Draw_64.
static std::string CreatureDetailText(double cinst, const std::string& tags,
                                      int page, int pages, bool showPage) {
    if (cinst <= 0) return std::string();
    std::string nm, cls, race;
    int lvl = -1;
    ReadCreatureBriefInfo(cinst, nm, lvl, cls, race);
    if (nm.empty()) return std::string();
    std::string raceTags = race;
    if (!tags.empty()) raceTags += raceTags.empty() ? tags : (", " + tags);
    std::string pers   = ReadCreaturePersonalityText(cinst);
    std::string traits = LevelMatchTraitsText(cinst);
    int hp    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "hpmax", -1);
    int atk   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "attack", -1);
    int intel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "intelligence", -1);
    int def   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "defense", -1);
    int spd   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "realspeed", -1);
    if (spd < 0) spd = (int)ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "speed", -1);
    return FormatLevelMatchCreatureEntry(nm, lvl, cls, raceTags, pers, traits,
                                         hp, atk, intel, def, spd, page, pages, showPage);
}

static bool CreatureIsFused(double cinst) {
    return cinst > 0 && ReadInstanceReal(g_savedSelf, g_savedOther, cinst, "fuse1", -1.0) >= 0.0;
}

static std::string KeyNameE() {
    double vk = GlobalExists("mapE") ? ReadGlobalReal("mapE", -1.0) : -1.0;
    std::string k = (vk >= 0.0) ? CallScrKey(vk) : std::string();
    return k.empty() ? std::string("E") : k;
}

// Shared open-gate: an instance must have existed for 2 frames before the screen claims it
// (Draw_64 populates the per-frame fields on its first frame).
struct Batch3Gate {
    double openInst  = -1;
    int    openFrame = 0;
    bool Ready(double id) {
        if (id <= 0) { openInst = -1; return false; }
        if (id != openInst) { openInst = id; openFrame = g_frameCount; return false; }
        return (g_frameCount - openFrame) >= 2;
    }
};

static double Batch3Inst(int objIdx) {
    if (objIdx < 0) return -1;
    return GetInstanceId(g_savedSelf, g_savedOther, objIdx);
}

static bool MdMenuAlive() {
    return g_objIdx_mdmenu >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_mdmenu) > 0;
}

// Sync helper shared by all Batch 3 screens.
static void Batch3Sync(std::string& synced, const std::string& nodeId, bool immediate) {
    if (!g_navigator) return;
    if (!immediate && nodeId == synced) return;
    synced = nodeId;
    g_navigator->SyncToStructural(graph::ControlId::Structural(nodeId));
}

// Paging state common to Draw_64 list screens.
struct Batch3Page { int page = 1, pages = 1, perPage = 10, onPage = 0, sel = 1; };
static Batch3Page Batch3ReadPage(double id, const char* perVar, const char* onVar) {
    Batch3Page p;
    p.page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pageSelected", 1.0);
    p.pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pages", 1.0);
    p.perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, perVar, 10.0);
    p.onPage  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, onVar, 0.0);
    p.sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    if (p.page < 1) p.page = 1;
    if (p.pages < 1) p.pages = 1;
    if (p.perPage < 1) p.perPage = 10;
    if (p.sel < 1) p.sel = 1;
    if (p.onPage < 0 || p.onPage > 40) p.onPage = 0;
    return p;
}

// Builds a yes/no style menuText[] option list (obj_summonconfirm, obj_stablerelease2).
// menuText may be 0- or 1-based; menuSelected uses the same base, so node ids use the raw index.
static int Batch3AddMenuTextOptions(graph::GraphBuilder& b, double instId, const std::string& prefix) {
    RValue arr;
    if (!ReadInstanceArray(instId, "menuText", arr)) return 0;
    int len = GetArrayLength(arr, 12);
    int added = 0;
    for (int i = 0; i < len; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el)) break;
        const char* s = RValueToString(el);
        if (!s || !s[0]) continue;
        std::string raw = FormatBracketNumbers(std::string(s));
        char c1[256], c2[256];
        CleanTextForSpeech(raw.c_str(), c1, sizeof(c1));
        CleanKeyPlaceholders(c1, c2, sizeof(c2));
        std::string lbl(c2);
        if (lbl.empty()) continue;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([lbl]() { return lbl; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural(prefix + std::to_string(i)), vt);
        added++;
    }
    return added;
}

// ------------------------------------------------------------
// Summoning Brazier core list (obj_summoncreature, Layer 15).
// particles[(page-1)*particlesperpage + i] = core item (fields cid, quantity);
// owned = ds_list of owned creature ids ("! " prefix in Draw_64 when absent);
// self.crit / self.stable = selected creature id / owned count (computed for menuSelected only).
// Creature DB columns (scr_Creature): 7 name, 2 class, 11 race, 4 hp, 6 attack, 5 int, 3 def, 12 speed.
// ------------------------------------------------------------
static nav::Screen g_summonCreatureScreen;
static Batch3Gate  g_summonGate;
static std::string g_summonSyncedId;
static int         g_summonLastPage = -1;

static double SummonCreatureInstId() { return Batch3Inst(g_objIdx_summoncreature); }
static double SummonConfirmInstId()  { return Batch3Inst(g_objIdx_summonconfirm); }

static bool SummonCoreAt(double instId, int idx, RValue& outCore) {
    RValue arr;
    if (!ReadInstanceArray(instId, "particles", arr)) return false;
    return ReadArrayElement(arr, idx, outCore) && (outCore.kind & 0x1F) != KIND_UNDEFINED;
}

static bool SummonCidIsOwned(double instId, int cid) {
    if (!g_fn_ds_list_find_index || !InstanceVarExists(g_savedSelf, g_savedOther, instId, "owned")) return true;
    double lst = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "owned", -1.0);
    if (lst < 0) return true;
    RValue args[2]; MakeRealRValue(&args[0], lst); MakeRealRValue(&args[1], (double)cid);
    RValue res; memset(&res, 0, sizeof(res));
    g_fn_ds_list_find_index(res, g_savedSelf, g_savedOther, 2, args);
    return RValueToDouble(res) >= 0.0;
}

static std::string SummonCoreReadout(int page, int pages, int perPage, int slot) {
    double id = SummonCreatureInstId();
    if (id <= 0) return std::string();
    int idx = (page - 1) * perPage + slot;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    RValue core;
    int cid = -1, qty = -1;
    if (SummonCoreAt(id, idx, core)) {
        cid = (int)ReadRvFieldReal(core, "cid", -1.0);
        qty = (int)ReadRvFieldReal(core, "quantity", -1.0);
    }
    if (cid < 0 && slot == sel) cid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0);
    if (cid < 0) return std::string();
    const char* nmc = GetCreatureName(cid);
    std::string name = (nmc && nmc[0]) ? std::string(nmc) : CreatureDbString(cid, 7);
    std::string race = CreatureDbString(cid, 11);
    std::string cls  = ReadCreatureClass(cid);
    bool isNew = !SummonCidIsOwned(id, cid);
    int owned = -1;
    if (slot == sel && (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0) == cid)
        owned = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stable", -1.0);
    std::string tn, td;
    ReadCreatureTrait(cid, tn, td);
    int hp = CreatureDbInt(cid, 4), atk = CreatureDbInt(cid, 6), intel = CreatureDbInt(cid, 5);
    int def = CreatureDbInt(cid, 3), spd = CreatureDbInt(cid, 12);
    if (atk < 0 || intel < 0 || def < 0 || spd < 0) hp = -1;
    return FormatSummonCoreEntry(name, race, cls, qty, isNew, owned, tn, td,
                                 hp, atk, intel, def, spd, page, pages, page != g_summonLastPage);
}

static void SummonCreatureBuild(graph::GraphBuilder& b) {
    double id = SummonCreatureInstId();
    if (id <= 0) return;
    Batch3Page p = Batch3ReadPage(id, "particlesperpage", "particlesonpage");
    std::string title = LczOptionLabel("L_SUMMON_TITLE", "Summon Creatures");
    b.PushContext(title);
    if (p.onPage < 1) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
            return Tr(MSTR_NO_CORES_SUMMON);
        }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("summon:empty"), vt);
        b.PopContext();
        return;
    }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i, page = p.page, pages = p.pages, per = p.perPage;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [page, pages, per, slot]() { return SummonCoreReadout(page, pages, per, slot); },
            graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("summon:" + std::to_string(page) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void SummonCreatureSync(bool immediate) {
    double id = SummonCreatureInstId();
    if (id <= 0) return;
    Batch3Page p = Batch3ReadPage(id, "particlesperpage", "particlesonpage");
    std::string nodeId = (p.onPage < 1) ? std::string("summon:empty")
        : "summon:" + std::to_string(p.page) + ":" + std::to_string(p.sel);
    Batch3Sync(g_summonSyncedId, nodeId, immediate);
    g_summonLastPage = p.page;
}

// ------------------------------------------------------------
// Summon confirmation (obj_summonconfirm, Layer 20): menuText = "Summon this creature." /
// "Summon [N] of these creatures." / "Cancel."; cur_amt = cores owned.
// ------------------------------------------------------------
static nav::Screen g_summonConfirmScreen;
static Batch3Gate  g_summonConfirmGate;
static std::string g_summonConfirmSyncedId;

static void SummonConfirmBuild(graph::GraphBuilder& b) {
    double id = SummonConfirmInstId();
    if (id <= 0) return;
    std::string name;
    double sc = SummonCreatureInstId();
    if (sc > 0) {
        int cid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, sc, "crit", -1.0);
        const char* n = (cid >= 0) ? GetCreatureName(cid) : NULL;
        if (n && n[0]) name = n;
    }
    int qty = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "cur_amt", -1.0);
    b.PushContext(FormatSummonConfirmHeader(name, qty));
    if (Batch3AddMenuTextOptions(b, id, "sumcf:") == 0) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string { return Tr(MSTR_SUMMON_THIS_CRIT); },
                                                           graph::kind::Label));
        b.Add(graph::ControlId::Structural("sumcf:1"), vt);
    }
    b.PopContext();
}

static void SummonConfirmSync(bool immediate) {
    double id = SummonConfirmInstId();
    if (id <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    Batch3Sync(g_summonConfirmSyncedId, "sumcf:" + std::to_string(sel), immediate);
}

// ------------------------------------------------------------
// Menagerie: Deposit (obj_stabledeposit, Layer 15). Party creatures 1..critsonpage.
// ------------------------------------------------------------
static nav::Screen g_stableDepositScreen;
static Batch3Gate  g_stableDepositGate;
static std::string g_stableDepositSyncedId;

static double StableDepositInstId() { return Batch3Inst(g_objIdx_stabledeposit); }

static double StableDepositCritAt(double id, int slot) {
    double c = InstArrayCritAt(id, "crits", slot);
    return (c > 0) ? c : PartyCreatureInst(slot);
}

static void StableDepositBuild(graph::GraphBuilder& b) {
    double id = StableDepositInstId();
    if (id <= 0) return;
    int onPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "critsonpage", 0.0);
    if (onPage < 1 || onPage > 12) onPage = PartyCreatureCount();
    b.PushContext(LczOptionLabel("L_STABLE_DEPOSIT_HEADER", "Select the creature you wish to leave at the Menagerie."));
    for (int i = 1; i <= onPage; i++) {
        int slot = i;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([slot]() -> std::string {
            double sid = StableDepositInstId();
            if (sid <= 0) return std::string();
            return CreatureDetailText(StableDepositCritAt(sid, slot), "", 1, 1, false);
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("stdep:" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void StableDepositSync(bool immediate) {
    double id = StableDepositInstId();
    if (id <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    if (sel < 1) sel = 1;
    Batch3Sync(g_stableDepositSyncedId, "stdep:" + std::to_string(sel), immediate);
}

// ------------------------------------------------------------
// Menagerie: Withdraw / Release (obj_stablewithdraw, Layer 15).
// mode 0 = L_STABLE_WITHDRAW_HEADER, 1 = L_STABLE_RELEASE_HEADER, 2 = L_STABLE_RELEASE_CONFIRM.
// global.stable[(page-1)*critsperpage + i]; sorting 0..4 = Name/Class/Race/Level/Fused (F key).
// ------------------------------------------------------------
static nav::Screen g_stableWithdrawScreen;
static Batch3Gate  g_stableWithdrawGate;
static std::string g_stableWithdrawSyncedId;
static int         g_stableWithdrawLastPage = -1;

static double StableWithdrawInstId() { return Batch3Inst(g_objIdx_stablewithdraw); }

static std::string StableSortName(int sorting, bool fusedLast) {
    switch (sorting) {
        case 1: return LczOptionLabel("L_FILTER_CLASS", "Class");
        case 2: return LczOptionLabel("L_FILTER_RACE", "Race");
        case 3: return LczOptionLabel("L_FILTER_LEVEL", "Level");
        case 4: return fusedLast ? LczOptionLabel("L_FILTER_FUSED", "Fused")
                                 : LczOptionLabel("L_FILTER_INPARTY", "In Party");
        default: return LczOptionLabel("L_FILTER_NAME", "Name");
    }
}

static void StableWithdrawBuild(graph::GraphBuilder& b) {
    double id = StableWithdrawInstId();
    if (id <= 0) return;
    int mode    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "mode", 0.0);
    int sorting = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "sorting", 0.0);
    Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
    std::string prompt;
    if (mode == 2) {
        double c = GlobalStableCritAt((p.page - 1) * p.perPage + p.sel);
        std::string nm, cls, race; int lvl = -1;
        ReadCreatureBriefInfo(c, nm, lvl, cls, race);
        prompt = LczOptionLabel("L_STABLE_RELEASE_CONFIRM",
                                Tr(MSTR_RELEASE_CONFIRM_E));
        if (!nm.empty()) prompt = TrFmt(MSTR_RELEASE_Q, nm) + " " + prompt;
    } else if (mode == 1) {
        prompt = LczOptionLabel("L_STABLE_RELEASE_HEADER", "Select the creature you would like to release.");
    } else {
        prompt = LczOptionLabel("L_STABLE_WITHDRAW_HEADER", "Select the creature you would like to take with you.");
    }
    b.PushContext(FormatSortedListHeader(prompt, mode == 2 ? std::string() : StableSortName(sorting, true)));
    if (p.onPage < 1) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
            return LczOptionLabel("L_STABLE_EMPTY", "You do not have any creatures resting at the Menagerie.");
        }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("stwd:empty"), vt);
        b.PopContext();
        return;
    }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i, page = p.page, pages = p.pages, per = p.perPage;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([page, pages, per, slot]() -> std::string {
            double c = GlobalStableCritAt((page - 1) * per + slot);
            return CreatureDetailText(c, CreatureIsFused(c) ? LczOptionLabel("L_FILTER_FUSED", "fused") : "", page, pages,
                                      page != g_stableWithdrawLastPage);
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("stwd:" + std::to_string(mode) + ":" + std::to_string(page) +
                                           ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void StableWithdrawSync(bool immediate) {
    double id = StableWithdrawInstId();
    if (id <= 0) return;
    int mode = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "mode", 0.0);
    Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
    std::string nodeId = (p.onPage < 1) ? std::string("stwd:empty")
        : "stwd:" + std::to_string(mode) + ":" + std::to_string(p.page) + ":" + std::to_string(p.sel);
    Batch3Sync(g_stableWithdrawSyncedId, nodeId, immediate);
    g_stableWithdrawLastPage = p.page;
}

// ------------------------------------------------------------
// Menagerie: Release (obj_stablerelease, Layer 15) + confirmation (obj_stablerelease2, Layer 20).
// ------------------------------------------------------------
static nav::Screen g_stableReleaseScreen;
static Batch3Gate  g_stableReleaseGate;
static std::string g_stableReleaseSyncedId;
static int         g_stableReleaseLastPage = -1;
static nav::Screen g_stableRelease2Screen;
static Batch3Gate  g_stableRelease2Gate;
static std::string g_stableRelease2SyncedId;

static double StableReleaseInstId()  { return Batch3Inst(g_objIdx_stablerelease); }
static double StableRelease2InstId() { return Batch3Inst(g_objIdx_stablerelease2); }

static void StableReleaseBuild(graph::GraphBuilder& b) {
    double id = StableReleaseInstId();
    if (id <= 0) return;
    Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
    b.PushContext(LczOptionLabel("L_STABLERELEASE_TITLE", "Select the creature you would like to release."));
    if (p.onPage < 1) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
            return LczOptionLabel("L_STABLE_EMPTY", "You do not have any creatures resting at the Menagerie.");
        }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("strel:empty"), vt);
        b.PopContext();
        return;
    }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i, page = p.page, pages = p.pages, per = p.perPage;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([page, pages, per, slot]() -> std::string {
            double c = GlobalStableCritAt((page - 1) * per + slot);
            return CreatureDetailText(c, "", page, pages, page != g_stableReleaseLastPage);
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("strel:" + std::to_string(page) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void StableReleaseSync(bool immediate) {
    double id = StableReleaseInstId();
    if (id <= 0) return;
    Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
    std::string nodeId = (p.onPage < 1) ? std::string("strel:empty")
        : "strel:" + std::to_string(p.page) + ":" + std::to_string(p.sel);
    Batch3Sync(g_stableReleaseSyncedId, nodeId, immediate);
    g_stableReleaseLastPage = p.page;
}

static void StableRelease2Build(graph::GraphBuilder& b) {
    double id = StableRelease2InstId();
    if (id <= 0) return;
    std::string header = Tr(MSTR_RELEASE_PERM_Q);
    double rel = StableReleaseInstId();
    if (rel > 0) {
        Batch3Page p = Batch3ReadPage(rel, "critsperpage", "critsonpage");
        std::string nm, cls, race; int lvl = -1;
        ReadCreatureBriefInfo(GlobalStableCritAt((p.page - 1) * p.perPage + p.sel), nm, lvl, cls, race);
        if (!nm.empty()) header = TrFmt(MSTR_RELEASE_Q, nm) + " " + header;
    }
    b.PushContext(header);
    Batch3AddMenuTextOptions(b, id, "strel2:");
    b.PopContext();
}

static void StableRelease2Sync(bool immediate) {
    double id = StableRelease2InstId();
    if (id <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    Batch3Sync(g_stableRelease2SyncedId, "strel2:" + std::to_string(sel), immediate);
}

// ------------------------------------------------------------
// Menagerie: Lock / Unlock (obj_stablelock, Layer 15). self.crits = party + stable,
// self.crits[(page-1)*critsperpage + i].locked toggled by E.
// ------------------------------------------------------------
static nav::Screen g_stableLockScreen;
static Batch3Gate  g_stableLockGate;
static std::string g_stableLockSyncedId;
static int         g_stableLockLastPage = -1;

static double StableLockInstId() { return Batch3Inst(g_objIdx_stablelock); }

static void StableLockBuild(graph::GraphBuilder& b) {
    double id = StableLockInstId();
    if (id <= 0) return;
    Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
    b.PushContext(TrFmt(MSTR_HINT_LOCK_TOGGLE, KeyNameE()));
    if (p.onPage < 1) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
            return Tr(MSTR_NO_CRITS_HAVE);
        }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("stlock:empty"), vt);
        b.PopContext();
        return;
    }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i, page = p.page, pages = p.pages, per = p.perPage;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([page, pages, per, slot]() -> std::string {
            double lid = StableLockInstId();
            if (lid <= 0) return std::string();
            double c = InstArrayCritAt(lid, "crits", (page - 1) * per + slot);
            if (c <= 0) return std::string();
            bool locked = ReadInstanceReal(g_savedSelf, g_savedOther, c, "locked", 0.0) > 0.5;
            return CreatureDetailText(c, locked ? Tr(MSTR_LOCKED_LOWER) : Tr(MSTR_UNLOCKED_LOWER), page, pages,
                                      page != g_stableLockLastPage);
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("stlock:" + std::to_string(page) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void StableLockSync(bool immediate) {
    double id = StableLockInstId();
    if (id <= 0) return;
    Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
    std::string nodeId = (p.onPage < 1) ? std::string("stlock:empty")
        : "stlock:" + std::to_string(p.page) + ":" + std::to_string(p.sel);
    Batch3Sync(g_stableLockSyncedId, nodeId, immediate);
    g_stableLockLastPage = p.page;
}

// ------------------------------------------------------------
// Menagerie Groups (obj_stablegroups, Layer 15). action string picks the header;
// self.s = selected group index (rows are contiguous, so row i = s - menuSelected + i);
// global.stablegroup[g][k] = member creature guids (-1 = empty);
// global.stablegroup_nicknames[g] = custom name ("" -> L_STABLEGROUP_NAME {1}).
// Yields while obj_mdmenu (fight), the rename text input, or a popup is open.
// ------------------------------------------------------------
static nav::Screen g_stableGroupsScreen;
static Batch3Gate  g_stableGroupsGate;
static std::string g_stableGroupsSyncedId;
static int         g_stableGroupsLastPage = -1;

static double StableGroupsInstId() { return Batch3Inst(g_objIdx_stablegroups); }

static bool RvEqualsGuid(const RValue& a, const RValue& b) {
    int ka = a.kind & 0x1F, kb = b.kind & 0x1F;
    if (ka == KIND_STRING || kb == KIND_STRING) {
        const char* sa = RValueToString(a);
        const char* sb = RValueToString(b);
        return sa && sb && sa[0] && strcmp(sa, sb) == 0;
    }
    return RValueToDouble(a) == RValueToDouble(b);
}

static bool GuidIsEmpty(const RValue& g) {
    int k = g.kind & 0x1F;
    if (k == KIND_UNDEFINED || k == KIND_ARRAY) return true;
    if (k == KIND_STRING) { const char* s = RValueToString(g); return !s || !s[0] || strcmp(s, "-1") == 0; }
    return RValueToDouble(g) < 0.0;
}

static double FindCreatureByGuid(const RValue& guid) {
    for (const char* src : { "crits", "stable" }) {
        RValue arr;
        if (!ReadGlobalArrayRv(src, arr)) continue;
        int len = GetArrayLength(arr, 5000);
        for (int i = 0; i < len; i++) {
            double c = ArrayInstAt(arr, i);
            if (c <= 0) continue;
            RValue cg; RValue cRv; MakeRealRValue(&cRv, c);
            if (ReadRvField(cRv, "guid", cg) && RvEqualsGuid(cg, guid)) return c;
        }
    }
    return -1;
}

static std::vector<std::string> StableGroupMembers(int g) {
    std::vector<std::string> out;
    RValue groups;
    if (g < 0 || !ReadGlobalArrayRv("stablegroup", groups)) return out;
    RValue row;
    if (!ReadArrayElement(groups, g, row) || row.kind != KIND_ARRAY) return out;
    int len = GetArrayLength(row, 12);
    for (int k = 0; k < len; k++) {
        RValue guid;
        if (!ReadArrayElement(row, k, guid) || GuidIsEmpty(guid)) continue;
        double c = FindCreatureByGuid(guid);
        if (c <= 0) { out.push_back(Tr(MSTR_MISSING_CRIT)); continue; }
        auto sget = [&](const char* key) -> std::string {
            const char* s = ReadInstanceString(g_savedSelf, g_savedOther, c, key);
            if (!s || !s[0]) return std::string();
            char cl[256]; CleanTextForSpeech(s, cl, sizeof(cl));
            return std::string(cl);
        };
        std::string nick = sget("nickname");
        std::string base = sget("name");
        out.push_back(FormatStableGroupMember(ReadCreatureLevelExact(c), nick, base));
    }
    return out;
}

static std::string StableGroupName(int g) {
    RValue arr;
    if (ReadGlobalArrayRv("stablegroup_nicknames", arr)) {
        RValue el;
        if (ReadArrayElement(arr, g, el)) {
            const char* s = RValueToString(el);
            if (s && s[0]) { char cl[256]; CleanTextForSpeech(s, cl, sizeof(cl)); if (cl[0]) return cl; }
        }
    }
    return LczTemplate1("L_STABLEGROUP_NAME", "Menagerie Group {1}", std::to_string(g));
}

// Member lookup scans global.stable (can be 1000+ creatures), so cache each group's text briefly.
static std::string StableGroupReadout(int g, int page, int pages) {
    static int s_cacheGroup = -1, s_cacheFrame = -1000;
    static std::string s_cacheText;
    if (g == s_cacheGroup && (g_frameCount - s_cacheFrame) < 30) return s_cacheText;
    std::string empty = LczOptionLabel("L_STABLEGROUP_EMPTY", "No creatures are assigned to this group.");
    s_cacheText = FormatStableGroupEntry(StableGroupName(g), StableGroupMembers(g), empty,
                                         page, pages, page != g_stableGroupsLastPage);
    s_cacheGroup = g;
    s_cacheFrame = g_frameCount;
    return s_cacheText;
}

static std::string StableGroupsHeader(double id) {
    const char* a = ReadInstanceString(g_savedSelf, g_savedOther, id, "action");
    std::string action = a ? a : "";
    if (action == "clear")  return LczOptionLabel("L_STABLEGROUP_CLEAR", "Select the Menagerie Group you want to clear.");
    if (action == "assign your current creatures to")
        return LczOptionLabel("L_STABLEGROUP_ASSIGN", "Select the Menagerie Group you want to assign your creatures to.");
    if (action == "take with you") return LczOptionLabel("L_STABLEGROUP_SWAP", "Select the Menagerie Group you want to take with you.");
    if (action == "rename") return LczOptionLabel("L_STABLEGROUP_RENAME", "Select the Menagerie Group you want to rename.");
    if (action == "fight")  return LczOptionLabel("L_MD_CHOOSE", "Choose the Menagerie Group you want to fight against.");
    return Tr(MSTR_MENAGERIE_GROUPS);
}

static void StableGroupsBuild(graph::GraphBuilder& b) {
    double id = StableGroupsInstId();
    if (id <= 0) return;
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "groupsperpage", 10.0);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pageSelected", 1.0);
    int pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pages", 1.0);
    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    int s       = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "s", -1.0);
    if (perPage < 1 || perPage > 30) perPage = 10;
    if (page < 1) page = 1;
    if (sel < 1) sel = 1;
    if (s < 0) s = (page - 1) * perPage + sel;
    int first = s - sel + 1;   // group index shown on row 1
    b.PushContext(StableGroupsHeader(id));
    for (int i = 1; i <= perPage; i++) {
        int g = first + i - 1;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([g, page, pages]() {
            return StableGroupReadout(g, page, pages);
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("stgrp:" + std::to_string(page) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void StableGroupsSync(bool immediate) {
    double id = StableGroupsInstId();
    if (id <= 0) return;
    int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pageSelected", 1.0);
    int sel  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    if (page < 1) page = 1;
    if (sel < 1) sel = 1;
    Batch3Sync(g_stableGroupsSyncedId, "stgrp:" + std::to_string(page) + ":" + std::to_string(sel), immediate);
    g_stableGroupsLastPage = page;
}

// ------------------------------------------------------------
// Fusion (obj_breeding_choose, Layer 15).
// Stage 1: parent1 == -1 -> L_MENU_CREATURES_CHOOSE; Stage 2: parent2 == -1 ->
// L_FUSE_CHOOSE_CREATURES {1}=parent1 name; Stage 3: both set -> L_FUSE_CONFIRM {1}=5000 and
// appearance options selected = 1..6 (2 columns x 3 rows; W/S/A/D).
// self.crits[(page-1)*critsperpage + i]; sorting 0..4 = Name/Class/Race/Level/In Party.
// ------------------------------------------------------------
static nav::Screen g_breedingScreen;
static Batch3Gate  g_breedingGate;
static std::string g_breedingSyncedId;
static int         g_breedingLastPage = -1;

static double BreedingInstId() { return Batch3Inst(g_objIdx_breeding_choose); }

static double BreedingParent(double id, const char* var) {
    double v = ReadInstanceReal(g_savedSelf, g_savedOther, id, var, -1.0);
    return (v > 100000.0) ? v : -1;
}

static std::string CreatureShortName(double c) {
    std::string nm, cls, race; int lvl = -1;
    ReadCreatureBriefInfo(c, nm, lvl, cls, race);
    return nm;
}

static int BreedingStage(double id) {
    if (BreedingParent(id, "parent1") <= 0) return 1;
    if (BreedingParent(id, "parent2") <= 0) return 2;
    return 3;
}

static void BreedingBuild(graph::GraphBuilder& b) {
    double id = BreedingInstId();
    if (id <= 0) return;
    int stage = BreedingStage(id);
    if (stage == 3) {
        std::string p1 = CreatureShortName(BreedingParent(id, "parent1"));
        std::string p2 = CreatureShortName(BreedingParent(id, "parent2"));
        std::string hdr = TrFmt(MSTR_FUSING_WITH, p1, p2) + ". " +
            LczTemplate1("L_FUSE_CONFIRM", "Press {KEYE} to fuse these creatures together! Cost: {1} Essence", "5000") +
            " " + LczOptionLabel("L_FUSE_APPEARANCE_CHOOSE", "Choose an appearance.");
        b.PushContext(hdr);
        for (int i = 1; i <= 6; i++) {
            int opt = i;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement([opt]() {
                return FormatAppearanceOption("", opt, 6, false);
            }, graph::kind::Label));
            b.Add(graph::ControlId::Structural("breed:app:" + std::to_string(i)), vt);
        }
        b.PopContext();
        return;
    }
    Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
    int sorting = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "sorting", 0.0);
    std::string prompt = (stage == 1)
        ? LczOptionLabel("L_MENU_CREATURES_CHOOSE", "Choose a creature.")
        : LczTemplate1("L_FUSE_CHOOSE_CREATURES", "Choose a creature to fuse with your {1}.",
                       CreatureShortName(BreedingParent(id, "parent1")));
    b.PushContext(FormatSortedListHeader(prompt, StableSortName(sorting, false)));
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i, page = p.page, pages = p.pages, per = p.perPage;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([page, pages, per, slot]() -> std::string {
            double bid = BreedingInstId();
            if (bid <= 0) return std::string();
            double c = InstArrayCritAt(bid, "crits", (page - 1) * per + slot);
            if (c <= 0) return std::string();
            std::string tags;
            if (ReadInstanceReal(g_savedSelf, g_savedOther, c, "slot", 0.0) > 0.0) tags = Tr(MSTR_IN_PARTY);
            if (c == BreedingParent(bid, "parent1")) {
                std::string fc = Tr(MSTR_FIRST_CREATURE);
                tags += tags.empty() ? fc : (", " + fc);
            }
            return CreatureDetailText(c, tags, page, pages, page != g_breedingLastPage);
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("breed:" + std::to_string(stage) + ":" + std::to_string(page) +
                                           ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void BreedingSync(bool immediate) {
    double id = BreedingInstId();
    if (id <= 0) return;
    int stage = BreedingStage(id);
    std::string nodeId;
    if (stage == 3) {
        int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "selected", 1.0);
        if (sel < 1 || sel > 6) sel = 1;
        nodeId = "breed:app:" + std::to_string(sel);
    } else {
        Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
        nodeId = "breed:" + std::to_string(stage) + ":" + std::to_string(p.page) + ":" + std::to_string(p.sel);
        g_breedingLastPage = p.page;
    }
    Batch3Sync(g_breedingSyncedId, nodeId, immediate);
}

// ------------------------------------------------------------
// Fusion colors (obj_fusecolorswap, Layer 15). self.crits[selx] = fused party creature
// (A/D), sely = appearance row 1..6 (W/S); E writes FuseColorSwapSortForRow(sely) to fusesort.
// ------------------------------------------------------------
static nav::Screen g_fuseColorScreen;
static Batch3Gate  g_fuseColorGate;
static std::string g_fuseColorSyncedId;

static double FuseColorInstId() { return Batch3Inst(g_objIdx_fusecolorswap); }

static void FuseColorBuild(graph::GraphBuilder& b) {
    double id = FuseColorInstId();
    if (id <= 0) return;
    int selx = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "selx", 0.0);
    b.PushContext(LczOptionLabel("L_FUSECOLOR_TITLE", "Select the colors you want your creatures to have."));
    for (int i = 1; i <= 6; i++) {
        int row = i;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([selx, row]() -> std::string {
            double fid = FuseColorInstId();
            if (fid <= 0) return std::string();
            double c = InstArrayCritAt(fid, "crits", selx);
            if (c <= 0) return FormatAppearanceOption("", row, 6, false);
            int cur = (int)ReadInstanceReal(g_savedSelf, g_savedOther, c, "fusesort", -1.0);
            return FormatAppearanceOption(CreatureShortName(c), row, 6, cur == FuseColorSwapSortForRow(row));
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("fcs:" + std::to_string(selx) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void FuseColorSync(bool immediate) {
    double id = FuseColorInstId();
    if (id <= 0) return;
    int selx = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "selx", 0.0);
    int sely = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "sely", 1.0);
    if (sely < 1 || sely > 6) sely = 1;
    Batch3Sync(g_fuseColorSyncedId, "fcs:" + std::to_string(selx) + ":" + std::to_string(sely), immediate);
}

// ------------------------------------------------------------
// Registration.
// ------------------------------------------------------------
static void RegisterBatch3Screen(nav::ScreenManager& mgr, nav::Screen& scr, int layer, Batch3Gate& gate,
                                 double (*instFn)(), std::string& synced,
                                 void (*build)(graph::GraphBuilder&), void (*sync)(bool),
                                 bool (*extraYield)() = nullptr) {
    scr.ScreenName = "";
    scr.Layer      = layer;
    scr.LiveWatch  = true;
    Batch3Gate* g = &gate;
    std::string* sy = &synced;
    scr.IsActive = [g, instFn, extraYield]() -> bool {
        double id = instFn();
        if (id <= 0) { g->openInst = -1; return false; }
        if (ModalPopupAlive() || InputWidgetAlive()) return false;
        if (extraYield && extraYield()) return false;
        return g->Ready(id);
    };
    scr.Build    = [build](graph::GraphBuilder& b) { build(b); };
    scr.OnPush   = [sy]() { sy->clear(); };
    scr.OnFocus  = [sy, sync]() { sy->clear(); sync(true); };
    scr.OnUpdate = [sync]() { sync(false); };
    mgr.Register(&scr);
}

static void RegisterBatch3Screens(nav::ScreenManager& mgr) {
    RegisterBatch3Screen(mgr, g_summonCreatureScreen, 15, g_summonGate, SummonCreatureInstId,
                         g_summonSyncedId, SummonCreatureBuild, SummonCreatureSync);
    RegisterBatch3Screen(mgr, g_summonConfirmScreen, 20, g_summonConfirmGate, SummonConfirmInstId,
                         g_summonConfirmSyncedId, SummonConfirmBuild, SummonConfirmSync);
    RegisterBatch3Screen(mgr, g_stableDepositScreen, 15, g_stableDepositGate, StableDepositInstId,
                         g_stableDepositSyncedId, StableDepositBuild, StableDepositSync);
    RegisterBatch3Screen(mgr, g_stableWithdrawScreen, 15, g_stableWithdrawGate, StableWithdrawInstId,
                         g_stableWithdrawSyncedId, StableWithdrawBuild, StableWithdrawSync);
    RegisterBatch3Screen(mgr, g_stableReleaseScreen, 15, g_stableReleaseGate, StableReleaseInstId,
                         g_stableReleaseSyncedId, StableReleaseBuild, StableReleaseSync);
    RegisterBatch3Screen(mgr, g_stableRelease2Screen, 20, g_stableRelease2Gate, StableRelease2InstId,
                         g_stableRelease2SyncedId, StableRelease2Build, StableRelease2Sync);
    RegisterBatch3Screen(mgr, g_stableLockScreen, 15, g_stableLockGate, StableLockInstId,
                         g_stableLockSyncedId, StableLockBuild, StableLockSync);
    RegisterBatch3Screen(mgr, g_stableGroupsScreen, 15, g_stableGroupsGate, StableGroupsInstId,
                         g_stableGroupsSyncedId, StableGroupsBuild, StableGroupsSync, MdMenuAlive);
    RegisterBatch3Screen(mgr, g_breedingScreen, 15, g_breedingGate, BreedingInstId,
                         g_breedingSyncedId, BreedingBuild, BreedingSync);
    RegisterBatch3Screen(mgr, g_fuseColorScreen, 15, g_fuseColorGate, FuseColorInstId,
                         g_fuseColorSyncedId, FuseColorBuild, FuseColorSync);
}

// ============================================================
// Batch 4: Blacksmith, Enchanter & Nether Stones — Graph A11y kernel ports.
// Verified from Create_0 / Draw_64 / KeyPress_69 / KeyPress_70 of obj_bsbrand, obj_bsbrand_new,
// obj_bssalvage, obj_bssalvage2, obj_bssalvagemass, obj_etch, obj_spelltransmute, obj_masstransmute,
// obj_spellenchant, obj_spelldisenchant, obj_grindnetherstone, obj_massgrind, obj_netherstoneview,
// obj_conversion and obj_transmogrify.
//
// The list screens share one layout: <arr>[(pageSelected-1)*itemsperpage + i] for i = 1..itemsonpage,
// cursor = itemSelected, pages = pages; Draw_64 writes the live sort label into self.sortname (F key).
// ============================================================

// Item name via inv_ItemGetName, falling back to the item's own fields.
static std::string Batch4ItemName(double itemInst) {
    if (itemInst <= 100000.0) return std::string();
    RValue rv; MakeRealRValue(&rv, itemInst);
    std::string nm = CallInvItemScript(g_fn_inv_ItemGetName, rv);
    return nm.empty() ? ResolveItemInstanceName(itemInst) : nm;
}

static std::string Batch4ItemScript(YYGML_ScriptFn fn, double itemInst) {
    if (!fn || itemInst <= 100000.0 || !g_fn_instance_exists) return std::string();
    RValue exArg; MakeRealRValue(&exArg, itemInst);
    RValue exRes; memset(&exRes, 0, sizeof(exRes));
    g_fn_instance_exists(exRes, g_savedSelf, g_savedOther, 1, &exArg);
    if (RValueToDouble(exRes) <= 0.0) return std::string();
    return CallInvItemScript(fn, exArg);
}

static std::string Batch4InstString(double inst, const char* field) {
    if (inst <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, inst, field)) return std::string();
    const char* s = ReadInstanceString(g_savedSelf, g_savedOther, inst, field);
    if (!s || !s[0]) return std::string();
    char cleaned[512]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
    return std::string(cleaned);
}

// Nickname of the party creature whose <field> (item = artifact, nether = Nether Stone) holds itemInst.
static std::string Batch4PartyOwner(double itemInst, const char* field) {
    if (itemInst <= 100000.0) return std::string();
    for (int s = 1; s <= 6; s++) {
        double c = PartyCreatureInst(s);
        if (c <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, c, field)) continue;
        if (ReadInstanceReal(g_savedSelf, g_savedOther, c, field, -1.0) == itemInst)
            return Batch4InstString(c, "nickname");
    }
    return std::string();
}

static std::string Batch4OwnerTag(double itemInst, const char* field) {
    std::string owner = Batch4PartyOwner(itemInst, field);
    if (owner.empty()) return std::string();
    return LczTemplate1("L_ARTIFACT_OWNER", "Equipped to {1}", owner);
}

static std::string Batch4LockedTag(double itemInst) {
    if (itemInst <= 100000.0) return std::string();
    return ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "locked", 0.0) > 0.0 ? std::string(Tr(MSTR_LOCKED_LOWER)) : std::string();
}

static std::string Batch4TierText(double itemInst) {
    if (!InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "tier")) return std::string();
    int tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "tier", -1.0);
    if (tier < 0) return std::string();
    return LczTemplate1("L_MENU_ITEMTIER", "Tier: {1}", std::to_string(tier));
}

// Artifact stat panel (inv_ArtifactStatString), as drawn on the right by the Blacksmith screens.
static std::string Batch4ArtifactDetail(double art) {
    std::string tier  = Batch4TierText(art);
    std::string stats = Batch4ItemScript(g_fn_inv_ArtifactStatString, art);
    if (stats.empty()) stats = Batch4ItemScript(g_fn_inv_ItemGetDescription, art);
    if (tier.empty()) return stats;
    return stats.empty() ? tier : (EndWithPeriod(tier) + " " + stats);
}

// "Properties: ..." line for a Spell Gem (inv_SpellGemPropertyString(gem, slot) per used slot).
static std::string Batch4GemProperties(double gem) {
    std::vector<std::string> props;
    RValue arr;
    if (g_fn_inv_SpellGemPropertyString && ReadInstanceArray(gem, "properties_type", arr)) {
        for (int i = 1; i <= 10; i++) {
            RValue el;
            if (!ReadArrayElement(arr, i, el)) break;
            if ((el.kind & 0x1F) == KIND_UNDEFINED || RValueToDouble(el) < 0) continue;
            RValue gRv, sRv; MakeRealRValue(&gRv, gem); MakeRealRValue(&sRv, (double)i);
            std::string p = CallYYCScriptString2(g_fn_inv_SpellGemPropertyString, gRv, sRv);
            if (!p.empty()) props.push_back(p);
        }
    }
    return FormatGemProperties(props, LczOptionLabel("L_B_PROPERTIES", "Properties:"),
                               LczOptionLabel("L_B_PROPERTIES_NONE", "none"));
}

// Spell Gem right-hand panel: class, charges, properties, equipped-by, description.
static std::string Batch4GemDetail(double gem, bool withCharges) {
    std::string out;
    std::string cls = ResolveSpellGemClass(gem);
    if (!cls.empty()) out += cls + ".";
    if (withCharges && InstanceVarExists(g_savedSelf, g_savedOther, gem, "charges")) {
        int c = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gem, "charges", -1.0);
        int m = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gem, "charges_max", -1.0);
        std::string ch = FormatGemCharges(LczOptionLabel("L_B_CHARGES", "Charges:"), c, m);
        if (!ch.empty()) out += (out.empty() ? "" : " ") + ch;
    }
    std::string props = Batch4GemProperties(gem);
    if (!props.empty()) out += (out.empty() ? "" : " ") + props;
    if (ReadInstanceReal(g_savedSelf, g_savedOther, gem, "equipped", 0.0) > 0.0) {
        std::string owner = Batch4InstString(gem, "owner");
        if (!owner.empty()) out += (out.empty() ? "" : " ") + TrFmt(MSTR_EQUIPPED_BY, owner) + ".";
    }
    std::string desc = Batch4ItemScript(g_fn_inv_ItemGetDescription, gem);
    if (!desc.empty()) out += (out.empty() ? "" : " ") + desc;
    return out;
}

// ------------------------------------------------------------
// Generic paged item list.
// ------------------------------------------------------------
struct Batch4ItemList {
    const char* idPrefix;
    int*        objIdx;
    const char* arrName;
    const char* titleKey;       // NULL -> titleFallback only (hardcoded English in the game)
    const char* titleFallback;
    const char* emptyKey;
    const char* emptyFallback;
    void (*describe)(double item, std::vector<std::string>& tags, std::string& detail);
    nav::Screen screen;
    Batch3Gate  gate;
    std::string synced;
    int         lastPage = -1;
    std::string lastSort;
};

struct Batch4Page { int page = 1, pages = 1, perPage = 10, onPage = 0, sel = 1; };
static Batch4Page Batch4ReadPage(double id, const char* selVar, const char* pageVar,
                                 const char* perVar, const char* onVar) {
    Batch4Page p;
    p.page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, pageVar, 1.0);
    p.pages   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pages", 1.0);
    p.perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, perVar, 10.0);
    p.onPage  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, onVar, 0.0);
    p.sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, selVar, 1.0);
    if (p.page < 1) p.page = 1;
    if (p.pages < 1) p.pages = 1;
    if (p.perPage < 1) p.perPage = 10;
    if (p.sel < 1) p.sel = 1;
    if (p.onPage < 0 || p.onPage > 60) p.onPage = 0;
    return p;
}

static Batch4Page Batch4ItemPage(double id) {
    return Batch4ReadPage(id, "itemSelected", "pageSelected", "itemsperpage", "itemsonpage");
}

static std::string Batch4ListTitle(const Batch4ItemList& L) {
    return L.titleKey ? LczOptionLabel(L.titleKey, L.titleFallback) : std::string(L.titleFallback);
}

static std::string Batch4SortName(double id) {
    return Batch4InstString(id, "sortname");
}

static std::string Batch4ItemRowText(Batch4ItemList* L, int page, int pages, int perPage, int slot) {
    double id = Batch3Inst(*L->objIdx);
    if (id <= 0) return std::string();
    double item = ReadPagedItemRef(id, L->arrName, page, perPage, slot);
    if (item <= 100000.0) return std::string();
    std::vector<std::string> tags;
    std::string detail;
    if (L->describe) L->describe(item, tags, detail);
    return FormatForgeItemEntry(Batch4ItemName(item), tags, detail, page, pages, page != L->lastPage);
}

static void Batch4BuildItemList(Batch4ItemList* L, graph::GraphBuilder& b) {
    double id = Batch3Inst(*L->objIdx);
    if (id <= 0) return;
    Batch4Page p = Batch4ItemPage(id);
    b.PushContext(FormatSortedListHeader(Batch4ListTitle(*L), Batch4SortName(id)));
    std::string pre = L->idPrefix;
    if (p.onPage < 1) {
        std::string empty = L->emptyKey ? LczOptionLabel(L->emptyKey, L->emptyFallback) : std::string(L->emptyFallback);
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([empty]() { return empty; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural(pre + "empty"), vt);
        b.PopContext();
        return;
    }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i, page = p.page, pages = p.pages, per = p.perPage;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [L, page, pages, per, slot]() { return Batch4ItemRowText(L, page, pages, per, slot); },
            graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural(pre + std::to_string(page) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void Batch4SyncItemList(Batch4ItemList* L, bool immediate) {
    double id = Batch3Inst(*L->objIdx);
    if (id <= 0) return;
    Batch4Page p = Batch4ItemPage(id);
    std::string pre = L->idPrefix;
    std::string nodeId = (p.onPage < 1) ? pre + "empty"
        : pre + std::to_string(p.page) + ":" + std::to_string(p.sel);
    Batch3Sync(L->synced, nodeId, immediate);
    L->lastPage = p.page;
}

// Describers --------------------------------------------------
static void DescribeBrandArtifact(double art, std::vector<std::string>& tags, std::string& detail) {
    tags.push_back(Batch4OwnerTag(art, "item"));
    detail = Batch4ArtifactDetail(art);
}

static void DescribeSalvageArtifact(double art, std::vector<std::string>& tags, std::string& detail) {
    (void)tags;
    detail = Batch4ArtifactDetail(art);
}

static void DescribeNetherStone(double stone, std::vector<std::string>& tags, std::string& detail) {
    tags.push_back(Batch4OwnerTag(stone, "nether"));
    tags.push_back(Batch4LockedTag(stone));
    detail = Batch4ItemScript(g_fn_inv_ItemGetDescription, stone);
}

static void DescribeGrindStone(double stone, std::vector<std::string>& tags, std::string& detail) {
    tags.push_back(Batch4LockedTag(stone));
    detail = Batch4ItemScript(g_fn_inv_ItemGetDescription, stone);
}

static void DescribeTransmuteGem(double gem, std::vector<std::string>& tags, std::string& detail) {
    tags.push_back(Batch4LockedTag(gem));
    detail = Batch4GemDetail(gem, /*withCharges=*/true);
}

static Batch4ItemList g_b4Brand        = { "bsbrand:",  &g_objIdx_bsbrand,          "arts",  "L_BRAND_TITLE",
    "Select an artifact to brand.", "L_SALVAGE_NO_ARTIFACTS", "You do not have any artifacts.", DescribeBrandArtifact };
static Batch4ItemList g_b4BrandNew     = { "bsbrandn:", &g_objIdx_bsbrand_new,      "arts",  "L_BRAND_TITLE",
    "Select an artifact to rename.", "L_SALVAGE_NO_ARTIFACTS", "You do not have any artifacts.", DescribeBrandArtifact };
static Batch4ItemList g_b4Salvage      = { "bssalv:",   &g_objIdx_bssalvage,        "arts",  "L_SALVAGE_TITLE",
    "Select an Artifact to salvage.", "L_SALVAGE_NO_ARTIFACTS", "You do not have any artifacts.", DescribeSalvageArtifact };
static Batch4ItemList g_b4Etch         = { "etch:",     &g_objIdx_etch,             "arts",  "L_ETCH_TITLE",
    "Select a Nether Stone to rename.", "L_NETHERSTONEGRIND_NO_STONES", "You do not have any Nether Stones.", DescribeNetherStone };
static Batch4ItemList g_b4GrindStone   = { "nsgrind:",  &g_objIdx_grindnetherstone, "items", "L_NETHERSTONEGRIND_TITLE",
    "Select a Nether Stone to crush.", "L_NETHERSTONEGRIND_NO_STONES", "You do not have any Nether Stones.", DescribeGrindStone };
static Batch4ItemList g_b4Transmute    = { "gemgrind:", &g_objIdx_spelltransmute,   "items", "L_GEMGRIND_TITLE",
    "Select a Spell Gem to grind.", "L_GEMGRIND_NO_GEMS", "You do not have any Spell Gems.", DescribeTransmuteGem };

static Batch4ItemList* const g_b4ItemLists[] = {
    &g_b4Brand, &g_b4BrandNew, &g_b4Salvage, &g_b4Etch, &g_b4GrindStone, &g_b4Transmute,
};

// ------------------------------------------------------------
// Yes/No confirmations: obj_bssalvage2 (menuText, L_SALVAGE_CONFIRM), obj_bssalvagemass,
// obj_masstransmute, obj_massgrind (menuItems = L_YES / L_NO, hardcoded English prompt).
// ------------------------------------------------------------
static int Batch4AddOptions(graph::GraphBuilder& b, double instId, const char* arrName, const std::string& prefix) {
    RValue arr;
    if (!ReadInstanceArray(instId, arrName, arr)) return 0;
    int len = GetArrayLength(arr, 12);
    int added = 0;
    for (int i = 0; i < len; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el)) break;
        const char* s = RValueToString(el);
        if (!s || !s[0]) continue;
        char c1[256], c2[256];
        CleanTextForSpeech(s, c1, sizeof(c1));
        CleanKeyPlaceholders(c1, c2, sizeof(c2));
        std::string lbl(c2);
        if (lbl.empty()) continue;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([lbl]() { return lbl; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural(prefix + std::to_string(i)), vt);
        added++;
    }
    return added;
}

struct Batch4Confirm {
    const char* idPrefix;
    int*        objIdx;
    const char* arrName;
    std::string (*header)(double instId);
    nav::Screen screen;
    Batch3Gate  gate;
    std::string synced;
};

// Count shown by the mass screens: inv[0] (verified in Draw_64), or the array length if inv[0] is an item.
static std::string Batch4MassCount(double id) {
    RValue arr;
    if (!ReadInstanceArray(id, "inv", arr)) return std::string("0");
    RValue el;
    if (ReadArrayElement(arr, 0, el)) {
        int k = el.kind & 0x1F;
        if (k == KIND_STRING) { const char* s = RValueToString(el); if (s && s[0]) return FormatRewardNumber(s); }
        double v = RValueToDouble(el);
        if (v >= 0 && v < 100000.0) return std::to_string((long long)v);
    }
    return std::to_string(GetArrayLength(arr, 100000));
}

static std::string SalvageConfirmHeader(double) {
    std::string out = LczOptionLabel("L_SALVAGE_CONFIRM", "Are you sure you wish to salvage this artifact?");
    double sid = Batch3Inst(g_objIdx_bssalvage);
    if (sid > 0) {
        Batch4Page p = Batch4ItemPage(sid);
        std::string nm = Batch4ItemName(ReadPagedItemRef(sid, "arts", p.page, p.perPage, p.sel));
        if (!nm.empty()) out = nm + ". " + out;
    }
    return out;
}
static std::string MassSalvageHeader(double) {
    return Tr(MSTR_MASS_SALVAGE_Q);
}
static std::string MassTransmuteHeader(double id) {
    return std::string(Tr(MSTR_MASS_GRIND_HDR)) + FormatMassTransmutePrompt(Batch4MassCount(id));
}
static std::string MassGrindHeader(double id) {
    std::string cost = ReadInstanceNumericText(id, "cost");
    return std::string(Tr(MSTR_MASS_GRIND_HDR)) + FormatMassGrindPrompt(Batch4MassCount(id), cost == "0" ? std::string() : cost);
}

static Batch4Confirm g_b4SalvageConfirm = { "bssalv2:", &g_objIdx_bssalvage2,    "menuText",  SalvageConfirmHeader };
static Batch4Confirm g_b4MassSalvage    = { "bsmass:",  &g_objIdx_bssalvagemass, "menuItems", MassSalvageHeader };
static Batch4Confirm g_b4MassTransmute  = { "gemmass:", &g_objIdx_masstransmute, "menuItems", MassTransmuteHeader };
static Batch4Confirm g_b4MassGrind      = { "nsmass:",  &g_objIdx_massgrind,     "menuItems", MassGrindHeader };

static Batch4Confirm* const g_b4Confirms[] = {
    &g_b4SalvageConfirm, &g_b4MassSalvage, &g_b4MassTransmute, &g_b4MassGrind,
};

static void Batch4BuildConfirm(Batch4Confirm* C, graph::GraphBuilder& b) {
    double id = Batch3Inst(*C->objIdx);
    if (id <= 0) return;
    b.PushContext(C->header(id));
    if (Batch4AddOptions(b, id, C->arrName, C->idPrefix) == 0) {
        std::string yes = LczOptionLabel("L_YES", "Yes");
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([yes]() { return yes; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural(std::string(C->idPrefix) + "1"), vt);
    }
    b.PopContext();
}

static void Batch4SyncConfirm(Batch4Confirm* C, bool immediate) {
    double id = Batch3Inst(*C->objIdx);
    if (id <= 0) return;
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    Batch3Sync(C->synced, std::string(C->idPrefix) + std::to_string(sel), immediate);
}

// ------------------------------------------------------------
// Spell Gem Enchant / Disenchant (obj_spellenchant / obj_spelldisenchant, Layer 15).
// stage 0: items[] gem list (itemSelected/pageSelected); stage 1: properties_name[] list
// (propSelected; enchant pages it with propPageSelected/propsperpage, disenchant does not).
// ------------------------------------------------------------
struct Batch4GemMod {
    const char* idPrefix;
    int*        objIdx;
    bool        enchant;
    nav::Screen screen;
    Batch3Gate  gate;
    std::string synced;
    int         lastPage = -1;
    int         lastStage = -1;
};

static Batch4GemMod g_b4SpellEnchant    = { "spench:",  &g_objIdx_spellenchant,    true };
static Batch4GemMod g_b4SpellDisenchant = { "spdisen:", &g_objIdx_spelldisenchant, false };

static std::string GemModStageHeader(const Batch4GemMod* M, int stage) {
    if (M->enchant) {
        std::string cost = TrFmt(MSTR_COST_RES, "1000", Tr(MSTR_RES_ESSENCE)) + ", 10 " + std::string(Tr(MSTR_WORD_DUST));
        return std::string(stage == 0 ? Tr(MSTR_SCR_ENCHANT_GEM) : Tr(MSTR_SCR_SEL_ENCH_PROP)) + ". " + cost + ".";
    }
    std::string cost = TrFmt(MSTR_COST_RES, "1000", Tr(MSTR_RES_ESSENCE));
    return std::string(stage == 0 ? Tr(MSTR_SCR_DISENCHANT_GEM) : Tr(MSTR_SCR_SEL_REM_PROP)) + ". " + cost + ".";
}

static void Batch4PropPage(const Batch4GemMod* M, double id, int& page, int& pages, int& per, int& onPage, int& sel) {
    onPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "propsonpage", 0.0);
    sel    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "propSelected", 1.0);
    page = 1; pages = 1; per = onPage > 0 ? onPage : 1;
    if (M->enchant) {
        page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "propPageSelected", 1.0);
        per  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "propsperpage", 10.0);
        if (page < 1) page = 1;
        if (per < 1) per = 10;
        RValue arr;
        int total = ReadInstanceArray(id, "properties_name", arr) ? GetArrayLength(arr, 1000) - 1 : onPage;
        pages = (total > 0) ? (total + per - 1) / per : 1;
        if (pages < 1) pages = 1;
    }
    if (onPage < 0 || onPage > 60) onPage = 0;
    if (sel < 1) sel = 1;
}

static void Batch4BuildGemMod(Batch4GemMod* M, graph::GraphBuilder& b) {
    double id = Batch3Inst(*M->objIdx);
    if (id <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0.0);
    std::string pre = std::string(M->idPrefix) + std::to_string(stage) + ":";
    Batch4Page p = Batch4ItemPage(id);
    if (stage == 0) {
        b.PushContext(GemModStageHeader(M, 0));
        if (p.onPage < 1) {
            std::string empty = M->enchant ? std::string(Tr(MSTR_NO_SPELL_GEMS))
                                           : std::string(Tr(MSTR_NO_GEMS_DISENCH));
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement([empty]() { return empty; }, graph::kind::Label));
            b.Add(graph::ControlId::Structural(pre + "empty"), vt);
            b.PopContext();
            return;
        }
        for (int i = 1; i <= p.onPage; i++) {
            int slot = i, page = p.page, pages = p.pages, per = p.perPage;
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement([M, page, pages, per, slot]() -> std::string {
                double sid = Batch3Inst(*M->objIdx);
                if (sid <= 0) return std::string();
                double gem = ReadPagedItemRef(sid, "items", page, per, slot);
                if (gem <= 100000.0) return std::string();
                std::vector<std::string> tags;
                return FormatForgeItemEntry(Batch4ItemName(gem), tags, Batch4GemDetail(gem, false),
                                            page, pages, page != M->lastPage);
            }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural(pre + std::to_string(page) + ":" + std::to_string(i)), vt);
        }
        b.PopContext();
        return;
    }
    std::string gemName = Batch4ItemName(ReadPagedItemRef(id, "items", p.page, p.perPage, p.sel));
    std::string header = GemModStageHeader(M, 1);
    if (!gemName.empty()) header = gemName + ". " + header;
    b.PushContext(header);
    int ppage, ppages, pper, ponPage, psel;
    Batch4PropPage(M, id, ppage, ppages, pper, ponPage, psel);
    if (ponPage < 1) {
        std::string none = LczOptionLabel("L_B_PROPERTIES_NONE", "none");
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([none]() { return none; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural(pre + "empty"), vt);
        b.PopContext();
        return;
    }
    for (int i = 1; i <= ponPage; i++) {
        int idx = (ppage - 1) * pper + i;
        int page = ppage, pages = ppages, slot = i;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([M, idx, page, pages, slot]() -> std::string {
            double sid = Batch3Inst(*M->objIdx);
            if (sid <= 0) return std::string();
            RValue arr, el;
            std::string nm;
            if (ReadInstanceArray(sid, "properties_name", arr) && ReadArrayElement(arr, idx, el)) {
                const char* s = RValueToString(el);
                if (s && s[0]) { char c[512]; CleanTextForSpeech(s, c, sizeof(c)); nm = c; }
            }
            if (nm.empty()) nm = TrFmt(MSTR_PROPERTY_NUM, std::to_string(slot));
            return FormatPagePrefix(page, pages, page != M->lastPage) + nm;
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural(pre + std::to_string(ppage) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void Batch4SyncGemMod(Batch4GemMod* M, bool immediate) {
    double id = Batch3Inst(*M->objIdx);
    if (id <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0.0);
    std::string pre = std::string(M->idPrefix) + std::to_string(stage) + ":";
    std::string nodeId;
    int page;
    if (stage == 0) {
        Batch4Page p = Batch4ItemPage(id);
        page = p.page;
        nodeId = (p.onPage < 1) ? pre + "empty" : pre + std::to_string(p.page) + ":" + std::to_string(p.sel);
    } else {
        int pages, per, onPage, sel;
        Batch4PropPage(M, id, page, pages, per, onPage, sel);
        nodeId = (onPage < 1) ? pre + "empty" : pre + std::to_string(page) + ":" + std::to_string(sel);
    }
    if (stage != M->lastStage) { M->lastStage = stage; M->lastPage = -1; }
    Batch3Sync(M->synced, nodeId, immediate);
    M->lastPage = page;
}

// ------------------------------------------------------------
// Nether Stone detail popup (obj_netherstoneview, Layer 20): self.item name + inv_NetherStoneStatString.
// ------------------------------------------------------------
static nav::Screen g_netherViewScreen;
static Batch3Gate  g_netherViewGate;
static std::string g_netherViewSyncedId;

static double NetherViewInstId() { return Batch3Inst(g_objIdx_netherstoneview); }

static void NetherViewBuild(graph::GraphBuilder& b) {
    double id = NetherViewInstId();
    if (id <= 0) return;
    graph::NodeVtable vt;
    vt.Announcements.push_back(graph::NodeAnnouncement([]() -> std::string {
        double vid = NetherViewInstId();
        if (vid <= 0) return std::string();
        double item = ReadInstanceReal(g_savedSelf, g_savedOther, vid, "item", -1.0);
        if (item <= 100000.0) return std::string();
        std::string out = EndWithPeriod(Batch4ItemName(item));
        std::string stats = Batch4ItemScript(g_fn_inv_NetherStoneStatString, item);
        if (stats.empty()) stats = Batch4ItemScript(g_fn_inv_ItemGetDescription, item);
        if (!stats.empty()) out += " " + stats;
        return out + " " + TrFmt(MSTR_HINT_PRESS_TO_CLS, KeyNameE());
    }, graph::kind::Label, /*live=*/true));
    b.Add(graph::ControlId::Structural("nsview:1"), vt);
}

static void NetherViewSync(bool immediate) {
    Batch3Sync(g_netherViewSyncedId, "nsview:1", immediate);
}

// ------------------------------------------------------------
// Resource Conversion (obj_conversion, Layer 15).
// stage 0: menuText[1..5] source (menuSelected); stage 1: target (menuSelected2);
// stage 2: digit editor (digits[1..reslength], digitSelected, realnum, yield2 = Draw_64's preview).
// menuText order (Create_0): Brimstone, Crystal, Essence, Granite, Power.
// ------------------------------------------------------------
static nav::Screen g_conversionScreen;
static Batch3Gate  g_conversionGate;
static std::string g_conversionSyncedId;

static double ConversionInstId() { return Batch3Inst(g_objIdx_conversion); }

static const char* ConversionGlobal(int res) {
    static const char* kNames[] = { "brimstone", "crystal", "essence", "granite", "ppower" };
    return (res >= 1 && res <= 5) ? kNames[res - 1] : NULL;
}

static std::string ConversionResName(double id, int res) {
    RValue arr, el;
    if (ReadInstanceArray(id, "menuText", arr) && ReadArrayElement(arr, res, el)) {
        const char* s = RValueToString(el);
        if (s && s[0]) { char c[128]; CleanTextForSpeech(s, c, sizeof(c)); return std::string(c); }
    }
    static const ModStrId kResIds[] = {
        MSTR_RES_BRIMSTONE, MSTR_RES_CRYSTAL, MSTR_RES_ESSENCE, MSTR_RES_GRANITE, MSTR_RES_POWER
    };
    return (res >= 1 && res <= 5) ? std::string(Tr(kResIds[res - 1])) : std::string();
}

static std::string ConversionHave(int res) {
    const char* g = ConversionGlobal(res);
    return g ? ReadGlobalNumericText(g) : std::string();
}

static void ConversionBuild(graph::GraphBuilder& b) {
    double id = ConversionInstId();
    if (id <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0.0);
    int src   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    if (stage <= 1) {
        std::string title = (stage == 0) ? LczOptionLabel("L_CONVERT_TITLE", "Convert which resource?")
            : ConversionResName(id, src) + ". " + LczOptionLabel("L_CONVERT_TITLE2", "Convert into...");
        b.PushContext(title);
        for (int r = 1; r <= 5; r++) {
            int res = r; bool isSrc = (stage == 1 && r == src);
            graph::NodeVtable vt;
            vt.Announcements.push_back(graph::NodeAnnouncement([res, isSrc]() -> std::string {
                double cid = ConversionInstId();
                if (cid <= 0) return std::string();
                return FormatConversionResourceRow(ConversionResName(cid, res), ConversionHave(res), isSrc);
            }, graph::kind::Label, /*live=*/true));
            b.Add(graph::ControlId::Structural("conv:" + std::to_string(stage) + ":" + std::to_string(r)), vt);
        }
        b.PopContext();
        return;
    }
    int dst = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected2", 1.0);
    int len = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "reslength", 1.0);
    if (len < 1 || len > 24) len = 1;
    std::string header = LczOptionLabel("L_CONVERT_TITLE3", "How much to convert?");
    std::string have = ConversionHave(src);
    if (!have.empty()) header += " " + TrFmt(MSTR_YOU_HAVE_RES_S, have, ConversionResName(id, src));
    header += " " + LczOptionLabel("L_CONVERT_INFO",
        "At a 2:1 ratio, this conversion process will yield the following resources:");
    header = EndWithPeriod(header) + " " + std::string(Tr(MSTR_HINT_CONV_DIGITS));
    b.PushContext(header);
    for (int i = 1; i <= len; i++) {
        int pos = i;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([pos, src, dst]() -> std::string {
            double cid = ConversionInstId();
            if (cid <= 0) return std::string();
            std::string amount = ReadInstanceNumericText(cid, "realnum");
            std::string yield  = InstanceVarExists(g_savedSelf, g_savedOther, cid, "yield2")
                ? ReadInstanceNumericText(cid, "yield2") : std::string();
            int dval = 0;
            RValue dArr, el;
            if (ReadInstanceArray(cid, "digits", dArr) && ReadArrayElement(dArr, pos, el)) dval = (int)RValueToDouble(el);
            return FormatConversionAmount(amount, ConversionResName(cid, src), yield,
                                          ConversionResName(cid, dst), pos, dval);
        }, graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("conv:2:" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void ConversionSync(bool immediate) {
    double id = ConversionInstId();
    if (id <= 0) return;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0.0);
    const char* selVar = (stage == 0) ? "menuSelected" : (stage == 1) ? "menuSelected2" : "digitSelected";
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, selVar, 1.0);
    if (sel < 1) sel = 1;
    Batch3Sync(g_conversionSyncedId, "conv:" + std::to_string(stage > 2 ? 2 : stage) + ":" + std::to_string(sel), immediate);
}

// ------------------------------------------------------------
// Transmogrify costume list (obj_transmogrify, Layer 15).
// items[(page-1)*itemsperpage + i] = creature id (name = global.creature[id][7], race col 11) or
// "S<skinId>" (name = global.skin[skinId][0], drawn with a [codex_skins] badge).
// ------------------------------------------------------------
static nav::Screen g_transmogScreen;
static Batch3Gate  g_transmogGate;
static std::string g_transmogSyncedId;
static int         g_transmogLastPage = -1;

static double TransmogInstId() { return Batch3Inst(g_objIdx_transmogrify); }

static std::string TransmogSkinName(int skinId) {
    RValue arr, row, el;
    if (!ReadGlobalArrayRv("skin", arr) || !ReadArrayElement(arr, skinId, row) || row.kind != KIND_ARRAY) return std::string();
    if (!ReadArrayElement(row, 0, el) || (el.kind & 0x1F) != KIND_STRING) return std::string();
    const char* s = RValueToString(el);
    if (!s || !s[0]) return std::string();
    char c[256]; CleanTextForSpeech(s, c, sizeof(c));
    return std::string(c);
}

static std::string TransmogRowText(int page, int pages, int per, int slot) {
    double id = TransmogInstId();
    if (id <= 0) return std::string();
    RValue arr, el;
    if (!ReadInstanceArray(id, "items", arr)) return std::string();
    if (!ReadArrayElement(arr, (page - 1) * per + slot, el)) return std::string();
    bool showPage = (page != g_transmogLastPage);
    if ((el.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(el);
        int skin = s ? TransmogSkinId(std::string(s)) : -1;
        if (skin < 0) return std::string();
        return FormatTransmogEntry(TransmogSkinName(skin), "", true, page, pages, showPage);
    }
    int cid = (int)RValueToDouble(el);
    if (cid < 0) return std::string();
    const char* nmc = GetCreatureName(cid);
    std::string name = (nmc && nmc[0]) ? std::string(nmc) : CreatureDbString(cid, 7);
    return FormatTransmogEntry(name, CreatureDbString(cid, 11), false, page, pages, showPage);
}

static void TransmogBuild(graph::GraphBuilder& b) {
    double id = TransmogInstId();
    if (id <= 0) return;
    Batch4Page p = Batch4ItemPage(id);
    b.PushContext(LczOptionLabel("L_TRANSMOG_TITLE",
        "Choose a costume. You can only choose creatures from races you have 10+ Mastery with and are in the Bestiary."));
    if (p.onPage < 1) {
        std::string empty = LczOptionLabel("L_TRANSMOG_EMPTY", "You haven't unlocked any Transmogrifications yet.");
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement([empty]() { return empty; }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("tmog:empty"), vt);
        b.PopContext();
        return;
    }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i, page = p.page, pages = p.pages, per = p.perPage;
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [page, pages, per, slot]() { return TransmogRowText(page, pages, per, slot); },
            graph::kind::Label, /*live=*/true));
        b.Add(graph::ControlId::Structural("tmog:" + std::to_string(page) + ":" + std::to_string(i)), vt);
    }
    b.PopContext();
}

static void TransmogSync(bool immediate) {
    double id = TransmogInstId();
    if (id <= 0) return;
    Batch4Page p = Batch4ItemPage(id);
    std::string nodeId = (p.onPage < 1) ? std::string("tmog:empty")
        : "tmog:" + std::to_string(p.page) + ":" + std::to_string(p.sel);
    Batch3Sync(g_transmogSyncedId, nodeId, immediate);
    g_transmogLastPage = p.page;
}

// ------------------------------------------------------------
// Registration.
// ------------------------------------------------------------
static bool Batch4ScreenOwns(int objIdx) {
    if (objIdx < 0) return false;
    for (Batch4ItemList* L : g_b4ItemLists) if (objIdx == *L->objIdx && Batch3Inst(objIdx) > 0) return true;
    for (Batch4Confirm* C : g_b4Confirms)   if (objIdx == *C->objIdx && Batch3Inst(objIdx) > 0) return true;
    if ((objIdx == g_objIdx_spellenchant || objIdx == g_objIdx_spelldisenchant ||
         objIdx == g_objIdx_netherstoneview || objIdx == g_objIdx_conversion ||
         objIdx == g_objIdx_transmogrify) && Batch3Inst(objIdx) > 0) return true;
    return false;
}

// Like RegisterBatch3Screen, but for screens whose build/sync need a per-screen context pointer.
static void RegisterBatch4Screen(nav::ScreenManager& mgr, nav::Screen& scr, int layer, Batch3Gate& gate,
                                 int* objIdx, std::string& synced,
                                 std::function<void(graph::GraphBuilder&)> build,
                                 std::function<void(bool)> sync,
                                 std::function<void()> onPush = nullptr) {
    scr.ScreenName = "";
    scr.Layer      = layer;
    scr.LiveWatch  = true;
    Batch3Gate* g = &gate;
    std::string* sy = &synced;
    scr.IsActive = [g, objIdx]() -> bool {
        double id = Batch3Inst(*objIdx);
        if (id <= 0) { g->openInst = -1; return false; }
        if (ModalPopupAlive() || InputWidgetAlive()) return false;
        return g->Ready(id);
    };
    scr.Build    = build;
    scr.OnPush   = [sy, onPush]() { sy->clear(); if (onPush) onPush(); };
    scr.OnFocus  = [sy, sync]() { sy->clear(); sync(true); };
    scr.OnUpdate = [sync]() { sync(false); };
    mgr.Register(&scr);
}

static void RegisterBatch4Screens(nav::ScreenManager& mgr) {
    for (Batch4ItemList* L : g_b4ItemLists) {
        RegisterBatch4Screen(mgr, L->screen, 15, L->gate, L->objIdx, L->synced,
            [L](graph::GraphBuilder& b) { Batch4BuildItemList(L, b); },
            [L](bool imm) { Batch4SyncItemList(L, imm); },
            [L]() { L->lastPage = -1; });
    }
    for (Batch4Confirm* C : g_b4Confirms) {
        RegisterBatch4Screen(mgr, C->screen, 20, C->gate, C->objIdx, C->synced,
            [C](graph::GraphBuilder& b) { Batch4BuildConfirm(C, b); },
            [C](bool imm) { Batch4SyncConfirm(C, imm); });
    }
    for (Batch4GemMod* M : { &g_b4SpellEnchant, &g_b4SpellDisenchant }) {
        RegisterBatch4Screen(mgr, M->screen, 15, M->gate, M->objIdx, M->synced,
            [M](graph::GraphBuilder& b) { Batch4BuildGemMod(M, b); },
            [M](bool imm) { Batch4SyncGemMod(M, imm); },
            [M]() { M->lastPage = -1; M->lastStage = -1; });
    }
    RegisterBatch4Screen(mgr, g_netherViewScreen, 20, g_netherViewGate, &g_objIdx_netherstoneview,
                         g_netherViewSyncedId, NetherViewBuild, NetherViewSync);
    RegisterBatch4Screen(mgr, g_conversionScreen, 15, g_conversionGate, &g_objIdx_conversion,
                         g_conversionSyncedId, ConversionBuild, ConversionSync);
    RegisterBatch4Screen(mgr, g_transmogScreen, 15, g_transmogGate, &g_objIdx_transmogrify,
                         g_transmogSyncedId, TransmogBuild, TransmogSync,
                         []() { g_transmogLastPage = -1; });
}


// ============================================================
// Batch 5: Endgame — Godforge, Reliquary, Anointments, Guilds (Bounties, Runes, Charm Candle),
// Projects & Arena — Graph A11y kernel ports.
// Verified from Create_0 / Draw_64 / KeyPress_69 / KeyPress_70 of obj_godforge, obj_godforge_choose,
// obj_reliquary, obj_relicmeta, obj_unattune, obj_anointpicker, obj_charmcandle, obj_bounty,
// obj_runepicker, obj_projectlist, obj_draft, obj_arenareplace and obj_banlist (tools/yyc_disasm).
//
// Paged lists use <arr>[(page-1)*itemsperpage + i] for i = 1..itemsonpage (1-based, as in Batch 4).
// Several right-hand panels are built by Draw_64 into instance strings (desc, str2, selstr, spec,
// amber, costtext, final, str) for the SELECTED row only. To read those reliably the Batch 5 sync
// waits one frame after the game's cursor moves before landing focus (so Draw_64 has refreshed
// them), and a row that is no longer selected keeps its last text (so the live watch stays quiet).
// ============================================================

static std::string B5Clean(const std::string& raw) {
    if (raw.empty()) return std::string();
    static char c1[4096], c2[4096];
    CleanTextForSpeech(raw.c_str(), c1, sizeof(c1));
    CleanKeyPlaceholders(c1, c2, sizeof(c2));
    return std::string(c2);
}

static std::string B5Lcz(const char* key, const char* fallback) {
    std::string raw = key ? CallLczRaw(key) : std::string();
    if (raw.empty() && fallback) raw = fallback;
    return B5Clean(raw);
}

static std::string B5Lcz2(const char* key, const char* fallback, const std::string& v1, const std::string& v2) {
    std::string raw = key ? CallLczRaw(key) : std::string();
    if (raw.empty() && fallback) raw = fallback;
    return B5Clean(FormatTemplate2(raw, v1, v2));
}

static std::string B5Lcz1(const char* key, const char* fallback, const std::string& v1) {
    return B5Lcz2(key, fallback, v1, std::string());
}

// Instance variable as speech text: cleaned string, or a formatted number. "" if absent.
static std::string B5InstText(double id, const char* var) {
    if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, var)) return std::string();
    const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, var);
    if (s) return B5Clean(std::string(s));
    return ReadInstanceNumericText(id, var);
}

static std::string B5Num(double v) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.0f", v);
    return FormatRewardNumber(std::string(buf));
}

// Numeric id at a 1-based paged slot of an instance array. 2D rows (grid copies) use column 0.
static bool B5PagedElem(double id, const char* arrName, int page, int perPage, int slot, RValue& out) {
    memset(&out, 0, sizeof(out));
    RValue arr;
    if (!ReadInstanceArray(id, arrName, arr)) return false;
    if (!ReadArrayElement(arr, (page - 1) * perPage + slot, out)) return false;
    if (out.kind == KIND_ARRAY) { RValue row = out; if (!ReadArrayElement(row, 0, out)) return false; }
    return (out.kind & 0x1F) != KIND_UNDEFINED;
}

static int B5PagedId(double id, const char* arrName, int page, int perPage, int slot) {
    RValue el;
    if (!B5PagedElem(id, arrName, page, perPage, slot, el)) return -1;
    int k = el.kind & 0x1F;
    if (k == KIND_STRING || k == KIND_ARRAY) return -1;
    return (int)RValueToDouble(el);
}

static std::string B5GodName(int god) {
    const char* g = GetGodName(god);
    return (g && g[0]) ? std::string(g) : TrFmt(MSTR_GOD_NUM, std::to_string(god));
}

static std::string B5CreatureName(int cid) {
    const char* n = GetCreatureName(cid);
    return (n && n[0]) ? std::string(n) : CreatureDbString(cid, 7);
}

// "Name, Race, Class" for a creature database id.
static std::string B5CreatureLine(int cid) {
    std::string out = B5CreatureName(cid);
    std::string race = CreatureDbString(cid, 11);
    std::string cls  = ReadCreatureClass(cid);
    if (!race.empty()) out += ", " + race;
    if (!cls.empty())  out += ", " + cls;
    return out;
}

static std::string B5TraitText(int cid) {
    std::string tn, td;
    if (!ReadCreatureTrait(cid, tn, td)) return std::string();
    std::string out = std::string(Tr(MSTR_WORD_TRAIT)) + ": " + B5Clean(tn);
    if (!td.empty()) out = EndWithPeriod(out) + " " + td;
    return out;
}

static std::string B5KnowledgeTag(int cid) {
    if (!g_fn_scr_KnowledgeGetRank2) return std::string();
    RValue a; MakeRealRValue(&a, (double)cid);
    int r = (int)CallYYCScriptReal1(g_fn_scr_KnowledgeGetRank2, a, -1.0);
    std::string l = KnowledgeRankLetter(r);
    return l.empty() ? std::string() : TrFmt(MSTR_KNOWLEDGE_RANK, l);
}

// ------------------------------------------------------------
// Shared screen record + settle sync.
// ------------------------------------------------------------
struct B5Screen {
    const char* prefix;
    int*        objIdx;
    int         layer;
    void        (*build)(B5Screen* S, double id, graph::GraphBuilder& b);
    std::string (*nodeFor)(B5Screen* S, double id);   // node the game's cursor is on
    bool        (*yieldFn)();                          // optional: hand over to another screen
    nav::Screen screen;
    Batch3Gate  gate;
    std::string synced, pending;
    int         pendingFrame = 0;
    int         lastPage = -1;
    int         curPage  = 1;
    std::map<std::string, std::string> cache;
    bool        selfIsPopup = false;   // the screen IS the option popup: yield only to obj_message
};

static void B5SyncScreen(B5Screen* S, bool immediate) {
    double id = Batch3Inst(*S->objIdx);
    if (id <= 0 || !S->nodeFor) return;
    std::string nodeId = S->nodeFor(S, id);
    if (nodeId.empty()) return;
    if (immediate) {
        S->pending = nodeId;
        Batch3Sync(S->synced, nodeId, true);
        S->lastPage = S->curPage;
        return;
    }
    if (nodeId != S->pending) { S->pending = nodeId; S->pendingFrame = g_frameCount; return; }
    if (nodeId == S->synced || g_frameCount - S->pendingFrame < 1) return;
    Batch3Sync(S->synced, nodeId, false);
    S->lastPage = S->curPage;
}

// One row. text(true) = full text including the selected-only Draw_64 panel; text(false) = base text.
static void B5AddRow(B5Screen* S, graph::GraphBuilder& b, const std::string& nodeId,
                     std::function<bool()> isSel, std::function<std::string(bool)> text) {
    graph::NodeVtable vt;
    vt.Announcements.push_back(graph::NodeAnnouncement([S, nodeId, isSel, text]() -> std::string {
        if (Batch3Inst(*S->objIdx) <= 0) return std::string();
        if (isSel()) { std::string t = text(true); S->cache[nodeId] = t; return t; }
        auto it = S->cache.find(nodeId);
        return (it != S->cache.end()) ? it->second : text(false);
    }, graph::kind::Label, /*live=*/true));
    b.Add(graph::ControlId::Structural(nodeId), vt);
}

static void B5AddStatic(graph::GraphBuilder& b, const std::string& nodeId, const std::string& text) {
    graph::NodeVtable vt;
    vt.Announcements.push_back(graph::NodeAnnouncement([text]() { return text; }, graph::kind::Label));
    b.Add(graph::ControlId::Structural(nodeId), vt);
}

static std::string B5PageNode(B5Screen* S, const Batch4Page& p) {
    S->curPage = p.page;
    if (p.onPage < 1) return std::string(S->prefix) + "empty";
    return std::string(S->prefix) + std::to_string(p.page) + ":" + std::to_string(p.sel);
}

// Builds rows 1..onPage of a paged list. rowText(id, page, slot, withDetail) -> text without page prefix.
static void B5BuildPaged(B5Screen* S, graph::GraphBuilder& b, double id, const Batch4Page& p,
                         const char* selVar, const char* pageVar, const std::string& emptyText,
                         std::string (*rowText)(B5Screen*, double, const Batch4Page&, int, bool)) {
    std::string pre = S->prefix;
    if (p.onPage < 1) { B5AddStatic(b, pre + "empty", emptyText); return; }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i;
        Batch4Page pp = p;
        std::string nodeId = pre + std::to_string(p.page) + ":" + std::to_string(i);
        int* objIdx = S->objIdx;
        B5AddRow(S, b, nodeId,
            [objIdx, slot, pp, selVar, pageVar]() {
                double cid = Batch3Inst(*objIdx);
                return cid > 0
                    && (int)ReadInstanceReal(g_savedSelf, g_savedOther, cid, selVar, 1.0) == slot
                    && (int)ReadInstanceReal(g_savedSelf, g_savedOther, cid, pageVar, 1.0) == pp.page;
            },
            [S, pp, slot, rowText](bool full) -> std::string {
                double cid = Batch3Inst(*S->objIdx);
                if (cid <= 0) return std::string();
                std::string t = rowText(S, cid, pp, slot, full);
                return FormatPagePrefix(pp.page, pp.pages, pp.page != S->lastPage) + t;
            });
    }
}

// ------------------------------------------------------------
// Godforge (obj_godforge, Layer 15): items[] = god ids sorted by name; self.crit = the Avatar.
// Upgrade text: GodforgeBonusKey(god). Requirements (KeyPress_69): global.summon[c] >= 100 mana and
// 100 Emblems (global.emblems[god]). scr_CritHasGodforge(crit, god) marks purchased upgrades.
// ------------------------------------------------------------
static std::string GodforgeRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    int god = B5PagedId(id, "items", p.page, p.perPage, slot);
    if (god < 0) return std::string();
    std::vector<std::string> tags;
    std::string detail;
    double crit = ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0);
    bool owned = false;
    if (crit > 100000.0 && g_fn_scr_CritHasGodforge) {
        RValue a0, a1; MakeRealRValue(&a0, crit); MakeRealRValue(&a1, (double)god);
        owned = CallYYCScriptReal2(g_fn_scr_CritHasGodforge, a0, a1, 0.0) > 0.0;
    }
    const char* bk = GodforgeBonusKey(god);
    std::string bonus = bk ? B5Lcz(bk, "") : std::string();
    detail = B5Lcz("L_GODFORGE_UPGRADE", "Godforge Upgrade:") + " " + EndWithPeriod(bonus);
    if (owned) {
        detail += " " + B5Lcz("L_GODFORGE_ALREADY", "You've already purchased this upgrade for this creature.");
    } else {
        detail += " " + B5Lcz("L_GODFORGE_REQUIREMENTS", "Requirements") + ":";
        int c = GodforgeManaCreature(god);
        if (c >= 0) {
            double mana = floor(ReadGlobalArrayReal("summon", c, 0.0));
            if (mana > 100) mana = 100;
            if (mana < 0) mana = 0;
            detail += " " + B5Lcz1("L_GODFORGE_MANA", "Mana: {1}%", "100") + TrFmt(MSTR_YOU_HAVE_COMMA, B5Num(mana) + "%");
            if (mana >= 100) detail += ", " + B5Lcz("L_GODFORGE_READY", Tr(MSTR_READY_WORD));
            detail += ".";
        }
        double em = ReadGlobalArrayReal("emblems", god, 0.0);
        detail += " " + B5Lcz2("L_GODFORGE_EMBLEMS", "Emblems of {1}: {2}", B5GodName(god), "100")
                + TrFmt(MSTR_YOU_HAVE_COMMA, B5Num(em)) + ".";
    }
    return FormatB5Row(B5GodName(god), tags, detail);
}

static void GodforgeBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    Batch4Page p = Batch4ItemPage(id);
    double crit = ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0);
    std::string nick = crit > 100000.0 ? Batch4InstString(crit, "nickname") : std::string();
    b.PushContext(EndWithPeriod(B5Lcz1("L_GODFORGE_TITLE", "Choose an upgrade for {1}.", nick)) + " " +
                  B5Lcz("L_GODFORGE_INSTRUCTIONS", "Press {KEYE} to purchase this upgrade."));
    B5BuildPaged(S, b, id, p, "itemSelected", "pageSelected", Tr(MSTR_NO_UPGRADES), GodforgeRow);
    b.PopContext();
}

static std::string GodforgeNode(B5Screen* S, double id) { return B5PageNode(S, Batch4ItemPage(id)); }

// ------------------------------------------------------------
// Reliquary (obj_reliquary, Layer 15): relics[] = relic ids sorted by scr_RelicName; menuSelected;
// global.relic[id] = rank (0 = not unlocked). mode 1 = attune; rpage = Relic Power page (F).
// Draw_64 fills desc (relic text), str2 (rank bonuses) and selstr (E/F hint) for the selected relic.
// While critselecting the game's creature picker runs (obj_creatureselector screen takes over).
// ------------------------------------------------------------
static Batch4Page ReliquaryPage(double id) {
    return Batch4ReadPage(id, "menuSelected", "pageSelected", "itemsperpage", "itemsonpage");
}

static std::string ReliquaryRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    int rid = B5PagedId(id, "relics", p.page, p.perPage, slot);
    if (rid < 0) return std::string();
    RValue a; MakeRealRValue(&a, (double)rid);
    std::string name = CallInvItemScript(g_fn_scr_RelicName, a);
    if (name.empty()) name = TrFmt(MSTR_RELIC_NUM, std::to_string(rid));
    double rank = ReadGlobalArrayReal("relic", rid, 0.0);
    std::vector<std::string> tags;
    tags.push_back(rank <= 0 ? std::string(Tr(MSTR_LOCKED_WORD)) : B5Lcz1("L_RELIQUARY_RANK", "Rank: {1}", B5Num(rank)));
    std::string detail;
    if (full) {
        for (const char* v : { "desc", "str2", "selstr" }) {
            std::string s = B5InstText(id, v);
            if (!s.empty()) detail += (detail.empty() ? "" : " ") + EndWithPeriod(s);
        }
    }
    return FormatB5Row(name, tags, detail);
}

static void ReliquaryBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    Batch4Page p = ReliquaryPage(id);
    int mode = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "mode", 0.0);
    std::string hdr = (mode == 1)
        ? B5Lcz("L_RELIQUARY_ATTUNE", "Choose the Relic you want to attune to one of your creatures.")
        : B5Lcz("L_RELIQUARY_TITLE", "Choose a Relic to unlock or enhance.");
    std::string piety = ReadGlobalNumericText("piety");
    if (!piety.empty()) hdr = EndWithPeriod(hdr) + " " + B5Lcz("L_PIETY", "Piety") + ": " + piety + ".";
    b.PushContext(hdr);
    // Node ids carry rpage so toggling Relic Power pages (F) re-reads the relic.
    int rpage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "rpage", 0.0);
    std::string savedPrefix = S->prefix;
    static std::string s_pre;
    s_pre = savedPrefix + std::to_string(rpage) + ":";
    const char* realPrefix = S->prefix;
    S->prefix = s_pre.c_str();
    B5BuildPaged(S, b, id, p, "menuSelected", "pageSelected",
                 B5Lcz("L_RELIQUARY_NOT_UNLOCKED", "You have not unlocked any Relics yet."), ReliquaryRow);
    S->prefix = realPrefix;
    b.PopContext();
}

static std::string ReliquaryNode(B5Screen* S, double id) {
    int rpage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "rpage", 0.0);
    Batch4Page p = ReliquaryPage(id);
    S->curPage = p.page;
    std::string pre = std::string(S->prefix) + std::to_string(rpage) + ":";
    return (p.onPage < 1) ? pre + "empty" : pre + std::to_string(p.page) + ":" + std::to_string(p.sel);
}

static bool ReliquaryYield() {
    double id = Batch3Inst(g_objIdx_reliquary);
    return id > 0 && ReadInstanceReal(g_savedSelf, g_savedOther, id, "critselecting", 0.0) > 0.0;
}

// ------------------------------------------------------------
// Reliquary Enhancements (obj_relicmeta, Layer 20): 7 rows (menuSelected), names L_RELIQUARY_BONUS1..7,
// ranks global.reliquary_attackdamage/heal/spelldamage/statdown/statup/status/synergy.
// Draw_64 fills costtext + desc for the selected row.
// ------------------------------------------------------------
static const char* const kRelicMetaGlobals[7] = {
    "reliquary_attackdamage", "reliquary_heal", "reliquary_spelldamage", "reliquary_statdown",
    "reliquary_statup", "reliquary_status", "reliquary_synergy",
};
static const char* const kRelicMetaNamesEn[7] = {
    "Attack Damage", "Healing Bonus", "Spell Damage", "Stat Decrease Bonus", "Stat Increase Bonus",
    "Stat Bonus", "Synergy",
};

static void RelicMetaBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string hdr = B5Lcz("L_RELIQUARY_ENHANCEMENT_TITLE", "Choose a Reliquary Enhancement to increase.");
    std::string piety = ReadGlobalNumericText("piety");
    if (!piety.empty()) hdr = EndWithPeriod(hdr) + " " + B5Lcz("L_PIETY", "Piety") + ": " + piety + ".";
    hdr += " " + B5Lcz("L_RELIQUARY_ENHANCE", "Press {KEYE} to increase this Enhancement's rank.");
    b.PushContext(hdr);
    for (int i = 1; i <= 7; i++) {
        int row = i;
        B5AddRow(S, b, std::string(S->prefix) + std::to_string(i),
            [row]() {
                double cid = Batch3Inst(g_objIdx_relicmeta);
                return cid > 0 && (int)ReadInstanceReal(g_savedSelf, g_savedOther, cid, "menuSelected", 1.0) == row;
            },
            [row](bool full) -> std::string {
                double cid = Batch3Inst(g_objIdx_relicmeta);
                if (cid <= 0) return std::string();
                std::string key = "L_RELIQUARY_BONUS" + std::to_string(row);
                std::string name = B5Lcz(key.c_str(), kRelicMetaNamesEn[row - 1]);
                std::vector<std::string> tags;
                tags.push_back(B5Lcz1("L_RELIQUARY_RANK", "Rank: {1}",
                                      B5Num(ReadGlobalReal(kRelicMetaGlobals[row - 1], 0.0))));
                std::string detail;
                if (full) {
                    std::string d = B5InstText(cid, "desc"), c = B5InstText(cid, "costtext");
                    detail = EndWithPeriod(d);
                    if (!c.empty()) detail += (detail.empty() ? "" : " ") + EndWithPeriod(c);
                }
                return FormatB5Row(name, tags, detail);
            });
    }
    b.PopContext();
}

static std::string RelicMetaNode(B5Screen* S, double id) {
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    if (sel < 1) sel = 1;
    if (sel > 7) sel = 7;
    return std::string(S->prefix) + std::to_string(sel);
}

// ------------------------------------------------------------
// Anointment picker (obj_anointpicker, Layer 15): perks[] = anointment ids (menuSelected/pageSelected),
// name = global.rdb[id][0]; Draw_64 builds selstr / final (description with values) for the selection.
// ------------------------------------------------------------
static std::string AnointName(int aid) {
    RValue rdb, row, el;
    if (aid < 0 || !ReadGlobalArrayRv("rdb", rdb) || !ReadArrayElement(rdb, aid, row) || row.kind != KIND_ARRAY)
        return std::string();
    if (!ReadArrayElement(row, 0, el) || (el.kind & 0x1F) != KIND_STRING) return std::string();
    const char* s = RValueToString(el);
    return s ? B5Clean(std::string(s)) : std::string();
}

static std::string AnointRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    int aid = B5PagedId(id, "perks", p.page, p.perPage, slot);
    std::string name = AnointName(aid);
    std::string detail;
    if (full) {
        std::string sel = B5InstText(id, "selstr");
        std::string fin = B5InstText(id, "final");
        if (fin.empty()) fin = B5InstText(id, "desc");
        if (name.empty()) name = sel;
        else if (!sel.empty() && sel != name) detail = EndWithPeriod(StripLeadingName(sel, name));
        if (!fin.empty() && fin != sel && fin != name)
            detail += (detail.empty() ? "" : " ") + EndWithPeriod(fin);
    }
    if (name.empty()) name = TrFmt(MSTR_ANOINTMENT_NUM, std::to_string(slot));
    return FormatB5Row(name, {}, detail);
}

static void AnointBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    Batch4Page p = ReliquaryPage(id);
    b.PushContext(B5Lcz("L_ANOINTMENT_CLAIM", "Choose an Anointment to claim."));
    B5BuildPaged(S, b, id, p, "menuSelected", "pageSelected", Tr(MSTR_NO_ANOINTMENTS), AnointRow);
    b.PopContext();
}

static std::string AnointNode(B5Screen* S, double id) { return B5PageNode(S, ReliquaryPage(id)); }

// ------------------------------------------------------------
// Divination Candle (obj_charmcandle, Layer 15): list[] = creature ids (itemSelected/pageSelected),
// header L_CHARMCANDLE_TITLE {cost} + self.sortname (F) + owned Power. Rows mirror Draw_64:
// knowledge rank (scr_KnowledgeGetRank2), card owned (inv_CardOwned), name, race, class, trait.
// ------------------------------------------------------------
static std::string CharmRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    int cid = B5PagedId(id, "list", p.page, p.perPage, slot);
    if (cid < 0) return std::string();
    std::vector<std::string> tags;
    tags.push_back(B5KnowledgeTag(cid));
    if (g_fn_inv_CardOwned) {
        RValue a; MakeRealRValue(&a, (double)cid);
        if (CallYYCScriptReal1(g_fn_inv_CardOwned, a, 0.0) > 0.0) tags.push_back(Tr(MSTR_CARD_OWNED));
    }
    return FormatB5Row(B5CreatureLine(cid), tags, B5TraitText(cid));
}

static void CharmBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    Batch4Page p = Batch4ItemPage(id);
    std::string hdr = B5Lcz1("L_CHARMCANDLE_TITLE", "Select the type of creature you want to attract. Cost: {1}",
                             ReadInstanceNumericText(id, "cost") + " " + std::string(Tr(MSTR_RES_POWER)));
    hdr = FormatSortedListHeader(EndWithPeriod(hdr), Batch4SortName(id));
    std::string pw = ReadGlobalNumericText("ppower");
    if (!pw.empty()) hdr += " " + TrFmt(MSTR_YOU_HAVE_RES_S, pw, Tr(MSTR_RES_POWER));
    b.PushContext(hdr);
    B5BuildPaged(S, b, id, p, "itemSelected", "pageSelected", Tr(MSTR_NO_CRITS_AVAIL), CharmRow);
    b.PopContext();
}

static std::string CharmNode(B5Screen* S, double id) { return B5PageNode(S, Batch4ItemPage(id)); }

// ------------------------------------------------------------
// False God Bounties (obj_bounty, Layer 15): items[] = False God ids (itemSelected/pageSelected),
// name scr_FalseGodName(id, 1), lore scr_FalseGodLore(id); Draw_64 fills spec (reward specializations)
// and amber (cost + owned) for the selection.
// ------------------------------------------------------------
static std::string BountyRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    int fg = B5PagedId(id, "items", p.page, p.perPage, slot);
    if (fg < 0) return std::string();
    RValue a0, a1; MakeRealRValue(&a0, (double)fg); MakeRealRValue(&a1, 1.0);
    std::string name = CallYYCScriptString2(g_fn_scr_FalseGodName, a0, a1);
    if (name.empty()) name = TrFmt(MSTR_FALSE_GOD_NUM, std::to_string(fg));
    std::string detail;
    if (full) {
        std::string lore = CallInvItemScript(g_fn_scr_FalseGodLore, a0);
        if (!lore.empty()) detail = EndWithPeriod(lore);
        std::string spec = B5InstText(id, "spec");
        if (!spec.empty())
            detail += (detail.empty() ? "" : " ") + B5Lcz("L_BOUNTY_REWARDS",
                "Defeating this False God can grant you Anointments from the following specializations:") +
                " " + EndWithPeriod(spec);
        std::string amber = B5InstText(id, "amber");
        if (!amber.empty())
            detail += (detail.empty() ? "" : " ") + B5Lcz("L_BOUNTY_COST", "Bounty Cost") + ": " + EndWithPeriod(amber);
    }
    return FormatB5Row(name, {}, detail);
}

static void BountyBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    Batch4Page p = Batch4ItemPage(id);
    b.PushContext(B5Lcz("L_BOUNTY_TITLE", "Choose the False God you want to hunt."));
    B5BuildPaged(S, b, id, p, "itemSelected", "pageSelected", Tr(MSTR_NO_FALSE_GODS), BountyRow);
    b.PopContext();
}

static std::string BountyNode(B5Screen* S, double id) { return B5PageNode(S, Batch4ItemPage(id)); }

// ------------------------------------------------------------
// Rune picker (obj_runepicker, Layer 15): state 1 = choose one of rune[1..3] (menuSelected),
// F toggles state to the current-runes view (global.bossrunes_props: [0] = count, [1..n] = rune ids).
// ------------------------------------------------------------
static std::string RuneName(int rid) {
    RValue a0, a1; MakeRealRValue(&a0, (double)rid); MakeRealRValue(&a1, 0.0);
    std::string n = CallYYCScriptString2(g_fn_scr_RuneName, a0, a1);
    return n.empty() ? TrFmt(MSTR_RUNE_NUM, std::to_string(rid)) : n;
}

static double RuneBonus(int rid) {
    RValue a0, a1; MakeRealRValue(&a0, (double)rid); MakeRealRValue(&a1, 0.0);
    return CallYYCScriptReal2(g_fn_scr_RuneBonusRep, a0, a1, 0.0);
}

static std::string RuneCurrentText() {
    int cnt = (int)ReadGlobalArrayReal("bossrunes_props", 0, 0.0);
    std::string list;
    double total = 0;
    for (int r = 1; r <= cnt && r <= 40; r++) {
        int rid = (int)ReadGlobalArrayReal("bossrunes_props", r, -1.0);
        if (rid < 0) continue;
        double bon = RuneBonus(rid);
        total += bon;
        list += " " + EndWithPeriod(RuneName(rid) + " " + B5Lcz1("L_RUNE_BONUS", "(Bonus: {1}%)", B5Num(bon)));
    }
    if (list.empty()) return B5Lcz("L_RUNE_NONE", "You haven't found any Runes yet. Defeat enemies in this Realm to find Runes!");
    return EndWithPeriod(B5Lcz1("L_RUNE_CURRENT", "Your current Runes can be found below. Total Bonus: {1}%", B5Num(total))) + list;
}

static void RuneBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "state", 1.0);
    std::string pre = S->prefix;
    if (state != 1) {
        b.PushContext(Tr(MSTR_HINT_F_BACK));
        B5AddRow(S, b, pre + "cur", []() { return false; }, [](bool) { return RuneCurrentText(); });
        b.PopContext();
        return;
    }
    b.PushContext(B5Lcz("L_RUNE_CHOOSE", "Choose a Rune.") + " " + std::string(Tr(MSTR_HINT_F_RUNES)));
    RValue arr;
    bool have = ReadInstanceArray(id, "rune", arr);
    int added = 0;
    for (int g = 1; g <= 3 && have; g++) {
        RValue el;
        if (!ReadArrayElement(arr, g, el) || (el.kind & 0x1F) == KIND_UNDEFINED) continue;
        int rid = (int)RValueToDouble(el);
        if (rid < 0) continue;
        std::string t = EndWithPeriod(RuneName(rid)) + " " +
                        EndWithPeriod(B5Lcz1("L_RUNE_REWARDS", "+{1}% Rewards", B5Num(RuneBonus(rid))));
        B5AddStatic(b, pre + std::to_string(g), t);
        added++;
    }
    if (!added) B5AddStatic(b, pre + "1", Tr(MSTR_NO_RUNES_CHOOSE));
    b.PopContext();
}

static std::string RuneNode(B5Screen* S, double id) {
    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "state", 1.0);
    if (state != 1) return std::string(S->prefix) + "cur";
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    return std::string(S->prefix) + std::to_string(sel < 1 ? 1 : sel);
}

// ------------------------------------------------------------
// Projects (obj_projectlist, Layer 15).
// state 0: projs[] = project ids (menuSelected/pageSelected); name scr_ProjectGetName(pid, -1);
//   Draw_64 fills str (name, type, start cost); required items global.proj[pid][2..7] x [8..13];
//   creature parts / arcane dust via scr_ProjectRequiredParts/Dust; description global.proj[pid][1].
// state 1: mission target list m[] (mselected/mpage) for mission 0 Hunt / 1 Assassination (creature ids),
//   2 Pilgrimage (god ids), 3 Training (stat label strings).
// ------------------------------------------------------------
static std::string ProjectRequirements(int pid) {
    std::string out;
    RValue projTbl, row;
    if (ReadGlobalArrayRv("proj", projTbl) && ReadArrayElement(projTbl, pid, row) && row.kind == KIND_ARRAY) {
        std::string req;
        for (int k = 0; k < 6; k++) {
            RValue idEl, needEl;
            if (!ReadArrayElement(row, 2 + k, idEl)) continue;
            int itemId = (int)RValueToDouble(idEl);
            if (itemId <= 0) continue;
            int need = ReadArrayElement(row, 8 + k, needEl) ? (int)RValueToDouble(needEl) : 0;
            RValue itRv; MakeRealRValue(&itRv, (double)itemId);
            std::string nm = CallInvItemScript(g_fn_scr_ProjectItemName, itRv);
            if (nm.empty()) nm = TrFmt(MSTR_ITEM_NUM, std::to_string(itemId));
            req += (req.empty() ? "" : ", ") + nm + " (" + std::to_string(need) + ")";
        }
        RValue pidRv; MakeRealRValue(&pidRv, (double)pid);
        int parts = (int)CallYYCScriptReal1(g_fn_scr_ProjectRequiredParts, pidRv, 0.0);
        if (parts > 0) req += (req.empty() ? "" : ", ") + B5Lcz("L_MENU_PROJECTS_CREATUREPARTS", "Creature Parts") +
                              " (" + std::to_string(parts) + ")";
        int dust = (int)CallYYCScriptReal1(g_fn_scr_ProjectRequiredDust, pidRv, 0.0);
        if (dust > 0) req += (req.empty() ? "" : ", ") + B5Lcz("L_MENU_PROJECTS_ARCANEDUST", "Arcane Dust") +
                             " (" + std::to_string(dust) + ")";
        if (!req.empty()) out = B5Lcz("L_MENU_PROJECTS_REQUIRED_ITEMS", "Required Items") + ": " + req + ".";
        RValue dEl;
        if (ReadArrayElement(row, 1, dEl) && (dEl.kind & 0x1F) == KIND_STRING) {
            const char* s = RValueToString(dEl);
            std::string d = s ? B5Clean(std::string(s)) : std::string();
            if (!d.empty()) out += (out.empty() ? "" : " ") + B5Lcz("L_PROJECTS_DESCRIPTION", "Description") + ": " + EndWithPeriod(d);
        }
    }
    return out;
}

static std::string ProjectRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    int pid = B5PagedId(id, "projs", p.page, p.perPage, slot);
    if (pid < 0) return std::string();
    RValue a0, a1; MakeRealRValue(&a0, (double)pid); MakeRealRValue(&a1, -1.0);
    std::string name = CallYYCScriptString2(g_fn_scr_ProjectGetName, a0, a1);
    if (name.empty()) name = TrFmt(MSTR_PROJECT_NUM, std::to_string(pid));
    std::string detail;
    if (full) {
        std::string str = StripLeadingName(B5InstText(id, "str"), name);
        if (!str.empty()) detail = EndWithPeriod(str);
        std::string req = ProjectRequirements(pid);
        if (!req.empty()) detail += (detail.empty() ? "" : " ") + req;
    }
    return FormatB5Row(name, {}, detail);
}

static Batch4Page ProjectMissionPage(double id) {
    return Batch4ReadPage(id, "mselected", "mpage", "itemsperpage", "itemsonpage");
}

static std::string ProjectMissionRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    int mission = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "mission", 0.0);
    RValue el;
    if (!B5PagedElem(id, "m", p.page, p.perPage, slot, el)) return std::string();
    if ((el.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(el);
        return s ? B5Clean(std::string(s)) : std::string();
    }
    int v = (int)RValueToDouble(el);
    if (mission == 2) return B5GodName(v);
    std::vector<std::string> tags;
    std::string detail;
    if (mission == 0) tags.push_back(B5KnowledgeTag(v));
    if (mission == 1) detail = B5TraitText(v);
    return FormatB5Row(B5CreatureLine(v), tags, detail);
}

static void ProjectBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "state", 0.0);
    static std::string s_pre;
    const char* realPrefix = S->prefix;
    s_pre = std::string(realPrefix) + (state == 0 ? "p:" : "m:");
    S->prefix = s_pre.c_str();
    if (state == 0) {
        int maxN = (int)CallYYCScriptReal0(g_fn_scr_ProjectMaxAmount, 0.0);
        int cur  = (int)ReadGlobalArrayReal("projects", 0, 0.0);
        int left = maxN - cur; if (left < 0) left = 0;
        b.PushContext(B5Lcz1("L_PROJECTS_CHOOSE", "Choose a Project to start. You can take on {1} more Project(s).",
                             std::to_string(left)));
        B5BuildPaged(S, b, id, ReliquaryPage(id), "menuSelected", "pageSelected",
                     B5Lcz("L_PROJECTS_NONE", "There are no Projects available for you to take on right now."), ProjectRow);
    } else {
        int mission = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "mission", 0.0);
        const char* tk = ProjectMissionTitleKey(mission);
        std::string hdr = tk ? B5Lcz(tk, Tr(MSTR_CHOOSE_TARGET)) : std::string(Tr(MSTR_CHOOSE_TARGET));
        b.PushContext(FormatSortedListHeader(hdr, Batch4SortName(id)));
        B5BuildPaged(S, b, id, ProjectMissionPage(id), "mselected", "mpage", Tr(MSTR_NO_TARGETS), ProjectMissionRow);
    }
    b.PopContext();
    S->prefix = realPrefix;
}

static std::string ProjectNode(B5Screen* S, double id) {
    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "state", 0.0);
    Batch4Page p = (state == 0) ? ReliquaryPage(id) : ProjectMissionPage(id);
    S->curPage = p.page;
    std::string pre = std::string(S->prefix) + (state == 0 ? "p:" : "m:");
    return (p.onPage < 1) ? pre + "empty" : pre + std::to_string(p.page) + ":" + std::to_string(p.sel);
}

// ------------------------------------------------------------
// Arena draft (obj_draft) & replacement (obj_arenareplace), Layer 15: three offers (critSelected 1..3),
// creature = pool[pool_index][k], spell = offer_spid<k> (array indexed by pool_index, or a scalar).
// ------------------------------------------------------------
static std::string ArenaOfferText(int* objIdx, int k) {
    double id = Batch3Inst(*objIdx);
    if (id <= 0) return std::string();
    int pi = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pool_index", 0.0);
    RValue pool, row, el;
    int cid = -1;
    if (ReadInstanceArray(id, "pool", pool) && ReadArrayElement(pool, pi, row)) {
        if (row.kind == KIND_ARRAY) { if (ReadArrayElement(row, k, el)) cid = (int)RValueToDouble(el); }
        else cid = (int)RValueToDouble(row);
    }
    if (cid < 0) return TrFmt(MSTR_CHOICE_NUM, std::to_string(k)) + ".";
    std::string detail = B5TraitText(cid);
    std::string var = "offer_spid" + std::to_string(k);
    int spid = -1;
    RValue sp;
    if (ReadInstanceArray(id, var.c_str(), sp)) {
        RValue se; if (ReadArrayElement(sp, pi, se)) spid = (int)RValueToDouble(se);
    } else if (InstanceVarExists(g_savedSelf, g_savedOther, id, var.c_str())) {
        spid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, var.c_str(), -1.0);
    }
    std::string sn = (spid >= 0) ? ReadSpellName(spid) : std::string();
    if (!sn.empty()) detail = EndWithPeriod(detail) + (detail.empty() ? "" : " ") + TrFmt(MSTR_SPELL_COLON, sn);
    return TrFmt(MSTR_CHOICE_NUM, std::to_string(k)) + ": " + FormatB5Row(B5CreatureLine(cid), {}, detail);
}

static void ArenaBuildCommon(B5Screen* S, double id, graph::GraphBuilder& b, const std::string& hdr) {
    b.PushContext(hdr);
    for (int k = 1; k <= 3; k++) {
        int kk = k; int* objIdx = S->objIdx;
        B5AddRow(S, b, std::string(S->prefix) + std::to_string(k), []() { return false; },
                 [objIdx, kk](bool) { return ArenaOfferText(objIdx, kk); });
    }
    b.PopContext();
    (void)id;
}

static void DraftBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string hdr = B5Lcz2("L_ARENA_DRAFT_CHOOSE",
        "Choose creature #{1}. Press {KEYF} to toggle display, or {KEYQ} to mulligan ({2} left).",
        B5InstText(id, "place"), B5InstText(id, "mulligan"));
    ArenaBuildCommon(S, id, b, hdr);
}

static void ArenaReplaceBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string hdr = TrFmt(MSTR_CHOOSE_N_CRIT_F, B5InstText(id, "place"));
    std::string mt = B5InstText(id, "mulligan_text");
    hdr = EndWithPeriod(hdr + (mt.empty() ? std::string() : mt));
    ArenaBuildCommon(S, id, b, hdr);
}

static std::string ArenaNode(B5Screen* S, double id) {
    int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "critSelected", 1.0);
    if (sel < 1) sel = 1;
    if (sel > 3) sel = 3;
    return std::string(S->prefix) + std::to_string(sel);
}

// ------------------------------------------------------------
// Tavern Brawl ban list (obj_banlist, Layer 20): Draw_64 leaves the full list in self.str;
// the weekly rule from scr_TavernRuleDescription(global.tavernrule).
// ------------------------------------------------------------
static void BanListBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    (void)id;
    b.PushContext(Tr(MSTR_TAVERN_BRAWL_HDR));
    B5AddRow(S, b, std::string(S->prefix) + "1", []() { return true; }, [](bool) -> std::string {
        double bid = Batch3Inst(g_objIdx_banlist);
        if (bid <= 0) return std::string();
        std::string out = EndWithPeriod(B5InstText(bid, "str"));
        if (g_fn_scr_TavernRuleDescription && GlobalExists("tavernrule")) {
            RValue a; MakeRealRValue(&a, ReadGlobalReal("tavernrule", 0.0));
            std::string rule = CallInvItemScript(g_fn_scr_TavernRuleDescription, a);
            if (!rule.empty()) out += " " + TrFmt(MSTR_THIS_WEEK_RULE, EndWithPeriod(rule));
        }
        return out + " " + TrFmt(MSTR_HINT_PRESS_TO_CLS, KeyNameE());
    });
    b.PopContext();
}

static std::string BanListNode(B5Screen* S, double) { return std::string(S->prefix) + "1"; }

// ------------------------------------------------------------
// Screen table + registration.
// ------------------------------------------------------------
static B5Screen g_b5Godforge    = { "gforge:", &g_objIdx_godforge,     15, GodforgeBuild,     GodforgeNode,  nullptr };
static B5Screen g_b5Reliquary   = { "reliq:",  &g_objIdx_reliquary,    15, ReliquaryBuild,    ReliquaryNode, ReliquaryYield };
static B5Screen g_b5RelicMeta   = { "rmeta:",  &g_objIdx_relicmeta,    20, RelicMetaBuild,    RelicMetaNode, nullptr };
static B5Screen g_b5Anoint      = { "anoint:", &g_objIdx_anointpicker, 15, AnointBuild,       AnointNode,    nullptr };
static B5Screen g_b5Charm       = { "charm:",  &g_objIdx_charmcandle,  15, CharmBuild,        CharmNode,     nullptr };
static B5Screen g_b5Bounty      = { "bounty:", &g_objIdx_bounty,       15, BountyBuild,       BountyNode,    nullptr };
static B5Screen g_b5Rune        = { "rune:",   &g_objIdx_runepicker,   15, RuneBuild,         RuneNode,      nullptr };
static B5Screen g_b5Projects    = { "proj:",   &g_objIdx_projectlist,  15, ProjectBuild,      ProjectNode,   nullptr };
static B5Screen g_b5Draft       = { "draft:",  &g_objIdx_draft,        15, DraftBuild,        ArenaNode,     nullptr };
static B5Screen g_b5ArenaRepl   = { "arepl:",  &g_objIdx_arenareplace, 15, ArenaReplaceBuild, ArenaNode,     nullptr };
static B5Screen g_b5BanList     = { "ban:",    &g_objIdx_banlist,      20, BanListBuild,      BanListNode,   nullptr };

static B5Screen* const g_b5Screens[] = {
    &g_b5Godforge, &g_b5Reliquary, &g_b5RelicMeta, &g_b5Anoint, &g_b5Charm, &g_b5Bounty,
    &g_b5Rune, &g_b5Projects, &g_b5Draft, &g_b5ArenaRepl, &g_b5BanList,
};

// Prompt for the shared creature picker while a Batch 5 screen drives it (see CreatureSelectorBuild).
static std::string Batch5CreatureSelectPrompt() {
    if (Batch3Inst(g_objIdx_godforge_choose) > 0)
        return B5Lcz("L_GODFORGE_CHOOSE", "Choose the Avatar you'd like to Godforge.");
    if (Batch3Inst(g_objIdx_unattune) > 0)
        return B5Lcz("L_UNATTUNE_CHOOSE", "Choose the creature whose relic you'd like to remove.");
    if (ReliquaryYield()) return Tr(MSTR_CHOOSE_RELIC_CRIT);
    if (Batch3Inst(g_objIdx_doskin) > 0)
        return B5Lcz("L_SKIN_CHOOSE_CREATURE", "Select the creature you want to apply this skin to.");
    if (Batch3Inst(g_objIdx_unskin) > 0)
        return B5Lcz("L_UNSKIN_CHOOSE", "Choose the creature whose skin you'd like to remove.");
    if (Batch3Inst(g_objIdx_accessory_choose) > 0)
        return B5Lcz("L_ACCESSORY_CHOOSE", "Choose the creature whose Accessories you want to modify.");
    return std::string();
}

static bool Batch5ScreenOwns(int objIdx) {
    if (objIdx < 0) return false;
    for (B5Screen* S : g_b5Screens) if (objIdx == *S->objIdx && Batch3Inst(objIdx) > 0) return true;
    if ((objIdx == g_objIdx_godforge_choose || objIdx == g_objIdx_unattune) && Batch3Inst(objIdx) > 0) return true;
    return false;
}

static void RegisterB5Screen(nav::ScreenManager& mgr, B5Screen* S) {
    nav::Screen& scr = S->screen;
    scr.ScreenName = "";
    scr.Layer      = S->layer;
    scr.LiveWatch  = true;
    scr.IsActive = [S]() -> bool {
        double id = Batch3Inst(*S->objIdx);
        if (id <= 0) { S->gate.openInst = -1; return false; }
        if (S->selfIsPopup) {
            if (g_messageObjIndex >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_messageObjIndex) > 0) return false;
        } else if (ModalPopupAlive()) return false;
        if (InputWidgetAlive()) return false;
        if (S->yieldFn && S->yieldFn()) return false;
        return S->gate.Ready(id);
    };
    scr.Build = [S](graph::GraphBuilder& b) {
        double id = Batch3Inst(*S->objIdx);
        if (id > 0) S->build(S, id, b);
    };
    scr.OnPush   = [S]() { S->synced.clear(); S->pending.clear(); S->cache.clear(); S->lastPage = -1; };
    scr.OnFocus  = [S]() { S->synced.clear(); S->cache.clear(); B5SyncScreen(S, true); };
    scr.OnUpdate = [S]() { B5SyncScreen(S, false); };
    mgr.Register(&scr);
}

static void RegisterBatch5Screens(nav::ScreenManager& mgr) {
    for (B5Screen* S : g_b5Screens) RegisterB5Screen(mgr, S);
}

// ============================================================
// Batch 6: Macros, Item Sets, Hotkeys, Ironman / Menagerie Duel / Battle Effect toggles & Quest Log
// â€” Graph A11y kernel ports. Verified from Create_0 / Draw_64 / KeyPress_* / Step_0 of obj_macroeditor,
// obj_macroassign, obj_mdmenu, obj_itemgroups, obj_itemconfirmuse, obj_itemsetcontext,
// obj_disableeffects, obj_hkmenu, obj_immenu and obj_questlog (tools/yyc_disasm, output in b6/).
// All screens reuse the Batch 5 screen record (B5Screen) and its one-frame settle sync.
//
// Option lists (items[], menuText[], menuText2[], macro picker lists p1..p333, macrolines) are read by
// their raw array index, and the cursor variable is compared to the same index, so 0- and 1-based
// arrays both work. Macros live in global.macro[i] (lines joined by ';') and global.macro_name[i];
// scr_MacroGetEnglishLine(line) gives the readable text of one line.
// ============================================================

static bool B6GlobalElem(const char* name, int idx, RValue& out) {
    memset(&out, 0, sizeof(out));
    RValue arr;
    if (idx < 0 || !ReadGlobalArrayRv(name, arr)) return false;
    if (!ReadArrayElement(arr, idx, out)) return false;
    return (out.kind & 0x1F) != KIND_UNDEFINED;
}

static std::string B6GlobalString(const char* name, int idx) {
    RValue el;
    if (!B6GlobalElem(name, idx, el) || (el.kind & 0x1F) != KIND_STRING) return std::string();
    const char* s = RValueToString(el);
    return s ? std::string(s) : std::string();
}

// Display text of one list element: a string, or the first non-code string of a row array.
static std::string B6ElemText(const RValue& el, int depth = 0) {
    int k = el.kind & 0x1F;
    if (k == KIND_STRING) {
        const char* s = RValueToString(el);
        if (!s || !s[0] || IsMacroCodeString(s)) return std::string();
        return B5Clean(std::string(s));
    }
    if (k == KIND_ARRAY && depth == 0) {
        int n = GetArrayLength(el, 8);
        for (int j = 0; j < n; j++) {
            RValue sub;
            if (!ReadArrayElement(el, j, sub)) break;
            std::string t = B6ElemText(sub, 1);
            if (!t.empty()) return t;
        }
    }
    return std::string();
}

static std::string B6InstArrayText(double id, const char* arrName, int idx) {
    RValue arr, el;
    if (id <= 0 || !ReadInstanceArray(id, arrName, arr)) return std::string();
    if (!ReadArrayElement(arr, idx, el)) return std::string();
    return B6ElemText(el);
}

static int B6InstArrayLen(double id, const char* arrName, int maxLen = 200) {
    RValue arr;
    if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, arrName)) return 0;
    if (!ReadInstanceArray(id, arrName, arr)) return 0;
    return GetArrayLength(arr, maxLen);
}

// Localized label for matching items[] rows to their setting (refreshed every 5 seconds, so the
// per-frame Build does not call lcz for every row x every key).
static std::string B6LczLabel(const char* key) {
    static std::map<std::string, std::pair<std::string, int>> cache;
    static int s_lastLang = -1;
    if (s_lastLang != GetModLanguageIndex()) {
        cache.clear();
        s_lastLang = GetModLanguageIndex();
    }
    auto it = cache.find(key);
    if (it != cache.end() && g_frameCount - it->second.second < 300 && g_frameCount >= it->second.second)
        return it->second.first;
    std::string t = B5Lcz(key, "");
    cache[key] = std::make_pair(t, g_frameCount);
    return t;
}

static int B6InstInt(double id, const char* var, int def) {
    return (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, var, (double)def);
}

static std::string B6EnabledWord(bool on, const char* onKey, const char* offKey) {
    return on ? B5Lcz(onKey, Tr(MSTR_WORD_ENABLED)) : B5Lcz(offKey, Tr(MSTR_WORD_DISABLED));
}

// Rows for every non-empty text element of an instance array. Node ids: <prefix><tag>:<index>.
// rowFn(idx, text, full) may extend the row text; full = the row is the game's selection.
static void B6BuildArrayRows(B5Screen* S, graph::GraphBuilder& b, double id, const char* arrName,
                             const std::string& tag, const char* selVar,
                             std::function<std::string(int, const std::string&, bool)> rowFn = nullptr) {
    int len = B6InstArrayLen(id, arrName);
    int* objIdx = S->objIdx;
    for (int i = 0; i < len; i++) {
        std::string label = B6InstArrayText(id, arrName, i);
        if (label.empty()) continue;
        std::string nodeId = std::string(S->prefix) + tag + ":" + std::to_string(i);
        B5AddRow(S, b, nodeId,
            [objIdx, selVar, i]() {
                double cid = Batch3Inst(*objIdx);
                return cid > 0 && B6InstInt(cid, selVar, -999) == i;
            },
            [objIdx, arrName, i, rowFn](bool full) -> std::string {
                double cid = Batch3Inst(*objIdx);
                if (cid <= 0) return std::string();
                std::string t = B6InstArrayText(cid, arrName, i);
                return rowFn ? rowFn(i, t, full) : EndWithPeriod(t);
            });
    }
    if (len < 1) B5AddStatic(b, std::string(S->prefix) + tag + ":empty", Tr(MSTR_NO_OPTIONS));
}

static std::string B6ArrayNode(B5Screen* S, double id, const char* arrName, const std::string& tag,
                               const char* selVar) {
    int sel = B6InstInt(id, selVar, 0);
    if (B6InstArrayLen(id, arrName) < 1) return std::string(S->prefix) + tag + ":empty";
    return std::string(S->prefix) + tag + ":" + std::to_string(sel);
}

// Toggle-style row: label (static) + value (live, re-spoken alone when Left/Right changes it).
static void B6AddValueRow(graph::GraphBuilder& b, const std::string& nodeId, const std::string& label,
                          std::function<std::string()> value) {
    graph::NodeVtable vt;
    vt.Announcements.push_back(graph::NodeAnnouncement::Fixed(label, graph::kind::Label));
    vt.Announcements.push_back(graph::NodeAnnouncement(value, graph::kind::Value, /*live=*/true));
    b.Add(graph::ControlId::Structural(nodeId), vt);
}

// Settings list: items[] labels, each mapped to a value by matching its text to an lcz key.
struct B6Setting { const char* key; std::function<std::string()> value; };

static void B6BuildSettings(B5Screen* S, graph::GraphBuilder& b, double id,
                            const std::vector<B6Setting>& settings) {
    int len = B6InstArrayLen(id, "items", 64);
    int ordinal = 0;
    for (int i = 0; i < len; i++) {
        std::string label = B6InstArrayText(id, "items", i);
        if (label.empty()) continue;
        std::function<std::string()> value;
        for (const B6Setting& st : settings)
            if (B6LczLabel(st.key) == label) { value = st.value; break; }
        if (!value && ordinal < (int)settings.size()) value = settings[ordinal].value;
        ordinal++;
        std::string nodeId = std::string(S->prefix) + "it:" + std::to_string(i);
        B6AddValueRow(b, nodeId, label, value ? value : []() { return std::string(); });
    }
    if (len < 1) B5AddStatic(b, std::string(S->prefix) + "it:empty", Tr(MSTR_NO_OPTIONS));
}

static std::string B6ItemsNode(B5Screen* S, double id) {
    return B6ArrayNode(S, id, "items", "it", "menuSelected");
}

// ------------------------------------------------------------
// Quest Log (obj_questlog, Layer 15). self.filter = "Current Quests" / "Completed Quests";
// self.quests = the filtered quest instances; rows (pageSelected-1)*questsperpage + i, cursor
// menuSelected, questsonpage set by Draw_64. Draw_64 leaves the selected quest's full text (type,
// description, item progress, abandon / repeat notes) in self.str. E toggles tracking
// (quest.qid in global.quests_tracked) for current quests.
// ------------------------------------------------------------
static bool QuestLogShowsCompleted(double id) {
    const char* f = InstanceVarExists(g_savedSelf, g_savedOther, id, "filter")
        ? ReadInstanceString(g_savedSelf, g_savedOther, id, "filter") : nullptr;
    return f && strcmp(f, "Completed Quests") == 0;
}

static bool QuestIsTracked(double quest) {
    if (quest <= 100000.0) return false;
    double qid = ReadInstanceReal(g_savedSelf, g_savedOther, quest, "qid", -12345.0);
    RValue arr;
    if (qid == -12345.0 || !ReadGlobalArrayRv("quests_tracked", arr)) return false;
    int n = GetArrayLength(arr, 32);
    for (int i = 0; i < n; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el)) break;
        int k = el.kind & 0x1F;
        if ((k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64) && RValueToDouble(el) == qid) return true;
    }
    return false;
}

static double QuestAt(double id, const Batch4Page& p, int slot) {
    return ReadPagedItemRef(id, "quests", p.page, p.perPage, slot);
}

static void QuestLogBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    Batch4Page p = Batch4ReadPage(id, "menuSelected", "pageSelected", "questsperpage", "questsonpage");
    bool completed = QuestLogShowsCompleted(id);
    std::string title = B5InstText(id, "filter");
    if (title.empty() || title == "Completed Quests" || title == "Current Quests")
        title = completed ? std::string(Tr(MSTR_COMPLETED_QUESTS)) : std::string(Tr(MSTR_CURRENT_QUESTS));
    std::string hdr = EndWithPeriod(title);
    if (!completed) hdr += " " + TrFmt(MSTR_HINT_TRACK_QUEST, KeyNameE());
    b.PushContext(hdr);
    std::string pre = S->prefix;
    if (p.onPage < 1) {
        B5AddStatic(b, pre + "empty", completed ? Tr(MSTR_NO_DONE_QUESTS) : Tr(MSTR_NO_QUESTS));
        b.PopContext();
        return;
    }
    for (int i = 1; i <= p.onPage; i++) {
        int slot = i;
        Batch4Page pp = p;
        std::string nodeId = pre + std::to_string(p.page) + ":" + std::to_string(i);
        auto isSel = [slot, pp]() {
            double cid = Batch3Inst(g_objIdx_questlog);
            return cid > 0 && B6InstInt(cid, "menuSelected", 1) == slot && B6InstInt(cid, "pageSelected", 1) == pp.page;
        };
        graph::NodeVtable vt;
        // Name + full text (static once landed; the settle sync waits for Draw_64's self.str).
        vt.Announcements.push_back(graph::NodeAnnouncement([S, slot, pp]() -> std::string {
            double cid = Batch3Inst(g_objIdx_questlog);
            if (cid <= 0) return std::string();
            double q = QuestAt(cid, pp, slot);
            std::string name = q > 0 ? Batch4InstString(q, "name") : std::string();
            if (name.empty()) name = Tr(MSTR_QUEST_WORD);
            return FormatPagePrefix(pp.page, pp.pages, pp.page != S->lastPage) + EndWithPeriod(name);
        }, graph::kind::Label));
        // Tracking state: live, so pressing E speaks just "tracked" / "not tracked".
        if (!completed) {
            vt.Announcements.push_back(graph::NodeAnnouncement([slot, pp]() -> std::string {
                double cid = Batch3Inst(g_objIdx_questlog);
                if (cid <= 0) return std::string();
                return QuestIsTracked(QuestAt(cid, pp, slot)) ? Tr(MSTR_TRACKED_YES) : Tr(MSTR_TRACKED_NO);
            }, graph::kind::Value, /*live=*/true));
        }
        vt.Announcements.push_back(graph::NodeAnnouncement([S, nodeId, isSel]() -> std::string {
            double cid = Batch3Inst(g_objIdx_questlog);
            if (cid <= 0) return std::string();
            std::string key = nodeId + "#d";
            if (isSel()) { std::string t = EndWithPeriod(B5InstText(cid, "str")); S->cache[key] = t; return t; }
            auto it = S->cache.find(key);
            return it != S->cache.end() ? it->second : std::string();
        }, graph::kind::Tooltip));
        b.Add(graph::ControlId::Structural(nodeId), vt);
    }
    b.PopContext();
}

static std::string QuestLogNode(B5Screen* S, double id) {
    return B5PageNode(S, Batch4ReadPage(id, "menuSelected", "pageSelected", "questsperpage", "questsonpage"));
}

// ------------------------------------------------------------
// Hotkey Bindings (obj_hkmenu, Layer 15): items[] labels (L_HK_*), keys from global.hk_* via scr_Key.
// remapping = waiting for a key (L_MENU_DESC_REBIND2); resetting = F pressed once (L_HK_RESET_ALL2).
// ------------------------------------------------------------
static const struct { const char* key; const char* global; } kHotkeyRows[] = {
    { "L_HK_ACHIEVEMENTS",   "hk_achievements" },   { "L_HK_HISTORYBATTLE", "hk_battlehistory" },
    { "L_HK_BESTIARY",       "hk_bestiary" },       { "L_HK_CARDS",         "hk_cards" },
    { "L_HK_CHARACTER",      "hk_character" },      { "L_HK_CODEX",         "hk_codex" },
    { "L_HK_CREATURES",      "hk_creatures" },      { "L_HK_CURRENCY",      "hk_currency" },
    { "L_HK_DECORATIONMODE", "hk_decorationmode" }, { "L_HK_GODSFAVOR",     "hk_gods" },
    { "L_HK_HISTORY",        "hk_history" },        { "L_HK_INSPECTBATTLE", "hk_inspect" },
    { "L_HK_ITEMS",          "hk_items" },          { "L_HK_MACROS",        "hk_macros" },
    { "L_HK_MASTERY",        "hk_mastery" },        { "L_HK_NOTEBOOK",      "hk_notebook" },
    { "L_HK_OPTIONS",        "hk_options" },        { "L_HK_PERKS",         "hk_perks" },
    { "L_HK_PROJECTS",       "hk_projects" },       { "L_HK_PROPHECIES",    "hk_prophecies" },
    { "L_HK_SAVEGAME",       "hk_savecontinue" },
};

static std::string HotkeyValue(const char* global, int idx) {
    double id = Batch3Inst(g_objIdx_hkmenu);
    if (id <= 0) return std::string();
    std::string out;
    if (B6InstInt(id, "remapping", 0) > 0 && B6InstInt(id, "menuSelected", -1) == idx) {
        out = B5Lcz("L_MENU_DESC_REBIND2", Tr(MSTR_PRESS_ANY_BIND));
    } else {
        double vk = GlobalExists(global) ? ReadGlobalReal(global, -1.0) : -1.0;
        std::string k = (vk > 0.0) ? CallScrKey(vk) : std::string();
        out = TrFmt(MSTR_KEY_COLON, k.empty() ? std::string(Tr(MSTR_WORD_NONE)) : B5Clean(k)) + ".";
    }
    if (B6InstInt(id, "resetting", 0) > 0)
        out += " " + EndWithPeriod(B5Lcz("L_HK_RESET_ALL2", "Confirm Reset")) +
               " " + std::string(Tr(MSTR_HINT_F_RESET_HK));
    return out;
}

static void HotkeyBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(EndWithPeriod(B5Lcz("L_HK_MENU_TITLE", "Hotkey Bindings")) + " " +
                  TrFmt(MSTR_HINT_REBIND_F, KeyNameE()));
    int len = B6InstArrayLen(id, "items", 64);
    int ordinal = 0;
    const int nRows = (int)(sizeof(kHotkeyRows) / sizeof(kHotkeyRows[0]));
    for (int i = 0; i < len; i++) {
        std::string label = B6InstArrayText(id, "items", i);
        if (label.empty()) continue;
        const char* global = nullptr;
        for (int r = 0; r < nRows; r++) if (B6LczLabel(kHotkeyRows[r].key) == label) { global = kHotkeyRows[r].global; break; }
        if (!global && ordinal < nRows) global = kHotkeyRows[ordinal].global;
        ordinal++;
        int idx = i;
        B6AddValueRow(b, std::string(S->prefix) + "it:" + std::to_string(i), label,
                      [global, idx]() { return global ? HotkeyValue(global, idx) : std::string(); });
    }
    b.PopContext();
}

// ------------------------------------------------------------
// Ironman Mode options (obj_immenu, Layer 15): global.im_save_achievements / _macros / _projects.
// ------------------------------------------------------------
static std::function<std::string()> B6GlobalToggle(const char* global, const char* onKey, const char* offKey) {
    return [global, onKey, offKey]() {
        return EndWithPeriod(B6EnabledWord(ReadGlobalReal(global, 0.0) > 0.0, onKey, offKey));
    };
}

static void IronmanBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(EndWithPeriod(B5Lcz("L_IM_OPTIONS", "Ironman Mode - Options")) +
                  " " + std::string(Tr(MSTR_HINT_LR_CHANGE_F)));
    B6BuildSettings(S, b, id, {
        { "L_IM_ACHIEVEMENTS", B6GlobalToggle("im_save_achievements", "L_MD_ENABLED", "L_MD_DISABLED") },
        { "L_IM_MACROS",       B6GlobalToggle("im_save_macros",       "L_MD_ENABLED", "L_MD_DISABLED") },
        { "L_IM_PROJECTS",     B6GlobalToggle("im_save_projects",     "L_MD_ENABLED", "L_MD_DISABLED") },
    });
    b.PopContext();
}

// ------------------------------------------------------------
// Menagerie Duel settings (obj_mdmenu, Layer 18 â€” above obj_stablegroups, which opens it).
// global.md_infinitehealth 0..3 (Nobody/Allies/Enemies/Both), md_skipturns, md_infinitecharges,
// md_scale_enemies, md_scale_player (0 = Disabled, else the level). E starts the duel, F resets.
// ------------------------------------------------------------
static std::string MdScaleValue(const char* global) {
    double v = ReadGlobalReal(global, 0.0);
    if (v <= 0.0) return B5Lcz("L_MD_DISABLED", Tr(MSTR_WORD_DISABLED)) + ".";
    return B5Num(v) + ".";
}

static void MdMenuBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(EndWithPeriod(B5Lcz("L_MD_SETTINGS", "Menagerie Duel Settings")) + " " +
                  TrFmt(MSTR_HINT_DUEL_START, KeyNameE()) + " " +
                  EndWithPeriod(B5Lcz("L_MD_FORFEIT", "You can forcefully forfeit the battle at any time by holding Q, E, and F for a few seconds.")));
    B6BuildSettings(S, b, id, {
        { "L_MD_INFINITEHEALTH",  []() { return B5Lcz(MdInfiniteHealthKey((int)ReadGlobalReal("md_infinitehealth", 0.0)), "") + "."; } },
        { "L_MD_SKIPTURNS",       B6GlobalToggle("md_skipturns",       "L_MD_ENABLED", "L_MD_DISABLED") },
        { "L_MD_INFINITECHARGES", B6GlobalToggle("md_infinitecharges", "L_MD_ENABLED", "L_MD_DISABLED") },
        { "L_MD_SCALING_ENEMIES", []() { return MdScaleValue("md_scale_enemies"); } },
        { "L_MD_SCALING_ALLIES",  []() { return MdScaleValue("md_scale_player"); } },
    });
    b.PopContext();
}

// ------------------------------------------------------------
// Battle Effects (obj_disableeffects, Layer 15): global.enabled_cards / _synergy / _guilds /
// _mastery / _blessings.
// ------------------------------------------------------------
static void DisableEffectsBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(EndWithPeriod(B5Lcz("L_TOGGLE_EFFECTS_TITLE", "Battle Effects")) +
                  " " + std::string(Tr(MSTR_HINT_LR_TOGGLE)));
    B6BuildSettings(S, b, id, {
        { "L_TOGGLE_CARDS",     B6GlobalToggle("enabled_cards",     "L_TOGGLE_ENABLED", "L_TOGGLE_DISABLED") },
        { "L_TOGGLE_RELICS",    B6GlobalToggle("enabled_synergy",   "L_TOGGLE_ENABLED", "L_TOGGLE_DISABLED") },
        { "L_TOGGLE_GUILDS",    B6GlobalToggle("enabled_guilds",    "L_TOGGLE_ENABLED", "L_TOGGLE_DISABLED") },
        { "L_TOGGLE_MASTERIES", B6GlobalToggle("enabled_mastery",   "L_TOGGLE_ENABLED", "L_TOGGLE_DISABLED") },
        { "L_TOGGLE_BLESSINGS", B6GlobalToggle("enabled_blessings", "L_TOGGLE_ENABLED", "L_TOGGLE_DISABLED") },
    });
    b.PopContext();
}

// ------------------------------------------------------------
// Manage Item Sets (obj_itemsetcontext, Layer 15): menuText Equip / Assign / Clear / Rename / Help.
// Choosing one opens obj_itemgroups and hides this menu (visible = false) until it closes.
// ------------------------------------------------------------
static bool ItemSetContextYield() {
    return Batch3Inst(g_objIdx_itemgroups) > 0;
}

static void ItemSetContextBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(Tr(MSTR_MANAGE_ITEM_SETS));
    B6BuildArrayRows(S, b, id, "menuText", "mt", "menuSelected");
    b.PopContext();
}

static std::string ItemSetContextNode(B5Screen* S, double id) {
    return B6ArrayNode(S, id, "menuText", "mt", "menuSelected");
}

// ------------------------------------------------------------
// Item Sets (obj_itemgroups, Layer 18): self.action = header; 100 sets paged by groupsperpage,
// set index (pageSelected-1)*groupsperpage + menuSelected; name global.itemgroup_nicknames[i] or
// L_ITEM_SET_DEFAULT_NAME {i}; global.itemgroup[i][0] != 0 = the set has items. Draw_64 leaves the
// selected set's contents (artifact, Spell Gems, not-found warnings) in self.str.
// ------------------------------------------------------------
static Batch4Page ItemGroupsPage(double id) {
    Batch4Page p = Batch4ReadPage(id, "menuSelected", "pageSelected", "groupsperpage", "groupsperpage");
    int left = 100 - (p.page - 1) * p.perPage;
    p.onPage = left < p.perPage ? left : p.perPage;
    if (p.onPage < 0) p.onPage = 0;
    return p;
}

static std::string ItemGroupRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    int set = (p.page - 1) * p.perPage + slot;
    std::string name = B5Clean(B6GlobalString("itemgroup_nicknames", set));
    if (name.empty()) name = B5Lcz1("L_ITEM_SET_DEFAULT_NAME", "Item Set {1}", std::to_string(set));
    std::vector<std::string> tags;
    RValue row, first;
    bool has = B6GlobalElem("itemgroup", set, row) && row.kind == KIND_ARRAY &&
               ReadArrayElement(row, 0, first) && RValueToDouble(first) != 0.0;
    if (!has) tags.push_back(Tr(MSTR_NAV_EMPTY));
    std::string detail = full ? B5InstText(id, "str") : std::string();
    return FormatB5Row(name, tags, detail);
}

static void ItemGroupsBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string hdr = B5InstText(id, "action");
    b.PushContext(EndWithPeriod(hdr.empty() ? std::string(Tr(MSTR_ITEM_SETS_WORD)) : hdr));
    B5BuildPaged(S, b, id, ItemGroupsPage(id), "menuSelected", "pageSelected", Tr(MSTR_NO_ITEM_SETS), ItemGroupRow);
    b.PopContext();
}

static std::string ItemGroupsNode(B5Screen* S, double id) { return B5PageNode(S, ItemGroupsPage(id)); }

// ------------------------------------------------------------
// Item context menu (obj_itemconfirmuse, Layer 20, over obj_itemmenu): L_MENU_ITEMCONTEXT_PROMPT +
// menuText[] (Equip / Use / Lock / View Trait / Favorite / Nothing...). Draw_64 hides it while the
// party creature picker runs (global.needcritselect).
// ------------------------------------------------------------
static bool ItemConfirmYield() {
    return ReadGlobalReal("needcritselect", 0.0) > 0.0;
}

static void ItemConfirmBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(B5Lcz("L_MENU_ITEMCONTEXT_PROMPT", "What do you want to do with this item?"));
    B6BuildArrayRows(S, b, id, "menuText", "mt", "menuSelected");
    b.PopContext();
}

static std::string ItemConfirmNode(B5Screen* S, double id) {
    return B6ArrayNode(S, id, "menuText", "mt", "menuSelected");
}

// ------------------------------------------------------------
// Macros â€” shared helpers. 1000 slots paged by macrosperpage, slot (pageSelected-1)*macrosperpage
// + macroSelected. Draw_64 keeps the selected macro's lines in self.macrolines.
// ------------------------------------------------------------
static std::string MacroLineText(const std::string& line) {
    if (line.empty()) return std::string();
    if (g_fn_scr_MacroGetEnglishLine) {
        RefString ref; RValue a; MakeStringRValue(&a, &ref, line.c_str());
        std::string t = CallInvItemScript(g_fn_scr_MacroGetEnglishLine, a);
        if (!t.empty()) return B5Clean(t);
    }
    return std::string();
}

static Batch4Page MacroPage(double id) {
    Batch4Page p = Batch4ReadPage(id, "macroSelected", "pageSelected", "macrosperpage", "macrosperpage");
    int left = 1000 - (p.page - 1) * p.perPage;
    p.onPage = left < p.perPage ? left : p.perPage;
    if (p.onPage < 0) p.onPage = 0;
    return p;
}

static int MacroSlot(double id) {
    Batch4Page p = MacroPage(id);
    return (p.page - 1) * p.perPage + p.sel;
}

static std::string MacroName(int slot) {
    std::string n = B5Clean(B6GlobalString("macro_name", slot));
    return n.empty() ? B5Lcz1("L_MACRO_DEFAULT_NAME", "Macro {1}", std::to_string(slot)) : n;
}

// Lines of a macro: self.macrolines (the selected macro) when available, else global.macro[slot].
static std::vector<std::string> MacroLines(double id, int slot, bool useInst) {
    std::vector<std::string> out;
    RValue arr;
    if (useInst && id > 0 && InstanceVarExists(g_savedSelf, g_savedOther, id, "macrolines") &&
        ReadInstanceArray(id, "macrolines", arr)) {
        int n = GetArrayLength(arr, 64);
        for (int i = 0; i < n; i++) {
            RValue el;
            if (!ReadArrayElement(arr, i, el) || (el.kind & 0x1F) != KIND_STRING) continue;
            const char* s = RValueToString(el);
            if (s && s[0]) out.push_back(s);
        }
        return out;
    }
    return SplitMacroLines(B6GlobalString("macro", slot));
}

static std::string MacroLinesText(double id, int slot) {
    std::vector<std::string> lines = MacroLines(id, slot, true);
    if (lines.empty()) return B5Lcz("L_MACRO_SLOT_EMPTY", "This macro slot is empty.");
    std::string out = (lines.size() == 1)
        ? std::string(Tr(MSTR_LINE_COUNT_1))
        : TrFmt(MSTR_LINE_COUNT_N, std::to_string(lines.size()));
    for (size_t i = 0; i < lines.size(); i++) out += " " + FormatMacroLine((int)i + 1, MacroLineText(lines[i]));
    return out;
}

// Macro slot rows (node ids <prefix><tag><page>:<sel>). assignedTo = creature whose .macro is marked.
static void MacroBuildList(B5Screen* S, graph::GraphBuilder& b, double id, const std::string& tag, double assignedTo) {
    Batch4Page p = MacroPage(id);
    std::string pre = std::string(S->prefix) + tag;
    int* objIdx = S->objIdx;
    for (int i = 1; i <= p.onPage; i++) {
        int slot = (p.page - 1) * p.perPage + i;
        int row = i;
        Batch4Page pp = p;
        B5AddRow(S, b, pre + std::to_string(p.page) + ":" + std::to_string(i),
            [objIdx, row, pp]() {
                double cid = Batch3Inst(*objIdx);
                return cid > 0 && B6InstInt(cid, "macroSelected", 1) == row && B6InstInt(cid, "pageSelected", 1) == pp.page;
            },
            [S, objIdx, slot, pp, assignedTo](bool full) -> std::string {
                double cid = Batch3Inst(*objIdx);
                if (cid <= 0) return std::string();
                std::vector<std::string> tags;
                bool isEmpty = B6GlobalString("macro", slot).empty();
                if (isEmpty) tags.push_back(Tr(MSTR_NAV_EMPTY));
                if (assignedTo > 100000.0 && ReadInstanceReal(g_savedSelf, g_savedOther, assignedTo, "macro", -1.0) == slot)
                    tags.push_back(Tr(MSTR_WORD_EQUIPPED));
                std::string detail = (full && !isEmpty) ? MacroLinesText(cid, slot) : std::string();
                return FormatPagePrefix(pp.page, pp.pages, pp.page != S->lastPage) +
                       FormatB5Row(MacroName(slot), tags, detail);
            });
    }
}

static std::string MacroListNode(B5Screen* S, double id, const std::string& tag) {
    Batch4Page p = MacroPage(id);
    S->curPage = p.page;
    return std::string(S->prefix) + tag + std::to_string(p.page) + ":" + std::to_string(p.sel);
}

// ------------------------------------------------------------
// Assign Macro (obj_macroassign, Layer 15): header L_MACRO_CHOOSE_ASSIGN {creature}; E assigns the
// selected slot to the creature (crit.macro). self.crit, else global.crits[global.critselected].
// ------------------------------------------------------------
static double MacroAssignCreature(double id) {
    double c = ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0);
    if (c > 100000.0) return c;
    int sel = (int)ReadGlobalReal("critselected", 0.0);
    return sel >= 1 ? PartyCreatureInst(sel) : -1.0;
}

static void MacroAssignBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    double crit = MacroAssignCreature(id);
    std::string nick = crit > 0 ? Batch4InstString(crit, "nickname") : std::string();
    b.PushContext(EndWithPeriod(B5Lcz1("L_MACRO_CHOOSE_ASSIGN", "Choose a macro to assign to your {1}.", nick)));
    MacroBuildList(S, b, id, "a", crit);
    b.PopContext();
}

static std::string MacroAssignNode(B5Screen* S, double id) { return MacroListNode(S, id, "a"); }

// ------------------------------------------------------------
// Macro Editor (obj_macroeditor, Layer 15). self.mode:
//   0  action menu menuText (Edit / Rename / Copy / Clear), cursor menuSelected
//   1  choose a macro (header by menuSelected), 20 = choose where to copy it (L_MACRO_SELECT_COPY2)
//   2  edit menu menuText2 (Add Line / Remove Line / Move Up / Move Down / Back), cursor menuSelected2
//   3  choose a line (header by menuSelected2), cursor lineSelected over self.macrolines
//   4  test target p1 (p1selected)                       â€” L_MACRO_SELECT_TEST
//   5  condition p2 (p2selected), 6 condition value p22  â€” L_MACRO_SELECT_CONDITION
//   7  action p3, 8 action target p33, 9 spell p333      â€” L_MACRO_SELECT_ACTION2
// Renaming opens the game's text input (the screen yields to it).
// ------------------------------------------------------------
static std::string MacroEditorHeader(double id, int mode) {
    std::string title = StripBrackets(B5Lcz("L_MACRO_HEADER", "Macro Editor"));
    std::string name = MacroName(MacroSlot(id));
    std::string sub;
    switch (mode) {
        case 0:  sub = B5Lcz("L_MACRO_SELECT_ACTION", "Select an action."); break;
        case 1:  sub = B5Lcz(MacroSelectKeyForAction(B6InstInt(id, "menuSelected", 1)), "Select a macro."); break;
        case 20: sub = B5Lcz("L_MACRO_SELECT_COPY2", "Select a location to copy the macro to."); break;
        case 2:  sub = B5Lcz1("L_MACRO_SELECT_ACTION_MACRO2", "Select an action for \"{1}\".", name); break;
        case 3:  sub = B5Lcz1(MacroLineKeyForAction(B6InstInt(id, "menuSelected2", 2)), "Select a line in \"{1}\".", name); break;
        case 4:  sub = B5Lcz1("L_MACRO_SELECT_TEST", "Select which creature(s) to test in \"{1}\".", name); break;
        case 5: case 6:
                 sub = B5Lcz1("L_MACRO_SELECT_CONDITION", "Select a condition to test the creature(s) with in \"{1}\".", name); break;
        default: sub = B5Lcz1("L_MACRO_SELECT_ACTION2", "Select an action if the creature(s) test positively in \"{1}\".", name); break;
    }
    return EndWithPeriod(title) + " " + EndWithPeriod(sub);
}

// Instance list + cursor shown in a picker mode (4..9).
static bool MacroPickerList(int mode, const char*& arr, const char*& sel) {
    switch (mode) {
        case 4: arr = "p1";   sel = "p1selected";   return true;
        case 5: arr = "p2";   sel = "p2selected";   return true;
        case 6: arr = "p22";  sel = "p22selected";  return true;
        case 7: arr = "p3";   sel = "p3selected";   return true;
        case 8: arr = "p33";  sel = "p33selected";  return true;
        case 9: arr = "p333"; sel = "p333selected"; return true;
    }
    return false;
}

static void MacroEditorBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    int mode = B6InstInt(id, "mode", 0);
    std::string tag = "m" + std::to_string(mode) + ":";
    b.PushContext(MacroEditorHeader(id, mode));
    const char* arr = nullptr; const char* sel = nullptr;
    if (mode == 0) {
        B6BuildArrayRows(S, b, id, "menuText", tag, "menuSelected");
    } else if (mode == 1 || mode == 20) {
        MacroBuildList(S, b, id, tag, -1.0);
    } else if (mode == 2) {
        int slot = MacroSlot(id);
        B6BuildArrayRows(S, b, id, "menuText2", tag, "menuSelected2",
            [slot](int, const std::string& t, bool full) -> std::string {
                std::string out = EndWithPeriod(t);
                // The first row also reads the macro's current lines once.
                if (full && !t.empty() && t.find(B6LczLabel("L_MACRO_ADDLINE")) != std::string::npos) {
                    double cid = Batch3Inst(g_objIdx_macroeditor);
                    std::vector<std::string> lines = MacroLines(cid, slot, true);
                    if (lines.empty()) out += " " + B5Lcz("L_MACRO_NO_LINES", "This macro doesn't have any lines.");
                    else out += " " + ((lines.size() == 1)
                        ? std::string(Tr(MSTR_LINE_COUNT_1))
                        : TrFmt(MSTR_LINE_COUNT_N, std::to_string(lines.size())));
                }
                return out;
            });
    } else if (mode == 3) {
        int slot = MacroSlot(id);
        std::vector<std::string> lines = MacroLines(id, slot, true);
        if (lines.empty()) {
            B5AddStatic(b, std::string(S->prefix) + tag + "empty", B5Lcz("L_MACRO_NO_LINES", "This macro doesn't have any lines."));
        }
        for (size_t i = 0; i < lines.size(); i++) {
            int li = (int)i;
            std::string line = lines[i];
            B5AddRow(S, b, std::string(S->prefix) + tag + std::to_string(i),
                [li]() { double cid = Batch3Inst(g_objIdx_macroeditor); return cid > 0 && B6InstInt(cid, "lineSelected", -1) == li; },
                [li, line](bool) { return FormatMacroLine(li + 1, MacroLineText(line)); });
        }
    } else if (MacroPickerList(mode, arr, sel)) {
        B6BuildArrayRows(S, b, id, arr, tag, sel);
    } else {
        B5AddStatic(b, std::string(S->prefix) + tag + "x", Tr(MSTR_MACRO_EDITOR_HDR));
    }
    b.PopContext();
}

static std::string MacroEditorNode(B5Screen* S, double id) {
    int mode = B6InstInt(id, "mode", 0);
    std::string tag = "m" + std::to_string(mode) + ":";
    const char* arr = nullptr; const char* sel = nullptr;
    if (mode == 0) return B6ArrayNode(S, id, "menuText", tag, "menuSelected");
    if (mode == 1 || mode == 20) return MacroListNode(S, id, tag);
    if (mode == 2) return B6ArrayNode(S, id, "menuText2", tag, "menuSelected2");
    if (mode == 3) {
        if (MacroLines(id, MacroSlot(id), true).empty()) return std::string(S->prefix) + tag + "empty";
        return std::string(S->prefix) + tag + std::to_string(B6InstInt(id, "lineSelected", 0));
    }
    if (MacroPickerList(mode, arr, sel)) return B6ArrayNode(S, id, arr, tag, sel);
    return std::string(S->prefix) + tag + "x";
}

// ------------------------------------------------------------
// Screen table + registration.
// ------------------------------------------------------------
static B5Screen g_b6QuestLog    = { "qlog:",   &g_objIdx_questlog,       15, QuestLogBuild,       QuestLogNode,       nullptr };
static B5Screen g_b6Hotkeys     = { "hk:",     &g_objIdx_hkmenu,         15, HotkeyBuild,         B6ItemsNode,        nullptr };
static B5Screen g_b6Ironman     = { "im:",     &g_objIdx_immenu,         15, IronmanBuild,        B6ItemsNode,        nullptr };
static B5Screen g_b6MdMenu      = { "md:",     &g_objIdx_mdmenu,         18, MdMenuBuild,         B6ItemsNode,        nullptr };
static B5Screen g_b6Effects     = { "fx:",     &g_objIdx_disableeffects, 15, DisableEffectsBuild, B6ItemsNode,        nullptr };
static B5Screen g_b6ItemSetCtx  = { "isctx:",  &g_objIdx_itemsetcontext, 15, ItemSetContextBuild, ItemSetContextNode, ItemSetContextYield };
static B5Screen g_b6ItemGroups  = { "igrp:",   &g_objIdx_itemgroups,     18, ItemGroupsBuild,     ItemGroupsNode,     nullptr };
static B5Screen g_b6ItemConfirm = { "iconf:",  &g_objIdx_itemconfirmuse, 20, ItemConfirmBuild,    ItemConfirmNode,    ItemConfirmYield };
static B5Screen g_b6MacroAssign = { "massn:",  &g_objIdx_macroassign,    15, MacroAssignBuild,    MacroAssignNode,    nullptr };
static B5Screen g_b6MacroEditor = { "medit:",  &g_objIdx_macroeditor,    15, MacroEditorBuild,    MacroEditorNode,    nullptr };

static B5Screen* const g_b6Screens[] = {
    &g_b6QuestLog, &g_b6Hotkeys, &g_b6Ironman, &g_b6MdMenu, &g_b6Effects, &g_b6ItemSetCtx,
    &g_b6ItemGroups, &g_b6ItemConfirm, &g_b6MacroAssign, &g_b6MacroEditor,
};

static bool Batch6ScreenOwns(int objIdx) {
    if (objIdx < 0) return false;
    for (B5Screen* S : g_b6Screens) if (objIdx == *S->objIdx && Batch3Inst(objIdx) > 0) return true;
    return false;
}

static void RegisterBatch6Screens(nav::ScreenManager& mgr) {
    for (B5Screen* S : g_b6Screens) RegisterB5Screen(mgr, S);
}

// ============================================================
// Batch 7: Cosmetics (skins, wardrobe, accessories, titles), Card Album, Credits Book, Library,
// Vendor shop and Castle Decoration mode — Graph A11y kernel ports. Verified from Create_0 /
// Draw_64 / KeyPress_* / Step_0 of obj_applyskin, obj_doskin, obj_unskin, obj_wardrobe,
// obj_accessory, obj_accessory_choose, obj_titles, obj_cardalbum, obj_creditsbook, obj_library,
// obj_vendorshop, obj_decorationmenu, obj_declist, obj_decstyler, obj_decshoplist, obj_decinteract
// and obj_decinteract2 (tools/yyc_disasm, output in b7/). All screens reuse the Batch 5 screen
// record (B5Screen) and its one-frame settle sync.
//
// obj_doskin, obj_unskin and obj_accessory_choose are party creature pickers (needcritselect):
// the shared creature selector speaks them; Batch5CreatureSelectPrompt supplies their prompts.
// ============================================================

// Text of a cleaned string that may be a bare lcz key (database name columns sometimes are).
static std::string B7Text(const std::string& raw) {
    if (raw.empty()) return std::string();
    if (IsLczKeyString(raw)) {
        std::string t = B5Lcz(raw.c_str(), "");
        if (!t.empty()) return t;
    }
    return B5Clean(raw);
}

// global.<table>[row][col] as text ("" if absent or not a string).
static std::string B7GlobalCell(const char* table, int row, int col) {
    RValue r, c;
    if (row < 0 || !B6GlobalElem(table, row, r) || r.kind != KIND_ARRAY) return std::string();
    if (!ReadArrayElement(r, col, c) || (c.kind & 0x1F) != KIND_STRING) return std::string();
    const char* s = RValueToString(c);
    return (s && s[0]) ? B7Text(s) : std::string();
}

// Text of a paged instance-array slot (string, or the first text of a row array).
static std::string B7PagedText(double id, const char* arrName, const Batch4Page& p, int slot) {
    RValue arr, el;
    if (!ReadInstanceArray(id, arrName, arr)) return std::string();
    if (!ReadArrayElement(arr, (p.page - 1) * p.perPage + slot, el)) return std::string();
    return B6ElemText(el);
}

static std::string B7RaceName(const RValue& race) {
    std::string out;
    if (g_fn_scr_LangRace) {
        RValue t; memset(&t, 0, sizeof(t)); t.kind = KIND_BOOL; t.val = 1.0;
        RValue f; memset(&f, 0, sizeof(f)); f.kind = KIND_BOOL; f.val = 0.0;
        out = B5Clean(CallYYCScriptString3(g_fn_scr_LangRace, race, t, f));
    }
    if (out.empty() && (race.kind & 0x1F) == KIND_STRING) {
        const char* s = RValueToString(race);
        if (s) out = B5Clean(s);
    }
    return out;
}

static std::string B7RaceNameStr(const std::string& race) {
    RefString ref; RValue a; MakeStringRValue(&a, &ref, race.c_str());
    return B7RaceName(a);
}

static std::string B7ScriptText1(YYGML_ScriptFn fn, double v) {
    if (!fn) return std::string();
    RValue a; MakeRealRValue(&a, v);
    return B7Text(CallInvItemScript(fn, a));
}

static std::string B7SortHeader(double id, const std::string& prompt) {
    std::string out = EndWithPeriod(prompt);
    std::string sort = B5InstText(id, "sortname");
    if (!sort.empty()) out += " " + EndWithPeriod(StripBrackets(sort));
    return out;
}

static int B7DsListSize(double listId) {
    if (!g_fn_ds_list_size || listId < 0) return -1;
    RValue a; MakeRealRValue(&a, listId);
    RValue r; memset(&r, 0, sizeof(r));
    g_fn_ds_list_size(r, g_savedSelf, g_savedOther, 1, &a);
    int n = (int)RValueToDouble(r);
    return (n >= 0 && n < 100000) ? n : -1;
}

// ------------------------------------------------------------
// Apply Skin (obj_applyskin, Layer 15). chaps[(page-1)*itemsperpage + i] = skin ids, cursor
// itemselected, page var "page". global.skin[id][0] = name, [1] = restriction: a creature id
// (is_real -> L_SKIN_CREATURE) or a race (L_SKIN_RACE). The yellow star marks skins that fit a
// party creature. E opens obj_doskin (party picker) — this screen yields to it.
// ------------------------------------------------------------
static Batch4Page ApplySkinPage(double id) {
    return Batch4ReadPage(id, "itemselected", "page", "itemsperpage", "itemsonpage");
}

static std::string ApplySkinRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    int skin = B5PagedId(id, "chaps", p.page, p.perPage, slot);
    if (skin < 0) return std::string();
    std::string name = B7GlobalCell("skin", skin, 0);
    if (name.empty()) name = TrFmt(MSTR_SKIN_NUM, std::to_string(skin));
    std::vector<std::string> tags;
    std::string detail;
    RValue row, res;
    if (B6GlobalElem("skin", skin, row) && row.kind == KIND_ARRAY && ReadArrayElement(row, 1, res)) {
        int k = res.kind & 0x1F;
        bool fits = false;
        if (k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64) {
            int cid = (int)RValueToDouble(res);
            detail = B5Lcz1("L_SKIN_CREATURE", "Creature: {1}", B5CreatureName(cid));
            for (int s = 1; s <= PartyCreatureCount() && !fits; s++) {
                double c = PartyCreatureInst(s);
                fits = c > 0 && (int)ReadInstanceReal(g_savedSelf, g_savedOther, c, "critconstant", -1.0) == cid;
            }
        } else if (k == KIND_STRING) {
            const char* r = RValueToString(res);
            std::string race = r ? r : "";
            detail = B5Lcz1("L_SKIN_RACE", "Race: {1}", B7RaceName(res));
            for (int s = 1; s <= PartyCreatureCount() && !fits; s++) {
                double c = PartyCreatureInst(s);
                fits = c > 0 && Batch4InstString(c, "race") == race && !race.empty();
            }
        }
        if (fits) tags.push_back(Tr(MSTR_FITS_PARTY));
    }
    return FormatB5Row(name, tags, detail);
}

static bool ApplySkinYield() { return Batch3Inst(g_objIdx_doskin) > 0; }

static void ApplySkinBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(B7SortHeader(id, B5Lcz("L_SKIN_CHOOSE_SKIN", "Select a skin to apply to one of your creatures.")) +
                  " " + std::string(Tr(MSTR_HINT_PRESS_F_SORT)));
    B5BuildPaged(S, b, id, ApplySkinPage(id), "itemselected", "page", Tr(MSTR_NO_SKINS), ApplySkinRow);
    b.PopContext();
}

static std::string ApplySkinNode(B5Screen* S, double id) { return B5PageNode(S, ApplySkinPage(id)); }

// ------------------------------------------------------------
// Wardrobe (obj_wardrobe, Layer 15): items[] costume ids, name scr_WardrobeName(id).
// ------------------------------------------------------------
static std::string WardrobeRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    RValue el;
    if (!B5PagedElem(id, "items", p.page, p.perPage, slot, el)) return std::string();
    std::string name = g_fn_scr_WardrobeName ? B7Text(CallInvItemScript(g_fn_scr_WardrobeName, el)) : std::string();
    if (name.empty()) name = B6ElemText(el);
    if (name.empty()) name = TrFmt(MSTR_COSTUME_NUM, std::to_string(slot));
    return EndWithPeriod(name);
}

static void WardrobeBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(EndWithPeriod(B5Lcz("L_WARDROBE_CHOOSE", "Choose a wardrobe costume.")));
    B5BuildPaged(S, b, id, Batch4ReadPage(id, "itemSelected", "pageSelected", "itemsperpage", "itemsonpage"),
                 "itemSelected", "pageSelected", Tr(MSTR_NO_COSTUMES), WardrobeRow);
    b.PopContext();
}

static std::string ItemSelPageNode(B5Screen* S, double id) {
    return B5PageNode(S, Batch4ReadPage(id, "itemSelected", "pageSelected", "itemsperpage", "itemsonpage"));
}

// ------------------------------------------------------------
// Titles (obj_titles, Layer 15): items[] achievement ids; the title is global.achieve[id][0].
// ------------------------------------------------------------
static std::string TitlesRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    int a = B5PagedId(id, "items", p.page, p.perPage, slot);
    std::string name = a >= 0 ? B7GlobalCell("achieve", a, 0) : std::string();
    if (name.empty()) name = B7PagedText(id, "items", p, slot);
    return EndWithPeriod(name.empty() ? std::string(Tr(MSTR_TITLE_WORD)) : name);
}

static void TitlesBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(Tr(MSTR_SELECT_TITLE));
    B5BuildPaged(S, b, id, Batch4ReadPage(id, "itemSelected", "pageSelected", "itemsperpage", "itemsonpage"),
                 "itemSelected", "pageSelected", Tr(MSTR_NO_TITLES), TitlesRow);
    b.PopContext();
}

// ------------------------------------------------------------
// Accessories (obj_accessory, Layer 15). self.crit = the creature. step:
//   0  slot list (6 slots, menuSelected): global.acc[crit.a<k>id][0] or L_B_EMPTYSLOT; F flips sprite
//   1  edit menu menu[] (Remove / Move / Resize / Layer / Flip), cursor editSelected; nudging = moving
//   2  accessory list items[] paged (itemSelected / pageSelected), name global.acc[id][0]
// ------------------------------------------------------------
static std::string AccessoryNameById(double accId) {
    if (accId < 0) return B5Lcz("L_B_EMPTYSLOT", Tr(MSTR_EMPTY_SLOT));
    std::string n = B7GlobalCell("acc", (int)accId, 0);
    return n.empty() ? TrFmt(MSTR_ACCESSORY_NUM, B5Num(accId)) : n;
}

static double AccessorySlotField(double crit, int slot, const char* suffix, double def) {
    std::string var = "a" + std::to_string(slot) + suffix;
    return crit > 100000.0 ? ReadInstanceReal(g_savedSelf, g_savedOther, crit, var.c_str(), def) : def;
}

static std::string AccessoryEditValue(double crit, int slot, const std::string& label) {
    if (crit <= 100000.0 || slot < 1 || slot > 6) return std::string();
    if (label == B6LczLabel("L_ACCESSORY_RESIZE"))
        return TrFmt(MSTR_SIZE_VAL, B5Num(AccessorySlotField(crit, slot, "size", 1.0) * 100.0) + "%");
    if (label == B6LczLabel("L_ACCESSORY_LAYER"))
        return AccessorySlotField(crit, slot, "layer", 0.0) > 0.0 ? Tr(MSTR_IN_FRONT_CRIT) : Tr(MSTR_BEHIND_CRIT);
    if (label == B6LczLabel("L_ACCESSORY_FLIP"))
        return AccessorySlotField(crit, slot, "flip", 0.0) != 0.0 ? Tr(MSTR_FLIPPED_YES) : Tr(MSTR_FLIPPED_NO);
    return std::string();
}

static Batch4Page AccessoryPage(double id) {
    return Batch4ReadPage(id, "itemSelected", "pageSelected", "itemsperpage", "itemsonpage");
}

static std::string AccessoryItemRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    int a = B5PagedId(id, "items", p.page, p.perPage, slot);
    return EndWithPeriod(a >= 0 ? AccessoryNameById(a) : std::string(Tr(MSTR_ACCESSORY_WORD)));
}

static void AccessoryBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    int step = B6InstInt(id, "step", 0);
    double crit = ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0);
    std::string nick = crit > 100000.0 ? Batch4InstString(crit, "nickname") : std::string();
    std::string hdr = EndWithPeriod(B5Lcz1(AccessoryStepKey(step), "Choose an accessory to edit for your {1}.", nick));
    if (step == 0) hdr += " " + TrFmt(MSTR_HINT_PRESS_F_TO, B5Lcz("L_ACCESSORY_FLIPCREATURE", "Flip Creature Sprite"));
    if (step == 1 && B6InstInt(id, "nudging", 0) > 0)
        hdr += " " + EndWithPeriod(B5Lcz("L_ACCESSORY_CONTROLS", "Press {KEYMOVE} to move the selected accessory. Press {KEYE} to confirm."));
    b.PushContext(hdr);
    std::string tag = "s" + std::to_string(step) + ":";
    if (step == 0) {
        for (int k = 1; k <= 6; k++) {
            int slot = k;
            B5AddRow(S, b, std::string(S->prefix) + tag + std::to_string(k),
                [slot]() { double cid = Batch3Inst(g_objIdx_accessory); return cid > 0 && B6InstInt(cid, "menuSelected", 1) == slot; },
                [slot](bool) -> std::string {
                    double cid = Batch3Inst(g_objIdx_accessory);
                    if (cid <= 0) return std::string();
                    double c = ReadInstanceReal(g_savedSelf, g_savedOther, cid, "crit", -1.0);
                    return TrFmt(MSTR_SLOT_NUM, std::to_string(slot)) + ": " + EndWithPeriod(AccessoryNameById(AccessorySlotField(c, slot, "id", -1.0)));
                });
        }
    } else if (step == 1) {
        int slot = B6InstInt(id, "menuSelected", 1);
        B6BuildArrayRows(S, b, id, "menu", tag, "editSelected",
            [slot](int, const std::string& t, bool) -> std::string {
                double cid = Batch3Inst(g_objIdx_accessory);
                double c = cid > 0 ? ReadInstanceReal(g_savedSelf, g_savedOther, cid, "crit", -1.0) : -1.0;
                std::string v = AccessoryEditValue(c, slot, t);
                return EndWithPeriod(t) + (v.empty() ? std::string() : " " + EndWithPeriod(v));
            });
    } else {
        B5BuildPaged(S, b, id, AccessoryPage(id), "itemSelected", "pageSelected", Tr(MSTR_NO_ACCESSORIES), AccessoryItemRow);
    }
    b.PopContext();
}

static std::string AccessoryNode(B5Screen* S, double id) {
    int step = B6InstInt(id, "step", 0);
    std::string tag = "s" + std::to_string(step) + ":";
    if (step == 0) return std::string(S->prefix) + tag + std::to_string(B6InstInt(id, "menuSelected", 1));
    if (step == 1) return B6ArrayNode(S, id, "menu", tag, "editSelected");
    return B5PageNode(S, AccessoryPage(id));
}

// ------------------------------------------------------------
// Card Album (obj_cardalbum, Layer 15): races[] paged (itemSelected / pageSelected); header
// L_CARDALBUM_TITLE {owned cards = ds_list_size(items)} {tttotal}. inv_CardsInSet(race, 0/1) =
// owned / total in the set. global.cards_bans = disabled sets (E toggles). Draw_64 leaves the
// selected set's bonus list in self.str. F toggles creature names on the card art (visual only).
// ------------------------------------------------------------
static bool CardSetDisabled(const std::string& race) {
    RValue arr;
    if (race.empty() || !ReadGlobalArrayRv("cards_bans", arr)) return false;
    int n = GetArrayLength(arr, 64);
    for (int i = 0; i < n; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el) || (el.kind & 0x1F) != KIND_STRING) continue;
        const char* s = RValueToString(el);
        if (s && race == s) return true;
    }
    return false;
}

static std::string CardAlbumRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    RValue el;
    if (!B5PagedElem(id, "races", p.page, p.perPage, slot, el)) return std::string();
    const char* rs = (el.kind & 0x1F) == KIND_STRING ? RValueToString(el) : nullptr;
    std::string race = rs ? rs : "";
    std::string name = B7RaceName(el);
    std::vector<std::string> tags;
    if (CardSetDisabled(race)) tags.push_back(Tr(MSTR_WORD_DISABLED));
    if (g_fn_inv_CardsInSet) {
        RValue z; MakeRealRValue(&z, 0.0);
        RValue o; MakeRealRValue(&o, 1.0);
        double cur = CallYYCScriptReal2(g_fn_inv_CardsInSet, el, z, -1.0);
        double tot = CallYYCScriptReal2(g_fn_inv_CardsInSet, el, o, -1.0);
        if (cur >= 0 && tot > 0) tags.push_back(TrFmt(MSTR_CARDS_COUNT, TrPosOf((int)cur, (int)tot)));
    }
    std::string detail = full ? B5InstText(id, "str") : std::string();
    return FormatB5Row(name.empty() ? std::string(Tr(MSTR_CARD_SET_WORD)) : name, tags, detail);
}

static void CardAlbumBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    double items = ReadInstanceReal(g_savedSelf, g_savedOther, id, "items", -1.0);
    int owned = B7DsListSize(items);
    double total = ReadInstanceReal(g_savedSelf, g_savedOther, id, "tttotal", -1.0);
    std::string title = (owned >= 0 && total > 0)
        ? B5Lcz2("L_CARDALBUM_TITLE", "Card Album ({1} / {2})", std::to_string(owned), B5Num(total))
        : std::string(Tr(MSTR_CARD_ALBUM));
    b.PushContext(EndWithPeriod(title) + " " +
                  TrFmt(MSTR_HINT_CARD_ALBUM, KeyNameE(),
                        B5Lcz("L_CARDALBUM_DISABLE", "Disable Card Set"),
                        B5Lcz("L_CARDALBUM_TOGGLE", "Toggle Creature Names")) + ".");
    B5BuildPaged(S, b, id, Batch4ReadPage(id, "itemSelected", "pageSelected", "itemsperpage", "itemsonpage"),
                 "itemSelected", "pageSelected", Tr(MSTR_NO_CARD_SETS), CardAlbumRow);
    b.PopContext();
}

// ------------------------------------------------------------
// Credits Book (obj_creditsbook, Layer 15): left list items[] (itemSelected / pageSelected) picks a
// category ind = (pageSelected-1)*itemsperpage + itemSelected; the right page shows its supporter
// names (CreditsBookCategoryVar) perpage at a time, turned with Left / Right (self.page).
// ------------------------------------------------------------
static std::string CreditsBookNames(double id, int ind) {
    const char* var = CreditsBookCategoryVar(ind);
    RValue arr;
    if (!var || !ReadInstanceArray(id, var, arr)) return std::string();
    std::vector<std::string> names;
    int n = GetArrayLength(arr, 5000);
    for (int i = 0; i < n; i++) {
        RValue el;
        if (!ReadArrayElement(arr, i, el)) break;
        std::string t = B6ElemText(el);
        if (!t.empty()) names.push_back(t);
    }
    if (names.empty()) return std::string();
    int perPage = B6InstInt(id, "perpage", 0);
    return FormatNamePage(names, B6InstInt(id, "page", 1), perPage);
}

static std::string CreditsBookRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    std::string label = B7PagedText(id, "items", p, slot);
    std::string detail = full ? CreditsBookNames(id, (p.page - 1) * p.perPage + slot) : std::string();
    return FormatB5Row(label.empty() ? std::string(Tr(MSTR_CATEGORY_WORD)) : label, {}, detail);
}

static void CreditsBookBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(EndWithPeriod(B5Lcz("L_CREDITS_THANKS", "Thanks to all our supporters who helped make Siralim Ultimate the best game it can be!")) +
                  " " + std::string(Tr(MSTR_HINT_LR_PAGE)));
    B5BuildPaged(S, b, id, Batch4ReadPage(id, "itemSelected", "pageSelected", "itemsperpage", "itemsonpage"),
                 "itemSelected", "pageSelected", Tr(MSTR_NO_CREDITS), CreditsBookRow);
    b.PopContext();
}

// ------------------------------------------------------------
// Library book (obj_library, Layer 15, only while showme): bookname header, chapters chaps[] with
// cursor chSelected, chapter text chaptext[chSelected] (or a plain string).
// ------------------------------------------------------------
static bool LibraryHidden() {
    double id = Batch3Inst(g_objIdx_library);
    return id <= 0 || B6InstInt(id, "showme", 0) <= 0;
}

static std::string LibraryChapterText(double id, int idx) {
    RValue arr, el;
    if (ReadInstanceArray(id, "chaptext", arr) && ReadArrayElement(arr, idx, el)) return B6ElemText(el);
    return B5InstText(id, "chaptext");
}

static void LibraryBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string name = B5InstText(id, "bookname");
    b.PushContext(EndWithPeriod(name.empty() ? std::string(Tr(MSTR_BOOK_WORD)) : name));
    B6BuildArrayRows(S, b, id, "chaps", "ch", "chSelected",
        [](int idx, const std::string& t, bool full) -> std::string {
            double cid = Batch3Inst(g_objIdx_library);
            std::string out = EndWithPeriod(t);
            if (full && cid > 0) { std::string body = LibraryChapterText(cid, idx); if (!body.empty()) out += " " + EndWithPeriod(body); }
            return out;
        });
    b.PopContext();
}

static std::string LibraryNode(B5Screen* S, double id) { return B6ArrayNode(S, id, "chaps", "ch", "chSelected"); }

// ------------------------------------------------------------
// Vendor shop (obj_vendorshop, Layer 15): items[] item instances paged (itemselected /
// pageselected / itemsperpage / itemsonpage), quantity field; prices[selectedloot] = cost of each
// resource. Draw_64 leaves the selected item's description in self.desc.
// ------------------------------------------------------------
static Batch4Page VendorPage(double id) {
    return Batch4ReadPage(id, "itemselected", "pageselected", "itemsperpage", "itemsonpage");
}

static std::string VendorPrice(double id) {
    RValue arr, el;
    int idx = B6InstInt(id, "selectedloot", -1);
    if (idx < 0 || !ReadInstanceArray(id, "prices", arr) || !ReadArrayElement(arr, idx, el)) return std::string();
    int k = el.kind & 0x1F;
    if (k == KIND_STRING) { const char* s = RValueToString(el); return s ? FormatRewardNumber(s) : std::string(); }
    if (k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64) return B5Num(RValueToDouble(el));
    return std::string();
}

static std::string VendorRow(B5Screen*, double id, const Batch4Page& p, int slot, bool full) {
    double item = ReadPagedItemRef(id, "items", p.page, p.perPage, slot);
    if (item <= 0) return std::string();
    RValue el; MakeRealRValue(&el, item);
    std::string name = B5Clean(CallInvItemScript(g_fn_inv_ItemGetName, el));
    std::vector<std::string> tags;
    double q = ReadInstanceReal(g_savedSelf, g_savedOther, item, "quantity", 1.0);
    if (q > 1) tags.push_back(TrFmt(MSTR_QUANTITY_LBL, B5Num(q)));
    std::string detail;
    if (full) {
        std::string price = VendorPrice(id);
        if (!price.empty()) detail = TrFmt(MSTR_COSTS_EACH_RES, price);
        std::string d = B5InstText(id, "desc");
        if (!d.empty()) detail += (detail.empty() ? "" : " ") + EndWithPeriod(d);
    }
    return FormatB5Row(name.empty() ? std::string(Tr(MSTR_SHOP_ITEM_FB)) : name, tags, detail);
}

static void VendorBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(Tr(MSTR_CHOOSE_ITEM));
    B5BuildPaged(S, b, id, VendorPage(id), "itemselected", "pageselected", Tr(MSTR_NOTHING_FOR_SALE), VendorRow);
    b.PopContext();
}

static std::string VendorNode(B5Screen* S, double id) { return B5PageNode(S, VendorPage(id)); }

// ------------------------------------------------------------
// Decorations Menu (obj_decorationmenu, Layer 15):
// Verified from obj_decorationmenu_Create_0/Step_0/Draw_64/KeyPress_81:
//   state 0 = main menu (15 items), state 1 = Add Decoration categories (14 items),
//   state 3 = Reset Castle Layout confirm (2 items).
//   menuSelected is a 1D ARRAY indexed by state (menuSelected[state], 1-based)!
//   menuText[0] holds the item count, menuText[1..count] hold the row strings.
// Choosing a category opens obj_declist (Layer 16), a style opens obj_decstyler (Layer 16),
// Rename Castle opens obj_input (yielded).
// ------------------------------------------------------------
static int DecMenuSel(double id) {
    int state = B6InstInt(id, "state", 0);
    if (state < 0) state = 0;
    RValue arr, el;
    if (ReadInstanceArray(id, "menuSelected", arr) && arr.kind == KIND_ARRAY &&
        ReadArrayElement(arr, state, el)) {
        int s = (int)RvNumber(el, 1.0);
        return s >= 1 ? s : 1;
    }
    int s = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
    return s >= 1 ? s : 1;
}

static Batch4Page DecMenuPage(double id) {
    Batch4Page p = Batch4ReadPage(id, "menuSelected", "pageSelected", "itemsperpage", "itemsonpage");
    p.sel = DecMenuSel(id);
    // Step_0 updates menuText[0] immediately when switching states (15 / 14 / 2) before Draw_64
    // refreshes itemsonpage; keep onPage in sync on single-page menus so stale counts never leak.
    RValue arr, e0;
    if (ReadInstanceArray(id, "menuText", arr) && arr.kind == KIND_ARRAY &&
        ReadArrayElement(arr, 0, e0)) {
        int total = (int)RvNumber(e0, 0.0);
        if (total > 0 && total <= 60 && p.page == 1 && total <= p.perPage) {
            p.onPage = total;
            p.pages = 1;
        }
    }
    if (p.onPage > 0 && p.sel > p.onPage) p.sel = p.onPage;
    return p;
}

static std::string DecMenuRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    bool isCurrent = false;
    RValue arr, el;
    if (ReadInstanceArray(id, "menuText", arr) && arr.kind == KIND_ARRAY &&
        ReadArrayElement(arr, (p.page - 1) * p.perPage + slot, el) && (el.kind & 0x1F) == KIND_STRING) {
        isCurrent = DecMenuRowHasCurrentStar(RValueToString(el));
    }
    std::string t = B7PagedText(id, "menuText", p, slot);
    if (t.empty()) t = TrFmt(MSTR_OPTION_NUM, std::to_string(slot));
    if (isCurrent) {
        std::vector<std::string> tags;
        tags.push_back(Tr(MSTR_WORD_CURRENT));
        return FormatB5Row(t, tags, std::string());
    }
    return EndWithPeriod(t);
}

static void DecMenuBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    int state = B6InstInt(id, "state", 0);
    Batch4Page p = DecMenuPage(id);
    std::string hdr = EndWithPeriod(B5Lcz("L_MENU_DEC_HEADER", "Decorations Menu"));
    const char* subKey = DecMenuStateSubheaderKey(state);
    if (subKey) hdr += " " + EndWithPeriod(B5Lcz(subKey, DecMenuStateSubheaderFallback(state)));
    b.PushContext(hdr);
    if (p.onPage < 1) {
        B5AddStatic(b, DecMenuNodeId(S->prefix, state, p.page, 1, 0), Tr(MSTR_NO_OPTIONS));
    } else {
        int* objIdx = S->objIdx;
        for (int i = 1; i <= p.onPage; i++) {
            int slot = i;
            Batch4Page pp = p;
            std::string nodeId = DecMenuNodeId(S->prefix, state, p.page, slot, p.onPage);
            B5AddRow(S, b, nodeId,
                [objIdx, state, slot, pp]() {
                    double cid = Batch3Inst(*objIdx);
                    return cid > 0
                        && B6InstInt(cid, "state", 0) == state
                        && DecMenuSel(cid) == slot
                        && (int)ReadInstanceReal(g_savedSelf, g_savedOther, cid, "pageSelected", 1.0) == pp.page;
                },
                [S, pp, slot](bool full) -> std::string {
                    double cid = Batch3Inst(*S->objIdx);
                    if (cid <= 0) return std::string();
                    std::string t = DecMenuRow(S, cid, pp, slot, full);
                    return FormatPagePrefix(pp.page, pp.pages, pp.page != S->lastPage) + t;
                });
        }
    }
    b.PopContext();
}

static std::string DecMenuNode(B5Screen* S, double id) {
    int state = B6InstInt(id, "state", 0);
    Batch4Page p = DecMenuPage(id);
    S->curPage = p.page;
    return DecMenuNodeId(S->prefix, state, p.page, p.sel, p.onPage);
}

static bool DecMenuYield() {
    return InputWidgetAlive() || Batch3Inst(g_objIdx_input) > 0;
}

// Scalar menuSelected helper shared by obj_declist and obj_decstyler (unlike obj_decorationmenu,
// both store menuSelected as a scalar real).
static Batch4Page DecSubPage(double id) {
    return Batch4ReadPage(id, "menuSelected", "pageSelected", "itemsperpage", "itemsonpage");
}

static std::string DecSubNode(B5Screen* S, double id) { return B5PageNode(S, DecSubPage(id)); }

// ------------------------------------------------------------
// Decoration list (obj_declist, Layer 16): header scr_DecorationCatName(type); menuText paged
// decoration ids (menuSelected / pageSelected), name scr_DecorationName(id).
// ------------------------------------------------------------
static std::string DecListRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    int d = B5PagedId(id, "menuText", p.page, p.perPage, slot);
    std::string name = d >= 0 ? B7ScriptText1(g_fn_scr_DecorationName, d) : std::string();
    if (name.empty()) name = B7PagedText(id, "menuText", p, slot);
    return EndWithPeriod(name.empty() ? std::string(Tr(MSTR_DECORATION_WORD)) : name);
}

static void DecListBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string cat = B7ScriptText1(g_fn_scr_DecorationCatName, ReadInstanceReal(g_savedSelf, g_savedOther, id, "type", 0.0));
    b.PushContext(EndWithPeriod(cat.empty() ? std::string(Tr(MSTR_DECORATIONS_WORD)) : cat) + " " + TrFmt(MSTR_HINT_PLACE_DEC, KeyNameE()));
    B5BuildPaged(S, b, id, DecSubPage(id), "menuSelected", "pageSelected",
                 B5Lcz("L_DECORATIONS_CATEGORY_NONE", "You have not unlocked any decorations from this category."), DecListRow);
    b.PopContext();
}

// ------------------------------------------------------------
// Castle style picker (obj_decstyler, Layer 16): type 0 walls, 1 floors, 2 backgrounds, 3 music,
// 4 weather (DecStylerTypeInfo). menuText paged style ids, name global.<table>[id][0]; the yellow
// star marks the current style (dec_wall / dec_floor / ...).
// ------------------------------------------------------------
static double DecStylerCurrent(double id, const char* var) {
    if (GlobalExists(var)) return ReadGlobalReal(var, -12345.0);
    return ReadInstanceReal(g_savedSelf, g_savedOther, id, var, -12345.0);
}

static std::string DecStylerRow(B5Screen*, double id, const Batch4Page& p, int slot, bool) {
    DecStylerInfo info = DecStylerTypeInfo(B6InstInt(id, "type", 0));
    int s = B5PagedId(id, "menuText", p.page, p.perPage, slot);
    std::string name = s >= 0 ? B7GlobalCell(info.table, s, 0) : std::string();
    if (name.empty()) name = B7PagedText(id, "menuText", p, slot);
    std::vector<std::string> tags;
    if (s >= 0 && DecStylerCurrent(id, info.current) == (double)s) tags.push_back(Tr(MSTR_WORD_CURRENT));
    return FormatB5Row(name.empty() ? std::string(Tr(MSTR_STYLE_WORD)) : name, tags, std::string());
}

static void DecStylerBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    DecStylerInfo info = DecStylerTypeInfo(B6InstInt(id, "type", 0));
    b.PushContext(EndWithPeriod(B5Lcz(info.headerKey, info.headerFallback)));
    B5BuildPaged(S, b, id, DecSubPage(id), "menuSelected", "pageSelected", Tr(MSTR_NO_STYLES), DecStylerRow);
    b.PopContext();
}

// ------------------------------------------------------------
// Everett's Shop categories (obj_decshoplist, Layer 14): items[] labels, cursor menuSelected.
// E opens a shop (obj_shop, Layer 15, already ported).
// ------------------------------------------------------------
static void DecShopBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(EndWithPeriod(B5Lcz("L_DECSHOP_TITLE", Tr(MSTR_EVERETT_SHOP))));
    B6BuildArrayRows(S, b, id, "items", "it", "menuSelected");
    b.PopContext();
}

static bool DecShopYield() { return Batch3Inst(g_objIdx_shop) > 0; }

// ------------------------------------------------------------
// Decoration interaction dialogs (obj_decinteract = which decoration, obj_decinteract2 = what to do
// with it; Layer 20): self.message prompt + options[] (strings, or decoration instances with .did),
// cursor mSelected.
// ------------------------------------------------------------
static std::string DecOptionText(const RValue& el) {
    std::string t = B6ElemText(el);
    if (!t.empty()) return t;
    int k = el.kind & 0x1F;
    if (k == KIND_REAL || k == KIND_INT32 || k == KIND_INT64 || k == KIND_REF) {
        double v = RValueToDouble(el);
        if (v > 100000.0) {
            double did = ReadInstanceReal(g_savedSelf, g_savedOther, v, "did", -1.0);
            if (did >= 0) return B7ScriptText1(g_fn_scr_DecorationName, did);
        }
    }
    return std::string();
}

static void DecInteractRows(B5Screen* S, graph::GraphBuilder& b, double id) {
    int len = B6InstArrayLen(id, "options", 64);
    int* objIdx = S->objIdx;
    int added = 0;
    for (int i = 0; i < len; i++) {
        RValue arr, el;
        if (!ReadInstanceArray(id, "options", arr) || !ReadArrayElement(arr, i, el)) break;
        if (DecOptionText(el).empty()) continue;
        int idx = i;
        added++;
        B5AddRow(S, b, std::string(S->prefix) + "o:" + std::to_string(i),
            [objIdx, idx]() { double cid = Batch3Inst(*objIdx); return cid > 0 && B6InstInt(cid, "mSelected", -999) == idx; },
            [objIdx, idx](bool) -> std::string {
                double cid = Batch3Inst(*objIdx);
                RValue a, e;
                if (cid <= 0 || !ReadInstanceArray(cid, "options", a) || !ReadArrayElement(a, idx, e)) return std::string();
                return EndWithPeriod(DecOptionText(e));
            });
    }
    if (added == 0) B5AddStatic(b, std::string(S->prefix) + "o:empty", Tr(MSTR_NO_OPTIONS));
}

static void DecInteractBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string msg = B5InstText(id, "message");
    b.PushContext(EndWithPeriod(msg.empty() ? B5Lcz("L_DEC_INTERACT_CHOOSE", "Which decoration would you like to interact with?") : msg));
    DecInteractRows(S, b, id);
    b.PopContext();
}

static std::string DecInteractNode(B5Screen* S, double id) {
    return std::string(S->prefix) + "o:" + std::to_string(B6InstInt(id, "mSelected", 0));
}

// ------------------------------------------------------------
// Screen table + registration.
// ------------------------------------------------------------
static B5Screen g_b7ApplySkin   = { "skin:",   &g_objIdx_applyskin,      15, ApplySkinBuild,   ApplySkinNode,    ApplySkinYield };
static B5Screen g_b7Wardrobe    = { "ward:",   &g_objIdx_wardrobe,       15, WardrobeBuild,    ItemSelPageNode,  nullptr };
static B5Screen g_b7Accessory   = { "acc:",    &g_objIdx_accessory,      15, AccessoryBuild,   AccessoryNode,    nullptr };
static B5Screen g_b7Titles      = { "title:",  &g_objIdx_titles,         15, TitlesBuild,      ItemSelPageNode,  nullptr };
static B5Screen g_b7CardAlbum   = { "cards:",  &g_objIdx_cardalbum,      15, CardAlbumBuild,   ItemSelPageNode,  nullptr };
static B5Screen g_b7CreditsBook = { "cbook:",  &g_objIdx_creditsbook,    15, CreditsBookBuild, ItemSelPageNode,  nullptr };
static B5Screen g_b7Library     = { "lib:",    &g_objIdx_library,        15, LibraryBuild,     LibraryNode,      LibraryHidden };
static B5Screen g_b7Vendor      = { "vend:",   &g_objIdx_vendorshop,     15, VendorBuild,      VendorNode,       nullptr };
static B5Screen g_b7DecMenu     = { "decm:",   &g_objIdx_decorationmenu, 15, DecMenuBuild,     DecMenuNode,      DecMenuYield };
static B5Screen g_b7DecList     = { "decl:",   &g_objIdx_declist,        16, DecListBuild,     DecSubNode,       nullptr };
static B5Screen g_b7DecStyler   = { "decs:",   &g_objIdx_decstyler,      16, DecStylerBuild,   DecSubNode,       nullptr };
static B5Screen g_b7DecShop     = { "decshop:",&g_objIdx_decshoplist,    14, DecShopBuild,     B6ItemsNode,      DecShopYield };
static B5Screen g_b7DecInteract = { "deci:",   &g_objIdx_decinteract,    20, DecInteractBuild, DecInteractNode,  nullptr };
static B5Screen g_b7DecInteract2= { "deci2:",  &g_objIdx_decinteract2,   20, DecInteractBuild, DecInteractNode,  nullptr };

static B5Screen* const g_b7Screens[] = {
    &g_b7ApplySkin, &g_b7Wardrobe, &g_b7Accessory, &g_b7Titles, &g_b7CardAlbum, &g_b7CreditsBook,
    &g_b7Library, &g_b7Vendor, &g_b7DecMenu, &g_b7DecList, &g_b7DecStyler, &g_b7DecShop,
    &g_b7DecInteract, &g_b7DecInteract2,
};

static bool Batch7ScreenOwns(int objIdx) {
    if (objIdx < 0) return false;
    if (objIdx == g_objIdx_library) return !LibraryHidden();
    for (B5Screen* S : g_b7Screens) if (objIdx == *S->objIdx && Batch3Inst(objIdx) > 0) return true;
    if ((objIdx == g_objIdx_doskin || objIdx == g_objIdx_unskin || objIdx == g_objIdx_accessory_choose) &&
        Batch3Inst(objIdx) > 0) return true;
    return false;
}

static void RegisterBatch7Screens(nav::ScreenManager& mgr) {
    for (B5Screen* S : g_b7Screens) RegisterB5Screen(mgr, S);
}

// ============================================================
// Batch 8: Shared Dialogs & Cloud Storage — Graph A11y kernel ports. Verified from every event of
// obj_optionmessage, obj_saveconfirm, obj_cloudhandling and obj_warncorruptdata (tools/yyc_disasm,
// output in b8/). All reuse the Batch 5 screen record (B5Screen) and its one-frame settle sync.
// ============================================================

// Real and literal (backslash + n) line breaks -> one space, so multi-line panels read as
// sentences instead of ", "-joined fragments.
static std::string B8Flatten(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); i++) {
        bool brk = raw[i] == '\n' || raw[i] == '\r';
        if (!brk && raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == 'n') { brk = true; i++; }
        if (brk) { if (!out.empty() && out.back() != ' ') out += ' '; continue; }
        out += raw[i];
    }
    return out;
}

static std::string B8Lcz(const char* key, const char* fallback) {
    std::string raw = CallLczRaw(key);
    if (raw.empty() && fallback) raw = fallback;
    return B5Clean(B8Flatten(raw));
}

static std::string B8InstFlat(double id, const char* var) {
    if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, var)) return std::string();
    const char* t = ReadInstanceString(g_savedSelf, g_savedOther, id, var);
    return t ? B5Clean(B8Flatten(std::string(t))) : std::string();
}

// ------------------------------------------------------------
// Option dialog (obj_optionmessage, Layer 22): the shared NPC / question popup. self.message
// ("Speaker:\nText", rewritten by Step_0 to "[u]Speaker[/u]\nText"), options[] strings, cursor
// mSelected (W/S wrap). Keys are ignored while obj_message is open, so the screen yields to it.
// ------------------------------------------------------------
static void LearnNPCFromSpeaker(const std::string& speaker);   // defined after poi_system.h

static void OptionMsgBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string msg;
    if (InstanceVarExists(g_savedSelf, g_savedOther, id, "message")) {
        const char* t = ReadInstanceString(g_savedSelf, g_savedOther, id, "message");
        if (t) {
            std::string raw(t);
            // NPC dialogs ("Nortah:\nHello..." or "[u]Nortah[/u]\n...") are opened where the player
            // stands to interact: remember that spot once per popup so navigation leads there.
            static double s_learnedFor = -1;
            if (id != s_learnedFor) {
                s_learnedFor = id;
                std::string sp;
                if (raw.rfind("[u]", 0) == 0) {
                    size_t e = raw.find("[/u]");
                    if (e != std::string::npos) sp = raw.substr(3, e - 3);
                } else {
                    size_t c = raw.find(':');
                    size_t nl = raw.find('\n');
                    if (c != std::string::npos && c > 1 && c < 32 && (nl == std::string::npos || c < nl))
                        sp = raw.substr(0, c);
                }
                LearnNPCFromSpeaker(sp);
            }
            msg = B5Clean(B8Flatten(NormalizeSpeakerMessage(raw)));
        }
    }
    b.PushContext(msg.empty() ? std::string(Tr(MSTR_CHOOSE_OPTION)) : EndWithPeriod(msg));
    DecInteractRows(S, b, id);
    b.PopContext();
}

// ------------------------------------------------------------
// Save Game (obj_saveconfirm, Layer 21): menuText Save & Continue / Save & Exit / Cancel (or
// Save & Continue / Cancel), cursor menuSelected. The header and labels are English in the game too.
// ------------------------------------------------------------
static void SaveConfirmBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    b.PushContext(Tr(MSTR_SAVE_GAME_HDR));
    B6BuildArrayRows(S, b, id, "menuText", "m", "menuSelected");
    b.PopContext();
}

static std::string SaveConfirmNode(B5Screen* S, double id) {
    return B6ArrayNode(S, id, "menuText", "m", "menuSelected");
}

// ------------------------------------------------------------
// Corrupt save warning (obj_warncorruptdata, Layer 24): one message, E closes it.
// ------------------------------------------------------------
static void CorruptDataBuild(B5Screen* S, double, graph::GraphBuilder& b) {
    std::string t = StripButtonPromptSentence(B8Lcz("L_PS_CORRUPT_DATA",
        "WARNING: One or more of your save data files are corrupt and cannot be loaded. "
        "You can overwrite the save file by starting a new game in that slot."));
    B5AddStatic(b, std::string(S->prefix) + "1", EndWithPeriod(t) + " " + TrFmt(MSTR_PRESS_TO_CONT, KeyNameE()));
}

static std::string CorruptDataNode(B5Screen* S, double) { return std::string(S->prefix) + "1"; }

// ------------------------------------------------------------
// Cloud Storage (obj_cloudhandling, Layer 20). Left menu items[] (Import File / Export File /
// Change Cloud ID) with cursor itemSelected; states 1..5 move the cursor to a 5-slot list on the
// right (CloudPanelForState). Overlays, in Draw_64 order: overwrite confirm (self.overwrite),
// "Please wait" (self.pleasewait), then a result message (self.msg, cleared by any key). Change
// Cloud ID opens the game's text input (obj_input), which this screen yields to.
// ------------------------------------------------------------
static std::string CloudIdText(double id) {
    std::string v;
    if (InstanceVarExists(g_savedSelf, g_savedOther, id, "cloudid")) v = B5InstText(id, "cloudid");
    if (v.empty() && GlobalExists("cloudid")) {
        const char* g = ReadGlobalString(g_savedSelf, g_savedOther, "cloudid");
        v = g ? std::string(g) : ReadGlobalNumericText("cloudid");
    }
    // Digits one by one, so a 12-digit ID is not read as one huge number.
    std::string spaced;
    for (char c : v) {
        if (c == ' ') continue;
        if (!spaced.empty()) spaced += ' ';
        spaced += c;
    }
    return spaced;
}

static int CloudOverlay(double id) {   // 1 = overwrite confirm, 2 = please wait, 3 = message, 0 = none
    if (ReadInstanceReal(g_savedSelf, g_savedOther, id, "overwrite", 0.0) > 0.5) return 1;
    if (ReadInstanceReal(g_savedSelf, g_savedOther, id, "pleasewait", 0.0) > 0.5) return 2;
    if (!B8InstFlat(id, "msg").empty()) return 3;
    return 0;
}

static void CloudBuild(B5Screen* S, double id, graph::GraphBuilder& b) {
    std::string pre = S->prefix;
    int* objIdx = S->objIdx;
    std::string title = EndWithPeriod(B8Lcz("L_CLOUD_TITLE", "Cross-Platform Cloud Storage"));
    int ov = CloudOverlay(id);
    if (ov != 0) {
        b.PushContext(title);
        B5AddRow(S, b, pre + "ov" + std::to_string(ov), []() { return true; }, [objIdx, ov](bool) -> std::string {
            double cid = Batch3Inst(*objIdx);
            if (cid <= 0) return std::string();
            if (ov == 1) return EndWithPeriod(B8Lcz("L_CLOUD_OVERWRITE_CONFIRM",
                                  "Are you sure you wish to overwrite this file? Press {KEYE} to confirm.")) +
                                " " + std::string(Tr(MSTR_HINT_PRESS_Q_CANC));
            if (ov == 2) return B8Lcz("L_CLOUD_WAIT", "Please wait.");
            return EndWithPeriod(B8InstFlat(cid, "msg")) + " " + std::string(Tr(MSTR_HINT_PRESS_ANY));
        });
        b.PopContext();
        return;
    }
    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "state", 0.0);
    CloudPanelInfo info = CloudPanelForState(state);
    std::string hdr = title + " " + EndWithPeriod(B8Lcz(info.titleKey, info.titleFallback));
    std::string explain = B8Lcz(info.explainKey, info.explainFallback);
    if (!explain.empty()) hdr += " " + EndWithPeriod(explain);
    if (!info.slots) {
        std::string cid = CloudIdText(id);
        if (!cid.empty())
            hdr += " " + EndWithPeriod(B5Lcz1("L_CLOUD_ID_SHOW", "Your Cloud ID is {1}.", cid)) + " " +
                   EndWithPeriod(B8Lcz("L_CLOUD_ID_COPY", "Press {KEYF} to copy to your clipboard."));
        b.PushContext(hdr);
        B6BuildArrayRows(S, b, id, "items", "s0", "itemSelected");
        b.PopContext();
        return;
    }
    b.PushContext(hdr);
    std::string tag = "s" + std::to_string(state) + ":";
    for (int i = 1; i <= 5; i++) {
        int slot = i;
        const char* arr = info.arr;
        const char* selVar = info.selVar;
        B5AddRow(S, b, pre + tag + std::to_string(i),
            [objIdx, slot, selVar]() {
                double cid = Batch3Inst(*objIdx);
                return cid > 0 && B6InstInt(cid, selVar, -999) == slot;
            },
            [objIdx, slot, arr](bool) -> std::string {
                double cid = Batch3Inst(*objIdx);
                if (cid <= 0) return std::string();
                return EndWithPeriod(FormatTitleSaveSlotLabel(slot, B6InstArrayText(cid, arr, slot)));
            });
    }
    b.PopContext();
}

static std::string CloudNode(B5Screen* S, double id) {
    std::string pre = S->prefix;
    int ov = CloudOverlay(id);
    if (ov != 0) return pre + "ov" + std::to_string(ov);
    int state = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "state", 0.0);
    CloudPanelInfo info = CloudPanelForState(state);
    if (!info.slots) return B6ArrayNode(S, id, "items", "s0", "itemSelected");
    return pre + "s" + std::to_string(state) + ":" + std::to_string(B6InstInt(id, info.selVar, 1));
}

static bool CloudYield() {
    return g_objIdx_input >= 0 && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_input) > 0;
}

static B5Screen g_b8OptionMsg   = { "optm:",    &g_objIdx_optionmessage,   22, OptionMsgBuild,   DecInteractNode, nullptr };
static B5Screen g_b8SaveConfirm = { "savec:",   &g_objIdx_saveconfirm,     21, SaveConfirmBuild, SaveConfirmNode, nullptr };
static B5Screen g_b8Cloud       = { "cloud:",   &g_objIdx_cloudhandling,   20, CloudBuild,       CloudNode,       CloudYield };
static B5Screen g_b8Corrupt     = { "corrupt:", &g_objIdx_warncorruptdata, 24, CorruptDataBuild, CorruptDataNode, nullptr };

static B5Screen* const g_b8Screens[] = { &g_b8OptionMsg, &g_b8SaveConfirm, &g_b8Cloud, &g_b8Corrupt };

static bool Batch8ScreenOwns(int objIdx) {
    if (objIdx < 0) return false;
    for (B5Screen* S : g_b8Screens) if (objIdx == *S->objIdx && Batch3Inst(objIdx) > 0) return true;
    return false;
}

static void RegisterBatch8Screens(nav::ScreenManager& mgr) {
    g_b8OptionMsg.selfIsPopup = true;
    for (B5Screen* S : g_b8Screens) RegisterB5Screen(mgr, S);
}


static void RegisterListScreens(nav::ScreenManager& mgr) {
    RegisterListScreen(mgr, &g_perksScreen);
    RegisterListScreen(mgr, &g_gemcraftScreen);
    RegisterListScreen(mgr, &g_bestiaryScreen);
    RegisterSpellBookScreen(mgr);
    RegisterHistoryScreen(mgr);
    RegisterInspectScreen(mgr);
    RegisterTutorialScreen(mgr);
    RegisterAchieveMenuScreen(mgr);
    RegisterListScreen(mgr, &g_anointmentsScreen);
    RegisterListScreen(mgr, &g_masteryScreen);
    RegisterListScreen(mgr, &g_achieveFilterScreen);
    RegisterListScreen(mgr, &g_codexScreen);
    g_blessingScreen.itemFn = BlessingItem;   // row-indexed reads: no label-ahead-of-cursor lag
    RegisterListScreen(mgr, &g_blessingScreen);
    RegisterAltarBlessingsScreen(mgr);
    RegisterShopScreen(mgr);
    RegisterGemModScreen(mgr);
    RegisterNotebookScreen(mgr);
    RegisterAdvOptionsScreen(mgr);
    RegisterVictoryScreen(mgr);
    RegisterTitleMenuScreen(mgr);
    RegisterCreditsScreen(mgr);
    RegisterSplashScreen(mgr);
    RegisterGateMenuScreen(mgr);
    RegisterFameScreen(mgr);
    RegisterKenoScreen(mgr);
    RegisterScratchCardScreen(mgr);
    RegisterBoardGameScreen(mgr);
    RegisterSlotMachineScreen(mgr);
    RegisterBattleMenuScreen(mgr);
    RegisterConfirmFleeScreen(mgr);
    RegisterReorderScreen(mgr);
    RegisterCreatureSelectorScreen(mgr);
    RegisterLevelMatchScreen(mgr);
    RegisterRenameSelectScreen(mgr);
    RegisterSpecSwitchScreen(mgr);
    RegisterBatch3Screens(mgr);
    RegisterBatch4Screens(mgr);
    RegisterBatch5Screens(mgr);
    RegisterBatch6Screens(mgr);
    RegisterBatch7Screens(mgr);
    RegisterBatch8Screens(mgr);
    RegisterListScreen(mgr, &g_artboxScreen);
    RegisterArtifactViewScreen(mgr);
    RegisterListScreen(mgr, &g_itemMenuScreen);
    RegisterListScreen(mgr, &g_forgeScreen);
    RegisterBsUpgradeScreen(mgr);
    RegisterEquipGemsScreen(mgr);
    RegisterListScreen(mgr, &g_critSheetScreen);
}

// ============================================================
// On-Demand Detail Sections (Ctrl+1..4, Ctrl+0 — rebindable)
// Reads live game state for the currently focused screen on the main thread.
// Does not alter normal arrowing readouts.
// ============================================================

static DetailSections BuildCreatureDetailSections(double critInst, double inspectInstId = -1.0) {
    DetailSections ds;
    if (critInst <= 100000.0) return ds;

    auto sget = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[512]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    // Slot 1: Identity (Name, Level, Class, Race, Personality, plus Battle HP when inspecting)
    std::string name = sget(critInst, "nickname");
    std::string base = sget(critInst, "name");
    if (name.empty()) name = base;
    else if (!base.empty() && name != base) name += " (" + base + ")";

    int lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "level", -1);
    if (lvl < 1) lvl = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "lvl", -1);
    if (lvl < 1 && InstanceVarExists(g_savedSelf, g_savedOther, critInst, "xp")) {
        double xp = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "xp", -1);
        if (xp >= 0) lvl = std::max(1, (int)floor(sqrt(xp / 20.0)));
    }
    std::string cls  = sget(critInst, "class");
    if (!cls.empty()) {
        int ci = ClassIndexFromName(cls.c_str());
        if (ci >= 0) {
            const char* loc = GetLocalizedClassName(ci);
            if (loc && loc[0]) cls = loc;
        }
    }
    std::string race = sget(critInst, "race");
    std::string pers = ReadCreaturePersonalityText(critInst);

    std::string idText;
    if (!name.empty()) idText = name;
    if (lvl >= 1)      idText += (idText.empty() ? "" : ", ") + std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(lvl);
    if (!cls.empty())  idText += (idText.empty() ? "" : ", ") + cls;
    if (!race.empty()) idText += (idText.empty() ? "" : ", ") + race;
    if (!pers.empty()) idText += (idText.empty() ? "" : ". ") + pers;
    if (!idText.empty() && idText.back() != '.') idText += ".";

    // Slot 2: Traits (Innate, Fused, Artifact, Bonus Artifact traits with descriptions)
    std::string traitText;
    int pid1 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive", -1);
    int pid2 = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "passive2", -1);
    double artInst = ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "item", -1);
    int pidArt = (artInst > 100000.0)
        ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "trait", -1) : -1;
    std::vector<int> seenPids;
    auto appendTrait = [&](const char* kind, int pid) {
        if (pid <= 0) return;
        for (int x : seenPids) if (x == pid) return;
        std::string tn, td;
        if (!ReadPassiveById(pid, tn, td)) return;
        seenPids.push_back(pid);
        if (!traitText.empty()) traitText += " ";
        traitText += kind;
        traitText += ": ";
        if (!tn.empty()) traitText += tn;
        if (!td.empty()) {
            if (!tn.empty()) traitText += ": ";
            traitText += td;
        }
        if (!traitText.empty() && traitText.back() != '.') traitText += ".";
    };
    appendTrait(Tr(MSTR_INNATE_TRAIT), pid1);
    if (pid2 > 0) appendTrait(Tr(MSTR_FUSED_TRAIT), pid2);
    if (pidArt > 0) appendTrait(Tr(MSTR_ARTIFACT_TRAIT), pidArt);
    if (artInst > 100000.0 && InstanceVarExists(g_savedSelf, g_savedOther, artInst, "traits")) {
        RValue tArr;
        if (ReadInstanceArray(artInst, "traits", tArr) && tArr.kind == KIND_ARRAY) {
            for (int k = 1; k <= 8; k++) {
                RValue el;
                if (!ReadArrayElement(tArr, k, el)) break;
                int ep = (int)RValueToDouble(el);
                if (ep > 0) appendTrait(Tr(MSTR_BONUS_TRAIT), ep);
            }
        }
    }
    if (traitText.empty()) traitText = Tr(MSTR_NO_TRAITS);

    // Slot 3: Stats in one compact block
    int hpCur = (inspectInstId > 0) ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hp", -1) : -1;
    int hp    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "hpmax", -1);
    int atk   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "attack", -1);
    int intel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "intelligence", -1);
    int def   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "defense", -1);
    int spd   = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "realspeed", -1);
    if (spd < 0) spd = (int)ReadInstanceReal(g_savedSelf, g_savedOther, critInst, "speed", -1);
    std::string statsText;
    if (hp >= 0 || atk >= 0 || intel >= 0 || def >= 0 || spd >= 0) {
        if (hp >= 0) {
            if (hpCur >= 0 && inspectInstId > 0)
                statsText += std::string(Tr(MSTR_STAT_HEALTH)) + " " + std::to_string(hpCur) + " / " + std::to_string(hp);
            else
                statsText += std::string(Tr(MSTR_STAT_HEALTH)) + " " + std::to_string(hp);
        }
        if (atk >= 0)   { if (!statsText.empty()) statsText += ", "; statsText += std::string(Tr(MSTR_STAT_ATTACK)) + " " + std::to_string(atk); }
        if (intel >= 0) { if (!statsText.empty()) statsText += ", "; statsText += std::string(Tr(MSTR_STAT_INTELLIGENCE)) + " " + std::to_string(intel); }
        if (def >= 0)   { if (!statsText.empty()) statsText += ", "; statsText += std::string(Tr(MSTR_STAT_DEFENSE)) + " " + std::to_string(def); }
        if (spd >= 0)   { if (!statsText.empty()) statsText += ", "; statsText += std::string(Tr(MSTR_STAT_SPEED)) + " " + std::to_string(spd); }
        if (!statsText.empty()) statsText += ".";
    }

    // Slot 4: Extra info (Artifact, Spell Gems, and in Battle Inspect: Buffs/Debuffs/Minions)
    std::string extraText;
    if (artInst > 100000.0) {
        std::string aname = ResolveItemInstanceName(artInst);
        int atier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
        extraText = std::string(Tr(MSTR_WORD_ARTIFACT)) + ": " + (!aname.empty() ? aname : std::string(Tr(MSTR_WORD_EQUIPPED)));
        if (atier >= 1) extraText += ", " + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(atier);
        std::string astats = ReadArtifactStatsText(artInst);
        if (!astats.empty()) extraText += ". " + astats;
        if (!extraText.empty() && extraText.back() != '.') extraText += ".";
    }
    if (inspectInstId > 0) {
        std::string buffs   = FormatInspectConditionsPage(inspectInstId, critInst, "buffs",   Tr(MSTR_BUFFS_WORD),   1, false);
        std::string debuffs = FormatInspectConditionsPage(inspectInstId, critInst, "debuffs", Tr(MSTR_DEBUFFS_WORD), 1, false);
        std::string minions = FormatInspectConditionsPage(inspectInstId, critInst, "minions", Tr(MSTR_MINIONS_WORD), 1, true);
        if (!buffs.empty())   { if (!extraText.empty()) extraText += " "; extraText += buffs; }
        if (!debuffs.empty()) { if (!extraText.empty()) extraText += " "; extraText += debuffs; }
        if (!minions.empty()) { if (!extraText.empty()) extraText += " "; extraText += minions; }
    } else if (InstanceVarExists(g_savedSelf, g_savedOther, critInst, "spellgems")) {
        RValue gArr;
        if (ReadInstanceArray(critInst, "spellgems", gArr) && gArr.kind == KIND_ARRAY) {
            std::string gems;
            int gcnt = 0;
            for (int k = 1; k <= 12; k++) {
                RValue el;
                if (!ReadArrayElement(gArr, k, el)) break;
                double gid = RValueToDouble(el);
                if (gid <= 100000.0) continue;
                std::string gn = ResolveItemInstanceName(gid);
                if (gn.empty()) continue;
                if (!gems.empty()) gems += ", ";
                gems += gn;
                gcnt++;
            }
            if (gcnt > 0) {
                if (!extraText.empty()) extraText += " ";
                extraText += std::string(Tr(MSTR_WORD_SPELL_GEMS)) + ": " + gems + ".";
            }
        }
    }
    if (extraText.empty()) extraText = std::string(Tr(MSTR_WORD_ARTIFACT)) + ": " + Tr(MSTR_WORD_NONE_EQUIPPED);

    ds.Set(1, Tr(MSTR_DSEC_IDENTITY), idText);
    ds.Set(2, Tr(MSTR_DSEC_TRAITS),   traitText);
    ds.Set(3, Tr(MSTR_DSEC_STATS),    statsText);
    ds.Set(4, Tr(MSTR_DSEC_EXTRA),    extraText);
    return ds;
}

static DetailSections BuildBestiaryDetailSections(double instId) {
    DetailSections ds;
    if (instId <= 0) return ds;
    int cid = InstanceVarExists(g_savedSelf, g_savedOther, instId, "creature")
        ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "creature", -1) : -1;
    if (cid < 0) return ds;

    auto sget = [&](const char* k) -> std::string {
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, k);
        return (s && s[0]) ? std::string(s) : std::string();
    };

    const char* nm = GetCreatureName(cid);
    std::string name = (nm && nm[0]) ? std::string(nm) : std::string();
    std::string cls  = ReadCreatureClass(cid);
    if (cls.empty()) cls = sget("class");

    // Slot 1: Identity (Name, Class, Race, Mana if Summoning Brazier, Knowledge Rank)
    std::string idText = name;
    if (!cls.empty()) { if (!idText.empty()) idText += ", "; idText += cls; }
    RValue crArr, crRow, raceEl;
    if (GlobalArrayRv("creature", crArr) && ReadArrayElement(crArr, cid, crRow) && crRow.kind == KIND_ARRAY &&
        ReadArrayElement(crRow, 1, raceEl) && (raceEl.kind & 0x1F) == KIND_STRING) {
        std::string r = B7RaceName(raceEl);
        if (!r.empty()) { if (!idText.empty()) idText += ", "; idText += r; }
    }
    bool summonMode = ReadInstanceReal(g_savedSelf, g_savedOther, instId, "summon", 0) > 0;
    std::string mana = FormatManaProgress(cid);
    if (summonMode && !mana.empty()) idText += ". " + mana;
    int krank = KnowledgeRankOf(cid);
    if (krank >= 0) idText += ". " + TrFmt(MSTR_KNOWLEDGE_RANK, KnowledgeRankLetter(krank));
    if (!idText.empty() && idText.back() != '.') idText += ".";

    // Slot 2: Trait
    std::string traitText;
    std::string tn, td;
    if (ReadCreatureTrait(cid, tn, td)) {
        traitText = std::string(Tr(MSTR_WORD_TRAIT)) + ": " + tn;
        if (!td.empty()) {
            if (!tn.empty()) traitText += ": ";
            traitText += td;
        }
        if (!traitText.empty() && traitText.back() != '.') traitText += ".";
    }

    // Slot 3: Stats (from .str on subpage 0, or global.creature[cid][3..7] if on Lore/Knowledge subpage)
    static const ModStrId kStatIds[5] = {
        MSTR_STAT_HEALTH, MSTR_STAT_ATTACK, MSTR_STAT_INTELLIGENCE, MSTR_STAT_DEFENSE, MSTR_STAT_SPEED
    };
    std::string statsText;
    std::string st = sget("str");
    if (!st.empty() && ((st[0] >= '0' && st[0] <= '9') || st[0] == '-')) {
        const char* p = st.c_str();
        for (int idx = 0; idx < 5 && *p; ) {
            while (*p && !((*p >= '0' && *p <= '9') || *p == '-')) p++;
            if (!*p) break;
            const char* start = p;
            if (*p == '-') p++;
            while (*p >= '0' && *p <= '9') p++;
            if (p == start || (p == start + 1 && start[0] == '-')) continue;
            if (!statsText.empty()) statsText += ", ";
            statsText += Tr(kStatIds[idx]);
            statsText += " ";
            statsText.append(start, p - start);
            idx++;
        }
    } else if (crRow.kind == KIND_ARRAY) {
        for (int idx = 0; idx < 5; idx++) {
            RValue se;
            if (!ReadArrayElement(crRow, 3 + idx, se)) break;
            int v = (int)RvNumber(se, -1.0);
            if (v < 0) continue;
            if (!statsText.empty()) statsText += ", ";
            statsText += std::string(Tr(kStatIds[idx])) + " " + std::to_string(v);
        }
    }
    if (!statsText.empty()) statsText += ".";

    // Slot 4: Extra (Source, Knowledge progress, Mana, Lore)
    std::string extraText;
    std::string src = sget("src");
    if (!src.empty()) extraText += TrFmt(MSTR_SOURCE_LABEL, src) + ".";
    std::string kprog = FormatKnowledgeProgress(cid);
    if (!kprog.empty()) { if (!extraText.empty()) extraText += " "; extraText += kprog + "."; }
    if (!mana.empty())  { if (!extraText.empty()) extraText += " "; extraText += mana + "."; }
    std::string lore = sget("lore");
    if (!lore.empty()) {
        char cleaned[2048]; CleanTextForSpeech(lore.c_str(), cleaned, sizeof(cleaned));
        if (cleaned[0]) { if (!extraText.empty()) extraText += " "; extraText += std::string(Tr(MSTR_LORE_WORD)) + ": " + cleaned; }
    }

    ds.Set(1, Tr(MSTR_DSEC_IDENTITY), idText);
    ds.Set(2, Tr(MSTR_DSEC_TRAITS),   traitText);
    ds.Set(3, Tr(MSTR_DSEC_STATS),    statsText);
    ds.Set(4, Tr(MSTR_DSEC_EXTRA),    extraText);
    return ds;
}

static DetailSections BuildBsuDetailSections(double instId) {
    DetailSections ds;
    if (instId <= 0) return ds;
    int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "stage", 0);
    int mode  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "mode", 0);

    auto sgetClean = [&](double id, const char* k) -> std::string {
        if (id <= 0 || !InstanceVarExists(g_savedSelf, g_savedOther, id, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, id, k);
        if (!s || !s[0]) return std::string();
        char cleaned[1024]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };
    auto readLiveCostNum = [&]() -> long long {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, "cost")) return 0;
        RValue getArgs[2]; MakeRealRValue(&getArgs[0], instId);
        RefString ref; MakeStringRValue(&getArgs[1], &ref, "cost");
        RValue val; memset(&val, 0, sizeof(val));
        g_fn_variable_instance_get(val, g_savedSelf, g_savedOther, 2, getArgs);
        if (val.kind == KIND_STRING) {
            const char* s = RValueToString(val);
            return (s && s[0]) ? strtoll(s, NULL, 10) : 0;
        }
        return (long long)RValueToDouble(val);
    };
    auto formatBrimCost = [&](long long costVal) -> std::string {
        std::string brim = ReadGlobalNumericText("brimstone");
        if (costVal > 0) {
            std::string c = TrFmt(MSTR_COST_RES, std::to_string(costVal), Tr(MSTR_RES_BRIMSTONE));
            if (!brim.empty()) c += TrFmt(MSTR_YOU_HAVE_COMMA, brim);
            return c + ".";
        }
        return !brim.empty() ? (TrFmt(MSTR_YOU_HAVE_CORES, brim + " " + std::string(Tr(MSTR_RES_BRIMSTONE))) + ".") : std::string();
    };

    if (stage == 1) {
        int ssel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "slotSelected", 1);
        if (ssel < 1) ssel = 1;
        int totalSlots = BsuSlotCount(instId);
        double artInst = BsuSelectedArtifact(instId);
        std::string slotTxt;
        if (artInst > 100000.0 && g_fn_inv_ArtifactStatString) {
            RValue artRv; MakeRealRValue(&artRv, artInst);
            std::string rawLine = ExtractNthArtifactSlotLine(CallInvItemScriptRaw(g_fn_inv_ArtifactStatString, artRv), ssel);
            if (!rawLine.empty()) {
                char cleaned[512]; CleanTextForSpeech(rawLine.c_str(), cleaned, sizeof(cleaned));
                slotTxt = cleaned;
            }
        }
        if (slotTxt.empty()) slotTxt = ReadPagedArrayEntry(instId, "slots", 1, 20, ssel);
        bool isEmpty = IsArtifactSlotEmptyText(slotTxt, ReadArtifactEmptySlotLabels());
        long long cval = (mode == 0) ? (isEmpty ? BlacksmithSocketSlotCost(ssel) : 0)
                       : (mode == 1) ? BlacksmithUnsocketSlotCost(ssel, isEmpty) : 0;
        std::string aname = (artInst > 100000.0) ? ResolveItemInstanceName(artInst) : std::string();
        std::string nameStr = !aname.empty()
            ? (aname + ", " + TrFmt(MSTR_SLOT_NUM, std::to_string(ssel)))
            : TrFmt(MSTR_SLOT_NUM, std::to_string(ssel));
        std::string qtyStr = (totalSlots > 0)
            ? (TrFmt(MSTR_SLOT_NUM, std::to_string(ssel)) + ", " + TrPosOf(ssel, totalSlots))
            : TrFmt(MSTR_SLOT_NUM, std::to_string(ssel));
        ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), slotTxt);
        ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyStr);
        ds.Set(3, Tr(MSTR_DSEC_COST),        formatBrimCost(cval));
        ds.Set(4, Tr(MSTR_DSEC_NAME),        nameStr);
        return ds;
    }

    if (stage >= 2) {
        int k = BsuStage2Kind(instId);
        const char* selVar  = (k == 2) ? "itemSelected2" : (k == 3) ? "itemSelected3" : "itemSelected4";
        const char* pageVar = (k == 2) ? "pageSelected2" : (k == 3) ? "pageSelected3" : "pageSelected4";
        const char* arrVar  = (k == 2) ? "mats"          : (k == 3) ? "gems"          : "stones";
        int sel  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, selVar, 1);
        int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, pageVar, 1);
        int ssel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "slotSelected", 1);
        if (page < 1) page = 1;
        std::string entry = ReadPagedArrayEntry(instId, arrVar, page, 18, sel);
        double itemRef = ReadPagedItemRef(instId, arrVar, page, 18, sel);
        if (entry.empty() && itemRef > 0) entry = ResolveItemInstanceName(itemRef);
        int qty = (itemRef > 0 && InstanceVarExists(g_savedSelf, g_savedOther, itemRef, "quantity"))
                  ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemRef, "quantity", 0) : 0;
        std::string desc;
        if (itemRef > 0 && g_fn_inv_ItemGetDescription) {
            RValue refRv; MakeRealRValue(&refRv, itemRef);
            desc = CallInvItemScript(g_fn_inv_ItemGetDescription, refRv);
            if (!entry.empty() && desc.rfind(entry, 0) == 0) {
                size_t p = entry.size();
                while (p < desc.size() && (desc[p] == '.' || desc[p] == ',' || desc[p] == ':' || desc[p] == ' ')) p++;
                desc.erase(0, p);
            }
        }
        if (desc.empty()) desc = sgetClean(instId, "str");
        long long stage2Cost = readLiveCostNum();
        if (stage2Cost <= 0 || (k != 4 && BlacksmithSocketSlotCost(ssel) > 0)) {
            int fixedCost = BlacksmithSocketSlotCost(ssel);
            if (fixedCost > 0) stage2Cost = fixedCost;
        }
        ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), desc);
        ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qty > 0 ? TrFmt(MSTR_QUANTITY_LBL, std::to_string(qty)) : std::string());
        ds.Set(3, Tr(MSTR_DSEC_COST),        formatBrimCost(stage2Cost));
        ds.Set(4, Tr(MSTR_DSEC_NAME),        entry);
        return ds;
    }

    // stage == 0: Artifact list
    double artInst = BsuSelectedArtifact(instId);
    std::string aname;
    int artTier = 0;
    bool artAwakened = false;
    if (artInst > 100000.0) {
        RValue artRv; MakeRealRValue(&artRv, artInst);
        aname = CallInvItemScript(g_fn_inv_ItemGetName, artRv);
        if (aname.empty()) aname = sgetClean(artInst, "nickname");
        artTier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
        artAwakened = ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "awakened", 0.0) > 0.0;
    }
    if (aname.empty()) aname = sgetClean(instId, "str");
    std::string stats = (artInst > 100000.0) ? ReadArtifactStatsText(artInst) : std::string();
    std::string owner = (artInst > 100000.0) ? ReadArtifactOwnerText(artInst) : sgetClean(instId, "equipped");
    std::string qtyOwner;
    if (artTier >= 1) qtyOwner = std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(artTier);
    if (!owner.empty()) qtyOwner += (qtyOwner.empty() ? "" : ". ") + owner;
    long long upgCost = (mode == 2)
        ? ((artInst > 100000.0) ? (long long)BlacksmithUpgradeCost(artTier, artAwakened) : readLiveCostNum())
        : 0;
    ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), stats);
    ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyOwner);
    ds.Set(3, Tr(MSTR_DSEC_COST),        formatBrimCost(upgCost));
    ds.Set(4, Tr(MSTR_DSEC_NAME),        aname);
    return ds;
}

static DetailSections BuildItemMenuDetailSections(double instId) {
    DetailSections ds;
    if (instId <= 0) return ds;
    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "menuSelected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;

    auto sgetClean = [&](const char* k) -> std::string {
        if (!InstanceVarExists(g_savedSelf, g_savedOther, instId, k)) return std::string();
        const char* s = ReadInstanceString(g_savedSelf, g_savedOther, instId, k);
        if (!s || !s[0]) return std::string();
        char cleaned[1024]; CleanTextForSpeech(s, cleaned, sizeof(cleaned));
        return std::string(cleaned);
    };

    std::string str    = sgetClean("str");
    std::string quant  = sgetClean("quant");
    std::string str2   = sgetClean("str2");
    std::string cmpTxt = sgetClean("txt");

    std::string itemName;
    double itemInst = -1;
    RValue itemRv; memset(&itemRv, 0, sizeof(itemRv));
    bool hasItemRv = ReadPagedItemRValue(instId, "items", page, perPage, sel, itemRv);
    if (!hasItemRv && InstanceVarExists(g_savedSelf, g_savedOther, instId, "item")) {
        RValue args[2]; RefString kref; MakeRealRValue(&args[0], instId); MakeStringRValue(&args[1], &kref, "item");
        g_fn_variable_instance_get(itemRv, g_savedSelf, g_savedOther, 2, args);
        hasItemRv = (RValueToDouble(itemRv) > 100000.0);
    }
    if (hasItemRv) {
        itemInst = RValueToDouble(itemRv);
        itemName = CallInvItemScript(g_fn_inv_ItemGetName, itemRv);
        if (itemName.empty()) itemName = ResolveItemInstanceName(itemInst);
        if (!itemName.empty() && InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "spellid")) {
            std::string gc = ResolveSpellGemClass(itemInst);
            if (!gc.empty() && itemName.find(gc) == std::string::npos) itemName += ", " + gc;
        }
    }

    std::string desc = str;
    std::string qtyOwner = quant;
    if (hasItemRv && IsArtifactInstance(itemInst)) {
        std::string stats = ReadArtifactStatsText(itemInst);
        if (!stats.empty()) desc = stats;
        if (!cmpTxt.empty() && desc.find(cmpTxt) == std::string::npos)
            desc = desc.empty() ? cmpTxt : (desc + ". " + cmpTxt);
        int tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "tier", 0);
        std::string owner = ReadArtifactOwnerText(itemInst);
        if (tier >= 1) qtyOwner += (qtyOwner.empty() ? "" : ", ") + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
        if (!owner.empty()) qtyOwner += (qtyOwner.empty() ? "" : ". ") + owner;
    } else if (itemInst > 100000.0 && qtyOwner.empty() && InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "quantity")) {
        int q = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "quantity", 0);
        if (q > 0) qtyOwner = TrFmt(MSTR_QUANTITY_LBL, std::to_string(q));
    }

    ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), desc);
    ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyOwner);
    ds.Set(3, Tr(MSTR_DSEC_COST),        str2);
    ds.Set(4, Tr(MSTR_DSEC_NAME),        !itemName.empty() ? itemName : str);
    return ds;
}

static DetailSections BuildShopDetailSections(double instId) {
    DetailSections ds;
    if (instId <= 0) return ds;
    int onPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsonpage", 0);
    if (onPage <= 0) return ds;
    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemselected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 18);
    if (sel < 1) sel = 1;
    if (sel > onPage) sel = onPage;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 18;
    int idx = (page - 1) * perPage + sel;

    std::string itemName = ReadPagedArrayEntry(instId, "names", page, perPage, sel);
    RValue itemRv; memset(&itemRv, 0, sizeof(itemRv));
    bool hasItem = ReadPagedItemRValue(instId, "items", page, perPage, sel, itemRv);
    double itemInst = hasItem ? RValueToDouble(itemRv) : -1.0;
    if (itemName.empty() && hasItem) {
        itemName = CallInvItemScript(g_fn_inv_ItemGetName, itemRv);
        if (itemName.empty() && itemInst > 100000.0) itemName = ResolveItemInstanceName(itemInst);
    }

    std::string desc = hasItem ? CallInvItemScript(g_fn_inv_ItemGetDescription, itemRv) : std::string();
    if (desc.empty()) desc = ReadPagedArrayEntry(instId, "desc", page, perPage, sel);
    if (itemInst > 100000.0 &&
        (desc.find("Mana") != std::string::npos || desc.find(Tr(MSTR_MANA_WORD)) != std::string::npos) &&
        InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "param")) {
        int cid = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "param", -1);
        std::string tn, td;
        if (cid >= 0 && ReadCreatureTrait(cid, tn, td)) {
            if (!desc.empty() && desc.back() != '.') desc += ".";
            desc += " " + std::string(Tr(MSTR_WORD_TRAIT)) + ": " + tn;
            if (!td.empty()) desc += ": " + td;
        }
    }

    std::string qtyStr;
    if (itemInst > 100000.0 && InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "quantity")) {
        int q = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "quantity", 0);
        if (q > 0) qtyStr = TrFmt(MSTR_QUANTITY_LBL, std::to_string(q));
    }

    std::string costStr;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "cost")) {
        RValue cArr, cEl;
        if (ReadInstanceArray(instId, "cost", cArr) && cArr.kind == KIND_ARRAY && ReadArrayElement(cArr, idx, cEl)) {
            if (cEl.kind == KIND_STRING) { const char* s = RValueToString(cEl); if (s && s[0]) costStr = s; }
            else if (cEl.kind != KIND_UNDEFINED && cEl.kind != KIND_ARRAY) costStr = std::to_string((long long)RValueToDouble(cEl));
        }
    }
    std::string curName;
    if (InstanceVarExists(g_savedSelf, g_savedOther, instId, "cur_name")) {
        const char* cn = ReadInstanceString(g_savedSelf, g_savedOther, instId, "cur_name");
        if (cn && cn[0]) { char cleaned[256]; CleanTextForSpeech(cn, cleaned, sizeof(cleaned)); curName = cleaned; }
    }
    if (ShopUsesAllResources(instId)) curName = Tr(MSTR_OF_EACH_RES);
    std::string costFull;
    if (!costStr.empty()) {
        costFull = curName.empty() ? costStr : TrFmt(MSTR_COST_RES, costStr, curName);
    }
    std::string hdr = ShopHeader(instId);
    if (!hdr.empty()) costFull += (costFull.empty() ? "" : ". ") + hdr;

    ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), desc);
    ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyStr);
    ds.Set(3, Tr(MSTR_DSEC_COST),        costFull);
    ds.Set(4, Tr(MSTR_DSEC_NAME),        itemName);
    return ds;
}

static DetailSections BuildArtboxDetailSections(double instId) {
    DetailSections ds;
    if (instId <= 0) return ds;
    int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemselected", 1);
    int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "pageSelected", 1);
    int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "itemsperpage", 10);
    if (sel < 1) sel = 1;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 10;
    RValue itemElem;
    bool hasItem = ReadPagedItemRValue(instId, "items", page, perPage, sel, itemElem);
    double itemInst = hasItem ? RValueToDouble(itemElem) : -1.0;

    std::string name, desc, qtyStr;
    if (itemInst > 100000.0) {
        name = CallInvItemScript(g_fn_inv_ItemGetName, itemElem);
        if (name.empty()) name = ResolveItemInstanceName(itemInst);
        desc = CallInvItemScript(g_fn_inv_ItemGetDescription, itemElem);
        if (desc.empty()) desc = ListDesc(instId, "desc");
        int qty  = InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "quantity") ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "quantity", 0) : 0;
        int tier = InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "tier") ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "tier", 0) : 0;
        if (qty > 0)  qtyStr = TrFmt(MSTR_QUANTITY_LBL, std::to_string(qty));
        if (tier >= 1) qtyStr += (qtyStr.empty() ? "" : ", ") + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
        if (InstanceVarExists(g_savedSelf, g_savedOther, itemInst, "spellid")) {
            int chg  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "charges", -1);
            int chgM = (int)ReadInstanceReal(g_savedSelf, g_savedOther, itemInst, "charges_max", -1);
            if (chg >= 0 && chgM > 0)
                qtyStr += (qtyStr.empty() ? "" : ", ") + std::string(Tr(MSTR_WORD_CHARGES)) + ": " + TrPosOf(chg, chgM);
        }
    } else {
        name = ListDesc(instId, "name");
        desc = ListDesc(instId, "desc");
        int qty = InstanceVarExists(g_savedSelf, g_savedOther, instId, "quantity") ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, instId, "quantity", 0) : 0;
        if (qty > 0) qtyStr = TrFmt(MSTR_QUANTITY_LBL, std::to_string(qty));
    }
    ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), desc);
    ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyStr);
    ds.Set(3, Tr(MSTR_DSEC_COST),        std::string());
    ds.Set(4, Tr(MSTR_DSEC_NAME),        name);
    return ds;
}

static DetailSections CollectActiveDetailSections() {
    DetailSections ds;
    if (!g_screenMgr) return ds;
    nav::Screen* top = g_screenMgr->Top();
    if (!top) return ds;

    // 1. Blacksmith Upgrade / Socket / Unsocket (obj_bsupgrade)
    if (top == &g_bsupgradeScreen) return BuildBsuDetailSections(BsuInstId());

    // 2. Inventory / Equip Artifact / Equip Spell Gem (obj_itemmenu)
    if (top == &g_itemMenuScreen.screen) return BuildItemMenuDetailSections(GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_itemmenu));

    // 3. View Artifact popup (obj_artifactview)
    if (top == &g_artifactViewScreen) {
        double id = ArtifactViewInstId();
        double artInst = (id > 0) ? ReadInstanceReal(g_savedSelf, g_savedOther, id, "art", -1.0) : -1.0;
        if (artInst > 100000.0) {
            RValue artRv; MakeRealRValue(&artRv, artInst);
            std::string name = CallInvItemScript(g_fn_inv_ItemGetName, artRv);
            if (name.empty()) name = ResolveItemInstanceName(artInst);
            int tier = (int)ReadInstanceReal(g_savedSelf, g_savedOther, artInst, "tier", 0);
            std::string owner = ReadArtifactOwnerText(artInst);
            std::string qtyOwner;
            if (tier >= 1) qtyOwner = std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
            if (!owner.empty()) qtyOwner += (qtyOwner.empty() ? "" : ". ") + owner;
            ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), ReadArtifactStatsText(artInst));
            ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyOwner);
            ds.Set(3, Tr(MSTR_DSEC_COST),        std::string());
            ds.Set(4, Tr(MSTR_DSEC_NAME),        name);
        }
        return ds;
    }

    // 4. Loot / Artifact / Material Popup (obj_artifactbox)
    if (top == &g_artboxScreen.screen) return BuildArtboxDetailSections(GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_artifactbox));

    // 5. Blacksmith Forge (obj_bsforge)
    if (top == &g_forgeScreen.screen) {
        double id = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_bsforge);
        if (id > 0) {
            int sel = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1);
            std::string name = ReadPagedArrayEntry(id, "menuText", 1, 30, sel);
            ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), ListDesc(id, "rstr"));
            ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    std::string());
            ds.Set(3, Tr(MSTR_DSEC_COST),        ForgeHeader(id));
            ds.Set(4, Tr(MSTR_DSEC_NAME),        name);
        }
        return ds;
    }

    // 6. Enchanter Craft Spell Gem (obj_gemcraft)
    if (top == &g_gemcraftScreen.screen) {
        double id = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_gemcraft);
        if (id > 0) {
            std::string rstr = ListDesc(id, "rstr");
            int sel  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1);
            int page = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pageSelected", 1);
            int per  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "itemsperpage", 18);
            std::string name = ReadPagedArrayEntry(id, "menuText", page < 1 ? 1 : page, per < 1 ? 18 : per, sel < 1 ? 1 : sel);
            ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), rstr);
            ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    std::string());
            ds.Set(3, Tr(MSTR_DSEC_COST),        GemCraftHeader(id));
            ds.Set(4, Tr(MSTR_DSEC_NAME),        !name.empty() ? name : rstr);
        }
        return ds;
    }

    // 7. Manage Spell Gems (obj_equipspellgems, stage 0)
    if (top == &g_equipGemsScreen) {
        double id = EgInstId();
        if (id > 0 && (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0) == 0) {
            int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1);
            int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pageSelected", 1);
            int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "spellsperpage", 18);
            double gemInst = ReadPagedItemRef(id, "spells", page < 1 ? 1 : page, perPage < 1 ? 18 : perPage, sel < 1 ? 1 : sel);
            if (gemInst > 100000.0) {
                std::string nm = ResolveItemInstanceName(gemInst);
                std::string gc = ResolveSpellGemClass(gemInst);
                if (!gc.empty() && nm.find(gc) == std::string::npos) nm += ", " + gc;
                int chg  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "charges", -1);
                int chgM = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gemInst, "charges_max", -1);
                std::string qtyStr;
                if (chg >= 0 && chgM > 0) qtyStr = std::string(Tr(MSTR_WORD_CHARGES)) + ": " + TrPosOf(chg, chgM);
                ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), ListDesc(id, "str"));
                ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyStr);
                ds.Set(3, Tr(MSTR_DSEC_COST),        std::string());
                ds.Set(4, Tr(MSTR_DSEC_NAME),        nm);
            }
        }
        return ds;
    }

    // 8. Shops (obj_shop) & Vendor Shop (obj_vendorshop)
    if (top == &g_shopScreen.screen) return BuildShopDetailSections(GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_shop));
    if (top == &g_b7Vendor.screen) {
        double id = Batch3Inst(g_objIdx_vendorshop);
        if (id > 0) {
            Batch4Page p = VendorPage(id);
            double item = ReadPagedItemRef(id, "items", p.page, p.perPage, p.sel);
            std::string name;
            std::string qtyStr;
            if (item > 100000.0) {
                RValue el; MakeRealRValue(&el, item);
                name = B5Clean(CallInvItemScript(g_fn_inv_ItemGetName, el));
                double q = ReadInstanceReal(g_savedSelf, g_savedOther, item, "quantity", 1.0);
                if (q >= 1.0) qtyStr = TrFmt(MSTR_QUANTITY_LBL, B5Num(q));
            }
            std::string price = VendorPrice(id);
            ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), B5InstText(id, "desc"));
            ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyStr);
            ds.Set(3, Tr(MSTR_DSEC_COST),        price.empty() ? std::string() : TrFmt(MSTR_COSTS_EACH_RES, price));
            ds.Set(4, Tr(MSTR_DSEC_NAME),        name);
        }
        return ds;
    }

    // 9. Batch 4 Blacksmith / Enchanter item lists (Brand, Salvage, Etch, Grind Stone, Transmute Gem)
    for (Batch4ItemList* L : g_b4ItemLists) {
        if (top == &L->screen) {
            double id = Batch3Inst(*L->objIdx);
            if (id > 0) {
                Batch4Page p = Batch4ItemPage(id);
                double item = ReadPagedItemRef(id, L->arrName, p.page, p.perPage, p.sel);
                if (item > 100000.0) {
                    std::vector<std::string> tags;
                    std::string detail;
                    if (L->describe) L->describe(item, tags, detail);
                    std::string qtyTags;
                    for (const std::string& tg : tags) {
                        if (!tg.empty()) qtyTags += (qtyTags.empty() ? "" : ", ") + tg;
                    }
                    int tier = InstanceVarExists(g_savedSelf, g_savedOther, item, "tier")
                        ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, item, "tier", 0) : 0;
                    if (tier >= 1) qtyTags += (qtyTags.empty() ? "" : ", ") + std::string(Tr(MSTR_TIER_WORD)) + " " + std::to_string(tier);
                    ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), detail);
                    ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyTags);
                    ds.Set(3, Tr(MSTR_DSEC_COST),        std::string());
                    ds.Set(4, Tr(MSTR_DSEC_NAME),        Batch4ItemName(item));
                }
            }
            return ds;
        }
    }

    // 10. Enchanter Spell Enchant / Disenchant (obj_spellenchant / obj_spelldisenchant)
    if (top == &g_b4SpellEnchant.screen || top == &g_b4SpellDisenchant.screen) {
        Batch4GemMod* M = (top == &g_b4SpellEnchant.screen) ? &g_b4SpellEnchant : &g_b4SpellDisenchant;
        double id = Batch3Inst(*M->objIdx);
        if (id > 0) {
            int stage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "stage", 0.0);
            Batch4Page p = Batch4ItemPage(id);
            double gem = ReadPagedItemRef(id, "items", p.page, p.perPage, p.sel);
            if (stage == 0 && gem > 100000.0) {
                int chg  = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gem, "charges", -1);
                int chgM = (int)ReadInstanceReal(g_savedSelf, g_savedOther, gem, "charges_max", -1);
                std::string qtyStr = (chg >= 0 && chgM > 0) ? (std::string(Tr(MSTR_WORD_CHARGES)) + ": " + TrPosOf(chg, chgM)) : std::string();
                ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), Batch4GemDetail(gem, false));
                ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    qtyStr);
                ds.Set(3, Tr(MSTR_DSEC_COST),        GemModStageHeader(M, 0));
                ds.Set(4, Tr(MSTR_DSEC_NAME),        Batch4ItemName(gem));
            } else if (stage > 0) {
                int ppage, ppages, pper, ponPage, psel;
                Batch4PropPage(M, id, ppage, ppages, pper, ponPage, psel);
                int idx = (ppage - 1) * pper + psel;
                std::string pname = M->enchant
                    ? ReadPagedArrayEntry(id, "properties_name", ppage, pper, psel)
                    : ReadPagedArrayEntry(id, "properties", 1, 30, psel);
                std::string pdesc = M->enchant ? ReadPagedArrayEntry(id, "properties_desc", ppage, pper, psel) : std::string();
                (void)idx;
                ds.Set(1, Tr(MSTR_DSEC_DESCRIPTION), !pdesc.empty() ? pdesc : pname);
                ds.Set(2, Tr(MSTR_DSEC_QUANTITY),    std::string());
                ds.Set(3, Tr(MSTR_DSEC_COST),        GemModStageHeader(M, 1));
                ds.Set(4, Tr(MSTR_DSEC_NAME),        pname);
            }
        }
        return ds;
    }

    // 11. Bestiary & Summoning Brazier (obj_library_beastiary)
    if (top == &g_bestiaryScreen.screen) {
        return BuildBestiaryDetailSections(GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_beastiary));
    }

    // 12. Party Creature Menu (obj_menu -> Creatures)
    if (top == &g_menuScreen) {
        double id = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_menu);
        if (id > 0 && MenuTitleMatches(MenuTitle(id), "L_MENU_TITLE_CREATURES", "Creatures")) {
            int csel = (int)ReadGlobalReal("critselected", 1.0);
            if (csel < 1) csel = 1;
            return BuildCreatureDetailSections(PartyCreatureInst(csel));
        }
        return ds;
    }

    // 13. Battle Inspect (obj_inspect)
    if (top == &g_inspectScreen) {
        double id = InspectInstId();
        double crit = (id > 0) ? ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0) : -1.0;
        return BuildCreatureDetailSections(crit, id);
    }

    // 14. Standalone Creature Sheet (obj_critsheet)
    if (top == &g_critSheetScreen.screen) {
        double id = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_critsheet);
        double crit = (id > 0) ? ReadInstanceReal(g_savedSelf, g_savedOther, id, "crit", -1.0) : -1.0;
        return BuildCreatureDetailSections(crit);
    }

    // 15. Level Match (obj_levelmatch)
    if (top == &g_levelMatchScreen) {
        double id = LevelMatchInstId();
        if (id > 0) {
            int page    = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "pageSelected", 1.0);
            int perPage = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "critsperpage", 10.0);
            int sel     = (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0);
            if (page < 1) page = 1;
            if (perPage < 1) perPage = 10;
            if (sel < 1) sel = 1;
            return BuildCreatureDetailSections(LevelMatchCritForSlot(id, page, perPage, sel));
        }
        return ds;
    }

    // 16. Menagerie & Fusion creature lists (Deposit, Withdraw, Release, Lock, Breeding)
    if (top == &g_stableDepositScreen) {
        double id = StableDepositInstId();
        int sel = (id > 0) ? (int)ReadInstanceReal(g_savedSelf, g_savedOther, id, "menuSelected", 1.0) : 1;
        return BuildCreatureDetailSections(id > 0 ? StableDepositCritAt(id, sel < 1 ? 1 : sel) : -1.0);
    }
    if (top == &g_stableWithdrawScreen) {
        double id = StableWithdrawInstId();
        if (id > 0) {
            Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
            return BuildCreatureDetailSections(GlobalStableCritAt((p.page - 1) * p.perPage + p.sel));
        }
        return ds;
    }
    if (top == &g_stableReleaseScreen) {
        double id = StableReleaseInstId();
        if (id > 0) {
            Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
            return BuildCreatureDetailSections(GlobalStableCritAt((p.page - 1) * p.perPage + p.sel));
        }
        return ds;
    }
    if (top == &g_stableLockScreen) {
        double id = StableLockInstId();
        if (id > 0) {
            Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
            return BuildCreatureDetailSections(InstArrayCritAt(id, "crits", (p.page - 1) * p.perPage + p.sel));
        }
        return ds;
    }
    if (top == &g_breedingScreen) {
        double id = BreedingInstId();
        if (id > 0 && BreedingStage(id) < 3) {
            Batch3Page p = Batch3ReadPage(id, "critsperpage", "critsonpage");
            return BuildCreatureDetailSections(InstArrayCritAt(id, "crits", (p.page - 1) * p.perPage + p.sel));
        }
        return ds;
    }

    return ds;
}

static void HandleDetailSectionAction(ModAction act, const ModConfig& cfg) {
    DetailSections ds = CollectActiveDetailSections();
    if (act == MOD_ACT_DETAIL_LIST) {
        std::string keyNames[4];
        for (int i = 0; i < 4; ++i) {
            keyNames[i] = FormatKeyBindingSpoken(cfg.keys[(ModAction)((int)MOD_ACT_DETAIL_1 + i)]);
        }
        std::string msg = FormatDetailSectionListSpoken(ds, keyNames);
        SpeakText(msg.c_str(), true);
        return;
    }
    int slot = ((int)act - (int)MOD_ACT_DETAIL_1) + 1;
    std::string msg = FormatDetailSectionSpoken(ds, slot);
    SpeakText(msg.c_str(), true);
}

// True when a kernel screen owns the given object index (so the legacy B-scan must not adopt it as
// the active menu). Covers the bespoke ports plus any list-screen descriptor that can currently claim.
static bool NavOwnsObject(int objIdx) {
    if (!g_navEnabled || objIdx < 0) return false;
    if (NavOwnsSpecChooser() && objIdx == g_objIdx_specchoose)     return true;
    if (NavOwnsLanguage()    && objIdx == g_objIdx_languagechoose) return true;
    if (NavOwnsMenu()        && objIdx == g_objIdx_menu)           return true;
    if (objIdx == g_objIdx_royaltysheet    && ListClaims(&g_perksScreen))     return true;
    if (objIdx == g_objIdx_gemcraft        && ListClaims(&g_gemcraftScreen))  return true;
    // Always block legacy B-scan from reclaiming persistent hidden obj_library_beastiary /
    // obj_libraryparent (when showme=0 after closing Bestiary, legacy would otherwise blurt a creature!).
    if (objIdx == g_objIdx_beastiary       && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_beastiary) > 0) return true;
    // Always block legacy B-scan from stealing frame-0 screens before Draw_64 populates their fields
    // (prevents legacy from speaking garbage fallback / loop scratch vars like obj_shop.name).
    if (objIdx == g_objIdx_battlespellbook && SpellBookInstId() > 0)          return true;
    if (objIdx == g_objIdx_artifactbox     && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_artifactbox) > 0) return true;
    if (objIdx == g_objIdx_artifactview    && ArtifactViewInstId() > 0) return true;
    if (objIdx == g_objIdx_inspect         && InspectInstId() > 0)            return true;
    if (objIdx == g_objIdx_tutorialmsg     && TutorialInstId() > 0)           return true;
    if (objIdx == g_objIdx_achievemenu     && AchieveMenuInstId() > 0)        return true;
    if (objIdx == g_objIdx_shop            && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_shop) > 0) return true;
    if (objIdx == g_objIdx_gemmod          && GemModInstId() > 0)             return true;
    if (objIdx == g_objIdx_blessings       && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_blessings) > 0) return true;
    if (objIdx == g_objIdx_notebook        && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_notebook) > 0) return true;
    if (objIdx == g_objIdx_advancedoptions && AdvOptionsInstId() > 0) return true;
    if (objIdx == g_objIdx_victoryscreen   && VictoryInstId() > 0) return true;
    if (objIdx == g_objIdx_titleMenu       && TitleMenuInstId() > 0 && !TitleMenuYieldsToOverlay()) return true;
    if (objIdx == g_objIdx_credits         && CreditsInstId() > 0) return true;
    if (objIdx == g_objIdx_splashhelper    && SplashInstId() > 0 && !SplashYieldsToLanguage()) return true;
    if (objIdx == g_objIdx_gatemenu        && GateMenuInstId() > 0) return true;
    if (objIdx == g_objIdx_famescreen      && FameScreenInstId() > 0) return true;
    if (objIdx == g_objIdx_keno            && KenoInstId() > 0) return true;
    if (objIdx == g_objIdx_scratchcard     && ScratchCardInstId() > 0) return true;
    if (objIdx == g_objIdx_boardgame       && BoardGameInstId() > 0) return true;
    if ((objIdx == g_objIdx_slot1 || objIdx == g_objIdx_slotparent) && SlotMachineInstId() > 0) return true;
    if (objIdx == g_objIdx_creaturebattlemenu && BattleMenuInstId() > 0) return true;
    if (objIdx == g_objIdx_confirmflee        && ConfirmFleeInstId() > 0) return true;
    if (objIdx == g_objIdx_reorder            && ReorderInstId() > 0) return true;
    if (objIdx == g_objIdx_creatureselector   && CreatureSelectorInstId() > 0) return true;
    if (objIdx == g_objIdx_levelmatch         && LevelMatchInstId() > 0) return true;
    if (objIdx == g_objIdx_renameselect       && RenameSelectInstId() > 0) return true;
    if (objIdx == g_objIdx_specswitch         && SpecSwitchInstId() > 0) return true;
    if (objIdx == g_objIdx_summoncreature     && SummonCreatureInstId() > 0) return true;
    if (objIdx == g_objIdx_summonconfirm      && SummonConfirmInstId() > 0) return true;
    if (objIdx == g_objIdx_breeding_choose    && BreedingInstId() > 0) return true;
    if (objIdx == g_objIdx_fusecolorswap      && FuseColorInstId() > 0) return true;
    if (objIdx == g_objIdx_stabledeposit      && StableDepositInstId() > 0) return true;
    if (objIdx == g_objIdx_stablewithdraw     && StableWithdrawInstId() > 0) return true;
    if (objIdx == g_objIdx_stablegroups       && StableGroupsInstId() > 0) return true;
    if (objIdx == g_objIdx_stablerelease      && StableReleaseInstId() > 0) return true;
    if (objIdx == g_objIdx_stablerelease2     && StableRelease2InstId() > 0) return true;
    if (objIdx == g_objIdx_stablelock         && StableLockInstId() > 0) return true;
    if (Batch4ScreenOwns(objIdx)) return true;
    if (Batch5ScreenOwns(objIdx)) return true;
    if (Batch6ScreenOwns(objIdx)) return true;
    if (Batch7ScreenOwns(objIdx)) return true;
    if (Batch8ScreenOwns(objIdx)) return true;
    if (objIdx == g_objIdx_itemmenu        && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_itemmenu) > 0) return true;
    if (objIdx == g_objIdx_equipspellgems  && EgInstId() > 0)                 return true;
    if (objIdx == g_objIdx_bsupgrade       && BsuInstId() > 0)                return true;
    if (objIdx == g_objIdx_anointments     && ListClaims(&g_anointmentsScreen)) return true;
    if (objIdx == g_objIdx_mastery         && ListClaims(&g_masteryScreen))   return true;
    if (objIdx == g_objIdx_achievefilter   && ListClaims(&g_achieveFilterScreen)) return true;
    if ((objIdx == g_objIdx_lasthistory || objIdx == g_objIdx_history) && NavOwnsHistory()) return true;
    if (objIdx == g_objIdx_codex           && ListClaims(&g_codexScreen))     return true;
    if (objIdx == g_objIdx_blessinglist    && ListClaims(&g_blessingScreen))  return true;
    if (objIdx == g_objIdx_bsforge         && ListClaims(&g_forgeScreen))     return true;
    if (objIdx == g_objIdx_critsheet       && ListClaims(&g_critSheetScreen)) return true;
    // obj_libraryparent shares the bestiary's instId — always block legacy B-scan on it too.
    if (objIdx == g_objIdx_libraryparent   && GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_libraryparent) > 0) return true;
    return false;
}

// True when the active kernel screen should silence the legacy A1 menu handler.
// obj_menu stays alive at layer 5 behind sub-screens opened from the Main Menu — if an un-ported
// legacy sub-screen is currently active on top of obj_menu, do NOT silence it.
static inline bool KernelScreenSuppressesLegacy(int activeObjIdx) {
    if (!g_navEnabled || !g_screenMgr) return false;
    nav::Screen* top = g_screenMgr->Top();
    if (!top) return false;
    if (top == &g_menuScreen && activeObjIdx >= 0 && activeObjIdx != g_objIdx_menu)
        return false;
    return true;
}

// Helper: case-insensitive strstr
static const char* stristr(const char* haystack, const char* needle) {
    if (!haystack || !needle) return NULL;
    size_t nlen = strlen(needle);
    if (nlen == 0) return haystack;
    for (; *haystack; haystack++) {
        if (_strnicmp(haystack, needle, nlen) == 0) return haystack;
    }
    return NULL;
}

// Helper: look up spec info by name (tries className match, then substring in style text)
// Returns the style description, or NULL if not found
static const char* LookupSpecStyle(const char* name) {
    if (!name || !name[0]) return NULL;
    // Try exact className match first (case-insensitive)
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, name) == 0) {
            return g_specData[i].style;
        }
    }
    // Try substring search in style text (e.g. "Animatus" appears in Animator's style)
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (stristr(g_specData[i].style, name)) {
            return g_specData[i].style;
        }
    }
    return NULL;
}

// Helper: get the class name for a spec by creature/race name
static const char* LookupSpecClassName(const char* name) {
    if (!name || !name[0]) return NULL;
    // Try exact className match first
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, name) == 0) {
            return g_specData[i].className;
        }
    }
    // Try substring search in style text
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (stristr(g_specData[i].style, name)) {
            return g_specData[i].className;
        }
    }
    return NULL;
}

// Helper: get room name for room index
static const char* GetRoomName(CInstance* self, CInstance* other, int roomIdx) {
    if (!g_fn_room_get_name || roomIdx < 0) return NULL;
    RValue arg;
    MakeRealRValue(&arg, (double)roomIdx);
    RValue r;
    memset(&r, 0, sizeof(r));
    g_fn_room_get_name(r, self, other, 1, &arg);
    return RValueToString(r);
}

// Helper: find object index by name (searches all objects)
static int FindObjectByName(CInstance* self, CInstance* other, const char* targetName) {
    if (!g_fn_object_get_name) return -1;
    for (int i = 0; i < g_scanMaxObj; i++) {
        RValue arg;
        MakeRealRValue(&arg, (double)i);
        RValue r;
        memset(&r, 0, sizeof(r));
        g_fn_object_get_name(r, self, other, 1, &arg);
        const char* n = RValueToString(r);
        if (n && strcmp(n, targetName) == 0) return i;
    }
    return -1;
}

// Helper: probe an instance for many variable names, log all that exist
// Returns count of variables found
static int ProbeInstanceVariables(CInstance* self, CInstance* other, double instId, const char* objName) {
    if (!g_fn_variable_instance_exists || !g_fn_variable_instance_get || instId <= 0) return 0;

    // Comprehensive list of likely variable names
    const char* varNames[] = {
        // Common GM built-ins
        "id", "object_index", "x", "y", "visible", "depth",
        // Selection/cursor
        "selection", "selected", "cursor", "index", "menu_index",
        "sel", "sel_index", "cur", "pos", "current",
        "current_selection", "current_index", "highlight",
        // Menu content
        "title", "menu_title", "header", "header_text", "text",
        "display_text", "label", "name", "description", "desc",
        // Menu items/lists
        "items", "options", "list", "menu_items", "entries",
        "item_list", "option_list", "choices", "buttons",
        "items_count", "item_count", "count", "num_items", "size",
        // State
        "state", "current_state", "game_state", "menu_state",
        "active", "open", "is_open", "enabled", "initialized",
        "mode", "phase", "step", "status",
        // Dialog/text
        "dialog", "dialog_text", "message", "msg", "string",
        "display", "content", "body",
        // Page/scroll
        "page", "current_page", "scroll", "scroll_y", "offset",
        "max_scroll", "page_size", "pages",
        // DS structures
        "ds_list", "ds_map", "map", "data", "menu_data",
        "menu_list", "menu_map",
        // Game-specific guesses
        "save_slots", "slot", "file", "files",
        "cloud", "credits", "privacy",
        "menu_id", "menu_type", "type",
        // Title menu specific
        "option_names", "option_count", "menu_options",
        "selected_option", "selected_item", "selected_text",
    };

    int found = 0;
    DebugLog("--- Probing %s (instId=%.0f) ---", objName, instId);
    for (int i = 0; i < (int)(sizeof(varNames)/sizeof(varNames[0])); i++) {
        if (!InstanceVarExists(self, other, instId, varNames[i])) continue;

        RValue getArgs[2];
        MakeRealRValue(&getArgs[0], instId);
        RefString ref;
        MakeStringRValue(&getArgs[1], &ref, varNames[i]);
        RValue val;
        memset(&val, 0, sizeof(val));
        g_fn_variable_instance_get(val, self, other, 2, getArgs);
        LogRValue("  .", varNames[i], val);
        found++;
    }
    DebugLog("  Total: %d variables found on %s", found, objName);
    return found;
}

// Resolve a live GameMaker CInstance* from an instance ID (>= 100000) or object index (< 100000)
// using the exact CInstanceIterator pair called by variable_instance_get (0x7940290 / 0x79404d0).
// Validates the returned pointer and live-instance marker (+0x7C == 1) before returning.
static CInstance* ResolveInstancePtr(CInstance* self, CInstance* other, int idOrObj) {
    if (!g_fn_inst_iter_init || !g_fn_inst_iter_first || idOrObj < 0) return NULL;
    alignas(16) unsigned char iterBuf[128];
    memset(iterBuf, 0, sizeof(iterBuf));
    g_fn_inst_iter_init(iterBuf, idOrObj, self, other, false);
    CInstance* inst = g_fn_inst_iter_first(iterBuf);
    if (!inst || !IsReadablePtr(inst, 0x100)) return NULL;
    if (*(int*)((BYTE*)inst + 0x7C) != 1) return NULL;
    return inst;
}

// ============================================================
// Navigation system headers (POI, audio beacon, pathfinding)
// ============================================================
#include "pathfinder.h"
#include "audio_beacon.h"
#include "poi_system.h"
#include "poi_audio.h"
#include "navigation_grid.h"

// Returns true if objIdx is an overworld/castle/realm prop, NPC, or POI rather than a UI screen.
// Verified across all 1,160 objects in SiralimUltimate.exe: zero UI menus inherit from these world
// parents, whereas props like obj_divinationcandle (child of obj_castledebris -> obj_debris) carry
// persistent cursor fields (itemSelected/pageSelected) to remember last state across menu opens.
static bool IsWorldPropObject(CInstance* self, CInstance* other, int objIdx, const char* objName) {
    if (objIdx < 0) return false;
    if (objIdx == g_objIdx_divinationcandle || objIdx == g_objIdx_debris ||
        objIdx == g_objIdx_castledebris || objIdx == g_objIdx_decoration ||
        objIdx == g_objIdx_interact || objIdx == g_objIdx_npc ||
        objIdx == g_objIdx_npc_ngp || objIdx == g_objIdx_wall ||
        objIdx == g_objIdx_ground || objIdx == g_objIdx_player ||
        objIdx == g_objIdx_creature || objIdx == g_objIdx_collision) {
        return true;
    }
    if (objName && strcmp(objName, "obj_divinationcandle") == 0) return true;
    for (int i = 0; i < NUM_STATIC_POI_DEFS; i++) {
        if (g_staticPoiDefs[i].objIndex == objIdx) return true;
    }
    for (int i = 0; i < g_npcTypeCount; i++) {
        if (g_npcTypes[i].objIndex == objIdx) return true;
    }
    for (int i = 0; i < g_portalTypeCount; i++) {
        if (g_portalTypes[i].objIndex == objIdx) return true;
    }
    if (g_fn_object_is_ancestor) {
        const int worldParents[] = {
            g_objIdx_debris, g_objIdx_castledebris, g_objIdx_decoration,
            g_objIdx_interact, g_objIdx_npc, g_objIdx_npc_ngp, g_objIdx_wall
        };
        for (int p = 0; p < (int)(sizeof(worldParents) / sizeof(worldParents[0])); p++) {
            int par = worldParents[p];
            if (par < 0 || par == objIdx) continue;
            RValue args[2];
            MakeRealRValue(&args[0], (double)objIdx);
            MakeRealRValue(&args[1], (double)par);
            RValue res;
            memset(&res, 0, sizeof(res));
            g_fn_object_is_ancestor(res, self, other, 2, args);
            if (RValueToDouble(res) > 0.5) return true;
        }
    }
    return false;
}

// Player facing enum (obj_player.dir: 0=south, 2=north, 4=east, 6=west), -1 if unknown.
static int PlayerFacingDeg() {
    if (g_objIdx_player < 0) return -1;
    double id = GetInstanceId(g_savedSelf, g_savedOther, g_objIdx_player);
    if (id <= 0) return -1;
    double d = ReadInstanceReal(g_savedSelf, g_savedOther, id, "dir", -1.0);
    return (d < 0) ? -1 : (int)d;
}

// Learn the NPC standing spot from a dialog's speaker name ("Nortah" -> "Menagerie").
// Accepts both ASCII uppercase and UTF-8 multibyte speaker names (Russian, Japanese, Korean, Chinese, etc.).
static void LearnNPCFromSpeaker(const std::string& speaker) {
    if (speaker.empty() || speaker.size() >= 64 || !g_playerPosValid) return;
    unsigned char c0 = (unsigned char)speaker[0];
    if (c0 < 0x80 && !(c0 >= 'A' && c0 <= 'Z')) return;
    const char* npcName = MapSpeakerToNPC(speaker.c_str());
    if (npcName) LearnInteractPointNear(npcName, g_playerX, g_playerY, PlayerFacingDeg());
}

// ============================================================
// Input handling — keyboard polling with edge detection
// ============================================================

// ============================================================
// Creature stats reading — announces party creature HP when = is pressed
// ============================================================

static void ReadCreatureStats(CInstance* self, CInstance* other) {
    if (g_objIdx_creature < 0) {
        SpeakText(Tr(MSTR_NO_CRIT_DATA));
        return;
    }

    RValue argObj;
    MakeRealRValue(&argObj, (double)g_objIdx_creature);
    RValue r;
    memset(&r, 0, sizeof(r));
    g_fn_instance_number(r, self, other, 1, &argObj);
    int count = (int)RValueToDouble(r);
    if (count <= 0) {
        SpeakText(Tr(MSTR_NO_CRITS_FOUND));
        return;
    }

    static char statsBuf[4096];
    statsBuf[0] = '\0';
    int offset = 0;
    int partyCount = 0;

    // Read up to 6 party creatures (slots 1-6, player's team)
    for (int i = 0; i < count && partyCount < 12; i++) {
        RValue findArgs[2];
        MakeRealRValue(&findArgs[0], (double)g_objIdx_creature);
        MakeRealRValue(&findArgs[1], (double)i);
        RValue instR;
        memset(&instR, 0, sizeof(instR));
        g_fn_instance_find(instR, self, other, 2, findArgs);
        double instId = RValueToDouble(instR);
        if (instId <= 0) continue;

        double slot = ReadInstanceReal(self, other, instId, "slot", -1);
        if (slot < 1 || slot > 6) continue; // only player's party (slots 1-6)

        const char* name = ReadInstanceString(self, other, instId, "nickname");
        if (!name || !name[0]) name = ReadInstanceString(self, other, instId, "name");
        if (!name || !name[0]) name = Tr(MSTR_WORD_UNKNOWN);

        const char* raceName = ReadInstanceString(self, other, instId, "race");
        const char* className = ReadInstanceString(self, other, instId, "class");

        double hp = ReadInstanceReal(self, other, instId, "shown_hp", 0);
        double maxhp = ReadInstanceReal(self, other, instId, "maxhp", 0);
        double dead = ReadInstanceReal(self, other, instId, "dead", 0);
        double att = ReadInstanceReal(self, other, instId, "shown_att", -1);
        double intel = ReadInstanceReal(self, other, instId, "shown_int", -1);
        double def = ReadInstanceReal(self, other, instId, "shown_def", -1);
        double spd = ReadInstanceReal(self, other, instId, "shown_spd", -1);
        double lvl = ReadInstanceReal(self, other, instId, "level", -1);

        // Build creature stat line
        offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, "%s", name);

        if (raceName && raceName[0])
            offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, ", %s", raceName);
        if (className && className[0])
            offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " %s", className);
        if (lvl >= 0)
            offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, ", %s %.0f", Tr(MSTR_WORD_LEVEL), lvl);

        if (dead > 0) {
            offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, ": %s. ", Tr(MSTR_WORD_DEAD));
        } else {
            offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, ":");
            if (maxhp > 0) {
                std::string hpOf = TrPosOf((int)(hp + 0.5), (int)(maxhp + 0.5));
                offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " %s %s.", hpOf.c_str(), Tr(MSTR_WORD_HP));
            } else if (hp > 0) {
                offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " %.0f %s.", hp, Tr(MSTR_WORD_HP));
            }
            if (att >= 0)
                offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " %s %.0f.", Tr(MSTR_STAT_ATTACK), att);
            if (intel >= 0)
                offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " %s %.0f.", Tr(MSTR_STAT_INTELLIGENCE), intel);
            if (def >= 0)
                offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " %s %.0f.", Tr(MSTR_STAT_DEFENSE), def);
            if (spd >= 0)
                offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " %s %.0f.", Tr(MSTR_STAT_SPEED), spd);
            offset += snprintf(statsBuf + offset, sizeof(statsBuf) - offset, " ");
        }

        // In debug mode, dump all variable names for this creature (first one only)
        if (g_debugMode && partyCount == 0 && g_fn_variable_instance_get_names) {
            RValue gnArg;
            MakeRealRValue(&gnArg, instId);
            RValue gnResult;
            memset(&gnResult, 0, sizeof(gnResult));
            g_fn_variable_instance_get_names(gnResult, self, other, 1, &gnArg);
            if (gnResult.kind == KIND_ARRAY && gnResult.ptr && IsReadablePtr(gnResult.ptr, 16)) {
                unsigned char* gnBytes = (unsigned char*)gnResult.ptr;
                RValue* gnArr = *(RValue**)(gnBytes + 8);
                if (gnArr) {
                    LogMsg("[CREATURE VARS] Slot %.0f (%s):", slot, name);
                    for (int vi = 0; vi < 200; vi++) {
                        if (!IsReadablePtr(&gnArr[vi], sizeof(RValue))) break;
                        if (gnArr[vi].kind != KIND_STRING) break;
                        const char* vn = RValueToString(gnArr[vi]);
                        if (!vn) break;
                        RValue getArgs[2];
                        MakeRealRValue(&getArgs[0], instId);
                        RefString ref;
                        MakeStringRValue(&getArgs[1], &ref, vn);
                        RValue val;
                        memset(&val, 0, sizeof(val));
                        g_fn_variable_instance_get(val, self, other, 2, getArgs);
                        LogRValue("  .", vn, val);
                    }
                }
            }
        }

        partyCount++;
    }

    if (partyCount > 0) {
        SpeakText(statsBuf);
        DebugLog("Creature stats: %s", statsBuf);
    } else {
        SpeakText(Tr(MSTR_NO_PARTY_CRITS));
    }
}

// Central language switcher: applies a new global.language code across mod_i18n,
// invalidates all localized CSV and game-token caches, updates Graph Navigator wording,
// and forces fresh POI localization on next scan.
static void ApplyModLanguage(const char* langCode) {
    if (!langCode || !langCode[0]) return;
    if (strcmp(langCode, g_gameLanguageCode) == 0 && g_languageDetected) return;

    const LanguageInfo* info = FindLanguageByCode(langCode);
    strncpy(g_gameLanguageCode, langCode, sizeof(g_gameLanguageCode) - 1);
    g_gameLanguageCode[sizeof(g_gameLanguageCode) - 1] = '\0';
    g_gameLanguageId  = info ? info->pickerSlot : 1;
    g_gameLanguageCol = info ? info->csvCol : 2;
    g_languageDetected = true;

    SetModLanguageByCode(g_gameLanguageCode);
    SyncNavigatorLanguage();
    g_specScreen.ScreenName = Tr(MSTR_CHOOSE_SPEC);
    g_langScreen.ScreenName = Tr(MSTR_CHOOSE_LANG);
    RefreshModMenuTitle();

    // Invalidate all localized CSV and token caches so names reload in the new language
    g_creatureNamesLoaded   = false;
    g_godNamesLoaded        = false;
    g_classNamesLoaded      = false;
    g_localSpecLoaded       = false;
    g_tutCsvLoaded          = false;
    g_decorationNamesLoaded = false;
    ClearGameTokenCache();

    // Force POI rescan so NPC/decoration/realm object display names refresh in the new language
    g_poisScanned = false;

    LogMsg("Game language applied: code=\"%s\" slot=%d col=%d (%s)",
        g_gameLanguageCode, g_gameLanguageId, g_gameLanguageCol,
        info ? info->name : "unknown->English");
}

// Probe global SpecArray and build runtime spec ID -> name mapping
// Get style text for a known spec class name
static const char* GetSpecStyle(const char* className) {
    if (!className) return NULL;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, className) == 0) {
            return g_specData[i].style;
        }
    }
    return NULL;
}

// Get flavor/description text for a known spec class name
static const char* GetSpecDesc(const char* className) {
    if (!className) return NULL;
    for (int i = 0; i < SPEC_COUNT; i++) {
        if (_stricmp(g_specData[i].className, className) == 0) {
            return g_specData[i].desc;
        }
    }
    return NULL;
}

// Spec class lookup by gameId — uses g_specData from spec_data.h
// g_specData order matches CSV file order = game internal spec IDs (1-based)
// So gameId N -> g_specData[N-1]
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

// ============================================================
// Mod Configuration, WndProc Input Isolation & In-Game Mod Settings (F2)
// ============================================================

static ModConfig g_modConfig;
static bool      g_modConfigLoaded = false;

static const char* GetModConfigPath() {
    static char path[MAX_PATH] = "";
    if (!path[0]) {
        GetModuleFileNameA(NULL, path, MAX_PATH);
        char* lastSlash = strrchr(path, '\\');
        if (lastSlash) strcpy(lastSlash + 1, "siralim_access_config.ini");
    }
    return path;
}

static void LoadModConfig() {
    if (g_modConfigLoaded) return;
    g_modConfigLoaded = true;
    const char* path = GetModConfigPath();
    bool loaded = LoadModConfigFile(path, g_modConfig);
    SetBeaconVolume(g_modConfig.beaconVolume);
    LogMsg("Mod config %s (%s): beaconVolume=%d%%",
           loaded ? "loaded" : "initialized to defaults", path, g_modConfig.beaconVolume);
}

static void SaveModConfig() {
    SetBeaconVolume(g_modConfig.beaconVolume);
    const char* path = GetModConfigPath();
    if (!SaveModConfigFile(path, g_modConfig)) {
        LogMsg("WARNING: Failed to save mod config to %s", path);
    }
}

// --- Win32 WndProc subclassing for complete input isolation while Mod Settings is open ---
struct ModMenuKeyEvent {
    int  vk;
    bool ctrl;
    bool shift;
    bool alt;
    bool isRepeat;
};

static HWND                    g_gameHwnd = NULL;
static WNDPROC                 g_origWndProc = NULL;
static volatile bool           g_modMenuOpen = false;
static volatile int            g_modMenuIgnoreVkUntilUp = 0;
static int                     g_modMenuOpenFrame = 0;
static int                     g_modMenuCloseCooldown = 0;
static std::mutex              g_modMenuKeyMx;
static std::vector<ModMenuKeyEvent> g_modMenuKeyQueue;
static std::vector<ModMenuKeyEvent> g_hotkeyQueue;

// Menu cursor & modal sub-states (main thread only)
static const int MODMENU_ITEM_BEACON_VOL = 0;
static const int MODMENU_ITEM_FIRST_KEY  = 1;
static const int MODMENU_ITEM_RESET_ALL  = MODMENU_ITEM_FIRST_KEY + MOD_ACT_COUNT;
static const int MODMENU_ITEM_CLOSE      = MODMENU_ITEM_RESET_ALL + 1;
static const int MODMENU_ITEM_COUNT      = MODMENU_ITEM_CLOSE + 1;

static int       g_modMenuIndex         = 0;
static bool      g_modMenuCapturing     = false;
static ModAction g_modMenuCaptureAction = MOD_ACT_MENU;
static bool      g_modMenuResetConfirm  = false;
static nav::Screen g_modMenuScreen;

static void RefreshModMenuTitle() {
    g_modMenuScreen.ScreenName = std::string(Tr(MSTR_MODMENU_TITLE)) + ". " + Tr(MSTR_MODMENU_HINT);
}

static void CallGameIoClear(CInstance* self, CInstance* other) {
    if (!g_fn_io_clear || !self) return;
    RValue res;
    memset(&res, 0, sizeof(res));
    g_fn_io_clear(res, self, other, 0, nullptr);
}

static HWND ResolveGameHwnd(CInstance* self, CInstance* other) {
    if (g_fn_window_handle && self) {
        RValue res;
        memset(&res, 0, sizeof(res));
        g_fn_window_handle(res, self, other, 0, nullptr);
        if ((res.kind & 0x1F) == KIND_PTR && res.ptr) {
            HWND h = (HWND)res.ptr;
            if (IsWindow(h)) return h;
        }
    }
    HWND fg = GetForegroundWindow();
    if (fg && IsWindow(fg)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid == GetCurrentProcessId()) return fg;
    }
    return NULL;
}

static LRESULT CALLBACK ModMenuWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCDESTROY) {
        WNDPROC orig = g_origWndProc;
        g_origWndProc = NULL;
        g_gameHwnd = NULL;
        if (orig) return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    if (g_modMenuOpen) {
        // Keep Windows Alt+Tab and Alt+F4 working normally
        if ((msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) &&
            (wParam == VK_TAB || wParam == VK_F4)) {
            if (g_origWndProc) return CallWindowProcW(g_origWndProc, hwnd, msg, wParam, lParam);
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            int vk = (int)(wParam & 0xFF);
            if (vk == g_modMenuIgnoreVkUntilUp) {
                return 0; // swallow the leftover WM_KEYDOWN from the opening hotkey press
            }
            if (!IsModifierVk(vk)) {
                ModMenuKeyEvent ev;
                ev.vk       = vk;
                ev.ctrl     = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                ev.shift    = (GetKeyState(VK_SHIFT)   & 0x8000) != 0;
                ev.alt      = (GetKeyState(VK_MENU)    & 0x8000) != 0;
                ev.isRepeat = (lParam & 0x40000000) != 0;
                std::lock_guard<std::mutex> lk(g_modMenuKeyMx);
                if (g_modMenuKeyQueue.size() < 64) g_modMenuKeyQueue.push_back(ev);
            }
            return 0;
        }
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            int vk = (int)(wParam & 0xFF);
            if (vk == g_modMenuIgnoreVkUntilUp) {
                g_modMenuIgnoreVkUntilUp = 0;
            }
            return 0;
        }
        if (msg == WM_CHAR || msg == WM_SYSCHAR) {
            return 0;
        }
    } else if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        // Observe fresh key-downs for gameplay mod hotkeys using the exact same WM_KEYDOWN +
        // GetKeyState path that captures bindings inside Mod Settings (catches instant/synthetic
        // Fn keys, Numpad nav keys, and screen-reader pass-through keys that GetAsyncKeyState misses).
        // Do NOT swallow here so normal game keys (Backspace in text boxes, PageUp/PageDown in
        // Battle History, Home in Tutorials, etc.) continue working normally for the game.
        bool isRepeat = (lParam & 0x40000000) != 0;
        int vk = (int)(wParam & 0xFF);
        if (!isRepeat && !IsModifierVk(vk)) {
            ModMenuKeyEvent ev;
            ev.vk       = vk;
            ev.ctrl     = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            ev.shift    = (GetKeyState(VK_SHIFT)   & 0x8000) != 0;
            ev.alt      = (GetKeyState(VK_MENU)    & 0x8000) != 0;
            ev.isRepeat = false;
            std::lock_guard<std::mutex> lk(g_modMenuKeyMx);
            if (g_hotkeyQueue.size() < 32) g_hotkeyQueue.push_back(ev);
        }
    }

    if (g_origWndProc) return CallWindowProcW(g_origWndProc, hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void EnsureGameWndProcHooked(CInstance* self, CInstance* other) {
    if (g_gameHwnd && IsWindow(g_gameHwnd) && g_origWndProc) return;
    HWND hwnd = ResolveGameHwnd(self, other);
    if (!hwnd) return;
    WNDPROC prev = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)ModMenuWndProc);
    if (prev && prev != ModMenuWndProc) {
        g_gameHwnd = hwnd;
        g_origWndProc = prev;
        LogMsg("ModMenu: WndProc hook installed on HWND=%p", (void*)hwnd);
    }
}

static void UninstallGameWndProcHook() {
    if (g_gameHwnd && g_origWndProc && IsWindow(g_gameHwnd)) {
        SetWindowLongPtrW(g_gameHwnd, GWLP_WNDPROC, (LONG_PTR)g_origWndProc);
    }
    g_gameHwnd = NULL;
    g_origWndProc = NULL;
}

static void OpenModMenu(CInstance* self, CInstance* other) {
    LoadModConfig();
    EnsureGameWndProcHooked(self, other);
    {
        std::lock_guard<std::mutex> lk(g_modMenuKeyMx);
        g_modMenuKeyQueue.clear();
        g_hotkeyQueue.clear();
    }
    memset(g_keyPrev, 0, sizeof(g_keyPrev));
    g_modMenuIndex           = 0;
    g_modMenuCapturing       = false;
    g_modMenuResetConfirm    = false;
    g_modMenuIgnoreVkUntilUp = g_modConfig.keys[MOD_ACT_MENU].vk;
    g_modMenuOpenFrame       = g_frameCount;
    g_modMenuOpen            = true;
    RefreshModMenuTitle();
    CallGameIoClear(self, other);
    DebugLog("ModMenu: opened (hwnd=%p ignoreVk=%d)", (void*)g_gameHwnd, (int)g_modMenuIgnoreVkUntilUp);
}

static void CloseModMenu(CInstance* self, CInstance* other) {
    g_modMenuOpen            = false;
    g_modMenuCapturing       = false;
    g_modMenuResetConfirm    = false;
    g_modMenuIgnoreVkUntilUp = 0;
    g_modMenuCloseCooldown   = 6;
    {
        std::lock_guard<std::mutex> lk(g_modMenuKeyMx);
        g_modMenuKeyQueue.clear();
        g_hotkeyQueue.clear();
    }
    memset(g_keyPrev, 0, sizeof(g_keyPrev));
    CallGameIoClear(self, other);
    SpeakText(Tr(MSTR_MODMENU_CLOSED), true);
    DebugLog("ModMenu: closed");
}

static std::string ModMenuItemLabel(int idx) {
    if (idx == MODMENU_ITEM_BEACON_VOL) {
        return std::string(Tr(MSTR_MODMENU_BEACON_VOL)) + ", " + FormatBeaconVolumeValue(g_modConfig.beaconVolume);
    }
    if (idx >= MODMENU_ITEM_FIRST_KEY && idx < MODMENU_ITEM_FIRST_KEY + MOD_ACT_COUNT) {
        ModAction act = (ModAction)(idx - MODMENU_ITEM_FIRST_KEY);
        return std::string(Tr(ModActionNameId(act))) + ", " + FormatKeyBindingSpoken(g_modConfig.keys[act]);
    }
    if (idx == MODMENU_ITEM_RESET_ALL) {
        return std::string(Tr(MSTR_MODMENU_RESET_ALL));
    }
    return std::string(Tr(MSTR_MODMENU_CLOSE_ITEM));
}

static int g_modMenuSyncedIndex = -999;

static void ModMenuBuild(graph::GraphBuilder& b) {
    for (int i = 0; i < MODMENU_ITEM_COUNT; ++i) {
        graph::NodeVtable vt;
        vt.Announcements.push_back(graph::NodeAnnouncement(
            [i]() { return ModMenuItemLabel(i); }, graph::kind::Label));
        b.Add(graph::ControlId::Structural("modmenu:" + std::to_string(i)), vt);
    }
}

static void ModMenuSync(bool immediate) {
    if (!g_modMenuOpen || !g_navigator) return;
    if (g_modMenuIndex < 0) g_modMenuIndex = 0;
    if (g_modMenuIndex >= MODMENU_ITEM_COUNT) g_modMenuIndex = MODMENU_ITEM_COUNT - 1;
    if (!immediate && g_modMenuIndex == g_modMenuSyncedIndex) return;
    g_modMenuSyncedIndex = g_modMenuIndex;
    g_navigator->SyncToStructural(graph::ControlId::Structural("modmenu:" + std::to_string(g_modMenuIndex)));
}

static void RegisterModMenuScreen(nav::ScreenManager& mgr) {
    g_modMenuScreen.ScreenName     = std::string(Tr(MSTR_MODMENU_TITLE)) + ". " + Tr(MSTR_MODMENU_HINT);
    g_modMenuScreen.Layer          = 30; // topmost: above tutorials (25) and all game menus
    g_modMenuScreen.KeepStateOnPop = false;
    g_modMenuScreen.IsActive       = []() -> bool { return g_modMenuOpen; };
    g_modMenuScreen.Build          = [](graph::GraphBuilder& b) { ModMenuBuild(b); };
    g_modMenuScreen.OnPush         = []() { RefreshModMenuTitle(); g_modMenuSyncedIndex = -999; };
    g_modMenuScreen.OnFocus        = []() { ModMenuSync(true); };
    mgr.Register(&g_modMenuScreen);
}

static void AdjustModMenuBeaconVolume(int newVol) {
    newVol = ClampBeaconVolume(newVol);
    g_modConfig.beaconVolume = newVol;
    SaveModConfig();
    if (newVol > 0) RequestBeaconPreviewBeep(newVol);
    SpeakText(FormatBeaconVolumeValue(newVol).c_str(), true);
}

static void ProcessModMenuKeyEvent(const ModMenuKeyEvent& ev, CInstance* self, CInstance* other) {
    // 1. Key-capture mode for rebinding an action
    if (g_modMenuCapturing) {
        if (ev.isRepeat) return;
        if (ev.vk == VK_ESCAPE && !ev.ctrl && !ev.shift && !ev.alt) {
            g_modMenuCapturing = false;
            SpeakText(Tr(MSTR_MODMENU_CANCELLED), true);
            return;
        }
        ModAction act = g_modMenuCaptureAction;
        g_modMenuCapturing = false;
        if (ev.vk == VK_DELETE && !ev.ctrl && !ev.shift && !ev.alt) {
            g_modConfig.ResetKey(act);
            SaveModConfig();
            std::string msg = TrFmt(MSTR_MODMENU_RESET_ONE, Tr(ModActionNameId(act)),
                                    FormatKeyBindingSpoken(g_modConfig.keys[act]));
            SpeakText(msg.c_str(), true);
            return;
        }
        KeyBinding kb;
        kb.vk    = ev.vk;
        kb.ctrl  = ev.ctrl;
        kb.shift = ev.shift;
        kb.alt   = ev.alt;
        bool swapped = false;
        int conflict = g_modConfig.SetBinding(act, kb, &swapped);
        SaveModConfig();
        std::string actName = Tr(ModActionNameId(act));
        std::string keyName = FormatKeyBindingSpoken(kb);
        if (conflict >= 0) {
            std::string otherName = Tr(ModActionNameId((ModAction)conflict));
            std::string msg = TrFmt(swapped ? MSTR_MODMENU_BOUND_SWAPPED : MSTR_MODMENU_BOUND_UNBOUND,
                                    actName, keyName, otherName);
            SpeakText(msg.c_str(), true);
        } else {
            std::string msg = TrFmt(MSTR_MODMENU_BOUND, actName, keyName);
            SpeakText(msg.c_str(), true);
        }
        return;
    }

    // 2. Toggle/close with Escape or the currently bound Mod Menu key
    if (!ev.isRepeat) {
        const KeyBinding& menuKb = g_modConfig.keys[MOD_ACT_MENU];
        bool isMenuToggle = !menuKb.IsUnbound() &&
                            ev.vk == menuKb.vk && ev.ctrl == menuKb.ctrl &&
                            ev.shift == menuKb.shift && ev.alt == menuKb.alt;
        if (ev.vk == VK_ESCAPE && !ev.ctrl && !ev.shift && !ev.alt) {
            if (g_modMenuResetConfirm) {
                g_modMenuResetConfirm = false;
                SpeakText(Tr(MSTR_MODMENU_CANCELLED), true);
            } else {
                CloseModMenu(self, other);
            }
            return;
        }
        if (isMenuToggle) {
            CloseModMenu(self, other);
            return;
        }
    }

    // 3. Vertical navigation (interrupts immediately via Graph A11y navigator)
    if (ev.vk == VK_UP && !ev.ctrl && !ev.alt) {
        g_modMenuResetConfirm = false;
        if (g_modMenuIndex > 0) {
            g_modMenuIndex--;
            if (g_navigator) g_navigator->OnArrow(graph::Dir::Up);
        } else {
            SpeakText((ModMenuItemLabel(g_modMenuIndex) + ", " + TrPosOf(g_modMenuIndex + 1, MODMENU_ITEM_COUNT)).c_str(), true);
        }
        return;
    }
    if (ev.vk == VK_DOWN && !ev.ctrl && !ev.alt) {
        g_modMenuResetConfirm = false;
        if (g_modMenuIndex < MODMENU_ITEM_COUNT - 1) {
            g_modMenuIndex++;
            if (g_navigator) g_navigator->OnArrow(graph::Dir::Down);
        } else {
            SpeakText((ModMenuItemLabel(g_modMenuIndex) + ", " + TrPosOf(g_modMenuIndex + 1, MODMENU_ITEM_COUNT)).c_str(), true);
        }
        return;
    }
    if (ev.vk == VK_HOME && !ev.ctrl && !ev.alt) {
        if (g_modMenuIndex == MODMENU_ITEM_BEACON_VOL) {
            AdjustModMenuBeaconVolume(0);
        } else {
            g_modMenuResetConfirm = false;
            g_modMenuIndex = 0;
            if (g_navigator) g_navigator->OnEdge(graph::Dir::Up);
        }
        return;
    }
    if (ev.vk == VK_END && !ev.ctrl && !ev.alt) {
        if (g_modMenuIndex == MODMENU_ITEM_BEACON_VOL) {
            AdjustModMenuBeaconVolume(100);
        } else {
            g_modMenuResetConfirm = false;
            g_modMenuIndex = MODMENU_ITEM_COUNT - 1;
            if (g_navigator) g_navigator->OnEdge(graph::Dir::Down);
        }
        return;
    }

    // 4. Beacon volume slider controls (item 0)
    if (g_modMenuIndex == MODMENU_ITEM_BEACON_VOL) {
        int step = ev.shift ? 10 : 5;
        if (ev.vk == VK_LEFT && !ev.ctrl && !ev.alt) {
            AdjustModMenuBeaconVolume(g_modConfig.beaconVolume - step);
            return;
        }
        if (ev.vk == VK_RIGHT && !ev.ctrl && !ev.alt) {
            AdjustModMenuBeaconVolume(g_modConfig.beaconVolume + step);
            return;
        }
        if (ev.vk == VK_PRIOR && !ev.ctrl && !ev.alt) {
            AdjustModMenuBeaconVolume(g_modConfig.beaconVolume + 10);
            return;
        }
        if (ev.vk == VK_NEXT && !ev.ctrl && !ev.alt) {
            AdjustModMenuBeaconVolume(g_modConfig.beaconVolume - 10);
            return;
        }
        if (!ev.isRepeat && (ev.vk == VK_RETURN || ev.vk == VK_SPACE) && !ev.ctrl && !ev.alt) {
            if (g_modConfig.beaconVolume > 0) RequestBeaconPreviewBeep(g_modConfig.beaconVolume);
            SpeakText(ModMenuItemLabel(MODMENU_ITEM_BEACON_VOL).c_str(), true);
            return;
        }
        if (!ev.isRepeat && ev.vk == VK_DELETE && !ev.ctrl && !ev.alt) {
            AdjustModMenuBeaconVolume(50);
            return;
        }
        return;
    }

    // 5. Keybinding rows (1..MOD_ACT_COUNT)
    if (g_modMenuIndex >= MODMENU_ITEM_FIRST_KEY && g_modMenuIndex < MODMENU_ITEM_FIRST_KEY + MOD_ACT_COUNT) {
        if (ev.isRepeat) return;
        ModAction act = (ModAction)(g_modMenuIndex - MODMENU_ITEM_FIRST_KEY);
        if ((ev.vk == VK_RETURN || ev.vk == VK_SPACE) && !ev.ctrl && !ev.alt) {
            g_modMenuCapturing = true;
            g_modMenuCaptureAction = act;
            std::string prompt = TrFmt(MSTR_MODMENU_CAPTURE_PROMPT, Tr(ModActionNameId(act)));
            SpeakText(prompt.c_str(), true);
            return;
        }
        if (ev.vk == VK_DELETE && !ev.ctrl && !ev.alt) {
            g_modConfig.ResetKey(act);
            SaveModConfig();
            std::string msg = TrFmt(MSTR_MODMENU_RESET_ONE, Tr(ModActionNameId(act)),
                                    FormatKeyBindingSpoken(g_modConfig.keys[act]));
            SpeakText(msg.c_str(), true);
            return;
        }
        return;
    }

    // 6. Reset all settings row (2-step confirm)
    if (g_modMenuIndex == MODMENU_ITEM_RESET_ALL) {
        if (ev.isRepeat) return;
        if ((ev.vk == VK_RETURN || ev.vk == VK_SPACE) && !ev.ctrl && !ev.alt) {
            if (!g_modMenuResetConfirm) {
                g_modMenuResetConfirm = true;
                SpeakText(Tr(MSTR_MODMENU_RESET_ALL_CONFIRM), true);
            } else {
                g_modMenuResetConfirm = false;
                g_modConfig.ResetDefaults();
                SaveModConfig();
                SpeakText(Tr(MSTR_MODMENU_RESET_ALL_DONE), true);
            }
        }
        return;
    }

    // 7. Close row
    if (g_modMenuIndex == MODMENU_ITEM_CLOSE) {
        if (!ev.isRepeat && (ev.vk == VK_RETURN || ev.vk == VK_SPACE) && !ev.ctrl && !ev.alt) {
            CloseModMenu(self, other);
        }
    }
}

static void TickModMenu(CInstance* self, CInstance* other) {
    // Proactively hook the game window once available so even the first F2 press is isolated.
    if (!g_gameHwnd) EnsureGameWndProcHooked(self, other);

    if (g_modMenuOpen) {
        EnsureGameWndProcHooked(self, other);
        CallGameIoClear(self, other);
        // Safety net: clear the opening-key guard once the physical key is released
        int igVk = g_modMenuIgnoreVkUntilUp;
        if (igVk > 0 && (g_frameCount - g_modMenuOpenFrame) >= 6 &&
            (GetAsyncKeyState(igVk) & 0x8000) == 0) {
            g_modMenuIgnoreVkUntilUp = 0;
        }
        std::vector<ModMenuKeyEvent> events;
        {
            std::lock_guard<std::mutex> lk(g_modMenuKeyMx);
            events.swap(g_modMenuKeyQueue);
        }
        for (const ModMenuKeyEvent& ev : events) {
            if (!g_modMenuOpen) break;
            ProcessModMenuKeyEvent(ev, self, other);
        }
        return;
    }
    if (g_modMenuCloseCooldown > 0) {
        g_modMenuCloseCooldown--;
        CallGameIoClear(self, other);
        memset(g_keyPrev, 0, sizeof(g_keyPrev));
    }
}

// Dynamic rebindable hotkey dispatch driven by g_modConfig.keys[0..MOD_ACT_COUNT-1].
// Uses WM_KEYDOWN events from ModMenuWndProc (exact parity with key-capture in Mod Settings),
// falling back to GetAsyncKeyState only if the game window is not yet subclassed.
static ModAction ProcessInputKeys() {
    if (g_modMenuOpen || g_modMenuCloseCooldown > 0) {
        std::lock_guard<std::mutex> lk(g_modMenuKeyMx);
        g_hotkeyQueue.clear();
        return MOD_ACT_COUNT;
    }

    if (g_gameHwnd && g_origWndProc) {
        std::vector<ModMenuKeyEvent> events;
        {
            std::lock_guard<std::mutex> lk(g_modMenuKeyMx);
            events.swap(g_hotkeyQueue);
        }
        ModAction triggered = MOD_ACT_COUNT;
        for (const ModMenuKeyEvent& ev : events) {
            if (ev.vk <= 0 || ev.vk >= 256) continue;
            ModAction matched = g_modConfig.MatchPressed(ev.vk, ev.ctrl, ev.shift, ev.alt);
            if (matched != MOD_ACT_COUNT && triggered == MOD_ACT_COUNT &&
                g_frameCount - g_keyLastFrame[ev.vk] >= KEY_DEBOUNCE_FRAMES) {
                g_keyLastFrame[ev.vk] = g_frameCount;
                triggered = matched;
                DebugLog("[HOTKEY] WndProc vk=0x%02X ctrl=%d shift=%d alt=%d -> act=%d",
                         ev.vk, ev.ctrl ? 1 : 0, ev.shift ? 1 : 0, ev.alt ? 1 : 0, (int)matched);
            }
        }
        return triggered;
    }

    // Fallback path when WndProc hook is not yet installed
    HWND fg = GetForegroundWindow();
    if (fg) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid != GetCurrentProcessId()) {
            memset(g_keyPrev, 0, sizeof(g_keyPrev));
            return MOD_ACT_COUNT;
        }
    }

    bool ctrlDown  = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shiftDown = (GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0;
    bool altDown   = (GetAsyncKeyState(VK_MENU)    & 0x8000) != 0;

    bool polled[256] = {};
    ModAction triggered = MOD_ACT_COUNT;
    for (int i = 0; i < MOD_ACT_COUNT; ++i) {
        int vk = g_modConfig.keys[i].vk;
        if (vk <= 0 || vk >= 256 || polled[vk]) continue;
        polled[vk] = true;

        bool curDown = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool justPressed = curDown && !g_keyPrev[vk];
        g_keyPrev[vk] = curDown;

        if (justPressed && triggered == MOD_ACT_COUNT &&
            g_frameCount - g_keyLastFrame[vk] >= KEY_DEBOUNCE_FRAMES) {
            ModAction matched = g_modConfig.MatchPressed(vk, ctrlDown, shiftDown, altDown);
            if (matched != MOD_ACT_COUNT) {
                g_keyLastFrame[vk] = g_frameCount;
                triggered = matched;
            }
        }
    }

    return triggered;
}

// ============================================================
// Phase 3: Per-frame main-thread hook (steam_update)
// ============================================================

static void __cdecl Hooked_steam_gml_update(RValue& result, CInstance* self, CInstance* other, int argc, RValue* args) {
    // Unhook -> call original -> do our work -> rehook
    // Safe because steam_update is only called from the main thread.
    g_hookSteamUpdate.Remove();
    SteamExtFunc origFunc = (SteamExtFunc)g_hookSteamUpdate.target;
    origFunc(result, self, other, argc, args);

    g_frameCount++;

    switch (g_probePhase) {

    case PROBE_SETUP: {
        // Instant setup using hardcoded exe-relative offsets (no scanning needed)
        g_savedSelf = self;
        g_savedOther = other;

        InitSpeech();

        HMODULE exeMod = GetModuleHandleA(NULL);
        g_exeBase = (BYTE*)exeMod;
        IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)exeMod;
        IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(g_exeBase + dos->e_lfanew);
        g_exeSize = nt->OptionalHeader.SizeOfImage;

        LogMsg("=== PROBE_SETUP: Hardcoded offsets ===");
        LogMsg("Game exe: base=%p size=0x%zx", g_exeBase, g_exeSize);

        struct { size_t offset; GM_BuiltinFunc* out; const char* name; } funcs[] = {
            { 0x78f2490, &g_fn_show_debug_message,          "show_debug_message" },
            { 0x78f2ea0, &g_fn_variable_global_get,         "variable_global_get" },
            { 0x78f2f70, &g_fn_variable_global_set,         "variable_global_set" },
            { 0x78f2dd0, &g_fn_variable_global_exists,      "variable_global_exists" },
            { 0x78f3540, &g_fn_variable_instance_get,       "variable_instance_get" },
            { 0x78f3000, &g_fn_variable_instance_exists,    "variable_instance_exists" },
            { 0x78f3720, &g_fn_variable_instance_get_names, "variable_instance_get_names" },
            { 0x7908650, &g_fn_instance_find,               "instance_find" },
            { 0x79088f0, &g_fn_instance_number,             "instance_number" },
            { 0x7908570, &g_fn_instance_exists,             "instance_exists" },
            { 0x7928620, &g_fn_object_get_name,             "object_get_name" },
            { 0x7928a60, &g_fn_object_is_ancestor,          "object_is_ancestor" },
            { 0x792c4a0, &g_fn_room_get_name,               "room_get_name" },
            { 0x78fc7b0, &g_fn_ds_map_find_value,           "ds_map_find_value" },
            { 0x78fb3a0, &g_fn_ds_list_size,                "ds_list_size" },
            { 0x78fa9e0, &g_fn_ds_list_find_value,          "ds_list_find_value" },
            { 0x78fa960, &g_fn_ds_list_find_index,          "ds_list_find_index" },
            { 0x790b7f0, &g_fn_position_meeting,            "position_meeting" },
            { 0x7908c40, &g_fn_instance_position,           "instance_position" },
            { 0x790b150, &g_fn_place_free,                  "place_free" },
            { 0x7910cb0, &g_fn_io_clear,                    "io_clear" },
            { 0x7a750e0, &g_fn_window_handle,               "window_handle" },
        };
        int numFuncs = sizeof(funcs) / sizeof(funcs[0]);
        int found = 0;

        for (int i = 0; i < numFuncs; i++) {
            void* addr = g_exeBase + funcs[i].offset;
            if (IsValidCodePtr(addr)) {
                *funcs[i].out = (GM_BuiltinFunc)addr;
                LogMsg("  %s = %p (OK)", funcs[i].name, addr);
                found++;
            } else {
                LogMsg("  %s = %p (INVALID!)", funcs[i].name, addr);
            }
        }

        LogMsg("  %d/%d functions resolved", found, numFuncs);

        // Resolve compiled YYC item, condition, localization, and realm helper scripts
        if (IsValidCodePtr(g_exeBase + 0x1d388f0)) g_fn_inv_ItemGetName        = (YYGML_ScriptFn)(g_exeBase + 0x1d388f0);
        if (IsValidCodePtr(g_exeBase + 0x1d323d0)) g_fn_inv_ItemGetDescription = (YYGML_ScriptFn)(g_exeBase + 0x1d323d0);
        if (IsValidCodePtr(g_exeBase + 0x1ceab70)) g_fn_inv_ArtifactStatString = (YYGML_ScriptFn)(g_exeBase + 0x1ceab70);
        if (IsValidCodePtr(g_exeBase + 0x1d9b7e0)) g_fn_inv_NetherStoneStatString = (YYGML_ScriptFn)(g_exeBase + 0x1d9b7e0);
        if (IsValidCodePtr(g_exeBase + 0x202be50)) g_fn_scr_CritHasGodforge = (YYGML_ScriptFn)(g_exeBase + 0x202be50);
        if (IsValidCodePtr(g_exeBase + 0x6650ce0)) g_fn_scr_RelicName = (YYGML_ScriptFn)(g_exeBase + 0x6650ce0);
        if (IsValidCodePtr(g_exeBase + 0x60a1200)) g_fn_scr_FalseGodLore = (YYGML_ScriptFn)(g_exeBase + 0x60a1200);
        if (IsValidCodePtr(g_exeBase + 0x656e960)) g_fn_scr_ProjectMaxAmount = (YYGML_ScriptFn)(g_exeBase + 0x656e960);
        if (IsValidCodePtr(g_exeBase + 0x639a400)) g_fn_scr_KnowledgeGetRank2 = (YYGML_ScriptFn)(g_exeBase + 0x639a400);
        if (IsValidCodePtr(g_exeBase + 0x1cf34a0)) g_fn_inv_CardOwned = (YYGML_ScriptFn)(g_exeBase + 0x1cf34a0);
        if (IsValidCodePtr(g_exeBase + 0x670b800)) g_fn_scr_TavernRuleDescription = (YYGML_ScriptFn)(g_exeBase + 0x670b800);
        if (IsValidCodePtr(g_exeBase + 0x646a730)) g_fn_scr_MacroGetEnglishLine = (YYGML_ScriptFn)(g_exeBase + 0x646a730);
        if (IsValidCodePtr(g_exeBase + 0x672af60)) g_fn_scr_WardrobeName      = (YYGML_ScriptFn)(g_exeBase + 0x672af60);
        if (IsValidCodePtr(g_exeBase + 0x1cf8e40)) g_fn_inv_CardsInSet        = (YYGML_ScriptFn)(g_exeBase + 0x1cf8e40);
        if (IsValidCodePtr(g_exeBase + 0x6067500)) g_fn_scr_DecorationName    = (YYGML_ScriptFn)(g_exeBase + 0x6067500);
        if (IsValidCodePtr(g_exeBase + 0x5f4c830)) g_fn_scr_DecorationCatName = (YYGML_ScriptFn)(g_exeBase + 0x5f4c830);
        if (IsValidCodePtr(g_exeBase + 0x66285d0)) g_fn_scr_RawConditionName   = (YYGML_ScriptFn)(g_exeBase + 0x66285d0);
        if (IsValidCodePtr(g_exeBase + 0x1fa33b0)) g_fn_scr_ConditionDesc      = (YYGML_ScriptFn)(g_exeBase + 0x1fa33b0);
        if (IsValidCodePtr(g_exeBase + 0x1dc5060)) g_fn_lcz                    = (YYGML_ScriptFn)(g_exeBase + 0x1dc5060);
        if (IsValidCodePtr(g_exeBase + 0x6847c30)) g_fn_process_all_macros     = (YYGML_ScriptFn)(g_exeBase + 0x6847c30);
        if (IsValidCodePtr(g_exeBase + 0x6848590)) g_fn_process_complex_macros = (YYGML_ScriptFn)(g_exeBase + 0x6848590);
        if (IsValidCodePtr(g_exeBase + 0x1f22140)) g_fn_scr_BiomeName          = (YYGML_ScriptFn)(g_exeBase + 0x1f22140);
        if (IsValidCodePtr(g_exeBase + 0x1f21450)) g_fn_scr_BiomeGod           = (YYGML_ScriptFn)(g_exeBase + 0x1f21450);
        if (IsValidCodePtr(g_exeBase + 0x6630710)) g_fn_scr_RealmBoostName     = (YYGML_ScriptFn)(g_exeBase + 0x6630710);
        if (IsValidCodePtr(g_exeBase + 0x663b6e0)) g_fn_scr_RealmPropertyName  = (YYGML_ScriptFn)(g_exeBase + 0x663b6e0);
        if (IsValidCodePtr(g_exeBase + 0x6146740)) g_fn_scr_GetEnemyLevel      = (YYGML_ScriptFn)(g_exeBase + 0x6146740);
        if (IsValidCodePtr(g_exeBase + 0x6516f80)) g_fn_scr_PersonalityString    = (YYGML_ScriptFn)(g_exeBase + 0x6516f80);
        if (IsValidCodePtr(g_exeBase + 0x65134c0)) g_fn_scr_PersonalityStatInc   = (YYGML_ScriptFn)(g_exeBase + 0x65134c0);
        if (IsValidCodePtr(g_exeBase + 0x6512410)) g_fn_scr_PersonalityStatDec   = (YYGML_ScriptFn)(g_exeBase + 0x6512410);
        if (IsValidCodePtr(g_exeBase + 0x6162ba0)) g_fn_scr_GetPlayTimeAsString  = (YYGML_ScriptFn)(g_exeBase + 0x6162ba0);
        if (IsValidCodePtr(g_exeBase + 0x6538f20)) g_fn_scr_PlayerName           = (YYGML_ScriptFn)(g_exeBase + 0x6538f20);
        if (IsValidCodePtr(g_exeBase + 0x63ae9f0)) g_fn_scr_LangSpec             = (YYGML_ScriptFn)(g_exeBase + 0x63ae9f0);
        if (IsValidCodePtr(g_exeBase + 0x66cb410)) g_fn_scr_SpecializationDesc   = (YYGML_ScriptFn)(g_exeBase + 0x66cb410);
        if (IsValidCodePtr(g_exeBase + 0x6556250)) g_fn_scr_ProjectGetName       = (YYGML_ScriptFn)(g_exeBase + 0x6556250);
        if (IsValidCodePtr(g_exeBase + 0x655ca00)) g_fn_scr_ProjectItemName      = (YYGML_ScriptFn)(g_exeBase + 0x655ca00);
        if (IsValidCodePtr(g_exeBase + 0x657a530)) g_fn_scr_ProjectRequiredParts = (YYGML_ScriptFn)(g_exeBase + 0x657a530);
        if (IsValidCodePtr(g_exeBase + 0x6577910)) g_fn_scr_ProjectRequiredDust  = (YYGML_ScriptFn)(g_exeBase + 0x6577910);
        if (IsValidCodePtr(g_exeBase + 0x619e020)) g_fn_scr_GodLevel             = (YYGML_ScriptFn)(g_exeBase + 0x619e020);
        if (IsValidCodePtr(g_exeBase + 0x64cbc10)) g_fn_scr_NotificationText    = (YYGML_ScriptFn)(g_exeBase + 0x64cbc10);
        if (IsValidCodePtr(g_exeBase + 0x619c7e0)) g_fn_scr_GodExpReq            = (YYGML_ScriptFn)(g_exeBase + 0x619c7e0);
        if (IsValidCodePtr(g_exeBase + 0x60a1c00)) g_fn_scr_FalseGodName         = (YYGML_ScriptFn)(g_exeBase + 0x60a1c00);
        if (IsValidCodePtr(g_exeBase + 0x666c8a0)) g_fn_scr_RuneName             = (YYGML_ScriptFn)(g_exeBase + 0x666c8a0);
        if (IsValidCodePtr(g_exeBase + 0x666bbf0)) g_fn_scr_RuneBonusRep         = (YYGML_ScriptFn)(g_exeBase + 0x666bbf0);
        if (IsValidCodePtr(g_exeBase + 0x1ef14d0)) g_fn_scr_AchievementPoints    = (YYGML_ScriptFn)(g_exeBase + 0x1ef14d0);
        if (IsValidCodePtr(g_exeBase + 0x1ef1730)) g_fn_scr_AchievementPointsMax = (YYGML_ScriptFn)(g_exeBase + 0x1ef1730);
        if (IsValidCodePtr(g_exeBase + 0x1ef0790)) g_fn_scr_AchievementDone      = (YYGML_ScriptFn)(g_exeBase + 0x1ef0790);
        if (IsValidCodePtr(g_exeBase + 0x63a74c0)) g_fn_scr_LangRace             = (YYGML_ScriptFn)(g_exeBase + 0x63a74c0);
        if (IsValidCodePtr(g_exeBase + 0x64998a0)) g_fn_scr_MasterKills          = (YYGML_ScriptFn)(g_exeBase + 0x64998a0);
        if (IsValidCodePtr(g_exeBase + 0x1db0bc0)) g_fn_inv_SpellGemPropertyString    = (YYGML_ScriptFn)(g_exeBase + 0x1db0bc0);
        if (IsValidCodePtr(g_exeBase + 0x1da8360)) g_fn_inv_SpellGemCanHaveProperty   = (YYGML_ScriptFn)(g_exeBase + 0x1da8360);
        if (IsValidCodePtr(g_exeBase + 0x1dacef0)) g_fn_inv_SpellGemGetMaterialByStat = (YYGML_ScriptFn)(g_exeBase + 0x1dacef0);
        if (IsValidCodePtr(g_exeBase + 0x6390040)) g_fn_scr_Key                       = (YYGML_ScriptFn)(g_exeBase + 0x6390040);
        if (IsValidCodePtr(g_exeBase + 0x6196e30)) g_fn_scr_GodBossName               = (YYGML_ScriptFn)(g_exeBase + 0x6196e30);
        if (IsValidCodePtr(g_exeBase + 0x61945f0)) g_fn_scr_GodBattleLevel            = (YYGML_ScriptFn)(g_exeBase + 0x61945f0);
        if (IsValidCodePtr(g_exeBase + 0x60a3280)) g_fn_scr_FameLevel                 = (YYGML_ScriptFn)(g_exeBase + 0x60a3280);
        if (IsValidCodePtr(g_exeBase + 0x66d06b0)) g_fn_scr_SpecializationPlaystyle   = (YYGML_ScriptFn)(g_exeBase + 0x66d06b0);
        if (IsValidCodePtr(g_exeBase + 0x66d57f0)) g_fn_scr_SpecIsAscended            = (YYGML_ScriptFn)(g_exeBase + 0x66d57f0);
        if (IsValidCodePtr(g_exeBase + 0x1fc9290)) g_fn_scr_CreatureLevel             = (YYGML_ScriptFn)(g_exeBase + 0x1fc9290);
        if (IsValidCodePtr(g_exeBase + 0x1fc6a00)) g_fn_scr_CreatureClass             = (YYGML_ScriptFn)(g_exeBase + 0x1fc6a00);
        if (IsValidCodePtr(g_exeBase + 0x7895860)) g_fn_push_ctx                 = (YYGML_PushCtxFn)(g_exeBase + 0x7895860);
        if (IsValidCodePtr(g_exeBase + 0x78957b0)) g_fn_pop_ctx                = (YYGML_PopCtxFn)(g_exeBase + 0x78957b0);
        if (IsValidCodePtr(g_exeBase + 0x028c140)) g_fn_free_rvalue            = (YYGML_FreeRVFn)(g_exeBase + 0x028c140);
        if (IsValidCodePtr(g_exeBase + 0x7940290)) g_fn_inst_iter_init         = (YYGML_InstIterInitFn)(g_exeBase + 0x7940290);
        if (IsValidCodePtr(g_exeBase + 0x79404d0)) g_fn_inst_iter_first        = (YYGML_InstIterFirstFn)(g_exeBase + 0x79404d0);
        LogMsg("  YYC helpers: getName=%p getDesc=%p condName=%p condDesc=%p lcz=%p macros=%p/%p biome=%p bgod=%p rboost=%p rprop=%p elvl=%p pers=%p/%p/%p push=%p pop=%p free=%p",
            (void*)g_fn_inv_ItemGetName, (void*)g_fn_inv_ItemGetDescription,
            (void*)g_fn_scr_RawConditionName, (void*)g_fn_scr_ConditionDesc,
            (void*)g_fn_lcz, (void*)g_fn_process_all_macros, (void*)g_fn_process_complex_macros,
            (void*)g_fn_scr_BiomeName, (void*)g_fn_scr_BiomeGod,
            (void*)g_fn_scr_RealmBoostName, (void*)g_fn_scr_RealmPropertyName, (void*)g_fn_scr_GetEnemyLevel,
            (void*)g_fn_scr_PersonalityString, (void*)g_fn_scr_PersonalityStatInc, (void*)g_fn_scr_PersonalityStatDec,
            (void*)g_fn_push_ctx, (void*)g_fn_pop_ctx, (void*)g_fn_free_rvalue);

        // Quick test
        if (g_fn_show_debug_message && self) {
            RefString ref;
            RValue arg;
            MakeStringRValue(&arg, &ref, ">>> ACCESSIBILITY MOD: Setup complete <<<");
            RValue r;
            memset(&r, 0, sizeof(r));
            g_fn_show_debug_message(r, self, other, 1, &arg);
        }

        // Detect game language as early as possible so even startup & Loading speak in the active language
        if (g_fn_variable_global_get && self) {
            const char* earlyLang = ReadGlobalString(self, other, "language");
            if (earlyLang && earlyLang[0]) {
                ApplyModLanguage(earlyLang);
            }
        }
        {
            std::string banner = TrFmt(MSTR_MOD_LOADED, MOD_VERSION);
            SpeakText(banner.c_str());
        }
        SpeakText(Tr(MSTR_MOD_LOADING), false);
        LogMsg("=== PROBE_SETUP COMPLETE ===");

        // Initialize instance scan state
        g_scanObjIdx = 0;
        g_liveObjCount = 0;
        g_varScanIdx = 0;
        g_scanPass = 0;
        g_probePhase = PROBE_EXPLORE_INSTANCES;
        g_probeFrame = g_frameCount;
        LogMsg("  Waiting 60 frames before scanning...");
        break;
    }

    case PROBE_EXPLORE_INSTANCES: {
        // Find key game objects by name (spread over frames, 200 objects/frame)
        // Wait 60 frames (~1 sec) to start scanning
        if (g_frameCount < g_probeFrame + 60 && g_scanObjIdx == 0) break;

        if (g_scanObjIdx == 0) {
            LogMsg("=== PROBE_EXPLORE: Finding key objects ===");
        }

        int batchEnd = g_scanObjIdx + 200;
        if (batchEnd > g_scanMaxObj) batchEnd = g_scanMaxObj;

        for (int objIdx = g_scanObjIdx; objIdx < batchEnd; objIdx++) {
            if (!g_fn_object_get_name) break;

            RValue argObj;
            MakeRealRValue(&argObj, (double)objIdx);
            RValue nameR;
            memset(&nameR, 0, sizeof(nameR));
            g_fn_object_get_name(nameR, self, other, 1, &argObj);
            const char* n = RValueToString(nameR);
            if (!n) continue;

            if (strcmp(n, "obj_menu") == 0) g_objIdx_menu = objIdx;
            else if (strcmp(n, "obj_controller") == 0) g_objIdx_controller = objIdx;
            else if (strcmp(n, "obj_text_manager") == 0) g_objIdx_textManager = objIdx;
            else if (strcmp(n, "obj_menucontext") == 0) g_objIdx_menuContext = objIdx;
            else if (strcmp(n, "obj_floatingtext") == 0) g_objIdx_floatingtext = objIdx;
            else if (strcmp(n, "obj_floatingtextow") == 0) g_objIdx_floatingtextow = objIdx;
            else if (strcmp(n, "obj_battlecontroller") == 0) g_objIdx_battlecontroller = objIdx;
            else if (strcmp(n, "obj_battlemessage") == 0) g_objIdx_battlemessage = objIdx;
            else if (strcmp(n, "obj_message") == 0) g_messageObjIndex = objIdx;
            else if (strcmp(n, "obj_victoryscreen") == 0) g_objIdx_victoryscreen = objIdx;
            else if (strcmp(n, "obj_specchoose") == 0) g_objIdx_specchoose = objIdx;
            else if (strcmp(n, "obj_languagechoose") == 0) g_objIdx_languagechoose = objIdx;
            else if (strcmp(n, "obj_advancedoptions") == 0) g_objIdx_advancedoptions = objIdx;
            else if (strcmp(n, "obj_advancedoptions_prompt") == 0) g_objIdx_advancedoptionsPrompt = objIdx;
            else if (strcmp(n, "obj_input") == 0) g_objIdx_input = objIdx;
            else if (strcmp(n, "obj_input_big") == 0) g_objIdx_inputBig = objIdx;
            else if (strcmp(n, "obj_input_text") == 0) g_objIdx_inputText = objIdx;
            else if (strcmp(n, "obj_titlemenu") == 0) g_objIdx_titleMenu = objIdx;
            else if (strcmp(n, "obj_credits") == 0) g_objIdx_credits = objIdx;
            else if (strcmp(n, "obj_cloudhandling") == 0) g_objIdx_cloudhandling = objIdx;
            else if (strcmp(n, "obj_loading") == 0) g_objIdx_loading = objIdx;
            else if (strcmp(n, "obj_warncorruptdata") == 0) g_objIdx_warncorruptdata = objIdx;
            else if (strcmp(n, "obj_saveconfirm") == 0) g_objIdx_saveconfirm = objIdx;
            else if (strcmp(n, "obj_splashhelper") == 0) g_objIdx_splashhelper = objIdx;
            else if (strcmp(n, "obj_gatemenu") == 0) g_objIdx_gatemenu = objIdx;
            else if (strcmp(n, "obj_famescreen") == 0) g_objIdx_famescreen = objIdx;
            else if (strcmp(n, "obj_keno") == 0) g_objIdx_keno = objIdx;
            else if (strcmp(n, "obj_boardgame") == 0) g_objIdx_boardgame = objIdx;
            else if (strcmp(n, "obj_scratchcard") == 0) g_objIdx_scratchcard = objIdx;
            else if (strcmp(n, "obj_slot1") == 0) g_objIdx_slot1 = objIdx;
            else if (strcmp(n, "obj_slotparent") == 0) g_objIdx_slotparent = objIdx;
            else if (strcmp(n, "obj_optionmessage") == 0) g_objIdx_optionmessage = objIdx;
            else if (strcmp(n, "obj_creaturebattlemenu") == 0) g_objIdx_creaturebattlemenu = objIdx;
            else if (strcmp(n, "obj_confirmflee") == 0) g_objIdx_confirmflee = objIdx;
            else if (strcmp(n, "obj_reorder") == 0) g_objIdx_reorder = objIdx;
            else if (strcmp(n, "obj_creatureselector") == 0) g_objIdx_creatureselector = objIdx;
            else if (strcmp(n, "obj_levelmatch") == 0) g_objIdx_levelmatch = objIdx;
            else if (strcmp(n, "obj_renameselect") == 0) g_objIdx_renameselect = objIdx;
            else if (strcmp(n, "obj_specswitch") == 0) g_objIdx_specswitch = objIdx;
            else if (strcmp(n, "obj_summoncreature") == 0) g_objIdx_summoncreature = objIdx;
            else if (strcmp(n, "obj_summonconfirm") == 0) g_objIdx_summonconfirm = objIdx;
            else if (strcmp(n, "obj_breeding_choose") == 0) g_objIdx_breeding_choose = objIdx;
            else if (strcmp(n, "obj_fusecolorswap") == 0) g_objIdx_fusecolorswap = objIdx;
            else if (strcmp(n, "obj_stabledeposit") == 0) g_objIdx_stabledeposit = objIdx;
            else if (strcmp(n, "obj_stablewithdraw") == 0) g_objIdx_stablewithdraw = objIdx;
            else if (strcmp(n, "obj_stablegroups") == 0) g_objIdx_stablegroups = objIdx;
            else if (strcmp(n, "obj_stablerelease") == 0) g_objIdx_stablerelease = objIdx;
            else if (strcmp(n, "obj_stablerelease2") == 0) g_objIdx_stablerelease2 = objIdx;
            else if (strcmp(n, "obj_stablelock") == 0) g_objIdx_stablelock = objIdx;
            else if (strcmp(n, "obj_mdmenu") == 0) g_objIdx_mdmenu = objIdx;
            else if (strcmp(n, "obj_bsbrand") == 0) g_objIdx_bsbrand = objIdx;
            else if (strcmp(n, "obj_bsbrand_new") == 0) g_objIdx_bsbrand_new = objIdx;
            else if (strcmp(n, "obj_bssalvage") == 0) g_objIdx_bssalvage = objIdx;
            else if (strcmp(n, "obj_bssalvage2") == 0) g_objIdx_bssalvage2 = objIdx;
            else if (strcmp(n, "obj_bssalvagemass") == 0) g_objIdx_bssalvagemass = objIdx;
            else if (strcmp(n, "obj_etch") == 0) g_objIdx_etch = objIdx;
            else if (strcmp(n, "obj_spelltransmute") == 0) g_objIdx_spelltransmute = objIdx;
            else if (strcmp(n, "obj_masstransmute") == 0) g_objIdx_masstransmute = objIdx;
            else if (strcmp(n, "obj_spellenchant") == 0) g_objIdx_spellenchant = objIdx;
            else if (strcmp(n, "obj_spelldisenchant") == 0) g_objIdx_spelldisenchant = objIdx;
            else if (strcmp(n, "obj_grindnetherstone") == 0) g_objIdx_grindnetherstone = objIdx;
            else if (strcmp(n, "obj_massgrind") == 0) g_objIdx_massgrind = objIdx;
            else if (strcmp(n, "obj_netherstoneview") == 0) g_objIdx_netherstoneview = objIdx;
            else if (strcmp(n, "obj_conversion") == 0) g_objIdx_conversion = objIdx;
            else if (strcmp(n, "obj_transmogrify") == 0) g_objIdx_transmogrify = objIdx;
            if (strcmp(n, "obj_godforge") == 0) g_objIdx_godforge = objIdx;
            else if (strcmp(n, "obj_godforge_choose") == 0) g_objIdx_godforge_choose = objIdx;
            else if (strcmp(n, "obj_reliquary") == 0) g_objIdx_reliquary = objIdx;
            else if (strcmp(n, "obj_relicmeta") == 0) g_objIdx_relicmeta = objIdx;
            else if (strcmp(n, "obj_unattune") == 0) g_objIdx_unattune = objIdx;
            else if (strcmp(n, "obj_anointpicker") == 0) g_objIdx_anointpicker = objIdx;
            else if (strcmp(n, "obj_charmcandle") == 0) g_objIdx_charmcandle = objIdx;
            else if (strcmp(n, "obj_bounty") == 0) g_objIdx_bounty = objIdx;
            else if (strcmp(n, "obj_runepicker") == 0) g_objIdx_runepicker = objIdx;
            else if (strcmp(n, "obj_projectlist") == 0) g_objIdx_projectlist = objIdx;
            else if (strcmp(n, "obj_draft") == 0) g_objIdx_draft = objIdx;
            else if (strcmp(n, "obj_arenareplace") == 0) g_objIdx_arenareplace = objIdx;
            else if (strcmp(n, "obj_banlist") == 0) g_objIdx_banlist = objIdx;
            else if (strcmp(n, "obj_questlog") == 0) g_objIdx_questlog = objIdx;
            else if (strcmp(n, "obj_hkmenu") == 0) g_objIdx_hkmenu = objIdx;
            else if (strcmp(n, "obj_immenu") == 0) g_objIdx_immenu = objIdx;
            else if (strcmp(n, "obj_disableeffects") == 0) g_objIdx_disableeffects = objIdx;
            else if (strcmp(n, "obj_itemsetcontext") == 0) g_objIdx_itemsetcontext = objIdx;
            else if (strcmp(n, "obj_itemgroups") == 0) g_objIdx_itemgroups = objIdx;
            else if (strcmp(n, "obj_itemconfirmuse") == 0) g_objIdx_itemconfirmuse = objIdx;
            else if (strcmp(n, "obj_macroassign") == 0) g_objIdx_macroassign = objIdx;
            else if (strcmp(n, "obj_macroeditor") == 0) g_objIdx_macroeditor = objIdx;
            else if (strcmp(n, "obj_applyskin") == 0) g_objIdx_applyskin = objIdx;
            else if (strcmp(n, "obj_doskin") == 0) g_objIdx_doskin = objIdx;
            else if (strcmp(n, "obj_unskin") == 0) g_objIdx_unskin = objIdx;
            else if (strcmp(n, "obj_wardrobe") == 0) g_objIdx_wardrobe = objIdx;
            else if (strcmp(n, "obj_accessory") == 0) g_objIdx_accessory = objIdx;
            else if (strcmp(n, "obj_accessory_choose") == 0) g_objIdx_accessory_choose = objIdx;
            else if (strcmp(n, "obj_titles") == 0) g_objIdx_titles = objIdx;
            else if (strcmp(n, "obj_cardalbum") == 0) g_objIdx_cardalbum = objIdx;
            else if (strcmp(n, "obj_creditsbook") == 0) g_objIdx_creditsbook = objIdx;
            else if (strcmp(n, "obj_library") == 0) g_objIdx_library = objIdx;
            else if (strcmp(n, "obj_vendorshop") == 0) g_objIdx_vendorshop = objIdx;
            else if (strcmp(n, "obj_decorationmenu") == 0) g_objIdx_decorationmenu = objIdx;
            else if (strcmp(n, "obj_declist") == 0) g_objIdx_declist = objIdx;
            else if (strcmp(n, "obj_decstyler") == 0) g_objIdx_decstyler = objIdx;
            else if (strcmp(n, "obj_decshoplist") == 0) g_objIdx_decshoplist = objIdx;
            else if (strcmp(n, "obj_decinteract") == 0) g_objIdx_decinteract = objIdx;
            else if (strcmp(n, "obj_decinteract2") == 0) g_objIdx_decinteract2 = objIdx;
            else if (strcmp(n, "obj_quest") == 0) g_objIdx_quest = objIdx;
            else if (strcmp(n, "obj_notebook") == 0) g_objIdx_notebook = objIdx;
            else if (strcmp(n, "obj_royaltysheet") == 0) g_objIdx_royaltysheet = objIdx;
            else if (strcmp(n, "obj_gemcraft") == 0) g_objIdx_gemcraft = objIdx;
            else if (strcmp(n, "obj_gemmod") == 0) g_objIdx_gemmod = objIdx;
            else if (strcmp(n, "obj_shop") == 0) g_objIdx_shop = objIdx;
            else if (strcmp(n, "obj_blessings") == 0) g_objIdx_blessings = objIdx;
            else if (strcmp(n, "obj_savetext") == 0) g_objIdx_savetext = objIdx;
            else if (strcmp(n, "obj_library_beastiary") == 0) g_objIdx_beastiary = objIdx;
            else if (strcmp(n, "obj_libraryparent") == 0) g_objIdx_libraryparent = objIdx;
            else if (strcmp(n, "obj_battlespellbook") == 0) g_objIdx_battlespellbook = objIdx;
            else if (strcmp(n, "obj_codex") == 0) g_objIdx_codex = objIdx;
            else if (strcmp(n, "obj_blessinglist") == 0) g_objIdx_blessinglist = objIdx;
            else if (strcmp(n, "obj_artifactbox") == 0) g_objIdx_artifactbox = objIdx;
            else if (strcmp(n, "obj_bsforge") == 0) g_objIdx_bsforge = objIdx;
            else if (strcmp(n, "obj_bsupgrade") == 0) g_objIdx_bsupgrade = objIdx;
            else if (strcmp(n, "obj_itemmenu") == 0) g_objIdx_itemmenu = objIdx;
            else if (strcmp(n, "obj_equipspellgems") == 0) g_objIdx_equipspellgems = objIdx;
            else if (strcmp(n, "obj_critsheet") == 0) g_objIdx_critsheet = objIdx;
            else if (strcmp(n, "obj_achievemenu") == 0) g_objIdx_achievemenu = objIdx;
            else if (strcmp(n, "obj_achievefilter") == 0) g_objIdx_achievefilter = objIdx;
            else if (strcmp(n, "obj_anointments") == 0) g_objIdx_anointments = objIdx;
            else if (strcmp(n, "obj_mastery") == 0) g_objIdx_mastery = objIdx;
            else if (strcmp(n, "obj_lasthistory") == 0) g_objIdx_lasthistory = objIdx;
            else if (strcmp(n, "obj_history") == 0) g_objIdx_history = objIdx;
            else if (strcmp(n, "obj_inspect") == 0) g_objIdx_inspect = objIdx;
            else if (strcmp(n, "obj_battletargetselector") == 0) g_objIdx_battletargetselector = objIdx;
            else if (strcmp(n, "obj_Control") == 0) g_objIdx_Control = objIdx;
            else if (strcmp(n, "obj_tutorialmsg") == 0) g_objIdx_tutorialmsg = objIdx;

            // Artifact objects (separate if-chain to stay below MSVC C1061 nesting limit)
            if (strcmp(n, "obj_artifact") == 0) g_objIdx_artifact = objIdx;
            else if (strcmp(n, "obj_artifactview") == 0) g_objIdx_artifactview = objIdx;

            // Navigation system objects
            if (strcmp(n, "obj_player") == 0) g_objIdx_player = objIdx;
            else if (strcmp(n, "obj_Wall") == 0) g_objIdx_wall = objIdx;
            else if (strcmp(n, "obj_Ground") == 0) g_objIdx_ground = objIdx;
            else if (strcmp(n, "obj_interact") == 0) g_objIdx_interact = objIdx;
            else if (strcmp(n, "obj_collision") == 0) g_objIdx_collision = objIdx;
            else if (strcmp(n, "obj_castledebris") == 0) g_objIdx_castledebris = objIdx;
            else if (strcmp(n, "obj_decoration") == 0) g_objIdx_decoration = objIdx;
            else if (strcmp(n, "obj_debris") == 0) g_objIdx_debris = objIdx;
            else if (strcmp(n, "obj_npc") == 0) g_objIdx_npc = objIdx;
            else if (strcmp(n, "obj_npc_ngp") == 0) g_objIdx_npc_ngp = objIdx;
            else if (strcmp(n, "obj_divinationcandle") == 0) g_objIdx_divinationcandle = objIdx;
            else if (strcmp(n, "obj_creature") == 0) g_objIdx_creature = objIdx;
            else if (strcmp(n, "obj_realmselector") == 0) g_objIdx_realmselector = objIdx;
            // POI object resolution (NPCs, chests, shrines, portals, breakables)
            ResolvePOIObjIndex(n, objIdx);
        }

        g_scanObjIdx = batchEnd;
        if (g_scanObjIdx < g_scanMaxObj) break;

        LogMsg("  Object indices: menu=%d controller=%d textMgr=%d menuCtx=%d title=%d floatTxt=%d battleCtrl=%d battleMsg=%d",
            g_objIdx_menu, g_objIdx_controller, g_objIdx_textManager,
            g_objIdx_menuContext, g_objIdx_titleMenu, g_objIdx_floatingtext,
            g_objIdx_battlecontroller, g_objIdx_battlemessage);
        LogMsg("  Navigation: player=%d wall=%d ground=%d creature=%d", g_objIdx_player, g_objIdx_wall, g_objIdx_ground, g_objIdx_creature);

        g_probePhase = PROBE_ACTIVE;
        g_probeFrame = g_frameCount;
        LogMsg("=== Entering PROBE_ACTIVE mode ===");
        break;
    }

    case PROBE_ACTIVE: {

        // Graph A11y navigator (Phase 4). Dormant until screens are registered and
        // g_navEnabled is set — keeps the shipping heuristic mod behavior unchanged.
        if (g_navEnabled) {
            g_savedSelf = self;
            g_savedOther = other;
            g_gameThreadId = GetCurrentThreadId();
            try {
                GetScreenManager().Tick();
                TickModMenu(self, other);
                if (!g_modMenuOpen && g_modMenuCloseCooldown == 6) {
                    // Pop g_modMenuScreen immediately on the same frame it closed
                    GetScreenManager().Tick();
                }
                // Single-item menu Up/Down re-read: when a kernel menu has only 1 item,
                // pressing Up/Down/W/S (or remapped Up/Down) cannot move selection, so re-read it.
                static bool s_singleItemUpDownPrev = false;
                bool upDownNow = ((GetAsyncKeyState(VK_UP) & 0x8000) != 0) ||
                                 ((GetAsyncKeyState(VK_DOWN) & 0x8000) != 0) ||
                                 ((GetAsyncKeyState('W') & 0x8000) != 0) ||
                                 ((GetAsyncKeyState('S') & 0x8000) != 0);
                if (!upDownNow && g_fn_variable_global_get) {
                    int vkW = (int)ReadGlobalReal("mapW", 0.0);
                    int vkS = (int)ReadGlobalReal("mapS", 0.0);
                    if (vkW >= 8 && vkW <= 254 && (GetAsyncKeyState(vkW) & 0x8000) != 0) upDownNow = true;
                    if (vkS >= 8 && vkS <= 254 && (GetAsyncKeyState(vkS) & 0x8000) != 0) upDownNow = true;
                }
                bool upDownJust = upDownNow && !s_singleItemUpDownPrev;
                s_singleItemUpDownPrev = upDownNow;
                if (upDownJust && KernelScreenActive() && !InputWidgetAlive() && g_navigator) {
                    nav::Screen* top = g_screenMgr->Top();
                    // Exclude screens that manage their own Up/Down polling directly
                    if (top != &g_battleSpellScreen && top != &g_tutorialScreen &&
                        top != &g_achieveMenuScreen && top != &g_historyScreen &&
                        top != &g_altarBlessScreen &&
                        top != &g_victoryScreen && top != &g_creditsScreen &&
                        top != &g_splashScreen && top != &g_modMenuScreen) {
                        g_navigator->ReannounceIfSingleItem(/*interrupt=*/true);
                    }
                }
            } catch (const std::exception& e) {
                DebugLog("[NAV] Tick threw: %s", e.what());
            } catch (...) {
                DebugLog("[NAV] Tick threw (unknown exception)");
            }
        }

        // While the in-game Mod Settings overlay is open (or draining close keys), pause all
        // underlying game hotkey/screen polling so nothing interrupts the mod menu.
        if (g_modMenuOpen || g_modMenuCloseCooldown > 0) {
            break;
        }

        // Detect and track game language (global.language is a string code like "en", "de", "zh-Hant").
        // Polls immediately until detected, then every 30 frames to catch mid-session language changes.
        if (!g_languageDetected || (g_frameCount % 30 == 0)) {
            const char* langCode = ReadGlobalString(self, other, "language");
            if (langCode && langCode[0]) {
                if (strcmp(langCode, g_gameLanguageCode) != 0) {
                    ApplyModLanguage(langCode);
                }
            } else if (!g_languageDetected && (g_frameCount - g_probeFrame > 300)) {
                g_languageDetected = true;
                LogMsg("Language detection: global.language not found, defaulting to English");
            }
        }

        // --- K. Every frame: keyboard input for navigation & mod hotkeys ---
        {
            ModAction modAction = ProcessInputKeys();
            bool uiOpen = g_inBattle ||
                          (g_screenMgr && g_screenMgr->Top() != nullptr) ||
                          (g_activeMenuObjIdx >= 0) ||
                          InputWidgetAlive() ||
                          g_realmSelActive;
            if (modAction != MOD_ACT_COUNT && uiOpen &&
                (modAction == MOD_ACT_POI_NEXT || modAction == MOD_ACT_POI_PREV ||
                 modAction == MOD_ACT_CAT_NEXT || modAction == MOD_ACT_CAT_PREV ||
                 modAction == MOD_ACT_POI_CLOSEST || modAction == MOD_ACT_POI_INFO)) {
                DebugLog("[HOTKEY] nav act=%d suppressed by uiOpen (battle=%d top=%p activeMenu=%d input=%d realmSel=%d)",
                         (int)modAction, g_inBattle ? 1 : 0,
                         (void*)(g_screenMgr ? g_screenMgr->Top() : nullptr),
                         g_activeMenuObjIdx, InputWidgetAlive() ? 1 : 0, g_realmSelActive ? 1 : 0);
            }
            switch (modAction) {
            case MOD_ACT_MENU: {
                const KeyBinding& mk = g_modConfig.keys[MOD_ACT_MENU];
                bool safeInTextInput = (mk.vk >= VK_F1 && mk.vk <= VK_F24) || mk.ctrl || mk.alt;
                if (!InputWidgetAlive() || safeInTextInput) {
                    OpenModMenu(self, other);
                }
                break;
            }
            case MOD_ACT_POI_NEXT:
                if (!uiOpen) CyclePOI(self, other, +1);
                break;
            case MOD_ACT_POI_PREV:
                if (!uiOpen) CyclePOI(self, other, -1);
                break;
            case MOD_ACT_CAT_NEXT:
                if (!uiOpen) CycleCategory(+1);
                break;
            case MOD_ACT_CAT_PREV:
                if (!uiOpen) CycleCategory(-1);
                break;
            case MOD_ACT_POI_CLOSEST:
                // Jump to the closest point of interest in the current category filter
                // (the POI list is sorted nearest first) and start navigating to it.
                if (!uiOpen) { g_navSel = -1; CyclePOI(self, other, +1); }
                break;
            case MOD_ACT_STOP_NAV:
                // Backspace also deletes characters in text inputs (naming), so ignore it there.
                if (!InputWidgetAlive() && (g_beaconActive || g_guideActive || g_pathGuidanceActive)) {
                    StopGuide();
                    g_pathGuidanceActive = false;
                    SpeakText(Tr(MSTR_POI_NAV_CANCELLED));
                }
                break;
            case MOD_ACT_PARTY_STATS:
                if (!InputWidgetAlive()) ReadCreatureStats(self, other);
                break;
            case MOD_ACT_POI_INFO:
                if (!uiOpen) AnnouncePOIInfo(self, other);
                break;
            case MOD_ACT_QUEST_INFO: {
                // Enumerate ONLY active quests from global.quests (verified from obj_questlog_Create_0:
                // global.quests = Current Quests, global.quests_completed = Completed Quests).
                // Iterating raw obj_quest instances would include every completed tutorial quest forever.
                std::string summary;
                std::vector<double> activeQIds = ReadActiveQuestInstances(self, other);
                std::vector<std::string> entries;
                for (double qInstId : activeQIds) {
                    const char* qn = ReadInstanceString(self, other, qInstId, "name");
                    if (!qn || !qn[0]) continue;
                    std::string qname(qn);
                    const char* qd = ReadInstanceString(self, other, qInstId, "desc");
                    std::string qdesc = (qd && qd[0]) ? std::string(qd) : std::string();
                    int imin = (int)ReadInstanceReal(self, other, qInstId, "item_min", 0);
                    int imax = (int)ReadInstanceReal(self, other, qInstId, "item_max", 0);
                    const char* iname = (imax > 0) ? ReadInstanceString(self, other, qInstId, "item_name") : NULL;
                    std::string entry = qname;
                    if (!qdesc.empty()) { entry += ". "; entry += qdesc; }
                    if (imax > 0) {
                        entry += " (" + TrPosOf(imin, imax);
                        if (iname && iname[0]) { entry += " "; entry += iname; }
                        entry += ")";
                    }
                    entries.push_back(entry);
                }
                int liveCount = (int)entries.size();
                if (liveCount == 1) {
                    summary = TrFmt(MSTR_QUEST_LABEL, entries[0]);
                } else if (liveCount > 1) {
                    summary = TrFmt(MSTR_ACTIVE_QUESTS_CNT, std::to_string(liveCount));
                    for (int idx = 0; idx < liveCount; idx++) {
                        summary += " " + std::to_string(idx + 1) + ": " + entries[idx];
                        if (!summary.empty() && summary.back() != '.' && summary.back() != ')') summary += ".";
                    }
                }
                if (!summary.empty()) {
                    SpeakText(summary.c_str());
                } else if (g_cachedQuestSummary[0]) {
                    SpeakText(g_cachedQuestSummary);
                } else if (g_questName[0]) {
                    std::string qBody = g_questDesc[0]
                        ? (std::string(g_questName) + ". " + std::string(g_questDesc))
                        : std::string(g_questName);
                    std::string qMsg = TrFmt(MSTR_QUEST_LABEL, qBody);
                    SpeakText(qMsg.c_str());
                } else {
                    SpeakText(Tr(MSTR_NO_ACTIVE_QUEST));
                }
                break;
            }
            case MOD_ACT_TUTORIAL_RECALL: {
                if (!g_lastTutorialTitle.empty() || !g_lastTutorialParas.empty()) {
                    std::string recalled = FormatTutorialRecall(g_lastTutorialTitle, g_lastTutorialParas);
                    SpeakText(recalled.c_str(), true);
                } else {
                    SpeakText(Tr(MSTR_NO_TUTORIAL_YET), true);
                }
                break;
            }
            case MOD_ACT_REALM_EFFECTS: {
                std::string effects = ReadActiveRealmEffects();
                SpeakText(effects.c_str(), true);
                break;
            }
            case MOD_ACT_MENU_INFO: {
                // If the Teleportation Shrine realm selector is open, read its Realm Info panel
                // (depth, enemy level, instability, realm properties, cost, Power).
                if (g_realmSelActive && g_realmSelInstId > 0) {
                    std::string info = FormatRealmSelectorInfoPanel(g_realmSelInstId);
                    if (!info.empty()) {
                        SpeakText(info.c_str(), true);
                        break;
                    }
                }
                // Read the active menu's info panel (.str) on demand — e.g. the Options screen's
                // "Difficulty / Ironman / Skip Story / Game Version" block — so it isn't spammed on
                // every arrow. Prefer the active menu, fall back to obj_menu.
                // When the kernel owns obj_menu, read ITS .str directly (the legacy active-menu
                // pointer is never obj_menu now); otherwise fall back to the legacy active menu.
                // Only obj_menu (the escape / Options screen) carries a real info panel in .str
                // ("Difficulty / Ironman / ..."). Other menus' .str holds raw stat numbers like
                // "38, 13, 28, 13, 18", which is useless to read — so never fall back to them.
                int infoObj = g_objIdx_menu;
                const char* panel = NULL;
                if (infoObj >= 0) {
                    double id = GetInstanceId(self, other, infoObj);
                    if (id > 0) panel = ReadInstanceString(self, other, id, "str");
                }
                if (panel && panel[0]) {
                    char cleaned[1024];
                    CleanTextForSpeech(panel, cleaned, sizeof(cleaned));
                    SpeakText(cleaned[0] ? cleaned : panel);
                } else {
                    SpeakText(Tr(MSTR_NO_MENU_INFO));
                }
                break;
            }
            case MOD_ACT_DETAIL_1:
            case MOD_ACT_DETAIL_2:
            case MOD_ACT_DETAIL_3:
            case MOD_ACT_DETAIL_4:
            case MOD_ACT_DETAIL_LIST:
                if (!InputWidgetAlive()) HandleDetailSectionAction(modAction, g_modConfig);
                break;
            case MOD_ACT_DEBUG_TOGGLE:
                g_debugMode = !g_debugMode;
                LogMsg("Debug mode %s", g_debugMode ? "ON" : "OFF");
                SpeakText(Tr(g_debugMode ? MSTR_DEBUG_ON : MSTR_DEBUG_OFF), true);
                break;
            case MOD_ACT_HELP: {
                std::string helpText = FormatDynamicHelpText(g_modConfig);
                SpeakText(helpText.c_str(), true);
                break;
            }
            default:
                break;
            }
        }

        // --- P. Every 3 frames: read player position ---
        if (g_objIdx_player >= 0 && (g_frameCount - g_probeFrame) % 3 == 0) {
            double instId = GetInstanceId(self, other, g_objIdx_player);
            if (instId > 0) {
                g_prevPlayerX = g_playerX;
                g_prevPlayerY = g_playerY;
                g_playerX = ReadInstanceReal(self, other, instId, "x", 0);
                g_playerY = ReadInstanceReal(self, other, instId, "y", 0);
                g_playerPosValid = true;

                // Room change detection: large position jump
                double jumpDist = sqrt((g_playerX - g_prevPlayerX) * (g_playerX - g_prevPlayerX) +
                                       (g_playerY - g_prevPlayerY) * (g_playerY - g_prevPlayerY));
                if (g_prevPlayerX != 0 && g_prevPlayerY != 0 && jumpDist > 640) {
                    DebugLog("Room change detected (jump=%.0f) — navigation stopped", jumpDist);
                    ResetPOIs();
                    ResetGrid();
                    StopAllPOIAudio();
                    StopBeacon();
                    g_pathGuidanceActive = false;
                }

                // Update visited cell tracking
                UpdateVisitedCell();

                // Ambient POI sounds are DISABLED (user request #2): the constant background beeping
                // toward every nearby POI was confusing. Directional audio now plays ONLY toward a POI
                // you actively select with [ / ] (the beacon below), not statically.
                // if (g_poisScanned && g_poiCount > 0 && !g_beaconActive) UpdatePOIAudio(...);

                // Update the audio beacon + wall-avoiding spoken step guidance toward the target
                TrackMovingTarget(self, other);
                if (g_beaconActive) {
                    UpdateBeacon(g_playerX, g_playerY, g_beaconTargetX, g_beaconTargetY);
                }
                UpdateGuide(self, other);

                // Track player .interacting variable for NPC interaction detection
                if (InstanceVarExists(self, other, instId, "interacting")) {
                    double interacting = ReadInstanceReal(self, other, instId, "interacting", 0);
                    if (g_playerInteractingTracked && interacting != g_playerInteracting) {
                        DebugLog("[INTERACT] player.interacting changed: %.0f -> %.0f at pos (%.0f, %.0f)",
                            g_playerInteracting, interacting, g_playerX, g_playerY);
                        if (interacting > 0) {
                            DebugLog("[INTERACT] Player started interacting!");
                        }
                    }
                    g_playerInteracting = interacting;
                    g_playerInteractingTracked = true;
                }
            } else {
                g_playerPosValid = false;
            }
        }

        // --- G. Live POI rescan: keep the navigation list + ambient audio fresh
        //     in the overworld (not in battle, not while a menu is up). Every 90
        //     frames (~1.5s). This makes map-wide POI finding reliable — new
        //     chests/exits appear, looted ones drop — without needing a keypress
        //     to trigger the first scan (graph-a11y: read live state each tick). ---
        if (g_playerPosValid && !g_inBattle && g_activeMenuObjIdx < 0 &&
            g_objIdx_player >= 0 && (g_frameCount - g_probeFrame) % 90 == 0) {
            ScanPOIs(self, other);
            PrunDeadPOIs(self, other);
            FollowActivePOI();
        }

        // --- A. Every frame: read state and menuSelected on the active menu object ---
        if (g_activeMenuObjIdx >= 0 && (g_frameCount - g_probeFrame) % g_activeFrameInterval == 0) {
            double instId = GetInstanceId(self, other, g_activeMenuObjIdx);
            if (instId > 0) {
                // --- A0. Check for confirmation dialog (mode > 0 with cmenu/cSelected) ---
                // Used by spec chooser and other menus for Yes/No confirmation
                bool inConfirmMode = false;
                if (InstanceVarExists(self, other, instId, "mode")) {
                    double mode = ReadInstanceReal(self, other, instId, "mode", 0);
                    if (mode > 0 && InstanceVarExists(self, other, instId, "cSelected")) {
                        inConfirmMode = true;
                        // Confirmation mode — read from cmenu/cSelected instead
                        double cSel = ReadInstanceReal(self, other, instId, "cSelected", -999);
                        if (cSel != g_activeConfirmSel) {
                            g_activeConfirmSel = cSel;
                            int cSelInt = (int)cSel;

                            // On first entry into confirm mode, speak the prompt
                            if (g_activeConfirmMode == 0) {
                                const char* confirmMsg = ReadInstanceString(self, other, instId, "message");
                                if (!confirmMsg || !confirmMsg[0])
                                    confirmMsg = ReadInstanceString(self, other, instId, "desc");
                                if (confirmMsg && confirmMsg[0]) {
                                    confirmMsg = SubstitutePlaceholders(confirmMsg);
                                    SpeakText(confirmMsg);
                                    DebugLog("  Confirm prompt: \"%s\"", confirmMsg);
                                } else if (g_lastSpokenSpecName[0]) {
                                    // For spec chooser: use last navigated spec name
                                    std::string confirmMsg2 = TrFmt(MSTR_PLAY_AS_Q, g_lastSpokenSpecName);
                                    SpeakText(confirmMsg2.c_str());
                                    DebugLog("  Confirm prompt: %s", confirmMsg2.c_str());
                                }
                            }

                            // Read cmenu array for the confirmation text
                            if (InstanceVarExists(self, other, instId, "cmenu")) {
                                RValue cmArgs[2];
                                MakeRealRValue(&cmArgs[0], instId);
                                RefString cmRef;
                                MakeStringRValue(&cmArgs[1], &cmRef, "cmenu");
                                RValue cmArr;
                                memset(&cmArr, 0, sizeof(cmArr));
                                g_fn_variable_instance_get(cmArr, self, other, 2, cmArgs);
                                if (cmArr.kind == KIND_ARRAY) {
                                    RValue elem;
                                    const char* itemText = NULL;
                                    if (cSelInt >= 1 && ReadArrayElement(cmArr, cSelInt, elem))
                                        itemText = RValueToString(elem);
                                    if (!itemText && cSelInt >= 0 && ReadArrayElement(cmArr, cSelInt, elem))
                                        itemText = RValueToString(elem);
                                    if (itemText && itemText[0]) {
                                        SpeakText(itemText, false);
                                        DebugLog("  Confirm menu: cSelected=%.0f -> \"%s\"", cSel, itemText);
                                    } else {
                                        std::string optMsg = TrFmt(MSTR_OPTION_NUM, std::to_string(cSelInt));
                                        SpeakText(optMsg.c_str(), false);
                                        DebugLog("  Confirm menu: cSelected=%.0f (no text)", cSel);
                                    }
                                }
                            }
                            g_activeConfirmMode = (int)mode;
                        }
                    } else if (g_activeConfirmMode > 0) {
                        // Mode went back to 0, reset confirm state
                        g_activeConfirmMode = 0;
                        g_activeConfirmSel = -999;
                        g_activeMenuSel = -999; // force re-read of main selection
                        DebugLog("  Confirm mode ended, back to normal menu");
                    }
                }

                if (!inConfirmMode) {
                // Read "state" to determine which menuSelected/menuText suffix to use
                double state = ReadInstanceReal(self, other, instId, "state", 0);
                int stateInt = (int)state;

                // Build variable names based on state, using the detected base names
                // Use cached vars if state hasn't changed, otherwise resolve fresh
                char selVarName[32];
                char textVarName[32];

                if (state == g_cachedForState && g_cachedForMenuObj == g_activeMenuObjIdx && g_cachedSelVar[0] && g_cachedTextVar[0] && (stateInt == 0 || g_activeMenuObjIdx == g_objIdx_menu || g_suffixConfirmed)) {
                    // Use cached variable names (same state, no need to re-resolve)
                    strncpy(selVarName, g_cachedSelVar, sizeof(selVarName) - 1);
                    selVarName[sizeof(selVarName) - 1] = '\0';
                    strncpy(textVarName, g_cachedTextVar, sizeof(textVarName) - 1);
                    textVarName[sizeof(textVarName) - 1] = '\0';
                } else {
                    // Resolve variable names for this state
                    strncpy(selVarName, g_activeMenuSelVar, sizeof(selVarName) - 1);
                    selVarName[sizeof(selVarName) - 1] = '\0';
                    strncpy(textVarName, g_activeMenuTextVar, sizeof(textVarName) - 1);
                    textVarName[sizeof(textVarName) - 1] = '\0';

                    if (stateInt > 0) {
                        if (g_activeMenuObjIdx == g_objIdx_menu) {
                            // obj_menu: submenu items in "menu" array
                            strncpy(textVarName, "menu", sizeof(textVarName) - 1);
                        } else {
                            // Non-obj_menu with state > 0: the game may reuse suffixed vars
                            // (e.g., state 6 uses menuSelected3/menuText3, NOT menuSelected6)
                            // Strategy: snapshot all suffixed selection vars on state change,
                            // then detect which one actually changes when the user navigates.

                            if (!g_suffixConfirmed) {
                                // Check all watched selection vars for changes
                                for (int ws = 0; ws < MAX_WATCH_SUFFIXES; ws++) {
                                    if (!g_watchSelExists[ws]) continue;
                                    char wSelName[32];
                                    if (ws == 0) {
                                        strncpy(wSelName, g_activeMenuSelVar, sizeof(wSelName) - 1);
                                        wSelName[sizeof(wSelName) - 1] = '\0';
                                    } else {
                                        snprintf(wSelName, sizeof(wSelName), "%s%d", g_activeMenuSelVar, ws);
                                    }
                                    double curVal = ReadInstanceReal(self, other, instId, wSelName, -999);
                                    if (curVal != g_watchSelValues[ws] && curVal >= 1) {
                                        // This suffix's selection variable changed — it's the active one!
                                        g_suffixConfirmed = true;
                                        g_confirmedSuffix = ws;
                                        DebugLog("  Multi-watch: suffix %d confirmed (sel changed %.0f -> %.0f)",
                                            ws, g_watchSelValues[ws], curVal);
                                        break;
                                    }
                                }
                            }

                            if (g_suffixConfirmed) {
                                // Use the confirmed suffix
                                if (g_confirmedSuffix == 0) {
                                    strncpy(selVarName, g_activeMenuSelVar, sizeof(selVarName) - 1);
                                    selVarName[sizeof(selVarName) - 1] = '\0';
                                    strncpy(textVarName, g_activeMenuTextVar, sizeof(textVarName) - 1);
                                    textVarName[sizeof(textVarName) - 1] = '\0';
                                } else {
                                    snprintf(selVarName, sizeof(selVarName), "%s%d", g_activeMenuSelVar, g_confirmedSuffix);
                                    snprintf(textVarName, sizeof(textVarName), "%s%d", g_activeMenuTextVar, g_confirmedSuffix);
                                }
                            } else {
                                // Not yet confirmed — use initial guess:
                                // 1. Try exact state suffix (menuSelectedN where N=state)
                                snprintf(selVarName, sizeof(selVarName), "%s%d", g_activeMenuSelVar, stateInt);
                                snprintf(textVarName, sizeof(textVarName), "%s%d", g_activeMenuTextVar, stateInt);
                                if (!InstanceVarExists(self, other, instId, selVarName)) {
                                    // State suffix doesn't exist; use base vars as initial guess
                                    // (will be corrected once user navigates and multi-watch detects the right suffix)
                                    strncpy(selVarName, g_activeMenuSelVar, sizeof(selVarName) - 1);
                                    selVarName[sizeof(selVarName) - 1] = '\0';
                                    strncpy(textVarName, g_activeMenuTextVar, sizeof(textVarName) - 1);
                                    textVarName[sizeof(textVarName) - 1] = '\0';
                                }
                            }
                        }
                    }

                    // Cache the resolved names
                    g_cachedForState = state;
                    g_cachedForMenuObj = g_activeMenuObjIdx;
                    strncpy(g_cachedSelVar, selVarName, sizeof(g_cachedSelVar) - 1);
                    g_cachedSelVar[sizeof(g_cachedSelVar) - 1] = '\0';
                    strncpy(g_cachedTextVar, textVarName, sizeof(g_cachedTextVar) - 1);
                    g_cachedTextVar[sizeof(g_cachedTextVar) - 1] = '\0';
                }

                // Re-detect text array if current one doesn't exist on the instance
                // (handles timing: game may populate arrays after object creation)
                if (!InstanceVarExists(self, other, instId, textVarName)) {
                    const char* retryCandidates[] = {
                        "menuText", "options", "items", "choices", "spells",
                        "beastiary_list", "menu", "owned"
                    };
                    for (int rt = 0; rt < 8; rt++) {
                        if (!InstanceVarExists(self, other, instId, retryCandidates[rt])) continue;
                        RValue chkArgs[2];
                        MakeRealRValue(&chkArgs[0], instId);
                        RefString chkRef;
                        MakeStringRValue(&chkArgs[1], &chkRef, retryCandidates[rt]);
                        RValue chkVal;
                        memset(&chkVal, 0, sizeof(chkVal));
                        g_fn_variable_instance_get(chkVal, self, other, 2, chkArgs);
                        if (chkVal.kind == KIND_ARRAY) {
                            RValue elem;
                            bool hasString = false;
                            if (ReadArrayElement(chkVal, 1, elem) && elem.kind == KIND_STRING) hasString = true;
                            if (!hasString && ReadArrayElement(chkVal, 0, elem) && elem.kind == KIND_STRING) hasString = true;
                            if (hasString) {
                                strncpy(textVarName, retryCandidates[rt], sizeof(textVarName) - 1);
                                textVarName[sizeof(textVarName) - 1] = '\0';
                                // Update both the cache and the stored text var
                                strncpy(g_cachedTextVar, textVarName, sizeof(g_cachedTextVar) - 1);
                                g_cachedTextVar[sizeof(g_cachedTextVar) - 1] = '\0';
                                strncpy(g_activeMenuTextVar, textVarName, sizeof(g_activeMenuTextVar) - 1);
                                g_activeMenuTextVar[sizeof(g_activeMenuTextVar) - 1] = '\0';
                                DebugLog("  Text array re-detected: %s", textVarName);
                                break;
                            }
                        }
                    }
                }

                // Announce state changes
                if (state != g_activeMenuState) {
                    DebugLog("Menu state changed: %.0f -> %.0f (using %s / %s)",
                        g_activeMenuState, state, selVarName, textVarName);
                    g_activeMenuState = state;
                    g_activeMenuSel = -999; // reset selection to force re-read
                    g_stateChangeFrame = g_frameCount; // cooldown to let game update arrays

                    // Initialize multi-watch: snapshot all suffixed selection variables
                    g_suffixConfirmed = false;
                    g_confirmedSuffix = -1;
                    for (int ws = 0; ws < MAX_WATCH_SUFFIXES; ws++) {
                        char wSelName[32];
                        if (ws == 0) {
                            strncpy(wSelName, g_activeMenuSelVar, sizeof(wSelName) - 1);
                            wSelName[sizeof(wSelName) - 1] = '\0';
                        } else {
                            snprintf(wSelName, sizeof(wSelName), "%s%d", g_activeMenuSelVar, ws);
                        }
                        if (InstanceVarExists(self, other, instId, wSelName)) {
                            g_watchSelExists[ws] = true;
                            g_watchSelValues[ws] = ReadInstanceReal(self, other, instId, wSelName, -999);
                        } else {
                            g_watchSelExists[ws] = false;
                            g_watchSelValues[ws] = -999;
                        }
                    }

                    // Announce submenu title on state change
                    if (stateInt > 0 && g_lastSpokenMenuItem[0]) {
                        // The last selected item IS the submenu we're entering
                        SpeakText(g_lastSpokenMenuItem);
                        DebugLog("  Submenu: \"%s\"", g_lastSpokenMenuItem);
                    } else if (stateInt == 0) {
                        // Going back to main menu — re-announce title
                        const char* titleStr = ReadInstanceString(self, other, instId, "title");
                        if (titleStr && titleStr[0]) {
                            SpeakText(titleStr);
                            DebugLog("  Back to: \"%s\"", titleStr);
                        }
                    }

                    // Dump the menuText array for this state
                    RValue mtArgs[2];
                    MakeRealRValue(&mtArgs[0], instId);
                    RefString mtRef;
                    MakeStringRValue(&mtArgs[1], &mtRef, textVarName);
                    RValue menuTextArr;
                    memset(&menuTextArr, 0, sizeof(menuTextArr));
                    g_fn_variable_instance_get(menuTextArr, self, other, 2, mtArgs);
                    if (menuTextArr.kind == KIND_ARRAY) {
                        int len = GetArrayLength(menuTextArr, 20);
                        DebugLog("  %s array (%d entries):", textVarName, len);
                        for (int i = 0; i < len && i < 15; i++) {
                            RValue elem;
                            if (ReadArrayElement(menuTextArr, i, elem)) {
                                LogRValue("    ", textVarName, elem);
                            }
                        }
                    }

                    // When state changes in obj_menu, dump all named text arrays for diagnostics
                    // This helps us discover which array holds submenu content for each state
                    if (stateInt > 0) {
                        const char* subArrays[] = {
                            "gamText", "resText", "disText", "libText", "libText2", "libText3",
                            "critText", "achText", "noteText", "stratText", "menu"
                        };
                        for (int sa = 0; sa < 11; sa++) {
                            if (InstanceVarExists(self, other, instId, subArrays[sa])) {
                                RValue saArgs[2];
                                MakeRealRValue(&saArgs[0], instId);
                                RefString saRef;
                                MakeStringRValue(&saArgs[1], &saRef, subArrays[sa]);
                                RValue saArr;
                                memset(&saArr, 0, sizeof(saArr));
                                g_fn_variable_instance_get(saArr, self, other, 2, saArgs);
                                if (saArr.kind == KIND_ARRAY) {
                                    int saLen = GetArrayLength(saArr, 20);
                                    DebugLog("  STATE %d: %s array (%d entries):", stateInt, subArrays[sa], saLen);
                                    for (int i = 0; i < saLen && i < 10; i++) {
                                        RValue elem;
                                        if (ReadArrayElement(saArr, i, elem)) {
                                            LogRValue("    ", subArrays[sa], elem);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Check for page changes in multi-page menus
                if (InstanceVarExists(self, other, instId, "page")) {
                    double page = ReadInstanceReal(self, other, instId, "page", -1);
                    if (page != g_activeMenuPage && page >= 1) {
                        g_activeMenuPage = page;
                        double pages = ReadInstanceReal(self, other, instId, "pages", 1);
                        if (pages > 1) {
                            std::string pageMsg = TrPageOf((int)page, (int)pages);
                            SpeakText(pageMsg.c_str(), false);
                            DebugLog("  %s", pageMsg.c_str());
                        }
                        g_activeMenuSel = -999; // force re-read of current item
                    }
                }

                // Check if Up/Down/W/S (or remapped Up/Down) was just pressed (for single-item list re-announce)
                bool arrowPressed = false;
                {
                    static bool s_legacyUpDownPrev = false;
                    bool udNow = ((GetAsyncKeyState(VK_UP) & 0x8000) != 0) ||
                                 ((GetAsyncKeyState(VK_DOWN) & 0x8000) != 0) ||
                                 ((GetAsyncKeyState('W') & 0x8000) != 0) ||
                                 ((GetAsyncKeyState('S') & 0x8000) != 0);
                    if (!udNow && g_fn_variable_global_get) {
                        int vkW = (int)ReadGlobalReal("mapW", 0.0);
                        int vkS = (int)ReadGlobalReal("mapS", 0.0);
                        if (vkW >= 8 && vkW <= 254 && (GetAsyncKeyState(vkW) & 0x8000) != 0) udNow = true;
                        if (vkS >= 8 && vkS <= 254 && (GetAsyncKeyState(vkS) & 0x8000) != 0) udNow = true;
                    }
                    arrowPressed = udNow && !s_legacyUpDownPrev;
                    s_legacyUpDownPrev = udNow;
                }

                // Read the current selection
                double sel = ReadInstanceReal(self, other, instId, selVarName, -999);
                bool selChanged = (sel != g_activeMenuSel && sel >= 0);
                // Re-announce on Up/Down press even if selection didn't change (single-item lists)
                // Cooldown: at most once per 15 frames (~0.25s) to prevent accidental repeat
                bool forceReannounce = (!selChanged && arrowPressed && sel >= 0 && g_activeMenuSel >= 0
                    && !InputWidgetAlive()
                    && (g_frameCount - g_lastForceReannounceFrame) >= 15);
                if (selChanged || forceReannounce) {
                    if (forceReannounce) g_lastForceReannounceFrame = g_frameCount;
                    g_activeMenuSel = sel;
                    int selInt = (int)sel;

                    // Suppress selection announcement during prompt or state-change cooldown,
                    // or while a graph-a11y kernel screen (spec/language) is focused on top —
                    // that screen owns speech; the menu behind it must not announce/spam.
                    if (KernelScreenSuppressesLegacy(g_activeMenuObjIdx)) {
                        DebugLog("  %s: %.0f (suppressed, kernel screen active)", selVarName, sel);
                    } else if ((g_frameCount - g_promptSpokenFrame) < PROMPT_COOLDOWN_FRAMES) {
                        DebugLog("  %s: %.0f (suppressed, prompt cooldown)", selVarName, sel);
                    } else if ((g_frameCount - g_stateChangeFrame) < STATE_CHANGE_COOLDOWN) {
                        DebugLog("  %s: %.0f (suppressed, state-change cooldown)", selVarName, sel);
                    } else {
                    DebugLog("  %s: %.0f -> %.0f", selVarName, g_activeMenuSel, sel);

                    // Read text array for item name
                    RValue mtArgs[2];
                    MakeRealRValue(&mtArgs[0], instId);
                    RefString mtRef;
                    MakeStringRValue(&mtArgs[1], &mtRef, textVarName);
                    RValue menuTextArr;
                    memset(&menuTextArr, 0, sizeof(menuTextArr));
                    g_fn_variable_instance_get(menuTextArr, self, other, 2, mtArgs);

                    const char* itemText = NULL;
                    if (menuTextArr.kind == KIND_ARRAY) {
                        // menuText[0] = item count, menuText[sel] = item text
                        RValue elem;
                        if (selInt >= 1 && ReadArrayElement(menuTextArr, selInt, elem)) {
                            itemText = RValueToString(elem);
                        }
                        if (!itemText && selInt >= 0 && ReadArrayElement(menuTextArr, selInt, elem)) {
                            itemText = RValueToString(elem);
                        }
                    }

                    // Pre-clean text to check if it has actual content after tag stripping
                    char cleanedItem[512] = "";
                    if (itemText && itemText[0]) {
                        CleanTextForSpeech(itemText, cleanedItem, sizeof(cleanedItem));
                    }

                    if (cleanedItem[0] != '\0') {
                        // Check for .str value (toggle/value state for settings menus).
                        // EXCEPTION: obj_menu's `.str` is a screen-level info panel (Difficulty /
                        // Ironman / Skip Story / Game Version), NOT a per-item value — appending it to
                        // every item spams it on each arrow. There it's read on demand via `;` instead.
                        const char* strAppend = (g_activeMenuObjIdx == g_objIdx_menu)
                                                    ? NULL
                                                    : ReadInstanceString(self, other, instId, "str");
                        if (strAppend && strAppend[0]) {
                            static char combinedBuf[1024];
                            snprintf(combinedBuf, sizeof(combinedBuf), "%s: %s", itemText, strAppend);
                            SpeakText(combinedBuf);
                            DebugLog("  -> \"%s: %s\"", itemText, strAppend);
                            // Update .str tracker to prevent double-speak
                            strncpy(g_activeMenuLastStr, strAppend, sizeof(g_activeMenuLastStr) - 1);
                            g_activeMenuLastStr[sizeof(g_activeMenuLastStr) - 1] = '\0';
                        } else {
                            SpeakText(itemText);
                            DebugLog("  -> \"%s\"", itemText);
                        }
                        // Track last spoken item for submenu title
                        strncpy(g_lastSpokenMenuItem, cleanedItem, sizeof(g_lastSpokenMenuItem) - 1);
                        g_lastSpokenMenuItem[sizeof(g_lastSpokenMenuItem) - 1] = '\0';
                    } else {
                        // No text in array — try screen-specific readers, then generic fallbacks.
                        // (obj_specchoose is owned by the graph-a11y navigator and never reaches here
                        // — the B-scan skips it — so there is no spec-chooser branch.)
                        // (obj_notebook is now kernel-owned by g_notebookScreen.)
                        bool spoke = false;

                        if (!spoke) {
                            // Try "name" variable (e.g. obj_specchoose creature name)
                            const char* nameStr = ReadInstanceString(self, other, instId, "name");
                            if (nameStr && nameStr[0]) {
                                // Speak the item/menu name directly. (Previously this branch looked the
                                // name up as a spec CLASS and read the whole class description — which
                                // mis-fired on ANY menu whose .name collided with a class/creature name,
                                // e.g. a loot popup named "Power" replaying the Animator flavor text.
                                // The spec chooser is kernel-owned now, so that lookup is pure liability.)
                                char nameBuf[288];
                                CleanTextForSpeech(nameStr, nameBuf, sizeof(nameBuf));
                                // Loot toasts (obj_artifactbox) carry a stack quantity — append it so
                                // "Essence" and "Power" pickups are informative and distinguishable.
                                if (InstanceVarExists(self, other, instId, "quantity")) {
                                    int q = (int)ReadInstanceReal(self, other, instId, "quantity", 0);
                                    if (q > 1) {
                                        size_t l = strlen(nameBuf);
                                        snprintf(nameBuf + l, sizeof(nameBuf) - l, ", %d", q);
                                    }
                                }
                                SpeakText(nameBuf);
                                DebugLog("  -> name: \"%s\"", nameBuf);
                            } else {
                                // Try creature ID lookup (bestiary/summoning)
                                bool foundCreature = false;
                                if (InstanceVarExists(self, other, instId, "creature")) {
                                    int creatureId = (int)ReadInstanceReal(self, other, instId, "creature", -1);
                                    const char* creatureName = GetCreatureName(creatureId);
                                    if (creatureName) {
                                        const char* classStr = ReadInstanceString(self, other, instId, "class");
                                        static char creatureBuf[256];
                                        if (classStr && classStr[0]) {
                                            snprintf(creatureBuf, sizeof(creatureBuf), "%s. %s", creatureName, classStr);
                                        } else {
                                            strncpy(creatureBuf, creatureName, sizeof(creatureBuf) - 1);
                                            creatureBuf[sizeof(creatureBuf) - 1] = '\0';
                                        }
                                        SpeakText(creatureBuf);
                                        DebugLog("  -> creature %d: \"%s\"", creatureId, creatureBuf);
                                        foundCreature = true;
                                    }
                                }

                                if (!foundCreature) {
                                    // Try description variables for library/bestiary/spell menus.
                                    // (The language picker is owned by the graph-a11y navigator and
                                    // never reaches here — the B-scan skips obj_languagechoose.)
                                    const char* descVars[] = { "selstr", "rstr", "matname", "desc", "description", "info", "class", "src", "sortname", "txt", "title", "text" };
                                    bool foundDesc = false;
                                    for (int dv = 0; dv < 12; dv++) {
                                        const char* dvVal = ReadInstanceString(self, other, instId, descVars[dv]);
                                        if (dvVal && dvVal[0]) {
                                            SpeakText(dvVal);
                                            DebugLog("  -> %s: \"%s\"", descVars[dv], dvVal);
                                            foundDesc = true;
                                            break;
                                        }
                                    }
                                    if (!foundDesc) {
                                        std::string itemMsg = TrFmt(MSTR_ITEM_NUM, std::to_string(selInt));
                                        SpeakText(itemMsg.c_str());
                                        DebugLog("  -> no text for %s[%d]", textVarName, selInt);
                                    }
                                }
                            }
                        }
                    }
                    } // end else (not in prompt cooldown)
                }

                // Track .str changes — for toggle/value updates (e.g., pressing Enter on a setting)
                // Selection-change .str is already handled above (appended to item text),
                // this catches in-place value changes where selection stays the same
                {
                    const char* strVal = ReadInstanceString(self, other, instId, "str");
                    if (strVal && strVal[0]) {
                        if (strcmp(strVal, g_activeMenuLastStr) != 0) {
                            bool hadPrevious = (g_activeMenuLastStr[0] != '\0');
                            strncpy(g_activeMenuLastStr, strVal, sizeof(g_activeMenuLastStr) - 1);
                            g_activeMenuLastStr[sizeof(g_activeMenuLastStr) - 1] = '\0';
                            // Only speak if we had a previous value (skip first read to avoid
                            // double-speaking on menu open — selection handler already spoke it)
                            if (hadPrevious) {
                                SpeakText(strVal, false);
                                DebugLog("  .str changed: \"%s\"", strVal);
                            }
                        }
                    }
                }

                } // end if (!inConfirmMode)
            } else {
                // Object died — clear active menu
                DebugLog("Active menu obj[%d] died", g_activeMenuObjIdx);
                g_activeMenuObjIdx = -1;
                g_activeMenuInstId = -1;
                g_activeMenuSel = -999;
                g_activeMenuLastStr[0] = '\0';
                g_activeMenuState = -999;
                g_activeConfirmMode = 0;
                g_activeConfirmSel = -999;
            }
        }

        // --- A2. Every few frames: check message object text ---
        if ((g_frameCount - g_probeFrame) % 10 == 0) {
            if (g_activeMessageObjIdx >= 0) {
                double instId = GetInstanceId(self, other, g_activeMessageObjIdx);
                if (instId > 0) {
                    const char* text = ReadInstanceString(self, other, instId, "msg");
                    if (!text || !text[0]) text = ReadInstanceString(self, other, instId, "message");
                    if (!text || !text[0]) text = ReadInstanceString(self, other, instId, "piece");
                    text = SubstitutePlaceholders(text);
                    if (text && text[0] && strcmp(text, g_lastMessageText) != 0) {
                        strncpy(g_lastMessageText, text, sizeof(g_lastMessageText) - 1);
                        g_lastMessageText[sizeof(g_lastMessageText) - 1] = '\0';
                        // Learn NPC interaction point from dialog speaker
                        const char* colon = strchr(text, ':');
                        if (colon && colon - text < 32 && colon - text > 1 && g_playerPosValid) {
                            char speaker[48];
                            int len = (int)(colon - text);
                            strncpy(speaker, text, len);
                            speaker[len] = '\0';
                            // Only learn if speaker starts with uppercase (NPC name, not narration)
                            if (speaker[0] >= 'A' && speaker[0] <= 'Z' && speaker[0] != '(') {
                                const char* npcName = MapSpeakerToNPC(speaker);
                                if (npcName) {
                                    LearnInteractPointNear(npcName, g_playerX, g_playerY, PlayerFacingDeg());
                                }
                            }
                        }
                        // Suppress redundant "<Class> <Name> is level X." target bar message when
                        // A5-target is active (it already announces Ally/Enemy, Name, Level, Class, HP).
                        bool suppressTargetLvl = (g_inBattle && g_activeMessageObjIdx == g_objIdx_battlemessage &&
                                                  ReadGlobalReal(self, other, "needselector") > 0 &&
                                                  strstr(text, " is level ") != NULL);
                        if (!suppressTargetLvl) {
                            // Do not interrupt battle floating text or spell book with battle status bar updates
                            bool isBattleBar = (g_inBattle && g_activeMessageObjIdx == g_objIdx_battlemessage);
                            bool msgInterrupt = !isBattleBar && !(g_objIdx_battlespellbook >= 0 &&
                                                  GetInstanceId(self, other, g_objIdx_battlespellbook) > 0);
                            SpeakText(text, msgInterrupt);
                        }
                        DebugLog("Message text changed: \"%s\"%s", text, suppressTargetLvl ? " (suppressed, target selector active)" : "");
                    }
                } else {
                    DebugLog("Message obj[%d] died", g_activeMessageObjIdx);
                    g_activeMessageObjIdx = -1;
                    g_activeMessageInstId = -1;
                    g_lastMessageText[0] = '\0';
                }
            }
            // If no message tracked, adopt live obj_battlemessage (in battle) or obj_message immediately
            // so dialog/battle messages never wait for the 2-second B-scan.
            if (g_activeMessageObjIdx < 0) {
                int candidateMsgObj = -1;
                if (g_inBattle && g_objIdx_battlemessage >= 0 && GetInstanceId(self, other, g_objIdx_battlemessage) > 0) {
                    candidateMsgObj = g_objIdx_battlemessage;
                } else if (g_messageObjIndex >= 0 && GetInstanceId(self, other, g_messageObjIndex) > 0) {
                    candidateMsgObj = g_messageObjIndex;
                }
                if (candidateMsgObj >= 0) {
                    double instId = GetInstanceId(self, other, candidateMsgObj);
                    if (instId > 0) {
                        const char* text = ReadInstanceString(self, other, instId, "msg");
                        if (!text || !text[0]) text = ReadInstanceString(self, other, instId, "message");
                        if (!text || !text[0]) text = ReadInstanceString(self, other, instId, "piece");
                        text = SubstitutePlaceholders(text);
                        if (text && text[0] && strcmp(text, g_lastMessageText) != 0) {
                            g_activeMessageObjIdx = candidateMsgObj;
                            g_activeMessageInstId = instId;
                            strncpy(g_lastMessageText, text, sizeof(g_lastMessageText) - 1);
                            g_lastMessageText[sizeof(g_lastMessageText) - 1] = '\0';
                            // Learn NPC interaction point from dialog speaker
                            const char* colon = strchr(text, ':');
                            if (colon && colon - text < 32 && colon - text > 1 && g_playerPosValid) {
                                char speaker[48];
                                int len = (int)(colon - text);
                                strncpy(speaker, text, len);
                                speaker[len] = '\0';
                                if (speaker[0] >= 'A' && speaker[0] <= 'Z' && speaker[0] != '(') {
                                    const char* npcName = MapSpeakerToNPC(speaker);
                                    if (npcName) {
                                        LearnInteractPointNear(npcName, g_playerX, g_playerY, PlayerFacingDeg());
                                    }
                                }
                            }
                            bool isBattleBar = (g_inBattle && candidateMsgObj == g_objIdx_battlemessage);
                            bool suppressTargetLvl = (isBattleBar &&
                                                      ReadGlobalReal(self, other, "needselector") > 0 &&
                                                      strstr(text, " is level ") != NULL);
                            if (!suppressTargetLvl) {
                                SpeakText(text, !isBattleBar);
                            }
                            DebugLog("Message obj adopted[%d]: \"%s\"", candidateMsgObj, text);
                        }
                    }
                }
            }
        }

        // --- A3. Every few frames: check input field text ---
        if (g_activeInputObjIdx >= 0 && (g_frameCount - g_probeFrame) % 15 == 0) {
            double instId = GetInstanceId(self, other, g_activeInputObjIdx);
            if (instId > 0) {
                const char* text = ReadInstanceString(self, other, instId, "str");
                if (text && strcmp(text, g_lastInputText) != 0) {
                    strncpy(g_lastInputText, text, sizeof(g_lastInputText) - 1);
                    g_lastInputText[sizeof(g_lastInputText) - 1] = '\0';
                    if (text[0]) {
                        SpeakText(text);
                        DebugLog("Input text changed: \"%s\"", text);
                    }
                    // Cache player name if this is the naming input
                    double naming = ReadInstanceReal(self, other, instId, "naming", -1);
                    if (naming == 0 && text[0]) {
                        strncpy(g_playerName, text, sizeof(g_playerName) - 1);
                        g_playerName[sizeof(g_playerName) - 1] = '\0';
                    }
                }
            } else {
                DebugLog("Input obj[%d] died", g_activeInputObjIdx);
                g_activeInputObjIdx = -1;
                g_activeInputInstId = -1;
                g_lastInputText[0] = '\0';
            }
        }

        // --- A4. Every few frames: check text input field for per-character feedback ---
        // Per-character text-entry echo (name entry etc.). obj_input_text (the TextInput widget)
        // holds the live text in `.text`. The B-scan often never tags g_activeInputTextObjIdx (the
        // widget is already alive when we look), which is why typed letters were silent — so we fall
        // back to the START-cached object index. On first adoption we baseline SILENTLY so pre-existing
        // text isn't dumped; thereafter we speak only the delta.
        {
            int itObj = (g_activeInputTextObjIdx >= 0) ? g_activeInputTextObjIdx : g_objIdx_inputText;
            static int s_itTrackedObj = -1;
            if (itObj >= 0 && (g_frameCount - g_probeFrame) % 3 == 0) {
                double instId = GetInstanceId(self, other, itObj);
                if (instId > 0) {
                    const char* text = ReadInstanceString(self, other, instId, "text");
                    if (!text) text = "";
                    if (s_itTrackedObj != itObj) {
                        // Just became active — baseline and announce text-input entry so the player
                        // knows they are typing in a text box (e.g. obj_input_big in Notebook).
                        s_itTrackedObj = itObj;
                        strncpy(g_lastInputFieldText, text, sizeof(g_lastInputFieldText) - 1);
                        g_lastInputFieldText[sizeof(g_lastInputFieldText) - 1] = '\0';
                        if (g_objIdx_inputBig >= 0) {
                            double bigId = GetInstanceId(self, other, g_objIdx_inputBig);
                            if (bigId > 0) {
                                const char* pr = ReadInstanceString(self, other, bigId, "desc");
                                if (!pr || !pr[0]) pr = ReadInstanceString(self, other, bigId, "prompt");
                                std::string intro = (pr && pr[0]) ? std::string(pr) : std::string(Tr(MSTR_TEXT_INPUT_PROMPT));
                                // Trim whitespace-only initial buffer (" ")
                                const char* t = text;
                                while (*t == ' ') t++;
                                if (*t) {
                                    if (intro.back() != '.' && intro.back() != '!' && intro.back() != '?') intro += ".";
                                    intro += " " + TrFmt(MSTR_CURRENT_TEXT, std::string(t));
                                }
                                SpeakText(intro.c_str(), true);
                            }
                        }
                    } else if (strcmp(text, g_lastInputFieldText) != 0) {
                        int oldLen = (int)strlen(g_lastInputFieldText);
                        int newLen = (int)strlen(text);
                        if (newLen > oldLen && strncmp(text, g_lastInputFieldText, oldLen) == 0 && (newLen - oldLen) <= 4) {
                            // One ASCII or UTF-8 character added — speak just the new character.
                            char charBuf[8];
                            int diff = newLen - oldLen;
                            memcpy(charBuf, text + oldLen, diff);
                            charBuf[diff] = '\0';
                            SpeakText(charBuf);
                        } else if (newLen < oldLen && strncmp(text, g_lastInputFieldText, newLen) == 0 && (oldLen - newLen) <= 4) {
                            // One ASCII or UTF-8 character deleted — speak deleted char + localized "deleted".
                            char chBuf[8];
                            int diff = oldLen - newLen;
                            memcpy(chBuf, g_lastInputFieldText + newLen, diff);
                            chBuf[diff] = '\0';
                            std::string delMsg = TrFmt(MSTR_INPUT_DELETED, std::string(chBuf));
                            SpeakText(delMsg.c_str());
                        } else if (newLen == 0) {
                            SpeakText(Tr(MSTR_INPUT_CLEARED));
                        } else {
                            // Multiple chars changed at once — speak the whole text.
                            SpeakText(text);
                        }
                        strncpy(g_lastInputFieldText, text, sizeof(g_lastInputFieldText) - 1);
                        g_lastInputFieldText[sizeof(g_lastInputFieldText) - 1] = '\0';
                    }
                } else {
                    s_itTrackedObj = -1;
                    g_activeInputTextObjIdx = -1;
                    g_activeInputTextInstId = -1;
                    g_lastInputFieldText[0] = '\0';
                }
            }
        }

        // --- A5-pre. Every 30 frames: update battle state flag ---
        if (g_objIdx_battlecontroller >= 0 && (g_frameCount - g_probeFrame) % 30 == 0) {
            RValue bcArg;
            MakeRealRValue(&bcArg, (double)g_objIdx_battlecontroller);
            RValue bcCount;
            memset(&bcCount, 0, sizeof(bcCount));
            g_fn_instance_number(bcCount, self, other, 1, &bcArg);
            bool wasBattle = g_inBattle;
            g_inBattle = ((int)RValueToDouble(bcCount) > 0);
            if (g_inBattle && !wasBattle) {
                g_lastFloatingInstId = -1;
                g_lastFloatingText[0] = '\0';
                memset(g_seenBattleFloatIds, 0, sizeof(g_seenBattleFloatIds));
                g_seenBattleFloatWrite = 0;
                // Stop all navigation audio on battle start
                StopBeacon();
                g_pathGuidanceActive = false;
                StopAllPOIAudio();
                SnapshotKnowledgeMana();   // victory screen reports Knowledge / Mana gained vs. this
                DebugLog("Battle started — navigation stopped");
            }
            if (!g_inBattle && wasBattle) {
                DebugLog("Battle ended");
            }
        }

        // --- A5-target. Every 2 frames in battle: announce highlighted creature during target
        // selection (Inspect, Attack, Cast target selector via global.needselector / selectedcreature).
        if (g_inBattle && (g_frameCount - g_probeFrame) % 2 == 0) {
            static bool   s_btSelActive     = false;
            static double s_btSelLastCrit   = -1;
            static int    s_btSelEnterFrame = 0;

            bool modalOpen = (InspectInstId() > 0) || (SpellBookInstId() > 0) || NavOwnsHistory();
            double needSel = (!modalOpen) ? ReadGlobalReal(self, other, "needselector") : 0.0;
            if (needSel > 0) {
                if (!s_btSelActive) {
                    s_btSelActive     = true;
                    s_btSelEnterFrame = g_frameCount;
                    s_btSelLastCrit   = -1;
                }
                // Wait 5 frames (~83ms) after entering selector so obj_battlemessage's prompt
                // ("Press E to view more information..." / "Select a creature...") always speaks first.
                if (g_frameCount - s_btSelEnterFrame >= 5) {
                    double selCrit = ReadGlobalReal(self, other, "selectedcreature");
                    if (selCrit <= 100000.0) {
                        int st = (int)ReadGlobalReal(self, other, "selectedtarget");
                        int tm = (int)ReadGlobalReal(self, other, "targetmode");
                        if (st >= 1 && st <= 6 && g_fn_variable_global_get) {
                            const char* arrNm = (tm == 1) ? "enemies" : "crits";
                            if (GlobalExists(arrNm)) {
                                RefString ref; RValue arg; MakeStringRValue(&arg, &ref, arrNm);
                                RValue arr; memset(&arr, 0, sizeof(arr));
                                g_fn_variable_global_get(arr, self, other, 1, &arg);
                                RValue el;
                                if (arr.kind == KIND_ARRAY && ReadArrayElement(arr, st, el))
                                    selCrit = RValueToDouble(el);
                            }
                        }
                    }
                    if (selCrit > 100000.0 && selCrit != s_btSelLastCrit) {
                        bool isInitial = (s_btSelLastCrit < 0);
                        s_btSelLastCrit = selCrit;
                        std::string brief = FormatBattleCreatureBrief(selCrit, false);
                        if (!brief.empty()) {
                            // Queue initial target right after battlemessage prompt; interrupt on arrow moves
                            SpeakText(brief.c_str(), !isInitial);
                            DebugLog("  Battle target: \"%s\" (crit=%.0f initial=%d)",
                                brief.c_str(), selCrit, isInitial ? 1 : 0);
                        }
                    }
                }
            } else {
                s_btSelActive   = false;
                s_btSelLastCrit = -1;
            }
        }

        // --- A5. Every 3 frames: poll ALL live battle floating text instances ---
        // Iterating 0..ftNum-1 with a 32-slot seen-ID ring buffer ensures simultaneous damage,
        // healing, stat, and status popups are never dropped while an earlier popup is fading out.
        if (g_objIdx_floatingtext >= 0 && g_inBattle && (g_frameCount - g_probeFrame) % 3 == 0) {
            RValue ftArg;
            MakeRealRValue(&ftArg, (double)g_objIdx_floatingtext);
            RValue ftCount;
            memset(&ftCount, 0, sizeof(ftCount));
            g_fn_instance_number(ftCount, self, other, 1, &ftArg);
            int ftNum = (int)RValueToDouble(ftCount);
            if (ftNum > 16) ftNum = 16;
            for (int fi = 0; fi < ftNum; fi++) {
                RValue ftFindArgs[2];
                MakeRealRValue(&ftFindArgs[0], (double)g_objIdx_floatingtext);
                MakeRealRValue(&ftFindArgs[1], (double)fi);
                RValue ftInst;
                memset(&ftInst, 0, sizeof(ftInst));
                g_fn_instance_find(ftInst, self, other, 2, ftFindArgs);
                double ftInstId = RValueToDouble(ftInst);
                if (ftInstId <= 0) continue;

                bool alreadySeen = false;
                for (int si = 0; si < 32; si++) {
                    if (g_seenBattleFloatIds[si] == ftInstId) { alreadySeen = true; break; }
                }
                if (alreadySeen) continue;

                // Wait for obj_floatingtext Step_0 (.init == true) so source tags like (Direwolf)/(Poison)
                // are attached before reading .text.
                if (ReadInstanceReal(self, other, ftInstId, "init", 1.0) <= 0.0) {
                    continue;
                }
                const char* ftext = ReadInstanceString(self, other, ftInstId, "text");
                double fcolor = ReadInstanceReal(self, other, ftInstId, "color", 16777215.0);
                if (ftext && ftext[0]) {
                    char fmtBuf[256];
                    if (FormatBattleFloatingText(ftext, fmtBuf, sizeof(fmtBuf), fcolor)) {
                        g_seenBattleFloatIds[g_seenBattleFloatWrite] = ftInstId;
                        g_seenBattleFloatWrite = (g_seenBattleFloatWrite + 1) & 31;
                        g_lastFloatingInstId = ftInstId;
                        strncpy(g_lastFloatingText, fmtBuf, sizeof(g_lastFloatingText) - 1);
                        g_lastFloatingText[sizeof(g_lastFloatingText) - 1] = '\0';
                        g_lastFloatingTextFrame = g_frameCount;
                        SpeakText(fmtBuf, false);
                        DebugLog("  Floating text [%.0f] (col=%.0f): \"%s\" -> \"%s\"", ftInstId, fcolor, ftext, fmtBuf);
                    }
                }
            }
        }

        // --- A5-ow. Every 3 frames: poll ALL live overworld floating text instances ---
        // Iterating 0..count-1 with a ring buffer of seen instIds ensures simultaneous popups
        // (e.g. a mushroom granting both a buff and a debuff, or pickup + quest progress) are
        // never silently dropped while an earlier floating text is still fading out.
        if (g_objIdx_floatingtextow >= 0 && !g_inBattle && (g_frameCount - g_probeFrame) % 3 == 0) {
            RValue owArg; MakeRealRValue(&owArg, (double)g_objIdx_floatingtextow);
            RValue owCntRv; memset(&owCntRv, 0, sizeof(owCntRv));
            g_fn_instance_number(owCntRv, self, other, 1, &owArg);
            int owCnt = (int)RValueToDouble(owCntRv);
            if (owCnt > 16) owCnt = 16;
            for (int oi = 0; oi < owCnt; oi++) {
                RValue fArgs[2];
                MakeRealRValue(&fArgs[0], (double)g_objIdx_floatingtextow);
                MakeRealRValue(&fArgs[1], (double)oi);
                RValue owInstRv; memset(&owInstRv, 0, sizeof(owInstRv));
                g_fn_instance_find(owInstRv, self, other, 2, fArgs);
                double owId = RValueToDouble(owInstRv);
                if (owId <= 0) continue;

                bool alreadySeen = false;
                for (int si = 0; si < 16; si++) {
                    if (g_seenOwFloatIds[si] == owId) { alreadySeen = true; break; }
                }
                if (alreadySeen) continue;

                const char* owText = ReadInstanceString(self, other, owId, "text");
                if (owText && owText[0]) {
                    char tagsClean[256];
                    char cleaned[256];
                    const char* subbed = SubstitutePlaceholders(owText);
                    CleanTextForSpeech(subbed ? subbed : owText, tagsClean, sizeof(tagsClean));
                    CleanKeyPlaceholders(tagsClean, cleaned, sizeof(cleaned));
                    if (cleaned[0]) {
                        g_seenOwFloatIds[g_seenOwFloatWrite] = owId;
                        g_seenOwFloatWrite = (g_seenOwFloatWrite + 1) & 15;
                        // Suppress rapid identical-text bursts from multiple instances (e.g. Bear Trap
                        // spawning 8 instances of "Looks dangerous. Don't come too close!" in 1 second).
                        static char s_owRecentText[4][256] = {};
                        static int  s_owRecentFrame[4]     = { -999, -999, -999, -999 };
                        static int  s_owRecentWrite        = 0;
                        bool recentDup = false;
                        for (int ri = 0; ri < 4; ri++) {
                            if (s_owRecentText[ri][0] && (g_frameCount - s_owRecentFrame[ri]) < 120 &&
                                strcmp(s_owRecentText[ri], cleaned) == 0) {
                                recentDup = true;
                                break;
                            }
                        }
                        if (!recentDup) {
                            strncpy(s_owRecentText[s_owRecentWrite], cleaned, sizeof(s_owRecentText[0]) - 1);
                            s_owRecentText[s_owRecentWrite][sizeof(s_owRecentText[0]) - 1] = '\0';
                            s_owRecentFrame[s_owRecentWrite] = g_frameCount;
                            s_owRecentWrite = (s_owRecentWrite + 1) & 3;
                            SpeakText(cleaned, false);
                            DebugLog("  Overworld floating text [%.0f]: \"%s\"", owId, cleaned);
                        }
                    }
                }
            }
        }

        // --- A5-vic: obj_victoryscreen is now owned by g_victoryScreen (Graph A11y Layer 20) ---

        // --- A5c. Every 120 frames (overworld only): poll ACTIVE quests via global.quests ---
        // Uses global.quests (excluding global.quests_completed) and a session-persistent set
        // (g_knownQuestNames) that is NEVER wiped on battle or room transitions.
        if (g_objIdx_quest >= 0 && !g_inBattle && (g_frameCount - g_lastQuestPollFrame) >= 120) {
            g_lastQuestPollFrame = g_frameCount;
            std::vector<double> activeQIds = ReadActiveQuestInstances(self, other);

            std::vector<std::string> liveEntries;
            for (double qInstId : activeQIds) {
                const char* qn = ReadInstanceString(self, other, qInstId, "name");
                if (!qn || !qn[0]) continue;
                std::string qname(qn);
                const char* qd = ReadInstanceString(self, other, qInstId, "desc");
                std::string qdesc = (qd && qd[0]) ? std::string(qd) : std::string();

                bool alreadySeen = false;
                for (int kq = 0; kq < g_knownQuestCount; kq++) {
                    if (strcmp(g_knownQuestNames[kq], qname.c_str()) == 0) { alreadySeen = true; break; }
                }
                if (!alreadySeen) {
                    if (g_knownQuestCount < MAX_TRACKED_QUESTS) {
                        strncpy(g_knownQuestNames[g_knownQuestCount], qname.c_str(), 255);
                        g_knownQuestNames[g_knownQuestCount][255] = '\0';
                        g_knownQuestCount++;
                    }
                    if (g_questsBaselineDone) {
                        std::string qBody = !qdesc.empty() ? (qname + ". " + qdesc) : qname;
                        std::string qMsg = TrFmt(MSTR_NEW_QUEST, qBody);
                        SpeakText(qMsg.c_str(), false);
                        DebugLog("  New quest discovered: \"%s\"", qname.c_str());
                    } else {
                        DebugLog("  Quest baseline recorded: \"%s\"", qname.c_str());
                    }
                }

                // Build snapshot entry for battle fallback on apostrophe key
                int imin = (int)ReadInstanceReal(self, other, qInstId, "item_min", 0);
                int imax = (int)ReadInstanceReal(self, other, qInstId, "item_max", 0);
                const char* iname = (imax > 0) ? ReadInstanceString(self, other, qInstId, "item_name") : NULL;
                std::string entry = qname;
                if (!qdesc.empty()) { entry += ". "; entry += qdesc; }
                if (imax > 0) {
                    entry += " (" + TrPosOf(imin, imax);
                    if (iname && iname[0]) { entry += " "; entry += iname; }
                    entry += ")";
                }
                liveEntries.push_back(entry);

                strncpy(g_questName, qname.c_str(), sizeof(g_questName) - 1);
                g_questName[sizeof(g_questName) - 1] = '\0';
                strncpy(g_questDesc, qdesc.c_str(), sizeof(g_questDesc) - 1);
                g_questDesc[sizeof(g_questDesc) - 1] = '\0';
            }

            if (!liveEntries.empty()) {
                g_questsBaselineDone = true;
                std::string sum;
                if (liveEntries.size() == 1) {
                    sum = TrFmt(MSTR_QUEST_LABEL, liveEntries[0]);
                } else {
                    sum = TrFmt(MSTR_ACTIVE_QUESTS_CNT, std::to_string(liveEntries.size()));
                    for (size_t idx = 0; idx < liveEntries.size(); idx++) {
                        sum += " " + std::to_string(idx + 1) + ": " + liveEntries[idx];
                        if (!sum.empty() && sum.back() != '.' && sum.back() != ')') sum += ".";
                    }
                }
                strncpy(g_cachedQuestSummary, sum.c_str(), sizeof(g_cachedQuestSummary) - 1);
                g_cachedQuestSummary[sizeof(g_cachedQuestSummary) - 1] = '\0';
            }
        }

        // (Removed: the legacy A5b delayed spec-chooser read + [SPECDUMP] diagnostic. The spec
        // chooser is now owned by the graph-a11y navigator (g_specScreen), which reads class/flavor/
        // playstyle from the authoritative gameId table and creatures live from .name/.name2.)

        // --- A6. Every 2 frames: realm selector tracking (teleportation shrine / dungeon entry) ---
        if (g_objIdx_realmselector >= 0 && (g_frameCount - g_probeFrame) % 2 == 0) {
            // Check if alive
            RValue rsArg;
            MakeRealRValue(&rsArg, (double)g_objIdx_realmselector);
            RValue rsCount;
            memset(&rsCount, 0, sizeof(rsCount));
            g_fn_instance_number(rsCount, self, other, 1, &rsArg);
            int rsNum = (int)RValueToDouble(rsCount);

            if (rsNum > 0 && !g_realmSelActive) {
                // Just appeared — activate tracking
                g_realmSelActive = 1;
                RValue rsFindArgs[2];
                MakeRealRValue(&rsFindArgs[0], (double)g_objIdx_realmselector);
                MakeRealRValue(&rsFindArgs[1], 0.0);
                RValue rsInst;
                memset(&rsInst, 0, sizeof(rsInst));
                g_fn_instance_find(rsInst, self, other, 2, rsFindArgs);
                g_realmSelInstId = RValueToDouble(rsInst);
                g_realmSelState = -999;
                g_realmSelAltSel = -999;
                g_realmSelLastPage = -999;
                g_realmSelLastInstab = -999;
                g_realmSelDigitSel = -999;
                g_realmSelLastStr[0] = '\0';

                // Read and announce initial state
                double state = ReadInstanceReal(self, other, g_realmSelInstId, "state", 0);
                g_realmSelState = state;

                if (state == 0) {
                    int realnum = (int)ReadInstanceReal(self, other, g_realmSelInstId, "realnum", 1);
                    int maxDepth = (int)ReadGlobalReal("deepestfloor", 0);
                    if (maxDepth <= 0) maxDepth = (int)ReadInstanceReal(self, other, g_realmSelInstId, "def", 0);
                    const char* depthStr = ReadInstanceString(self, other, g_realmSelInstId, "str");
                    char cleanDepth[64] = "";
                    if (depthStr && depthStr[0]) StripColorCodes(depthStr, cleanDepth, sizeof(cleanDepth));
                    std::string depthDisp = cleanDepth[0] ? std::string(cleanDepth) : std::to_string(realnum);
                    std::string msg = TrFmt(MSTR_RS_DEPTH, depthDisp);
                    if (g_fn_scr_GetEnemyLevel) {
                        RValue a0, a1;
                        MakeRealRValue(&a0, (double)realnum);
                        MakeRealRValue(&a1, 1.0);
                        int elvl = (int)CallYYCScriptReal2(g_fn_scr_GetEnemyLevel, a0, a1, -1.0);
                        if (elvl >= 1) msg += ", " + TrFmt(MSTR_RS_ENEMY_LEVEL, std::to_string(elvl));
                    }
                    if (maxDepth >= 1) msg += ", " + TrFmt(MSTR_RS_MAX_DEPTH, std::to_string(maxDepth));
                    msg += ".";
                    SpeakText(msg.c_str());
                    strncpy(g_realmSelLastStr, depthDisp.c_str(), sizeof(g_realmSelLastStr) - 1);
                    g_realmSelLastStr[sizeof(g_realmSelLastStr) - 1] = '\0';
                    g_realmSelDigitSel = ReadInstanceReal(self, other, g_realmSelInstId, "digitSelected", -999);
                    DebugLog("[REALM] Opened, %s", msg.c_str());
                } else {
                    SpeakText(Tr(MSTR_RS_SELECTOR));
                    DebugLog("[REALM] Opened state=%.0f", state);
                }
                // Suppress active menu so realm selector doesn't conflict
                g_activeMenuObjIdx = -1;

            } else if (rsNum > 0 && g_realmSelActive && g_realmSelInstId > 0) {
                // Already active — track changes
                double state = ReadInstanceReal(self, other, g_realmSelInstId, "state", 0);
                bool stateChanged = (state != g_realmSelState);

                if (stateChanged) {
                    double oldState = g_realmSelState;
                    g_realmSelState = state;
                    g_realmSelAltSel = -999;
                    g_realmSelLastPage = -999;
                    g_realmSelLastInstab = -999;
                    g_realmSelDigitSel = -999;
                    DebugLog("[REALM] State: %.0f -> %.0f", oldState, state);

                    if (state == 0) {
                        int realnum = (int)ReadInstanceReal(self, other, g_realmSelInstId, "realnum", 1);
                        std::string msg = TrFmt(MSTR_RS_DEPTH, std::to_string(realnum));
                        if (g_fn_scr_GetEnemyLevel) {
                            RValue a0, a1;
                            MakeRealRValue(&a0, (double)realnum);
                            MakeRealRValue(&a1, 1.0);
                            int elvl = (int)CallYYCScriptReal2(g_fn_scr_GetEnemyLevel, a0, a1, -1.0);
                            if (elvl >= 1) msg += ", " + TrFmt(MSTR_RS_ENEMY_LEVEL, std::to_string(elvl));
                        }
                        SpeakText(msg.c_str());
                        snprintf(g_realmSelLastStr, sizeof(g_realmSelLastStr), "%d", realnum);
                        g_realmSelDigitSel = ReadInstanceReal(self, other, g_realmSelInstId, "digitSelected", -999);
                    } else if (state == 2) {
                        int instab = (int)ReadInstanceReal(self, other, g_realmSelInstId, "instability", 0);
                        g_realmSelLastInstab = instab;
                        std::string msg = TrFmt(MSTR_RS_INSTABILITY_LBL, std::to_string(instab), std::to_string(instab)) + ".";
                        SpeakText(msg.c_str());
                        DebugLog("[REALM] Entered instability=%d", instab);
                    }
                }

                if (state == 0) {
                    // Depth entry mode: track .realnum/.str changes and digit selection
                    const char* depthStr = ReadInstanceString(self, other, g_realmSelInstId, "str");
                    int realnum = (int)ReadInstanceReal(self, other, g_realmSelInstId, "realnum", -1);
                    char cleanDepth[64] = "";
                    if (depthStr && depthStr[0]) StripColorCodes(depthStr, cleanDepth, sizeof(cleanDepth));
                    std::string depthDisp = cleanDepth[0] ? std::string(cleanDepth)
                                          : (realnum >= 0 ? std::to_string(realnum) : std::string());

                    if (!depthDisp.empty() && strcmp(depthDisp.c_str(), g_realmSelLastStr) != 0) {
                        bool allDigits = true;
                        for (char c : depthDisp) {
                            if (c < '0' || c > '9') { allDigits = false; break; }
                        }
                        std::string msg = allDigits ? TrFmt(MSTR_RS_DEPTH, depthDisp) : depthDisp;
                        if (allDigits && realnum >= 1 && g_fn_scr_GetEnemyLevel) {
                            RValue a0, a1;
                            MakeRealRValue(&a0, (double)realnum);
                            MakeRealRValue(&a1, 1.0);
                            int elvl = (int)CallYYCScriptReal2(g_fn_scr_GetEnemyLevel, a0, a1, -1.0);
                            if (elvl >= 1) msg += ", " + TrFmt(MSTR_RS_ENEMY_LEVEL, std::to_string(elvl));
                        }
                        SpeakText(msg.c_str());
                        strncpy(g_realmSelLastStr, depthDisp.c_str(), sizeof(g_realmSelLastStr) - 1);
                        g_realmSelLastStr[sizeof(g_realmSelLastStr) - 1] = '\0';
                        g_realmSelDigitSel = ReadInstanceReal(self, other, g_realmSelInstId, "digitSelected", -999);
                        DebugLog("[REALM] Depth changed: %s", msg.c_str());
                    } else {
                        double dsel = ReadInstanceReal(self, other, g_realmSelInstId, "digitSelected", -999);
                        if (dsel >= 1 && g_realmSelDigitSel >= 1 && dsel != g_realmSelDigitSel) {
                            g_realmSelDigitSel = dsel;
                            int dIdx = (int)dsel;
                            RValue dArr;
                            int dVal = -1;
                            if (ReadInstanceArray(g_realmSelInstId, "digits", dArr) && dArr.kind == KIND_ARRAY) {
                                RValue el;
                                if (ReadArrayElement(dArr, dIdx, el)) dVal = (int)RValueToDouble(el);
                            }
                            std::string dMsg = (dVal >= 0)
                                ? TrFmt(MSTR_DIGIT_VAL, std::to_string(dIdx), std::to_string(dVal))
                                : TrFmt(MSTR_DIGIT_ONLY, std::to_string(dIdx));
                            SpeakText(dMsg.c_str());
                            DebugLog("[REALM] %s", dMsg.c_str());
                        } else if (g_realmSelDigitSel < 0 && dsel >= 1) {
                            g_realmSelDigitSel = dsel;
                        }
                    }
                } else if (state == 2) {
                    // Realm Instability mode (0..5)
                    double instab = ReadInstanceReal(self, other, g_realmSelInstId, "instability", -999);
                    if (instab >= 0 && instab != g_realmSelLastInstab) {
                        g_realmSelLastInstab = instab;
                        int iv = (int)instab;
                        std::string msg = TrFmt(MSTR_RS_INSTABILITY_LBL, std::to_string(iv), std::to_string(iv)) + ".";
                        SpeakText(msg.c_str());
                        DebugLog("[REALM] Instability changed: %d", iv);
                    }
                } else {
                    // State 1 (Realm Type selection): resolve real biome name via scr_BiomeName & scr_BiomeGod
                    double altSel = ReadInstanceReal(self, other, g_realmSelInstId, "altselected", -999);
                    double page   = ReadInstanceReal(self, other, g_realmSelInstId, "page", 1);
                    bool pageChanged = (g_realmSelLastPage >= 1 && page >= 1 && page != g_realmSelLastPage);
                    bool selChanged  = (altSel >= 1 && altSel != g_realmSelAltSel);

                    if (selChanged || pageChanged) {
                        std::string choiceText;
                        if (ReadRealmSelectorChoiceText(g_realmSelInstId, pageChanged || g_realmSelAltSel < 0, choiceText)) {
                            bool enteringState1 = (g_realmSelAltSel < 0);
                            g_realmSelAltSel = altSel;
                            g_realmSelLastPage = page;
                            std::string spoken = enteringState1 ? (std::string(Tr(MSTR_RS_REALM_TYPE)) + choiceText) : choiceText;
                            SpeakText(spoken.c_str());
                            DebugLog("[REALM] page=%.0f alt=%.0f -> \"%s\"", page, altSel, spoken.c_str());
                        }
                    }

                    // Up/Down that does not move the selection (only one realm in the list, or at
                    // the list's edge) — the game stays silent, so re-read the current choice.
                    static bool s_rsUpDownPrev = false;
                    static int  s_rsPendingFrame = -1;
                    static double s_rsPendingAlt = -999, s_rsPendingPage = -999;
                    bool udNow = ((GetAsyncKeyState(VK_UP) & 0x8000) != 0) ||
                                 ((GetAsyncKeyState(VK_DOWN) & 0x8000) != 0) ||
                                 ((GetAsyncKeyState('W') & 0x8000) != 0) ||
                                 ((GetAsyncKeyState('S') & 0x8000) != 0);
                    if (udNow && !s_rsUpDownPrev) {
                        s_rsPendingFrame = g_frameCount;
                        s_rsPendingAlt = altSel;
                        s_rsPendingPage = page;
                    }
                    s_rsUpDownPrev = udNow;
                    if (s_rsPendingFrame >= 0 && g_frameCount - s_rsPendingFrame >= 6) {
                        double altNow = ReadInstanceReal(self, other, g_realmSelInstId, "altselected", -999);
                        double pgNow  = ReadInstanceReal(self, other, g_realmSelInstId, "page", 1);
                        if (altNow == s_rsPendingAlt && pgNow == s_rsPendingPage && altNow >= 1) {
                            std::string choiceText;
                            if (ReadRealmSelectorChoiceText(g_realmSelInstId, false, choiceText))
                                SpeakText(choiceText.c_str());
                        }
                        s_rsPendingFrame = -1;
                    }
                }

            } else if (rsNum == 0 && g_realmSelActive) {
                // Died — deactivate
                g_realmSelActive = 0;
                g_realmSelInstId = -1;
                g_realmSelState = -999;
                g_realmSelAltSel = -999;
                g_realmSelLastPage = -999;
                g_realmSelLastInstab = -999;
                g_realmSelDigitSel = -999;
                DebugLog("[REALM] Realm selector closed");
            }
        }

        // --- B. Periodic full object scan (every ~2 seconds) ---
        if (g_frameCount - g_lastScanFrame >= SCAN_INTERVAL) {
            g_lastScanFrame = g_frameCount;

            for (int objIdx = 0; objIdx < g_scanMaxObj && objIdx < MAX_TRACKED_OBJ; objIdx++) {
                // Check if this object has live instances
                RValue argObj;
                MakeRealRValue(&argObj, (double)objIdx);
                RValue r;
                memset(&r, 0, sizeof(r));
                g_fn_instance_number(r, self, other, 1, &argObj);
                bool alive = ((int)RValueToDouble(r) > 0);

                // Process if newly appeared, OR if alive with no active menu (re-detect menus like bestiary)
                bool isNew = (alive && !g_wasAlive[objIdx]);
                bool needMenuRescan = (alive && g_wasAlive[objIdx] && g_activeMenuObjIdx < 0);
                if (isNew) g_wasAlive[objIdx] = true;
                if (isNew || needMenuRescan) {

                    // Get its name
                    RValue nameR;
                    memset(&nameR, 0, sizeof(nameR));
                    g_fn_object_get_name(nameR, self, other, 1, &argObj);
                    const char* objName = RValueToString(nameR);

                    double instId = GetInstanceId(self, other, objIdx);
                    if (isNew) {
                        DebugLog("NEW OBJECT: %s[%d] instId=%.0f", objName ? objName : "???", objIdx, instId);
                    }

                    // Skip obj_realmselector (handled by A6). Do NOT skip obj_message / obj_battlemessage here
                    // because Section 2 below registers them as message objects; instead we exclude them from
                    // the menu detector (foundSelVar) so .pos on obj_message never triggers legacy menu reading.
                    if (objIdx == g_objIdx_realmselector) {
                        // Don't process as a legacy menu; A6 handles it
                    } else if (NavOwnsObject(objIdx)) {
                        // A graph-a11y kernel screen owns this object (spec chooser / language picker /
                        // obj_menu / perks / spell-gem craft / bestiary). Keep the legacy heuristic
                        // menu paths off it so nothing double-announces. NavOwnsObject only returns
                        // true for a list screen when it can actually read it, so a screen the kernel
                        // can't handle still falls through to the legacy reader below.
                    } else {

                    // Check if this object has menuSelected (menu-like)
                    // Only take over if no active menu, or the active menu died
                    bool activeMenuStillAlive = false;
                    if (g_activeMenuObjIdx >= 0) {
                        RValue chkAlive;
                        MakeRealRValue(&chkAlive, (double)g_activeMenuObjIdx);
                        RValue chkR;
                        memset(&chkR, 0, sizeof(chkR));
                        g_fn_instance_number(chkR, self, other, 1, &chkAlive);
                        activeMenuStillAlive = ((int)RValueToDouble(chkR) > 0);
                    }
                    // Check for menu-like objects: various selection variable names
                    // Always check new objects — a newly appearing menu should take
                    // priority over a stale/background active menu (e.g., obj_library_beastiary
                    // stays alive permanently and would block all other menus otherwise)
                    const char* selVarCandidates[] = {
                        "menuSelected", "itemSelected", "itemselected",
                        "mSelected", "selected", "sel",
                        "cursor", "selection", "pos", "index", "choice"
                    };
                    const int numSelCandidates = 11;
                    const char* foundSelVar = NULL;
                    bool isMessageObj = (objName && (strcmp(objName, "obj_message") == 0 || strcmp(objName, "obj_battlemessage") == 0));
                    bool isInputObj   = (objName && (strcmp(objName, "obj_input_text") == 0 || strcmp(objName, "obj_input_big") == 0 || strcmp(objName, "obj_input") == 0));
                    bool isWorldProp  = IsWorldPropObject(self, other, objIdx, objName);
                    if (instId > 0 && !isMessageObj && !isInputObj && !isWorldProp) {
                        for (int sv = 0; sv < numSelCandidates && !foundSelVar; sv++) {
                            if (InstanceVarExists(self, other, instId, selVarCandidates[sv])) {
                                foundSelVar = selVarCandidates[sv];
                            }
                        }
                    }
                    if (foundSelVar) {
                        g_activeMenuObjIdx = objIdx;
                        g_activeMenuInstId = instId;
                        g_lastSpokenMenuItem[0] = '\0';
                        g_activeMenuLastStr[0] = '\0';
                        // Reset suffix cache for new menu
                        g_cachedSelVar[0] = '\0';
                        g_cachedTextVar[0] = '\0';
                        g_cachedForState = -999;
                        g_cachedForMenuObj = -1;
                        strncpy(g_activeMenuSelVar, foundSelVar, sizeof(g_activeMenuSelVar) - 1);
                        g_activeMenuSelVar[sizeof(g_activeMenuSelVar) - 1] = '\0';

                        // For needMenuRescan (not new): silently reclaim without re-announcing
                        bool silentReclaim = (needMenuRescan && !isNew);
                        if (silentReclaim) {
                            double curSel = ReadInstanceReal(self, other, instId, foundSelVar, -999);
                            g_activeMenuSel = curSel;
                            double curState = ReadInstanceReal(self, other, instId, "state", 0);
                            g_activeMenuState = curState;
                            g_activeMenuPage = -999;
                            DebugLog("  -> Silent reclaim of %s (sel=%.0f state=%.0f)", objName ? objName : "?", curSel, curState);
                        } else {
                            g_activeMenuSel = -999;
                            g_activeMenuState = -999;
                            g_activeMenuPage = -999;
                        }

                        if (!silentReclaim) {
                        // Find the text array: try common menu text array names
                        const char* textCandidates[] = {
                            "menuText", "options", "items", "choices", "spells",
                            "beastiary_list", "menu", "owned", "languages",
                            "list", "names", "perks", "traits"
                        };
                        const int numTextCandidates = 13;
                        strncpy(g_activeMenuTextVar, "menuText", sizeof(g_activeMenuTextVar) - 1);
                        for (int t = 0; t < numTextCandidates; t++) {
                            if (InstanceVarExists(self, other, instId, textCandidates[t])) {
                                RValue chkArgs[2];
                                MakeRealRValue(&chkArgs[0], instId);
                                RefString chkRef;
                                MakeStringRValue(&chkArgs[1], &chkRef, textCandidates[t]);
                                RValue chkVal;
                                memset(&chkVal, 0, sizeof(chkVal));
                                g_fn_variable_instance_get(chkVal, self, other, 2, chkArgs);
                                if (chkVal.kind == KIND_ARRAY) {
                                    // Check if it has string entries
                                    RValue elem;
                                    if (ReadArrayElement(chkVal, 1, elem) && elem.kind == KIND_STRING) {
                                        strncpy(g_activeMenuTextVar, textCandidates[t], sizeof(g_activeMenuTextVar) - 1);
                                        DebugLog("  -> Text array: %s", textCandidates[t]);
                                        break;
                                    }
                                    if (ReadArrayElement(chkVal, 0, elem) && elem.kind == KIND_STRING) {
                                        strncpy(g_activeMenuTextVar, textCandidates[t], sizeof(g_activeMenuTextVar) - 1);
                                        DebugLog("  -> Text array: %s (0-based)", textCandidates[t]);
                                        break;
                                    }
                                }
                            }
                        }

                        DebugLog("  -> Has %s! Using %s / %s", g_activeMenuSelVar, g_activeMenuSelVar, g_activeMenuTextVar);

                        // Speak menu title if present (e.g. "Main Menu")
                        const char* titleStr = ReadInstanceString(self, other, instId, "title");

                        // Speak "message" or "desc" if present (prompts, dialogs)
                        const char* msg = ReadInstanceString(self, other, instId, "message");
                        if (!msg || !msg[0]) msg = ReadInstanceString(self, other, instId, "desc");
                        if (msg && msg[0]) {
                            msg = SubstitutePlaceholders(msg);
                            SpeakText(msg);
                            g_promptSpokenFrame = g_frameCount; // suppress selection changes
                            DebugLog("  Message: \"%s\"", msg);
                        } else if (titleStr && titleStr[0]) {
                            // Speak menu title (e.g. "Main Menu")
                            SpeakText(titleStr);
                            DebugLog("  Title: \"%s\"", titleStr);
                        } else {
                            // Generic menu-open fallback: speak name or object type. The spec chooser
                            // and language picker are owned by the graph-a11y navigator and skipped at
                            // the top of the B-scan, so there are no screen-specific branches here.
                            const char* nameStr = ReadInstanceString(self, other, instId, "name");
                            if (nameStr && nameStr[0]) {
                                SpeakText(nameStr);
                                DebugLog("  Name: \"%s\"", nameStr);
                            }
                            // NOTE: no raw-object-name fallback. Speaking the internal object name
                            // ("creaturebattlemenu", "codex", "battlespellbook", ...) is never useful;
                            // un-ported screens just read their selection instead of an ugly name.
                        }

                        // Pre-read state so the A1 state-change handler won't reset our selection
                        {
                            double initState = ReadInstanceReal(self, other, instId, "state", 0);
                            g_activeMenuState = initState;
                        }

                        // Read initial selection — but skip speaking if a prompt/message was just spoken
                        // (otherwise "No" interrupts "Do you want to start with advanced options?")
                        double sel = ReadInstanceReal(self, other, instId, g_activeMenuSelVar, -999);
                        if (sel >= 0) {
                            g_activeMenuSel = sel;
                            int selInt = (int)sel;

                            if (!(msg && msg[0])) {
                                // No prompt was spoken — speak the initial selection
                                RValue mtArgs[2];
                                MakeRealRValue(&mtArgs[0], instId);
                                RefString mtRef;
                                MakeStringRValue(&mtArgs[1], &mtRef, g_activeMenuTextVar);
                                RValue menuTextArr;
                                memset(&menuTextArr, 0, sizeof(menuTextArr));
                                g_fn_variable_instance_get(menuTextArr, self, other, 2, mtArgs);

                                const char* itemText = NULL;
                                if (menuTextArr.kind == KIND_ARRAY) {
                                    RValue elem;
                                    if (selInt >= 1 && ReadArrayElement(menuTextArr, selInt, elem))
                                        itemText = RValueToString(elem);
                                    if (!itemText && selInt >= 0 && ReadArrayElement(menuTextArr, selInt, elem))
                                        itemText = RValueToString(elem);
                                }
                                if (itemText && itemText[0]) {
                                    SpeakText(itemText, false); // don't interrupt title
                                    DebugLog("  Initial selection: %d = \"%s\"", selInt, itemText);
                                } else {
                                    // Text array has no strings — try description fallback
                                    const char* descFallbackVars[] = { "selstr", "rstr", "matname", "desc", "description", "info", "sortname", "txt", "title", "text" };
                                    for (int dv = 0; dv < 10; dv++) {
                                        const char* dvVal = ReadInstanceString(self, other, instId, descFallbackVars[dv]);
                                        if (dvVal && dvVal[0]) {
                                            SpeakText(dvVal, false);
                                            DebugLog("  Initial selection (desc fallback): %s = \"%s\"", descFallbackVars[dv], dvVal);
                                            break;
                                        }
                                    }
                                }
                            } else {
                                DebugLog("  Skipping initial selection (prompt was spoken)");
                            }
                        }
                        } // end if (!silentReclaim)

                        // Dump items/items_basic/items_advanced arrays for diagnostics (spec chooser)
                        const char* specArrayNames[] = { "items_basic", "items_advanced" };
                        for (int sa = 0; sa < 2; sa++) {
                            if (InstanceVarExists(self, other, instId, specArrayNames[sa])) {
                                RValue ibArgs[2];
                                MakeRealRValue(&ibArgs[0], instId);
                                RefString ibRef;
                                MakeStringRValue(&ibArgs[1], &ibRef, specArrayNames[sa]);
                                RValue ibArr;
                                memset(&ibArr, 0, sizeof(ibArr));
                                g_fn_variable_instance_get(ibArr, self, other, 2, ibArgs);
                                if (ibArr.kind == KIND_ARRAY) {
                                    int len = GetArrayLength(ibArr, 50);
                                    DebugLog("  %s array (%d entries):", specArrayNames[sa], len);
                                    for (int i = 0; i < len && i < 50; i++) {
                                        RValue elem;
                                        if (ReadArrayElement(ibArr, i, elem)) {
                                            int gid = (int)RValueToDouble(elem);
                                            const char* cn = LookupSpecByGameId(gid);
                                            if (!cn) {
                                                // Check runtime cache
                                                for (int m = 0; m < g_specMapCount; m++) {
                                                    if (g_specIdMap[m] == gid && g_specNameMap[m][0]) { cn = g_specNameMap[m]; break; }
                                                }
                                            }
                                            DebugLog("    [%d] gameId=%d %s", i, gid, cn ? cn : "(unknown)");
                                        }
                                    }
                                }
                            }
                        }

                        // Log all variables for diagnostics
                        if (g_fn_variable_instance_get_names) {
                            RValue gnArg;
                            MakeRealRValue(&gnArg, instId);
                            RValue gnResult;
                            memset(&gnResult, 0, sizeof(gnResult));
                            g_fn_variable_instance_get_names(gnResult, self, other, 1, &gnArg);
                            if (gnResult.kind == KIND_ARRAY && gnResult.ptr && IsReadablePtr(gnResult.ptr, 16)) {
                                unsigned char* gnBytes = (unsigned char*)gnResult.ptr;
                                RValue* gnArr = *(RValue**)(gnBytes + 8);
                                if (gnArr) {
                                    for (int i = 0; i < 80; i++) {
                                        if (!IsReadablePtr(&gnArr[i], sizeof(RValue))) break;
                                        if (gnArr[i].kind != KIND_STRING) break;
                                        const char* vn = RValueToString(gnArr[i]);
                                        if (!vn) break;
                                        RValue getArgs[2];
                                        MakeRealRValue(&getArgs[0], instId);
                                        RefString ref;
                                        MakeStringRValue(&getArgs[1], &ref, vn);
                                        RValue val;
                                        memset(&val, 0, sizeof(val));
                                        g_fn_variable_instance_get(val, self, other, 2, getArgs);
                                        LogRValue("    .", vn, val);
                                    }
                                }
                            }
                        }
                    } else if (instId > 0 && isNew) {
                        // Not a menu object — check various patterns (only for newly discovered objects)

                        // 1. Check for input field (obj_input pattern: has BOTH "desc" AND "str")
                        const char* descText = ReadInstanceString(self, other, instId, "desc");
                        bool hasStr = InstanceVarExists(self, other, instId, "str");
                        if (descText && descText[0] && hasStr) {
                            g_activeInputObjIdx = objIdx;
                            g_activeInputInstId = instId;
                            g_lastInputText[0] = '\0';
                            descText = SubstitutePlaceholders(descText);
                            SpeakText(descText);
                            DebugLog("  -> Input object! Desc: \"%s\"", descText);
                            // Cache player name when confirm happens (read str now for initial state)
                            const char* strVal = ReadInstanceString(self, other, instId, "str");
                            if (strVal && strVal[0]) {
                                strncpy(g_lastInputText, strVal, sizeof(g_lastInputText) - 1);
                                g_lastInputText[sizeof(g_lastInputText) - 1] = '\0';
                            }
                        }

                        // 1b. Check for text input widget (obj_input_text: has "cursor_position" + "text")
                        if (InstanceVarExists(self, other, instId, "cursor_position") &&
                            InstanceVarExists(self, other, instId, "text")) {
                            g_activeInputTextObjIdx = objIdx;
                            g_activeInputTextInstId = instId;
                            const char* initText = ReadInstanceString(self, other, instId, "text");
                            if (initText) {
                                strncpy(g_lastInputFieldText, initText, sizeof(g_lastInputFieldText) - 1);
                                g_lastInputFieldText[sizeof(g_lastInputFieldText) - 1] = '\0';
                            } else {
                                g_lastInputFieldText[0] = '\0';
                            }
                            DebugLog("  -> Text input widget! Initial text: \"%s\"", g_lastInputFieldText);
                        }

                        // 2. Check for message/dialog object (has "msg" or "message")
                        // Never adopt overworld/realm world props (e.g. obj_godaltar, obj_Control,
                        // obj_quest, or any interactive POI / world ancestor) as active dialog boxes —
                        // they stay alive in the room and carry static .msg flavor text that would fire
                        // as phantom dialog after every battle.
                        bool isWorldDialogProp = (isWorldProp || objIdx == g_objIdx_quest || objIdx == g_objIdx_Control ||
                                                  (objName && strcmp(objName, "obj_godaltar") == 0));
                        const char* msgText = NULL;
                        if (!isWorldDialogProp) {
                            msgText = ReadInstanceString(self, other, instId, "msg");
                            if (!msgText || !msgText[0]) msgText = ReadInstanceString(self, other, instId, "message");
                            if (!msgText || !msgText[0]) msgText = ReadInstanceString(self, other, instId, "piece");
                        }

                        if (msgText && msgText[0] && !(descText && hasStr) && objIdx != g_activeMessageObjIdx) {
                            // This is a message object — track it and speak the text (skip if A2 already adopted it)
                            g_activeMessageObjIdx = objIdx;
                            g_activeMessageInstId = instId;
                            // Only ever cache the real obj_message index here. This used to store
                            // obj_battlemessage (or any object with .msg) as well, which made
                            // ModalPopupAlive() report "dialog open" for the entire battle and silenced
                            // the battle menu until a later overworld message overwrote it again.
                            if (objName && strcmp(objName, "obj_message") == 0)
                                g_messageObjIndex = objIdx; // cache for race condition fix
                            msgText = SubstitutePlaceholders(msgText);
                            strncpy(g_lastMessageText, msgText, sizeof(g_lastMessageText) - 1);
                            g_lastMessageText[sizeof(g_lastMessageText) - 1] = '\0';
                            SpeakText(msgText);
                            DebugLog("  -> Message object! Text: \"%s\"", msgText);
                        }

                        // 3. Quest objects (obj_quest) are owned exclusively by A5c persistent polling.
                        // Never trigger on generic `.qid` (which obj_Control and obj_godaltar also have!).
                        if (objIdx == g_objIdx_Control) {
                            const char* gn = ReadInstanceString(self, other, instId, "name");
                            if (gn && gn[0]) {
                                strncpy(g_realmGodName, gn, sizeof(g_realmGodName) - 1);
                                g_realmGodName[sizeof(g_realmGodName) - 1] = '\0';
                                DebugLog("  -> Realm controller god cached: \"%s\"", g_realmGodName);
                            }
                        }

                        // 4. Check for announcement text (ltext = quest/notification display)
                        const char* ltext = ReadInstanceString(self, other, instId, "ltext");
                        if (ltext && ltext[0]) {
                            SpeakText(ltext, false);
                            DebugLog("  -> Announcement (ltext): \"%s\"", ltext);
                        }

                        // 5a. obj_knowtext: the "Knowledge Increased: X (Rank E)" / "Summon Ready: X" popup.
                        // Its text is not stored; Draw_64 renders scr_NotificationText(self.obj), so call it.
                        if (objName && strcmp(objName, "obj_knowtext") == 0 && g_fn_scr_NotificationText &&
                            g_fn_variable_instance_get) {
                            RValue ga[2]; MakeRealRValue(&ga[0], instId);
                            RefString oref; MakeStringRValue(&ga[1], &oref, "obj");
                            RValue objRv; memset(&objRv, 0, sizeof(objRv));
                            g_fn_variable_instance_get(objRv, self, other, 2, ga);
                            std::string kt = CallInvItemScript(g_fn_scr_NotificationText, objRv);
                            if (!kt.empty()) {
                                SpeakText(kt.c_str(), false);
                                DebugLog("  -> Knowledge/summon notification: \"%s\"", kt.c_str());
                            } else {
                                DebugLog("  -> obj_knowtext: no text (obj kind=%d)", objRv.kind & 0x1F);
                            }
                        }

                        // 5. Check for notification/popup objects with .text
                        if (!msgText && !ltext && !(descText && hasStr) && objName) {
                            if (strstr(objName, "notification") || strstr(objName, "popup") ||
                                strstr(objName, "knowtext") || strstr(objName, "alert")) {
                                const char* ntext = ReadInstanceString(self, other, instId, "text");
                                if (!ntext || !ntext[0]) ntext = ReadInstanceString(self, other, instId, "msg");
                                if (!ntext || !ntext[0]) ntext = ReadInstanceString(self, other, instId, "name");
                                if (ntext && ntext[0]) {
                                    SpeakText(ntext, false);
                                    DebugLog("  -> Notification: \"%s\"", ntext);
                                }
                            }
                        }

                        // 6. Tutorial messages (obj_tutorialmsg) are owned by g_tutorialScreen (Graph A11y Layer 25)

                        // 7. Victory screen is handled exclusively by A5-vic poller (prevents duplicate speech)

                        // 7. Check for floating text (damage/healing numbers in battle — exact match so obj_floatingtextow doesn't overwrite it)
                        if (objName && strcmp(objName, "obj_floatingtext") == 0) {
                            g_objIdx_floatingtext = objIdx; // cache for frequent polling
                            // Don't speak here — the A5 poll handles it with dedup
                            DebugLog("  -> Floating text object cached (idx=%d)", objIdx);
                        }

                        // 9. Check for battle event (obj_event with action="damage" has amount)
                        if (objName && strcmp(objName, "obj_event") == 0) {
                            const char* action = ReadInstanceString(self, other, instId, "action");
                            if (action && strcmp(action, "damage") == 0) {
                                double amount = ReadInstanceReal(self, other, instId, "amount", -1);
                                if (amount >= 0) {
                                    static char dmgBuf[128];
                                    snprintf(dmgBuf, sizeof(dmgBuf), "%.0f damage", amount);
                                    SpeakText(dmgBuf, false);
                                    DebugLog("  -> Battle damage: %.0f", amount);
                                }
                            } else if (action && strcmp(action, "healing") == 0) {
                                double amount = ReadInstanceReal(self, other, instId, "amount", -1);
                                if (amount > 0) {
                                    static char healBuf[128];
                                    snprintf(healBuf, sizeof(healBuf), "%.0f healing", amount);
                                    SpeakText(healBuf, false);
                                    DebugLog("  -> Battle healing: %.0f", amount);
                                }
                            }
                        }

                        // 8. Check for NPC/decoration with text (obj_decoration)
                        if (objName && strstr(objName, "decoration")) {
                            // Only log, don't speak yet — need interaction detection
                            const char* npcText = ReadInstanceString(self, other, instId, "text");
                            const char* npcName = ReadInstanceString(self, other, instId, "name");
                            if (npcText && npcText[0]) {
                                DebugLog("  -> NPC: name=\"%s\" text=\"%s\"", npcName ? npcName : "", npcText);
                            }
                        }

                        // Log variables for diagnostics (objects with >6 custom vars)
                        if (g_fn_variable_instance_get_names) {
                            RValue gnArg;
                            MakeRealRValue(&gnArg, instId);
                            RValue gnResult;
                            memset(&gnResult, 0, sizeof(gnResult));
                            g_fn_variable_instance_get_names(gnResult, self, other, 1, &gnArg);
                            if (gnResult.kind == KIND_ARRAY && gnResult.ptr && IsReadablePtr(gnResult.ptr, 16)) {
                                unsigned char* gnBytes = (unsigned char*)gnResult.ptr;
                                RValue* gnArr = *(RValue**)(gnBytes + 8);
                                if (gnArr) {
                                    int varCount = 0;
                                    for (int i = 0; i < 100; i++) {
                                        if (!IsReadablePtr(&gnArr[i], sizeof(RValue))) break;
                                        if (gnArr[i].kind != KIND_STRING) break;
                                        varCount++;
                                    }
                                    // Only log objects with custom vars (>6 = beyond GM built-ins)
                                    if (varCount > 6) {
                                        DebugLog("  %s has %d variables:", objName ? objName : "???", varCount);
                                        for (int i = 0; i < varCount && i < 60; i++) {
                                            const char* vn = RValueToString(gnArr[i]);
                                            if (!vn) break;
                                            RValue getArgs[2];
                                            MakeRealRValue(&getArgs[0], instId);
                                            RefString ref;
                                            MakeStringRValue(&getArgs[1], &ref, vn);
                                            RValue val;
                                            memset(&val, 0, sizeof(val));
                                            g_fn_variable_instance_get(val, self, other, 2, getArgs);
                                            LogRValue("    .", vn, val);
                                        }
                                    }
                                }
                            }
                        }
                    }
                    } // end else (not realm selector)
                } else if (!alive && g_wasAlive[objIdx]) {
                    // Object disappeared
                    g_wasAlive[objIdx] = false;

                    if (objIdx == g_activeMenuObjIdx) {
                        RValue nameR;
                        memset(&nameR, 0, sizeof(nameR));
                        g_fn_object_get_name(nameR, self, other, 1, &argObj);
                        const char* objName = RValueToString(nameR);
                        DebugLog("MENU OBJECT DIED: %s[%d]", objName ? objName : "???", objIdx);
                        g_activeMenuObjIdx = -1;
                        g_activeMenuInstId = -1;
                        g_activeMenuSel = -999;
                    }
                    if (objIdx == g_activeMessageObjIdx) {
                        DebugLog("MESSAGE OBJECT DIED: obj[%d]", objIdx);
                        g_activeMessageObjIdx = -1;
                        g_activeMessageInstId = -1;
                        g_lastMessageText[0] = '\0';
                    }
                    if (objIdx == g_activeInputObjIdx) {
                        DebugLog("INPUT OBJECT DIED: obj[%d]", objIdx);
                        // When input dies, capture final text as player name if applicable
                        g_activeInputObjIdx = -1;
                        g_activeInputInstId = -1;
                        if (g_lastInputText[0] && g_playerName[0] == '\0') {
                            strncpy(g_playerName, g_lastInputText, sizeof(g_playerName) - 1);
                            g_playerName[sizeof(g_playerName) - 1] = '\0';
                            DebugLog("  Captured player name: \"%s\"", g_playerName);
                        }
                        g_lastInputText[0] = '\0';
                    }
                    if (objIdx == g_activeInputTextObjIdx) {
                        DebugLog("TEXT INPUT WIDGET DIED: obj[%d]", objIdx);
                        g_activeInputTextObjIdx = -1;
                        g_activeInputTextInstId = -1;
                        // Capture final text as player name if applicable
                        if (g_lastInputFieldText[0] && g_playerName[0] == '\0') {
                            strncpy(g_playerName, g_lastInputFieldText, sizeof(g_playerName) - 1);
                            g_playerName[sizeof(g_playerName) - 1] = '\0';
                            DebugLog("  Captured player name from input_text: \"%s\"", g_playerName);
                        }
                        g_lastInputFieldText[0] = '\0';
                    }
                }
            }

            // Initialize on first scan
            if (!g_objectScanInit) {
                g_objectScanInit = true;
                DebugLog("Object scanner initialized");
            }
        }

        // --- Periodic menu re-check: every 30 frames ---
        // Some objects (like obj_menu) don't have menuSelected at creation time.
        // Only take over if there is NO active menu or the active menu has died.
        if ((g_frameCount - g_probeFrame) % 30 == 0) {
            // Check obj_menu if it's alive but not the active menu
            // Only steal focus when the current active menu is dead or missing
            bool currentMenuAlive = false;
            if (g_activeMenuObjIdx >= 0) {
                RValue chkArg;
                MakeRealRValue(&chkArg, (double)g_activeMenuObjIdx);
                RValue chkR;
                memset(&chkR, 0, sizeof(chkR));
                g_fn_instance_number(chkR, self, other, 1, &chkArg);
                currentMenuAlive = ((int)RValueToDouble(chkR) > 0);
            }
            if (!NavOwnsMenu() && g_objIdx_menu >= 0 && g_activeMenuObjIdx != g_objIdx_menu && !currentMenuAlive) {
                double instId = GetInstanceId(self, other, g_objIdx_menu);
                if (instId > 0 && InstanceVarExists(self, other, instId, "menuSelected")) {
                    DebugLog("Late menu detection: obj_menu[%d] now has menuSelected, taking over from obj[%d]",
                        g_objIdx_menu, g_activeMenuObjIdx);
                    g_activeMenuObjIdx = g_objIdx_menu;
                    g_activeMenuInstId = instId;
                    g_activeMenuSel = -999;
                    g_activeMenuState = -999;
                    g_activeMenuPage = -999;
                    g_lastSpokenMenuItem[0] = '\0';
                    g_activeMenuLastStr[0] = '\0';
                    g_cachedSelVar[0] = '\0';
                    g_cachedTextVar[0] = '\0';
                    g_cachedForState = -999;
                    g_cachedForMenuObj = -1;
                    strncpy(g_activeMenuSelVar, "menuSelected", sizeof(g_activeMenuSelVar) - 1);
                    g_activeMenuSelVar[sizeof(g_activeMenuSelVar) - 1] = '\0';
                    strncpy(g_activeMenuTextVar, "menuText", sizeof(g_activeMenuTextVar) - 1);
                    g_activeMenuTextVar[sizeof(g_activeMenuTextVar) - 1] = '\0';

                    // Speak title if available
                    const char* titleStr = ReadInstanceString(self, other, instId, "title");
                    if (titleStr && titleStr[0]) {
                        SpeakText(titleStr);
                        DebugLog("  Menu title: \"%s\"", titleStr);
                    }
                }
            }
        }

        // Heartbeat + player name check every 5 seconds
        if ((g_frameCount - g_probeFrame) % 300 == 0) {
            // Try to read player name from global if not cached yet
            if (g_playerName[0] == '\0') {
                const char* pn = ReadGlobalString(self, other, "playername");
                if (pn && pn[0]) {
                    strncpy(g_playerName, pn, sizeof(g_playerName) - 1);
                    g_playerName[sizeof(g_playerName) - 1] = '\0';
                    DebugLog("Player name from global: \"%s\"", g_playerName);
                }
            }
            DebugLog("Active: frame=%d activeMenu=%d sel=%.0f activeMsg=%d input=%d name=\"%s\"",
                g_frameCount, g_activeMenuObjIdx, g_activeMenuSel, g_activeMessageObjIdx,
                g_activeInputObjIdx, g_playerName);
        }
        break;
    }

    default:
        break;
    }

    // Reinstall the hook for the next frame
    g_hookSteamUpdate.Reinstall();
}

// ============================================================
// Hooked YYExtensionInitialise (one-shot, captures interface)
// ============================================================

static void __cdecl Hooked_YYExtensionInitialise(const void* pFuncs, unsigned long long size) {
    LogMsg("=== HOOKED YYExtensionInitialise called! ===");
    LogMsg("  Interface pointer: %p, size: %llu, functions: %llu",
        pFuncs, size, size / sizeof(void*));

    // Store the interface
    g_yyInterface = (void**)pFuncs;
    g_yyInterfaceSize = size;

    // Remove the hook before calling the original
    g_hookExtInit.Remove();

    // Call the original function
    YYExtInitFunc origFunc = (YYExtInitFunc)g_hookExtInit.target;
    origFunc(pFuncs, size);
    LogMsg("Original YYExtensionInitialise called successfully");

    // Signal that the interface is ready
    g_interfaceCaptured = true;

    // Now install the per-frame hook on steam_gml_update
    if (g_steamUpdateAddr) {
        LogMsg("Installing per-frame hook on steam_gml_update at %p", g_steamUpdateAddr);
        LogMsg("  First bytes: %02X %02X %02X %02X %02X %02X %02X %02X",
            g_steamUpdateAddr[0], g_steamUpdateAddr[1], g_steamUpdateAddr[2], g_steamUpdateAddr[3],
            g_steamUpdateAddr[4], g_steamUpdateAddr[5], g_steamUpdateAddr[6], g_steamUpdateAddr[7]);
        g_hookSteamUpdate.Install(g_steamUpdateAddr, (void*)Hooked_steam_gml_update);
        g_probePhase = PROBE_SETUP;
        LogMsg("steam_update hook installed, probing will begin next frame");
    } else {
        LogMsg("ERROR: steam_gml_update address not found! Cannot proceed with Phase 3.");
    }
}

// ============================================================
// DLL load notification
// ============================================================

static PVOID g_notifCookie = NULL;

static bool WideStrEqualNoCase(const wchar_t* a, const wchar_t* b) {
    while (*a && *b) {
        wchar_t ca = (*a >= L'A' && *a <= L'Z') ? (*a + 32) : *a;
        wchar_t cb = (*b >= L'A' && *b <= L'Z') ? (*b + 32) : *b;
        if (ca != cb) return false;
        a++;
        b++;
    }
    return *a == *b;
}

static VOID CALLBACK DllLoadCallback(
    ULONG reason,
    const LDR_DLL_NOTIFICATION_DATA* data,
    PVOID context
) {
    if (reason != LDR_DLL_NOTIFICATION_REASON_LOADED) return;
    if (!data || !data->Loaded.BaseDllName || !data->Loaded.BaseDllName->Buffer) return;

    const wchar_t* baseName = data->Loaded.BaseDllName->Buffer;
    if (!WideStrEqualNoCase(baseName, L"Steamworks_x64.dll")) return;

    LogMsg("=== DLL load notification: Steamworks_x64.dll at %p ===", data->Loaded.DllBase);

    HMODULE steamDll = (HMODULE)data->Loaded.DllBase;

    // Find YYExtensionInitialise
    BYTE* extInitAddr = (BYTE*)GetProcAddress(steamDll,
        "?YYExtensionInitialise@@YAXPEBUYYRunnerInterface@@_K@Z");
    if (!extInitAddr) {
        extInitAddr = (BYTE*)GetProcAddress(steamDll, "YYExtensionInitialise");
    }

    if (!extInitAddr) {
        LogMsg("ERROR: Could not find YYExtensionInitialise in Steamworks_x64.dll!");
        return;
    }

    LogMsg("YYExtensionInitialise found at %p", extInitAddr);
    g_hookExtInit.Install(extInitAddr, (void*)Hooked_YYExtensionInitialise);
    LogMsg("Inline hook installed on YYExtensionInitialise");

    // Find the per-frame Steam update function.
    // Try steam_update first (the standard GML-facing name), then steam_gml_update.
    // Both exist as separate exports — we need whichever one the game actually calls.
    struct { const char* mangled; const char* plain; } candidates[] = {
        { "?steam_update@@YAXAEAURValue@@PEAVCInstance@@1HPEAU1@@Z", "steam_update" },
        { "?steam_gml_update@@YAXAEAURValue@@PEAVCInstance@@1HPEAU1@@Z", "steam_gml_update" },
        { "?steam_stats_ready@@YAXAEAURValue@@PEAVCInstance@@1HPEAU1@@Z", "steam_stats_ready" },
    };

    for (int i = 0; i < 3; i++) {
        BYTE* addr = (BYTE*)GetProcAddress(steamDll, candidates[i].mangled);
        if (!addr) addr = (BYTE*)GetProcAddress(steamDll, candidates[i].plain);
        if (addr) {
            LogMsg("  Found %s at %p", candidates[i].plain, addr);
        }
    }

    // Use steam_update (most likely to be called every frame)
    g_steamUpdateAddr = (BYTE*)GetProcAddress(steamDll,
        "?steam_update@@YAXAEAURValue@@PEAVCInstance@@1HPEAU1@@Z");
    if (!g_steamUpdateAddr) {
        g_steamUpdateAddr = (BYTE*)GetProcAddress(steamDll,
            "?steam_gml_update@@YAXAEAURValue@@PEAVCInstance@@1HPEAU1@@Z");
    }

    if (g_steamUpdateAddr) {
        LogMsg("Will hook steam update function at %p after interface capture", g_steamUpdateAddr);
    } else {
        LogMsg("ERROR: No steam update function found!");
    }
}

static bool RegisterDllNotification() {
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) {
        LogMsg("ERROR: Could not get ntdll.dll handle");
        return false;
    }

    LdrRegisterDllNotification_t regFunc =
        (LdrRegisterDllNotification_t)GetProcAddress(ntdll, "LdrRegisterDllNotification");
    if (!regFunc) {
        LogMsg("ERROR: LdrRegisterDllNotification not found in ntdll");
        return false;
    }

    LONG status = regFunc(0, DllLoadCallback, NULL, &g_notifCookie);
    if (status != 0) {
        LogMsg("ERROR: LdrRegisterDllNotification failed with status 0x%08lx", status);
        return false;
    }

    LogMsg("DLL load notification registered successfully");
    return true;
}

// ============================================================
// Background thread: named pipe output
// ============================================================

static HANDLE g_accessThread = NULL;
static volatile bool g_running = false;

static const char* PIPE_NAME = "\\\\.\\pipe\\SiralimAccessTTS";

static DWORD WINAPI AccessibilityThread(LPVOID param) {
    LogMsg("Background thread started (TID: %lu)", GetCurrentThreadId());

    // Create named pipe for TTS output
    HANDLE pipe = CreateNamedPipeA(
        PIPE_NAME,
        PIPE_ACCESS_OUTBOUND,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT,
        1, 4096, 0, 0, NULL
    );

    if (pipe == INVALID_HANDLE_VALUE) {
        LogMsg("Could not create named pipe (error %lu) - TTS app may already be running", GetLastError());
    } else {
        LogMsg("Named pipe created: %s", PIPE_NAME);
    }

    // Wait for interface capture and probing
    LogMsg("Waiting for YYRunnerInterface capture...");
    int waitCount = 0;
    while (g_running && !g_interfaceCaptured) {
        Sleep(100);
        waitCount++;
        if (waitCount % 100 == 0) {
            LogMsg("Still waiting for interface... (%d seconds)", waitCount / 10);
        }
    }

    if (!g_interfaceCaptured) {
        LogMsg("Thread stopping before interface was captured");
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        return 0;
    }

    LogMsg("Interface captured, background thread entering main loop");

    // Main loop: check for text from the main thread and write to pipe
    char localBuf[TEXT_BUF_SIZE];
    while (g_running) {
        if (g_textSwap) {
            // Copy the text from the read buffer
            strncpy(localBuf, g_textRead, TEXT_BUF_SIZE - 1);
            localBuf[TEXT_BUF_SIZE - 1] = '\0';
            g_textSwap = false;

            if (localBuf[0] != '\0') {
                DebugLog("BG thread received: %.100s%s", localBuf,
                    strlen(localBuf) > 100 ? "..." : "");

                // Write to pipe if a client is connected
                if (pipe != INVALID_HANDLE_VALUE) {
                    DWORD written = 0;
                    BOOL ok = WriteFile(pipe, localBuf, (DWORD)strlen(localBuf), &written, NULL);
                    if (!ok) {
                        DWORD err = GetLastError();
                        if (err == ERROR_NO_DATA || err == ERROR_PIPE_NOT_CONNECTED) {
                            // No client connected — that's fine, try reconnecting
                            DisconnectNamedPipe(pipe);
                            ConnectNamedPipe(pipe, NULL);
                        }
                    }
                }
            }
        }
        Sleep(16); // ~60Hz polling
    }

    if (pipe != INVALID_HANDLE_VALUE) {
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }

    LogMsg("Background thread stopped");
    return 0;
}

// ============================================================
// DllMain
// ============================================================

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    switch (fdwReason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hinstDLL);
            LogMsg("=== Siralim Ultimate Accessibility Mod " MOD_VERSION " loaded ===");

            if (!LoadOriginalVersion()) {
                LogMsg("FATAL: Cannot load original version.dll!");
                return FALSE;
            }

            if (!RegisterDllNotification()) {
                LogMsg("WARNING: DLL notification failed - will use polling fallback");
            }

            // Start background thread
            g_running = true;
            g_accessThread = CreateThread(NULL, 0, AccessibilityThread, NULL, 0, NULL);
            if (g_accessThread) {
                LogMsg("Background thread launched");
            } else {
                LogMsg("ERROR: Could not create background thread (error %lu)", GetLastError());
            }

            // Load saved user mod settings (beacon volume + custom keybindings)
            LoadModConfig();

            // Start audio beacon thread
            StartBeaconThread();
            break;

        case DLL_PROCESS_DETACH:
            LogMsg("Proxy DLL unloading...");
            g_running = false;
            g_modMenuOpen = false;
            UninstallGameWndProcHook();

            // Stop audio
            StopBeaconThread();
            StopAllPOIAudio();

            // Remove the steam_gml_update hook if still active
            if (g_probePhase >= PROBE_SETUP && g_hookSteamUpdate.target) {
                g_hookSteamUpdate.Remove();
                LogMsg("steam_gml_update hook removed");
            }

            if (g_accessThread) {
                WaitForSingleObject(g_accessThread, 3000);
                CloseHandle(g_accessThread);
            }
            if (g_origVersion) FreeLibrary(g_origVersion);
            if (g_logFile) fclose(g_logFile);
            break;
    }
    return TRUE;
}
