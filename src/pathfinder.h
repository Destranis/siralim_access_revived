// pathfinder.h — Fast 4-cardinal A* pathfinder & corner-waypoint extractor
// Pure C++17 (no Windows/GM runtime dependencies) so it can be unit-tested directly.
//
// Siralim Ultimate is a top-down tile game with 4-way cardinal movement only (north/south/east/west).
// Features:
//  - Strictly 4-cardinal A* moves (no diagonal steps or diagonal headings)
//  - Small heading-change penalty (+ optional preferred first direction) so paths prefer clean
//    straight corridors and minimal 90-degree turns instead of stair-stepping or flip-flopping
//  - Automatic cardinal adjacent-tile goal handling when the target POI itself is solid
//  - Straight cardinal-leg waypoint extraction so spoken directions and the 2D audio beacon
//    guide cleanly along each corridor to the exact next corner

#pragma once
#include <vector>
#include <queue>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <functional>
#include <utility>

struct PathTile {
    int x;
    int y;
};

static const int NAV_GRID_MAX = 256;
// 4-cardinal A* tracks (tile, arrivalDir) = 4 states per tile, so 20000 expansions
// covers ~5000 unique tiles (enough for long castle detours around placed decorations).
static const int NAV_ASTAR_MAX_EXPANSIONS = 20000;

// Strictly 4-cardinal compass direction (GM: +X = east, +Y = south).
// Never returns diagonals ("northeast", "northwest", "southeast", "southwest").
static inline const char* ComputeCardinalDirection(double fromX, double fromY, double toX, double toY) {
    double dx = toX - fromX;
    double dy = toY - fromY;
    if (fabs(dx) < 1.0 && fabs(dy) < 1.0) return "here";
    if (fabs(dx) >= fabs(dy)) {
        return (dx > 0.0) ? "east" : "west";
    }
    return (dy < 0.0) ? "north" : "south";
}

// Map a cardinal direction string to A* direction index (0=north, 1=south, 2=west, 3=east), or -1.
static inline int CardinalDirToIndex(const char* dir) {
    if (!dir || !dir[0]) return -1;
    if (strcmp(dir, "north") == 0) return 0;
    if (strcmp(dir, "south") == 0) return 1;
    if (strcmp(dir, "west")  == 0) return 2;
    if (strcmp(dir, "east")  == 0) return 3;
    return -1;
}

// Convert a tile step delta (dx, dy) to a strictly 4-cardinal compass direction.
static inline const char* CardinalStepToDirection(int dx, int dy) {
    if (dx == 0 && dy == 0) return "here";
    if (abs(dx) >= abs(dy)) return (dx > 0) ? "east" : "west";
    return (dy < 0) ? "north" : "south";
}

// Supercover line-of-sight check between two tile coordinates (x0, y0) and (x1, y1).
// Returns true iff every tile touched by the segment (including both orthogonal corner tiles
// on diagonal crossings) is walkable. Always permits the start tile (x0, y0).
template <typename WalkableFn>
static bool NavHasLineOfSight(int x0, int y0, int x1, int y1, WalkableFn&& isWalkable) {
    int dx = abs(x1 - x0);
    int dy = abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : (x0 > x1 ? -1 : 0);
    int sy = (y0 < y1) ? 1 : (y0 > y1 ? -1 : 0);
    int err = dx - dy;
    int cx = x0, cy = y0;

    while (cx != x1 || cy != y1) {
        int e2 = 2 * err;
        bool stepX = (e2 > -dy);
        bool stepY = (e2 < dx);
        int nx = cx + (stepX ? sx : 0);
        int ny = cy + (stepY ? sy : 0);
        if (stepX && stepY) {
            // Diagonal crossing: both cardinal neighbors must be walkable (no corner clipping)
            if (!isWalkable(cx + sx, cy) || !isWalkable(cx, cy + sy))
                return false;
        }
        cx = nx;
        cy = ny;
        if (stepX) err -= dy;
        if (stepY) err += dx;
        if (!isWalkable(cx, cy))
            return false;
    }
    return true;
}

// Clamp world point (px, py) to the closest point inside axis-aligned box [minX..maxX] x [minY..maxY].
static inline void NavClampToBox(double px, double py,
                                 double minX, double minY, double maxX, double maxY,
                                 double& outX, double& outY) {
    outX = (px < minX) ? minX : (px > maxX ? maxX : px);
    outY = (py < minY) ? minY : (py > maxY ? maxY : py);
}

// 4-cardinal A* from (startX, startY) to a rectangular tile footprint
// [goalMinX..goalMaxX] x [goalMinY..goalMaxY] on [0..gridW) x [0..gridH).
// - If any tile inside the footprint is walkable, stops on a walkable tile inside it.
// - If the entire footprint is solid (1x1 chest/NPC, 1x2 Wardrobe/Mailbox/Shrine, 2x2 Tome of Credits)
//   and requireExactGoal is false, accepts reaching any walkable tile CARDINALLY adjacent (N/S/E/W)
//   to ANY tile of the footprint (and falls back to solid-footprint perimeter flood-fill only when
//   allowSolidPerimeterFlood is true, i.e. when the caller does not know the exact multi-tile bbox).
// - If requireExactGoal is true (learned or fixed standing spots like Menagerie/Reliquary), the player
//   must reach a tile inside the box itself; if blocked, returns empty rather than an adjacent tile.
// - preferredFirstDir (0=N, 1=S, 2=W, 3=E, -1=none) breaks ties in favor of continuing the player's
//   current cardinal heading so open-space L-paths never flip-flop mid-walk.
// Returns ordered tiles path[0] = start .. path.back() = reached goal tile, or empty if unreachable.
template <typename WalkableFn>
static std::vector<PathTile> FindPathAStarBox(
    int startX, int startY,
    int goalMinX, int goalMinY,
    int goalMaxX, int goalMaxY,
    int gridW, int gridH,
    WalkableFn&& isWalkable,
    int maxExpansions = NAV_ASTAR_MAX_EXPANSIONS,
    int preferredFirstDir = -1,
    bool requireExactGoal = false,
    bool allowSolidPerimeterFlood = true)
{
    std::vector<PathTile> result;
    if (gridW <= 0 || gridH <= 0 || gridW > NAV_GRID_MAX || gridH > NAV_GRID_MAX) return result;
    if (startX < 0 || startX >= gridW || startY < 0 || startY >= gridH) return result;
    if (goalMinX > goalMaxX) std::swap(goalMinX, goalMaxX);
    if (goalMinY > goalMaxY) std::swap(goalMinY, goalMaxY);
    if (goalMaxX < 0 || goalMinX >= gridW || goalMaxY < 0 || goalMinY >= gridH) return result;
    if (goalMinX < 0) goalMinX = 0;
    if (goalMinY < 0) goalMinY = 0;
    if (goalMaxX >= gridW) goalMaxX = gridW - 1;
    if (goalMaxY >= gridH) goalMaxY = gridH - 1;

    auto inBounds = [&](int x, int y) {
        return x >= 0 && x < gridW && y >= 0 && y < gridH;
    };
    auto cellIdx = [&](int x, int y) {
        return y * gridW + x;
    };
    auto boxDelta = [&](int x, int y, int& dx, int& dy) {
        dx = (x < goalMinX) ? (goalMinX - x) : (x > goalMaxX ? (x - goalMaxX) : 0);
        dy = (y < goalMinY) ? (goalMinY - y) : (y > goalMaxY ? (y - goalMaxY) : 0);
    };

    // Determine whether any tile in the target footprint is walkable (or already occupied by the player)
    bool anyBoxWalkable = false;
    for (int gy = goalMinY; gy <= goalMaxY && !anyBoxWalkable; gy++) {
        for (int gx = goalMinX; gx <= goalMaxX; gx++) {
            if ((gx == startX && gy == startY) || isWalkable(gx, gy)) { anyBoxWalkable = true; break; }
        }
    }

    // Exact standing spot (e.g. Menagerie/Reliquary spot or creature stall) is blocked: cannot arrive
    if (requireExactGoal && !anyBoxWalkable) {
        return result;
    }

    int goalCX = (goalMinX + goalMaxX) / 2;
    int goalCY = (goalMinY + goalMaxY) / 2;

    bool acceptCardinalAdj = !requireExactGoal && !anyBoxWalkable;
    bool useMultiGoalMask = false;
    bool multiGoalMask[11][11] = {}; // offsets [-5..+5] around (goalCX, goalCY)

    if (acceptCardinalAdj) {
        static const int cdx[4] = { 0, 0, -1, 1 };
        static const int cdy[4] = { -1, 1, 0, 0 };
        bool anyCard = false;
        for (int gy = goalMinY; gy <= goalMaxY && !anyCard; gy++) {
            for (int gx = goalMinX; gx <= goalMaxX && !anyCard; gx++) {
                for (int i = 0; i < 4; i++) {
                    int nx = gx + cdx[i], ny = gy + cdy[i];
                    if (nx >= goalMinX && nx <= goalMaxX && ny >= goalMinY && ny <= goalMaxY) continue;
                    if (inBounds(nx, ny) && ((nx == startX && ny == startY) || isWalkable(nx, ny))) {
                        anyCard = true;
                        break;
                    }
                }
            }
        }
        if (!anyCard) {
            if (!allowSolidPerimeterFlood) {
                // Exact target bbox is known and every cardinal edge around it is blocked: unreachable.
                return result;
            }
            // Legacy single-point multi-tile solid target (bbox unknown):
            // flood-fill contiguous solid tiles up to radius 4 and mark their walkable cardinal perimeter.
            bool solidVisited[11][11] = {};
            PathTile fq[81];
            int fh = 0, ft = 0;
            solidVisited[5][5] = true;
            fq[ft++] = { 0, 0 };
            while (fh < ft) {
                PathTile cur = fq[fh++];
                for (int i = 0; i < 4; i++) {
                    int ox = cur.x + cdx[i];
                    int oy = cur.y + cdy[i];
                    if (abs(ox) > 5 || abs(oy) > 5) continue;
                    int wx = goalCX + ox, wy = goalCY + oy;
                    if (!inBounds(wx, wy)) continue;
                    if ((wx == startX && wy == startY) || isWalkable(wx, wy)) {
                        multiGoalMask[oy + 5][ox + 5] = true;
                        useMultiGoalMask = true;
                    } else if (abs(ox) <= 4 && abs(oy) <= 4 && !solidVisited[oy + 5][ox + 5] && ft < 81) {
                        solidVisited[oy + 5][ox + 5] = true;
                        fq[ft++] = { ox, oy };
                    }
                }
            }
            if (!useMultiGoalMask) {
                return result;
            }
        }
    }

    auto isGoal = [&](int x, int y) -> bool {
        int bdx = 0, bdy = 0;
        boxDelta(x, y, bdx, bdy);
        if (bdx == 0 && bdy == 0) return true;
        if (!acceptCardinalAdj) return false;
        if (bdx + bdy == 1) return true;
        if (useMultiGoalMask) {
            int ox = x - goalCX, oy = y - goalCY;
            if (abs(ox) <= 5 && abs(oy) <= 5)
                return multiGoalMask[oy + 5][ox + 5];
        }
        return false;
    };

    if (isGoal(startX, startY)) {
        result.push_back({ startX, startY });
        return result;
    }

    // Static scratch buffers keyed by (cellIdx * 4 + arrivalDir) so equal-distance paths
    // with different headings can never shadow a fewer-turn corridor (single-threaded main-thread use).
    static const int NAV_MAX_STATES = NAV_GRID_MAX * NAV_GRID_MAX * 4;
    static int gScore[NAV_MAX_STATES];
    static int parentState[NAV_MAX_STATES];
    static unsigned int closedStamp[NAV_MAX_STATES];
    static unsigned int openStamp[NAV_MAX_STATES];
    static unsigned int s_stamp = 0;

    s_stamp++;
    if (s_stamp == 0) {
        memset(closedStamp, 0, sizeof(closedStamp));
        memset(openStamp, 0, sizeof(openStamp));
        s_stamp = 1;
    }

    // Manhattan heuristic (exact admissible lower bound for 4-cardinal grid movement)
    auto heuristic = [&](int x, int y) -> int {
        int dx = 0, dy = 0;
        boxDelta(x, y, dx, dy);
        return 100 * (dx + dy);
    };

    struct PQNode {
        int f;
        int g;
        int state; // (cellIdx << 2) | arrivalDir
        bool operator>(const PQNode& o) const {
            if (f != o.f) return f > o.f;
            return g < o.g; // tie-break toward larger g (closer to goal)
        }
    };

    // Strictly 4 cardinal directions: 0=north, 1=south, 2=west, 3=east
    static const int ddx[4] = {  0,  0, -1,  1 };
    static const int ddy[4] = { -1,  1,  0,  0 };

    std::priority_queue<PQNode, std::vector<PQNode>, std::greater<PQNode>> pq;
    int sIdx = cellIdx(startX, startY);
    for (int d = 0; d < 4; d++) {
        int nx = startX + ddx[d];
        int ny = startY + ddy[d];
        if (!inBounds(nx, ny) || !isWalkable(nx, ny)) continue;
        int nState = (cellIdx(nx, ny) << 2) | d;
        int ng = 100 + ((preferredFirstDir >= 0 && d != preferredFirstDir) ? 4 : 0);
        openStamp[nState] = s_stamp;
        gScore[nState] = ng;
        parentState[nState] = -1;
        pq.push({ ng + heuristic(nx, ny), ng, nState });
    }

    int expansions = 0;
    int reachedState = -1;

    while (!pq.empty() && expansions < maxExpansions) {
        PQNode cur = pq.top();
        pq.pop();
        if (closedStamp[cur.state] == s_stamp) continue;
        closedStamp[cur.state] = s_stamp;
        expansions++;

        int cIdx = cur.state >> 2;
        int prevD = cur.state & 3;
        int cx = cIdx % gridW;
        int cy = cIdx / gridW;

        if (isGoal(cx, cy)) {
            reachedState = cur.state;
            break;
        }

        for (int d = 0; d < 4; d++) {
            int nx = cx + ddx[d];
            int ny = cy + ddy[d];
            if (!inBounds(nx, ny)) continue;
            int nIdx = cellIdx(nx, ny);
            if (nIdx == sIdx) continue;
            int nState = (nIdx << 2) | d;
            if (closedStamp[nState] == s_stamp) continue;

            if (!isWalkable(nx, ny)) continue;

            // Tiny turn penalty keeps corridors straight and finds the true minimum-turn path
            int turnPen = (prevD != d) ? 8 : 0;
            int ng = cur.g + 100 + turnPen;

            if (openStamp[nState] != s_stamp || ng < gScore[nState]) {
                openStamp[nState] = s_stamp;
                gScore[nState] = ng;
                parentState[nState] = cur.state;
                pq.push({ ng + heuristic(nx, ny), ng, nState });
            }
        }
    }

    if (reachedState < 0) return result;

    // Reconstruct path start -> reachedState
    int curSt = reachedState;
    int safety = gridW * gridH;
    while (curSt >= 0 && safety-- > 0) {
        int cIdx = curSt >> 2;
        result.push_back({ cIdx % gridW, cIdx / gridW });
        curSt = parentState[curSt];
    }
    result.push_back({ startX, startY });
    std::reverse(result.begin(), result.end());
    return result;
}

// Single-tile convenience wrapper around FindPathAStarBox.
template <typename WalkableFn>
static std::vector<PathTile> FindPathAStar(
    int startX, int startY,
    int goalX, int goalY,
    int gridW, int gridH,
    WalkableFn&& isWalkable,
    int maxExpansions = NAV_ASTAR_MAX_EXPANSIONS,
    int preferredFirstDir = -1)
{
    return FindPathAStarBox(startX, startY, goalX, goalY, goalX, goalY, gridW, gridH,
                            std::forward<WalkableFn>(isWalkable), maxExpansions, preferredFirstDir);
}

// Given a non-empty 4-cardinal A* path (path[0] = player tile .. path.back() = destination tile),
// extract the straight cardinal leg starting at path[0]:
//  - outWaypointIdx : index of the last tile on this straight leg (equals outLegSteps)
//  - outLegSteps    : number of tile steps along this straight leg before turning or arriving
//  - outHasNextTurn : true iff the path continues past the waypoint into a 90-degree turn
static inline void ExtractLegInfo(const std::vector<PathTile>& path,
                                  int& outWaypointIdx,
                                  int& outLegSteps,
                                  bool& outHasNextTurn) {
    if (path.size() <= 1) {
        outWaypointIdx = 0;
        outLegSteps = 0;
        outHasNextTurn = false;
        return;
    }
    int stepX = path[1].x - path[0].x;
    int stepY = path[1].y - path[0].y;
    int best = 1;
    for (int i = 2; i < (int)path.size(); i++) {
        int dx = path[i].x - path[i - 1].x;
        int dy = path[i].y - path[i - 1].y;
        if (dx != stepX || dy != stepY) break;
        best = i;
    }
    outWaypointIdx = best;
    outLegSteps = best;
    outHasNextTurn = (best < (int)path.size() - 1);
}

// Given a non-empty 4-cardinal A* path (path[0] = player tile .. path.back() = destination tile),
// advance along the initial straight cardinal leg until the first 90-degree turn (or destination).
// Steering the beacon and spoken directions to path[w] always produces a pure N/S/E/W corridor.
template <typename WalkableFn>
static int ExtractNextWaypointIndex(const std::vector<PathTile>& path, WalkableFn&& /*isWalkable*/) {
    int wpIdx = 0, legSteps = 0;
    bool hasNextTurn = false;
    ExtractLegInfo(path, wpIdx, legSteps, hasNextTurn);
    return wpIdx;
}

// Ascending tone frequencies (Hz) for Mono / Turn Tones beacon mode.
// Plays strictly before turns (hasNextTurn == true) at 3, 2, and 1 steps remaining.
// Returns 0.0 when no tone should play (straightaways > 3 steps or final leg to destination).
static inline double TurnWarningToneFreq(int stepsToTurn, bool hasNextTurn) {
    if (!hasNextTurn) return 0.0;
    switch (stepsToTurn) {
        case 3: return 440.0;   // A4 — 3 steps before turn
        case 2: return 587.33;  // D5 — 2 steps before turn
        case 1: return 783.99;  // G5 — 1 step before turn
        default: return 0.0;
    }
}

// Convert a 4-cardinal compass direction name ("north", "south", "east", "west") into tile delta (dx, dy).
// Returns false for empty/unknown strings, diagonals, or "here".
static inline bool NavDirectionToDelta(const char* dir, int& dx, int& dy) {
    dx = 0; dy = 0;
    if (!dir || !dir[0]) return false;
    if (strcmp(dir, "north") == 0) { dy = -1; return true; }
    if (strcmp(dir, "south") == 0) { dy =  1; return true; }
    if (strcmp(dir, "east")  == 0) { dx =  1; return true; }
    if (strcmp(dir, "west")  == 0) { dx = -1; return true; }
    return false;
}

// Returns true if taking one cardinal step from (cx, cy) along dir hits an obstacle.
template <typename WalkableFn>
static bool NavIsHeadingBlocked(int cx, int cy, const char* dir, WalkableFn&& isWalkable) {
    int dx = 0, dy = 0;
    if (!NavDirectionToDelta(dir, dx, dy)) return false;
    return !isWalkable(cx + dx, cy + dy);
}

// Decode Siralim Ultimate's obj_player.dir facing enum into an English compass direction.
// Verified from scr_LoadPlayerSpriteDown/Up/Right/Left in SiralimUltimate.exe:
//   0 = south (down), 2 = north (up), 4 = east (right), 6 = west (left).
// Also tolerates legacy degree values (90/180/270/360) if present in old saved files;
// returns NULL for unknown/out-of-range values so callers can fall back cleanly.
static inline const char* DecodePlayerDir(int dir) {
    switch (dir) {
        case 0:   return "south";
        case 2:   return "north";
        case 4:   return "east";
        case 6:   return "west";
        // Legacy degree fallback (never collides with 0/2/4/6)
        case 90:  return "north";
        case 180: return "west";
        case 270: return "south";
        case 360: return "east";
        default:  return NULL;
    }
}

// Exact player standing offsets and facing direction for the 6 interactable party creatures
// resting inside the Menagerie decoration (did == 274).
// Verified from gml_Script_scr_PlayerIsFacingMe (lines 1010..2980 in SiralimUltimate.exe):
// player stands at (menagerie.x + standDx, menagerie.y + standDy) and faces north (dir = 2).
struct MenagerieStallOffset {
    int standDx;
    int standDy;
    int faceDir;
};

static const MenagerieStallOffset kMenagerieStalls[6] = {
    {  32, 128, 2 }, // slot 1: global.crits[1]
    {  64,  96, 2 }, // slot 2: global.crits[2]
    {  96,  96, 2 }, // slot 3: global.crits[3]
    { 128,  96, 2 }, // slot 4: global.crits[4]
    { 160,  96, 2 }, // slot 5: global.crits[5]
    { 192, 128, 2 }, // slot 6: global.crits[6]
};

// Exact player standing offsets and facing directions for large multi-tile castle stations
// whose per-pixel masks or hardcoded scr_PlayerIsFacingMe rules reject exterior wall interaction:
// - Menagerie (did == 274, Nortah): verified from gml_Script_scr_PlayerIsFacingMe (0x6533592..0x6533afc),
//   which unconditionally returns false outside these two courtyard spots.
// - Reliquary (did == 271, Elize): verified from data.win sprite 0x21E8 (256x128, sepMasks=1),
//   where row y+0 is non-solid, row y+32 is the solid altar counter, and y+64 is the front courtyard.
static const MenagerieStallOffset kMenagerieNortahSpots[2] = {
    { 160, 160, 0 }, // primary: facing south (dir = 0)
    { 128, 192, 4 }, // alternate: facing east (dir = 4)
};

static const MenagerieStallOffset kReliquaryElizeSpots[2] = {
    { 128,  64, 2 }, // primary: front courtyard center-right, facing north (dir = 2)
    {  96,  64, 2 }, // alternate: front courtyard center-left, facing north (dir = 2)
};

// Resolve an exact verified standing spot for special multi-tile castle stations (did 274, did 271).
// Returns false for normal decorations. Prefers a spot the player is already standing on,
// then the first walkable spot, falling back to spot 0 if walkability checks fail.
template <typename WalkableFn>
static bool PickDecorationStandSpot(int did, double decX, double decY, int cellSize,
                                    WalkableFn&& isTileWalkable,
                                    double& outX, double& outY, int& outFace,
                                    int playerTX = -999, int playerTY = -999) {
    const MenagerieStallOffset* spots = NULL;
    int count = 0;
    if (did == 274) {
        spots = kMenagerieNortahSpots;
        count = 2;
    } else if (did == 271) {
        spots = kReliquaryElizeSpots;
        count = 2;
    } else {
        return false;
    }

    auto toTile = [&](double v) -> int {
        return (cellSize > 0) ? (int)floor((v + cellSize * 0.5) / cellSize) : 0;
    };

    // If the player is already standing on any valid spot for this station, keep that spot.
    if (playerTX >= 0 && playerTY >= 0 && cellSize > 0) {
        for (int i = 0; i < count; i++) {
            double sx = decX + spots[i].standDx;
            double sy = decY + spots[i].standDy;
            if (toTile(sx) == playerTX && toTile(sy) == playerTY) {
                outX = sx;
                outY = sy;
                outFace = spots[i].faceDir;
                return true;
            }
        }
    }

    // Otherwise pick the first walkable valid spot (e.g. falls back if primary is blocked by a prop).
    for (int i = 0; i < count; i++) {
        double sx = decX + spots[i].standDx;
        double sy = decY + spots[i].standDy;
        int tx = toTile(sx);
        int ty = toTile(sy);
        if (cellSize <= 0 || isTileWalkable(tx, ty)) {
            outX = sx;
            outY = sy;
            outFace = spots[i].faceDir;
            return true;
        }
    }

    // Fallback to primary spot even if temporarily occupied
    outX = decX + spots[0].standDx;
    outY = decY + spots[0].standDy;
    outFace = spots[0].faceDir;
    return true;
}
