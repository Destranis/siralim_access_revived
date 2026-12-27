// pathfinder.h — Fast 8-directional A* pathfinder & corner-waypoint extractor
// Pure C++17 (no Windows/GM runtime dependencies) so it can be unit-tested directly.
//
// Features:
//  - Strict no-corner-cutting on diagonal moves (both cardinal neighbors must be walkable)
//  - Small heading-change penalty so paths prefer clean straight corridors & crisp turns
//  - Automatic adjacent-tile goal handling when the target POI itself is solid (chests, firewood, NPCs)
//  - Supercover line-of-sight waypoint extraction so the audio beacon and spoken directions
//    steer cleanly around walls to the next doorway/corner rather than through solid walls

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
static const int NAV_ASTAR_MAX_EXPANSIONS = 5000;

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

// 8-directional A* from (startX, startY) to a rectangular tile footprint
// [goalMinX..goalMaxX] x [goalMinY..goalMaxY] on [0..gridW) x [0..gridH).
// - If any tile inside the footprint is walkable, stops on a walkable tile inside it.
// - If the entire footprint is solid (1x1 chest/NPC, 1x2 Wardrobe/Mailbox/Shrine, 2x2 Tome of Credits),
//   accepts reaching any walkable tile CARDINALLY adjacent (N/S/E/W) to ANY tile of the footprint
//   (falling back to diagonal adjacency or solid-footprint perimeter flood-fill if all cardinal edges are blocked).
// Returns ordered tiles path[0] = start .. path.back() = reached goal tile, or empty if unreachable.
template <typename WalkableFn>
static std::vector<PathTile> FindPathAStarBox(
    int startX, int startY,
    int goalMinX, int goalMinY,
    int goalMaxX, int goalMaxY,
    int gridW, int gridH,
    WalkableFn&& isWalkable,
    int maxExpansions = NAV_ASTAR_MAX_EXPANSIONS)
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

    // Determine whether any tile in the target footprint is walkable
    bool anyBoxWalkable = false;
    for (int gy = goalMinY; gy <= goalMaxY && !anyBoxWalkable; gy++) {
        for (int gx = goalMinX; gx <= goalMaxX; gx++) {
            if (isWalkable(gx, gy)) { anyBoxWalkable = true; break; }
        }
    }

    int goalCX = (goalMinX + goalMaxX) / 2;
    int goalCY = (goalMinY + goalMaxY) / 2;

    bool acceptCardinalAdj = !anyBoxWalkable;
    bool acceptDiagAdj = false;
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
            static const int ddx4[4] = { -1, 1, -1, 1 };
            static const int ddy4[4] = { -1, -1, 1, 1 };
            bool anyDiag = false;
            for (int gy = goalMinY; gy <= goalMaxY && !anyDiag; gy++) {
                for (int gx = goalMinX; gx <= goalMaxX && !anyDiag; gx++) {
                    for (int i = 0; i < 4; i++) {
                        int nx = gx + ddx4[i], ny = gy + ddy4[i];
                        if (nx >= goalMinX && nx <= goalMaxX && ny >= goalMinY && ny <= goalMaxY) continue;
                        if (inBounds(nx, ny) && ((nx == startX && ny == startY) || isWalkable(nx, ny))) {
                            anyDiag = true;
                            break;
                        }
                    }
                }
            }
            if (anyDiag) {
                acceptDiagAdj = true;
            } else {
                // Multi-tile solid footprint or counter-surrounded target:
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
            }
        }
    }

    auto isGoal = [&](int x, int y) -> bool {
        int bdx = 0, bdy = 0;
        boxDelta(x, y, bdx, bdy);
        if (bdx == 0 && bdy == 0) return true;
        if (!acceptCardinalAdj) return false;
        if (bdx + bdy == 1) return true;
        if (acceptDiagAdj && bdx <= 1 && bdy <= 1) return true;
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

    // Static scratch buffers (single-threaded main-thread use; avoids per-call heap churn)
    static int gScore[NAV_GRID_MAX * NAV_GRID_MAX];
    static int parentIdx[NAV_GRID_MAX * NAV_GRID_MAX];
    static signed char parentDir[NAV_GRID_MAX * NAV_GRID_MAX];
    static unsigned int closedStamp[NAV_GRID_MAX * NAV_GRID_MAX];
    static unsigned int openStamp[NAV_GRID_MAX * NAV_GRID_MAX];
    static unsigned int s_stamp = 0;

    s_stamp++;
    if (s_stamp == 0) {
        memset(closedStamp, 0, sizeof(closedStamp));
        memset(openStamp, 0, sizeof(openStamp));
        s_stamp = 1;
    }

    auto heuristic = [&](int x, int y) -> int {
        int dx = 0, dy = 0;
        boxDelta(x, y, dx, dy);
        int mn = (dx < dy) ? dx : dy;
        int mx = (dx > dy) ? dx : dy;
        return 141 * mn + 100 * (mx - mn);
    };

    struct PQNode {
        int f;
        int g;
        int idx;
        bool operator>(const PQNode& o) const {
            if (f != o.f) return f > o.f;
            return g < o.g; // tie-break toward larger g (closer to goal)
        }
    };

    std::priority_queue<PQNode, std::vector<PQNode>, std::greater<PQNode>> pq;
    int sIdx = cellIdx(startX, startY);
    openStamp[sIdx] = s_stamp;
    gScore[sIdx] = 0;
    parentIdx[sIdx] = -1;
    parentDir[sIdx] = -1;
    pq.push({ heuristic(startX, startY), 0, sIdx });

    // 8 directions: 0..3 cardinal, 4..7 diagonal
    static const int ddx[8]   = {  0,  0, -1,  1, -1,  1, -1,  1 };
    static const int ddy[8]   = { -1,  1,  0,  0, -1, -1,  1,  1 };
    static const int dcost[8] = { 100, 100, 100, 100, 141, 141, 141, 141 };

    int expansions = 0;
    int reachedIdx = -1;

    while (!pq.empty() && expansions < maxExpansions) {
        PQNode cur = pq.top();
        pq.pop();
        if (closedStamp[cur.idx] == s_stamp) continue;
        closedStamp[cur.idx] = s_stamp;
        expansions++;

        int cx = cur.idx % gridW;
        int cy = cur.idx / gridW;

        if (isGoal(cx, cy)) {
            reachedIdx = cur.idx;
            break;
        }

        int prevD = parentDir[cur.idx];

        for (int d = 0; d < 8; d++) {
            int nx = cx + ddx[d];
            int ny = cy + ddy[d];
            if (!inBounds(nx, ny)) continue;
            int nIdx = cellIdx(nx, ny);
            if (closedStamp[nIdx] == s_stamp) continue;

            // Check walkability (allow stepping onto exact goal only if goalTileWalkable)
            if (!isWalkable(nx, ny)) continue;

            // Strict no-corner-cutting for diagonals
            if (d >= 4) {
                if (!isWalkable(cx + ddx[d], cy) || !isWalkable(cx, cy + ddy[d]))
                    continue;
            }

            // Tiny turn penalty keeps corridors straight instead of stair-stepping
            int turnPen = (prevD >= 0 && prevD != d) ? 8 : 0;
            int ng = cur.g + dcost[d] + turnPen;

            if (openStamp[nIdx] != s_stamp || ng < gScore[nIdx]) {
                openStamp[nIdx] = s_stamp;
                gScore[nIdx] = ng;
                parentIdx[nIdx] = cur.idx;
                parentDir[nIdx] = (signed char)d;
                pq.push({ ng + heuristic(nx, ny), ng, nIdx });
            }
        }
    }

    if (reachedIdx < 0) return result;

    // Reconstruct path start -> reachedIdx
    int cur = reachedIdx;
    int safety = gridW * gridH;
    while (cur >= 0 && safety-- > 0) {
        result.push_back({ cur % gridW, cur / gridW });
        cur = parentIdx[cur];
    }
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
    int maxExpansions = NAV_ASTAR_MAX_EXPANSIONS)
{
    return FindPathAStarBox(startX, startY, goalX, goalY, goalX, goalY, gridW, gridH,
                            std::forward<WalkableFn>(isWalkable), maxExpansions);
}

// Given a non-empty A* path (path[0] = player tile .. path.back() = destination tile),
// find the furthest tile index w along the path with a clear supercover line-of-sight from path[0].
// Steering the beacon and spoken directions to path[w] smoothly leads the player around walls
// toward the next doorway or corner, and straight to the final destination once clear.
template <typename WalkableFn>
static int ExtractNextWaypointIndex(const std::vector<PathTile>& path, WalkableFn&& isWalkable) {
    if (path.size() <= 1) return 0;
    int best = 1;
    // Cap lookahead slightly so very long winding corridors still give timely turn cues
    int limit = (int)path.size() - 1;
    for (int i = limit; i >= 2; i--) {
        if (NavHasLineOfSight(path[0].x, path[0].y, path[i].x, path[i].y, isWalkable)) {
            best = i;
            break;
        }
    }
    return best;
}

// Convert an 8-way compass direction name ("north", "northeast", ...) into tile delta (dx, dy).
// Returns false for empty/unknown strings or "here".
static inline bool NavDirectionToDelta(const char* dir, int& dx, int& dy) {
    dx = 0; dy = 0;
    if (!dir || !dir[0]) return false;
    if (strcmp(dir, "north") == 0)     { dy = -1; return true; }
    if (strcmp(dir, "south") == 0)     { dy =  1; return true; }
    if (strcmp(dir, "east") == 0)      { dx =  1; return true; }
    if (strcmp(dir, "west") == 0)      { dx = -1; return true; }
    if (strcmp(dir, "northeast") == 0) { dx =  1; dy = -1; return true; }
    if (strcmp(dir, "northwest") == 0) { dx = -1; dy = -1; return true; }
    if (strcmp(dir, "southeast") == 0) { dx =  1; dy =  1; return true; }
    if (strcmp(dir, "southwest") == 0) { dx = -1; dy =  1; return true; }
    return false;
}

// Returns true if taking one step from (cx, cy) along the given 8-way compass direction hits
// an obstacle (including either orthogonal neighbor on diagonal headings, matching 4-way movement).
template <typename WalkableFn>
static bool NavIsHeadingBlocked(int cx, int cy, const char* dir, WalkableFn&& isWalkable) {
    int dx = 0, dy = 0;
    if (!NavDirectionToDelta(dir, dx, dy)) return false;
    if (!isWalkable(cx + dx, cy + dy)) return true;
    if (dx != 0 && dy != 0) {
        if (!isWalkable(cx + dx, cy) || !isWalkable(cx, cy + dy))
            return true;
    }
    return false;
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
