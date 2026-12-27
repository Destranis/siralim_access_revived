// navigation_grid.h — Walkability grid, visited tracking, BFS pathfinding
// Builds grid from obj_Wall positions, tracks explored cells, finds nearest unexplored

#pragma once
#include <math.h>
#include <string.h>

// Forward declarations
static unsigned char GetAdjacentWalkableMask(int cx, int cy);

// ============================================================
// Grid data
// ============================================================

#define MAX_GRID_DIM 256
#define GRID_UNKNOWN 0
#define GRID_WALKABLE 1
#define GRID_WALL 2

static unsigned char g_gridWalkable[MAX_GRID_DIM * MAX_GRID_DIM];
static unsigned char g_gridVisited[MAX_GRID_DIM * MAX_GRID_DIM];
static int g_gridWidth = 0, g_gridHeight = 0;
static double g_gridOriginX = 0, g_gridOriginY = 0;
static bool g_gridBuilt = false;

// Grid build state machine
enum GridBuildState {
    GRID_IDLE = 0,
    GRID_DETECT_SIZE,       // detect cell size from wall positions
    GRID_SCAN_WALLS,        // mark wall cells
    GRID_SCAN_GROUND,       // mark ground cells
    GRID_DONE
};
static GridBuildState g_gridBuildState = GRID_IDLE;
static int g_gridScanIdx = 0;
static int g_gridWallCount = 0;
static int g_gridGroundCount = 0;

// Pathfinding guidance state
static bool g_pathGuidanceActive = false;
static int g_pathTargetCX = -1, g_pathTargetCY = -1;  // target cell
static double g_pathTargetPX = 0, g_pathTargetPY = 0;  // target pixel coords
static char g_lastSpokenDir[16] = "";
static int g_lastPlayerCX = -1, g_lastPlayerCY = -1;

// Wall proximity tracking — bitmask of walkable adjacent cells
// bit 0=north, bit 1=east, bit 2=south, bit 3=west. 0xFF = uninitialized
static unsigned char g_lastWallDirsMask = 0xFF;

// ============================================================
// Cell size detection
// ============================================================

#define WALLS_TO_SAMPLE 10

static int DetectCellSize(CInstance* self, CInstance* other) {
    if (g_objIdx_wall < 0) return 32;

    RValue arg;
    MakeRealRValue(&arg, (double)g_objIdx_wall);
    RValue r;
    memset(&r, 0, sizeof(r));
    g_fn_instance_number(r, self, other, 1, &arg);
    int count = (int)RValueToDouble(r);
    if (count < 2) return 32;
    if (count > WALLS_TO_SAMPLE) count = WALLS_TO_SAMPLE;

    double xs[WALLS_TO_SAMPLE], ys[WALLS_TO_SAMPLE];
    for (int i = 0; i < count; i++) {
        RValue findArgs[2];
        MakeRealRValue(&findArgs[0], (double)g_objIdx_wall);
        MakeRealRValue(&findArgs[1], (double)i);
        RValue instR;
        memset(&instR, 0, sizeof(instR));
        g_fn_instance_find(instR, self, other, 2, findArgs);
        double id = RValueToDouble(instR);
        xs[i] = ReadInstanceReal(self, other, id, "x", 0);
        ys[i] = ReadInstanceReal(self, other, id, "y", 0);
    }

    int minDiff = 99999;
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            int dx = abs((int)(xs[i] - xs[j]));
            int dy = abs((int)(ys[i] - ys[j]));
            if (dx > 0 && dx < minDiff) minDiff = dx;
            if (dy > 0 && dy < minDiff) minDiff = dy;
        }
    }

    int result = (minDiff > 0 && minDiff < 200) ? minDiff : 32;
    DebugLog("Cell size detected: %d pixels (from %d walls)", result, count);
    g_cellSize = result;  // also update the beacon's cell size
    return result;
}

// ============================================================
// Grid coordinate helpers
// ============================================================

static inline int PixelToCellX(double px) {
    return (int)((px - g_gridOriginX) / g_cellSize);
}
static inline int PixelToCellY(double py) {
    return (int)((py - g_gridOriginY) / g_cellSize);
}
static inline double CellToPixelX(int cx) {
    return g_gridOriginX + cx * g_cellSize + g_cellSize * 0.5;
}
static inline double CellToPixelY(int cy) {
    return g_gridOriginY + cy * g_cellSize + g_cellSize * 0.5;
}
static inline bool CellInBounds(int cx, int cy) {
    return cx >= 0 && cx < g_gridWidth && cy >= 0 && cy < g_gridHeight;
}
static inline int CellIdx(int cx, int cy) {
    return cy * g_gridWidth + cx;
}

// ============================================================
// Grid building state machine (processes N items per frame)
// ============================================================

#define GRID_BATCH_SIZE 20  // instances to process per frame

static void GridBuildStep(CInstance* self, CInstance* other) {
    switch (g_gridBuildState) {
    case GRID_DETECT_SIZE: {
        // Step 1: detect cell size and determine grid bounds
        g_cellSize = DetectCellSize(self, other);

        // Read ALL wall positions to find bounds (quick pass — just x,y)
        RValue arg;
        MakeRealRValue(&arg, (double)g_objIdx_wall);
        RValue r;
        memset(&r, 0, sizeof(r));
        g_fn_instance_number(r, self, other, 1, &arg);
        g_gridWallCount = (int)RValueToDouble(r);

        // Also count ground tiles
        if (g_objIdx_ground >= 0) {
            MakeRealRValue(&arg, (double)g_objIdx_ground);
            g_fn_instance_number(r, self, other, 1, &arg);
            g_gridGroundCount = (int)RValueToDouble(r);
        }

        // Use player position as a reference point for grid origin
        // We'll expand the grid as we find walls
        g_gridOriginX = g_playerX - MAX_GRID_DIM / 2 * g_cellSize;
        g_gridOriginY = g_playerY - MAX_GRID_DIM / 2 * g_cellSize;
        g_gridWidth = MAX_GRID_DIM;
        g_gridHeight = MAX_GRID_DIM;

        // Clear grids
        memset(g_gridWalkable, GRID_UNKNOWN, sizeof(g_gridWalkable));
        memset(g_gridVisited, 0, sizeof(g_gridVisited));

        g_gridScanIdx = 0;
        g_gridBuildState = GRID_SCAN_WALLS;
        DebugLog("Grid build: cell=%d, walls=%d, ground=%d, origin=(%.0f,%.0f)",
            g_cellSize, g_gridWallCount, g_gridGroundCount, g_gridOriginX, g_gridOriginY);
        break;
    }

    case GRID_SCAN_WALLS: {
        // Process a batch of wall instances
        int end = g_gridScanIdx + GRID_BATCH_SIZE;
        if (end > g_gridWallCount) end = g_gridWallCount;

        for (int i = g_gridScanIdx; i < end; i++) {
            RValue findArgs[2];
            MakeRealRValue(&findArgs[0], (double)g_objIdx_wall);
            MakeRealRValue(&findArgs[1], (double)i);
            RValue instR;
            memset(&instR, 0, sizeof(instR));
            g_fn_instance_find(instR, self, other, 2, findArgs);
            double id = RValueToDouble(instR);
            if (id <= 0) continue;

            double wx = ReadInstanceReal(self, other, id, "x", 0);
            double wy = ReadInstanceReal(self, other, id, "y", 0);
            int cx = PixelToCellX(wx);
            int cy = PixelToCellY(wy);
            if (i < 5) {
                DebugLog("  Wall[%d]: pixel(%.0f,%.0f) -> cell(%d,%d) inBounds=%d",
                    i, wx, wy, cx, cy, CellInBounds(cx, cy) ? 1 : 0);
            }
            if (CellInBounds(cx, cy)) {
                g_gridWalkable[CellIdx(cx, cy)] = GRID_WALL;
            }
        }

        g_gridScanIdx = end;
        if (g_gridScanIdx >= g_gridWallCount) {
            // Done with walls, now scan ground
            g_gridScanIdx = 0;
            if (g_gridGroundCount > 0 && g_objIdx_ground >= 0) {
                g_gridBuildState = GRID_SCAN_GROUND;
            } else {
                // No ground objects — mark everything non-wall as walkable
                for (int i = 0; i < g_gridWidth * g_gridHeight; i++) {
                    if (g_gridWalkable[i] == GRID_UNKNOWN) g_gridWalkable[i] = GRID_WALKABLE;
                }
                g_gridBuildState = GRID_DONE;
            }
        }
        break;
    }

    case GRID_SCAN_GROUND: {
        // Process a batch of ground instances
        int end = g_gridScanIdx + GRID_BATCH_SIZE;
        if (end > g_gridGroundCount) end = g_gridGroundCount;

        for (int i = g_gridScanIdx; i < end; i++) {
            RValue findArgs[2];
            MakeRealRValue(&findArgs[0], (double)g_objIdx_ground);
            MakeRealRValue(&findArgs[1], (double)i);
            RValue instR;
            memset(&instR, 0, sizeof(instR));
            g_fn_instance_find(instR, self, other, 2, findArgs);
            double id = RValueToDouble(instR);
            if (id <= 0) continue;

            double gx = ReadInstanceReal(self, other, id, "x", 0);
            double gy = ReadInstanceReal(self, other, id, "y", 0);
            int cx = PixelToCellX(gx);
            int cy = PixelToCellY(gy);
            if (i < 5) {
                DebugLog("  Ground[%d]: pixel(%.0f,%.0f) -> cell(%d,%d) inBounds=%d",
                    i, gx, gy, cx, cy, CellInBounds(cx, cy) ? 1 : 0);
            }
            if (CellInBounds(cx, cy) && g_gridWalkable[CellIdx(cx, cy)] != GRID_WALL) {
                g_gridWalkable[CellIdx(cx, cy)] = GRID_WALKABLE;
            }
        }

        g_gridScanIdx = end;
        if (g_gridScanIdx >= g_gridGroundCount) {
            g_gridBuildState = GRID_DONE;
        }
        break;
    }

    case GRID_DONE: {
        g_gridBuilt = true;
        g_gridBuildState = GRID_IDLE;

        // Count cell types for diagnostics
        int nWall = 0, nWalk = 0, nUnk = 0;
        for (int i = 0; i < g_gridWidth * g_gridHeight; i++) {
            if (g_gridWalkable[i] == GRID_WALL) nWall++;
            else if (g_gridWalkable[i] == GRID_WALKABLE) nWalk++;
            else nUnk++;
        }
        int pcx = PixelToCellX(g_playerX);
        int pcy = PixelToCellY(g_playerY);
        int playerCell = (CellInBounds(pcx, pcy)) ? g_gridWalkable[CellIdx(pcx, pcy)] : -1;
        unsigned char mask = GetAdjacentWalkableMask(pcx, pcy);
        DebugLog("Grid complete: %dx%d, walls=%d walkable=%d unknown=%d | player cell(%d,%d)=%d adjMask=0x%02X",
            g_gridWidth, g_gridHeight, nWall, nWalk, nUnk, pcx, pcy, playerCell, mask);
        break;
    }

    default:
        break;
    }
}

// ============================================================
// BFS to find nearest unexplored walkable cell
// ============================================================

struct GridCell { int x, y; };

// Static BFS buffers (avoid heap allocation)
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

    // 4-directional BFS (N, S, W, E)
    int dx[] = { 0, 0, -1, 1 };
    int dy[] = { -1, 1, 0, 0 };

    while (head < tail) {
        GridCell c = g_bfsQueue[head++];
        int idx = CellIdx(c.x, c.y);

        // Check if this is a walkable, unvisited cell (not the start)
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

// Backtrace BFS path to get the first step direction from start
static const char* GetFirstStepDirection(int startCX, int startCY, int targetCX, int targetCY) {
    // Walk back from target to start through parent chain
    int cx = targetCX, cy = targetCY;
    int prevCX = cx, prevCY = cy;

    for (int safety = 0; safety < MAX_GRID_DIM * MAX_GRID_DIM; safety++) {
        GridCell parent = g_bfsParent[CellIdx(cx, cy)];
        if (parent.x == -1 && parent.y == -1) break;  // reached start
        if (parent.x == startCX && parent.y == startCY) {
            // cx,cy is the first step after start
            break;
        }
        prevCX = cx;
        prevCY = cy;
        cx = parent.x;
        cy = parent.y;
    }

    // Direction from start to first step
    int ddx = cx - startCX;
    int ddy = cy - startCY;

    if (ddy < 0) return "north";
    if (ddy > 0) return "south";
    if (ddx < 0) return "west";
    if (ddx > 0) return "east";
    return "here";
}

// ============================================================
// Handle minus key — find nearest unexplored
// ============================================================

static void HandleMinusKey(CInstance* self, CInstance* other) {
    if (!g_playerPosValid) {
        SpeakText(Tr(MSTR_GRID_POS_UNKNOWN));
        return;
    }

    // If grid not built, start building
    if (!g_gridBuilt && g_gridBuildState == GRID_IDLE) {
        if (g_objIdx_wall < 0) {
            SpeakText(Tr(MSTR_GRID_NO_WALLS_AREA));
            return;
        }
        g_gridBuildState = GRID_DETECT_SIZE;
        SpeakText(Tr(MSTR_GRID_BUILDING_MAP));
        return;
    }

    if (!g_gridBuilt) {
        SpeakText(Tr(MSTR_GRID_MAP_LOADING));
        return;
    }

    int pcx = PixelToCellX(g_playerX);
    int pcy = PixelToCellY(g_playerY);
    if (!CellInBounds(pcx, pcy)) {
        SpeakText(Tr(MSTR_GRID_OUTSIDE_BOUNDS));
        return;
    }

    int targetCX, targetCY;
    if (!FindNearestUnexplored(pcx, pcy, &targetCX, &targetCY)) {
        SpeakText(Tr(MSTR_GRID_ALL_EXPLORED));
        g_pathGuidanceActive = false;
        return;
    }

    // Get direction and distance
    double targetPX = CellToPixelX(targetCX);
    double targetPY = CellToPixelY(targetCY);
    const char* dir = ComputeDirection(g_playerX, g_playerY, targetPX, targetPY);
    int distTiles = ComputeDistanceTiles(g_playerX, g_playerY, targetPX, targetPY);

    // Get the first step direction (for pathfinding)
    const char* firstStep = GetFirstStepDirection(pcx, pcy, targetCX, targetCY);

    const char* tileWord = TrPlural(distTiles, MSTR_POI_TILE_ONE, MSTR_POI_TILE_MANY);
    std::string navMsg = std::string(TrDir(dir)) + ", " + std::to_string(distTiles) + " " +
                         tileWord + ". " + TrFmt(MSTR_POI_GO_DIR, TrDir(firstStep));
    SpeakText(navMsg.c_str());
    DebugLog("Nearest unexplored: cell(%d,%d) = %s %d tiles, first step: %s",
        targetCX, targetCY, dir, distTiles, firstStep);

    // Set beacon and activate guidance
    g_pathTargetCX = targetCX;
    g_pathTargetCY = targetCY;
    g_pathTargetPX = targetPX;
    g_pathTargetPY = targetPY;
    g_pathGuidanceActive = true;
    strncpy(g_lastSpokenDir, firstStep, sizeof(g_lastSpokenDir) - 1);
    g_lastPlayerCX = pcx;
    g_lastPlayerCY = pcy;

    SetBeaconTarget(targetPX, targetPY);
}

// ============================================================
// Pathfinding guidance update (called every ~15 frames)
// ============================================================

static void UpdatePathGuidance(CInstance* self, CInstance* other) {
    if (!g_pathGuidanceActive || !g_gridBuilt || !g_playerPosValid) return;

    int pcx = PixelToCellX(g_playerX);
    int pcy = PixelToCellY(g_playerY);
    if (!CellInBounds(pcx, pcy)) return;

    // Mark current cell visited
    g_gridVisited[CellIdx(pcx, pcy)] = 1;

    // Only update when player moves to a new cell
    if (pcx == g_lastPlayerCX && pcy == g_lastPlayerCY) return;
    g_lastPlayerCX = pcx;
    g_lastPlayerCY = pcy;

    // Check if arrived at target
    if (pcx == g_pathTargetCX && pcy == g_pathTargetCY) {
        SpeakText(Tr(MSTR_GRID_ARRIVED_UNEXP));
        g_pathGuidanceActive = false;
        StopBeacon();
        return;
    }

    // Re-run BFS from current position to target
    int newTargetCX, newTargetCY;
    // First, check if original target is still unexplored
    if (g_gridVisited[CellIdx(g_pathTargetCX, g_pathTargetCY)] == 1) {
        // Original target already visited — find new nearest unexplored
        if (!FindNearestUnexplored(pcx, pcy, &newTargetCX, &newTargetCY)) {
            SpeakText(Tr(MSTR_GRID_ALL_EXPLORED));
            g_pathGuidanceActive = false;
            StopBeacon();
            return;
        }
        g_pathTargetCX = newTargetCX;
        g_pathTargetCY = newTargetCY;
        g_pathTargetPX = CellToPixelX(newTargetCX);
        g_pathTargetPY = CellToPixelY(newTargetCY);
        SetBeaconTarget(g_pathTargetPX, g_pathTargetPY);
    } else {
        // BFS to current target
        FindNearestUnexplored(pcx, pcy, &newTargetCX, &newTargetCY);
        // Use original target for guidance (BFS parent chain is set)
    }

    // Get first step direction
    const char* nextDir = GetFirstStepDirection(pcx, pcy, g_pathTargetCX, g_pathTargetCY);

    // Only announce if direction changed
    if (strcmp(nextDir, g_lastSpokenDir) != 0) {
        std::string gMsg = TrFmt(MSTR_POI_GO_DIR, TrDir(nextDir));
        SpeakText(gMsg.c_str(), false);  // non-interrupting
        strncpy(g_lastSpokenDir, nextDir, sizeof(g_lastSpokenDir) - 1);
    }

    // Update beacon position
    UpdateBeacon(g_playerX, g_playerY, g_pathTargetPX, g_pathTargetPY);
}

// ============================================================
// Mark player's current cell as visited (called frequently)
// ============================================================

static void UpdateVisitedCell() {
    if (!g_gridBuilt || !g_playerPosValid) return;
    int cx = PixelToCellX(g_playerX);
    int cy = PixelToCellY(g_playerY);
    if (CellInBounds(cx, cy)) {
        g_gridVisited[CellIdx(cx, cy)] = 1;
    }
}

// ============================================================
// Reset grid (on room change)
// ============================================================

static void ResetGrid() {
    g_gridBuilt = false;
    g_gridBuildState = GRID_IDLE;
    memset(g_gridWalkable, GRID_UNKNOWN, sizeof(g_gridWalkable));
    memset(g_gridVisited, 0, sizeof(g_gridVisited));
    g_pathGuidanceActive = false;
    g_lastPlayerCX = -1;
    g_lastPlayerCY = -1;
    g_lastSpokenDir[0] = '\0';
    g_lastWallDirsMask = 0xFF;
    DebugLog("Navigation grid reset (room change)");
}

// ============================================================
// Wall scan — measure distance to nearest wall in each direction
// Returns distance in tiles (0 = wall immediately adjacent, -1 = open/no wall found)
// ============================================================

static int WallDistanceInDir(int cx, int cy, int ddx, int ddy, int maxDist = 20) {
    if (!g_gridBuilt) return -1;
    for (int i = 1; i <= maxDist; i++) {
        int nx = cx + ddx * i;
        int ny = cy + ddy * i;
        if (!CellInBounds(nx, ny)) return i; // edge of grid = wall
        // Stop on anything that isn't walkable (wall OR unknown/unscanned)
        if (g_gridWalkable[CellIdx(nx, ny)] != GRID_WALKABLE) return i;
    }
    return -1; // no wall within maxDist
}

// ============================================================
// Handle semicolon key — scan walls in all 4 directions
// ============================================================

static void HandleWallScan(CInstance* self, CInstance* other) {
    if (!g_playerPosValid) {
        SpeakText(Tr(MSTR_GRID_POS_UNKNOWN));
        return;
    }

    // Trigger grid build if needed
    if (!g_gridBuilt && g_gridBuildState == GRID_IDLE) {
        if (g_objIdx_wall < 0) {
            SpeakText(Tr(MSTR_GRID_NO_WALLS));
            return;
        }
        g_gridBuildState = GRID_DETECT_SIZE;
        SpeakText(Tr(MSTR_GRID_BUILDING_TRY));
        return;
    }
    if (!g_gridBuilt) {
        SpeakText(Tr(MSTR_GRID_MAP_LOADING));
        return;
    }

    int cx = PixelToCellX(g_playerX);
    int cy = PixelToCellY(g_playerY);
    if (!CellInBounds(cx, cy)) {
        SpeakText(Tr(MSTR_GRID_OUTSIDE_MAP));
        return;
    }

    // Measure wall distance in 4 directions
    // In GM: north = -Y, south = +Y, west = -X, east = +X
    int dNorth = WallDistanceInDir(cx, cy, 0, -1);
    int dSouth = WallDistanceInDir(cx, cy, 0, 1);
    int dWest  = WallDistanceInDir(cx, cy, -1, 0);
    int dEast  = WallDistanceInDir(cx, cy, 1, 0);

    static char scanBuf[256];
    int pos = 0;

    // Build announcement: list each direction with distance or "open"
    // Order: north, east, south, west (clockwise)
    struct { const char* name; int dist; } dirs[4] = {
        {"north", dNorth}, {"east", dEast}, {"south", dSouth}, {"west", dWest}
    };

    for (int i = 0; i < 4; i++) {
        if (pos > 0) {
            pos += snprintf(scanBuf + pos, sizeof(scanBuf) - pos, ", ");
        }
        if (dirs[i].dist == 1) {
            pos += snprintf(scanBuf + pos, sizeof(scanBuf) - pos, "%s wall", dirs[i].name);
        } else if (dirs[i].dist > 1) {
            pos += snprintf(scanBuf + pos, sizeof(scanBuf) - pos, "%s %d", dirs[i].name, dirs[i].dist);
        } else {
            pos += snprintf(scanBuf + pos, sizeof(scanBuf) - pos, "%s open", dirs[i].name);
        }
    }

    SpeakText(scanBuf);
    DebugLog("Wall scan at (%d,%d): N=%d E=%d S=%d W=%d", cx, cy, dNorth, dEast, dSouth, dWest);
}

// ============================================================
// Automatic wall proximity feedback — announces when open
// directions change as player moves (e.g., "wall north" when
// approaching a wall, or when a new corridor opens up)
// ============================================================

static unsigned char GetAdjacentWalkableMask(int cx, int cy) {
    unsigned char mask = 0;
    // Must check == GRID_WALKABLE (not != GRID_WALL) because GRID_UNKNOWN
    // cells are unscanned and should be treated as impassable, not open
    // North
    int ny = cy - 1;
    if (CellInBounds(cx, ny) && g_gridWalkable[CellIdx(cx, ny)] == GRID_WALKABLE) mask |= 1;
    // East
    int ex = cx + 1;
    if (CellInBounds(ex, cy) && g_gridWalkable[CellIdx(ex, cy)] == GRID_WALKABLE) mask |= 2;
    // South
    int sy = cy + 1;
    if (CellInBounds(cx, sy) && g_gridWalkable[CellIdx(cx, sy)] == GRID_WALKABLE) mask |= 4;
    // West
    int wx = cx - 1;
    if (CellInBounds(wx, cy) && g_gridWalkable[CellIdx(wx, cy)] == GRID_WALKABLE) mask |= 8;
    return mask;
}

static void UpdateWallProximity(int cx, int cy) {
    if (!g_gridBuilt) return;
    if (!CellInBounds(cx, cy)) return;

    unsigned char newMask = GetAdjacentWalkableMask(cx, cy);

    if (newMask == g_lastWallDirsMask) return; // no change
    unsigned char oldMask = g_lastWallDirsMask;
    g_lastWallDirsMask = newMask;

    if (oldMask == 0xFF) return; // first read after grid build, don't announce

    // Announce what changed: new walls and new openings
    // Keeps the player aware of the dungeon layout as they walk
    static char proxBuf[128];
    int pos = 0;

    struct { unsigned char bit; const char* name; } dirBits[4] = {
        {1, "north"}, {2, "east"}, {4, "south"}, {8, "west"}
    };

    // Announce newly appeared walls (was open, now blocked)
    for (int i = 0; i < 4; i++) {
        if (!(newMask & dirBits[i].bit) && (oldMask & dirBits[i].bit)) {
            if (pos > 0) pos += snprintf(proxBuf + pos, sizeof(proxBuf) - pos, ", ");
            pos += snprintf(proxBuf + pos, sizeof(proxBuf) - pos, "wall %s", dirBits[i].name);
        }
    }

    // Announce newly opened paths (was wall, now open)
    for (int i = 0; i < 4; i++) {
        if ((newMask & dirBits[i].bit) && !(oldMask & dirBits[i].bit)) {
            if (pos > 0) pos += snprintf(proxBuf + pos, sizeof(proxBuf) - pos, ", ");
            pos += snprintf(proxBuf + pos, sizeof(proxBuf) - pos, "%s open", dirBits[i].name);
        }
    }

    if (pos > 0) {
        SpeakText(proxBuf, false); // non-interrupting
        DebugLog("Wall proximity: %s (mask %02x -> %02x)", proxBuf, oldMask, newMask);
    }
}
