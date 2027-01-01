#pragma once
// Pure-logic formatting helpers for the Teleportation Shrine (obj_realmselector)
// and active temporary realm effects (global.realmboosts / global.realmboosts_param).
// Kept header-only and runtime-independent so tests.cpp can exercise every branch directly.

#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "mod_i18n.h"

// Map (page, altsPerPage, altSelected, oldAlts) to the 1-based index into obj_realmselector.alts[].
// Verified from obj_realmselector_Draw_64 (0x14743b22d..0x147443747) and KeyPress_83 (0x14744723e..0x14744731c):
//   - alts[0] = total entries (1 + newalts[0])
//   - alts[1] = Random Realm sentinel
//   - alts[2..] = biome IDs from scr_GetAlterations(realnum, 0)
//   - If oldAlts == -1 (forced story depth): Draw_64 displays ONLY alts[2], and KeyPress_83 locks altselected = 1.
//   - If oldAlts != -1 (normal multi-realm depth) and page == 1 and altSelected == 1: displays Random Realm (returns -1).
//   - Otherwise: c = (page - 1) * altsPerPage + altSelected.
static inline int ResolveRealmSelectorSlotIndex(int page, int altsPerPage, int altSelected, int oldAlts) {
    if (altSelected < 1) return -2;
    if (oldAlts == -1) return 2;
    if (page <= 1 && altSelected == 1) return -1; // Random Realm
    if (page < 1) page = 1;
    if (altsPerPage < 1) altsPerPage = 10;
    return (page - 1) * altsPerPage + altSelected;
}

// Format a single highlighted teleporter realm choice for speech.
static inline std::string FormatRealmSelectorChoice(
    bool isRandom,
    const std::string& biomeName,
    const std::string& godName,
    bool isStoryFixed,
    int altSelected,
    int onPage,
    int page,
    int totalPages,
    bool announcePage)
{
    std::string out;
    if (announcePage && totalPages > 1 && page >= 1) {
        out += TrPageOf(page, totalPages) + ". ";
    }
    if (isRandom) {
        out += Tr(MSTR_RS_RANDOM_FREE);
    } else {
        out += !biomeName.empty() ? biomeName : TrFmt(MSTR_RS_REALM_NUM, std::to_string(altSelected));
        if (!godName.empty()) {
            out += ", " + TrFmt(MSTR_RS_GOD_LABEL, godName);
        }
        if (isStoryFixed) {
            out += ", " + std::string(Tr(MSTR_WORD_FREE));
        }
    }
    if (isStoryFixed) {
        out += ", " + TrPosOf(1, 1);
    } else if (onPage > 1 && altSelected >= 1) {
        out += ", " + TrPosOf(altSelected, onPage);
    }
    return out;
}

// Compute how many entries from global.telerealmprops[1..totalRolled] are actually
// active and displayed on obj_realmselector.
// Verified from obj_realmselector_Draw_64 (0x14743d015..0x14743d035) and
// obj_realmselector_KeyPress_69 (0x14744cd8b..0x14744cda1):
//   The game pre-rolls 5 candidate properties in global.telerealmprops[1..5],
//   but both Draw_64 and KeyPress_69 break out of the loop once `i > instability`.
//   At instability == 0, ZERO properties are shown or applied.
static inline int CountVisibleTeleporterRealmProperties(int totalRolled, int instability) {
    if (totalRolled <= 0 || instability <= 0) return 0;
    return (instability < totalRolled) ? instability : totalRolled;
}

// Group identical non-empty realm effect strings in order of appearance, counting stacks.
static inline std::vector<std::pair<std::string, int>> GroupRealmEffects(const std::vector<std::string>& rawEffects) {
    std::vector<std::pair<std::string, int>> grouped;
    for (const auto& eff : rawEffects) {
        if (eff.empty()) continue;
        bool found = false;
        for (auto& kv : grouped) {
            if (kv.first == eff) {
                kv.second++;
                found = true;
                break;
            }
        }
        if (!found) {
            grouped.push_back({ eff, 1 });
        }
    }
    return grouped;
}

// Format grouped active temporary realm effects for speech (mirrors obj_minimap_Draw_64 stack display).
static inline std::string FormatActiveRealmEffects(const std::vector<std::pair<std::string, int>>& grouped) {
    if (grouped.empty()) {
        return Tr(MSTR_RE_NONE);
    }
    std::string out = (grouped.size() == 1)
        ? std::string(Tr(MSTR_RE_ONE))
        : TrFmt(MSTR_RE_MANY, std::to_string(grouped.size()));

    for (size_t i = 0; i < grouped.size(); i++) {
        if (i > 0) out += ". ";
        out += grouped[i].first;
        if (grouped[i].second > 1) {
            out += " x" + std::to_string(grouped[i].second);
        }
    }
    if (!out.empty() && out.back() != '.') out += ".";
    return out;
}

// Rich entry for an active temporary realm boost (name + optional condition description + duration).
// Siralim Ultimate has no per-battle counter on global.realmboosts: boosts either expire after
// the next battle (scr_RemoveNextBattleRealmBoosts, text starts with "Next battle" / "Next non-boss battle")
// or remain active for the rest of the current realm (cleared on realm exit by scr_ResetRealmEvents).
struct RealmEffectEntry {
    std::string name;
    std::string description;
    bool nextBattleOnly = false;
};

struct GroupedRealmEffectEntry {
    std::string name;
    std::string description;
    bool nextBattleOnly = false;
    int count = 1;
};

// Returns true for boost IDs 24, 25, 26 (Buff, Debuff, Minion), where global.realmboosts_param[i]
// stores a condition ID whose localized description can be queried via scr_ConditionDesc.
static inline bool IsConditionRealmBoostId(int boostId) {
    return boostId == 24 || boostId == 25 || boostId == 26;
}

// Returns true if a boost's text describes a single-battle duration.
// Checks all 12 language-independent [boost_*] sprite tags from ui.csv (L_RB_NAME_NEXT*)
// as well as the English "next battle" / "next non-boss battle" fallback.
static inline bool IsNextBattleBoostText(const std::string& name) {
    static const char* const kNextBattleTags[] = {
        "[boost_alwayscrit]", "[boost_alwaysdodge]", "[boost_infcharges]",
        "[boost_lessdmg]",    "[boost_moredmg]",     "[boost_topoftl]",
        "[boost_guaranteedchest]", "[boost_resistdebuffs]", "[boost_extraattack]",
        "[boost_extracast]",  "[boost_lessgems]",    "[boost_killenemy]"
    };
    for (const char* tag : kNextBattleTags) {
        if (name.find(tag) != std::string::npos) return true;
    }
    // Case-insensitive substring check for "next battle" or "next non-boss battle"
    std::string lower;
    lower.reserve(name.size());
    for (unsigned char c : name) {
        lower.push_back((c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c);
    }
    return lower.find("next battle") != std::string::npos ||
           lower.find("next non-boss battle") != std::string::npos;
}

// Group identical RealmEffectEntry items in order of appearance, preserving description and duration.
static inline std::vector<GroupedRealmEffectEntry> GroupRealmEffectEntries(const std::vector<RealmEffectEntry>& raw) {
    std::vector<GroupedRealmEffectEntry> grouped;
    for (const auto& eff : raw) {
        if (eff.name.empty()) continue;
        bool found = false;
        for (auto& g : grouped) {
            if (g.name == eff.name && g.description == eff.description && g.nextBattleOnly == eff.nextBattleOnly) {
                g.count++;
                found = true;
                break;
            }
        }
        if (!found) {
            GroupedRealmEffectEntry g;
            g.name = eff.name;
            g.description = eff.description;
            g.nextBattleOnly = eff.nextBattleOnly;
            g.count = 1;
            grouped.push_back(g);
        }
    }
    return grouped;
}

// Format grouped active temporary realm effects with duration ("rest of this realm" vs next battle)
// and condition descriptions for Buff/Debuff/Minion boosts.
static inline std::string FormatActiveRealmEffectsDetailed(const std::vector<GroupedRealmEffectEntry>& grouped) {
    if (grouped.empty()) {
        return Tr(MSTR_RE_NONE);
    }
    std::string out = (grouped.size() == 1)
        ? std::string(Tr(MSTR_RE_ONE))
        : TrFmt(MSTR_RE_MANY, std::to_string(grouped.size()));

    for (size_t i = 0; i < grouped.size(); i++) {
        if (i > 0) {
            if (!out.empty() && out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
            out += " ";
        }
        const auto& g = grouped[i];
        std::string item = g.name;
        while (!item.empty() && (item.back() == '.' || item.back() == ' ')) item.pop_back();
        if (g.count > 1) {
            item += " x" + std::to_string(g.count);
        }
        if (!g.nextBattleOnly) {
            item += Tr(MSTR_RE_REST_OF_REALM);
        }
        if (!g.description.empty()) {
            item += ": " + g.description;
        }
        out += item;
    }
    if (!out.empty() && out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
    return out;
}

// Format a creature's personality and its stat-growth description for speech.
// Verified from codex.csv (L_CODD_CREATURES_PERSONALITIES) and scr_PersonalityRate (exe+0x6510db0):
// normal stat growth is 30%; personalities 1..20 increase one stat to 40% and decrease another to 20%,
// while neutral (21) keeps all stats at 30%.
static inline std::string FormatCreaturePersonality(
    const std::string& persName,
    const std::string& incStat,
    const std::string& decStat)
{
    auto trim = [](std::string s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '.' || s.back() == ',')) s.pop_back();
        return s;
    };
    auto stripWord = [&](std::string& s, const std::string& w) {
        if (w.empty()) return;
        std::string p1 = " " + w;
        std::string p2 = w + " ";
        size_t pos;
        while ((pos = s.find(p1)) != std::string::npos) s.erase(pos, p1.size());
        while ((pos = s.find(p2)) != std::string::npos) s.erase(pos, p2.size());
    };
    auto stripArrowWord = [&](std::string s) {
        s = trim(s);
        // Strip English and localized [arrow_increase]/[arrow_decrease] expansions
        stripWord(s, "increased");
        stripWord(s, "decreased");
        stripWord(s, Tr(MSTR_WORD_INCREASED));
        stripWord(s, Tr(MSTR_WORD_DECREASED));
        return trim(s);
    };
    std::string name = trim(persName);
    if (name.empty()) return std::string();
    std::string inc = stripArrowWord(incStat);
    std::string dec = stripArrowWord(decStat);

    if (!inc.empty() && !dec.empty()) {
        return TrFmt(MSTR_PERS_BOTH, name, inc, dec);
    }
    if (!inc.empty()) {
        return TrFmt(MSTR_PERS_INC, name, inc);
    }
    if (!dec.empty()) {
        return TrFmt(MSTR_PERS_DEC, name, dec);
    }
    return TrFmt(MSTR_PERS_BALANCED, name);
}

// Format Main Menu -> Character -> Guild Reputation panel.
// Order verified from obj_menu_Draw_64 (0x1471a4dd6..0x1471a5a3c):
// Chaos, Death, Life, Nature, Sorcery; scr_GuildRepLevel = floor(rep / 1000), progress = rep % 1000 / 1000.
static inline std::string FormatGuildReputationPanel(
    const std::string& label,
    const long long reps[5])
{
    std::string out = label.empty() ? std::string(Tr(MSTR_GUILD_REP_HDR)) : (label + ".");
    for (int i = 0; i < 5; i++) {
        long long r = reps[i] < 0 ? 0 : reps[i];
        long long rank = r / 1000;
        long long rem  = r % 1000;
        out += " " + TrFmt(MSTR_GUILD_REP_ITEM, TrClassName(i), std::to_string(rank), std::to_string(rem));
    }
    return out;
}

// Format Main Menu -> Character -> Achievements summary panel (and Achievements category list).
// Piety bonus verified from obj_menu_Draw_64 (0x1471aa410): (points / 1000.0) * 100 = points / 10.0%.
static inline std::string FormatAchievementSummaryPanel(
    const std::string& label,
    int done,
    int total,
    int points,
    int maxPoints,
    bool isRecent,
    bool includePoints)
{
    std::string out = label.empty() ? std::string(Tr(MSTR_ACH_HDR)) : (label + ".");
    if (isRecent) {
        if (done <= 0) {
            out += " " + std::string(Tr(MSTR_ACH_NONE_EARNED));
        } else {
            out += " " + TrFmt(MSTR_ACH_N_EARNED, std::to_string(done));
        }
        return out;
    }
    if (total > 0) {
        int pct = (done * 100) / total;
        out += " " + TrPosOf(done, total) + " (" + std::to_string(pct) + "%).";
    }
    if (includePoints && maxPoints > 0) {
        int ptPct = (points * 100) / maxPoints;
        char pietyBuf[32];
        if (points % 10 == 0) {
            snprintf(pietyBuf, sizeof(pietyBuf), "%d", points / 10);
        } else {
            snprintf(pietyBuf, sizeof(pietyBuf), "%.1f", (double)points / 10.0);
        }
        out += " " + TrFmt(MSTR_ACH_POINTS_PIETY,
            std::to_string(points), std::to_string(maxPoints),
            std::to_string(ptPct), std::string(pietyBuf));
    }
    return out;
}

// Format a single achievement entry in obj_achievemenu (global.achieve[id][0..5]).
static inline std::string FormatAchievementEntry(
    const std::string& name,
    const std::string& desc,
    int rewardPts,
    long long cur,
    long long goal,
    bool done)
{
    std::string out = name.empty() ? std::string(Tr(MSTR_ACH_FALLBACK)) : name;
    if (done) {
        out += ", " + std::string(Tr(MSTR_ACH_COMPLETED));
    } else if (goal > 1) {
        out += ", " + TrFmt(MSTR_NAV_POS_OF, std::to_string(cur), std::to_string(goal));
    } else {
        out += ", " + std::string(Tr(MSTR_ACH_NOT_COMPLETED));
    }
    if (rewardPts > 0) {
        out += ", " + std::to_string(rewardPts) + " " + TrPlural(rewardPts, MSTR_POINT_ONE, MSTR_POINT_MANY);
    }
    out += ".";
    if (!desc.empty()) {
        out += " " + desc;
        if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
    }
    return out;
}

// Format a creature race entry in obj_mastery (obj_mastery_Draw_64 tiers: 1..5, star at 50).
static inline std::string FormatMasteryRankText(
    const std::string& raceName,
    int kills)
{
    int k = kills < 0 ? 0 : kills;
    std::string nm = raceName.empty() ? std::string(Tr(MSTR_RACE_FALLBACK)) : raceName;
    if (k >= 50) {
        return TrFmt(MSTR_MASTERY_MASTERED, nm, std::to_string(k));
    }
    int rank = 1;
    if (k >= 40) rank = 5;
    else if (k >= 30) rank = 4;
    else if (k >= 20) rank = 3;
    else if (k >= 10) rank = 2;
    return TrFmt(k == 1 ? MSTR_MASTERY_RANK_1 : MSTR_MASTERY_RANK_N,
                 nm, std::to_string(rank), std::to_string(k));
}

// Convert H:MM:SS play time string (from scr_GetPlayTimeAsString) into an hours/minutes summary
// without seconds so LiveWatch on Character -> Status doesn't re-announce the panel every second.
static inline std::string FormatPlayTimeWithoutSeconds(const std::string& playTime) {
    int parts[3] = { 0, 0, 0 };
    int count = 0;
    size_t i = 0;
    while (i < playTime.size() && count < 3) {
        if (playTime[i] < '0' || playTime[i] > '9') return playTime;
        int v = 0;
        while (i < playTime.size() && playTime[i] >= '0' && playTime[i] <= '9') {
            v = v * 10 + (playTime[i] - '0');
            i++;
        }
        parts[count++] = v;
        if (i < playTime.size()) {
            if (playTime[i] != ':') return playTime;
            i++;
        }
    }
    if (count < 2) return playTime;
    int hours = (count == 3) ? parts[0] : 0;
    int mins  = (count == 3) ? parts[1] : parts[0];
    if (hours == 0 && mins == 0) return Tr(MSTR_TIME_LESS_MIN);
    std::string out;
    if (hours > 0) {
        out += std::to_string(hours) + " " + TrPlural(hours, MSTR_HOUR_ONE, MSTR_HOUR_MANY);
    }
    if (mins > 0) {
        if (!out.empty()) out += " ";
        out += std::to_string(mins) + " " + TrPlural(mins, MSTR_MIN_ONE, MSTR_MIN_MANY);
    }
    return out;
}

// Format a single obj_shop item readout (name, cost in currency, optional description & creature trait).
static inline std::string FormatShopItemReadout(
    const std::string& itemName,
    const std::string& costStr,
    const std::string& currencyName,
    const std::string& description,
    const std::string& extraTrait)
{
    std::string out = itemName.empty() ? std::string(Tr(MSTR_SHOP_ITEM_FB)) : itemName;
    if (!costStr.empty() && costStr != "0") {
        std::string price = currencyName.empty() ? costStr : (costStr + " " + currencyName);
        out += ". " + TrFmt(MSTR_COST_LABEL, price);
    } else if (costStr == "0") {
        out += ". " + std::string(Tr(MSTR_WORD_FREE_CAP));
    }
    if (!description.empty()) {
        if (!out.empty() && out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
        out += " " + description;
    }
    if (!extraTrait.empty() && out.find(extraTrait) == std::string::npos) {
        if (!out.empty() && out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
        out += " " + extraTrait;
    }
    return out;
}

// Format a single obj_notebook entry for speech.
static inline std::string FormatNotebookLine(
    const std::string& noteText,
    bool includeWriteHint,
    int lineNum,
    int perPage,
    int pageNum,
    int totalPages)
{
    std::string out;
    if (noteText.empty()) {
        out = includeWriteHint ? Tr(MSTR_NB_BLANK_HINT) : Tr(MSTR_NB_BLANK);
    } else {
        out = noteText;
        if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
        out += " ";
    }
    out += TrFmt(MSTR_NB_LINE_OF, std::to_string(lineNum), std::to_string(perPage));
    if (totalPages > 0 && pageNum > 0) {
        out += TrFmt(MSTR_NB_PAGE_OF, std::to_string(pageNum), std::to_string(totalPages));
    }
    return out;
}

// Shortest angular distance in 45-degree steps (0..4) between two 8-way compass direction strings
// ("north", "northeast", "east", "southeast", "south", "southwest", "west", "northwest").
// Returns -1 if either string is not a valid 8-way direction.
static inline int CompassDirStepDistance(const char* dirA, const char* dirB) {
    static const char* const kDirs[8] = {
        "north", "northeast", "east", "southeast",
        "south", "southwest", "west", "northwest"
    };
    auto findIdx = [&](const char* d) -> int {
        if (!d || !d[0]) return -1;
        for (int i = 0; i < 8; i++) {
            if (strcmp(d, kDirs[i]) == 0) return i;
        }
        return -1;
    };
    int a = findIdx(dirA);
    int b = findIdx(dirB);
    if (a < 0 || b < 0) return -1;
    int diff = (a >= b) ? (a - b) : (b - a);
    return (diff <= 4) ? diff : (8 - diff);
}

// ============================================================
// Options menu value formatting & enum lookup helpers
// Verified from obj_menu_Draw_64 and obj_menu_Step_0 in SiralimUltimate.exe.
// ============================================================

struct OptionChoiceKey {
    const char* lczKey;
    const char* fallback;
};

// Normalize all-caps English "ON"/"OFF" from ui.csv into title-case "On"/"Off"
// so screen readers never spell out "O N"; preserves all other strings/languages.
static inline std::string NormalizeOptionLabel(const std::string& s) {
    if (s == "ON")  return "On";
    if (s == "OFF") return "Off";
    return s;
}

// Format a 2-state option toggle. `inverted` is true for globals where 0 means ON
// and 1 means OFF (Audio: bgaudio "Mute In Background", Controls: disable_gamepads "Gamepad Support").
static inline std::string FormatOptionOnOff(
    double val,
    bool inverted,
    const std::string& onLabel = "",
    const std::string& offLabel = "")
{
    bool isOn = inverted ? (val == 0.0) : (val != 0.0);
    if (isOn)  return NormalizeOptionLabel(onLabel.empty()  ? std::string(Tr(MSTR_WORD_ON))  : onLabel);
    return NormalizeOptionLabel(offLabel.empty() ? std::string(Tr(MSTR_WORD_OFF)) : offLabel);
}

// Format a percentage option value.
// - isFraction == false: stored 0..100 (music, sound, sound_battle) -> "80%"
// - isFraction == true : stored 0.0..2.0 (touchopacity_new, touchscale_new) -> "100%"
static inline std::string FormatOptionPercent(double val, bool isFraction) {
    double scaled = isFraction ? (val * 100.0) : val;
    long long pct = (scaled >= 0.0) ? (long long)(scaled + 0.5) : (long long)(scaled - 0.5);
    if (pct < 0) pct = 0;
    return std::to_string(pct) + "%";
}

// Format Display -> Zoom (global.zoom) as "<val>x" (e.g. "2x", "1.5x").
static inline std::string FormatOptionZoom(double val) {
    if (val <= 0.0) return std::string();
    long long whole = (long long)(val + 0.5);
    if (val - (double)whole > -1e-6 && val - (double)whole < 1e-6) {
        return std::to_string(whole) + "x";
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2g", val);
    return std::string(buf) + "x";
}

// Format Gameplay -> Game Difficulty (global.difficultylevel, 1..9).
static inline std::string FormatOptionDifficulty(double val) {
    long long lvl = (val >= 0.0) ? (long long)(val + 0.5) : (long long)(val - 0.5);
    if (lvl < 0) lvl = 0;
    return std::to_string(lvl);
}

// Display -> Colorblind/Effects (global.screeneffect, 0..11).
static inline OptionChoiceKey OptionScreenEffectKey(int val) {
    static const OptionChoiceKey kTable[12] = {
        { "L_OPT_NOEFFECTS",     "No Effects"      },
        { "L_COLORBLIND_0",      "Protanopia"      },
        { "L_COLORBLIND_1",      "Deuteranopia"    },
        { "L_COLORBLIND_2",      "Tritanopia"      },
        { "L_SCREEN_PIXELIZE",   "Super Retro"     },
        { "L_SCREEN_DITHERING1", "Dithering"       },
        { "L_SCREEN_DITHERING2", "Dithering 2"     },
        { "L_SCREEN_SCANLINES",  "Scanlines"       },
        { "L_SCREEN_NOISEGRAIN", "Noise Grain"     },
        { "L_SCREEN_NESFADE",    "Retro Fade"      },
        { "L_SCREEN_INVERT1",    "Inversion OW"    },
        { "L_SCREEN_INVERT2",    "Inversion OW/UI" },
    };
    if (val >= 0 && val < 12) return kTable[val];
    return { "", "" };
}

// Audio -> Chiptune Music (global.chiptune_mode: 0=Random, 1=Always, else=Never).
static inline OptionChoiceKey OptionChiptuneKey(int val) {
    if (val == 0) return { "L_OPT_RANDOM", "Random" };
    if (val == 1) return { "L_OPT_ALWAYS", "Always" };
    return { "L_OPT_NEVER", "Never" };
}

// Battle Text -> all 12 text_* globals (0=All, 1=Nothing, 2=Allies, 3=Enemies).
static inline OptionChoiceKey OptionBattleTextKey(int val) {
    switch (val) {
        case 0:  return { "L_MENU_OPTION_ALL",     "All"     };
        case 1:  return { "L_MENU_OPTION_NONE",    "Nothing" };
        case 2:  return { "L_MENU_OPTION_ALLIES",  "Allies"  };
        case 3:  return { "L_MENU_OPTION_ENEMIES", "Enemies" };
        default: return { "", "" };
    }
}

// Gameplay -> Turbo Mode (global.turbomode: 0=Off, 1=Turbo, 2=Ultra).
static inline OptionChoiceKey OptionTurboModeKey(int val) {
    switch (val) {
        case 0:  return { "L_MENU_OPTION_OFF",   "Off"   };
        case 1:  return { "L_MENU_OPTION_TURBO", "Turbo" };
        case 2:  return { "L_MENU_OPTION_ULTRA", "Ultra" };
        default: return { "", "" };
    }
}

// Gameplay -> Loot Display Filter (global.lootfilter: 0=Nothing, 1=Normal, 2=Strict).
static inline OptionChoiceKey OptionLootFilterKey(int val) {
    switch (val) {
        case 0:  return { "L_MENU_OPTION_NONE",   "Nothing" };
        case 1:  return { "L_MENU_OPTION_NORMAL", "Normal"  };
        case 2:  return { "L_MENU_OPTION_STRICT", "Strict"  };
        default: return { "", "" };
    }
}

// Controls (Mobile) -> Touch Control Color (global.touchcolor: 0=Light, else=Dark).
static inline OptionChoiceKey OptionTouchColorKey(int val) {
    if (val == 0) return { "L_MENU_OPTION_LIGHT", "Light" };
    return { "L_MENU_OPTION_DARK", "Dark" };
}

// Controls (Mobile) -> Directional Pad (global.dpadmode: 0=Nowhere, 1=Everywhere, 2=Only Menus).
static inline OptionChoiceKey OptionDpadModeKey(int val) {
    switch (val) {
        case 0:  return { "L_MENU_OPTION_NOWHERE",    "Nowhere"    };
        case 1:  return { "L_MENU_OPTION_EVERYWHERE", "Everywhere" };
        case 2:  return { "L_MENU_OPTION_ONLYMENUS",  "Only Menus" };
        default: return { "", "" };
    }
}

// Convert the raw string returned by gml_Script_scr_Key(vk) (e.g. "[key_e]", "[key_enter]",
// "[key_down_arrow]", "Space", "F1") into clean speech-ready text.
static inline std::string FormatScrKeyString(const std::string& raw) {
    if (raw.empty()) return std::string();
    // Trim surrounding whitespace
    size_t start = 0;
    while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r' || raw[start] == '\n')) start++;
    size_t end = raw.size();
    while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r' || raw[end - 1] == '\n')) end--;
    std::string s = raw.substr(start, end - start);
    if (s.empty()) return std::string();

    if (s.size() > 6 && s.compare(0, 5, "[key_") == 0 && s.back() == ']') {
        std::string inner = s.substr(5, s.size() - 6);
        if (inner.size() == 1) {
            char c = inner[0];
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            return std::string(1, c);
        }
        if (inner == "enter")      return Tr(MSTR_KEY_ENTER);
        if (inner == "ctrl")       return Tr(MSTR_KEY_CTRL);
        if (inner == "alt")        return Tr(MSTR_KEY_ALT);
        if (inner == "left")       return Tr(MSTR_KEY_LEFT);
        if (inner == "up")         return Tr(MSTR_KEY_UP);
        if (inner == "right")      return Tr(MSTR_KEY_RIGHT);
        if (inner == "down_arrow") return Tr(MSTR_KEY_DOWN);
        if (inner == "down")       return Tr(MSTR_KEY_DOWN);
        if (inner == "plus")       return Tr(MSTR_KEY_PLUS);
        if (inner == "minus")      return Tr(MSTR_KEY_MINUS);
        if (inner == "backslash")  return Tr(MSTR_KEY_BACKSLASH);
        if (inner == "sqbracketL") return Tr(MSTR_KEY_LBRACKET);
        if (inner == "sqbracketR") return Tr(MSTR_KEY_RBRACKET);
        if (inner == "comma")      return Tr(MSTR_KEY_COMMA);
        if (inner == "apos_tilde") return Tr(MSTR_KEY_TILDE);
        return inner;
    }
    return s;
}

// Lookup the exact description lcz key + English fallback for any Options submenu item
// (verified from obj_menu_Draw_64.asm L101530..L122110).
static inline OptionChoiceKey OptionDescKey(int menuState, int slotIdx, int count) {
    switch (menuState) {
        case 16: { // Options - Display (5 slots)
            switch (slotIdx) {
                case 1: return { "L_MENU_DESC_ZOOM",
                    "This option allows you to adjust how zoomed in the game is on your character. Note that some zoom options might not look good on all devices, and may cause graphical artifacts." };
                case 2: return { "L_MENU_DESC_SMOOTHFONT",
                    "This option changes the game's font to a smoother, non-pixelated version. This option only matters when your language is set to \"English\"." };
                case 3: return { "L_MENU_DESC_LANGUAGE",
                    "Press {KEYE} to view the Language Selection menu." };
                case 4: return { "L_OPT_DESC_WEATHER",
                    "This option allows you to disable weather effects. Does not apply to your castle." };
                case 5: return { "L_OPT_SCREENEFFECT_DESC",
                    "This option allows you to toggle between several different screen effects. Most of them are just for fun, but options are available for colorblind players as well." };
                default: return { "", "" };
            }
        }
        case 17: { // Options - Audio (8 slots)
            switch (slotIdx) {
                case 1: return { "L_MENU_DESC_MUSICVOLUME",
                    "This option allows you to adjust the volume of music in the game." };
                case 2: return { "L_MENU_DESC_SOUNDVOLUME",
                    "This option allows you to adjust the volume of sound effects in the game, excluding the sound effects played in battle." };
                case 3: return { "L_MENU_DESC_BATTLESOUNDVOLUME",
                    "This option allows you to adjust the volume of sound effects in battle." };
                case 4: return { "L_MENU_DESC_BATTLEMUSIC",
                    "This option allows you to determine whether battle music is played in realms. When this option is set to \"OFF\", the normal realm music will continue to play in battle." };
                case 5: return { "L_OPT_CHIPTUNE_DESC",
                    "This option allows you to choose when chiptune variants of certain songs play instead of their standard versions." };
                case 6: return { "L_MENU_DESC_GUISOUNDS",
                    "This option allows you to disable sound effects when scrolling, confirming, or cancelling game menu selections." };
                case 7: return { "L_OPT_CASTINGSFX_DESC",
                    "This option allows you to disable the sound effect that is played when a creature casts a spell." };
                case 8: return { "L_MENU_DESC_BACKGROUNDAUDIO",
                    "This option allows you to disable all audio when the game window loses focus." };
                default: return { "", "" };
            }
        }
        case 27: { // Options - Battle Text (12 slots)
            static const OptionChoiceKey kBTextDesc[12] = {
                { "L_MENU_DESC_BTEXT_BUFFS",
                  "This option allows you to choose if floating battle text related to buffs is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_DAMAGE",
                  "This option allows you to choose if floating battle text related to damage is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_DEBUFFS",
                  "This option allows you to choose if floating battle text related to debuffs is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_SPELLGEMS",
                  "This option allows you to choose if floating battle text related to Spell Gems is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_HEALING",
                  "This option allows you to choose if floating battle text related to healing is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_MINIONS",
                  "This option allows you to choose if floating battle text related to minions is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_MISC",
                  "This option allows you to choose if floating battle text related to everything that doesn't fit in the other categories is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_OHKO",
                  "This option allows you to choose if floating battle text related to instant kills is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_RESURRECTION",
                  "This option allows you to choose if floating battle text related to resurrection is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_GAINSTATS",
                  "This option allows you to choose if floating battle text related to creatures gaining stats is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_LOSESTATS",
                  "This option allows you to choose if floating battle text related to creatures losing stats is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
                { "L_MENU_DESC_BTEXT_TRAITS",
                  "This option allows you to choose if floating battle text related to creatures gaining traits is displayed for enemies only, allies only, both, or neither. This option is ignored in the Arena." },
            };
            if (slotIdx >= 1 && slotIdx <= 12) return kBTextDesc[slotIdx - 1];
            return { "", "" };
        }
        case 18: { // Options - Gameplay (16 slots)
            switch (slotIdx) {
                case 1: return { "L_MENU_DESC_GODFAVORHUD",
                    "This option displays the amount of favor you have with the god of the current realm you're in." };
                case 2: return { "L_MENU_DESC_TURBOMODE",
                    "This mode allows you to hold down {KEYE} or {KEYQ} to quickly make selections and shorten animations and other effects in battle. If you enable Ultra Turbo Mode, you will no longer need to hold down a key to skip animations and battle text." };
                case 3: return { "L_MENU_DESC_MACRODEBUGGING",
                    "While this option is enabled, your macros will print additional information to the battle log when they're used in battle. This information can be used to help you figure out why your macros might not be working as expected." };
                case 4: return { "L_MENU_DESC_MOVEMENTSPEED",
                    "This option allows you to double your character's movement speed in the overworld. Warning: this is not the intended way to play the game as it may feel unwieldy for some players. It is recommended that you leave this option disabled." };
                case 5: return { "L_MENU_DESC_MOVEMENTSOUND",
                    "This option allows you to turn on sound effects for your party's movement. This option is meant to assist people who are visually impaired." };
                case 6: return { "L_MENU_DESC_HIDENOTIFICATIONS",
                    "This option allows you to hide notification reminders on the HUD." };
                case 7: return { "L_MENU_DESC_HIDEKNOWLEDGE",
                    "This option allows you to disable Knowledge notification popups." };
                case 8: return { "L_MENU_DESC_HIDESUMMON",
                    "This option allows you to disable Summon notification popups." };
                case 9: return { "L_MENU_DESC_FUSIONCOLORS",
                    "This option allows you to disable the recolorization associated with fused enemy creatures. When palettes are disabled, an icon will appear next to each fused enemy to inform you that it is fused." };
                case 10: return { "L_MENU_DESC_LOOTFILTER",
                    "This option allows you to determine which items are displayed in the loot window in Realms. Most players should keep this set to \"Nothing\". \"Nothing\" means that all items will be shown. \"Normal\" means that only rare items will be shown. \"Strict\" means that only Nether Stones, Skins, Inscriptions, and Cards will be shown. All items that are filtered out will instead be displayed via floating text on the left side of the screen when you pick them up." };
                case 11: return { "L_MENU_DESC_BATTLEANIMATIONS",
                    "This option allows you to disable attack and spell animations in battle." };
                case 12: return { "L_MENU_DESC_EYECANDY",
                    "This option always displays attack and spell animations, along with floating battle text, but desynchronizes these effects from the rest of the battle. This ensures that battles progress without delay, while still giving you the visual satisfaction of watching your creatures annihilate foes. This is purely a cosmetic change and does not impact gameplay in any way." };
                case 13: return { "L_MENU_DESC_FLOATINGTEXTBATTLE",
                    "This option allows you to disable any floating battle text that contains a value of zero, such as 0 damage, 0 healing, etc." };
                case 14: return { "L_MENU_DESC_AUTOINTERACT",
                    "This option allows you to automatically interact with certain objects in Realms such as resource nodes and destructible objects." };
                case 15: return { "L_MENU_DESC_FLOATINGTEXTOVERWORLD",
                    "This option allows you to disable floating overworld text." };
                case 16: return { "L_MENU_DESC_DIFFICULTY",
                    "This option allows you to increase the levels of enemies found in Realms. This does not increase the rewards you receive, and is intended only for players who wish to make the game more challenging. At your highest Realm Depth {1}, enemies at this difficulty rate will be level {2}." };
                default: return { "", "" };
            }
        }
        case 19: { // Options - Controls
            if (count <= 12) { // PC (9 slots)
                if (slotIdx >= 1 && slotIdx <= 7) {
                    return { "L_MENU_DESC_REBIND",
                        "Press {KEYE} to rebind this function to a different keyboard key." };
                }
                if (slotIdx == 8) {
                    return { "L_HK_MENU_DESC",
                        "Press {KEYE} to view the Hotkey Menu where you can set and change shortcuts to access in-game features, such as the Character menu." };
                }
                if (slotIdx == 9) {
                    return { "L_MENU_DESC_DISABLE_GAMEPADS",
                        "This option allows you to completely disable gamepad support." };
                }
                return { "", "" };
            } else { // Mobile (21 slots)
                if (slotIdx == 1) return { "L_MENU_DESC_HIDETOUCHCONTROLS",
                    "This option allows you to hide the touch controls. This is useful if you plan to play the game using only a gamepad." };
                if (slotIdx == 2) return { "L_MENU_DESC_TOUCHCONTROLTRANSPARENCY",
                    "This option allows you to determine how transparent the touch controls appear." };
                if (slotIdx == 3) return { "L_MENU_DESC_TOUCHCONTROLSIZE",
                    "This option allows you to increase or decrease the size of the touch controls." };
                if (slotIdx == 4) return { "L_MENU_DESC_TOUCHCONTROLCOLOR",
                    "This option allows you to specify your preferred touch control color - either light or dark. Note that in some Realms, this option will be ignored for the sake of visibility." };
                if (slotIdx >= 5 && slotIdx <= 8) return { "L_MENU_DESC_JOYSTICK",
                    "This option allows you to move the Joystick and Directional Pad to suit your needs." };
                if (slotIdx >= 9 && slotIdx <= 12) return { "L_MENU_DESC_MOVEABUTTON",
                    "This option allows you to move the A Button to suit your needs." };
                if (slotIdx >= 13 && slotIdx <= 16) return { "L_MENU_DESC_MOVEBBUTTON",
                    "This option allows you to move the B Button to suit your needs." };
                if (slotIdx >= 17 && slotIdx <= 20) return { "L_MENU_DESC_MOVECBUTTON",
                    "This option allows you to move the C Button to suit your needs." };
                if (slotIdx == 21) return { "L_MENU_DESC_JOYSTICK_CONTEXT",
                    "Sometimes, you might prefer a 4-way directional pad over the game's traditional joystick for better accuracy. This option allows you to specify when a directional pad should be used in place of a joystick." };
                return { "", "" };
            }
        }
        default:
            return { "", "" };
    }
}

// Replace {1} (deepest floor) and {2} (enemy level) in L_MENU_DESC_DIFFICULTY.
static inline std::string FormatDifficultyDesc(const std::string& rawDesc, int deepestFloor, int enemyLevel) {
    if (rawDesc.empty()) return std::string();
    std::string out = rawDesc;
    std::string s1 = std::to_string(deepestFloor > 0 ? deepestFloor : 1);
    std::string s2 = (enemyLevel > 0) ? std::to_string(enemyLevel) : "?";
    size_t p1 = out.find("{1}");
    if (p1 != std::string::npos) out.replace(p1, 3, s1);
    size_t p2 = out.find("{2}");
    if (p2 != std::string::npos) out.replace(p2, 3, s2);
    return out;
}

// ============================================================
// Advanced New Game Options (obj_advancedoptions) helpers
// Verified from obj_advancedoptions_Create_0 and Draw_64 in SiralimUltimate.exe.
// ============================================================

// Map 1-based slot index (1..8) in obj_advancedoptions to its global.mode[idx] index.
// Note: NOT sequential! Verified from obj_advancedoptions_Draw_64.asm.
static inline int AdvOptionModeIndex(int slotIdx) {
    switch (slotIdx) {
        case 1: return 4; // Skip Story Mode
        case 2: return 0; // Difficulty
        case 3: return 3; // Calm Mode
        case 4: return 6; // Royal Mode
        case 5: return 1; // Ironman Mode
        case 6: return 5; // Random Creatures
        case 7: return 7; // Random Start
        case 8: return 2; // Sandbox Mode
        default: return -1;
    }
}

// Format Difficulty choice in obj_advancedoptions (global.mode[0]: 0=Relaxed, 1=Normal, else=Ruthless).
static inline OptionChoiceKey AdvOptionDifficultyKey(int val) {
    if (val == 0) return { "L_DIFF_RELAXED",  "Relaxed"  };
    if (val == 1) return { "L_DIFF_NORMAL",   "Normal"   };
    return               { "L_DIFF_RUTHLESS", "Ruthless" };
}

struct AdvOptionDescEntry {
    const char* lczKey;
    const char* fallback;
    bool        hasAchievementWarning;
};

static inline AdvOptionDescEntry AdvOptionDescInfo(int slotIdx) {
    switch (slotIdx) {
        case 1: return { "L_MODE_SKIP_STORY_DESC",
            "This option allows you to skip the game's story and most of its tutorials. This mode is absolutely not recommended for new players - you will be very overwhelmed and have no idea what to do!",
            true };
        case 2: return { "L_MODE_DIFFICULTY_DESC",
            "This option allows you to adjust the game's difficulty. \"Ruthless\" significantly increases the difficulty of enemies and makes it more difficult to acquire resources, experience points, items, and more. \"Relaxed\" is the exact opposite.",
            false };
        case 3: return { "L_MODE_CALM_DESC",
            "Enabling this option significantly reduces the maximum number of actions that can be taken in battle, such as attacking, casting, resurrecting, and so on.",
            false };
        case 4: return { "L_MODE_ROYAL_DESC",
            "This option allows you to start the game using the Royal specialization. You can obtain Anointments by defeating story bosses or finding them as loot.",
            false };
        case 5: return { "L_MODE_IRONMAN_DESC",
            "This option makes it so you can only visit each Realm Depth once. In addition, if your party is wiped out, you will never be able to use the Teleportation Shrine again (in other words, it's game over). Enabling this mode automatically enables Skip Story Mode, so make sure you read about that mode before proceeding.",
            false };
        case 6: return { "L_MODE_RANDOMIZER_DESC",
            "This option randomizes the creatures found in realms.",
            false };
        case 7: return { "L_MODE_RANDOM_CREATURE_DESC",
            "This option allows you to start the game with random creatures and a random starting spell.",
            false };
        case 8: return { "L_MODE_SANDBOX_DESC",
            "This option allows you to start the game with almost everything unlocked, as well as some cheats enabled. This mode is ideal for testing purposes. Enabling this mode automatically enables Skip Story Mode, so make sure you read about that mode before proceeding.",
            true };
        default: return { "", "", false };
    }
}

// ============================================================
// Battle Rewards / Victory Screen (obj_victoryscreen) formatting helpers
// Verified from obj_victoryscreen_Create_0, Draw_64, KeyPress_69 in SiralimUltimate.exe.
// ============================================================

struct VictoryResourceGain {
    std::string name;
    std::string gain;
    std::string total;
};

struct VictoryCreatureInfo {
    std::string name;
    int         startLvl = 0;
    int         curLvl   = 0;
    std::string expGain;
    std::string xpIntoLvl;
    std::string xpForLvl;
};

// Normalize a numeric string from a real or big-number string (strips trailing ".00",
// rounds fractional floats cleanly, preserves arbitrarily large integer strings).
static inline std::string FormatRewardNumber(const std::string& raw) {
    if (raw.empty()) return "0";
    size_t s = 0;
    while (s < raw.size() && (raw[s] == ' ' || raw[s] == '\t')) s++;
    size_t e = raw.size();
    while (e > s && (raw[e - 1] == ' ' || raw[e - 1] == '\t')) e--;
    if (s >= e) return "0";
    std::string t = raw.substr(s, e - s);
    if (t[0] == '-') return "0";
    // Pure integer string (may be huge big-number): strip leading zeros
    bool allDigits = true;
    for (char c : t) {
        if (c < '0' || c > '9') { allDigits = false; break; }
    }
    if (allDigits) {
        size_t nz = 0;
        while (nz + 1 < t.size() && t[nz] == '0') nz++;
        return t.substr(nz);
    }
    // Decimal/scientific string: parse as double and round to nearest integer
    double d = atof(t.c_str());
    if (d <= 0.0) return "0";
    if (d < 9e15) {
        return std::to_string((long long)(d + 0.5));
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.0f", d);
    return std::string(buf);
}

static inline bool IsNonZeroReward(const std::string& numStr) {
    for (char c : numStr) {
        if (c >= '1' && c <= '9') return true;
    }
    return false;
}

// Compare two non-negative integer strings numerically (<0 if a<b, 0 if a==b, >0 if a>b).
static inline int CompareRewardNumberStr(const std::string& a, const std::string& b) {
    std::string na = FormatRewardNumber(a);
    std::string nb = FormatRewardNumber(b);
    if (na.size() != nb.size()) return (na.size() < nb.size()) ? -1 : 1;
    return na.compare(nb);
}

// Format the spoken summary on Victory screen open (or when reviewing Row 1).
static inline std::string FormatVictorySummary(
    const std::vector<VictoryCreatureInfo>& crits,
    const std::vector<VictoryResourceGain>& res,
    bool applied)
{
    std::string out = applied ? Tr(MSTR_VIC_APPLIED) : Tr(MSTR_VIC_VICTORY);

    if (applied) {
        std::string lvlups;
        for (const auto& c : crits) {
            if (c.curLvl > c.startLvl && c.startLvl > 0) {
                if (!lvlups.empty()) lvlups += ", ";
                lvlups += TrFmt(MSTR_VIC_REACHED_LVL, c.name, std::to_string(c.curLvl));
            }
        }
        if (!lvlups.empty()) {
            out += " " + TrFmt(MSTR_VIC_LEVEL_UP, lvlups);
        }
    }

    // Experience summary across active party creatures
    std::string minXp, maxXp;
    int xpCount = 0;
    for (const auto& c : crits) {
        std::string xp = FormatRewardNumber(c.expGain);
        if (!IsNonZeroReward(xp)) continue;
        if (xpCount == 0) {
            minXp = maxXp = xp;
        } else {
            if (CompareRewardNumberStr(xp, minXp) < 0) minXp = xp;
            if (CompareRewardNumberStr(xp, maxXp) > 0) maxXp = xp;
        }
        xpCount++;
    }
    if (xpCount == 1) {
        out += " " + TrFmt(MSTR_VIC_EXP_ONE, minXp);
    } else if (xpCount > 1) {
        if (minXp == maxXp) {
            out += " " + TrFmt(MSTR_VIC_EXP_EACH, minXp);
        } else {
            out += " " + TrFmt(MSTR_VIC_EXP_RANGE, minXp, maxXp);
        }
    }

    // Resource gains summary (non-zero only)
    std::string resList;
    for (const auto& r : res) {
        std::string g = FormatRewardNumber(r.gain);
        if (!IsNonZeroReward(g)) continue;
        if (!resList.empty()) resList += ", ";
        resList += r.name + " +" + g;
    }
    if (!resList.empty()) {
        out += " " + TrFmt(MSTR_VIC_RESOURCES, resList);
    }

    out += " ";
    out += applied ? Tr(MSTR_VIC_PRESS_E) : Tr(MSTR_VIC_PRESS_E_REV);
    return out;
}

// Format a single creature's row on the Victory screen.
static inline std::string FormatVictoryCreatureRow(const VictoryCreatureInfo& c) {
    std::string out = c.name.empty() ? std::string(Tr(MSTR_WORD_CREATURE)) : c.name;
    out += ": " + std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(c.curLvl > 0 ? c.curLvl : 1);
    if (c.curLvl > c.startLvl && c.startLvl > 0) {
        out += TrFmt(MSTR_VIC_LEVELED_FROM, std::to_string(c.startLvl));
    }
    std::string xp = FormatRewardNumber(c.expGain);
    if (IsNonZeroReward(xp)) {
        out += TrFmt(MSTR_VIC_PLUS_EXP, xp);
    }
    if (!c.xpForLvl.empty() && IsNonZeroReward(c.xpForLvl)) {
        std::string into = FormatRewardNumber(c.xpIntoLvl);
        std::string need = FormatRewardNumber(c.xpForLvl);
        out += TrFmt(MSTR_VIC_TO_NEXT_LVL, into, need);
    }
    return out;
}

// Format a single resource row on the Victory screen.
static inline std::string FormatVictoryResourceRow(const VictoryResourceGain& r) {
    std::string nm = r.name.empty() ? std::string(Tr(MSTR_VIC_RES_FB)) : r.name;
    std::string g = FormatRewardNumber(r.gain);
    std::string t = FormatRewardNumber(r.total);
    if (IsNonZeroReward(g)) {
        return TrFmt(MSTR_VIC_RES_GAIN_TOT, nm, g, t);
    }
    return TrFmt(MSTR_VIC_RES_TOT, nm, t);
}

// Format the one-shot alert spoken when rewards finish applying (fillticks >= 75).
static inline std::string FormatVictoryLevelUpAlert(const std::vector<VictoryCreatureInfo>& crits) {
    std::string lvlups;
    for (const auto& c : crits) {
        if (c.curLvl > c.startLvl && c.startLvl > 0) {
            if (!lvlups.empty()) lvlups += ", ";
            lvlups += TrFmt(MSTR_VIC_REACHED_LVL, c.name, std::to_string(c.curLvl));
        }
    }
    if (!lvlups.empty()) {
        return TrFmt(MSTR_VIC_LEVEL_UP_ALERT, lvlups);
    }
    return Tr(MSTR_VIC_APPLIED_CONT);
}

// ============================================================
// Title Menu (`obj_titlemenu`) & Credits (`obj_credits`) helpers
// Verified from obj_titlemenu_Create_0/Draw_64/KeyPress_87/69 and
// obj_credits_Create_0/Draw_64/KeyPress_69/81 in SiralimUltimate.exe.
// ============================================================

struct TitleMenuStateInfo {
    const char* selVar;
    const char* textVar;
    const char* promptLczKey;
    const char* promptFallback;
    bool        isSaveSlotList;
    bool        isDigitEditor;
};

static inline TitleMenuStateInfo GetTitleMenuStateInfo(int state) {
    switch (state) {
        case 0:
            return { "menuSelected", "menuText", "", "Title Menu", false, false };
        case 1:
            return { "menuSelected2", "menuText2", "L_TITLEMENU_OVERWRITE",
                "Are you sure you wish to overwrite this save slot and start a new game? This action cannot be undone.",
                false, false };
        case 3:
            return { "menuSelected3", "menuText3", "L_TITLEMENU_CHOOSE_SLOT",
                "Select a save slot to use for your new game file.",
                true, false };
        case 4:
            return { "menuSelected4", "menuText4", "", "", false, false };
        case 5:
            return { "menuSelected5", "menuText5", "", "", false, false };
        case 6:
            return { "menuSelected3", "menuText3", "L_TITLEMENU_CHOOSE_SLOT2",
                "Select a save slot to continue.",
                true, false };
        case 7:
            return { "menuSelected6", "menuText6", "", "", false, false };
        case 8:
            return { "menuSelected7", "menuText7", "", "", false, false };
        case 9:
            return { "mainSelected", "mainText", "", "", false, false };
        case 10:
            return { "menuSelected8", "menuText8", "", "Cloud Storage", false, false };
        case 13:
            return { "digitSelected", "digits", "", "Edit Cloud ID", false, true };
        case 14:
        case 16:
        case 22:
            return { "menuSelected3", "menuText3", "", "Select a save slot.", true, false };
        case 19:
        case 23:
            return { "menuSelectedCloudImport", "menuTextCloudImport", "", "Select a cloud save slot.", true, false };
        case 20:
        case 24:
            return { "menuSelected2", "menuText2", "", "", false, false };
        default:
            // Info / wait states (2, 11, 12, 17, 18, 21, 25, 26, 27, 28)
            return { "", "", "", "", false, false };
    }
}

// Format a save-slot entry in obj_titlemenu (`menuText3` / `menuTextCloudImport`).
// Prepends localized "Slot N: " unless the entry already starts with "Slot " or the localized prefix.
static inline std::string FormatTitleSaveSlotLabel(int slotNum, const std::string& rawSlotText) {
    size_t s = 0;
    while (s < rawSlotText.size() && (rawSlotText[s] == ' ' || rawSlotText[s] == '\t')) s++;
    size_t e = rawSlotText.size();
    while (e > s && (rawSlotText[e - 1] == ' ' || rawSlotText[e - 1] == '\t')) e--;
    std::string trimmed = (s < e) ? rawSlotText.substr(s, e - s) : std::string();
    std::string prefix = TrFmt(MSTR_SLOT_NUM, std::to_string(slotNum));
    if (trimmed.empty()) return prefix;
    if (trimmed.size() >= 5 &&
        (trimmed[0] == 'S' || trimmed[0] == 's') &&
        (trimmed[1] == 'L' || trimmed[1] == 'l') &&
        (trimmed[2] == 'O' || trimmed[2] == 'o') &&
        (trimmed[3] == 'T' || trimmed[3] == 't') &&
        trimmed[4] == ' ') {
        return trimmed;
    }
    if (trimmed.size() >= prefix.size() && trimmed.compare(0, prefix.size(), prefix) == 0) {
        return trimmed;
    }
    return prefix + ": " + trimmed;
}

struct CreditsLabels {
    std::string designerTitle;
    std::string graphicsTitle;
    std::string musicTitle;
    std::string loreTitle;
    std::string visitUs;
};

static inline std::string CreditsFallbackLabel(const std::string& val, const char* fallback) {
    return val.empty() ? std::string(fallback) : val;
}

// Build the 5 section lines for `obj_credits` (verified from obj_credits_Draw_64).
static inline std::vector<std::string> FormatCreditsSectionRows(const CreditsLabels& lbl) {
    std::string designer = CreditsFallbackLabel(lbl.designerTitle, "Designer/Programmer");
    std::string graphics = CreditsFallbackLabel(lbl.graphicsTitle, "Graphics");
    std::string music    = CreditsFallbackLabel(lbl.musicTitle,    "Music/SFX");
    std::string lore     = CreditsFallbackLabel(lbl.loreTitle,     "Creature Lore");
    std::string visit    = CreditsFallbackLabel(lbl.visitUs,       "Visit us at thylacinestudios.com!");

    std::vector<std::string> rows;
    rows.push_back(designer + ": Zack Bertok");
    rows.push_back(graphics + ": Nieve Frost, Oray Studios, Erin Maxson, JC Malapit, Rachel Briggs");
    rows.push_back(music    + ": Joshua Queen");
    rows.push_back(lore     + ": Mario Diaz de Cerio, Sergio Cardona Munoz");
    rows.push_back(visit);
    return rows;
}

// Build the full auto-announced summary spoken when `obj_credits` opens.
static inline std::string FormatCreditsSummary(const CreditsLabels& lbl) {
    auto rows = FormatCreditsSectionRows(lbl);
    std::string out = Tr(MSTR_CREDITS_TITLE);
    for (const auto& r : rows) {
        if (r.empty()) continue;
        out += " " + r;
        char last = r.back();
        if (last != '.' && last != '!' && last != '?') out += ".";
    }
    out += " " + std::string(Tr(MSTR_CREDITS_HINT));
    return out;
}

// ============================================================
// Startup Splash Screen (`obj_splashhelper`) formatting helpers
// Verified from obj_splashhelper_Draw_64 and KeyPress_69/81 in SiralimUltimate.exe.
// Displays L_INFO_CONTROLS (6 paragraphs separated by \n\n) and waits for E or Q.
// ============================================================

static inline const char* DefaultSplashControlsText() {
    return "Welcome to Siralim Ultimate!\\n\\n"
           "Controls:\\n"
           "Movement - WASD or Arrow Keys\\n"
           "Menu/Cancel - Q\\n"
           "Confirm Selection - E\\n"
           "Toggle Options - F\\n\\n"
           "You can change these keybinds after starting the game.\\n\\n"
           "Gamepads are also supported.\\n\\n"
           "Press E to continue.\\n\\n"
           "Join our community: discord.gg/thylacinestudios";
}

// Split a string into trimmed non-empty paragraphs on literal "\\n\\n" or real "\n\n".
static inline std::vector<std::string> SplitSplashParagraphs(const std::string& raw) {
    std::string norm;
    norm.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); i++) {
        if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == 'n') {
            norm.push_back('\n');
            i++;
        } else if (raw[i] == '\r') {
            continue;
        } else {
            norm.push_back(raw[i]);
        }
    }
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < norm.size()) {
        size_t sep = norm.find("\n\n", pos);
        std::string chunk = (sep == std::string::npos)
            ? norm.substr(pos)
            : norm.substr(pos, sep - pos);
        size_t s = 0;
        while (s < chunk.size() && (chunk[s] == ' ' || chunk[s] == '\t' || chunk[s] == '\n')) s++;
        size_t e = chunk.size();
        while (e > s && (chunk[e - 1] == ' ' || chunk[e - 1] == '\t' || chunk[e - 1] == '\n')) e--;
        if (s < e) {
            std::string p = chunk.substr(s, e - s);
            // Flatten single internal newlines into ", " unless preceded by punctuation
            std::string flat;
            flat.reserve(p.size() + 8);
            for (size_t k = 0; k < p.size(); k++) {
                if (p[k] == '\n') {
                    char prev = flat.empty() ? '\0' : flat.back();
                    if (prev == ':' || prev == '.' || prev == '!' || prev == '?' || prev == ',') {
                        flat += ' ';
                    } else if (prev != ' ' && prev != '\0') {
                        flat += ", ";
                    }
                } else {
                    flat.push_back(p[k]);
                }
            }
            if (!flat.empty()) out.push_back(flat);
        }
        if (sep == std::string::npos) break;
        pos = sep + 2;
    }
    return out;
}

// Concise ready prompt spoken as soon as loading finishes and obj_splashhelper appears.
// Extracts the localized welcome line (paras[0]) and "Press E to continue." (paras[n-2]).
static inline std::string FormatSplashReadySummary(const std::string& rawLcz) {
    std::string src = rawLcz.empty() ? std::string(DefaultSplashControlsText()) : rawLcz;
    auto paras = SplitSplashParagraphs(src);
    if (paras.empty()) {
        return std::string(Tr(MSTR_SPLASH_COMPLETE)) + " " + std::string(Tr(MSTR_VIC_PRESS_E));
    }
    if (paras.size() == 1) {
        std::string out = std::string(Tr(MSTR_SPLASH_COMPLETE)) + " " + paras[0];
        char last = out.back();
        if (last != '.' && last != '!' && last != '?') out += ".";
        return out;
    }
    std::string welcome = paras[0];
    std::string press   = paras[paras.size() - 2];
    std::string out = std::string(Tr(MSTR_SPLASH_COMPLETE)) + " " + welcome;
    if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
    out += " " + press;
    if (out.back() != '.' && out.back() != '!' && out.back() != '?') out += ".";
    out += " " + std::string(Tr(MSTR_SPLASH_READ_CTRL));
    return out;
}

// Full splash screen text (Row 2 when the user presses Down on obj_splashhelper).
static inline std::string FormatSplashFullControls(const std::string& rawLcz) {
    std::string src = rawLcz.empty() ? std::string(DefaultSplashControlsText()) : rawLcz;
    auto paras = SplitSplashParagraphs(src);
    std::string out;
    for (const auto& p : paras) {
        if (!out.empty()) out += " ";
        out += p;
        char last = out.back();
        if (last != '.' && last != '!' && last != '?') out += ".";
    }
    return out;
}

// ============================================================
// Batch 1: Gate of the Gods, Fame Screen, & Gambling Dwarf Minigames
// Verified from obj_gatemenu, obj_famescreen, obj_keno, obj_boardgame,
// obj_scratchcard, and obj_slotparent in SiralimUltimate.exe.
// ============================================================

static inline std::string FormatGateGodHeader(int keysCount) {
    return TrFmt(MSTR_GATE_HDR, Tr(MSTR_WORD_GATE_OF_GODS), std::to_string(keysCount));
}

static inline std::string FormatGateGodEntry(
    const std::string& godName,
    const std::string& traitDesc,
    int page,
    int totalPages,
    bool includePage)
{
    std::string out;
    if (includePage && totalPages > 1) {
        out += TrPageOf(page, totalPages) + ". ";
    }
    out += godName.empty() ? std::string(Tr(MSTR_GOD_FB)) : godName;
    if (!traitDesc.empty()) {
        out += ". " + traitDesc;
    }
    return out;
}

static inline std::string FormatGateDifficultyHeader(const std::string& godName, int maxDiff) {
    std::string forGod = godName.empty() ? std::string() : TrFmt(MSTR_FOR_NAME, godName);
    return TrFmt(MSTR_GATE_DIFF_HDR, forGod, std::to_string(maxDiff > 0 ? maxDiff : 1));
}

static inline std::string FormatGateDifficultyDigit(int difficulty, int enemyLevel, int digitPos, int digitVal) {
    std::string elvl = (enemyLevel > 0) ? TrFmt(MSTR_COMMA_ENEMY_LVL, std::to_string(enemyLevel)) : std::string();
    return TrFmt(MSTR_GATE_DIFF_DIGIT,
        std::to_string(difficulty), elvl, std::to_string(digitPos), std::to_string(digitVal));
}

static inline std::string FormatFameSummary(int curRank, const std::string& earnedFame, bool applied, bool rankGained) {
    std::string earned = FormatRewardNumber(earnedFame);
    if (!applied) {
        return TrFmt(MSTR_FAME_BEFORE, std::to_string(curRank), earned);
    }
    if (rankGained) {
        return TrFmt(MSTR_FAME_RANK_UP, std::to_string(curRank));
    }
    return TrFmt(MSTR_FAME_APPLIED, std::to_string(curRank));
}

static inline std::string FormatKenoCell(
    int row, int col, const std::string& creatureName, bool selected, bool isWinning, int choicesLeft)
{
    std::string out = creatureName.empty() ? std::string(Tr(MSTR_WORD_CREATURE)) : creatureName;
    out += ", " + TrFmt(MSTR_ROW_COL, std::to_string(row), std::to_string(col));
    if (selected) out += Tr(MSTR_KENO_SELECTED);
    if (isWinning) out += Tr(MSTR_KENO_WINNING);
    if (choicesLeft > 0) {
        out += (choicesLeft == 1)
            ? std::string(Tr(MSTR_CHOICES_REM_1))
            : TrFmt(MSTR_CHOICES_REM_N, std::to_string(choicesLeft));
    }
    return out;
}

static inline std::string FormatKenoResult(int matches, long long notorietyWin, int chests) {
    std::string out = (matches == 1)
        ? std::string(Tr(MSTR_KENO_DONE_1))
        : TrFmt(MSTR_KENO_DONE_N, std::to_string(matches));
    if (notorietyWin > 0 || chests > 0) {
        std::string chestStr = (chests == 1)
            ? std::string(Tr(MSTR_CHEST_ONE))
            : TrFmt(MSTR_CHEST_MANY, std::to_string(chests));
        if (notorietyWin > 0 && chests > 0) {
            out += TrFmt(MSTR_KENO_WON_BOTH, std::to_string(notorietyWin), Tr(MSTR_RES_NOTORIETY), chestStr);
        } else if (notorietyWin > 0) {
            out += TrFmt(MSTR_KENO_WON_ONE, std::to_string(notorietyWin) + " " + std::string(Tr(MSTR_RES_NOTORIETY)));
        } else {
            out += TrFmt(MSTR_KENO_WON_ONE, chestStr);
        }
    } else {
        out += Tr(MSTR_KENO_LOST);
    }
    return out;
}

static inline std::string FormatScratchCardCell(int row, int col, bool uncovered, int prizeVal, int choicesLeft) {
    std::string out = TrFmt(MSTR_ROW_COL, std::to_string(row), std::to_string(col));
    if (uncovered) {
        out += TrFmt(MSTR_SCRATCH_OPEN, std::to_string(prizeVal));
    } else {
        out += Tr(MSTR_SCRATCH_CLOSED);
    }
    if (choicesLeft > 0) {
        if (GetModLanguageIndex() == 0) {
            out += ". " + std::to_string(choicesLeft) + (choicesLeft == 1 ? " choice left." : " choices left.");
        } else {
            out += (choicesLeft == 1)
                ? std::string(Tr(MSTR_CHOICES_REM_1))
                : TrFmt(MSTR_CHOICES_REM_N, std::to_string(choicesLeft));
        }
    }
    return out;
}

static inline std::string FormatBoardGameStatus(int spacePos, int turns, bool rolling, bool moving, int rolledDie) {
    if (moving && rolledDie > 0) {
        return TrFmt(MSTR_BOARD_ROLLED, std::to_string(rolledDie));
    }
    if (rolling) {
        return Tr(MSTR_BOARD_ROLLING);
    }
    if (turns > 0) {
        return (turns == 1)
            ? TrFmt(MSTR_BOARD_SPACE_1, std::to_string(spacePos))
            : TrFmt(MSTR_BOARD_SPACE_N, std::to_string(spacePos), std::to_string(turns));
    }
    return Tr(MSTR_BOARD_NO_TURNS);
}

static inline std::string FormatSlotMachineStatus(int spins, bool running, bool noMatch) {
    if (running) return Tr(MSTR_SLOT_SPINNING);
    if (spins <= 0) return Tr(MSTR_SLOT_NO_SPINS);
    std::string out;
    if (noMatch) out = Tr(MSTR_SLOT_NO_MATCH);
    out += (spins == 1)
        ? std::string(Tr(MSTR_SLOT_SPINS_1))
        : TrFmt(MSTR_SLOT_SPINS_N, std::to_string(spins));
    return out;
}

// ============================================================
// Batch 2: Battle & Party Management
// Verified from obj_creaturebattlemenu, obj_confirmflee, obj_reorder,
// obj_creatureselector, obj_levelmatch, obj_renameselect, and obj_specswitch
// in SiralimUltimate.exe.
// ============================================================

static inline std::string FormatBattleTurboModeName(int turboMode) {
    if (turboMode == 1) return Tr(MSTR_WORD_TURBO);
    if (turboMode == 2) return Tr(MSTR_WORD_ULTRA);
    return Tr(MSTR_WORD_OFF);
}

static inline std::string FormatBattleTurboModeChange(int turboMode, const std::string& localizedName = "") {
    std::string label = localizedName.empty() ? FormatBattleTurboModeName(turboMode) : localizedName;
    return TrFmt(MSTR_TURBO_MODE_LBL, label);
}

static inline std::string FormatPartyCreatureSummary(
    int slot,
    const std::string& name,
    int level,
    const std::string& cls,
    const std::string& race,
    bool selectedToSwap = false)
{
    std::string out;
    if (slot > 0) out += TrFmt(MSTR_SLOT_NUM, std::to_string(slot)) + ": ";
    out += name.empty() ? std::string(Tr(MSTR_WORD_CREATURE)) : name;
    if (level > 0) out += ", " + std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(level);
    if (!cls.empty()) out += ", " + cls;
    if (!race.empty()) out += ", " + race;
    if (selectedToSwap) out += Tr(MSTR_SELECTED_SWAP);
    return out;
}

static inline std::string FormatReorderHeader(
    bool swapping,
    const std::string& pickedName,
    const std::string& promptText)
{
    std::string prompt = promptText;
    if (prompt.empty()) {
        prompt = swapping ? Tr(MSTR_REORDER_SWAP_P) : Tr(MSTR_REORDER_PICK_P);
    }
    if (swapping && !pickedName.empty()) {
        return TrFmt(MSTR_SELECTED_COLON, pickedName, prompt);
    }
    return prompt;
}

static inline std::string FormatReorderSwapDone(const std::string& nameA, const std::string& nameB) {
    if (nameA.empty() || nameB.empty()) return Tr(MSTR_SWAPPED_CRITS);
    return TrFmt(MSTR_SWAPPED_A_B, nameA, nameB);
}

static inline std::string FormatLevelMatchHeader(
    const std::string& title,
    const std::string& sortName,
    const std::string& powerStr,
    int highestLvl)
{
    std::string out = title.empty() ? std::string(Tr(MSTR_LM_CHOOSE_TITLE)) : title;
    if (!sortName.empty()) {
        out += " " + TrFmt(MSTR_SORTING_BY, sortName) + " " + std::string(Tr(MSTR_HINT_PRESS_F_SORT));
    }
    if (!powerStr.empty()) {
        out += " " + std::string(Tr(MSTR_RES_POWER)) + ": " + FormatRewardNumber(powerStr) + ".";
    }
    if (highestLvl > 0) {
        out += " " + TrFmt(MSTR_MAX_LEVEL_LBL, std::to_string(highestLvl));
    }
    return out;
}

static inline std::string FormatLevelMatchCreatureEntry(
    const std::string& name,
    int level,
    const std::string& cls,
    const std::string& race,
    const std::string& personality,
    const std::string& traits,
    int hp, int atk, int intel, int def, int spd,
    int page, int totalPages, bool includePage)
{
    std::string out;
    if (includePage && totalPages > 1) {
        out += TrPageOf(page, totalPages) + ". ";
    }
    out += name.empty() ? std::string(Tr(MSTR_WORD_CREATURE)) : name;
    if (level > 0) out += ", " + std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(level);
    if (!cls.empty()) out += ", " + cls;
    if (!race.empty()) out += ", " + race;
    auto appendSentence = [&](const std::string& part) {
        if (part.empty()) return;
        if (!out.empty()) {
            char b = out.back();
            out += (b == '.' || b == '!' || b == '?') ? " " : ". ";
        }
        out += part;
    };
    appendSentence(personality);
    appendSentence(traits);
    if (hp >= 0 || atk >= 0) {
        if (!out.empty()) {
            char b = out.back();
            out += (b == '.' || b == '!' || b == '?') ? "" : ".";
        }
        bool firstStat = true;
        auto addStat = [&](const char* lbl, int v) {
            if (v < 0) return;
            out += firstStat ? " " : ", ";
            out += lbl;
            out += " ";
            out += std::to_string(v);
            firstStat = false;
        };
        addStat(Tr(MSTR_STAT_HEALTH), hp);
        addStat(Tr(MSTR_STAT_ATTACK), atk);
        addStat(Tr(MSTR_STAT_INTELLIGENCE), intel);
        addStat(Tr(MSTR_STAT_DEFENSE), def);
        addStat(Tr(MSTR_STAT_SPEED), spd);
        out += ".";
    }
    return out;
}

static inline std::string FormatLevelMatchDigitHeader(
    const std::string& critName,
    int curLvl,
    int maxLvl,
    const std::string& powerStr)
{
    std::string forCrit = critName.empty() ? std::string() : TrFmt(MSTR_FOR_NAME, critName);
    std::string out = TrFmt(MSTR_LM_DIGIT_HDR, forCrit);
    if (curLvl > 0) out += " " + TrFmt(MSTR_CUR_LEVEL_LBL, std::to_string(curLvl));
    if (maxLvl > 0) out += " " + TrFmt(MSTR_MAXIMUM_LEVEL_LBL, std::to_string(maxLvl));
    if (!powerStr.empty()) out += " " + std::string(Tr(MSTR_RES_POWER)) + ": " + FormatRewardNumber(powerStr) + ".";
    out += " " + std::string(Tr(MSTR_DIGIT_HINT));
    return out;
}

static inline bool CanAffordNumericString(const std::string& costRaw, const std::string& haveRaw) {
    std::string c = FormatRewardNumber(costRaw);
    std::string h = FormatRewardNumber(haveRaw);
    if (h.size() != c.size()) return h.size() > c.size();
    return h >= c;
}

static inline std::string FormatLevelMatchDigit(
    int targetLvl,
    int curLvl,
    const std::string& costStr,
    bool canAfford,
    int digitPos,
    int digitVal)
{
    std::string out = std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(targetLvl);
    if (curLvl > 0 && targetLvl <= curLvl) {
        out += TrFmt(MSTR_LM_HIGHER_THAN, std::to_string(curLvl));
    } else if (!costStr.empty()) {
        std::string price = FormatRewardNumber(costStr) + " " + std::string(Tr(MSTR_RES_POWER));
        out += ". " + TrFmt(MSTR_COST_LABEL, price);
        if (!canAfford) out += TrFmt(MSTR_NOT_ENOUGH_RES, Tr(MSTR_RES_POWER));
    }
    out += ", " + TrFmt(MSTR_DIGIT_VAL, std::to_string(digitPos), std::to_string(digitVal));
    return out;
}

static inline std::string FormatSpecSwitchHeader(
    const std::string& prompt,
    const std::string& currentSpec)
{
    std::string out = prompt.empty() ? std::string(Tr(MSTR_SPEC_SW_PROMPT)) : prompt;
    if (!currentSpec.empty()) {
        out += " " + TrFmt(MSTR_SPEC_SW_CURRENT, currentSpec);
    }
    return out;
}

static inline std::string FormatSpecSwitchEntry(
    const std::string& specName,
    bool isCurrent,
    bool isAscended,
    const std::string& desc,
    const std::string& playstyleLabel,
    const std::string& playstyle,
    int page, int totalPages, bool includePage)
{
    std::string out;
    if (includePage && totalPages > 1) {
        out += TrPageOf(page, totalPages) + ". ";
    }
    out += specName.empty() ? std::string(Tr(MSTR_SPEC_FB)) : specName;
    if (isCurrent) out += ", " + std::string(Tr(MSTR_WORD_CURRENT));
    if (isAscended) out += ", " + std::string(Tr(MSTR_WORD_ASCENDED));
    if (!desc.empty()) out += ". " + desc;
    if (!playstyle.empty()) {
        std::string pLbl = playstyleLabel.empty() ? std::string(Tr(MSTR_PLAYSTYLE_LBL)) : playstyleLabel;
        out += " " + pLbl + ": " + playstyle;
    }
    return out;
}

// ============================================================
// Batch 3: Summoning, Fusion & Menagerie (Stable) screens.
// Verified from obj_summoncreature / obj_summonconfirm / obj_breeding_choose / obj_fusecolorswap /
// obj_stabledeposit / obj_stablewithdraw / obj_stablegroups / obj_stablerelease(2) / obj_stablelock
// Create_0 / Draw_64 / KeyPress_* in SiralimUltimate.exe.
// ============================================================

// Replace the first "{1}" in a localized template (e.g. L_FUSE_CHOOSE_CREATURES, L_STABLEGROUP_NAME).
static inline std::string FormatTemplate1(const std::string& tmpl, const std::string& val) {
    std::string out = tmpl;
    size_t p = out.find("{1}");
    if (p != std::string::npos) out.replace(p, 3, val);
    return out;
}

// "[12]" -> "12" so bracketed counts (obj_summonconfirm "Summon [5] of these creatures.") survive
// CleanTextForSpeech, which strips [tag] markup.
static inline std::string FormatBracketNumbers(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '[') {
            size_t j = i + 1;
            while (j < s.size() && s[j] >= '0' && s[j] <= '9') j++;
            if (j > i + 1 && j < s.size() && s[j] == ']') {
                out.append(s, i + 1, j - i - 1);
                i = j;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

static inline std::string FormatPagePrefix(int page, int totalPages, bool include) {
    if (!include || totalPages <= 1) return std::string();
    return TrPageOf(page, totalPages) + ". ";
}

// Clean a live .sortname string from Siralim Ultimate (which may be a bare label like "Name",
// or a Scribble-bracketed L_FILTER_SORTINGBY string like "Sorting By: [[Name]").
// Returns the clean sort criterion (e.g. "Name") without brackets or redundant "Sorting By:" prefix.
static inline std::string CleanSortNameText(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c != '[' && c != ']') out += c;
    }
    // Trim leading/trailing whitespace and trailing periods
    size_t a = 0;
    while (a < out.size() && (out[a] == ' ' || out[a] == '\t' || out[a] == '\r' || out[a] == '\n')) a++;
    size_t b = out.size();
    while (b > a && (out[b - 1] == ' ' || out[b - 1] == '\t' || out[b - 1] == '\r' || out[b - 1] == '\n' || out[b - 1] == '.')) b--;
    out = out.substr(a, b - a);
    // Strip a leading "Sorting By:" / "Sorting by:" prefix (or localized L_FILTER_SORTINGBY up to ':')
    // when the string came from lcz("L_FILTER_SORTINGBY", val).
    auto eqPrefixCI = [](const std::string& s, const char* pre) -> bool {
        size_t n = strlen(pre);
        if (s.size() < n) return false;
        for (size_t i = 0; i < n; i++) {
            char c1 = s[i]; if (c1 >= 'A' && c1 <= 'Z') c1 = (char)(c1 - 'A' + 'a');
            char c2 = pre[i]; if (c2 >= 'A' && c2 <= 'Z') c2 = (char)(c2 - 'A' + 'a');
            if (c1 != c2) return false;
        }
        return true;
    };
    if (eqPrefixCI(out, "sorting by:")) {
        out = out.substr(11);
        size_t p = 0;
        while (p < out.size() && out[p] == ' ') p++;
        out = out.substr(p);
    }
    return out;
}

// Action of the F key (KeyPress_70) in obj_codex, verified from obj_codex_KeyPress_70:
//   0 = none, 1 = Search (cid 17 Spells or 18 Traits), 2 = Sort (cid 20 Skins).
static inline int CodexFActionKind(int cid) {
    if (cid == 17 || cid == 18) return 1;
    if (cid == 20) return 2;
    return 0;
}

// Compute how many items appear on 1-based `page` of obj_codex given chaps[0] total count
// and itemsperpage. Returns 0 when totalCount <= 0 (empty search result).
static inline int CodexPageItemCount(int totalCount, int page, int perPage) {
    if (totalCount <= 0) return 0;
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 19;
    int start = (page - 1) * perPage;
    if (start >= totalCount) return 0;
    int rem = totalCount - start;
    return rem < perPage ? rem : perPage;
}

// Compute the 1-based array index into obj_specchoose's items_basic / items_advanced
// given 1-based pageSelected, itemsperpage, and 1-based itemSelected on that page.
static inline int SpecPagedArrayIndex(int page, int perPage, int sel) {
    if (page < 1) page = 1;
    if (perPage < 1) perPage = 17;
    if (sel < 1) sel = 1;
    return (page - 1) * perPage + sel;
}

// Header for specialization selection (obj_specchoose): tells the player whether Basic or Advanced
// specializations are currently shown and what pressing F does.
static inline std::string FormatSpecChooserHeader(bool advanced, const std::string& keyF,
                                                  const std::string& toggleLabel) {
    std::string listKind = advanced ? std::string(Tr(MSTR_SPEC_ADVANCED_LIST))
                                    : std::string(Tr(MSTR_SPEC_BASIC_LIST));
    std::string out = std::string(Tr(MSTR_CHOOSE_SPEC)) + ", " + listKind + ".";
    std::string k = keyF.empty() ? std::string("F") : keyF;
    if (!toggleLabel.empty()) {
        out += " " + TrFmt(MSTR_PRESS_KEY_TO, k, toggleLabel) + ".";
    }
    return out;
}

// Header shared by sortable lists: "<prompt> Sorting by: <sort>. Press F to change sorting."
static inline std::string FormatSortedListHeader(const std::string& prompt, const std::string& sortName) {
    std::string out = prompt;
    std::string cleanSort = CleanSortNameText(sortName);
    if (!cleanSort.empty()) {
        if (!out.empty()) out += " ";
        out += TrFmt(MSTR_SORTING_BY, cleanSort) + " " + std::string(Tr(MSTR_HINT_PRESS_F_SORT));
    }
    return out;
}

// One core in the Summoning list (obj_summoncreature). Draw_64 shows "[qty] Name (Race)", prefixed
// "! " when the creature is not owned (ds_list_find_index(owned, cid) == -1).
static inline std::string FormatSummonCoreEntry(
    const std::string& name,
    const std::string& race,
    const std::string& cls,
    int quantity,
    bool isNew,
    int ownedCount,
    const std::string& traitName,
    const std::string& traitDesc,
    int hp, int atk, int intel, int def, int spd,
    int page, int totalPages, bool includePage)
{
    std::string out = FormatPagePrefix(page, totalPages, includePage);
    out += name.empty() ? std::string(Tr(MSTR_WORD_CREATURE)) : name;
    if (!race.empty()) out += ", " + race;
    if (!cls.empty()) out += ", " + cls;
    if (quantity >= 0) {
        out += ", " + ((quantity == 1)
            ? std::string(Tr(MSTR_CORE_ONE))
            : TrFmt(MSTR_CORE_MANY, std::to_string(quantity)));
    }
    if (isNew) out += ", " + std::string(Tr(MSTR_WORD_NEW));
    else if (ownedCount > 0) out += ", " + TrFmt(MSTR_OWNED_COUNT, std::to_string(ownedCount));
    out += ".";
    if (!traitName.empty()) {
        out += " " + std::string(Tr(MSTR_WORD_TRAIT)) + ": " + traitName;
        if (!traitDesc.empty()) out += ": " + traitDesc;
        char b = out.back();
        if (b != '.' && b != '!' && b != '?') out += ".";
    }
    if (hp >= 0) {
        out += " " + std::string(Tr(MSTR_STAT_HEALTH)) + " " + std::to_string(hp) +
               ", " + std::string(Tr(MSTR_STAT_ATTACK)) + " " + std::to_string(atk) +
               ", " + std::string(Tr(MSTR_STAT_INTELLIGENCE)) + " " + std::to_string(intel) +
               ", " + std::string(Tr(MSTR_STAT_DEFENSE)) + " " + std::to_string(def) +
               ", " + std::string(Tr(MSTR_STAT_SPEED)) + " " + std::to_string(spd) + ".";
    }
    return out;
}

// "Summon <name>? You have N cores." header for obj_summonconfirm.
static inline std::string FormatSummonConfirmHeader(const std::string& name, int quantity) {
    std::string out = name.empty() ? std::string(Tr(MSTR_SUMMON_Q)) : TrFmt(MSTR_SUMMON_CONFIRM, name);
    if (quantity > 0) {
        std::string cores = (quantity == 1)
            ? std::string(Tr(MSTR_CORE_ONE))
            : TrFmt(MSTR_CORE_MANY, std::to_string(quantity));
        out += " " + TrFmt(MSTR_YOU_HAVE_CORES, cores);
    }
    return out;
}

// One Menagerie Group row: "<group name>, N creatures: <members>." or "<group name>, <emptyText>"
static inline std::string FormatStableGroupEntry(
    const std::string& groupName,
    const std::vector<std::string>& members,
    const std::string& emptyText,
    int page, int totalPages, bool includePage)
{
    std::string out = FormatPagePrefix(page, totalPages, includePage);
    out += groupName.empty() ? std::string(Tr(MSTR_MENAGERIE_GRP_FB)) : groupName;
    if (members.empty()) {
        out += ". " + (emptyText.empty() ? std::string(Tr(MSTR_MENAGERIE_EMPTY)) : emptyText);
        return out;
    }
    out += ", " + ((members.size() == 1)
        ? std::string(Tr(MSTR_CRIT_COUNT_1))
        : TrFmt(MSTR_CRIT_COUNT_N, std::to_string(members.size())));
    for (size_t i = 0; i < members.size(); i++) {
        if (i) out += ", ";
        out += members[i];
    }
    out += ".";
    return out;
}

// Group member as drawn in obj_stablegroups_Draw_64: "Level N Nickname (Name)".
static inline std::string FormatStableGroupMember(int level, const std::string& nickname, const std::string& baseName) {
    std::string out;
    if (level > 0) out += std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(level) + " ";
    out += nickname.empty() ? baseName : nickname;
    if (!nickname.empty() && !baseName.empty() && baseName != nickname) out += " (" + baseName + ")";
    return out;
}

// obj_fusecolorswap_KeyPress_69: sely (1..6) -> value written to crits[selx].fusesort.
static inline int FuseColorSwapSortForRow(int sely) {
    switch (sely) {
        case 1: return 4;
        case 2: return 0;
        case 3: return 1;
        case 4: return 3;
        case 5: return 2;
        case 6: return -1;
        default: return -2;
    }
}

// obj_breeding_choose_KeyPress_69: selected (1..6) -> sort passed to scr_Fuse.
static inline int BreedingAppearanceSortForSlot(int selected) {
    switch (selected) {
        case 1: return 2;
        case 2: return 3;
        case 3: return 0;
        case 4: return 1;
        case 5: return 4;
        case 6: return -1;
        default: return -2;
    }
}

static inline std::string FormatAppearanceOption(
    const std::string& creatureName, int option, int total, bool isCurrent)
{
    std::string out;
    if (!creatureName.empty()) out += creatureName + ", ";
    out += TrFmt(MSTR_OPTION_OF, std::to_string(option), std::to_string(total));
    if (isCurrent) out += ", " + std::string(Tr(MSTR_WORD_CURRENT));
    return out;
}

// ============================================================
// Batch 4: Blacksmith, Enchanter & Nether Stones
// ============================================================

// Trims trailing spaces and ends the text with '.', unless it already ends with . ! ? or :.
static inline std::string EndWithPeriod(const std::string& s) {
    std::string out = s;
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    if (out.empty()) return out;
    char b = out.back();
    if (b != '.' && b != '!' && b != '?' && b != ':') out += ".";
    return out;
}

// One row of a paged item list (artifacts, Spell Gems, Nether Stones):
// "[Page X of Y. ]Name, tag1, tag2. Detail."
static inline std::string FormatForgeItemEntry(
    const std::string& name,
    const std::vector<std::string>& tags,
    const std::string& detail,
    int page, int totalPages, bool includePage)
{
    std::string out = FormatPagePrefix(page, totalPages, includePage);
    out += name.empty() ? std::string(Tr(MSTR_SHOP_ITEM_FB)) : name;
    for (const std::string& t : tags) {
        if (!t.empty()) out += ", " + t;
    }
    out = EndWithPeriod(out);
    std::string d = EndWithPeriod(detail);
    if (!d.empty()) out += " " + d;
    return out;
}

// "Properties: a, b." or "Properties: none." (labels come from L_B_PROPERTIES / L_B_PROPERTIES_NONE).
static inline std::string FormatGemProperties(
    const std::vector<std::string>& props, const std::string& label, const std::string& noneText)
{
    std::string out = label.empty() ? std::string(Tr(MSTR_WORD_PROPERTIES)) : label;
    std::string joined;
    for (const std::string& p : props) {
        std::string item = p;
        while (!item.empty() && (item.back() == '.' || item.back() == ' ')) item.pop_back();
        if (item.empty()) continue;
        if (!joined.empty()) joined += ", ";
        joined += item;
    }
    out += " " + (joined.empty() ? (noneText.empty() ? std::string(Tr(MSTR_WORD_NONE)) : noneText) : joined);
    return EndWithPeriod(out);
}

// "Charges: 3 / 5." (label from L_B_CHARGES); empty when the gem has no charge data.
static inline std::string FormatGemCharges(const std::string& label, int cur, int max) {
    if (cur < 0 || max <= 0) return std::string();
    return (label.empty() ? (std::string(Tr(MSTR_WORD_CHARGES)) + ":") : label) + " " + std::to_string(cur) + " / " +
           std::to_string(max) + ".";
}

// obj_massgrind_Draw_64 (hardcoded English in the game, localized here).
static inline std::string FormatMassGrindPrompt(const std::string& count, const std::string& cost) {
    std::string out = TrFmt(MSTR_MASS_GRIND_RUNES, count.empty() ? std::string("0") : count);
    if (!cost.empty()) out += TrFmt(MSTR_MASS_GRIND_COST, cost, Tr(MSTR_RES_ESSENCE));
    return out + ".";
}

// obj_masstransmute_Draw_64 (hardcoded English in the game, localized here).
static inline std::string FormatMassTransmutePrompt(const std::string& count) {
    return TrFmt(MSTR_MASS_GRIND_GEMS, count.empty() ? std::string("0") : count);
}

// obj_conversion stages 0/1: "Brimstone, you have 1,234".
static inline std::string FormatConversionResourceRow(const std::string& name, const std::string& have,
                                                      bool isSource) {
    std::string out = name.empty() ? std::string(Tr(MSTR_VIC_RES_FB)) : name;
    if (!have.empty()) out += TrFmt(MSTR_CONV_HAVE, have);
    if (isSource) out += Tr(MSTR_CONV_FROM);
    return out;
}

// obj_conversion stage 2 (digit editor): "Convert 500 Brimstone into 250 Crystal, Digit 2: 0".
static inline std::string FormatConversionAmount(
    const std::string& amount, const std::string& fromName,
    const std::string& yield, const std::string& toName,
    int digitPos, int digitVal)
{
    std::string amt = amount.empty() ? std::string("0") : amount;
    if (!yield.empty()) {
        return TrFmt(MSTR_CONV_AMT_YIELD, amt, fromName, yield, toName,
                     std::to_string(digitPos), std::to_string(digitVal));
    }
    return TrFmt(MSTR_CONV_AMT_ONLY, amt, fromName, std::to_string(digitPos), std::to_string(digitVal));
}

// obj_transmogrify costume row: "Name, Race" or "Name, Skin".
static inline std::string FormatTransmogEntry(
    const std::string& name, const std::string& race, bool isSkin,
    int page, int totalPages, bool includePage)
{
    std::string out = FormatPagePrefix(page, totalPages, includePage);
    out += name.empty() ? std::string(Tr(MSTR_COSTUME_FB)) : name;
    if (isSkin) out += ", " + std::string(Tr(MSTR_SKIN_WORD));
    else if (!race.empty()) out += ", " + race;
    return out;
}

// obj_transmogrify items[] entries are creature ids (numbers) or "S<skinId>" strings.
// Returns the skin id for an "S<n>" entry, else -1.
static inline int TransmogSkinId(const std::string& entry) {
    if (entry.size() < 2 || entry[0] != 'S') return -1;
    int v = 0;
    for (size_t i = 1; i < entry.size(); i++) {
        if (entry[i] < '0' || entry[i] > '9') return -1;
        v = v * 10 + (entry[i] - '0');
    }
    return v;
}

// ============================================================
// Batch 5: Endgame — Godforge, Reliquary, Anointments, Guilds, Projects, Arena
// ============================================================

// Replace "{1}" and "{2}" in a localized template (e.g. L_ARENA_DRAFT_CHOOSE, L_RELIQUARY_RANKBONUS).
static inline std::string FormatTemplate2(const std::string& tmpl, const std::string& v1, const std::string& v2) {
    std::string out = tmpl;
    size_t p = out.find("{1}");
    if (p != std::string::npos) out.replace(p, 3, v1);
    p = out.find("{2}");
    if (p != std::string::npos) out.replace(p, 3, v2);
    return out;
}

// obj_godforge_Draw_64 switch on the god id (0..30, the scr_GodName ids): the lcz key of the upgrade it
// grants. Decoded from the switch's key map + jump table (Draw_64 @ exe+0x6eb2486 / table exe+0x6eb5788).
static inline const char* GodforgeBonusKey(int godId) {
    static const char* const kKeys[31] = {
        "L_GODFORGE_LIFE",        "L_GODFORGE_DEATH",     "L_GODFORGE_NATURE",       "L_GODFORGE_SORCERY",
        "L_GODFORGE_CHAOS",       "L_GODFORGE_GRASSLAND", "L_GODFORGE_WINTER",       "L_GODFORGE_DUNGEON",
        "L_GODFORGE_CAVE",        "L_GODFORGE_DESERT",    "L_GODFORGE_ISLAND",       "L_GODFORGE_UNDERWATER",
        "L_GODFORGE_SPACE",       "L_GODFORGE_JUNGLE",    "L_GODFORGE_FOREIGNKINGDOM","L_GODFORGE_VOID",
        "L_GODFORGE_REACTOR",     "L_GODFORGE_AUTUMN",    "L_GODFORGE_PURGATORY",    "L_GODFORGE_BLOODBONE",
        "L_GODFORGE_GEM",         "L_GODFORGE_CALIBAN",   "L_GODFORGE_ALEXANDRIA",   "L_GODFORGE_ANNELTHA",
        "L_GODFORGE_ARIAMAKI",    "L_GODFORGE_GENAROS",   "L_GODFORGE_MUSE",         "L_GODFORGE_RECLUSA",
        "L_GODFORGE_ROBO",        "L_GODFORGE_SHALLAN",   "L_GODFORGE_TMEREMRGO",
    };
    return (godId >= 0 && godId < 31) ? kKeys[godId] : nullptr;
}

// obj_godforge_KeyPress_69 sets self.c to the god's summon creature, then requires global.summon[c] >= 100
// (mana). Decoded from the KeyPress switch (table exe+0x6eb7fe4). God 21 (Caliban) has no case: -1.
static inline int GodforgeManaCreature(int godId) {
    static const int kC[31] = {
        726, 729, 733, 740, 736, 727, 728, 735, 734, 737, 732, 730, 738, 739, 731, 952,
        953, 951, 954, 949, 950, -1, 1095, 1096, 1097, 1098, 1099, 1100, 1101, 1102, 1103,
    };
    return (godId >= 0 && godId < 31) ? kC[godId] : -1;
}

// scr_KnowledgeGetRank2 result -> rank letter (obj_charmcandle_Draw_64: 6=S, 5=A, 4=B, 3=C, 2=D, 1=E, 0=F).
static inline std::string KnowledgeRankLetter(int rank) {
    static const char kL[7] = { 'F', 'E', 'D', 'C', 'B', 'A', 'S' };
    if (rank < 0 || rank > 6) return std::string();
    return std::string(1, kL[rank]);
}

// Project mission types (obj_projectlist.mission): 0 Hunt, 1 Assassination, 2 Pilgrimage, 3 Training.
static inline const char* ProjectMissionTitleKey(int mission) {
    switch (mission) {
        case 0: return "L_PROJECTS_HUNT_TITLE";
        case 1: return "L_PROJECTS_ASSASSINATION_TITLE";
        case 2: return "L_PROJECTS_PILGRIMAGE_TITLE";
        case 3: return "L_PROJECTS_TRAINING_TITLE";
    }
    return nullptr;
}

// Strip a leading "<name>" (and following ". , :" / spaces) from a detail string that repeats it.
static inline std::string StripLeadingName(const std::string& detail, const std::string& name) {
    if (name.empty() || detail.size() < name.size() || detail.compare(0, name.size(), name) != 0) return detail;
    size_t p = name.size();
    while (p < detail.size() && (detail[p] == '.' || detail[p] == ',' || detail[p] == ':' || detail[p] == ' ')) p++;
    return detail.substr(p);
}

// "Name, tag, tag. detail" for one Batch 5 row (no page prefix).
static inline std::string FormatB5Row(const std::string& name, const std::vector<std::string>& tags,
                                      const std::string& detail) {
    std::string out = name;
    for (const std::string& t : tags) if (!t.empty()) out += (out.empty() ? "" : ", ") + t;
    out = EndWithPeriod(out);
    std::string d = EndWithPeriod(detail);
    if (!d.empty()) out += (out.empty() ? "" : " ") + d;
    return out;
}

// ------------------------------------------------------------
// Batch 6 helpers (macros, item sets, hotkeys, toggles, quest log).
// ------------------------------------------------------------

// Macro picker lists store internal codes such as "3,-1" or "12,5" next to the display text.
static inline bool IsMacroCodeString(const std::string& s) {
    if (s.empty()) return false;
    int commas = 0;
    for (char c : s) {
        if (c == ',') { if (++commas > 1) return false; continue; }
        if (!((c >= '0' && c <= '9') || c == '-' || c == '.')) return false;
    }
    return commas == 1;
}

// A macro is stored as lines joined with ';' (scr_MacroGetList = str_split(macro, ";")).
static inline std::vector<std::string> SplitMacroLines(const std::string& macro) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : macro) {
        if (c == ';') { if (!cur.empty()) out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

// "Line N: text." for one macro line.
static inline std::string FormatMacroLine(int n, const std::string& text) {
    return EndWithPeriod(TrFmt(MSTR_MACRO_LINE, std::to_string(n),
        text.empty() ? std::string(Tr(MSTR_DIR_UNKNOWN)) : text));
}

// global.md_infinitehealth: 0 Nobody, 1 Allies, 2 Enemies, 3 Both (obj_mdmenu Draw_64 order).
static inline const char* MdInfiniteHealthKey(int v) {
    switch (v) {
        case 1: return "L_MD_ALLIES";
        case 2: return "L_MD_ENEMIES";
        case 3: return "L_MD_BOTH";
    }
    return "L_MD_NOBODY";
}

// Macro editor header key for mode 1 (choose a macro), by the action menu row (1..4).
static inline const char* MacroSelectKeyForAction(int menuSelected) {
    switch (menuSelected) {
        case 2: return "L_MACRO_SELECT_RENAME";
        case 3: return "L_MACRO_SELECT_COPY";
        case 4: return "L_MACRO_SELECT_CLEAR";
    }
    return "L_MACRO_SELECT_EDIT";
}

// Macro editor header key for mode 3 (choose a line), by the edit menu row (2 remove, 3 up, 4 down).
static inline const char* MacroLineKeyForAction(int menuSelected2) {
    switch (menuSelected2) {
        case 3: return "L_MACRO_SELECT_MOVEUP_MACRO";
        case 4: return "L_MACRO_SELECT_MOVEDOWN_MACRO";
    }
    return "L_MACRO_SELECT_REMOVELINE_MACRO";
}

// Strip GM markup brackets from a short header like "[[Macro Editor]" -> "Macro Editor".
static inline std::string StripBrackets(const std::string& s) {
    std::string out;
    for (char c : s) if (c != '[' && c != ']') out += c;
    return out;
}

// Resolve the active item count of a count-at-0 GameMaker array (arr[0] = count, arr[1..count] = items),
// such as obj_macroeditor's p1/p2/p22/p3/p33/p333 and macrolines.
// obj_macroeditor clears p22/p33/p333 by setting arr[0] = 0 without shrinking the backing array,
// so using arr[0] prevents both truncation at 200 (747 spells, 2168 traits) and stale tail items.
static inline int ResolveCountAtZeroLength(int rawArrayLen, bool elem0IsNumber, double elem0Value) {
    if (rawArrayLen <= 0) return 0;
    if (elem0IsNumber) {
        int c = (int)elem0Value;
        if (c <= 0) return 0;
        int maxValid = rawArrayLen - 1;
        return c < maxValid ? c : maxValid;
    }
    return rawArrayLen;
}

// Format one macro picker row with its own "i of N" position. Strips any trailing comma left on
// condition clauses ("has > X% Health," -> "has > X% Health.") so screen readers don't hear ",.,".
static inline std::string FormatMacroPickerRowText(const std::string& raw, int count,
                                                   const std::string& posOfText) {
    std::string trimmed = raw;
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\n' || trimmed.back() == '\r'))
        trimmed.pop_back();
    if (!trimmed.empty() && trimmed.back() == ',')
        trimmed.pop_back();
    std::string out = EndWithPeriod(trimmed);
    if (count > 1 && !posOfText.empty()) {
        if (!out.empty()) out += ", " + posOfText;
        else out = posOfText;
    }
    return out;
}

// Node ID for obj_macroeditor mode 3 (Remove Line / Move Up / Move Down): lineSelected is 1-based.
static inline std::string MacroLineNodeId(const std::string& prefix, const std::string& tag,
                                          int lineSelected, size_t lineCount) {
    if (lineCount == 0) return prefix + tag + "empty";
    int sel = lineSelected;
    if (sel < 1) sel = 1;
    if (sel > (int)lineCount) sel = (int)lineCount;
    return prefix + tag + std::to_string(sel);
}

// ------------------------------------------------------------
// Batch 7 helpers (cosmetics, cards, credits book, library, decoration mode).
// ------------------------------------------------------------

// True for a bare localization key such as "L_ACC_BLAZINGAURA" (upper case, digits, '_', apostrophe).
static inline bool IsLczKeyString(const std::string& s) {
    if (s.size() < 3 || s[0] != 'L' || s[1] != '_') return false;
    for (char c : s)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '\'')) return false;
    return true;
}

// obj_creditsbook: the left-hand category (1-based, order of obj_creditsbook_Draw_64) -> name array.
static inline const char* CreditsBookCategoryVar(int ind) {
    static const char* const kVars[] = { "spec", "godrealm", "race", "nether", "crit", "spell", "trait",
                                         "decor", "costume", "npc", "digitalrelease", "addon" };
    if (ind < 1 || ind > 12) return nullptr;
    return kVars[ind - 1];
}

// One page of a name list: "Page p of P. a, b, c." (page is 1-based, clamped).
static inline std::string FormatNamePage(const std::vector<std::string>& names, int page, int perPage) {
    if (names.empty()) return std::string();
    if (perPage < 1) perPage = (int)names.size();
    int pages = ((int)names.size() + perPage - 1) / perPage;
    if (page < 1) page = 1;
    if (page > pages) page = pages;
    std::string out;
    if (pages > 1) out = TrPageOf(page, pages) + ". ";
    int start = (page - 1) * perPage;
    int stop  = start + perPage;
    if (stop > (int)names.size()) stop = (int)names.size();
    for (int i = start; i < stop; i++) {
        if (i > start) out += ", ";
        out += names[i];
    }
    return out + ".";
}

// obj_decstyler: type 0..4 -> header key, global name table and current-style variable.
struct DecStylerInfo { const char* headerKey; const char* headerFallback; const char* table; const char* current; };
static inline DecStylerInfo DecStylerTypeInfo(int type) {
    switch (type) {
        case 1:  return { "L_MENU_DEC_SETFLOOR",   "Set Floor Style",      "flo", "dec_floor" };
        case 2:  return { "L_MENU_DEC_SETBG",      "Set Background Style", "bac", "dec_background" };
        case 3:  return { "L_MENU_DEC_SETMUSIC",   "Set Music",            "mus", "dec_music" };
        case 4:  return { "L_MENU_DEC_SETWEATHER", "Set Weather",          "wea", "dec_weather" };
        default: return { "L_MENU_DEC_SETWALL",    "Set Wall Style",       "wal", "dec_wall" };
    }
}

// obj_accessory: header key per step (0 = slot list, 1 = edit menu, 2 = accessory list).
static inline const char* AccessoryStepKey(int step) {
    switch (step) {
        case 1:  return "L_ACCESSORY_STEP2";
        case 2:  return "L_ACCESSORY_STEP3";
        default: return "L_ACCESSORY_STEP1";
    }
}

// ------------------------------------------------------------
// Batch 8 helpers (shared option dialog, save confirm, cloud storage, corrupt-data warning).
// ------------------------------------------------------------

// obj_optionmessage.message is "Speaker:\nText" until its Step_0 rewrites it to "[u]Speaker[/u]\nText"
// (the colon removed). Both forms become "Speaker: Text" so the header does not change (and get
// re-spoken) when the rewrite happens. A newline may be real or a literal backslash-n.
static inline std::string NormalizeSpeakerMessage(const std::string& raw) {
    auto skipBreaks = [&](size_t p) {
        for (;;) {
            if (p < raw.size() && (raw[p] == '\n' || raw[p] == '\r' || raw[p] == ' ')) { p++; continue; }
            if (p + 1 < raw.size() && raw[p] == '\\' && raw[p + 1] == 'n') { p += 2; continue; }
            return p;
        }
    };
    if (raw.compare(0, 3, "[u]") == 0) {
        size_t close = raw.find("[/u]", 3);
        if (close != std::string::npos && close - 3 <= 48) {
            std::string name = raw.substr(3, close - 3);
            while (!name.empty() && (name.back() == ':' || name.back() == ' ')) name.pop_back();
            std::string rest = raw.substr(skipBreaks(close + 4));
            if (name.empty()) return rest;
            return rest.empty() ? name : name + ": " + rest;
        }
    }
    size_t colon = raw.find(':');
    if (colon != std::string::npos && colon > 0 && colon <= 48) {
        size_t after = colon + 1;
        bool brk = (after < raw.size() && (raw[after] == '\n' || raw[after] == '\r')) ||
                   (after + 1 < raw.size() && raw[after] == '\\' && raw[after + 1] == 'n');
        if (brk) return raw.substr(0, colon) + ": " + raw.substr(skipBreaks(after));
    }
    return raw;
}

// L_PS_CORRUPT_DATA ends with a console prompt ("Press the X button to continue."). Removes the
// sentence that starts with "Press the " and contains " button" so the PC key hint can be added.
static inline std::string StripButtonPromptSentence(const std::string& text) {
    size_t p = text.find("Press the ");
    if (p == std::string::npos) return text;
    size_t dot = text.find('.', p);
    size_t btn = text.find(" button", p);
    if (btn == std::string::npos || (dot != std::string::npos && btn > dot)) return text;
    std::string out = text.substr(0, p);
    if (dot != std::string::npos) out += text.substr(dot + 1);
    size_t e = out.find_last_not_of(" ,\t");
    return e == std::string::npos ? std::string() : out.substr(0, e + 1);
}

// obj_cloudhandling panels by state (decoded from Draw_64 / KeyPress_83 / KeyPress_87):
// 0 = main (items[] / itemSelected, the left menu), 1 = import: cloud files (clouds[1..5] /
// cloudselected), 2 = export: local saves (local[1..5] / localselected), 3 and 5 = export: cloud slot,
// 4 = import: local slot.
struct CloudPanelInfo {
    const char* titleKey;    const char* titleFallback;
    const char* explainKey;  const char* explainFallback;
    const char* arr;         const char* selVar;
    bool        slots;       // 1..5 save-slot list (else the main items[] menu)
};
static inline CloudPanelInfo CloudPanelForState(int state) {
    switch (state) {
        case 1:  return { "L_CLOUD_IMPORT_FILE", "Import File", "L_CLOUD_IMPORT_EXPLAIN",
                          "Below is a list of files associated with your Cloud ID. Choose the file you want to import.",
                          "clouds", "cloudselected", true };
        case 2:  return { "L_CLOUD_EXPORT_FILE", "Export File", "L_CLOUD_EXPORT_EXPLAIN",
                          "Choose the file you want to export to the cloud. You can import this file on a different device later on.",
                          "local", "localselected", true };
        case 3:
        case 5:  return { "L_CLOUD_EXPORT_FILE", "Export File", "L_CLOUD_EXPORT_EXPLAIN2",
                          "Choose the cloud slot where you'd like to export the file to.",
                          "clouds", "cloudselected", true };
        case 4:  return { "L_CLOUD_IMPORT_FILE", "Import File", "L_CLOUD_IMPORT2_EXPLAIN",
                          "Choose the slot where you'd like to import the file.",
                          "local", "localselected", true };
        default: return { "L_CLOUD_SAVING_TITLE", "Cloud Saving", "L_CLOUD_EXPLAIN", "",
                          "items", "itemSelected", false };
    }
}

// ============================================================
// Language picker (obj_languagechoose) & localization code mapping.
// Verified from gml_Object_obj_languagechoose_Step_0 (menuSelected 1..15 -> scr_SetLanguage code),
// gml_Script_scr_LanguageImport (code -> CSV column), localization/ui.csv header, and live in-game
// testing across all 15 slots.
// IMPORTANT: obj_languagechoose slot order is DIFFERENT from localization/*.csv column order!
//   - obj_languagechoose items[1..15] use [lan1]..[lan15] in pickerSlot order (1=en, 2=fr, 3=es, 4=de, ...).
//   - global.language stores the string code ("en", "fr", "de", "zh-Hant", ...), NOT an integer.
//   - localization/*.csv columns are 0=Tag, 1=Notes, 2=English, 3=Japanese, 4=German, 5=French, ...
// ============================================================
struct LanguageInfo {
    int         pickerSlot; // 1..15 in obj_languagechoose ([lan1]..[lan15], menuSelected)
    const char* code;       // string stored in global.language
    int         csvCol;     // 0-based column index in localization/*.csv (2..16)
    const char* name;       // English display name for TTS
};

static const LanguageInfo kLanguages[] = {
    {  1, "en",      2,  "English"             },
    {  2, "fr",      5,  "French"              },
    {  3, "es",      6,  "Spanish"             },
    {  4, "de",      4,  "German"              },
    {  5, "it",      9,  "Italian"             },
    {  6, "pt",      7,  "Portuguese"          },
    {  7, "nl",      15, "Dutch"               },
    {  8, "pl",      13, "Polish"              },
    {  9, "tr",      16, "Turkish"             },
    { 10, "ru",      8,  "Russian"             },
    { 11, "uk",      14, "Ukrainian"           },
    { 12, "ja",      3,  "Japanese"            },
    { 13, "ko",      12, "Korean"              },
    { 14, "zh-Hant", 10, "Chinese Traditional" },
    { 15, "zh-Hans", 11, "Chinese Simplified"  },
};
static const int kLanguageCount = (int)(sizeof(kLanguages) / sizeof(kLanguages[0]));

// Lookup localized language display name by 1-based obj_languagechoose slot / [lanN] token id.
// Speaks in the currently active game language (defaults to English).
static inline const char* GetLanguageName(int pickerSlot) {
    if (pickerSlot >= 1 && pickerSlot <= kLanguageCount) {
        return TrLanguageDisplayName(pickerSlot);
    }
    return nullptr;
}

// Lookup LanguageInfo by global.language string code (e.g. "de", "zh-Hant").
static inline const LanguageInfo* FindLanguageByCode(const char* code) {
    if (!code || !code[0]) return nullptr;
    for (int i = 0; i < kLanguageCount; i++) {
        if (std::strcmp(kLanguages[i].code, code) == 0) return &kLanguages[i];
    }
    return nullptr;
}

// Lookup localized display name by global.language string code.
static inline const char* GetLanguageNameByCode(const char* code) {
    const LanguageInfo* info = FindLanguageByCode(code);
    return info ? TrLanguageDisplayName(info->pickerSlot) : nullptr;
}

// Lookup 0-based CSV column index by global.language string code (defaults to 2 = English).
static inline int GetLanguageCsvColByCode(const char* code) {
    const LanguageInfo* info = FindLanguageByCode(code);
    return info ? info->csvCol : 2;
}

// ---------------------------------------------------------------------------
// Blacksmith artifact socketing/unsocketing/upgrading costs & slot formatting
// Verified against gml_Object_obj_bsupgrade_Draw_64 and KeyPress_69.
// ---------------------------------------------------------------------------

// Brimstone cost to socket into 1-based slot index (slots 1..8 have fixed costs;
// slot 9 Nether Slot varies by stone rarity * 250 and returns 0 here so callers read live .cost).
static inline int BlacksmithSocketSlotCost(int slotSelected) {
    if (slotSelected == 1 || slotSelected == 2) return 100;
    if (slotSelected == 3 || slotSelected == 4) return 2500;
    if (slotSelected == 5 || slotSelected == 6) return 5000;
    if (slotSelected == 7)                      return 10000;
    if (slotSelected == 8)                      return 25000;
    return 0;
}

// Brimstone cost to unsocket 1-based slot index (slot 1 is innate and cannot be unsocketed;
// empty slots cannot be unsocketed; filled slots 2+ cost a flat 1000 Brimstone).
static inline int BlacksmithUnsocketSlotCost(int slotSelected, bool isEmpty) {
    if (slotSelected <= 1 || isEmpty) return 0;
    return 1000;
}

// Brimstone cost to upgrade an artifact at the given tier/awakened state
// (exact parity with obj_bsupgrade_Draw_64: 250 / 500 / 750 / 1000 / 5000 / 25000, or 0 if max awakened).
static inline int BlacksmithUpgradeCost(int tier, bool awakened) {
    if (tier < 10) return 250;
    if (tier < 20) return 500;
    if (tier < 30) return 750;
    if (tier < 40) return 1000;
    if (tier < 50) return 5000;
    if (tier == 50 && !awakened) return 25000;
    return 0;
}

// Extract the 1-based line from raw inv_ArtifactStatString() output (matching GameMaker's str_split on "\n").
static inline std::string ExtractNthArtifactSlotLine(const std::string& rawStatString, int slot1Based) {
    if (slot1Based < 1 || rawStatString.empty()) return std::string();
    int cur = 0;
    size_t pos = 0;
    while (pos <= rawStatString.size()) {
        size_t nl = rawStatString.find('\n', pos);
        size_t end = (nl == std::string::npos) ? rawStatString.size() : nl;
        std::string line = rawStatString.substr(pos, end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        size_t lead = 0;
        while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) lead++;
        if (lead > 0) line.erase(0, lead);
        if (!line.empty()) {
            ++cur;
            if (cur == slot1Based) return line;
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return std::string();
}

// True when a cleaned artifact slot string represents an empty slot (localized or English).
static inline bool IsArtifactSlotEmptyText(const std::string& slotText,
                                           const std::vector<std::string>& localizedEmptyLabels) {
    if (slotText.empty()) return false;
    for (const std::string& lbl : localizedEmptyLabels) {
        if (!lbl.empty() && (slotText == lbl || slotText.find(lbl) != std::string::npos))
            return true;
    }
    // English fallback in case lcz() wasn't available
    if (slotText.find("Empty Stat Slot")   != std::string::npos ||
        slotText.find("Empty Trick Slot")  != std::string::npos ||
        slotText.find("Empty Trait Slot")  != std::string::npos ||
        slotText.find("Empty Spell Slot")  != std::string::npos ||
        slotText.find("Empty Nether Slot") != std::string::npos) {
        return true;
    }
    return false;
}

// Combine an artifact's header ("Sword (Tier: 3)"), live stats/slots ("12% Attack, (Empty Stat Slot)"),
// and optional trailing info ("Equipped to X" or comparison text) without duplicating text or punctuation.
static inline std::string FormatArtifactReadout(const std::string& header,
                                                const std::string& statsText,
                                                const std::string& extraDetail = std::string()) {
    auto trimTrail = [](std::string s) {
        while (!s.empty() && (s.back() == ',' || s.back() == '.' || s.back() == ' '))
            s.pop_back();
        return s;
    };
    std::string out = trimTrail(header);
    std::string stats = trimTrail(statsText);
    std::string extra = trimTrail(extraDetail);
    if (!stats.empty() && out.find(stats) == std::string::npos) {
        if (!out.empty()) out += ". ";
        out += stats;
    }
    if (!extra.empty() && out.find(extra) == std::string::npos) {
        if (!out.empty()) out += ". ";
        out += extra;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Combat class matchups, Knowledge-gated enemy health bars, and debuff resistance
// Verified against gml_Script_bc_ClassGetMatchup, gml_Script_bc_TargetSingleEnemy,
// gml_Object_obj_creature_Draw_64, and gml_Object_obj_inspect_Draw_64.
// ---------------------------------------------------------------------------

// Exact parity with gml_Script_bc_ClassGetMatchup(attackerClass, defenderClass):
//   Life > Death > Chaos > Sorcery > Nature > Life
// Returns:
//    1  -> attacker is strong against defender (deals increased damage, [battle_damageincreased])
//    0  -> attacker is weak against defender   (deals reduced damage,   [battle_damagedecreased])
//   -1  -> neutral (or unrecognized class)
static inline int BattleClassMatchup(const char* attackerClass, const char* defenderClass) {
    if (!attackerClass || !defenderClass || !attackerClass[0] || !defenderClass[0]) return -1;
    auto toIdx = [](const char* s) -> int {
        std::string lo;
        for (const char* p = s; *p; ++p) {
            char c = *p;
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            lo += c;
        }
        if (lo == "life")    return 0;
        if (lo == "death")   return 1;
        if (lo == "chaos")   return 2;
        if (lo == "sorcery") return 3;
        if (lo == "nature")  return 4;
        return -1;
    };
    int a = toIdx(attackerClass);
    int d = toIdx(defenderClass);
    if (a < 0 || d < 0) return -1;
    if ((a + 1) % 5 == d) return 1; // strong: Life->Death->Chaos->Sorcery->Nature->Life
    if ((d + 1) % 5 == a) return 0; // weak:   reverse cycle
    return -1;
}

// Localized label for a BattleClassMatchup() result (1 = Increased damage, 0 = Reduced damage, -1 = "").
static inline const char* BattleClassMatchupLabel(int matchup) {
    if (matchup == 1) return Tr(MSTR_BATTLE_INCREASED_DAMAGE);
    if (matchup == 0) return Tr(MSTR_BATTLE_REDUCED_DAMAGE);
    return "";
}

// Detect [battle_damageincreased] / [battle_damagedecreased] tag in raw obj_floatingtext.text.
// Returns 1 (increased), 0 (reduced), or -1 (neutral).
static inline int BattleFloatingDamageMatchup(const char* rawText) {
    if (!rawText || !rawText[0]) return -1;
    if (strstr(rawText, "[battle_damageincreased]") != nullptr) return 1;
    if (strstr(rawText, "[battle_damagedecreased]") != nullptr) return 0;
    return -1;
}

// Enemy battlefield Health Bar percentage (matching obj_creature_Draw_64's shown_hp / hpmax bar).
// Returns -1 when hp/hpmax invalid, 0 when dead (hp <= 0), 100 when full (hp >= hpmax),
// and 1..99 for partial health so a living creature never rounds down to 0% or up to 100%.
static inline int BattleHealthBarPercent(double hp, double hpmax) {
    if (hpmax <= 0.0 || hp < 0.0) return -1;
    if (hp <= 0.0) return 0;
    if (hp >= hpmax) return 100;
    int pct = (int)((hp * 100.0 / hpmax) + 0.5);
    if (pct < 1) pct = 1;
    if (pct > 99) pct = 99;
    return pct;
}

// Map a debuff condition ID (cid) to its L_RESISTANT_* localization key when crit.resistant is true.
// Exact 7 IDs verified from gml_Object_obj_inspect_Draw_64 (0x146F62C24..0x146F62F44).
static inline const char* ResistantDebuffLczKey(int cid) {
    switch (cid) {
        case 21: return "L_RESISTANT_FROZEN";
        case 23: return "L_RESISTANT_SCORN";
        case 24: return "L_RESISTANT_SILENCE";
        case 25: return "L_RESISTANT_SLEEP";
        case 26: return "L_RESISTANT_SNARED";
        case 27: return "L_RESISTANT_STONE";
        case 33: return "L_RESISTANT_BLEED";
        default: return nullptr;
    }
}

// Format a combat target or inspect creature header with exact sighted-player parity:
//  - Detailed Inspect (isInspectSheet = true): always shows Level, Class, Race, and exact HP (X of Y).
//  - Allies during target selection: shows Level, Class, and exact HP (always visible on party HUD).
//  - Enemies during target selection (isEnemy && !isInspectSheet):
//      * Level is shown ONLY in Inspect target mode (showEnemyLevel = true, matching L_B_ISLEVEL).
//      * Health is hidden unless enemyKnowledgeUnlocked is true (matching obj_creature_Draw_64),
//        and when unlocked shows Health Bar percentage (HP N%), not exact HP numbers.
//      * Class matchup (1 = Increased damage, 0 = Reduced damage) is spoken when targeting an enemy
//        for Attack or Cast.
static inline std::string FormatBattleTargetHeader(
    bool isEnemy,
    const std::string& name,
    int level,
    const std::string& displayClass,
    const std::string& race,
    bool dead,
    double hp,
    double hpmax,
    bool isInspectSheet,
    bool showEnemyLevel,
    bool enemyKnowledgeUnlocked,
    int classMatchup)
{
    std::string out = std::string(Tr(isEnemy ? MSTR_WORD_ENEMY : MSTR_WORD_ALLY)) + " " +
                      (name.empty() ? std::string(Tr(MSTR_WORD_CREATURE)) : name);

    bool includeLevel = (!isEnemy || isInspectSheet || showEnemyLevel);
    if (includeLevel && level >= 1) {
        out += ", " + std::string(Tr(MSTR_WORD_LEVEL)) + " " + std::to_string(level);
    }
    if (!displayClass.empty()) {
        out += ", " + displayClass;
    }
    if (isInspectSheet && !race.empty()) {
        out += ", " + race;
    }

    if (dead) {
        out += ", " + std::string(Tr(MSTR_WORD_DEAD)) + ".";
    } else if (!isEnemy || isInspectSheet) {
        if (hpmax > 0) {
            out += ", " + std::string(Tr(MSTR_WORD_HP)) + " " + TrPosOf((int)hp, (int)hpmax) + ".";
        } else if (hp >= 0) {
            out += ", " + std::string(Tr(MSTR_WORD_HP)) + " " + std::to_string((long long)hp) + ".";
        } else {
            out += ".";
        }
    } else if (enemyKnowledgeUnlocked) {
        int pct = BattleHealthBarPercent(hp, hpmax);
        if (pct >= 0) {
            out += ", " + std::string(Tr(MSTR_WORD_HP)) + " " + std::to_string(pct) + "%.";
        } else {
            out += ".";
        }
    } else {
        out += ".";
    }

    if (isEnemy && !isInspectSheet && !dead) {
        const char* matchupLbl = BattleClassMatchupLabel(classMatchup);
        if (matchupLbl && matchupLbl[0]) {
            out += " " + std::string(matchupLbl) + ".";
        }
    }

    return out;
}

// ============================================================
// Game Macro Token Validation & Resolved-Macro Speech Cleaning
// ============================================================

// Validate a bare game token (e.g. "CONDNAME_DEBUFF_CURSED", "ACTION_attacks",
// "RACE_Diabolic Horde", "L_EMPTY_STAT_SLOT") before passing to lcz() or process_all_macros().
static inline bool IsValidGameTokenKey(const char* tok, size_t len) {
    if (!tok || len == 0 || len > 46) return false;
    bool hasAlphaNum = false;
    for (size_t i = 0; i < len; ++i) {
        char c = tok[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == ' ' || c == '-' || c == '\'';
        if (!ok) return false;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            hasAlphaNum = true;
    }
    return hasAlphaNum;
}

// Clean a raw string returned by gml_Script_process_all_macros / process_complex_macros / lcz
// for a single resolved token (e.g. "[#ff5555][stat_b_cursed] 诅咒[c_white]" -> "诅咒",
// "[c_gold][stat_atk] 攻击[c_white]" -> "攻击", "[resource_brimstone] 硫磺" -> "硫磺").
// Strips [...] and <...> Scribble tags WITHOUT expanding inline icon tags so the game's own
// localized label right after the icon is never duplicated. Rejects unexpanded/error outputs.
static inline std::string CleanResolvedMacroText(const char* raw) {
    if (!raw || !raw[0]) return std::string();
    std::string s(raw);
    if (s == "undefined" || s == "0") return std::string();
    if (s.rfind("ERROR_LANG_", 0) == 0) return std::string();
    if (s.find('{') != std::string::npos) return std::string();

    std::string out;
    out.reserve(s.size());
    const char* p = s.c_str();
    while (*p) {
        if (*p == '[') {
            const char* close = strchr(p, ']');
            if (close && (close - p) < 48) {
                p = close + 1;
                continue;
            }
        }
        if (*p == '<') {
            const char* close = strchr(p, '>');
            if (close && (close - p) < 12) {
                p = close + 1;
                continue;
            }
        }
        if (*p == '\\' && p[1] == 'n') {
            p += 2;
            while (*p == '\\' && p[1] == 'n') p += 2;
            if (!out.empty() && out.back() != ' ' && out.back() != ',') {
                char prev = out.back();
                if (prev == '.' || prev == '!' || prev == '?' || prev == ':' || prev == ';')
                    out.push_back(' ');
                else
                    out += ", ";
            }
            continue;
        }
        if (*p == '\n' || *p == '\r') {
            if (*p == '\n') {
                while (*p == '\n' || *p == '\r') p++;
                if (!out.empty() && out.back() != ' ' && out.back() != ',') {
                    char prev = out.back();
                    if (prev == '.' || prev == '!' || prev == '?' || prev == ':' || prev == ';')
                        out.push_back(' ');
                    else
                        out += ", ";
                }
            } else {
                p++;
            }
            continue;
        }
        if (*p == ' ' || *p == '\t') {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
            p++;
            continue;
        }
        out.push_back(*p++);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
    size_t start = 0;
    while (start < out.size() && (out[start] == ' ' || out[start] == '\t')) start++;
    if (start > 0) out.erase(0, start);
    return out;
}

// ============================================================
// Multi-Instance Visibility & Decorations Menu State Helpers
// Verified from scr_DecorationInteract (0x60458e3), obj_library_beastiary_KeyPress_81/69,
// obj_decorationmenu_Create_0/Step_0/Draw_64/KeyPress_81 in SiralimUltimate.exe.
// ============================================================

// Scan multi-instance objects that stay alive hidden with showme=0 (e.g. Summoning Brazier's
// obj_library_beastiary, which scr_DecorationInteract creates without destroying older hidden
// copies, and multi-bookshelf obj_library). Scans newest-to-oldest up to maxScan entries so the
// newly opened visible instance at index count-1 is found immediately even after dozens/hundreds
// of opens, while still finding older instances whose showme toggled back to true.
template <typename Fn>
static inline int SelectNewestVisibleIndex(int count, int maxScan, Fn isVisible) {
    if (count <= 0) return -1;
    if (maxScan <= 0) maxScan = count;
    int minIdx = (count > maxScan) ? (count - maxScan) : 0;
    for (int n = count - 1; n >= minIdx; --n) {
        if (isVisible(n)) return n;
    }
    return -1;
}

// obj_decorationmenu state values verified from Create_0 / Step_0 / KeyPress_81:
//   state 0 = Main Decorations Menu (15 items)
//   state 1 = Add Decoration categories (14 items)
//   state 3 = Reset Castle Layout confirmation (2 items)
static inline const char* DecMenuStateSubheaderKey(int state) {
    if (state == 1) return "L_MENU_DEC_ADD_DECORATION";
    if (state == 3) return "L_MENU_DEC_RESETCASTLE";
    return nullptr;
}

static inline const char* DecMenuStateSubheaderFallback(int state) {
    if (state == 1) return "Add Decoration";
    if (state == 3) return "Reset Castle Layout";
    return "";
}

// Structural node ID for obj_decorationmenu. Includes `state` so transitioning between
// states while both cursors sit on slot 1 (e.g. state 0 "Add Decoration" -> state 1 "Altars")
// always produces a distinct node ID and cleanly re-announces the new submenu.
static inline std::string DecMenuNodeId(const char* prefix, int state, int page, int sel, int onPage) {
    std::string pre = prefix ? prefix : "";
    if (onPage < 1) return pre + std::to_string(state) + ":empty";
    return pre + std::to_string(state) + ":" + std::to_string(page) + ":" + std::to_string(sel);
}

// obj_decorationmenu_Step_0 appends "[yellowstar]" to the active walk-speed option
// (Double Walk Speed vs Normal Walk Speed).
static inline bool DecMenuRowHasCurrentStar(const char* rawText) {
    return rawText && strstr(rawText, "[yellowstar]") != nullptr;
}

// ============================================================
// On-Demand Detail Sections (Ctrl+1..4, Ctrl+0 — rebindable)
// Lets players jump directly to a single section of long readouts:
//   Items / Blacksmith / Enchanter / Artifacts / Shops:
//     1 = Description / Tooltip, 2 = Quantity / Tier / Owner, 3 = Cost, 4 = Name
//   Creature Sheets / Bestiary / Summoning Brazier / Battle Inspect / Stable / Level Match:
//     1 = Identity (Name/Level/Class/Race/Personality), 2 = Traits, 3 = Stats, 4 = Extra info
// ============================================================

struct DetailSection {
    std::string label;
    std::string text;
};

struct DetailSections {
    bool supported = false;
    DetailSection slots[4]; // 0..3 correspond to Detail Section 1..4

    void Set(int slot1Based, const std::string& label, const std::string& text) {
        if (slot1Based < 1 || slot1Based > 4) return;
        supported = true;
        slots[slot1Based - 1].label = label;
        slots[slot1Based - 1].text  = text;
    }

    bool HasAnyContent() const {
        if (!supported) return false;
        for (int i = 0; i < 4; ++i) {
            if (!slots[i].text.empty()) return true;
        }
        return false;
    }
};

// Format spoken output for a single detail section key (slot1Based = 1..4).
static inline std::string FormatDetailSectionSpoken(const DetailSections& ds, int slot1Based) {
    if (!ds.supported) return std::string(Tr(MSTR_DSEC_NONE_ON_SCREEN));
    if (slot1Based < 1 || slot1Based > 4) return std::string(Tr(MSTR_DSEC_NOT_AVAIL));
    const DetailSection& sec = ds.slots[slot1Based - 1];
    if (!sec.text.empty()) return sec.text;
    if (!sec.label.empty()) return sec.label + ": " + std::string(Tr(MSTR_DSEC_NOT_AVAIL));
    return std::string(Tr(MSTR_DSEC_NOT_AVAIL));
}

// Format spoken output for "List detail sections on screen" (default Ctrl+0), using the user's
// actual live keybinding names (keyNames[0..3] for Detail Section 1..4).
static inline std::string FormatDetailSectionListSpoken(const DetailSections& ds,
                                                        const std::string keyNames[4]) {
    if (!ds.supported) return std::string(Tr(MSTR_DSEC_NONE_ON_SCREEN));
    std::string out;
    for (int i = 0; i < 4; ++i) {
        if (ds.slots[i].label.empty() && ds.slots[i].text.empty()) continue;
        if (!out.empty()) out += ", ";
        std::string kn = (keyNames && !keyNames[i].empty())
            ? keyNames[i]
            : ("Ctrl + " + std::to_string(i + 1));
        out += kn + ": " + ds.slots[i].label;
    }
    if (out.empty()) return std::string(Tr(MSTR_DSEC_NONE_ON_SCREEN));
    out += ".";
    return out;
}

// ============================================================
// Navigation Turn / Route Prompt Formatting (Stereo vs Mono)
// ============================================================

// Format a spoken navigation direction prompt:
//  - Stereo mode (monoMode == false): "Go <dir>" (MSTR_POI_GO_DIR)
//  - Mono / Turn Tones mode (monoMode == true): direction-first with straight-leg step count
//    "<dir> <steps>" (MSTR_POI_DIR_STEPS, e.g. "south 4"), falling back to "<dir>" if legSteps <= 0.
static inline std::string FormatGuideDirectionSpoken(const char* dir, int legSteps, bool monoMode) {
    if (!dir || !dir[0] || strcmp(dir, "here") == 0) return "";
    const char* locDir = TrDir(dir);
    if (!monoMode) {
        return TrFmt(MSTR_POI_GO_DIR, locDir);
    }
    if (legSteps > 0) {
        return TrFmt(MSTR_POI_DIR_STEPS, locDir, std::to_string(legSteps));
    }
    return std::string(locDir);
}

// ============================================================
// Notifications Screen (obj_notifications — opened via F or Menu)
// Verified against gml_Object_obj_notifications_Create_0/Destroy_0/Draw_64/KeyPress_70/KeyPress_81,
// gml_Script_scr_NotificationAdd, and gml_Script_scr_NotificationText:
//  - global.notifications is a count-at-0 array (cap 23): [1] = newest, [N] = oldest.
//  - Each entry is an obj_notification instance with .datetime, .read (0=unread, 1=read).
//  - Closing obj_notifications marks all obj_notification instances read = true.
// ============================================================

static constexpr int kMaxNotificationsCap = 23;

// Header for obj_notifications: uses L_MENU_NOTIFICATIONS_UNREAD ("Notifications ({1})") when
// unreadCount > 0, or L_MENU_NOTIFICATIONS ("Notifications") when all are read / empty.
static inline std::string FormatNotificationsHeader(const std::string& baseTitle,
                                                    const std::string& unreadTpl,
                                                    int unreadCount) {
    std::string title = baseTitle.empty() ? std::string("Notifications") : baseTitle;
    if (unreadCount <= 0) return title;
    std::string cnt = std::to_string(unreadCount);
    size_t ph = unreadTpl.find("{1}");
    if (ph != std::string::npos) {
        std::string out = unreadTpl;
        out.replace(ph, 3, cnt);
        return out;
    }
    return title + " (" + cnt + ")";
}

// Format a single notification entry in screen-reader-friendly order:
//   Unread -> "<New>. <body>. <datetime>"
//   Read   -> "<body>. <datetime>"
// Puts the message ahead of the timestamp so rapid arrowing speaks the event immediately.
static inline std::string FormatNotificationRow(const std::string& body,
                                                const std::string& datetime,
                                                bool isUnread,
                                                const std::string& newLabel) {
    auto trim = [](std::string s) {
        size_t a = 0;
        while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
        size_t b = s.size();
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
        return s.substr(a, b - a);
    };
    std::string b = trim(body);
    std::string d = trim(datetime);
    if (b.empty() && d.empty()) return std::string();

    std::string out;
    if (isUnread) {
        std::string tag = trim(newLabel);
        if (tag.empty()) tag = "New";
        out = EndWithPeriod(tag);
        if (!b.empty() || !d.empty()) out += " ";
    }
    if (!b.empty()) {
        out += b;
    }
    if (!d.empty()) {
        if (!out.empty()) {
            out = EndWithPeriod(out) + " " + d;
        } else {
            out = d;
        }
    }
    return out;
}

// Compute the next 1-based cursor index for the notifications list (1 = newest, count = oldest).
// action: 1 = Up (-1), 2 = Down (+1), 3 = Left/PgUp (-5), 4 = Right/PgDn (+5), 5 = Home (1), 6 = End (count).
static inline int StepNotificationCursor(int curIdx, int count, int action) {
    if (count <= 0) return 0;
    if (curIdx < 1) curIdx = 1;
    if (curIdx > count) curIdx = count;
    switch (action) {
        case 1: return (curIdx > 1) ? (curIdx - 1) : 1;
        case 2: return (curIdx < count) ? (curIdx + 1) : count;
        case 3: return (curIdx > 5) ? (curIdx - 5) : 1;
        case 4: return (curIdx + 5 < count) ? (curIdx + 5) : count;
        case 5: return 1;
        case 6: return count;
        default: return curIdx;
    }
}

// Achievements browser (obj_achievemenu):
// Verified from obj_achievemenu_Draw_64 (9 achievements per page) and obj_menu_KeyPress_83/87:
// obj_menu keeps handling Up/Down (W/S/mapW/mapS) while obj_achievemenu is open to swap categories,
// which collides with a screen-reader cursor browsing achievements inside the opened category.
static const int kAchieveItemsPerPage = 9;

// Returns true when WndProc should swallow a bare WM_KEYDOWN for Up/Down/W/S/mapW/mapS so
// obj_menu does not switch categories behind obj_achievemenu. Modifier combos, Left/Right/A/D,
// Q/Escape, and all other keys are never swallowed.
static inline bool ShouldSwallowAchieveNavKey(bool achieveActive, int vk,
                                              bool ctrl, bool shift, bool alt,
                                              int mapW, int mapS) {
    if (!achieveActive || ctrl || shift || alt) return false;
    if (vk == 0x26 || vk == 0x28 || vk == 'W' || vk == 'S') return true; // VK_UP, VK_DOWN, W, S
    if (mapW >= 8 && mapW <= 254 && vk == mapW) return true;
    if (mapS >= 8 && mapS <= 254 && vk == mapS) return true;
    return false;
}

// 1-based visual page number in obj_achievemenu for a 1-based achievement index (9 per page).
static inline int AchievePageForIndex(int idx1Based, int total) {
    if (total <= 0) return 1;
    if (idx1Based < 1) idx1Based = 1;
    if (idx1Based > total) idx1Based = total;
    return ((idx1Based - 1) / kAchieveItemsPerPage) + 1;
}

// Next 1-based cursor index in obj_achievemenu.
// action: 1 = Up (-1), 2 = Down (+1), 4 = Home (1), 5 = End (total), 6 = PageUp (-9), 7 = PageDown (+9).
static inline int StepAchieveCursor(int curIdx, int total, int action) {
    if (total <= 0) return 0;
    if (curIdx < 1) curIdx = 1;
    if (curIdx > total) curIdx = total;
    switch (action) {
        case 1: return (curIdx > 1) ? (curIdx - 1) : 1;
        case 2: return (curIdx < total) ? (curIdx + 1) : total;
        case 4: return 1;
        case 5: return total;
        case 6: return (curIdx > kAchieveItemsPerPage) ? (curIdx - kAchieveItemsPerPage) : 1;
        case 7: return (curIdx + kAchieveItemsPerPage < total) ? (curIdx + kAchieveItemsPerPage) : total;
        default: return curIdx;
    }
}

// Format a single uninterrupted spoken utterance for an achievement entry, optionally prefixed
// with a one-shot page announcement ("Page X of Y, <item>, N of total").
static inline std::string FormatAchieveBrowserLine(const std::string& itemText,
                                                   int focus, int total,
                                                   const std::string& pagePrefix = std::string()) {
    std::string body = itemText.empty()
        ? TrFmt(MSTR_ACHIEVEMENT_NUM, std::to_string(focus))
        : itemText;
    std::string out;
    if (!pagePrefix.empty()) out = pagePrefix + ", " + body;
    else out = body;
    if (total > 1) out += ", " + TrPosOf(focus, total);
    return out;
}
