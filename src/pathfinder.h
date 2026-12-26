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

// 8-directional A* from (startX, startY) to (goalX, goalY) on [0..gridW) x [0..gridH).
// If (goalX, goalY) itself is blocked (solid POI like a chest, firewood, altar, or NPC),
// the solver accepts reaching any walkable 4-directional neighbor of (goalX, goalY)
// (falling back to 8-directional neighbors if all 4 cardinal neighbors are blocked).
// Returns ordered tiles path[0] = start .. path.back() = reached goal tile, or empty if unreachable.
template <typename WalkableFn>
static std::vector<PathTile> FindPathAStar(
    int startX, int startY,
    int goalX, int goalY,
    int gridW, int gridH,
    WalkableFn&& isWalkable,
    int maxExpansions = NAV_ASTAR_MAX_EXPANSIONS)
{
    std::vector<PathTile> result;
    if (gridW <= 0 || gridH <= 0 || gridW > NAV_GRID_MAX || gridH > NAV_GRID_MAX) return result;
    if (startX < 0 || startX >= gridW || startY < 0 || startY >= gridH) return result;
    if (goalX < 0 || goalX >= gridW || goalY < 0 || goalY >= gridH) return result;

    auto inBounds = [&](int x, int y) {
        return x >= 0 && x < gridW && y >= 0 && y < gridH;
    };
    auto cellIdx = [&](int x, int y) {
        return y * gridW + x;
    };

    // Determine whether we stop on the exact goal tile or an adjacent tile
    bool goalTileWalkable = isWalkable(goalX, goalY);
    bool acceptCardinalAdj = !goalTileWalkable;
    bool acceptDiagAdj = false;
    if (acceptCardinalAdj) {
        static const int cdx[4] = { 0, 0, -1, 1 };
        static const int cdy[4] = { -1, 1, 0, 0 };
        bool anyCard = false;
        for (int i = 0; i < 4; i++) {
            int nx = goalX + cdx[i], ny = goalY + cdy[i];
            if (inBounds(nx, ny) && ((nx == startX && ny == startY) || isWalkable(nx, ny))) {
                anyCard = true;
                break;
            }
        }
        if (!anyCard) acceptDiagAdj = true;
    }

    auto isGoal = [&](int x, int y) -> bool {
        if (x == goalX && y == goalY) return true;
        if (!acceptCardinalAdj) return false;
        int adx = abs(x - goalX);
        int ady = abs(y - goalY);
        if (adx + ady == 1) return true;
        if (acceptDiagAdj && adx <= 1 && ady <= 1) return true;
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
        int dx = abs(x - goalX);
        int dy = abs(y - goalY);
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
