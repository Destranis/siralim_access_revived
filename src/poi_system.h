// poi_system.h — Point of Interest discovery, categorization, and cycling
// Cycles through nearby objects with [ ] keys, announces direction/distance

#pragma once
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "mod_i18n.h"

// ============================================================
// Decoration name lookup — maps .did values to localized names
// ============================================================

#define MAX_DECORATION_NAMES 3000
#define MAX_DEC_NAME_LEN 128

static char g_decorationNames[MAX_DECORATION_NAMES][MAX_DEC_NAME_LEN];
static char g_decorationNamesEn[MAX_DECORATION_NAMES][MAX_DEC_NAME_LEN];
static int  g_decorationNameCount = 0;
static bool g_decorationNamesLoaded = false;
static int  g_decorationNamesLangCol = -1;

// Load decoration names from localization/decorations.csv using the current language column
// (with English fallback + canonical English table for NPC/interact-point matching).
// CSV format: Tag,Notes,English,Japanese,...
// did is 1-based: did=1 -> first data row
static void LoadDecorationNames() {
    int langCol = GetLanguageColumn();
    if (g_decorationNamesLoaded && g_decorationNamesLangCol == langCol) return;
    g_decorationNamesLoaded = true;
    g_decorationNamesLangCol = langCol;
    g_decorationNameCount = 0;

    // Get game directory from exe path
    char csvPath[MAX_PATH];
    GetModuleFileNameA(NULL, csvPath, MAX_PATH);
    char* lastSlash = strrchr(csvPath, '\\');
    if (lastSlash) {
        strcpy(lastSlash + 1, "localization\\decorations.csv");
    }

    FILE* f = fopen(csvPath, "r");
    if (!f) {
        LogMsg("[DEC] Failed to open decorations.csv at: %s", csvPath);
        return;
    }

    char line[4096];
    int lineNum = 0;
    while (fgets(line, sizeof(line), f) && g_decorationNameCount < MAX_DECORATION_NAMES) {
        lineNum++;
        if (lineNum == 1) continue; // skip header

        char enBuf[MAX_DEC_NAME_LEN];
        char locBuf[MAX_DEC_NAME_LEN];
        enBuf[0] = '\0';
        locBuf[0] = '\0';

        ExtractCsvColumn(line, 2, enBuf, sizeof(enBuf));
        if (!ExtractCsvColumn(line, langCol, locBuf, sizeof(locBuf)) || locBuf[0] == '\0') {
            strncpy(locBuf, enBuf, sizeof(locBuf) - 1);
            locBuf[sizeof(locBuf) - 1] = '\0';
        }

        strncpy(g_decorationNamesEn[g_decorationNameCount], enBuf, MAX_DEC_NAME_LEN - 1);
        g_decorationNamesEn[g_decorationNameCount][MAX_DEC_NAME_LEN - 1] = '\0';
        strncpy(g_decorationNames[g_decorationNameCount], locBuf, MAX_DEC_NAME_LEN - 1);
        g_decorationNames[g_decorationNameCount][MAX_DEC_NAME_LEN - 1] = '\0';
        g_decorationNameCount++;
    }

    fclose(f);
    LogMsg("[DEC] Loaded %d decoration names from CSV (col=%d)", g_decorationNameCount, langCol);
}

// Look up localized decoration name by did (1-based index)
static const char* GetDecorationName(int did) {
    if (!g_decorationNamesLoaded || g_decorationNamesLangCol != GetLanguageColumn()) LoadDecorationNames();
    int idx = did - 1; // did is 1-based
    if (idx >= 0 && idx < g_decorationNameCount && g_decorationNames[idx][0]) {
        return g_decorationNames[idx];
    }
    return NULL;
}

// Look up canonical English decoration name by did (1-based index)
static const char* GetDecorationNameEn(int did) {
    if (!g_decorationNamesLoaded || g_decorationNamesLangCol != GetLanguageColumn()) LoadDecorationNames();
    int idx = did - 1;
    if (idx >= 0 && idx < g_decorationNameCount && g_decorationNamesEn[idx][0]) {
        return g_decorationNamesEn[idx];
    }
    return NULL;
}

// Find canonical English decoration name by matching a live localized name from scr_DecorationName(did).
// Avoids row-number drift in decorations.csv (e.g., did=1100 Nether Shop, did=1266 Tome of Credits).
static const char* FindCanonicalDecorationNameByLocalized(const char* locName) {
    if (!locName || !locName[0]) return NULL;
    if (!g_decorationNamesLoaded || g_decorationNamesLangCol != GetLanguageColumn()) LoadDecorationNames();
    for (int i = 0; i < g_decorationNameCount; i++) {
        if (g_decorationNames[i][0] && strcmp(g_decorationNames[i], locName) == 0) {
            return g_decorationNamesEn[i][0] ? g_decorationNamesEn[i] : g_decorationNames[i];
        }
    }
    for (int i = 0; i < g_decorationNameCount; i++) {
        if (g_decorationNamesEn[i][0] && _stricmp(g_decorationNamesEn[i], locName) == 0) {
            return g_decorationNamesEn[i];
        }
    }
    return NULL;
}

// ============================================================
// NPC Interaction Point Learning
// Records the player's position when NPC dialog triggers.
// Used to guide the beacon to the actual interaction spot.
// Persists to a file so it carries across sessions.
// ============================================================

struct NPCInteractPoint {
    char name[48];      // NPC/decoration name (e.g., "Menagerie", "Blacksmith")
    double x, y;        // player position when interaction triggered
    int face;           // player facing (degrees) at that moment, -1 = unknown (older files)
};

#define MAX_INTERACT_POINTS 32
static NPCInteractPoint g_interactPoints[MAX_INTERACT_POINTS];
static int g_interactPointCount = 0;
static bool g_interactPointsLoaded = false;

static const char* GetInteractPointsPath() {
    static char path[MAX_PATH] = "";
    if (!path[0]) {
        GetModuleFileNameA(NULL, path, MAX_PATH);
        char* lastSlash = strrchr(path, '\\');
        if (lastSlash) strcpy(lastSlash + 1, "npc_interact_points.txt");
    }
    return path;
}

static void LoadInteractPoints() {
    if (g_interactPointsLoaded) return;
    g_interactPointsLoaded = true;

    FILE* f = fopen(GetInteractPointsPath(), "r");
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f) && g_interactPointCount < MAX_INTERACT_POINTS) {
        // Format: Name,X,Y
        char* comma1 = strchr(line, ',');
        if (!comma1) continue;
        char* comma2 = strchr(comma1 + 1, ',');
        if (!comma2) continue;

        *comma1 = '\0';
        *comma2 = '\0';

        NPCInteractPoint& pt = g_interactPoints[g_interactPointCount];
        strncpy(pt.name, line, sizeof(pt.name) - 1);
        pt.name[sizeof(pt.name) - 1] = '\0';
        pt.x = atof(comma1 + 1);
        pt.y = atof(comma2 + 1);
        char* comma3 = strchr(comma2 + 1, ',');   // optional 4th field: facing
        pt.face = comma3 ? atoi(comma3 + 1) : -1;
        g_interactPointCount++;
    }
    fclose(f);
    LogMsg("[NPC-IP] Loaded %d interaction points from file", g_interactPointCount);
}

static void SaveInteractPoints() {
    FILE* f = fopen(GetInteractPointsPath(), "w");
    if (!f) return;
    for (int i = 0; i < g_interactPointCount; i++) {
        fprintf(f, "%s,%.0f,%.0f,%d\n", g_interactPoints[i].name, g_interactPoints[i].x, g_interactPoints[i].y,
                g_interactPoints[i].face);
    }
    fclose(f);
}

// Record an interaction point for an NPC (updates existing or adds new)
static void LearnInteractPoint(const char* npcName, double playerX, double playerY, int face = -1) {
    if (!npcName || !npcName[0]) return;
    if (!g_interactPointsLoaded) LoadInteractPoints();

    // Update existing entry
    for (int i = 0; i < g_interactPointCount; i++) {
        if (_stricmp(g_interactPoints[i].name, npcName) == 0) {
            g_interactPoints[i].x = playerX;
            g_interactPoints[i].y = playerY;
            g_interactPoints[i].face = face;
            SaveInteractPoints();
            DebugLog("[NPC-IP] Updated: %s -> (%.0f, %.0f)", npcName, playerX, playerY);
            return;
        }
    }

    // Add new entry
    if (g_interactPointCount < MAX_INTERACT_POINTS) {
        NPCInteractPoint& pt = g_interactPoints[g_interactPointCount];
        strncpy(pt.name, npcName, sizeof(pt.name) - 1);
        pt.name[sizeof(pt.name) - 1] = '\0';
        pt.x = playerX;
        pt.y = playerY;
        pt.face = face;
        g_interactPointCount++;
        SaveInteractPoints();
        DebugLog("[NPC-IP] Learned: %s -> (%.0f, %.0f)", npcName, playerX, playerY);
    }
}

// Look up learned interaction point for an NPC, returns true if found.
// Matches exact name ("Everett", "Menagerie") AND the function suffix or character prefix of
// "Character, Function" display names (e.g. "Nortah, Menagerie" -> "Menagerie" or "Nortah").
static bool GetInteractPoint(const char* npcName, double& outX, double& outY, int* outFace = NULL) {
    if (!npcName || !npcName[0]) return false;
    if (!g_interactPointsLoaded) LoadInteractPoints();

    const char* comma = strstr(npcName, ", ");
    const char* suffix = comma ? (comma + 2) : NULL;
    size_t prefixLen = comma ? (size_t)(comma - npcName) : 0;

    for (int i = 0; i < g_interactPointCount; i++) {
        const char* saved = g_interactPoints[i].name;
        if (_stricmp(saved, npcName) == 0 ||
            (suffix && _stricmp(saved, suffix) == 0) ||
            (prefixLen > 0 && strlen(saved) == prefixLen && _strnicmp(saved, npcName, prefixLen) == 0)) {
            outX = g_interactPoints[i].x;
            outY = g_interactPoints[i].y;
            if (outFace) *outFace = g_interactPoints[i].face;
            return true;
        }
    }
    return false;
}

// Map dialog speaker names (English or localized) to canonical English POI/NPC names
// for npc_interact_points.txt matching across all 15 languages.
static const char* MapSpeakerToNPC(const char* speaker) {
    if (!speaker || !speaker[0]) return NULL;
    struct { const char* npcEn; const char* canonical; } speakers[] = {
        { "Sabon",     "Blacksmith" },
        { "Nortah",    "Menagerie" },
        { "Rhea",      "Enchanter" },
        { "Castor",    "Fusion Lab" },
        { "Ned",       "Nether Shop" },
        { "Elize",     "Reliquary" },
        { "Reid",      "Arena" },
        { "Everett",   "Everett" },
        { "Caliban",   "Caliban" },
        { "Hebron",    "Hebron" },
        { "Damaos",    "Damaos" },
        { "Riddle",    "Chaos Guild" },
        { "Jahithber", "Death Guild" },
        { "Jerd",      "Life Guild" },
        { "Nettle",    "Nature Guild" },
        { "Brevik",    "Sorcery Guild" },
        { "Stinky",    "Slot Machine" },
        { "Frisky",    "Scratch Card" },
        { "Sleezy",    "Keno" },
        { "Spicy",     "Board Game" },
    };
    for (int i = 0; i < (int)(sizeof(speakers) / sizeof(speakers[0])); i++) {
        if (_stricmp(speaker, speakers[i].npcEn) == 0 ||
            strcmp(speaker, TrNpcName(speakers[i].npcEn)) == 0) {
            return speakers[i].canonical;
        }
    }
    return speaker;
}

// Map canonical English decoration name to a localized "CharacterName, Function" display name
// (and optionally its canonical English key for interact-point matching).
// Returns empty string if not a known named NPC decoration.
static std::string FormatLocalizedNPCFromDecoration(
    const char* decNameEn, const char* decNameLoc, std::string* outCanonical = NULL)
{
    if (!decNameEn || !decNameEn[0]) return std::string();
    struct Mapping {
        const char* decEn;
        const char* npcEn;
        const char* roleObjEn;    // optional override role (for Gambling Dwarves); NULL = use decNameLoc
        const char* canonicalEn;
    };
    static const Mapping mappings[] = {
        { "Blacksmith",                     "Sabon",     NULL,           "Sabon, Blacksmith" },
        { "Enchanter",                      "Rhea",      NULL,           "Rhea, Enchanter" },
        { "Menagerie",                      "Nortah",    NULL,           "Nortah, Menagerie" },
        { "Fusion Lab",                     "Castor",    NULL,           "Castor, Fusion Lab" },
        { "Summoning Brazier",              "Castor",    NULL,           "Castor, Summoning Brazier" },
        { "Nether Shop",                    "Ned",       NULL,           "Ned, Nether Shop" },
        { "Reliquary",                      "Elize",     NULL,           "Elize, Reliquary" },
        { "Arena",                          "Reid",      NULL,           "Reid, Arena" },
        { "Chaos Guild",                    "Riddle",    NULL,           "Riddle, Chaos Guild" },
        { "Death Guild",                    "Jahithber", NULL,           "Jahithber, Death Guild" },
        { "Life Guild",                     "Jerd",      NULL,           "Jerd, Life Guild" },
        { "Nature Guild",                   "Nettle",    NULL,           "Nettle, Nature Guild" },
        { "Sorcery Guild",                  "Brevik",    NULL,           "Brevik, Sorcery Guild" },
        { "Gambling Dwarf (Slot Machine)",  "Stinky",    "Slot Machine", "Stinky, Slot Machine" },
        { "Gambling Dwarf (Scratch Card)",  "Frisky",    "Scratch Card", "Frisky, Scratch Card" },
        { "Gambling Dwarf (Keno)",          "Sleezy",    "Keno",         "Sleezy, Keno" },
        { "Gambling Dwarf (Board Game)",    "Spicy",     "Board Game",   "Spicy, Board Game" },
    };
    for (int i = 0; i < (int)(sizeof(mappings) / sizeof(mappings[0])); i++) {
        if (_stricmp(decNameEn, mappings[i].decEn) == 0) {
            if (outCanonical) *outCanonical = mappings[i].canonicalEn;
            std::string npcLoc = TrNpcName(mappings[i].npcEn);
            if (mappings[i].roleObjEn == NULL) {
                std::string role = (decNameLoc && decNameLoc[0]) ? std::string(decNameLoc) : std::string(decNameEn);
                return npcLoc + ", " + role;
            }
            if (mappings[i].roleObjEn[0] == '\0') {
                return npcLoc;
            }
            return npcLoc + ", " + TrRealmObject(mappings[i].roleObjEn);
        }
    }
    return std::string();
}

// Backwards-compatible wrapper used by any English-key lookup
static const char* MapDecorationToNPCName(const char* decName) {
    static std::string s_buf;
    s_buf = FormatLocalizedNPCFromDecoration(decName, decName, NULL);
    return s_buf.empty() ? NULL : s_buf.c_str();
}

// ============================================================
// POI Categories
// ============================================================

enum POICategory {
    CAT_NPC = 0,
    CAT_CHEST,
    CAT_SHRINE,
    CAT_PORTAL,
    CAT_BREAKABLE,
    CAT_OBJECT,
    CAT_QUEST,      // objects listed only while a quest needs them; as a filter: every quest target
    CAT_COUNT
};

static const char* g_categoryNames[CAT_COUNT] = {
    "NPCs",
    "Chests",
    "Shrines",
    "Exits",
    "Breakables",
    "Objects",
    "Quest targets"
};

// ============================================================
// POI object definitions — auto-generated from data.win + SiralimUltimate.exe
// Covers all 294 genuine interactive realm objects across all biomes
// (chests, shrines, portals, realm NPCs like Nomads, realm objects like Firewood, breakables).
// ============================================================
#include "realm_objects.h"
#include "quest_targets.h"

// Dynamically discovered portal/warp object types (obj_*portal*, obj_*_warp)
// Catches any portal/warp not already listed in realm_objects.h automatically.
struct PortalObjEntry {
    int objIndex;
    char cleanName[48];
};

#define MAX_PORTAL_TYPES 48
static PortalObjEntry g_portalTypes[MAX_PORTAL_TYPES];
static int g_portalTypeCount = 0;

// ============================================================
// Dynamically discovered NPC object types (obj_npc_*, obj_genericnpc, obj_decoration)
// Discovered during PROBE_EXPLORE_INSTANCES by name prefix matching
// ============================================================

struct NPCObjEntry {
    int objIndex;
    char cleanName[48];   // human-readable: "obj_npc_breeding" -> "Breeding"
    bool isDecoration;     // obj_decoration: only include instances with .text
};

#define MAX_NPC_TYPES 64
static NPCObjEntry g_npcTypes[MAX_NPC_TYPES];
static int g_npcTypeCount = 0;

// ============================================================
// POI entry storage
// ============================================================

struct POIEntry {
    double instanceId;
    int objectIndex;
    double x, y;
    double minX, minY, maxX, maxY; // world tile-origin footprint for multi-tile solid POIs (1x2, 2x2)
    char name[128];          // localized UTF-8 display name spoken to user
    char canonicalName[96];  // canonical English name for npc_interact_points.txt matching
    POICategory category;
    bool hasFixedStand;      // true for virtual interact spots with exact stand pos + face (e.g. Menagerie stalls)
    bool hasExactBox;        // true when live GameMaker bbox_left..bbox_bottom populated minX..maxY
    int  fixedStandFace;     // obj_player.dir (0=south, 2=north, 4=east, 6=west), -1 if none
    int  questId;            // active quest this entry is a target of, or QUEST_NONE
};

#define MAX_POIS 256
static POIEntry g_pois[MAX_POIS];
static int g_poiCount = 0;

// Per-category cycling state
static int g_currentCategory = 0;
static int g_categorySelIdx[CAT_COUNT] = {};  // current selection index per category
static int g_activePOI = -1;                  // index into g_pois
static double g_activePOIInst = -1;           // instance id of g_activePOI (indices shift on rescan)
static bool g_poisScanned = false;

// ------------------------------------------------------------
// Unified navigation list — one distance-sorted list the player browses
// with [ ] keys. Filter (Ctrl+[ ]) narrows it to a single category, or
// "All" (g_navFilter == -1). Rebuilt fresh on every keypress so it always
// reflects live positions (graph-a11y: read live state, never cache stale).
// ------------------------------------------------------------
static int g_navList[MAX_POIS];   // indices into g_pois, nearest first
static int g_navListCount = 0;
static int g_navSel = -1;         // index into g_navList (the browsed entry)
static int g_navFilter = -1;      // -1 = All, else a POICategory

// Obstacle-avoiding A* guidance toward the active beacon target.
// Uses a per-query walkability cache backed by GM's place_free(x, y) on obj_player's CInstance*
// (exact parity with obj_player_Step_0: blocks on ALL solid walls, NPCs, decorations, and
// interactables) plus obj_Wall / obj_collision checks. Steers BOTH the 2D audio beacon and
// spoken "Go <dir>" announcements cleanly around walls, NPCs, and castle/realm props.
static bool g_guideActive = false;
static bool g_guidePathBlocked = false;
static bool g_beaconExactBox = false;
static char g_guideLastDir[16] = "";
static int  g_guideLastTileX = -999;
static int  g_guideLastTileY = -999;
static unsigned char g_navTileCache[NAV_GRID_MAX * NAV_GRID_MAX] = {}; // 0=unknown, 1=walkable, 2=blocked

static inline void ClearNavTileCache() {
    memset(g_navTileCache, 0, sizeof(g_navTileCache));
}

static inline int WorldToTileCoord(double px) {
    return (int)floor((px + g_cellSize * 0.5) / g_cellSize);
}

static bool NavIsTileWalkable(CInstance* self, CInstance* other, int cx, int cy,
                              double playerInstId, CInstance* playerInst) {
    if (cx < 0 || cx >= NAV_GRID_MAX || cy < 0 || cy >= NAV_GRID_MAX) return false;
    int idx = cy * NAV_GRID_MAX + cx;
    if (g_navTileCache[idx] != 0) return g_navTileCache[idx] == 1;

    double tileX = cx * (double)g_cellSize;
    double tileY = cy * (double)g_cellSize;
    double px = tileX + g_cellSize * 0.5;
    double py = tileY + g_cellSize * 0.5;
    bool blocked = false;

    // Primary check: GameMaker's own place_free(tileX, tileY) with obj_player as self.
    // This is the exact check obj_player_Step_0 performs before moving and covers ALL solid
    // instances in the room (walls, obj_collision, obj_decoration / castle NPCs & furniture,
    // obj_interact, obj_debris, obj_castledebris, obj_npc*, shrines, chests, breakables, etc.)
    // with their exact collision masks.
    if (g_fn_place_free && playerInst) {
        RValue args[2], res;
        MakeRealRValue(&args[0], tileX);
        MakeRealRValue(&args[1], tileY);
        memset(&res, 0, sizeof(res));
        g_fn_place_free(res, playerInst, other, 2, args);
        if (RValueToDouble(res) < 0.5) blocked = true;
    }

    // Secondary wall/collision guard (covers any non-solid wall/collision tile or missing playerInst)
    if (!blocked && g_fn_position_meeting) {
        if (g_objIdx_wall >= 0) {
            RValue args[3], res;
            MakeRealRValue(&args[0], px);
            MakeRealRValue(&args[1], py);
            MakeRealRValue(&args[2], (double)g_objIdx_wall);
            memset(&res, 0, sizeof(res));
            g_fn_position_meeting(res, self, other, 3, args);
            if (RValueToDouble(res) > 0.5) blocked = true;
        }
        if (!blocked && g_objIdx_collision >= 0) {
            RValue args[3], res;
            MakeRealRValue(&args[0], px);
            MakeRealRValue(&args[1], py);
            MakeRealRValue(&args[2], (double)g_objIdx_collision);
            memset(&res, 0, sizeof(res));
            g_fn_position_meeting(res, self, other, 3, args);
            if (RValueToDouble(res) > 0.5) blocked = true;
        }
    }

    // Fallback when place_free / playerInst is unavailable: probe major solid object hierarchies
    if (!blocked && (!g_fn_place_free || !playerInst) && g_fn_instance_position) {
        const int solidParents[] = {
            g_objIdx_interact, g_objIdx_castledebris, g_objIdx_decoration,
            g_objIdx_debris, g_objIdx_npc
        };
        for (int p = 0; p < (int)(sizeof(solidParents) / sizeof(solidParents[0])) && !blocked; p++) {
            if (solidParents[p] < 0) continue;
            RValue args[3], res;
            MakeRealRValue(&args[0], px);
            MakeRealRValue(&args[1], py);
            MakeRealRValue(&args[2], (double)solidParents[p]);
            memset(&res, 0, sizeof(res));
            g_fn_instance_position(res, self, other, 3, args);
            double id = RValueToDouble(res);
            if (id > 100000.0 && id != playerInstId && ReadInstanceReal(self, other, id, "solid", 0) > 0.5)
                blocked = true;
        }
    }

    g_navTileCache[idx] = blocked ? 2 : 1;
    return !blocked;
}

static const char* ComputeDirection(double fromX, double fromY, double toX, double toY);

// Compute obstacle-avoiding A* steering waypoint and recommended 8-way direction from the player
// to a target footprint [boxMinX..boxMaxX] x [boxMinY..boxMaxY] (falling back to (targetX, targetY)
// when boxMinX > boxMaxX). Clears the tile cache per call so wandering NPCs and newly broken/toggled
// objects are always evaluated live, while sharing cached lookups across A* + LOS extraction.
// Optionally reports whether continuing along prevDir from the player's current tile is blocked.
static bool ComputeNavWaypoint(CInstance* self, CInstance* other,
                               double targetX, double targetY,
                               double& outSteerX, double& outSteerY,
                               const char*& outDir,
                               const char* prevDir = NULL,
                               bool* outPrevDirBlocked = NULL,
                               double boxMinX = 1.0, double boxMinY = 1.0,
                               double boxMaxX = -1.0, double boxMaxY = -1.0,
                               int* outLegSteps = NULL,
                               bool* outHasNextTurn = NULL,
                               bool requireExactGoal = false,
                               bool allowSolidPerimeterFlood = true,
                               bool* outPathBlocked = NULL) {
    double bMinX = (boxMinX <= boxMaxX) ? boxMinX : targetX;
    double bMinY = (boxMinY <= boxMaxY) ? boxMinY : targetY;
    double bMaxX = (boxMinX <= boxMaxX) ? boxMaxX : targetX;
    double bMaxY = (boxMinY <= boxMaxY) ? boxMaxY : targetY;

    double nearX = targetX, nearY = targetY;
    NavClampToBox(g_playerX, g_playerY, bMinX, bMinY, bMaxX, bMaxY, nearX, nearY);
    outSteerX = nearX;
    outSteerY = nearY;
    outDir = ComputeDirection(g_playerX, g_playerY, nearX, nearY);
    if (outPrevDirBlocked) *outPrevDirBlocked = false;
    if (outLegSteps) *outLegSteps = 0;
    if (outHasNextTurn) *outHasNextTurn = false;
    if (outPathBlocked) *outPathBlocked = false;

    if (!g_playerPosValid)
        return false;
    if (!g_fn_place_free && (!g_fn_position_meeting || g_objIdx_wall < 0))
        return false;

    int startX   = WorldToTileCoord(g_playerX);
    int startY   = WorldToTileCoord(g_playerY);
    int goalMinX = WorldToTileCoord(bMinX);
    int goalMinY = WorldToTileCoord(bMinY);
    int goalMaxX = WorldToTileCoord(bMaxX);
    int goalMaxY = WorldToTileCoord(bMaxY);

    if (startX < 0 || startX >= NAV_GRID_MAX || startY < 0 || startY >= NAV_GRID_MAX ||
        goalMaxX < 0 || goalMinX >= NAV_GRID_MAX || goalMaxY < 0 || goalMinY >= NAV_GRID_MAX)
        return false;

    // Refresh tile cache each path query so moving NPCs / cats / broken props / placed decorations are never stale
    ClearNavTileCache();

    double playerInstId = (g_objIdx_player >= 0) ? GetInstanceId(self, other, g_objIdx_player) : -1;
    CInstance* playerInst = NULL;
    if (playerInstId > 100000.0) {
        playerInst = ResolveInstancePtr(self, other, (int)playerInstId);
    } else if (g_objIdx_player >= 0) {
        playerInst = ResolveInstancePtr(self, other, g_objIdx_player);
    }

    auto walkFn = [&](int cx, int cy) -> bool {
        if (cx == startX && cy == startY) return true;
        return NavIsTileWalkable(self, other, cx, cy, playerInstId, playerInst);
    };

    if (outPrevDirBlocked && prevDir && prevDir[0]) {
        *outPrevDirBlocked = NavIsHeadingBlocked(startX, startY, prevDir, walkFn);
    }

    int prefFirstDir = CardinalDirToIndex(prevDir);
    std::vector<PathTile> path = FindPathAStarBox(startX, startY, goalMinX, goalMinY, goalMaxX, goalMaxY,
                                                  NAV_GRID_MAX, NAV_GRID_MAX, walkFn,
                                                  NAV_ASTAR_MAX_EXPANSIONS, prefFirstDir,
                                                  requireExactGoal, allowSolidPerimeterFlood);
    if (path.empty()) {
        // No walkable route exists — never silently fall back to steering straight into a wall/decoration.
        if (outPathBlocked) *outPathBlocked = true;
        outSteerX = g_playerX;
        outSteerY = g_playerY;
        outDir = "";
        return false;
    }
    if (path.size() == 1) {
        // Already standing on a valid arrival/interaction tile — never steer into the solid object
        outSteerX = g_playerX;
        outSteerY = g_playerY;
        outDir = "here";
        return true;
    }

    int wpIdx = 0;
    int legSteps = 0;
    bool hasNextTurn = false;
    ExtractLegInfo(path, wpIdx, legSteps, hasNextTurn);
    if (outLegSteps) *outLegSteps = legSteps;
    if (outHasNextTurn) *outHasNextTurn = hasNextTurn;
    PathTile wp = path[wpIdx];

    if (wpIdx == (int)path.size() - 1 &&
        wp.x >= goalMinX && wp.x <= goalMaxX && wp.y >= goalMinY && wp.y <= goalMaxY &&
        goalMinX == goalMaxX && goalMinY == goalMaxY) {
        outSteerX = targetX;
        outSteerY = targetY;
    } else {
        outSteerX = wp.x * (double)g_cellSize;
        outSteerY = wp.y * (double)g_cellSize;
    }

    // Use the A* cardinal step directly so sub-tile pixel offsets never skew the heading
    outDir = CardinalStepToDirection(path[1].x - path[0].x, path[1].y - path[0].y);
    return true;
}

// ============================================================
// POI object index resolution (called during PROBE_EXPLORE)
// ============================================================

// Clean an object name: strip "obj_" and optionally "npc_", capitalize, underscores to spaces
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

// Human-readable display name for portal/exit object types.
static void FormatPortalObjName(const char* objName, char* dst, int dstSize) {
    if (!objName || !dst || dstSize < 2) { if (dst && dstSize > 0) dst[0] = '\0'; return; }
    if (strcmp(objName, "obj_returnportal") == 0)      { strncpy(dst, "Return Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_roomchanger") == 0)       { strncpy(dst, "Realm Exit", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_castleroomchanger") == 0) { strncpy(dst, "Castle Exit", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_warpgate") == 0)          { strncpy(dst, "Warp Gate", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_gateofgods") == 0)        { strncpy(dst, "Gate of the Gods", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_netherbossportal") == 0)  { strncpy(dst, "Nether Boss Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_falsegodportal") == 0)    { strncpy(dst, "False God Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    if (strcmp(objName, "obj_otherworldportal") == 0)  { strncpy(dst, "Otherworld Portal", dstSize - 1); dst[dstSize - 1] = '\0'; return; }
    // Split "...portal" suffix cleanly (e.g. "obj_netherportal" -> "Nether Portal")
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

static bool IsDynamicPortalObjName(const char* objName) {
    if (!objName || strncmp(objName, "obj_", 4) != 0) return false;
    if (strstr(objName, "portal") != NULL) return true;
    size_t len = strlen(objName);
    if (len > 5 && strcmp(objName + len - 5, "_warp") == 0) return true;
    return false;
}

static void ResolvePOIObjIndex(const char* objName, int objIdx) {
    ResolveQuestObjIndex(objName, objIdx);

    // Check static (non-NPC) POI definitions
    for (int i = 0; i < NUM_STATIC_POI_DEFS; i++) {
        if (strcmp(objName, g_staticPoiDefs[i].objName) == 0) {
            g_staticPoiDefs[i].objIndex = objIdx;
            DebugLog("  POI object resolved: %s -> %d", objName, objIdx);
            return;
        }
    }

    // Dynamically discover any remaining realm/sub-room portal & warp objects
    if (g_portalTypeCount < MAX_PORTAL_TYPES && IsDynamicPortalObjName(objName)) {
        PortalObjEntry& entry = g_portalTypes[g_portalTypeCount];
        entry.objIndex = objIdx;
        FormatPortalObjName(objName, entry.cleanName, sizeof(entry.cleanName));
        g_portalTypeCount++;
        DebugLog("  Portal type discovered: %s -> %d (\"%s\")", objName, objIdx, entry.cleanName);
        return;
    }

    // Dynamically discover NPC-like objects by prefix
    if (g_npcTypeCount < MAX_NPC_TYPES) {
        bool isNPC = false;
        bool isDeco = false;
        const char* overrideName = NULL; // custom clean name for story NPCs

        // Match obj_npc_* (specific NPC types like obj_npc_breeding)
        if (strncmp(objName, "obj_npc_", 8) == 0) {
            isNPC = true;
        }
        // Match obj_npc exactly (parent type — catches generic castle NPCs)
        else if (strcmp(objName, "obj_npc") == 0) {
            isNPC = true;
            isDeco = true; // filter by .text to skip empty instances
        }
        // Match obj_genericnpc
        else if (strcmp(objName, "obj_genericnpc") == 0) {
            isNPC = true;
        }
        // Match obj_decoration (will filter by .text during scan)
        else if (strcmp(objName, "obj_decoration") == 0) {
            isNPC = true;
            isDeco = true;
        }
        // Story NPCs with their own object types
        else if (strcmp(objName, "obj_everett") == 0)  { isNPC = true; overrideName = "Everett"; }
        else if (strcmp(objName, "obj_hebron") == 0)    { isNPC = true; overrideName = "Hebron"; }
        else if (strcmp(objName, "obj_caliban") == 0)   { isNPC = true; overrideName = "Caliban"; }
        else if (strcmp(objName, "obj_damaos") == 0)    { isNPC = true; overrideName = "Damaos"; }

        if (isNPC) {
            NPCObjEntry& entry = g_npcTypes[g_npcTypeCount];
            entry.objIndex = objIdx;
            entry.isDecoration = isDeco;
            if (overrideName) {
                strncpy(entry.cleanName, overrideName, sizeof(entry.cleanName) - 1);
                entry.cleanName[sizeof(entry.cleanName) - 1] = '\0';
            } else {
                CleanObjName(objName, entry.cleanName, sizeof(entry.cleanName));
            }
            g_npcTypeCount++;
            DebugLog("  NPC type discovered: %s -> %d (\"%s\")", objName, objIdx, entry.cleanName);
        }
    }
}

// ============================================================
// Direction and distance calculation
// ============================================================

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
// Active quests and the instances they need
// ============================================================

#define MAX_ACTIVE_QUESTS 64
static int g_activeQuestIds[MAX_ACTIVE_QUESTS];
static std::string g_activeQuestNames[MAX_ACTIVE_QUESTS];
static int g_activeQuestCount = 0;

static void RefreshActiveQuests(CInstance* self, CInstance* other) {
    g_activeQuestCount = 0;
    for (double inst : ReadActiveQuestInstances(self, other)) {
        if (g_activeQuestCount >= MAX_ACTIVE_QUESTS) break;
        int qid = (int)ReadInstanceReal(self, other, inst, "qid", QUEST_NONE);
        double progress = ReadInstanceReal(self, other, inst, "item_min", 0);
        double needed = ReadInstanceReal(self, other, inst, "item_max", 0);
        if (!QuestNeedsTargets(qid, progress, needed)) continue;
        const char* name = ReadInstanceString(self, other, inst, "name");
        g_activeQuestIds[g_activeQuestCount] = qid;
        g_activeQuestNames[g_activeQuestCount] = name ? name : "";
        g_activeQuestCount++;
    }
}

static const char* ActiveQuestName(int questId) {
    for (int i = 0; i < g_activeQuestCount; i++) {
        if (g_activeQuestIds[i] == questId) return g_activeQuestNames[i].c_str();
    }
    return "";
}

static int FindQuestForInstance(CInstance* self, CInstance* other, double instId, int objIdx, int did) {
    if (g_activeQuestCount == 0) return QUEST_NONE;
    if (did > 0 && (did != QUEST_DID_EVERETT || (int)ReadInstanceReal(self, other, instId, "param2", -1) == 0)) {
        int questId = FindQuestForDecoration(did, g_activeQuestIds, g_activeQuestCount);
        if (questId != QUEST_NONE) return questId;
    }
    return FindQuestForObject(objIdx, g_activeQuestIds, g_activeQuestCount, [&](QuestTargetNeed need) {
        switch (need) {
            case QT_CURSED:   return ReadInstanceReal(self, other, instId, "cursed", 0) > 0;
            case QT_GUARDIAN: return ReadInstanceReal(self, other, instId, "guardian", 0) > 0;
            case QT_INVADER:  return ReadInstanceReal(self, other, instId, "invader", 0) > 0;
            case QT_NEMESIS:  return ReadInstanceReal(self, other, instId, "nemesis", -1) > -0.5; // -1 = ordinary enemy
            case QT_UNLIT:
                return ((int)ReadInstanceReal(self, other, instId, "sprite_index", 0) & 0xFFFFFF) != SPRITE_MISCFIRE_LIT;
            case QT_VALVE_OFF: return ReadInstanceReal(self, other, instId, "on", 0) < 0.5;
            default:
                return (int)ReadInstanceReal(self, other, instId, "btype", 0) == QuestBossType(need);
        }
    });
}

// ============================================================
// Helper: add a single instance as POI
// ============================================================

static void AddPOI(CInstance* self, CInstance* other, double instId, int objIdx,
                   POICategory cat, const char* fallbackName) {
    if (g_poiCount >= MAX_POIS) return;

    // Deduplicate by instanceId (prevents parent/child overlap)
    for (int i = 0; i < g_poiCount; i++) {
        if (g_pois[i].instanceId == instId) return;
    }

    double px = ReadInstanceReal(self, other, instId, "x", 0);
    double py = ReadInstanceReal(self, other, instId, "y", 0);
    if (px == 0 && py == 0) return;

    // Try instance variables for name
    const char* nameStr = ReadInstanceString(self, other, instId, "name");
    std::string displayName;
    std::string canonicalName;

    int did = (int)ReadInstanceReal(self, other, instId, "did", 0);
    if (did > 0) {
        // Real Everett in the castle is obj_decoration did == 122 with param2 == 0
        // (verified from scr_DecorationInteract at 0x145F59B69..0x145F59B86).
        if (did == 122 && (int)ReadInstanceReal(self, other, instId, "param2", -1) == 0) {
            displayName = TrNpcName("Everett");
            canonicalName = "Everett";
        } else {
            // For player-customized NPC/creature decorations (did 122/1265), honor custom .name
            // when the player renamed it from the generic default "NPC".
            bool isCustomDeco = (did == 122 || did == 1265);
            if (isCustomDeco && nameStr && nameStr[0] && strcmp(nameStr, "NPC") != 0) {
                displayName = nameStr;
                canonicalName = nameStr;
            } else {
                // Prefer the game's live scr_DecorationName(did) (immune to CSV row shifts like
                // did=1100 Nether Shop or did=1266 Tome of Credits), falling back to CSV.
                std::string liveLoc = B7ScriptText1(g_fn_scr_DecorationName, (double)did);
                const char* decLoc = !liveLoc.empty() ? liveLoc.c_str() : GetDecorationName(did);
                const char* decEn  = !liveLoc.empty()
                    ? FindCanonicalDecorationNameByLocalized(liveLoc.c_str())
                    : GetDecorationNameEn(did);
                if (!decEn || !decEn[0]) decEn = decLoc;
                if (decEn && decEn[0]) {
                    std::string npcLoc = FormatLocalizedNPCFromDecoration(decEn, decLoc, &canonicalName);
                    if (!npcLoc.empty()) {
                        displayName = npcLoc;
                    } else {
                        displayName = (decLoc && decLoc[0]) ? std::string(decLoc) : std::string(decEn);
                        canonicalName = decEn;
                    }
                }
            }
        }
    } else if (nameStr && nameStr[0]) {
        canonicalName = nameStr;
        displayName = TrRealmObject(nameStr);
    }

    if (displayName.empty()) {
        // No .name — try .text (game-localized text on the instance)
        const char* txtStr = ReadInstanceString(self, other, instId, "text");
        if (txtStr && txtStr[0]) {
            canonicalName = txtStr;
            displayName = TrRealmObject(txtStr);
        }
    }
    if (displayName.empty() && fallbackName && fallbackName[0]) {
        // No instance name at all — localize the fallback object/NPC/portal name
        canonicalName = fallbackName;
        displayName = TrRealmObject(fallbackName);
    }

    POIEntry& poi = g_pois[g_poiCount];
    poi.instanceId = instId;
    poi.objectIndex = objIdx;
    poi.x = px;
    poi.y = py;
    poi.minX = px;
    poi.minY = py;
    poi.maxX = px;
    poi.maxY = py;
    poi.category = cat;
    poi.hasFixedStand = false;
    poi.hasExactBox = false;
    poi.fixedStandFace = -1;
    poi.questId = FindQuestForInstance(self, other, instId, objIdx, did);

    // Read live GameMaker bbox to capture multi-tile solid footprints (1x2 Wardrobe/Mailbox/Shrine,
    // 2x2 Tome of Credits/Teleportation Shrine/Summoning Brazier/Portals, 4x4 Blacksmith/Enchanter/Guilds,
    // up to 8x8 large castle stations).
    double bL = ReadInstanceReal(self, other, instId, "bbox_left", 0);
    double bR = ReadInstanceReal(self, other, instId, "bbox_right", 0);
    double bT = ReadInstanceReal(self, other, instId, "bbox_top", 0);
    double bB = ReadInstanceReal(self, other, instId, "bbox_bottom", 0);
    if (bR > bL && bB > bT && g_cellSize > 0) {
        int tMinX = (int)floor((bL + 0.5) / g_cellSize);
        int tMaxX = (int)floor((bR - 0.5) / g_cellSize);
        int tMinY = (int)floor((bT + 0.5) / g_cellSize);
        int tMaxY = (int)floor((bB - 0.5) / g_cellSize);
        if (tMaxX >= tMinX && tMaxY >= tMinY && (tMaxX - tMinX) <= 8 && (tMaxY - tMinY) <= 8) {
            poi.minX = tMinX * (double)g_cellSize;
            poi.maxX = tMaxX * (double)g_cellSize;
            poi.minY = tMinY * (double)g_cellSize;
            poi.maxY = tMaxY * (double)g_cellSize;
            poi.hasExactBox = true;
        }
    }

    // Large courtyard stations whose interaction only triggers from exact interior spots
    // (Menagerie did == 274 -> Nortah; Reliquary did == 271 -> Elize).
    if (did == 274 || did == 271) {
        double playerInstId = (g_objIdx_player >= 0) ? GetInstanceId(self, other, g_objIdx_player) : -1;
        CInstance* playerInst = NULL;
        if (playerInstId > 100000.0) {
            playerInst = ResolveInstancePtr(self, other, (int)playerInstId);
        } else if (g_objIdx_player >= 0) {
            playerInst = ResolveInstancePtr(self, other, g_objIdx_player);
        }
        int pTX = g_playerPosValid ? WorldToTileCoord(g_playerX) : -999;
        int pTY = g_playerPosValid ? WorldToTileCoord(g_playerY) : -999;
        auto spotWalkFn = [&](int cx, int cy) -> bool {
            return NavIsTileWalkable(self, other, cx, cy, playerInstId, playerInst);
        };
        double sx = px, sy = py;
        int sFace = -1;
        if (PickDecorationStandSpot(did, px, py, g_cellSize, spotWalkFn, sx, sy, sFace, pTX, pTY)) {
            poi.x = sx;
            poi.y = sy;
            poi.minX = sx;
            poi.minY = sy;
            poi.maxX = sx;
            poi.maxY = sy;
            poi.hasFixedStand = true;
            poi.fixedStandFace = sFace;
        }
    }

    strncpy(poi.name, displayName.c_str(), sizeof(poi.name) - 1);
    poi.name[sizeof(poi.name) - 1] = '\0';
    strncpy(poi.canonicalName, canonicalName.c_str(), sizeof(poi.canonicalName) - 1);
    poi.canonicalName[sizeof(poi.canonicalName) - 1] = '\0';

    g_poiCount++;
}

// Add the 6 interactable party creatures resting inside the Menagerie decoration (did == 274).
// Each creature occupies a fixed stall offset from (menX, menY) and is interacted with by
// standing at (menX + standDx, menY + standDy) and facing north (dir = 2).
static void AddMenagerieCreaturePOIs(int menObjIdx, double menX, double menY) {
    for (int slot = 1; slot <= 6 && g_poiCount < MAX_POIS; slot++) {
        double critInst = PartyCreatureInst(slot);
        if (critInst <= 0) continue;

        // Deduplicate by creature instanceId
        bool dup = false;
        for (int i = 0; i < g_poiCount; i++) {
            if (g_pois[i].instanceId == critInst) { dup = true; break; }
        }
        if (dup) continue;

        std::string cname = PartyCreatureName(slot);
        if (cname.empty()) cname = "Creature " + std::to_string(slot);

        const MenagerieStallOffset& stall = kMenagerieStalls[slot - 1];
        POIEntry& poi = g_pois[g_poiCount];
        poi.instanceId = critInst;
        poi.objectIndex = menObjIdx;
        poi.x = menX + stall.standDx;
        poi.y = menY + stall.standDy;
        poi.minX = poi.x;
        poi.minY = poi.y;
        poi.maxX = poi.x;
        poi.maxY = poi.y;
        poi.category = CAT_NPC;
        poi.hasFixedStand = true;
        poi.hasExactBox = true;
        poi.fixedStandFace = stall.faceDir;
        poi.questId = QUEST_NONE;

        strncpy(poi.name, cname.c_str(), sizeof(poi.name) - 1);
        poi.name[sizeof(poi.name) - 1] = '\0';
        strncpy(poi.canonicalName, cname.c_str(), sizeof(poi.canonicalName) - 1);
        poi.canonicalName[sizeof(poi.canonicalName) - 1] = '\0';

        g_poiCount++;
    }
}

// Add the objects that only matter to an active quest (enemies, plants, shells, ...).
static void AddQuestOnlyPOIs(CInstance* self, CInstance* other) {
    if (g_activeQuestCount == 0) return;
    for (int d = 0; d < NUM_QUEST_ONLY_OBJ_DEFS && g_poiCount < MAX_POIS; d++) {
        const QuestOnlyObjDef& def = g_questOnlyObjDefs[d];
        if (FindQuestForObject(def.objIndex, g_activeQuestIds, g_activeQuestCount,
                               [](QuestTargetNeed) { return true; }) == QUEST_NONE) continue;

        RValue argObj;
        MakeRealRValue(&argObj, (double)def.objIndex);
        RValue r;
        memset(&r, 0, sizeof(r));
        g_fn_instance_number(r, self, other, 1, &argObj);
        int count = (int)RValueToDouble(r);

        for (int i = 0; i < count && g_poiCount < MAX_POIS; i++) {
            RValue findArgs[2];
            MakeRealRValue(&findArgs[0], (double)def.objIndex);
            MakeRealRValue(&findArgs[1], (double)i);
            RValue instR;
            memset(&instR, 0, sizeof(instR));
            g_fn_instance_find(instR, self, other, 2, findArgs);
            double instId = RValueToDouble(instR);
            if (instId <= 0) continue;
            if (ReadInstanceReal(self, other, instId, "used", 0) > 0) continue;
            if (FindQuestForInstance(self, other, instId, def.objIndex, 0) == QUEST_NONE) continue;

            const char* leader = ReadInstanceString(self, other, instId, "leadername"); // obj_enemy only
            std::string name = (leader && leader[0]) ? leader : def.displayName;
            AddPOI(self, other, instId, def.objIndex, CAT_QUEST, name.c_str());
        }
    }
}

// ============================================================
// POI scanning — enumerates instances of all POI object types
// ============================================================

static void ScanPOIs(CInstance* self, CInstance* other) {
    g_poiCount = 0;
    ClearNavTileCache(); // ensure PickDecorationStandSpot sees newly placed/removed decorations
    // NOTE: do NOT reset g_activePOI here — ScanPOIs runs on a background timer
    // (ambient audio + freshness), and wiping the selection each second would
    // break the backslash "re-announce active POI" readout. Selection is reset
    // only on room change (ResetPOIs) and on filter change (CycleCategory).

    // 0. Quest-only objects first, so a crowded realm cannot push them past MAX_POIS
    RefreshActiveQuests(self, other);
    AddQuestOnlyPOIs(self, other);

    // 1. Scan dynamically discovered NPC types (each has its own clean name)
    for (int n = 0; n < g_npcTypeCount && g_poiCount < MAX_POIS; n++) {
        NPCObjEntry& npcType = g_npcTypes[n];

        RValue argObj;
        MakeRealRValue(&argObj, (double)npcType.objIndex);
        RValue r;
        memset(&r, 0, sizeof(r));
        g_fn_instance_number(r, self, other, 1, &argObj);
        int count = (int)RValueToDouble(r);
        if (count <= 0) continue;

        for (int i = 0; i < count && g_poiCount < MAX_POIS; i++) {
            RValue findArgs[2];
            MakeRealRValue(&findArgs[0], (double)npcType.objIndex);
            MakeRealRValue(&findArgs[1], (double)i);
            RValue instR;
            memset(&instR, 0, sizeof(instR));
            g_fn_instance_find(instR, self, other, 2, findArgs);
            double instId = RValueToDouble(instR);
            if (instId <= 0) continue;

            // For obj_decoration/obj_npc: only include if it has a .text variable with content
            if (npcType.isDecoration) {
                const char* decText = ReadInstanceString(self, other, instId, "text");
                if (!decText || !decText[0]) continue;
                int did = (int)ReadInstanceReal(self, other, instId, "did", 0);
                // Skip Player Spawn Location (did == 87): Everett himself is did == 122, param2 == 16
                if (did == 87) continue;
                AddPOI(self, other, instId, npcType.objIndex, CAT_NPC, npcType.cleanName);
                // Menagerie (did == 274): also expose the 6 interactable party creature stalls
                if (did == 274) {
                    double mx = ReadInstanceReal(self, other, instId, "x", 0);
                    double my = ReadInstanceReal(self, other, instId, "y", 0);
                    if (mx != 0 || my != 0) AddMenagerieCreaturePOIs(npcType.objIndex, mx, my);
                }
                continue;
            }

            AddPOI(self, other, instId, npcType.objIndex, CAT_NPC, npcType.cleanName);
        }
    }

    // 2. Scan static POI definitions (all 294 interactive realm objects from realm_objects.h)
    for (int d = 0; d < NUM_STATIC_POI_DEFS && g_poiCount < MAX_POIS; d++) {
        if (g_staticPoiDefs[d].objIndex < 0) continue;

        int objIdx = g_staticPoiDefs[d].objIndex;
        POICategory cat = g_staticPoiDefs[d].category;

        RValue argObj;
        MakeRealRValue(&argObj, (double)objIdx);
        RValue r;
        memset(&r, 0, sizeof(r));
        g_fn_instance_number(r, self, other, 1, &argObj);
        int count = (int)RValueToDouble(r);
        if (count <= 0) continue;

        const char* dispName = g_staticPoiDefs[d].displayName;
        char cleanName[48];
        if (dispName && dispName[0]) {
            strncpy(cleanName, dispName, sizeof(cleanName) - 1);
            cleanName[sizeof(cleanName) - 1] = '\0';
        } else if (cat == CAT_PORTAL) {
            FormatPortalObjName(g_staticPoiDefs[d].objName, cleanName, sizeof(cleanName));
        } else {
            CleanObjName(g_staticPoiDefs[d].objName, cleanName, sizeof(cleanName));
        }

        for (int i = 0; i < count && g_poiCount < MAX_POIS; i++) {
            RValue findArgs[2];
            MakeRealRValue(&findArgs[0], (double)objIdx);
            MakeRealRValue(&findArgs[1], (double)i);
            RValue instR;
            memset(&instR, 0, sizeof(instR));
            g_fn_instance_find(instR, self, other, 2, findArgs);
            double instId = RValueToDouble(instR);
            if (instId <= 0) continue;

            // Skip already-used / already-looted / fading one-shot objects (including spent sub-room portals
            // like obj_autumn_cove, obj_venedon_sewer, obj_netherportal; reusable obj_roomchanger never sets .used).
            if (InstanceVarExists(self, other, instId, "used") &&
                ReadInstanceReal(self, other, instId, "used", 0) > 0) continue;
            if (InstanceVarExists(self, other, instId, "fade") &&
                ReadInstanceReal(self, other, instId, "fade", 0) > 0) continue;
            if (cat != CAT_PORTAL && cat != CAT_SHRINE &&
                InstanceVarExists(self, other, instId, "checked") &&
                ReadInstanceReal(self, other, instId, "checked", 0) > 0) continue;

            AddPOI(self, other, instId, objIdx, cat, cleanName);
        }
    }

    // 3. Scan dynamically discovered portal/warp types
    for (int p = 0; p < g_portalTypeCount && g_poiCount < MAX_POIS; p++) {
        PortalObjEntry& pt = g_portalTypes[p];

        RValue argObj;
        MakeRealRValue(&argObj, (double)pt.objIndex);
        RValue r;
        memset(&r, 0, sizeof(r));
        g_fn_instance_number(r, self, other, 1, &argObj);
        int count = (int)RValueToDouble(r);
        if (count <= 0) continue;

        for (int i = 0; i < count && g_poiCount < MAX_POIS; i++) {
            RValue findArgs[2];
            MakeRealRValue(&findArgs[0], (double)pt.objIndex);
            MakeRealRValue(&findArgs[1], (double)i);
            RValue instR;
            memset(&instR, 0, sizeof(instR));
            g_fn_instance_find(instR, self, other, 2, findArgs);
            double instId = RValueToDouble(instR);
            if (instId <= 0) continue;

            // Skip spent / fading one-shot portals
            if (InstanceVarExists(self, other, instId, "used") &&
                ReadInstanceReal(self, other, instId, "used", 0) > 0) continue;
            if (InstanceVarExists(self, other, instId, "fade") &&
                ReadInstanceReal(self, other, instId, "fade", 0) > 0) continue;

            AddPOI(self, other, instId, pt.objIndex, CAT_PORTAL, pt.cleanName);
        }
    }

    g_poisScanned = true;
    DebugLog("POI scan complete: %d POIs found", g_poiCount);
    for (int c = 0; c < CAT_COUNT; c++) {
        int catCount = 0;
        for (int p = 0; p < g_poiCount; p++) {
            if (g_pois[p].category == c) catCount++;
        }
        if (catCount > 0) {
            DebugLog("  %s: %d", g_categoryNames[c], catCount);
        }
    }
    for (int q = 0; q < g_activeQuestCount; q++) {
        int targets = 0;
        for (int p = 0; p < g_poiCount; p++) {
            if (g_pois[p].questId == g_activeQuestIds[q]) targets++;
        }
        DebugLog("  Quest %d \"%s\": %d targets", g_activeQuestIds[q], g_activeQuestNames[q].c_str(), targets);
    }
    // Log individual NPC names for debugging
    for (int p = 0; p < g_poiCount; p++) {
        if (g_pois[p].category == CAT_NPC) {
            DebugLog("  NPC: \"%s\" at (%.0f, %.0f)", g_pois[p].name, g_pois[p].x, g_pois[p].y);
        }
    }
}

// ============================================================
// POI cycling — called when [ or ] is pressed
// ============================================================

static int GetCategoryPOI(POICategory cat, int nth) {
    int count = 0;
    for (int i = 0; i < g_poiCount; i++) {
        if (g_pois[i].category == cat) {
            if (count == nth) return i;
            count++;
        }
    }
    return -1;
}

static int GetCategoryCount(POICategory cat) {
    int count = 0;
    for (int i = 0; i < g_poiCount; i++) {
        if (g_pois[i].category == cat) count++;
    }
    return count;
}

// Remove dead POIs (looted chests, broken breakables) — keeps shrines and portals
static void PrunDeadPOIs(CInstance* self, CInstance* other) {
    if (!g_fn_instance_exists) return;

    int writeIdx = 0;
    for (int i = 0; i < g_poiCount; i++) {
        // Always keep shrines and portals (reusable)
        if (g_pois[i].category == CAT_SHRINE || g_pois[i].category == CAT_PORTAL) {
            if (writeIdx != i) g_pois[writeIdx] = g_pois[i];
            writeIdx++;
            continue;
        }

        // For chests, breakables, NPCs: check if instance still exists
        RValue existArg;
        MakeRealRValue(&existArg, g_pois[i].instanceId);
        RValue existR;
        memset(&existR, 0, sizeof(existR));
        g_fn_instance_exists(existR, self, other, 1, &existArg);
        if (RValueToDouble(existR) > 0) {
            if (writeIdx != i) g_pois[writeIdx] = g_pois[i];
            writeIdx++;
        } else {
            DebugLog("POI pruned (dead): %s (instId=%.0f)", g_pois[i].name, g_pois[i].instanceId);
        }
    }

    if (writeIdx < g_poiCount) {
        DebugLog("Pruned %d dead POIs (%d -> %d)", g_poiCount - writeIdx, g_poiCount, writeIdx);
        g_poiCount = writeIdx;
        // Reset active POI if it was removed
        if (g_activePOI >= g_poiCount) g_activePOI = -1;
    }
}

// ------------------------------------------------------------
// Unified list + straight-line guidance
// ------------------------------------------------------------

// Filter ring for Ctrl+[ ]: All, then categories in a useful order (Quest targets and Exits first).
static const int g_filterOrder[] = { -1, CAT_QUEST, CAT_PORTAL, CAT_NPC, CAT_CHEST, CAT_SHRINE, CAT_OBJECT, CAT_BREAKABLE };
#define NUM_FILTERS 8

static bool PassesFilter(const POIEntry& p, int filter) {
    if (filter < 0) return true;
    if (filter == CAT_QUEST) return p.questId != QUEST_NONE;
    return p.category == filter;
}

static const char* FilterName(int filter) {
    return TrCategoryName(filter);
}

// Squared distance from player to a POI (skip sqrt for sorting).
static double PoiDistSq(const POIEntry& p) {
    double dx = p.x - g_playerX;
    double dy = p.y - g_playerY;
    return dx * dx + dy * dy;
}

// Rebuild g_navList: POIs passing g_navFilter, sorted nearest-first.
static void BuildNavList() {
    g_navListCount = 0;
    for (int i = 0; i < g_poiCount; i++) {
        if (!PassesFilter(g_pois[i], g_navFilter)) continue;
        if (g_navListCount < MAX_POIS) g_navList[g_navListCount++] = i;
    }
    // Insertion sort by distance (N is small — at most MAX_POIS).
    for (int a = 1; a < g_navListCount; a++) {
        int key = g_navList[a];
        double kd = PoiDistSq(g_pois[key]);
        int b = a - 1;
        while (b >= 0 && PoiDistSq(g_pois[g_navList[b]]) > kd) {
            g_navList[b + 1] = g_navList[b];
            b--;
        }
        g_navList[b + 1] = key;
    }
}

// Begin guiding (obstacle-avoiding speech + 2D audio beacon) toward a world position / footprint.
// Returns the initial recommended movement direction (may differ from straight-line when obstacles intervene),
// or "" with *outPathBlocked = true when no walkable path exists.
static const char* StartGuide(CInstance* self, CInstance* other, double targetX, double targetY,
                              const char* name,
                              double boxMinX = 1.0, double boxMinY = 1.0,
                              double boxMaxX = -1.0, double boxMaxY = -1.0,
                              int* outLegSteps = NULL,
                              bool* outHasNextTurn = NULL,
                              bool requireExactGoal = false,
                              bool allowSolidPerimeterFlood = true,
                              bool* outPathBlocked = NULL) {
    SetBeaconTarget(targetX, targetY, name);  // audio beacon on
    double bMinX = (boxMinX <= boxMaxX) ? boxMinX : targetX;
    double bMinY = (boxMinY <= boxMaxY) ? boxMinY : targetY;
    double bMaxX = (boxMinX <= boxMaxX) ? boxMaxX : targetX;
    double bMaxY = (boxMinY <= boxMaxY) ? boxMaxY : targetY;
    SetBeaconFootprint(bMinX, bMinY, bMaxX, bMaxY);
    g_beaconExactBox = !allowSolidPerimeterFlood;
    g_guideActive = true;
    g_guidePathBlocked = false;
    if (outLegSteps) *outLegSteps = 0;
    if (outHasNextTurn) *outHasNextTurn = false;
    if (outPathBlocked) *outPathBlocked = false;
    if (g_playerPosValid) {
        double steerX = targetX, steerY = targetY;
        double nearX = targetX, nearY = targetY;
        NavClampToBox(g_playerX, g_playerY, bMinX, bMinY, bMaxX, bMaxY, nearX, nearY);
        const char* initDir = ComputeDirection(g_playerX, g_playerY, nearX, nearY);
        const char* d0 = initDir;
        int legSteps = 0;
        bool hasNextTurn = false;
        bool pathBlocked = false;
        bool usedPath = ComputeNavWaypoint(self, other, targetX, targetY, steerX, steerY, d0,
                                           initDir, NULL, bMinX, bMinY, bMaxX, bMaxY,
                                           &legSteps, &hasNextTurn,
                                           requireExactGoal, allowSolidPerimeterFlood, &pathBlocked);
        if (outLegSteps) *outLegSteps = legSteps;
        if (outHasNextTurn) *outHasNextTurn = hasNextTurn;
        if (outPathBlocked) *outPathBlocked = pathBlocked;
        g_guideLastTileX = WorldToTileCoord(g_playerX);
        g_guideLastTileY = WorldToTileCoord(g_playerY);
        if (pathBlocked) {
            g_guidePathBlocked = true;
            g_guideLastDir[0] = '\0';
            StopBeacon(); // pause misleading beeping into a wall while keeping g_guideActive for recovery
            DebugLog("Guide start BLOCKED -> %s target=(%.0f,%.0f) box=(%.0f,%.0f)-(%.0f,%.0f) exact=%d flood=%d",
                name ? name : "", targetX, targetY, bMinX, bMinY, bMaxX, bMaxY,
                requireExactGoal ? 1 : 0, allowSolidPerimeterFlood ? 1 : 0);
            return "";
        }
        SetBeaconSteerPoint(steerX, steerY);
        strncpy(g_guideLastDir, d0, sizeof(g_guideLastDir) - 1);
        g_guideLastDir[sizeof(g_guideLastDir) - 1] = '\0';
        DebugLog("Guide start -> %s target=(%.0f,%.0f) box=(%.0f,%.0f)-(%.0f,%.0f) steer=(%.0f,%.0f) dir=%s steps=%d nextTurn=%d astar=%d",
            name ? name : "", targetX, targetY, bMinX, bMinY, bMaxX, bMaxY, steerX, steerY, d0,
            legSteps, hasNextTurn ? 1 : 0, usedPath ? 1 : 0);
        return g_guideLastDir;
    } else {
        g_guideLastDir[0] = '\0';
        g_guideLastTileX = -999;
        g_guideLastTileY = -999;
        return "";
    }
}

static char g_guidePendingDir[16] = "";
static int  g_guideLastSpeakFrame = -999;

static void StopGuide() {
    g_guideActive = false;
    g_guidePathBlocked = false;
    g_beaconExactBox = false;
    g_guideLastTileX = -999;
    g_guideLastTileY = -999;
    g_guidePendingDir[0] = '\0';
    g_guideLastSpeakFrame = -999;
    StopBeacon();
}

// Called on player movement: recomputes the wall-avoiding A* waypoint whenever the player
// enters a new tile, updates the audio beacon's steering point, and speaks "Go <dir>" when
// the recommended movement direction changes. Arrival is announced by UpdateBeacon.
static void UpdateGuide(CInstance* self, CInstance* other) {
    if (!g_guideActive || !g_playerPosValid) return;
    double nearX = g_beaconTargetX, nearY = g_beaconTargetY;
    if (!g_beaconStandPoint) {
        NavClampToBox(g_playerX, g_playerY, g_beaconMinX, g_beaconMinY, g_beaconMaxX, g_beaconMaxY, nearX, nearY);
    }
    double distTiles = sqrt((nearX - g_playerX) * (nearX - g_playerX) +
                            (nearY - g_playerY) * (nearY - g_playerY)) / g_cellSize;
    if (distTiles <= (g_beaconStandPoint ? 0.5 : 1.15)) { g_guideActive = false; g_guidePathBlocked = false; return; }  // beacon owns arrival

    int curTX = WorldToTileCoord(g_playerX);
    int curTY = WorldToTileCoord(g_playerY);
    if (curTX == g_guideLastTileX && curTY == g_guideLastTileY) return;
    g_guideLastTileX = curTX;
    g_guideLastTileY = curTY;

    double steerX = nearX, steerY = nearY;
    const char* dir = ComputeDirection(g_playerX, g_playerY, nearX, nearY);
    bool prevHeadingBlocked = false;
    double bMinX = g_beaconStandPoint ? g_beaconTargetX : g_beaconMinX;
    double bMinY = g_beaconStandPoint ? g_beaconTargetY : g_beaconMinY;
    double bMaxX = g_beaconStandPoint ? g_beaconTargetX : g_beaconMaxX;
    double bMaxY = g_beaconStandPoint ? g_beaconTargetY : g_beaconMaxY;
    int legSteps = 0;
    bool hasNextTurn = false;
    bool pathBlocked = false;
    ComputeNavWaypoint(self, other, g_beaconTargetX, g_beaconTargetY, steerX, steerY, dir,
                       g_guideLastDir, &prevHeadingBlocked, bMinX, bMinY, bMaxX, bMaxY,
                       &legSteps, &hasNextTurn,
                       g_beaconStandPoint, !g_beaconExactBox, &pathBlocked);
    if (pathBlocked) {
        StopBeacon();
        if (!g_guidePathBlocked) {
            g_guidePathBlocked = true;
            g_guideLastDir[0] = '\0';
            g_guidePendingDir[0] = '\0';
            SpeakText(Tr(MSTR_POI_PATH_BLOCKED), false);
            DebugLog("Guide path blocked -> target=(%.0f,%.0f) player=(%.0f,%.0f)",
                g_beaconTargetX, g_beaconTargetY, g_playerX, g_playerY);
        }
        return;
    }
    if (g_guidePathBlocked) {
        // Path reopened (e.g. wandering NPC moved or blocking decoration removed): resume beacon
        g_guidePathBlocked = false;
        g_beaconActive = true;
    }
    SetBeaconSteerPoint(steerX, steerY);

    bool monoMode = (GetBeaconMode() == BEACON_MODE_MONO_TURNS);
    if (dir && dir[0] && strcmp(dir, "here") != 0 && strcmp(dir, g_guideLastDir) != 0) {
        // Suppress open-space diagonal boundary flip-flops (e.g. west <-> northwest every tile):
        // 45-degree adjacent shifts (stepDist == 1) must persist for 2 consecutive tiles AND respect
        // a 60-frame (~1s) cooldown, EXCEPT when an obstacle/NPC/wall directly blocks the previous
        // heading ahead of the player (or sharp >= 90 deg turns), which speak immediately.
        int stepDist = CompassDirStepDistance(g_guideLastDir, dir);
        if (stepDist == 1 && !prevHeadingBlocked) {
            if (strcmp(dir, g_guidePendingDir) != 0 || (g_frameCount - g_guideLastSpeakFrame) < 60) {
                strncpy(g_guidePendingDir, dir, sizeof(g_guidePendingDir) - 1);
                g_guidePendingDir[sizeof(g_guidePendingDir) - 1] = '\0';
                return;
            }
        }
        g_guidePendingDir[0] = '\0';
        g_guideLastSpeakFrame = g_frameCount;
        std::string gMsg = FormatGuideDirectionSpoken(dir, legSteps, monoMode);
        SpeakText(gMsg.c_str(), false);  // non-interrupting
        strncpy(g_guideLastDir, dir, sizeof(g_guideLastDir) - 1);
        g_guideLastDir[sizeof(g_guideLastDir) - 1] = '\0';
        DebugLog("Guide turn -> %s (steps=%d nextTurn=%d mono=%d) steer=(%.0f,%.0f) player=(%.0f,%.0f)",
            dir, legSteps, hasNextTurn ? 1 : 0, monoMode ? 1 : 0, steerX, steerY, g_playerX, g_playerY);
    } else if (dir && strcmp(dir, g_guideLastDir) == 0) {
        g_guidePendingDir[0] = '\0';
        if (monoMode) {
            double toneFreq = TurnWarningToneFreq(legSteps, hasNextTurn);
            if (toneFreq > 0.0) {
                RequestBeaconTurnTone(toneFreq);
                DebugLog("Guide turn-tone -> %.1fHz (steps=%d before %s)",
                         toneFreq, legSteps, hasNextTurn ? "turn" : "arrival");
            }
        }
    }
}

// A learned standing spot for an NPC POI, if one is saved, plausible, AND currently walkable.
// Spots further than NPC_STAND_MAX_TILES from the NPC were learned from dialog that played elsewhere
// (story scenes, quest messages) and are ignored; spots blocked by a newly placed castle decoration
// are also skipped so A* falls back to any open cardinal edge of the NPC instead of stalling.
#define NPC_STAND_MAX_TILES 8.0
static bool ResolveNPCStandPoint(CInstance* self, CInstance* other,
                                 const POIEntry& poi, double& tx, double& ty, int* outFace) {
    if (poi.category != CAT_NPC) return false;
    double lx, ly; int face = -1;
    bool found = (poi.canonicalName[0] && GetInteractPoint(poi.canonicalName, lx, ly, &face)) ||
                 GetInteractPoint(poi.name, lx, ly, &face);
    if (!found) return false;
    double d = sqrt((lx - poi.x) * (lx - poi.x) + (ly - poi.y) * (ly - poi.y)) / g_cellSize;
    if (d > NPC_STAND_MAX_TILES) return false;

    if (self && g_cellSize > 0 && (g_fn_place_free || (g_fn_position_meeting && g_objIdx_wall >= 0))) {
        int stx = WorldToTileCoord(lx);
        int sty = WorldToTileCoord(ly);
        bool playerOnSpot = g_playerPosValid &&
                            stx == WorldToTileCoord(g_playerX) &&
                            sty == WorldToTileCoord(g_playerY);
        if (!playerOnSpot) {
            double playerInstId = (g_objIdx_player >= 0) ? GetInstanceId(self, other, g_objIdx_player) : -1;
            CInstance* playerInst = NULL;
            if (playerInstId > 100000.0) {
                playerInst = ResolveInstancePtr(self, other, (int)playerInstId);
            } else if (g_objIdx_player >= 0) {
                playerInst = ResolveInstancePtr(self, other, g_objIdx_player);
            }
            if (!NavIsTileWalkable(self, other, stx, sty, playerInstId, playerInst)) {
                DebugLog("[NPC-IP] Skipping blocked stand point for %s at (%.0f, %.0f)", poi.name, lx, ly);
                return false;
            }
        }
    }

    tx = lx; ty = ly;
    if (outFace) *outFace = face;
    return true;
}

// Learn where the player stands when an NPC's dialog opens. Only accepted when the player is near
// a matching NPC POI (same name rules as GetInteractPoint), so remote story dialog can't pollute it.
static void LearnInteractPointNear(const char* npcName, double px, double py, int face) {
    if (!npcName || !npcName[0]) return;
    auto matchesName = [&](const char* poiNm) -> bool {
        if (!poiNm || !poiNm[0]) return false;
        const char* comma = strstr(poiNm, ", ");
        return (_stricmp(poiNm, npcName) == 0) ||
               (comma && _stricmp(comma + 2, npcName) == 0) ||
               (comma && strlen(npcName) == (size_t)(comma - poiNm) &&
                _strnicmp(poiNm, npcName, comma - poiNm) == 0);
    };
    for (int i = 0; i < g_poiCount; i++) {
        const POIEntry& p = g_pois[i];
        if (p.category != CAT_NPC || p.hasFixedStand) continue;
        if (!matchesName(p.canonicalName) && !matchesName(p.name)) continue;
        double d = sqrt((px - p.x) * (px - p.x) + (py - p.y) * (py - p.y)) / g_cellSize;
        if (d <= NPC_STAND_MAX_TILES) { LearnInteractPoint(npcName, px, py, face); return; }
        DebugLog("[NPC-IP] Ignored %s at (%.0f, %.0f): %.1f tiles from the NPC", npcName, px, py, d);
        return;
    }
    // No POI with this name in the room (e.g. scan not ready): don't guess.
}

// Aim the guide at a specific POI (shared by [ ] browsing and "nearest exit").
static const char* TargetPOI(CInstance* self, CInstance* other, int poiIdx,
                             int* outLegSteps = NULL, bool* outHasNextTurn = NULL,
                             bool* outPathBlocked = NULL) {
    if (poiIdx < 0 || poiIdx >= g_poiCount) return "";
    g_activePOI = poiIdx;
    POIEntry& poi = g_pois[poiIdx];
    g_activePOIInst = poi.instanceId;
    double targetX = poi.x, targetY = poi.y;
    int face = -1;
    bool stand = false;
    if (poi.hasFixedStand) {
        stand = true;
        face = poi.fixedStandFace;
    } else {
        stand = ResolveNPCStandPoint(self, other, poi, targetX, targetY, &face);
    }
    double bMinX = stand ? targetX : poi.minX;
    double bMinY = stand ? targetY : poi.minY;
    double bMaxX = stand ? targetX : poi.maxX;
    double bMaxY = stand ? targetY : poi.maxY;
    const char* d = StartGuide(self, other, targetX, targetY, poi.name, bMinX, bMinY, bMaxX, bMaxY,
                               outLegSteps, outHasNextTurn,
                               stand, !poi.hasExactBox, outPathBlocked);
    if (stand) {
        g_beaconStandPoint = true;
        g_beaconStandFace  = face;
        g_beaconNpcX = poi.x;
        g_beaconNpcY = poi.y;
    }
    return d;
}

// After a background rescan: keep g_activePOI on the same instance, and drop it when the scan no longer
// lists that instance (collected, defeated, quest finished).
static void FollowActivePOI() {
    // An empty scan is the battle room, entered before g_inBattle is set: the target is still there after it.
    if (g_activePOI < 0 || g_poiCount == 0) return;
    for (int i = 0; i < g_poiCount; i++) {
        if (g_pois[i].instanceId == g_activePOIInst) { g_activePOI = i; return; }
    }
    g_activePOI = -1;
    StopGuide();
}

// Called before every beacon update: some quest targets walk (enemies, the young Fae), so the beacon
// must aim at, and announce arrival at, their live position.
static void TrackMovingTarget(CInstance* self, CInstance* other) {
    if (!g_beaconActive && !g_guideActive) return;
    if (g_beaconStandPoint || g_activePOI < 0 || g_activePOI >= g_poiCount) return;
    POIEntry& poi = g_pois[g_activePOI];
    if (poi.instanceId != g_activePOIInst || poi.questId == QUEST_NONE) return;
    double x = ReadInstanceReal(self, other, poi.instanceId, "x", poi.x);
    double y = ReadInstanceReal(self, other, poi.instanceId, "y", poi.y);
    if (x == 0 && y == 0) return;
    double dx = x - g_beaconTargetX, dy = y - g_beaconTargetY;
    if (fabs(dx) < 1.0 && fabs(dy) < 1.0) return;
    if (WorldToTileCoord(x) != WorldToTileCoord(g_beaconTargetX) ||
        WorldToTileCoord(y) != WorldToTileCoord(g_beaconTargetY)) {
        g_guideLastTileX = -999;    // UpdateGuide recomputes the path and speaks a changed direction
        g_guideLastTileY = -999;
    }
    g_beaconTargetX = x;
    g_beaconTargetY = y;
    g_beaconMinX += dx;
    g_beaconMinY += dy;
    g_beaconMaxX += dx;
    g_beaconMaxY += dy;
    poi.minX += x - poi.x;
    poi.maxX += x - poi.x;
    poi.minY += y - poi.y;
    poi.maxY += y - poi.y;
    poi.x = x;
    poi.y = y;
}

// True when the listed quest targets belong to more than one quest.
static bool NavListHasSeveralQuests() {
    for (int i = 1; i < g_navListCount; i++) {
        if (g_pois[g_navList[i]].questId != g_pois[g_navList[0]].questId) return true;
    }
    return false;
}

// [ ] — browse the unified distance-sorted list. Re-scans live every press so
// the list is never stale; each landing arms wall-avoiding speech + audio guidance.
static void CyclePOI(CInstance* self, CInstance* other, int direction) {
    ClearNavTileCache(); // reflect any newly broken breakables / used props
    ScanPOIs(self, other);
    PrunDeadPOIs(self, other);
    BuildNavList();

    if (g_navListCount == 0) {
        std::string emptyMsg = TrFmt(MSTR_POI_NONE_FOUND, FilterName(g_navFilter));
        SpeakText(emptyMsg.c_str());
        g_navSel = -1;
        g_activePOI = -1;
        StopGuide();    // the old target may have left the list with its finished quest
        return;
    }

    if (g_navSel < 0) {
        g_navSel = (direction > 0) ? 0 : g_navListCount - 1;
    } else {
        g_navSel += direction;
        if (g_navSel >= g_navListCount) g_navSel = 0;
        if (g_navSel < 0) g_navSel = g_navListCount - 1;
    }

    int poiIdx = g_navList[g_navSel];
    POIEntry& poi = g_pois[poiIdx];

    double tx = poi.x, ty = poi.y;
    bool hasStand = poi.hasFixedStand || ResolveNPCStandPoint(self, other, poi, tx, ty, NULL);
    if (!hasStand) {
        NavClampToBox(g_playerX, g_playerY, poi.minX, poi.minY, poi.maxX, poi.maxY, tx, ty);
    }
    const char* dir = ComputeDirection(g_playerX, g_playerY, tx, ty);
    int distTiles = ComputeDistanceTiles(g_playerX, g_playerY, tx, ty);
    int legSteps = 0;
    bool hasNextTurn = false;
    bool pathBlocked = false;
    const char* pathDir = TargetPOI(self, other, poiIdx, &legSteps, &hasNextTurn, &pathBlocked);

    bool monoMode = (GetBeaconMode() == BEACON_MODE_MONO_TURNS);
    std::string routeHint;
    if (pathBlocked) {
        routeHint = std::string(". ") + Tr(MSTR_POI_PATH_BLOCKED);
    } else if (pathDir && pathDir[0] && strcmp(pathDir, "here") != 0) {
        if (monoMode) {
            if (legSteps > 0 || strcmp(pathDir, dir) != 0) {
                routeHint = ". " + FormatGuideDirectionSpoken(pathDir, legSteps, true);
            }
        } else if (strcmp(pathDir, dir) != 0) {
            routeHint = ". " + FormatGuideDirectionSpoken(pathDir, legSteps, false);
        }
    }

    const char* tileWord = TrPlural(distTiles, MSTR_POI_TILE_ONE, MSTR_POI_TILE_MANY);
    std::string posStr = TrPosOf(g_navSel + 1, g_navListCount);
    std::string poiMsg;
    if (g_navFilter < 0) {
        // "All" view: include the localized category so the player knows what each entry is.
        poiMsg = std::string(poi.name) + ", " + TrCategoryName(poi.category) + ", " +
                 TrDir(dir) + ", " + std::to_string(distTiles) + " " + tileWord + ", " +
                 posStr + routeHint;
    } else {
        std::string quest;
        if (g_navFilter == CAT_QUEST && NavListHasSeveralQuests()) {
            const char* questName = ActiveQuestName(poi.questId);
            if (questName[0]) quest = std::string(", ") + questName;
        }
        poiMsg = std::string(poi.name) + quest + ", " + TrDir(dir) + ", " +
                 std::to_string(distTiles) + " " + tileWord + ", " + posStr + routeHint;
    }
    SpeakText(poiMsg.c_str());
    DebugLog("Nav select [%d/%d]: %s (%.0f,%.0f) = %s %d tiles (path=%s)",
        g_navSel + 1, g_navListCount, poi.name, tx, ty, dir, distTiles, pathDir ? pathDir : "");
}

// Ctrl+[ ] — change the category filter (All, Exits, NPCs, Chests, ...).
static void CycleCategory(int direction) {
    int pos = 0;
    for (int i = 0; i < NUM_FILTERS; i++) {
        if (g_filterOrder[i] == g_navFilter) { pos = i; break; }
    }
    pos += direction;
    if (pos >= NUM_FILTERS) pos = 0;
    if (pos < 0) pos = NUM_FILTERS - 1;
    g_navFilter = g_filterOrder[pos];

    int count = 0;
    for (int i = 0; i < g_poiCount; i++) {
        if (PassesFilter(g_pois[i], g_navFilter)) count++;
    }

    std::string catMsg = TrFmt(MSTR_POI_CAT_COUNT, FilterName(g_navFilter), std::to_string(count));
    SpeakText(catMsg.c_str());
    DebugLog("Filter -> %s (%d POIs)", FilterName(g_navFilter), count);

    g_navSel = -1;       // next [ or ] starts from the nearest under the new filter
    g_activePOI = -1;
    StopGuide();
}

// ============================================================
// Announce active POI info (backslash key)
// ============================================================

static void AnnouncePOIInfo(CInstance* self, CInstance* other) {
    if (g_activePOI < 0 || g_activePOI >= g_poiCount) {
        // No active POI — read player facing direction and position
        if (g_playerPosValid) {
            double instId = GetInstanceId(self, other, g_objIdx_player);
            if (instId > 0) {
                double dir = ReadInstanceReal(self, other, instId, "dir", -1);
                const char* decoded = DecodePlayerDir((int)dir);
                const char* facingStr = decoded ? decoded : "unknown";

                std::string faceMsg = TrFmt(MSTR_POI_NO_ACTIVE_POS,
                    TrDir(facingStr),
                    std::to_string((int)(g_playerX / g_cellSize)),
                    std::to_string((int)(g_playerY / g_cellSize)));
                SpeakText(faceMsg.c_str());
                DebugLog("POI info: no active POI, facing %s (dir=%.0f), pos=(%.0f, %.0f)",
                    facingStr, dir, g_playerX, g_playerY);
            }
        } else {
            SpeakText(Tr(MSTR_POI_NO_ACTIVE_SELECT));
        }
        return;
    }

    POIEntry& poi = g_pois[g_activePOI];
    bool isStand = poi.hasFixedStand || (g_guideActive && g_beaconStandPoint) || (g_beaconActive && g_beaconStandPoint);
    double refX = poi.x, refY = poi.y;
    if (!isStand) {
        NavClampToBox(g_playerX, g_playerY, poi.minX, poi.minY, poi.maxX, poi.maxY, refX, refY);
    } else if ((g_beaconActive || g_guideActive) && g_beaconStandPoint) {
        refX = g_beaconTargetX;
        refY = g_beaconTargetY;
    }
    const char* dir = ComputeDirection(g_playerX, g_playerY, refX, refY);
    int distTiles = ComputeDistanceTiles(g_playerX, g_playerY, refX, refY);

    // Also read player facing direction
    std::string facingPrefix;
    double instId = GetInstanceId(self, other, g_objIdx_player);
    if (instId > 0) {
        double pdir = ReadInstanceReal(self, other, instId, "dir", -1);
        const char* fdir = DecodePlayerDir((int)pdir);
        if (fdir) facingPrefix = TrFmt(MSTR_POI_FACING_PREFIX, TrDir(fdir));
    }

    int pTX = WorldToTileCoord(g_playerX);
    int pTY = WorldToTileCoord(g_playerY);
    int rTX = WorldToTileCoord(refX);
    int rTY = WorldToTileCoord(refY);
    int cardDist = abs(pTX - rTX) + abs(pTY - rTY);
    bool isTrulyAdjacent = isStand ? (cardDist == 0) : (cardDist <= 1);

    std::string infoMsg;
    if (isTrulyAdjacent) {
        infoMsg = TrFmt(MSTR_POI_ADJACENT, poi.name, TrDir(dir), facingPrefix);
    } else {
        double sx = refX, sy = refY;
        const char* pdir = dir;
        double bMinX = isStand ? refX : ((g_beaconActive || g_guideActive) ? g_beaconMinX : poi.minX);
        double bMinY = isStand ? refY : ((g_beaconActive || g_guideActive) ? g_beaconMinY : poi.minY);
        double bMaxX = isStand ? refX : ((g_beaconActive || g_guideActive) ? g_beaconMaxX : poi.maxX);
        double bMaxY = isStand ? refY : ((g_beaconActive || g_guideActive) ? g_beaconMaxY : poi.maxY);
        const char* prefDir = (g_guideActive && g_guideLastDir[0]) ? g_guideLastDir : dir;
        int legSteps = 0;
        bool hasNextTurn = false;
        bool pathBlocked = false;
        bool allowFlood = isStand ? false : !poi.hasExactBox;
        ComputeNavWaypoint(self, other, (g_beaconActive || g_guideActive) ? g_beaconTargetX : refX,
                           (g_beaconActive || g_guideActive) ? g_beaconTargetY : refY, sx, sy, pdir,
                           prefDir, NULL, bMinX, bMinY, bMaxX, bMaxY, &legSteps, &hasNextTurn,
                           isStand, allowFlood, &pathBlocked);
        if (pathBlocked) {
            if (g_guideActive) g_guidePathBlocked = true;
            StopBeacon();
        } else {
            if (g_guideActive && g_guidePathBlocked) {
                g_guidePathBlocked = false;
                g_beaconActive = true;
            }
            if (g_beaconActive) SetBeaconSteerPoint(sx, sy);
        }
        const char* tileWord = TrPlural(distTiles, MSTR_POI_TILE_ONE, MSTR_POI_TILE_MANY);
        bool monoMode = (GetBeaconMode() == BEACON_MODE_MONO_TURNS);
        bool includeLegHint = !pathBlocked && pdir && pdir[0] && strcmp(pdir, "here") != 0 &&
                              (monoMode ? (legSteps > 0 || strcmp(pdir, dir) != 0) : (strcmp(pdir, dir) != 0));
        if (pathBlocked) {
            infoMsg = std::string(poi.name) + ": " + TrDir(dir) + ", " +
                      std::to_string(distTiles) + " " + tileWord + ". " +
                      Tr(MSTR_POI_PATH_BLOCKED) + ". " + facingPrefix;
        } else if (includeLegHint) {
            infoMsg = std::string(poi.name) + ": " + TrDir(dir) + ", " +
                      std::to_string(distTiles) + " " + tileWord + ". " +
                      FormatGuideDirectionSpoken(pdir, legSteps, monoMode) + ". " + facingPrefix;
        } else {
            infoMsg = std::string(poi.name) + ": " + TrDir(dir) + ", " +
                      std::to_string(distTiles) + " " + tileWord + ". " + facingPrefix;
        }
    }
    SpeakText(infoMsg.c_str());
    DebugLog("POI info: %s at (%.0f, %.0f), player at (%.0f, %.0f), %s %d tiles",
        poi.name, poi.x, poi.y, g_playerX, g_playerY, dir, distTiles);
}

// ============================================================
// Reset POIs (on room change)
// ============================================================

static void ResetPOIs() {
    g_poiCount = 0;
    g_activePOI = -1;
    g_poisScanned = false;
    for (int c = 0; c < CAT_COUNT; c++) g_categorySelIdx[c] = 0;
    g_navListCount = 0;
    g_navSel = -1;
    g_guideActive = false;
    g_guidePathBlocked = false;
    g_beaconExactBox = false;
    g_guideLastDir[0] = '\0';
    g_guidePendingDir[0] = '\0';
    g_guideLastSpeakFrame = -999;
    g_guideLastTileX = -999;
    g_guideLastTileY = -999;
    ClearNavTileCache();
    StopBeacon();
    DebugLog("POIs reset (room change)");
}
