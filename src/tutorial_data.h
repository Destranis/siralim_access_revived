#pragma once
// Authoritative tutorial ID -> localization key mapping extracted directly from
// gml_Object_obj_tutorialmsg_Draw_64 (both switch jump tables at exe+0x77b7654 and
// exe+0x77b7738) in SiralimUltimate.exe, plus pure-logic paragraph splitting and
// speech formatting helpers shared with tests.cpp.

#include <string>
#include <vector>
#include <cstring>

struct TutorialKeyEntry {
    int tid;
    const char* titleKey;
    const char* bodyKey;
};

static const TutorialKeyEntry g_tutorialKeys[] = {
    {  0, "L_TUTORIAL_PROJECTS",                    "L_TUTORIAL_DESC_PROJECTS" },
    {  1, "L_TUTORIAL_FUSION",                      "L_TUTORIAL_DESC_FUSION" },
    {  2, "L_TUTORIAL_EQUIPPING_ARTIFACTS",         "L_TUTORIAL_DESC_EQUIPPING_ARTIFACTS" },
    {  3, "L_TUTORIAL_WHAT_ARE_SPELL_GEMS",         "L_TUTORIAL_DESC_WHAT_ARE_SPELL_GEMS" },
    {  4, "L_TUTORIAL_EQUIPPING_SPELL_GEMS",        "L_TUTORIAL_DESC_EQUIPPING_SPELL_GEMS" },
    {  5, "L_TUTORIAL_NETHER_REALMS",               "L_TUTORIAL_DESC_NETHER_REALMS" },
    {  6, "L_TUTORIAL_REALM_INSTABILITY",           "L_TUTORIAL_DESC_REALM_INSTABILITY" },
    {  7, "L_TUTORIAL_REALMS",                      "L_TUTORIAL_DESC_REALMS" },
    {  8, "L_TUTORIAL_REALM_PROPERTIES",            "L_TUTORIAL_DESC_REALM_PROPERTIES" },
    {  9, "L_TUTORIAL_CODEX",                       "L_TUTORIAL_DESC_CODEX" },
    { 10, "L_TUTORIAL_REALM_QUESTS",                "L_TUTORIAL_DESC_REALM_QUESTS" },
    { 12, "L_TUTORIAL_THE_DWARVES",                 "L_TUTORIAL_DESC_THE_DWARVES" },
    { 13, "L_TUTORIAL_KNOWLEDGE",                   "L_TUTORIAL_DESC_KNOWLEDGE" },
    { 14, "L_TUTORIAL_GOD_ALTARS_AND_FAVOR",        "L_TUTORIAL_DESC_GOD_ALTARS_AND_FAVOR" },
    { 16, "L_TUTORIAL_BLACKSMITH",                  "L_TUTORIAL_DESC_BLACKSMITH" },
    { 18, "L_TUTORIAL_SOCKETING_ARTIFACTS",         "L_TUTORIAL_DESC_SOCKETING_ARTIFACTS" },
    { 19, "L_TUTORIAL_ACHIEVEMENTS",                "L_TUTORIAL_DESC_ACHIEVEMENTS" },
    { 20, "L_TUTORIAL_CARDS",                       "L_TUTORIAL_DESC_CARDS" },
    { 21, "L_TUTORIAL_NETHER_STONES",               "L_TUTORIAL_DESC_NETHER_STONES" },
    { 22, "L_TUTORIAL_RUNES",                       "L_TUTORIAL_DESC_RUNES" },
    { 23, "L_TUTORIAL_MENAGERIE_GROUPS",            "L_TUTORIAL_DESC_MENAGERIE_GROUPS" },
    { 24, "L_TUTORIAL_ITEM_SETS",                   "L_TUTORIAL_DESC_ITEM_SETS" },
    { 25, "L_TUTORIAL_PERK_POINTS",                 "L_TUTORIAL_DESC_PERK_POINTS" },
    { 26, "L_TUTORIAL_BREEDING",                    "L_TUTORIAL_DESC_BREEDING" },
    { 27, "L_TUTORIAL_CREATURE_EGGS",               "L_TUTORIAL_DESC_CREATURE_EGGS" },
    { 28, "L_TUTORIAL_INSPECTION",                  "L_TUTORIAL_DESC_INSPECTION" },
    { 29, "L_TUTORIAL_STABLEMANS_APPRENTICE",       "L_TUTORIAL_DESC_STABLEMANS_APPRENTICE" },
    { 30, "L_TUTORIAL_ARENA",                       "L_TUTORIAL_DESC_ARENA" },
    { 31, "L_TUTORIAL_GAMBLING_DWARVES",            "L_TUTORIAL_DESC_GAMBLING_DWARVES" },
    { 32, "L_TUTORIAL_ARCANE_VAULT",                "L_TUTORIAL_DESC_ARCANE_VAULT" },
    { 33, "L_TUTORIAL_ARCANE_REFINERY",             "L_TUTORIAL_DESC_ARCANE_REFINERY" },
    { 34, "L_TUTORIAL_GOBLET_OF_TRIALS",            "L_TUTORIAL_DESC_GOBLET_OF_TRIALS" },
    { 35, "L_TUTORIAL_GATE_OF_THE_GODS",            "L_TUTORIAL_DESC_GATE_OF_THE_GODS" },
    { 36, "L_TUTORIAL_DIVINATION_CANDLE",           "L_TUTORIAL_DESC_DIVINATION_CANDLE" },
    { 37, "L_TUTORIAL_ALTAR_OF_BLOOD",              "L_TUTORIAL_DESC_ALTAR_OF_BLOOD" },
    { 38, "L_TUTORIAL_PROPHECIES",                  "L_TUTORIAL_DESC_PROPHECIES" },
    { 39, "L_TUTORIAL_SIGILS_ITHEREAL_REALMS",      "L_TUTORIAL_DESC_SIGILS_ITHEREAL_REALMS" },
    { 40, "L_TUTORIAL_WARDROBE",                    "L_TUTORIAL_DESC_WARDROBE" },
    { 41, "L_TUTORIAL_TITLES",                      "L_TUTORIAL_DESC_TITLES" },
    { 42, "L_TUTORIAL_SIDE_QUESTS",                 "L_TUTORIAL_DESC_SIDE_QUESTS" },
    { 43, "L_TUTORIAL_STRATEGY",                    "L_TUTORIAL_DESC_STRATEGY" },
    { 44, "L_TUTORIAL_TURBO_MODE",                  "L_TUTORIAL_DESC_TURBO_MODE" },
    { 45, "L_TUTORIAL_IMPORTANT_NOTE_ABOUT_BATTLES","L_TUTORIAL_DESC_IMPORTANT_NOTE_ABOUT_BATTLES" },
    { 46, "L_TUTORIAL_NETHER_CREATURES",            "L_TUTORIAL_DESC_NETHER_CREATURES" },
    { 47, "L_TUTORIAL_NEMESIS_CREATURES",           "L_TUTORIAL_DESC_NEMESIS_CREATURES" },
    { 48, "L_TUTORIAL_TAILOR",                      "L_TUTORIAL_DESC_TAILOR" },
    { 49, "L_TUTORIAL_RODIAN_CREATURE_MASTERS",     "L_TUTORIAL_DESC_RODIAN_CREATURE_MASTERS" },
    { 50, "L_TUTORIAL_END_GAME",                    "L_TUTORIAL_DESC_END_GAME" },
    { 51, "L_TUTORIAL_PROPHECIES",                  "L_TUTORIAL_DESC_PROPHECIES" },
    { 52, "L_TUTORIAL_NETHER_BOSSES",               "L_TUTORIAL_DESC_NETHER_BOSSES" },
    { 53, "L_TUTORIAL_RELIQUARY",                   "L_TUTORIAL_DESC_RELIQUARY" },
    { 54, "L_TUTORIAL_GUILDS_AND_FALSE_GODS",       "L_TUTORIAL_DESC_GUILDS_AND_FALSE_GODS" },
    { 55, "L_TUTORIAL_TOUCH_CONTROLS",              "L_TUTORIAL_DESC_TOUCH_CONTROLS" },
    { 56, "L_TUTORIAL_WHAT_HAPPENED_YOU_LOST",      "L_TUTORIAL_DESC_WHAT_HAPPENED_YOU_LOST" },
    { 57, "L_TUTORIAL_FORTUNE",                     "L_TUTORIAL_DESC_FORTUNE" },
    { 58, "L_TUTORIAL_CODEX2",                      "L_TUTORIAL_DESC_CODEX" },
    { 59, "L_TUTORIAL_GAME_DIFFICULTY",             "L_TUTORIAL_DESC_GAME_DIFFICULTY" },
};

static const int g_tutorialKeyCount = (int)(sizeof(g_tutorialKeys) / sizeof(g_tutorialKeys[0]));

// Look up the localization keys for a given obj_tutorialmsg.tid.
// Returns nullptr if tid is unknown/unused.
static inline const TutorialKeyEntry* LookupTutorialKeys(int tid) {
    for (int i = 0; i < g_tutorialKeyCount; i++) {
        if (g_tutorialKeys[i].tid == tid) return &g_tutorialKeys[i];
    }
    return nullptr;
}

// Trim leading/trailing ASCII whitespace from a string.
static inline std::string TrimTutorialWhitespace(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

// Split a raw tutorial body (which may use literal "\n\n" or real "\n\n" / "\r\n\r\n" paragraph
// breaks) into non-empty trimmed paragraphs. Preserves single line breaks inside a paragraph so
// the caller can clean each paragraph with CleanTextForSpeech / CleanKeyPlaceholders.
static inline std::vector<std::string> SplitTutorialParagraphs(const std::string& raw) {
    std::vector<std::string> out;
    if (raw.empty()) return out;

    // Normalize literal "\n" (two chars) and "\r\n" into real '\n' first.
    std::string norm;
    norm.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ) {
        if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == 'n') {
            norm.push_back('\n');
            i += 2;
        } else if (raw[i] == '\r') {
            i++;
        } else {
            norm.push_back(raw[i++]);
        }
    }

    // Split on 2+ consecutive newlines (allowing spaces/tabs on blank lines between paragraphs).
    size_t start = 0;
    size_t i = 0;
    while (i < norm.size()) {
        if (norm[i] == '\n') {
            size_t j = i + 1;
            while (j < norm.size() && (norm[j] == ' ' || norm[j] == '\t')) j++;
            if (j < norm.size() && norm[j] == '\n') {
                std::string chunk = TrimTutorialWhitespace(norm.substr(start, i - start));
                if (!chunk.empty()) out.push_back(chunk);
                while (j < norm.size() && (norm[j] == '\n' || norm[j] == ' ' || norm[j] == '\t')) j++;
                start = j;
                i = j;
                continue;
            }
        }
        i++;
    }
    std::string tail = TrimTutorialWhitespace(norm.substr(start));
    if (!tail.empty()) out.push_back(tail);
    return out;
}

// Join cleaned paragraphs into one natural spoken block with a close hint.
// Avoids ugly "Forged., Press Q" punctuation when joining paragraphs.
static inline std::string FormatTutorialBodyForSpeech(const std::vector<std::string>& cleanedParagraphs,
                                                      bool includeCloseHint = true) {
    std::string out;
    for (size_t i = 0; i < cleanedParagraphs.size(); i++) {
        std::string p = TrimTutorialWhitespace(cleanedParagraphs[i]);
        if (p.empty()) continue;
        if (!out.empty()) {
            char last = out.back();
            if (last != '.' && last != '!' && last != '?' && last != ':' && last != ';') {
                out.push_back('.');
            }
            out.push_back(' ');
        }
        out += p;
    }
    if (includeCloseHint) {
        if (!out.empty()) {
            char last = out.back();
            if (last != '.' && last != '!' && last != '?') out.push_back('.');
            out.push_back(' ');
        }
        out += "Press E or Q to close.";
    }
    return out;
}

// Format a tutorial heading for speech/context ("Tutorial: <Title>" or "Tutorial").
static inline std::string FormatTutorialHeading(const std::string& title) {
    std::string t = TrimTutorialWhitespace(title);
    if (t.empty()) return "Tutorial";
    return "Tutorial: " + t;
}

// Format a full standalone tutorial announcement (used for Ctrl+' last-tutorial recall).
static inline std::string FormatTutorialRecall(const std::string& title,
                                               const std::vector<std::string>& cleanedParagraphs) {
    std::string heading = FormatTutorialHeading(title);
    std::string body = FormatTutorialBodyForSpeech(cleanedParagraphs, /*includeCloseHint=*/false);
    if (body.empty()) {
        char last = heading.back();
        if (last != '.' && last != '!' && last != '?') heading.push_back('.');
        return heading;
    }
    char last = heading.back();
    if (last != '.' && last != '!' && last != '?' && last != ':') heading.push_back('.');
    return heading + " " + body;
}
